/*
==============================================================================
    F54 stage 1: discoverable musical operations.
    Resource cost: in-memory ProjectState copies and JSON only; no engine,
    render, file, plugin scan or message loop.

    Every expectation below is written from the fixture's definition by hand
    (f54_fixtures.h), never read back from the solver: voicing tests check
    register, pitch classes, bass and voice movement independently; rhythm
    tests compare against hand-annotated onset beats.
==============================================================================
*/
#include <catch2/catch_test_macros.hpp>
#include <agent/CollaborationProposals.h>
#include <agent/FocusedMusicalContext.h>
#include <agent/MusicalOptions.h>
#include <theory/MusicalOperations.h>
#include <state/CommandVocabulary.h>
#include "f54_fixtures.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

using namespace MusiqueBox;
using namespace F54Fixtures;

namespace {
struct Clean {
    Clean() { MusicalOptionStore::instance().clearForTests(); CollaborationWorkspace::instance().clearForTests(); }
    ~Clean() { MusicalOptionStore::instance().clearForTests(); CollaborationWorkspace::instance().clearForTests(); }
};
juce::var obj() { return juce::var(new juce::DynamicObject()); }
void put(juce::var& v, const char* k, const juce::var& x) { v.getDynamicObject()->setProperty(k, x); }

juce::var request(const ProjectState& song, const char* op, const juce::var& constraints) {
    auto r = obj();
    put(r, "operation", op);
    put(r, "source_revision", juce::String(focusedSongRevision(song)));
    put(r, "selection_revision", juce::String(focusedSelectionRevision(song)));
    put(r, "hard_constraints", constraints); put(r, "seed", 7); put(r, "intention", "fixture");
    return r;
}

juce::var voicingLimits() {
    auto c = obj(); put(c, "register_low", 40); put(c, "register_high", 76); put(c, "max_voice_movement", 7);
    return c;
}

juce::var rhythmLimits(double grid, double density, double swing) {
    auto c = obj(); put(c, "pulse_grid", grid); put(c, "density", density); put(c, "swing", swing);
    put(c, "protect_velocity_at_least", 0.95);
    return c;
}

/** The full stored result (every edit), read through the paging tool, not the trimmed envelope. */
juce::Array<juce::var> allEdits(const ProjectState& song, const juce::var& envelope, const juce::String& candidate) {
    juce::Array<juce::var> edits;
    for (int offset = 0;; offset += 16) {
        auto args = obj(); put(args, "result_id", envelope.getProperty("result_id", ""));
        put(args, "candidate_id", candidate); put(args, "offset", offset);
        const auto page = MusicalOptionStore::instance().detail(song, args);
        REQUIRE(page);
        const auto* list = page.data.getProperty("edits", {}).getArray();
        for (const auto& e : *list) edits.add(e);
        if (list->size() < 16) break;
    }
    return edits;
}

ProjectState applied(const ProjectState& song, const juce::Array<juce::var>& edits, double lo, double hi) {
    ProjectState copy = song; std::string error;
    INFO(error);
    REQUIRE(applyScopedProposalOperations(juce::var(edits), copy, lo, hi, false, error));
    return copy;
}

std::vector<std::vector<int>> chordsOf(const ProjectState& song) {
    std::vector<std::vector<int>> chords(8);
    for (const auto& n : song.tracks[0].regions[0].midiNotes) chords[static_cast<size_t>(n.startBeat / 4.0)].push_back(n.pitch);
    for (auto& c : chords) std::sort(c.begin(), c.end());
    return chords;
}

int rankMovement(const std::vector<int>& a, const std::vector<int>& b, int& largest) {
    int total = 0;
    for (size_t i = 0; i < a.size(); ++i) { total += std::abs(a[i] - b[i]); largest = std::max(largest, std::abs(a[i] - b[i])); }
    return total;
}

std::vector<double> onsets(const ProjectState& song) {
    std::vector<double> beats;
    for (const auto& n : song.tracks[1].regions[0].midiNotes) beats.push_back(n.startBeat);
    std::sort(beats.begin(), beats.end());
    return beats;
}

void requireAccentsKept(const ProjectState& before, const ProjectState& after) {
    for (const auto& n : before.tracks[1].regions[0].midiNotes) {
        if (!isAccentBeat(n.startBeat)) continue;
        auto copy = after;
        const auto found = findNote(copy, n.id);
        REQUIRE(found.note != nullptr);
        REQUIRE(found.note->startBeat == n.startBeat);
        REQUIRE(found.note->lengthBeats == n.lengthBeats);
        REQUIRE(found.note->pitch == n.pitch);
    }
}
} // namespace

