/** F65 stage 1 -- a drummer you can direct, and hear doing what was asked.
 *
 * WHY (scouted 2026-10-14, F65 plan section 1): until F65 a drummer track never
 * played a drum. The engine replaced its recorded kit with a pitched hum at each
 * note's frequency (the kick was a 65 Hz tone), the "kit" choice shifted pitches
 * so the jazz drummer's hi-hat played toms, and every slider move re-generated
 * every region and wiped hand edits. Spec F65 stage 1: styles with audible
 * consequences, kit mappings that resolve to actual sounds, regeneration of only
 * the intended region, manual edits that survive.
 *
 * Expected values come from the music, not from the generator's arithmetic:
 * the backbeat is beats 2 and 4 (1.0 and 3.0 counting from zero), a full 2:1
 * swing puts the off-beat at two-thirds of the beat, a switched-off hi-hat makes
 * no high-frequency sound.
 *
 * Cost: a dozen 1-2 bar offline renders of the shipped kits (each well under a
 * second in Release); no files written outside a temp folder.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <engine/OfflineRenderService.h>
#include <engine/AudioMeasurements.h>
#include <shadow/ShadowState.h>
#include <state/CommandVocabulary.h>
#include <state/DrumKits.h>
#include <state/DrummerPatternEngine.h>
#include <state/UndoStack.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <regex>
#include <set>

using namespace MusiqueBox;

namespace {

DrummerRecipe recipe(const std::string& style, float intensity = 0.5f, float complexity = 0.5f, float fills = 0.0f) {
    DrummerRecipe r;
    r.styleId = style;
    r.intensity = intensity;
    r.complexity = complexity;
    r.fills = fills;
    return r;
}

std::vector<MidiNote> notesOf(const DrummerRecipe& r, double beats = 16.0) {
    int nextId = 1;
    auto result = DrummerPatternEngine::generate(r, beats, 4, nextId);
    REQUIRE(result.refusal.empty());
    return result.notes;
}

std::vector<double> startsOnKey(const std::vector<MidiNote>& notes, int key) {
    std::vector<double> starts;
    for (const auto& n : notes) if (n.pitch == key) starts.push_back(n.startBeat);
    return starts;
}

/** The keys an SFZ file really answers, read from its text (key=N / lokey..hikey). */
std::set<int> keysInSfz(const std::string& relPath) {
    const auto text = juce::File::getCurrentWorkingDirectory().getChildFile(relPath).loadFileAsString().toStdString();
    REQUIRE_FALSE(text.empty());
    std::set<int> keys;
    const std::regex key(R"(\bkey=(\d+))");
    for (std::sregex_iterator it(text.begin(), text.end(), key), end; it != end; ++it) keys.insert(std::stoi((*it)[1]));
    return keys;
}

ProjectState drummerSong(const std::string& style, std::vector<MidiNote> notes, double beats = 8.0) {
    ProjectState song;
    song.bpm = 120;
    song.projectFilePath = juce::File::getCurrentWorkingDirectory().getChildFile("song.tocco").getFullPathName().toStdString();
    Track t; t.id = "drums"; t.name = "Drums"; t.type = TrackType::Drummer;
    drummer_cmd::applyStyle(t, style);
    Region r; r.id = "r"; r.type = RegionType::Midi; r.lengthBeats = beats; r.midiNotes = std::move(notes);
    t.regions = {r};
    song.tracks = {t};
    return song;
}

OfflineRenderResult render(const ProjectState& song, double beats) {
    OfflineRenderParams params; params.endBeat = beats; params.sampleRate = 44100;
    return OfflineRenderService::renderToBuffer(song, params);
}

/** Energy above ~7 kHz: where a hi-hat lives and a kick or snare body does not. */
double highBandEnergy(const juce::AudioBuffer<float>& buffer, int sampleRate) {
    juce::IIRFilter hp1, hp2;
    hp1.setCoefficients(juce::IIRCoefficients::makeHighPass(sampleRate, 7000.0));
    hp2.setCoefficients(juce::IIRCoefficients::makeHighPass(sampleRate, 7000.0));
    juce::AudioBuffer<float> copy(1, buffer.getNumSamples());
    copy.copyFrom(0, 0, buffer, 0, 0, buffer.getNumSamples());
    hp1.processSamples(copy.getWritePointer(0), copy.getNumSamples());
    hp2.processSamples(copy.getWritePointer(0), copy.getNumSamples());
    double energy = 0;
    for (int i = 0; i < copy.getNumSamples(); ++i) energy += copy.getSample(0, i) * copy.getSample(0, i);
    return energy;
}

} // namespace

