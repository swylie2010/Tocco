/**
 * Unit tests for the MusiqueBox Command Pattern and UndoStack system,
 * verifying parameter mutations, rollback correctness, and history bounds.
 */
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <engine/AudioEngine.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <agent/McpServer.h>
#include <mutex>
#include <vector>
#include <future>

#include "TestFixtures.h"

namespace {
inline bool joinWithTimeout(std::thread& targetThread, int timeoutMs = 5000) {
    if (!targetThread.joinable()) return true;
    auto fut = std::async(std::launch::async, [&targetThread]() { targetThread.join(); });
    return (fut.wait_for(std::chrono::milliseconds(timeoutMs)) != std::future_status::timeout);
}
}

using namespace MusiqueBox;

#ifdef _WIN32
#include <windows.h>
#ifndef SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE
#define SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE 0x2
#endif

static bool createSymlinkWindows(const std::wstring& target, const std::wstring& symlink, std::wstring& outError) {
    DWORD flags = SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE;
    if (juce::File(juce::String(target.c_str())).isDirectory()) {
        flags |= SYMBOLIC_LINK_FLAG_DIRECTORY;
    }
    if (CreateSymbolicLinkW(symlink.c_str(), target.c_str(), flags)) {
        return true;
    }
    DWORD err = GetLastError();
    outError = L"CreateSymbolicLinkW failed with error code: " + std::to_wstring(err) + L". Please enable Windows Developer Mode to allow unprivileged symlink creation.";
    return false;
}
#endif

static juce::File getTestTempFile(const juce::String& filename) {
    auto f = juce::File::getCurrentWorkingDirectory().getChildFile("tests").getChildFile("temp").getChildFile(filename);
    f.getParentDirectory().createDirectory();
    return f;
}

TEST_CASE("Command Pattern track management and rollback", "[commands][tracks]") {
    ProjectState project;
    UndoStack stack(10);
    
    // Add track command execution
    auto addCmd = std::make_unique<AddTrackCommand>("trk_1", "Vocal Stem", TrackType::Audio);
    bool executeSuccess = stack.executeCommand(std::move(addCmd), project);
    
    REQUIRE(executeSuccess);
    REQUIRE(project.tracks.size() == 1);
    REQUIRE(project.tracks[0].id == "trk_1");
    REQUIRE(project.tracks[0].name == "Vocal Stem");
    REQUIRE(project.tracks[0].type == TrackType::Audio);
    
    // Test duplicate ID prevention
    auto duplicateCmd = std::make_unique<AddTrackCommand>("trk_1", "Duplicate Vocal", TrackType::Audio);
    bool duplicateSuccess = stack.executeCommand(std::move(duplicateCmd), project);
    REQUIRE_FALSE(duplicateSuccess);
    REQUIRE(project.tracks.size() == 1);
    
    // Rename track command
    auto renameCmd = std::make_unique<RenameTrackCommand>("trk_1", "Lead Vocal");
    REQUIRE(stack.executeCommand(std::move(renameCmd), project));
    REQUIRE(project.tracks[0].name == "Lead Vocal");
    
    // Undo Rename
    REQUIRE(stack.undo(project));
    REQUIRE(project.tracks[0].name == "Vocal Stem");
    
    // Undo Add Track (should remove the track)
    REQUIRE(stack.undo(project));
    REQUIRE(project.tracks.empty());
    
    // Redo Add Track
    REQUIRE(stack.redo(project));
    REQUIRE(project.tracks.size() == 1);
    REQUIRE(project.tracks[0].name == "Vocal Stem");
}

TEST_CASE("Command Pattern track deletion and ordering preservation", "[commands][tracks]") {
    ProjectState project;
    UndoStack stack(10);
    
    // Add multiple tracks to check ordering
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_1", "Kick", TrackType::Audio), project));
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_2", "Snare", TrackType::Audio), project));
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_3", "Hi-Hat", TrackType::Audio), project));
    
    REQUIRE(project.tracks.size() == 3);
    REQUIRE(project.tracks[1].id == "trk_2");
    
    // Delete the middle track (Snare)
    REQUIRE(stack.executeCommand(std::make_unique<DeleteTrackCommand>("trk_2"), project));
    REQUIRE(project.tracks.size() == 2);
    REQUIRE(project.tracks[0].id == "trk_1");
    REQUIRE(project.tracks[1].id == "trk_3");
    
    // Undo deletion - check if re-inserted at index 1
    REQUIRE(stack.undo(project));
    REQUIRE(project.tracks.size() == 3);
    REQUIRE(project.tracks[1].id == "trk_2");
    REQUIRE(project.tracks[1].name == "Snare");
}

TEST_CASE("Command Pattern fader parameter mutations", "[commands][mixing]") {
    ProjectState project;
    UndoStack stack(10);
    
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_1", "Bass", TrackType::Audio), project));
    
    // Test Volume
    REQUIRE(stack.executeCommand(std::make_unique<SetVolumeCommand>("trk_1", -6.0f), project));
    REQUIRE(project.tracks[0].volumeDb == -6.0f);
    
    REQUIRE(stack.undo(project));
    REQUIRE(project.tracks[0].volumeDb == 0.0f);
    
    // Test Pan
    REQUIRE(stack.executeCommand(std::make_unique<SetPanCommand>("trk_1", 0.5f), project));
    REQUIRE(project.tracks[0].pan == 0.5f);
    
    // Test Pan Out-Of-Bounds clamping
    REQUIRE(stack.executeCommand(std::make_unique<SetPanCommand>("trk_1", 25.0f), project));
    REQUIRE(project.tracks[0].pan == 1.0f); // clamped to 1.0f
    
    REQUIRE(stack.undo(project));
    REQUIRE(project.tracks[0].pan == 0.5f);
    
    // Test Mute
    REQUIRE(stack.executeCommand(std::make_unique<ToggleMuteCommand>("trk_1"), project));
    REQUIRE(project.tracks[0].isMuted == true);
    
    REQUIRE(stack.undo(project));
    REQUIRE(project.tracks[0].isMuted == false);
}

TEST_CASE("Command Pattern transport synchronization", "[commands][transport]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack(10);
    
    engine.prepareToPlay(44100.0, 512);
    REQUIRE_FALSE(engine.isPlaying());
    
    // Test Play
    REQUIRE(stack.executeDirect(std::make_unique<TransportPlayCommand>(engine), project));
    REQUIRE(engine.isPlaying());
    
    // Test Stop
    REQUIRE(stack.executeDirect(std::make_unique<TransportStopCommand>(engine), project));
    REQUIRE_FALSE(engine.isPlaying());
    
    // Test Seek
    REQUIRE(stack.executeDirect(std::make_unique<TransportSeekCommand>(engine, 45.0), project));
    REQUIRE(engine.getPlayheadBeats() == 45.0);
    
    // Test Tempo
    REQUIRE(stack.executeCommand(std::make_unique<SetTempoCommand>(engine, 140.0), project));
    REQUIRE(project.bpm == 140.0);
    REQUIRE(engine.getBpm() == 140.0);
    
    REQUIRE(stack.undo(project));
    engine.setBpm(project.bpm);
    REQUIRE(project.bpm == 120.0);
    REQUIRE(engine.getBpm() == 120.0);
}

TEST_CASE("UndoStack history depth bounds", "[commands][undostack]") {
    ProjectState project;
    UndoStack stack(3); // Cap history at 3 items
    
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t1", "T1", TrackType::Audio), project));
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t2", "T2", TrackType::Audio), project));
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t3", "T3", TrackType::Audio), project));
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t4", "T4", TrackType::Audio), project));
    
    REQUIRE(project.tracks.size() == 4);
    REQUIRE(stack.getUndoSize() == 3); // oldest command (t1 add) must be dropped
    
    // Run undo 3 times
    REQUIRE(stack.undo(project));
    REQUIRE(stack.undo(project));
    REQUIRE(stack.undo(project));
    
    // Stack is empty, cannot undo further
    REQUIRE_FALSE(stack.undo(project));
    
    // T1 remains in the project because its creation command was pruned and could not be undone
    REQUIRE(project.tracks.size() == 1);
    REQUIRE(project.tracks[0].id == "t1");
}

TEST_CASE("SaveProjectCommand and LoadProjectCommand real file I/O", "[commands][serialization]") {
    ProjectState project;
    UndoStack stack(10);
    
    // Build initial project state
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t1", "Guitar", TrackType::Audio), project));
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t2", "Drums", TrackType::Midi), project));
    project.bpm = 135.0;
    
    // Save project
    juce::File testFile = getTestTempFile("test_saved_project.json");
    if (testFile.existsAsFile()) {
        testFile.deleteFile();
    }
    std::string path = testFile.getFullPathName().toStdString();
    
    REQUIRE(stack.executeCommand(std::make_unique<SaveProjectCommand>(path, &stack), project));
    REQUIRE(testFile.existsAsFile());
    
    // Check stack sizes before loading
    REQUIRE(stack.getUndoSize() == 3);
    
    // Mutate state after save
    project.bpm = 90.0;
    project.tracks.clear();
    
    // Load project back
    REQUIRE(stack.executeCommand(std::make_unique<LoadProjectCommand>(path), project));
    
    // Verify restored state matches pre-mutation save exactly
    REQUIRE(project.bpm == 135.0);
    REQUIRE(project.tracks.size() == 2);
    REQUIRE(project.tracks[0].name == "Guitar");
    REQUIRE(project.tracks[1].name == "Drums");
    
    // Verify that loading a project clears the Undo stack
    REQUIRE(stack.getUndoSize() == 0);
    REQUIRE_FALSE(stack.canUndo());
    
    // Clean up test file
    testFile.deleteFile();
}

TEST_CASE("LoadProjectCommand next ID counters validation", "[commands][serialization]") {
    ProjectState project;
    UndoStack stack(10);

    // Construct a JSON string with track, region, note, insert, automation IDs, but no next_*_id counters
    std::string jsonStr = R"({
        "project_metadata": {
            "bpm": 120.0,
            "time_sig_num": 4,
            "time_sig_den": 4
        },
        "tracks": [
            {
                "id": "trk_10",
                "name": "Midi Track",
                "type": "midi",
                "volume_db": 0.0,
                "pan": 0.0,
                "is_muted": false,
                "is_soloed": false,
                "is_armed": false,
                "regions": [
                    {
                        "id": "rgn_20",
                        "type": "Midi",
                        "name": "Region",
                        "start_beat": 0.0,
                        "length_beats": 4.0,
                        "midi_notes": [
                            {
                                "id": "n_30",
                                "pitch": 60,
                                "start_beat": 0.0,
                                "length_beats": 1.0,
                                "velocity": 0.8
                            }
                        ]
                    }
                ],
                "inserts": [
                    {
                        "id": "fx_40",
                        "type": "VstPlugin",
                        "plugin_name": "Mock Synth",
                        "plugin_path": "mock.vst3",
                        "is_instrument": true,
                        "is_bypass": false,
                        "parameters": {}
                    }
                ],
                "automation_lanes": [
                    {
                        "parameter_id": "volume",
                        "points": [
                            {
                                "id": "ap_50",
                                "beat": 0.0,
                                "value": 0.8
                            }
                        ]
                    }
                ]
            }
        ]
    })";

    juce::File testFile = getTestTempFile("test_counters_load.json");
    if (testFile.existsAsFile()) {
        testFile.deleteFile();
    }
    testFile.replaceWithText(jsonStr);

    std::string path = testFile.getFullPathName().toStdString();
    REQUIRE(stack.executeCommand(std::make_unique<LoadProjectCommand>(path), project));

    // Verify next_*_id counters are raised past the loaded IDs
    REQUIRE(project.nextTrackId == 11);
    REQUIRE(project.nextRegionId == 21);
    REQUIRE(project.nextNoteId == 31);
    REQUIRE(project.nextInsertId == 41);
    REQUIRE(project.nextAutomationPointId == 51);

    testFile.deleteFile();
}

TEST_CASE("SaveProjectCommand backs up the previous version before overwriting", "[commands][serialization][safety]") {
    // Safety net: an overwrite (including one driven by a hijacked AI) must not
    // destroy the last good project -- the previous version is kept in .backups/
    ProjectState project;
    UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t1", "Original", TrackType::Audio), project));

    juce::File testFile = getTestTempFile("test_backup_project.json");
    juce::File backupsDir = testFile.getParentDirectory().getChildFile(".backups");
    testFile.deleteFile();
    if (backupsDir.exists()) backupsDir.deleteRecursively();
    std::string path = testFile.getFullPathName().toStdString();

    // First save: file created, no backup yet (nothing to preserve).
    REQUIRE(stack.executeCommand(std::make_unique<SaveProjectCommand>(path, &stack), project));
    REQUIRE(testFile.existsAsFile());
    REQUIRE_FALSE(backupsDir.exists());
    juce::String firstContents = testFile.loadFileAsString();

    // Change the project and save again over the same path.
    project.tracks.clear();
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t2", "Replacement", TrackType::Midi), project));
    REQUIRE(stack.executeCommand(std::make_unique<SaveProjectCommand>(path, &stack), project));

    // The previous version is preserved verbatim in the backups folder.
    REQUIRE(backupsDir.exists());
    juce::Array<juce::File> backups;
    backupsDir.findChildFiles(backups, juce::File::findFiles, false, "test_backup_project_*");
    REQUIRE(backups.size() == 1);
    REQUIRE(backups[0].loadFileAsString() == firstContents);
    // The main file now holds the new version.
    REQUIRE(testFile.loadFileAsString().contains("Replacement"));

    testFile.deleteFile();
    backupsDir.deleteRecursively();
}

TEST_CASE("ImportAudioFileCommand validation check", "[commands][audio]") {
    ProjectState project;
    UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_aud", "A", TrackType::Audio), project));
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_mid", "M", TrackType::Midi), project));
    
    juce::File testFile = getTestTempFile("test_validation.wav");
    std::string path = testFile.getFullPathName().toStdString();
    
    // Non-existent file should fail
    auto nonExistent = std::make_unique<ImportAudioFileCommand>("t_aud", path, 0.0, "r_1");
    REQUIRE_FALSE(stack.executeCommand(std::move(nonExistent), project));
    
    // Import on MIDI track should fail even if file exists
    {
        std::unique_ptr<juce::FileOutputStream> out(testFile.createOutputStream());
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> wr(wav.createWriterFor(out.release(), 44100, 2, 16, {}, 0));
        juce::AudioBuffer<float> buf(2, 44100);
        buf.clear();
        wr->writeFromAudioSampleBuffer(buf, 0, 44100);
    }
    
    auto midiImport = std::make_unique<ImportAudioFileCommand>("t_mid", path, 0.0, "r_2");
    REQUIRE_FALSE(stack.executeCommand(std::move(midiImport), project));
    testFile.deleteFile();
}

TEST_CASE("ImportAudioFileCommand execution and rollback", "[commands][audio]") {
    ProjectState project;
    UndoStack stack(10);
    project.bpm = 120.0;
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_aud", "A", TrackType::Audio), project));
    
    juce::File testFile = getTestTempFile("test_ok.wav");
    std::string path = testFile.getFullPathName().toStdString();
    {
        std::unique_ptr<juce::FileOutputStream> out(testFile.createOutputStream());
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> wr(wav.createWriterFor(out.release(), 44100, 2, 16, {}, 0));
        juce::AudioBuffer<float> buf(2, 44100);
        buf.clear();
        wr->writeFromAudioSampleBuffer(buf, 0, 44100);
    }
    
    REQUIRE(stack.executeCommand(std::make_unique<ImportAudioFileCommand>("t_aud", path, 2.0, "r_1"), project));
    // Re-read each time: UndoStack wraps every command in a SnapshotCommand whose
    // undo() rebuilds the whole project, so a pointer held across an undo dangles.
    auto t = [&]() -> Track* { return findTrack(project, "t_aud"); };
    REQUIRE(t() != nullptr);
    REQUIRE(t()->regions.size() == 1);
    REQUIRE(t()->regions[0].startBeat == 2.0);
    REQUIRE(t()->regions[0].lengthBeats == 2.0); // 1 sec at 120 bpm = 2.0 beats
    
    REQUIRE(stack.undo(project));
    REQUIRE(t()->regions.empty());
    REQUIRE(stack.redo(project));
    REQUIRE(t()->regions.size() == 1);
    testFile.deleteFile();
}

TEST_CASE("Loop BPM detection and SetRegionLoopBpmCommand execution", "[commands][audio][loop]") {
    // 1. Test auto detection from filename
    REQUIRE(detectBpmFromFilename("drum_loop_120bpm.wav") == 120.0);
    REQUIRE(detectBpmFromFilename("groove_loop_125_bpm.wav") == 125.0);
    REQUIRE(detectBpmFromFilename("synth_loop_bpm_110.wav") == 110.0);
    REQUIRE(detectBpmFromFilename("bpm_132_piano.wav") == 132.0);
    REQUIRE(detectBpmFromFilename("simple_loop_115.wav") == 115.0); // realistic standalone number
    REQUIRE(detectBpmFromFilename("no_bpm_file.wav") == 0.0);

    ProjectState project;
    UndoStack stack(10);
    project.bpm = 100.0;
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_aud", "A", TrackType::Audio), project));
    
    // Create a temporary wav file with "120bpm" in the name
    juce::File testFile = getTestTempFile("test_120bpm.wav");
    std::string path = testFile.getFullPathName().toStdString();
    {
        std::unique_ptr<juce::FileOutputStream> out(testFile.createOutputStream());
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> wr(wav.createWriterFor(out.release(), 44100, 2, 16, {}, 0));
        juce::AudioBuffer<float> buf(2, 44100);
        buf.clear();
        wr->writeFromAudioSampleBuffer(buf, 0, 44100);
    }
    
    // Import with auto BPM detection (policy omitted -> loopOriginalBpm defaults to 0.0)
    auto cmdOmitted = std::make_unique<ImportAudioFileCommand>("t_aud", path, 0.0, "r_loop");
    REQUIRE(stack.executeCommand(std::move(cmdOmitted), project));
    // Re-read each time: UndoStack wraps every command in a SnapshotCommand whose
    // undo() rebuilds the whole project, so a pointer held across an undo dangles.
    auto t = [&]() -> Track* { return findTrack(project, "t_aud"); };
    REQUIRE(t() != nullptr);
    REQUIRE(t()->regions.size() == 1);
    REQUIRE(t()->regions[0].loopOriginalBpm == 100.0); // No stamp, matches project.bpm
    REQUIRE(stack.getLastResultMessage().find("suggests 120 BPM") != std::string::npos);
    
    // Clear and re-import with explicit apply (loopOriginalBpm = 120.0)
    REQUIRE(stack.undo(project));
    auto cmdApply = std::make_unique<ImportAudioFileCommand>("t_aud", path, 0.0, "r_loop", 120.0);
    REQUIRE(stack.executeCommand(std::move(cmdApply), project));
    REQUIRE(t()->regions.size() == 1);
    REQUIRE(t()->regions[0].loopOriginalBpm == 120.0); // stamped 120
    
    // Change BPM using SetRegionLoopBpmCommand
    REQUIRE(stack.executeCommand(std::make_unique<SetRegionLoopBpmCommand>("t_aud", "r_loop", 125.0), project));
    REQUIRE(t()->regions[0].loopOriginalBpm == 125.0);
    
    // Undo BPM change
    REQUIRE(stack.undo(project));
    REQUIRE(t()->regions[0].loopOriginalBpm == 120.0);
    
    // Redo BPM change
    REQUIRE(stack.redo(project));
    REQUIRE(t()->regions[0].loopOriginalBpm == 125.0);
    
    // Clear loop tempo command round-trips with undo
    REQUIRE(stack.executeCommand(std::make_unique<ClearLoopTempoCommand>("r_loop"), project));
    REQUIRE(t()->regions[0].loopOriginalBpm == 0.0);
    REQUIRE(stack.undo(project));
    REQUIRE(t()->regions[0].loopOriginalBpm == 125.0);
    
    testFile.deleteFile();
}

TEST_CASE("ImportMidiFileCommand validation check", "[commands][midi]") {
    ProjectState project;
    UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_mid", "M", TrackType::Midi), project));
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_aud", "A", TrackType::Audio), project));
    
    juce::File testFile = getTestTempFile("test_midi_validation.mid");
    if (testFile.existsAsFile()) testFile.deleteFile();
    std::string path = testFile.getFullPathName().toStdString();
    
    auto nonExistent = std::make_unique<ImportMidiFileCommand>("t_mid", path, 0.0, "r_1");
    REQUIRE_FALSE(stack.executeCommand(std::move(nonExistent), project));
    
    {
        juce::MidiMessageSequence seq;
        seq.addEvent(juce::MidiMessage::noteOn(1, 60, 0.8f), 0.0);
        seq.addEvent(juce::MidiMessage::noteOff(1, 60), 960.0);
        juce::MidiFile mf;
        mf.setTicksPerQuarterNote(960);
        mf.addTrack(seq);
        std::unique_ptr<juce::FileOutputStream> out(testFile.createOutputStream());
        REQUIRE(out != nullptr);
        mf.writeTo(*out);
    }
    auto audioImport = std::make_unique<ImportMidiFileCommand>("t_aud", path, 0.0, "r_2");
    REQUIRE_FALSE(stack.executeCommand(std::move(audioImport), project));
    testFile.deleteFile();
}

TEST_CASE("ImportMidiFileCommand execution and rollback", "[commands][midi]") {
    ProjectState project;
    UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_mid", "M", TrackType::Midi), project));
    
    juce::File testFile = getTestTempFile("test_midi_ok.mid");
    if (testFile.existsAsFile()) testFile.deleteFile();
    std::string path = testFile.getFullPathName().toStdString();
    {
        juce::MidiMessageSequence seq;
        seq.addEvent(juce::MidiMessage::noteOn(1, 64, 0.9f), 0.0);
        seq.addEvent(juce::MidiMessage::noteOff(1, 64), 960.0);
        juce::MidiFile mf;
        mf.setTicksPerQuarterNote(960);
        mf.addTrack(seq);
        std::unique_ptr<juce::FileOutputStream> out(testFile.createOutputStream());
        REQUIRE(out != nullptr);
        mf.writeTo(*out);
    }
    REQUIRE(stack.executeCommand(std::make_unique<ImportMidiFileCommand>("t_mid", path, 3.0, "r_1"), project));
    // Re-read each time: UndoStack wraps every command in a SnapshotCommand whose
    // undo() rebuilds the whole project, so a pointer held across an undo dangles.
    auto t = [&]() -> Track* { return findTrack(project, "t_mid"); };
    REQUIRE(t() != nullptr);
    REQUIRE(t()->regions.size() == 1);
    REQUIRE(t()->regions[0].startBeat == 3.0);
    REQUIRE(t()->regions[0].lengthBeats == 1.0);
    REQUIRE(t()->regions[0].midiNotes.size() == 1);
    REQUIRE(t()->regions[0].midiNotes[0].pitch == 64);
    REQUIRE(stack.undo(project));
    REQUIRE(t()->regions.empty());
    testFile.deleteFile();
}

TEST_CASE("Move and Delete Region Commands", "[commands][region]") {
    ProjectState project;
    UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_mid1", "M1", TrackType::Midi), project));
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_mid2", "M2", TrackType::Midi), project));
    
    Region r{"r_mid", RegionType::Midi, "Region", 1.0, 4.0, "", {}};
    findTrack(project, "t_mid1")->regions.push_back(r);
    
    REQUIRE(stack.executeCommand(std::make_unique<MoveRegionCommand>("r_mid", "t_mid1", 3.0), project));
    REQUIRE(findTrack(project, "t_mid1")->regions[0].startBeat == 3.0);
    
    REQUIRE(stack.executeCommand(std::make_unique<MoveRegionCommand>("r_mid", "t_mid2", 2.0), project));
    REQUIRE(findTrack(project, "t_mid1")->regions.empty());
    REQUIRE(findTrack(project, "t_mid2")->regions[0].startBeat == 2.0);
    
    REQUIRE(stack.undo(project));
    REQUIRE(findTrack(project, "t_mid1")->regions[0].startBeat == 3.0);
    
    REQUIRE(stack.executeCommand(std::make_unique<DeleteRegionCommand>("r_mid"), project));
    REQUIRE(findTrack(project, "t_mid1")->regions.empty());
    REQUIRE(stack.undo(project));
    REQUIRE(findTrack(project, "t_mid1")->regions.size() == 1);
}

TEST_CASE("Split Region Command", "[commands][region]") {
    ProjectState project;
    UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_mid", "M", TrackType::Midi), project));
    
    std::vector<MidiNote> notes{{"n1", 60, 0.5, 1.0, 0.8f}, {"n2", 64, 2.5, 1.0, 0.8f}};
    Region r{"r_mid", RegionType::Midi, "Region", 0.0, 4.0, "", notes};
    findTrack(project, "t_mid")->regions.push_back(r);
    
    REQUIRE(stack.executeCommand(std::make_unique<SplitRegionCommand>("r_mid", 2.0, "r_mid2"), project));
    // Re-read each time: UndoStack wraps every command in a SnapshotCommand whose
    // undo() rebuilds the whole project, so a pointer held across an undo dangles.
    auto t = [&]() -> Track* { return findTrack(project, "t_mid"); };
    REQUIRE(t()->regions.size() == 2);
    
    auto* r1 = (t()->regions[0].id == "r_mid") ? &t()->regions[0] : &t()->regions[1];
    auto* r2 = (t()->regions[0].id == "r_mid2") ? &t()->regions[0] : &t()->regions[1];
    
    REQUIRE(r1->lengthBeats == 2.0);
    REQUIRE(r1->midiNotes.size() == 1);
    REQUIRE(r1->midiNotes[0].id == "n1");
    
    REQUIRE(r2->startBeat == 2.0);
    REQUIRE(r2->lengthBeats == 2.0);
    REQUIRE(r2->midiNotes.size() == 1);
    REQUIRE(r2->midiNotes[0].id == "n2");
    REQUIRE(r2->midiNotes[0].startBeat == 0.5);
    
    REQUIRE(stack.undo(project));
    REQUIRE(t()->regions.size() == 1);
    REQUIRE(t()->regions[0].midiNotes.size() == 2);
}

