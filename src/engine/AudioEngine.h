/**
 * AudioEngine manages real-time playback, transport position, and
 * DSP processing, decoupled from hardware execution via a driver-agnostic block.
 */
#pragma once
#include <atomic>
#include <functional>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_dsp/juce_dsp.h>
#include <common/TimeConverter.h>
#include <common/AppLogger.h>
#include <common/LockFreeQueue.h>
#include <state/StateModels.h>
#include <state/PathUtils.h>
#include <state/RecordSetup.h>
#include "AudioStretcher.h"
#include "PreviewOwner.h"
#include "Tuner.h"
#include "TimingRenderer.h"
#include "SfzRegionSettings.h"
#include <common/SfzDocument.h>
#include <mutex>
#include <set>
#include <tuple>
#include "LoudnessMeter.h"
#include "ResourceReport.h"
#include "MediaStream.h"
#include "DiskRender.h"
#include "RecordFileWriter.h"
#include "LiveArpeggiator.h"
#include "GuitarAmp.h"
#include <optional>
#include <vector>
#include <array>
#include <limits>
#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <string_view>
#include <common/LockFreeSnapshotHandler.h>
#include <engine/CallbackTiming.h>

namespace MusiqueBox {

struct EngineMidiNote {
    int pitch;
    double startBeat;
    double endBeat;
    float velocity;
    std::string trackId{""};
    double pitchOffsetCents{0.0}; // Additive pitch offset
    bool projectTransposeApplied{false};
};

struct EngineMidiControllerEvent {
    double beat;
    int type; // 0: CC, 1: PitchBend
    int num;
    float value;
    std::string trackId{""};
};

// Prepared off the audio thread. Equal-time controllers precede note-offs,
// then note-ons; stable ordering preserves the source order of controllers.
struct NativeMidiEvent {
    enum class Kind { Controller, NoteOff, NoteOn };
    double beat;
    Kind kind;
    size_t sourceIndex;
};

struct TrackMidiNotes {
    std::string trackId;
    std::vector<EngineMidiNote> notes;
    std::vector<EngineMidiControllerEvent> controllerEvents; // Additive controller events
    std::vector<NativeMidiEvent> nativeEvents;
};

struct EngineMidiState {
    std::vector<EngineMidiNote> notes;
    std::vector<TrackMidiNotes> tracks;
    uint64_t generation{0};
};

/**
 * Level of Tocco's own voices (2026-10-03). The bundled instruments' samples are
 * mastered to full scale (measured: 19 of 21 peak within 1 dB of 0 dBFS), so one
 * loud note already reaches the ceiling and any chord goes over it -- the output
 * then chops the wave flat, which is heard as crackle. 0.25 (-12 dB) puts one loud
 * note near -12 dBFS and keeps a loud 4-note chord under the ceiling for every
 * bundled instrument (worst measured: +9.7 dB before, about -2.3 dB after).
 * Audio files and loops are NOT scaled: they still play exactly as the file.
 * A level choice, so Sowily decides it by ear; the survey that measured it is
 * tests/unit/test_instrument_levels.cpp "[.instrument-level-survey]".
 */
inline constexpr float kBuiltInVoiceHeadroom = 0.25f;
/** The synth's single loud note at the same ~-12 dBFS as a sampled voice (was 0.45, ~-7 dBFS). */
inline constexpr float kSynthVoiceLevel = 0.25f;

/** One loaded recording and the rules for when and how it plays.
 *  F64 stage 1: everything after `buffer` comes from the .sfz settings the
 *  player now honours (see engine/SfzRegionSettings.h). The audio thread
 *  only reads these; they are fixed once the instrument is published. */
/** F64: a recording whose buffer is already allocated (and counted against the
 *  600 MB budget) but not yet filled. AudioEngine.cpp's decodeSfzSamples fills a
 *  list of them several at once; each has its own reader, so they share nothing. */
struct PendingSfzDecode {
    std::unique_ptr<juce::AudioFormatReader> reader;
    std::shared_ptr<juce::AudioBuffer<float>> buffer;
};

struct SampledInstrumentSound {
    int rootNote{60};
    int loNote{0};
    int hiNote{127};
    int loVel{0};
    int hiVel{127};
    double sampleRate{44100.0};
    std::shared_ptr<juce::AudioBuffer<float>> buffer;   // 1 or 2 channels, as recorded

    double tuneCents{0.0};        // the file's tuning correction (tune + transpose)
    float gain{1.0f};             // the file's level for this recording (volume)
    SfzLoopMode loopMode{SfzLoopMode::NoLoop};
    int loopStart{-1};            // frames; checked to lie inside `buffer` at load
    int loopEnd{-1};
    int startOffset{0};           // frames skipped at the start (offset)
    bool releaseTrigger{false};   // plays when the key is let go, not pressed
    float loRand{0.0f};           // round robin by chance: plays when the note's
    float hiRand{1.0f};           //   random draw falls in [loRand, hiRand)
    int seqLength{1};             // round robin in turn: plays on the
    int seqPosition{1};           //   seqPosition-th of every seqLength presses
    float fileRelease{-1.0f};     // the file's ampeg_release, recorded for the manifest
};

/** How many recordings one key press may start at once (SFZ layers). */
inline constexpr int kMaxLayersPerNote = 8;
/** A key-release recording fades in over 2 ms: enough to avoid a click, too
 *  short to soften the sound of the key itself. */
inline constexpr float kReleaseRecordingAttack = 0.002f;

struct InstrumentSnapshot {
    std::vector<SampledInstrumentSound> sounds;
    std::atomic<int> refCount{0};
    uint64_t retiredGeneration{0};
    /** Presses so far, per key, for seq_length/seq_position round robin.
     *  Only the audio thread advances these (relaxed atomics, no locks). */
    std::array<std::atomic<uint32_t>, 128> pressesPerKey{};
    /** R37 N23: this instrument's own dice for lorand/hirand. It was one engine-wide sequence,
     *  so every other track's notes changed which take this one got: a stem (other tracks
     *  silent) picked different takes from the mix, and the stems did not add up to it.
     *  Starts the same for every new instrument, so a render stays repeatable. */
    std::atomic<uint32_t> rollSeed{0x9E3779B9u};
    bool hasReleaseRecordings{false};   // set once on the message thread
};

/** What a queued log record is about.
 *
 *  R25 sitting 2 rule 3. The audio thread may not build a message -- a message is
 *  a string, and a string is an allocation -- so it posts a code and the numbers,
 *  and the message thread writes the English in `reclaimSnapshots`. Adding a case
 *  here means adding its sentence there; there is no default arm, so the compiler
 *  asks for it. */
enum class AudioEngineLogKind : std::uint8_t {
    RecordPassInfo,      ///< routine: which pass a track is on, and how many writers exist
    RecordPassLimit,     ///< the cycle pass cap was hit; the transport was stopped
    RecordGateOpened,    ///< the record gate opened; valueA/valueB are the channels
    RecordDropout,       ///< the writer could not take the block: audio was lost
    RecordPassUnderrun,  ///< a cycle rolled over with no writer prepared for the new pass
    /** R25 sitting 3 rule 1. A hosted plugin threw out of processBlock. valueA is
        the track's meter index and valueB the plugin's slot on that strip; together
        they are the handle the message thread resolves back to the plugin's name and
        path, because the audio thread may not copy either one. */
    PluginCrashException,
    PluginCrashUnknown,  ///< the same, for a `catch (...)` with no message to carry
    /** R25 sitting 3 rules 2 and 4. A delay or a buffer the audio thread was asked
        for is larger than the one prepareToPlay allocated. valueA is what was asked
        for and valueB what is available; the audio thread uses what it has and says
        so rather than growing a buffer under itself. */
    PdcDelayClamped,
    SidechainBlockTooLarge,
};

struct AudioEngineLogEvent {
    char trackId[64];
    int passIdx;
    size_t writersSize;
    AudioEngineLogKind kind;
    /** Meaning depends on `kind`: for RecordGateOpened, the resolved input channel
        and the number of input channels. Unused otherwise. */
    int valueA;
    int valueB;
};

struct SynthVoice {
    std::atomic<int> trackIndex{-1};
    int pitch{-1};
    float phase{0.0f};
    float phaseDelta{0.0f};
    float amplitude{0.0f};
    int envelopeState{0}; // 0: Idle, 1: Attack, 2: Decay, 3: Sustain, 4: Release
    float velocity{0.0f};
    
    float attackStep{0.01f};
    float decayStep{0.01f};
    float sustainLevel{0.8f};
    float releaseStep{0.01f};
    float releaseSamples{0.0f};
    int waveShape{0};
    int startSampleOffset{0};
    int stopSampleOffset{-1};
    
    // Sample Playback Properties
    const float* sampleData{nullptr};      // left channel (or the only one)
    const float* sampleDataRight{nullptr}; // right channel; == sampleData for mono
    int sampleLength{0};              // Total sample frames
    double samplePosition{0.0};       // Playback index (with fractions)
    double sampleSpeedRatio{1.0};     // Pitch stretch factor
    // F64 stage 1: what the instrument file says about this recording.
    float sampleGain{1.0f};
    double sampleTuneCents{0.0};
    SfzLoopMode loopMode{SfzLoopMode::NoLoop};
    int loopStart{-1};
    int loopEnd{-1};
    bool isReleaseTail{false};        // a key-release recording: no key will let it go
    
    // Keep-alive reference to instrument snapshot
    InstrumentSnapshot* instrumentSnapshot{nullptr};

    SynthVoice() = default;
    ~SynthVoice() {
        if (instrumentSnapshot != nullptr) {
            instrumentSnapshot->refCount.fetch_sub(1, std::memory_order_release);
            instrumentSnapshot = nullptr;
        }
    }

    /** F73: silent at once, and lets go of its instrument -- exactly what falling silent
        at the end of a release does, without the release. For a voice whose track is no
        longer in the song: nothing renders it any more, so it would never get there.
        Real-time safe (one atomic decrement). */
    void silenceNow() {
        amplitude = 0.0f;
        envelopeState = 0;
        pitch = -1;
        sustainHeld = false;
        if (instrumentSnapshot != nullptr) {
            instrumentSnapshot->refCount.fetch_sub(1, std::memory_order_release);
            instrumentSnapshot = nullptr;
        }
    }
    
    // Additive expressive note fields
    double pitchOffsetCents{0.0};
    float currentPitchBend{0.0f};
    bool sustainHeld{false};
    double sampleRootPitch{60.0};
    double sampleRateOfSample{44100.0};
    
    void updatePitch(double sampleRate, float pitchBend) {
        currentPitchBend = pitchBend;
        float effectiveNote = static_cast<float>(pitch) + static_cast<float>(pitchOffsetCents) / 100.0f + pitchBend * 2.0f;
        float freq = 440.0f * std::pow(2.0f, (effectiveNote - 69.0f) / 12.0f);
        phaseDelta = 2.0f * juce::MathConstants<float>::pi * freq / static_cast<float>(sampleRate);
        
        if (sampleData != nullptr) {
            double pitchRatio = std::pow(2.0, (effectiveNote + sampleTuneCents / 100.0 - sampleRootPitch) / 12.0);
            sampleSpeedRatio = pitchRatio * (sampleRateOfSample / sampleRate);
        }
    }
    
    void start(int note, float vel, double sampleRate, int offset, float attack, float decay, float sustain, float release, int shape, double pitchOffset = 0.0) {
        if (instrumentSnapshot != nullptr) {
            instrumentSnapshot->refCount.fetch_sub(1, std::memory_order_release);
            instrumentSnapshot = nullptr;
        }
        pitch = note;
        velocity = vel;
        pitchOffsetCents = pitchOffset;
        currentPitchBend = 0.0f;
        sustainHeld = false;
        
        float freq = 440.0f * std::pow(2.0f, (static_cast<float>(note) + static_cast<float>(pitchOffset) / 100.0f - 69.0f) / 12.0f);
        phaseDelta = 2.0f * juce::MathConstants<float>::pi * freq / static_cast<float>(sampleRate);
        phase = 0.0f;
        envelopeState = 1; // Attack
        amplitude = 0.0f;
        attackStep = 1.0f / std::max(0.001f, attack * static_cast<float>(sampleRate));
        decayStep = (1.0f - sustain) / std::max(0.001f, decay * static_cast<float>(sampleRate));
        sustainLevel = sustain;
        releaseSamples = std::max(1.0f, release * static_cast<float>(sampleRate));
        releaseStep = sustain / releaseSamples;
        waveShape = shape;
        startSampleOffset = offset;
        stopSampleOffset = -1;
        sampleData = nullptr; // Ensure we are not playing a sample
        sampleDataRight = nullptr;
        loopMode = SfzLoopMode::NoLoop;
        isReleaseTail = false;
    }
    
    /** Starts `sound` for `note`. The caller has already taken one reference
     *  on `snapshot` for this voice; the voice gives it back when it falls
     *  silent. Audio thread; no allocation. */
    void startSample(int note, float vel, double sampleRate, int offset,
                     float attack, float decay, float sustain, float release,
                     const SampledInstrumentSound& sound,
                     InstrumentSnapshot* snapshot, double pitchOffset = 0.0) {
        if (instrumentSnapshot != nullptr) {
            instrumentSnapshot->refCount.fetch_sub(1, std::memory_order_release);
        }
        instrumentSnapshot = snapshot;
        pitch = note;
        velocity = vel;
        pitchOffsetCents = pitchOffset;
        currentPitchBend = 0.0f;
        sustainHeld = false;
        setSampleSource(sound);
        double pitchRatio = std::pow(2.0, (static_cast<double>(note) + pitchOffset / 100.0
                                           + sampleTuneCents / 100.0 - sampleRootPitch) / 12.0);
        sampleSpeedRatio = pitchRatio * (sampleRateOfSample / sampleRate);
        envelopeState = 1; // Attack
        amplitude = 0.0f;
        attackStep = 1.0f / std::max(0.001f, attack * static_cast<float>(sampleRate));
        decayStep = (1.0f - sustain) / std::max(0.001f, decay * static_cast<float>(sampleRate));
        sustainLevel = sustain;
        releaseSamples = std::max(1.0f, release * static_cast<float>(sampleRate));
        releaseStep = sustain / releaseSamples;
        startSampleOffset = offset;
        stopSampleOffset = -1;
    }
    
    /** Copies where to read and how to loop from `sound`. A mono recording
     *  feeds both sides; a stereo one keeps its left and right apart. */
    void setSampleSource(const SampledInstrumentSound& sound) {
        const auto& b = *sound.buffer;
        sampleData = b.getReadPointer(0);
        sampleDataRight = b.getNumChannels() > 1 ? b.getReadPointer(1) : sampleData;
        sampleLength = b.getNumSamples();
        samplePosition = static_cast<double>(std::min(sound.startOffset, std::max(0, sampleLength - 1)));
        sampleRootPitch = sound.rootNote;
        sampleRateOfSample = sound.sampleRate;
        sampleGain = sound.gain;
        sampleTuneCents = sound.tuneCents;
        loopMode = sound.loopMode;
        loopStart = sound.loopStart;
        loopEnd = sound.loopEnd;
        isReleaseTail = sound.releaseTrigger;
    }

    /** Whether the read head should jump back to loop_start right now:
     *  always for a continuous loop, only until the key is let go for a
     *  sustain loop. */
    bool loopIsActive() const {
        if (loopMode == SfzLoopMode::LoopContinuous) return true;
        return loopMode == SfzLoopMode::LoopSustain && envelopeState != 4;
    }

    void stop(double sampleRate, float release, int offset) {
        if (envelopeState != 0 && envelopeState != 4) {
            stopSampleOffset = offset;
            releaseSamples = std::max(1.0f, release * static_cast<float>(sampleRate));
            releaseStep = amplitude / releaseSamples;
            if (offset <= 0) {
                envelopeState = 4;
                stopSampleOffset = -1;
            }
        }
    }
    
    inline void updateEnvelope() {
        if (envelopeState == 1) {
            amplitude += attackStep;
            if (amplitude >= 1.0f) { amplitude = 1.0f; envelopeState = 2; }
        } else if (envelopeState == 2) {
            amplitude -= decayStep;
            if (amplitude <= sustainLevel) { amplitude = sustainLevel; envelopeState = 3; }
        } else if (envelopeState == 3) {
            amplitude = sustainLevel;
        } else if (envelopeState == 4) {
            amplitude -= releaseStep;
            if (amplitude <= 0.0f) {
                amplitude = 0.0f;
                envelopeState = 0;
                pitch = -1;
                if (instrumentSnapshot != nullptr) {
                    instrumentSnapshot->refCount.fetch_sub(1, std::memory_order_release);
                    instrumentSnapshot = nullptr;
                }
            }
        }
    }
    
    inline float poly_blep(float t, float dt) const {
        if (t < dt) {
            float val = t / dt - 1.0f;
            return -val * val;
        }
        if (t > 1.0f - dt) {
            float val = (t - 1.0f) / dt + 1.0f;
            return val * val;
        }
        return 0.0f;
    }
    
    inline float generateWaveform() {
        float t = phase / (2.0f * juce::MathConstants<float>::pi);
        float dt = phaseDelta / (2.0f * juce::MathConstants<float>::pi);
        if (waveShape == 0) return std::sin(phase);
        if (waveShape == 1) {
            float squareVal = t < 0.5f ? 1.0f : -1.0f;
            squareVal -= poly_blep(t, dt);
            float t2 = t - 0.5f;
            if (t2 < 0.0f) t2 += 1.0f;
            squareVal += poly_blep(t2, dt);
            return squareVal;
        }
        if (waveShape == 2) return 4.0f * std::abs(t - std::floor(t + 0.5f)) - 1.0f;
        if (waveShape == 3) {
            float sawVal = 2.0f * t - 1.0f;
            sawVal -= poly_blep(t, dt);
            return sawVal;
        }
        return 0.0f;
    }
    
    void renderSampleData(juce::AudioBuffer<float>& buffer, int startS, int numSamples) {
        for (int s = startS; s < numSamples; ++s) {
            if (s == stopSampleOffset) {
                envelopeState = 4; stopSampleOffset = -1;
                releaseStep = amplitude / std::max(1.0f, releaseSamples);
            }
            updateEnvelope();
            if (envelopeState == 0) break;
            if (!std::isfinite(samplePosition) || !std::isfinite(sampleSpeedRatio) || samplePosition < 0.0) {
                envelopeState = 0; pitch = -1;
                if (instrumentSnapshot != nullptr) {
                    instrumentSnapshot->refCount.fetch_sub(1, std::memory_order_release);
                    instrumentSnapshot = nullptr;
                }
                break;
            }
            if (loopIsActive() && samplePosition >= loopEnd + 1.0) {
                // Back round to loop_start, keeping the fraction so the pitch stays
                // exact; fmod also copes with a step longer than the whole loop.
                const double loopLength = static_cast<double>(loopEnd + 1 - loopStart);
                samplePosition = loopStart + std::fmod(samplePosition - loopStart, loopLength);
            }
            int posInt = static_cast<int>(samplePosition);
            float left = 0.0f, right = 0.0f;
            if (posInt < sampleLength - 1) {
                float fract = static_cast<float>(samplePosition - posInt);
                left = sampleData[posInt] * (1.0f - fract) + sampleData[posInt + 1] * fract;
                right = sampleDataRight[posInt] * (1.0f - fract) + sampleDataRight[posInt + 1] * fract;
            } else if (posInt == sampleLength - 1) {
                left = sampleData[posInt];
                right = sampleDataRight[posInt];
            } else {
                envelopeState = 0; pitch = -1;
                if (instrumentSnapshot != nullptr) {
                    instrumentSnapshot->refCount.fetch_sub(1, std::memory_order_release);
                    instrumentSnapshot = nullptr;
                }
                break;
            }
            // No hidden 1.5x (2026-09-28): with it, loud notes of most bundled instruments
            // passed full scale and were being squashed by the old output clipper.
            // Headroom (2026-10-03): every bundled sample is mastered to full scale, so
            // a 4-note chord measured +1 to +8 dB OVER the ceiling at velocity 0.7 and
            // was chopped flat (Sowily: "scratchy"). See kBuiltInVoiceHeadroom.
            const float scale = amplitude * (0.4f + 0.6f * velocity) * kBuiltInVoiceHeadroom * sampleGain;
            for (int c = 0; c < buffer.getNumChannels(); ++c)
                buffer.addSample(c, s, ((c % 2) == 0 ? left : right) * scale);   // even = left side
            samplePosition += sampleSpeedRatio;
        }
    }
 
    void renderSynthWaveform(juce::AudioBuffer<float>& buffer, int startS, int numSamples) {
        for (int s = startS; s < numSamples; ++s) {
            if (s == stopSampleOffset) {
                envelopeState = 4; stopSampleOffset = -1;
                releaseStep = amplitude / std::max(1.0f, releaseSamples);
            }
            updateEnvelope();
            if (envelopeState == 0) break;
            // Same single-loud-note level as a sampled voice (about -12 dBFS), so switching
            // a track between the synth and an instrument does not jump in loudness.
            float sampleVal = generateWaveform() * amplitude * (0.3f + 0.7f * velocity) * kSynthVoiceLevel;
            for (int c = 0; c < buffer.getNumChannels(); ++c) buffer.addSample(c, s, sampleVal);
            phase += phaseDelta;
            if (phase >= 2.0f * juce::MathConstants<float>::pi) phase -= 2.0f * juce::MathConstants<float>::pi;
        }
    }
 
    void updateStopOffset(int numSamples) {
        if (stopSampleOffset >= numSamples) {
            stopSampleOffset -= numSamples;
        } else if (stopSampleOffset >= 0) {
            envelopeState = 4;
            stopSampleOffset = -1;
            releaseStep = amplitude / std::max(1.0f, releaseSamples);
        }
    }

    void render(juce::AudioBuffer<float>& buffer, int numSamples) {
        if (pitch < 0 || envelopeState == 0) return;
        int startS = std::max(0, startSampleOffset);
        startSampleOffset = 0;
        if (sampleData != nullptr) {
            renderSampleData(buffer, startS, numSamples);
        } else {
            renderSynthWaveform(buffer, startS, numSamples);
        }
        updateStopOffset(numSamples);
        if (envelopeState == 0) {
            pitch = -1;
            if (instrumentSnapshot != nullptr) {
                instrumentSnapshot->refCount.fetch_sub(1, std::memory_order_release);
                instrumentSnapshot = nullptr;
            }
        }
    }
};

/** A loaded reference track: the commercial mix Sowily A/B's his own against.
 *
 *  R25 sitting 3 rule 2. Published to the audio thread as an immutable snapshot,
 *  because the previous arrangement -- a member buffer and a CriticalSection --
 *  had the audio callback waiting on whatever the message thread was doing to it,
 *  including a whole file being read off disk. */
struct ReferenceTrackData {
    juce::AudioBuffer<float> buffer;
    int sampleRate{44100};
};

/** One track's delay-compensation ring.
 *
 *  R25 sitting 3 rules 2 and 4. `prepare` allocates, so it is called from
 *  `prepareToPlay` and nowhere else; the audio thread reads `capacity()` and asks
 *  for a delay that fits. Before this milestone `prepare` was called from the
 *  render path on every block, and `size` was a fixed 65536 that `prepare` never
 *  updated -- so a buffer grown past 65536 samples was still indexed modulo
 *  65536, and the delay above that point was simply wrong. */
struct TrackPdcDelayLine {
    std::vector<float> bufferL;
    std::vector<float> bufferR;
    size_t writePos{0};
    /** Always equal to the allocated length. Rule 4: it is set by `prepare`, not
        declared once and left behind. */
    size_t size{0};

    /** MESSAGE THREAD ONLY -- this allocates.
     *  @param maxDelaySamples the largest delay this line will be asked for.
     *  Side effect: reallocates and zeroes both buffers when the size changes,
     *  and updates `size` to what was actually allocated. */
    void prepare(size_t maxDelaySamples) {
        size_t needed = std::max<size_t>(maxDelaySamples + 8192, 65536);
        if (bufferL.size() != needed) {
            bufferL.assign(needed, 0.0f);
            bufferR.assign(needed, 0.0f);
            writePos = 0;
        }
        size = bufferL.size();
    }

    /** The longest delay this line can serve, in samples. Zero until prepared.
        SAFE ON THE AUDIO THREAD. */
    size_t capacity() const { return size; }

    /** SAFE ON THE AUDIO THREAD. `delaySamples` must be less than `capacity()`;
        the caller clamps it, because a line that quietly shortens a delay is a
        track that quietly plays early. */
    void process(juce::AudioBuffer<float>& buffer, int numSamples, int delaySamples) {
        if (delaySamples <= 0 || size == 0 || static_cast<size_t>(delaySamples) >= size) return;
        int numCh = buffer.getNumChannels();
        if (numCh <= 0) return;
        float* left = buffer.getWritePointer(0);
        float* right = numCh > 1 ? buffer.getWritePointer(1) : nullptr;
        for (int i = 0; i < numSamples; ++i) {
            float inL = left[i];
            float inR = right ? right[i] : inL;
            size_t readPos = (writePos + size - static_cast<size_t>(delaySamples)) % size;
            left[i] = bufferL[readPos];
            if (right) right[i] = bufferR[readPos];
            bufferL[writePos] = inL;
            bufferR[writePos] = inR;
            writePos = (writePos + 1) % size;
        }
    }