TEST_CASE("F65 s1: every key a kit names is answered by a recording in that kit", "[f65][f65_s1]") {
    for (const auto& kit : shippedDrumKits()) {
        const auto answered = keysInSfz(kit.sfzPath);
        for (const auto& info : drumPieceTable()) {
            const int key = kit.keyFor(info.piece);
            if (key < 0) continue;
            INFO(kit.id << " / " << info.id << " -> key " << key);
            CHECK(answered.count(key) == 1);
        }
    }
}

TEST_CASE("F65 s1: eight styles cover the eight required uses, each on a kit that exists", "[f65][f65_s1]") {
    auto& registry = DrummerCharacterRegistry::getInstance();
    registry.loadDefaultCharacters();
    CHECK(registry.loadProblems().empty());
    const std::map<std::string, std::string> required{
        {"straight_acoustic", "acoustic"}, {"swung_acoustic", "acoustic"}, {"pop_rock", "acoustic"}, {"heavy_rock", "acoustic"},
        {"electronic_dance", "circuit"}, {"hip_hop", "circuit"}, {"sparse", "acoustic"}, {"percussion", "hand"}};
    std::set<std::string> names;
    for (const auto& [id, kit] : required) {
        const auto* style = registry.findCharacter(id);
        REQUIRE(style != nullptr);
        CHECK(style->kit == kit);
        CHECK_FALSE(style->description.empty());
        names.insert(style->displayName);
    }
    CHECK(names.size() == 8);
}

TEST_CASE("F65 s1: the eight styles play eight different bars", "[f65][f65_s1]") {
    std::set<std::set<std::pair<int, int>>> grids;   // (key, sixteenth) per style
    for (const auto& style : DrummerPatternEngine::getAvailableStyles()) {
        std::set<std::pair<int, int>> grid;
        for (const auto& n : notesOf(recipe(style.id), 4.0))
            grid.insert({n.pitch, static_cast<int>(std::lround(n.startBeat * 4.0))});
        grids.insert(grid);
    }
    // R38: the rule, not the census (a ninth style, half_time, came): every style plays its own bar.
    CHECK(grids.size() == DrummerPatternEngine::getAvailableStyles().size());
}

TEST_CASE("F65 s1: a drummer plays its kit's recordings -- the same sound as that instrument", "[f65][f65_s1][rule25]") {
    // The pre-F65 engine turned a drummer's key 36 into a 65 Hz hum. A drummer and a
    // plain MIDI track loaded with the same kit must now render the same samples.
    const std::vector<MidiNote> kick{{"k", 36, 0.0, 0.25, 0.9f}, {"s", 38, 1.0, 0.25, 0.9f}, {"h", 42, 1.5, 0.25, 0.7f}};
    auto asDrummer = drummerSong("straight_acoustic", kick, 4.0);
    auto asInstrument = asDrummer;
    asInstrument.tracks[0].type = TrackType::Midi;
    const auto a = render(asDrummer, 4.0), b = render(asInstrument, 4.0);
    REQUIRE(a.success); REQUIRE(b.success);
    CHECK(a.instrumentWarnings.empty());
    REQUIRE(a.buffer.getMagnitude(0, a.buffer.getNumSamples()) > 0.01f);
    double difference = 0;
    for (int i = 0; i < a.buffer.getNumSamples(); ++i) difference += std::abs(a.buffer.getSample(0, i) - b.buffer.getSample(0, i));
    CHECK(difference < 1e-3);
}

TEST_CASE("F65 s1: every style is audible on its own kit, with nothing missing", "[f65][f65_s1]") {
    for (const auto& style : DrummerPatternEngine::getAvailableStyles()) {
        INFO(style.id);
        int nextId = 1;
        const auto result = DrummerPatternEngine::generate(recipe(style.id, 0.7f, 0.7f, 1.0f), 8.0, 4, nextId);
        CHECK(result.missingPieces.empty());
        const auto rendered = render(drummerSong(style.id, result.notes), 8.0);
        REQUIRE(rendered.success);
        CHECK(rendered.instrumentWarnings.empty());
        CHECK(rendered.buffer.getMagnitude(0, rendered.buffer.getNumSamples()) > 0.05f);
    }
}

