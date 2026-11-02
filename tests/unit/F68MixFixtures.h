/**
 * F68MixFixtures.h -- the small kit every F68 mix test builds its song from.
 * ==========================================================================
 * HOW THE PIECES FIT. A test writes plain sine tones to WAV files in a private
 * temporary folder (TempSong), puts each on its own audio track (toneTrack), and
 * then listens to the result in one of two ways:
 *   - renderOffline: the same OfflineRenderService an export uses;
 *   - renderLive:    the AudioEngine's own processBlock, block by block, the way
 *                    the sound card asks for it (this is the only way to hear the
 *                    monitor-only parts: Dim, Mono, the click).
 * Every tone has its own frequency, so `toneLevel` can say how loud ONE tone is
 * in ONE channel of ONE window -- which is how a test proves a signal is where it
 * should be, instead of only that "something" or "nothing" came out. A mute test
 * that passes on total silence proves nothing.
 *
 * Time base: 120 bpm, 44.1 kHz, so one beat is exactly 0.5 s = 22050 samples.
 * Window lengths are whole numbers of cycles of every test frequency, so the
 * level reading has no leakage error to argue about.
 */
#pragma once

#include <engine/AudioEngine.h>
#include <engine/OfflineRenderService.h>
#include <state/CommandVocabulary.h>

#include "TestFixtures.h"

#include <cmath>
#include <complex>
#include <string>

namespace MusiqueBox::F68 {

constexpr int kRate = 44100;
constexpr int kBeat = 22050;          // samples per beat at 120 bpm
constexpr int kWindow = 4410;         // 0.1 s: 44 cycles of 440 Hz, 100 of 1 kHz, 30 of 300 Hz

/** A private folder that is deleted when the test ends, however it ends. */
struct TempSong {
    TempSong() {
        root = juce::File::getSpecialLocation(juce::File::tempDirectory)
                   .getChildFile("ToccoTest_F68_" + juce::Uuid().toString());
        root.createDirectory();
    }
    ~TempSong() { root.deleteRecursively(); }
    juce::File root;
};

/** Writes a mono sine of `hz` at linear peak `amp`, `seconds` long. Returns the file. */
inline juce::File writeTone(const juce::File& root, const std::string& name, double hz,
                            float amp, double seconds) {
    const auto file = root.getChildFile(name);
    const int samples = static_cast<int>(seconds * kRate);
    juce::AudioBuffer<float> audio(1, samples);
    for (int i = 0; i < samples; ++i)
        audio.setSample(0, i, amp * static_cast<float>(std::sin(juce::MathConstants<double>::twoPi * hz * i / kRate)));
    juce::WavAudioFormat wav;
    auto writer = std::unique_ptr<juce::AudioFormatWriter>(
        wav.createWriterFor(file.createOutputStream().release(), kRate, 1, 32, {}, 0));
    if (writer) writer->writeFromAudioSampleBuffer(audio, 0, samples);
    return file;
}

/** A 120 bpm song that lives in `root`, with no tracks yet. */
inline ProjectState emptySong(const juce::File& root) {
    ProjectState project;
    project.bpm = 120.0;
    project.projectFilePath = root.getChildFile("song.tocco").getFullPathName().toStdString();
    project.sandboxProjectRoot = root.getFullPathName().toStdString();
    return project;
}

/** An audio track playing `file` from beat 0 for `beats` beats. */
inline Track toneTrack(const std::string& id, const juce::File& file, double beats) {
    Track track;
    track.id = id;
    track.name = id;
    track.type = TrackType::Audio;
    Region region;
    region.id = id + "_r";
    region.type = RegionType::Audio;
    region.fileReference = file.getFullPathName().toStdString();
    region.lengthBeats = beats;
    track.regions.push_back(region);
    return track;
}

inline Track busTrack(const std::string& id) {
    Track bus;
    bus.id = id;
    bus.name = id;
    bus.type = TrackType::Bus;
    return bus;
}

/** The export path: beats [start, end) through OfflineRenderService. */
inline juce::AudioBuffer<float> renderOffline(const ProjectState& project, double startBeat, double endBeat) {
    OfflineRenderParams params;
    params.startBeat = startBeat;
    params.endBeat = endBeat;
    params.sampleRate = kRate;
    auto result = OfflineRenderService::renderToBuffer(project, params);
    if (!result.success) return {};
    return result.buffer;
}

/** A live engine, synced from `project` the way MainComponent syncs it, transport stopped. */
inline std::unique_ptr<AudioEngine> liveEngine(const ProjectState& project) {
    auto engine = TestFixtures::makeEngine();
    engine->prepareToPlay(kRate, 512);
    engine->syncProjectGlobalState(project);
    syncEngineTracks(project, *engine);
    syncEngineMidiNotes(project, *engine);
    engine->setTestOscillatorFrequency(0.0f);
    // In the app the sound card runs the engine long before Play is pressed, so an
    // effect has already glided from its built-in defaults to the song's settings
    // (JUCE's reverb takes 10 ms). Do the same here: 16 stopped blocks = 186 ms.
    juce::AudioBuffer<float> block(2, 512), input(2, 512);
    juce::MidiBuffer midi;
    input.clear();
    for (int i = 0; i < 16; ++i) {
        block.clear();
        engine->processBlock(input, block, midi);
        engine->reclaimSnapshots();
    }
    return engine;
}

/** Runs `samples` of the live engine in 512-sample blocks from beat `startBeat`. */
inline juce::AudioBuffer<float> renderLive(AudioEngine& engine, double startBeat, int samples) {
    juce::AudioBuffer<float> out(2, samples), block(2, 512), input(2, 512);
    juce::MidiBuffer midi;
    out.clear();
    input.clear();
    engine.setPlayheadBeats(startBeat);
    engine.setPlaying(true);
    for (int pos = 0; pos < samples; pos += 512) {
        block.clear();
        engine.processBlock(input, block, midi);
        engine.reclaimSnapshots();
        const int n = std::min(512, samples - pos);
        for (int ch = 0; ch < 2; ++ch) out.copyFrom(ch, pos, block, ch, 0, n);
    }
    engine.setPlaying(false);
    return out;
}

/** Linear peak amplitude of the `hz` component of `channel` over [start, start+count). */
inline float toneLevel(const juce::AudioBuffer<float>& buffer, int channel, double hz,
                       int start, int count = kWindow) {
    if (channel >= buffer.getNumChannels() || start < 0 || start + count > buffer.getNumSamples()) return -1.0f;
    std::complex<double> sum{0.0, 0.0};
    for (int i = 0; i < count; ++i) {
        const double phase = juce::MathConstants<double>::twoPi * hz * (start + i) / kRate;
        sum += static_cast<double>(buffer.getSample(channel, start + i)) * std::polar(1.0, -phase);
    }
    return static_cast<float>(2.0 * std::abs(sum) / count);
}

/** Largest absolute sample of `channel` over [start, start+count). */
inline float peakIn(const juce::AudioBuffer<float>& buffer, int channel, int start, int count) {
    if (channel >= buffer.getNumChannels() || start + count > buffer.getNumSamples()) return -1.0f;
    return buffer.getMagnitude(channel, start, count);
}

inline float toDb(float linear) { return 20.0f * std::log10(std::max(linear, 1.0e-12f)); }

} // namespace MusiqueBox::F68