    void reset() {
        std::fill(bufferL.begin(), bufferL.end(), 0.0f);
        std::fill(bufferR.begin(), bufferR.end(), 0.0f);
        writePos = 0;
    }
};

/** Wrap a circular-buffer read position into [0, length).

    R20 s2: this replaces five `while (readPos < 0) readPos += length;` loops.
    Every one of them ran forever when `length` was 0, which is exactly what an
    unprepared DSP object has -- and an unprepared Modulation Delay froze the
    audio thread permanently the first time anyone added one from the menu.
    CONVENTIONS forbids allocation, locks, file I/O and logging on the audio
    thread; it should not also have to forbid infinite loops, so the shape that
    can loop is gone. Arithmetic cannot. */
inline float wrapReadPosition(float readPos, int length) {
    if (length <= 0) return 0.0f;
    float len = static_cast<float>(length);
    float wrapped = std::fmod(readPos, len);
    return (wrapped < 0.0f) ? wrapped + len : wrapped;
}

class SimpleDelay {
public:
    void prepare(double sampleRate, int maxDelayMs = 2000) {
        mSampleRate = sampleRate;
        int maxSamples = static_cast<int>(sampleRate * (maxDelayMs / 1000.0) + 100);
        mBuffer.setSize(2, maxSamples);
        reset();
    }
    void reset() {
        mBuffer.clear();
        mWritePos = 0;
        mSmoothedDelaySamples = -1.0f;
    }
    void process(const juce::dsp::ProcessContextReplacing<float>& context, float delayMs, float feedback, float mix) {
        auto& block = context.getOutputBlock();
        int numChannels = static_cast<int>(block.getNumChannels());
        int numSamples = static_cast<int>(block.getNumSamples());
        int bufLen = mBuffer.getNumSamples();
        if (bufLen == 0 || mSampleRate <= 0.0 || numChannels == 0 || numSamples == 0) return;
        float targetDelay = std::clamp(static_cast<float>(delayMs * 0.001 * mSampleRate), 1.0f, static_cast<float>(bufLen - 2));
        if (mSmoothedDelaySamples < 0.0f) mSmoothedDelaySamples = targetDelay;
        float smoothCoeff = std::exp(-1.0f / static_cast<float>(0.015 * mSampleRate));
        feedback = std::clamp(feedback, 0.0f, 0.95f);
        mix = std::clamp(mix, 0.0f, 1.0f);
        for (int i = 0; i < numSamples; ++i) {
            mSmoothedDelaySamples = smoothCoeff * mSmoothedDelaySamples + (1.0f - smoothCoeff) * targetDelay;
            float readPos = wrapReadPosition(static_cast<float>(mWritePos) - mSmoothedDelaySamples, bufLen);
            int idx0 = static_cast<int>(readPos) % bufLen, idx1 = (idx0 + 1) % bufLen;
            float frac = readPos - std::floor(readPos);
            for (int ch = 0; ch < std::min(numChannels, 2); ++ch) {
                float* bufPtr = mBuffer.getWritePointer(ch);
                float delayedSample = bufPtr[idx0] + frac * (bufPtr[idx1] - bufPtr[idx0]);
                float inSample = block.getSample(ch, i);
                bufPtr[mWritePos] = inSample + delayedSample * feedback;
                block.setSample(ch, i, inSample * (1.0f - mix) + delayedSample * mix);
            }
            mWritePos = (mWritePos + 1) % bufLen;
        }
    }
private:
    double mSampleRate{44100.0};
    juce::AudioBuffer<float> mBuffer;
    int mWritePos{0};
    float mSmoothedDelaySamples{-1.0f};
};

class SimpleChorus {
public:
    void prepare(double sampleRate) {
        mSampleRate = sampleRate;
        int maxSamples = static_cast<int>(sampleRate * 0.05 + 100);
        mBuffer.setSize(2, maxSamples);
        mBuffer.clear();
        mWritePos = 0;
        mPhase = 0.0f;
    }
    void reset() {
        mBuffer.clear();
        mWritePos = 0;
        mPhase = 0.0f;
    }
    void process(const juce::dsp::ProcessContextReplacing<float>& context, float rateHz, float depthMs, float mix) {
        auto& block = context.getOutputBlock();
        int numChannels = static_cast<int>(block.getNumChannels());
        int numSamples = static_cast<int>(block.getNumSamples());
        int bufLen = mBuffer.getNumSamples();
        if (bufLen == 0 || mSampleRate <= 0.0 || numChannels == 0 || numSamples == 0) return;

        float phaseInc = static_cast<float>(2.0 * juce::MathConstants<double>::pi * rateHz / mSampleRate);
        float baseDelaySamples = static_cast<float>(10.0 * 0.001 * mSampleRate);
        float depthSamples = static_cast<float>(depthMs * 0.001 * mSampleRate);
        mix = std::clamp(mix, 0.0f, 1.0f);

        for (int i = 0; i < numSamples; ++i) {
            float mod = std::sin(mPhase);
            float delaySamples = baseDelaySamples + depthSamples * mod;
            delaySamples = std::clamp(delaySamples, 1.0f, static_cast<float>(bufLen - 2));

            float readPos = wrapReadPosition(static_cast<float>(mWritePos) - delaySamples, bufLen);
            int idx0 = static_cast<int>(readPos) % bufLen;
            int idx1 = (idx0 + 1) % bufLen;
            float frac = readPos - std::floor(readPos);

            for (int ch = 0; ch < std::min(numChannels, 2); ++ch) {
                float* bufPtr = mBuffer.getWritePointer(ch);
                float delayedSample = bufPtr[idx0] + frac * (bufPtr[idx1] - bufPtr[idx0]);
                float inSample = block.getSample(ch, i);
                float outSample = inSample * (1.0f - mix) + delayedSample * mix;
                bufPtr[mWritePos] = inSample;
                block.setSample(ch, i, outSample);
            }
            mWritePos = (mWritePos + 1) % bufLen;
            mPhase += phaseInc;
            if (mPhase >= static_cast<float>(2.0 * juce::MathConstants<double>::pi)) {
                mPhase -= static_cast<float>(2.0 * juce::MathConstants<double>::pi);
            }
        }
    }
private:
    double mSampleRate{44100.0};
    juce::AudioBuffer<float> mBuffer;
    int mWritePos{0};
    float mPhase{0.0f};
};

class SimpleLimiter {
public:
    void prepare(double sampleRate) {
        mSampleRate = sampleRate;
        reset();
    }
    void reset() {
        mGain = 1.0f;
        mLastGainReductionDb = 0.0f;
    }
    void process(const juce::dsp::ProcessContextReplacing<float>& context, float ceilingDb, float releaseMs) {
        auto& block = context.getOutputBlock();
        int numChannels = static_cast<int>(block.getNumChannels());
        int numSamples = static_cast<int>(block.getNumSamples());
        if (numSamples == 0 || mSampleRate <= 0.0 || numChannels == 0) return;
        float ceilingLinear = std::pow(10.0f, ceilingDb / 20.0f);
        float releaseCoeff = std::exp(-1.0f / static_cast<float>(std::max(1.0f, releaseMs) * 0.001 * mSampleRate));
        float minGain = 1.0f;
        for (int i = 0; i < numSamples; ++i) {
            float maxAbs = 0.0f;
            for (int ch = 0; ch < numChannels; ++ch) maxAbs = std::max(maxAbs, std::abs(block.getSample(ch, i)));
            float targetGain = (maxAbs * mGain > ceilingLinear && maxAbs > 0.0f) ? (ceilingLinear / maxAbs) : 1.0f;
            mGain = (targetGain < mGain) ? targetGain : (releaseCoeff * mGain + (1.0f - releaseCoeff) * targetGain);
            minGain = std::min(minGain, mGain);
            for (int ch = 0; ch < numChannels; ++ch)
                block.setSample(ch, i, std::clamp(block.getSample(ch, i) * mGain, -ceilingLinear, ceilingLinear));
        }
        mLastGainReductionDb = (minGain < 0.999f) ? -juce::Decibels::gainToDecibels(std::max(1e-5f, minGain)) : 0.0f;
    }
    float lastGainReductionDb() const noexcept { return mLastGainReductionDb; }
private:
    double mSampleRate{44100.0};
    float mGain{1.0f};
    float mLastGainReductionDb{0.0f};
};

class SimpleNoiseGate {
public:
    void prepare(double sampleRate) {
        mSampleRate = sampleRate;
        reset();
    }
    void reset() { mEnvelope = 0.0f; mHoldCounter = 0; mLastGainReductionDb = 0.0f; }

    void process(juce::dsp::ProcessContextReplacing<float>& context, float thresholdDb, float releaseMs,
                 float attackMs = 1.0f, float holdMs = 0.0f, float rangeDb = -80.0f) {
        auto& block = context.getOutputBlock();
        int numChannels = static_cast<int>(block.getNumChannels());
        int numSamples = static_cast<int>(block.getNumSamples());
        if (numSamples == 0 || mSampleRate <= 0.0 || numChannels == 0) return;
        float threshLinear = juce::Decibels::decibelsToGain(thresholdDb);
        float floorGain = (rangeDb <= -79.9f) ? 0.0f : juce::Decibels::decibelsToGain(std::clamp(rangeDb, -80.0f, 0.0f));
        float attackCoeff = (attackMs <= 1.05f) ? 0.0f : std::exp(-1.0f / static_cast<float>(attackMs * 0.001 * mSampleRate));
        float releaseCoeff = std::exp(-1.0f / static_cast<float>(std::max(1.0f, releaseMs) * 0.001 * mSampleRate));
        int holdSamples = static_cast<int>(std::max(0.0f, holdMs) * 0.001 * mSampleRate);
        float minGain = 1.0f;
        for (int i = 0; i < numSamples; ++i) {
            float maxAbs = 0.0f;
            for (int ch = 0; ch < numChannels; ++ch) maxAbs = std::max(maxAbs, std::abs(block.getSample(ch, i)));
            if (maxAbs >= threshLinear) { mHoldCounter = holdSamples; mEnvelope = attackCoeff * mEnvelope + (1.0f - attackCoeff); }
            else if (mHoldCounter > 0) { --mHoldCounter; mEnvelope = attackCoeff * mEnvelope + (1.0f - attackCoeff); }
            else { mEnvelope *= releaseCoeff; }
            float env = (mEnvelope < 0.01f && floorGain == 0.0f) ? 0.0f : mEnvelope;
            float gain = floorGain + (1.0f - floorGain) * env;
            minGain = std::min(minGain, gain);
            for (int ch = 0; ch < numChannels; ++ch) block.setSample(ch, i, block.getSample(ch, i) * gain);
        }
        mLastGainReductionDb = (minGain < 0.999f) ? -juce::Decibels::gainToDecibels(std::max(1e-4f, minGain)) : 0.0f;
    }
    float lastGainReductionDb() const noexcept { return mLastGainReductionDb; }
private:
    double mSampleRate{44100.0};
    float mEnvelope{1.0f};
    int mHoldCounter{0};
    float mLastGainReductionDb{0.0f};
};

class SimpleDeEsser {
public:
    void prepare(double sampleRate) {
        mSampleRate = sampleRate;
        reset();
    }
    void reset() {
        mEnvelope = 0.0f;
        v0[0] = v0[1] = v1[0] = v1[1] = 0.0f;
        mLastGainReductionDb = 0.0f;
    }

    void process(juce::dsp::ProcessContextReplacing<float>& context, float freq, float thresholdDb, float amount) {
        auto& block = context.getOutputBlock();
        int numChannels = static_cast<int>(block.getNumChannels());
        int numSamples = static_cast<int>(block.getNumSamples());
        if (numSamples == 0 || mSampleRate <= 0.0 || numChannels == 0) return;
        float threshLinear = juce::Decibels::decibelsToGain(thresholdDb);
        float attCoeff = std::exp(-1.0f / (0.001f * static_cast<float>(mSampleRate)));
        float relCoeff = std::exp(-1.0f / (0.05f * static_cast<float>(mSampleRate)));
        float maxAtten = 1.0f - (std::clamp(amount, 0.0f, 100.0f) / 100.0f) * 0.85f;
        float w0 = static_cast<float>(2.0 * juce::MathConstants<double>::pi * std::clamp(freq, 2000.0f, static_cast<float>(mSampleRate * 0.45)) / mSampleRate);
        float alpha = std::sin(w0) / 2.0f, a0 = 1.0f + alpha;
        float b0 = alpha / a0, b2 = -alpha / a0, a1 = (-2.0f * std::cos(w0)) / a0, a2 = (1.0f - alpha) / a0;
        float minGain = 1.0f;
        for (int i = 0; i < numSamples; ++i) {
            float sHp = 0.0f;
            for (int ch = 0; ch < std::min(numChannels, 2); ++ch) {
                float in = block.getSample(ch, i), y = b0 * in + v0[ch];
                v0[ch] = -a1 * y + v1[ch]; v1[ch] = b2 * in - a2 * y;
                sHp = std::max(sHp, std::abs(y));
            }
            mEnvelope = (sHp > mEnvelope) ? (attCoeff * mEnvelope + (1.0f - attCoeff) * sHp) : (relCoeff * mEnvelope + (1.0f - relCoeff) * sHp);
            float gain = (mEnvelope > threshLinear) ? (maxAtten + (1.0f - maxAtten) * (threshLinear / mEnvelope)) : 1.0f;
            minGain = std::min(minGain, gain);
            for (int ch = 0; ch < numChannels; ++ch) block.setSample(ch, i, block.getSample(ch, i) * gain);
        }
        mLastGainReductionDb = (minGain < 0.999f) ? -juce::Decibels::gainToDecibels(std::max(1e-4f, minGain)) : 0.0f;
    }
    float lastGainReductionDb() const noexcept { return mLastGainReductionDb; }
private:
    double mSampleRate{44100.0};
    float mEnvelope{0.0f};
    float v0[2]{0}, v1[2]{0};
    float mLastGainReductionDb{0.0f};
};

class SimpleSaturation {
public:
    void prepare(double sampleRate) { mSampleRate = sampleRate; }
    void reset() {}

    void process(juce::dsp::ProcessContextReplacing<float>& context, float drive, float warmth, float mix) {
        auto& block = context.getOutputBlock();
        int numChannels = static_cast<int>(block.getNumChannels());
        int numSamples = static_cast<int>(block.getNumSamples());
        if (numSamples == 0 || numChannels == 0) return;

        drive = std::clamp(drive, 1.0f, 10.0f);
        mix = std::clamp(mix, 0.0f, 1.0f);
        float warmthGain = std::pow(10.0f, warmth / 20.0f);

        for (int i = 0; i < numSamples; ++i) {
            for (int ch = 0; ch < numChannels; ++ch) {
                float in = block.getSample(ch, i);
                float sat = std::tanh(in * drive * warmthGain) / std::sqrt(drive);
                float out = (1.0f - mix) * in + mix * sat;
                block.setSample(ch, i, out);
            }
        }
    }
private:
    double mSampleRate{44100.0};
};

class SimpleStereoWidth {
public:
    void prepare(double sampleRate) {}
    void reset() {}

    void process(juce::dsp::ProcessContextReplacing<float>& context, float widthPercent) {
        auto& block = context.getOutputBlock();
        int numChannels = static_cast<int>(block.getNumChannels());
        int numSamples = static_cast<int>(block.getNumSamples());
        if (numSamples == 0 || numChannels < 2) return;

        float widthScale = std::clamp(widthPercent, 0.0f, 200.0f) / 100.0f;

        for (int i = 0; i < numSamples; ++i) {
            float l = block.getSample(0, i);
            float r = block.getSample(1, i);

            float mid = (l + r) * 0.5f;
            float side = (l - r) * 0.5f * widthScale;

            block.setSample(0, i, mid + side);
            block.setSample(1, i, mid - side);
        }
    }
};

/**
 * A pitch shifter that does not click.
 *
 * WHY IT IS WRITTEN THIS WAY (F39c sitting 1, clause 3). The version this
 * replaces was ONE read pointer chasing the write pointer at a rate offset.
 * That offset has to be folded back into the window every time it runs off the
 * end, and at the fold the read jumped a whole window in a single sample step.
 * A jump in a waveform is an edge, and an edge is a click -- about twenty-one
 * of them a second at 44.1 kHz with a 2048-sample window.
 *
 * The fix is the standard one. Read the buffer TWICE, at two points half a
 * window apart, and cross-fade between them with a raised-cosine (Hann)
 * envelope. Hann has the property this needs: a Hann window and the same window
 * shifted by half its length add up to exactly 1.0 everywhere, so the two taps
 * always sum to unity gain and the level never pumps. And whichever tap is
 * folding at any moment is the one whose envelope is at zero, so its jump gets
 * multiplied by nothing. The click has nowhere to come out.
 *
 * Two other things this fixes while it is here, both recorded in the sitting
 * notes: the old read TRUNCATED its fractional read position, which is a
 * sample-rate-scale quantisation error on every sample, so the read is
 * interpolated now; and it read channel 0 and wrote that one value to every
 * channel, which silently collapsed a stereo signal to mono, so a Stereo Width
 * followed by a Pitch Shift threw the width away. Each channel keeps its own
 * delay line.
 *
 * Audio thread: process() allocates nothing and takes no lock. The delay lines
 * are sized once in prepare(), and the phase wrap is fmod rather than a loop so
 * that no parameter value can make it spin.
 */
class SimplePitchShift {
public:
    void prepare(double sampleRate) {
        mSampleRate = sampleRate;
        for (auto& buf : mBuffers) buf.assign(static_cast<size_t>(kBufferSize), 0.0f);
        reset();
    }
    void reset() {
        for (auto& buf : mBuffers) std::fill(buf.begin(), buf.end(), 0.0f);
        mWriteIdx = 0;
        mPhase = 0.0f;
    }

    void process(juce::dsp::ProcessContextReplacing<float>& context, float semitones, float cents) {
        auto& block = context.getOutputBlock();
        int numChannels = static_cast<int>(block.getNumChannels());
        int numSamples = static_cast<int>(block.getNumSamples());
        if (numSamples == 0 || numChannels == 0 || mBuffers[0].empty()) return;

        // Clamped to what the editor actually offers (EffectMetadata's
        // pitchShiftParams: +/-12 semitones and +/-100 cents). A value from
        // outside that range is a caller's bug, and letting it through would
        // only make the read offsets meaningless.
        float totalSemitones = std::clamp(semitones + cents / 100.0f, -13.0f, 13.0f);
        // Below a hundredth of a semitone there is nothing to shift, and letting
        // the signal past untouched is both right and free.
        if (std::abs(totalSemitones) < 0.01f) return;

        const float shiftRatio = std::pow(2.0f, totalSemitones / 12.0f);
        const int usable = std::min(numChannels, kMaxChannels);

        for (int i = 0; i < numSamples; ++i) {
            for (int ch = 0; ch < usable; ++ch) {
                mBuffers[static_cast<size_t>(ch)][static_cast<size_t>(mWriteIdx)] = block.getSample(ch, i);
            }

            const float gainA = hannGain(mPhase);
            // The second tap sits half a window away, where Hann is exactly the
            // first tap's complement -- so this is 1 - gainA, not a second cosine.
            const float gainB = 1.0f - gainA;
            const float offsetB = wrapPhase(mPhase + 0.5f * static_cast<float>(kWindowSize));

            for (int ch = 0; ch < usable; ++ch) {
                float out = gainA * readTap(ch, mPhase) + gainB * readTap(ch, offsetB);
                block.setSample(ch, i, out);
            }

            mWriteIdx = (mWriteIdx + 1) % kBufferSize;
            mPhase = wrapPhase(mPhase + (1.0f - shiftRatio));
        }
    }
private:
    static constexpr int kBufferSize = 8192;
    static constexpr int kWindowSize = 2048;
    static constexpr int kMaxChannels = 2;

    /** Zero at both ends of the window, one in the middle. */
    static float hannGain(float phase) {
        return 0.5f - 0.5f * std::cos(2.0f * juce::MathConstants<float>::pi
                                      * phase / static_cast<float>(kWindowSize));
    }

    /** Folds a read offset back into [0, kWindowSize) without looping. */
    static float wrapPhase(float phase) {
        const float window = static_cast<float>(kWindowSize);
        phase = std::fmod(phase, window);
        if (phase < 0.0f) phase += window;
        return phase;
    }

    /** One delay-line read `offset` samples behind the write head, interpolated. */
    float readTap(int channel, float offset) const {
        float pos = static_cast<float>(mWriteIdx) - offset;
        // offset is always under one window and the buffer is four windows long,
        // so a single fold is always enough to bring this back into range.
        if (pos < 0.0f) pos += static_cast<float>(kBufferSize);
        int i0 = static_cast<int>(pos) % kBufferSize;
        int i1 = (i0 + 1) % kBufferSize;
        float frac = pos - std::floor(pos);
        const auto& buf = mBuffers[static_cast<size_t>(channel)];
        return buf[static_cast<size_t>(i0)] * (1.0f - frac)
             + buf[static_cast<size_t>(i1)] * frac;
    }

    double mSampleRate{44100.0};
    std::array<std::vector<float>, kMaxChannels> mBuffers;
    int mWriteIdx{0};
    float mPhase{0.0f};
};

class SimpleModulationDelay {
public:
    void prepare(double sampleRate) {
        mSampleRate = sampleRate;
        int maxSamples = std::max(65536, static_cast<int>(sampleRate * 0.6) + 256);
        mBufferLeft.assign(static_cast<size_t>(maxSamples), 0.0f);
        mBufferRight.assign(static_cast<size_t>(maxSamples), 0.0f);
        reset();
    }
    void reset() {
        std::fill(mBufferLeft.begin(), mBufferLeft.end(), 0.0f);
        std::fill(mBufferRight.begin(), mBufferRight.end(), 0.0f);
        mWriteIdx = 0;
        mLfoPhase = 0.0f;
    }

    void process(juce::dsp::ProcessContextReplacing<float>& context, float delayMs, float rateHz, float depthMs, float feedback, float mix) {
        auto& block = context.getOutputBlock();
        int numChannels = static_cast<int>(block.getNumChannels());
        int numSamples = static_cast<int>(block.getNumSamples());
        if (numSamples == 0 || numChannels == 0 || mSampleRate <= 0.0) return;
        if (mBufferLeft.empty() || mBufferRight.empty()) return;
        int bufSize = static_cast<int>(mBufferLeft.size());
        float baseDelaySamples = delayMs * 0.001f * static_cast<float>(mSampleRate);
        float depthSamples = depthMs * 0.001f * static_cast<float>(mSampleRate);
        float lfoInc = static_cast<float>(2.0 * juce::MathConstants<double>::pi * rateHz / mSampleRate);
        feedback = std::clamp(feedback, 0.0f, 0.95f);
        mix = std::clamp(mix, 0.0f, 1.0f);
        for (int i = 0; i < numSamples; ++i) {
            float mod = std::sin(mLfoPhase) * depthSamples;
            mLfoPhase += lfoInc;
            if (mLfoPhase >= 2.0f * juce::MathConstants<float>::pi) mLfoPhase -= 2.0f * juce::MathConstants<float>::pi;
            float delayTotal = std::clamp(baseDelaySamples + mod, 1.0f, static_cast<float>(bufSize - 2));
            float readPos = wrapReadPosition(static_cast<float>(mWriteIdx) - delayTotal, bufSize);
            int idx0 = static_cast<int>(readPos) % bufSize, idx1 = (idx0 + 1) % bufSize;
            float frac = readPos - std::floor(readPos);
            float inL = block.getSample(0, i), inR = (numChannels > 1) ? block.getSample(1, i) : inL;
            float dL = mBufferLeft[idx0] + frac * (mBufferLeft[idx1] - mBufferLeft[idx0]);
            float dR = mBufferRight[idx0] + frac * (mBufferRight[idx1] - mBufferRight[idx0]);
            mBufferLeft[mWriteIdx] = inL + dL * feedback;
            mBufferRight[mWriteIdx] = inR + dR * feedback;
            mWriteIdx = (mWriteIdx + 1) % bufSize;
            block.setSample(0, i, (1.0f - mix) * inL + mix * dL);
            if (numChannels > 1) block.setSample(1, i, (1.0f - mix) * inR + mix * dR);
        }
    }
private:
    double mSampleRate{44100.0};
    std::vector<float> mBufferLeft;
    std::vector<float> mBufferRight;
    int mWriteIdx{0};
    float mLfoPhase{0.0f};
};

struct PedalboardParams {
    float overdriveEnable{0.0f};
    float overdriveDrive{3.0f};
    float overdriveTone{0.0f};
    float overdriveLevel{1.0f};

    float fuzzEnable{0.0f};
    float fuzzFuzz{5.0f};
    float fuzzTone{0.0f};
    float fuzzLevel{1.0f};

    float phaserEnable{0.0f};
    float phaserRate{1.0f};
    float phaserDepth{0.5f};
    float phaserFeedback{0.3f};

    float flangerEnable{0.0f};
    float flangerRate{0.5f};
    float flangerDepth{3.0f};
    float flangerFeedback{0.4f};

    float tremoloEnable{0.0f};
    float tremoloRate{4.0f};
    float tremoloDepth{0.5f};

    float autowahEnable{0.0f};
    float autowahSens{0.5f};
    float autowahFreq{1000.0f};

    float gateEnable{0.0f};
    float gateThreshold{-45.0f};
    float gateRelease{100.0f};
};

class AmpSimulator {
public:
    void prepare(double sampleRate) {
        mSampleRate = sampleRate;
        if (mVoice) mVoice->prepare(sampleRate);
        reset();
    }

    /** F70: makes the guitar/bass voice (once, on the message thread, with the slot's other
        buffers). It lives on the heap so 264 effect slots do not each carry it inside the
        engine object -- the engine's size is a budgeted stack cost (R27). */
    void prepareVoice(double sampleRate) {
        if (!mVoice) mVoice = std::make_unique<rig::GuitarAmpVoice>();
        mVoice->prepare(sampleRate);
    }

