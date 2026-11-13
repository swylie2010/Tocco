/*
==============================================================================
    F55 stage 2: two audibly different packs, proven against hand-written music facts.
    Resource cost: in-memory 8-bar songs; about 100 small pack runs (each a few
    hundred notes); four 8-second offline renders of a sine synth at 44.1 kHz;
    one temp folder with a save, a version checkpoint and an archive.

    Independent expectations (never read from production code):
      - onset grids per bar written by hand: straight eighths, straight off-beats,
        swung "Charleston" (0 and 1 + 2/3), swung pushes (1, 2 + 2/3, 3 + 2/3);
      - the chord in each bar (C, Am, F, G) and its bass pitch class;
      - the lowest melody note sounding at every moment (f55_fixtures.h);
      - each parameter's measurable property, computed here from the notes;
      - rendered onsets found by a level detector on the decoded audio.
==============================================================================
*/
#include <catch2/catch_test_macros.hpp>
#include "CollaborationTestHelpers.h"
#include <agent/CollaborationPreview.h>
#include <agent/CollaborationProposals.h>
#include <agent/FocusedMusicalContext.h>
#include <agent/MusicalOptions.h>
#include <engine/OfflineRenderService.h>
#include <packs/StylePackStore.h>
#include <theory/PackRecipe.h>
#include <state/PublishService.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include "f55_fixtures.h"
#include <chrono>
#include <cmath>
#include <numeric>
#include <thread>

using namespace MusiqueBox;
using namespace F55Fixtures;