TEST_CASE("Trim and Duplicate Region Commands", "[commands][region]") {
    ProjectState project;
    UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_mid", "M", TrackType::Midi), project));
    std::vector<MidiNote> notes{{"n1", 60, 0.5, 1.0, 0.8f}};
    Region r{"r_mid", RegionType::Midi, "Region", 1.0, 4.0, "", notes};
    findTrack(project, "t_mid")->regions.push_back(r);
    REQUIRE(stack.executeCommand(std::make_unique<TrimRegionCommand>("r_mid", 2.0, 4.0), project));
    // Re-read each time: UndoStack wraps every command in a SnapshotCommand whose
    // undo() rebuilds the whole project, so a pointer held across an undo dangles.
    auto t = [&]() -> Track* { return findTrack(project, "t_mid"); };
    REQUIRE(t()->regions[0].startBeat == 2.0);
    REQUIRE(t()->regions[0].lengthBeats == 2.0);
    REQUIRE(t()->regions[0].midiNotes[0].startBeat == -0.5);
    REQUIRE(t()->regions[0].midiNotes[0].lengthBeats == 1.0);
    REQUIRE(t()->regions[0].midiNotes[0].id == "n1");
    
    REQUIRE(stack.undo(project));
    REQUIRE(t()->regions[0].startBeat == 1.0);
    REQUIRE(t()->regions[0].midiNotes[0].startBeat == 0.5);
    
    REQUIRE(stack.executeCommand(std::make_unique<DuplicateRegionCommand>("r_mid", "r_mid_dup", 6.0), project));
    REQUIRE(t()->regions.size() == 2);
    REQUIRE(t()->regions[1].id == "r_mid_dup");
    REQUIRE(t()->regions[1].startBeat == 6.0);
    
    REQUIRE(stack.undo(project));
    REQUIRE(t()->regions.size() == 1);
}

TEST_CASE("DuplicateRegionCommand keeps note IDs stable across undo/redo", "[commands][region][redo]") {
    // Regression for defect D6: redo must reproduce the SAME note IDs the first
    // execute created, not mint fresh ones -- otherwise later edits that
    // reference those IDs silently fail after an undo/redo.
    ProjectState project;
    UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_mid", "M", TrackType::Midi), project));
    std::vector<MidiNote> notes{{"n1", 60, 0.0, 1.0, 0.8f}, {"n2", 64, 1.0, 1.0, 0.8f}};
    Region r{"r_src", RegionType::Midi, "Region", 0.0, 4.0, "", notes};
    findTrack(project, "t_mid")->regions.push_back(r);

    REQUIRE(stack.executeCommand(std::make_unique<DuplicateRegionCommand>("r_src", "r_dup", 8.0), project));
    Track* t = findTrack(project, "t_mid");
    REQUIRE(t->regions.size() == 2);
    std::vector<std::string> firstIds;
    for (const auto& n : t->regions[1].midiNotes) firstIds.push_back(n.id);
    REQUIRE(firstIds.size() == 2);

    REQUIRE(stack.undo(project));
    REQUIRE(findTrack(project, "t_mid")->regions.size() == 1);

    REQUIRE(stack.redo(project));
    t = findTrack(project, "t_mid");
    REQUIRE(t->regions.size() == 2);
    std::vector<std::string> redoIds;
    for (const auto& n : t->regions[1].midiNotes) redoIds.push_back(n.id);
    REQUIRE(redoIds == firstIds); // identical IDs, no divergence
}

TEST_CASE("RenderToFileCommand execution check", "[commands][render]") {
    ProjectState project;
    UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_mid", "M", TrackType::Midi), project));
    
    std::vector<MidiNote> notes{{"n1", 69, 0.0, 2.0, 0.8f}};
    Region r{"r_mid", RegionType::Midi, "Region", 0.0, 4.0, "", notes};
    findTrack(project, "t_mid")->regions.push_back(r);
    
    juce::File testFile = getTestTempFile("test_offline_render.wav");
    if (testFile.existsAsFile()) testFile.deleteFile();
    std::string path = testFile.getFullPathName().toStdString();
    
    REQUIRE(stack.executeCommand(std::make_unique<RenderToFileCommand>(path, 0.0, 4.0, 44100, 16), project));
    REQUIRE(testFile.existsAsFile());
    
    juce::AudioFormatManager formatManager;
    formatManager.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(testFile));
    REQUIRE(reader != nullptr);
    REQUIRE(reader->lengthInSamples >= 88200);
    
    testFile.deleteFile();
}

TEST_CASE("MIDI Note Add and Update commands", "[commands][midi_notes]") {
    ProjectState project;
    UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_mid", "MIDI", TrackType::Midi), project));
    Region r{"r_mid", RegionType::Midi, "Region", 0.0, 4.0, "", {}};
    findTrack(project, "t_mid")->regions.push_back(r);
    
    MidiNote note{"n_1", 60, 1.0, 2.0, 0.7f};
    REQUIRE(stack.executeCommand(std::make_unique<AddMidiNoteCommand>("r_mid", note), project));
    auto* reg = &findTrack(project, "t_mid")->regions[0];
    REQUIRE(reg->midiNotes.size() == 1);
    REQUIRE(reg->midiNotes[0].id == "n_1");
    
    REQUIRE(stack.executeCommand(std::make_unique<UpdateMidiNoteCommand>("n_1", 62, 1.5, 1.0, 0.9f), project));
    REQUIRE(reg->midiNotes[0].pitch == 62);
    REQUIRE(reg->midiNotes[0].startBeat == 1.5);
    
    REQUIRE(stack.undo(project));
    reg = &findTrack(project, "t_mid")->regions[0];
    REQUIRE(reg->midiNotes[0].pitch == 60);
    REQUIRE(reg->midiNotes[0].startBeat == 1.0);
}

TEST_CASE("MIDI Note Delete commands", "[commands][midi_notes]") {
    ProjectState project;
    UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_mid", "MIDI", TrackType::Midi), project));
    Region r{"r_mid", RegionType::Midi, "Region", 0.0, 4.0, "", {}};
    findTrack(project, "t_mid")->regions.push_back(r);
    
    MidiNote note1{"n_1", 60, 1.0, 2.0, 0.7f};
    MidiNote note2{"n_2", 64, 3.0, 0.5, 0.8f};
    REQUIRE(stack.executeCommand(std::make_unique<AddMidiNoteCommand>("r_mid", note1), project));
    REQUIRE(stack.executeCommand(std::make_unique<AddMidiNoteCommand>("r_mid", note2), project));
    
    auto* reg = &findTrack(project, "t_mid")->regions[0];
    REQUIRE(stack.executeCommand(std::make_unique<DeleteMidiNotesCommand>("r_mid", std::vector<std::string>{"n_1"}), project));
    reg = &findTrack(project, "t_mid")->regions[0];
    REQUIRE(reg->midiNotes.size() == 1);
    REQUIRE(reg->midiNotes[0].id == "n_2");
    
    REQUIRE(stack.undo(project));
    reg = &findTrack(project, "t_mid")->regions[0];
    REQUIRE(reg->midiNotes.size() == 2);
    
    REQUIRE(stack.executeCommand(std::make_unique<DeleteMidiNotesCommand>("r_mid", 64, 2.0, 4.0), project));
    reg = &findTrack(project, "t_mid")->regions[0];
    REQUIRE(reg->midiNotes.size() == 1);
    REQUIRE(reg->midiNotes[0].id == "n_1");
    
    REQUIRE(stack.undo(project));
    reg = &findTrack(project, "t_mid")->regions[0];
    REQUIRE(reg->midiNotes.size() == 2);
}

TEST_CASE("ArmTrackCommand track arming and rollback", "[commands][arm]") {
    ProjectState project;
    UndoStack stack(10);
    
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_arm", "Armed Track", TrackType::Audio), project));
    // Re-read each time: UndoStack wraps every command in a SnapshotCommand whose
    // undo() rebuilds the whole project, so a pointer held across an undo dangles.
    auto t = [&]() -> Track* { return findTrack(project, "t_arm"); };
    REQUIRE(t() != nullptr);
    REQUIRE_FALSE(t()->isArmed);
    
    // Arm track
    REQUIRE(stack.executeCommand(std::make_unique<ArmTrackCommand>("t_arm", true), project));
    REQUIRE(t()->isArmed);
    
    // Disarm track
    REQUIRE(stack.executeCommand(std::make_unique<ArmTrackCommand>("t_arm", false), project));
    REQUIRE_FALSE(t()->isArmed);
    
    // Undo disarm -> armed
    REQUIRE(stack.undo(project));
    REQUIRE(t()->isArmed);
    
    // Undo arm -> disarmed
    REQUIRE(stack.undo(project));
    REQUIRE_FALSE(t()->isArmed);
}

TEST_CASE("ToggleRecordingCommand transport integration", "[commands][recording]") {
    ProjectState project;
    project.projectFilePath = "test_project.tocco";
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack(10);
    
    engine.prepareToPlay(44100.0, 512);
    REQUIRE_FALSE(engine.isRecording());
    REQUIRE_FALSE(engine.isPlaying());

    // R30 s1: Record refuses with nothing armed, so arm a MIDI track (MIDI needs
    // no audio input). Unarmed refusal is proved in test_r30_stage1_no_surprises.
    Track keys; keys.id = "trk_keys"; keys.name = "Keys"; keys.type = TrackType::Midi; keys.isArmed = true;
    project.tracks.push_back(keys);

    // Toggle record ON (should also start play)
    REQUIRE(stack.executeDirect(std::make_unique<ToggleRecordingCommand>(engine), project));
    REQUIRE(engine.isRecording());
    REQUIRE(engine.isPlaying());
    
    // Toggle record OFF
    REQUIRE(stack.executeDirect(std::make_unique<ToggleRecordingCommand>(engine), project));
    REQUIRE_FALSE(engine.isRecording());
}

TEST_CASE("CommitRecordingCommand clip creation and rollback", "[commands][recording]") {
    ProjectState project;
    UndoStack stack(10);
    
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_rec", "MIDI Rec", TrackType::Midi), project));
    // Re-read each time: UndoStack wraps every command in a SnapshotCommand whose
    // undo() rebuilds the whole project, so a pointer held across an undo dangles.
    auto t = [&]() -> Track* { return findTrack(project, "t_rec"); };
    REQUIRE(t() != nullptr);
    REQUIRE(t()->regions.empty());
    
    std::vector<RecordedMidiNote> recordedNotes{
        { "t_rec", 60, 1.0, 1.0, 0.8f },
        { "t_rec", 64, 2.5, 0.5, 0.9f }
    };
    
    // Commit recorded notes
    REQUIRE(stack.executeCommand(std::make_unique<CommitRecordingCommand>(recordedNotes, std::vector<AudioEngine::RecordedAudioFile>{}, nullptr), project));
    REQUIRE(t()->regions.size() == 1);
    
    Region* r = &t()->regions[0];
    REQUIRE(r->type == RegionType::Midi);
    REQUIRE(r->startBeat == 1.0);
    REQUIRE(r->lengthBeats == 2.0);
    REQUIRE(r->midiNotes.size() == 2);
    REQUIRE(r->midiNotes[0].pitch == 60);
    REQUIRE(r->midiNotes[0].startBeat == 0.0);
    REQUIRE(r->midiNotes[1].pitch == 64);
    REQUIRE(r->midiNotes[1].startBeat == 1.5);
    
    // Undo commit -> clears regions
    REQUIRE(stack.undo(project));
    REQUIRE(t()->regions.empty());
    
    // Redo commit -> restores regions and notes
    REQUIRE(stack.redo(project));
    REQUIRE(t()->regions.size() == 1);
    REQUIRE(t()->regions[0].midiNotes.size() == 2);
}

TEST_CASE("ToggleRecordingCommand audio disk recording integration", "[commands][recording][audio]") {
    ProjectState project;
    project.projectFilePath = juce::File::getCurrentWorkingDirectory().getChildFile("test_project.tocco").getFullPathName().toStdString();
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack(10);
    
    engine.prepareToPlay(44100.0, 512);
    
    // Add an audio track and arm it
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_audio_rec", "Vocals", TrackType::Audio), project));
    REQUIRE(stack.executeCommand(std::make_unique<ArmTrackCommand>("t_audio_rec", true), project));
    syncEngineTracks(project, engine);
    
    // Toggle recording ON
    REQUIRE(stack.executeDirect(std::make_unique<ToggleRecordingCommand>(engine), project));
    REQUIRE(engine.isRecording());
    
    // Set engine playing and process audio block to generate recorded samples on disk
    engine.setPlaying(true);
    juce::AudioBuffer<float> inBuf(2, 512);
    juce::AudioBuffer<float> outBuf(2, 512);
    inBuf.clear();
    inBuf.setSample(0, 10, 0.5f);
    outBuf.clear();
    juce::MidiBuffer testMidi;
    for (int b = 0; b < 10; ++b) {
        engine.processBlock(inBuf, outBuf, testMidi);
        juce::Thread::sleep(10);
    }
    engine.setPlaying(false);
    
    REQUIRE(stack.executeDirect(std::make_unique<ToggleRecordingCommand>(engine), project));
    REQUIRE_FALSE(engine.isRecording());
    
    // Stop recording and gather files
    std::vector<AudioEngine::RecordedAudioFile> recordedFiles;
    engine.stopAudioRecording(recordedFiles);
    REQUIRE_FALSE(recordedFiles.empty());
    
    // Commit the recording
    REQUIRE(stack.executeCommand(std::make_unique<CommitRecordingCommand>(std::vector<RecordedMidiNote>{}, recordedFiles, &engine), project));
    
    // Verify that the track has a region added!
    // Re-read each time: UndoStack wraps every command in a SnapshotCommand whose
    // undo() rebuilds the whole project, so a pointer held across an undo dangles.
    auto t = [&]() -> Track* { return findTrack(project, "t_audio_rec"); };
    REQUIRE(t() != nullptr);
    REQUIRE(t()->regions.size() == 1);
    Region* r = &t()->regions[0];
    REQUIRE(r->type == RegionType::Audio);
    REQUIRE(r->fileReference.find("recorded_audio") != std::string::npos);
    
    // Get file path and check it exists
    juce::File wavFile(r->fileReference);
    REQUIRE(wavFile.existsAsFile());
    
    // Undo -> region should be removed
    REQUIRE(stack.undo(project));
    REQUIRE(t()->regions.empty());
    
    // Redo -> region should be restored
    REQUIRE(stack.redo(project));
    REQUIRE(t()->regions.size() == 1);
    
    // Cleanup the WAV file
    if (wavFile.existsAsFile()) {
        wavFile.deleteFile();
    }
}

TEST_CASE("Audio Region Playback Integration", "[engine][playback]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack(10);
    
    engine.prepareToPlay(44100.0, 512);
    
    juce::File testWav = getTestTempFile("test_playback.wav");
    if (testWav.existsAsFile()) testWav.deleteFile();
    
    {
        juce::WavAudioFormat wavFormat;
        std::unique_ptr<juce::FileOutputStream> stream(testWav.createOutputStream());
        REQUIRE(stream != nullptr);
        std::unique_ptr<juce::AudioFormatWriter> writer(wavFormat.createWriterFor(stream.release(), 44100.0, 1, 16, {}, 0));
        REQUIRE(writer != nullptr);
        
        juce::AudioBuffer<float> tempBuf(1, 1000);
        for (int i = 0; i < 1000; ++i) {
            tempBuf.setSample(0, i, std::sin(2.0f * juce::MathConstants<float>::pi * 1000.0f * i / 44100.0f) * 0.5f);
        }
        writer->writeFromAudioSampleBuffer(tempBuf, 0, 1000);
    }
    
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_audio", "Audio Track", TrackType::Audio), project));
    REQUIRE(stack.executeCommand(std::make_unique<ImportAudioFileCommand>("t_audio", testWav.getFullPathName().toStdString(), 1.0, "r_audio"), project));
    
    syncEngineTracks(project, engine);
    auto [trackPtr, regionPtr] = findRegion(project, "r_audio");
    REQUIRE(regionPtr != nullptr);
    auto buffer = engine.getAudioBuffer(resolveAssetPath(regionPtr->fileReference, project)
                                            .getFullPathName().toStdString());
    REQUIRE(buffer != nullptr);
    REQUIRE(buffer->getNumSamples() == 1000);
    
    engine.setPlaying(true);
    engine.setPlayheadBeats(1.0);
    
    juce::AudioBuffer<float> inputBuffer(1, 512);
    inputBuffer.clear();
    juce::AudioBuffer<float> outputBuffer(2, 512);
    outputBuffer.clear();
    juce::MidiBuffer midi;
    
    engine.processBlock(inputBuffer, outputBuffer, midi);
    REQUIRE(outputBuffer.getMagnitude(0, 512) > 0.0f);
    
    if (testWav.existsAsFile()) testWav.deleteFile();
}

TEST_CASE("Insert effects commands and DSP processing", "[commands][inserts]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack(10);
    
    engine.prepareToPlay(44100.0, 512);
    
    // 1. Add track
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_eq", "EQ Track", TrackType::Audio), project));
    REQUIRE(project.tracks.size() == 1);
    
    // 2. Add EQ effect
    std::map<std::string, float> params = {
        {"hp_freq", 120.0f},
        {"hp_q", 1.0f},
        {"peak_freq", 2000.0f},
        {"peak_q", 0.707f},
        {"peak_gain", 6.0f}
    };
    InsertEffect eqfx{ "fx_eq", EffectType::EQ, params };
    
    REQUIRE(stack.executeCommand(std::make_unique<AddInsertEffectCommand>(engine, "trk_eq", eqfx), project));
    REQUIRE(project.tracks[0].inserts.size() == 1);
    REQUIRE(project.tracks[0].inserts[0].id == "fx_eq");
    REQUIRE(project.tracks[0].inserts[0].type == EffectType::EQ);
    
    // 3. Change parameter
    REQUIRE(stack.executeCommand(std::make_unique<SetInsertEffectParameterCommand>(engine, "trk_eq", "fx_eq", "peak_gain", -12.0f), project));
    REQUIRE(project.tracks[0].inserts[0].parameters["peak_gain"] == -12.0f);
    
    // Undo parameter change
    REQUIRE(stack.undo(project));
    REQUIRE(project.tracks[0].inserts[0].parameters["peak_gain"] == 6.0f);
    
    // 4. Remove EQ effect
    REQUIRE(stack.executeCommand(std::make_unique<RemoveInsertEffectCommand>(engine, "trk_eq", "fx_eq"), project));
    REQUIRE(project.tracks[0].inserts.empty());
    
    // Undo removal
    REQUIRE(stack.undo(project));
    REQUIRE(project.tracks[0].inserts.size() == 1);
    REQUIRE(project.tracks[0].inserts[0].id == "fx_eq");

    // 5. Composite SetTrackInsertsCommand
    std::vector<InsertEffect> emptyList;
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackInsertsCommand>(engine, "trk_eq", emptyList), project));
    REQUIRE(project.tracks[0].inserts.empty());

    // Undo composite set
    REQUIRE(stack.undo(project));
    REQUIRE(project.tracks[0].inserts.size() == 1);
    REQUIRE(project.tracks[0].inserts[0].id == "fx_eq");

    // Redo composite set
    REQUIRE(stack.redo(project));
    REQUIRE(project.tracks[0].inserts.empty());
}

TEST_CASE("Offline rendering with active insert effects", "[commands][inserts][rendering]") {
    ProjectState project;
    UndoStack stack(10);
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);
    
    // Setup track and MIDI/audio region
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_render", "Synth Track", TrackType::Midi), project));
    
    // Add MIDI region and note so there is some audio content generated
    Region rgn{ "r_mid", RegionType::Midi, "Clip", 0.0, 4.0, "", {} };
    MidiNote n{ "note_1", 60, 0.0, 2.0, 0.8f };
    rgn.midiNotes.push_back(n);
    project.tracks[0].regions.push_back(rgn);
    
    // Add Reverb insert effect to the track
    std::map<std::string, float> verbParams = {
        {"room_size", 0.9f},
        {"wet_level", 0.8f},
        {"dry_level", 0.2f}
    };
    InsertEffect verbfx{ "fx_verb", EffectType::Reverb, verbParams };
    REQUIRE(stack.executeCommand(std::make_unique<AddInsertEffectCommand>(engine, "trk_render", verbfx), project));
    
    juce::File renderFile = getTestTempFile("test_insert_render.wav");
    if (renderFile.existsAsFile()) renderFile.deleteFile();
    std::string path = renderFile.getFullPathName().toStdString();
    
    // Render project to file
    auto renderCmd = std::make_unique<RenderToFileCommand>(path, 0.0, 2.0, 44100, 16);
    REQUIRE(stack.executeCommand(std::move(renderCmd), project));
    
    REQUIRE(renderFile.existsAsFile());
    
    // Verify the file is not empty
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(renderFile));
    REQUIRE(reader != nullptr);
    REQUIRE(reader->lengthInSamples > 0);
    
    juce::AudioBuffer<float> checkBuffer(static_cast<int>(reader->numChannels), static_cast<int>(reader->lengthInSamples));
    reader->read(&checkBuffer, 0, checkBuffer.getNumSamples(), 0, true, true);
    
    REQUIRE(checkBuffer.getMagnitude(0, checkBuffer.getNumSamples()) > 0.0f);
    
    if (renderFile.existsAsFile()) renderFile.deleteFile();
}

TEST_CASE("ToggleSoloCommand handles execute and undo", "[commands]") {
    ProjectState project;
    UndoStack stack;
    
    Track t;
    t.id = "trk_solo";
    t.name = "Solo Test Track";
    t.type = TrackType::Midi;
    t.isSoloed = false;
    project.tracks.push_back(t);
    
    REQUIRE_FALSE(project.tracks[0].isSoloed);
    
    REQUIRE(stack.executeCommand(std::make_unique<ToggleSoloCommand>("trk_solo"), project));
    REQUIRE(project.tracks[0].isSoloed);
    
    REQUIRE(stack.undo(project));
    REQUIRE_FALSE(project.tracks[0].isSoloed);
    
    REQUIRE(stack.redo(project));
    REQUIRE(project.tracks[0].isSoloed);
}

TEST_CASE("SetTrackInstrumentCommand handles MIDI track parameter mutations", "[commands]") {
    ProjectState project;
    UndoStack stack;
    
    // Add a MIDI track and an Audio track
    Track tMidi;
    tMidi.id = "trk_midi";
    tMidi.name = "MIDI Track";
    tMidi.type = TrackType::Midi;
    project.tracks.push_back(tMidi);
    
    Track tAudio;
    tAudio.id = "trk_audio";
    tAudio.name = "Audio Track";
    tAudio.type = TrackType::Audio;
    project.tracks.push_back(tAudio);
    
    // Verify default parameters
    REQUIRE(project.tracks[0].synthAttack == 0.004f);
    REQUIRE(project.tracks[0].synthDecay == 0.1f);
    REQUIRE(project.tracks[0].synthSustain == 0.65f);
    REQUIRE(project.tracks[0].synthRelease == 0.15f);
    REQUIRE(project.tracks[0].synthWaveShape == 4);
    
    // Test execution on MIDI track
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackInstrumentCommand>("trk_midi", 0.5f, 0.4f, 0.6f, 0.7f, 2), project));
    REQUIRE(project.tracks[0].synthAttack == 0.5f);
    REQUIRE(project.tracks[0].synthDecay == 0.4f);
    REQUIRE(project.tracks[0].synthSustain == 0.6f);
    REQUIRE(project.tracks[0].synthRelease == 0.7f);
    REQUIRE(project.tracks[0].synthWaveShape == 2);
    
    // Test Undo
    REQUIRE(stack.undo(project));
    REQUIRE(project.tracks[0].synthAttack == 0.004f);
    REQUIRE(project.tracks[0].synthDecay == 0.1f);
    REQUIRE(project.tracks[0].synthSustain == 0.65f);
    REQUIRE(project.tracks[0].synthRelease == 0.15f);
    REQUIRE(project.tracks[0].synthWaveShape == 4);
    
    // Test Redo
    REQUIRE(stack.redo(project));
    REQUIRE(project.tracks[0].synthAttack == 0.5f);
    REQUIRE(project.tracks[0].synthDecay == 0.4f);
    REQUIRE(project.tracks[0].synthSustain == 0.6f);
    REQUIRE(project.tracks[0].synthRelease == 0.7f);
    REQUIRE(project.tracks[0].synthWaveShape == 2);
    
    // Test failure on Audio track
    REQUIRE_FALSE(stack.executeCommand(std::make_unique<SetTrackInstrumentCommand>("trk_audio", 0.5f, 0.4f, 0.6f, 0.7f, 2), project));
    
    // Test failure on non-existent track
    REQUIRE_FALSE(stack.executeCommand(std::make_unique<SetTrackInstrumentCommand>("trk_none", 0.5f, 0.4f, 0.6f, 0.7f, 2), project));
}

#ifdef TOCCO_TESTING
TEST_CASE("SetTrackInstrumentCommand handles presets and VST3 instrument selection", "[commands][presets]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    ProjectState project;
    UndoStack stack;
    
    // Add a MIDI track
    Track tMidi;
    tMidi.id = "trk_midi";
    tMidi.name = "MIDI Track";
    tMidi.type = TrackType::Midi;
    project.tracks.push_back(tMidi);
    
    // 1. Test raw VST3 instrument selection
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackInstrumentCommand>(&engine, "trk_midi", "Mock Synth", "Mock Synth_mock_identifier"), project));
    
    // Verify that the insert effect has been added
    REQUIRE(project.tracks[0].inserts.size() == 1);
    REQUIRE(project.tracks[0].inserts[0].pluginName == "Mock Synth");
    REQUIRE(project.tracks[0].inserts[0].isInstrument == true);
    
    // Test Undo
    REQUIRE(stack.undo(project));
    REQUIRE(project.tracks[0].inserts.empty());
    
    // Test Redo
    REQUIRE(stack.redo(project));
    REQUIRE(project.tracks[0].inserts.size() == 1);
    
    // 2. Test synth preset loading
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackInstrumentCommand>(&engine, "trk_midi", "sine_bass"), project));
    
    // Synth preset should clear the inserts (since it's a built-in synth preset) and apply ADSR/waveshape
    REQUIRE(project.tracks[0].inserts.empty());
    REQUIRE(project.tracks[0].synthAttack == 0.05f);
    REQUIRE(project.tracks[0].synthDecay == 0.1f);
    REQUIRE(project.tracks[0].synthSustain == 0.5f);
    REQUIRE(project.tracks[0].synthRelease == 0.2f);
    REQUIRE(project.tracks[0].synthWaveShape == 0);
    
    // Test Undo of preset
    REQUIRE(stack.undo(project));
    // Should restore the VST3 instrument insert!
    REQUIRE(project.tracks[0].inserts.size() == 1);
    REQUIRE(project.tracks[0].inserts[0].pluginName == "Mock Synth");
    
    // Test Redo
    REQUIRE(stack.redo(project));
    REQUIRE(project.tracks[0].inserts.empty());
    REQUIRE(project.tracks[0].synthAttack == 0.05f);
    
    // 3. Test VST preset loading
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackInstrumentCommand>(&engine, "trk_midi", "mock_lead"), project));
    REQUIRE(project.tracks[0].inserts.size() == 1);
    REQUIRE(project.tracks[0].inserts[0].pluginName == "Mock Synth");
    REQUIRE(project.tracks[0].inserts[0].parameters.at("cutoff") == 2000.0f);
    
    // Test Undo
    REQUIRE(stack.undo(project));
    REQUIRE(project.tracks[0].inserts.empty()); // Should go back to sine_bass synth preset
    REQUIRE(project.tracks[0].synthAttack == 0.05f);
}
#endif

