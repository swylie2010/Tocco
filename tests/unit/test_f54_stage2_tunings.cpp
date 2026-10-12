/*
==============================================================================
    F54 stage 2: a non-octave tuning that keeps its exact pitch everywhere.
    Resource cost: two 8-second offline renders (memory and one WAV in an owned
    temp folder), YIN on 8 sub-second windows each, JSON round trips, and one
    small MIDI file. No GUI, plugin scan or live audio callback.

    Expected frequencies come from f(k) = 220 x 3^(k/13), computed here by
    hand in expectedEd3Hz() -- never by TuningMath, the production helper.
    Measurement window per note: onset + 150 ms to note-off - 100 ms (the
    declared onset and release exclusion); median of confident YIN frames.
==============================================================================
*/
#include <catch2/catch_test_macros.hpp>
#include <agent/CollaborationProposals.h>
#include <agent/FocusedMusicalContext.h>
#include <agent/MusicalOptions.h>
#include <engine/OfflineRenderService.h>
#include <engine/PitchAnalyzer.h>
#include <shadow/ShadowState.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include "f54_fixtures.h"
#include <algorithm>
#include <cmath>
#include <numeric>

using namespace MusiqueBox;
using namespace F54Fixtures;

namespace {
constexpr int kRate = 44100;
juce::var obj() { return juce::var(new juce::DynamicObject()); }
void put(juce::var& v, const char* k, const juce::var& x) { v.getDynamicObject()->setProperty(k, x); }

/** Runs the tuning through the one shared route a person or agent uses, then keeps it (one Undo). */
void tuneThroughService(ProjectState& song, UndoStack& history) {
    MusicalOptionStore::instance().clearForTests(); CollaborationWorkspace::instance().clearForTests();
    auto c = obj(); auto t = obj(); put(t, "builtin", "ed3_13"); put(t, "reference_frequency_hz", kEd3ReferenceHz);
    put(c, "tuning", t);
    juce::Array<juce::var> degrees; for (int d : ed3Degrees()) degrees.add(d);
    put(c, "degrees", degrees);
    auto r = obj(); put(r, "operation", "map_tuning_degrees"); put(r, "hard_constraints", c);
    put(r, "source_revision", juce::String(focusedSongRevision(song)));
    put(r, "selection_revision", juce::String(focusedSelectionRevision(song)));
    const auto result = MusicalOptionStore::instance().request(song, r);
    INFO(result.error); REQUIRE(result);
    auto pick = obj(); put(pick, "result_id", result.data.getProperty("result_id", "")); put(pick, "candidate_id", "A");
    const auto proposal = MusicalOptionStore::instance().submit(song, pick);
    INFO(proposal.error); REQUIRE(proposal);
    const auto kept = CollaborationWorkspace::instance().accept(proposal.data.getProperty("proposal_id", "").toString().toStdString(), song, history);
    INFO(kept.error); REQUIRE(kept);
}

double soundingHz(const MidiNote& n) { return 440.0 * std::pow(2.0, (n.pitch - 69) / 12.0 + n.pitchOffsetCents / 1200.0); }
double centsBetween(double a, double b) { return 1200.0 * std::log2(a / b); }

double medianHz(const juce::AudioBuffer<float>& audio, double startSec, double endSec) {
    const int first = static_cast<int>(startSec * kRate), count = static_cast<int>((endSec - startSec) * kRate);
    juce::AudioBuffer<float> window(1, count);
    window.copyFrom(0, 0, audio, 0, first, count);
    const auto profile = PitchAnalyzer::analyzeBuffer(window, kRate, "f54", "ed3");
    std::vector<double> voiced;
    for (const auto& f : profile.frames) if (f.f0Hz > 0 && f.confidence >= 0.65f) voiced.push_back(f.f0Hz);
    REQUIRE(voiced.size() >= 5);
    std::sort(voiced.begin(), voiced.end());
    return voiced[voiced.size() / 2];
}

/** Every note within +-3 cents of the hand-computed 13-ED3 frequency, over its stable window. */
void requireRenderedSteps(const juce::AudioBuffer<float>& audio) {
    for (size_t i = 0; i < ed3Degrees().size(); ++i) {
        const double onset = static_cast<double>(i);                 // 2 beats at 120 bpm
        const double hz = medianHz(audio, onset + 0.15, onset + 0.90 - 0.10);
        INFO("note " << i << " degree " << ed3Degrees()[i] << " measured " << hz << " expected " << expectedEd3Hz(ed3Degrees()[i]));
        REQUIRE(std::abs(centsBetween(hz, expectedEd3Hz(ed3Degrees()[i]))) <= 3.0);
    }
}

juce::AudioBuffer<float> decodeWav(const juce::File& file) {
    juce::AudioFormatManager formats; formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    REQUIRE(reader != nullptr);
    REQUIRE(static_cast<int>(reader->sampleRate) == kRate);
    juce::AudioBuffer<float> audio(1, static_cast<int>(reader->lengthInSamples));
    REQUIRE(reader->read(&audio, 0, audio.getNumSamples(), 0, true, false));
    return audio;
}

void requireExactSteps(const ProjectState& song) {
    const auto& notes = song.tracks[0].regions[0].midiNotes;
    for (size_t i = 0; i < notes.size(); ++i) {
        REQUIRE(notes[i].tuningSystemId == "ed3_13");
        REQUIRE(notes[i].tuningDegree == ed3Degrees()[i]);
        REQUIRE(std::abs(centsBetween(soundingHz(notes[i]), expectedEd3Hz(ed3Degrees()[i]))) < 1e-6);
    }
    REQUIRE(song.tuningSystems.size() == 1);
    REQUIRE(song.tuningSystems[0].periodNumerator == 3);
    REQUIRE(song.tuningSystems[0].periodDenominator == 1);
    REQUIRE(song.tuningSystems[0].degreeCount == 13);
    REQUIRE(song.tuningSystems[0].referenceFrequencyHz == kEd3ReferenceHz);
    REQUIRE(song.tuningSystems[0].mappingVersion == "f54.tuning.1");
}

std::vector<std::pair<long long, long long>> ratiosOf(const juce::var& entry) {
    std::vector<std::pair<long long, long long>> out;
    if (auto* list = entry.getProperty("ratios", {}).getArray())
        for (const auto& r : *list) {
            const auto parts = juce::StringArray::fromTokens(r.toString(), "/", "");
            out.push_back({parts[0].getLargeIntValue(), parts[1].getLargeIntValue()});
        }
    return out;
}

bool onlyPrimes(long long n, std::initializer_list<long long> primes) {
    for (long long p : primes) while (n % p == 0) n /= p;
    return n == 1;
}

juce::var tuningsTable() {
    auto file = juce::File::getCurrentWorkingDirectory().getChildFile("assets/theory/tunings.json");
    REQUIRE(file.existsAsFile());
    return juce::JSON::parse(file);
}
juce::var tuningEntry(const juce::var& table, const char* key) {
    for (const auto& t : *table.getProperty("tunings", {}).getArray())
        if (t.getProperty("key", "").toString() == key) return t;
    FAIL("missing tuning " << key);
    return {};
}
} // namespace

