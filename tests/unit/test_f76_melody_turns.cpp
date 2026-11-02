/*
==============================================================================
    F76 stage 2: "Turn the tune", the worked example of a native musical
    operation, through every surface a person or an agent uses.
    Resource cost: in-memory songs, one GUI panel (no window), one 6-second
    offline render with YIN on 5 sub-second windows. No live audio callback,
    no files written.

    The melody is written by hand: C4 D4 E4 F4 G4 (MIDI 60 62 64 65 67), one
    note every 2 beats at 120 bpm (1 s apart), each held 1.8 beats (0.9 s).
    Expected turns, worked out by hand from that definition (axis = first note,
    so the mirror is p' = 120 - p):
      upside down               60 58 56 55 53   (C4 A#3 G#3 G3 F3)
      backwards                 67 65 64 62 60
      backwards and upside down 53 55 56 58 60
      upside down, middle axis  127 - p = 67 65 63 62 60
    Frequencies come from 440 x 2^((p - 69) / 12), typed here, never from
    production code. The palindrome C4 D4 E4 D4 C4 comes out the same
    backwards, so that turn must be named as not offered.
==============================================================================
*/
#include <catch2/catch_test_macros.hpp>
#include <agent/CollaborationProposals.h>
#include <agent/FocusedMusicalContext.h>
#include <agent/MusicalOptions.h>
#include <engine/OfflineRenderService.h>
#include <engine/PitchAnalyzer.h>
#include <shadow/ShadowState.h>
#include <state/UndoStack.h>
#include <theory/OperationFamily.h>
#include <ui/ExploreOptionsPanel.h>
#include <algorithm>
#include <cmath>
#include <vector>

using namespace MusiqueBox;

namespace {
constexpr int kRate = 44100;
const std::vector<int> kMelody{60, 62, 64, 65, 67};

struct Clean {
    Clean() { MusicalOptionStore::instance().clearForTests(); CollaborationWorkspace::instance().clearForTests(); }
    ~Clean() { MusicalOptionStore::instance().clearForTests(); CollaborationWorkspace::instance().clearForTests(); }
};

juce::var obj() { return juce::var(new juce::DynamicObject()); }
void put(juce::var& v, const char* k, const juce::var& x) { v.getDynamicObject()->setProperty(k, x); }

ProjectState melodySong(const std::vector<int>& pitches, bool chordAtStart = false) {
    ProjectState song; song.projectId = "f76_melody"; song.bpm = 120;
    Track line; line.id = "trk_tune"; line.name = "Tune";
    line.synthWaveShape = 0; line.synthAttack = 0.004f; line.synthRelease = 0.02f; line.synthSustain = 0.8f;
    Region region; region.id = "tune"; region.name = "Five notes"; region.startBeat = 0; region.lengthBeats = 12;
    for (size_t i = 0; i < pitches.size(); ++i)
        region.midiNotes.push_back({"t" + std::to_string(i), pitches[i], i * 2.0, 1.8, 0.7f});
    if (chordAtStart) region.midiNotes.push_back({"t_chord", 64, 0.0, 1.8, 0.7f});
    line.regions.push_back(region);
    song.tracks.push_back(line);
    song.nextNoteId = 1000;
    ProjectState loaded; std::string error;
    deserializeProject(serializeProject(song, 0.0, false), loaded, &error);   // as Tocco holds it after a load
    loaded.selection.selectedTrackIds = {"trk_tune"};
    loaded.selection.selectedRegionIds = {"tune"};
    return loaded;
}

MusicalOptionsResult askForTurns(const ProjectState& song, juce::var constraints = obj()) {
    auto r = obj(); put(r, "operation", "propose_melody_turns"); put(r, "hard_constraints", constraints);
    put(r, "source_revision", juce::String(focusedSongRevision(song)));
    put(r, "selection_revision", juce::String(focusedSelectionRevision(song)));
    return MusicalOptionStore::instance().request(song, r);
}

const juce::var* candidate(const juce::var& result, const char* strategy) {
    if (auto* list = result.getProperty("candidates", {}).getArray())
        for (const auto& c : *list) if (c.getProperty("label", "").toString().startsWith(strategy)) return &c;
    return nullptr;
}

/** The pitches an option leaves, in time order: its edits applied to the hand-written melody. */
std::vector<int> pitchesAfter(const juce::var& option, std::vector<int> pitches) {
    for (const auto& edit : *option.getProperty("edits", {}).getArray()) {
        const auto args = edit.getProperty("arguments", {});
        const int index = args.getProperty("note_id", "").toString().getTrailingIntValue();
        pitches[static_cast<size_t>(index)] = args.getProperty("pitch", -1);
        REQUIRE(static_cast<double>(args.getProperty("start_beat", -1.0)) == index * 2.0);   // rhythm untouched
        REQUIRE(static_cast<double>(args.getProperty("length_beats", -1.0)) == 1.8);
    }
    return pitches;
}

void keep(ProjectState& song, UndoStack& history, const juce::var& result, const juce::String& candidateId) {
    auto pick = obj(); put(pick, "result_id", result.getProperty("result_id", "")); put(pick, "candidate_id", candidateId);
    const auto proposal = MusicalOptionStore::instance().submit(song, pick);
    INFO(proposal.error); REQUIRE(proposal);
    const auto kept = CollaborationWorkspace::instance().accept(proposal.data.getProperty("proposal_id", "").toString().toStdString(), song, history);
    INFO(kept.error); REQUIRE(kept);
}

double expectedHz(int midi) { return 440.0 * std::pow(2.0, (midi - 69) / 12.0); }

double medianHz(const juce::AudioBuffer<float>& audio, double startSec, double endSec) {
    const int first = static_cast<int>(startSec * kRate), count = static_cast<int>((endSec - startSec) * kRate);
    juce::AudioBuffer<float> window(1, count);
    window.copyFrom(0, 0, audio, 0, first, count);
    const auto profile = PitchAnalyzer::analyzeBuffer(window, kRate, "f76", "turn");
    std::vector<double> voiced;
    for (const auto& f : profile.frames) if (f.f0Hz > 0 && f.confidence >= 0.65f) voiced.push_back(f.f0Hz);
    REQUIRE(voiced.size() >= 5);
    std::sort(voiced.begin(), voiced.end());
    return voiced[voiced.size() / 2];
}
} // namespace

