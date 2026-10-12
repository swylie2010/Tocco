#include <catch2/catch_test_macros.hpp>
#include <juce_core/juce_core.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include "engine/AudioEngine.h"
#include "state/CommandVocabulary.h"
#include "state/StateModels.h"
#include <chrono>
#include <map>
#include <set>
#include <vector>
#include <string>

#include "TestFixtures.h"

using namespace MusiqueBox;

namespace {

// A pitch the pack maps, taken from the middle of the key centres it declares.
// Reading the range out of the .sfz is what a musician does with an unfamiliar
// instrument; assuming middle C is what a test does when every instrument happens
// to be the same file. Returns 60 only if the file declares nothing, in which case
// the caller's REQUIRE(triggered) should and will fail.
int firstMappedPitch(const juce::File& sfzFile) {
    juce::StringArray lines;
    sfzFile.readLines(lines);
    juce::Array<int> centres;
    for (const auto& line : lines) {
        // Split into whitespace-separated tokens and match whole opcode names.
        // A substring search for "key=" also finds it inside "lokey=" and "hikey=",
        // which would mix range bounds in with key centres and pick a pitch the
        // pack does not necessarily have a sample for.
        juce::StringArray tokens;
        tokens.addTokens(line, " \t", "");
        for (const auto& token : tokens) {
            juce::String value;
            if (token.startsWith("pitch_keycenter=")) {
                value = token.fromFirstOccurrenceOf("=", false, false);
            } else if (token.startsWith("key=")) {
                value = token.fromFirstOccurrenceOf("=", false, false);
            } else {
                continue;
            }
            if (!value.containsOnly("0123456789") || value.isEmpty()) continue;
            int pitch = value.getIntValue();
            if (pitch >= 0 && pitch <= 127) centres.add(pitch);
        }
    }
    if (centres.isEmpty()) return 60;
    centres.sort();
    return centres[centres.size() / 2];
}

}  // namespace

TEST_CASE("F23 Sitting 3: All Eleven Instrument Categories Present", "[f23][sitting3]") {
    juce::File rootDir = juce::File::getCurrentWorkingDirectory();
    juce::File soundsDir = rootDir.getChildFile("assets").getChildFile("sounds");
    if (!soundsDir.exists()) {
        soundsDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                        .getParentDirectory()
                        .getChildFile("assets")
                        .getChildFile("sounds");
    }
    REQUIRE(soundsDir.isDirectory());

    std::map<std::string, int> categoryCounts;
    std::vector<std::string> requiredCategories = {
        "Acoustic Piano", "Electric Piano", "Acoustic Guitar", "Electric Guitar",
        "Bass",           "Drum Kits",      "Strings",         "Brass",
        "Organ",          "Synth Lead",     "Synth Pad"
    };

    for (const auto& cat : requiredCategories) {
        categoryCounts[cat] = 0;
    }

    juce::Array<juce::File> sfzFiles;
    soundsDir.findChildFiles(sfzFiles, juce::File::TypesOfFileToFind::findFiles, true, "*.sfz");
    REQUIRE(sfzFiles.size() >= 11);

    for (const auto& f : sfzFiles) {
        std::string parentFolder = f.getParentDirectory().getFileName().toStdString();
        std::string catName = "Uncategorized";
        if (parentFolder == "acoustic_piano") catName = "Acoustic Piano";
        else if (parentFolder == "electric_piano") catName = "Electric Piano";
        else if (parentFolder == "acoustic_guitar") catName = "Acoustic Guitar";
        else if (parentFolder == "electric_guitar") catName = "Electric Guitar";
        else if (parentFolder == "bass") catName = "Bass";
        else if (parentFolder == "drum_kit") catName = "Drum Kits";
        else if (parentFolder == "strings") catName = "Strings";
        else if (parentFolder == "brass") catName = "Brass";
        else if (parentFolder == "organ") catName = "Organ";
        else if (parentFolder == "synth_lead") catName = "Synth Lead";
        else if (parentFolder == "synth_pad") catName = "Synth Pad";

        juce::StringArray lines;
        f.readLines(lines);
        for (const auto& line : lines) {
            if (line.startsWith("//+ Category:")) {
                catName = line.substring(13).trim().toStdString();
            }
        }
        categoryCounts[catName]++;
    }

    for (const auto& reqCat : requiredCategories) {
        INFO("Checking required category: " << reqCat);
        REQUIRE(categoryCounts[reqCat] >= 1);
    }
}