    void reset() {
        if (mVoice) mVoice->reset();
        for (int ch = 0; ch < 2; ++ch) {
            vBass[ch][0] = vBass[ch][1] = 0.0f;
            vMid[ch][0] = vMid[ch][1] = 0.0f;
            vTreble[ch][0] = vTreble[ch][1] = 0.0f;
            vPresence[ch][0] = vPresence[ch][1] = 0.0f;
            vCabHp[ch][0] = vCabHp[ch][1] = 0.0f;
            vCabLp[ch][0] = vCabLp[ch][1] = 0.0f;
        }
    }

    // The filter recipes live in BiquadMath.h (F70); these names stay so older callers read the same.
    using Biquad = biquad::Coeffs;

    static inline float processBiquad(float x, const Biquad& c, float v[2]) {
        float y = c.b0 * x + v[0];
        v[0] = c.b1 * x - c.a1 * y + v[1];
        v[1] = c.b2 * x - c.a2 * y;
        return y;
    }

    void computeToneStack(float bassDb, float midDb, float trebleDb, float presenceDb) {
        if (mSampleRate <= 0.0) return;
        bBass = makeLowShelf(mSampleRate, 100.0f, bassDb);
        bMid = makePeaking(mSampleRate, 800.0f, 1.0f, midDb);
        bTreble = makeHighShelf(mSampleRate, 3200.0f, trebleDb);
        bPresence = makeHighShelf(mSampleRate, 6000.0f, presenceDb);
        bCabLp = makeLowPass(mSampleRate, 4500.0f, 0.707f);
        bCabHp = makeHighPass(mSampleRate, 80.0f, 0.707f);
    }

    void process(const juce::dsp::ProcessContextReplacing<float>& context,
                 float gain, float bass, float mid, float treble, float presence, float master, float cabSim) {
        auto& block = context.getOutputBlock();
        int numChannels = static_cast<int>(block.getNumChannels());
        int numSamples = static_cast<int>(block.getNumSamples());
        if (numSamples == 0 || mSampleRate <= 0.0 || numChannels == 0) return;

        gain = std::clamp(gain, 0.0f, 10.0f);
        bass = std::clamp(bass, -12.0f, 12.0f);
        mid = std::clamp(mid, -12.0f, 12.0f);
        treble = std::clamp(treble, -12.0f, 12.0f);
        presence = std::clamp(presence, -12.0f, 12.0f);
        master = std::clamp(master, 0.0f, 2.0f);

        computeToneStack(bass, mid, treble, presence);

        float driveFactor = 1.0f + gain * 2.5f;
        float normComp = 1.0f / std::sqrt(1.0f + gain * 2.0f);

        for (int i = 0; i < numSamples; ++i) {
            for (int ch = 0; ch < std::min(numChannels, 2); ++ch) {
                float in = block.getSample(ch, i);
                
                float driven = in * driveFactor;
                float distorted;
                if (driven >= 0.0f) {
                    distorted = std::tanh(driven);
                } else {
                    distorted = std::tanh(driven * 1.2f) / 1.2f;
                }

                float s = processBiquad(distorted, bBass, vBass[ch]);
                s = processBiquad(s, bMid, vMid[ch]);
                s = processBiquad(s, bTreble, vTreble[ch]);
                s = processBiquad(s, bPresence, vPresence[ch]);

                if (cabSim > 0.5f) {
                    s = processBiquad(s, bCabHp, vCabHp[ch]);
                    s = processBiquad(s, bCabLp, vCabLp[ch]);
                }

                float out = s * master * normComp * 1.1f;
                block.setSample(ch, i, out);
            }
        }
    }

    /** F70: one of the guitar/bass voices (amp_model 1..6) with its cabinet; see GuitarAmp.h.
        The Classic amp above is untouched, so a song saved before F70 sounds as it did. */
    void processVoice(const juce::dsp::ProcessContextReplacing<float>& context, const rig::AmpSettings& settings) {
        auto& block = context.getOutputBlock();
        float* channels[2] = {nullptr, nullptr};
        const int numChannels = std::min(static_cast<int>(block.getNumChannels()), 2);
        for (int ch = 0; ch < numChannels; ++ch) channels[ch] = block.getChannelPointer(static_cast<size_t>(ch));
        // No voice yet = the slot's buffers were never prepared; leave the sound untouched.
        if (mVoice && numChannels > 0 && mSampleRate > 0.0)
            mVoice->process(channels, numChannels, static_cast<int>(block.getNumSamples()), settings);
    }

private:
    double mSampleRate{44100.0};
    std::unique_ptr<rig::GuitarAmpVoice> mVoice;
    Biquad bBass, bMid, bTreble, bPresence, bCabLp, bCabHp;
    float vBass[2][2]{{0}}, vMid[2][2]{{0}}, vTreble[2][2]{{0}}, vPresence[2][2]{{0}};
    float vCabLp[2][2]{{0}}, vCabHp[2][2]{{0}};

public:
    static Biquad makeLowPass(double sr, float freq, float Q) { return biquad::lowPass(sr, freq, Q); }
    static Biquad makeHighPass(double sr, float freq, float Q) { return biquad::highPass(sr, freq, Q); }
    static Biquad makePeaking(double sr, float freq, float Q, float gainDb) { return biquad::peaking(sr, freq, Q, gainDb); }
    static Biquad makeLowShelf(double sr, float freq, float gainDb) { return biquad::lowShelf(sr, freq, gainDb); }
    static Biquad makeHighShelf(double sr, float freq, float gainDb) { return biquad::highShelf(sr, freq, gainDb); }
};

/**
 * F69: 5-band parametric EQ (High-Pass, Low Shelf, Peaking, High Shelf, Low-Pass).
 * Uses zero-allocation RBJ biquad sections per channel so each of the 8 insert
 * slots on every track, bus, and Master bus can run its own independent EQ.
 */
class FiveBandEq {
public:
    void prepare(double sampleRate) {
        mSampleRate = (sampleRate > 0.0) ? sampleRate : 44100.0;
        reset();
    }

    void reset() {
        for (int b = 0; b < 5; ++b)
            for (int ch = 0; ch < 2; ++ch)
                mState[b][ch][0] = mState[b][ch][1] = 0.0f;
        mDirty = true;
    }

    void setParams(float hpFreq, float hpQ, float lowFreq, float lowGainDb,
                   float peakFreq, float peakQ, float peakGainDb,
                   float highFreq, float highGainDb, float lpFreq, float lpQ, double sr) {
        if (sr <= 0.0) sr = mSampleRate;
        const float nyq = static_cast<float>(sr * 0.49);
        hpFreq = std::clamp(hpFreq, 20.0f, std::min(1000.0f, nyq));
        hpQ = std::clamp(hpQ, 0.1f, 10.0f);
        lowFreq = std::clamp(lowFreq, 20.0f, std::min(1000.0f, nyq));
        lowGainDb = std::clamp(lowGainDb, -24.0f, 24.0f);
        peakFreq = std::clamp(peakFreq, 20.0f, std::min(20000.0f, nyq));
        peakQ = std::clamp(peakQ, 0.1f, 10.0f);
        peakGainDb = std::clamp(peakGainDb, -24.0f, 24.0f);
        highFreq = std::clamp(highFreq, 1000.0f, std::min(20000.0f, nyq));
        highGainDb = std::clamp(highGainDb, -24.0f, 24.0f);
        lpFreq = std::clamp(lpFreq, 1000.0f, std::min(20000.0f, nyq));
        lpQ = std::clamp(lpQ, 0.1f, 10.0f);
        if (!mDirty && sr == mSampleRate && hpFreq == mHpFreq && hpQ == mHpQ &&
            lowFreq == mLowFreq && lowGainDb == mLowGain && peakFreq == mPeakFreq &&
            peakQ == mPeakQ && peakGainDb == mPeakGain && highFreq == mHighFreq &&
            highGainDb == mHighGain && lpFreq == mLpFreq && lpQ == mLpQ) return;
        mSampleRate = sr; mHpFreq = hpFreq; mHpQ = hpQ; mLowFreq = lowFreq; mLowGain = lowGainDb;
        mPeakFreq = peakFreq; mPeakQ = peakQ; mPeakGain = peakGainDb;
        mHighFreq = highFreq; mHighGain = highGainDb; mLpFreq = lpFreq; mLpQ = lpQ;
        mDirty = false;
        rebuildCoefficients();
    }

    void process(juce::dsp::ProcessContextReplacing<float>& context) {
        auto& block = context.getOutputBlock();
        const int numCh = std::min(static_cast<int>(block.getNumChannels()), 2);
        const int numSamples = static_cast<int>(block.getNumSamples());
        for (int ch = 0; ch < numCh; ++ch) {
            float* ptr = block.getChannelPointer(static_cast<size_t>(ch));
            for (int i = 0; i < numSamples; ++i) {
                float s = AmpSimulator::processBiquad(ptr[i], mBands[0], mState[0][ch]);
                if (mUseLowShelf) s = AmpSimulator::processBiquad(s, mBands[1], mState[1][ch]);
                s = AmpSimulator::processBiquad(s, mBands[2], mState[2][ch]);
                if (mUseHighShelf) s = AmpSimulator::processBiquad(s, mBands[3], mState[3][ch]);
                if (mUseLp) s = AmpSimulator::processBiquad(s, mBands[4], mState[4][ch]);
                ptr[i] = s;
            }
        }
    }

private:
    void rebuildCoefficients() {
        mBands[0] = AmpSimulator::makeHighPass(mSampleRate, mHpFreq, mHpQ);
        mUseLowShelf = std::abs(mLowGain) > 1e-3f;
        mBands[1] = mUseLowShelf ? AmpSimulator::makeLowShelf(mSampleRate, mLowFreq, mLowGain) : AmpSimulator::Biquad{};
        mBands[2] = AmpSimulator::makePeaking(mSampleRate, mPeakFreq, mPeakQ, mPeakGain);
        mUseHighShelf = std::abs(mHighGain) > 1e-3f;
        mBands[3] = mUseHighShelf ? AmpSimulator::makeHighShelf(mSampleRate, mHighFreq, mHighGain) : AmpSimulator::Biquad{};
        mUseLp = (mLpFreq < 19999.0f) || (std::abs(mLpQ - 0.707f) > 1e-2f);
        mBands[4] = mUseLp ? AmpSimulator::makeLowPass(mSampleRate, mLpFreq, mLpQ) : AmpSimulator::Biquad{};
    }

    double mSampleRate{44100.0};
    AmpSimulator::Biquad mBands[5]{};
    float mState[5][2][2]{{{0.0f}}};
    float mHpFreq{20.0f}, mHpQ{0.707f}, mLowFreq{100.0f}, mLowGain{0.0f};
    float mPeakFreq{1000.0f}, mPeakQ{0.707f}, mPeakGain{0.0f};
    float mHighFreq{6000.0f}, mHighGain{0.0f}, mLpFreq{20000.0f}, mLpQ{0.707f};
    bool mUseLowShelf{false}, mUseHighShelf{false}, mUseLp{false}, mDirty{true};
};

class Pedalboard {
public:
    void prepare(double sampleRate) {
        mSampleRate = sampleRate;
        int maxDelaySamples = static_cast<int>(sampleRate * 0.02 + 100);
        mFlangerBuffer.setSize(2, maxDelaySamples);
        reset();
    }

    void reset() {
        mFlangerBuffer.clear();
        mFlangerWritePos = 0;
        mPhaserPhase = 0.0f;
        mFlangerPhase = 0.0f;
        mTremoloPhase = 0.0f;
        mGateEnvelope = 0.0f;
        mAutoWahEnvelope = 0.0f;
        for (int ch = 0; ch < 2; ++ch) {
            for (int stage = 0; stage < 4; ++stage) {
                mPhaserState[ch][stage] = 0.0f;
            }
            mAutoWahState[ch][0] = mAutoWahState[ch][1] = 0.0f;
            mOdToneState[ch].reset();
            mFuzzToneState[ch].reset();
            mPhaserLast[ch] = 0.0f;
        }
    }

    void process(const juce::dsp::ProcessContextReplacing<float>& context, const PedalboardParams& p) {
        auto& block = context.getOutputBlock();
        int numChannels = static_cast<int>(block.getNumChannels());
        int numSamples = static_cast<int>(block.getNumSamples());
        if (numSamples == 0 || mSampleRate <= 0.0 || numChannels == 0) return;

        float pi = static_cast<float>(juce::MathConstants<double>::pi);
        // F70: the two tone knobs were saved, shown and automated but read by nothing. Each is
        // now a tilt: a high shelf at 1.2 kHz (overdrive) / 1 kHz (fuzz), -12..+12 dB.
        const auto odTone = biquad::highShelf(mSampleRate, 1200.0f, std::clamp(p.overdriveTone, -12.0f, 12.0f));
        const auto fuzzTone = biquad::highShelf(mSampleRate, 1000.0f, std::clamp(p.fuzzTone, -12.0f, 12.0f));
        const float phaserFb = std::clamp(p.phaserFeedback, 0.0f, 0.95f);

        for (int i = 0; i < numSamples; ++i) {
            float maxSampleAbs = 0.0f;
            for (int ch = 0; ch < std::min(numChannels, 2); ++ch) {
                maxSampleAbs = std::max(maxSampleAbs, std::abs(block.getSample(ch, i)));
            }

            // 1. Noise Gate
            float gateGain = 1.0f;
            if (p.gateEnable > 0.5f) {
                float thresholdLinear = std::pow(10.0f, p.gateThreshold / 20.0f);
                float releaseCoeff = std::exp(-1.0f / static_cast<float>(mSampleRate * (std::max(1.0f, p.gateRelease) * 0.001)));
                if (maxSampleAbs > thresholdLinear) {
                    mGateEnvelope = 1.0f;
                } else {
                    mGateEnvelope = releaseCoeff * mGateEnvelope;
                }
                gateGain = mGateEnvelope;
            }

            // 2. Tremolo LFO
            float tremoloMod = 1.0f;
            if (p.tremoloEnable > 0.5f) {
                tremoloMod = 1.0f - p.tremoloDepth * 0.5f * (1.0f + std::sin(mTremoloPhase));
                mTremoloPhase += static_cast<float>(2.0 * pi * p.tremoloRate / mSampleRate);
                if (mTremoloPhase >= 2.0f * pi) mTremoloPhase -= 2.0f * pi;
            }

            // 3. Phaser LFO
            float phaserLfo = 0.5f + 0.5f * std::sin(mPhaserPhase);
            if (p.phaserEnable > 0.5f) {
                mPhaserPhase += static_cast<float>(2.0 * pi * p.phaserRate / mSampleRate);
                if (mPhaserPhase >= 2.0f * pi) mPhaserPhase -= 2.0f * pi;
            }

            // 4. Flanger LFO
            float flangerLfo = 0.5f + 0.5f * std::sin(mFlangerPhase);
            if (p.flangerEnable > 0.5f) {
                mFlangerPhase += static_cast<float>(2.0 * pi * p.flangerRate / mSampleRate);
                if (mFlangerPhase >= 2.0f * pi) mFlangerPhase -= 2.0f * pi;
            }

            // 5. Auto-Wah Envelope Follower
            if (p.autowahEnable > 0.5f) {
                float attackCoeff = 0.01f;
                mAutoWahEnvelope = (1.0f - attackCoeff) * mAutoWahEnvelope + attackCoeff * maxSampleAbs;
            }

            int flangerBufLen = mFlangerBuffer.getNumSamples();

            for (int ch = 0; ch < std::min(numChannels, 2); ++ch) {
                float s = block.getSample(ch, i);

                s *= gateGain;

                if (p.overdriveEnable > 0.5f) {
                    float drive = 1.0f + std::clamp(p.overdriveDrive, 0.0f, 10.0f) * 2.0f;
                    s = biquad::filterSample(std::tanh(s * drive), odTone, mOdToneState[ch]) * p.overdriveLevel;
                }

                if (p.fuzzEnable > 0.5f) {
                    float fuzzGain = 1.0f + std::clamp(p.fuzzFuzz, 0.0f, 10.0f) * 4.0f;
                    float clip = 0.6f;
                    s = biquad::filterSample(std::clamp(s * fuzzGain, -clip, clip) / clip, fuzzTone, mFuzzToneState[ch]) * p.fuzzLevel;
                }

                if (p.autowahEnable > 0.5f) {
                    float modFreq = std::clamp(p.autowahFreq + mAutoWahEnvelope * p.autowahSens * 3000.0f, 200.0f, 4000.0f);
                    float w0 = static_cast<float>(2.0 * pi * modFreq / mSampleRate);
                    float alpha = std::sin(w0) / 2.0f;
                    float b0 = alpha, a0 = 1.0f + alpha, a1 = -2.0f * std::cos(w0), a2 = 1.0f - alpha;
                    float y = (b0 / a0) * s + mAutoWahState[ch][0];
                    mAutoWahState[ch][0] = (-a1 / a0) * y + mAutoWahState[ch][1];
                    mAutoWahState[ch][1] = (-a2 / a0) * y;
                    s = y;
                }

                if (p.phaserEnable > 0.5f) {
                    float minFreq = 200.0f, maxFreq = 2000.0f;
                    float freq = minFreq + (maxFreq - minFreq) * (phaserLfo * p.phaserDepth);
                    float w0 = static_cast<float>(pi * freq / mSampleRate);
                    float a = (1.0f - std::tan(w0)) / (1.0f + std::tan(w0));
                    // F70: a phaser's notches come from adding the shifted copy to the dry sound. Before
                    // F70 only the all-pass copy came out, which a listener barely hears. Feedback
                    // (also unread before) sends the last stage back in -- deeper notches.
                    const float phaserDry = s;
                    s += phaserFb * mPhaserLast[ch];
                    for (int stage = 0; stage < 4; ++stage) {
                        float inStage = s;
                        float outStage = a * inStage + mPhaserState[ch][stage];
                        mPhaserState[ch][stage] = inStage - a * outStage;
                        s = outStage;
                    }
                    mPhaserLast[ch] = s;
                    s = 0.5f * (phaserDry + s);
                }

                if (p.flangerEnable > 0.5f && flangerBufLen > 0) {
                    float delayMs = 1.0f + p.flangerDepth * flangerLfo;
                    float delaySamples = static_cast<float>(delayMs * 0.001 * mSampleRate);
                    float readPos = wrapReadPosition(static_cast<float>(mFlangerWritePos) - delaySamples, flangerBufLen);
                    int idx0 = static_cast<int>(readPos) % flangerBufLen;
                    int idx1 = (idx0 + 1) % flangerBufLen;
                    float frac = readPos - std::floor(readPos);
                    float* bufPtr = mFlangerBuffer.getWritePointer(ch);
                    float delayedSample = bufPtr[idx0] + frac * (bufPtr[idx1] - bufPtr[idx0]);
                    bufPtr[mFlangerWritePos] = s + delayedSample * p.flangerFeedback;
                    s = s * 0.5f + delayedSample * 0.5f;
                }

                if (p.tremoloEnable > 0.5f) {
                    s *= tremoloMod;
                }

                block.setSample(ch, i, s);
            }

            if (flangerBufLen > 0) {
                mFlangerWritePos = (mFlangerWritePos + 1) % flangerBufLen;
            }
        }
    }

private:
    double mSampleRate{44100.0};
    juce::AudioBuffer<float> mFlangerBuffer;
    int mFlangerWritePos{0};
    float mPhaserPhase{0.0f};
    float mFlangerPhase{0.0f};
    float mTremoloPhase{0.0f};
    float mGateEnvelope{0.0f};
    float mAutoWahEnvelope{0.0f};
    float mPhaserState[2][4]{{0}};
    float mAutoWahState[2][2]{{0}};
    biquad::State mOdToneState[2]{};
    biquad::State mFuzzToneState[2]{};
    float mPhaserLast[2]{0.0f, 0.0f};
};

struct ProcessedInsert {
    std::string id;
    uint64_t idHash{0};
    EffectType type;
    std::map<std::string, float> parameters;
    juce::dsp::IIR::Coefficients<float>::Ptr hpCoefficients;
    juce::dsp::IIR::Coefficients<float>::Ptr peakCoefficients;

    float eqHpFreq{20.0f};
    float eqHpQ{0.707f};
    float eqLowFreq{100.0f};
    float eqLowGain{0.0f};
    float eqPeakFreq{1000.0f};
    float eqPeakQ{0.707f};
    float eqPeakGain{0.0f};
    float eqHighFreq{6000.0f};
    float eqHighGain{0.0f};
    float eqLpFreq{20000.0f};
    float eqLpQ{0.707f};
    
    float compThreshold{0.0f};
    float compRatio{2.0f};
    float compAttack{20.0f};
    float compRelease{250.0f};
    float compMakeupGain{0.0f};
    
    float reverbRoomSize{0.5f};
    float reverbDamping{0.5f};
    float reverbWetLevel{0.3f};
    float reverbDryLevel{0.7f};
    float reverbWidth{1.0f};

    float delayMs{200.0f};
    float delayFeedback{0.3f};
    float delayMix{0.33f};
    float delaySync{0.0f};
    float delaySyncBeats{1.0f};
    
    float chorusRate{1.5f};
    float chorusDepth{5.0f};
    float chorusMix{0.4f};
    
    float limiterCeiling{-0.1f};
    float limiterRelease{100.0f};

    float ampGain{3.0f};
    float ampBass{0.0f};
    float ampMid{0.0f};
    float ampTreble{0.0f};
    float ampPresence{0.0f};
    float ampMaster{1.0f};
    float ampCabSim{1.0f};
    // F70: 0 = Classic (every song saved before F70 -- no key means the old amp, exactly).
    float ampModel{0.0f};
    float ampCabModel{-1.0f};     // -1 = the voice's own cabinet
    float ampMic{0.0f};
    float ampInputGain{0.0f};

    PedalboardParams pedalParams;

    float gateThreshold{-45.0f};
    float gateAttack{1.0f};
    float gateHold{20.0f};
    float gateRelease{100.0f};
    float gateRange{-80.0f};

    float deesserFreq{6500.0f};
    float deesserThreshold{-20.0f};
    float deesserAmount{50.0f};

    float satDrive{3.0f};
    float satWarmth{0.0f};
    float satMix{1.0f};

    float stereoWidthPercent{100.0f};

    float pitchSemitones{0.0f};
    float pitchCents{0.0f};

    float modDelayMs{250.0f};
    float modDelayRate{1.0f};
    float modDelayDepth{3.0f};
    float modDelayFeedback{0.4f};
    float modDelayMix{0.33f};

    std::string sidechainTrackId;
    /** The meter index `sidechainTrackId` resolves to, filled in on the message
        thread when this snapshot is published (R25 s3 rule 2). -1 means no source,
        or a source track that does not exist. The audio thread reads this instead of
        walking the meter map, which the message thread mutates. */
    int sidechainMeterIndex{-1};
    bool isBypassed{false};
};

struct SidechainCompressor {
    float envelope{0.0f};
    float lastGainReductionDb{0.0f};

    void reset() { envelope = 0.0f; lastGainReductionDb = 0.0f; }

    /** Takes its sample rate per call, so there is nothing to store -- but it
        still has a prepare(), so TrackDsp::prepare can list every member it
        owns without an exception a reader has to remember. */
    void prepare(double /*sampleRate*/) { reset(); }

    void process(juce::dsp::AudioBlock<float>& targetBlock, const juce::AudioBuffer<float>* sidechainBuffer, int numSamples, double sampleRate, float thresholdDb, float ratio, float attackMs, float releaseMs, float makeupGainDb = 0.0f) {
        if (numSamples <= 0 || targetBlock.getNumChannels() == 0) return;
        float attackCoeff = std::exp(-1.0f / static_cast<float>(sampleRate * (std::max(0.1f, attackMs) * 0.001)));
        float releaseCoeff = std::exp(-1.0f / static_cast<float>(sampleRate * (std::max(0.1f, releaseMs) * 0.001)));
        float slope = 1.0f - (1.0f / std::max(1.0f, ratio));
        float makeupLinear = juce::Decibels::decibelsToGain(std::clamp(makeupGainDb, -12.0f, 24.0f));
        bool useSidechain = (sidechainBuffer != nullptr && sidechainBuffer->getNumChannels() > 0 && sidechainBuffer->getNumSamples() >= numSamples);
        float maxReductionDb = 0.0f;
        for (int i = 0; i < numSamples; ++i) {
            float detSample = 0.0f;
            if (useSidechain) {
                for (int ch = 0; ch < sidechainBuffer->getNumChannels(); ++ch) detSample = std::max(detSample, std::abs(sidechainBuffer->getSample(ch, i)));
            } else {
                for (size_t ch = 0; ch < targetBlock.getNumChannels(); ++ch) detSample = std::max(detSample, std::abs(targetBlock.getSample(ch, i)));
            }
            envelope = (detSample > envelope) ? (attackCoeff * envelope + (1.0f - attackCoeff) * detSample) : (releaseCoeff * envelope + (1.0f - releaseCoeff) * detSample);
            float envDb = juce::Decibels::gainToDecibels(std::max(1e-5f, envelope));
            float gainDb = (envDb > thresholdDb) ? ((thresholdDb - envDb) * slope) : 0.0f;
            maxReductionDb = std::max(maxReductionDb, -gainDb);
            float gainLinear = juce::Decibels::decibelsToGain(gainDb) * makeupLinear;
            for (size_t ch = 0; ch < targetBlock.getNumChannels(); ++ch) targetBlock.setSample(ch, i, targetBlock.getSample(ch, i) * gainLinear);
        }
        lastGainReductionDb = maxReductionDb;
    }
};

struct ProcessedAutomationLane {
    std::string parameterId;
    std::vector<AutomationPoint> points;
    
    // Preparsed info:
    bool isVolume{false};
    bool isPan{false};
    
    bool isInsert{false};
    int insertIndex{-1};
    std::string insertId;
    std::string insertParamName;
    