TEST_CASE("F76 s2: Turn the tune offers all three turns, exact by hand, rhythm untouched", "[f76]") {
    Clean clean;
    const auto song = melodySong(kMelody);
    const auto result = askForTurns(song);
    INFO(result.error); REQUIRE(result);
    REQUIRE(result.data.getProperty("candidates", {}).getArray()->size() == 3);
    const auto* up = candidate(result.data, "Upside down");
    const auto* back = candidate(result.data, "Backwards: ");
    const auto* both = candidate(result.data, "Backwards and upside down");
    REQUIRE((up && back && both));
    REQUIRE(pitchesAfter(*up, kMelody) == std::vector<int>{60, 58, 56, 55, 53});
    REQUIRE(pitchesAfter(*back, kMelody) == std::vector<int>{67, 65, 64, 62, 60});
    REQUIRE(pitchesAfter(*both, kMelody) == std::vector<int>{53, 55, 56, 58, 60});
    for (const auto* c : {up, back, both}) REQUIRE(static_cast<bool>(c->getProperty("checks", {}).getProperty("rhythm_kept", false)));
    REQUIRE(static_cast<bool>(up->getProperty("checks", {}).getProperty("intervals_mirrored", false)));
    REQUIRE(static_cast<bool>(back->getProperty("checks", {}).getProperty("pitch_order_reversed", false)));
    REQUIRE(static_cast<bool>(both->getProperty("checks", {}).getProperty("intervals_mirrored", false)));
    REQUIRE(static_cast<bool>(both->getProperty("checks", {}).getProperty("pitch_order_reversed", false)));
    // The first note is the mirror, so it does not change and is not edited.
    REQUIRE(up->getProperty("edits", {}).getArray()->size() == 4);
}

TEST_CASE("F76 s2: the middle axis keeps the range, and a register limit drops a turn by name", "[f76]") {
    Clean clean;
    const auto song = melodySong(kMelody);
    auto middle = obj(); put(middle, "axis", "middle");
    juce::Array<juce::var> justUp; justUp.add("upside_down"); put(middle, "turns", justUp);
    const auto turned = askForTurns(song, middle);
    INFO(turned.error); REQUIRE(turned);
    REQUIRE(pitchesAfter(*candidate(turned.data, "Upside down"), kMelody) == std::vector<int>{67, 65, 63, 62, 60});

    auto limited = obj(); put(limited, "register_low", 55);   // the upside-down turns reach F3 (53)
    const auto some = askForTurns(song, limited);
    INFO(some.error); REQUIRE(some);
    REQUIRE(some.data.getProperty("candidates", {}).getArray()->size() == 1);
    REQUIRE(candidate(some.data, "Backwards: ") != nullptr);
    REQUIRE(juce::JSON::toString(some.data.getProperty("unsupported", {})).contains("not offered, it would reach F3"));
}

