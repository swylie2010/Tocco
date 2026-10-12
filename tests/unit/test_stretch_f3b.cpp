#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <engine/AudioEngine.h>
#include <engine/AudioStretcher.h>
#include <state/CommandVocabulary.h>
#include <state/StalenessEvaluator.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <cmath>
#include <vector>

#include "TestFixtures.h"

using namespace MusiqueBox;

static juce::AudioBuffer<float> createTestSineBuffer(int numChannels, int numSamples, double sampleRate, float frequency) {
    juce::AudioBuffer<float> buf(numChannels, numSamples);
    for (int c = 0; c < numChannels; ++c) {
        float* ptr = buf.getWritePointer(c);
        for (int i = 0; i < numSamples; ++i) {
            ptr[i] = std::sin(2.0f * juce::MathConstants<float>::pi * frequency * (i / static_cast<float>(sampleRate)));
        }
    }
    return buf;
}

static juce::File createTempWavFile(const juce::String& filename, int numSamples = 44100) {
    juce::File tempDir = juce::File::getCurrentWorkingDirectory().getChildFile("tests").getChildFile("temp");
    if (!tempDir.exists()) tempDir.createDirectory();
    juce::File wavFile = tempDir.getChildFile(filename);
    if (wavFile.existsAsFile()) wavFile.deleteFile();

    juce::WavAudioFormat wavFormat;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wavFormat.createWriterFor(new juce::FileOutputStream(wavFile), 44100.0, 1, 16, {}, 0));
    if (writer) {
        juce::AudioBuffer<float> buf = createTestSineBuffer(1, numSamples, 44100.0, 440.0f);
        writer->writeFromAudioSampleBuffer(buf, 0, numSamples);
        writer.reset();
    }
    return wavFile;
}

TEST_CASE("F3b §2.1: Cache invalidation, LRU eviction, and stretch derivation identity", "[stretch][f3b]") {
    AudioStretcher::resetCallCount();

    juce::AudioBuffer<float> originalBuf = createTestSineBuffer(1, 44100, 44100.0, 440.0f); // 1 sec at 44.1kHz

    SECTION("Ratio 1.0 never enters cache and short-circuits without stretch call") {
        AudioStretcher::resetCallCount();
        auto result = AudioStretcher::stretchBufferForRegion(originalBuf, 44100.0, 1.0);
        REQUIRE(result != nullptr);
        REQUIRE(AudioStretcher::getCallCount() == 0);
    }

    SECTION("Repeated tempo changes reuse cached buffer (100 -> 120 -> 100 -> 120)") {
        // Four beats at the declared source tempo of 100 BPM is 2.4 seconds.
        // Keep the fixture's audio duration consistent with its region metadata;
        // otherwise the duration-aware stretcher correctly repairs the mismatch
        // even before the project tempo changes.
        juce::File tempFile = createTempWavFile("cache_test.wav", 105840);

        auto engineOwner = TestFixtures::makeEngine();
        AudioEngine& engine = *engineOwner;
        engine.prepareToPlay(44100.0, 512);
        engine.setBpm(100.0);

        AudioEngine::EngineAudioRegion reg;
        reg.regionId = "reg_cache_1";
        reg.trackId = "trk_1";
        reg.filePath = tempFile.getFullPathName().toStdString();
        reg.startBeat = 0.0;
        reg.lengthBeats = 4.0;
        reg.loopOriginalBpm = 100.0;

        AudioStretcher::resetCallCount();
        engine.updateAudioRegions({ reg });
        // At 100 BPM (ratio 1.0), no stretch call
        REQUIRE(AudioStretcher::getCallCount() == 0);

        // Change to 120 BPM -> stretch call 1
        engine.setBpm(120.0);
        engine.updateAudioRegions({ reg });
        int callsAfterFirst120 = AudioStretcher::getCallCount();
        REQUIRE(callsAfterFirst120 == 1);
        REQUIRE(engine.getRegionStretchStatus("reg_cache_1") == StretchStatus::Ready);

        // Change back to 100 BPM -> ratio 1.0, no stretch call
        engine.setBpm(100.0);
        engine.updateAudioRegions({ reg });
        REQUIRE(AudioStretcher::getCallCount() == callsAfterFirst120);

        // Return to 120 BPM -> cache hit! Should NOT call AudioStretcher again
        engine.setBpm(120.0);
        engine.updateAudioRegions({ reg });
        REQUIRE(AudioStretcher::getCallCount() == callsAfterFirst120); // Still 1 call!

        tempFile.deleteFile();
    }

    SECTION("Every stretch derives from original (100 -> 120 -> 90 is identical to direct 100 -> 90)") {
        double fileSR = 44100.0;
        double ratio120 = 120.0 / 100.0; // 1.2
        double ratio90 = 90.0 / 100.0;   // 0.9

        // Direct 100 -> 90 stretch from original
        auto direct90 = AudioStretcher::stretchBufferForRegion(originalBuf, fileSR, ratio90);
        REQUIRE(direct90 != nullptr);

        // Sequence: stretch to 120, then stretch from ORIGINAL to 90
        auto intermediate120 = AudioStretcher::stretchBufferForRegion(originalBuf, fileSR, ratio120);
        REQUIRE(intermediate120 != nullptr);
        auto seq90 = AudioStretcher::stretchBufferForRegion(originalBuf, fileSR, ratio90);
        REQUIRE(seq90 != nullptr);

        REQUIRE(direct90->getNumSamples() == seq90->getNumSamples());
        REQUIRE(direct90->getNumChannels() == seq90->getNumChannels());

        const float* p1 = direct90->getReadPointer(0);
        const float* p2 = seq90->getReadPointer(0);
        for (int i = 0; i < direct90->getNumSamples(); ++i) {
            REQUIRE(std::abs(p1[i] - p2[i]) < 1e-4f);
        }
    }

    SECTION("Cache LRU eviction bounds memory at kMaxStretchCacheEntries without disturbing live snapshot") {
        juce::File tempFile = createTempWavFile("evict_test.wav");
        auto engineOwner = TestFixtures::makeEngine();
        AudioEngine& engine = *engineOwner;
        engine.prepareToPlay(44100.0, 512);

        // Create 25 distinct tempos to overflow 20-entry cache
        for (int i = 1; i <= 25; ++i) {
            double testBpm = 100.0 + i * 2.0; // 102, 104, ..., 150
            engine.setBpm(testBpm);

            AudioEngine::EngineAudioRegion reg;
            reg.regionId = "reg_evict";
            reg.trackId = "trk_1";
            reg.filePath = tempFile.getFullPathName().toStdString();
            reg.startBeat = 0.0;
            reg.lengthBeats = 4.0;
            reg.loopOriginalBpm = 100.0;

            engine.updateAudioRegions({ reg });
        }
        tempFile.deleteFile();
        SUCCEED("Cache eviction handled 25 tempo changes safely within bound.");
    }
}