TEST_CASE("F23 Sitting 3: Every Instrument Pack Loads Within 5,000 ms and Renders a Playable Pitch", "[f23][sitting3]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);

    juce::File rootDir = juce::File::getCurrentWorkingDirectory();
    juce::File soundsDir = rootDir.getChildFile("assets").getChildFile("sounds");
    if (!soundsDir.exists()) {
        soundsDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                        .getParentDirectory()
                        .getChildFile("assets")
                        .getChildFile("sounds");
    }
    REQUIRE(soundsDir.isDirectory());

    juce::Array<juce::File> sfzFiles;
    soundsDir.findChildFiles(sfzFiles, juce::File::TypesOfFileToFind::findFiles, true, "*.sfz");
    REQUIRE(sfzFiles.size() >= 11);

    int trackIdx = 0;
    for (const auto& sfzFile : sfzFiles) {
        std::string sfzPath = sfzFile.getFullPathName().toStdString();
        INFO("Testing SFZ instrument pack: " << sfzFile.getFileName().toStdString());

        auto start = std::chrono::steady_clock::now();
        std::string errorMsg;
        bool loaded = engine.loadSFZFileForTrack(trackIdx, sfzPath, &errorMsg);
        auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count();

        // Same reason as F22: a refusal must name its cause, or a busy machine and
        // a genuinely broken pack are indistinguishable in the log.
        INFO("elapsedMs=" << elapsedMs << " error=" << errorMsg);
        REQUIRE(loaded);
        REQUIRE(errorMsg.empty());
        REQUIRE(elapsedMs <= 5000);

        // Play a note the instrument ACTUALLY HAS, read from its own .sfz.
        //
        // This used to demand middle C from every melodic pack, with one hard-coded
        // exception for drum_kit. That held only because six of the eleven sound sets
        // were a single sample mapped lokey=0 hikey=127, so every key was middle C by
        // construction. F47 replaced them with real instruments, and a real instrument
        // has a range: FingerBassYR spans MIDI 26-45, and a bass guitar is not broken
        // for declining to play a note four semitones above its top string.
        const int playablePitch = firstMappedPitch(sfzFile);
        INFO("pitch chosen from the pack's own key mapping: " << playablePitch);
        bool triggered = engine.triggerSampledNote(trackIdx, playablePitch, 0.8f, 0, 0.01f, 0.2f, 0.8f, 0.3f, 0.0);
        REQUIRE(triggered);

        juce::AudioBuffer<float> buffer(2, 512);
        buffer.clear();
        juce::AudioBuffer<float> dummyInput(2, 512);
        dummyInput.clear();
        juce::MidiBuffer dummyMidi;

        engine.processBlock(dummyInput, buffer, dummyMidi);

        float peakMagnitude = buffer.getMagnitude(0, 512);
        INFO("Rendered peak magnitude for " << sfzFile.getFileName().toStdString() << ": " << peakMagnitude);
        REQUIRE(peakMagnitude > 0.001f); // Silence is a failed instrument, not a quiet one!
    }
}

