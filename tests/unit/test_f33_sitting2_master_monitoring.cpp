#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <engine/AudioEngine.h>
#include <shadow/ShadowState.h>
#include <ui/MasterEqCurveComponent.h>
#include <engine/AudioMeasurements.h>
#include <juce_audio_formats/juce_audio_formats.h>

#include "TestFixtures.h"

using namespace MusiqueBox;
using Catch::Approx;

TEST_CASE("F33 Sitting 2 - Master EQ Curve Component Verification", "[f33][master][eq_curve]") {
    MasterEqCurveComponent curveComp;

    // Default state: no EQ or bypassed EQ returns 0 dB across all frequencies
    REQUIRE(curveComp.getGainDbAtFrequency(100.0f) == Approx(0.0f).margin(0.02f));
    REQUIRE(curveComp.getGainDbAtFrequency(1000.0f) == Approx(0.0f).margin(0.02f));

    // Place an EQ with +6 dB boost at 1000 Hz
    InsertEffect eqFx;
    eqFx.id = "m_eq";
    eqFx.type = EffectType::EQ;
    eqFx.parameters["peak_freq"] = 1000.0f;
    eqFx.parameters["peak_gain"] = 6.0f;
    eqFx.parameters["peak_q"] = 1.0f;
    eqFx.parameters["hp_freq"] = 20.0f;
    eqFx.parameters["hp_q"] = 0.707f;

    curveComp.setEqEffect(eqFx);

    // Peak at 1000 Hz should be ~+6 dB
    float gainAtCenter = curveComp.getGainDbAtFrequency(1000.0f);
    REQUIRE(gainAtCenter == Approx(6.0f).margin(0.3f));

    // At 20 Hz (the HP cutoff frequency), Butterworth highpass magnitude is physically -3.01 dB
    float gainAtCutoff = curveComp.getGainDbAtFrequency(20.0f);
    REQUIRE(gainAtCutoff == Approx(-3.01f).margin(0.1f));

    // At 200 Hz, combined peak + highpass filter response is ~+0.266 dB
    float gainPassband = curveComp.getGainDbAtFrequency(200.0f);
    REQUIRE(gainPassband == Approx(0.266f).margin(0.02f));
}

TEST_CASE("F33 Sitting 2 - Rule 25 Proof: -20 LUFS Loudness Readout Fixture", "[f33][master][loudness][rule25]") {
    // Construct a 1 kHz sine wave audio buffer with peak amplitude A = sqrt(2) * 10^(-20/20) ~ 0.141421356f
    int sampleRate = 44100;
    int numSamples = 44100; // 1 second
    juce::AudioBuffer<float> buffer(2, numSamples);

    float amp = static_cast<float>(std::sqrt(2.0) * std::pow(10.0, -20.0 / 20.0)); // ~0.141421356f
    for (int s = 0; s < numSamples; ++s) {
        float val = amp * std::sin(2.0f * juce::MathConstants<float>::pi * 1000.0f * s / static_cast<float>(sampleRate));
        buffer.setSample(0, s, val);
        buffer.setSample(1, s, val);
    }

    AudioMeasurements meas = AudioMeasurementCalculator::compute(buffer, sampleRate, 2.0);

    // Assert that the computed rmsDbFS equals -20.0 dBFS within tolerance
    REQUIRE(meas.rmsDbFS == Approx(-20.0f).margin(0.1f));
    REQUIRE_FALSE(meas.silent);
    REQUIRE(meas.clippingCount == 0);
}