TEST_CASE("F54 s1: the catalogue is versioned, names three bounded families and fits 8 KiB", "[f54]") {
    const auto catalogue = musicalOperationCatalogue();
    // f54.catalogue.1 -> f55.catalogue.1: F55 added apply_style_pack, so the catalogue moved on.
    // f55.catalogue.1 -> f76.catalogue.1: F76 added propose_melody_turns.
    REQUIRE(catalogue.getProperty("catalogue_version", "").toString() == "f76.catalogue.1");
    const auto* ops = catalogue.getProperty("operations", {}).getArray();
    REQUIRE(ops != nullptr);
    std::set<std::string> names;
    for (const auto& op : *ops) names.insert(op.getProperty("name", "").toString().toStdString());
    // F55 added a fourth family, apply_style_pack, through this same catalogue (by design),
    // and F76 a fifth, propose_melody_turns, through the family registry.
    REQUIRE(names == std::set<std::string>{"propose_voicings", "propose_rhythm_variants", "map_tuning_degrees", "apply_style_pack",
                                           "propose_melody_turns"});
    REQUIRE(juce::JSON::toString(catalogue, true).getNumBytesAsUTF8() <= 8192);
    REQUIRE(catalogue.getProperty("novelty", "").toString().startsWith("not assessed"));
    const auto text = musicalOperationCatalogueText();
    REQUIRE(text.find("Voicings") != std::string::npos);
    REQUIRE(text.find("Rhythm") != std::string::npos);
    REQUIRE(text.find("Tuning") != std::string::npos);
}

TEST_CASE("F54 s1: NaN, empty grid, bad degrees, stale and unsupported requests refuse by name and change nothing", "[f54]") {
    Clean clean;
    auto song = conventionalSong(); selectRegion(song, "trk_pulse", "pulse_4bars");
    const auto before = focusedSongRevision(song);
    auto refuses = [&](juce::var req, const std::string& word) {
        const auto result = MusicalOptionStore::instance().request(song, req);
        INFO(result.error);
        REQUIRE_FALSE(result);
        REQUIRE(result.error.find(word) != std::string::npos);
        REQUIRE(focusedSongRevision(song) == before);
        REQUIRE(MusicalOptionStore::instance().countFor(song.projectId) == 0);
        REQUIRE(CollaborationWorkspace::instance().pendingCountFor(song.projectId) == 0);
    };
    refuses(request(song, "propose_rhythm_variants", rhythmLimits(0.0, 0.5, 0.0)), "empty grid");
    refuses(request(song, "propose_rhythm_variants", rhythmLimits(std::nan(""), 0.5, 0.0)), "finite");
    refuses(request(song, "propose_rhythm_variants", rhythmLimits(0.5, std::numeric_limits<double>::infinity(), 0.0)), "finite");
    refuses(request(song, "propose_rhythm_variants", rhythmLimits(0.5, 0.5, 0.5)), "swing");
    refuses(request(song, "compose_a_symphony", rhythmLimits(0.5, 0.5, 0.0)), "Unsupported musical operation");
    auto many = request(song, "propose_rhythm_variants", rhythmLimits(0.5, 0.5, 0.0)); put(many, "max_results", 4);
    refuses(many, "max_results");
    auto stale = request(song, "propose_rhythm_variants", rhythmLimits(0.5, 0.5, 0.0)); put(stale, "source_revision", "old");
    refuses(stale, "stale");
    auto moved = request(song, "propose_rhythm_variants", rhythmLimits(0.5, 0.5, 0.0)); put(moved, "selection_revision", "old");
    refuses(moved, "stale");

    selectRegion(song, "trk_keys", "keys_8bars");
    auto nanRegister = voicingLimits(); put(nanRegister, "register_low", std::nan(""));
    refuses(request(song, "propose_voicings", nanRegister), "register_low");
    auto shortHarmony = voicingLimits(); juce::Array<juce::var> two; two.add("C"); two.add("G");
    put(shortHarmony, "harmony", two);
    refuses(request(song, "propose_voicings", shortHarmony), "one chord symbol for each");

    song = ed3Song();   // eight notes: the degree list below names one step per note
    const auto ed3Before = focusedSongRevision(song);
    auto tuningRefuses = [&](const juce::var& degrees, const std::string& word) {
        auto tuning = obj(); auto builtin = obj(); put(builtin, "builtin", "ed3_13"); put(builtin, "reference_frequency_hz", 220.0);
        put(tuning, "tuning", builtin); put(tuning, "degrees", degrees);
        const auto result = MusicalOptionStore::instance().request(song, request(song, "map_tuning_degrees", tuning));
        INFO(result.error);
        REQUIRE_FALSE(result);
        REQUIRE(result.error.find(word) != std::string::npos);
        REQUIRE(focusedSongRevision(song) == ed3Before);
    };
    auto list = [](int at, const juce::var& odd) { juce::Array<juce::var> l; for (int i = 0; i < 8; ++i) l.add(i == at ? odd : juce::var(0)); return juce::var(l); };
    tuningRefuses(list(3, 600), "within 512");
    tuningRefuses(list(3, 200), "outside what a note can carry");
    tuningRefuses(list(3, 1.5), "whole number");
    tuningRefuses(list(3, std::nan("")), "whole number");
    juce::Array<juce::var> three; three.add(0); three.add(1); three.add(2);
    tuningRefuses(juce::var(three), "3 degrees were given for 8 editable notes");
}

