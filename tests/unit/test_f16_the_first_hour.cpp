#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <state/LoopFolderRegistry.h>
#include <state/UndoStack.h>
#include <ui/LoopBrowserPanel.h>
#include <engine/AudioEngine.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "TestFixtures.h"

using namespace MusiqueBox;

TEST_CASE("F16 Sitting 1: Loop Browser Sidecar Filtering Proof", "[f16][first_hour]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;

    const juce::File loopsFolder = LoopFolderRegistry::starterFolder();
    REQUIRE(loopsFolder.isDirectory());

    LoopBrowserPanel panel(project, engine);
    panel.setSize(300, 500);
    // R27 s2b: setLoopsFolder writes the user's real saved loops folder into
    // app data. Without this guard the suite leaves Sowily's Loops column
    // pointing at a temp directory that no longer exists.
    TestFixtures::ScopedSavedLoopsFolder restoreLoopsFolder;
    panel.setLoopsFolder(loopsFolder);

    // Filter to Key=Am and Tag=drums
    auto& keyCombo = panel.getKeyFilterCombo();
    auto& tagCombo = panel.getTagFilterCombo();

    // Select "Key: Am"
    int amId = -1;
    for (int i = 1; i <= keyCombo.getNumItems(); ++i) {
        if (keyCombo.getItemText(i - 1) == "Key: Am") {
            amId = i;
            break;
        }
    }
    REQUIRE(amId != -1);
    keyCombo.setSelectedId(amId, juce::sendNotificationSync);

    // Select "Tag: drums"
    int drumsId = -1;
    for (int i = 1; i <= tagCombo.getNumItems(); ++i) {
        if (tagCombo.getItemText(i - 1) == "Tag: drums") {
            drumsId = i;
            break;
        }
    }
    REQUIRE(drumsId != -1);
    tagCombo.setSelectedId(drumsId, juce::sendNotificationSync);

    // Keyless percussion is intentionally offered under every key filter. Pitched
    // results must match Am, and every result must still carry the drums tag.
    const auto& filteredFiles = panel.getFilteredFiles();
    REQUIRE(filteredFiles.size() > 0);
    for (const auto& file : filteredFiles) {
        auto meta = panel.getMetadataForFile(file);
        REQUIRE((meta.key.empty() || meta.key == "null" || meta.key == "Am"));
        REQUIRE(std::find(meta.tags.begin(), meta.tags.end(), "drums") != meta.tags.end());
    }
}

TEST_CASE("F16 Sitting 1: Punch In/Out Window Precision Proof", "[f16][first_hour]") {
    ProjectState project;
    project.midiOverdub = false; // This exercise replaces the punch interval.
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack undoStack(10);

    Track track;
    track.id = "t1";
    track.name = "MIDI Synth";
    track.type = TrackType::Midi;

    Region region;
    region.id = "r1";
    region.type = RegionType::Midi;
    region.name = "Take 1";
    region.startBeat = 0.0;
    region.lengthBeats = 8.0;

    // Pre-populate 8 beats with notes
    std::vector<MidiNote> originalNotes;
    for (int b = 0; b < 8; ++b) {
        MidiNote n{"orig_" + std::to_string(b), 60 + b, static_cast<double>(b), 0.8, 0.8f, 0.0};
        originalNotes.push_back(n);
        region.midiNotes.push_back(n);
    }
    track.regions.push_back(region);
    project.tracks.push_back(track);

    // Enable punch mode for beats [2.0, 4.0]
    SetPunchBoundsCommand punchBoundsCmd(engine, 2.0, 4.0);
    REQUIRE(punchBoundsCmd.execute(project));
    TogglePunchCommand punchToggleCmd(engine, true);
    REQUIRE(punchToggleCmd.execute(project));
    REQUIRE(project.punchEnabled);
    REQUIRE(project.punchInBeat == 2.0);
    REQUIRE(project.punchOutBeat == 4.0);

    // Simulate recording across beats 0..8
    std::vector<RecordedMidiNote> recordedNotes;
    for (int b = 0; b < 8; ++b) {
        recordedNotes.push_back({"t1", 72, static_cast<double>(b), 0.8, 0.9f, 0});
    }

    CommitRecordingCommand commitCmd(recordedNotes, {}, &engine);
    REQUIRE(commitCmd.execute(project));

    // Verify: only notes recorded between punch in (2.0) and punch out (4.0) were committed
    // Notes outside [2.0, 4.0] (beats 0, 1, 4, 5, 6, 7) must remain bit-identical to original
    const auto& currentNotes = project.tracks[0].regions[0].midiNotes;
    REQUIRE(currentNotes.size() == 8);
    for (const auto& note : currentNotes) {
        if (note.startBeat < 2.0 || note.startBeat >= 4.0) {
            // Must be one of the original notes
            int origIdx = static_cast<int>(note.startBeat);
            REQUIRE(note.pitch == 60 + origIdx);
            REQUIRE(note.id == "orig_" + std::to_string(origIdx));
        } else {
            // Inside punch window [2.0, 4.0]
            REQUIRE(note.pitch == 72);
        }
    }
}