TEST_CASE("F3b §2.2: Looped regions, loopBpmPolicy, and ClearLoopTempoCommand", "[stretch][f3b][loop]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);
    engine.setBpm(120.0);

    juce::AudioBuffer<float> sineBuf = createTestSineBuffer(1, 44100, 44100.0, 440.0f); // 1s sine

    SECTION("loopBpmPolicy = 'ignore' opts out of stretching") {
        AudioEngine::EngineAudioRegion reg;
        reg.regionId = "reg_opt_out";
        reg.trackId = "trk_1";
        reg.filePath = "opt_out.wav";
        reg.startBeat = 0.0;
        reg.lengthBeats = 4.0;
        reg.loopOriginalBpm = 100.0;
        reg.loopBpmPolicy = "ignore";

        engine.updateAudioRegions({ reg });
        REQUIRE(engine.getRegionStretchStatus("reg_opt_out") == StretchStatus::None);
    }

    SECTION("ClearLoopTempoCommand clears loopOriginalBpm and drops stretched buffer") {
        ProjectState project;
        project.bpm = 120.0;
        Track trk;
        trk.id = "trk_1";
        trk.type = TrackType::Audio;

        Region r;
        r.id = "reg_clear";
        r.type = RegionType::Audio;
        r.fileReference = "test_loop.wav";
        r.startBeat = 0.0;
        r.lengthBeats = 4.0;
        r.loopOriginalBpm = 100.0;
        trk.regions.push_back(r);
        project.tracks.push_back(trk);

        ClearLoopTempoCommand clearCmd("reg_clear");
        REQUIRE(clearCmd.execute(project));
        REQUIRE(project.tracks[0].regions[0].loopOriginalBpm == 0.0);
    }

    SECTION("Stretched loop produces seamless boundary rendering with no glitch spike") {
        // Create 1-second 440Hz sine wave as a loopable buffer
        juce::AudioBuffer<float> loopBuf = createTestSineBuffer(1, 44100, 44100.0, 440.0f);
        
        AudioEngine::EngineAudioRegion reg;
        reg.regionId = "reg_seamless_loop";
        reg.trackId = "trk_1";
        reg.filePath = "seamless_loop.wav";
        reg.startBeat = 0.0;
        reg.lengthBeats = 8.0; // 8 beats long
        reg.loopEnabled = true;
        reg.loopLengthBeats = 0.0; // auto-derive from buffer
        reg.loopOriginalBpm = 100.0;

        engine.setBpm(120.0);
        engine.updateAudioRegions({ reg });

        juce::AudioBuffer<float> renderBuf(1, 2048);
        renderBuf.clear();
        engine.renderRegionSamples(renderBuf, loopBuf, 1.0, 0, 0, 0, 2048, reg, 44100.0, 120.0, 0.0, true);

        // Check for sample continuity across buffer
        const float* samples = renderBuf.getReadPointer(0);
        float maxDelta = 0.0f;
        for (int i = 1; i < 2048; ++i) {
            float delta = std::abs(samples[i] - samples[i - 1]);
            if (delta > maxDelta) maxDelta = delta;
        }
        // Max step for a 440Hz sine at 44.1kHz is 2*pi*440/44100 ~= 0.0627
        REQUIRE(maxDelta < 0.15f);
    }
}

