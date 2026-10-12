/**
 * test_f40_sitting2_undo_session.cpp
 *
 * Rule 25 Catch2 proof suite for Milestone F40 Sitting 2:
 * - Undo stack persistence across process restarts
 * - Multi-step undo rollback restoring exact initial state
 * - Audio asset GC protection for files referenced in persisted undo history
 * - Schema version validation with loud refusal
 */
#include <catch2/catch_test_macros.hpp>
#include <state/UndoStack.h>
#include <state/CommandVocabulary.h>
#include <state/StateModels.h>
#include <state/PathUtils.h>
#include <state/SessionState.h>
#include <engine/OfflineRenderService.h>
#include <shadow/ShadowState.h>
#include <juce_core/juce_core.h>
#include <juce_audio_formats/juce_audio_formats.h>

using namespace MusiqueBox;

static void createMinimalWavFile(const std::string& filePath) {
    juce::File file(filePath);
    file.getParentDirectory().createDirectory();
    juce::WavAudioFormat format;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        format.createWriterFor(new juce::FileOutputStream(file), 44100.0, 1, 16, {}, 0));
    if (writer) {
        juce::AudioBuffer<float> buffer(1, 44100);
        buffer.clear();
        writer->writeFromAudioSampleBuffer(buffer, 0, 44100);
    }
}