TEST_CASE("F54 s2: 13-ED3 steps sound within 3 cents of 220 x 3^(k/13) through save, reopen, Undo and export", "[f54][audio]") {
    auto song = ed3Song(); UndoStack history;
    tuneThroughService(song, history);
    requireExactSteps(song);

    // Save and reopen: the exact cents and the step identity come back unchanged.
    const auto saved = serializeProject(song, 0.0, false);
    ProjectState reopened; std::string error;
    INFO(error); REQUIRE(deserializeProject(saved, reopened, &error));
    requireExactSteps(reopened);

    // Undo returns the plain line; Redo brings the exact steps back.
    REQUIRE(history.undo(song));
    REQUIRE(song.tracks[0].regions[0].midiNotes[0].pitch == 57);
    REQUIRE(song.tracks[0].regions[0].midiNotes[0].tuningSystemId.empty());
    REQUIRE(song.tuningSystems.empty());
    REQUIRE(history.redo(song));
    requireExactSteps(song);

    OfflineRenderParams params; params.startBeat = 0; params.endBeat = 16; params.sampleRate = kRate;
    const auto rendered = OfflineRenderService::renderToBuffer(reopened, params);
    REQUIRE(rendered.success);
    requireRenderedSteps(rendered.buffer);

    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("ToccoF54_" + juce::Uuid().toString());
    REQUIRE(folder.createDirectory());
    const auto wav = folder.getChildFile("ed3.wav");
    const auto exported = OfflineRenderService::renderToFile(reopened, params, wav.getFullPathName().toStdString(), 24);
    INFO(exported.errorMessage); REQUIRE(exported.success);
    requireRenderedSteps(decodeWav(wav));

    ExportMidiFileCommand midi(folder.getChildFile("ed3.mid").getFullPathName().toStdString());
    REQUIRE(midi.execute(reopened));
    REQUIRE(midi.roundedNoteCount() == 8);
    REQUIRE(midi.getResultMessage().find("8 notes are tuned between piano keys") != std::string::npos);
    REQUIRE(folder.deleteRecursively());
    MusicalOptionStore::instance().clearForTests(); CollaborationWorkspace::instance().clearForTests();
}