TEST_CASE("F76 s2: a palindrome is not offered backwards, and impossible requests refuse by name", "[f76]") {
    Clean clean;
    const auto palindrome = askForTurns(melodySong({60, 62, 64, 62, 60}));
    INFO(palindrome.error); REQUIRE(palindrome);
    REQUIRE(candidate(palindrome.data, "Backwards: ") == nullptr);
    REQUIRE(juce::JSON::toString(palindrome.data.getProperty("unsupported", {})).contains("comes out the same as the original"));

    const auto chord = askForTurns(melodySong(kMelody, true));
    REQUIRE_FALSE(chord);
    REQUIRE(chord.error.find("starts two notes together") != std::string::npos);
    REQUIRE(askForTurns(melodySong({60})).error.find("at least two editable notes") != std::string::npos);
    auto badAxis = obj(); put(badAxis, "axis", "sideways");
    REQUIRE(askForTurns(melodySong(kMelody), badAxis).error.find("'axis' must be first_note") != std::string::npos);
}

TEST_CASE("F76 s2: one registration reaches the catalogue, Help, the agent's refusal list and the Explore window", "[f76][gui]") {
    Clean clean;
    REQUIRE(findMusicalOperationFamily("propose_melody_turns") != nullptr);
    REQUIRE(juce::JSON::toString(musicalOperationCatalogue()).contains("propose_melody_turns"));
    REQUIRE(musicalOperationCatalogueText().find("Turn the tune") != std::string::npos);
    REQUIRE(musicalOperationNamesText().find("propose_melody_turns") != std::string::npos);

    auto song = melodySong(kMelody);
    ExploreOptionsPanel panel(song, {});
    panel.setSize(640, 640);
    REQUIRE(panel.familyCombo().getNumItems() == static_cast<int>(musicalOperationFamilies().size()));
    // Select by the menu's words, not a numeric id: ids beyond the F54/F55 four follow registry order.
    int turnId = 0;
    for (int i = 0; i < panel.familyCombo().getNumItems(); ++i)
        if (panel.familyCombo().getItemText(i) == "Turn the tune (upside down, backwards)") turnId = panel.familyCombo().getItemId(i);
    REQUIRE(turnId != 0);
    panel.familyCombo().setSelectedId(turnId, juce::sendNotificationSync);
    REQUIRE(panel.familyCombo().getText() == "Turn the tune (upside down, backwards)");
    REQUIRE(panel.choiceQuestion(0) == "Turn upside down around");
    REQUIRE(panel.choice(0).getText() == "Its first note (starts where it did)");   // words, not numbers
    REQUIRE(panel.purposeText().contains("needs an answer"));
    panel.findOptions();
    INFO(panel.statusText().toStdString());
    REQUIRE(panel.optionCombo().getNumItems() == 3);
    REQUIRE(panel.resultText().contains("Rhythm left exactly as it was: Yes"));
    REQUIRE(panel.resultText().contains("Every step between notes mirrored (up becomes down): Yes"));
}

TEST_CASE("F76 s2: a kept turn is one Undo and SOUNDS upside down when rendered", "[f76][audio]") {
    Clean clean;
    auto song = melodySong(kMelody); UndoStack history;
    const auto result = askForTurns(song);
    INFO(result.error); REQUIRE(result);
    keep(song, history, result.data, candidate(result.data, "Upside down")->getProperty("candidate_id", "").toString());
    const std::vector<int> expected{60, 58, 56, 55, 53};
    for (size_t i = 0; i < expected.size(); ++i) REQUIRE(song.tracks[0].regions[0].midiNotes[i].pitch == expected[i]);

    OfflineRenderParams params; params.startBeat = 0; params.endBeat = 12; params.sampleRate = kRate;
    const auto rendered = OfflineRenderService::renderToBuffer(song, params);
    REQUIRE(rendered.success);
    for (size_t i = 0; i < expected.size(); ++i) {
        const double onset = static_cast<double>(i);   // one note per second
        const double hz = medianHz(rendered.buffer, onset + 0.15, onset + 0.80);
        INFO("note " << i << " measured " << hz << " Hz, expected " << expectedHz(expected[i]));
        REQUIRE(std::abs(1200.0 * std::log2(hz / expectedHz(expected[i]))) <= 5.0);
    }

    REQUIRE(history.undo(song));
    for (size_t i = 0; i < kMelody.size(); ++i) REQUIRE(song.tracks[0].regions[0].midiNotes[i].pitch == kMelody[i]);
}
