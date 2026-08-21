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
#include <common/LockFreeQueue.h>
#include <state/StateModels.h>
#include "AudioStretcher.h"
#include <vector>
#include <cmath>
#include <map>
#include <string>
#include <string_view>
#include <common/LockFreeSnapshotHandler.h>

namespace MusiqueBox {

struct EngineMidiNote {
    int pitch;
    double startBeat;
    double endBeat;
    float velocity;
    std::string trackId{""};
    double pitchOffsetCents{0.0}; // Additive pitch offset
};

struct EngineMidiControllerEvent {
    double beat;
    int type; // 0: CC, 1: PitchBend
    int num;
    float value;
    std::string trackId{""};
};

struct TrackMidiNotes {
    std::string trackId;
    std::vector<EngineMidiNote> notes;
    std::vector<EngineMidiControllerEvent> controllerEvents; // Additive controller events
};

struct EngineMidiState {
    std::vector<EngineMidiNote> notes;
    std::vector<TrackMidiNotes> tracks;
    uint64_t generation{0};
};

struct SampledInstrumentSound {
    int rootNote{60};
    int loNote{0};
    int hiNote{127};
    double sampleRate{44100.0};
    std::shared_ptr<juce::AudioBuffer<float>> buffer;
};

struct InstrumentSnapshot {
    std::vector<SampledInstrumentSound> sounds;
    std::atomic<int> refCount{0};
    uint64_t retiredGeneration{0};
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
    const float* sampleData{nullptr}; // Pointer to mono audio sample data
    int sampleLength{0};              // Total sample frames
    double samplePosition{0.0};       // Playback index (with fractions)
    double sampleSpeedRatio{1.0};     // Pitch stretch factor
    
    // Keep-alive reference to instrument snapshot
    InstrumentSnapshot* instrumentSnapshot{nullptr};

    SynthVoice() = default;
    ~SynthVoice() {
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
            double pitchRatio = std::pow(2.0, (effectiveNote - sampleRootPitch) / 12.0);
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
    }
    