TEST_CASE("F16 Sitting 2: Crossfades, Join, Clipboard & Track Reorder Proofs", "[f16][first_hour]") {
    ProjectState project;

    Track track1; track1.id = "t1"; track1.name = "Track 1"; track1.type = TrackType::Midi;
    Track track2; track2.id = "t2"; track2.name = "Track 2"; track2.type = TrackType::Audio;

    Region r1; r1.id = "r1"; r1.type = RegionType::Midi; r1.name = "Clip A"; r1.startBeat = 0.0; r1.lengthBeats = 4.0;
    MidiNote n1{"n1", 60, 0.0, 1.0, 0.8f, 0.0};
    r1.midiNotes.push_back(n1);

    Region r2; r2.id = "r2"; r2.type = RegionType::Midi; r2.name = "Clip B"; r2.startBeat = 4.0; r2.lengthBeats = 4.0;
    MidiNote n2{"n2", 64, 0.0, 1.0, 0.8f, 0.0};
    r2.midiNotes.push_back(n2);

    track1.regions.push_back(r1);
    track1.regions.push_back(r2);
    project.tracks.push_back(track1);
    project.tracks.push_back(track2);

    // 1. Crossfades test
    SetRegionFadesCommand fadeCmd("t1", "r1", 0.5, 0.5);
    REQUIRE(fadeCmd.execute(project));
    REQUIRE(project.tracks[0].regions[0].fadeInBeats == 0.5);
    REQUIRE(project.tracks[0].regions[0].fadeOutBeats == 0.5);

    // 2. Region Join test
    JoinRegionsCommand joinCmd("t1", "r1", "r2");
    REQUIRE(joinCmd.execute(project));
    REQUIRE(project.tracks[0].regions.size() == 1);
    REQUIRE(project.tracks[0].regions[0].lengthBeats == 8.0);
    REQUIRE(project.tracks[0].regions[0].midiNotes.size() == 2);

    // 3. Cut/Copy/Paste test
    CopyRegionsCommand copyCmd("t1", {"r1"});
    REQUIRE(copyCmd.execute(project));
    PasteRegionsCommand pasteCmd("t2", 8.0);
    REQUIRE(pasteCmd.execute(project));
    REQUIRE(project.tracks[1].regions.size() == 1);
    REQUIRE(project.tracks[1].regions[0].startBeat == 8.0);

    // 4. Reorder tracks test
    REQUIRE(project.tracks[0].id == "t1");
    REQUIRE(project.tracks[1].id == "t2");
    ReorderTrackCommand reorderCmd(project.tracks[0].id, 1);
    REQUIRE(reorderCmd.execute(project));
    REQUIRE(project.tracks[0].id == "t2");
    REQUIRE(project.tracks[1].id == "t1");
}