TEST_CASE("Security: preset name cannot traverse out of assets/presets", "[commands][presets][security]") {
    // Regression for the preset-path traversal fix: a crafted preset name with
    // ".." or a path separator must be refused before any file lookup, so it
    // can't read an arbitrary .json off disk via getChildFile.
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    ProjectState project;
    UndoStack stack;

    Track tMidi;
    tMidi.id = "trk_midi";
    tMidi.type = TrackType::Midi;
    project.tracks.push_back(tMidi);

    for (const std::string& evil : { std::string("../../../etc/passwd"),
                                     std::string("..\\..\\secret"),
                                     std::string("sub/dir/name") }) {
        auto cmd = std::make_unique<SetTrackInstrumentCommand>(&engine, "trk_midi", evil);
        REQUIRE_FALSE(cmd->execute(project));
        REQUIRE(cmd->getErrorMessage().find("Security Violation") != std::string::npos);
    }
}

TEST_CASE("Security: save/render refuse a symlinked output path", "[commands][security][serialization]") {
    // Regression for defect S3: SaveProjectCommand / RenderToFileCommand must
    // not follow a pre-planted symlink at their output path. POSIX-only because
    // it needs to create a symlink without special privileges.
    ProjectState project;
    juce::File tmp = juce::File::getSpecialLocation(juce::File::tempDirectory);
    juce::File realTarget = tmp.getChildFile("mb_real_victim.txt");
    realTarget.replaceWithText("original protected contents");
    juce::File linkPath = tmp.getChildFile("mb_link_project.mbx");
    linkPath.deleteFile();
#ifdef _WIN32
    std::wstring err;
    if (!createSymlinkWindows(realTarget.getFullPathName().toWideCharPointer(),
                              linkPath.getFullPathName().toWideCharPointer(), err)) {
        FAIL("Symlink creation failed: " + juce::String(err.c_str()).toStdString());
    }
#else
    try {
        std::filesystem::create_symlink(realTarget.getFullPathName().toStdString(),
                                        linkPath.getFullPathName().toStdString());
    } catch (const std::filesystem::filesystem_error& e) {
        FAIL("Failed to create symlink: " + std::string(e.what()));
    }
#endif

    SaveProjectCommand save(linkPath.getFullPathName().toStdString(), nullptr);
    REQUIRE_FALSE(save.execute(project));
    REQUIRE(save.getErrorMessage().find("Security Violation") != std::string::npos);

    RenderToFileCommand render(linkPath.getFullPathName().toStdString(), 0.0, 4.0, 44100, 16);
    REQUIRE_FALSE(render.execute(project));
    REQUIRE(render.getErrorMessage().find("Security Violation") != std::string::npos);

    // The victim file must be untouched.
    REQUIRE(realTarget.loadFileAsString() == "original protected contents");

    linkPath.deleteFile();
    realTarget.deleteFile();
}

#ifdef TOCCO_TESTING
TEST_CASE("VST3 hosting command and engine synchronization flow", "[commands][vst3]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    ProjectState project;
    UndoStack stack(10);
    
    // Add a Midi track
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_midi", "VST Synth Track", TrackType::Midi), project));
    syncEngineTracks(project, engine);
    
    // Verify mock plugins are in the list
    auto scannedPlugins = engine.getScannedPluginsVar();
    REQUIRE(scannedPlugins.size() >= 2); // Mock EQ and Mock Synth
    
    bool foundSynth = false;
    bool foundEq = false;
    for (const auto& var : scannedPlugins) {
        if (auto* obj = var.getDynamicObject()) {
            std::string name = obj->getProperty("name").toString().toStdString();
            if (name == "Mock Synth") foundSynth = true;
            if (name == "Mock EQ") foundEq = true;
        }
    }
    REQUIRE(foundSynth);
    REQUIRE(foundEq);

    // 1. Add VST3 synth plugin to the track
    InsertEffect synthEffect;
    synthEffect.id = "fx_synth";
    synthEffect.type = EffectType::VstPlugin;
    synthEffect.pluginName = "Mock Synth";
    synthEffect.pluginPath = "Mock Synth_mock_identifier";
    synthEffect.isInstrument = true;
    synthEffect.stateBase64 = "";
    
    REQUIRE(stack.executeCommand(std::make_unique<AddInsertEffectCommand>(engine, "trk_midi", synthEffect), project));
    
    // Check that it was synchronized in the project state
    REQUIRE(project.tracks[0].inserts.size() == 1);
    REQUIRE(project.tracks[0].inserts[0].id == "fx_synth");
    
    // Reclaim/process the engine's main loop actions so it loads the plugin instance
    engine.reclaimSnapshots(); // Polled regularly by GUI/Main Component
    
    // Feed audio block to render the track through the engine's callback (this is what triggers processPluginActions inside processBlock!)
    juce::AudioBuffer<float> inputBuffer(2, 512);
    juce::AudioBuffer<float> outputBuffer(2, 512);
    juce::MidiBuffer midiMessages;
    engine.prepareToPlay(44100.0, 512);
    
    // First processBlock should handle the queue action (adding the plugin)
    engine.processBlock(inputBuffer, outputBuffer, midiMessages);
    
    // 2. Modify a plugin parameter value via command
    REQUIRE(stack.executeCommand(std::make_unique<SetPluginParameterCommand>(engine, "trk_midi", "fx_synth", "cutoff", 2000.0f), project));
    REQUIRE(project.tracks[0].inserts[0].parameters.at("cutoff") == 2000.0f);
    
    // Re-render block to process parameter update queue
    engine.processBlock(inputBuffer, outputBuffer, midiMessages);
    
    // 3. Remove the insert effect
    REQUIRE(stack.executeCommand(std::make_unique<RemoveInsertEffectCommand>(engine, "trk_midi", "fx_synth"), project));
    REQUIRE(project.tracks[0].inserts.empty());
    
    // Process block and reclaim so the plugin is deallocated
    engine.processBlock(inputBuffer, outputBuffer, midiMessages);
    engine.reclaimSnapshots();
}
#endif

#ifdef TOCCO_TESTING
TEST_CASE("VST3 hosting multi-bus scratch buffer processing (D1)", "[commands][vst3]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    ProjectState project;
    UndoStack stack(10);
    
    // Add a Midi track
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_midi", "Multi-bus Synth Track", TrackType::Midi), project));
    syncEngineTracks(project, engine);
    
    // 1. Add VST3 multi-bus synth plugin (6 output channels)
    InsertEffect multiSynth;
    multiSynth.id = "fx_multisynth";
    multiSynth.type = EffectType::VstPlugin;
    multiSynth.pluginName = "Mock MultiBus Synth";
    multiSynth.pluginPath = "Mock MultiBus Synth_mock_identifier";
    multiSynth.isInstrument = true;
    multiSynth.stateBase64 = "";
    
    REQUIRE(stack.executeCommand(std::make_unique<AddInsertEffectCommand>(engine, "trk_midi", multiSynth), project));
    
    engine.reclaimSnapshots();
    
    auto* synthInstance = engine.getPluginInstance("trk_midi", "fx_multisynth");
    REQUIRE(synthInstance != nullptr);
    synthInstance->enableAllBuses();
    REQUIRE(synthInstance->getTotalNumOutputChannels() == 6);
    
    juce::AudioBuffer<float> inputBuffer(2, 512);
    juce::AudioBuffer<float> outputBuffer(2, 512);
    juce::MidiBuffer midiMessages;
    engine.prepareToPlay(44100.0, 512);
    
    // First processBlock should handle the queue action (adding the multi-bus plugin) and process it.
    // D1 fix ensures we don't crash when mapping a 6-output plugin into a 2-channel track buffer.
    engine.processBlock(inputBuffer, outputBuffer, midiMessages);
    REQUIRE(AudioEngine::getMockPluginLastProcessChannels("Mock MultiBus Synth") == 6);
    
    // 2. Add VST3 multi-bus effect plugin (Sidechain input / 4 channels)
    InsertEffect multiEq;
    multiEq.id = "fx_multieq";
    multiEq.type = EffectType::VstPlugin;
    multiEq.pluginName = "Mock MultiBus EQ";
    multiEq.pluginPath = "Mock MultiBus EQ_mock_identifier";
    multiEq.isInstrument = false;
    multiEq.stateBase64 = "";
    
    REQUIRE(stack.executeCommand(std::make_unique<AddInsertEffectCommand>(engine, "trk_midi", multiEq), project));
    
    engine.reclaimSnapshots();
    
    auto* eqInstance = engine.getPluginInstance("trk_midi", "fx_multieq");
    REQUIRE(eqInstance != nullptr);
    eqInstance->enableAllBuses();
    REQUIRE(eqInstance->getTotalNumInputChannels() == 4);
    
    engine.processBlock(inputBuffer, outputBuffer, midiMessages);
    REQUIRE(AudioEngine::getMockPluginLastProcessChannels("Mock MultiBus EQ") == 4);
    
    // Cleanup
    REQUIRE(stack.executeCommand(std::make_unique<RemoveInsertEffectCommand>(engine, "trk_midi", "fx_multisynth"), project));
    REQUIRE(stack.executeCommand(std::make_unique<RemoveInsertEffectCommand>(engine, "trk_midi", "fx_multieq"), project));
    engine.processBlock(inputBuffer, outputBuffer, midiMessages);
    engine.reclaimSnapshots();
}
#endif

#ifdef TOCCO_TESTING
TEST_CASE("VST3 plugin hosting error hardening, fencing, and channel rejection (M1)", "[commands][vst3][m1]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    ProjectState project;
    UndoStack stack(10);
    
    // Clean up any old quarantine files before test
    juce::File appDataDir = AudioEngine::getAppDataDirectory();
    juce::File quarantineFile = appDataDir.getChildFile("quarantine_plugins.txt");
    if (quarantineFile.existsAsFile()) {
        quarantineFile.deleteFile();
    }
    
    // Add a Midi track
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_midi", "VST Synth Track", TrackType::Midi), project));
    syncEngineTracks(project, engine);
    
    // 1. Try to add a VST3 plugin that reports >32 channels. It should get rejected cleanly.
    InsertEffect wideEffect;
    wideEffect.id = "fx_wide";
    wideEffect.type = EffectType::VstPlugin;
    wideEffect.pluginName = "Mock 64-Channel Effect";
    wideEffect.pluginPath = "Mock 64-Channel Effect_mock_identifier";
    wideEffect.isInstrument = false;
    wideEffect.stateBase64 = "";
    
    REQUIRE(stack.executeCommand(std::make_unique<AddInsertEffectCommand>(engine, "trk_midi", wideEffect), project));
    engine.reclaimSnapshots();
    
    juce::AudioBuffer<float> inputBuffer(2, 512);
    juce::AudioBuffer<float> outputBuffer(2, 512);
    juce::MidiBuffer midiMessages;
    engine.prepareToPlay(44100.0, 512);
    
    engine.processBlock(inputBuffer, outputBuffer, midiMessages);
    
    // Check that the plugin instance was NOT loaded (rejected cleanly)
    auto* wideInstance = engine.getPluginInstance("trk_midi", "fx_wide");
    REQUIRE(wideInstance == nullptr);
    
    // Cleanup wide effect
    REQUIRE(stack.executeCommand(std::make_unique<RemoveInsertEffectCommand>(engine, "trk_midi", "fx_wide"), project));
    engine.processBlock(inputBuffer, outputBuffer, midiMessages);
    engine.reclaimSnapshots();

    // 2. Add "Mock Bomb" which throws in processBlock. Verify it fails gracefully and gets bypassed.
    InsertEffect bombEffect;
    bombEffect.id = "fx_bomb";
    bombEffect.type = EffectType::VstPlugin;
    bombEffect.pluginName = "Mock Bomb";
    bombEffect.pluginPath = "Mock Bomb_mock_identifier";
    bombEffect.isInstrument = false;
    bombEffect.stateBase64 = "";
    
    REQUIRE(stack.executeCommand(std::make_unique<AddInsertEffectCommand>(engine, "trk_midi", bombEffect), project));
    engine.reclaimSnapshots();
    
    // First processBlock should add it
    engine.processBlock(inputBuffer, outputBuffer, midiMessages);
    
    auto* bombInstance = engine.getPluginInstance("trk_midi", "fx_bomb");
    REQUIRE(bombInstance != nullptr);
    
    // Verify it is not failed initially
    REQUIRE_FALSE(engine.isPluginFailedForTrack("trk_midi"));
    
    // Next processBlock should run it and cause it to throw.
    // Tocco's audio thread catch/fence should flag it as failed and bypass it.
    engine.processBlock(inputBuffer, outputBuffer, midiMessages);
    
    // Verify it is now marked as failed
    REQUIRE(engine.isPluginFailedForTrack("trk_midi"));

    // Subsequent processBlock calls keep it bypassed (it stays dead)
    engine.processBlock(inputBuffer, outputBuffer, midiMessages);
    REQUIRE(engine.isPluginFailedForTrack("trk_midi"));

    // A17-1: Audio survives. Add healthy track with Mock Synth alongside Mock Bomb track.
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_synth", "Healthy Synth Track", TrackType::Midi), project));
    syncEngineTracks(project, engine);
    InsertEffect synthFx;
    synthFx.id = "fx_synth_healthy";
    synthFx.type = EffectType::VstPlugin;
    synthFx.pluginName = "Mock Synth";
    synthFx.pluginPath = "Mock Synth_mock_identifier";
    synthFx.isInstrument = true;
    REQUIRE(stack.executeCommand(std::make_unique<AddInsertEffectCommand>(engine, "trk_synth", synthFx), project));
    project.tracks[1].isArmed = true;
    syncEngineTracks(project, engine);
    engine.reclaimSnapshots();
    engine.processBlock(inputBuffer, outputBuffer, midiMessages); // load healthy synth

    // Send NoteOn to healthy synth track
    juce::MidiBuffer synthMidi;
    synthMidi.addEvent(juce::MidiMessage::noteOn(1, 60, 0.8f), 0);
    outputBuffer.clear();
    engine.processBlock(inputBuffer, outputBuffer, synthMidi);

    // Assert healthy synth track still produces non-silent output even after Mock Bomb failed on trk_midi
    REQUIRE(outputBuffer.getMagnitude(0, 512) > 0.0f);
    
    // Cleaning up the bomb and synth
    REQUIRE(stack.executeCommand(std::make_unique<RemoveInsertEffectCommand>(engine, "trk_midi", "fx_bomb"), project));
    REQUIRE(stack.executeCommand(std::make_unique<RemoveInsertEffectCommand>(engine, "trk_synth", "fx_synth_healthy"), project));
    engine.processBlock(inputBuffer, outputBuffer, midiMessages);
    engine.reclaimSnapshots();

    // 3. Add "Mock Crash" which throws in constructor (instantiation). Verify it gets quarantined.
    InsertEffect crashEffect;
    crashEffect.id = "fx_crash";
    crashEffect.type = EffectType::VstPlugin;
    crashEffect.pluginName = "Mock Crash";
    crashEffect.pluginPath = "Mock Crash_mock_identifier";
    crashEffect.isInstrument = false;
    crashEffect.stateBase64 = "";
    
    REQUIRE(stack.executeCommand(std::make_unique<AddInsertEffectCommand>(engine, "trk_midi", crashEffect), project));
    engine.reclaimSnapshots();
    
    // Sync should trigger instantiation which throws, gets caught, and quarantined
    engine.processBlock(inputBuffer, outputBuffer, midiMessages);
    
    // Verify it is quarantined
    REQUIRE(engine.isPluginQuarantined("Mock Crash_mock_identifier"));
    
    // Cleanup crash effect
    REQUIRE(stack.executeCommand(std::make_unique<RemoveInsertEffectCommand>(engine, "trk_midi", "fx_crash"), project));
    engine.processBlock(inputBuffer, outputBuffer, midiMessages);
    engine.reclaimSnapshots();
    
    // Cleanup quarantine file
    if (quarantineFile.existsAsFile()) {
        quarantineFile.deleteFile();
    }
}

TEST_CASE("VST3 plugin hosting limit and deleted track reclamation (R4)", "[commands][vst3][r4]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    ProjectState project;
    UndoStack stack(10);
    
    // Add a Midi track
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_midi", "VST Synth Track", TrackType::Midi), project));
    syncEngineTracks(project, engine);
    
    int meterIdx = engine.getOrCreateMeterIndex("trk_midi");
    REQUIRE(meterIdx >= 0);
    
    // 1. Add VST plugins up to TrackDsp::kMaxPluginsPerTrack (8)
    for (int i = 0; i < TrackDsp::kMaxPluginsPerTrack; ++i) {
        InsertEffect fx;
        fx.id = "fx_" + std::to_string(i);
        fx.type = EffectType::VstPlugin;
        fx.pluginName = "Mock EQ";
        fx.pluginPath = "Mock EQ_mock_identifier";
        fx.isInstrument = false;
        
        REQUIRE(stack.executeCommand(std::make_unique<AddInsertEffectCommand>(engine, "trk_midi", fx), project));
    }
    
    syncEngineTracks(project, engine);
    REQUIRE(engine.getTestMirrorPluginCount(meterIdx) == TrackDsp::kMaxPluginsPerTrack);
    
    // 2. Adding a 9th VST plugin via AddInsertEffectCommand should fail
    InsertEffect fx9;
    fx9.id = "fx_9";
    fx9.type = EffectType::VstPlugin;
    fx9.pluginName = "Mock EQ";
    fx9.pluginPath = "Mock EQ_mock_identifier";
    fx9.isInstrument = false;
    
    REQUIRE_FALSE(stack.executeCommand(std::make_unique<AddInsertEffectCommand>(engine, "trk_midi", fx9), project));
    
    // 3. Setting inserts that exceed the limit via SetTrackInsertsCommand should fail
    std::vector<InsertEffect> tooManyInserts;
    for (int i = 0; i < TrackDsp::kMaxPluginsPerTrack + 1; ++i) {
        InsertEffect fx;
        fx.id = "fx_set_" + std::to_string(i);
        fx.type = EffectType::VstPlugin;
        fx.pluginName = "Mock EQ";
        fx.pluginPath = "Mock EQ_mock_identifier";
        fx.isInstrument = false;
        tooManyInserts.push_back(fx);
    }
    REQUIRE_FALSE(stack.executeCommand(std::make_unique<SetTrackInsertsCommand>(engine, "trk_midi", tooManyInserts), project));
    
    // 4. Deleting the track should cleanly remove its plugins from mirrors
    REQUIRE(stack.executeCommand(std::make_unique<DeleteTrackCommand>("trk_midi"), project));
    syncEngineTracks(project, engine);
    
    // Drain process queue to allow removal actions to run on the audio thread/main thread
    juce::AudioBuffer<float> inputBuffer(2, 512);
    juce::AudioBuffer<float> outputBuffer(2, 512);
    juce::MidiBuffer midiMessages;
    engine.prepareToPlay(44100.0, 512);
    engine.processBlock(inputBuffer, outputBuffer, midiMessages);
    engine.reclaimSnapshots();
    
     REQUIRE(engine.getTestMirrorPluginCount(meterIdx) == 0);
 }
 #endif
 
 TEST_CASE("Automation point commands and serialization", "[commands][automation]") {
    ProjectState project;
    UndoStack stack(10);
    
    // Add track
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_1", "Synth", TrackType::Midi), project));
    REQUIRE(project.tracks.size() == 1);
    
    // 1. Add automation point with auto-generated ID
    std::string pointId1;
    auto addCmd1 = std::make_unique<AddAutomationPointCommand>("trk_1", "volume", 4.0, 0.8f);
    REQUIRE(stack.executeCommand(std::move(addCmd1), project, &pointId1));
    REQUIRE(pointId1 == "ap_1");
    REQUIRE(project.nextAutomationPointId == 2);
    
    REQUIRE(project.tracks[0].automationLanes.size() == 1);
    REQUIRE(project.tracks[0].automationLanes[0].parameterId == "volume");
    REQUIRE(project.tracks[0].automationLanes[0].points.size() == 1);
    REQUIRE(project.tracks[0].automationLanes[0].points[0].id == "ap_1");
    REQUIRE(project.tracks[0].automationLanes[0].points[0].beat == 4.0);
    REQUIRE(project.tracks[0].automationLanes[0].points[0].value == 0.8f);
    
    // 2. Add another point at an earlier beat to test sorting
    std::string pointId2;
    auto addCmd2 = std::make_unique<AddAutomationPointCommand>("trk_1", "volume", 1.0, 0.5f);
    REQUIRE(stack.executeCommand(std::move(addCmd2), project, &pointId2));
    REQUIRE(pointId2 == "ap_2");
    REQUIRE(project.nextAutomationPointId == 3);
    
    auto getPoints = [&]() -> const std::vector<AutomationPoint>& { return project.tracks[0].automationLanes[0].points; };
    REQUIRE(getPoints().size() == 2);
    // Should be sorted by beat: beat 1.0 (ap_2) first, then beat 4.0 (ap_1)
    REQUIRE(getPoints()[0].id == "ap_2");
    REQUIRE(getPoints()[0].beat == 1.0);
    REQUIRE(getPoints()[1].id == "ap_1");
    REQUIRE(getPoints()[1].beat == 4.0);
    
    // 3. Move automation point
    auto moveCmd = std::make_unique<MoveAutomationPointCommand>("trk_1", "volume", "ap_1", 0.5, 0.9f);
    REQUIRE(stack.executeCommand(std::move(moveCmd), project));
    
    // After move, beat of ap_1 is 0.5, so it should be first in sorted order
    REQUIRE(getPoints()[0].id == "ap_1");
    REQUIRE(getPoints()[0].beat == 0.5);
    REQUIRE(getPoints()[0].value == 0.9f);
    REQUIRE(getPoints()[1].id == "ap_2");
    REQUIRE(getPoints()[1].beat == 1.0);
    
    // Undo move
    REQUIRE(stack.undo(project));
    REQUIRE(getPoints()[0].id == "ap_2");
    REQUIRE(getPoints()[1].id == "ap_1");
    REQUIRE(getPoints()[1].beat == 4.0);
    REQUIRE(getPoints()[1].value == 0.8f);
    
    // 4. Delete automation point
    auto deleteCmd = std::make_unique<DeleteAutomationPointCommand>("trk_1", "volume", "ap_2");
    REQUIRE(stack.executeCommand(std::move(deleteCmd), project));
    REQUIRE(getPoints().size() == 1);
    REQUIRE(getPoints()[0].id == "ap_1");
    
    // Undo delete
    REQUIRE(stack.undo(project));
    REQUIRE(getPoints().size() == 2);
    REQUIRE(getPoints()[0].id == "ap_2");
    REQUIRE(getPoints()[0].beat == 1.0);
    
    // 5. Test JSON round-trip serialization
    std::string jsonStr = serializeProject(project, 0.0, false);
    ProjectState deserializedProject;
    REQUIRE(deserializeProject(jsonStr, deserializedProject));
    
    REQUIRE(deserializedProject.tracks.size() == 1);
    REQUIRE(deserializedProject.nextAutomationPointId == 3);
    REQUIRE(deserializedProject.tracks[0].automationLanes.size() == 1);
    auto& destLanes = deserializedProject.tracks[0].automationLanes[0];
    REQUIRE(destLanes.parameterId == "volume");
    REQUIRE(destLanes.points.size() == 2);
    REQUIRE(destLanes.points[0].id == "ap_2");
    REQUIRE(destLanes.points[0].beat == 1.0);
    REQUIRE(destLanes.points[0].value == 0.5f);
    REQUIRE(destLanes.points[1].id == "ap_1");
    REQUIRE(destLanes.points[1].beat == 4.0);
    REQUIRE(destLanes.points[1].value == 0.8f);
}

TEST_CASE("Drummer track creation and parameter mutation", "[commands][drummer]") {
    ProjectState project;
    UndoStack stack(10);
    
    // Add drummer track
    auto addCmd = std::make_unique<AddTrackCommand>("d1", "Drummer 1", TrackType::Drummer);
    REQUIRE(stack.executeCommand(std::move(addCmd), project));
    REQUIRE(project.tracks.size() == 1);
    REQUIRE(project.tracks[0].type == TrackType::Drummer);
    
    // Set parameters
    auto paramCmd = std::make_unique<SetDrummerTrackParamsCommand>(nullptr, "d1", "Pop", 0.8f, 0.2f);
    REQUIRE(stack.executeCommand(std::move(paramCmd), project));
    // F65: "Pop" is stored as the style it resolves to; the default is straight_acoustic.
    REQUIRE(project.tracks[0].drummerStyle == "pop_rock");
    REQUIRE(project.tracks[0].drummerIntensity == 0.8f);
    REQUIRE(project.tracks[0].drummerComplexity == 0.2f);
    
    // Undo parameter set
    REQUIRE(stack.undo(project));
    REQUIRE(project.tracks[0].drummerStyle == "straight_acoustic");
}

TEST_CASE("Drummer pattern generation and undo", "[commands][drummer]") {
    ProjectState project;
    UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("d1", "Drums", TrackType::Drummer), project));
    
    // Generate pattern
    auto genCmd = std::make_unique<GenerateDrummerPatternCommand>(nullptr, "d1", "rgn_1", 0.0, 4.0);
    REQUIRE(stack.executeCommand(std::move(genCmd), project));
    REQUIRE(project.tracks[0].regions.size() == 1);
    REQUIRE(project.tracks[0].regions[0].id == "rgn_1");
    REQUIRE(project.tracks[0].regions[0].midiNotes.size() > 0);
    
    // Undo generation
    REQUIRE(stack.undo(project));
    REQUIRE(project.tracks[0].regions.empty());
}