namespace {
constexpr const char* kGroove = "tocco.straight-electronic-groove";
constexpr const char* kComping = "tocco.swung-small-ensemble-comping";

struct Clean {
    Clean() { MusicalOptionStore::instance().clearForTests(); CollaborationWorkspace::instance().clearForTests(); }
    ~Clean() { MusicalOptionStore::instance().clearForTests(); CollaborationWorkspace::instance().clearForTests(); }
};

struct Note { int pitch; double start, length; float velocity; };

juce::var request(const ProjectState& song, const std::string& pack, const std::map<std::string, std::string>& choices, uint32_t seed) {
    juce::DynamicObject::Ptr req = new juce::DynamicObject(), c = new juce::DynamicObject(), p = new juce::DynamicObject(), roles = new juce::DynamicObject();
    req->setProperty("operation", "apply_style_pack");
    req->setProperty("source_revision", juce::String(focusedSongRevision(song)));
    req->setProperty("selection_revision", juce::String(focusedSelectionRevision(song)));
    for (const auto& [k, v] : choices) p->setProperty(juce::Identifier(k), juce::String(v));
    c->setProperty("pack_id", juce::String(pack)); c->setProperty("parameters", juce::var(p.get()));
    req->setProperty("hard_constraints", juce::var(c.get()));
    roles->setProperty("trk_keys", "harmony"); roles->setProperty("trk_lead", "melody");
    req->setProperty("track_roles", juce::var(roles.get()));
    req->setProperty("seed", static_cast<juce::int64>(seed));
    return juce::var(req.get());
}

/** Runs the pack, sends option `alt` to review and returns the proposal id ("" + error when refused). */
std::string propose(ProjectState& song, const std::string& pack, const std::string& alt,
                    const std::map<std::string, std::string>& choices = {}, uint32_t seed = 11, std::string* error = nullptr) {
    const auto result = MusicalOptionStore::instance().request(song, request(song, pack, choices, seed));
    if (!result) { if (error) *error = result.error; return {}; }
    juce::DynamicObject::Ptr args = new juce::DynamicObject();
    args->setProperty("result_id", result.data.getProperty("result_id", ""));
    args->setProperty("candidate_id", juce::String(alt));
    const auto sent = MusicalOptionStore::instance().submit(song, juce::var(args.get()));
    if (!sent) {
        if (error) *error = sent.error + " | unsupported: " + juce::JSON::toString(result.data.getProperty("unsupported", {}), true).toStdString();
        return {};
    }
    return sent.data.getProperty("proposal_id", "").toString().toStdString();
}

std::vector<Note> keysOf(const ProjectState& song) {
    std::vector<Note> out;
    for (const auto& t : song.tracks) if (t.id == "trk_keys")
        for (const auto& r : t.regions) for (const auto& n : r.midiNotes) out.push_back({n.pitch, r.startBeat + n.startBeat, n.lengthBeats, n.velocity});
    std::sort(out.begin(), out.end(), [](const Note& a, const Note& b) { return a.start != b.start ? a.start < b.start : a.pitch < b.pitch; });
    return out;
}

/** Each parameter trial starts from the same song; F56 separately stresses retained history. */
std::vector<Note> optionNotes(ProjectState song, const std::string& pack, const std::string& alt,
                              const std::map<std::string, std::string>& choices = {}, uint32_t seed = 11) {
    std::string error;
    const auto id = propose(song, pack, alt, choices, seed, &error);
    INFO(pack << " option " << alt << ": " << error);
    REQUIRE_FALSE(id.empty());
    const auto notes = keysOf(CollaborationWorkspace::instance().find(id)->candidate);
    // F56 persists pending work: explicitly dismiss this inspected fixture before the next trial.
    REQUIRE(CollaborationWorkspace::instance().reject(id, song));
    CollaborationWorkspace::instance().clearForTests();
    return notes;
}

std::vector<double> onsets(const std::vector<Note>& notes) {
    std::vector<double> t;
    for (const auto& n : notes) if (t.empty() || std::abs(t.back() - n.start) > 1e-6) t.push_back(n.start);
    return t;
}

/** Hand-written grid: the per-bar positions repeated over 8 bars of 4 beats. */
std::vector<double> grid(std::initializer_list<double> perBar) {
    std::vector<double> t;
    for (int bar = 0; bar < 8; ++bar) for (double p : perBar) t.push_back(bar * 4.0 + p);
    return t;
}

void requireOnsets(const std::vector<Note>& notes, const std::vector<double>& expected) {
    const auto got = onsets(notes);
    REQUIRE(got.size() == expected.size());
    for (size_t i = 0; i < got.size(); ++i) { INFO("onset " << i); REQUIRE(std::abs(got[i] - expected[i]) < 1e-3); }
}

// ---- the measurable properties a parameter promises to change (computed here, not by Tocco) --
double measure(const std::string& property, const std::vector<Note>& notes) {
    if (notes.empty()) return std::nan("");
    double sum = 0.0;
    if (property == "onset_count") return static_cast<double>(onsets(notes).size());
    if (property == "mean_pitch") { for (const auto& n : notes) sum += n.pitch; return sum / notes.size(); }
    if (property == "mean_length") { for (const auto& n : notes) sum += n.length; return sum / notes.size(); }
    if (property == "notes_per_onset") return static_cast<double>(notes.size()) / static_cast<double>(onsets(notes).size());
    if (property == "offbeat_position") {
        int count = 0;
        for (double t : onsets(notes)) { const double f = t - std::floor(t); if (f > 1e-3) { sum += f; ++count; } }
        return count ? sum / count : 0.0;
    }
    float lo = 1.0f, hi = 0.0f; double mean = 0.0;
    for (const auto& n : notes) { lo = std::min(lo, n.velocity); hi = std::max(hi, n.velocity); mean += n.velocity; }
    if (property == "velocity_contrast") return static_cast<double>(hi - lo);
    mean /= notes.size();
    for (const auto& n : notes) sum += (n.velocity - mean) * (n.velocity - mean);
    return std::sqrt(sum / notes.size());   // velocity_spread
}

bool referencesParam(const juce::var& v, const std::string& param) {
    if (auto* o = v.getDynamicObject()) {
        if (o->hasProperty("param") && o->getProperty("param").toString().toStdString() == param) return true;
        for (const auto& p : o->getProperties()) if (referencesParam(p.value, param)) return true;
    }
    if (auto* a = v.getArray()) for (const auto& x : *a) if (referencesParam(x, param)) return true;
    return false;
}

bool waitForFinished(JobQueue& queue, const std::string& id, Job& job) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(40);
    while (std::chrono::steady_clock::now() < deadline) {
        if (queue.getJob(id, job) && job.status != JobStatus::Queued && job.status != JobStatus::Running) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

/** Keep with the F49 checkpoint: preview, approve twice, as the Review window does. */
void keep(ProjectState& song, const std::string& id, UndoStack& history, JobQueue& queue) {
    auto& workspace = CollaborationWorkspace::instance();
    const auto prepared = workspace.preparePreview(id, song, queue);
    INFO(prepared.error); REQUIRE(prepared);
    Job preview;
    REQUIRE(waitForFinished(queue, prepared.data.getProperty("preview_job_id", "").toString().toStdString(), preview));
    INFO(preview.error); REQUIRE(preview.status == JobStatus::Done);
    auto step = workspace.requestAcceptance(id, song, history, queue, true);
    INFO(step.error); REQUIRE(step);
    Job checkpoint;
    REQUIRE(waitForFinished(queue, step.data.getProperty("checkpoint_job_id", "").toString().toStdString(), checkpoint));
    step = finishVerifiedKeep(workspace, id, song, history, queue);
    INFO(step.error); REQUIRE(step);
    REQUIRE(step.data.getProperty("status", "").toString() == "accepted");
    std::string cleanup; removeOwnedCollaborationPreview(preview.resultRef, cleanup);
}

/** Onset times (seconds) found in rendered audio: level rises after at least 20 ms of near-silence. */
std::vector<double> renderedOnsets(const juce::AudioBuffer<float>& audio, double rate) {
    const int hop = static_cast<int>(rate * 0.001);   // 1 ms frames
    std::vector<double> found;
    int quiet = 20;   // the render starts from silence, so a hit at 0.000 s counts too
    for (int start = 0; start + hop <= audio.getNumSamples(); start += hop) {
        double peak = 0.0;
        for (int i = start; i < start + hop; ++i) peak = std::max(peak, static_cast<double>(std::abs(audio.getSample(0, i))));
        if (peak < 0.002) { ++quiet; continue; }
        if (quiet >= 20 && peak > 0.01) found.push_back(start / rate);
        if (peak > 0.01) quiet = 0;
    }
    return found;
}

std::vector<double> renderKeysOnsets(const ProjectState& song, double endBeat) {
    auto keysOnly = song;
    for (auto& t : keysOnly.tracks) if (t.id == "trk_lead") t.isMuted = true;
    OfflineRenderParams params; params.startBeat = 0; params.endBeat = endBeat; params.sampleRate = 44100;
    const auto rendered = OfflineRenderService::renderToBuffer(keysOnly, params);
    REQUIRE(rendered.success);
    return renderedOnsets(rendered.buffer, 44100.0);
}
} // namespace

TEST_CASE("F55 s2: both shipped packs load, and the comping pack was authored without C++ special cases", "[f55]") {
    PackHome home;
    auto& store = StylePackStore::instance();
    REQUIRE(store.find(kGroove) != nullptr);
    REQUIRE(store.find(kComping) != nullptr);
    INFO((store.loadProblems().empty() ? std::string() : store.loadProblems().front()));
    REQUIRE(store.loadProblems().empty());
    // If the extension contract had failed, the second pack would need code keyed to its id.
    for (const auto* file : {"src/theory/PackRecipe.cpp", "src/packs/StylePack.cpp", "src/packs/StylePackStore.cpp", "src/agent/MusicalOptions.cpp"}) {
        auto dir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
        juce::File source;
        for (int hop = 0; hop < 6 && !source.existsAsFile(); ++hop, dir = dir.getParentDirectory()) source = dir.getChildFile(file);
        REQUIRE(source.existsAsFile());
        const auto text = source.loadFileAsString();
        REQUIRE_FALSE(text.contains("swung-small-ensemble"));
        REQUIRE_FALSE(text.contains("straight-electronic"));
    }
}

TEST_CASE("F55 s2: straight and swung are told apart by hand-written onset grids", "[f55]") {
    Clean clean; PackHome home;
    auto song = grooveSong();
    requireOnsets(optionNotes(song, kGroove, "A"), grid({0, 0.5, 1, 1.5, 2, 2.5, 3, 3.5}));
    requireOnsets(optionNotes(song, kGroove, "B"), grid({0.5, 1.5, 2.5, 3.5}));
    const double swung = 2.0 / 3.0;   // triplet swing: the off-beat sits two thirds through the beat
    requireOnsets(optionNotes(song, kComping, "A"), grid({0, 1 + swung}));
    requireOnsets(optionNotes(song, kComping, "B"), grid({1, 2 + swung, 3 + swung}));
}

TEST_CASE("F55 s2: the accompaniment stays under the melody, keeps its chords, and the melody is never touched", "[f55]") {
    Clean clean; PackHome home;
    auto song = grooveSong();
    for (const char* pack : {kGroove, kComping}) for (const char* alt : {"A", "B"}) {
        const auto notes = optionNotes(song, pack, alt);
        INFO(pack << " " << alt);
        REQUIRE_FALSE(notes.empty());
        for (const auto& n : notes) {
            REQUIRE(n.pitch < lowestMelodyIn(n.start, n.start + n.length));          // accompaniment below lead
            const int bar = static_cast<int>(std::floor(n.start / 4.0 + 1e-9));
            const bool anticipates = std::string(pack) == kComping && std::string(alt) == "B" && n.start - bar * 4.0 > 3.5 && bar < 7;
            REQUIRE(chordClasses(anticipates ? bar + 1 : bar).count(n.pitch % 12) == 1);   // the bar's chord (or the next one, pushed)
        }
    }
    // Pushes: the stroke just before each bar line plays the NEXT chord, bass first.
    const auto pushes = optionNotes(song, kComping, "B");
    static const int bassClass[] = {0, 9, 5, 7};
    for (int bar = 0; bar < 7; ++bar) {
        int lowest = 128;
        for (const auto& n : pushes) if (std::abs(n.start - (bar * 4.0 + 3.0 + 2.0 / 3.0)) < 1e-3) lowest = std::min(lowest, n.pitch);
        INFO("bar " << bar); REQUIRE(lowest < 128);
        REQUIRE(lowest % 12 == bassClass[(bar + 1) % 4]);
    }
}

TEST_CASE("F55 s2: every exposed parameter changes the property it promises", "[f55]") {
    Clean clean; PackHome home;
    auto song = grooveSong();
    for (const char* packId : {kGroove, kComping}) {
        const auto* pack = StylePackStore::instance().find(packId);
        REQUIRE(pack != nullptr);
        for (const auto& param : pack->parameters) {
            for (const auto& alt : pack->alternatives) {
                bool reads = false;
                for (const auto& s : alt.steps) reads = reads || referencesParam(s.args, param.id);
                if (!reads) continue;
                const double base = measure(param.measures, optionNotes(song, packId, alt.id));
                for (const auto& choice : param.choices) {
                    if (choice.id == param.defaultChoice) continue;
                    const double changed = measure(param.measures, optionNotes(song, packId, alt.id, {{param.id, choice.id}}));
                    INFO(packId << " option " << alt.id << " " << param.id << "=" << choice.id << " " << param.measures
                         << ": default " << base << ", chosen " << changed);
                    REQUIRE(std::abs(changed - base) > 1e-6);
                }
            }
        }
    }
}

TEST_CASE("F55 s2: the same seed gives the same edits; the seed is what the human feel follows", "[f55]") {
    Clean clean; PackHome home;
    auto song = grooveSong();
    auto editsOf = [&song](uint32_t seed) {
        const auto id = propose(song, kGroove, "A", {{"feel", "human"}}, seed);
        REQUIRE_FALSE(id.empty());
        const auto json = juce::JSON::toString(CollaborationWorkspace::instance().find(id)->operations, true);
        CollaborationWorkspace::instance().clearForTests();
        return json;
    };
    const auto first = editsOf(5), again = editsOf(5), other = editsOf(6);
    REQUIRE(first == again);
    REQUIRE(first != other);
}
TEST_CASE("F56: a removed pack cannot use its old preview approval", "[f56][f55]") {
    Clean clean; PackHome home; auto& store = StylePackStore::instance();
    auto files = readFolder(shippedPacks().getChildFile("straight-electronic-groove"));
    auto manifest = packJson(files); manifest.getDynamicObject()->setProperty("id", "test.f56-removed");
    setPackJson(files, manifest); const auto folder = home.root.getChildFile("source"); writeFolder(folder, files);
    REQUIRE(store.install(folder)); auto song = grooveSong();
    song.projectFilePath = home.root.getChildFile("song.tocco").getFullPathName().toStdString();
    const auto before = focusedSongRevision(song); const auto id = propose(song, "test.f56-removed", "A");
    REQUIRE_FALSE(id.empty()); UndoStack undo; JobQueue queue; auto& w = CollaborationWorkspace::instance();
    const auto request = w.preparePreview(id, song, queue); REQUIRE(request); Job preview;
    REQUIRE(waitForFinished(queue, request.data.getProperty("preview_job_id", "").toString().toStdString(), preview));
    INFO(preview.error); REQUIRE(preview.status == JobStatus::Done); REQUIRE(store.remove("test.f56-removed"));
    const auto refused = finishVerifiedKeep(w, id, song, undo, queue);
    REQUIRE_FALSE(refused); REQUIRE(refused.error.find("was removed") != std::string::npos);
    REQUIRE(focusedSongRevision(song) == before); REQUIRE(song.collaborationDecisions.empty());
    REQUIRE(w.reject(id, song, queue)); queue.shutdown();
}

TEST_CASE("F55 s2: a recipe that changes nothing is not offered as an option (metadata-only success fails)", "[f55]") {
    Clean clean; PackHome home;
    auto files = readFolder(shippedPacks().getChildFile("straight-electronic-groove"));
    auto root = packJson(files);
    root.getDynamicObject()->setProperty("id", "test.does-nothing");
    for (auto& alt : *root.getProperty("alternatives", {}).getArray()) {
        juce::DynamicObject::Ptr step = new juce::DynamicObject(), args = new juce::DynamicObject(), reg = new juce::DynamicObject();
        reg->setProperty("low", 36); reg->setProperty("high", 84);
        args->setProperty("register", juce::var(reg.get()));
        step->setProperty("id", "same"); step->setProperty("op", "fold_into_register"); step->setProperty("input", "passage");
        step->setProperty("args", juce::var(args.get()));
        alt.getDynamicObject()->setProperty("steps", juce::Array<juce::var>{juce::var(step.get())});
        alt.getDynamicObject()->setProperty("output", "same");
        alt.getDynamicObject()->setProperty("checks", juce::Array<juce::var>{});
    }
    root.getDynamicObject()->setProperty("parameters", juce::Array<juce::var>{});
    setPackJson(files, root);
    const auto parsed = parseStylePack(files);
    INFO((parsed.problems.empty() ? std::string() : parsed.problems.front()));
    REQUIRE(parsed.ok());
    OperationInput in; std::string error;
    REQUIRE(demonstrationInput(parsed.pack, in, error));
    const auto outcome = runStylePackOperation(in);
    REQUIRE_FALSE(outcome);
    REQUIRE(outcome.refusal.find("made no musical change") != std::string::npos);
}

TEST_CASE("F55 s2: rendered audio puts straight and swung onsets where the grids say, the same way twice", "[f55][audio]") {
    Clean clean; PackHome home;
    UndoStack history; JobQueue queue;
    const auto folder = home.root.getChildFile("render"); REQUIRE(folder.createDirectory());
    for (const char* pack : {kGroove, kComping}) {
        auto song = grooveSong();
        song.projectFilePath = folder.getChildFile(juce::String(pack) + ".tocco").getFullPathName().toStdString();
        keep(song, propose(song, pack, "A"), history, queue);
        const auto heard = renderKeysOnsets(song, 16.0);
        const auto again = renderKeysOnsets(song, 16.0);
        REQUIRE(heard == again);
        // 120 bpm: one beat = 0.5 s. Hand-written grids for the first four bars.
        std::vector<double> expected;
        for (int bar = 0; bar < 4; ++bar)
            for (double p : std::string(pack) == kGroove ? std::vector<double>{0, 0.5, 1, 1.5, 2, 2.5, 3, 3.5} : std::vector<double>{0, 1 + 2.0 / 3.0})
                expected.push_back((bar * 4.0 + p) * 0.5);
        INFO(pack << ": " << heard.size() << " onsets heard, " << expected.size() << " expected");
        REQUIRE(heard.size() == expected.size());
        for (size_t i = 0; i < heard.size(); ++i) { INFO("onset " << i << " at " << heard[i] << " s"); REQUIRE(std::abs(heard[i] - expected[i]) < 0.006); }
    }
    queue.shutdown();
}

TEST_CASE("F55 s2: both packs survive preview, Keep, Undo/Redo, save/reopen, pack removal and archive reopen", "[f55][audio]") {
    Clean clean; PackHome home;
    auto& store = StylePackStore::instance();
    // A removable copy of each shipped pack (shipped packs cannot be removed).
    for (const char* folderName : {"straight-electronic-groove", "swung-small-ensemble-comping"}) {
        auto files = readFolder(shippedPacks().getChildFile(folderName));
        auto root = packJson(files);
        root.getDynamicObject()->setProperty("id", "test.copy-of-" + juce::String(folderName));
        setPackJson(files, root);
        const auto src = home.root.getChildFile(folderName); writeFolder(src, files);
        const auto installed = store.install(src);
        INFO(installed.error); REQUIRE(installed);
    }
    UndoStack history; JobQueue queue;
    for (const char* folderName : {"straight-electronic-groove", "swung-small-ensemble-comping"}) {
        const std::string packId = "test.copy-of-" + std::string(folderName);
        const auto folder = home.root.getChildFile(juce::String("song-") + folderName); REQUIRE(folder.createDirectory());
        auto song = grooveSong();
        song.projectFilePath = folder.getChildFile("song.tocco").getFullPathName().toStdString();
        const auto before = keysOf(song);
        auto leadOf = [](const ProjectState& s) {
            std::string text;
            for (const auto& n : s.tracks[1].regions[0].midiNotes)
                text += n.id + ":" + std::to_string(n.pitch) + "@" + std::to_string(n.startBeat) + "+" + std::to_string(n.lengthBeats) + ";";
            return text;
        };
        const auto leadBefore = leadOf(song);
        const auto id = propose(song, packId, "B");
        REQUIRE_FALSE(id.empty());
        const auto expected = keysOf(CollaborationWorkspace::instance().find(id)->candidate);
        keep(song, id, history, queue);
        REQUIRE(keysOf(song).size() == expected.size());
        REQUIRE(leadOf(song) == leadBefore);   // the melody, note for note
        REQUIRE(song.collaborationDecisions.size() == 1);
        const auto generator = juce::JSON::parse(juce::String(song.collaborationDecisions[0].generatorJson));
        REQUIRE(generator.getProperty("pack_id", "").toString().toStdString() == packId);
        REQUIRE(generator.getProperty("pack_version", "").toString() == juce::String(store.find(packId)->version));   // R38: the groove pack is 1.0.1
        REQUIRE(generator.getProperty("pack_sha256", "").toString().length() == 64);
        REQUIRE(generator.getProperty("alternative", "").toString() == "B");
        REQUIRE(static_cast<int>(generator.getProperty("seed", 0)) == 11);
        // Undo / Redo
        REQUIRE(history.undo(song));
        REQUIRE(keysOf(song).size() == before.size());
        REQUIRE(history.redo(song));
        REQUIRE(keysOf(song).size() == expected.size());
        // Save and reopen
        ProjectState reopened; std::string error;
        REQUIRE(deserializeProject(serializeProject(song, 0.0, false), reopened, &error));
        REQUIRE(keysOf(reopened).size() == expected.size());
        REQUIRE(reopened.collaborationDecisions[0].generatorJson == song.collaborationDecisions[0].generatorJson);
        // Remove the pack: the kept notes and the record stay; new options from it are refused by name.
        const auto removed = store.remove(packId);
        INFO(removed.error); REQUIRE(removed);
        REQUIRE(keysOf(song).size() == expected.size());
        std::string refused;
        REQUIRE(propose(song, packId, "A", {}, 11, &refused).empty());
        REQUIRE(refused.find("No style pack '" + packId + "' is installed") != std::string::npos);
        // Archive, then reopen the archived copy.
        ArchiveParams params; params.destinationFolder = folder.getFullPathName().toStdString(); params.archiveName = "F55Archive";
        const auto archived = PublishService::archiveProject(song, params);
        INFO(archived.errorMessage); REQUIRE(archived.success);
        ProjectState fromArchive;
        REQUIRE(deserializeProject(juce::File(archived.projectFilePath).loadFileAsString().toStdString(), fromArchive, &error));
        REQUIRE(keysOf(fromArchive).size() == expected.size());
        REQUIRE(fromArchive.collaborationDecisions[0].generatorJson == song.collaborationDecisions[0].generatorJson);
        // Ordinary editing still works on the pack's notes: a recommendation never locks anything.
        const auto& first = song.tracks[0].regions[0].midiNotes.front();
        UpdateMidiNoteCommand edit(first.id, first.pitch - 12, first.startBeat, first.lengthBeats, first.velocity, 0.0);
        REQUIRE(edit.execute(song));
    }
    queue.shutdown();
}

// ---- R38 (Claude2's 0.1.6 test): held chords voiced G4-D#5, no MIDI melody (the vocal is audio) ----
namespace {
/** Claude2's keys region k010: 8 bars, Cm7 / F9 held, four notes each, voiced G4 to D#5. */
ProjectState highChordsSong() {
    ProjectState song; song.projectId = "r38_high_chords"; song.bpm = 120;
    Track keys; keys.id = "trk_keys"; keys.name = "Keys";
    Region chords; chords.id = "k010"; chords.name = "Cm7 F9"; chords.startBeat = 0; chords.lengthBeats = 32;
    const std::vector<std::vector<int>> voicings = {{67, 70, 72, 75}, {67, 69, 72, 75}};   // Cm7, F9 (no root)
    for (int bar = 0; bar < 8; ++bar)
        for (size_t v = 0; v < 4; ++v)
            chords.midiNotes.push_back({"c" + std::to_string(bar) + "_" + std::to_string(v), voicings[bar % 2][v], bar * 4.0, 4.0, 0.7f});
    keys.regions.push_back(chords);
    song.tracks = {keys};
    song.nextNoteId = 1000;
    ProjectState loaded; std::string error;
    deserializeProject(serializeProject(song, 0.0, false), loaded, &error);
    loaded.selection.clear();
    loaded.selection.selectedTrackIds = {"trk_keys"};
    loaded.selection.selectedRegionIds = {"k010"};
    return loaded;
}

/** Option `alt` of the groove pack at one register, keys only as harmony. Output: its keys notes, or empty + `error`. */
std::vector<Note> grooveKeysOnly(ProjectState song, const std::string& alt, const std::string& registerChoice, std::string& error) {
    auto req = request(song, kGroove, {{"register", registerChoice}}, 11);
    juce::DynamicObject::Ptr roles = new juce::DynamicObject();
    roles->setProperty("trk_keys", "harmony");
    req.getDynamicObject()->setProperty("track_roles", juce::var(roles.get()));
    const auto result = MusicalOptionStore::instance().request(song, req);
    if (!result) { error = result.error; return {}; }
    juce::DynamicObject::Ptr args = new juce::DynamicObject();
    args->setProperty("result_id", result.data.getProperty("result_id", ""));
    args->setProperty("candidate_id", juce::String(alt));
    const auto sent = MusicalOptionStore::instance().submit(song, juce::var(args.get()));
    if (!sent) { error = sent.error + " | unsupported: " + juce::JSON::toString(result.data.getProperty("unsupported", {}), true).toStdString(); return {}; }
    const auto id = sent.data.getProperty("proposal_id", "").toString().toStdString();
    const auto notes = keysOf(CollaborationWorkspace::instance().find(id)->candidate);
    CollaborationWorkspace::instance().reject(id, song);
    CollaborationWorkspace::instance().clearForTests();
    return notes;
}
} // namespace

TEST_CASE("R38 N48/N49: on chords voiced above middle C, the groove pack makes option B, and 'high' sits higher than 'middle'", "[f55][r38]") {
    Clean clean; PackHome home;
    const auto song = highChordsSong();
    std::map<std::string, double> meanA;
    for (const char* reg : {"low", "middle", "high"}) {
        for (const char* alt : {"A", "B"}) {
            std::string error;
            const auto notes = grooveKeysOnly(song, alt, reg, error);
            INFO("register " << reg << ", option " << alt << ": " << error);
            CHECK_FALSE(notes.empty());   // N48: B answered "No open_position voicing fits every declared limit"
            if (std::string(alt) == "A" && !notes.empty()) meanA[reg] = measure("mean_pitch", notes);
        }
    }
    INFO("mean pitch of option A: low " << meanA["low"] << ", middle " << meanA["middle"] << ", high " << meanA["high"]);
    CHECK(meanA["high"] > meanA["middle"] + 3);   // N49: high gave the same notes as middle
    CHECK(meanA["middle"] > meanA["low"] + 3);
}