    bool isPlugin{false};
    std::string pluginId;
    int pluginParamIndex{-1};
};

inline ProcessedAutomationLane parseAutomationLane(const AutomationLane& lane) {
    ProcessedAutomationLane pl;
    pl.parameterId = lane.parameterId;
    pl.points = lane.points;
    
    if (lane.parameterId == "volume") {
        pl.isVolume = true;
    } else if (lane.parameterId == "pan") {
        pl.isPan = true;
    } else if (lane.parameterId.rfind("insert_", 0) == 0) { // starts with "insert_"
        pl.isInsert = true;
        std::string s = lane.parameterId.substr(7); // past "insert_"
        size_t nextUnderscore = s.find('_');
        if (nextUnderscore != std::string::npos) {
            try {
                pl.insertIndex = std::stoi(s.substr(0, nextUnderscore));
                pl.insertParamName = s.substr(nextUnderscore + 1);
            } catch (...) {
                pl.isInsert = false;
            }
        } else {
            pl.isInsert = false;
        }
    } else if (lane.parameterId.rfind("fx_", 0) == 0 || lane.parameterId.rfind("fx", 0) == 0) {
        size_t colonPos = lane.parameterId.find(':');
        if (colonPos != std::string::npos) {
            pl.isInsert = true;
            std::string fxId = lane.parameterId.substr(0, colonPos);
            pl.insertId = fxId;
            pl.insertParamName = lane.parameterId.substr(colonPos + 1);
            std::string numPart = fxId;
            if (numPart.rfind("fx_", 0) == 0) numPart = numPart.substr(3);
            else if (numPart.rfind("fx", 0) == 0) numPart = numPart.substr(2);
            try {
                int rawIdx = std::stoi(numPart);
                pl.insertIndex = (rawIdx > 0) ? (rawIdx - 1) : 0;
            } catch (...) {
                pl.insertIndex = 0;
            }
        }
    } else if (lane.parameterId.rfind("plugin_", 0) == 0) { // starts with "plugin_"
        pl.isPlugin = true;
        std::string s = lane.parameterId.substr(7); // past "plugin_"
        size_t lastUnderscore = s.rfind('_');
        if (lastUnderscore != std::string::npos) {
            try {
                pl.pluginId = s.substr(0, lastUnderscore);
                pl.pluginParamIndex = std::stoi(s.substr(lastUnderscore + 1));
            } catch (...) {
                pl.isPlugin = false;
            }
        } else {
            pl.isPlugin = false;
        }
    }
    return pl;
}

struct ProcessedAuxSend {
    std::string targetTrackId;
    float sendLevelDb{-100.0f};
    bool isPreFader{false};
    bool isBypassed{false};
};

struct ProcessedTrackInfo {
    std::string id;
    TrackType type{TrackType::Audio};
    bool isArmed{false};
    bool isMuted{false};
    bool isSoloed{false};
    float volumeDb{0.0f};
    float pan{0.0f};
    int meterIndex{0};
    std::vector<ProcessedInsert> inserts;
    
    float synthAttack{0.004f};
    float synthDecay{0.1f};
    float synthSustain{0.65f};
    float synthRelease{0.15f};
    int synthWaveShape{0};
    std::vector<ProcessedAutomationLane> automationLanes;
    int inputChannel{-1};

    std::string outputTrackId{""};
    std::vector<ProcessedAuxSend> sends;
    int vcaGroup{-1};
    TrackAutomationMode automationMode{TrackAutomationMode::Read};
    int inputChannelCount{1};   // F57 s1: 2 = stereo pair from inputChannel
    bool monitorInput{true};    // F57 s1: armed input heard through the output
    int midiChannel{0};         // F57 s1: 0 any, 1-16 only that MIDI channel
    float patchTrimGain{1.0f};  // F64: the patch's measured level, before the effects
    bool ownsSampledInstrument{false};   // F64: plays its own .sfz -> never a stand-in synth
    bool ownsHostedInstrument{false};   // F71: a missing/failed plugin must not fall back to a synth
    ArpeggiatorSettings arpeggiator;     // F67: live keys on an armed track are arpeggiated
};

struct ProcessedVcaGroup {
    int id{0};
    float volumeDb{0.0f};
    bool isMuted{false};
    bool isSoloed{false};
};

struct ProcessedTrackListState {
    std::vector<ProcessedTrackInfo> tracks;
    std::vector<ProcessedVcaGroup> vcaGroups;
};

/**
 * The master insert chain, already turned into the form the audio thread reads
 * (F39c sitting 1).
 *
 * WHY THIS EXISTS. The master chain used to be held as raw InsertEffect objects
 * behind a juce::CriticalSection, and the audio thread took that lock, COPIED
 * the vector, and then ran processInsertEffect over every entry -- which copies
 * a std::map of parameters per insert and allocates IIR coefficient objects for
 * an EQ. A lock and three kinds of heap allocation, on the audio thread, every
 * block, in violation of CONVENTIONS.md section 1. Every track has published a
 * pre-processed snapshot since long before this; the master now does the same,
 * through the same LockFreeSnapshotHandler. That is also what lets the master
 * and the track share one insert switch: they are handed the same kind of thing.
 */
struct ProcessedMasterInsertState {
    std::vector<ProcessedInsert> inserts;
    std::vector<ProcessedAutomationLane> automationLanes;
    // F68: the same chain and lanes dressed as a track, built on the message thread.
    // processMasterInserts used to build this per block, copying both vectors -- a heap
    // allocation on the audio thread every block the master had an effect.
    ProcessedTrackInfo asTrack;
};

/**
 * Which built-in effect of each type is live in one insert chain this block, and
 * where in the chain it sits (F39c sitting 1).
 *
 * There is one DSP object per type in a TrackDsp, so a chain carrying two
 * saturators can only run one of them -- the last one wins, which is what the
 * track path has always done. The index is kept because it selects the
 * automation lane ids for that slot, and because sitting 2 needs it for every
 * type, not only for the four that read lanes today.
 */
struct ActiveBuiltInInserts {
    const ProcessedInsert* compressor{nullptr};
    const ProcessedInsert* delay{nullptr};
    const ProcessedInsert* chorus{nullptr};
    const ProcessedInsert* limiter{nullptr};
    const ProcessedInsert* ampSim{nullptr};
    const ProcessedInsert* pedalboard{nullptr};
    const ProcessedInsert* gate{nullptr};
    const ProcessedInsert* deEsser{nullptr};
    const ProcessedInsert* saturation{nullptr};
    const ProcessedInsert* stereoWidth{nullptr};
    const ProcessedInsert* pitchShift{nullptr};
    const ProcessedInsert* modDelay{nullptr};

    int compressorIdx{-1};
    int delayIdx{-1};
    int chorusIdx{-1};
    int limiterIdx{-1};
    int ampSimIdx{-1};
    int pedalboardIdx{-1};
    int gateIdx{-1};
    int deEsserIdx{-1};
    int saturationIdx{-1};
    int stereoWidthIdx{-1};
    int pitchShiftIdx{-1};
    int modDelayIdx{-1};
};

struct HostedPlugin {
    char id[128]{0};
    juce::AudioPluginInstance* instance{nullptr};
    bool isInstrument{false};
    char automationPrefix[128]{0};
    std::atomic<bool> isFailed{false};
    std::atomic<bool> isBypassed{false};
    char name[128]{0};
    char pluginPath[256]{0};

    HostedPlugin() = default;
    HostedPlugin(const HostedPlugin& other) {
        std::memcpy(id, other.id, sizeof(id));
        instance = other.instance;
        isInstrument = other.isInstrument;
        std::memcpy(automationPrefix, other.automationPrefix, sizeof(automationPrefix));
        isFailed.store(other.isFailed.load());
        isBypassed.store(other.isBypassed.load());
        std::memcpy(name, other.name, sizeof(name));
        std::memcpy(pluginPath, other.pluginPath, sizeof(pluginPath));
    }
    HostedPlugin& operator=(const HostedPlugin& other) {
        if (this != &other) {
            std::memcpy(id, other.id, sizeof(id));
            instance = other.instance;
            isInstrument = other.isInstrument;
            std::memcpy(automationPrefix, other.automationPrefix, sizeof(automationPrefix));
            isFailed.store(other.isFailed.load());
            isBypassed.store(other.isBypassed.load());
            std::memcpy(name, other.name, sizeof(name));
            std::memcpy(pluginPath, other.pluginPath, sizeof(pluginPath));
        }
        return *this;
    }
};

struct BuiltInDspCache {
    float lastHpFreq{-1.0f};
    float lastHpQ{-1.0f};
    float lastPeakFreq{-1.0f};
    float lastPeakQ{-1.0f};
    float lastPeakGainDb{-999.0f};
    
    float lastThreshold{-999.0f};
    float lastRatio{-1.0f};
    float lastAttack{-1.0f};
    float lastRelease{-1.0f};
    
    float lastRoomSize{-1.0f};
    float lastDamping{-1.0f};
    float lastWetLevel{-1.0f};
    float lastDryLevel{-1.0f};
    float lastWidth{-1.0f};

    float lastDelayMs{-1.0f};
    float lastDelayFeedback{-1.0f};
    float lastDelayMix{-1.0f};

    float lastChorusRate{-1.0f};
    float lastChorusDepth{-1.0f};
    float lastChorusMix{-1.0f};

    float lastLimiterCeiling{-999.0f};
    float lastLimiterRelease{-1.0f};
    
    void reset() {
        lastHpFreq = -1.0f;
        lastHpQ = -1.0f;
        lastPeakFreq = -1.0f;
        lastPeakQ = -1.0f;
        lastPeakGainDb = -999.0f;
        
        lastThreshold = -999.0f;
        lastRatio = -1.0f;
        lastAttack = -1.0f;
        lastRelease = -1.0f;
        
        lastRoomSize = -1.0f;
        lastDamping = -1.0f;
        lastWetLevel = -1.0f;
        lastDryLevel = -1.0f;
        lastWidth = -1.0f;

        lastDelayMs = -1.0f;
        lastDelayFeedback = -1.0f;
        lastDelayMix = -1.0f;

        lastChorusRate = -1.0f;
        lastChorusDepth = -1.0f;
        lastChorusMix = -1.0f;

        lastLimiterCeiling = -999.0f;
        lastLimiterRelease = -1.0f;
    }
};

/**
 * F69: Per-slot DSP state so all 8 insert slots on a track, bus, or Master bus
 * process in true slot order (0..7) and multiple instances of the same effect
 * type never collide or drop earlier slots.
 */
struct SlotDsp {
    FiveBandEq eq;
    juce::dsp::Compressor<float> compressor;
    SidechainCompressor sidechainComp;
    juce::dsp::Reverb reverb;
    SimpleDelay delay;
    SimpleChorus chorus;
    SimpleLimiter limiter;
    AmpSimulator ampSim;
    Pedalboard pedalboard;
    SimpleNoiseGate gate;
    SimpleDeEsser deEsser;
    SimpleSaturation saturation;
    SimpleStereoWidth stereoWidth;
    SimplePitchShift pitchShift;
    SimpleModulationDelay modDelay;
    BuiltInDspCache dspCache;
    double preparedSampleRate{0.0};
    int preparedBlockSize{0};
    bool buffersPrepared{false};
    uint64_t boundIdHash{0};
    EffectType boundType{EffectType::EQ};

    void prepareZeroHeap(double sampleRate, int maxBlockSize) {
        juce::dsp::ProcessSpec spec{sampleRate, static_cast<juce::uint32>(maxBlockSize), 2};
        eq.prepare(sampleRate);
        compressor.prepare(spec);
        sidechainComp.prepare(sampleRate);
        limiter.prepare(sampleRate);
        ampSim.prepare(sampleRate);
        gate.prepare(sampleRate);
        deEsser.prepare(sampleRate);
        saturation.prepare(sampleRate);
        stereoWidth.prepare(sampleRate);
        dspCache.reset();
        preparedSampleRate = sampleRate;
        preparedBlockSize = maxBlockSize;
    }

    void prepareBuffers(double sampleRate, int maxBlockSize) {
        juce::dsp::ProcessSpec spec{sampleRate, static_cast<juce::uint32>(maxBlockSize), 2};
        reverb.prepare(spec);
        delay.prepare(sampleRate);
        chorus.prepare(sampleRate);
        pedalboard.prepare(sampleRate);
        ampSim.prepareVoice(sampleRate);   // F70
        pitchShift.prepare(sampleRate);
        modDelay.prepare(sampleRate);
        buffersPrepared = true;
    }

    void resetState() {
        eq.reset();
        compressor.reset();
        sidechainComp.reset();
        reverb.reset();
        delay.reset();
        chorus.reset();
        limiter.reset();
        ampSim.reset();
        pedalboard.reset();
        gate.reset();
        deEsser.reset();
        saturation.reset();
        stereoWidth.reset();
        pitchShift.reset();
        modDelay.reset();
        dspCache.reset();
    }

    void bindSlotIfChanged(uint64_t idHash, EffectType type) {
        if (boundIdHash != idHash || boundType != type) {
            resetState();
            boundIdHash = idHash;
            boundType = type;
        }
    }
};

struct TrackDsp {
    static constexpr int kMaxPluginsPerTrack = 8;
    SlotDsp slots[kMaxPluginsPerTrack];
    std::array<std::atomic<float>, kMaxPluginsPerTrack> slotGainReductionDb{};
    std::string trackId;
    bool isActive{false};
    
    HostedPlugin hostedPlugins[kMaxPluginsPerTrack];
    int numHostedPlugins{0};
    
    juce::AudioBuffer<float> pluginScratchBuffer;

    void ensureSlotPrepared(int slotIdx, double sampleRate, int maxBlockSize) {
        if (slotIdx < 0 || slotIdx >= kMaxPluginsPerTrack) return;
        auto& slot = slots[slotIdx];
        if (slot.preparedSampleRate != sampleRate || slot.preparedBlockSize < maxBlockSize)
            slot.prepareZeroHeap(sampleRate, maxBlockSize);
        if (!slot.buffersPrepared)
            slot.prepareBuffers(sampleRate, maxBlockSize);
    }

    /** `eagerFirstSlot`: also make slot 0's buffered effects now. The master strip
        asks for it (as every strip did before F73); a track strip does not, because
        updateTracks makes each insert slot's buffers before any track uses it, and 256
        strips' worth of two-second delay lines would be ~200 MB held for nothing. */
    void prepare(double sampleRate, int maxBlockSize, bool eagerFirstSlot = true) {
        for (int s = 0; s < kMaxPluginsPerTrack; ++s) {
            slots[s].prepareZeroHeap(sampleRate, maxBlockSize);
            if ((s == 0 && eagerFirstSlot) || slots[s].buffersPrepared)
                slots[s].prepareBuffers(sampleRate, maxBlockSize);
            slotGainReductionDb[static_cast<size_t>(s)].store(0.0f, std::memory_order_relaxed);
        }
        pluginScratchBuffer.setSize(32, maxBlockSize);
    }
};

struct TrackPlayCursor {
    int nextNoteIndex{-1};
    int nextNoteOffSearchIndex{0};
    int nextControllerIndex{-1};
};

class AudioEngine {
public:
    /** F73: the song file's own limit (ShadowState kMaxTracks), so the engine can never
        again play fewer tracks than a song may hold. Until F73 this was 32 and the 33rd
        add_track was refused. Every per-track array below that is bigger than a few
        bytes per strip lives on the heap, and a strip's buffers are made only when a
        track first uses it (ensureStripPrepared), so 256 costs memory per USED track. */
    static constexpr int kMaxTracks = 256;
    // Upper bound on output channels we preallocate the mix buffer for, so the
    // audio callback never grows mTrackBuffer for a surround/multi-out device
    // (defect R3). 8 covers 7.1; realistic desktop devices are 2.
    static constexpr int kMaxOutputChannels = 8;
    AudioEngine();
    ~AudioEngine();

    // --- Life cycle ---
    bool mIsOffline{false};
    // F68 s3: false only for a freeze render. A track can be louder than full scale
    // BEFORE its fader turns it down; the frozen file is 32-bit float and must keep
    // those peaks, or the frozen track plays a clipped copy. Set before rendering.
    bool mClampFinalOutput{true};
    static juce::File getAppDataDirectory();
    static int sweepOrphanPassFiles(const juce::File& directory, std::vector<std::string>* outRemovedPaths = nullptr);
    static int getMockPluginLastProcessChannels(std::string_view name);
    static void setMockPluginLastProcessChannels(std::string_view name, int channels);
    void prepareToPlay(double sampleRate, int samplesPerBlock);
    void releaseResources();
    
    // --- DSP Callback ---
    void processBlock(const juce::AudioBuffer<float>& inputBuffer, juce::AudioBuffer<float>& outputBuffer, juce::MidiBuffer& midiMessages);

    // --- Transport Control (Thread-safe) ---
    void setPlaying(bool play);
    /** R30 s2: the ONE place an audition (loop, voice, version, comparison) can sit. Message thread only. */
    PreviewOwner& previews() { return mPreviews; }
    bool isPlaying() const { return mIsPlaying.load(std::memory_order_relaxed); }

    void setRecording(bool record);
    bool isRecording() const { return mIsRecording.load(std::memory_order_relaxed); }
    /** F58: pass being captured, zero-based. Lock-free read for both surfaces. */
    int recordingPassIndex() const { return mCurrentRecordPassIndex.load(std::memory_order_relaxed); }
    bool popRecordingLimitHit() { return mRecordingLimitHit.exchange(false, std::memory_order_relaxed); }

    /** True once, when a punch recording has run past punch-out plus its
        post-roll and the transport has stopped itself.

        WHY A POPPED FLAG: the decision is made on the audio thread, which may
        not allocate, log, or touch the project -- so it sets one atomic and
        stops the transport, and the message thread's timer picks the fact up
        and does the commit. Same shape as `popRecordingLimitHit`. */
    bool popPunchPostRollComplete() { return mPunchPostRollComplete.exchange(false, std::memory_order_relaxed); }

    /** F57 s3: true once, when the audio device stopped while a take was
        recording (unplugged, switched off, or its settings changed). Recording
        has already been switched off so a returning device cannot write after a
        gap; the window's timer picks this up and completes the take, which is
        then labelled as cut short. Same shape as `popRecordingLimitHit`. */
    bool popTakeCutByDevice() { return mTakeCutByDevice.exchange(false, std::memory_order_acq_rel); }

    /** F57 s3: takes of the last Stop that kept NOTHING, each with why (the disk
        refused it from the start, the file could not be read back). Kept takes
        carry their own reason in RecordedAudioFile::interruption. Cleared by the
        next Stop. Message thread. */
    struct LostTake { std::string trackId; std::string why; };
    const std::vector<LostTake>& takeLossesFromLastStop() const { return mLastStopLosses; }

    void setBpm(double bpm);
    double getBpm() const { return mPendingBpm.load(std::memory_order_relaxed); }
    void setTempoMap(const TempoMap& map) { mTimeConverter.setTempoMap(map); }
    /** Read-only, so a caller can ask what tempo the TRANSPORT is on rather than
        what the document says. F32c s2: those two disagreeing is the whole class
        of defect this milestone is about, and until now nothing outside the
        engine could see the difference. Const, so the only way to change it
        stays syncProjectGlobalState. */
    const TimeConverter& getTimeConverter() const { return mTimeConverter; }
    void setTimeSignatureMap(const TimeSignatureMap& map) { mTimeConverter.setTimeSignatureMap(map); }

    float getInterpolatedAutomationValue(const std::vector<AutomationLane>& lanes, std::string_view parameterId, double beat, float defaultValue) const;
    static ProcessedInsert processInsertEffect(const InsertEffect& fx, double sr);


    void setPlayheadBeats(double beats);
    double getTransportSeconds() const { return mTransportSeconds.load(std::memory_order_relaxed); }
    double getPlayheadBeats() const { return mPlayheadBeats.load(std::memory_order_relaxed); }

    void setCycleRegion(double startBeat, double endBeat) {
        mCycleStartBeat.store(startBeat, std::memory_order_relaxed);
        mCycleEndBeat.store(endBeat, std::memory_order_relaxed);
        updateStreamCues(); // F53 s2: long files pre-read where the cycle wraps to
    }
    double getCycleStartBeat() const { return mCycleStartBeat.load(std::memory_order_relaxed); }
    double getCycleEndBeat() const { return mCycleEndBeat.load(std::memory_order_relaxed); }

    void setCycleEnabled(bool enabled) {
        mCycleEnabled.store(enabled, std::memory_order_relaxed);
        updateStreamCues();
    }
    bool isCycleEnabled() const { return mCycleEnabled.load(std::memory_order_relaxed); }

    void setProjectTranspose(int semitones) { mProjectTranspose.store(semitones, std::memory_order_relaxed); }
    int getProjectTranspose() const { return mProjectTranspose.load(std::memory_order_relaxed); }

    /** Push every project-global value into the engine.

        R20 s1: this is the ONLY path that installs the master insert chain, the
        tempo map, the time-signature map and the project transpose, so the live
        engine and every offline render must both call it. Before R20, offline
        renders set bpm and master volume by hand and inherited nothing else,
        which is why exported files did not sound like the song.

        The "monitor" half below -- reference track, metronome, count-in, cycle,
        dim and mono -- is what Sowily hears while he works, not what belongs in a
        file he exports. It is skipped when this engine is an offline renderer.
        The gate lives here, in the one sync path, rather than at each render
        entry point: a caller that has to remember to undo half of this call is
        exactly the second sync path R20 exists to delete. */
    void syncProjectGlobalState(const ProjectState& project) {
        // --- The song itself. Every engine gets this, live or offline. ---
        setBpm(project.bpm);
        setTempoMap(project.tempoMap);
        setTimeSignatureMap(project.timeSignatureMap);
        setProjectTranspose(project.projectTranspose);
        setMasterVolumeDb(project.masterVolumeDb);
        setMasterMuted(project.masterMuted);
        setOutputPair(project.masterOutputPair);
        updateMasterInserts(project.masterInserts, project.masterAutomationLanes);

        if (mIsOffline) {
            // A render is not a monitor. Silence the control-room objects
            // explicitly rather than relying on their defaults, because an
            // offline engine may be reused across renders.
            setMasterDimmed(false);
            setMasterMono(false);
            setReferenceTrackActive(false);
            setMetronomeEnabled(false);
            setCountInEnabled(false);
            setCycleEnabled(false);
            // F34c s1: an offline engine never records, and a punch window left
            // over from the live engine that was copied to build it would gate
            // nothing but could still be read by anything added later. Same
            // reason as the five lines above it.
            setPunchState(false, 0.0, 0.0, 0.0, 0.0);
            return;
        }

        // --- The control room. Live engine only. ---
        setMasterDimmed(project.masterDimmed);
        setMasterMono(project.masterMono);
        setReferenceTrackActive(project.referenceTrackActive);
        setReferenceTrackGainDb(project.referenceTrackGainDb);
        if (project.referenceTrackPath.empty()) {
            // F33c s3: this branch did not exist, so a sync over a project with
            // no reference left whatever had been loaded before still loaded --
            // and undoing an import gave back a project that says there is no
            // reference while the engine still holds the audio.
            if (!mLoadedReferencePath.empty()) clearReferenceTrack();
        } else {
            // R22 s1 rule 3: the stored reference is relative to the project
            // folder; it becomes a file on disk here, where the audio is needed.
            juce::File refFile = resolveAssetPath(project.referenceTrackPath, project);
            std::string resolved = refFile.getFullPathName().toStdString();
            // F33c s3: only when it is a DIFFERENT file. This sync now runs on
            // every undo, and re-reading the same reference off disk each time
            // is message-thread work nobody asked for (Rule 28).
            if (refFile.existsAsFile() && resolved != mLoadedReferencePath) {
                loadReferenceTrack(resolved);
            }
        }
        setMetronomeEnabled(project.metronomeEnabled);
        setCountInEnabled(project.countInEnabled);
        // F34c s1: punch is a global like the eighteen above it, and it travels
        // the same road. Before this line the record path's punch gate read a
        // flag nothing ever set.
        applyPunchState(project);
        setCycleRegion(project.loopStart, project.loopEnd);
        setCycleEnabled(project.loopActive);
    }

    void updateMasterInserts(const std::vector<InsertEffect>& inserts,
                             const std::vector<AutomationLane>& automationLanes = {});

    void setTestOscillatorFrequency(float hz);
    float getTestOscillatorFrequency() const { return mTestOscFrequency.load(std::memory_order_relaxed); }

    double getSampleRate() const { return mSampleRate.load(std::memory_order_relaxed); }
    double getFileSampleRate(const std::string& filePath) const;

    bool isAudioCallbackActive() const;
    int getBlockSize() const { return mBlockSize.load(std::memory_order_relaxed); }
    double getCpuLoad() const { return mCpuLoad.load(std::memory_order_relaxed); }

    struct EngineAuxSend {
        std::string targetTrackId;
        float sendLevelDb{-100.0f};
        bool isPreFader{false};
        bool isBypassed{false};
    };

    // --- Double-Buffered Track State ---
    struct EngineTrackInfo {
        std::string id;
        TrackType type{TrackType::Audio};
        bool isArmed{false};
        bool isMuted{false};
        bool isSoloed{false};
        float volumeDb{0.0f};
        float pan{0.0f};
        int meterIndex{0};
        std::vector<InsertEffect> inserts;
        
        float synthAttack{0.004f};
        float synthDecay{0.1f};
        float synthSustain{0.65f};
        float synthRelease{0.15f};
        int synthWaveShape{0};
        std::string drummerStyle;
        std::vector<AutomationLane> automationLanes;
        int inputChannel{-1};
        std::string sfzPath;