TEST_CASE("F33 Sitting 2 - Rule 25 Proof: Dim Monitoring vs render_to_file Bit-Identical Output", "[f33][master][dim][render][rule25]") {
    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_f33_test_" + juce::String(juce::Random::getSystemRandom().nextInt()));
    tempDir.createDirectory();

    ProjectState project;
    project.sandboxProjectRoot = tempDir.getFullPathName().toStdString();
    project.bpm = 120.0;

    // Create an audio track with rendered test tone
    Track track;
    track.id = "trk_1";
    track.name = "Audio Tone";
    track.type = TrackType::Audio;
    track.volumeDb = 0.0f;
    project.tracks.push_back(track);

    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;

    juce::File file1 = tempDir.getChildFile("render_undimmed.wav");
    juce::File file2 = tempDir.getChildFile("render_dimmed.wav");

    // 1. Render to file with masterDimmed = false
    project.masterDimmed = false;
    bool r1Ok = stack.executeDirect(std::make_unique<RenderToFileCommand>(file1.getFullPathName().toStdString(), 0.0, 4.0, 44100, 16), project);
    REQUIRE(r1Ok);
    REQUIRE(file1.existsAsFile());

    // 2. Set masterDimmed = true via command
    // F33c s3 rule 2 deleted SetMonitorDimCommand, the dead second dim command.
    // The assertion below is unchanged: dim must not reach a rendered file.
    bool dimOk = stack.executeCommand(std::make_unique<SetMasterDimCommand>(engine, true), project);
    REQUIRE(dimOk);
    REQUIRE(project.masterDimmed);

    // 3. Render to file with masterDimmed = true
    bool r2Ok = stack.executeDirect(std::make_unique<RenderToFileCommand>(file2.getFullPathName().toStdString(), 0.0, 4.0, 44100, 16), project);
    REQUIRE(r2Ok);
    REQUIRE(file2.existsAsFile());

    // Read both rendered files and assert they are BIT-IDENTICAL
    juce::AudioFormatManager formatManager;
    formatManager.registerBasicFormats();

    std::unique_ptr<juce::AudioFormatReader> reader1(formatManager.createReaderFor(file1));
    std::unique_ptr<juce::AudioFormatReader> reader2(formatManager.createReaderFor(file2));

    REQUIRE(reader1 != nullptr);
    REQUIRE(reader2 != nullptr);
    REQUIRE(reader1->lengthInSamples == reader2->lengthInSamples);
    REQUIRE(reader1->numChannels == reader2->numChannels);

    juce::AudioBuffer<float> buf1(static_cast<int>(reader1->numChannels), static_cast<int>(reader1->lengthInSamples));
    juce::AudioBuffer<float> buf2(static_cast<int>(reader2->numChannels), static_cast<int>(reader2->lengthInSamples));

    reader1->read(&buf1, 0, static_cast<int>(reader1->lengthInSamples), 0, true, true);
    reader2->read(&buf2, 0, static_cast<int>(reader2->lengthInSamples), 0, true, true);

    bool bitIdentical = true;
    for (int ch = 0; ch < buf1.getNumChannels(); ++ch) {
        for (int s = 0; s < buf1.getNumSamples(); ++s) {
            if (buf1.getSample(ch, s) != buf2.getSample(ch, s)) {
                bitIdentical = false;
                break;
            }
        }
    }
    REQUIRE(bitIdentical);

    // Clean up temporary files
    tempDir.deleteRecursively();
}

