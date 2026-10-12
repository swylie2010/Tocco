/** F59 stage 1: organising tracks never loses the region selection.
 * Fixture: three MIDI tracks, two selected regions on different tracks.
 * Expected (hand-written): after reorder, recolour, rename and a lock the same
 * two region ids are still selected, in the same order.
 */
#include <catch2/catch_test_macros.hpp>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>

using namespace MusiqueBox;

TEST_CASE("F59 s1: track reorder, colour and name keep the selection", "[f59s1][selection]") {
    ProjectState song;
    for (const char* id : {"t1", "t2", "t3"}) {
        Track track; track.id = id; track.name = id; track.type = TrackType::Midi;
        Region region; region.id = std::string(id) + "_r"; region.type = RegionType::Midi;
        track.regions.push_back(region);
        song.tracks.push_back(track);
    }
    UndoStack stack;
    SelectionState selection;
    selection.selectedRegionIds = {"t1_r", "t3_r"};
    selection.selectedTrackIds = {"t1", "t3"};
    REQUIRE(stack.executeCommand(std::make_unique<SetSelectionCommand>(selection), song));

    REQUIRE(stack.executeCommand(std::make_unique<ReorderTrackCommand>("t3", 0), song));
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackColorCommand>("t1", "#ff8844"), song));
    REQUIRE(stack.executeCommand(std::make_unique<RenameTrackCommand>("t2", "Bass"), song));
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackEditLockCommand>("t2", true), song));

    REQUIRE(song.tracks.front().id == "t3");
    CHECK(song.selection.selectedRegionIds == std::vector<std::string>{"t1_r", "t3_r"});
    CHECK(song.selection.selectedTrackIds == std::vector<std::string>{"t1", "t3"});
}
