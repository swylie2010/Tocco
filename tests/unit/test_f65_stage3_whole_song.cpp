/** F65 stage 3 -- a drummer for a whole song.
 *
 * Spec F65 stage 3: "Create verse/chorus/ending regions with different intensity,
 * audition two choices, convert or expose editable MIDI, save/reopen and export.
 * Check transitions for doubled/downbeat-missing hits and stuck cymbals ...
 * Missing kit, changed pack, stale follower source and cancellation have named
 * outcomes. Retain the exact kept MIDI even if an author later updates the generator."
 *
 * Expected values come from the song's shape: a chorus is louder than a verse,
 * the ending ends on a fill, a join between two parts is struck once.
 *
 * Cost: in-memory songs, two short offline renders.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <engine/OfflineRenderService.h>
#include <shadow/ShadowState.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>

using namespace MusiqueBox;

namespace {

/** Intro 2 bars, Verse 4, Chorus 4, Ending 2 -- and an empty drummer track. */
ProjectState songWithSections() {
    ProjectState song;
    song.bpm = 120;
    song.projectFilePath = juce::File::getCurrentWorkingDirectory().getChildFile("song.tocco").getFullPathName().toStdString();
    song.sections = {{"s1", "Intro", 0, 8}, {"s2", "Verse", 8, 16}, {"s3", "Chorus", 24, 16}, {"s4", "Ending", 40, 8}};
    Track drums; drums.id = "drums"; drums.name = "Drums"; drums.type = TrackType::Drummer;
    drummer_cmd::applyStyle(drums, "pop_rock");
    song.tracks = {drums};
    return song;
}

const Region* regionAt(const ProjectState& song, double start) {
    for (const auto& r : song.tracks[0].regions) if (std::abs(r.startBeat - start) < 1e-9) return &r;
    return nullptr;
}

double meanVelocity(const Region& r) {
    double sum = 0;
    for (const auto& n : r.midiNotes) sum += n.velocity;
    return sum / static_cast<double>(r.midiNotes.size());
}

Region regionWith(const std::string& id, double start, double length, std::vector<MidiNote> notes) {
    Region r; r.id = id; r.name = id; r.type = RegionType::Midi; r.startBeat = start; r.lengthBeats = length; r.midiNotes = std::move(notes);
    return r;
}

} // namespace

TEST_CASE("F65 s3: a part for every section -- the chorus louder than the verse, the intro softest", "[f65][f65_s3][rule25]") {
    ProjectState song = songWithSections();
    DrummerForSectionsCommand command(nullptr, "drums");
    REQUIRE(command.execute(song));
    REQUIRE(song.tracks[0].regions.size() == 4);
    const auto *intro = regionAt(song, 0), *verse = regionAt(song, 8), *chorus = regionAt(song, 24), *ending = regionAt(song, 40);
    REQUIRE((intro && verse && chorus && ending));
    CHECK(meanVelocity(*chorus) > meanVelocity(*verse) + 0.05);
    CHECK(meanVelocity(*verse) > meanVelocity(*intro));
    CHECK(chorus->midiNotes.front().startBeat == 0.0);
    // The song ends on a fill: toms in the ending's last two beats.
    CHECK(std::any_of(ending->midiNotes.begin(), ending->midiNotes.end(), [](const MidiNote& n) {
        return (n.pitch == 41 || n.pitch == 45 || n.pitch == 48) && n.startBeat >= 6.0; }));
    INFO(command.getResultMessage());
    CHECK(command.problems().empty());
    CHECK(command.getResultMessage().find("no doubled hits") != std::string::npos);
}

TEST_CASE("F65 s3: sections that already have drums are left exactly as they are", "[f65][f65_s3]") {
    ProjectState song = songWithSections();
    song.tracks[0].regions.push_back(regionWith("mine", 8, 16, {{"m1", 36, 0.0, 0.25, 0.5f}}));
    REQUIRE(DrummerForSectionsCommand(nullptr, "drums").execute(song));
    CHECK(song.tracks[0].regions.size() == 4);
    const auto* mine = regionAt(song, 8);
    REQUIRE(mine != nullptr);
    CHECK(mine->id == "mine");
    CHECK(mine->midiNotes.size() == 1);
    ProjectState none = songWithSections();
    none.sections.clear();
    DrummerForSectionsCommand refused(nullptr, "drums");
    CHECK_FALSE(refused.execute(none));
    CHECK(refused.getErrorMessage().find("no sections yet") != std::string::npos);
}

