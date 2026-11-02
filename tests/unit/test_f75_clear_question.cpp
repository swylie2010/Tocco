/** F75 stage 1: a question, the person's exact answer and later clarifications are saved
 * with the song and kept apart from Keep/Reject/Defer. Cost: JSON copies, one offline
 * preview render (a few seconds) and an offscreen CollaborationPanel; no device, model
 * or network. Expected values are the literal words and choices written into each
 * fixture, not anything derived from the implementation. */
#include <catch2/catch_test_macros.hpp>
#include <agent/CollaborationComparisons.h>
#include <agent/CollaborationHistory.h>
#include <agent/CollaborationProposals.h>
#include <agent/FocusedMusicalContext.h>
#include <state/UndoStack.h>
#include <state/ProjectPersistence.h>
#include <shadow/ShadowState.h>
#include <ui/CollaborationPanel.h>
#include <packs/StylePackStore.h>
#include <algorithm>
#include <chrono>
#include <thread>
using namespace MusiqueBox;
namespace {
const char* kQuestion = "Which passage would you sing over today?";
const char* kWords = "the original, for singing over today";
juce::var json(const char* s) { return juce::JSON::parse(s); }
ProjectState song() {
    ProjectState p; p.projectId = "f75-song";
    Track t; t.id = "keys"; t.name = "Keys"; Region r; r.id = "chorus"; r.name = "Chorus"; r.lengthBeats = 8;
    r.midiNotes = {{"melody", 72, 0, 2}, {"accompaniment", 48, 0, 2}};
    t.regions.push_back(r); p.tracks.push_back(t);
    p.selection.selectedTrackIds = {"keys"}; p.selection.selectedRegionIds = {"chorus"}; return p;
}
std::string concern(ProjectState& p) {
    CollaborationHistoryCommand c("create", json(R"({"wording":"Make room for my voice; keep the melody.","author":"Sowily","start_beat":0,"end_beat":8,"protected_ids":["melody"]})"));
    REQUIRE(c.execute(p)); return c.getCreatedId();
}
std::string submit(ProjectState& p) {
    auto data = json(R"({"author":"native fixture","concern":"Make room for my voice; keep the melody.","explanation":"Lower the accompaniment","expected_effect":"More room above the keys","range_start_beat":0,"range_end_beat":8,"operations":[{"command_name":"update_midi_note","arguments":{"note_id":"accompaniment","pitch":43,"start_beat":0,"length_beats":2,"velocity":0.8}}]})");
    data.getDynamicObject()->setProperty("source_revision", juce::String(focusedSongRevision(p)));
    data.getDynamicObject()->setProperty("selection_revision", juce::String(focusedSelectionRevision(p)));
    auto r = CollaborationWorkspace::instance().submit(p, data); INFO(r.error); REQUIRE(r);
    return r.data.getProperty("proposal_id", "").toString().toStdString();
}
juce::var request(const ProjectState& p, const char* action) {
    juce::var v(new juce::DynamicObject());
    v.getDynamicObject()->setProperty("project_id", juce::String(p.projectId));
    v.getDynamicObject()->setProperty("source_revision", juce::String(focusedSongRevision(p)));
    v.getDynamicObject()->setProperty("action", action); return v;
}
void set(juce::var& v, const char* k, const juce::var& x) { v.getDynamicObject()->setProperty(k, x); }
std::string ask(ProjectState& p, UndoStack& undo, JobQueue& queue, const std::string& option, const std::string& intention) {
    auto a = request(p, "ask"); set(a, "question", kQuestion); set(a, "use_case", "singing over it today");
    set(a, "asked_by", "fixture"); set(a, "intention_id", juce::String(intention));
    set(a, "proposal_ids", juce::Array<juce::var>{juce::String(option)});
    const auto r = recordComparison(p, undo, queue, a); INFO(r.error); REQUIRE(r);
    return r.data.getProperty("comparison_id", "").toString().toStdString();
}
ProposalResult respond(ProjectState& p, UndoStack& undo, JobQueue& queue, const std::string& id,
    const char* choice, const char* words, const std::string& option = "") {
    auto a = request(p, "respond"); set(a, "comparison_id", juce::String(id)); set(a, "choice", choice);
    set(a, "words", words); set(a, "responder", "Sowily");
    if (!option.empty()) set(a, "proposal_id", juce::String(option));
    return recordComparison(p, undo, queue, a);
}
juce::var comparison(const ProjectState& p, const std::string& id) {
    const auto root = collaborationHistory(p);   // keep the history alive while its rows are read
    for (const auto& row : *root.getProperty("comparisons", {}).getArray())
        if (row.getProperty("id", "").toString().toStdString() == id) return row;
    return {};
}
juce::var candidate(const ProjectState& p, const std::string& id) {
    const auto root = collaborationHistory(p);   // keep the history alive while its rows are read
    for (const auto& row : *root.getProperty("candidates", {}).getArray())
        if (row.getProperty("id", "").toString().toStdString() == id) return row;
    return {};
}
ProjectState reopen(const ProjectState& p) {
    ProjectState out; std::string error;
    const bool ok = deserializeProject(serializeProject(p, 0.0, false), out, &error); INFO(error); REQUIRE(ok); return out;
}
struct Guard { Guard() { CollaborationWorkspace::instance().clearForTests(); }
    ~Guard() { CollaborationWorkspace::instance().clearForTests(); } };
} // namespace