        std::string outputTrackId{""};
        std::vector<EngineAuxSend> sends;
        int vcaGroup{-1};
        TrackAutomationMode automationMode{TrackAutomationMode::Read};
        // F57 s1. Last, with defaults, so every brace-list above that stops
        // early still means "mono, monitoring on" -- the pre-F57 behaviour.
        int inputChannelCount{1};
        bool monitorInput{true};
        int midiChannel{0};
        float patchTrimDb{0.0f};   // F64: the patch's measured level trim
        // F65: the .sfz the song names when it could not be found (sfzPath is then
        // empty). The track is silent and named -- an empty sfzPath alone means
        // "no sampled instrument" and plays the synth, a stand-in for the missing kit.
        std::string unfoundSfzRef;
        ArpeggiatorSettings arpeggiator;   // F67: the track's arpeggiator (live keys)
        // F68 s3: the frozen render this track names is not on disk. The track then plays
        // LIVE from its instrument and effects (kept while frozen) and this names why.
        std::string missingFrozenRef;
    };
    struct EngineVcaGroup {
        int id{0};
        std::string name;
        float volumeDb{0.0f};
        bool isMuted{false};
        bool isSoloed{false};
    };
    struct EngineTrackListState {
        std::vector<EngineTrackInfo> tracks;
        std::vector<EngineVcaGroup> vcaGroups;
    };

    static int resolveInputChannel(int configuredInputChannel, int totalInputChannels);
    int getNumInputChannels() const;
    int64_t getTotalRecordedSamplesThisSession() const { return mTotalRecordedSamplesThisSession.load(std::memory_order_relaxed); }
    /** R30 s1: samples a take writer actually ACCEPTED this take (the longest
        armed track's count, not the sum). Zero during count-in, pre-roll and a
        punch's run-up, so the recording clock only runs once sound is being
        kept -- "the engine flag is on" is not the same claim. */
    int64_t getCapturedSamplesThisTake() const { return mCapturedSamplesThisTake.load(std::memory_order_relaxed); }
    uint64_t getDropoutCount() const;
    void resetDropoutCount();
    /** Cycle passes that started with no writer ready and therefore recorded
        nothing. R25 s2 rule 4: dropping a pass is bad, but creating a WAV file
        inside the audio callback is worse -- so the pass is dropped and counted
        here rather than hidden. */
    int getRecordPassUnderrunCount() const {
        return mRecordPassUnderrunCount.load(std::memory_order_relaxed);
    }
    /** Plugin crashes the audio thread reported and the message thread wrote out
        this session. R25 s3 rule 1: the audio thread only latches and posts, so
        this is the count of crashes that reached a log file and a quarantine. */
    int getPluginCrashReportCount() const {
        return mPluginCrashReportCount.load(std::memory_order_relaxed);
    }
    /** Audio-thread failure latch, also checked before an offline render can succeed. */
    bool hasPluginProcessingFailure() const { return mPluginProcessingFailure.load(std::memory_order_relaxed); }
    void setRecordPassIndexForTest(int passIdx) { mCurrentRecordPassIndex.store(passIdx, std::memory_order_relaxed); }
    /**
     * Publish the track list to the audio engine.
     *
     * R28 stage 7. This used to return false when a track's SFZ instrument could not
     * be loaded, even though the snapshot had already been published and the affected
     * track had been degraded to silent -- the engine WAS updated. Fourteen callers
     * read that false as "the operation failed" and refused or reverted, so one
     * missing sample file could discard a recorded take on an unrelated track. A
     * missing instrument is now a WARNING reported through outInstrumentWarnings,
     * and the return value is reserved for the engine genuinely not being updated.
     */
    bool updateTracks(const std::vector<EngineTrackInfo>& tracks, const std::vector<EngineVcaGroup>& vcaGroups = {}, std::string* outInstrumentWarnings = nullptr);
    /** F64: the instrument-load warnings of the last updateTracks, one per line ("" = none).
     *  Message thread only. An offline render reads it right after its own sync. */
    const std::string& getLastInstrumentWarnings() const { return mLastInstrumentWarnings; }
    int getOrCreateMeterIndex(const std::string& trackId);
    /** F73: makes strip `meterIndex`'s buffers (DSP slots' fixed state, bus, sidechain,
        delay-compensation line, plugin scratch) if no track has used it yet. Message
        thread only, BEFORE any snapshot naming the strip is published -- so the audio
        thread never meets an unmade strip and nothing it is using is ever remade.
        Returns false for an index outside 0..kMaxTracks-1. */
    bool ensureStripPrepared(int meterIndex);
    /** F73: how many strips have had their buffers made (for the resource report). */
    int getPreparedStripCount() const;
    /** F73: how many strips hold a loaded sampled instrument right now (resource report). */
    int getLoadedInstrumentCount() const;
    /** F73: bytes of the sampled instruments' recordings this engine's strips hold, each
        recording counted once however many strips share it. Message thread. */
    uint64_t heldInstrumentBytes() const;
    /** F73, tests: instruments let go of but not yet freed (a voice still holds them). */
    size_t getRetiredInstrumentCount() const {
        const juce::ScopedLock sl(mRetiredInstrumentsLock);
        return mRetiredInstruments.size();
    }
    /** F73, tests: the first recording a strip's instrument plays (null = none), so a test
        can see two strips sharing one decoded copy. Message thread. */
    const juce::AudioBuffer<float>* firstInstrumentBufferForTest(int meterIndex) const {
        if (meterIndex < 0 || meterIndex >= kMaxTracks) return nullptr;
        const auto* s = mTrackInstrumentSnapshots[meterIndex].load(std::memory_order_acquire);
        return s != nullptr && !s->sounds.empty() ? s->sounds.front().buffer.get() : nullptr;
    }
    float getTrackInputPeak(int meterIndex) const;
    /** F57 s1: how loud input channel `channel` (0-based) has been lately,
        0..1+, read straight from the sound card before monitoring, effects or
        faders -- so it shows a singer even with monitoring off. 0 for a channel
        the device does not have. Any thread (atomics). */
    float getInputChannelPeak(int channel) const;
    static constexpr int kMaxInputMeterChannels = 32;

    /** F57 s1: the names of the open audio device's input and output, told to
        the engine by whoever opened the device (the window), so the agent can
        read them too. `open` false = no device. MESSAGE/DEVICE THREADS ONLY --
        guarded by a mutex; the audio callback never reads these. */
    struct DeviceNames {
        bool open{false};
        std::string inputDeviceName;
        std::string outputDeviceName;
    };
    void setDeviceNames(const DeviceNames& names);
    DeviceNames getDeviceNames() const;
    /** F57 s1: everything RecordSetup needs from the sound card right now:
        device names, inputs on, rate, block and each input's level. Message
        thread. Side effects: none. */
    RecordDeviceFacts getRecordDeviceFacts() const;

    /** F57 s1 tuner. Which input (0-based) the tuner listens to; -1 = off, the
        default, so nothing is copied while no one is tuning. Any thread. */
    void setTunerInput(int channel) { mTunerInput.store(channel, std::memory_order_release); }
    int getTunerInput() const { return mTunerInput.load(std::memory_order_acquire); }
    /** A4 for naming notes, clamped to 400-480 Hz; shared by the window and the
        agent so both name the same note. A tuner setting, not a song edit. */
    void setTunerReferenceHz(double hz);
    double getTunerReferenceHz() const { return mTunerReferenceHz.load(std::memory_order_relaxed); }
    /** The ring the audio thread fills with the tuner's input. */
    const TunerTap& tunerTap() const { return mTunerTap; }

    /** F57 s1 MIDI routing. A live MIDI message travels to the audio thread in
        a MidiBuffer, which has no room for "which device". So the window asks
        for a ROUTE number (1-16) for each (device, channel) pair it sees and
        sends the message on that number as its channel; the engine looks the
        pair back up. Route 1 is the computer keyboard (Musical Typing and the
        on-screen keys: device -1, channel 1). Up to 15 hardware pairs are
        remembered; a 16th re-uses the oldest slot. Any non-audio thread. */
    int routeForMidiSource(int deviceIndex, int channel);
    /** AUDIO THREAD SAFE. The (device, channel) a route number stands for. */
    void midiSourceForRoute(int route, int& deviceIndex, int& channel) const;
    /** Does a MIDI track set to `trackDevice` (-1 = all devices) and
        `trackMidiChannel` (0 = any) hear a message from (device, channel)?
        The one rule live play, plugins and recording all use. */
    static bool midiTrackListens(int trackDevice, int trackMidiChannel, int deviceIndex, int channel) {
        const bool deviceOk = trackDevice == -1 || trackDevice == deviceIndex;
        const bool channelOk = trackMidiChannel <= 0 || trackMidiChannel == channel;
        return deviceOk && channelOk;
    }
    static constexpr int kComputerKeyboardRoute = 1;
    int getMeterIndexForTrack(std::string_view trackId) const;
    std::shared_ptr<juce::AudioBuffer<float>> getAudioBuffer(const std::string& filePath) const;

    struct EngineAudioRegion {
        std::string regionId;
        std::string trackId;
        std::string filePath;
        // Defaults matter: a region built field by field that skipped these read stack
        // garbage -- 0 by luck in Release, -9e61 in a Debug build (MSVC fills the stack
        // with 0xCC), so the same test stretched in one build and not in the other.
        double startBeat{0.0};
        double lengthBeats{0.0};
        double clipStartBeat{0.0};
        double loopOriginalBpm{0.0};
        float gain{1.0f};
        double fadeInBeats{0.0};
        double fadeOutBeats{0.0};
        bool loopEnabled{false};
        double loopLengthBeats{0.0};
        std::string loopBpmPolicy;
        int transposeSemitones{0};
        std::string crossfadeShape{"equal_power"};
        // F48 s1: the playing take's timing edits. syncSingleTrack assigns it BY NAME
        // after construction; an empty map means the region plays as recorded.
        TimingMap timingMap;
        bool reversed{false};
        bool timingShortWindow{false};
        bool fixedPitch{false};
        bool projectTransposeApplied{false};
        std::vector<std::pair<double, double>> pitchChanges; // output seconds, offset from initial pitch
        std::string songLoopOwner;
        double songLoopStartBeat{0}, songLoopLengthBeats{0}; // original envelope for prepared cycles
        TempoMap capturedTempoMap;
    };
    /** What one region's audio resolves to, worked out when the snapshot is
        published (R25 s3 rule 2). The audio thread used to answer this with three
        `std::map` lookups per region per track per block, keyed by file path. */
    struct ResolvedRegionAudio {
        /** Owned by the same snapshot's `fileBuffers`/`stretchedBuffers`, so it
            lives exactly as long as the snapshot does. Null means the region has no
            audio and is skipped. */
        const juce::AudioBuffer<float>* buffer{nullptr};
        /** The file's own sample rate, or 0 when unknown -- the renderer then uses
            the device rate, which is what the map lookup's miss did. */
        double fileSampleRate{0.0};
        bool hasStretched{false};
        /** F53 s2: set instead of `buffer` when the file is long and played through a
            read-ahead window. Owned by the same snapshot's `regionStreams`. */
        MediaStream* stream{nullptr};
    };

    struct EngineAudioState {
        std::vector<EngineAudioRegion> regions;
        /** One entry per element of `regions`, in the same order. */
        std::vector<ResolvedRegionAudio> resolvedRegions;
        std::map<std::string, std::shared_ptr<juce::AudioBuffer<float>>> fileBuffers;
        std::map<std::string, std::shared_ptr<juce::AudioBuffer<float>>> originalFileBuffers;
        std::map<std::string, std::shared_ptr<juce::AudioBuffer<float>>> stretchedBuffers;
        std::map<std::string, double> fileSampleRates;
        /** F53 s2: which version of each file on disk its decoded buffer came from
            (size + modified time). A file changed on disk at the same path -- by
            an editor outside Tocco, say -- is decoded again instead of playing
            the old audio. (Tocco's own writers use fresh names; freeze is UUID.) */
        std::map<std::string, std::string> fileRevisions;
        /** F53 s2: long files are not decoded whole. Each region that plays one has
            its own read-ahead window (regionId -> stream); the file itself is known
            by its length and a small waveform overview (path -> ...). */
        std::map<std::string, std::shared_ptr<MediaStream>> regionStreams;
        std::map<std::string, std::shared_ptr<const WaveformOverview>> overviews;
        std::map<std::string, int64_t> streamedLengths;
        /** F53 s4: regions whose finished tempo stretch waits on disk (regionId -> it).
            Each plays it through its own window in `regionStreams`. */
        std::map<std::string, std::shared_ptr<DiskRender>> diskStretches;
    };
    const EngineAudioState* getAudioState() const { return mAudioSnapshotHandler.getLatest(); }
    void updateAudioRegions(const std::vector<EngineAudioRegion>& regions);

    StretchStatus getRegionStretchStatus(const std::string& regionId) const;
    std::string getRegionStretchStatusMessage(const std::string& regionId, double currentBpm = 0.0) const;
    void setRegionStretchStatus(const std::string& regionId, StretchStatus status);
    void clearStretchCache();

    // --- F53: room for the song ----------------------------------------------
    /** What the engine holds: decoded files (counted once however many regions use
        them), the stretch/timing cache in bytes, and bytes that left the cache but
        are still pinned by a playing snapshot. Message thread; never the audio thread. */
    EngineMemoryCounters getMemoryCounters() const;
    /** The byte budget of the stretch/timing cache (default 256 MiB, the F53 envelope). */
    void setDerivedCacheBudgetBytes(uint64_t bytes);
    uint64_t getDerivedCacheBudgetBytes() const;
    /** Tests only: replace the "how much commit is free" question. Return empty to
        mean "unknown" -- an unknown figure never refuses a file. */
    void setCommitAvailableProbeForTesting(std::function<std::optional<uint64_t>()> probe);
    /** Why a file is not playing because loading it would have exhausted memory; "" if it is. */
    std::string getMediaRefusal(const std::string& filePath) const;

    // --- F53 s2: long audio is streamed ---------------------------------------
    /** A file whose whole decode would take at least this many bytes is played
        through read-ahead windows instead (default 64 MiB, about 2 min 55 s of
        48 kHz stereo). 0 streams every file that can be streamed. */
    void setStreamingThresholdBytes(uint64_t bytes);
    /** F73: whole decodes stop here -- a file that would take the song's decoded audio
        past this many bytes streams instead (when it can). Default: the budget,
        ResourceBudget::decodedMediaBytes (768 MiB). Tests set a small one. */
    void setDecodedBudgetBytes(uint64_t bytes) { mDecodedBudgetBytes = bytes; }
    /** Seconds of audio each window holds (default 4). Takes effect for windows
        opened after the call. */
    void setStreamWindowSeconds(double seconds);
    /** The threshold an engine starts with. OfflineRenderService makes its own
        engines, so a test that wants its export streamed sets this. */
    static void setStreamingThresholdForNewEngines(uint64_t bytes);
    static uint64_t getStreamingThresholdForNewEngines();
    /** The waveform summary of a streamed file, or null (decoded files draw from
        getAudioBuffer). Message thread. */
    std::shared_ptr<const WaveformOverview> getWaveformOverview(const std::string& filePath) const;
    /** Length in the file's own frames, decoded or streamed; -1 when not loaded. */
    int64_t getAudioFileLengthFrames(const std::string& filePath) const;
    /** The first "this file stopped reading" sentence among the playing streams,
        "" when none failed. An export checks this before calling itself done. */
    std::string getStreamFailure() const;
    /** Export only (offline engines): fill every streamed window for the block that
        starts at `startBeat`, waiting for the disk. Call before each processBlock.
        Never on the audio thread -- the audio path itself never reads a file. */
    void prepareStreamsForOfflineBlock(double startBeat, int numSamples);
    /** Tests only: false = no background reader; the test calls
        serviceMediaStreamsForTesting() to be the reader, between blocks. */
    void setMediaReadAheadThreadEnabledForTesting(bool enabled);
    /** Tests only: one look ahead (park far windows, wake near ones -- Q5), then run
        every current stream's reader until it has nothing to do. */
    size_t serviceMediaStreamsForTesting();
    /** Tests only: render one block of one track's regions exactly as the audio
        callback does, with no mixer after it. */
    void renderTrackRegionsForTesting(juce::AudioBuffer<float>& buffer, std::string_view trackId,
                                      double startBeat, int numSamples);
    /** The ONE resource report: process memory from Windows, the engine's counters,
        the budget, the device, dropouts. Options > Memory and Resources and the MCP
        tool get_resource_report both call this, so they cannot disagree. */
    ResourceReport buildResourceReport() const;
    /** Whoever owns the audio device says how to count its dropouts (JUCE's
        getXRunCount). Returns -1 when the device does not report them. */
    void setUnderrunProbe(std::function<int()> probe);
    /** F73: the window's device manager, so the agent's device tools and the report
        can read the device. Message thread only; null in headless/test engines. */
    void setDeviceManager(juce::AudioDeviceManager* manager) { mDeviceManager = manager; }
    juce::AudioDeviceManager* getDeviceManager() const { return mDeviceManager; }
    /** F73: how long the device callback took and how regularly it came (CallbackTiming.h). */
    CallbackTimingSnapshot getCallbackTiming() const { return mCallbackTiming.snapshot(); }
    void resetCallbackTiming() { mCallbackTiming.reset(); }

    // --- F48 s1: timing edits -------------------------------------------------
    /** Where a region's timing edit stands: None (no edits), Pending (being
        prepared on the JobQueue; the previous version keeps playing), Ready, or
        Failed (refused or broken; the take plays unedited). Message thread. */
    StretchStatus getRegionTimingStatus(const std::string& regionId) const;
    /** Main-thread readout shared by GUI and agent: requested preparation and
        the preview actually retained in the latest playback snapshot. */
    struct RegionPlaybackReadout {
        StretchStatus status{StretchStatus::None};
        std::string preview{"none"};
        std::string message;
    };
    RegionPlaybackReadout getRegionPlaybackReadout(const std::string& regionId, bool reverseRequested) const;
    /** The sentence for a person about that state; "" when there is nothing to say. */
    std::string getRegionTimingMessage(const std::string& regionId) const;
    /** Install every timing render that has finished since the last call, then
        republish the regions so a region whose CURRENT edit it is starts playing
        it. A render for an edit that has since changed is cached and never played.
        Message thread only. The live app is woken to call this automatically;
        a headless test calls it itself. Returns how many results were taken. */
    size_t installPreparedTimingRenders();
    /** F53 s4: prepare uncached tempo stretches as background jobs (see mStretchInBackground). */
    void setPrepareStretchesInBackground(bool yes) { mStretchInBackground = yes; }
    /** F53 s4: a finished tempo stretch at least this big is kept on disk and played
        through a window instead of held in memory (default 64 MiB, the streaming
        threshold). Looping regions and exports keep theirs in memory. */
    void setDiskRenderThresholdBytes(uint64_t bytes) { mDiskRenderThresholdBytes = bytes; }
    /** Timing renders queued or running, for tests and status surfaces. */
    size_t getTimingRendersInFlight() const;
    /** The prepared buffer the latest published snapshot plays for a region, or null
        when it plays its file directly. Read-only; lets a test SEE which version of
        an edit is sounding instead of trusting a status flag. Message thread. */
    std::shared_ptr<juce::AudioBuffer<float>> getRegionPreparedBuffer(const std::string& regionId) const;

    void renderRegionSamples(juce::AudioBuffer<float>& trackBuffer, const juce::AudioBuffer<float>& fileBuf, double ratio, long long regionStartSample, long long playheadSample, long long startBlock, long long endBlock, const EngineAudioRegion& region, double sr, double regionBpm, double startBeat, bool hasStretched = false);


    // --- Audio Recording Controls ---
    struct RecordingFileInfo {
        std::string filePath;
        int inputChannel;
        int channelCount{1};   // F57 s1: 2 writes inputChannel and inputChannel+1
    };
    struct RecordedAudioFile {
        std::string trackId;
        std::string filePath;
        double startBeat;
        double durationSeconds;
        int passIndex{0};
        /** F57 s2: loudest sample the take captured, 0..1; -1 = not measured.
            Lets the commit say "silent take" without reading the file back. */
        float peak{-1.0f};
        /** F57 s3: empty for a take that finished normally. Otherwise what cut it
            short, as a clause with the moment: "the disk stopped accepting the
            recording at 0:42 (disk full, or permission to the folder lost)". A
            take with this set is never reported as a complete recording. */
        std::string interruption;
    };

    struct RecordStartResult {
        bool success{false};
        std::string errorString;
        struct TrackResult {
            std::string trackId;
            std::string destPath;
            int inputChannel{-1};
            int writersCreated{0};
            int attemptedCount{0};
            bool success{false};
            std::string error;
        };
        std::vector<TrackResult> trackResults;
    };

    RecordStartResult startAudioRecording(const std::map<std::string, RecordingFileInfo>& recordingInfo, double startBeat);
    void stopAudioRecording(std::vector<RecordedAudioFile>& recordedFiles);

    void startMidiRecording();
    void stopMidiRecording(std::vector<RecordedMidiNote>& recordedNotes);
    void recordIncomingMidiMessage(const juce::MidiMessage& message, int deviceIndex = -1, double pitchOffsetCents = 0.0);

    const juce::KnownPluginList& getKnownPluginList() const { return mKnownPluginList; }
    const juce::AudioPluginFormatManager& getPluginFormatManager() const { return mPluginFormatManager; }
    static std::vector<std::string> loadQuarantineList();
    bool isPluginQuarantined(const std::string& pathOrIdentifier) const;
    static std::string getPluginHostingPolicyStatement();
    bool clearPluginQuarantine(const std::string& pathOrIdentifier);
    bool rescanPlugin(const std::string& pathOrIdentifier, std::string& outErrorMsg);
    std::vector<std::string> getQuarantinedPluginsList() const;

    // --- User-managed plugin folders -------------------------------------
    // A scan only looks in each format's standard system locations. These are
    // EXTRA folders the user nominated, so a plugin installed somewhere odd
    // (a portable build, a shared drive, a synth that never ran an installer)
    // can still be found. Persisted in app data as one path per line.
    static std::vector<std::string> loadPluginSearchFolders();
    std::vector<std::string> getPluginSearchFolders() const;
    // Returns false and fills outError when the folder is unusable; the caller
    // shows that sentence to the user rather than failing silently.
    bool addPluginSearchFolder(const std::string& path, std::string& outError);
    bool removePluginSearchFolder(const std::string& path);

    // --- User-excluded plugins -------------------------------------------
    // "I don't want this one." NOT quarantine: quarantine means the plugin
    // crashed us and Tocco decided; exclusion means the user decided. Both
    // cause a scan to skip the file, so they must read differently in the UI
    // or the user cannot tell which of the two happened to a given plugin.
    static std::vector<std::string> loadExcludedPlugins();
    std::vector<std::string> getExcludedPluginsList() const;
    bool isPluginExcluded(const std::string& pathOrIdentifier) const;
    bool excludePlugin(const std::string& pathOrIdentifier);
    bool unexcludePlugin(const std::string& pathOrIdentifier);

    bool validatePlugin(const std::string& name, const std::string& path, std::string& outErrorMsg) const;
    void writePluginError(const std::string& pluginName, const std::string& errorMessage);

    static int performSinglePluginScan(const juce::String& pluginPath, const juce::String& outputXmlPath);
    std::string getEngineStatusMessage() const;
    void setEngineStatusMessage(const std::string& msg);
    void clearEngineStatusMessage();

    void setDeviceLatency(int inputLatency, int outputLatency);
    int getInputLatency() const { return mInputLatency.load(std::memory_order_relaxed); }
    int getOutputLatency() const { return mOutputLatency.load(std::memory_order_relaxed); }

    void setMetronomeEnabled(bool enabled) { mMetronomeEnabled.store(enabled, std::memory_order_relaxed); }
    bool isMetronomeEnabled() const { return mMetronomeEnabled.load(std::memory_order_relaxed); }
    
    void setCountInEnabled(bool enabled) { mCountInEnabled.store(enabled, std::memory_order_relaxed); }
    bool isCountInEnabled() const { return mCountInEnabled.load(std::memory_order_relaxed); }

    /** Define the first beat that may be written and the beat where the count-in
        hands over to normal transport playback. Audio and MIDI read the same
        start boundary; the separate count-in end lets punch pre-roll sit between
        the clicks and punch-in. */
    void setRecordingTimeline(double recordStartBeat, double countInEndBeat) {
        mRecordingStartBeat.store(recordStartBeat, std::memory_order_relaxed);
        mRecordingEndBeat.store(recordStartBeat, std::memory_order_relaxed);
        mCountInEndBeat.store(countInEndBeat, std::memory_order_relaxed);
    }
    double getRecordingStartBeat() const { return mRecordingStartBeat.load(std::memory_order_relaxed); }
    /** Last Stop boundary, retained across a subsequent transport seek. */
    double getRecordingEndBeat() const { return mRecordingEndBeat.load(std::memory_order_relaxed); }
    double getCountInEndBeat() const { return mCountInEndBeat.load(std::memory_order_relaxed); }

    void setPunchState(bool enabled, double inBeat, double outBeat, double preRoll = 1.0, double postRoll = 1.0) {
        mPunchEnabled.store(enabled, std::memory_order_relaxed);
        mPunchInBeat.store(inBeat, std::memory_order_relaxed);
        mPunchOutBeat.store(outBeat, std::memory_order_relaxed);
        mPreRollBeats.store(preRoll, std::memory_order_relaxed);
        mPostRollBeats.store(postRoll, std::memory_order_relaxed);
    }
    /** Push the project's whole punch window at the engine.

        WHY THIS EXISTS: `setPunchState` had zero callers for the life of the
        project, so `mPunchEnabled` was false in every process that ever ran and
        the punch gate in `processAudioRecording` never executed once. Five
        numbers travel together -- on/off, the two bounds, the two rolls -- and
        the moment two call sites each push their own subset they can disagree
        about where the punch is. One function, called by
        `syncProjectGlobalState` and by the two commands that change punch
        (Rule 21). */
    void applyPunchState(const ProjectState& project) {
        setPunchState(project.punchEnabled, project.punchInBeat, project.punchOutBeat,
                      project.preRollBeats, project.postRollBeats);
    }