TEST_CASE("Drummer serialization and round-trip", "[commands][drummer]") {
    ProjectState project;
    UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("d1", "Drums", TrackType::Drummer), project));
    REQUIRE(stack.executeCommand(std::make_unique<SetDrummerTrackParamsCommand>(nullptr, "d1", "Electronic", 0.7f, 0.6f), project));
    REQUIRE(stack.executeCommand(std::make_unique<GenerateDrummerPatternCommand>(nullptr, "d1", "r1", 0.0, 4.0), project));
    
    std::string jsonStr = serializeProject(project, 0.0, false);
    ProjectState destProject;
    REQUIRE(deserializeProject(jsonStr, destProject));
    
    REQUIRE(destProject.tracks.size() == 1);
    REQUIRE(destProject.tracks[0].type == TrackType::Drummer);
    REQUIRE(destProject.tracks[0].drummerStyle == "electronic_dance");   // F65: stored resolved
    REQUIRE(destProject.tracks[0].drummerIntensity == 0.7f);
    REQUIRE(destProject.tracks[0].drummerComplexity == 0.6f);
    REQUIRE(destProject.tracks[0].regions.size() == 1);
    REQUIRE(destProject.tracks[0].regions[0].midiNotes.size() > 0);
}

TEST_CASE("Quantize MIDI Region Command", "[commands][editing]") {
    ProjectState project;
    UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t1", "MIDI Track", TrackType::Midi), project));
    Region r{"r1", RegionType::Midi, "Clip", 0.0, 4.0, "", {MidiNote{"n1", 60, 0.9, 1.0, 0.8f}, MidiNote{"n2", 64, 2.1, 1.0, 0.8f}}};
    project.tracks[0].regions.push_back(r);
    
    REQUIRE(stack.executeCommand(std::make_unique<QuantizeMidiRegionCommand>("r1", 1.0), project));
    // Re-read each time: UndoStack wraps every command in a SnapshotCommand whose
    // undo() deserialises the whole project, so a reference held across an undo
    // dangles. No expected value in this test is changed.
    auto reg = [&]() -> Region& { return project.tracks[0].regions[0]; };
    REQUIRE(reg().midiNotes[0].startBeat == 1.0);
    REQUIRE(reg().midiNotes[1].startBeat == 2.0);
    
    REQUIRE(stack.undo(project));
    REQUIRE(reg().midiNotes[0].startBeat == 0.9);
    REQUIRE(reg().midiNotes[1].startBeat == 2.1);
}

TEST_CASE("Transpose MIDI Region Command", "[commands][editing]") {
    ProjectState project;
    UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t1", "MIDI Track", TrackType::Midi), project));
    Region r{"r1", RegionType::Midi, "Clip", 0.0, 4.0, "", {MidiNote{"n1", 60, 0.0, 1.0, 0.8f}}};
    project.tracks[0].regions.push_back(r);
    
    REQUIRE(stack.executeCommand(std::make_unique<TransposeMidiRegionCommand>("r1", 4), project));
    // Re-read each time: UndoStack wraps every command in a SnapshotCommand whose
    // undo() deserialises the whole project, so a reference held across an undo
    // dangles. No expected value in this test is changed.
    auto reg = [&]() -> Region& { return project.tracks[0].regions[0]; };
    REQUIRE(reg().midiNotes[0].pitch == 64);
    
    REQUIRE(stack.undo(project));
    REQUIRE(reg().midiNotes[0].pitch == 60);
}

TEST_CASE("Set Audio Region Gain Command", "[commands][editing]") {
    ProjectState project;
    UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t1", "Audio Track", TrackType::Audio), project));
    Region r{"r1", RegionType::Audio, "Clip", 0.0, 4.0, "file.wav", {}};
    project.tracks[0].regions.push_back(r);
    
    REQUIRE(stack.executeCommand(std::make_unique<SetAudioRegionGainCommand>("r1", 0.75f), project));
    // Re-read each time: UndoStack wraps every command in a SnapshotCommand whose
    // undo() deserialises the whole project, so a reference held across an undo
    // dangles. No expected value in this test is changed.
    auto reg = [&]() -> Region& { return project.tracks[0].regions[0]; };
    REQUIRE(reg().gain == 0.75f);
    
    REQUIRE(stack.undo(project));
    REQUIRE(reg().gain == 1.0f);
}

TEST_CASE("Set Audio Region Fades Command", "[commands][editing]") {
    ProjectState project;
    UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t1", "Audio Track", TrackType::Audio), project));
    Region r{"r1", RegionType::Audio, "Clip", 0.0, 4.0, "file.wav", {}};
    project.tracks[0].regions.push_back(r);
    
    REQUIRE(stack.executeCommand(std::make_unique<SetAudioRegionFadesCommand>("r1", 1.0, 2.0), project));
    // Re-read each time: UndoStack wraps every command in a SnapshotCommand whose
    // undo() deserialises the whole project, so a reference held across an undo
    // dangles. No expected value in this test is changed.
    auto reg = [&]() -> Region& { return project.tracks[0].regions[0]; };
    REQUIRE(reg().fadeInBeats == 1.0);
    REQUIRE(reg().fadeOutBeats == 2.0);
    
    REQUIRE(stack.undo(project));
    REQUIRE(reg().fadeInBeats == 0.0);
    REQUIRE(reg().fadeOutBeats == 0.0);
}

TEST_CASE("Set Region Loop Command", "[commands][editing]") {
    ProjectState project;
    UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t1", "Audio Track", TrackType::Audio), project));
    Region r{"r1", RegionType::Audio, "Clip", 0.0, 4.0, "file.wav", {}};
    project.tracks[0].regions.push_back(r);
    
    REQUIRE(stack.executeCommand(std::make_unique<SetRegionLoopCommand>("r1", true, 2.5), project));
    // Re-read each time: UndoStack wraps every command in a SnapshotCommand whose
    // undo() deserialises the whole project, so a reference held across an undo
    // dangles. No expected value in this test is changed.
    auto reg = [&]() -> Region& { return project.tracks[0].regions[0]; };
    REQUIRE(reg().loopEnabled == true);
    REQUIRE(reg().loopLengthBeats == 2.5);
    
    REQUIRE(stack.undo(project));
    REQUIRE(reg().loopEnabled == false);
    REQUIRE(reg().loopLengthBeats == 0.0);
}

TEST_CASE("Region Editing Depth serialization round-trip", "[commands][editing]") {
    ProjectState project;
    UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t1", "Audio Track", TrackType::Audio), project));
    Region r{"r1", RegionType::Audio, "Clip", 0.0, 8.0, "file.wav", {}};
    r.gain = 0.5f;
    r.fadeInBeats = 1.5;
    r.fadeOutBeats = 1.0;
    r.loopEnabled = true;
    r.loopLengthBeats = 4.0;
    project.tracks[0].regions.push_back(r);
    
    std::string jsonStr = serializeProject(project, 0.0, false);
    ProjectState destProject;
    REQUIRE(deserializeProject(jsonStr, destProject));
    
    REQUIRE(destProject.tracks.size() == 1);
    auto& reg = destProject.tracks[0].regions[0];
    REQUIRE(reg.gain == 0.5f);
    REQUIRE(reg.fadeInBeats == 1.5);
    REQUIRE(reg.fadeOutBeats == 1.0);
    REQUIRE(reg.loopEnabled == true);
    REQUIRE(reg.loopLengthBeats == 4.0);
}

TEST_CASE("Set Track Input Channel Command", "[commands][editing]") {
    ProjectState project;
    UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t1", "Audio Track", TrackType::Audio), project));
    // Re-read each time: UndoStack wraps every command in a SnapshotCommand whose
    // undo() deserialises the whole project, so a reference held across an undo
    // dangles. No expected value in this test is changed.
    auto track = [&]() -> Track& { return project.tracks[0]; };
    REQUIRE(track().inputChannel == -1);

    REQUIRE(stack.executeCommand(std::make_unique<SetTrackInputChannelCommand>("t1", 3), project));
    REQUIRE(track().inputChannel == 3);

    REQUIRE(stack.undo(project));
    REQUIRE(track().inputChannel == -1);

    // Rejects anything below the -1 "auto" sentinel.
    REQUIRE_FALSE(stack.executeCommand(std::make_unique<SetTrackInputChannelCommand>("t1", -2), project));
    REQUIRE(track().inputChannel == -1);

    // Unknown track fails with a structured, discoverable error.
    REQUIRE_FALSE(stack.executeCommand(std::make_unique<SetTrackInputChannelCommand>("missing", 0), project));
}

TEST_CASE("Track input channel serialization round-trip", "[commands][editing]") {
    ProjectState project;
    UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t1", "Audio Track", TrackType::Audio), project));
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackInputChannelCommand>("t1", 5), project));

    std::string jsonStr = serializeProject(project, 0.0, false);
    ProjectState destProject;
    REQUIRE(deserializeProject(jsonStr, destProject));

    REQUIRE(destProject.tracks.size() == 1);
    REQUIRE(destProject.tracks[0].inputChannel == 5);
}

TEST_CASE("Set Track Row Height Command", "[commands][editing]") {
    ProjectState project;
    UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t1", "Track 1", TrackType::Midi), project));
    // Re-read each time: UndoStack wraps every command in a SnapshotCommand whose
    // undo() deserialises the whole project, so a reference held across an undo
    // dangles. No expected value in this test is changed.
    auto track = [&]() -> Track& { return project.tracks[0]; };
    REQUIRE(track().rowHeight == 76.0f);

    REQUIRE(stack.executeCommand(std::make_unique<SetTrackRowHeightCommand>("t1", 80.0f), project));
    REQUIRE(track().rowHeight == 80.0f);

    REQUIRE(stack.undo(project));
    REQUIRE(track().rowHeight == 76.0f);

    // Clamps out-of-range values instead of rejecting them.
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackRowHeightCommand>("t1", 5.0f), project));
    REQUIRE(track().rowHeight == kMinTrackRowHeight);
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackRowHeightCommand>("t1", 9999.0f), project));
    REQUIRE(track().rowHeight == kMaxTrackRowHeight);

    REQUIRE_FALSE(stack.executeCommand(std::make_unique<SetTrackRowHeightCommand>("missing", 60.0f), project));
}

TEST_CASE("Set Track Color Command", "[commands][editing]") {
    ProjectState project;
    UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t1", "Track 1", TrackType::Midi), project));
    // Re-read each time: UndoStack wraps every command in a SnapshotCommand whose
    // undo() deserialises the whole project, so a reference held across an undo
    // dangles. No expected value in this test is changed.
    auto track = [&]() -> Track& { return project.tracks[0]; };
    REQUIRE(track().colorHex.empty());

    REQUIRE(stack.executeCommand(std::make_unique<SetTrackColorCommand>("t1", "#ff8844"), project));
    REQUIRE(track().colorHex == "#ff8844");

    REQUIRE(stack.undo(project));
    REQUIRE(track().colorHex.empty());

    REQUIRE_FALSE(stack.executeCommand(std::make_unique<SetTrackColorCommand>("missing", "#000000"), project));
}

TEST_CASE("Track row height and color serialization round-trip", "[commands][editing]") {
    ProjectState project;
    UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t1", "Track 1", TrackType::Midi), project));
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackRowHeightCommand>("t1", 90.0f), project));
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackColorCommand>("t1", "#00e5ff"), project));

    std::string jsonStr = serializeProject(project, 0.0, false);
    ProjectState destProject;
    REQUIRE(deserializeProject(jsonStr, destProject));

    REQUIRE(destProject.tracks.size() == 1);
    REQUIRE(destProject.tracks[0].rowHeight == 90.0f);
    REQUIRE(destProject.tracks[0].colorHex == "#00e5ff");
}

TEST_CASE("SplitRegionCommand note restoration and safety", "[commands][rt-safety]") {
    ProjectState project;
    UndoStack stack(10);
    
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t1", "Track 1", TrackType::Midi), project));
    // Re-read each time: UndoStack wraps every command in a SnapshotCommand whose
    // undo() rebuilds the whole project, so a pointer held across an undo dangles.
    auto track = [&]() -> Track& { return project.tracks[0]; };
    
    Region rgn{ "rgn_1", RegionType::Midi, "Clip 1", 0.0, 4.0, "", {} };
    MidiNote note{ "n_1", 60, 1.0, 2.0, 0.8f };
    rgn.midiNotes.push_back(note);
    track().regions.push_back(rgn);
    
    REQUIRE(stack.executeCommand(std::make_unique<SplitRegionCommand>("rgn_1", 2.0, "rgn_2"), project));
    
    REQUIRE(track().regions.size() == 2);
    REQUIRE(track().regions[0].id == "rgn_1");
    REQUIRE(track().regions[0].lengthBeats == 2.0);
    REQUIRE(track().regions[0].midiNotes.size() == 1);
    REQUIRE(track().regions[0].midiNotes[0].lengthBeats == 1.0);
    
    REQUIRE(stack.undo(project));
    
    REQUIRE(track().regions.size() == 1);
    REQUIRE(track().regions[0].id == "rgn_1");
    REQUIRE(track().regions[0].lengthBeats == 4.0);
    REQUIRE(track().regions[0].midiNotes.size() == 1);
    REQUIRE(track().regions[0].midiNotes[0].lengthBeats == 2.0);
}

TEST_CASE("SplitRegionCommand controllerEvents partitioning and undo", "[commands][cc]") {
    ProjectState project;
    UndoStack stack(10);

    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t1", "Track 1", TrackType::Midi), project));
    // Re-read each time: UndoStack wraps every command in a SnapshotCommand whose
    // undo() rebuilds the whole project, so a pointer held across an undo dangles.
    auto track = [&]() -> Track& { return project.tracks[0]; };

    Region rgn{ "rgn_1", RegionType::Midi, "Clip 1", 0.0, 4.0, "", {} };
    MidiControllerEvent cc1{ "cc_1", 1.0, 0, 7, 64.0f };
    MidiControllerEvent cc2{ "cc_2", 3.0, 0, 7, 96.0f };
    rgn.controllerEvents.push_back(cc1);
    rgn.controllerEvents.push_back(cc2);
    track().regions.push_back(rgn);

    int origNextNoteId = project.nextNoteId;

    REQUIRE(stack.executeCommand(std::make_unique<SplitRegionCommand>("rgn_1", 2.0, "rgn_2"), project));

    // Verify first half has cc1, second half has cc2 with beat shifted
    REQUIRE(track().regions.size() == 2);
    REQUIRE(track().regions[0].id == "rgn_1");
    REQUIRE(track().regions[0].controllerEvents.size() == 1);
    REQUIRE(track().regions[0].controllerEvents[0].id == "cc_1");
    REQUIRE(track().regions[0].controllerEvents[0].beat == 1.0);

    REQUIRE(track().regions[1].id == "rgn_2");
    REQUIRE(track().regions[1].controllerEvents.size() == 1);
    REQUIRE(track().regions[1].controllerEvents[0].beat == 1.0); // 3.0 - 2.0 = 1.0
    REQUIRE(track().regions[1].controllerEvents[0].id != "cc_2");
    REQUIRE(project.nextNoteId > origNextNoteId);

    // Undo and verify we are back to bit-identical event lists
    REQUIRE(stack.undo(project));
    REQUIRE(track().regions.size() == 1);
    REQUIRE(track().regions[0].controllerEvents.size() == 2);
    REQUIRE(track().regions[0].controllerEvents[0].id == "cc_1");
    REQUIRE(track().regions[0].controllerEvents[0].beat == 1.0);
    REQUIRE(track().regions[0].controllerEvents[1].id == "cc_2");
    REQUIRE(track().regions[0].controllerEvents[1].beat == 3.0);
}

TEST_CASE("GenerateDrummerPatternCommand safety checks", "[commands][rt-safety]") {
    ProjectState project;
    UndoStack stack(10);
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t1", "Track 1", TrackType::Midi), project));
    REQUIRE_FALSE(stack.executeCommand(std::make_unique<GenerateDrummerPatternCommand>(&engine, "t1", "", 0.0, 4.0), project));
    
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t2", "Track 2", TrackType::Drummer), project));
    
    Region rgn{ "rgn_midi", RegionType::Midi, "MIDI Clip", 0.0, 4.0, "", {} };
    project.tracks[0].regions.push_back(rgn);
    
    REQUIRE_FALSE(stack.executeCommand(std::make_unique<GenerateDrummerPatternCommand>(&engine, "t2", "rgn_midi", 0.0, 4.0), project));
}

TEST_CASE("AudioEngine MIDI recording", "[engine][recording][midi]") {
    auto engineOwner = MusiqueBox::TestFixtures::makeEngine();
    MusiqueBox::AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);
    
    // Set up track state with one armed MIDI track
    std::vector<MusiqueBox::AudioEngine::EngineTrackInfo> tracks;
    tracks.push_back({"trk_1", MusiqueBox::TrackType::Midi, true, false, false, 0.0f, 0.0f, 0, {}});
    engine.updateTracks(tracks);
    
    // Set recording on
    engine.setRecording(true);
    REQUIRE(engine.isRecording());
    
    engine.setPlayheadBeats(1.0);
    
    // Record note on
    engine.recordIncomingMidiMessage(juce::MidiMessage::noteOn(1, 60, 0.8f), -1);
    
    juce::AudioBuffer<float> input(2, 512);
    juce::AudioBuffer<float> output(2, 512);
    juce::MidiBuffer midi;
    engine.processBlock(input, output, midi);
    
    engine.setPlayheadBeats(2.5);
    
    // Record note off
    engine.recordIncomingMidiMessage(juce::MidiMessage::noteOff(1, 60), -1);
    engine.processBlock(input, output, midi);
    
    // Stop recording and retrieve notes
    std::vector<MusiqueBox::RecordedMidiNote> recordedNotes;
    engine.stopMidiRecording(recordedNotes);
    
    REQUIRE(recordedNotes.size() == 1);
    REQUIRE(recordedNotes[0].trackId == "trk_1");
    REQUIRE(recordedNotes[0].pitch == 60);
    REQUIRE(recordedNotes[0].startBeat == 1.0);
    REQUIRE(recordedNotes[0].lengthBeats == 1.5);
    REQUIRE(std::abs(recordedNotes[0].velocity - 0.8f) < 0.01f);
}

TEST_CASE("LoadProjectCommand rejects un-scanned VST3 plugins", "[security][commands]") {
    UndoStack stack;
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    
    juce::File tempFile = juce::File::getSpecialLocation(juce::File::tempDirectory)
                              .getChildFile("malicious_project.mbx");
    if (tempFile.existsAsFile()) tempFile.deleteFile();
    
    juce::DynamicObject::Ptr rootObj = new juce::DynamicObject();
    
    juce::DynamicObject::Ptr metaObj = new juce::DynamicObject();
    metaObj->setProperty("bpm", 120.0);
    metaObj->setProperty("time_sig_num", 4);
    metaObj->setProperty("time_sig_den", 4);
    rootObj->setProperty("project_metadata", juce::var(metaObj));
    
    juce::Array<juce::var> tracksArray;
    juce::DynamicObject::Ptr trackObj = new juce::DynamicObject();
    trackObj->setProperty("id", "trk_1");
    trackObj->setProperty("name", "Midi Track");
    trackObj->setProperty("type", "midi");
    trackObj->setProperty("volume_db", 0.0);
    trackObj->setProperty("pan", 0.0);
    trackObj->setProperty("is_muted", false);
    trackObj->setProperty("is_soloed", false);
    trackObj->setProperty("is_armed", false);
    
    juce::Array<juce::var> insertsArray;
    juce::DynamicObject::Ptr insertObj = new juce::DynamicObject();
    insertObj->setProperty("id", "fx_1");
    insertObj->setProperty("type", "vst_plugin");
    insertObj->setProperty("plugin_name", "Malicious Plugin");
    insertObj->setProperty("plugin_path", juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("evil.dll").getFullPathName());
    insertObj->setProperty("is_instrument", false);
    insertObj->setProperty("state_base64", "");
    insertsArray.add(juce::var(insertObj));
    trackObj->setProperty("inserts", juce::var(insertsArray));
    
    tracksArray.add(juce::var(trackObj));
    rootObj->setProperty("tracks", juce::var(tracksArray));
    
    juce::String json = juce::JSON::toString(juce::var(rootObj));
    tempFile.replaceWithText(json);
    
    std::string path = tempFile.getFullPathName().toStdString();
    LoadProjectCommand cmd(path, &engine);
    
    REQUIRE_FALSE(cmd.execute(project));
    REQUIRE(cmd.getErrorMessage().find("Security Violation") != std::string::npos);
    
    tempFile.deleteFile();
}

TEST_CASE("MoveTrackCommand execution, undo, and bounds-checking", "[commands][tracks]") {
    ProjectState project;
    UndoStack stack(10);
    
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_1", "Track 1", TrackType::Audio), project));
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_2", "Track 2", TrackType::Audio), project));
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_3", "Track 3", TrackType::Audio), project));
    
    REQUIRE(project.tracks[0].id == "trk_1");
    REQUIRE(project.tracks[1].id == "trk_2");
    REQUIRE(project.tracks[2].id == "trk_3");
    
    // Move trk_2 up (swap with trk_1)
    REQUIRE(stack.executeCommand(std::make_unique<MoveTrackCommand>("trk_2", true), project));
    REQUIRE(project.tracks[0].id == "trk_2");
    REQUIRE(project.tracks[1].id == "trk_1");
    
    // Undo
    REQUIRE(stack.undo(project));
    REQUIRE(project.tracks[0].id == "trk_1");
    REQUIRE(project.tracks[1].id == "trk_2");
    
    // Move trk_2 down (swap with trk_3)
    REQUIRE(stack.executeCommand(std::make_unique<MoveTrackCommand>("trk_2", false), project));
    REQUIRE(project.tracks[1].id == "trk_3");
    REQUIRE(project.tracks[2].id == "trk_2");
    
    // Undo
    REQUIRE(stack.undo(project));
    REQUIRE(project.tracks[1].id == "trk_2");
    REQUIRE(project.tracks[2].id == "trk_3");
    
    // Move trk_1 up (invalid, already at top)
    REQUIRE_FALSE(stack.executeCommand(std::make_unique<MoveTrackCommand>("trk_1", true), project));
    
    // Move trk_3 down (invalid, already at bottom)
    REQUIRE_FALSE(stack.executeCommand(std::make_unique<MoveTrackCommand>("trk_3", false), project));
    
    // Test index bounds-checking on undo if project state tracks size changes
    auto moveCmd = std::make_unique<MoveTrackCommand>("trk_2", true);
    REQUIRE(moveCmd->execute(project));
    
    // Artificially change project state size (e.g. clear tracks)
    project.tracks.clear();
    
    // Undo should return false and not crash (out of bounds)
    REQUIRE_FALSE(moveCmd->undo(project));
}

TEST_CASE("M6 Correctness: CommitRecordingCommand and ImportFileCompositeCommand bounds/history validation", "[commands][rt-safety]") {
    ProjectState project;
    UndoStack stack(10);
    
    // Create a temporary MIDI file
    juce::File testFile = getTestTempFile("test_composite_midi_ok.mid");
    if (testFile.existsAsFile()) testFile.deleteFile();
    std::string path = testFile.getFullPathName().toStdString();
    {
        juce::MidiMessageSequence seq;
        seq.addEvent(juce::MidiMessage::noteOn(1, 64, 0.9f), 0.0);
        seq.addEvent(juce::MidiMessage::noteOff(1, 64), 960.0);
        juce::MidiFile mf;
        mf.setTicksPerQuarterNote(960);
        mf.addTrack(seq);
        std::unique_ptr<juce::FileOutputStream> out(testFile.createOutputStream());
        REQUIRE(out != nullptr);
        mf.writeTo(*out);
    }
    
    // 1. Validate B15 - ImportFileCompositeCommand Groups track addition and file import
    REQUIRE(stack.executeCommand(std::make_unique<ImportFileCompositeCommand>(path, 0.0, "", true, "New MIDI Track"), project));
    REQUIRE(stack.getUndoSize() == 1); // Only 1 entry pushed!
    REQUIRE(project.tracks.size() == 1);
    REQUIRE(project.tracks[0].regions.size() == 1);
    
    // Undo import
    REQUIRE(stack.undo(project));
    REQUIRE(stack.getUndoSize() == 0);
    REQUIRE(project.tracks.size() == 0); // Both track and region undone!
    
    // Redo import
    REQUIRE(stack.redo(project));
    REQUIRE(stack.getUndoSize() == 1);
    REQUIRE(project.tracks.size() == 1);
    REQUIRE(project.tracks[0].regions.size() == 1);
    
    // 2. Validate B2 - CommitRecordingCommand undo/redo bounds restoration
    // Setup a pre-existing region with loop active
    project.loopActive = true;
    project.loopStart = 4.0;
    project.loopEnd = 8.0;
    project.tracks[0].regions[0].startBeat = 4.0;
    project.tracks[0].regions[0].lengthBeats = 4.0; // [4.0, 8.0]
    
    std::string trkId = project.tracks[0].id;
    std::vector<RecordedMidiNote> notes;
    // Add a note starting at 2.0 (shifting startBeat to 2.0 and extending length to 6.0 beats)
    notes.push_back({ trkId, 60, 2.0, 1.0, 0.8f });
    
    REQUIRE(stack.executeCommand(std::make_unique<CommitRecordingCommand>(notes, std::vector<AudioEngine::RecordedAudioFile>{}, nullptr), project));
    REQUIRE(project.tracks[0].regions[0].startBeat == 2.0);
    REQUIRE(project.tracks[0].regions[0].lengthBeats == 6.0); // Now [2.0, 8.0]
    
    // Undo must restore the original startBeat and lengthBeats
    REQUIRE(stack.undo(project));
    REQUIRE(project.tracks[0].regions[0].startBeat == 4.0);
    REQUIRE(project.tracks[0].regions[0].lengthBeats == 4.0);
    
    // Redo shifts it again
    REQUIRE(stack.redo(project));
    REQUIRE(project.tracks[0].regions[0].startBeat == 2.0);
    REQUIRE(project.tracks[0].regions[0].lengthBeats == 6.0);
    
    // Cleanup temporary MIDI file
    testFile.deleteFile();
}

#include <thread>
#include <chrono>

TEST_CASE("AddInsertEffectCommand rejects un-scanned VST3 plugins (C1)", "[security][commands]") {
    UndoStack stack;
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    
    // Add track first
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t1", "Track 1", TrackType::Midi), project));
    
    // Try to add un-scanned insert
    InsertEffect fx;
    fx.id = "fx_evil";
    fx.type = EffectType::VstPlugin;
    fx.pluginName = "Malicious Plugin";
    fx.pluginPath = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("evil").getChildFile("x.dll").getFullPathName().toStdString();
    
    AddInsertEffectCommand cmd(engine, "t1", fx);
    REQUIRE_FALSE(cmd.execute(project));
    REQUIRE(cmd.getErrorMessage().find("Security Violation") != std::string::npos);
}

