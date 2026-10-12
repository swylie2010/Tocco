#include "LoopPreviewProof.h"
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <state/StateModels.h>
#include <shadow/ShadowState.h>
#include <state/CommandVocabulary.h>
#include <engine/AudioEngine.h>
#include <engine/AudioStretcher.h>
#include <ui/LoopBrowserPanel.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>
#include <cmath>

#include "TestFixtures.h"

using namespace MusiqueBox;

namespace {

float detectAutocorrelationFreq(const juce::AudioBuffer<float>& buf, double sampleRate) {
    if (buf.getNumSamples() < 512 || buf.getNumChannels() < 1) return 0.0f;
    const float* data = buf.getReadPointer(0);
    int numSamples = buf.getNumSamples();
    int minLag = static_cast<int>(sampleRate / 1000.0); // max 1000 Hz
    int maxLag = static_cast<int>(sampleRate / 50.0);   // min 50 Hz

    float bestCorr = -1.0f;
    int bestLag = -1;

    float energy = 0.0f;
    for (int i = 0; i < numSamples; ++i) energy += data[i] * data[i];
    if (energy < 1e-5f) return 0.0f;

    for (int lag = minLag; lag <= maxLag && lag < numSamples / 2; ++lag) {
        float corr = 0.0f;
        for (int i = 0; i < numSamples - lag; ++i) {
            corr += data[i] * data[i + lag];
        }
        if (corr > bestCorr) {
            bestCorr = corr;
            bestLag = lag;
        }
    }

    if (bestLag > 0) {
        return static_cast<float>(sampleRate / bestLag);
    }
    return 0.0f;
}

juce::File f24TempDir() {
    return juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_f24_sitting2_test");
}

/** The song lives in the temp folder too, so ImportAudioFileCommand copies the loop
    THERE. With no project path it fell back to the working directory -- the repo's
    own audio/ folder -- and, with the append below, left a copy one run larger each
    time: 527 files and 30 GB by 2026-09-28. The folder is removed when the case ends. */
struct F24SongFolder {
    explicit F24SongFolder(ProjectState& project) {
        f24TempDir().deleteRecursively();
        f24TempDir().createDirectory();
        project.projectFilePath = f24TempDir().getChildFile("f24_sitting2.tocco").getFullPathName().toStdString();
    }
    ~F24SongFolder() { f24TempDir().deleteRecursively(); }
};

juce::File createSyntheticLoopWav(const std::string& filename, double freqHz, double bpm, const std::string& key) {
    juce::File tempDir = f24TempDir();
    tempDir.createDirectory();
    juce::File wavFile = tempDir.getChildFile(filename);
    // FileOutputStream APPENDS to an existing file. Without this delete the
    // "two-second" loop grew by two seconds on every run.
    wavFile.deleteFile();

    double sampleRate = 44100.0;
    int numSamples = static_cast<int>(sampleRate * 2.0); // 2 seconds
    juce::AudioBuffer<float> buf(1, numSamples);
    float* writePtr = buf.getWritePointer(0);

    for (int i = 0; i < numSamples; ++i) {
        double t = static_cast<double>(i) / sampleRate;
        writePtr[i] = static_cast<float>(0.5 * std::sin(2.0 * juce::MathConstants<double>::pi * freqHz * t));
    }

    juce::WavAudioFormat wavFormat;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wavFormat.createWriterFor(new juce::FileOutputStream(wavFile), sampleRate, 1, 16, {}, 0));
    if (writer != nullptr) {
        writer->writeFromAudioSampleBuffer(buf, 0, numSamples);
    }
    return wavFile;
}

} // namespace

TEST_CASE("F24 Sitting 2 — Region transposeSemitones Serialization", "[f24][sitting2]") {
    Region r;
    r.id = "rgn_trans_1";
    r.name = "Test Loop Transpose";
    r.type = RegionType::Audio;
    r.startBeat = 0.0;
    r.lengthBeats = 4.0;
    r.loopOriginalBpm = 120.0;
    r.transposeSemitones = 3;

    juce::var serialized = serializeRegion(r);
    Region deserialized = deserializeRegion(serialized);

    REQUIRE(deserialized.id == "rgn_trans_1");
    REQUIRE(deserialized.transposeSemitones == 3);
}