TEST_CASE("F65 s3: the join checker names each fault -- doubled, missing downbeat, hanging", "[f65][f65_s3][rule27]") {
    Track drums; drums.id = "drums"; drums.type = TrackType::Drummer;
    SECTION("clean joins say nothing") {
        drums.regions = {regionWith("a", 0, 4, {{"1", 36, 0.0, .25, .9f}, {"2", 38, 3.0, .25, .9f}}),
                         regionWith("b", 4, 4, {{"3", 36, 0.0, .25, .9f}})};
        CHECK(drummerTransitionProblems(drums).empty());
    }
    SECTION("the same drum struck twice across a join is a doubled hit") {
        drums.regions = {regionWith("a", 0, 4, {{"1", 36, 0.0, .25, .9f}, {"2", 49, 3.95, .05, .9f}}),
                         regionWith("b", 4, 4, {{"3", 49, 0.0, .25, .9f}})};
        const auto problems = drummerTransitionProblems(drums);
        REQUIRE(problems.size() == 1);
        CHECK(problems[0].kind == "doubled");
        CHECK(problems[0].songBeat == 4.0);
    }
    SECTION("a part whose first beat is silent has a missing downbeat") {
        drums.regions = {regionWith("a", 0, 4, {{"1", 38, 1.0, .25, .9f}})};
        const auto problems = drummerTransitionProblems(drums);
        REQUIRE(problems.size() == 1);
        CHECK(problems[0].kind == "missing_downbeat");
    }
    SECTION("a note running past its region's end is hanging") {
        drums.regions = {regionWith("a", 0, 4, {{"1", 36, 0.0, .25, .9f}, {"2", 49, 3.9, 1.0, .9f}})};
        const auto problems = drummerTransitionProblems(drums);
        REQUIRE(problems.size() == 1);
        CHECK(problems[0].kind == "hanging");
    }
}

TEST_CASE("F65 s3: every style's generated parts join cleanly at every loudness", "[f65][f65_s3]") {
    for (const auto& style : DrummerPatternEngine::getAvailableStyles()) {
        for (float loud : {0.2f, 0.9f}) {
            ProjectState song = songWithSections();
            drummer_cmd::applyStyle(song.tracks[0], style.id);
            song.tracks[0].drummerIntensity = loud;
            song.tracks[0].drummerFills = 1.0f;
            DrummerForSectionsCommand command(nullptr, "drums");
            REQUIRE(command.execute(song));
            INFO(style.id << " at " << loud << ": " << command.getResultMessage());
            CHECK(command.problems().empty());
        }
    }
}

TEST_CASE("F65 s3: a tweak to the chorus starts from the chorus's own direction", "[f65][f65_s3]") {
    ProjectState song = songWithSections();
    REQUIRE(DrummerForSectionsCommand(nullptr, "drums").execute(song));
    const auto chorusId = regionAt(song, 24)->id;
    DrummerDirectionChange busier; busier.complexity = 0.9f;
    REQUIRE(SetDrummerDirectionCommand(nullptr, "drums", busier, chorusId).execute(song));
    const auto& recipe = takeById(*regionAt(song, 24), regionAt(song, 24)->activeTakeId)->drummerRecipe;
    CHECK(recipe.intensity == Catch::Approx(0.8f));   // still the chorus's loudness
    CHECK(recipe.complexity == Catch::Approx(0.9f));
    CHECK(takeById(*regionAt(song, 8), regionAt(song, 8)->activeTakeId)->drummerRecipe.intensity == Catch::Approx(0.45f));
}

TEST_CASE("F65 s3: a style on another kit is refused while other parts use this one", "[f65][f65_s3]") {
    ProjectState song = songWithSections();
    REQUIRE(DrummerForSectionsCommand(nullptr, "drums").execute(song));
    DrummerDirectionChange congas; congas.style = "percussion";
    SetDrummerDirectionCommand command(nullptr, "drums", congas, regionAt(song, 24)->id);
    CHECK_FALSE(command.execute(song));
    CHECK(command.getErrorMessage().find("A track has one kit") != std::string::npos);
    CHECK(song.tracks[0].drummerStyle == "pop_rock");
}

namespace {
/** Every note on the track was written for the kit the track plays (notes with no
    recipe count as the track's own). The invariant the kit rule exists to keep. */
bool everyNoteFitsTheKit(const Track& track) {
    return !drummer_cmd::notesForAnotherKit(track, drummer_cmd::kitOfTrack(track), nullptr).has_value();
}
const std::string handKit() { return findDrumKit("hand")->sfzPath; }
const std::string acousticKit() { return findDrumKit("acoustic")->sfzPath; }
} // namespace

