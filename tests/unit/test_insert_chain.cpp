#include <catch2/catch_test_macros.hpp>
#include <engine/AudioEngine.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <state/StateModels.h>
#include <cstdio>

#include "TestFixtures.h"

TEST_CASE("Insert Chain - Multi-insert and Reopen Round-trip (§2.2)", "[inserts][chain]") {
    auto engineOwner = MusiqueBox::TestFixtures::makeEngine();
    MusiqueBox::AudioEngine& engine = *engineOwner;
    MusiqueBox::ProjectState project;
    MusiqueBox::UndoStack undoStack;

    // Create a track
    MusiqueBox::Track track;
    track.id = "track_1";
    track.name = "Audio 1";
    track.type = MusiqueBox::TrackType::Audio;
    project.tracks.push_back(track);

    // 1. Add EQ insert
    MusiqueBox::InsertEffect eq{"fx_1", MusiqueBox::EffectType::EQ, {{"hp_freq", 100.0f}}};
    REQUIRE(undoStack.executeCommand(std::make_unique<MusiqueBox::AddInsertEffectCommand>(engine, "track_1", eq), project));

    // 2. Add Compressor insert
    MusiqueBox::InsertEffect comp{"fx_2", MusiqueBox::EffectType::Compressor, {{"threshold", -18.0f}}};
    REQUIRE(undoStack.executeCommand(std::make_unique<MusiqueBox::AddInsertEffectCommand>(engine, "track_1", comp), project));

    // 3. Add Reverb insert
    MusiqueBox::InsertEffect verb{"fx_3", MusiqueBox::EffectType::Reverb, {{"room_size", 0.8f}}};
    REQUIRE(undoStack.executeCommand(std::make_unique<MusiqueBox::AddInsertEffectCommand>(engine, "track_1", verb), project));

    REQUIRE(project.tracks[0].inserts.size() == 3);
    REQUIRE(project.tracks[0].inserts[0].type == MusiqueBox::EffectType::EQ);
    REQUIRE(project.tracks[0].inserts[1].type == MusiqueBox::EffectType::Compressor);
    REQUIRE(project.tracks[0].inserts[2].type == MusiqueBox::EffectType::Reverb);

    // 4. Toggle bypass on slot 1 (Compressor)
    REQUIRE(undoStack.executeCommand(std::make_unique<MusiqueBox::SetInsertEffectParameterCommand>(
        engine, "track_1", "fx_2", "bypassed", 1.0f
    ), project));

    REQUIRE(project.tracks[0].inserts[1].parameters["bypassed"] == 1.0f);

    // 5. Test Save -> Reopen round-trip
    std::string testPath = "test_insert_chain_project.json";
    REQUIRE(undoStack.executeCommand(std::make_unique<MusiqueBox::SaveProjectCommand>(testPath, &undoStack), project));

    MusiqueBox::ProjectState loadedProject;
    REQUIRE(undoStack.executeCommand(std::make_unique<MusiqueBox::LoadProjectCommand>(testPath, &engine), loadedProject));

    REQUIRE(loadedProject.tracks.size() == 1);
    const auto& loadedInserts = loadedProject.tracks[0].inserts;
    REQUIRE(loadedInserts.size() == 3);
    REQUIRE(loadedInserts[0].type == MusiqueBox::EffectType::EQ);
    REQUIRE(loadedInserts[1].type == MusiqueBox::EffectType::Compressor);
    REQUIRE(loadedInserts[1].parameters.at("bypassed") == 1.0f);
    REQUIRE(loadedInserts[2].type == MusiqueBox::EffectType::Reverb);

    // 6. Test Undo/Redo on remove
    REQUIRE(undoStack.executeCommand(std::make_unique<MusiqueBox::RemoveInsertEffectCommand>(engine, "track_1", "fx_2"), project));
    REQUIRE(project.tracks[0].inserts.size() == 2);

    REQUIRE(undoStack.undo(project));
    REQUIRE(project.tracks[0].inserts.size() == 3);

    // Cleanup
    std::remove(testPath.c_str());
}