TEST_CASE("F24 Sitting 2 — Key Match Evaluation & Transposition Stamping", "[f24][sitting2]") {
    ProjectState project;
    project.keyRoot = "C";
    project.keyScale = "major";
    project.bpm = 120.0;

    Track track;
    track.id = "trk_audio_1";
    track.name = "Audio Track 1";
    track.type = TrackType::Audio;
    project.tracks.push_back(track);
    F24SongFolder songFolder(project);

    juce::File wavFile = createSyntheticLoopWav("Pop_Bass_120BPM_Am.wav", 110.0, 120.0, "Am");

    ImportAudioFileCommand cmd("trk_audio_1", wavFile.getFullPathName().toStdString(), 0.0, "rgn_1", 120.0, "", false, "", "", "", "", "", 0.0, "Am");
    bool ok = cmd.execute(project);
    REQUIRE(ok);

    Track* t = findTrack(project, "trk_audio_1");
    REQUIRE(t != nullptr);
    REQUIRE(t->regions.size() == 1);
    REQUIRE(t->regions[0].transposeSemitones == 3);

    // Status evaluation tests
    std::string msg;
    KeyMatchStatus stMatched = evaluateLoopMatch("Am", 120.0, "C", "minor", 120.0, msg);
    REQUIRE(stMatched == KeyMatchStatus::Matched);
    REQUIRE(msg.find("matched") != std::string::npos);

    KeyMatchStatus stModeMismatch = evaluateLoopMatch("Am", 120.0, "C", "major", 120.0, msg);
    REQUIRE(stModeMismatch == KeyMatchStatus::ModeMismatch);
    REQUIRE(msg.find("mode mismatch") != std::string::npos);

    KeyMatchStatus stNoKey = evaluateLoopMatch("", 120.0, "C", "major", 120.0, msg);
    REQUIRE(stNoKey == KeyMatchStatus::NoKeyData);
    REQUIRE(msg.find("no key data") != std::string::npos);

    KeyMatchStatus stTempoFar = evaluateLoopMatch("Am", 20.0, "C", "major", 120.0, msg);
    REQUIRE(stTempoFar == KeyMatchStatus::TempoTooFar);
    REQUIRE(msg.find("tempo too far") != std::string::npos);
}

TEST_CASE("F24 Sitting 2 — Drop Path vs Audition Preview Pitch Transposition Parity", "[f24][sitting2]") {
    ProjectState project;
    project.keyRoot = "C";
    project.keyScale = "major";
    project.bpm = 120.0;
    project.projectTuning = "equal_temperament";

    Track track;
    track.id = "trk_audio_1";
    track.name = "Audio Track 1";
    track.type = TrackType::Audio;
    project.tracks.push_back(track);
    F24SongFolder songFolder(project);

    // Source tone: A2 = 110 Hz
    double sourceF0 = 110.0;
    juce::File wavFile = createSyntheticLoopWav("Pop_Bass_120BPM_Am.wav", sourceF0, 120.0, "Am");

    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(wavFile));
    REQUIRE(reader != nullptr);
    int numSamples = static_cast<int>(reader->lengthInSamples);
    juce::AudioBuffer<float> rawBuf(1, numSamples);
    reader->read(&rawBuf, 0, numSamples, 0, true, true);

    float rawDetectedF0 = detectAutocorrelationFreq(rawBuf, 44100.0);
    REQUIRE(rawDetectedF0 == Catch::Approx(110.0f).margin(2.0f));

    // 1. Drop path import & render
    ImportAudioFileCommand cmd("trk_audio_1", wavFile.getFullPathName().toStdString(), 0.0, "rgn_1", 120.0, "", false, "", "", "", "", "", 0.0, "Am");
    REQUIRE(cmd.execute(project));

    Track* t = findTrack(project, "trk_audio_1");
    REQUIRE(t != nullptr);
    REQUIRE(t->regions.size() == 1);
    REQUIRE(t->regions[0].transposeSemitones == 3);

    // Render region offline with 3 semitones transposition
    auto dropRenderedBuf = AudioStretcher::stretchAndTransposeBufferForRegion(rawBuf, 44100.0, 1.0, static_cast<double>(t->regions[0].transposeSemitones));
    REQUIRE(dropRenderedBuf != nullptr);

    float dropF0 = detectAutocorrelationFreq(*dropRenderedBuf, 44100.0);

    // Expected C3 frequency = 110.0 * 2^(3/12) ≈ 130.81 Hz
    float expectedF0 = static_cast<float>(110.0 * std::pow(2.0, 3.0 / 12.0));
    REQUIRE(dropF0 == Catch::Approx(expectedF0).margin(3.0f));

    // 2. Audition preview path
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    LoopBrowserPanel panel(project, engine);
    engine.previews().prepare(48000.0, 512);   // R30 s2: a preview needs an open output; a headless test opens a "speaker" (48 kHz, 512) so the sound has somewhere to go.
    // R27 s2b: setLoopsFolder writes the user's real saved loops folder into
    // app data. Without this guard the suite leaves Sowily's Loops column
    // pointing at a temp directory that no longer exists.
    TestFixtures::ScopedSavedLoopsFolder restoreLoopsFolder;
    panel.setLoopsFolder(wavFile.getParentDirectory());
    panel.previewLoop(wavFile);

    requireLoopPreview(panel);

    // Preview buffer uses same stretchAndTransposeBufferForRegion with semitones = 3
    double previewSemitones = calculateKeyTransposeSemitones("Am", project.keyRoot, project.keyScale);
    REQUIRE(previewSemitones == 3.0);

    auto previewRenderedBuf = AudioStretcher::stretchAndTransposeBufferForRegion(rawBuf, 44100.0, 1.0, previewSemitones);
    REQUIRE(previewRenderedBuf != nullptr);
    float previewF0 = detectAutocorrelationFreq(*previewRenderedBuf, 44100.0);

    // Drop path and audition preview match!
    REQUIRE(dropF0 == Catch::Approx(previewF0).margin(1.0f));

    panel.stopPreview();
    REQUIRE_FALSE(panel.isPreviewActive());
}