// Review of 5efcacc, finding 1: three routes wrote notes for one kit onto a track
// playing another. Each is driven here through the command the GUI or agent uses.
TEST_CASE("F65 s3 review: the agent's style-for-this-take on another kit is refused while other parts use this one", "[f65][f65_s3]") {
    ProjectState song = songWithSections();
    REQUIRE(DrummerForSectionsCommand(nullptr, "drums").execute(song));
    const auto before = song.tracks[0];
    GenerateDrummerPatternCommand command(nullptr, "drums", "", 48.0, 8.0);
    command.setStyleAndFollow("percussion", "");
    CHECK_FALSE(command.execute(song));
    CHECK(command.getErrorMessage().find("A track has one kit") != std::string::npos);
    CHECK(command.getErrorMessage().find("Acoustic kit") != std::string::npos);
    CHECK(song.tracks[0].regions.size() == before.regions.size());
    CHECK(song.tracks[0].sfzPath == acousticKit());
    CHECK(everyNoteFitsTheKit(song.tracks[0]));
}

TEST_CASE("F65 s3 review: on an empty track the agent's style-for-this-take moves the track to its kit", "[f65][f65_s3]") {
    ProjectState song = songWithSections();
    GenerateDrummerPatternCommand command(nullptr, "drums", "", 0.0, 8.0);
    command.setStyleAndFollow("percussion", "");
    REQUIRE(command.execute(song));
    CHECK(song.tracks[0].sfzPath == handKit());
    CHECK(song.tracks[0].patchTrimDb == findDrumKit("hand")->trimDb);
    CHECK(everyNoteFitsTheKit(song.tracks[0]));
    // Every note sits on a key the hand kit answers -- not one silent hit.
    const auto& keys = findDrumKit("hand")->keys;
    for (const auto& n : song.tracks[0].regions[0].midiNotes)
        CHECK(std::find(keys.begin(), keys.end(), n.pitch) != keys.end());
}

TEST_CASE("F65 s3 review: a take you can flip back to keeps its kit -- another kit in the same part is refused", "[f65][f65_s3]") {
    ProjectState song = songWithSections();
    REQUIRE(GenerateDrummerPatternCommand(nullptr, "drums", "", 0.0, 8.0).execute(song));
    const auto regionId = song.tracks[0].regions[0].id;
    DrummerDirectionChange another; another.seed = 7;   // "Another take": two acoustic takes to flip between
    REQUIRE(SetDrummerDirectionCommand(nullptr, "drums", another, regionId).execute(song));
    REQUIRE(song.tracks[0].regions[0].takes.size() == 2);
    DrummerDirectionChange congas; congas.style = "percussion";
    SetDrummerDirectionCommand command(nullptr, "drums", congas, regionId);
    CHECK_FALSE(command.execute(song));
    CHECK(command.getErrorMessage().find("flip back to") != std::string::npos);
    CHECK(song.tracks[0].drummerStyle == "pop_rock");
    CHECK(song.tracks[0].sfzPath == acousticKit());
    CHECK(everyNoteFitsTheKit(song.tracks[0]));
}

TEST_CASE("F65 s3 review: the only take, untouched, may change kit -- it is replaced, not left behind", "[f65][f65_s3]") {
    ProjectState song = songWithSections();
    REQUIRE(GenerateDrummerPatternCommand(nullptr, "drums", "", 0.0, 8.0).execute(song));
    const auto regionId = song.tracks[0].regions[0].id;
    DrummerDirectionChange congas; congas.style = "percussion";
    REQUIRE(SetDrummerDirectionCommand(nullptr, "drums", congas, regionId).execute(song));
    CHECK(song.tracks[0].sfzPath == handKit());
    CHECK(song.tracks[0].regions[0].takes.size() == 1);
    CHECK(everyNoteFitsTheKit(song.tracks[0]));
}

TEST_CASE("F65 s3 review: an older song's Latin drummer keeps its notes on the acoustic kit and is not re-written for another", "[f65][f65_s3]") {
    // A pre-F65 song: style mateo_latin (now "Hand percussion"), notes with no recipe,
    // no instrument saved. Load gives the acoustic kit (its old notes are kick 36,
    // snare 38 and shifted accessories -- the hand kit would silence the kick and snare).
    ProjectState old = songWithSections();
    old.tracks[0].drummerStyle = "mateo_latin";
    old.tracks[0].sfzPath.clear();
    old.tracks[0].regions = {regionWith("legacy", 0, 8, {{"n1", 36, 0, 0.25, 0.9f}, {"n2", 38, 1, 0.25, 0.8f}, {"n3", 67, 1.5, 0.25, 0.6f}})};
    const auto json = serializeProject(old, 0.0, false);
    ProjectState song;
    REQUIRE(deserializeProject(json, song));
    REQUIRE(song.tracks[0].sfzPath == acousticKit());
    DrummerDirectionChange louder; louder.intensity = 0.9f;
    SetDrummerDirectionCommand command(nullptr, "drums", louder, "legacy");
    CHECK_FALSE(command.execute(song));
    CHECK(command.getErrorMessage().find("Acoustic kit") != std::string::npos);
    CHECK(song.tracks[0].regions[0].midiNotes.size() == 3);
    CHECK(everyNoteFitsTheKit(song.tracks[0]));
}