TEST_CASE("F40 Sitting 2: Undo Stack persistence and GC protection", "[f40] [f40_sitting2] [undostack]") {
    std::string tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                              .getChildFile("tocco_f40_s2_tests_" + std::to_string(juce::Random::getSystemRandom().nextInt()))
                              .getFullPathName().toStdString();
    juce::File(tempDir).createDirectory();

    std::string undoFilePath = tempDir + "/test_undo.undo.json";

    SECTION("Make 3 edits, save undo stack, reload, undo 3 times, verify exact initial state") {
        ProjectState project;
        project.bpm = 120.0;
        project.nextTrackId = 1;
        project.nextRegionId = 1;

        UndoStack stack;

        // Edit 1: Add track
        REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_1", "Vocal Track", TrackType::Audio), project));
        // Edit 2: Rename track
        REQUIRE(stack.executeCommand(std::make_unique<RenameTrackCommand>("trk_1", "Lead Vocal"), project));
        // Edit 3: Set volume
        REQUIRE(stack.executeCommand(std::make_unique<SetVolumeCommand>("trk_1", -3.5f), project));

        REQUIRE(project.tracks.size() == 1);
        REQUIRE(project.tracks[0].name == "Lead Vocal");
        REQUIRE(project.tracks[0].volumeDb == -3.5f);

        // Save undo stack to file
        REQUIRE(stack.saveToFile(undoFilePath, project));

        // Restore in a fresh UndoStack & ProjectState
        UndoStack restoredStack;
        ProjectState restoredProject = project; // Active project state
        std::string loadErr;
        REQUIRE(restoredStack.loadFromFile(undoFilePath, restoredProject, loadErr));
        REQUIRE(loadErr.empty());
        REQUIRE(restoredStack.canUndo());

        // Undo 3 times
        REQUIRE(restoredStack.undo(restoredProject)); // Undo SetVolume
        REQUIRE(restoredProject.tracks[0].volumeDb == 0.0f);

        REQUIRE(restoredStack.undo(restoredProject)); // Undo RenameTrack
        REQUIRE(restoredProject.tracks[0].name == "Vocal Track");

        REQUIRE(restoredStack.undo(restoredProject)); // Undo AddTrack
        REQUIRE(restoredProject.tracks.empty());

        // Verify restored project matches exact initial state
        REQUIRE(restoredProject.tracks.empty());
        REQUIRE(restoredProject.bpm == 120.0);
    }

    SECTION("Persisted undo stack protects referenced WAV files from GC sweep") {
        std::string realWavPath = tempDir + "/protected_take.wav";
        createMinimalWavFile(realWavPath);
        REQUIRE(juce::File(realWavPath).existsAsFile());

        ProjectState project;
        project.projectFilePath = juce::File(tempDir).getChildFile("f40_s2.tocco").getFullPathName().toStdString();
        UndoStack stack;

        // Add track and audio region referencing a real WAV file
        REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("trk_1", "Audio Track", TrackType::Audio), project));
        REQUIRE(stack.executeCommand(std::make_unique<ImportAudioFileCommand>("trk_1", realWavPath, 0.0, "reg_1"), project));

        // Now remove the region so it's no longer in the active ProjectState
        REQUIRE(stack.executeCommand(std::make_unique<DeleteRegionCommand>("reg_1"), project));

        REQUIRE(project.tracks[0].regions.empty());

        // Save and reload undo stack
        REQUIRE(stack.saveToFile(undoFilePath, project));
        UndoStack restoredStack;
        std::string err;
        REQUIRE(restoredStack.loadFromFile(undoFilePath, project, err));

        // Collect referenced files from restored undo stack
        std::vector<std::string> outFiles;
        restoredStack.collectReferencedFiles(outFiles, project);

        // R22 s1: the file is already inside the project folder, so ingest
        // references it where it lies rather than making a second copy -- and
        // what collectReferencedFiles reports is the RESOLVED path, because a
        // relative reference cannot be compared with a file on disk. The property
        // under test is unchanged: a file only an undo entry still references is
        // named, so the GC sweep will not collect it.
        const std::string protectedPath = juce::File(juce::String(realWavPath)).getFullPathName().toStdString();

        bool foundProtectedWav = false;
        for (const auto& f : outFiles) {
            if (f == protectedPath) {
                foundProtectedWav = true;
                break;
            }
        }
        REQUIRE(foundProtectedWav);
    }

    SECTION("Loud refusal on unsupported undo schema version") {
        auto* root = new juce::DynamicObject();
        root->setProperty("schema_version", 999);
        root->setProperty("undo_history", juce::Array<juce::var>());
        root->setProperty("redo_history", juce::Array<juce::var>());

        juce::File badVersionFile(tempDir + "/bad_undo.undo.json");
        badVersionFile.replaceWithText(juce::JSON::toString(juce::var(root)));

        UndoStack stack;
        ProjectState proj;
        std::string loadErr;
        bool result = stack.loadFromFile(badVersionFile.getFullPathName().toStdString(), proj, loadErr);
        REQUIRE_FALSE(result);
        REQUIRE(loadErr.find("cannot resume: unsupported schema version 999") != std::string::npos);
    }

    SECTION("Recent projects list filters templates, marks missing files, and allows relinking") {
        std::string p1Path = tempDir + "/proj_one.tocco.json";
        std::string p2Path = tempDir + "/proj_two_moved.tocco.json";
        std::string p3Path = tempDir + "/proj_three.tocco.json";
        std::string templatePath = tempDir + "/assets/templates/pop_demo.json";

        juce::File(p1Path).replaceWithText("{}");
        juce::File(p3Path).replaceWithText("{}");
        juce::File(templatePath).getParentDirectory().createDirectory();
        juce::File(templatePath).replaceWithText("{}");

        REQUIRE(juce::File(p1Path).existsAsFile());
        REQUIRE_FALSE(juce::File(p2Path).existsAsFile());
        REQUIRE(juce::File(p3Path).existsAsFile());

        REQUIRE(isTemplateProjectPath(templatePath));
        REQUIRE(isTemplateProjectPath("assets/templates/electronic.json"));
        REQUIRE_FALSE(isTemplateProjectPath(p1Path));

        REQUIRE(recentProjectDisplayName(p1Path) == p1Path);
        std::string p2Display = recentProjectDisplayName(p2Path);
        REQUIRE(p2Display.find("Missing") != std::string::npos);
        REQUIRE(recentProjectPathFromDisplay(p2Display) == p2Path);

        juce::File recentFile = juce::File(tempDir).getChildFile("recent_projects.txt");
        juce::StringArray listLines;
        listLines.add(p1Path);
        listLines.add(p2Path);
        listLines.add(p3Path);
        listLines.add(templatePath);
        recentFile.getParentDirectory().createDirectory();
        REQUIRE(recentFile.replaceWithText(listLines.joinIntoString("\n")));

        juce::StringArray loadedRecent;
        juce::StringArray rawLines;
        recentFile.readLines(rawLines);
        for (auto& line : rawLines) {
            if (line.isNotEmpty() && !isTemplateProjectPath(line.toStdString())) {
                loadedRecent.add(recentProjectDisplayName(line.toStdString()));
            }
        }

        REQUIRE(loadedRecent.size() == 3);
        bool hasTemplate = false;
        for (const auto& item : loadedRecent) {
            if (item.toStdString().find("templates") != std::string::npos) {
                hasTemplate = true;
            }
        }
        REQUIRE_FALSE(hasTemplate);

        REQUIRE(loadedRecent[1].toStdString().find("Missing") != std::string::npos);
        REQUIRE(recentProjectPathFromDisplay(loadedRecent[1].toStdString()) == p2Path);
    }

    SECTION("Last session state saves playhead, zoom, scroll, layout and restores expected values") {
        SessionState originalState;
        originalState.projectPath = tempDir + "/my_session_song.tocco.json";
        originalState.playheadBeat = 24.5;
        originalState.pixelsPerBeat = 42.0f;
        originalState.scrollX = 250.0f;
        originalState.activeTrackId = "trk_lead";
        originalState.loopBrowserVisible = false;
        originalState.mixerVisible = true;
        originalState.listenVisible = true;
        originalState.tempoLaneVisible = true;

        juce::File sessionFile(tempDir + "/test_session.json");
        std::string err;
        REQUIRE(saveSessionStateFile(sessionFile, originalState, err));
        REQUIRE(err.empty());
        REQUIRE(sessionFile.existsAsFile());

        SessionState restoredState;
        REQUIRE(loadSessionStateFile(sessionFile, restoredState, err));
        REQUIRE(err.empty());

        REQUIRE(restoredState.projectPath == tempDir + "/my_session_song.tocco.json");
        REQUIRE(restoredState.playheadBeat == 24.5);
        REQUIRE(restoredState.pixelsPerBeat == 42.0f);
        REQUIRE(restoredState.scrollX == 250.0f);
        REQUIRE(restoredState.activeTrackId == "trk_lead");
        REQUIRE_FALSE(restoredState.loopBrowserVisible);
        REQUIRE(restoredState.mixerVisible);
        REQUIRE(restoredState.listenVisible);
        REQUIRE(restoredState.tempoLaneVisible);
    }

    SECTION("Cancelled or interrupted render leaves no partial artefact at destination path") {
        std::string destRenderPath = tempDir + "/interrupted_render.wav";
        REQUIRE_FALSE(juce::File(destRenderPath).existsAsFile());

        ProjectState project;
        project.bpm = 120.0;
        Track trk;
        trk.id = "trk_1";
        trk.name = "Track 1";
        project.tracks.push_back(trk);

        OfflineRenderParams params;
        params.startBeat = 0.0;
        params.endBeat = 16.0;
        params.sampleRate = 44100;
        params.isCancelled = []() { return true; };

        OfflineRenderResult res = OfflineRenderService::renderToFile(project, params, destRenderPath);
        REQUIRE_FALSE(res.success);
        REQUIRE(res.errorMessage.find("cancelled") != std::string::npos);

        REQUIRE_FALSE(juce::File(destRenderPath).existsAsFile());
    }

    juce::File(tempDir).deleteRecursively();
}