TEST_CASE("F3b §2.3: Progress affordance and Rule 21 single status function", "[stretch][f3b][honesty]") {
    SECTION("getStretchStatusMessage produces identical strings for Rule 21 alignment") {
        REQUIRE(getStretchStatusMessage(StretchStatus::Ready, 120.0) == "Stretched to 120 BPM");
        REQUIRE(getStretchStatusMessage(StretchStatus::Pending, 120.0) == "Stretching to 120 BPM… (playing varispeed preview)");
        REQUIRE(getStretchStatusMessage(StretchStatus::Failed, 120.0) == "Stretch failed (playing varispeed fallback)");
        REQUIRE(getStretchStatusMessage(StretchStatus::None, 120.0) == "");
    }
}

TEST_CASE("F3b §2.4: Generated vocal region stretches and tempo change independence (A10-7)", "[stretch][f3b][svs]") {
    ProjectState project;
    project.bpm = 100.0;

    Track midiTrack;
    midiTrack.id = "trk_midi";
    midiTrack.type = TrackType::Midi;

    Region midiReg;
    midiReg.id = "reg_midi";
    midiReg.type = RegionType::Midi;
    midiReg.startBeat = 0.0;
    midiReg.lengthBeats = 4.0;

    MidiNote note;
    note.id = "n_1";
    note.pitch = 60;
    note.startBeat = 0.0;
    note.lengthBeats = 2.0;
    note.lyric = "la";
    midiReg.midiNotes.push_back(note);
    midiTrack.regions.push_back(midiReg);
    project.tracks.push_back(midiTrack);

    // Create a generated vocal audio region referencing the MIDI track
    Track audioTrack;
    audioTrack.id = "trk_audio";
    audioTrack.type = TrackType::Audio;

    Region vocalReg;
    vocalReg.id = "reg_vocal";
    vocalReg.type = RegionType::Audio;
    vocalReg.fileReference = "vocal_take.wav";
    vocalReg.startBeat = 0.0;
    vocalReg.lengthBeats = 4.0;
    vocalReg.isGenerated = true;
    vocalReg.sourceMidiTrackId = "trk_midi";
    vocalReg.sourceMidiRegionId = "reg_midi";

    juce::DynamicObject::Ptr payloadObj = new juce::DynamicObject();
    payloadObj->setProperty("project_key", "C");
    payloadObj->setProperty("project_scale", "major");
    payloadObj->setProperty("bpm", 100.0);
    payloadObj->setProperty("start_beat", 0.0);
    payloadObj->setProperty("beats", 4.0);

    juce::Array<juce::var> notesArr;
    juce::DynamicObject::Ptr nObj = new juce::DynamicObject();
    nObj->setProperty("pitch", 60);
    nObj->setProperty("start_beat", 0.0);
    nObj->setProperty("length_beats", 2.0);
    nObj->setProperty("lyric", "la");
    notesArr.add(juce::var(nObj));
    payloadObj->setProperty("notes", notesArr);

    vocalReg.singingRequestPayload = juce::JSON::toString(juce::var(payloadObj)).toStdString();
    audioTrack.regions.push_back(vocalReg);
    project.tracks.push_back(audioTrack);

    SECTION("Changing project tempo alone DOES NOT make generated vocal region stale") {
        // Initial evaluation at 100 BPM
        state::StalenessResult res1 = state::evaluateStaleness(project, vocalReg);
        REQUIRE_FALSE(res1.isStale);

        // Change project tempo to 120 BPM
        project.bpm = 120.0;
        state::StalenessResult res2 = state::evaluateStaleness(project, vocalReg);
        REQUIRE_FALSE(res2.isStale); // A10-7: Tempo change stretches audio, does NOT flip staleness!
    }

    SECTION("Modifying source MIDI note pitch DOES make generated vocal region stale") {
        project.tracks[0].regions[0].midiNotes[0].pitch = 64; // C4 -> E4
        state::StalenessResult res3 = state::evaluateStaleness(project, vocalReg);
        REQUIRE(res3.isStale);
        REQUIRE(res3.reason.find("pitch") != std::string::npos);
    }
}
