#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <shadow/ShadowState.h>
#include <engine/AudioEngine.h>

using namespace Catch::Matchers;
using namespace MusiqueBox;

TEST_CASE("F21 Sitting 1: ReorderTrackCommand by track ID", "[f21][reorder]") {
    ProjectState project;
    
    Track t1; t1.id = "id_vocal"; t1.name = "Vocal";
    Track t2; t2.id = "id_bass"; t2.name = "Bass";
    Track t3; t3.id = "id_drums"; t3.name = "Drums";
    
    project.tracks = { t1, t2, t3 };

    // Reorder "id_drums" (index 2) to position 0
    ReorderTrackCommand cmd("id_drums", 0);
    REQUIRE(cmd.execute(project));

    REQUIRE(project.tracks.size() == 3);
    REQUIRE(project.tracks[0].id == "id_drums");
    REQUIRE(project.tracks[1].id == "id_vocal");
    REQUIRE(project.tracks[2].id == "id_bass");

    // Undo should restore original order: [id_vocal, id_bass, id_drums]
    REQUIRE(cmd.undo(project));
    REQUIRE(project.tracks[0].id == "id_vocal");
    REQUIRE(project.tracks[1].id == "id_bass");
    REQUIRE(project.tracks[2].id == "id_drums");
}

TEST_CASE("F21 Sitting 1: Target Track ID capture stability", "[f21][menu_capture]") {
    ProjectState project;
    
    Track t1; t1.id = "t_vox"; t1.name = "Vocal";
    Track t2; t2.id = "t_bass"; t2.name = "Bass";
    Track t3; t3.id = "t_syn"; t3.name = "Synth";

    Region r1; r1.id = "r_vox_1"; r1.startBeat = 0.0; r1.lengthBeats = 4.0;
    t1.regions.push_back(r1);

    project.tracks = { t1, t2, t3 };

    // Simulate menu creation capturing destination track IDs
    std::vector<std::string> moveTargetTrackIds = { "t_bass", "t_syn" };

    // Reorder tracks after menu creation so Bass is at index 2 and Synth is at index 1
    ReorderTrackCommand reorder("t_syn", 1);
    REQUIRE(reorder.execute(project));
    REQUIRE(project.tracks[1].id == "t_syn");
    REQUIRE(project.tracks[2].id == "t_bass");

    // Clicking menu option 0 (which was Bass at creation time)
    std::string capturedBassId = moveTargetTrackIds[0];
    REQUIRE(capturedBassId == "t_bass");

    MoveRegionCommand moveCmd(r1.id, capturedBassId, r1.startBeat);
    REQUIRE(moveCmd.execute(project));

    // Assert region landed on Bass, not Synth (which now sits at index 1)
    Track* bassTrack = findTrack(project, "t_bass");
    REQUIRE(bassTrack != nullptr);
    REQUIRE(bassTrack->regions.size() == 1);
    REQUIRE(bassTrack->regions[0].id == "r_vox_1");
}

TEST_CASE("F21 Sitting 2: Complete 4-Track Reorder and Round-Trip Serialization", "[f21][reorder_full]") {
    ProjectState project;

    Track tA; tA.id = "A"; tA.name = "Track A";
    Track tB; tB.id = "B"; tB.name = "Track B";
    Track tC; tC.id = "C"; tC.name = "Track C";
    Track tD; tD.id = "D"; tD.name = "Track D";

    project.tracks = { tA, tB, tC, tD };

    // Move D (index 3) to position 0
    ReorderTrackCommand moveD("D", 0);
    REQUIRE(moveD.execute(project));

    REQUIRE(project.tracks.size() == 4);
    REQUIRE(project.tracks[0].id == "D");
    REQUIRE(project.tracks[1].id == "A");
    REQUIRE(project.tracks[2].id == "B");
    REQUIRE(project.tracks[3].id == "C");

    // Save project to JSON
    std::string jsonStr = serializeProject(project, 0.0, false);

    // Load from JSON into fresh state
    ProjectState loadedProject;
    REQUIRE(deserializeProject(jsonStr, loadedProject));

    REQUIRE(loadedProject.tracks.size() == 4);
    REQUIRE(loadedProject.tracks[0].id == "D");
    REQUIRE(loadedProject.tracks[1].id == "A");
    REQUIRE(loadedProject.tracks[2].id == "B");
    REQUIRE(loadedProject.tracks[3].id == "C");

    // Undo restore
    REQUIRE(moveD.undo(project));
    REQUIRE(project.tracks[0].id == "A");
    REQUIRE(project.tracks[1].id == "B");
    REQUIRE(project.tracks[2].id == "C");
    REQUIRE(project.tracks[3].id == "D");
}

TEST_CASE("F21 Sitting 2: Edge Cases (Self-Reorder & Out-of-Bounds)", "[f21][edge_cases]") {
    ProjectState project;

    Track t1; t1.id = "t1"; t1.name = "Track 1";
    Track t2; t2.id = "t2"; t2.name = "Track 2";

    project.tracks = { t1, t2 };

    // Reorder same index (0 -> 0) is no-op true
    ReorderTrackCommand selfCmd("t1", 0);
    REQUIRE(selfCmd.execute(project));
    REQUIRE(project.tracks[0].id == "t1");
    REQUIRE(project.tracks[1].id == "t2");

    // Out of bounds target index fails cleanly
    ReorderTrackCommand invalidCmd("t1", 99);
    REQUIRE_FALSE(invalidCmd.execute(project));
    REQUIRE(project.tracks[0].id == "t1");
    REQUIRE(project.tracks[1].id == "t2");

    // Nonexistent track ID fails cleanly
    ReorderTrackCommand missingCmd("ghost_id", 0);
    REQUIRE_FALSE(missingCmd.execute(project));
}