    void startSample(int note, float vel, double sampleRate, int offset,
                     float attack, float decay, float sustain, float release,
                     const float* data, int length, double rootPitch, double sampleRateSample,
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
        
        sampleData = data;
        sampleLength = length;
        samplePosition = 0.0;
        sampleRootPitch = rootPitch;
        sampleRateOfSample = sampleRateSample;
        
        double pitchRatio = std::pow(2.0, (static_cast<double>(note) + pitchOffset / 100.0 - rootPitch) / 12.0);
        sampleSpeedRatio = pitchRatio * (sampleRateSample / sampleRate);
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
            int posInt = static_cast<int>(samplePosition);
            float sampleVal = 0.0f;
            if (posInt < sampleLength - 1) {
                float fract = static_cast<float>(samplePosition - posInt);
                sampleVal = sampleData[posInt] * (1.0f - fract) + sampleData[posInt + 1] * fract;
            } else if (posInt == sampleLength - 1) {
                sampleVal = sampleData[posInt];
            } else {
                envelopeState = 0; pitch = -1;
                if (instrumentSnapshot != nullptr) {
                    instrumentSnapshot->refCount.fetch_sub(1, std::memory_order_release);
                    instrumentSnapshot = nullptr;
                }
                break;
            }
            float val = sampleVal * amplitude * (0.4f + 0.6f * velocity) * 1.5f;
            for (int c = 0; c < buffer.getNumChannels(); ++c) buffer.addSample(c, s, val);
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
            float sampleVal = generateWaveform() * amplitude * (0.3f + 0.7f * velocity) * 0.45f;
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

struct ProcessedInsert {
    std::string id;
    EffectType type;
    std::map<std::string, float> parameters;
    juce::dsp::IIR::Coefficients<float>::Ptr hpCoefficients;
    juce::dsp::IIR::Coefficients<float>::Ptr peakCoefficients;

    float eqHpFreq{20.0f};
    float eqHpQ{0.707f};
    float eqPeakFreq{1000.0f};
    float eqPeakQ{0.707f};
    float eqPeakGain{0.0f};
    
    float compThreshold{0.0f};
    float compRatio{2.0f};
    float compAttack{20.0f};
    float compRelease{250.0f};
    
    float reverbRoomSize{0.5f};
    float reverbDamping{0.5f};
    float reverbWetLevel{0.3f};
    float reverbDryLevel{0.7f};
    float reverbWidth{1.0f};
    bool isBypassed{false};
};

struct ProcessedAutomationLane {
    std::string parameterId;
    std::vector<AutomationPoint> points;
    
    // Preparsed info:
    bool isVolume{false};
    bool isPan{false};
    
    bool isInsert{false};
    int insertIndex{-1};
    std::string insertParamName;
    
    bool isPlugin{false};
    std::string pluginId;
    int pluginParamIndex{-1};
};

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

struct HostedPlugin {
    char id[128]{0};
    juce::AudioPluginInstance* instance{nullptr};
    bool isInstrument{false};
    char automationPrefix[128]{0};
    std::atomic<bool> isFailed{false};
    std::atomic<bool> isBypassed{false};

    HostedPlugin() = default;
    HostedPlugin(const HostedPlugin& other) {
        std::memcpy(id, other.id, sizeof(id));
        instance = other.instance;
        isInstrument = other.isInstrument;
        std::memcpy(automationPrefix, other.automationPrefix, sizeof(automationPrefix));
        isFailed.store(other.isFailed.load());
        isBypassed.store(other.isBypassed.load());
    }
    HostedPlugin& operator=(const HostedPlugin& other) {
        if (this != &other) {
            std::memcpy(id, other.id, sizeof(id));
            instance = other.instance;
            isInstrument = other.isInstrument;
            std::memcpy(automationPrefix, other.automationPrefix, sizeof(automationPrefix));
            isFailed.store(other.isFailed.load());
            isBypassed.store(other.isBypassed.load());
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
    }
};

struct TrackDsp {
    juce::dsp::ProcessorChain<
        juce::dsp::ProcessorDuplicator<juce::dsp::IIR::Filter<float>, juce::dsp::IIR::Coefficients<float>>, // HP EQ
        juce::dsp::ProcessorDuplicator<juce::dsp::IIR::Filter<float>, juce::dsp::IIR::Coefficients<float>>, // Peak EQ
        juce::dsp::Compressor<float>, // Compressor
        juce::dsp::Reverb             // Reverb
    > chain;
    std::string trackId;
    bool isActive{false};
    
    static constexpr int kMaxPluginsPerTrack = 8;
    HostedPlugin hostedPlugins[kMaxPluginsPerTrack];
    int numHostedPlugins{0};
    
    juce::AudioBuffer<float> pluginScratchBuffer;
    BuiltInDspCache dspCache;
};

struct TrackPlayCursor {
    int nextNoteIndex{-1};
    int nextNoteOffSearchIndex{0};
    int nextControllerIndex{-1};
};

class AudioEngine {
public:
    static constexpr int kMaxTracks = 32;
    // Upper bound on output channels we preallocate the mix buffer for, so the
    // audio callback never grows mTrackBuffer for a surround/multi-out device
    // (defect R3). 8 covers 7.1; realistic desktop devices are 2.
    static constexpr int kMaxOutputChannels = 8;
    AudioEngine();
    ~AudioEngine();

    // --- Life cycle ---
    bool mIsOffline{false};
    static juce::File getAppDataDirectory();
    static int getMockPluginLastProcessChannels(std::string_view name);
    static void setMockPluginLastProcessChannels(std::string_view name, int channels);
    void prepareToPlay(double sampleRate, int samplesPerBlock);
    void releaseResources();
    
    // --- DSP Callback ---
    void processBlock(const juce::AudioBuffer<float>& inputBuffer, juce::AudioBuffer<float>& outputBuffer, juce::MidiBuffer& midiMessages);

    // --- Transport Control (Thread-safe) ---
    void setPlaying(bool play);
    bool isPlaying() const { return mIsPlaying.load(std::memory_order_relaxed); }

    void setRecording(bool record);
    bool isRecording() const { return mIsRecording.load(std::memory_order_relaxed); }

    void setBpm(double bpm);
    double getBpm() const { return mPendingBpm.load(std::memory_order_relaxed); }

    float getInterpolatedAutomationValue(const std::vector<AutomationLane>& lanes, std::string_view parameterId, double beat, float defaultValue) const;


    void setPlayheadBeats(double beats);
    double getPlayheadBeats() const { return mPlayheadBeats.load(std::memory_order_relaxed); }

    void setCycleRegion(double startBeat, double endBeat) {
        mCycleStartBeat.store(startBeat, std::memory_order_relaxed);
        mCycleEndBeat.store(endBeat, std::memory_order_relaxed);
    }
    double getCycleStartBeat() const { return mCycleStartBeat.load(std::memory_order_relaxed); }
    double getCycleEndBeat() const { return mCycleEndBeat.load(std::memory_order_relaxed); }

    void setCycleEnabled(bool enabled) {
        mCycleEnabled.store(enabled, std::memory_order_relaxed);
    }
    bool isCycleEnabled() const { return mCycleEnabled.load(std::memory_order_relaxed); }

    void syncProjectGlobalState(const ProjectState& project) {
        setBpm(project.bpm);
        setMasterVolumeDb(project.masterVolumeDb);
        setMasterMuted(project.masterMuted);
        setMasterDimmed(project.masterDimmed);
        setOutputPair(project.masterOutputPair);
        setMetronomeEnabled(project.metronomeEnabled);
        setCountInEnabled(project.countInEnabled);
        setCycleRegion(project.loopStart, project.loopEnd);
        setCycleEnabled(project.loopActive);
    }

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
        std::vector<AutomationLane> automationLanes;
        int inputChannel{-1};
        std::string sfzPath;

        std::string outputTrackId{""};
        std::vector<EngineAuxSend> sends;
        int vcaGroup{-1};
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

    bool updateTracks(const std::vector<EngineTrackInfo>& tracks, const std::vector<EngineVcaGroup>& vcaGroups = {}, std::string* outError = nullptr);
    int getOrCreateMeterIndex(const std::string& trackId);
    float getTrackInputPeak(int meterIndex) const;
    int getMeterIndexForTrack(std::string_view trackId) const;
    std::shared_ptr<juce::AudioBuffer<float>> getAudioBuffer(const std::string& filePath) const;

    struct EngineAudioRegion {
        std::string regionId;
        std::string trackId;
        std::string filePath;
        double startBeat;
        double lengthBeats;
        double clipStartBeat{0.0};
        double loopOriginalBpm{0.0};
        float gain{1.0f};
        double fadeInBeats{0.0};
        double fadeOutBeats{0.0};
        bool loopEnabled{false};
        double loopLengthBeats{0.0};
        std::string loopBpmPolicy;
    };
    struct EngineAudioState {
        std::vector<EngineAudioRegion> regions;
        std::map<std::string, std::shared_ptr<juce::AudioBuffer<float>>> fileBuffers;
        std::map<std::string, std::shared_ptr<juce::AudioBuffer<float>>> originalFileBuffers;
        std::map<std::string, std::shared_ptr<juce::AudioBuffer<float>>> stretchedBuffers;
        std::map<std::string, double> fileSampleRates;
    };
    const EngineAudioState* getAudioState() const { return mAudioSnapshotHandler.getLatest(); }
    void updateAudioRegions(const std::vector<EngineAudioRegion>& regions);

    StretchStatus getRegionStretchStatus(const std::string& regionId) const;
    std::string getRegionStretchStatusMessage(const std::string& regionId, double currentBpm = 0.0) const;
    void setRegionStretchStatus(const std::string& regionId, StretchStatus status);
    void clearStretchCache();
    void renderRegionSamples(juce::AudioBuffer<float>& trackBuffer, const juce::AudioBuffer<float>& fileBuf, double ratio, long long regionStartSample, long long playheadSample, long long startBlock, long long endBlock, const EngineAudioRegion& region, double sr, double currentBpm, double startBeat, bool hasStretched = false);


    // --- Audio Recording Controls ---
    struct RecordingFileInfo {
        std::string filePath;
        int inputChannel;
    };
    struct RecordedAudioFile {
        std::string trackId;
        std::string filePath;
        double startBeat;
        double durationSeconds;
        int passIndex{0};
    };

    void startAudioRecording(const std::map<std::string, RecordingFileInfo>& recordingInfo, double startBeat);
    void stopAudioRecording(std::vector<RecordedAudioFile>& recordedFiles);

    void startMidiRecording();
    void stopMidiRecording(std::vector<RecordedMidiNote>& recordedNotes);
    void recordIncomingMidiMessage(const juce::MidiMessage& message, int deviceIndex = -1);

    const juce::KnownPluginList& getKnownPluginList() const { return mKnownPluginList; }
    static std::vector<std::string> loadQuarantineList();
    bool isPluginQuarantined(const std::string& pathOrIdentifier) const;
    bool validatePlugin(const std::string& name, const std::string& path, std::string& outErrorMsg) const;
    void writePluginError(const std::string& pluginName, const std::string& errorMessage);

    void setDeviceLatency(int inputLatency, int outputLatency);
    int getInputLatency() const { return mInputLatency.load(std::memory_order_relaxed); }
    int getOutputLatency() const { return mOutputLatency.load(std::memory_order_relaxed); }

    void setMetronomeEnabled(bool enabled) { mMetronomeEnabled.store(enabled, std::memory_order_relaxed); }
    bool isMetronomeEnabled() const { return mMetronomeEnabled.load(std::memory_order_relaxed); }
    
    void setCountInEnabled(bool enabled) { mCountInEnabled.store(enabled, std::memory_order_relaxed); }
    bool isCountInEnabled() const { return mCountInEnabled.load(std::memory_order_relaxed); }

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
    void setOutputPair(int pairIndex) { mOutputPair.store(pairIndex, std::memory_order_relaxed); }
    int getOutputPair() const { return mOutputPair.load(std::memory_order_relaxed); }
    float getMasterOutputPeak() const { return mMasterOutputPeak.load(std::memory_order_relaxed); }
    float getMasterOutputPeakL() const { return mMasterOutputPeakL.load(std::memory_order_relaxed); }
    float getMasterOutputPeakR() const { return mMasterOutputPeakR.load(std::memory_order_relaxed); }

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

    // --- VST3 Plugin Hosting ---
    std::unique_ptr<juce::AudioPluginInstance> createPluginInstance(const juce::PluginDescription& desc, juce::String& errorMsg);
    juce::AudioPluginInstance* getPluginInstance(const std::string& trackId, const std::string& pluginId) const;
    void startPluginScan();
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
        int parameterIndex{-1};
        float parameterValue{0.0f};
    };
    bool queuePluginAction(const PluginAction& action);
    bool syncHostedPlugins(const std::vector<EngineTrackInfo>& tracks);
    bool isPluginMirrorLoaded(const std::string& trackId, const std::string& pluginId) const;
    void updatePluginAutomationParametersMessageThread(double beat);
    bool isPluginFailedForTrack(const std::string& trackId) const;
    void quarantinePlugin(const std::string& pathOrIdentifier);


public:
    void reclaimSnapshots();
    void clearVoices();
    bool triggerSampledNote(int trackIndex, int pitch, float velocity, int offset, float a, float d, float s, float r, double pitchOffsetCents = 0.0);
    void triggerNoteOnForTest(int trackIndex, int pitch, float velocity, int offset) {
        triggerNoteOn(mTrackSnapshotHandler.get(), trackIndex, pitch, velocity, offset);
    }

    // Read-only inspectors used by the unit tests. Deliberately NOT behind
    // #ifdef TOCCO_TESTING: these are inline members, so a define that is set for
    // some translation units and not others would give AudioEngine two different
    // class definitions in one program -- an ODR violation. They add no behaviour
    // and expose no test scaffolding, so they are simply always present.
    TrackDsp& getTrackDspForTest(int meterIdx) { return mTrackDsp[meterIdx]; }
    const juce::AudioBuffer<float>& getBusBuffer(int meterIdx) const { return mBusBuffers[meterIdx]; }
    LockFreeSnapshotHandler<EngineMidiState>& getMidiSnapshotHandlerForTest() { return mMidiSnapshotHandler; }
    void applyTrackDspForTest(TrackDsp& dsp, const ProcessedTrackInfo& track, juce::AudioBuffer<float>& buffer, int numSamples, double startBeat) {
        juce::MidiBuffer dummyMidi;
        applyTrackDsp(dsp, track, buffer, numSamples, startBeat, dummyMidi);
    }
    int getTestMirrorPluginCount(int meterIdx) const {
        if (meterIdx < 0 || meterIdx >= kMaxTracks) return 0;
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
    void renderAudioRegions(juce::AudioBuffer<float>& outputBuffer, double startBeat, int numSamples);
    void renderMetronomeClick(juce::AudioBuffer<float>& buffer, int numSamples, double startBeat, double endBeat);
    void triggerNoteOn(const ProcessedTrackListState* tracksState, int trackIndex, int pitch, float velocity, int offset, double pitchOffsetCents = 0.0);
    struct SFZGroupState {
        std::string key;
        std::string lokey;
        std::string hikey;
        std::string pitch_keycenter;
    };
    bool parseSFZRegionLine(const std::string& line, const juce::File& parentDir, const SFZGroupState& groupState, SampledInstrumentSound& sound, std::string& outErrorMsg, size_t& accumulatedBytes);
    juce::File resolveSFZSampleFile(const std::string& sampleVal, const juce::File& parentDir);
    virtual std::unique_ptr<juce::AudioFormatReader> createSFZAudioReader(const juce::File& file);
    bool parseSFZRegionNotes(const std::string& keyVal, const std::string& loVal, const std::string& hiVal, const std::string& centerVal, SampledInstrumentSound& sound, std::string& outErrorMsg);
    void triggerNoteOff(const ProcessedTrackListState* tracksState, int trackIndex, int pitch, int offset);
    int stealVoice() const;
    void clearVoicesInternal();
    bool trackHasHostedInstrument(int meterIndex) const;

    void processCalibration(const juce::AudioBuffer<float>& inputBuffer, juce::AudioBuffer<float>& outputBuffer, int numSamples, CalibState calib);
    void processCalibrationInput(const juce::AudioBuffer<float>& inputBuffer, int numSamples);
    void processLiveMidi(juce::MidiBuffer& midiMessages, const ProcessedTrackListState& tracksState);
    void decayPeaksAndRecord(const juce::AudioBuffer<float>& inputBuffer, int numSamples);
    void processAudioRecording(const juce::AudioBuffer<float>& inputBuffer, int numSamples);
    void accumulateInputMonitor(juce::AudioBuffer<float>& trackBuffer, const juce::AudioBuffer<float>& inputBuffer, int meterIdx, int numSamples);
    void updateTrackPeakMeter(const juce::AudioBuffer<float>& trackBuffer, int meterIdx, int numSamples);
    void renderAndMixTracks(const ProcessedTrackListState& tracksState, const juce::AudioBuffer<float>& inputBuffer, juce::AudioBuffer<float>& outputBuffer, double startBeat, int numSamples);
    void renderSingleTrack(const ProcessedTrackInfo& track, const ProcessedTrackListState& tracksState, const juce::AudioBuffer<float>& inputBuffer, juce::AudioBuffer<float>& outputBuffer, double startBeat, int numSamples, juce::AudioBuffer<float>& trackBuffer, bool anySoloed);
    void renderTrackAudioRegions(juce::AudioBuffer<float>& trackBuffer, std::string_view trackId, double startBeat, int numSamples);
    void renderTrackSynth(juce::AudioBuffer<float>& trackBuffer, int trackMeterIndex, int numSamples);
    void applyTrackDsp(TrackDsp& dsp, const ProcessedTrackInfo& track, juce::AudioBuffer<float>& buffer, int numSamples, double startBeat, const juce::MidiBuffer& midiMessages);
    void updateEqCompDsp(TrackDsp& dsp, const ProcessedInsert& fx, const std::vector<ProcessedAutomationLane>& lanes, int insertIdx, double beat, double sr);
    void updateReverbDsp(TrackDsp& dsp, const ProcessedInsert& fx, const std::vector<ProcessedAutomationLane>& lanes, int insertIdx, double beat);

    void mixTrackBuffer(juce::AudioBuffer<float>& dest, const juce::AudioBuffer<float>& src, float volumeDb, float pan, const ProcessedTrackInfo& track, double startBeat, int numSamples);
    bool hasAutomationLane(const std::vector<ProcessedAutomationLane>& lanes, std::string_view parameterId) const;
    float getInterpolatedAutomationValue(const std::vector<ProcessedAutomationLane>& lanes, std::string_view parameterId, double beat, float defaultValue) const;
    float getInterpolatedAutomationValueWithCursor(const std::vector<ProcessedAutomationLane>& lanes, std::string_view parameterId, double beat, float defaultValue, int trackMeterIndex) const;
    std::string getArmedMidiTrackId(const ProcessedTrackListState& tracksState) const;
    void storeCoefficients(juce::dsp::IIR::Coefficients<float>::Ptr coeffs);
    ProcessedInsert processInsertEffect(const InsertEffect& fx, double sr);

    // --- Thread-Safe Transport State ---
    std::atomic<bool> mIsPlaying{false};
    std::atomic<bool> mIsRecording{false};
    std::atomic<double> mPlayheadBeats{0.0};
    std::atomic<double> mCycleStartBeat{0.0};
    std::atomic<double> mCycleEndBeat{4.0};
    std::atomic<bool> mCycleEnabled{false};
    std::atomic<double> mSampleRate{44100.0};
    std::atomic<double> mPendingBpm{120.0};
    std::atomic<double> mPendingSampleRate{44100.0};
    std::atomic<float> mTestOscFrequency{0.0f};
    std::atomic<juce::int64> mLastProcessBlockTime{0};

    // --- Time Model Converter ---
    TimeConverter mTimeConverter;

    // --- Audio Thread Local State (NO ATOMICS/LOCKS NEEDED) ---
    float mTestOscPhase{0.0f};
    double mLastEndBeat{0.0};
    juce::AudioBuffer<float> mTrackBuffer;
    std::array<juce::AudioBuffer<float>, kMaxTracks> mBusBuffers;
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
    std::vector<InstrumentSnapshot*> mRetiredInstruments;
    juce::CriticalSection mRetiredInstrumentsLock;

    // --- Double-Buffered State Handlers ---
    LockFreeSnapshotHandler<EngineMidiState> mMidiSnapshotHandler;
    LockFreeSnapshotHandler<ProcessedTrackListState> mTrackSnapshotHandler;
    LockFreeSnapshotHandler<EngineAudioState> mAudioSnapshotHandler;

    // --- Track DSP insert instances ---
    TrackDsp mTrackDsp[kMaxTracks];

    juce::AudioFormatManager mFormatManager;

    // --- Level Meter Atomics ---
    std::atomic<float> mInputPeaks[kMaxTracks];
    std::atomic<bool> mMasterMuted{false};
    std::atomic<bool> mMasterDimmed{false};
    std::atomic<int> mOutputPair{0};
    std::atomic<float> mMasterOutputPeak{0.0f};
    std::atomic<float> mMasterOutputPeakL{0.0f};
    std::atomic<float> mMasterOutputPeakR{0.0f};
    std::map<std::string, int> mTrackMeterMap; // Main thread map

    // --- Audio Recording State ---
    juce::TimeSliceThread mRecordThread{"Audio Recording Thread"};

    struct RecordingTrack {
        std::string trackId;
        int inputChannel;
        std::shared_ptr<juce::AudioFormatWriter::ThreadedWriter> writer;
        std::string filePath;
        double startBeat;
    };
    std::vector<RecordingTrack> mCurrentWriters;

    struct EngineRecordTrackInfo {
        std::string trackId;
        int inputChannel;
        std::vector<std::shared_ptr<juce::AudioFormatWriter::ThreadedWriter>> writers;
        std::vector<std::string> filePaths;
        double startBeat{0.0};
    };
    struct EngineRecordState {
        std::vector<EngineRecordTrackInfo> tracks;
    };

    LockFreeSnapshotHandler<EngineRecordState> mRecordSnapshotHandler;
    std::atomic<int> mCurrentRecordPassIndex{0};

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
    std::atomic<float> mMasterVolumeDb{6.0f};
    std::atomic<int> mBlockSize{512};
    std::atomic<double> mCpuLoad{0.0};
    std::atomic<bool> mSendAllNotesOff{false};

    // --- Metronome State ---
    std::atomic<bool> mMetronomeEnabled{false};
    std::atomic<bool> mCountInEnabled{false};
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
    };
    struct LiveMidiMessage {
        juce::MidiMessage message;
        int deviceIndex;
        double beat;
    };

private:
    LockFreeQueue<LiveMidiMessage, 1024> mMidiInputQueue;
    juce::CriticalSection mMidiInputQueueLock;
    
    LockFreeQueue<QueuedRecordedMidiNote, 512> mRecordedMidiNotesQueue;

    struct ActiveRecordingNote {
        double startBeat{-1.0};
        float velocity{0.0f};
        bool active{false};
    };
    ActiveRecordingNote mActiveRecordingNotes[kMaxTracks][128];
    std::atomic<bool> mWasRecording{false};

    juce::AudioPluginInstance* mRetireOverflow[64]{nullptr};
    std::atomic<int> mNumRetireOverflow{0};

    std::atomic<uint64_t> mProcessBlockCount{0};
    std::atomic<bool> mAudioCallbackIsActive{false};
    std::atomic<bool> mMidiRecordingFlushRequested{false};
    std::atomic<bool> mAudioRecordingFlushRequested{false};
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
    void processMidiInputQueue(const ProcessedTrackListState& tracksState);
    void recordIncomingMidiMessageInternal(const juce::MidiMessage& message, int deviceIndex, double currentBeat, const ProcessedTrackListState& tracksState);

    struct MainPluginMirror {
        std::string id;
        bool isInstrument{false};
        juce::AudioPluginInstance* instance{nullptr};
    };
    struct MainTrackMirror {
        std::vector<MainPluginMirror> plugins;
    };
    MainTrackMirror mMainTrackMirrors[kMaxTracks];

    static constexpr size_t kMaxStretchCacheEntries = 20;
    std::map<std::string, std::shared_ptr<juce::AudioBuffer<float>>> mStretchedBufferCache;
    std::vector<std::string> mStretchedCacheLruKeys;
    std::map<std::string, StretchStatus> mRegionStretchStatuses;
    mutable juce::CriticalSection mStretchCacheLock;
};


} // namespace MusiqueBox