TEST_CASE("F75: the question, exact answer and clarification survive reopen beside an unchanged Reject", "[f75]") {
    Guard guard; auto p = song(); const auto intention = concern(p); UndoStack undo; JobQueue queue;
    const auto option = submit(p);
    REQUIRE(CollaborationWorkspace::instance().reject(option, p, queue, "i like the original"));
    const auto id = ask(p, undo, queue, option, intention);
    REQUIRE(respond(p, undo, queue, id, "original", kWords));
    auto c = request(p, "clarify"); set(c, "comparison_id", juce::String(id)); set(c, "author", "Sowily");
    set(c, "words", "I meant which one I would sing over then; it could change after a break.");
    REQUIRE(recordComparison(p, undo, queue, c));
    const auto reopened = reopen(p); const auto row = comparison(reopened, id);
    REQUIRE(row.getProperty("question", "").toString() == kQuestion);
    REQUIRE(row.getProperty("use_case", "").toString() == "singing over it today");
    const auto answer = row.getProperty("responses", {}).getArray()->getFirst();
    REQUIRE(answer.getProperty("words", "").toString() == kWords);
    REQUIRE(answer.getProperty("choice", "").toString() == "original");
    REQUIRE(row.getProperty("clarifications", {}).getArray()->getFirst().getProperty("words", "").toString().startsWith("I meant which one"));
    // The action stays exactly the action: Reject with the person's literal reason, nothing added.
    REQUIRE(candidate(reopened, option).getProperty("status", "").toString() == "rejected");
    REQUIRE(candidate(reopened, option).getProperty("decision_reason", "").toString() == "i like the original");
    REQUIRE(row.getProperty("protected_ids", {}).getArray()->contains(juce::var("melody")));
    queue.shutdown();
}

TEST_CASE("F75: an answer labels nothing it did not say", "[f75]") {
    Guard guard; auto p = song(); const auto intention = concern(p); UndoStack undo; JobQueue queue;
    const auto option = submit(p); const auto id = ask(p, undo, queue, option, intention);
    // Asked but unanswered: no label of any kind exists yet.
    auto handoff = collaborationHandoff(p).getProperty("recent_comparisons", {}).getArray()->getFirst();
    REQUIRE(handoff.getProperty("current_response", {}).toString().contains("nothing is labelled"));
    const auto blank = respond(p, undo, queue, id, "", "");
    REQUIRE_FALSE(blank); REQUIRE(blank.error.find("No response supplies no label") != std::string::npos);
    REQUIRE(comparison(p, id).getProperty("status", "").toString() == "asked");
    REQUIRE(respond(p, undo, queue, id, "original", kWords));
    handoff = collaborationHandoff(p).getProperty("recent_comparisons", {}).getArray()->getFirst();
    // No observation was stated, so none is reported: no defect, taste or quality field appears.
    REQUIRE(handoff.getProperty("current_response", {}).getProperty("observations_stated", {}).getDynamicObject()->getProperties().isEmpty());
    const auto meaning = handoff.getProperty("meaning", "").toString();
    REQUIRE(meaning.contains(kQuestion)); REQUIRE(meaning.contains("not an overall quality verdict"));
    REQUIRE(meaning.contains("not a lasting taste rule"));
    // Still an application action only; the answer did not turn into Keep, Reject or Defer.
    REQUIRE(CollaborationWorkspace::instance().find(option)->status == "prepared");
    queue.shutdown();
}