    bool isPunchEnabled() const { return mPunchEnabled.load(std::memory_order_relaxed); }
    double getPunchInBeat() const { return mPunchInBeat.load(std::memory_order_relaxed); }
    double getPunchOutBeat() const { return mPunchOutBeat.load(std::memory_order_relaxed); }
    double getPreRollBeats() const { return mPreRollBeats.load(std::memory_order_relaxed); }
    double getPostRollBeats() const { return mPostRollBeats.load(std::memory_order_relaxed); }

    void setCountInBars(int bars) { mCountInBars.store(bars, std::memory_order_relaxed); }
    int getCountInBars() const { return mCountInBars.load(std::memory_order_relaxed); }

    void setTimeSignature(int numerator, int denominator);
    int getTimeSignatureNumerator() const { return mTimeSignatureNumerator.load(std::memory_order_relaxed); }
    int getTimeSignatureDenominator() const { return mTimeSignatureDenominator.load(std::memory_order_relaxed); }

    void setManualLatencyOffsetMs(double ms) { mManualLatencyOffsetMs.store(ms, std::memory_order_relaxed); }
    double getManualLatencyOffsetMs() const { return mManualLatencyOffsetMs.load(std::memory_order_relaxed); }

    void setMasterVolumeDb(float db) { mMasterVolumeDb.store(db, std::memory_order_relaxed); }
    float getMasterVolumeDb() const { return mMasterVolumeDb.load(std::memory_order_relaxed); }
    void setMasterMuted(bool muted) { mMasterMuted.store(muted, std::memory_order_relaxed); }
    bool isMasterMuted() const { return mMasterMuted.load(std::memory_order_relaxed); }
    void setMasterDimmed(bool dimmed) { mMasterDimmed.store(dimmed, std::memory_order_relaxed); }
    bool isMasterDimmed() const { return mMasterDimmed.load(std::memory_order_relaxed); }
    /** F68 s2: while the musician holds a fader or pan control, its live value plays
        instead of the lane (message thread sets, audio thread reads; NaN = not held). */
    void setLiveFaderOverride(const std::string& trackId, const std::string& parameterId, float value);
    void clearLiveFaderOverrides();
    void setMasterMono(bool mono) { mMasterMono.store(mono, std::memory_order_relaxed); }
    bool isMasterMono() const { return mMasterMono.load(std::memory_order_relaxed); }
    void resetMasterClip() { mMasterClipped.store(false, std::memory_order_relaxed); }
    bool hasMasterClipped() const { return mMasterClipped.load(std::memory_order_relaxed); }
    /** Put the clip latch back after an undone Reset Clip (F33c s3 rule 1).
        Only the audio thread ever SETS this flag for real; this exists so undoing
        the reset restores a warning the user cleared, and is deliberately named
        so nobody mistakes it for a way to fake a clip. */
    void setMasterClippedForUndo(bool clipped) { mMasterClipped.store(clipped, std::memory_order_relaxed); }
    bool loadReferenceTrack(const std::string& filePath, std::string* outError = nullptr);
    /** Forget the loaded reference track (F33c s3 rule 1).
        Undoing an import has to leave the engine with no reference, not with the
        one the import loaded. Publishes an empty snapshot the same way a load
        publishes a full one, so the audio thread adopts it between blocks. */
    void clearReferenceTrack() {
        mReferenceSnapshotHandler.publish(new ReferenceTrackData());
        mReferenceTrackReadPosition.store(0.0, std::memory_order_relaxed);
        mLoadedReferencePath.clear();
    }
    /** The reference file currently held, or empty when there is none.
        MESSAGE THREAD ONLY -- it is written by loadReferenceTrack and read by
        syncProjectGlobalState, both of which run there. The audio thread reads
        the published snapshot and never this. */
    const std::string& getLoadedReferencePath() const { return mLoadedReferencePath; }
    void setReferenceTrackActive(bool active) { mReferenceTrackActive.store(active, std::memory_order_relaxed); }
    bool isReferenceTrackActive() const { return mReferenceTrackActive.load(std::memory_order_relaxed); }
    void setReferenceTrackGainDb(float gainDb) { mReferenceTrackGainDb.store(gainDb, std::memory_order_relaxed); }
    float getReferenceTrackGainDb() const { return mReferenceTrackGainDb.load(std::memory_order_relaxed); }
    /** The loaded reference track, or an empty buffer when there is none.
        MESSAGE THREAD: it reads the latest published snapshot rather than the one
        the audio thread is holding. */
    const juce::AudioBuffer<float>& getReferenceTrackBuffer() const {
        static const juce::AudioBuffer<float> noReferenceLoaded;
        const auto* reference = mReferenceSnapshotHandler.getLatest();
        return reference != nullptr ? reference->buffer : noReferenceLoaded;
    }
    bool matchReferenceTrackLoudness(ProjectState& project, double startBeat = 0.0, double endBeat = 16.0);
    float getMasterOutputPeakHoldL() const { return mMasterOutputPeakHoldL.load(std::memory_order_relaxed); }
    float getMasterOutputPeakHoldR() const { return mMasterOutputPeakHoldR.load(std::memory_order_relaxed); }
    void setOutputPair(int pairIndex) { mOutputPair.store(pairIndex, std::memory_order_relaxed); }
    int getOutputPair() const { return mOutputPair.load(std::memory_order_relaxed); }
    float getMasterOutputPeak() const { return mMasterOutputPeak.load(std::memory_order_relaxed); }
    float getMasterOutputPeakL() const { return mMasterOutputPeakL.load(std::memory_order_relaxed); }
    float getMasterOutputPeakR() const { return mMasterOutputPeakR.load(std::memory_order_relaxed); }

    /**
     * Live short-term loudness of the master output, BS.1770-4 K-weighted over
     * a 3 s window. Returns false when nothing has been measured yet, so the
     * readout can say "not measured" instead of printing a number that is not
     * one. Measured after the fader, so it moves when Sowily moves the fader.
     */
    bool getMasterShortTermLufs(float& outLufs) const noexcept { return mMasterLoudness.getShortTermLufs(outLufs); }
    void resetMasterShortTermLufs() noexcept { mMasterLoudness.reset(); }

    enum class CalibState {
        Idle,
        TriggerClick,
        WaitingForInput
    };

    void startLatencyCalibration();
    bool isCalibrating() const { return mCalibState.load(std::memory_order_relaxed) != CalibState::Idle; }
    int getCalibResultSamples() const { return mCalibInputSampleCounter.load(std::memory_order_relaxed); }

    // --- MIDI Playout State Mutation ---
    void updateMidiNotes(const std::vector<EngineMidiNote>& notes, const std::vector<EngineMidiControllerEvent>& controllers);
    bool isPitchActive(int pitch) const;

    // --- Synth Parameter Controls ---
    void setAttack(float a) { mAttack.store(a, std::memory_order_relaxed); }
    float getAttack() const { return mAttack.load(std::memory_order_relaxed); }
    void setDecay(float d) { mDecay.store(d, std::memory_order_relaxed); }
    float getDecay() const { return mDecay.load(std::memory_order_relaxed); }
    void setSustain(float s) { mSustain.store(s, std::memory_order_relaxed); }
    float getSustain() const { return mSustain.load(std::memory_order_relaxed); }
    void setRelease(float r) { mRelease.store(r, std::memory_order_relaxed); }
    float getRelease() const { return mRelease.load(std::memory_order_relaxed); }
    void setWaveShape(int ws) { mWaveShape.store(ws, std::memory_order_relaxed); }
    int getWaveShape() const { return mWaveShape.load(std::memory_order_relaxed); }

    // --- Sampled/SFZ Instrument Engine ---
    void initializeDefaultInstrument();
    bool loadSFZFile(const std::string& sfzFilePath);
    const std::vector<SampledInstrumentSound>& getCurrentInstrument() const;
    void swapTrackInstrumentSnapshot(int trackIndex, std::vector<SampledInstrumentSound> newSounds);
    bool loadSFZFileForTrack(int trackIndex, const std::string& sfzFilePath, std::string* outErrorMsg = nullptr);
    bool validateAndParseSFZ(const std::string& sfzFilePath, std::vector<SampledInstrumentSound>& outSounds, std::string& outErrorMsg);

    // --- VST3 Plugin Hosting & PDC ---
    std::unique_ptr<juce::AudioPluginInstance> createPluginInstance(const juce::PluginDescription& desc, juce::String& errorMsg);
    juce::AudioPluginInstance* getPluginInstance(const std::string& trackId, const std::string& pluginId) const;
    /** Message/owned-offline thread: capture vendor state and controls; missing slots retain saved data. */
    bool capturePluginState(const std::string& trackId, InsertEffect& effect, std::string& error);
    /** Capture into a caller-owned project copy before an atomic save. */
    bool capturePluginStates(ProjectState& project, std::string& error);
    int getTrackInsertLatencySamples(const std::string& trackId) const;
    int getMasterInsertLatencySamples() const;

    /**
     * The PDC delay for a track, read from published integers instead of walked
     * out of the message thread's containers. THE ONLY VERSION THE AUDIO THREAD
     * MAY CALL.
     *
     * R25 sitting 2, rules 1 and 2. `getTrackPdcDelaySamples(const std::string&)`
     * below resolves a track id by walking `mTrackMeterMap` -- a std::map the
     * message thread inserts into and erases from while `syncHostedPlugins` runs
     * -- and then walks `mMainTrackMirrors[].plugins`, a std::vector the same
     * function mutates. The audio thread called it once per track per block. That
     * is a red-black tree being rebalanced under a walk: a data race, and one no
     * tripwire can see, because a race is not an allocation.
     *
     * The caller already knows the meter index; it is right there in the
     * snapshot it is iterating. So this takes the index and reads three atomic
     * ints. No container, no string, no race.
     *
     * Returns 0 for an out-of-range index, which is the same answer the string
     * version gives for a track it cannot resolve.
     */
    int getTrackPdcDelaySamplesForMeter(int meterIndex) const;

    /** Recomputes the published latency integers from the plugin mirrors.
     *  MESSAGE THREAD ONLY, and after anything that can change a plugin's
     *  presence, bypass, failure or latency. Cheap: a walk of the mirrors, which
     *  the message thread owns. */
    void publishPdcLatencies();
    int getTotalLatencySamples(const std::string& trackId = "") const;
    int getGraphMaxLatencySamples() const;
    int getTrackPdcDelaySamples(const std::string& trackId) const;
    void startPluginScan();
    /** Cancel the isolated scan job; does not change the song or existing cache. */
    void cancelPluginScan();
    /** Message thread publication of completed scan results. */
    void pollPluginScan();
    std::string getPluginScanStatus() const {
        auto status = mScanStatus.load(std::memory_order_relaxed);
        if (status == ScanStatus::Scanning) return "scanning";
        if (status == ScanStatus::Completed) return "completed";
        return "idle";
    }
    void setScanStatus(const std::string& status) {
        if (status == "scanning") mScanStatus.store(ScanStatus::Scanning, std::memory_order_relaxed);
        else if (status == "completed") mScanStatus.store(ScanStatus::Completed, std::memory_order_relaxed);
        else mScanStatus.store(ScanStatus::Idle, std::memory_order_relaxed);
    }
    juce::Array<juce::var> getScannedPluginsVar() const;
    uint64_t getMirrorDesyncCount() const { return mMirrorDesyncCount.load(std::memory_order_relaxed); }
    void swapInstrumentSnapshot(std::vector<SampledInstrumentSound> newSounds);
    void setStopCallback(std::function<void()> stopFn) { mStopCallback = std::move(stopFn); }

    struct PluginAction {
        enum class Type { Add, Remove, SetParameter, ClearAll };
        Type type;
        int trackMeterIndex;
        int pluginIndex;
        char pluginId[128]{0};
        char automationPrefix[128]{0};
        juce::AudioPluginInstance* instance{nullptr};
        bool isInstrument{false};
        bool isBypassed{false};
        int parameterIndex{-1};
        float parameterValue{0.0f};
    };
    bool queuePluginAction(const PluginAction& action);
    bool syncHostedPlugins(const std::vector<EngineTrackInfo>& tracks);
    bool syncMasterHostedPlugins(const std::vector<InsertEffect>& inserts);
    bool isPluginMirrorLoaded(const std::string& trackId, const std::string& pluginId) const;
    void updatePluginAutomationParametersMessageThread(double beat);
    bool isPluginFailedForTrack(const std::string& trackId) const;
    void quarantinePlugin(const std::string& pathOrIdentifier);


public:
    void reclaimSnapshots();
    void clearVoices();
    /** F67: a MIDI device went away. Every live arpeggio lets go of its keys and stops
        sounding at the next block, so a chord held on a lost keyboard cannot hang. */
    void releaseLiveArpeggios() { mReleaseLiveArpsRequested.store(true, std::memory_order_release); }
    /** F67: blocks in which a live arpeggio had more notes than one block may hold. */
    int liveArpOverloadCount() const { return mLiveArpOverloads.load(std::memory_order_relaxed); }
    /** F67 test door: keys the live arpeggiator of a track (meter index) is holding.
        Read on the test's thread between blocks, never while a block runs. */
    int liveArpHeldCountForTest(int meterIndex) const {
        return (mLiveArps && meterIndex >= 0 && meterIndex < kMaxTracks) ? (*mLiveArps)[static_cast<size_t>(meterIndex)].heldCount() : 0;
    }
    /** Cleared by the destructor; queued reclaimSnapshots() calls check it first. */
    std::shared_ptr<std::atomic<bool>> mReclaimAlive{std::make_shared<std::atomic<bool>>(true)};
    bool triggerSampledNote(int trackIndex, int pitch, float velocity, int offset, float a, float d, float s, float r, double pitchOffsetCents = 0.0);
    void auditionVoice(const std::string& voiceId, int note = 60, float velocity = 0.8f);
    void triggerNoteOnForTest(int trackIndex, int pitch, float velocity, int offset) {
        triggerNoteOn(mTrackSnapshotHandler.get(), trackIndex, pitch, velocity, offset);
    }
    /** F79: live companion keyboard note-on/off on the message thread. */
    void triggerLiveNoteOn(int trackIndex, int pitch, float velocity) {
        triggerNoteOn(mTrackSnapshotHandler.get(), trackIndex, pitch, velocity, 0);
        for (auto& voice : mVoices) {
            if (voice.pitch == pitch && voice.trackIndex.load(std::memory_order_relaxed) == trackIndex && voice.amplitude < 0.01f) {
                voice.amplitude = std::max(0.05f, velocity * 0.5f);
            }
        }
    }
    void triggerLiveNoteOff(int trackIndex, int pitch, bool immediateSilence = false) {
        triggerNoteOff(mTrackSnapshotHandler.get(), trackIndex, pitch, 0);
        if (immediateSilence) {
            for (auto& voice : mVoices) {
                if (voice.pitch == pitch && (trackIndex < 0 || voice.trackIndex.load(std::memory_order_relaxed) == trackIndex)) {
                    voice.silenceNow();
                }
            }
        }
    }

    // Read-only inspectors used by the unit tests. Deliberately NOT behind
    // #ifdef TOCCO_TESTING: these are inline members, so a define that is set for
    // some translation units and not others would give AudioEngine two different
    // class definitions in one program -- an ODR violation. They add no behaviour
    // and expose no test scaffolding, so they are simply always present.
    /** F73: a strip a test reaches straight into is prepared first, as the first sync of a
        track would prepare it -- a test that skips the sync must not meet an unmade strip
        (the T9R A12-1 case crashed on an unallocated plugin scratch buffer). */
    TrackDsp& getTrackDspForTest(int meterIdx) { ensureStripPrepared(meterIdx); return mTrackDsp[meterIdx]; }
    const juce::AudioBuffer<float>& getBusBuffer(int meterIdx) const { return mBusBuffers[meterIdx]; }
    LockFreeSnapshotHandler<EngineMidiState>& getMidiSnapshotHandlerForTest() { return mMidiSnapshotHandler; }
    /** The track snapshot the audio thread is actually holding. A test that
        renders through renderSingleTrackForTest has to hand it the same
        ProcessedTrackInfo the callback would use; building one by hand instead
        would prove that the test's copy of the conversion works, not that
        syncEngineTracks carried the project into the engine. (F33c s2) */
    LockFreeSnapshotHandler<ProcessedTrackListState>& getTrackSnapshotHandlerForTest() { return mTrackSnapshotHandler; }
    void applyTrackDspForTest(TrackDsp& dsp, const ProcessedTrackInfo& track, juce::AudioBuffer<float>& buffer, int numSamples, double startBeat) {
        double sr = mSampleRate.load(std::memory_order_relaxed);
        if (sr <= 0.0) sr = 44100.0;
        for (size_t s = 0; s < track.inserts.size() && s < TrackDsp::kMaxPluginsPerTrack; ++s)
            dsp.ensureSlotPrepared(static_cast<int>(s), sr, std::max(2048, numSamples));
        juce::MidiBuffer dummyMidi;
        applyTrackDsp(dsp, track, buffer, numSamples, startBeat, dummyMidi);
    }
    /** F69: Live gain reduction in dB (>= 0) for a dynamics insert (Compressor, Limiter, Gate, DeEsser). */
    float getInsertGainReductionDb(const std::string& trackId, const std::string& insertId) const;
    void renderSingleTrackForTest(const ProcessedTrackInfo& track, const ProcessedTrackListState& tracksState, const juce::AudioBuffer<float>& inputBuffer, juce::AudioBuffer<float>& outputBuffer, double startBeat, int numSamples, juce::AudioBuffer<float>& trackBuffer, bool anySoloed = false) {
        // Render the strip, then send it through the fader as the mix would (F68 moved
        // the mixing out of renderSingleTrack into one fader stage).
        renderSingleTrack(track, tracksState, inputBuffer, outputBuffer, startBeat, numSamples, trackBuffer, anySoloed);
        const auto facts = mixFactsFor(track, tracksState);
        if (!facts.muted && (!anySoloed || facts.soloed))
            mixThroughFader(outputBuffer, trackBuffer, track, FaderTap{facts.vcaDb, true}, startBeat, numSamples);
    }
    int getTestMirrorPluginCount(int meterIdx) const {
        if (meterIdx < 0 || meterIdx >= 32) return 0;
        return static_cast<int>(mMainTrackMirrors[meterIdx].plugins.size());
    }
    int getVoiceTrackIndex(int voiceIdx) const {
        if (voiceIdx >= 0 && voiceIdx < 16) return mVoices[voiceIdx].trackIndex.load(std::memory_order_relaxed);
        return -1;
    }
    int getVoicePitch(int voiceIdx) const {
        if (voiceIdx >= 0 && voiceIdx < 16) return mVoices[voiceIdx].pitch;
        return -1;
    }

private:
    void renderTestOscillator(juce::AudioBuffer<float>& buffer, int numSamples);
    void processMidiNotes(const EngineMidiState* midiState, double startBeat, double endBeat, int numSamples);
    void silenceVoicesOfMissingTracks(const ProcessedTrackListState* tracksState);
    void renderAudioRegions(juce::AudioBuffer<float>& outputBuffer, double startBeat, int numSamples);
    void renderMetronomeClick(juce::AudioBuffer<float>& buffer, int numSamples, double startBeat, double endBeat);
    void triggerNoteOn(const ProcessedTrackListState* tracksState, int trackIndex, int pitch, float velocity, int offset, double pitchOffsetCents = 0.0);
    /** F64 stage 1: one region of a parsed .sfz -> a playable sound whose buffer is
     *  allocated; the decode itself is queued in `pending`. Message thread. */
    bool loadSFZRegion(const SfzRegionSpec& region, const std::string& defaultPath, const juce::File& parentDir,
                       SampledInstrumentSound& sound, SfzLoadReport& report, std::string& outErrorMsg,
                       size_t& accumulatedBytes, juce::AudioFormatManager& formatManager,
                       std::vector<PendingSfzDecode>& pending);
    bool readSFZSampleBuffer(const juce::File& sampleFile, SampledInstrumentSound& sound, std::string& outErrorMsg,
                             size_t& accumulatedBytes, juce::AudioFormatManager& formatManager,
                             std::vector<PendingSfzDecode>& pending);
    juce::File resolveSFZSampleFile(const std::string& sampleVal, const juce::File& parentDir);
    virtual std::unique_ptr<juce::AudioFormatReader> createSFZAudioReader(const juce::File& file, juce::AudioFormatManager& formatManager);

    /** The track's instrument, or the engine's default one. Audio thread safe. */
    InstrumentSnapshot* sampledSnapshotFor(int trackIndex) const;
    /** A repeatable [0,1) draw for lorand/hirand, from this instrument's own dice. Audio thread; no allocation. */
    static float nextRoundRobinDraw(InstrumentSnapshot& snapshot);
    /** Fills `out` with every recording a press (or, with `releasing`, a key
     *  release) of `pitch` should start. Advances the key's press count on a
     *  press. Audio thread; no allocation. Returns how many were found. */
    int matchSampledLayers(InstrumentSnapshot& snapshot, int pitch, float velocity, bool releasing,
                           const SampledInstrumentSound* (&out)[kMaxLayersPerNote]);
    /** Starts one recording on a free (or stolen) voice; false if none. */
    bool startSampledVoice(int trackIndex, int pitch, float velocity, int offset, float a, float d, float s, float r,
                           const SampledInstrumentSound& sound, InstrumentSnapshot* snapshot, double pitchOffsetCents);
    /** Plays the key-release recordings (trigger=release) for a key let go. */
    void triggerReleaseRecordings(int trackIndex, int pitch, float velocity, int offset,
                                  float attack, float release, double pitchOffsetCents);
    void triggerNoteOff(const ProcessedTrackListState* tracksState, int trackIndex, int pitch, int offset);
    /** Audio-thread controller semantics shared by live and scheduled native voices; no allocation. */
    void applyNativeController(int trackIndex, int type, int number, float value, int offset, float release);
    int stealVoice() const;
    void clearVoicesInternal();
    bool trackHasHostedInstrument(int meterIndex) const;

    void processCalibration(const juce::AudioBuffer<float>& inputBuffer, juce::AudioBuffer<float>& outputBuffer, int numSamples, CalibState calib);
    void processCalibrationInput(const juce::AudioBuffer<float>& inputBuffer, int numSamples);
    void processLiveMidi(juce::MidiBuffer& midiMessages, const ProcessedTrackListState& tracksState);
    /** F67: a track whose live keys go to its arpeggiator instead of straight to the voices. */
    bool liveArpListens(const ProcessedTrackInfo& track) const;
    /** F67: run every armed arpeggiated track's live arpeggio for this block. AUDIO THREAD. */
    void runLiveArpeggios(const juce::MidiBuffer& midiMessages, const ProcessedTrackListState& tracksState,
                          double startBeat, double endBeat, int numSamples, bool songClock);
    void feedLiveArpeggio(LiveArpeggiator& arp, const ProcessedTrackInfo& track, const juce::MidiBuffer& midiMessages);
    void playLiveArpEvents(const ProcessedTrackListState& tracksState, int meterIndex);
    /** F67: Stop/New/Open (hard = forget held keys too) or a lost device: silence every live arpeggio. */
    void silenceLiveArpeggios(const ProcessedTrackListState* tracksState, bool hard);
/** F57 s1: input count, raw input peaks and the tuner tap, from this
        block's input. Called every block. AUDIO THREAD. */
    void observeInputs(const juce::AudioBuffer<float>& inputBuffer, int numSamples);
        void decayPeaks(const juce::AudioBuffer<float>& inputBuffer, int numSamples);
    void processAudioRecording(const juce::AudioBuffer<float>& inputBuffer, int numSamples);
    void accumulateInputMonitor(juce::AudioBuffer<float>& trackBuffer, const juce::AudioBuffer<float>& inputBuffer, int configuredInputChannel, int channelCount, int numSamples);
    /** F57 s1: fills `out` with the input channel pointers one take writes --
        `channelCount` (1 or 2) starting at `inputChan`, offset by `startSample`;
        a missing channel reads as silence. Returns how many it filled.
        AUDIO THREAD: no allocation, no locks. */
    static int recordChannelPointers(const juce::AudioBuffer<float>& inputBuffer, int inputChan,
                                     int channelCount, int startSample, const float* out[2]);
    void updateTrackPeakMeter(const juce::AudioBuffer<float>& trackBuffer, int meterIdx, int numSamples);
    void renderAndMixTracks(const ProcessedTrackListState& tracksState, const juce::AudioBuffer<float>& inputBuffer, juce::AudioBuffer<float>& outputBuffer, double startBeat, int numSamples);
    void renderSingleTrack(const ProcessedTrackInfo& track, const ProcessedTrackListState& tracksState, const juce::AudioBuffer<float>& inputBuffer, juce::AudioBuffer<float>& outputBuffer, double startBeat, int numSamples, juce::AudioBuffer<float>& trackBuffer, bool anySoloed);
    void renderTrackAudioRegions(juce::AudioBuffer<float>& trackBuffer, std::string_view trackId, double startBeat, int numSamples);
    void renderTrackSynth(juce::AudioBuffer<float>& trackBuffer, int trackMeterIndex, int numSamples);
    void applyTrackDsp(TrackDsp& dsp, const ProcessedTrackInfo& track, juce::AudioBuffer<float>& buffer, int numSamples, double startBeat, const juce::MidiBuffer& midiMessages);

