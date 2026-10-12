#include <catch2/catch_test_macros.hpp>
#include <juce_core/juce_core.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>
#include <vector>
#include "engine/AudioEngine.h"
#include "state/CommandVocabulary.h"
#include "state/StateModels.h"

#include "TestFixtures.h"

using namespace MusiqueBox;

static float computeAutocorrelationPitch(const std::vector<float>& buffer, double sampleRate) {
    if (buffer.size() < 1024) return 0.0f;
    size_t n = std::min(buffer.size(), size_t(8192));
    int minLag = static_cast<int>(sampleRate / 1000.0); // max 1000 Hz
    int maxLag = static_cast<int>(sampleRate / 80.0);   // min 80 Hz
    
    float maxCorr = 0.0f;
    int bestLag = -1;

    for (int lag = minLag; lag <= maxLag; ++lag) {
        float corr = 0.0f;
        for (size_t i = 0; i < n - lag; ++i) {
            corr += buffer[i] * buffer[i + lag];
        }
        if (corr > maxCorr) {
            maxCorr = corr;
            bestLag = lag;
        }
    }

    if (bestLag > 0) {
        return static_cast<float>(sampleRate / bestLag);
    }
    return 0.0f;
}

TEST_CASE("P4 Sitting 1 - Audio recording length matches exact input sample count (single write)", "[p4][record][sitting1]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    double sampleRate = 48000.0;
    int blockSize = 512;
    engine.prepareToPlay(sampleRate, blockSize);

    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                             .getChildFile("tocco_p4_test_single_write_" + juce::String(juce::Random::getSystemRandom().nextInt()));
    tempDir.createDirectory();
    juce::File dummyProj = tempDir.getChildFile("test_proj.mbx");
    dummyProj.replaceWithText("{}");

    ProjectState project;
    project.projectFilePath = dummyProj.getFullPathName().toStdString();

    Track track;
    track.id = "track_audio_p4";
    track.type = TrackType::Audio;
    track.isArmed = true;
    track.inputChannel = 0;
    project.tracks.push_back(track);

    AudioEngine::EngineTrackInfo eti;
    eti.id = track.id;
    eti.type = TrackType::Audio;
    eti.isArmed = true;
    eti.inputChannel = 0;
    engine.updateTracks({ eti });

    ToggleRecordingCommand startCmd(engine);
    bool started = startCmd.execute(project);
    REQUIRE(started);
    REQUIRE(engine.isRecording());

    // Generate 3.0 seconds of 440 Hz sine wave at 48 kHz (144,000 samples total)
    double durationSec = 3.0;
    int totalTargetSamples = static_cast<int>(std::round(durationSec * sampleRate));
    int numBlocks = (totalTargetSamples + blockSize - 1) / blockSize; // 282 blocks

    juce::AudioBuffer<float> inputBuffer(2, blockSize);
    juce::AudioBuffer<float> outputBuffer(2, blockSize);
    juce::MidiBuffer midiBuffer;

    double phase = 0.0;
    double phaseInc = 2.0 * 3.14159265358979323846 * 440.0 / sampleRate;

    for (int b = 0; b < numBlocks; ++b) {
        inputBuffer.clear();
        float* left = inputBuffer.getWritePointer(0);
        float* right = inputBuffer.getWritePointer(1);
        for (int s = 0; s < blockSize; ++s) {
            float val = static_cast<float>(std::sin(phase));
            left[s] = val;
            right[s] = val;
            phase += phaseInc;
            if (phase >= 2.0 * 3.14159265358979323846) {
                phase -= 2.0 * 3.14159265358979323846;
            }
        }
        outputBuffer.clear();
        midiBuffer.clear();
        engine.processBlock(inputBuffer, outputBuffer, midiBuffer);
        juce::Thread::sleep(1);
    }

    std::vector<AudioEngine::RecordedAudioFile> recFiles;
    engine.stopAudioRecording(recFiles);
    CommitRecordingCommand stopCmd({}, recFiles, &engine);
    bool stopped = stopCmd.execute(project);
    engine.setRecording(false);
    engine.setPlaying(false);
    REQUIRE(stopped);
    REQUIRE_FALSE(engine.isRecording());

    // Check recorded region and audio file
    Track* recTrack = findTrack(project, track.id);
    REQUIRE(recTrack != nullptr);
    REQUIRE(recTrack->regions.size() == 1);
    const auto& region = recTrack->regions[0];
    REQUIRE(region.type == RegionType::Audio);

    // R22 s1 rule 3: what the region stores is relative to the project folder,
    // so it becomes a file on disk through the one resolver.
    juce::File recordedFile = resolveAssetPath(region.fileReference, project);
    REQUIRE(recordedFile.existsAsFile());

    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(recordedFile));
    REQUIRE(reader != nullptr);

    int actualSamples = static_cast<int>(reader->lengthInSamples);
    int expectedMinSamples = totalTargetSamples;
    int expectedMaxSamples = totalTargetSamples + blockSize * 2; // within 2 blocks margin

    INFO("actualSamples=" << actualSamples << " fileSize=" << recordedFile.getSize() << " expectedMin=" << expectedMinSamples);

    // MUST NOT be double-written (e.g. 288,000 samples)
    REQUIRE(actualSamples >= expectedMinSamples);
    REQUIRE(actualSamples <= expectedMaxSamples);

    // Read recorded audio samples and verify pitch autocorrelation = 440 Hz
    juce::AudioBuffer<float> readBuffer(static_cast<int>(reader->numChannels), actualSamples);
    reader->read(&readBuffer, 0, actualSamples, 0, true, true);

    std::vector<float> samples(actualSamples);
    const float* channelData = readBuffer.getReadPointer(0);
    for (int i = 0; i < actualSamples; ++i) {
        samples[i] = channelData[i];
    }

    float detectedPitch = computeAutocorrelationPitch(samples, reader->sampleRate);
    REQUIRE(detectedPitch >= 430.0f);
    REQUIRE(detectedPitch <= 450.0f);

    tempDir.deleteRecursively();
}