TEST_CASE("F75: change of mind appends, clarification never overwrites, answers must match the offer", "[f75]") {
    Guard guard; auto p = song(); const auto intention = concern(p); UndoStack undo; JobQueue queue;
    const auto option = submit(p); const auto id = ask(p, undo, queue, option, intention);
    REQUIRE(respond(p, undo, queue, id, "original", kWords));
    REQUIRE(respond(p, undo, queue, id, "option", "after a break, this one", option));
    const auto other = respond(p, undo, queue, id, "option", "", "proposal_not_offered");
    REQUIRE_FALSE(other); REQUIRE(other.error.find("options this question offered") != std::string::npos);
    auto bad = request(p, "respond"); set(bad, "comparison_id", juce::String(id)); set(bad, "choice", "neither");
    set(bad, "responder", "Sowily"); set(bad, "observations", json(R"({"quality":"poor"})"));
    const auto refused = recordComparison(p, undo, queue, bad);
    REQUIRE_FALSE(refused); REQUIRE(refused.error.find("not suitability, defects, taste or usefulness") != std::string::npos);
    const auto responses = comparison(p, id).getProperty("responses", {});
    REQUIRE(responses.getArray()->size() == 2);
    REQUIRE(responses.getArray()->getFirst().getProperty("words", "").toString() == kWords);
    REQUIRE(responses.getArray()->getLast().getProperty("choice", "").toString() == "option");
    auto c = request(p, "clarify"); set(c, "comparison_id", juce::String(id)); set(c, "author", "Sowily");
    set(c, "words", "Both were fine; it depends on the take."); set(c, "kind", "correction");
    REQUIRE(recordComparison(p, undo, queue, c));
    REQUIRE(comparison(p, id).getProperty("responses", {}).getArray()->getFirst().getProperty("words", "").toString() == kWords);
    REQUIRE(comparison(p, id).getProperty("clarifications", {}).getArray()->getFirst().getProperty("kind", "").toString() == "correction");
    queue.shutdown();
}

TEST_CASE("F75: stated observations are kept verbatim and only those kinds", "[f75]") {
    Guard guard; auto p = song(); const auto intention = concern(p); UndoStack undo; JobQueue queue;
    const auto option = submit(p); const auto id = ask(p, undo, queue, option, intention);
    auto a = request(p, "respond"); set(a, "comparison_id", juce::String(id)); set(a, "choice", "no_preference");
    set(a, "responder", "Sowily"); set(a, "observations", json(R"({"defects":"a click at the start of B","usefulness":"","taste":"I like both"})"));
    REQUIRE(recordComparison(p, undo, queue, a));
    const auto stated = comparison(p, id).getProperty("responses", {}).getArray()->getFirst().getProperty("observations", {});
    REQUIRE(stated.getProperty("defects", "").toString() == "a click at the start of B");
    REQUIRE(stated.getProperty("taste", "").toString() == "I like both");
    REQUIRE_FALSE(stated.hasProperty("usefulness"));   // empty words state nothing
    REQUIRE_FALSE(stated.hasProperty("suitability"));
    queue.shutdown();
}