TEST_CASE("F33 Sitting 2 - Live Monitor Path: Dim, Mono, and Clip Indicator", "[f33][master][dim][mono][clip]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;

    engine.prepareToPlay(44100.0, 512);

    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_f33_mon_" + juce::String(juce::Random::getSystemRandom().nextInt()));
    tempDir.createDirectory();

    // Create a 512-sample reference WAV file (L=0.5, R=0.5) for normal/dim tests
    juce::File normFile = tempDir.getChildFile("norm_src.wav");
    {
        juce::WavAudioFormat wavFormat;
        std::unique_ptr<juce::AudioFormatWriter> writer(wavFormat.createWriterFor(new juce::FileOutputStream(normFile), 44100.0, 2, 16, {}, 0));
        juce::AudioBuffer<float> b(2, 512);
        for (int s = 0; s < 512; ++s) {
            b.setSample(0, s, 0.5f);
            b.setSample(1, s, 0.5f);
        }
        writer->writeFromAudioSampleBuffer(b, 0, 512);
    }

    // Create a 512-sample reference WAV file (L=1.0, R=0.0) for mono test
    juce::File monoFile = tempDir.getChildFile("mono_src.wav");
    {
        juce::WavAudioFormat wavFormat;
        std::unique_ptr<juce::AudioFormatWriter> writer(wavFormat.createWriterFor(new juce::FileOutputStream(monoFile), 44100.0, 2, 16, {}, 0));
        juce::AudioBuffer<float> b(2, 512);
        for (int s = 0; s < 512; ++s) {
            b.setSample(0, s, 1.0f);
            b.setSample(1, s, 0.0f);
        }
        writer->writeFromAudioSampleBuffer(b, 0, 512);
    }

    // Create a 512-sample reference WAV file (L=1.5, R=1.5) for clip test
    juce::File clipFile = tempDir.getChildFile("clip_src.wav");
    {
        juce::WavAudioFormat wavFormat;
        std::unique_ptr<juce::AudioFormatWriter> writer(wavFormat.createWriterFor(new juce::FileOutputStream(clipFile), 44100.0, 2, 16, {}, 0));
        juce::AudioBuffer<float> b(2, 512);
        for (int s = 0; s < 512; ++s) {
            b.setSample(0, s, 1.5f);
            b.setSample(1, s, 1.5f);
        }
        writer->writeFromAudioSampleBuffer(b, 0, 512);
    }

    juce::AudioBuffer<float> inBuf(2, 512);
    juce::MidiBuffer midiBuf;

    // Process normal (undimmed)
    engine.loadReferenceTrack(normFile.getFullPathName().toStdString());
    engine.setReferenceTrackActive(true);
    // F33c s3: a reference is heard only while the transport runs, so this case
    // presses play the way a person has to. Every assertion below is unchanged --
    // all three fixture files hold one constant value for their whole length, so
    // the magnitudes do not depend on where in the file the playhead is.
    engine.setPlaying(true);
    engine.setMasterDimmed(false);

    juce::AudioBuffer<float> outBufNormal(2, 512);
    engine.processBlock(inBuf, outBufNormal, midiBuf);
    float normMag = outBufNormal.getMagnitude(0, 512);

    // Process dimmed (-20 dB gain)
    engine.setMasterDimmed(true);
    juce::AudioBuffer<float> outBufDimmed(2, 512);
    engine.processBlock(inBuf, outBufDimmed, midiBuf);
    float dimMag = outBufDimmed.getMagnitude(0, 512);

    // Assert dimmed magnitude is 0.1x of normal magnitude (-20 dB)
    float expectedDimMag = normMag * juce::Decibels::decibelsToGain(-20.0f);
    REQUIRE(dimMag == Approx(expectedDimMag).margin(0.01f));

    // Process Mono Summing
    engine.loadReferenceTrack(monoFile.getFullPathName().toStdString());
    engine.setMasterDimmed(false);
    engine.setMasterMono(true);

    juce::AudioBuffer<float> monoOut(2, 512);
    engine.processBlock(inBuf, monoOut, midiBuf);

    float lSample = monoOut.getSample(0, 0);
    float rSample = monoOut.getSample(1, 0);
    REQUIRE(lSample == Approx(0.5f).margin(0.01f));
    REQUIRE(rSample == Approx(0.5f).margin(0.01f));

    // Test Master Clip Indicator & Reset
    engine.setMasterMono(false);
    engine.loadReferenceTrack(clipFile.getFullPathName().toStdString());
    // F68: the clip light reads the mix, before Mono. The mono step's left channel is
    // a full-scale 1.0 -- a real full-scale peak in the mix, which Mono used to hide by
    // halving it before the meter. Clear the latch so this step proves the over below.
    REQUIRE(engine.hasMasterClipped());
    engine.resetMasterClip();
    REQUIRE_FALSE(engine.hasMasterClipped());

    juce::AudioBuffer<float> clipOut(2, 512);
    engine.processBlock(inBuf, clipOut, midiBuf);
    REQUIRE(engine.hasMasterClipped());

    // Reset clip
    bool resetOk = stack.executeDirect(std::make_unique<ResetMasterClipCommand>(engine), project);
    REQUIRE(resetOk);
    REQUIRE_FALSE(engine.hasMasterClipped());

    tempDir.deleteRecursively();
}