TEST_CASE("F65 s1: the backbeat lands on 2 and 4 and survives Simple", "[f65][f65_s1][rule25]") {
    for (float complexity : {0.0f, 0.5f, 1.0f}) {
        const auto notes = notesOf(recipe("straight_acoustic", 0.5f, complexity), 8.0);
        std::vector<double> snares;
        for (const auto& n : notes) if (n.pitch == 38 && n.velocity > 0.5f) snares.push_back(n.startBeat);
        CHECK(snares == std::vector<double>{1.0, 3.0, 5.0, 7.0});   // beats 2 and 4 of both bars
        const auto kicks = startsOnKey(notes, 36);
        CHECK(std::find(kicks.begin(), kicks.end(), 0.0) != kicks.end());
        CHECK(std::find(kicks.begin(), kicks.end(), 4.0) != kicks.end());
    }
}

TEST_CASE("F65 s1: full swing puts the off-beat at two-thirds of the beat", "[f65][f65_s1][rule25]") {
    auto swung = recipe("swung_acoustic", 0.5f, 1.0f);
    swung.swing = 1.0f;
    auto straight = swung;
    straight.swing = 0.0f;
    const int ride = findDrumKit("acoustic")->keyFor(DrumPiece::Ride);
    auto offBeats = [&](const std::vector<MidiNote>& notes) {
        std::vector<double> fractions;
        for (double s : startsOnKey(notes, ride)) if (std::fmod(s, 1.0) > 0.01) fractions.push_back(std::fmod(s, 1.0));
        return fractions;
    };
    const auto swungFractions = offBeats(notesOf(swung, 8.0));
    REQUIRE_FALSE(swungFractions.empty());
    for (double f : swungFractions) CHECK(f == Catch::Approx(2.0 / 3.0).margin(1e-9));   // long-short = 2:1
    for (double f : offBeats(notesOf(straight, 8.0))) CHECK(f == Catch::Approx(0.5).margin(1e-9));
}

TEST_CASE("F65 s1: Simple to Busy only ever adds hits, and Loud plays harder", "[f65][f65_s1]") {
    for (const auto& style : DrummerPatternEngine::getAvailableStyles()) {
        INFO(style.id);
        size_t previous = 0;
        for (float c : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f}) {
            const auto count = notesOf(recipe(style.id, 0.5f, c), 16.0).size();
            CHECK(count >= previous);
            previous = count;
        }
        CHECK(notesOf(recipe(style.id, 0.5f, 1.0f)).size() > notesOf(recipe(style.id, 0.5f, 0.0f)).size());
        auto mean = [](const std::vector<MidiNote>& notes) {
            double sum = 0; for (const auto& n : notes) sum += n.velocity; return sum / notes.size(); };
        CHECK(mean(notesOf(recipe(style.id, 1.0f, 0.5f))) > mean(notesOf(recipe(style.id, 0.0f, 0.5f))) + 0.15);
    }
}

TEST_CASE("F65 s1: switching the hi-hat off removes its sound, not just its notes", "[f65][f65_s1]") {
    auto withHats = recipe("pop_rock", 0.5f, 0.7f);
    auto noHats = withHats;
    noHats.groups = kAllDrumGroups & ~(1u << static_cast<int>(DrumGroup::HiHat));
    const auto onNotes = notesOf(withHats, 8.0), offNotes = notesOf(noHats, 8.0);
    CHECK(startsOnKey(offNotes, 42).empty());
    CHECK(startsOnKey(offNotes, 46).empty());
    CHECK_FALSE(startsOnKey(onNotes, 42).empty());
    const auto on = render(drummerSong("pop_rock", onNotes), 8.0), off = render(drummerSong("pop_rock", offNotes), 8.0);
    REQUIRE(on.success); REQUIRE(off.success);
    CHECK(highBandEnergy(off.buffer, off.sampleRate) < 0.25 * highBandEnergy(on.buffer, on.sampleRate));
}

TEST_CASE("F65 s1: a seed gives the same part every time; another seed a different one", "[f65][f65_s1]") {
    auto r = recipe("pop_rock", 0.6f, 0.8f, 0.6f);
    auto same = [](const std::vector<MidiNote>& a, const std::vector<MidiNote>& b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i)
            if (a[i].pitch != b[i].pitch || a[i].startBeat != b[i].startBeat || a[i].velocity != b[i].velocity) return false;
        return true;
    };
    int idA = 1, idB = 5000;   // where the song's note counter happens to be must not matter
    const auto first = DrummerPatternEngine::generate(r, 32.0, 4, idA).notes;
    const auto again = DrummerPatternEngine::generate(r, 32.0, 4, idB).notes;
    CHECK(same(first, again));
    r.seed = 2;
    CHECK_FALSE(same(first, notesOf(r, 32.0)));
}