TEST_CASE("F75: asking pins the exact rendered files and plain-language scope", "[f75]") {
    Guard guard; auto p = song(); const auto intention = concern(p); UndoStack undo; JobQueue queue;
    const auto option = submit(p); auto& w = CollaborationWorkspace::instance();
    REQUIRE(w.preparePreview(option, p, queue));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(35); Job job;
    while (std::chrono::steady_clock::now() < deadline
        && !(queue.getJob(w.find(option)->previewJobId, job) && job.status == JobStatus::Done))
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    REQUIRE(job.status == JobStatus::Done);
    const auto evidence = juce::JSON::parse(juce::String(job.resultRef));
    const auto id = ask(p, undo, queue, option, intention);
    const auto offered = comparison(p, id).getProperty("offered", {}).getArray()->getFirst();
    REQUIRE(offered.getProperty("artifact_status", "").toString() == "rendered");
    REQUIRE(offered.getProperty("candidate_sha256", "").toString() == evidence.getProperty("candidate_file", {}).getProperty("sha256", "").toString());
    REQUIRE(offered.getProperty("candidate_sha256", "").toString().length() == 64);
    REQUIRE(offered.getProperty("playback_started", true) == juce::var(false));
    const auto lines = describeComparisonScope(p, comparison(p, id));
    REQUIRE(lines.size() >= 3);
    CHECK(lines[0] == "May change: region \"Chorus\" on \"Keys\", beats 1 to 8.");
    CHECK(lines[1] == "Stays exactly as it was: a note in \"Chorus\".");
    CHECK(lines[2].find("Option A \"More room above the keys\" file #" + offered.getProperty("candidate_sha256", "").toString().substring(0, 8).toStdString()) != std::string::npos);
    // A caller cannot supply its own file identity: the request field is ignored.
    auto forged = request(p, "ask"); set(forged, "question", kQuestion); set(forged, "asked_by", "fixture");
    set(forged, "proposal_ids", juce::Array<juce::var>{juce::String(option)});
    set(forged, "offered", json(R"([{"proposal_id":"x","candidate_sha256":"forged"}])"));
    const auto honest = recordComparison(p, undo, queue, forged); REQUIRE(honest);
    const auto pinned = comparison(p, honest.data.getProperty("comparison_id", "").toString().toStdString());
    REQUIRE(pinned.getProperty("offered", {}).getArray()->getFirst().getProperty("candidate_sha256", "").toString() != "forged");
    queue.shutdown();
}

TEST_CASE("F75: stale or foreign requests refuse and history bounds hold", "[f75]") {
    Guard guard; auto p = song(); const auto intention = concern(p); UndoStack undo; JobQueue queue;
    const auto option = submit(p);
    auto stale = request(p, "ask"); set(stale, "source_revision", "old"); set(stale, "question", kQuestion);
    set(stale, "asked_by", "fixture"); set(stale, "proposal_ids", juce::Array<juce::var>{juce::String(option)});
    REQUIRE_FALSE(recordComparison(p, undo, queue, stale));
    auto foreign = stale; set(foreign, "source_revision", juce::String(focusedSongRevision(p))); set(foreign, "project_id", "another-song");
    REQUIRE_FALSE(recordComparison(p, undo, queue, foreign));
    std::string first;
    for (int i = 0; i < 66; ++i) {
        const auto id = ask(p, undo, queue, option, intention); if (i == 0) first = id;
        REQUIRE(respond(p, undo, queue, id, "not_now", ""));
    }
    const auto root = collaborationHistory(p);
    REQUIRE(root.getProperty("comparisons", {}).getArray()->size() == 64);
    REQUIRE(static_cast<int>(root.getProperty("expired_comparisons", 0)) == 2);
    REQUIRE_FALSE(comparison(p, first).isObject());
    queue.shutdown();
}

TEST_CASE("F75: malformed comparisons refuse to load instead of being discarded", "[f75]") {
    Guard guard; auto p = song(); const auto intention = concern(p); UndoStack undo; JobQueue queue;
    const auto id = ask(p, undo, queue, submit(p), intention); REQUIRE(respond(p, undo, queue, id, "neither", ""));
    auto history = collaborationHistory(p);
    history.getProperty("comparisons", {}).getArray()->getReference(0).getProperty("responses", {}).getArray()
        ->getReference(0).getDynamicObject()->setProperty("choice", "alternatives are poor");
    std::string error;
    REQUIRE_FALSE(validateCollaborationHistory(juce::JSON::toString(history).toStdString(), error));
    REQUIRE(error.find("comparison") != std::string::npos);
    queue.shutdown();
}