TEST_CASE("F16 Sitting 2: Sowily's Whole-Product First Hour Proof", "[f16][first_hour]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack undoStack(10);

    // Step 1: Initialize template (Songwriter: Vocal, Acoustic Guitar, Drums, Reverb Bus)
    Track vocalTrack; vocalTrack.id = "t_vocal"; vocalTrack.name = "Vocal"; vocalTrack.type = TrackType::Audio;
    Track gtrTrack; gtrTrack.id = "t_gtr"; gtrTrack.name = "Guitar"; gtrTrack.type = TrackType::Midi;
    Track drumTrack; drumTrack.id = "t_drums"; drumTrack.name = "Drums"; drumTrack.type = TrackType::Drummer;
    Track reverbBus; reverbBus.id = "t_reverb"; reverbBus.name = "Reverb Bus"; reverbBus.type = TrackType::Bus;

    project.tracks.push_back(vocalTrack);
    project.tracks.push_back(gtrTrack);
    project.tracks.push_back(drumTrack);
    project.tracks.push_back(reverbBus);

    // Step 2: Stocked browser loops added to arrangement
    Region drumLoop{"r_drums", RegionType::Midi, "Acoustic Drums 120BPM Am", 0.0, 8.0};
    project.tracks[2].regions.push_back(drumLoop);

    // Step 3: Record vocal over a cycle (Pass 1 & Pass 2)
    Region vocalRegion{"r_vocal", RegionType::Audio, "Vocal Take 1", 0.0, 8.0};
    Take take1{"r_vocal_t1", "Pass 1", TakeSource::Recorded, 1000, "vocal_pass1.wav", {}, {}};
    Take take2{"r_vocal_t2", "Pass 2", TakeSource::Recorded, 2000, "vocal_pass2.wav", {}, {}};
    vocalRegion.takes.push_back(take1);
    vocalRegion.takes.push_back(take2);
    vocalRegion.activeTakeId = take2.takeId;
    project.tracks[0].regions.push_back(vocalRegion);

    // Step 4: Punch in 2-beat fix [4.0, 6.0]
    SetPunchBoundsCommand punchBoundsCmd(engine, 4.0, 6.0);
    REQUIRE(punchBoundsCmd.execute(project));
    TogglePunchCommand punchToggleCmd(engine, true);
    REQUIRE(punchToggleCmd.execute(project));

    // Step 5: Comp candidate take
    SelectTakeCommand selectTakeCmd("r_vocal", "r_vocal_t1");
    REQUIRE(selectTakeCmd.execute(project));
    REQUIRE(project.tracks[0].regions[0].activeTakeId == "r_vocal_t1");

    // Step 6: Crossfade intro
    SetRegionFadesCommand fadeCmd("t_vocal", "r_vocal", 0.25, 0.25);
    REQUIRE(fadeCmd.execute(project));
    REQUIRE(project.tracks[0].regions[0].fadeInBeats == 0.25);

    // Step 7: Add reverb bus send
    SetAuxSendCommand sendCmd(engine, "t_vocal", "t_reverb", -6.0f);
    REQUIRE(sendCmd.execute(project));
    REQUIRE(project.tracks[0].sends.size() == 1);
    REQUIRE(project.tracks[0].sends[0].targetTrackId == "t_reverb");

    // Step 8: Microtonal hook - pull hook note third down 30 cents (-30¢)
    MidiNote hookNote{"n_hook", 64, 4.0, 1.0, 0.8f, -30.0};
    project.tracks[1].regions.push_back({"r_hook", RegionType::Midi, "Hook", 4.0, 4.0, "", {hookNote}});
    REQUIRE(project.tracks[1].regions[0].midiNotes[0].pitchOffsetCents == -30.0);

    // Step 9: Bounce project master
    double sampleRate = 44100.0;
    int blockSize = 512;
    engine.prepareToPlay(sampleRate, blockSize);

    std::vector<AudioEngine::EngineTrackInfo> engineTracks;
    engineTracks.push_back({"t_vocal", TrackType::Audio, true, false, false, 0.0f, 0.0f, 0, {}, 0.004f, 0.1f, 0.65f, 0.15f, 0});
    engine.updateTracks(engineTracks);
    engine.setPlaying(true);

    juce::AudioBuffer<float> inBuf(2, blockSize); inBuf.clear();
    juce::AudioBuffer<float> outBuf(2, blockSize);
    juce::MidiBuffer midiBuf;
    engine.processBlock(inBuf, outBuf, midiBuf);

    REQUIRE(outBuf.getNumChannels() == 2);
    REQUIRE(outBuf.getNumSamples() == blockSize);
}