TEST_CASE("F65 s3: audition two, keep one, save, reopen and export -- the kept notes exactly", "[f65][f65_s3]") {
    ProjectState song = songWithSections();
    UndoStack stack(30);
    REQUIRE(stack.executeCommand(std::make_unique<DrummerForSectionsCommand>(nullptr, "drums"), song));
    const auto chorusId = regionAt(song, 24)->id;
    const auto firstTake = regionAt(song, 24)->activeTakeId;
    DrummerDirectionChange another; another.seed = 99u;
    REQUIRE(stack.executeCommand(std::make_unique<SetDrummerDirectionCommand>(nullptr, "drums", another, chorusId), song));
    CHECK(regionAt(song, 24)->takes.size() == 2);                     // two choices
    REQUIRE(stack.executeCommand(std::make_unique<SelectTakeCommand>(chorusId, firstTake), song));
    REQUIRE(stack.executeCommand(std::make_unique<KeepDrummerTakeCommand>(chorusId), song));
    const auto kept = regionAt(song, 24)->midiNotes;
    ProjectState reopened;
    REQUIRE(deserializeProject(serializeProject(song, 0.0, false), reopened));
    const auto& again = regionAt(reopened, 24)->midiNotes;
    REQUIRE(again.size() == kept.size());
    for (size_t i = 0; i < kept.size(); ++i) {
        CHECK(again[i].pitch == kept[i].pitch);
        CHECK(again[i].startBeat == kept[i].startBeat);
        CHECK(again[i].velocity == kept[i].velocity);
    }
    OfflineRenderParams params; params.startBeat = 0; params.endBeat = 48; params.sampleRate = 44100;
    const auto exported = OfflineRenderService::renderToBuffer(reopened, params);
    REQUIRE(exported.success);
    CHECK(exported.instrumentWarnings.empty());
    CHECK(exported.buffer.getMagnitude(0, exported.buffer.getNumSamples()) > 0.05f);
}

TEST_CASE("F65 s3: a kept take outlives a newer generator or style -- notes unchanged, and said so", "[f65][f65_s3]") {
    ProjectState song = songWithSections();
    REQUIRE(DrummerForSectionsCommand(nullptr, "drums").execute(song));
    auto& verse = song.tracks[0].regions[1];
    for (auto& t : verse.takes) { t.drummerRecipe.generatorVersion = 0; t.drummerRecipe.styleVersion = 0; }
    const auto before = verse.midiNotes;
    ProjectState reopened;
    REQUIRE(deserializeProject(serializeProject(song, 0.0, false), reopened));
    const auto& region = reopened.tracks[0].regions[1];
    REQUIRE(region.midiNotes.size() == before.size());
    for (size_t i = 0; i < before.size(); ++i) CHECK(region.midiNotes[i].startBeat == before[i].startBeat);
    CHECK(olderMakerNote(*takeById(region, region.activeTakeId)).find("older version") != std::string::npos);
    CHECK(olderMakerNote(*takeById(*regionAt(reopened, 24), regionAt(reopened, 24)->activeTakeId)).empty());
}

TEST_CASE("F65 s3: a missing kit is heard as silence and named, never as another sound", "[f65][f65_s3]") {
    ProjectState song = songWithSections();
    REQUIRE(DrummerForSectionsCommand(nullptr, "drums").execute(song));
    song.tracks[0].sfzPath = "assets/sounds/zz_no_such_kit/Gone.sfz";
    OfflineRenderParams params; params.startBeat = 0; params.endBeat = 8; params.sampleRate = 44100;
    const auto rendered = OfflineRenderService::renderToBuffer(song, params);
    REQUIRE(rendered.success);
    CHECK(rendered.buffer.getMagnitude(0, rendered.buffer.getNumSamples()) == 0.0f);
    REQUIRE(rendered.instrumentWarnings.size() == 1);
    CHECK(rendered.instrumentWarnings[0].find("Gone.sfz") != std::string::npos);
}