TEST_CASE("F75: the pane asks, answers and clarifies without keeping or rejecting", "[f75][gui]") {
    Guard guard; auto p = song(); concern(p); UndoStack undo; JobQueue queue; const auto option = submit(p);
    CollaborationPanel panel(p, undo, queue, nullptr); panel.setSize(620, 660);
    juce::Component* controls[] = {&panel.questionEditor(), &panel.answerWordsEditor(), &panel.clarifyButton(),
        &panel.answerButton("original"), &panel.answerButton("option"), &panel.answerButton("neither"),
        &panel.answerButton("no_preference"), &panel.answerButton("not_now"), &panel.deferButton(), &panel.keepButton()};
    for (const auto* control : controls) {
        REQUIRE(control->isVisible()); REQUIRE(control->getHeight() >= 24);
        REQUIRE(panel.getLocalBounds().contains(control->getBounds()));
    }
    REQUIRE(panel.scopeText().contains("Stays exactly as it was: a note in \"Chorus\"."));
    panel.questionEditor().setText(kQuestion); panel.answerWordsEditor().setText(kWords);
    panel.answerButton("original").onClick();
    const auto id = panel.lastComparisonId(); REQUIRE_FALSE(id.empty());
    REQUIRE(comparison(p, id).getProperty("responses", {}).getArray()->getFirst().getProperty("words", "").toString() == kWords);
    REQUIRE(CollaborationWorkspace::instance().find(option)->status == "prepared");
    REQUIRE(panel.statusText().contains("Nothing was kept or rejected"));
    panel.answerWordsEditor().setText("For today only."); panel.clarifyButton().onClick();
    REQUIRE(comparison(p, id).getProperty("clarifications", {}).getArray()->size() == 1);
    REQUIRE(undo.hasUnsavedChanges());
    p = song(); p.projectId = "another-song"; panel.refresh();
    REQUIRE(panel.lastComparisonId().empty());
    queue.shutdown();
}

TEST_CASE("F75: a question can be recorded later about options saved in an earlier session", "[f75]") {
    Guard guard; auto p = song(); const auto intention = concern(p); UndoStack undo; JobQueue queue;
    const auto option = submit(p);
    REQUIRE(CollaborationWorkspace::instance().reject(option, p, queue, "i like the original"));
    auto reopened = reopen(p); CollaborationWorkspace::instance().clearForTests();   // a fresh process
    auto a = request(reopened, "ask"); set(a, "question", kQuestion); set(a, "asked_by", "fixture");
    set(a, "question_source", "reconstructed"); set(a, "intention_id", juce::String(intention));
    set(a, "proposal_ids", juce::Array<juce::var>{juce::String(option)});
    const auto asked = recordComparison(reopened, undo, queue, a); INFO(asked.error); REQUIRE(asked);
    const auto row = comparison(reopened, asked.data.getProperty("comparison_id", "").toString().toStdString());
    REQUIRE(row.getProperty("question_source", "").toString() == "reconstructed");
    REQUIRE(static_cast<bool>(row.getProperty("offered", {}).getArray()->getFirst().getProperty("from_saved_history", false)));
    REQUIRE_FALSE(recordComparison(reopened, undo, queue, [&] { auto b = a; set(b, "proposal_ids",
        juce::Array<juce::var>{juce::String("never-existed")}); return b; }()));
    queue.shutdown();
}

TEST_CASE("F75: broader-than-passage scope is said in plain words", "[f75]") {
    auto p = song();
    auto row = json(R"({"start_beat":0,"end_beat":8,"affected_ids":["keys"],"protected_ids":[],
        "offered":[{"original_sha256":"","candidate_sha256":"","expanded_scope":false},
                   {"original_sha256":"","candidate_sha256":"","expanded_scope":true}]})");
    const auto lines = describeComparisonScope(p, row);
    REQUIRE(lines[0] == "May change: track \"Keys\", beats 1 to 8.");
    REQUIRE(lines[1] == "Stays exactly as it was: nothing named.");
    REQUIRE(std::find(lines.begin(), lines.end(), "Option B also changes the selected tracks outside these beats.") != lines.end());
    REQUIRE(std::find(lines.begin(), lines.end(), "Option A also changes the selected tracks outside these beats.") == lines.end());
}