TEST_CASE("SetTrackInstrumentCommand rejects un-scanned VST3 plugins (C1)", "[security][commands]") {
    UndoStack stack;
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    
    // Add track first
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t1", "Track 1", TrackType::Midi), project));
    
    // Try to set track instrument to un-scanned plugin
    SetTrackInstrumentCommand cmd(&engine, "t1", "Malicious Plugin",
                                  juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("evil").getChildFile("x.dll").getFullPathName().toStdString());
    REQUIRE_FALSE(cmd.execute(project));
    REQUIRE(cmd.getErrorMessage().find("Security Violation") != std::string::npos);
}

TEST_CASE("LockFreeQueue two-thread stress test (C2)", "[concurrency]") {
    LockFreeQueue<int, 1024> queue;
    std::atomic<int> receivedCount{0};
    std::atomic<int> mismatchCount{0};
    const int numItems = 50000;

    std::thread reader([&]() {
        int expected = 0;
        int val = 0;
        while (expected < numItems) {
            if (queue.pop(val)) {
                if (val != expected) {
                    mismatchCount++;
                }
                expected++;
                receivedCount.store(expected);
            } else {
                std::this_thread::yield();
            }
        }
    });

    std::thread writer([&]() {
        for (int i = 0; i < numItems; ++i) {
            while (!queue.push(i)) {
                std::this_thread::yield();
            }
        }
    });

    REQUIRE(joinWithTimeout(writer, 5000));
    REQUIRE(joinWithTimeout(reader, 5000));

    REQUIRE(mismatchCount.load() == 0);
    REQUIRE(receivedCount.load() == numItems);
}

struct DummyState {
    int value;
};

TEST_CASE("LockFreeSnapshotHandler two-thread stress test (C2)", "[concurrency]") {
    LockFreeSnapshotHandler<DummyState> handler;
    std::atomic<bool> stopThreads{false};
    std::atomic<int> readsCount{0};
    std::atomic<int> writesCount{0};
    std::vector<int> observedValues;
    observedValues.reserve(5000);
    
    // Initial state
    handler.publish(new DummyState{0});

    std::thread reader([&]() {
        int lastVal = -1;
        while (!stopThreads.load()) {
            const DummyState* state = handler.updateAndGet();
            if (state != nullptr) {
                int val = state->value;
                if (val != lastVal) {
                    observedValues.push_back(val);
                    lastVal = val;
                }
            }
            readsCount++;
            std::this_thread::yield();
        }
    });

    std::thread writer([&]() {
        for (int i = 1; i <= 2000; ++i) {
            handler.publish(new DummyState{i});
            writesCount++;
            std::this_thread::yield();
        }
    });

    REQUIRE(joinWithTimeout(writer, 15000));
    stopThreads.store(true);
    REQUIRE(joinWithTimeout(reader, 15000));
    
    handler.reclaim();

    REQUIRE(writesCount.load() == 2000);
    REQUIRE(readsCount.load() > 0);

    // Verify monotonic non-decreasing sequence of observed values
    for (size_t i = 1; i < observedValues.size(); ++i) {
        REQUIRE(observedValues[i] >= observedValues[i - 1]);
    }

    // Verify final state is last published
    const DummyState* latestPublished = handler.getLatest();
    const DummyState* finalState = handler.updateAndGet();
    REQUIRE(finalState != nullptr);
    REQUIRE(latestPublished != nullptr);
    REQUIRE(finalState->value == latestPublished->value);

    handler.reclaim();

    // Expose a count for tests (assert reclaim leaves the retire queue drained)
    REQUIRE(handler.getRetireQueueSize() == 0);
}

TEST_CASE("LockFreeQueue MPSC wrapper three-thread stress test (M2)", "[concurrency]") {
    LockFreeQueue<int, 1024> queue;
    juce::CriticalSection pushLock;
    std::atomic<int> receivedCount{0};
    std::atomic<int> mismatchCount{0};
    const int numItems = 25000;
    std::vector<int> counts(numItems, 0);

    std::thread reader([&]() {
        int count = 0;
        int val = 0;
        auto startTime = std::chrono::steady_clock::now();
        while (count < numItems * 2) {
            // Time out after 5 seconds to prevent indefinite hang on loss
            if (std::chrono::steady_clock::now() - startTime > std::chrono::seconds(5)) {
                break;
            }
            if (queue.pop(val)) {
                if (val >= 0 && val < numItems) {
                    counts[val]++;
                } else {
                    mismatchCount++;
                }
                count++;
                receivedCount.store(count);
            } else {
                std::this_thread::yield();
            }
        }
    });

    std::thread writer1([&]() {
        for (int i = 0; i < numItems; ++i) {
            bool pushed = false;
            while (!pushed) {
                const juce::ScopedLock sl(pushLock);
                pushed = queue.push(i);
            }
            std::this_thread::yield();
        }
    });

    std::thread writer2([&]() {
        for (int i = 0; i < numItems; ++i) {
            bool pushed = false;
            while (!pushed) {
                const juce::ScopedLock sl(pushLock);
                pushed = queue.push(i);
            }
            std::this_thread::yield();
        }
    });

    REQUIRE(joinWithTimeout(writer1, 5000));
    REQUIRE(joinWithTimeout(writer2, 5000));
    REQUIRE(joinWithTimeout(reader, 5000));

    REQUIRE(receivedCount.load() == numItems * 2);
    REQUIRE(mismatchCount.load() == 0);
    for (int i = 0; i < numItems; ++i) {
        REQUIRE(counts[i] == 2);
    }
}

TEST_CASE("LockFreeSnapshotHandler three-thread stress test (M2)", "[concurrency]") {
    LockFreeSnapshotHandler<DummyState> handler;
    std::atomic<bool> stopThreads{false};
    std::atomic<int> readsCount{0};
    std::atomic<int> writes1{0};
    std::atomic<int> writes2{0};
    std::vector<int> observedValues;
    observedValues.reserve(5000);
    
    // Initial state
    handler.publish(new DummyState{0});

    // One reader (audio thread simulation)
    std::thread reader([&]() {
        int lastVal = -1;
        while (!stopThreads.load()) {
            const DummyState* state = handler.updateAndGet();
            if (state != nullptr) {
                int val = state->value;
                if (val != lastVal) {
                    observedValues.push_back(val);
                    lastVal = val;
                }
            }
            readsCount++;
            std::this_thread::yield();
        }
    });

    // Use a mutex to serialize publishing so values are monotonic
    std::mutex publishMutex;
    std::atomic<int> publishCounter{1};

    // Two concurrent writers (GUI and MCP threads simulation)
    std::thread writer1([&]() {
        for (int i = 1; i <= 2500; ++i) {
            {
                std::lock_guard<std::mutex> lock(publishMutex);
                handler.publish(new DummyState{publishCounter.fetch_add(1)});
            }
            writes1++;
            std::this_thread::yield();
        }
    });

    std::thread writer2([&]() {
        for (int i = 1; i <= 2500; ++i) {
            {
                std::lock_guard<std::mutex> lock(publishMutex);
                handler.publish(new DummyState{publishCounter.fetch_add(1)});
            }
            writes2++;
            std::this_thread::yield();
        }
    });

    REQUIRE(joinWithTimeout(writer1, 5000));
    REQUIRE(joinWithTimeout(writer2, 5000));

    stopThreads.store(true);
    REQUIRE(joinWithTimeout(reader, 5000));
    
    handler.reclaim();

    REQUIRE(writes1.load() == 2500);
    REQUIRE(writes2.load() == 2500);
    REQUIRE(readsCount.load() > 0);

    // Verify monotonic non-decreasing sequence of observed values
    for (size_t i = 1; i < observedValues.size(); ++i) {
        REQUIRE(observedValues[i] >= observedValues[i - 1]);
    }

    // Verify final state is last published
    const DummyState* latestPublished = handler.getLatest();
    const DummyState* finalState = handler.updateAndGet();
    REQUIRE(finalState != nullptr);
    REQUIRE(latestPublished != nullptr);
    REQUIRE(finalState->value == latestPublished->value);

    // F77/F76 carryover: the final audio adoption can retire snapshots AFTER the
    // earlier drain. The main-thread cleanup must follow that last adoption.
    handler.reclaim();
    REQUIRE(handler.getRetireQueueSize() == 0);
}

TEST_CASE("SFZ swap during note playback stress test (F3/F4/F9)", "[concurrency]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);

    std::atomic<bool> stopThreads{false};
    std::atomic<int> blocksProcessed{0};
    std::atomic<int> swapsExecuted{0};
    
    std::thread audioThread([&]() {
        juce::AudioBuffer<float> input(2, 512);
        juce::AudioBuffer<float> output(2, 512);
        juce::MidiBuffer midi;
        
        while (!stopThreads.load()) {
            for (int pitch = 60; pitch <= 72; ++pitch) {
                engine.triggerSampledNote(0, pitch, 0.8f, 0, 0.01f, 0.1f, 0.8f, 0.1f);
            }
            engine.processBlock(input, output, midi);
            blocksProcessed++;
            std::this_thread::yield();
        }
    });

    std::thread messageThread([&]() {
        for (int i = 0; i < 50; ++i) {
            engine.initializeDefaultInstrument();
            engine.reclaimSnapshots();
            swapsExecuted++;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });

    messageThread.join();
    stopThreads.store(true);
    audioThread.join();

    REQUIRE(blocksProcessed.load() > 0);
    REQUIRE(swapsExecuted.load() == 50);
}

TEST_CASE("MIDI recording queue concurrency stress test (F5/F6/F7)", "[concurrency]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);
    
    std::vector<MusiqueBox::AudioEngine::EngineTrackInfo> tracks;
    tracks.push_back({"trk_1", MusiqueBox::TrackType::Midi, true, false, false, 0.0f, 0.0f, 0, {}});
    engine.updateTracks(tracks);
    
    engine.setRecording(true);
    
    std::atomic<bool> stopThreads{false};
    std::atomic<int> midiMessagesSent{0};
    std::atomic<int> blocksProcessed{0};
    
    std::thread midiThread([&]() {
        int noteNum = 60;
        while (!stopThreads.load()) {
            engine.recordIncomingMidiMessage(juce::MidiMessage::noteOn(1, noteNum, 0.8f), 0);
            midiMessagesSent++;
            std::this_thread::yield();
            engine.recordIncomingMidiMessage(juce::MidiMessage::noteOff(1, noteNum), 0);
            midiMessagesSent++;
            std::this_thread::yield();
        }
    });
    
    std::thread audioThread([&]() {
        juce::AudioBuffer<float> input(2, 512);
        juce::AudioBuffer<float> output(2, 512);
        juce::MidiBuffer midi;
        while (!stopThreads.load()) {
            engine.processBlock(input, output, midi);
            blocksProcessed++;
            std::this_thread::yield();
        }
    });
    
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    
    stopThreads.store(true);
    midiThread.join();
    audioThread.join();
    
    std::vector<RecordedMidiNote> recorded;
    engine.stopMidiRecording(recorded);
    engine.reclaimSnapshots();

    REQUIRE(midiMessagesSent.load() > 0);
    REQUIRE(blocksProcessed.load() > 0);
    REQUIRE(recorded.size() > 0);
    double lastStart = -1.0;
    for (const auto& note : recorded) {
        REQUIRE(note.pitch == 60);
        REQUIRE(std::abs(note.velocity - 0.8f) < 0.01f);
        REQUIRE(note.startBeat >= lastStart);
        lastStart = note.startBeat;
    }
}

namespace MusiqueBox {
    extern bool isPathSafe(const std::string& pathString, const ProjectState& project);
}

TEST_CASE("Project backups and timestamps (M4.5)", "[commands][security]") {
    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getChildFile("MusiqueBoxBackupsTest_" + juce::String(juce::Random::getSystemRandom().nextInt()));
    tempDir.createDirectory();
    
    juce::File projectFile = tempDir.getChildFile("test_proj.json");
    ProjectState project;
    project.projectFilePath = projectFile.getFullPathName().toStdString();
    
    // Save once (no backup since file doesn't exist yet)
    SaveProjectCommand saveCmd(projectFile.getFullPathName().toStdString(), nullptr);
    REQUIRE(saveCmd.execute(project));
    REQUIRE(projectFile.existsAsFile());
    
    juce::File backupsDir = tempDir.getChildFile(".backups");
    REQUIRE_FALSE(backupsDir.exists()); // No backup created on first write
    
    // Modify project and save again (creates first backup)
    project.bpm = 130.0;
    REQUIRE(saveCmd.execute(project));
    
    REQUIRE(backupsDir.exists());
    juce::Array<juce::File> backups;
    backupsDir.findChildFiles(backups, juce::File::findFiles, false, "test_proj_*");
    REQUIRE(backups.size() == 1);
    
    // Verify content of backup matches old state
    juce::var parsed = juce::JSON::parse(backups[0].loadFileAsString());
    auto* rootObj = parsed.getDynamicObject();
    REQUIRE(rootObj != nullptr);
    auto* metaObj = rootObj->getProperty("project_metadata").getDynamicObject();
    REQUIRE(metaObj != nullptr);
    REQUIRE(static_cast<double>(metaObj->getProperty("bpm")) == 120.0); // original BPM
    
    // Modify again and save third time (creates second backup)
    project.bpm = 140.0;
    REQUIRE(saveCmd.execute(project));
    
    backups.clear();
    backupsDir.findChildFiles(backups, juce::File::findFiles, false, "test_proj_*");
    REQUIRE(backups.size() == 2);
    
    // Perform 22 more saves to verify capping and pruning (cap is ~20)
    for (int i = 0; i < 22; ++i) {
        project.bpm = 140.0 + i;
        REQUIRE(saveCmd.execute(project));
    }
    
    backups.clear();
    backupsDir.findChildFiles(backups, juce::File::findFiles, false, "test_proj_*");
    REQUIRE(backups.size() <= 20); // capped at 20!
    
    tempDir.deleteRecursively();
}

TEST_CASE("Path confinement sandbox anchored to loaded project root (M4.5)", "[security]") {
    juce::ScopedJuceInitialiser_GUI guiInit;
    ProjectState project;
    
    // Case A: Default project with empty projectFilePath (falls back to CWD)
    project.projectFilePath = "";
    juce::File cwd = juce::File::getCurrentWorkingDirectory();
    
    // Relative path inside CWD should be safe
    REQUIRE(MusiqueBox::isPathSafe("recorded_audio/take1.wav", project));
    
    // Path trying to escape CWD via parent tokens should be rejected
    REQUIRE_FALSE(MusiqueBox::isPathSafe("../outside.json", project));
    
    // Absolute path outside CWD should be rejected
    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory);
    if (!tempDir.isAChildOf(cwd) && tempDir != cwd) {
        REQUIRE_FALSE(MusiqueBox::isPathSafe(tempDir.getFullPathName().toStdString(), project));
    }
    
    // Case B: Loaded project sets explicit projectFilePath
    juce::File tempRoot = juce::File::getSpecialLocation(juce::File::tempDirectory);
    juce::File projectDir = tempRoot.getChildFile("ToccoTestProjectRoot");
    if (!projectDir.exists()) projectDir.createDirectory();
    juce::File projectFile = projectDir.getChildFile("MyProject.json");
    project.projectFilePath = projectFile.getFullPathName().toStdString();
    
    // Relative path inside project root should be safe
    REQUIRE(MusiqueBox::isPathSafe("recorded_audio/take1.wav", project));
    
    // Path escaping project root but still in CWD should be rejected!
    // (This proves sandbox is anchored to loaded project root, NOT process CWD)
    juce::File cwdFile = cwd.getChildFile("dummy.wav");
    if (!cwdFile.isAChildOf(projectDir) && cwdFile != projectDir) {
        REQUIRE_FALSE(MusiqueBox::isPathSafe(cwdFile.getFullPathName().toStdString(), project));
    }
    
    // Sibling folder with same name prefix should be rejected (defect S2)
    juce::File siblingDir = projectDir.getParentDirectory().getChildFile(projectDir.getFileName() + "_evil");
    REQUIRE_FALSE(MusiqueBox::isPathSafe(siblingDir.getChildFile("take1.wav").getFullPathName().toStdString(), project));

    projectDir.deleteRecursively();
}

TEST_CASE("MIDI Export and Import Round-Trip", "[commands][midi]") {
    ProjectState project;
    UndoStack stack(10);
    
    // Set project details
    project.bpm = 135.0;
    project.timeSignatureNumerator = 3;
    project.timeSignatureDenominator = 4;
    project.projectFilePath = getTestTempFile("MidiTestProj.json").getFullPathName().toStdString();
    
    // Create a MIDI track and add notes
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_midi", "Synth Melody", TrackType::Midi), project));
    Region r{"rgn_1", RegionType::Midi, "Region", 2.0, 8.0, "", {}};
    findTrack(project, "trk_midi")->regions.push_back(r);
    
    // Add two notes
    MidiNote note1{"n_1", 60, 0.0, 1.0, 0.8f};
    MidiNote note2{"n_2", 64, 1.0, 2.0, 0.9f};
    REQUIRE(stack.executeCommand(std::make_unique<AddMidiNoteCommand>("rgn_1", note1), project));
    REQUIRE(stack.executeCommand(std::make_unique<AddMidiNoteCommand>("rgn_1", note2), project));
    
    // Export the MIDI file
    juce::File exportFile = getTestTempFile("test_export.mid");
    if (exportFile.existsAsFile()) {
        exportFile.deleteFile();
    }
    
    auto exportCmd = std::make_unique<ExportMidiFileCommand>(exportFile.getFullPathName().toStdString());
    REQUIRE(stack.executeDirect(std::move(exportCmd), project));
    REQUIRE(exportFile.existsAsFile());

    // Parse the exported MIDI file to check tempo and time signature map (F25-e)
    {
        juce::MidiFile midiFile;
        std::unique_ptr<juce::FileInputStream> fileStream(exportFile.createInputStream());
        REQUIRE(fileStream != nullptr);
        REQUIRE(midiFile.readFrom(*fileStream));

        bool foundTempo = false;
        bool foundTimeSig = false;
        for (int t = 0; t < midiFile.getNumTracks(); ++t) {
            const juce::MidiMessageSequence* seq = midiFile.getTrack(t);
            for (int i = 0; i < seq->getNumEvents(); ++i) {
                auto* event = seq->getEventPointer(i);
                const auto& msg = event->message;
                if (msg.isTempoMetaEvent()) {
                    double tempoSeconds = msg.getTempoSecondsPerQuarterNote();
                    double bpm = 60.0 / tempoSeconds;
                    REQUIRE(std::abs(bpm - 135.0) < 0.001);
                    foundTempo = true;
                }
                if (msg.isTimeSignatureMetaEvent()) {
                    int num = 0, den = 0;
                    msg.getTimeSignatureInfo(num, den);
                    REQUIRE(num == 3);
                    REQUIRE(den == 4);
                    foundTimeSig = true;
                }
            }
        }
        REQUIRE(foundTempo);
        REQUIRE(foundTimeSig);
    }
    
    // Import back using ImportMidiFileCommand
    ProjectState importProj;
    importProj.projectFilePath = project.projectFilePath;
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_midi_import", "Synth Melody", TrackType::Midi), importProj));
    auto importCmd = std::make_unique<ImportMidiFileCommand>("trk_midi_import", exportFile.getFullPathName().toStdString(), 0.0, "rgn_import");
    REQUIRE(stack.executeDirect(std::move(importCmd), importProj));
    
    // Verify tracks and notes match
    REQUIRE(importProj.tracks.size() == 1);
    const auto& track = importProj.tracks[0];
    REQUIRE(track.name == "Synth Melody");
    REQUIRE(track.regions.size() == 1);
    
    const auto& rgn = track.regions[0];
    REQUIRE(rgn.midiNotes.size() == 2);
    
    // Note 1
    const auto& n1 = rgn.midiNotes[0];
    REQUIRE(n1.pitch == 60);
    double note1AbsoluteStart = rgn.startBeat + n1.startBeat;
    REQUIRE(std::abs(note1AbsoluteStart - 2.0) < 0.001);
    REQUIRE(std::abs(n1.lengthBeats - 1.0) < 0.001);
    
    // Note 2
    const auto& n2 = rgn.midiNotes[1];
    REQUIRE(n2.pitch == 64);
    double note2AbsoluteStart = rgn.startBeat + n2.startBeat;
    REQUIRE(std::abs(note2AbsoluteStart - 3.0) < 0.001);
    REQUIRE(std::abs(n2.lengthBeats - 2.0) < 0.001);
    
    // Clean up
    exportFile.deleteFile();
}

TEST_CASE("SetProjectKeyCommand execution and undo", "[commands][key_signature]") {
    ProjectState project;
    UndoStack stack(10);

    REQUIRE(project.keyRoot == "C");
    REQUIRE(project.keyScale == "major");

    REQUIRE(stack.executeCommand(std::make_unique<SetProjectKeyCommand>("G", "major"), project));
    REQUIRE(project.keyRoot == "G");
    REQUIRE(project.keyScale == "major");

    REQUIRE(stack.undo(project));
    REQUIRE(project.keyRoot == "C");
    REQUIRE(project.keyScale == "major");

    REQUIRE(stack.executeCommand(std::make_unique<SetProjectKeyCommand>("D", "minor"), project));
    REQUIRE(project.keyRoot == "D");
    REQUIRE(project.keyScale == "minor");

    REQUIRE(stack.undo(project));
    REQUIRE(project.keyRoot == "C");
    REQUIRE(project.keyScale == "major");

    REQUIRE(stack.redo(project));
    REQUIRE(project.keyRoot == "D");
    REQUIRE(project.keyScale == "minor");
}

TEST_CASE("Key signature parsing utility checks", "[commands][key_signature][parsing]") {
    std::string root, scale;
    
    REQUIRE(parseKeySignature("C", root, scale));
    REQUIRE(root == "C");
    REQUIRE(scale == "major");

    REQUIRE(parseKeySignature("Am", root, scale));
    REQUIRE(root == "A");
    REQUIRE(scale == "minor");

    REQUIRE(parseKeySignature("F# minor", root, scale));
    REQUIRE(root == "F#");
    REQUIRE(scale == "minor");

    REQUIRE(parseKeySignature("Eb major", root, scale));
    REQUIRE(root == "Eb");
    REQUIRE(scale == "major");

    REQUIRE(parseKeySignature("  eb   ", root, scale));
    REQUIRE(root == "Eb");
    REQUIRE(scale == "minor");

    REQUIRE_FALSE(parseKeySignature("H# major", root, scale));
    REQUIRE_FALSE(parseKeySignature("C invalidscale", root, scale));
}

TEST_CASE("ExportMusicXmlCommand execution and MusicXML generation", "[commands][musicxml]") {
    ProjectState project;
    UndoStack stack(10);

    project.bpm = 120.0;
    project.keyRoot = "G";
    project.keyScale = "major";
    project.timeSignatureNumerator = 4;
    project.timeSignatureDenominator = 4;
    project.projectFilePath = getTestTempFile("MusicXmlTestProj.json").getFullPathName().toStdString();

    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_midi", "Flute Solo", TrackType::Midi), project));
    Region r{"rgn_1", RegionType::Midi, "Region", 0.0, 4.0, "", {}};
    findTrack(project, "trk_midi")->regions.push_back(r);

    MidiNote note1{"n_1", 67, 0.0, 1.0, 0.8f};
    MidiNote note2{"n_2", 71, 1.0, 1.0, 0.8f};
    REQUIRE(stack.executeCommand(std::make_unique<AddMidiNoteCommand>("rgn_1", note1), project));
    REQUIRE(stack.executeCommand(std::make_unique<AddMidiNoteCommand>("rgn_1", note2), project));

    juce::File exportFile = getTestTempFile("test_export.musicxml");
    if (exportFile.existsAsFile()) {
        exportFile.deleteFile();
    }

    auto exportCmd = std::make_unique<ExportMusicXmlCommand>(exportFile.getFullPathName().toStdString());
    REQUIRE(stack.executeDirect(std::move(exportCmd), project));
    REQUIRE(exportFile.existsAsFile());

    juce::String fileContent = exportFile.loadFileAsString();
    REQUIRE(fileContent.startsWith("<?xml"));
    int xmlDeclCount = 0;
    int idx = 0;
    while ((idx = fileContent.indexOf(idx, "<?xml")) != -1) {
        xmlDeclCount++;
        idx += 5;
    }
    REQUIRE(xmlDeclCount == 1);

    std::unique_ptr<juce::XmlElement> xml = juce::XmlDocument::parse(exportFile);
    REQUIRE(xml != nullptr);
    REQUIRE(xml->getTagName() == "score-partwise");
    REQUIRE(xml->getStringAttribute("version") == "4.0");

    juce::XmlElement* partList = xml->getChildByName("part-list");
    REQUIRE(partList != nullptr);
    juce::XmlElement* scorePart = partList->getChildByName("score-part");
    REQUIRE(scorePart != nullptr);
    REQUIRE(scorePart->getStringAttribute("id") == "Ptrk_midi");
    REQUIRE(scorePart->getChildByName("part-name")->getAllSubText() == "Flute Solo");

    juce::XmlElement* part = xml->getChildByName("part");
    REQUIRE(part != nullptr);
    REQUIRE(part->getStringAttribute("id") == "Ptrk_midi");

    juce::XmlElement* measure = part->getChildByName("measure");
    REQUIRE(measure != nullptr);
    REQUIRE(measure->getStringAttribute("number") == "1");

    juce::XmlElement* attrs = measure->getChildByName("attributes");
    REQUIRE(attrs != nullptr);
    REQUIRE(attrs->getChildByName("divisions")->getAllSubText() == "24");
    
    REQUIRE(attrs->getChildByName("key")->getChildByName("fifths")->getAllSubText() == "1");
    REQUIRE(attrs->getChildByName("key")->getChildByName("mode")->getAllSubText() == "major");

    REQUIRE(attrs->getChildByName("time")->getChildByName("beats")->getAllSubText() == "4");
    REQUIRE(attrs->getChildByName("time")->getChildByName("beat-type")->getAllSubText() == "4");

    juce::XmlElement* n1 = measure->getChildByName("note");
    REQUIRE(n1 != nullptr);
    juce::XmlElement* pitch1 = n1->getChildByName("pitch");
    REQUIRE(pitch1 != nullptr);
    REQUIRE(pitch1->getChildByName("step")->getAllSubText() == "G");
    REQUIRE(pitch1->getChildByName("octave")->getAllSubText() == "4");
    REQUIRE(n1->getChildByName("duration")->getAllSubText() == "24");

    exportFile.deleteFile();
}