    /** Shared ordered insert path; audio thread, preallocated buffers only. */
    void applyOrderedInserts(TrackDsp&, const ProcessedTrackInfo&, juce::AudioBuffer<float>&,
                             int samples, double beat, const juce::MidiBuffer&);
    /** Hosted processor scratch-buffer preparation and copy-back. */
    void processHostedInsert(TrackDsp&, int index, const ProcessedTrackInfo&, juce::AudioBuffer<float>&,
                             int samples, double beat, const juce::MidiBuffer&);
    /** Hosted call and bounded crash reporting; no file I/O on this thread. */
    void invokeHostedInsert(TrackDsp&, int index, const ProcessedTrackInfo&, juce::AudioBuffer<float>&,
                            const juce::MidiBuffer&, double beat);
    float resolveSlotParam(const std::vector<ProcessedAutomationLane>& lanes,
                           int slotIdx, std::string_view fxId,
                           std::string_view param, float fallback, double beat) const;
    void processBuiltInInsertSlot(TrackDsp& dsp, int slotIdx, const ProcessedInsert& fx,
                                  const std::vector<ProcessedAutomationLane>& lanes,
                                  juce::dsp::ProcessContextReplacing<float>& ctx,
                                  int numSamples, double startBeat, double sr);
    void processSlotCoreEffect(SlotDsp& slot, int slotIdx, const ProcessedInsert& fx,
                               const std::vector<ProcessedAutomationLane>& lanes,
                               juce::dsp::ProcessContextReplacing<float>& ctx,
                               int numSamples, double beat, double sr, float& outGrDb);
    void processSlotTimeAndDynEffect(SlotDsp& slot, int slotIdx, const ProcessedInsert& fx,
                                     const std::vector<ProcessedAutomationLane>& lanes,
                                     juce::dsp::ProcessContextReplacing<float>& ctx,
                                     double beat, float& outGrDb);
    void processSlotCharacterEffect(SlotDsp& slot, int slotIdx, const ProcessedInsert& fx,
                                    const std::vector<ProcessedAutomationLane>& lanes,
                                    juce::dsp::ProcessContextReplacing<float>& ctx, double beat);

    // --- F68 s1: the one fader stage and the solo rule (AudioEngineFader.cpp) ---
    /** What a VCA group adds to a track: its level, and its mute/solo. */
    struct MixFacts { bool muted{false}; bool soloed{false}; float vcaDb{0.0f}; };
    /** One way out of a strip: extra dB on top of the fader, and whether pan applies. */
    struct FaderTap { float extraDb{0.0f}; bool applyPan{true}; };
    MixFacts mixFactsFor(const ProcessedTrackInfo& track, const ProcessedTrackListState& state) const noexcept;
    bool soloIsActive(const ProcessedTrackListState& state) const noexcept;
    const ProcessedTrackInfo* busTrackById(const ProcessedTrackListState& state, const std::string& id) const noexcept;
    void mixThroughFader(juce::AudioBuffer<float>& dest, const juce::AudioBuffer<float>& src,
                         const ProcessedTrackInfo& track, FaderTap tap, double startBeat, int numSamples);
    void feedSends(const ProcessedTrackInfo& track, const ProcessedTrackListState& state,
                   const juce::AudioBuffer<float>& trackBuffer, float vcaDb, double startBeat,
                   int numSamples, std::array<bool, kMaxTracks>& busFed);
    void routeTrackOutput(const ProcessedTrackInfo& track, const ProcessedTrackListState& state,
                          juce::AudioBuffer<float>& master, float vcaDb, double startBeat,
                          int numSamples, std::array<bool, kMaxTracks>& busFed);
    void mixSourceTracks(const ProcessedTrackListState& state, const juce::AudioBuffer<float>& input,
                         juce::AudioBuffer<float>& output, double startBeat, int numSamples,
                         bool soloActive, std::array<bool, kMaxTracks>& busFed);
    void mixBusTracks(const ProcessedTrackListState& state, juce::AudioBuffer<float>& output,
                      double startBeat, int numSamples, bool soloActive,
                      const std::array<bool, kMaxTracks>& busFed);
    /** The value of a control the musician is holding right now (NaN = not held). */
    struct LiveFader { float volumeDb{std::numeric_limits<float>::quiet_NaN()}; float pan{std::numeric_limits<float>::quiet_NaN()}; };
    LiveFader liveFaderOverride(int meterIndex) const noexcept;
    std::array<std::atomic<float>, kMaxTracks> mLiveVolumeDb{};
    std::array<std::atomic<float>, kMaxTracks> mLivePan{};
    /** F68 s2: the master fader, following the master's own "volume" lane. */
    void applyMasterFader(juce::AudioBuffer<float>& buffer, int numSamples, double startBeat);
    /** F68 s1: the master meters, LUFS and clip light read HERE -- the mix, before Dim/Mono/click. */
    void measureMasterTap(const juce::AudioBuffer<float>& buffer, int numSamples) noexcept;
    bool hasAutomationLane(const std::vector<ProcessedAutomationLane>& lanes, std::string_view parameterId) const;
    float getInterpolatedAutomationValue(const std::vector<ProcessedAutomationLane>& lanes, std::string_view parameterId, double beat, float defaultValue) const;
    float getInterpolatedAutomationValueWithCursor(const std::vector<ProcessedAutomationLane>& lanes, std::string_view parameterId, double beat, float defaultValue, int trackMeterIndex) const;
    std::string getArmedMidiTrackId(const ProcessedTrackListState& tracksState) const;
    void storeCoefficients(juce::dsp::IIR::Coefficients<float>::Ptr coeffs);

    // --- Thread-Safe Transport State ---
    std::atomic<bool> mIsPlaying{false};
    PreviewOwner mPreviews;
    std::atomic<bool> mIsRecording{false};
    std::atomic<bool> mRecordingLimitHit{false};
    std::atomic<bool> mPunchPostRollComplete{false};
    std::atomic<double> mPlayheadBeats{0.0};
    std::atomic<double> mTransportSeconds{0.0}; // F77: elapsed audio time, independent of tempo edits.
    std::atomic<double> mCycleStartBeat{0.0};
    std::atomic<double> mCycleEndBeat{4.0};
    std::atomic<bool> mCycleEnabled{false};
    std::atomic<bool> mPunchEnabled{false};
    std::atomic<double> mPunchInBeat{0.0};
    std::atomic<double> mPunchOutBeat{4.0};
    std::atomic<double> mPreRollBeats{1.0};
    std::atomic<double> mPostRollBeats{1.0};
    std::atomic<int> mCountInBars{1};
    std::atomic<double> mSampleRate{44100.0};
    std::atomic<double> mPendingBpm{120.0};
    std::atomic<double> mPendingSampleRate{44100.0};
    std::atomic<float> mTestOscFrequency{0.0f};
    std::atomic<juce::int64> mLastProcessBlockTime{0};

    // --- Time Model Converter ---
    TimeConverter mTimeConverter;

    // --- Audio Thread Lock-Free Logging Queue (R26-9) ---
    static constexpr size_t kLogQueueSize = 128;
    AudioEngineLogEvent mLogQueue[kLogQueueSize];
    std::atomic<size_t> mLogQueueWriteIdx{0};
    std::atomic<size_t> mLogQueueReadIdx{0};

    /** The last delay, and the last block size, already reported as too big for the
        buffers prepareToPlay allocated (R25 s3 rule 2). Without these the audio
        thread would post the same record every block and fill the ring, which is
        exactly how sitting 2 found the alarms being crowded out by routine chatter. */
    std::atomic<int> mPdcClampReported[kMaxTracks]{};
    std::atomic<int> mSidechainOverrunReported[kMaxTracks]{};

    /** How many plugin crashes the message thread has written out this session
        (R25 s3 rule 1). A crash the audio thread reports and nobody ever states is
        the same silence the tripwire log was, so the "Check audio safety" report
        says this number when it is above zero. */
    std::atomic<int> mPluginCrashReportCount{0};
    std::atomic<bool> mPluginProcessingFailure{false};

    // --- Audio Thread Local State (NO ATOMICS/LOCKS NEEDED) ---
    float mTestOscPhase{0.0f};
    double mLastEndBeat{0.0};
    juce::AudioBuffer<float> mTrackBuffer;
    std::unique_ptr<juce::AudioBuffer<float>[]> mBusBuffers{std::make_unique<juce::AudioBuffer<float>[]>(kMaxTracks)}; // F73: heap
    juce::MidiBuffer mTrackMidiBuffer;
    
    uint64_t mLastMidiGeneration{0};
    std::atomic<uint64_t> mMidiGeneration{0};
    std::atomic<bool> mMidiInputQueueOverflow{false};
    std::atomic<bool> mRecordedMidiQueueOverflow{false};
    int mStoppedSamplesCounter{0};
    
    struct AutomationCursor {
        char parameterId[64];
        int index;
    };
    struct TrackAutomationCursors {
        static constexpr int kMaxCursors = 64;
        AutomationCursor cursors[kMaxCursors];
        int numCursors{0};
    };
    struct AudioThreadCursors {
        TrackPlayCursor synthPlayCursors[kMaxTracks];
        TrackPlayCursor pluginPlayCursors[kMaxTracks];
        TrackAutomationCursors trackAutomationCursors[kMaxTracks];
    };
    std::unique_ptr<AudioThreadCursors> mCursors;
    // F67: one live arpeggiator per track slot, owned by the audio thread. Heap, made once
    // in the constructor (never on the audio thread); events reused every block.
    std::unique_ptr<std::array<LiveArpeggiator, kMaxTracks>> mLiveArps;
    LiveArpEvents mLiveArpEvents;
    std::atomic<bool> mReleaseLiveArpsRequested{false};
    std::atomic<int> mLiveArpOverloads{0};

    // --- Soft Synth State ---
    static constexpr int kMaxVoices = 16;
    SynthVoice mVoices[kMaxVoices];
    std::atomic<bool> mClearVoicesRequested{false};
    float mTrackPitchBend[kMaxTracks]{0.0f};
    bool mTrackSustainPedal[kMaxTracks]{false};

    // --- Sampled instrument caches ---
    std::atomic<InstrumentSnapshot*> mCurrentInstrumentSnapshot{nullptr};
    std::atomic<InstrumentSnapshot*> mTrackInstrumentSnapshots[kMaxTracks]{nullptr};
    std::string mLoadedSfzPaths[kMaxTracks];
    std::string mLastInstrumentWarnings;   // F64: see getLastInstrumentWarnings
    std::vector<InstrumentSnapshot*> mRetiredInstruments;
    juce::CriticalSection mRetiredInstrumentsLock;

    // --- Double-Buffered State Handlers ---
    LockFreeSnapshotHandler<EngineMidiState> mMidiSnapshotHandler;
    LockFreeSnapshotHandler<ProcessedTrackListState> mTrackSnapshotHandler;
    LockFreeSnapshotHandler<EngineAudioState> mAudioSnapshotHandler;
    /** The reference track Sowily is A/B-ing against, published like every other
        thing the audio thread reads (R25 s3 rule 2). It replaced a member buffer
        guarded by a CriticalSection that the audio thread took twice per block. */
    LockFreeSnapshotHandler<ReferenceTrackData> mReferenceSnapshotHandler;

    // --- Track DSP insert instances ---
    // F73: on the heap -- 256 inline strips would make the engine ~9 MB.
    std::unique_ptr<TrackDsp[]> mTrackDsp{std::make_unique<TrackDsp[]>(kMaxTracks)};
    TrackDsp mMasterDsp;
    std::unique_ptr<juce::AudioBuffer<float>[]> mTrackSidechainBuffers{std::make_unique<juce::AudioBuffer<float>[]>(kMaxTracks)};
    /** F73: the sample rate and block a strip's buffers were last made for; 0 = never
        made. Written on the message thread only (updateTracks, prepareToPlay). */
    struct StripPrepared { double sampleRate{0.0}; int maxBlock{0}; };
    std::array<StripPrepared, kMaxTracks> mStripPrepared{};
    /** The master chain the audio thread reads, published by the message thread
        in the form it is read in (F39c sitting 1). The atomic beside it is the
        cheap "is there anything at all?" test, so an empty master costs one
        relaxed load per block and not a snapshot fetch. */
    LockFreeSnapshotHandler<ProcessedMasterInsertState> mMasterInsertSnapshotHandler;
    std::atomic<bool> mHasMasterInserts{false};
    void processMasterInserts(juce::AudioBuffer<float>& buffer, int numSamples, double startBeat);

    juce::AudioFormatManager mFormatManager;

    // --- Level Meter Atomics ---
    std::atomic<float> mInputPeaks[kMaxTracks];
    std::atomic<float> mRawInputPeaks[kMaxInputMeterChannels]{};  // F57 s1
    std::atomic<bool> mAudioTakeOpen{false};       // F57 s2: set by a successful start, claimed by one stop
    std::atomic<bool> mTakeCutByDevice{false};     // F57 s3: popped by the window's timer
    std::atomic<bool> mTakeCutByDeviceForStop{false};   // F57 s3: read (and cleared) by the Stop that completes the take
    std::atomic<int64_t> mTakeCutAtFrame{0};       // F57 s3: frames captured when the device stopped
    std::vector<LostTake> mLastStopLosses;         // F57 s3: message thread only
    std::atomic<int> mTunerInput{-1};              // F57 s1
    struct MidiRouteSlot { std::atomic<int> device{-1}; std::atomic<int> channel{1}; };
    std::array<MidiRouteSlot, 17> mMidiRoutes{};   // F57 s1: index 1-16; 1 = computer keyboard
    std::mutex mMidiRouteLock;                     // F57 s1: assigning routes; never on the audio thread
    int mNextMidiRoute{2};
    std::atomic<double> mTunerReferenceHz{440.0};  // F57 s1
    TunerTap mTunerTap;                            // F57 s1: audio thread writes
    mutable std::mutex mDeviceNamesLock;   // F57 s1: never taken on the audio thread
    DeviceNames mDeviceNames;
    std::atomic<bool> mMasterMuted{false};
    std::atomic<bool> mMasterDimmed{false};
    std::atomic<bool> mMasterMono{false};
    std::atomic<int> mOutputPair{0};
    std::atomic<float> mMasterOutputPeak{0.0f};
    std::atomic<float> mMasterOutputPeakL{0.0f};
    std::atomic<float> mMasterOutputPeakR{0.0f};
    std::atomic<float> mMasterOutputPeakHoldL{0.0f};
    std::atomic<float> mMasterOutputPeakHoldR{0.0f};
    ShortTermLoudnessMeter mMasterLoudness;
    std::atomic<bool> mMasterClipped{false};

    // --- Reference Track State ---
    std::atomic<bool> mReferenceTrackActive{false};
    std::atomic<float> mReferenceTrackGainDb{0.0f};
    std::atomic<double> mReferenceTrackReadPosition{0.0};
    /** Which file the published reference snapshot came from. Message thread
        only; see getLoadedReferencePath(). */
    std::string mLoadedReferencePath;
    /** Owned and used by the MESSAGE THREAD ONLY. The audio thread used to walk
        this every block; it now reads the published integers below instead.
        R25 sitting 2 rule 1 -- and the comment is now true, which it was not. */
    std::map<std::string, int> mTrackMeterMap;

    /** Plugin latency, published for the audio thread to read without touching a
        container.
     *
     *  WHY THREE PLAIN ATOMICS rather than a published snapshot object. R25 s2
     *  rule 1 named two mechanisms: a lock-free snapshot, or an immutable array
     *  swapped in by atomic pointer. Both exist to stop the audio thread walking
     *  a container the message thread mutates. What the audio thread actually
     *  needs here is three integers, and an integer is already atomic -- a
     *  snapshot object with deferred reclamation would be more machinery than the
     *  problem has. The cost is that during a plugin change the three values can
     *  be momentarily inconsistent, so one block's delay compensation may be off
     *  by that plugin's latency. Adding or removing a plugin is already a
     *  discontinuity in the audio, and the values settle on the same block they
     *  are published. */
    std::atomic<int> mPublishedTrackLatency[kMaxTracks]{};
    std::atomic<int> mPublishedMasterLatency{0};
    std::atomic<int> mPublishedGraphMaxLatency{0};

    // --- Audio Recording State ---
    juce::TimeSliceThread mRecordThread{"Audio Recording Thread"};
    std::atomic<int64_t> mTotalRecordedSamplesThisSession{0};
    std::atomic<int64_t> mCapturedSamplesThisTake{0};

    struct RecordWriterInterface {
        virtual ~RecordWriterInterface() = default;
        virtual bool writeFromBuffer(const juce::AudioBuffer<float>& buffer, int startSample, int numSamples) = 0;
        /** True once the disk refused a write (F57 s3). Audio thread may ask. */
        virtual bool diskFailed() const = 0;
        /** Drains, closes the file, and says how far the take got. Once. */
        virtual RecordFileWriter::Outcome finish() = 0;
    };

    /** The writer the audio thread is allowed to use.
     *
     *  R25 SITTING 2 moved the take's disk writes off the audio thread (a direct
     *  WAV writer allocated and blocked on the disk every block); the audio
     *  thread only copies into a preallocated ring and a background thread
     *  (`mRecordThread`) writes the file. When the ring is full the write returns
     *  false rather than blocking, which is the dropout the caller reports.
     *
     *  F57 s3: the ring and the background write are now Tocco's own
     *  `RecordFileWriter`, because JUCE's ThreadedWriter ignored whether its disk
     *  write worked -- a full disk lost the rest of a take silently and Stop
     *  called it complete. (The unused synchronous `DirectWriterWrapper` that
     *  stood beside this since P4 was deleted with the change: nothing made one.) */
    struct FileWriterWrapper : public RecordWriterInterface {
        std::unique_ptr<RecordFileWriter> writer;
        explicit FileWriterWrapper(std::unique_ptr<RecordFileWriter> w) : writer(std::move(w)) {}
        bool diskFailed() const override { return writer != nullptr && writer->diskFailed(); }
        RecordFileWriter::Outcome finish() override { return writer ? writer->finish() : RecordFileWriter::Outcome{}; }
        bool writeFromBuffer(const juce::AudioBuffer<float>& buffer, int startSample, int numSamples) override {
            if (writer == nullptr) return false;
            // The ring takes channel pointers with no start offset, so honour
            // startSample by offsetting them. Fixed-size array on the stack: an
            // audio thread may not build a vector.
            constexpr int kMaxWriteChannels = 8;
            const int channels = std::min(buffer.getNumChannels(), kMaxWriteChannels);
            const float* offsetChannels[kMaxWriteChannels] = {};
            for (int c = 0; c < channels; ++c) {
                offsetChannels[c] = buffer.getReadPointer(c) + startSample;
            }
            return writer->pushFromAudioThread(offsetChannels, numSamples);
        }
    };

    /** Samples of headroom in each recording FIFO: about three quarters of a
        second at 44.1 kHz. The background thread drains a quarter of it per
        slice, so this is the size of the glitch the disk is allowed to have
        before a block is refused and counted as a dropout. */
    static constexpr int kRecordFifoSamples = 32768;

    /** The most cycle passes one take may record. It is the capacity the pass
        vectors are given up front, so it has to be one number in one place --
        three local copies of a `constexpr int kMaxPasses = 16` is how a capacity
        and a limit drift apart and the vector reallocates under the audio
        thread. */
    static constexpr int kMaxRecordPasses = 16;

    struct RecordingTrack {
        std::string trackId;
        int inputChannel;
        std::shared_ptr<RecordWriterInterface> writer;
        std::string filePath;
        double startBeat;
        int channelCount{1};
    };
    std::vector<RecordingTrack> mCurrentWriters;

    struct EngineRecordTrackInfo {
        std::string trackId;
        int inputChannel;
        int channelCount{1};   // F57 s1: every pass file of this take has this many
        /** Written ONLY by the message thread and the pass-writer worker, both
            holding `mPassWriterPrepLock`, and always into space `reserve`d at
            `startAudioRecording` so the storage never moves. The audio thread
            reads elements below `readyWriterCount` and never asks for `size()`. */
        mutable std::vector<std::shared_ptr<RecordWriterInterface>> writers;
        mutable std::vector<std::string> filePaths;
        double startBeat{0.0};
        std::shared_ptr<std::atomic<bool>> gateLogged{std::make_shared<std::atomic<bool>>(false)};
        /** How many entries of `writers` are finished and safe to read. Published
            with release by whoever filled the slot; read with acquire by the audio
            thread. R25 s2 rule 4: this integer is the whole of the audio thread's
            question "is there a writer for this pass?" */
        std::shared_ptr<std::atomic<int>> readyWriterCount{std::make_shared<std::atomic<int>>(0)};
        /** The pass this track last reported on, routinely and as an underrun.
            PER TRACK, not per engine: two armed tracks can lose different passes,
            and a single engine-wide counter would report whichever one the loop
            reached first and silently swallow the rest. -1 so the first pass
            reports. Rebuilt with the snapshot, so a new take starts clean. */
        std::shared_ptr<std::atomic<int>> lastLoggedPass{std::make_shared<std::atomic<int>>(-1)};
        std::shared_ptr<std::atomic<int>> lastUnderrunPass{std::make_shared<std::atomic<int>>(-1)};
        /** F57 s2: the loudest sample written to this track's take so far.
            Audio thread raises it; stopAudioRecording reads it. */
        std::shared_ptr<std::atomic<float>> peak{std::make_shared<std::atomic<float>>(0.0f)};
        /** F57 s3: frames of the take captured when its input stopped existing
            (the device lost that channel); -1 = never. From then on the take
            records silence to keep its timing, and Stop says so. */
        std::shared_ptr<std::atomic<int64_t>> inputLostAtFrame{std::make_shared<std::atomic<int64_t>>(-1)};
    };
    struct EngineRecordState {
        std::vector<EngineRecordTrackInfo> tracks;
    };

    /** Builds the next cycle pass's WAV writer BEFORE the cycle rolls over.
     *
     *  R25 sitting 2 rule 4. The rollover used to create the file on the audio
     *  thread: an existence check, a delete, a directory create, a stream open and
     *  a header write, inside the callback, at the exact moment the transport was
     *  already busy wrapping. This client runs on `mRecordThread` -- the same
     *  thread that drains the recording FIFOs -- and keeps one spare writer ahead
     *  of the pass in play, so the audio thread's rollover is a read of
     *  `readyWriterCount`. */
    struct PassWriterPreparer : public juce::TimeSliceClient {
        explicit PassWriterPreparer(AudioEngine& e) : engine(e) {}
        int useTimeSlice() override { return engine.preparePassWriters(); }
        AudioEngine& engine;
    };
    PassWriterPreparer mPassWriterPreparer{*this};

    /** Creates any missing pass writer, on `mRecordThread`. Returns the
        milliseconds to wait before being called again. */
    int preparePassWriters();

    /** Opens the WAV file for one cycle pass and wraps it in a writer.
     *  @param basePath    the take's first file; the pass files are named after it
     *  @param passNumber  1-based number that goes in the filename
     *  @param outPath     receives the path that was created
     *  @return the writer, or null if the file could not be opened.
     *  Side effects: deletes any file already at that path and creates the
     *  directory. MESSAGE OR WORKER THREAD ONLY -- it touches the filesystem. */
    std::shared_ptr<RecordWriterInterface> makePassWriter(const std::string& basePath,
                                                          int passNumber,
                                                          std::string& outPath,
                                                          int channelCount = 1);

    /** F57 s3: the one place a take file's writer is made (first pass and cycle
        passes alike), so every take goes through the writer that notices a
        refused disk write. Takes ownership of `formatWriter`. */
    std::shared_ptr<RecordWriterInterface> makeRecordWriter(juce::AudioFormatWriter* formatWriter);

    /** F57 s3: what cut a take file short, as a clause with the moment ("the
        disk stopped accepting the recording at 0:42 ..."), or "" for a take that
        finished normally. Reads the writer's outcome, the device-stop flag and
        the track's lost-input frame. */
    std::string takeInterruption(const EngineRecordTrackInfo& track, const RecordFileWriter::Outcome& outcome,
                                 bool cutByDevice, double sampleRate) const;

    /** F57 s3: reads one finished pass file back and adds it to `recordedFiles`,
        or -- when nothing usable is in it -- deletes it if it is truly empty and
        records a LostTake if the take was cut short. Never deletes a file that
        still holds sound. */
    void collectTakeFile(const EngineRecordTrackInfo& track, size_t pass, double passStart,
                         const std::string& interruption, std::vector<RecordedAudioFile>& recordedFiles);

    /** Writes out one plugin crash the audio thread reported, and quarantines the
     *  plugin. MESSAGE THREAD ONLY -- it appends to two log files and takes the
     *  status-message mutex, which is the whole reason the audio thread posts a
     *  record instead of doing this itself (R25 s3 rule 1).
     *  @param meterIndex        the strip the plugin was on
     *  @param pluginIndex       its slot on that strip
     *  @param trackId           the track's id, for the message when the plugin is gone
     *  @param unknownException  true for a `catch (...)`, false for a std::exception
     *  Side effects: appends to plugin_errors.log and the quarantine file, sets the
     *  engine status message, increments the crash-report count. */
    void handlePluginCrashReport(int meterIndex, int pluginIndex, const std::string& trackId, bool unknownException);