TEST_CASE("F65 s1: fills stay at section ends and never leave the region", "[f65][f65_s1]") {
    std::set<int> toms;
    const auto* kit = findDrumKit("acoustic");
    for (auto p : {DrumPiece::TomHigh, DrumPiece::TomMid, DrumPiece::TomLow}) toms.insert(kit->keyFor(p));
    // Lots of fills: every 4th bar and the region's end, two beats long. 30 beats = 7.5 bars.
    const auto notes = notesOf(recipe("straight_acoustic", 0.5f, 0.5f, 1.0f), 30.0);
    for (const auto& n : notes) {
        CHECK(n.startBeat < 30.0);
        if (!toms.count(n.pitch)) continue;
        const bool barFour = n.startBeat >= 14.0 && n.startBeat < 16.0;    // beats 3-4 of bar 4
        const bool regionEnd = n.startBeat >= 28.0 && n.startBeat < 30.0;  // the last two beats
        INFO("tom at " << n.startBeat);
        CHECK((barFour || regionEnd));
    }
    CHECK(notesOf(recipe("straight_acoustic", 0.5f, 0.5f, 0.0f), 30.0).size() > 0);
    for (const auto& n : notesOf(recipe("straight_acoustic", 0.5f, 0.5f, 0.0f), 30.0)) CHECK_FALSE(toms.count(n.pitch));
}

TEST_CASE("F65 s1: a piece the kit lacks is left out and named, never replaced", "[f65][f65_s1]") {
    DrummerCharacter style;
    style.id = "test_clap_on_acoustic"; style.kit = "acoustic";
    DrummerLane clap; clap.piece = DrumPiece::Clap; clap.steps[4] = 9; clap.steps[12] = 9;
    DrummerLane kick; kick.piece = DrumPiece::Kick; kick.steps[0] = 9;
    style.groove = {kick, clap};
    int nextId = 1;
    const auto result = DrummerPatternEngine::generate(style, recipe(style.id), 4.0, 4, nextId);
    CHECK(result.missingPieces == std::vector<std::string>{"Clap"});
    CHECK(result.notes.size() == 1);
    CHECK(result.notes[0].pitch == 36);
}

TEST_CASE("F65 s1: an unknown style is refused, not swapped for another", "[f65][f65_s1]") {
    int nextId = 1;
    CHECK_FALSE(DrummerPatternEngine::generate(recipe("no_such_style"), 4.0, 4, nextId).refusal.empty());
    ProjectState song = drummerSong("pop_rock", {});
    DrummerDirectionChange change; change.style = "no_such_style";
    SetDrummerDirectionCommand command(nullptr, "drums", change);
    CHECK_FALSE(command.execute(song));
    CHECK(song.tracks[0].drummerStyle == "pop_rock");
    DrummerDirectionChange silent; silent.groups = 0u;
    CHECK_FALSE(SetDrummerDirectionCommand(nullptr, "drums", silent).execute(song));
}

TEST_CASE("F65 s1: old drummer names still open, on the closest style", "[f65][f65_s1]") {
    auto& registry = DrummerCharacterRegistry::getInstance();
    CHECK(registry.resolveId("jack_rock") == "heavy_rock");
    CHECK(registry.resolveId("elvin_jazz") == "swung_acoustic");
    CHECK(registry.resolveId("mateo_latin") == "percussion");
    CHECK(registry.resolveId("Pop") == "pop_rock");
    CHECK(registry.resolveId("nobody") == "");
}