TEST_CASE("P4 Sitting 1 - 200 consecutive record start/stop cycles complete cleanly without diagnostic", "[p4][record][sitting1]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    double sampleRate = 44100.0;
    int blockSize = 512;
    engine.prepareToPlay(sampleRate, blockSize);

    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                             .getChildFile("tocco_p4_test_200_cycles_" + juce::String(juce::Random::getSystemRandom().nextInt()));
    tempDir.createDirectory();
    juce::File dummyProj = tempDir.getChildFile("test_proj_200.mbx");
    dummyProj.replaceWithText("{}");

    ProjectState project;
    project.projectFilePath = dummyProj.getFullPathName().toStdString();

    Track track;
    track.id = "track_audio_200";
    track.type = TrackType::Audio;
    track.isArmed = true;
    track.inputChannel = 0;
    project.tracks.push_back(track);

    AudioEngine::EngineTrackInfo eti;
    eti.id = track.id;
    eti.type = TrackType::Audio;
    eti.isArmed = true;
    eti.inputChannel = 0;
    engine.updateTracks({ eti });

    juce::AudioBuffer<float> inputBuffer(2, blockSize);
    juce::AudioBuffer<float> outputBuffer(2, blockSize);
    juce::MidiBuffer midiBuffer;

    for (int cycle = 0; cycle < 200; ++cycle) {
        ToggleRecordingCommand startCmd(engine);
        bool started = startCmd.execute(project);
        REQUIRE(started);
        REQUIRE(engine.isRecording());

        for (int b = 0; b < 5; ++b) {
            inputBuffer.clear();
            outputBuffer.clear();
            midiBuffer.clear();
            engine.processBlock(inputBuffer, outputBuffer, midiBuffer);
        }

        std::vector<AudioEngine::RecordedAudioFile> recFiles;
        engine.stopAudioRecording(recFiles);
        CommitRecordingCommand stopCmd({}, recFiles, &engine);
        bool stopped = stopCmd.execute(project);
        engine.setRecording(false);
        engine.setPlaying(false);
        REQUIRE(stopped);
        REQUIRE_FALSE(engine.isRecording());
    }

    tempDir.deleteRecursively();
}
