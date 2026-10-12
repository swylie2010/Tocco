/** F59 stage 3: recovery. Expected results are hand-written:
 *  - a song saved halfway through an arrangement session reopens with every
 *    committed edit (here: a section moved before another) and nothing else;
 *  - a job that finishes late, after its region was deleted, cannot put the
 *    region back (Regenerate and Tune Take both refuse by name);
 *  - ids from another song are refused by name and change nothing.
 * Resource cost: one small .tocco file in a temporary folder; no audio.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <shadow/ShadowState.h>
#include <state/CommandVocabulary.h>
#include <state/SectionCommands.h>
#include <state/UndoStack.h>

using namespace MusiqueBox;
using Catch::Approx;

namespace {
struct TempFolder {
    TempFolder() : root(juce::File::getSpecialLocation(juce::File::tempDirectory)
                            .getChildFile("ToccoTest_F59s3_" + juce::Uuid().toString())) { REQUIRE(root.createDirectory()); }
    ~TempFolder() { root.deleteRecursively(); }
    juce::File root;
};

/** Two 4-beat sections, each with one MIDI region whose single note names it. */
ProjectState twoSections() {
    ProjectState song;
    Track keys; keys.id = "keys"; keys.name = "Keys"; keys.type = TrackType::Midi;
    for (const auto& [name, start, pitch] : {std::tuple{"Verse", 0.0, 60}, std::tuple{"Chorus", 4.0, 67}}) {
        song.sections.push_back({std::string("sec_") + name, name, start, 4.0});
        Region r; r.id = std::string("rgn_") + name; r.type = RegionType::Midi; r.startBeat = start; r.lengthBeats = 4.0;
        MidiNote n; n.id = std::string("n_") + name; n.pitch = pitch; r.midiNotes.push_back(n);
        keys.regions.push_back(r);
    }
    song.tracks.push_back(keys);
    return song;
}

std::string snapshot(const ProjectState& song) { return serializeProject(song, 0.0, false); }
} // namespace

TEST_CASE("F59 s3: a song saved mid-session reopens with its committed section move", "[f59s3][recovery]") {
    TempFolder temp;
    auto song = twoSections();
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<ReorderSectionCommand>("sec_Chorus", "sec_Verse", CrossingPolicy::Refuse), song));
    const auto path = temp.root.getChildFile("half_done.tocco").getFullPathName().toStdString();
    SaveProjectCommand save(path, &stack);
    REQUIRE(save.execute(song));

    ProjectState reopened;
    LoadProjectCommand load(path);
    REQUIRE(load.execute(reopened));
    REQUIRE(reopened.sections.size() == 2);
    CHECK(reopened.sections[0].id == "sec_Chorus");
    CHECK(reopened.sections[0].startBeat == Approx(0.0));
    CHECK(findRegion(reopened, "rgn_Chorus").second->startBeat == Approx(0.0));
    CHECK(findRegion(reopened, "rgn_Verse").second->startBeat == Approx(4.0));
}

TEST_CASE("F59 s3: a late job result cannot reinstall a deleted region", "[f59s3][recovery]") {
    auto song = twoSections();
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<DeleteRegionsCommand>(std::vector<std::string>{"rgn_Verse"}), song));
    const auto afterDelete = snapshot(song);

    REQUIRE_FALSE(stack.executeCommand(std::make_unique<RegenerateVocalTakeCommand>(
        "rgn_Verse", "late_result.wav", 0.0, 0.0, "voice", "model", "{}", 0.0, 4.0), song));
    CHECK(stack.getLastErrorMsg().find("rgn_Verse") != std::string::npos);
    REQUIRE_FALSE(stack.executeCommand(std::make_unique<TuneTakeCommand>("rgn_Verse", "take", 80.0f), song));
    CHECK(stack.getLastErrorMsg().find("rgn_Verse") != std::string::npos);

    CHECK(findRegion(song, "rgn_Verse").second == nullptr);
    CHECK(snapshot(song) == afterDelete);
}

TEST_CASE("F59 s3: ids from another song are refused by name and change nothing", "[f59s3][recovery]") {
    auto song = twoSections();
    UndoStack stack;
    const auto before = snapshot(song);
    auto refused = [&](std::unique_ptr<Command> c, const std::string& id) {
        REQUIRE_FALSE(stack.executeCommand(std::move(c), song));
        CHECK(stack.getLastErrorMsg().find(id) != std::string::npos);
    };
    refused(std::make_unique<SplitRegionCommand>("rgn_from_other_song", 2.0), "rgn_from_other_song");
    refused(std::make_unique<JoinRegionsCommand>("keys", "rgn_Verse", "rgn_from_other_song"), "rgn_from_other_song");
    refused(std::make_unique<StretchRegionCommand>("rgn_from_other_song", 0.0, 8.0), "rgn_from_other_song");
    refused(std::make_unique<ReorderSectionCommand>("sec_from_other_song", "", CrossingPolicy::Refuse), "sec_from_other_song");
    refused(std::make_unique<InsertSectionCopyCommand>("sec_from_other_song", CrossingPolicy::Refuse), "sec_from_other_song");
    refused(std::make_unique<SetTrackEditLockCommand>("trk_from_other_song", true), "trk_from_other_song");
    CHECK(snapshot(song) == before);
}