TEST_CASE("F54 s2: the tuning table's cents follow from its ratios, and each name matches its primes", "[f54]") {
    const auto table = tuningsTable();
    for (const char* key : {"just_intonation_major", "pythagorean"}) {
        const auto entry = tuningEntry(table, key);
        const auto ratios = ratiosOf(entry);
        const auto* cents = entry.getProperty("cents", {}).getArray();
        REQUIRE(ratios.size() == 12); REQUIRE(cents->size() == 12);
        for (size_t i = 0; i < ratios.size(); ++i) {
            const double expected = 1200.0 * std::log2(static_cast<double>(ratios[i].first) / static_cast<double>(ratios[i].second));
            REQUIRE(std::abs(static_cast<double>(cents->getReference(static_cast<int>(i))) - expected) <= 0.001);
        }
    }
    bool usesFive = false;
    for (const auto& [n, d] : ratiosOf(tuningEntry(table, "just_intonation_major"))) {
        REQUIRE(onlyPrimes(n, {2, 3, 5})); REQUIRE(onlyPrimes(d, {2, 3, 5}));
        usesFive = usesFive || n % 5 == 0 || d % 5 == 0;
    }
    REQUIRE(usesFive);   // five-limit: not Pythagorean, whatever an old description said
    for (const auto& [n, d] : ratiosOf(tuningEntry(table, "pythagorean"))) { REQUIRE(onlyPrimes(n, {2, 3})); REQUIRE(onlyPrimes(d, {2, 3})); }
    REQUIRE_FALSE(tuningEntry(table, "just_intonation_major").getProperty("description", "").toString().startsWith("Pythagorean"));
}

TEST_CASE("F54 s2: older songs load unchanged; a malformed tuning or step refuses the load by name", "[f54]") {
    auto plain = ed3Song();
    const auto json = serializeProject(plain, 0.0, false);
    REQUIRE(json.find("tuning_system_id") == std::string::npos);   // ordinary notes save exactly as before F54
    REQUIRE(json.find("tuning_systems") == std::string::npos);
    ProjectState loaded; std::string error;
    REQUIRE(deserializeProject(json, loaded, &error));
    REQUIRE(loaded.tuningSystems.empty());

    auto tuned = ed3Song(); UndoStack history;
    tuneThroughService(tuned, history);
    auto text = juce::String(serializeProject(tuned, 0.0, false));
    const auto flat = text.replace("\"period_numerator\": 3", "\"period_numerator\": 1");
    REQUIRE(flat != text);
    ProjectState refused;
    REQUIRE_FALSE(deserializeProject(flat.toStdString(), refused, &error));
    REQUIRE(error.find("period ratio above 1:1") != std::string::npos);
    const auto fractional = text.replace("\"tuning_degree\": 2", "\"tuning_degree\": 2.5");
    REQUIRE(fractional != text);
    REQUIRE_FALSE(deserializeProject(fractional.toStdString(), refused, &error));
    REQUIRE(error.find("tuning step") != std::string::npos);
    MusicalOptionStore::instance().clearForTests(); CollaborationWorkspace::instance().clearForTests();
}

TEST_CASE("F54 s2: the committed demonstration songs open and carry what they claim", "[f54]") {
    const auto folder = juce::File::getCurrentWorkingDirectory().getChildFile("assets/demos/f54");
    for (const char* name : {"F54 Conventional 8 Bars.tocco", "F54 Thirteen Steps of 3-1.tocco"}) {
        const auto file = folder.getChildFile(name);
        INFO(name); REQUIRE(file.existsAsFile());
        ProjectState song; std::string error;
        INFO(error); REQUIRE(deserializeProject(file.loadFileAsString().toStdString(), song, &error));
        if (juce::String(name).contains("Thirteen")) requireExactSteps(song);
        else {
            REQUIRE(song.tracks.size() == 2);
            REQUIRE(song.tracks[0].regions[0].midiNotes.size() == 32);
            REQUIRE(song.tracks[1].regions[0].midiNotes.size() == 32);
        }
    }
}

TEST_CASE("F54 s2: write the demonstration songs", "[.f54-write-demos]") {
    const auto folder = juce::File::getCurrentWorkingDirectory().getChildFile("assets/demos/f54");
    REQUIRE(folder.createDirectory());
    auto conventional = conventionalSong(); selectRegion(conventional, "trk_keys", "keys_8bars");
    REQUIRE(folder.getChildFile("F54 Conventional 8 Bars.tocco").replaceWithText(juce::String(serializeProject(conventional, 0.0, false))));
    auto ed3 = ed3Song(); UndoStack history;
    tuneThroughService(ed3, history);
    REQUIRE(folder.getChildFile("F54 Thirteen Steps of 3-1.tocco").replaceWithText(juce::String(serializeProject(ed3, 0.0, false))));
    MusicalOptionStore::instance().clearForTests(); CollaborationWorkspace::instance().clearForTests();
}