TEST_CASE("F33 Sitting 2 - Reference Track A/B and Loudness Matching", "[f33][master][reference_track]") {
    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_f33_ref_" + juce::String(juce::Random::getSystemRandom().nextInt()));
    tempDir.createDirectory();

    juce::File refFile = tempDir.getChildFile("reference_track.wav");

    // Write a reference track WAV file at -10 dBFS RMS
    {
        juce::WavAudioFormat wavFormat;
        std::unique_ptr<juce::AudioFormatWriter> writer(wavFormat.createWriterFor(new juce::FileOutputStream(refFile), 44100.0, 2, 16, {}, 0));
        REQUIRE(writer != nullptr);

        int samples = 44100;
        juce::AudioBuffer<float> refBuf(2, samples);
        float amp = static_cast<float>(std::sqrt(2.0) * std::pow(10.0, -10.0 / 20.0)); // -10 dBFS RMS
        for (int s = 0; s < samples; ++s) {
            float val = amp * std::sin(2.0f * juce::MathConstants<float>::pi * 440.0f * s / 44100.0f);
            refBuf.setSample(0, s, val);
            refBuf.setSample(1, s, val);
        }
        writer->writeFromAudioSampleBuffer(refBuf, 0, samples);
    }

    ProjectState project;
    project.sandboxProjectRoot = tempDir.getFullPathName().toStdString();
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;

    // Import Reference Track
    bool importOk = stack.executeCommand(std::make_unique<ImportReferenceTrackCommand>(engine, refFile.getFullPathName().toStdString()), project);
    REQUIRE(importOk);
    // CORRECTED by F33c s3, not loosened. This line asserted that the project
    // stores the ABSOLUTE path it was handed, and it has been red since R22
    // sitting 1 rule 2 made a stored reference relative so a project folder can
    // be moved to another machine and still play. The promise is "the file came
    // into the project", so that is what is asserted: a relative reference that
    // resolves to a real file. Its failure was hiding the two assertions below
    // it -- the ones this sitting's rule 1 turns green.
    // The promise is RELATIVE and RESOLVABLE, and no more than that. An earlier
    // version of this correction required an "audio/" prefix and was red for a
    // second reason: this fixture's source file already sits inside the project
    // root, so ingestAsset stores "reference_track.wav" with no subfolder. The
    // subfolder is where a file imported from OUTSIDE lands; it is not the rule.
    REQUIRE_FALSE(juce::File::isAbsolutePath(juce::String(project.referenceTrackPath)));
    REQUIRE(resolveAssetPath(project.referenceTrackPath, project).existsAsFile());
    REQUIRE(engine.getReferenceTrackBuffer().getNumSamples() > 0);

    // CORRECTED by F33c s3. Everything below here had never run: the assertion
    // above it was red from the day R22 made stored references relative, and a
    // failing REQUIRE ends the case. What was written could not have passed
    // either -- it toggled A/B ON, which the import did for you at the time, and
    // then required undo to leave it OFF, when undo restores the state before
    // the command and that state was ON.
    //
    // Loading no longer switches you to it at all (F33c s3, after Sowily loaded a
    // reference and it started playing at him). So the case now turns A/B on
    // deliberately, which is what a person does, and undoes THAT.
    REQUIRE_FALSE(project.referenceTrackActive);   // loading is not listening

    bool onOk = stack.executeCommand(std::make_unique<SetReferenceTrackActiveCommand>(engine, true), project);
    REQUIRE(onOk);
    REQUIRE(project.referenceTrackActive);
    REQUIRE(engine.isReferenceTrackActive());

    // undoAndSync, not UndoStack::undo: undo restores a JSON snapshot and runs
    // no command's undo(), so the engine only hears about it through the door
    // the Undo button uses (F33c s3).
    REQUIRE(undoAndSync(stack, project, engine));
    REQUIRE_FALSE(project.referenceTrackActive);
    REQUIRE_FALSE(engine.isReferenceTrackActive());

    REQUIRE(redoAndSync(stack, project, engine));
    REQUIRE(project.referenceTrackActive);
    REQUIRE(engine.isReferenceTrackActive());

    // Clean up temporary files
    tempDir.deleteRecursively();
}

TEST_CASE("F33 Sitting 2 - Master Bus ShadowState Serialization Round-trip", "[f33][master][serialization]") {
    ProjectState project;
    project.masterDimmed = true;
    project.masterMono = true;
    project.referenceTrackPath = "assets/reference/test_song.wav";
    project.referenceTrackGainDb = -4.5f;
    project.referenceTrackActive = true;
    project.referenceTrackMatched = true;

    std::string jsonStr = serializeProject(project, 0.0, false);
    REQUIRE_FALSE(jsonStr.empty());

    ProjectState restored;
    bool ok = deserializeProject(jsonStr, restored);
    REQUIRE(ok);

    REQUIRE(restored.masterDimmed == true);
    REQUIRE(restored.masterMono == true);
    REQUIRE(restored.referenceTrackPath == "assets/reference/test_song.wav");
    REQUIRE(restored.referenceTrackGainDb == Approx(-4.5f));
    REQUIRE(restored.referenceTrackActive == true);
    REQUIRE(restored.referenceTrackMatched == true);
}