TEST_CASE("F54 s1: voicing options keep the hand-annotated harmony, register and voice-movement limits", "[f54]") {
    Clean clean;
    auto song = conventionalSong(); selectRegion(song, "trk_keys", "keys_8bars");
    const auto result = MusicalOptionStore::instance().request(song, request(song, "propose_voicings", voicingLimits()));
    INFO(result.error); REQUIRE(result);
    const auto* candidates = result.data.getProperty("candidates", {}).getArray();
    REQUIRE(candidates->size() >= 2);
    std::vector<std::vector<int>> original; for (const auto& c : progression()) original.push_back(c.pitches);
    original.insert(original.end(), original.begin(), original.end());
    for (const auto& candidate : *candidates) {
        const auto strategy = candidate.getProperty("strategy", "").toString();
        INFO(strategy.toStdString());
        const auto after = applied(song, allEdits(song, result.data, candidate.getProperty("candidate_id", "")), 0, 32);
        const auto chords = chordsOf(after);
        REQUIRE(chords != original);
        int total = 0, largest = 0;
        for (size_t i = 0; i < chords.size(); ++i) {
            const auto& spec = progression()[i % 4];
            std::set<int> pcs; for (int p : chords[i]) { pcs.insert(p % 12); REQUIRE(p >= 40); REQUIRE(p <= 76); }
            REQUIRE(pcs == std::set<int>(spec.pitchClasses.begin(), spec.pitchClasses.end()));
            REQUIRE(chords[i].front() % 12 == spec.bassPitchClass);
            REQUIRE(chords[i].size() == 4);
            if (i > 0) total += rankMovement(chords[i - 1], chords[i], largest);
            const int span = chords[i].back() - chords[i].front();
            if (strategy == "close_position") REQUIRE(span <= 12);
            if (strategy == "open_position") { REQUIRE(span >= 15); for (size_t v = 1; v < 4; ++v) REQUIRE(chords[i][v] - chords[i][v - 1] >= 3); }
        }
        REQUIRE(largest <= 7);
        REQUIRE(static_cast<int>(candidate.getProperty("checks", {}).getProperty("total_voice_movement", -1)) == total);
        REQUIRE(after.tracks[1].regions[0].midiNotes.size() == song.tracks[1].regions[0].midiNotes.size());
    }
    const auto again = MusicalOptionStore::instance().request(song, request(song, "propose_voicings", voicingLimits()));
    REQUIRE(juce::JSON::toString(again.data.getProperty("candidates", {})) == juce::JSON::toString(result.data.getProperty("candidates", {})));
}