TEST_CASE("F65 s1: a settings change touches only the region asked for", "[f65][f65_s1]") {
    ProjectState song = drummerSong("pop_rock", {}, 8.0);
    Region second; second.id = "r2"; second.type = RegionType::Midi; second.startBeat = 8.0; second.lengthBeats = 8.0;
    song.tracks[0].regions.push_back(second);
    UndoStack stack(20);
    REQUIRE(stack.executeCommand(std::make_unique<GenerateDrummerPatternCommand>(nullptr, "drums", "r", 0.0, 8.0), song));
    REQUIRE(stack.executeCommand(std::make_unique<GenerateDrummerPatternCommand>(nullptr, "drums", "r2", 8.0, 8.0), song));
    const auto r2Before = findTrack(song, "drums")->regions[1].midiNotes;
    DrummerDirectionChange louder; louder.intensity = 1.0f;
    REQUIRE(stack.executeCommand(std::make_unique<SetDrummerDirectionCommand>(nullptr, "drums", louder, "r"), song));
    const auto& regions = findTrack(song, "drums")->regions;
    REQUIRE(regions[1].midiNotes.size() == r2Before.size());
    for (size_t i = 0; i < r2Before.size(); ++i) CHECK(regions[1].midiNotes[i].velocity == r2Before[i].velocity);
    CHECK(regions[0].takes.size() == 1);   // a tweak refines the untouched take being heard
    DrummerDirectionChange noRegion; noRegion.complexity = 0.1f;
    const auto heard = findTrack(song, "drums")->regions[0].midiNotes.size();
    REQUIRE(stack.executeCommand(std::make_unique<SetDrummerDirectionCommand>(nullptr, "drums", noRegion), song));
    CHECK(findTrack(song, "drums")->regions[0].midiNotes.size() == heard);   // direction only; no new notes
}

TEST_CASE("F65 s1: tweaks refine an untouched take; Another take and edited takes add one", "[f65][f65_s1]") {
    ProjectState song = drummerSong("pop_rock", {}, 8.0);
    UndoStack stack(20);
    auto takes = [&] { return findTrack(song, "drums")->regions[0].takes.size(); };
    REQUIRE(stack.executeCommand(std::make_unique<GenerateDrummerPatternCommand>(nullptr, "drums", "r", 0.0, 8.0), song));
    DrummerDirectionChange busier; busier.complexity = 0.9f;
    REQUIRE(stack.executeCommand(std::make_unique<SetDrummerDirectionCommand>(nullptr, "drums", busier, "r"), song));
    CHECK(takes() == 1);
    DrummerDirectionChange another; another.seed = 9u;
    REQUIRE(stack.executeCommand(std::make_unique<SetDrummerDirectionCommand>(nullptr, "drums", another, "r"), song));
    CHECK(takes() == 2);
    const auto note = findTrack(song, "drums")->regions[0].midiNotes.front();
    REQUIRE(stack.executeCommand(std::make_unique<UpdateMidiNoteCommand>(note.id, note.pitch, note.startBeat + 0.125, note.lengthBeats, note.velocity), song));
    DrummerDirectionChange softer; softer.intensity = 0.2f;
    REQUIRE(stack.executeCommand(std::make_unique<SetDrummerDirectionCommand>(nullptr, "drums", softer, "r"), song));
    CHECK(takes() == 3);   // the hand-edited take was kept, not refined away
}

TEST_CASE("F65 s1: a hand edit survives a new take and a trip back to its own", "[f65][f65_s1]") {
    ProjectState song = drummerSong("straight_acoustic", {}, 4.0);
    UndoStack stack(20);
    REQUIRE(stack.executeCommand(std::make_unique<GenerateDrummerPatternCommand>(nullptr, "drums", "r", 0.0, 4.0), song));
    const auto firstTake = findTrack(song, "drums")->regions[0].activeTakeId;
    const auto edited = findTrack(song, "drums")->regions[0].midiNotes.front();
    REQUIRE(stack.executeCommand(std::make_unique<UpdateMidiNoteCommand>(edited.id, edited.pitch, edited.startBeat, edited.lengthBeats, 0.123f), song));
    DrummerDirectionChange another; another.seed = 2u;
    REQUIRE(stack.executeCommand(std::make_unique<SetDrummerDirectionCommand>(nullptr, "drums", another, "r"), song));
    REQUIRE(stack.executeCommand(std::make_unique<SelectTakeCommand>("r", firstTake), song));
    const auto& region = findTrack(song, "drums")->regions[0];
    const auto it = std::find_if(region.midiNotes.begin(), region.midiNotes.end(), [&](const MidiNote& n) { return n.id == edited.id; });
    REQUIRE(it != region.midiNotes.end());
    CHECK(it->velocity == Catch::Approx(0.123f));
    CHECK(takeById(region, firstTake)->label.find("(edited)") != std::string::npos);
}