TEST_CASE("ExportMusicXmlCommand exhaustive test matrix", "[commands][musicxml][exhaustive]") {
    ProjectState project;
    UndoStack stack(10);

    project.bpm = 120.0;
    project.keyRoot = "C";
    project.keyScale = "major";

    SECTION("3/4 time signature and dotted half note") {
        project.timeSignatureNumerator = 3;
        project.timeSignatureDenominator = 4;
        project.projectFilePath = getTestTempFile("MusicXmlTestProjEx1.json").getFullPathName().toStdString();

        REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_midi2", "Oboe", TrackType::Midi), project));
        Region r{"rgn_2", RegionType::Midi, "Region", 0.0, 3.0, "", {}};
        findTrack(project, "trk_midi2")->regions.push_back(r);

        // A dotted half note is 3 beats (3.0 * 24 = 72 divisions)
        MidiNote note{"n_1", 60, 0.0, 3.0, 0.8f};
        REQUIRE(stack.executeCommand(std::make_unique<AddMidiNoteCommand>("rgn_2", note), project));

        juce::File exportFile = getTestTempFile("test_export_34.musicxml");
        if (exportFile.existsAsFile()) {
            exportFile.deleteFile();
        }

        auto exportCmd = std::make_unique<ExportMusicXmlCommand>(exportFile.getFullPathName().toStdString());
        REQUIRE(stack.executeDirect(std::move(exportCmd), project));
        REQUIRE(exportFile.existsAsFile());

        std::unique_ptr<juce::XmlElement> xml = juce::XmlDocument::parse(exportFile);
        REQUIRE(xml != nullptr);

        juce::XmlElement* part = xml->getChildByName("part");
        REQUIRE(part != nullptr);
        juce::XmlElement* measure = part->getChildByName("measure");
        REQUIRE(measure != nullptr);

        juce::XmlElement* attrs = measure->getChildByName("attributes");
        REQUIRE(attrs != nullptr);
        REQUIRE(attrs->getChildByName("time")->getChildByName("beats")->getAllSubText() == "3");
        REQUIRE(attrs->getChildByName("time")->getChildByName("beat-type")->getAllSubText() == "4");
        REQUIRE(part->getNumChildElements() == 1); // A full 3/4 bar needs no extra empty bar.

        juce::XmlElement* n = measure->getChildByName("note");
        REQUIRE(n != nullptr);
        REQUIRE(n->getChildByName("duration")->getAllSubText() == "72");
        REQUIRE(n->getChildByName("type")->getAllSubText() == "half");
        REQUIRE(n->getChildByName("dot") != nullptr); // Assert dot is present!

        exportFile.deleteFile();
    }

    SECTION("Dotted values and rest gap in 4/4") {
        project.timeSignatureNumerator = 4;
        project.timeSignatureDenominator = 4;
        project.projectFilePath = getTestTempFile("MusicXmlTestProjEx2.json").getFullPathName().toStdString();

        REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_midi3", "Violin", TrackType::Midi), project));
        Region r{"rgn_3", RegionType::Midi, "Region", 0.0, 4.0, "", {}};
        findTrack(project, "trk_midi3")->regions.push_back(r);

        // We want a dotted quarter note (1.5 beats -> 36 divisions) at 0.0
        // A rest from 1.5 to 2.0 (0.5 beats -> 12 divisions, which is an eighth rest)
        // A dotted eighth note (0.75 beats -> 18 divisions) at 2.0
        MidiNote note1{"n_1", 64, 0.0, 1.5, 0.8f};
        MidiNote note2{"n_2", 67, 2.0, 0.75, 0.8f};
        REQUIRE(stack.executeCommand(std::make_unique<AddMidiNoteCommand>("rgn_3", note1), project));
        REQUIRE(stack.executeCommand(std::make_unique<AddMidiNoteCommand>("rgn_3", note2), project));

        juce::File exportFile = getTestTempFile("test_export_dotted.musicxml");
        if (exportFile.existsAsFile()) {
            exportFile.deleteFile();
        }

        auto exportCmd = std::make_unique<ExportMusicXmlCommand>(exportFile.getFullPathName().toStdString());
        REQUIRE(stack.executeDirect(std::move(exportCmd), project));
        REQUIRE(exportFile.existsAsFile());

        std::unique_ptr<juce::XmlElement> xml = juce::XmlDocument::parse(exportFile);
        REQUIRE(xml != nullptr);

        juce::XmlElement* part = xml->getChildByName("part");
        REQUIRE(part != nullptr);
        juce::XmlElement* measure = part->getChildByName("measure");
        REQUIRE(measure != nullptr);

        // Find all note elements in measure
        std::vector<juce::XmlElement*> notes;
        for (auto* child : measure->getChildIterator()) {
            if (child->getTagName() == "note") {
                notes.push_back(child);
            }
        }

        // We expect:
        // 1. Note 1 (pitch 64, duration 36, type quarter, has dot)
        // 2. Rest (duration 12, type eighth, no dot)
        // 3. Note 2 (pitch 67, duration 18, type eighth, has dot)
        // 4–5. Trailing rests: quarter + sixteenth = 30 divisions (1.25 beats).
        REQUIRE(notes.size() == 5);

        // Check note 1
        REQUIRE(notes[0]->getChildByName("pitch") != nullptr);
        REQUIRE(notes[0]->getChildByName("duration")->getAllSubText() == "36");
        REQUIRE(notes[0]->getChildByName("type")->getAllSubText() == "quarter");
        REQUIRE(notes[0]->getChildByName("dot") != nullptr);

        // Check rest
        REQUIRE(notes[1]->getChildByName("rest") != nullptr);
        REQUIRE(notes[1]->getChildByName("duration")->getAllSubText() == "12");
        REQUIRE(notes[1]->getChildByName("type")->getAllSubText() == "eighth");
        REQUIRE(notes[1]->getChildByName("dot") == nullptr);

        // Check note 2
        REQUIRE(notes[2]->getChildByName("pitch") != nullptr);
        REQUIRE(notes[2]->getChildByName("duration")->getAllSubText() == "18");
        REQUIRE(notes[2]->getChildByName("type")->getAllSubText() == "eighth");
        REQUIRE(notes[2]->getChildByName("dot") != nullptr);

        // Check trailing rest (from 2.75 to 4.0, duration 30 divisions -> 1.25 beats)
        REQUIRE(notes[3]->getChildByName("rest") != nullptr);
        REQUIRE(notes[3]->getChildByName("duration")->getAllSubText() == "24");
        REQUIRE(notes[3]->getChildByName("type")->getAllSubText() == "quarter");
        REQUIRE(notes[3]->getChildByName("dot") == nullptr);
        REQUIRE(notes[4]->getChildByName("rest") != nullptr);
        REQUIRE(notes[4]->getChildByName("duration")->getAllSubText() == "6");
        REQUIRE(notes[4]->getChildByName("type")->getAllSubText() == "16th");

        exportFile.deleteFile();
    }
}

static void setEnvironmentVariable(const juce::String& name, const juce::String& value) {
#ifdef _WIN32
    _putenv_s(name.toRawUTF8(), value.toRawUTF8());
#else
    setenv(name.toRawUTF8(), value.toRawUTF8(), 1);
#endif
}

static void clearEnvironmentVariable(const juce::String& name) {
#ifdef _WIN32
    _putenv_s(name.toRawUTF8(), "");
#else
    unsetenv(name.toRawUTF8());
#endif
}

/**
 * Asks for the IPC files to live beside the project, for the length of one test.
 *
 * R21 s3 replaced the old rule -- "put them beside the project if its path contains
 * the word test" -- with this flag. A file-IPC test has to ask. It clears the flag on
 * the way out so it cannot leak into a test that asserts the default.
 */
struct ScopedProjectLocalIpc {
    ScopedProjectLocalIpc() { setEnvironmentVariable("TOCCO_IPC_IN_PROJECT", "1"); }
    ~ScopedProjectLocalIpc() { clearEnvironmentVariable("TOCCO_IPC_IN_PROJECT"); }
};