    /** Posts one log record for the message thread to write out later.
     *
     *  SAFE ON THE AUDIO THREAD, and it is the only way the audio thread is
     *  allowed to say anything: a fixed-size record into a preallocated ring, no
     *  string built, no lock, no file touched. If the ring is full the record is
     *  dropped -- losing a log line is not worth a glitch.
     *
     *  @param kind      which sentence the message thread should write
     *  @param trackId   the track it concerns; truncated to the record's field
     *  @param passIdx   the cycle pass in play
     *  @param writers   how many writers that track has ready
     *  @param valueA    kind-specific number (see AudioEngineLogKind)
     *  @param valueB    kind-specific number
     *  Side effect: advances the log queue write index. */
    void postRecordLog(AudioEngineLogKind kind, const std::string& trackId,
                       int passIdx, size_t writers, int valueA = 0, int valueB = 0) {
        const size_t w = mLogQueueWriteIdx.load(std::memory_order_relaxed);
        const size_t r = mLogQueueReadIdx.load(std::memory_order_acquire);
        if (w - r >= kLogQueueSize) return;
        auto& evt = mLogQueue[w % kLogQueueSize];
        strncpy_s(evt.trackId, sizeof(evt.trackId), trackId.c_str(), _TRUNCATE);
        evt.passIdx = passIdx;
        evt.writersSize = writers;
        evt.kind = kind;
        evt.valueA = valueA;
        evt.valueB = valueB;
        mLogQueueWriteIdx.store(w + 1, std::memory_order_release);
    }

    /** Held by the message thread and the pass-writer worker while they touch the
        `writers`/`filePaths` vectors. NEVER taken on the audio thread, which is
        why it can be an ordinary mutex: the two threads that contend for it are
        both allowed to wait. */
    std::mutex mPassWriterPrepLock;
    /** True between start and stop of a take. The worker does nothing when it is
        false, so a stop cannot race a half-built writer into the vectors. */
    std::atomic<bool> mPassWriterPrepActive{false};
    /** Passes that began with no writer ready. Not a log line -- a number Sowily's
        "Check audio safety" door can show, because a pass that recorded nothing is
        a hole in his take and he must be able to find out. */
    std::atomic<int> mRecordPassUnderrunCount{0};

    LockFreeSnapshotHandler<EngineRecordState> mRecordSnapshotHandler;
    std::atomic<int> mCurrentRecordPassIndex{0};
    std::atomic<int> mNumInputChannels{2};
    std::atomic<uint64_t> mDropoutCount{0};

    std::atomic<int> mInputLatency{0};
    std::atomic<int> mOutputLatency{0};
    std::atomic<double> mManualLatencyOffsetMs{0.0};

    // --- Latency Calibration State ---
    std::atomic<CalibState> mCalibState{CalibState::Idle};
    std::atomic<int> mCalibOutputSampleCounter{0};
    std::atomic<int> mCalibInputSampleCounter{0};
    std::atomic<float> mCalibThreshold{0.05f};

    std::atomic<float> mAttack{0.1f};
    std::atomic<float> mDecay{0.1f};
    std::atomic<float> mSustain{0.8f};
    std::atomic<float> mRelease{0.3f};
    std::atomic<int> mWaveShape{0};
    std::atomic<float> mMasterVolumeDb{0.0f}; // unity until the song sets it (was a hidden +6 dB)
    std::atomic<int> mBlockSize{512};
    std::atomic<double> mCpuLoad{0.0};
    std::atomic<bool> mSendAllNotesOff{false};

    // --- Metronome State ---
    std::atomic<bool> mMetronomeEnabled{false};
    std::atomic<bool> mCountInEnabled{false};
    std::atomic<double> mRecordingStartBeat{0.0};
    std::atomic<double> mRecordingEndBeat{0.0};
    std::atomic<double> mCountInEndBeat{0.0};
    std::atomic<bool> mMetronomeClickActive{false};
    std::atomic<int> mMetronomeClickSampleCount{0};
    std::atomic<float> mMetronomeClickPitch{800.0f};
    std::atomic<int> mMetronomeClickOffset{0};
    std::atomic<int> mTimeSignatureNumerator{4};
    std::atomic<int> mTimeSignatureDenominator{4};

    juce::AudioBuffer<float> mHighClickBuffer;
    juce::AudioBuffer<float> mLowClickBuffer;
    mutable std::vector<std::string> mQuarantinedPluginsCache;
    mutable bool mQuarantineCacheInitialized{false};
    mutable std::vector<std::string> mExcludedPluginsCache;
    mutable bool mExcludedCacheInitialized{false};
    std::unique_ptr<TrackPdcDelayLine[]> mTrackPdcDelayLines{std::make_unique<TrackPdcDelayLine[]>(kMaxTracks)}; // F73: heap
    mutable std::mutex mEngineStatusMutex;
    std::string mEngineStatusMessage;

    // --- Stdout Hardening & VST3 Hosting Private State ---
    void processPluginActions();
    std::function<bool(juce::AudioPluginInstance*)> mIsEditorOpen;

public:
    void setPluginEditorOpenPredicate(std::function<bool(juce::AudioPluginInstance*)> isEditorOpenFn) {
        mIsEditorOpen = std::move(isEditorOpenFn);
    }
    void reclaimPlugins();
    void clearPluginsInternal();
    
    enum class ScanStatus {
        Idle,
        Scanning,
        Completed
    };
    std::atomic<ScanStatus> mScanStatus{ScanStatus::Idle};
    std::string mPluginScanJob;
    void queuePluginScan(const juce::StringArray&, bool folders);
    juce::KnownPluginList mKnownPluginList;
    juce::AudioPluginFormatManager mPluginFormatManager;
    
    LockFreeQueue<PluginAction, 256> mPluginActionQueue;
    LockFreeQueue<juce::AudioPluginInstance*, 512> mRetireQueue;
    std::vector<juce::AudioPluginInstance*> mDeferredRetireList;
    
    juce::MidiBuffer mIncomingMidiBuffer;

    // --- MIDI Input & Recording Thread-Safe SPSC Structures ---
public:
    struct QueuedRecordedMidiNote {
        int trackMeterIndex;
        int pitch;
        double startBeat;
        double lengthBeats;
        float velocity;
        int passIndex{0};
        double pitchOffsetCents{0.0};
    };
    struct LiveMidiMessage {
        juce::MidiMessage message;
        int deviceIndex;
        double beat;
        double pitchOffsetCents{0.0};
    };

private:
    LockFreeQueue<LiveMidiMessage, 1024> mMidiInputQueue;
    juce::CriticalSection mMidiInputQueueLock;
    
    LockFreeQueue<QueuedRecordedMidiNote, 512> mRecordedMidiNotesQueue;

    struct ActiveRecordingNote {
        double startBeat{-1.0};
        float velocity{0.0f};
        bool active{false};
        double pitchOffsetCents{0.0};
    };
    // F73: heap -- 256 x 128 notes is ~1 MB.
    std::unique_ptr<ActiveRecordingNote[][128]> mActiveRecordingNotes{std::make_unique<ActiveRecordingNote[][128]>(kMaxTracks)};
    std::atomic<bool> mWasRecording{false};

    juce::AudioPluginInstance* mRetireOverflow[64]{nullptr};
    std::atomic<int> mNumRetireOverflow{0};

    std::atomic<uint64_t> mProcessBlockCount{0};
    std::atomic<bool> mAudioCallbackIsActive{false};
    std::atomic<bool> mMidiRecordingFlushRequested{false};
    std::atomic<bool> mAudioRecordingFlushRequested{false};
    std::atomic<int> mProjectTranspose{0};
    std::atomic<uint64_t> mMirrorDesyncCount{0};
    std::function<void()> mStopCallback;
    juce::MidiBuffer mSliceMidiBuffer;
    juce::MidiBuffer mCycleSubMidiBefore;
    juce::MidiBuffer mCycleSubMidiAfter;

    void retirePluginInstance(juce::AudioPluginInstance* instance);
    void processRetireOverflow();
    void flushActiveMidiNotes();
    void drainUnconsumedMidiInput();
    void processBlockInternal(const juce::AudioBuffer<float>& inputBuffer, juce::AudioBuffer<float>& outputBuffer, juce::MidiBuffer& midiMessages);
    /// R23 sitting 1: the master buffer's finishing pass — soft-clip, clip
    /// detect, peak meters and short-term loudness. Extracted because it
    /// existed twice, and the second copy silently missed the loudness meter.
    void applyMasterMonitorStage(juce::AudioBuffer<float>& outputBuffer, int numSamples, double startBeat);
    void sumOutputToMono(juce::AudioBuffer<float>& outputBuffer, int numSamples) noexcept;
    void finishMasterOutput(juce::AudioBuffer<float>& outputBuffer, int numSamples) noexcept;

    /** Fills the output with the loaded reference track instead of the song.
     *  SAFE ON THE AUDIO THREAD (R25 s3 rule 2).
     *  @return false when no reference track is loaded, leaving the output alone. */
    bool renderReferenceTrack(juce::AudioBuffer<float>& outputBuffer, int numSamples,
                              double startBeat) noexcept;
    void processMidiInputQueue(const ProcessedTrackListState& tracksState);
    void recordIncomingMidiMessageInternal(const juce::MidiMessage& message, int deviceIndex, double currentBeat, const ProcessedTrackListState& tracksState, double pitchOffsetCents = 0.0);

    struct MainPluginMirror {
        std::string id;
        bool isInstrument{false};
        bool isBypassed{false};
        bool isFailed{false};
        juce::AudioPluginInstance* instance{nullptr};
        /** The plugin's display name and its file, kept here so a crash report can
            be written without reading the strip the audio thread is using
            (R25 s3 rule 1). The mirror is the message thread's own copy. */
        std::string name;
        std::string pluginPath;
        std::string savedState;
    };
    struct MainTrackMirror {
        std::vector<MainPluginMirror> plugins;
    };
    std::unique_ptr<MainTrackMirror[]> mMainTrackMirrors{std::make_unique<MainTrackMirror[]>(kMaxTracks)}; // F73: heap
    MainTrackMirror mMasterPluginMirror;

    // F53 s2: the stretch/timing cache is bounded by BYTES, not by a count. It was
    // 20 entries -- twenty 5-minute stereo stretches is ~2.3 GB. Guarded by
    // mStretchCacheLock, like everything below.
    std::map<std::string, std::shared_ptr<juce::AudioBuffer<float>>> mStretchedBufferCache;
    std::vector<std::string> mStretchedCacheLruKeys;
    uint64_t mDerivedCacheBudgetBytes{256ull * 1024ull * 1024ull};
    /** Buffers evicted from the cache. A snapshot may still be playing one, so its
        bytes are only "reclaimed" once this weak_ptr expires. */
    std::vector<std::weak_ptr<juce::AudioBuffer<float>>> mEvictedDerived;
    /** F53 s4 (Q9): the audio file each cache key was made from, recorded when the key
        is built (the render inbox only carries the key). */
    std::map<std::string, std::string> mDerivedSourceFile; // cache key -> file path
    /** F53 s4 (Q9): drop every cached render whose file no region uses any more -- so a
        closed song leaves none behind. Spares of a file still in the song are kept. */
    void dropDerivedOfUnusedFilesLocked(const std::set<std::string>& referencedFiles);
    /** Put one render in the cache and evict least-recently-used entries until the
        cache fits its byte budget again. The entry just stored is never evicted. */
    void storeDerived(const std::string& key, std::shared_ptr<juce::AudioBuffer<float>> buffer);
    uint64_t derivedCacheBytesLocked() const;
    /** "" when this file may be decoded; otherwise the sentence saying why not. */
    std::string mediaAdmissionRefusal(const juce::File& file, uint64_t neededBytes) const;
    /** F53 s3: record why `path` is not playing (the agent and the memory report read it). */
    void noteMediaRefusal(const std::string& path, const std::string& sentence);
    /** Forget evicted buffers nothing holds any more. Called at each publish. */
    void pruneEvictedDerived();
    // F53 s2: files not decoded because the machine could not afford them.
    std::map<std::string, std::string> mMediaRefusals; // path -> sentence
    std::string mLastMediaRefusal;
    std::function<std::optional<uint64_t>()> mCommitAvailableProbe; // null = ask Windows
    std::function<int()> mUnderrunProbe; // null = unknown
    juce::AudioDeviceManager* mDeviceManager{nullptr}; // F73: message thread only
    CallbackTiming mCallbackTiming;                     // F73: written by the device callback only
    std::map<std::string, StretchStatus> mRegionStretchStatuses;
    mutable juce::CriticalSection mStretchCacheLock;

    // --- F48 s1: timing renders. All guarded by mStretchCacheLock. ---
    /** Where finished renders wait for the message thread. Shared with jobs through
        a weak_ptr, so a job that outlives this engine finds nobody and stops. */
    struct TimingRenderInbox {
        std::mutex mutex;
        std::vector<std::pair<std::string, std::shared_ptr<juce::AudioBuffer<float>>>> ready;
        std::vector<std::tuple<std::string, std::string, bool>> failed; // key, reason, cancelled
        std::vector<std::pair<std::string, std::shared_ptr<DiskRender>>> readyOnDisk; // F53 s4
        std::vector<std::string> diskRefusals; // F53 s4: why a stretch stayed in memory
        std::function<void()> wake; // set by the live engine, cleared in its destructor
    };
    std::shared_ptr<TimingRenderInbox> mTimingInbox;
    std::map<std::string, std::string> mTimingWantedKey;                  // regionId -> key it should play
    std::map<std::string, std::pair<std::string, std::string>> mTimingJobs; // regionId -> {key, jobId}
    /* F53 s4: a tempo stretch that is not in the cache is prepared as a JOB, like a
       timing edit, instead of on the calling (message) thread. The qualification run
       found a 5-minute region froze the window for over 5 s on one tempo change.
       Meanwhile the region plays the varispeed preview (in time, pitch shifted -- the
       existing Pending wording says so). Results come back through mTimingInbox. */
    std::map<std::string, std::pair<std::string, std::string>> mStretchJobs; // regionId -> {key, jobId}
    /* F53 s4: the stretch each region is PLAYING, pinned (spec s2: "pins for current
       readers"). The byte budget evicts only spare renders. Without this pin, a song
       whose in-use stretches outgrew 256 MiB evicted one to cache the next, the next
       sync asked for the evicted one again, and so on forever -- the qualification run
       showed a 34 s make/evict cycle for 30 minutes (before the job queue, the same
       loop ran on the message thread at every sync). */
    std::map<std::string, std::pair<std::string, std::shared_ptr<juce::AudioBuffer<float>>>> mStretchInUse;
    /** True in the app (there is a message thread to hand results back to); false in
        headless unit tests, which read a stretch straight after updateAudioRegions.
        Exports (mIsOffline) always stretch on the spot: an export waits for the real
        sound. Tests of the background path turn it on with setPrepareStretchesInBackground. */
    bool mStretchInBackground{false};
    /** Where a stretch job gets the audio it stretches, on its worker: the decoded file
        already in memory, or (F53 s4) just the region's piece of it read from disk.
        Null = none, and `whyNot` says why in a sentence. */
    using StretchSource = std::function<std::shared_ptr<const juce::AudioBuffer<float>>(std::string& whyNot)>;
    /** `startSample`: where the region's piece begins inside what `source` returns.
        `seconds`: how much audio, for the job's cost estimate. */
    void scheduleTempoStretch(const std::string& regionId, const std::string& cacheKey, StretchSource source,
                              double seconds, double fileSR, std::vector<std::pair<int, int>> segments,
                              double semitones, int startSample, uint64_t diskThresholdBytes, bool reversed = false,
                              std::vector<std::pair<double, double>> pitchChanges = {});
    // --- F53 s4: finished tempo stretches kept on disk (DiskRender.h). mStretchCacheLock. ---
    /** Every stretch on disk this engine keeps, playing or spare (key -> it). */
    std::map<std::string, std::shared_ptr<DiskRender>> mDiskStretches;
    std::vector<std::string> mDiskStretchLru;
    /** Spares (made for a tempo no region plays now) are kept up to this many bytes of
        disk, so Undo of a tempo change is instant; the oldest goes first. */
    uint64_t mDiskSpareBudgetBytes{1024ull * 1024ull * 1024ull};
    /** regionId -> {key, stretch on disk} it plays: never evicted while it plays. */
    std::map<std::string, std::pair<std::string, std::shared_ptr<DiskRender>>> mDiskInUse;
    uint64_t mDiskRenderThresholdBytes{64ull * 1024ull * 1024ull};
    size_t mDiskRenderFailures{0};
    std::string mLastDiskRenderFailure;
    void storeDiskStretchLocked(const std::string& key, std::shared_ptr<DiskRender> render);
    /** Let the oldest spares go until the spares fit mDiskSpareBudgetBytes. */
    void trimDiskSparesLocked();
    /** A stretch on disk for `key` this region may play now: its own pin, the engine's
        store, or another engine's (the shelf). Null when there is none. */
    std::shared_ptr<DiskRender> findDiskStretchLocked(const std::string& regionId, const std::string& key);
    /** Should a finished stretch of `bytes` for this region go to disk? */
    bool stretchBelongsOnDisk(const EngineAudioRegion& region, uint64_t bytes) const;
    /** F73: bytes of tempo-fitted copies regions are playing from memory (not cache spares). Lock held. */
    uint64_t derivedBytesInMemoryLocked() const;
    /** F73: the disk threshold a stretch job is given: 0 (always disk) once the copies in memory
        would pass the derived budget, UINT64_MAX for a loop, else mDiskRenderThresholdBytes. */
    uint64_t stretchDiskThresholdFor(const EngineAudioRegion& region, uint64_t expectedBytes);
    uint64_t mStretchBytesHeadingForMemory{0};   // F73: reset at the start of each updateAudioRegions
    uint64_t mDerivedBytesAtSyncStart{0};        // F73: derivedBytesInMemoryLocked() as that sync began
    /** Write a stretch made on this thread to disk; null (and the reason noted) if it stays in memory. */
    std::shared_ptr<DiskRender> moveStretchToDiskLocked(const juce::AudioBuffer<float>& stretched, double sampleRate);
    std::map<std::string, std::string> mTimingFailedKeys;                 // key -> reason (never retried)
    std::map<std::string, std::string> mRegionStretchFailure;             // F53 s4: regionId -> why its tempo stretch failed
    std::map<std::string, std::shared_ptr<juce::AudioBuffer<float>>> mTimingLastPlayed; // regionId -> buffer
    std::map<std::string, StretchStatus> mRegionTimingStatuses;
    std::map<std::string, std::string> mRegionTimingMessages;
    struct TimingSourceHash { std::weak_ptr<juce::AudioBuffer<float>> buffer; uint64_t hash{0}; };
    std::map<std::string, TimingSourceHash> mTimingSourceHashes;          // filePath -> content hash

    bool resolveTimingRegion(const EngineAudioRegion& region, const std::shared_ptr<juce::AudioBuffer<float>>& fileBuf,
                             double fileSR, EngineAudioState& snapshot);
    std::string buildTimingRequestKey(const EngineAudioRegion& region, const std::shared_ptr<juce::AudioBuffer<float>>& fileBuf,
                                      double fileSR, TimingRenderRequest& outRequest);
    void setRegionTiming(const std::string& regionId, StretchStatus status, std::string message);
    void scheduleTimingRender(const TimingRenderRequest& request, const std::string& regionId);
    void storeTimingRender(const std::string& key, std::shared_ptr<juce::AudioBuffer<float>> buffer);
    void cancelUnwantedTimingJob(const std::string& regionId, const std::string& wantedKey);
    uint64_t timingSourceHash(const std::string& filePath, const std::shared_ptr<juce::AudioBuffer<float>>& buffer);
    void forgetTimingRegions(const std::set<std::string>& activeRegionIds);
    void retireTiming(const std::string& regionId);
    /** `onDisk`: the result was kept on disk instead (result.buffer is then null).
        `diskRefusal`: why a stretch meant for disk stayed in memory. */
    static void postTimingResult(const std::weak_ptr<TimingRenderInbox>& weak, const std::string& key, TimingRenderResult result,
                                 std::shared_ptr<DiskRender> onDisk = nullptr, std::string diskRefusal = {});

    // --- F53 s2: streaming (message thread unless noted) ------------------------
    /** Where a region reads its samples from: a whole decoded buffer or a window. */
    struct RegionSampleSource {
        const juce::AudioBuffer<float>* buffer{nullptr};
        MediaStream* stream{nullptr};
        int channels{0};
        int length{0};
        float get(int channel, int frame) const noexcept {
            return buffer != nullptr ? buffer->getSample(channel, frame) : stream->sampleAt(channel, frame);
        }
    };
    /** Where one region falls in one block, and how fast it walks its file. */
    struct RegionBlock {
        double ratio{1.0};          // file samples per output sample
        double regionBpm{120.0};    // the map's tempo where the region starts
        long long regionStartSample{0};
        long long startBlock{0};    // first sample of the block the region covers
        long long endBlock{0};      // one past the last
    };
    struct FileTempo { double sampleRate{0.0}; double bpm{0.0}; };
    RegionBlock regionBlockFor(const EngineAudioRegion& region, const ResolvedRegionAudio& resolved,
                               double sr, long long playheadSample, int numSamples) const;
    static FileTempo fileTempoFor(const EngineAudioRegion& region, double ratio, double sr,
                                  double regionBpm, bool hasStretched);
    static double clipStartFileSamplesFor(const EngineAudioRegion& region, const FileTempo& tempo, bool hasStretched);
    /** File frames [first, endExclusive) a streamed region reads in this block. */
    static std::pair<int64_t, int64_t> streamSpanForBlock(double clipStartFileSamples, double ratio,
                                                          long long playheadSample, long long regionStartSample,
                                                          long long startBlock, long long endBlock);
    /** The one region renderer both sources go through (audio thread). */
    void renderRegionFrom(juce::AudioBuffer<float>& trackBuffer, const RegionSampleSource& source, double ratio,
                          long long regionStartSample, long long playheadSample, long long startBlock, long long endBlock,
                          const EngineAudioRegion& region, double sr, double regionBpm, double startBeat, bool hasStretched);
    /** Its sample loop, once the source is ready for the block (audio thread). Split out
        so a streamed source is released (endBlock) on one line after it, on every path. */
    void renderRegionSamplesFrom(juce::AudioBuffer<float>& trackBuffer, const RegionSampleSource& source, double ratio,
                                 double clipStartFileSamples, long long loopLenSamples, long long regionStartSample,
                                 long long playheadSample, long long startBlock, long long endBlock,
                                 const EngineAudioRegion& region, double blockStartBeat, double beatsPerBlockSample);
    /** Would the stretch loop leave this region unstretched? (Its own questions, reused.) */
    bool regionPlaysAtNativeSpeed(const EngineAudioRegion& region, double fileSR, int fileSamples) const;
    /** F73: makes strip `i`'s buffers for `sampleRate`/`maxBlock` and records that it did.
        Message thread only; callers guarantee the audio thread is not using strip `i`. */
    void prepareStrip(int i, double sampleRate, int maxBlock);
    /** F73: window length for a song where this many regions can sound at once, so
        their windows take at most half the decoded-audio budget (see the definition). */
    double chooseWindowSeconds(size_t simultaneousRegions) const;
    /** Record a long file as streamed in the snapshot: rate, length, overview. */
    void adoptStreamedFile(const std::string& path, juce::AudioFormatReader& reader,
                           const std::string& revision, EngineAudioState& snapshot);
    /** Give every region of a streamed file its window, reusing live ones. */
    void attachRegionStreams(EngineAudioState& snapshot);
    /** Open a window onto `file` for this region. With `stretch`, the file is that
        tempo stretch on disk (it starts where the region starts, not at the clip
        start), and the window keeps it alive while it can read it. */
    std::shared_ptr<MediaStream> openRegionStream(const EngineAudioRegion& region, const std::string& file,
                                                  double fileSR, std::shared_ptr<DiskRender> stretch);
    /** Add the snapshot's windows, dropouts and overviews to the counters. */
    static void countStreams(const EngineAudioState& state, EngineMemoryCounters& counters);
    /** The file frame a region's window should start filling from. */
    int64_t firstFrameFor(const EngineAudioRegion& region, double fileSR, bool stretched) const;
    /** The file frame this region reads at song beat `beat` (its clip start if the
        beat is outside it). */
    int64_t frameAtBeat(const EngineAudioRegion& region, double fileSR, double beat, bool stretched) const;
    /** Where playback jumps back INTO this region (cycle start / its start), or -1. */
    int64_t cueFrameFor(const EngineAudioRegion& region, double fileSR, bool stretched) const;
    /** Tell every streamed region its cue point, and where it lies on the song (so the
        reader knows when playback is near). Any thread; reads the published snapshot. */
    void updateStreamCues();
    /** F53 s4 (Q5): where the song is now, from the engine's atomics. Any thread. */
    TimelineNow timelineNow() const;
    /** Tell `stream` where `region` lies and where to fill from when woken early. */
    void setStreamWakeSpan(MediaStream& stream, const EngineAudioRegion& region, double fileSR, bool stretched) const;
    void retireStream(const std::shared_ptr<MediaStream>& stream);

    struct RegionStreamEntry { std::string path; std::string revision; std::shared_ptr<MediaStream> stream; double windowSeconds{0.0}; };
    struct OverviewEntry { std::string revision; std::shared_ptr<const WaveformOverview> overview; };
    std::map<std::string, RegionStreamEntry> mRegionStreams;  // regionId -> its window
    std::map<std::string, OverviewEntry> mOverviews;          // path -> summary of that version
    std::map<std::string, std::string> mStreamedRevisions;    // path -> version being streamed
    uint64_t mStreamingThresholdBytes{64ull * 1024ull * 1024ull};
    uint64_t mDecodedBudgetBytes{ResourceBudget{}.decodedMediaBytes}; // F73
    double mActiveWindowSeconds{4.0}; // F73: the window new streams get, chosen per song (chooseWindowSeconds)
    double mStreamWindowSeconds{4.0};
    bool mReadAheadThreadEnabled{true};
    int64_t mRetiredFellBehind{0};   // counts from windows already closed, so they are not lost
    int64_t mRetiredJumpWaits{0};
    // Declared LAST so it is destroyed FIRST: the reader thread stops before
    // anything it might be visiting goes away.
    std::unique_ptr<MediaStreamService> mStreamService;
};


} // namespace MusiqueBox