TEST_CASE("F54 s1: half-density rhythm variants match hand-annotated onsets and keep every accent", "[f54]") {
    Clean clean;
    auto song = conventionalSong(); selectRegion(song, "trk_pulse", "pulse_4bars");
    const auto result = MusicalOptionStore::instance().request(song, request(song, "propose_rhythm_variants", rhythmLimits(0.5, 0.5, 0.0)));
    INFO(result.error); REQUIRE(result);
    const auto* candidates = result.data.getProperty("candidates", {}).getArray();
    REQUIRE(candidates->size() == 2);
    // Hand annotation, variant A (strong pulses): every quarter-note beat 0..15 survives, nothing else.
    std::vector<double> quarters; for (int b = 0; b < 16; ++b) quarters.push_back(b);
    const auto strong = applied(song, allEdits(song, result.data, "A"), 0, 16);
    REQUIRE(onsets(strong) == quarters);
    requireAccentsKept(song, strong);
    // Variant B (off pulses): the 8 accents plus 8 notes that all sit on half beats.
    const auto off = applied(song, allEdits(song, result.data, "B"), 0, 16);
    const auto offOnsets = onsets(off);
    REQUIRE(offOnsets.size() == 16);
    int accents = 0, halves = 0;
    for (double b : offOnsets) { if (isAccentBeat(b)) ++accents; else if (std::fmod(b, 1.0) == 0.5) ++halves; }
    REQUIRE(accents == 8); REQUIRE(halves == 8);
    requireAccentsKept(song, off);
    for (const auto& c : *candidates) {
        REQUIRE(static_cast<bool>(c.getProperty("checks", {}).getProperty("protected_accents_kept", false)));
        REQUIRE(static_cast<bool>(c.getProperty("checks", {}).getProperty("density_target_met", false)));
    }
}

TEST_CASE("F54 s1: swing moves only odd grid steps; denser adds pickups between the eighths", "[f54]") {
    Clean clean;
    auto song = conventionalSong(); selectRegion(song, "trk_pulse", "pulse_4bars");
    const auto swung = MusicalOptionStore::instance().request(song, request(song, "propose_rhythm_variants", rhythmLimits(0.5, 1.0, 0.25)));
    INFO(swung.error); REQUIRE(swung);
    REQUIRE(swung.data.getProperty("candidates", {}).getArray()->size() == 1);   // B would equal A: reported, not repeated
    const auto after = applied(song, allEdits(song, swung.data, "A"), 0, 16);
    for (double b : onsets(after)) REQUIRE((std::fmod(b, 1.0) == 0.0 || std::fmod(b, 1.0) == 0.625));
    REQUIRE(onsets(after).size() == 32);

    const auto denser = MusicalOptionStore::instance().request(song, request(song, "propose_rhythm_variants", rhythmLimits(0.25, 1.5, 0.0)));
    INFO(denser.error); REQUIRE(denser);
    const auto& only = denser.data.getProperty("candidates", {}).getArray()->getReference(0);
    REQUIRE(only.getProperty("strategy", "").toString() == "off_pulses");
    const auto thick = applied(song, allEdits(song, denser.data, only.getProperty("candidate_id", "")), 0, 16);
    REQUIRE(onsets(thick).size() == 48);
    int pickups = 0;
    for (double b : onsets(thick)) if (std::fmod(b, 0.5) == 0.25) ++pickups;
    REQUIRE(pickups == 16);
    requireAccentsKept(song, thick);
}

TEST_CASE("F54 s1: a plugin-instrument track gets a capability refusal for tuning, never a rounding", "[f54]") {
    Clean clean;
    auto song = ed3Song();
    InsertEffect instrument; instrument.isInstrument = true; instrument.pluginPath = "fake-instrument.vst3"; instrument.pluginName = "Fake";
    song.tracks[0].inserts.push_back(instrument);
    auto c = obj(); auto t = obj(); put(t, "builtin", "ed3_13"); put(t, "reference_frequency_hz", 220.0); put(c, "tuning", t);
    juce::Array<juce::var> degrees; for (int d : ed3Degrees()) degrees.add(d);
    put(c, "degrees", degrees);
    const auto refused = MusicalOptionStore::instance().request(song, request(song, "map_tuning_degrees", c));
    REQUIRE_FALSE(refused);
    REQUIRE(refused.error.find("cannot sound pitches between piano keys") != std::string::npos);
    REQUIRE(refused.error.find("built-in synth") != std::string::npos);
    REQUIRE(song.tracks[0].regions[0].midiNotes[0].pitch == 57);
}

TEST_CASE("F54 s1: the reply stays inside 8 KiB and pages its edits; a moved song refuses the page", "[f54]") {
    Clean clean;
    auto song = conventionalSong(); selectRegion(song, "trk_keys", "keys_8bars");
    const auto result = MusicalOptionStore::instance().request(song, request(song, "propose_voicings", voicingLimits()));
    REQUIRE(result);
    REQUIRE(juce::JSON::toString(result.data, true).getNumBytesAsUTF8() <= 8192);
    const auto& first = result.data.getProperty("candidates", {}).getArray()->getReference(0);
    const int total = first.getProperty("edits_total", 0);
    REQUIRE(allEdits(song, result.data, "A").size() == total);
    // Somebody edits by hand: every stored option for the old song is now stale.
    UpdateMidiNoteCommand manual("p1", 38, 0.5, 0.45, 0.6f);
    REQUIRE(manual.execute(song));
    auto args = obj(); put(args, "result_id", result.data.getProperty("result_id", "")); put(args, "candidate_id", "A");
    const auto page = MusicalOptionStore::instance().detail(song, args);
    REQUIRE_FALSE(page); REQUIRE(page.error.find("stale") != std::string::npos);
    const auto sent = MusicalOptionStore::instance().submit(song, args);
    REQUIRE_FALSE(sent); REQUIRE(sent.error.find("stale") != std::string::npos);
    REQUIRE(CollaborationWorkspace::instance().pendingCountFor(song.projectId) == 0);
}