TEST_CASE("F75: a loudness-only change is described as one, not as no change", "[f75]") {
    Guard guard; auto p = song();
    auto data = json(R"({"author":"fixture","concern":"Softer accompaniment","explanation":"Play it softer","expected_effect":"Softer","range_start_beat":0,"range_end_beat":8,"operations":[{"command_name":"update_midi_note","arguments":{"note_id":"accompaniment","pitch":48,"start_beat":0,"length_beats":2,"velocity":0.45}}]})");
    set(data, "source_revision", juce::String(focusedSongRevision(p)));
    set(data, "selection_revision", juce::String(focusedSelectionRevision(p)));
    const auto r = CollaborationWorkspace::instance().submit(p, data); INFO(r.error); REQUIRE(r);
    const auto* proposal = CollaborationWorkspace::instance().find(r.data.getProperty("proposal_id", "").toString().toStdString());
    const auto lines = describeProposalChanges(*proposal, p);
    REQUIRE(lines[0].find("velocity 0.80 -> 0.45") != std::string::npos);
}

TEST_CASE("F75 review repair: an agent's question without a concern still records what the options protect", "[f75]") {
    Guard guard; auto p = song(); const auto intention = concern(p); UndoStack undo; JobQueue queue;
    const auto option = submit(p);
    // The agent route sent intention_id "" (the F75 E2E does); the window sends the option's own concern.
    const auto id = ask(p, undo, queue, option, "");
    const auto row = comparison(p, id);
    REQUIRE(row.getProperty("intention_id", "").toString().toStdString() == intention);
    REQUIRE(row.getProperty("protected_ids", {}).getArray()->contains(juce::var("melody")));
    CHECK(describeComparisonScope(p, row)[1] == "Stays exactly as it was: a note in \"Chorus\".");
    // Naming a different concern than the options answer is refused, not silently re-scoped.
    CollaborationHistoryCommand other("create", json(R"({"wording":"Brighter keys.","author":"Sowily","start_beat":0,"end_beat":8})"));
    REQUIRE(other.execute(p));
    auto a = request(p, "ask"); set(a, "question", kQuestion); set(a, "asked_by", "fixture");
    set(a, "intention_id", juce::String(other.getCreatedId()));
    set(a, "proposal_ids", juce::Array<juce::var>{juce::String(option)});
    REQUIRE_FALSE(recordComparison(p, undo, queue, a));
    queue.shutdown();
}

TEST_CASE("F75 review repair: a protected region is never also listed as one that may change", "[f75]") {
    auto p = song();
    // The shape session A met: the concern protected the very region the selection named.
    auto row = json(R"({"start_beat":0,"end_beat":8,"affected_ids":["chorus","keys"],"protected_ids":["chorus"],"offered":[]})");
    const auto lines = describeComparisonScope(p, row);
    REQUIRE(lines[0] == "May change: track \"Keys\", beats 1 to 8.");
    REQUIRE(lines[1] == "Stays exactly as it was: region \"Chorus\" on \"Keys\".");
}

TEST_CASE("F75 review repair: the blind author's pack, as committed, passes every check", "[f75]") {
    // The F55 carryover pack written from the guide alone. Its bytes are pinned in .gitattributes;
    // its expected note counts and fingerprints are its own demo_expected.json, not values from this test.
    auto dir = juce::File::getCurrentWorkingDirectory();
    while (dir.exists() && !dir.getChildFile("tests/fixtures/f75-blind-pack").isDirectory() && dir != dir.getParentDirectory())
        dir = dir.getParentDirectory();
    const auto pack = dir.getChildFile("tests/fixtures/f75-blind-pack");
    REQUIRE(pack.getChildFile("pack.json").existsAsFile());
    const auto checked = StylePackStore::instance().check(pack);
    INFO(checked.error); REQUIRE(checked);
}