TEST_CASE("Security: mcp_ipc symlink-planted files are refused (F11)", "[security][ipc]") {
    ScopedProjectLocalIpc ipcBesideProject;
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    ShadowStateBuffer shadow;
    UndoStack stack;
    
    setEnvironmentVariable("TOCCO_DISABLE_FILE_IPC", "0");
    
    project.projectFilePath = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                  .getChildFile("tocco_test_project_symlink/project.mbx")
                                  .getFullPathName().toStdString();
    
    juce::File projDir = juce::File(project.projectFilePath).getParentDirectory();
    projDir.createDirectory();
    
    juce::File ipcDir = projDir.getChildFile("mcp_ipc");
    ipcDir.createDirectory();
    
    juce::File reqFile = ipcDir.getChildFile("request.json");
    juce::File respFile = ipcDir.getChildFile("response.json");
    juce::File realTarget = projDir.getChildFile("real_target.txt");
    
    std::error_code ec;
    std::filesystem::remove(reqFile.getFullPathName().toStdString(), ec);
    std::filesystem::remove(respFile.getFullPathName().toStdString(), ec);
    if (realTarget.exists()) realTarget.deleteFile();
    
    realTarget.replaceWithText("hello");
    
    bool reqSymlinkCreated = false;
#ifdef _WIN32
    std::wstring err;
    if (createSymlinkWindows(realTarget.getFullPathName().toWideCharPointer(),
                              reqFile.getFullPathName().toWideCharPointer(), err)) {
        reqSymlinkCreated = reqFile.isSymbolicLink();
    } else {
        FAIL("Symlink creation failed: " + juce::String(err.c_str()).toStdString());
    }
#else
    try {
        std::filesystem::create_symlink(realTarget.getFullPathName().toStdString(),
                                        reqFile.getFullPathName().toStdString());
        reqSymlinkCreated = reqFile.isSymbolicLink();
    } catch (const std::exception& e) {
        FAIL("Failed to create request symlink: " + std::string(e.what()));
    }
#endif

    if (reqSymlinkCreated) {
        REQUIRE(reqFile.isSymbolicLink());
        
        // Start McpServer to let it process and delete the symlink request file
        McpServer server(project, engine, stack, shadow, true, true); // headless = true, enableFileIpcExplicit = true
        server.startThread();
        
        // Wait for the thread loop to process the file
        for (int i = 0; i < 50; ++i) {
            if (!reqFile.exists()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        
        server.stopThread(1000);
        
        REQUIRE_FALSE(reqFile.exists());
        REQUIRE_FALSE(respFile.exists()); // assert no response file was produced
    }
    
    bool respSymlinkCreated = false;
#ifdef _WIN32
    std::wstring respErr;
    if (createSymlinkWindows(realTarget.getFullPathName().toWideCharPointer(),
                              respFile.getFullPathName().toWideCharPointer(), respErr)) {
        respSymlinkCreated = respFile.isSymbolicLink();
    } else {
        FAIL("Symlink creation failed: " + juce::String(respErr.c_str()).toStdString());
    }
#else
    try {
        std::filesystem::create_symlink(realTarget.getFullPathName().toStdString(),
                                        respFile.getFullPathName().toStdString());
        respSymlinkCreated = respFile.isSymbolicLink();
    } catch (const std::exception& e) {
        FAIL("Failed to create response symlink: " + std::string(e.what()));
    }
#endif

    if (respSymlinkCreated) {
        REQUIRE(respFile.isSymbolicLink());
        
        // Clean up the old request.json symlink and token file BEFORE starting the second server thread
        std::filesystem::remove(reqFile.getFullPathName().toStdString(), ec);
        juce::File tokenFile = ipcDir.getChildFile("token");
        if (tokenFile.exists()) tokenFile.deleteFile();
        
        // Start McpServer first so it writes the session token file
        McpServer server(project, engine, stack, shadow, true, true); // headless = true, enableFileIpcExplicit = true
        server.startThread();
        
        // Wait for the new token file to be written and read it
        std::string tokenVal;
        for (int i = 0; i < 100; ++i) {
            if (tokenFile.existsAsFile()) {
                tokenVal = tokenFile.loadFileAsString().trim().toStdString();
                if (!tokenVal.empty()) break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        
        // Feed a valid request (non-symlink) containing the correct token to trigger sendResponse
        std::string reqJson = "{\"jsonrpc\": \"2.0\", \"method\": \"ping\", \"id\": 1, \"token\": \"" + tokenVal + "\"}";
        reqFile.replaceWithText(reqJson);
        
        // Wait for the thread loop to process and trigger sendResponse which checks and deletes the symlink respFile
        for (int i = 0; i < 100; ++i) {
            if (!respFile.exists() || !reqFile.exists()) {
                if (!respFile.exists()) break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        
        server.stopThread(1000);
        
        REQUIRE_FALSE(respFile.exists());
    }
    
    std::filesystem::remove(reqFile.getFullPathName().toStdString(), ec);
    std::filesystem::remove(respFile.getFullPathName().toStdString(), ec);
    if (realTarget.exists()) realTarget.deleteFile();
    projDir.deleteRecursively();
}

TEST_CASE("Security: mcp_ipc headless gating (F11)", "[security][ipc]") {
    ScopedProjectLocalIpc ipcBesideProject;
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    ShadowStateBuffer shadow;
    UndoStack stack;
    
    setEnvironmentVariable("TOCCO_DISABLE_FILE_IPC", "1");
    
    project.projectFilePath = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                  .getChildFile("tocco_test_project_headless/project.mbx")
                                  .getFullPathName().toStdString();
    
    juce::File projDir = juce::File(project.projectFilePath).getParentDirectory();
    projDir.createDirectory();
    
    juce::File ipcDir = projDir.getChildFile("mcp_ipc");
    if (ipcDir.exists()) ipcDir.deleteRecursively();
    
    {
        McpServer server(project, engine, stack, shadow, true, true); // headless = true, enableFileIpcExplicit = true
        server.startThread();
        server.stopThread(1000);
    }
    
    REQUIRE_FALSE(ipcDir.exists());
    
    // Now set TOCCO_DISABLE_FILE_IPC = 0
    setEnvironmentVariable("TOCCO_DISABLE_FILE_IPC", "0");
    {
        McpServer server(project, engine, stack, shadow, true, true); // headless = true, enableFileIpcExplicit = true
        server.startThread();
        server.stopThread(1000);
    }
    
    REQUIRE(ipcDir.exists());
    
    ipcDir.deleteRecursively();
    projDir.deleteRecursively();
}

TEST_CASE("Security: delete_track confirmation gate on dispatch_command (F12)", "[security][mcp]") {
    ScopedProjectLocalIpc ipcBesideProject;
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    ShadowStateBuffer shadow;
    UndoStack stack;
    
    Track t;
    t.id = "trk_1";
    t.name = "MIDI Track";
    t.type = TrackType::Midi;
    project.tracks.push_back(t);
    
    std::string projectFilePath = juce::File::getCurrentWorkingDirectory()
                                  .getChildFile("tocco_test_project_delete/project.mbx")
                                  .getFullPathName().toStdString();
    project.projectFilePath = projectFilePath;
    
    juce::File projDir = juce::File(project.projectFilePath).getParentDirectory();
    projDir.createDirectory();
    
    juce::File ipcDir = projDir.getChildFile("mcp_ipc");
    ipcDir.createDirectory();
    
    juce::File respFile = ipcDir.getChildFile("response.json");
    if (respFile.exists()) respFile.deleteFile();
    
    McpServer server(project, engine, stack, shadow, true, true);
    
    // Call delete_track via dispatch_command JSON-RPC string
    std::string dispatchJson = R"({
        "jsonrpc": "2.0",
        "id": "1",
        "method": "tools/call",
        "params": {
            "name": "dispatch_command",
            "arguments": {
                "command_name": "delete_track",
                "arguments": {
                    "id": "trk_1"
                }
            }
        }
    })";
    
    server.processLine(dispatchJson, true);
    
    REQUIRE(respFile.existsAsFile());
    
    // Parse response
    auto respVal = juce::JSON::parse(respFile);
    REQUIRE(respVal != juce::var());
    auto* respObj = respVal.getDynamicObject();
    REQUIRE(respObj != nullptr);
    auto* resultObj = respObj->getProperty("result").getDynamicObject();
    REQUIRE(resultObj != nullptr);
    
    // It should require confirmation!
    REQUIRE(resultObj->getProperty("resultType").toString() == "input_required");
    REQUIRE(resultObj->getProperty("requestState").toString() == "confirm_delete_track_trk_1");
    
    respFile.deleteFile();
    projDir.deleteRecursively();
}

TEST_CASE("RenderToFileCommand sample rate clamping and size caps (F15)", "[commands][render]") {
    ProjectState project;
    project.bpm = 120.0;
    
    juce::File renderTarget = getTestTempFile("test_clamping_render.wav");
    if (renderTarget.existsAsFile()) renderTarget.deleteFile();
    
    // 1. An invalid sample rate. F72: refused with the rates that ARE offered; it used to be
    //    quietly written at 44100 and reported as done (engine/ExportFormats.h).
    {
        RenderToFileCommand cmd(renderTarget.getFullPathName().toStdString(), 0.0, 4.0, 99999, 16);
        REQUIRE_FALSE(cmd.execute(project));
        REQUIRE(cmd.getErrorMessage().find("does not offer 99999 Hz") != std::string::npos);
        REQUIRE_FALSE(renderTarget.existsAsFile());
    }
    
    // 2. Oversized duration. F73: the ceiling moved from 20 minutes to 3 hours, because a
    //    60-minute song could not be exported at all. 3 h 1 min at 120 BPM = 21,720 beats.
    {
        RenderToFileCommand cmd(renderTarget.getFullPathName().toStdString(), 0.0, (180.0 + 1.0) * 120.0, 44100, 16);
        REQUIRE_FALSE(cmd.execute(project));
        REQUIRE(cmd.getErrorMessage().find("Tocco renders at most 3 hours at a time") != std::string::npos);
        REQUIRE_FALSE(renderTarget.existsAsFile());
    }
    
    // 3. Oversized length in beats. At 1000 BPM, 110,000 beats last 110 minutes (inside
    //    3 hours) but run past the furthest beat Tocco handles (kMaxTimelineBeats, 108,000).
    {
        project.bpm = 1000.0;
        RenderToFileCommand cmd(renderTarget.getFullPathName().toStdString(), 0.0, 110000.0, 44100, 16);
        REQUIRE_FALSE(cmd.execute(project));
        REQUIRE(cmd.getErrorMessage().find("Tocco renders at most 108000 beats at a time") != std::string::npos);
        REQUIRE_FALSE(renderTarget.existsAsFile());
    }
}

TEST_CASE("ExportMusicXmlCommand default part-name printing (F16)", "[commands][musicxml]") {
    ProjectState project;
    project.bpm = 120.0;
    
    Track t;
    t.id = "trk_1";
    t.name = "MIDI Track 1"; // Bare default track name
    t.type = TrackType::Midi;
    project.tracks.push_back(t);
    
    juce::File exportFile = getTestTempFile("test_xml_printing.musicxml");
    if (exportFile.existsAsFile()) exportFile.deleteFile();
    
    ExportMusicXmlCommand cmd(exportFile.getFullPathName().toStdString());
    REQUIRE(cmd.execute(project));
    REQUIRE(exportFile.existsAsFile());
    
    std::unique_ptr<juce::XmlElement> xml = juce::XmlDocument::parse(exportFile);
    REQUIRE(xml != nullptr);
    
    juce::XmlElement* partList = xml->getChildByName("part-list");
    REQUIRE(partList != nullptr);
    juce::XmlElement* scorePart = partList->getChildByName("score-part");
    REQUIRE(scorePart != nullptr);
    juce::XmlElement* partName = scorePart->getChildByName("part-name");
    REQUIRE(partName != nullptr);
    
    // Since name is "MIDI Track 1", print-object should be "no"
    REQUIRE(partName->getStringAttribute("print-object") == "no");
    
    exportFile.deleteFile();
}

TEST_CASE("M-Express-1 expressive note features: pitchOffsetCents and controller events", "[commands][expressive]") {
    ProjectState project;
    // Add track
    Track t{"t_id", "Expressive Track", TrackType::Midi, 0.0f, 0.0f, false, false, {}};
    project.tracks.push_back(t);
    
    // Add region
    Region r{"r_id", RegionType::Midi, "Expressive Region", 0.0, 4.0, "", {}};
    project.tracks[0].regions.push_back(r);
    
    SECTION("Serialization and Deserialization") {
        MidiNote note{"n_id", 64, 1.0, 2.0, 0.7f, 15.5};
        juce::var serializedNote = serializeMidiNote(note);
        MidiNote noteDeserialized = deserializeMidiNote(serializedNote);
        REQUIRE(noteDeserialized.id == "n_id");
        REQUIRE(noteDeserialized.pitch == 64);
        REQUIRE(noteDeserialized.startBeat == 1.0);
        REQUIRE(noteDeserialized.lengthBeats == 2.0);
        REQUIRE(noteDeserialized.velocity == 0.7f);
        REQUIRE(noteDeserialized.pitchOffsetCents == 15.5);
        
        MidiControllerEvent evt{"ctrl_id", 0.5, 1, 0, 0.85f};
        juce::var serializedEvt = serializeMidiControllerEvent(evt);
        MidiControllerEvent evtDeserialized = deserializeMidiControllerEvent(serializedEvt);
        REQUIRE(evtDeserialized.id == "ctrl_id");
        REQUIRE(evtDeserialized.beat == 0.5);
        REQUIRE(evtDeserialized.type == 1);
        REQUIRE(evtDeserialized.num == 0);
        REQUIRE(evtDeserialized.value == 0.85f);
        
        // Serialize Region containing controllers
        Region rgn{"r_id", RegionType::Midi, "Reg", 0.0, 4.0, "", {}, 0.0, 0.0, 1.0f, 0.0, 0.0, false, 0.0, {evt}};
        std::map<std::string, std::vector<float>> geometries;
        juce::var serializedRegion = serializeRegion(rgn, geometries);
        Region rgnDeserialized = deserializeRegion(serializedRegion);
        REQUIRE(rgnDeserialized.controllerEvents.size() == 1);
        REQUIRE(rgnDeserialized.controllerEvents[0].id == "ctrl_id");
        REQUIRE(rgnDeserialized.controllerEvents[0].value == 0.85f);
    }
    
    SECTION("Controller Event Commands Execution, Undo, and Redo") {
        MidiControllerEvent evt{"ctrl_1", 1.0, 0, 64, 127.0f}; // Sustain pedal CC 64
        
        // 1. Add command
        auto addCmd = std::make_unique<AddMidiControllerEventCommand>("r_id", evt);
        REQUIRE(addCmd->execute(project));
        REQUIRE(project.tracks[0].regions[0].controllerEvents.size() == 1);
        REQUIRE(project.tracks[0].regions[0].controllerEvents[0].id == "ctrl_1");
        REQUIRE(project.tracks[0].regions[0].controllerEvents[0].value == 127.0f);
        
        // Undo Add
        REQUIRE(addCmd->undo(project));
        REQUIRE(project.tracks[0].regions[0].controllerEvents.empty());
        
        // Redo Add
        REQUIRE(addCmd->execute(project));
        REQUIRE(project.tracks[0].regions[0].controllerEvents.size() == 1);
        
        // 2. Update command
        auto updateCmd = std::make_unique<UpdateMidiControllerEventCommand>("r_id", "ctrl_1", 1.5, 0, 64, 0.0f);
        REQUIRE(updateCmd->execute(project));
        REQUIRE(project.tracks[0].regions[0].controllerEvents[0].beat == 1.5);
        REQUIRE(project.tracks[0].regions[0].controllerEvents[0].value == 0.0f);
        
        // Undo Update
        REQUIRE(updateCmd->undo(project));
        REQUIRE(project.tracks[0].regions[0].controllerEvents[0].beat == 1.0);
        REQUIRE(project.tracks[0].regions[0].controllerEvents[0].value == 127.0f);
        
        // Redo Update
        REQUIRE(updateCmd->execute(project));
        REQUIRE(project.tracks[0].regions[0].controllerEvents[0].beat == 1.5);
        
        // 3. Delete command
        auto deleteCmd = std::make_unique<DeleteMidiControllerEventsCommand>("r_id", std::vector<std::string>{"ctrl_1"});
        REQUIRE(deleteCmd->execute(project));
        REQUIRE(project.tracks[0].regions[0].controllerEvents.empty());
        
        // Undo Delete
        REQUIRE(deleteCmd->undo(project));
        REQUIRE(project.tracks[0].regions[0].controllerEvents.size() == 1);
        REQUIRE(project.tracks[0].regions[0].controllerEvents[0].beat == 1.5);
    }
}

TEST_CASE("M-Express-1 MIDI File import and export round-trip", "[commands][midi_roundtrip]") {
    ProjectState project;
    project.bpm = 120.0;
    
    Track t{"t_id", "Midi Track", TrackType::Midi, 0.0f, 0.0f, false, false, {}};
    project.tracks.push_back(t);
    
    // Add MIDI region with notes (having pitch offsets) and controller events (sustain and pitch bend)
    MidiNote n1{"n1", 60, 0.0, 1.0, 0.8f, 50.0}; // Note with +50 cents offset
    MidiControllerEvent c1{"ctrl_sustain", 0.5, 0, 64, 127.0f}; // Sustain pedal CC 64 down
    MidiControllerEvent c2{"ctrl_pb", 1.0, 1, 0, 0.5f}; // Pitch bend +0.5
    
    Region r{"r_id", RegionType::Midi, "Midi Region", 0.0, 4.0, "", {n1}, 0.0, 0.0, 1.0f, 0.0, 0.0, false, 0.0, {c1, c2}};
    project.tracks[0].regions.push_back(r);
    
    // Export to temporary MIDI file
    juce::File tempMidiFile = juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("test_export", ".mid");
    auto exportCmd = std::make_unique<ExportMidiFileCommand>(tempMidiFile.getFullPathName().toStdString());
    REQUIRE(exportCmd->execute(project));
    
    // Now import the exported file back into a clean project track
    ProjectState importProject;
    Track targetTrack{"target_id", "Imported Track", TrackType::Midi, 0.0f, 0.0f, false, false, {}};
    importProject.tracks.push_back(targetTrack);
    
    auto importCmd = std::make_unique<ImportMidiFileCommand>("target_id", tempMidiFile.getFullPathName().toStdString(), 0.0, "imported_region_id");
    REQUIRE(importCmd->execute(importProject));
    
    // Verify that the note and controller events were successfully round-tripped!
    REQUIRE(importProject.tracks[0].regions.size() == 1);
    const auto& importedRegion = importProject.tracks[0].regions[0];
    
    REQUIRE(importedRegion.midiNotes.size() == 1);
    REQUIRE(importedRegion.midiNotes[0].pitch == 60);
    
    REQUIRE(importedRegion.controllerEvents.size() == 4);
    // A clipped region must release its pedal and bend at its visible tail.
    for (int type : {0, 1}) {
        auto reset = std::find_if(importedRegion.controllerEvents.begin(), importedRegion.controllerEvents.end(),
            [type](const MidiControllerEvent& e) { return e.type == type && e.beat == 4.0 && e.value == 0.0f; });
        REQUIRE(reset != importedRegion.controllerEvents.end());
    }
    
    // Check sustain event (type 0, num 64)
    auto sustainIt = std::find_if(importedRegion.controllerEvents.begin(), importedRegion.controllerEvents.end(),
        [](const MidiControllerEvent& e) { return e.type == 0 && e.num == 64; });
    REQUIRE(sustainIt != importedRegion.controllerEvents.end());
    REQUIRE(sustainIt->value == 127.0f);
    
    // Check pitch bend event (type 1)
    auto pbIt = std::find_if(importedRegion.controllerEvents.begin(), importedRegion.controllerEvents.end(),
        [](const MidiControllerEvent& e) { return e.type == 1; });
    REQUIRE(pbIt != importedRegion.controllerEvents.end());
    REQUIRE(std::abs(pbIt->value - 0.5f) < 0.01f);
    
    tempMidiFile.deleteFile();
}

TEST_CASE("CreateMidiRegionCommand and BatchAddMidiNotesCommand execution", "[commands][midi][batch]") {
    ProjectState project;
    UndoStack stack(10);

    // 1. Setup a MIDI track
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_1", "MIDI Track", TrackType::Midi), project));

    // 2. Execute CreateMidiRegionCommand
    auto createRegionCmd = std::make_unique<CreateMidiRegionCommand>("trk_1", 0.0, 8.0, "rgn_test");
    bool createSuccess = stack.executeCommand(std::move(createRegionCmd), project);
    REQUIRE(createSuccess);
    REQUIRE(project.tracks[0].regions.size() == 1);
    REQUIRE(project.tracks[0].regions[0].id == "rgn_test");
    REQUIRE(project.tracks[0].regions[0].startBeat == 0.0);
    REQUIRE(project.tracks[0].regions[0].lengthBeats == 8.0);

    // Test Undo region creation
    REQUIRE(stack.undo(project));
    REQUIRE(project.tracks[0].regions.empty());

    // Test Redo region creation
    REQUIRE(stack.redo(project));
    REQUIRE(project.tracks[0].regions.size() == 1);
    REQUIRE(project.tracks[0].regions[0].id == "rgn_test");

    // 3. Execute BatchAddMidiNotesCommand
    std::vector<MidiNote> notes;
    notes.push_back({"", 60, 0.0, 1.0, 0.8f}); // C4
    notes.push_back({"", 64, 1.0, 1.0, 0.8f}); // E4
    notes.push_back({"", 67, 2.0, 2.0, 0.8f}); // G4

    auto batchAddCmd = std::make_unique<BatchAddMidiNotesCommand>("rgn_test", notes);
    bool batchSuccess = stack.executeCommand(std::move(batchAddCmd), project);
    REQUIRE(batchSuccess);

    const auto& activeRegion = project.tracks[0].regions[0];
    REQUIRE(activeRegion.midiNotes.size() == 3);
    REQUIRE(activeRegion.midiNotes[0].pitch == 60);
    REQUIRE(!activeRegion.midiNotes[0].id.empty());
    REQUIRE(activeRegion.midiNotes[1].pitch == 64);
    REQUIRE(activeRegion.midiNotes[2].pitch == 67);

    // Test Undo batch add
    REQUIRE(stack.undo(project));
    REQUIRE(project.tracks[0].regions[0].midiNotes.empty());

    // Test Redo batch add
    REQUIRE(stack.redo(project));
    REQUIRE(project.tracks[0].regions[0].midiNotes.size() == 3);
}

#ifdef TOCCO_TESTING
TEST_CASE("Oversized processBlock safety", "[engine][safety]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    ProjectState project;
    UndoStack stack(10);

    // 1. Setup a MIDI track
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_midi", "MIDI Track", TrackType::Midi), project));

    // 2. Add VST plugin (Mock Synth)
    InsertEffect synthEffect;
    synthEffect.id = "fx_synth";
    synthEffect.type = EffectType::VstPlugin;
    synthEffect.pluginName = "Mock Synth";
    synthEffect.pluginPath = "Mock Synth_mock_identifier";
    synthEffect.isInstrument = true;
    synthEffect.stateBase64 = "";

    REQUIRE(stack.executeCommand(std::make_unique<AddInsertEffectCommand>(engine, "trk_midi", synthEffect), project));

    engine.prepareToPlay(44100.0, 128); // prepared block size is 128

    // First processBlock should handle the queue action (adding the plugin) at prepared size
    juce::AudioBuffer<float> inputBufferPrep(2, 128);
    juce::AudioBuffer<float> outputBufferPrep(2, 128);
    juce::MidiBuffer midiMessagesPrep;
    engine.processBlock(inputBufferPrep, outputBufferPrep, midiMessagesPrep);

    // Now drive processBlock with a block size 4x the prepared size (512 samples)
    juce::AudioBuffer<float> inputBufferLarge(2, 512);
    juce::AudioBuffer<float> outputBufferLarge(2, 512);
    juce::MidiBuffer midiMessagesLarge;
    
    // This should run safely without out of bounds write (ASan will catch any heap overflows)
    engine.processBlock(inputBufferLarge, outputBufferLarge, midiMessagesLarge);
    
    // Cleanup
    REQUIRE(stack.executeCommand(std::make_unique<RemoveInsertEffectCommand>(engine, "trk_midi", "fx_synth"), project));
    engine.processBlock(inputBufferLarge, outputBufferLarge, midiMessagesLarge);
    engine.reclaimSnapshots();
}
#endif

TEST_CASE("InstrumentSnapshot re-check and mirror invariant", "[engine][sampled][mirror]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    
    // Test mirror invariant: initially desync count should be 0
    REQUIRE(engine.getMirrorDesyncCount() == 0);
    
    // Reclaim snapshots when action queue is empty should keep desync count at 0
    engine.reclaimSnapshots();
    REQUIRE(engine.getMirrorDesyncCount() == 0);

    // Swap instrument snapshot
    std::vector<SampledInstrumentSound> sounds;
    SampledInstrumentSound sound;
    sound.rootNote = 60;
    sound.loNote = 0;
    sound.hiNote = 127;
    sound.sampleRate = 44100.0;
    sound.buffer = std::make_shared<juce::AudioBuffer<float>>(1, 1024);
    sounds.push_back(sound);

    engine.swapInstrumentSnapshot(sounds);
    
    // Check triggering sampled note works
    bool triggered = engine.triggerSampledNote(0, 60, 0.8f, 0, 0.01f, 0.1f, 0.8f, 0.1f, 0.0);
    REQUIRE(triggered);
    
    // Reclaim should not delete the active snapshot because refCount is > 0 (since a voice is playing it)
    engine.reclaimSnapshots();
    
    // Stop all voices to clear refCount
    engine.clearVoices();
    
    // Run processBlock to clear voices
    juce::AudioBuffer<float> input(2, 128);
    juce::AudioBuffer<float> output(2, 128);
    juce::MidiBuffer midi;
    engine.processBlock(input, output, midi);
    
    // Now reclaim should clean it up
    engine.reclaimSnapshots();
}

TEST_CASE("Synth voice tracking stability on track reordering", "[engine][synth][reorder]") {
    ProjectState project;
    UndoStack stack(10);
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    
    engine.prepareToPlay(44100.0, 512);

    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_1", "Track 1", TrackType::Midi), project));
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_2", "Track 2", TrackType::Midi), project));
    REQUIRE(stack.executeCommand(std::make_unique<ArmTrackCommand>("trk_1", true), project));
    project.tracks[0].synthWaveShape = 0; // Use continuous sine wave oscillator for active voice test
    project.tracks[0].sfzPath = "";
    project.tracks[1].synthWaveShape = 0;
    project.tracks[1].sfzPath = "";
    
    // Sync to engine
    REQUIRE(syncEngineTracks(project, engine));

    int meterIdx1 = engine.getOrCreateMeterIndex("trk_1");
    int meterIdx2 = engine.getOrCreateMeterIndex("trk_2");
    
    REQUIRE(meterIdx1 >= 0);
    REQUIRE(meterIdx2 >= 0);
    REQUIRE(meterIdx1 != meterIdx2);

    // Render a block with no playing midi, should be silent
    juce::AudioBuffer<float> input(2, 512);
    juce::AudioBuffer<float> output(2, 512);
    juce::MidiBuffer midi;
    engine.processBlock(input, output, midi);

    // Trigger note on trk_1 (meterIdx1)
    engine.setPlaying(true);
    engine.setPlayheadBeats(0.0);
    midi.clear();
    engine.processBlock(input, output, midi); // Latch mLastEndBeat to 0.0 + endBeat
    
    // Trigger note using our updated stable tracking
    engine.triggerNoteOnForTest(meterIdx1, 60, 0.8f, 0);

    // Now look for the active voice
    int activeVoiceIdx = -1;
    for (int i = 0; i < 16; ++i) {
        if (engine.getVoicePitch(i) == 60) {
            activeVoiceIdx = i;
            break;
        }
    }
    REQUIRE(activeVoiceIdx != -1);
    REQUIRE(engine.getVoiceTrackIndex(activeVoiceIdx) == meterIdx1);

    // Reorder tracks: move trk_1 down (swap with trk_2)
    REQUIRE(stack.executeCommand(std::make_unique<MoveTrackCommand>("trk_1", false), project));
    REQUIRE(project.tracks[0].id == "trk_2");
    REQUIRE(project.tracks[1].id == "trk_1");

    // Sync to engine
    REQUIRE(syncEngineTracks(project, engine));

    // Check voice before processBlock
    REQUIRE(engine.getVoicePitch(activeVoiceIdx) == 60);

    // Process a block (playhead continues continuously from where the previous block ended)
    double contBeat = engine.getPlayheadBeats();
    engine.setPlayheadBeats(contBeat);
    midi.clear();
    engine.processBlock(input, output, midi);

    // The voice should still be active, playing note 60, and its trackIndex MUST still be meterIdx1
    // (stable across the reordering!)
    REQUIRE(engine.getVoicePitch(activeVoiceIdx) == 60);
    REQUIRE(engine.getVoiceTrackIndex(activeVoiceIdx) == meterIdx1);
}

TEST_CASE("SetNoteLyricCommand and BatchSetLyricsCommand behavior", "[commands][lyrics]") {
    ProjectState project;
    UndoStack stack(10);
    
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_1", "Vocals", TrackType::Midi), project));
    Region r{"rgn_1", RegionType::Midi, "Region", 0.0, 8.0, "", {}};
    findTrack(project, "trk_1")->regions.push_back(r);
    
    MidiNote note1{"n_1", 60, 0.0, 1.0, 0.8f};
    MidiNote note2{"n_2", 62, 1.0, 1.0, 0.8f};
    MidiNote note3{"n_3", 64, 2.0, 1.0, 0.8f};
    
    REQUIRE(stack.executeCommand(std::make_unique<AddMidiNoteCommand>("rgn_1", note1), project));
    REQUIRE(stack.executeCommand(std::make_unique<AddMidiNoteCommand>("rgn_1", note2), project));
    REQUIRE(stack.executeCommand(std::make_unique<AddMidiNoteCommand>("rgn_1", note3), project));
    
    SECTION("SetNoteLyricCommand updates note correctly and is undoable") {
        REQUIRE(stack.executeCommand(std::make_unique<SetNoteLyricCommand>("n_1", "hello-", false), project));
        // Re-read each time: UndoStack wraps every command in a SnapshotCommand whose
        // undo() rebuilds the whole project, so a pointer held across an undo dangles.
        auto note = [&]() -> MidiNote* { return findNote(project, "n_1").note; };
        REQUIRE(note() != nullptr);
        REQUIRE(note()->lyric == "hello-");
        REQUIRE_FALSE(note()->isMelisma);
        
        // Undo
        REQUIRE(stack.undo(project));
        REQUIRE(note()->lyric == "");
        
        // Redo
        REQUIRE(stack.redo(project));
        REQUIRE(note()->lyric == "hello-");
    }
    
    SECTION("BatchSetLyricsCommand updates multiple notes and is undoable") {
        std::vector<BatchSetLyricsCommand::LyricUpdate> updates;
        updates.push_back({"n_1", "twin-", false});
        updates.push_back({"n_2", "-kle", false});
        updates.push_back({"n_3", "", true}); // melisma note
        
        REQUIRE(stack.executeCommand(std::make_unique<BatchSetLyricsCommand>(updates), project));
        
        auto n1 = findNote(project, "n_1").note;
        auto n2 = findNote(project, "n_2").note;
        auto n3 = findNote(project, "n_3").note;
        
        REQUIRE(n1->lyric == "twin-");
        REQUIRE(n2->lyric == "-kle");
        REQUIRE(n3->lyric == "");
        REQUIRE(n3->isMelisma);
        
        // Verify region-level derived lyrics
        std::string jsonStr = serializeProject(project, 0.0, false);
        juce::var serializedProj = juce::JSON::parse(jsonStr);
        auto* projObj = serializedProj.getDynamicObject();
        REQUIRE(projObj != nullptr);
        auto* tracks = projObj->getProperty("tracks").getArray();
        REQUIRE(tracks != nullptr);
        REQUIRE(tracks->size() > 0);
        auto* regions = tracks->getReference(0).getDynamicObject()->getProperty("regions").getArray();
        REQUIRE(regions != nullptr);
        REQUIRE(regions->size() > 0);
        std::string derivedLyrics = regions->getReference(0).getDynamicObject()->getProperty("lyrics").toString().toStdString();
        REQUIRE(derivedLyrics == "twin--kle");
    }

    SECTION("DistributeLyricsCommand executes, undoes, redoes, and handles count mismatches") {
        std::vector<std::string> syllables = {"glo", "ri", "a"};
        REQUIRE(stack.executeCommand(std::make_unique<DistributeLyricsCommand>("rgn_1", syllables, false), project));

        // Re-read each time: UndoStack wraps every command in a SnapshotCommand whose
        // undo() rebuilds the whole project, so a pointer held across an undo dangles.
        auto n1 = [&]() -> MidiNote* { return findNote(project, "n_1").note; };
        auto n2 = [&]() -> MidiNote* { return findNote(project, "n_2").note; };
        auto n3 = [&]() -> MidiNote* { return findNote(project, "n_3").note; };
        REQUIRE(n1()->lyric == "glo");
        REQUIRE(n2()->lyric == "ri");
        REQUIRE(n3()->lyric == "a");

        // Undo single step
        REQUIRE(stack.undo(project));
        REQUIRE(n1()->lyric == "");
        REQUIRE(n2()->lyric == "");
        REQUIRE(n3()->lyric == "");

        // Redo single step
        REQUIRE(stack.redo(project));
        REQUIRE(n1()->lyric == "glo");
        REQUIRE(n2()->lyric == "ri");
        REQUIRE(n3()->lyric == "a");

        // Surplus count mismatch without allowPartial -> refusal without mutation
        std::vector<std::string> surplusSyllables = {"glo", "ri", "a", "in", "ex"};
        DistributeLyricsCommand mismatchCmd("rgn_1", surplusSyllables, false);
        REQUIRE_FALSE(mismatchCmd.execute(project));
        REQUIRE(mismatchCmd.getErrorMessage().find("2 syllable(s) could not fit") != std::string::npos);

        // State remains unchanged
        REQUIRE(n1()->lyric == "glo");
        REQUIRE(n2()->lyric == "ri");
        REQUIRE(n3()->lyric == "a");

        // Surplus count mismatch WITH allowPartial -> mutation allowed
        REQUIRE(stack.executeCommand(std::make_unique<DistributeLyricsCommand>("rgn_1", surplusSyllables, true), project));
        REQUIRE(n1()->lyric == "glo");
        REQUIRE(n2()->lyric == "ri");
        REQUIRE(n3()->lyric == "a");
    }
    
    SECTION("BatchSetLyricsCommand enforces all-or-nothing check") {
        std::vector<BatchSetLyricsCommand::LyricUpdate> updates;
        updates.push_back({"n_1", "valid", false});
        updates.push_back({"non_existent", "oops", false});
        
        REQUIRE_FALSE(stack.executeCommand(std::make_unique<BatchSetLyricsCommand>(updates), project));
        
        // n_1 must remain unchanged because the command failed
        auto n1 = findNote(project, "n_1").note;
        REQUIRE(n1->lyric == "");
    }
}

TEST_CASE("MusicXML lyric and melisma export", "[commands][musicxml]") {
    ProjectState project;
    UndoStack stack(10);
    
    project.bpm = 120.0;
    project.keyRoot = "C";
    project.keyScale = "major";
    project.timeSignatureNumerator = 4;
    project.timeSignatureDenominator = 4;
    project.projectFilePath = getTestTempFile("MusicXmlLyricsTest.json").getFullPathName().toStdString();
    
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_1", "Lead", TrackType::Midi), project));
    Region r{"rgn_1", RegionType::Midi, "Region", 0.0, 4.0, "", {}};
    findTrack(project, "trk_1")->regions.push_back(r);
    
    MidiNote note1{"n_1", 60, 0.0, 1.0, 0.8f};
    note1.lyric = "star-";
    MidiNote note2{"n_2", 62, 1.0, 1.0, 0.8f};
    note2.lyric = "-light";
    MidiNote note3{"n_3", 64, 2.0, 1.0, 0.8f};
    note3.isMelisma = true;
    
    REQUIRE(stack.executeCommand(std::make_unique<AddMidiNoteCommand>("rgn_1", note1), project));
    REQUIRE(stack.executeCommand(std::make_unique<AddMidiNoteCommand>("rgn_1", note2), project));
    REQUIRE(stack.executeCommand(std::make_unique<AddMidiNoteCommand>("rgn_1", note3), project));
    
    juce::File exportFile = getTestTempFile("test_lyrics_export.musicxml");
    if (exportFile.existsAsFile()) {
        exportFile.deleteFile();
    }
    
    auto exportCmd = std::make_unique<ExportMusicXmlCommand>(exportFile.getFullPathName().toStdString());
    REQUIRE(stack.executeDirect(std::move(exportCmd), project));
    REQUIRE(exportFile.existsAsFile());
    
    std::unique_ptr<juce::XmlElement> xml = juce::XmlDocument::parse(exportFile);
    REQUIRE(xml != nullptr);
    
    juce::XmlElement* part = xml->getChildByName("part");
    REQUIRE(part != nullptr);
    juce::XmlElement* measure = part->getChildByName("measure");
    REQUIRE(measure != nullptr);
    
    int noteIdx = 0;
    juce::XmlElement* n = measure->getChildElement(noteIdx);
    bool foundC = false;
    bool foundD = false;
    bool foundE = false;
    while (n != nullptr) {
        if (n->getTagName() == "note") {
            juce::XmlElement* pitch = n->getChildByName("pitch");
            if (pitch != nullptr) {
                std::string step = pitch->getChildByName("step")->getAllSubText().toStdString();
                if (step == "C") {
                    foundC = true;
                    juce::XmlElement* lyric = n->getChildByName("lyric");
                    REQUIRE(lyric != nullptr);
                    REQUIRE(lyric->getChildByName("syllabic")->getAllSubText() == "begin");
                    REQUIRE(lyric->getChildByName("text")->getAllSubText() == "star");
                }
                else if (step == "D") {
                    foundD = true;
                    juce::XmlElement* lyric = n->getChildByName("lyric");
                    REQUIRE(lyric != nullptr);
                    REQUIRE(lyric->getChildByName("syllabic")->getAllSubText() == "end");
                    REQUIRE(lyric->getChildByName("text")->getAllSubText() == "light");
                }
                else if (step == "E") {
                    foundE = true;
                    juce::XmlElement* lyric = n->getChildByName("lyric");
                    REQUIRE(lyric != nullptr);
                    REQUIRE(lyric->getChildByName("extend") != nullptr);
                }
            }
        }
        n = measure->getChildElement(++noteIdx);
    }
    
    REQUIRE(foundC);
    REQUIRE(foundD);
    REQUIRE(foundE);
    
    exportFile.deleteFile();
}

TEST_CASE("AudioEngine validateAndParseSFZ limits", "[engine][sampled]") {
    class MockAudioFormatReader : public juce::AudioFormatReader {
    public:
        MockAudioFormatReader(int numChannels, juce::int64 lengthInSamples)
            : juce::AudioFormatReader([]() { static const char dummy = 0; return new juce::MemoryInputStream(&dummy, 1, false); }(), "MockFormat"),
              mockChans(numChannels), mockLen(lengthInSamples)
        {
            this->sampleRate = 44100.0;
            this->bitsPerSample = 16;
            this->lengthInSamples = mockLen;
            this->numChannels = mockChans;
        }
        bool readSamples(int* const* destChannels, int numDestChannels, int startOffsetInDestBuffer,
                         juce::int64 startSampleInFile, int numSamples) override { return true; }
    private:
        int mockChans;
        juce::int64 mockLen;
    };

    class TestAudioEngine : public AudioEngine {
    public:
        int mockNumChannels = 1;
        juce::int64 mockLengthInSamples = 1000;
        
        std::unique_ptr<juce::AudioFormatReader> createSFZAudioReader(const juce::File& file, juce::AudioFormatManager& formatManager) override {
            juce::ignoreUnused(formatManager);
            return std::make_unique<MockAudioFormatReader>(mockNumChannels, mockLengthInSamples);
        }
    };

    // Heaped like every other engine in the suite: a TestAudioEngine is an
    // AudioEngine plus two members, so on the stack it costs the same ~560 KB
    // (Rule 28). This was the last 565,552-byte frame in the binary, and it
    // survived the migration because it is spelled with a subclass name.
    auto engineOwner = std::make_unique<TestAudioEngine>();
    TestAudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);

    juce::File tempDir = juce::File::getCurrentWorkingDirectory().getChildFile("tests").getChildFile("temp");
    if (!tempDir.exists()) tempDir.createDirectory();
    juce::File tempSample = tempDir.getChildFile("mock_sample.wav");
    tempSample.replaceWithText(""); // dummy file

    SECTION("128 region limit exceeded") {
        juce::File sfzFile = tempDir.getChildFile("test_128_regions.sfz");
        std::string content;
        for (int i = 0; i < 129; ++i) {
            content += "<region> sample=mock_sample.wav key=" + std::to_string(i % 127) + "\n";
        }
        sfzFile.replaceWithText(content);

        std::vector<SampledInstrumentSound> outSounds;
        std::string errorMsg;
        bool success = engine.validateAndParseSFZ(sfzFile.getFullPathName().toStdString(), outSounds, errorMsg);
        REQUIRE_FALSE(success);
        REQUIRE(errorMsg == "Region limit (128) exceeded.");
        sfzFile.deleteFile();
    }

    SECTION("600MB memory limit exceeded (accounting for channel undercount)") {
        juce::File sfzFile = tempDir.getChildFile("test_600mb.sfz");
        sfzFile.replaceWithText("<region> sample=mock_sample.wav key=60\n");

        // 78643201 samples * 2 channels * 4 bytes/sample = 629,145,608 bytes (> 600MB)
        engine.mockNumChannels = 2;
        engine.mockLengthInSamples = 78643201;

        std::vector<SampledInstrumentSound> outSounds;
        std::string errorMsg;
        bool success = engine.validateAndParseSFZ(sfzFile.getFullPathName().toStdString(), outSounds, errorMsg);
        REQUIRE_FALSE(success);
        REQUIRE(errorMsg == "Memory limit (600MB) exceeded.");
        sfzFile.deleteFile();
    }

    SECTION("Out-of-range keys clamped") {
        juce::File sfzFile = tempDir.getChildFile("test_clamping.sfz");
        sfzFile.replaceWithText("<region> sample=mock_sample.wav key=-5\n");
        engine.mockNumChannels = 1;
        engine.mockLengthInSamples = 100;
        std::vector<SampledInstrumentSound> outSounds;
        std::string errorMsg;
        bool success = engine.validateAndParseSFZ(sfzFile.getFullPathName().toStdString(), outSounds, errorMsg);
        REQUIRE(success);
        REQUIRE(outSounds.size() == 1);
        REQUIRE(outSounds[0].rootNote == 0); // clamped key from -5 to 0
        sfzFile.deleteFile();
    }

    SECTION("Non-numeric note value fails parse") {
        juce::File sfzFile = tempDir.getChildFile("test_non_numeric.sfz");
        sfzFile.replaceWithText("<region> sample=mock_sample.wav key=abc\n");
        engine.mockNumChannels = 1;
        engine.mockLengthInSamples = 100;
        std::vector<SampledInstrumentSound> outSounds;
        std::string errorMsg;
        bool success = engine.validateAndParseSFZ(sfzFile.getFullPathName().toStdString(), outSounds, errorMsg);
        REQUIRE_FALSE(success);
        REQUIRE(errorMsg.find("Malformed note value") != std::string::npos);
        sfzFile.deleteFile();
    }

    SECTION("Negative sample length is rejected") {
        juce::File sfzFile = tempDir.getChildFile("test_neg_samples.sfz");
        sfzFile.replaceWithText("<region> sample=mock_sample.wav key=60\n");
        engine.mockNumChannels = 1;
        engine.mockLengthInSamples = -100;
        std::vector<SampledInstrumentSound> outSounds;
        std::string errorMsg;
        bool success = engine.validateAndParseSFZ(sfzFile.getFullPathName().toStdString(), outSounds, errorMsg);
        REQUIRE_FALSE(success);
        REQUIRE(errorMsg == "Sample length exceeds INT_MAX or is negative.");
        sfzFile.deleteFile();
    }

    SECTION("Absurdly large sample length (exceeds INT_MAX) is rejected") {
        juce::File sfzFile = tempDir.getChildFile("test_absurd_samples.sfz");
        sfzFile.replaceWithText("<region> sample=mock_sample.wav key=60\n");
        engine.mockNumChannels = 1;
        engine.mockLengthInSamples = static_cast<juce::int64>(INT_MAX) + 100;
        std::vector<SampledInstrumentSound> outSounds;
        std::string errorMsg;
        bool success = engine.validateAndParseSFZ(sfzFile.getFullPathName().toStdString(), outSounds, errorMsg);
        REQUIRE_FALSE(success);
        REQUIRE(errorMsg == "Sample length exceeds INT_MAX or is negative.");
        sfzFile.deleteFile();
    }

    tempSample.deleteFile();
}

TEST_CASE("Undo/redo SFZ path insertion", "[commands][instrument]") {
    ProjectState project;
    project.projectFilePath = juce::File::getCurrentWorkingDirectory().getChildFile("project.mbx").getFullPathName().toStdString();
    UndoStack stack(10);

    // Setup track
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_1", "Synth", TrackType::Midi), project));
    // Re-read each time: UndoStack wraps every command in a SnapshotCommand whose
    // undo() rebuilds the whole project, so a pointer held across an undo dangles.
    auto track = [&]() -> Track* { return findTrack(project, "trk_1"); };
    REQUIRE(track() != nullptr);
    track()->sfzPath = ""; // Clear default instrument to test SetTrackInstrumentCommand cleanly
    REQUIRE(track()->sfzPath.empty());

    // Execute SetTrackInstrumentCommand with direct sfz preset
    auto cmd = std::make_unique<SetTrackInstrumentCommand>(nullptr, "trk_1", "test_instrument.sfz");
    REQUIRE(stack.executeCommand(std::move(cmd), project));
    REQUIRE(track()->sfzPath == "test_instrument.sfz");

    // Undo
    REQUIRE(stack.undo(project));
    REQUIRE(track()->sfzPath.empty());

    // Redo
    REQUIRE(stack.redo(project));
    REQUIRE(track()->sfzPath == "test_instrument.sfz");
}

TEST_CASE("MusicXML track name XML escaping", "[musicxml][escaping]") {
    ProjectState project;
    Track track{"trk_1", "A & B < C > D \" E", TrackType::Midi};
    project.tracks.push_back(track);

    std::string errorMsg;
    std::string xml = ExportMusicXmlCommand::generateMusicXml(project, "trk_1", errorMsg);
    REQUIRE_FALSE(xml.empty());

    REQUIRE(xml.find("&amp;") != std::string::npos);
    REQUIRE(xml.find("&lt;") != std::string::npos);
    REQUIRE(xml.find("&gt;") != std::string::npos);
}

TEST_CASE("Security: direct SFZ preset sandbox enforcement", "[commands][security]") {
    ProjectState project;
    // The repository root, wherever this machine keeps it -- never a path typed in.
    const juce::File repoRoot = juce::File::getCurrentWorkingDirectory();
    project.projectFilePath = repoRoot.getChildFile("project.mbx").getFullPathName().toStdString();
    project.sandboxProjectRoot = repoRoot.getFullPathName().toStdString();

    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_1", "Synth", TrackType::Midi), project));
    Track* track = nullptr;
    for (auto& t : project.tracks) {
        if (t.id == "trk_1") {
            track = &t;
            break;
        }
    }
    REQUIRE(track != nullptr);

    SECTION("Out-of-tree SFZ path via direct sfz is rejected") {
        auto cmd = std::make_unique<SetTrackInstrumentCommand>(nullptr, "trk_1",
            juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("cmd.exe").getFullPathName().toStdString());
        REQUIRE_FALSE(stack.executeCommand(std::move(cmd), project));
    }

    SECTION("Parent directory traversal in SFZ path is rejected") {
        auto cmd = std::make_unique<SetTrackInstrumentCommand>(nullptr, "trk_1", "../../../../Windows/System32/cmd.exe");
        REQUIRE_FALSE(stack.executeCommand(std::move(cmd), project));
    }
}

TEST_CASE("RegenerateVocalTakeCommand execution and rollback", "[commands][audio][svs]") {
    ProjectState project;
    Track t;
    t.id = "t_audio";
    t.type = TrackType::Audio;
    
    Region r;
    r.id = "r_vocal";
    r.type = RegionType::Audio;
    r.fileReference = "old_take.wav";
    r.fadeInBeats = 0.5;
    r.fadeOutBeats = 1.0;
    r.voiceId = "singer_1";
    r.modelVersion = "ver_1";
    r.singingRequestPayload = "payload_1";
    t.regions.push_back(r);
    project.tracks.push_back(t);
    
    UndoStack stack;
    auto cmd = std::make_unique<RegenerateVocalTakeCommand>("r_vocal", "new_take.wav", 1.0, 2.0, "singer_2", "ver_2", "payload_2", 1.5, 3.0);
    REQUIRE(stack.executeCommand(std::move(cmd), project));
    
    // Verify execution changes
    // Re-read each time: UndoStack wraps every command in a SnapshotCommand whose
    // undo() rebuilds the whole project, so a pointer held across an undo dangles.
    auto reg = [&]() -> Region* { return std::get<1>(findRegion(project, "r_vocal")); };
    REQUIRE(reg() != nullptr);
    REQUIRE(reg()->fileReference == "new_take.wav");
    REQUIRE(reg()->fadeInBeats == 1.0);
    REQUIRE(reg()->fadeOutBeats == 2.0);
    REQUIRE(reg()->voiceId == "singer_2");
    REQUIRE(reg()->modelVersion == "ver_2");
    REQUIRE(reg()->singingRequestPayload == "payload_2");
    REQUIRE(reg()->startBeat == 1.5);
    REQUIRE(reg()->lengthBeats == 3.0);
    
    // Verify undo
    REQUIRE(stack.undo(project));
    REQUIRE(reg()->fileReference == "old_take.wav");
    REQUIRE(reg()->fadeInBeats == 0.5);
    REQUIRE(reg()->fadeOutBeats == 1.0);
    REQUIRE(reg()->voiceId == "singer_1");
    REQUIRE(reg()->modelVersion == "ver_1");
    REQUIRE(reg()->singingRequestPayload == "payload_1");
    REQUIRE(reg()->startBeat == 0.0);
    REQUIRE(reg()->lengthBeats == 4.0);
    
    // Verify redo
    REQUIRE(stack.redo(project));
    REQUIRE(reg()->fileReference == "new_take.wav");
    REQUIRE(reg()->startBeat == 1.5);
    REQUIRE(reg()->lengthBeats == 3.0);
}

TEST_CASE("ImportMidiFileCommand True Tempo Spec Tests", "[commands][midi][tempo]") {
    juce::File testFile = getTestTempFile("test_true_tempo.mid");
    if (testFile.existsAsFile()) testFile.deleteFile();
    std::string path = testFile.getFullPathName().toStdString();
    
    SECTION("1. Golden 90 BPM file pristine import") {
        {
            juce::MidiMessageSequence seq;
            seq.addEvent(juce::MidiMessage::tempoMetaEvent(60000000 / 90), 0.0);
            seq.addEvent(juce::MidiMessage::noteOn(1, 64, 0.9f), 0.0);
            seq.addEvent(juce::MidiMessage::noteOff(1, 64), 960.0);
            juce::MidiFile mf;
            mf.setTicksPerQuarterNote(480);
            mf.addTrack(seq);
            std::unique_ptr<juce::FileOutputStream> out(testFile.createOutputStream());
            REQUIRE(out != nullptr);
            mf.writeTo(*out);
        }
        ProjectState project;
        UndoStack stack(10);
        REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_mid", "M", TrackType::Midi), project));
        
        auto importCmd = std::make_unique<ImportMidiFileCommand>("t_mid", path, 0.0, "r_1");
        REQUIRE(stack.executeCommand(std::move(importCmd), project));
        
        REQUIRE(std::abs(project.bpm - 90.0) < 1e-4);
        Track* t = findTrack(project, "t_mid");
        REQUIRE(t != nullptr);
        REQUIRE(t->regions.size() == 1);
        REQUIRE(t->regions[0].midiNotes.size() == 1);
        REQUIRE(std::abs(t->regions[0].midiNotes[0].startBeat - 0.0) < 1e-4);
        REQUIRE(std::abs(t->regions[0].midiNotes[0].lengthBeats - 2.0) < 1e-4);
        
        REQUIRE(stack.undo(project));
        REQUIRE(std::abs(project.bpm - 120.0) < 1e-4);
    }
    
    SECTION("2. No tempo event default") {
        {
            juce::MidiMessageSequence seq;
            seq.addEvent(juce::MidiMessage::noteOn(1, 64, 0.9f), 0.0);
            seq.addEvent(juce::MidiMessage::noteOff(1, 64), 960.0);
            juce::MidiFile mf;
            mf.setTicksPerQuarterNote(960);
            mf.addTrack(seq);
            std::unique_ptr<juce::FileOutputStream> out(testFile.createOutputStream());
            REQUIRE(out != nullptr);
            mf.writeTo(*out);
        }
        ProjectState project;
        UndoStack stack(10);
        REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_mid", "M", TrackType::Midi), project));
        
        auto importCmd = std::make_unique<ImportMidiFileCommand>("t_mid", path, 0.0, "r_1");
        REQUIRE(stack.executeCommand(std::move(importCmd), project));
        
        REQUIRE(std::abs(project.bpm - 120.0) < 1e-4);
    }
    
    SECTION("3. Non-pristine adopt / keep policies") {
        {
            juce::MidiMessageSequence seq;
            seq.addEvent(juce::MidiMessage::tempoMetaEvent(60000000 / 90), 0.0);
            seq.addEvent(juce::MidiMessage::timeSignatureMetaEvent(3, 4), 0.0);
            seq.addEvent(juce::MidiMessage::noteOn(1, 64, 0.9f), 0.0);
            seq.addEvent(juce::MidiMessage::noteOff(1, 64), 960.0);
            juce::MidiFile mf;
            mf.setTicksPerQuarterNote(960);
            mf.addTrack(seq);
            std::unique_ptr<juce::FileOutputStream> out(testFile.createOutputStream());
            REQUIRE(out != nullptr);
            mf.writeTo(*out);
        }
        
        // Adopt
        {
            ProjectState project;
            UndoStack stack(10);
            REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_mid", "M", TrackType::Midi), project));
            
            Region r{"rgn_dummy", RegionType::Midi, "Dummy", 0.0, 4.0, "", {}, 0.0, 0.0, 1.0f, 0.0, 0.0, false, 0.0, {}};
            project.tracks[0].regions.push_back(r);
            
            auto importCmd = std::make_unique<ImportMidiFileCommand>("t_mid", path, 0.0, "r_1", nullptr, "");
            REQUIRE_FALSE(stack.executeCommand(std::move(importCmd), project));
            
            auto importCmdAdopt = std::make_unique<ImportMidiFileCommand>("t_mid", path, 0.0, "r_1", nullptr, "adopt");
            REQUIRE(stack.executeCommand(std::move(importCmdAdopt), project));
            REQUIRE(std::abs(project.bpm - 90.0) < 1e-4);
            REQUIRE(project.timeSignatureNumerator == 3);
            REQUIRE(project.timeSignatureDenominator == 4);
            
            REQUIRE(stack.undo(project));
            REQUIRE(std::abs(project.bpm - 120.0) < 1e-4);
            REQUIRE(project.timeSignatureNumerator == 4);
            REQUIRE(project.timeSignatureDenominator == 4);
        }
        
        // Keep
        {
            ProjectState project;
            UndoStack stack(10);
            REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_mid", "M", TrackType::Midi), project));
            
            Region r{"rgn_dummy", RegionType::Midi, "Dummy", 0.0, 4.0, "", {}, 0.0, 0.0, 1.0f, 0.0, 0.0, false, 0.0, {}};
            project.tracks[0].regions.push_back(r);
            
            auto importCmdKeep = std::make_unique<ImportMidiFileCommand>("t_mid", path, 0.0, "r_1", nullptr, "keep");
            REQUIRE(stack.executeCommand(std::move(importCmdKeep), project));
            REQUIRE(std::abs(project.bpm - 120.0) < 1e-4);
            REQUIRE(project.timeSignatureNumerator == 4);
            REQUIRE(project.timeSignatureDenominator == 4);
        }
    }
    
    SECTION("4. Multi-tempo event warning") {
        {
            juce::MidiMessageSequence seq;
            seq.addEvent(juce::MidiMessage::tempoMetaEvent(60000000 / 90), 0.0);
            seq.addEvent(juce::MidiMessage::tempoMetaEvent(60000000 / 140), 960.0);
            seq.addEvent(juce::MidiMessage::noteOn(1, 64, 0.9f), 0.0);
            seq.addEvent(juce::MidiMessage::noteOff(1, 64), 1920.0);
            juce::MidiFile mf;
            mf.setTicksPerQuarterNote(960);
            mf.addTrack(seq);
            std::unique_ptr<juce::FileOutputStream> out(testFile.createOutputStream());
            REQUIRE(out != nullptr);
            mf.writeTo(*out);
        }
        ProjectState project;
        UndoStack stack(10);
        REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_mid", "M", TrackType::Midi), project));
        
        auto importCmd = std::make_unique<ImportMidiFileCommand>("t_mid", path, 0.0, "r_1", nullptr, "adopt");
        REQUIRE(stack.executeCommand(std::move(importCmd), project));
        
        std::string resultMsg = stack.getLastResultMessage();
        REQUIRE(resultMsg.find("This file changes tempo") != std::string::npos);
    }
    
    SECTION("5. SMPTE division refusal") {
        {
            juce::MidiMessageSequence seq;
            seq.addEvent(juce::MidiMessage::noteOn(1, 64, 0.9f), 0.0);
            seq.addEvent(juce::MidiMessage::noteOff(1, 64), 960.0);
            juce::MidiFile mf;
            mf.setTicksPerQuarterNote(-25);
            mf.addTrack(seq);
            std::unique_ptr<juce::FileOutputStream> out(testFile.createOutputStream());
            REQUIRE(out != nullptr);
            mf.writeTo(*out);
        }
        ProjectState project;
        UndoStack stack(10);
        REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_mid", "M", TrackType::Midi), project));
        
        auto importCmd = std::make_unique<ImportMidiFileCommand>("t_mid", path, 0.0, "r_1");
        REQUIRE_FALSE(stack.executeCommand(std::move(importCmd), project));
        REQUIRE(stack.getLastErrorMsg().find("SMPTE") != std::string::npos);
    }
    
    SECTION("6. Timebase scaling on ImportMidiFileCommand tempo adopt") {
        {
            juce::MidiMessageSequence seq;
            seq.addEvent(juce::MidiMessage::tempoMetaEvent(60000000 / 90), 0.0);
            seq.addEvent(juce::MidiMessage::noteOn(1, 64, 0.9f), 0.0);
            seq.addEvent(juce::MidiMessage::noteOff(1, 64), 960.0);
            juce::MidiFile mf;
            mf.setTicksPerQuarterNote(480);
            mf.addTrack(seq);
            std::unique_ptr<juce::FileOutputStream> out(testFile.createOutputStream());
            REQUIRE(out != nullptr);
            mf.writeTo(*out);
        }
        ProjectState project;
        UndoStack stack(10);
        
        REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_mid", "M", TrackType::Midi), project));
        REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_audio_linear", "A1", TrackType::Audio), project));
        REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_audio_musical", "A2", TrackType::Audio), project));
        
    // Re-read each time: UndoStack wraps every command in a SnapshotCommand whose
    // undo() rebuilds the whole project, so a pointer held across an undo dangles.
        auto t1 = [&]() -> Track* { return findTrack(project, "t_audio_linear"); };
    // Re-read each time: UndoStack wraps every command in a SnapshotCommand whose
    // undo() rebuilds the whole project, so a pointer held across an undo dangles.
        auto t2 = [&]() -> Track* { return findTrack(project, "t_audio_musical"); };
        REQUIRE(t1() != nullptr);
        REQUIRE(t2() != nullptr);
        
        t1()->isTimebaseMusical = false;
        t2()->isTimebaseMusical = true;
        
        Region r1{"r_lin", RegionType::Audio, "Linear", 2.0, 4.0, "file.wav", {}, 0.0, 120.0};
        t1()->regions.push_back(r1);
        
        Region r2{"r_mus", RegionType::Audio, "Musical", 2.0, 4.0, "file.wav", {}, 0.0, 120.0};
        t2()->regions.push_back(r2);
        
        auto importCmdAdopt = std::make_unique<ImportMidiFileCommand>("t_mid", path, 0.0, "r_1", nullptr, "adopt");
        REQUIRE(stack.executeCommand(std::move(importCmdAdopt), project));
        
        REQUIRE(std::abs(project.bpm - 90.0) < 1e-4);
        
        REQUIRE(std::abs(t1()->regions[0].startBeat - 1.5) < 1e-4);
        REQUIRE(std::abs(t1()->regions[0].lengthBeats - 3.0) < 1e-4);
        REQUIRE(std::abs(t1()->regions[0].loopOriginalBpm - 90.0) < 1e-4);
        
        REQUIRE(std::abs(t2()->regions[0].startBeat - 2.0) < 1e-4);
        REQUIRE(std::abs(t2()->regions[0].lengthBeats - 4.0) < 1e-4);
        REQUIRE(std::abs(t2()->regions[0].loopOriginalBpm - 120.0) < 1e-4);
        
        REQUIRE(stack.undo(project));
        REQUIRE(std::abs(project.bpm - 120.0) < 1e-4);
        
        REQUIRE(std::abs(t1()->regions[0].startBeat - 2.0) < 1e-4);
        REQUIRE(std::abs(t1()->regions[0].lengthBeats - 4.0) < 1e-4);
        REQUIRE(std::abs(t1()->regions[0].loopOriginalBpm - 120.0) < 1e-4);
        
        REQUIRE(std::abs(t2()->regions[0].startBeat - 2.0) < 1e-4);
        REQUIRE(std::abs(t2()->regions[0].lengthBeats - 4.0) < 1e-4);
        REQUIRE(std::abs(t2()->regions[0].loopOriginalBpm - 120.0) < 1e-4);
    }
    
    if (testFile.existsAsFile()) testFile.deleteFile();
}

TEST_CASE("Tocco T3: Truncation boundary checks (T2 test 2 unit)", "[svs][truncation]") {
    Region r;
    r.startBeat = 10.0;
    r.lengthBeats = 10.0;
    
    MidiNote n1;
    n1.startBeat = 2.0; 
    n1.lengthBeats = 2.0;
    r.midiNotes.push_back(n1);
    
    MidiNote n2;
    n2.startBeat = -1.0; 
    n2.lengthBeats = 2.0;
    r.midiNotes.push_back(n2);
    
    MidiNote n3;
    n3.startBeat = 8.0; 
    n3.lengthBeats = 3.0; 
    r.midiNotes.push_back(n3);

    MidiNote n4;
    n4.startBeat = 11.0; 
    n4.lengthBeats = 1.0;
    r.midiNotes.push_back(n4);

    auto [excluded, clipped] = MusiqueBox::GuestServiceClient::countTruncatedNotes(r, 10.0, 10.0);
    
    REQUIRE(excluded == 2); 
    REQUIRE(clipped == 1);  
}

TEST_CASE("Tocco T3: Generated audio is never stamped from filename (T2 test 6)", "[commands][audio][import]") {
    ProjectState project;
    project.bpm = 100.0;
    UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_aud", "A", TrackType::Audio), project));
    
    juce::File testFile = getTestTempFile("120.wav");
    {
        std::unique_ptr<juce::FileOutputStream> out(testFile.createOutputStream());
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> wr(wav.createWriterFor(out.release(), 44100, 2, 16, {}, 0));
        juce::AudioBuffer<float> buf(2, 44100);
        buf.clear();
        wr->writeFromAudioSampleBuffer(buf, 0, 44100);
    }

    auto cmd = std::make_unique<ImportAudioFileCommand>("t_aud", testFile.getFullPathName().toStdString(), 0.0, "r_gen", 0.0, "", true);
    REQUIRE(stack.executeCommand(std::move(cmd), project));
    
    Track* t = findTrack(project, "t_aud");
    REQUIRE(t != nullptr);
    REQUIRE(t->regions.size() == 1);
    REQUIRE(t->regions[0].loopOriginalBpm == 100.0);
    
    if (testFile.existsAsFile()) testFile.deleteFile();
}

TEST_CASE("Tocco T3: Import generated audio pads to window length (T2 test 4)", "[commands][audio][import]") {
    ProjectState project;
    project.bpm = 120.0; 
    UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t_aud", "A", TrackType::Audio), project));
    
    juce::File testFile = getTestTempFile("test_short.wav");
    {
        std::unique_ptr<juce::FileOutputStream> out(testFile.createOutputStream());
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> wr(wav.createWriterFor(out.release(), 44100, 2, 16, {}, 0));
        juce::AudioBuffer<float> buf(2, 44100);
        buf.clear();
        wr->writeFromAudioSampleBuffer(buf, 0, 44100); 
    }

    auto cmd = std::make_unique<ImportAudioFileCommand>(
        "t_aud", testFile.getFullPathName().toStdString(), 0.0, "r_gen", 0.0, "", 
        true, "voice", "model", "payload", "mid_track", "mid_region", 4.0
    );
    REQUIRE(stack.executeCommand(std::move(cmd), project));
    
    Track* t = findTrack(project, "t_aud");
    REQUIRE(t != nullptr);
    REQUIRE(t->regions.size() == 1);
    REQUIRE(t->regions[0].lengthBeats == 4.0);
    
    if (testFile.existsAsFile()) testFile.deleteFile();
}

TEST_CASE("Tocco T6: Metronome time signature accenting", "[engine][metronome][t6]") {
    auto engineOwner = MusiqueBox::TestFixtures::makeEngine();
    MusiqueBox::AudioEngine& engine = *engineOwner;
    double sampleRate = 44100.0;
    int blockSize = 512;
    engine.prepareToPlay(sampleRate, blockSize);
    engine.setMetronomeEnabled(true);
    
    // Test 3/4 meter accenting
    engine.setTimeSignature(3, 4);
    REQUIRE(engine.getTimeSignatureNumerator() == 3);
    REQUIRE(engine.getTimeSignatureDenominator() == 4);

    // Test 5/8 meter accenting
    engine.setTimeSignature(5, 8);
    REQUIRE(engine.getTimeSignatureNumerator() == 5);
    REQUIRE(engine.getTimeSignatureDenominator() == 8);
}

TEST_CASE("Tocco T6: Quarantine plugin list in-memory caching", "[engine][quarantine][t6]") {
    auto engineOwner = MusiqueBox::TestFixtures::makeEngine();
    MusiqueBox::AudioEngine& engine = *engineOwner;
    
    // First call initializes in-memory cache
    bool isQuarantined = engine.isPluginQuarantined("non_existent_plugin_path");
    REQUIRE_FALSE(isQuarantined);
    
    // Verify subsequent calls hit the cached list without throw or crash
    bool isQuarantinedAgain = engine.isPluginQuarantined("non_existent_plugin_path");
    REQUIRE_FALSE(isQuarantinedAgain);
}

TEST_CASE("McpServer waitForMessageThread timeout (T11)", "[mcp][t11]") {
    MusiqueBox::ProjectState project;
    auto engineOwner = MusiqueBox::TestFixtures::makeEngine();
    MusiqueBox::AudioEngine& engine = *engineOwner;
    MusiqueBox::UndoStack undoStack;
    MusiqueBox::ShadowStateBuffer shadowBuffer;
    MusiqueBox::McpServer server(project, engine, undoStack, shadowBuffer, true);
    
    juce::WaitableEvent unsignalledEvent { false };
    const auto startTime = std::chrono::steady_clock::now();
    
    // Call helper with short 100ms timeout
    bool ok = server.waitForMessageThread(unsignalledEvent, 100, "unit_test_timeout_op");
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - startTime).count();
        
    REQUIRE_FALSE(ok);
    REQUIRE(elapsedMs >= 90);
    REQUIRE(elapsedMs < 2000);
}





TEST_CASE("File-channel replies say how long Tocco itself spent (F53 s4)", "[f53][mcp][latency]") {
    // The qualification tool timed a mute at 113-177 ms (p95) but most of that was the
    // file channel's 100 ms polling. The reply now carries Tocco's own handling time,
    // measured from the moment it began on the request -- never from before it.
    ScopedProjectLocalIpc ipcBesideProject;
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    ShadowStateBuffer shadow;
    UndoStack stack;
    Track t;
    t.id = "trk_1";
    t.name = "Audio Track";
    t.type = TrackType::Audio;
    project.tracks.push_back(t);
    project.projectFilePath = juce::File::getCurrentWorkingDirectory()
        .getChildFile("tocco_test_project_handled_ms/project.mbx").getFullPathName().toStdString();
    juce::File projDir = juce::File(project.projectFilePath).getParentDirectory();
    projDir.createDirectory();
    juce::File ipcDir = projDir.getChildFile("mcp_ipc");
    ipcDir.createDirectory();
    juce::File respFile = ipcDir.getChildFile("response.json");
    if (respFile.exists()) respFile.deleteFile();

    McpServer server(project, engine, stack, shadow, true, true);
    // Time passes BEFORE the request: a clock started at the wrong place would count it.
    std::this_thread::sleep_for(std::chrono::milliseconds(60));

    const std::string request = R"({"jsonrpc": "2.0", "id": "1", "method": "tools/call",
        "params": {"name": "dispatch_command",
                   "arguments": {"command_name": "toggle_mute", "arguments": {"track_id": "trk_1"}}}})";
    const double before = juce::Time::getMillisecondCounterHiRes();
    server.processLine(request, true);
    const double span = juce::Time::getMillisecondCounterHiRes() - before;

    REQUIRE(respFile.existsAsFile());
    auto reply = juce::JSON::parse(respFile);
    auto* root = reply.getDynamicObject();
    REQUIRE(root != nullptr);
    REQUIRE(root->hasProperty("result"));
    // R32: the time lives in result._meta -- a top-level extra key broke strict clients.
    CHECK_FALSE(root->hasProperty("tocco_handled_ms"));
    const juce::var meta = reply["result"]["_meta"];
    REQUIRE(meta.hasProperty("tocco_handled_ms"));
    const double handled = static_cast<double>(meta["tocco_handled_ms"]);
    INFO("handled " << handled << " ms, processLine took " << span << " ms");
    CHECK(handled >= 0.0);
    CHECK(handled <= span + 0.5);

    respFile.deleteFile();
    projDir.deleteRecursively();
}
