/**
 * test_f43_sitting4_arrangement_variations.cpp
 * Tests Whole-Arrangement Variations (GenerateVariationCommand & AcceptVariationCommand),
 * non-mutating side-by-side state generation, F29 measurements, budget ceiling, and MCP tool.
 */
#include <catch2/catch_test_macros.hpp>
#include "state/CommandVocabulary.h"
#include "state/StateModels.h"
#include "state/UndoStack.h"
#include "agent/McpServer.h"

#include "TestFixtures.h"
#include <chrono>
#include <thread>

using namespace MusiqueBox;

TEST_CASE("F43 Sitting 4: GenerateVariationCommand leaves original ProjectState untouched", "[f43][f43_sitting4]") {
    ProjectState project;
    project.ostinatiProjectId = "orig_proj_1";
    project.bpm = 120.0;
    project.keyRoot = "C";
    project.keyScale = "major";

    Track t1;
    t1.id = "trk_1";
    t1.name = "Drums Track";
    Region r1;
    r1.id = "reg_1";
    r1.lengthBeats = 16.0;
    MidiNote n1;
    n1.id = "n_1";
    n1.pitch = 36;
    n1.velocity = 0.8f;
    r1.midiNotes.push_back(n1);
    t1.regions.push_back(r1);
    project.tracks.push_back(t1);

    // Save copy of original state before command
    ProjectState originalBefore = project;

    GenerateVariationCommand cmd("feel_shift", 0.50);
    bool ok = cmd.execute(project);

    REQUIRE(ok);
    const auto& res = cmd.getResult();
    REQUIRE(res.success);
    REQUIRE(res.serviceId == "generate_variation");
    REQUIRE(res.capabilityName == "whole_arrangement_variation");

    // Rule 25 Core Proof: Original ProjectState is byte/struct identical afterwards!
    REQUIRE(project.tracks.size() == originalBefore.tracks.size());
    REQUIRE(project.tracks[0].id == originalBefore.tracks[0].id);
    REQUIRE(project.tracks[0].name == originalBefore.tracks[0].name);
    REQUIRE(project.tracks[0].regions[0].midiNotes[0].velocity == originalBefore.tracks[0].regions[0].midiNotes[0].velocity);
    REQUIRE(project.bpm == originalBefore.bpm);
    REQUIRE(project.keyRoot == originalBefore.keyRoot);
}

TEST_CASE("F43 Sitting 4: Generated variation carries F29 measurements and service tags", "[f43][f43_sitting4]") {
    ProjectState project;
    project.bpm = 120.0;

    Track t1;
    t1.id = "trk_1";
    t1.name = "Synthesizer";
    Region r1;
    r1.id = "reg_1";
    r1.lengthBeats = 16.0;
    r1.midiNotes = { {"n1", 60, 0.0, 1.0, 0.7f}, {"n2", 64, 1.0, 1.0, 0.7f} };
    t1.regions.push_back(r1);
    project.tracks.push_back(t1);

    GenerateVariationCommand cmd("density_shift", 0.50);
    REQUIRE(cmd.execute(project));

    const auto& res = cmd.getResult();
    REQUIRE(res.measuredBpm > 0.0);
    REQUIRE(res.measuredDensityBeats > 0.0);

    // R23 sitting 2, rule 2. `REQUIRE(res.measuredLoudnessDb == -14.0f)` STOOD HERE
    // AND IS STRUCK AS FABRICATED. It asserted that the program had copied a literal
    // back out of itself: -14.0f was assigned unconditionally two lines under a
    // comment reading "F29 Measurements", and this line then confirmed the copy. It
    // could not be made to pass by measuring, because no measurement of a rendered
    // variation lands on exactly the streaming target to the bit. The spec's
    // instruction for that case is to strike it with a reason rather than edit it to
    // match whatever the code now returns.
    //
    // What replaces it is the contract the value actually has: the flag and the
    // number agree, and an unmeasured loudness is never reported as -14.0f. The
    // discriminating cases live in test_r23_sitting2_confidence_is_computed.cpp.
    if (res.loudnessMeasured) {
        REQUIRE(res.loudnessUnmeasuredReason.empty());
    } else {
        REQUIRE_FALSE(res.loudnessUnmeasuredReason.empty());
        REQUIRE(res.measuredLoudnessDb != -14.0f);
    }

    // This one survives, because it is now genuinely measured and genuinely 1.0:
    // density_shift changes velocities only, so every pitch class keeps its share of
    // the variation. The flag beside it is what makes the difference from the literal
    // it replaces - and a project with no pitched material now reports no ratio at
    // all, which is asserted in the R23 sitting 2 proof.
    REQUIRE(res.keyAgreementMeasured);
    REQUIRE(res.keyAgreementRatio == 1.0);
    REQUIRE(res.budgetCost > 0.0);
    REQUIRE(!res.variationId.empty());
    REQUIRE(res.variationProject.derivationType == "generate_variation");
}

TEST_CASE("F43 Sitting 4: Budget ceiling enforcement returns refusal", "[f43][f43_sitting4]") {
    ProjectState project;
    project.serviceBudget = 0; // Budget ceiling set to 0

    GenerateVariationCommand cmd("whole_arrangement", 0.50);
    bool ok = cmd.execute(project);

    REQUIRE_FALSE(ok);
    const auto& res = cmd.getResult();
    REQUIRE_FALSE(res.success);
    REQUIRE(res.refusalReason == "Budget ceiling exceeded");
}

TEST_CASE("F43 Sitting 4: AcceptVariationCommand adopts variation and undo restores original", "[f43][f43_sitting4]") {
    ProjectState project;
    project.bpm = 120.0;

    Track t1;
    t1.id = "trk_1";
    t1.name = "Acoustic Guitar";
    project.tracks.push_back(t1);

    GenerateVariationCommand genCmd("reinstrument", 0.50);
    REQUIRE(genCmd.execute(project));

    const auto& varRes = genCmd.getResult();
    UndoStack stack;
    auto acceptCmd = std::make_unique<AcceptVariationCommand>(varRes);

    REQUIRE(stack.executeCommand(std::move(acceptCmd), project));
    REQUIRE(project.derivationType == "generate_variation");

    // Undo restores original
    REQUIRE(stack.undo(project));
    REQUIRE(project.derivationType.empty());
}

TEST_CASE("F43 Sitting 4: MCP generate_variation tool execution", "[f43][f43_sitting4]") {
    // Headless production edits now share the message-thread owner with completions.
    // This in-process server needs that same owner; it has no application event loop.
    juce::ScopedJuceInitialiser_GUI gui;
    juce::MessageManager::getInstance()->setCurrentThreadAsMessageThread();
    REQUIRE(juce::MessageManager::getInstance()->isThisTheMessageThread());
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;
    ShadowStateBuffer shadow;
    McpServer server(project, engine, stack, shadow, true);
    LastVariation::clear();

    std::string req = R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"generate_variation","arguments":{"variation_type":"feel_shift","budget_max_cost":0.50}}})";
    server.processLine(req);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!LastVariation::exists() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));

    REQUIRE(LastVariation::exists());
    const auto offered = LastVariation::get();
    REQUIRE(offered.success);
    REQUIRE(offered.variationId.rfind("var_", 0) == 0);
    REQUIRE(offered.variationProject.bpm != project.bpm);
}