TEST_CASE("F65 s1: Keep leaves the chosen take and its notes exactly", "[f65][f65_s1]") {
    ProjectState song = drummerSong("hip_hop", {}, 8.0);
    UndoStack stack(20);
    REQUIRE(stack.executeCommand(std::make_unique<GenerateDrummerPatternCommand>(nullptr, "drums", "r", 0.0, 8.0), song));
    DrummerDirectionChange another; another.seed = 7u;
    REQUIRE(stack.executeCommand(std::make_unique<SetDrummerDirectionCommand>(nullptr, "drums", another, "r"), song));
    const auto heard = findTrack(song, "drums")->regions[0].midiNotes;
    REQUIRE(stack.executeCommand(std::make_unique<KeepDrummerTakeCommand>("r"), song));
    const auto& region = findTrack(song, "drums")->regions[0];
    CHECK(region.takes.size() == 1);
    REQUIRE(region.midiNotes.size() == heard.size());
    for (size_t i = 0; i < heard.size(); ++i) CHECK(region.midiNotes[i].startBeat == heard[i].startBeat);
    REQUIRE(stack.undo(song));
    CHECK(findTrack(song, "drums")->regions[0].takes.size() == 2);
}

TEST_CASE("F65 s1: direction and each take's recipe survive save and reopen", "[f65][f65_s1]") {
    ProjectState song = drummerSong("swung_acoustic", {}, 4.0);
    DrummerDirectionChange change; change.swing = 0.4f; change.fills = 0.9f; change.seed = 4242u;
    change.groups = kAllDrumGroups & ~(1u << static_cast<int>(DrumGroup::Toms));
    REQUIRE(SetDrummerDirectionCommand(nullptr, "drums", change, "r").execute(song));
    ProjectState reopened;
    REQUIRE(deserializeProject(serializeProject(song, 0.0, false), reopened));
    const auto& t = reopened.tracks[0];
    CHECK(t.drummerSwing == Catch::Approx(0.4f));
    CHECK(t.drummerFills == Catch::Approx(0.9f));
    CHECK(t.drummerSeed == 4242u);
    CHECK(t.drummerGroups == change.groups.value());
    const auto& take = t.regions[0].takes.back();
    CHECK(take.drummerRecipe.styleId == "swung_acoustic");
    CHECK(take.drummerRecipe.seed == 4242u);
    CHECK(take.drummerRecipe.generatorVersion == kDrummerGeneratorVersion);
    CHECK(t.regions[0].midiNotes.size() == song.tracks[0].regions[0].midiNotes.size());
}

TEST_CASE("F65 s1: a pre-F65 drummer with no instrument reopens on the recorded kit", "[f65][f65_s1]") {
    ProjectState song = drummerSong("pop_rock", {}, 4.0);
    song.tracks[0].sfzPath.clear();
    song.tracks[0].drummerStyle = "jack_rock";
    ProjectState reopened;
    REQUIRE(deserializeProject(serializeProject(song, 0.0, false), reopened));
    CHECK(reopened.tracks[0].sfzPath == findDrumKit("acoustic")->sfzPath);
    CHECK(reopened.tracks[0].synthWaveShape == 4);
    CHECK(reopened.tracks[0].drummerStyle == "jack_rock");   // kept as written; it resolves on use
}

TEST_CASE("F65 s1: switching style does not jump in loudness (kit trims measured)", "[f65][f65_s1][level]") {
    // Each style at its default direction, rendered on its own kit with the kit's trim.
    // The two kits made in Tocco were trimmed to sit with the recorded kit; this holds
    // them there. Expected: every style within 3 dB of the styles' mean loudness.
    std::vector<std::pair<std::string, double>> levels;
    double sum = 0;
    for (const auto& style : DrummerPatternEngine::getAvailableStyles()) {
        int nextId = 1;
        const auto notes = DrummerPatternEngine::generate(recipe(style.id, 0.5f, 0.5f, 0.5f), 16.0, 4, nextId).notes;
        const auto rendered = render(drummerSong(style.id, notes, 16.0), 16.0);
        REQUIRE(rendered.success);
        const auto m = AudioMeasurementCalculator::compute(rendered.buffer, rendered.sampleRate, 120.0);
        levels.push_back({style.id, m.integratedLufs});
        sum += m.integratedLufs;
    }
    const double mean = sum / static_cast<double>(levels.size());
    for (const auto& [id, lufs] : levels) {
        INFO(id << " " << lufs << " LUFS (mean " << mean << ")");
        CHECK(std::abs(lufs - mean) <= 3.0);
    }
}