TEST_CASE("F23 Sitting 3: SetTrackInstrumentCommand Undo Restores Sample-Identical Audio Render", "[f23][sitting3]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);

    ProjectState project;
    Track t;
    t.id = "track_1";
    t.name = "Instrument Track";
    t.type = TrackType::Midi;
    t.synthWaveShape = 4;
    t.sfzPath = "assets/sounds/acoustic_piano/PianoFB small 20200401.sfz";
    t.isArmed = true;
    project.tracks.push_back(t);

    std::string err;
    REQUIRE(syncEngineTracks(project, engine, &err));

    int meterIdx = engine.getMeterIndexForTrack("track_1");
    REQUIRE(meterIdx >= 0);
    REQUIRE(engine.loadSFZFileForTrack(meterIdx, project.tracks[0].sfzPath, &err));

    // Initial render
    engine.setPlaying(true);
    engine.clearVoices();
    juce::AudioBuffer<float> dummyInput(2, 512);
    dummyInput.clear();
    juce::MidiBuffer dummyMidi;
    juce::AudioBuffer<float> flushBuf(2, 512);
    engine.processBlock(dummyInput, flushBuf, dummyMidi);

    REQUIRE(engine.triggerSampledNote(meterIdx, 60, 0.8f, 0, 0.01f, 0.2f, 0.8f, 0.3f, 0.0));
    juce::AudioBuffer<float> renderBefore(2, 512);
    renderBefore.clear();

    engine.processBlock(dummyInput, renderBefore, dummyMidi);

    float peakBefore = renderBefore.getMagnitude(0, 512);
    REQUIRE(peakBefore > 0.001f);

    // Apply SetTrackInstrumentCommand to change instrument to Electric Guitar
    // F47 replaced ElectricGuitar.sfz -- one synthesised sample mapped across the
    // whole keyboard -- with the FreePats recording. The command under test does not
    // care which instrument it is, only that the file exists and loads.
    const std::string kElectricGuitarSfz =
        "assets/sounds/electric_guitar/EGuitarFSBS-clean bridge small 20260807.sfz";
    SetTrackInstrumentCommand setCmd(&engine, "track_1", kElectricGuitarSfz);
    REQUIRE(setCmd.execute(project));
    REQUIRE(project.tracks[0].sfzPath == kElectricGuitarSfz);

    // Undo command
    REQUIRE(setCmd.undo(project));
    REQUIRE(project.tracks[0].sfzPath == "assets/sounds/acoustic_piano/PianoFB small 20200401.sfz");
    REQUIRE(syncEngineTracks(project, engine, &err));
    REQUIRE(engine.loadSFZFileForTrack(meterIdx, project.tracks[0].sfzPath, &err));

    // Render after undo
    engine.clearVoices();
    engine.processBlock(dummyInput, flushBuf, dummyMidi);

    REQUIRE(engine.triggerSampledNote(meterIdx, 60, 0.8f, 0, 0.01f, 0.2f, 0.8f, 0.3f, 0.0));
    juce::AudioBuffer<float> renderAfterUndo(2, 512);
    renderAfterUndo.clear();

    engine.processBlock(dummyInput, renderAfterUndo, dummyMidi);

    float maxDiff = 0.0f;
    for (int ch = 0; ch < renderBefore.getNumChannels(); ++ch) {
        for (int s = 0; s < 512; ++s) {
            float diff = std::abs(renderBefore.getSample(ch, s) - renderAfterUndo.getSample(ch, s));
            if (diff > maxDiff) maxDiff = diff;
        }
    }
    REQUIRE(maxDiff < 1e-6f);
}

TEST_CASE("F23 Sitting 3: Instrument Load Error Handling", "[f23][sitting3]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);

    std::string errorMsg;
    bool result = engine.loadSFZFileForTrack(0, "assets/sounds/non_existent/Missing.sfz", &errorMsg);
    REQUIRE_FALSE(result);
    REQUIRE_FALSE(errorMsg.empty());
    REQUIRE(errorMsg.find("does not exist") != std::string::npos);

    // Test empty/malformed SFZ
    juce::File tempFile = juce::File::getCurrentWorkingDirectory().getChildFile("temp_malformed.sfz");
    tempFile.replaceWithText("// empty sfz with no regions");

    result = engine.loadSFZFileForTrack(0, tempFile.getFullPathName().toStdString(), &errorMsg);
    tempFile.deleteFile();

    REQUIRE_FALSE(result);
    REQUIRE_FALSE(errorMsg.empty());
    REQUIRE(errorMsg.find("No valid regions found") != std::string::npos);
}