TEST_CASE("F54 s1: the proposal validator refuses out-of-range adds, unselected deletes and false tuning labels", "[f54]") {
    auto song = conventionalSong(); selectRegion(song, "trk_pulse", "pulse_4bars");
    auto op = [](const char* name, const juce::var& args) { auto o = obj(); put(o, "command_name", name); put(o, "arguments", args); return o; };
    auto refused = [&](const juce::var& one, const std::string& word) {
        ProjectState copy = song; std::string error; juce::Array<juce::var> list; list.add(one);
        REQUIRE_FALSE(applyScopedProposalOperations(juce::var(list), copy, 0, 8, false, error));
        INFO(error); REQUIRE(error.find(word) != std::string::npos);
    };
    auto add = obj(); put(add, "region_id", "pulse_4bars"); put(add, "pitch", 36); put(add, "start_beat", 9.0);
    put(add, "length_beats", 0.25); put(add, "velocity", 0.5);
    refused(op("add_midi_note", add), "outside the selected beat range");
    auto del = obj(); put(del, "note_id", "k0_0");
    refused(op("delete_midi_note", del), "outside the selected tracks");
    auto label = obj(); put(label, "note_id", "p1"); put(label, "pitch", 36); put(label, "start_beat", 0.5);
    put(label, "length_beats", 0.45); put(label, "velocity", 0.6); put(label, "tuning_system_id", "ed3_13"); put(label, "tuning_degree", 4);
    refused(op("update_midi_note", label), "not declared");
    auto bad = obj(); put(bad, "id", "flat"); juce::Array<juce::var> one; one.add(1); one.add(1);
    put(bad, "period_ratio", one); put(bad, "degree_count", 5); put(bad, "reference_frequency_hz", 200.0);
    refused(op("define_tuning_system", bad), "period ratio above 1:1");
}

TEST_CASE("F54 s1: voicings with every limit left blank use stated defaults instead of refusing", "[f54]") {
    // Found by Sowily on first use: a blank "largest move" box was refused as "must be a whole number".
    Clean clean;
    auto song = conventionalSong(); selectRegion(song, "trk_keys", "keys_8bars");
    const auto result = MusicalOptionStore::instance().request(song, request(song, "propose_voicings", obj()));
    INFO(result.error); REQUIRE(result);
    REQUIRE(result.data.getProperty("candidates", {}).getArray()->size() >= 1);
    REQUIRE(juce::JSON::toString(result.data.getProperty("assumptions", {})).contains("Register not declared"));
}

// F75 matched-run finding (P2 focused session, 2026-10-28): on a grid coarser than the notes, an
// eighth at x.5 snapped onto the occupied beat x+1 and a one-note line played two notes at once,
// while every check still read "met". Expected: no onset of this single-line part is ever doubled.
TEST_CASE("F75 repair: a coarse rhythm grid never stacks two notes of one line on the same beat", "[f54][f75]") {
    Clean clean;
    auto song = conventionalSong(); selectRegion(song, "trk_pulse", "pulse_4bars");
    const auto result = MusicalOptionStore::instance().request(song, request(song, "propose_rhythm_variants", rhythmLimits(1.0, 1.0, 0.0)));
    INFO(result.error); REQUIRE(result);
    for (const auto& c : *result.data.getProperty("candidates", {}).getArray()) {
        const auto id = c.getProperty("candidate_id", "").toString();
        auto beats = onsets(applied(song, allEdits(song, result.data, id), 0, 16));
        INFO("candidate " << id.toStdString());
        REQUIRE(std::adjacent_find(beats.begin(), beats.end()) == beats.end());
        REQUIRE(static_cast<int>(c.getProperty("checks", {}).getProperty("dropped_to_avoid_stacking", 0)) > 0);
        requireAccentsKept(song, applied(song, allEdits(song, result.data, id), 0, 16));
    }
}
