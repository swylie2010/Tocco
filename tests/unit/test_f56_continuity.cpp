/** F56 continuity proofs. Cost: JSON copies, temporary transactions/source files
 * and an offscreen CollaborationPanel. Revised-intention coverage adds six short
 * offline renders; no MainComponent, network or live audio device.
 * Filling 260 durable decisions exceeded 5 seconds (18.148 s in the first Release
 * run): it exercises the actual 256-record retention boundary without lowering it.
 * The protected melody expectations are literal MIDI values, independent of the
 * implementation's hash/serialization arithmetic. */
#include <catch2/catch_test_macros.hpp>
#include <agent/CollaborationHistory.h>
#include <agent/CollaborationProposals.h>
#include <agent/CollaborationFingerprint.h>
#include <agent/FocusedMusicalContext.h>
#include <state/UndoStack.h>
#include <state/CommandVocabulary.h>
#include <state/ProjectPersistence.h>
#include <state/PathUtils.h>
#include <shadow/ShadowState.h>
#include <juce_cryptography/juce_cryptography.h>
#include <ui/CollaborationPanel.h>
#include <chrono>
#include <thread>
using namespace MusiqueBox;
namespace {
juce::var json(const char* s) { return juce::JSON::parse(s); }
ProjectState song() {
    ProjectState p; p.projectId = "f56-song";
    Track t; t.id = "keys"; Region r; r.id = "chorus"; r.lengthBeats = 8;
    r.midiNotes = {{"melody", 72, 0, 2}, {"accompaniment", 48, 0, 2}};
    t.regions.push_back(r); p.tracks.push_back(t);
    p.selection.selectedTrackIds = {"keys"}; p.selection.selectedRegionIds = {"chorus"}; return p;
}
std::string concern(ProjectState& p) {
    CollaborationHistoryCommand c("create", json(R"({"wording":"Make room for my voice; keep the melody.","author":"Sowily","start_beat":0,"end_beat":8,"protected_ids":["melody"]})"));
    const bool remembered = c.execute(p); INFO(c.getErrorMessage()); REQUIRE(remembered); return c.getCreatedId();
}
juce::var option(const ProjectState& p, const char* note = "accompaniment") {
    auto data = json(R"({"author":"native fixture","concern":"Make room for my voice; keep the melody.","explanation":"Lower the accompaniment","expected_effect":"More room above the keys","range_start_beat":0,"range_end_beat":8,"operations":[{"command_name":"update_midi_note","arguments":{"note_id":"accompaniment","pitch":43,"start_beat":0,"length_beats":2,"velocity":0.8}}]})");
    data.getDynamicObject()->setProperty("source_revision", juce::String(focusedSongRevision(p)));
    data.getDynamicObject()->setProperty("selection_revision", juce::String(focusedSelectionRevision(p)));
    data.getProperty("operations", {}).getArray()->getReference(0).getProperty("arguments", {}).getDynamicObject()->setProperty("note_id", note);
    const auto args = data.getProperty("operations", {}).getArray()->getReference(0).getProperty("arguments", {});
    args.getDynamicObject()->setProperty("pitch", p.tracks[0].regions[0].midiNotes[1].pitch == 43 ? 44 : 43);
    return data;
}
std::string submit(ProjectState& p) {
    auto r = CollaborationWorkspace::instance().submit(p, option(p)); INFO(r.error); REQUIRE(r);
    return r.data.getProperty("proposal_id", "").toString().toStdString();
}
juce::var row(const ProjectState& p, const std::string& id) {
    auto history = collaborationHistory(p); auto rows = history.getProperty("candidates", {});
    for (const auto& v : *rows.getArray()) if (v.getProperty("id", "").toString().toStdString() == id) return v;
    return {};
}
struct Guard { Guard() { CollaborationWorkspace::instance().clearForTests(); }
    ~Guard() { CollaborationWorkspace::instance().clearForTests(); } };
void capturePanel(juce::Component& panel) {
    const auto destination = juce::SystemStats::getEnvironmentVariable("TOCCO_F56_EVIDENCE_ROOT", "");
    if (destination.isEmpty()) return;
    try {
        const auto root = juce::File(destination); REQUIRE(root.createDirectory());
        auto output = root.getChildFile("f56-conversation.png").createOutputStream(); REQUIRE(output);
        juce::PNGImageFormat png; REQUIRE(png.writeImageToStream(panel.createComponentSnapshot(panel.getLocalBounds()), *output));
    } catch (...) { FAIL("F56 panel snapshot could not be written"); }
}
void changeConcern(ProjectState& p, const std::string& id, const std::string& change) {
    auto data = json(R"({"wording":"Revised concern","author":"fixture","start_beat":0,"end_beat":8,"protected_ids":["melody"]})");
    data.getDynamicObject()->setProperty("intention_id", juce::String(id));
    if (change == "protected object") data.getProperty("protected_ids", {}).getArray()->add("accompaniment");
    if (change == "declared scope") data.getDynamicObject()->setProperty("end_beat", 4.0);
    CollaborationHistoryCommand command(change == "archived" ? "archive" : "revise", data);
    REQUIRE(command.execute(p));
}
Job finishedPreview(JobQueue& queue, const std::string& id) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(35);
    Job job;
    while (std::chrono::steady_clock::now() < deadline) {
        if (queue.getJob(id, job) && job.status != JobStatus::Queued && job.status != JobStatus::Running) return job;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    FAIL("Revised-intention preview fixture exceeded 35 seconds"); return job;
}
}
TEST_CASE("F56: reject survives reopen, Keep Undo Redo preserve intention and literal melody", "[f56]") {
    Guard guard; auto p = song(); concern(p); UndoStack undo;
    auto& w = CollaborationWorkspace::instance(); const auto no = submit(p), yes = submit(p);
    REQUIRE(w.reject(no, p)); REQUIRE(w.accept(yes, p, undo));
    REQUIRE(findNote(p, "melody").note->pitch == 72);
    REQUIRE(findNote(p, "melody").note->startBeat == 0);
    REQUIRE(findNote(p, "melody").note->lengthBeats == 2);
    REQUIRE(findNote(p, "accompaniment").note->pitch == 43);
    REQUIRE(undo.undo(p)); REQUIRE(findNote(p, "accompaniment").note->pitch == 48);
    REQUIRE(row(p, yes).getProperty("status", "").toString() == "undone");
    REQUIRE(row(p, no).getProperty("status", "").toString() == "rejected");
    REQUIRE(undo.redo(p)); REQUIRE(row(p, yes).getProperty("status", "").toString() == "accepted");
    ProjectState reopened; REQUIRE(deserializeProject(serializeProject(p, 0.0, false), reopened));
    REQUIRE(row(reopened, no).getProperty("status", "").toString() == "rejected");
    auto handoff = collaborationHandoff(reopened);
    REQUIRE(handoff.getProperty("intention", {}).getProperty("wording", "").toString() == "Make room for my voice; keep the melody.");
    REQUIRE(findNote(reopened, "melody").note->pitch == 72);
}
TEST_CASE("F56: protected melody and wrong range fail before audition", "[f56]") {
    Guard guard; auto p = song(); concern(p); auto& w = CollaborationWorkspace::instance();
    const auto refused = w.submit(p, option(p, "melody"));
    REQUIRE_FALSE(refused); REQUIRE(refused.error.find("protected object") != std::string::npos);
    auto wide = option(p); wide.getDynamicObject()->setProperty("range_end_beat", 12.0);
    auto rejected = w.submit(p, wide); REQUIRE_FALSE(rejected);
    REQUIRE(rejected.error.find("declared scope") != std::string::npos);
    REQUIRE(w.pendingCountFor(p.projectId) == 0);
    REQUIRE(findNote(p, "melody").note->pitch == 72);
}
TEST_CASE("F56: submitted operations stay pinned when caller storage changes", "[f56]") {
    Guard guard; auto p = song(); concern(p); auto data = option(p); auto& w = CollaborationWorkspace::instance();
    const auto submitted = w.submit(p, data); REQUIRE(submitted);
    data.getProperty("operations", {}).getArray()->getReference(0).getProperty("arguments", {}).getDynamicObject()->setProperty("pitch", 99);
    submitted.data.getProperty("operations", {}).getArray()->getReference(0).getProperty("arguments", {}).getDynamicObject()->setProperty("pitch", 88);
    UndoStack undo; REQUIRE(w.accept(submitted.data.getProperty("proposal_id", "").toString().toStdString(), p, undo));
    REQUIRE(findNote(p, "accompaniment").note->pitch == 43);
    REQUIRE(findNote(p, "melody").note->pitch == 72);
}
TEST_CASE("F56: revised intention refuses an existing option before render or Keep work", "[f56][f56-revised-intention]") {
    for (const auto& change : {"protected object", "declared scope", "archived"}) {
        INFO(change); Guard guard; auto p = song(); const auto intention = concern(p), id = submit(p);
        const auto revision = focusedSongRevision(p); JobQueue queue; UndoStack undo;
        changeConcern(p, intention, change); REQUIRE(focusedSongRevision(p) == revision);
        auto& w = CollaborationWorkspace::instance(); const auto rendered = w.preparePreview(id, p, queue);
        REQUIRE_FALSE(rendered); REQUIRE(rendered.error.find(change) != std::string::npos);
        REQUIRE(w.find(id)->previewJobId.empty());
        const auto kept = w.requestAcceptance(id, p, undo, queue, true);
        REQUIRE_FALSE(kept); REQUIRE(kept.error.find(change) != std::string::npos);
        REQUIRE(w.find(id)->checkpointJobId.empty()); REQUIRE(w.find(id)->verificationJobId.empty());
        REQUIRE(findNote(p, "accompaniment").note->pitch == 48);
    }
}
TEST_CASE("F56: revised intention refuses cached Original and Option playback", "[f56][gui][f56-revised-intention]") {
    for (const auto& change : {"protected object", "declared scope", "archived"}) {
        INFO(change); Guard guard; auto p = song(); const auto intention = concern(p), id = submit(p);
        JobQueue queue; UndoStack undo; auto& w = CollaborationWorkspace::instance();
        REQUIRE(w.preparePreview(id, p, queue));
        REQUIRE(finishedPreview(queue, w.find(id)->previewJobId).status == JobStatus::Done);
        CollaborationPanel panel(p, undo, queue, nullptr); panel.setSize(620, 408);
        changeConcern(p, intention, change);
        panel.candidateButton().onClick(); REQUIRE(panel.statusText().contains(change));
        panel.originalButton().onClick(); REQUIRE(panel.statusText().contains(change));
        REQUIRE_FALSE(w.preparePreview(id, p, queue));
        REQUIRE(findNote(p, "accompaniment").note->pitch == 48); REQUIRE(w.reject(id, p, queue));
    }
}
TEST_CASE("R31: first collaboration opening and click retain shared refusal without a preview", "[r31][gui]") {
    for (const auto& change : {"protected object", "declared scope", "archived", "stale source"}) {
        INFO(change); Guard guard; auto p = song(); const auto intention = concern(p), id = submit(p);
        if (std::string(change) == "stale source") findNote(p, "accompaniment").note->pitch = 55;
        else changeConcern(p, intention, change);
        auto& workspace = CollaborationWorkspace::instance();
        const auto expected = workspace.validatePreview(id, p); REQUIRE_FALSE(expected);
        JobQueue queue; UndoStack undo; CollaborationPanel panel(p, undo, queue, nullptr);
        REQUIRE(panel.statusText().toStdString() == expected.error);
        panel.originalButton().onClick(); REQUIRE(panel.statusText().toStdString() == expected.error);
        panel.candidateButton().onClick(); REQUIRE(panel.statusText().toStdString() == expected.error);
        REQUIRE(queue.listJobs().empty()); REQUIRE(workspace.find(id)->previewJobId.empty());
    }
}
TEST_CASE("F56: reopened pending choice never restores approval or preview", "[f56]") {
    Guard guard; auto p = song(); concern(p); const auto id = submit(p);
    ProjectState reopened; REQUIRE(deserializeProject(serializeProject(p, 0.0, false), reopened));
    auto& w = CollaborationWorkspace::instance(); w.clearForTests(); w.restoreFor(reopened);
    REQUIRE(w.find(id)); REQUIRE(w.find(id)->status == "unavailable");
    REQUIRE(w.find(id)->previewJobId.empty()); REQUIRE(w.find(id)->checkpointJobId.empty());
    UndoStack history; REQUIRE_FALSE(w.accept(id, reopened, history));
    auto other = song(); other.projectId = "different-song";
    REQUIRE_FALSE(w.inspect(id, other)); REQUIRE(w.reject(id, reopened));
    REQUIRE(row(reopened, id).getProperty("status", "").toString() == "rejected");
}
TEST_CASE("F56: metadata does not stale music, pages bind to project and history", "[f56]") {
    Guard guard; auto p = song(); const auto revision = focusedSongRevision(p); concern(p);
    REQUIRE(focusedSongRevision(p) == revision);
    auto handoff = collaborationHandoff(p); auto args = json(R"({"project_id":"f56-song","offset":0})");
    args.getDynamicObject()->setProperty("history_revision", handoff.getProperty("history_revision", ""));
    std::string error; REQUIRE(collaborationHistoryPage(p, args, error).getDynamicObject());
    submit(p); error.clear(); collaborationHistoryPage(p, args, error);
    REQUIRE(error.find("stale") != std::string::npos);
    UndoStack undo; const auto context = makeFocusedMusicalContext(p, undo, json("{}")); REQUIRE(context);
    REQUIRE(juce::JSON::toString(context.data, true).getNumBytesAsUTF8() <= 8192);
    REQUIRE_FALSE(context.data.getProperty("conversation", {}).isVoid());
}
TEST_CASE("F56: more than 64 Keeps remain possible with bounded retained history", "[f56]") {
    Guard guard; auto p = song(); concern(p); UndoStack undo;
    auto& w = CollaborationWorkspace::instance();
    for (int i = 0; i < 70; ++i) { auto id = submit(p); REQUIRE(w.accept(id, p, undo)); }
    REQUIRE(p.collaborationDecisions.size() == 64);
    REQUIRE(collaborationHistory(p).getProperty("candidates", {}).getArray()->size() == 70);
    REQUIRE(findNote(p, "melody").note->pitch == 72);
    const auto sidecar = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("f56-many-" + juce::Uuid().toString() + ".json");
    REQUIRE(undo.saveToFile(sidecar.getFullPathName().toStdString(), p, p.projectId));
    UndoStack reopened; std::string error;
    REQUIRE(reopened.loadFromFile(sidecar.getFullPathName().toStdString(), p, error, p.projectId));
    REQUIRE(reopened.undo(p)); REQUIRE(reopened.redo(p));
    const auto reopenedRows = collaborationHistory(p).getProperty("candidates", {});
    for (const auto& row : *reopenedRows.getArray())
        REQUIRE(row.getProperty("status", "").toString() == "accepted");
    REQUIRE(sidecar.deleteFile());
    REQUIRE(undo.undo(p));
    auto rows = collaborationHistory(p).getProperty("candidates", {});
    REQUIRE(rows.getArray()->getLast().getProperty("status", "").toString() == "undone");
    REQUIRE(undo.redo(p));
    rows = collaborationHistory(p).getProperty("candidates", {});
    for (const auto& row : *rows.getArray())
        REQUIRE(row.getProperty("status", "").toString() == "accepted");
}
TEST_CASE("F56: content fingerprint detects replacement at the same source path", "[f56]") {
    auto root = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("f56-" + juce::Uuid().toString());
    REQUIRE(root.createDirectory()); auto file = root.getChildFile("source.wav"); REQUIRE(file.replaceWithText("first source"));
    auto p = song(); p.sandboxProjectRoot = root.getFullPathName().toStdString();
    p.tracks[0].regions[0].fileReference = file.getFullPathName().toStdString();
    std::string error; const auto first = collaborationSourceFingerprint(p, error); INFO(error); REQUIRE_FALSE(first.empty());
    REQUIRE(file.replaceWithText("other source"));
    const auto changed = collaborationSourceFingerprint(p, error); REQUIRE(changed != first);
    REQUIRE(file.deleteFile()); REQUIRE(collaborationSourceFingerprint(p, error).empty());
    REQUIRE(error.find("unavailable") != std::string::npos);
    REQUIRE(error.find("source.wav") != std::string::npos); REQUIRE(root.deleteRecursively());
}
TEST_CASE("F56: Undo snapshots do not multiply the durable conversation", "[f56]") {
    Guard guard; auto p = song(); concern(p); UndoStack undo;
    auto& w = CollaborationWorkspace::instance(); REQUIRE(w.accept(submit(p), p, undo));
    const auto file = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("f56-undo-" + juce::Uuid().toString() + ".json");
    REQUIRE(undo.saveToFile(file.getFullPathName().toStdString(), p, p.projectId));
    const auto saved = juce::JSON::parse(file.loadFileAsString());
    for (const auto& entry : *saved.getProperty("undo_history", {}).getArray()) {
        for (const auto* side : {"json_before", "json_after"}) {
            const auto snapshot = juce::JSON::parse(entry.getProperty(side, "").toString());
            REQUIRE(snapshot.getProperty("project_metadata", {}).getProperty("collaboration_history", {}).isVoid());
        }
    }
    REQUIRE_FALSE(p.collaborationHistoryJson.empty()); REQUIRE(undo.undo(p));
    REQUIRE(collaborationHandoff(p).getProperty("intention", {}).getProperty("wording", "").toString().contains("keep the melody"));
    REQUIRE(file.deleteFile());
}
TEST_CASE("F56: malformed continuity cannot load as a valid song", "[f56]") {
    auto p = song(); concern(p); auto document = juce::JSON::parse(juce::String(serializeProject(p, 0.0, false)));
    for (const auto& invalid : {juce::var(99), juce::var(1.5), juce::var("1"), juce::var(true)}) {
        INFO("Invalid schema version: " << invalid.toString().toStdString());
        document.getProperty("project_metadata", {}).getProperty("collaboration_history", {}).getDynamicObject()->setProperty("schema_version", invalid);
        ProjectState destination = song(); std::string error;
        REQUIRE_FALSE(deserializeProject(juce::JSON::toString(document).toStdString(), destination, &error));
        REQUIRE(error.find("history schema") != std::string::npos);
    }
}
TEST_CASE("F56: legacy attribution is visible without inventing an approval or dirtying the song", "[f56]") {
    auto p = song(); CollaborationDecision old; old.proposalId = "old-kept-option";
    old.author = "earlier collaborator"; old.concern = "Keep the phrase light";
    p.collaborationDecisions.push_back(old);
    const auto history = collaborationHistory(p);
    REQUIRE(p.collaborationHistoryJson.empty());
    const auto rows = history.getProperty("candidates", {}); REQUIRE(rows.getArray()->size() == 1);
    REQUIRE(rows.getArray()->getReference(0).getProperty("status", "").toString() == "accepted");
    REQUIRE(rows.getArray()->getReference(0).getProperty("migration", "").toString().contains("unavailable"));
    Guard guard; CollaborationWorkspace::instance().restoreFor(p);
    REQUIRE(CollaborationWorkspace::instance().pendingCountFor(p.projectId) == 0);
    auto restored = p; restored.collaborationDecisions.clear(); preserveCollaborationHistory(p, restored);
    REQUIRE(row(restored, old.proposalId).getProperty("status", "").toString() == "undone");
}
TEST_CASE("F56: visible continuity controls fit and an open pane forgets the previous song", "[f56][gui]") {
    auto p = song(); concern(p); UndoStack undo; JobQueue queue;
    CollaborationPanel panel(p, undo, queue, nullptr); panel.setSize(620, 408);
    juce::Component* controls[] = {&panel.concernEditor(), &panel.rememberButton(), &panel.archiveButton(),
        &panel.historyButton(), &panel.exportHistoryButton(), &panel.deferButton()};
    for (const auto* control : controls) {
        REQUIRE(control->isVisible()); REQUIRE(control->getHeight() >= 24);
        REQUIRE(panel.getLocalBounds().contains(control->getBounds()));
    }
    REQUIRE(panel.concernEditor().getText().contains("keep the melody"));
    capturePanel(panel);
    panel.concernEditor().setText("Leave more room for my vocal."); panel.rememberButton().onClick();
    const auto revised = collaborationHandoff(p).getProperty("intention", {});
    REQUIRE(revised.getProperty("wording", "").toString() == "Leave more room for my vocal.");
    REQUIRE(revised.getProperty("protected_ids", {}).getArray()->contains(juce::var("melody")));
    p = song(); p.projectId = "another-song"; panel.refresh();
    REQUIRE(panel.concernEditor().getText().isEmpty());
    REQUIRE(p.collaborationHistoryJson.empty()); queue.shutdown();
}
TEST_CASE("F56: deleted or corrupt preview bytes cannot verify for Keep", "[f56]") {
    const auto root = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("f56-bytes-" + juce::Uuid().toString());
    REQUIRE(root.createDirectory()); auto file = root.getChildFile("comparison.wav");
    REQUIRE(file.replaceWithText("known preview bytes"));
    auto p = song(); std::string error; auto evidence = json("{}");
    evidence.getDynamicObject()->setProperty("source_fingerprint", juce::String(collaborationSourceFingerprint(p, error)));
    const auto hash = [&file] { juce::FileInputStream stream(file); return juce::SHA256(stream).toHexString(); }();
    for (const auto* side : {"original", "candidate"}) {
        evidence.getDynamicObject()->setProperty(juce::String(side) + "_preview_ref", file.getFullPathName());
        auto info = json("{}"); info.getDynamicObject()->setProperty("sha256", hash);
        evidence.getDynamicObject()->setProperty(juce::String(side) + "_file", info);
    }
    REQUIRE(validateCollaborationEvidence(p, evidence, error));
    REQUIRE(file.replaceWithText("corrupted preview"));
    REQUIRE_FALSE(validateCollaborationEvidence(p, evidence, error));
    REQUIRE(error.find("missing or corrupt") != std::string::npos);
    REQUIRE(file.deleteFile()); error.clear();
    REQUIRE_FALSE(validateCollaborationEvidence(p, evidence, error));
    REQUIRE(error.find("missing or corrupt") != std::string::npos); REQUIRE(root.deleteRecursively());
}
TEST_CASE("F56: rolling history frees capacity and archive appears in the delta", "[f56]") {
    Guard guard; auto p = song(); const auto id = concern(p); auto& w = CollaborationWorkspace::instance();
    for (int i = 0; i < 260; ++i) REQUIRE(w.reject(submit(p), p));
    const auto root = collaborationHistory(p);
    REQUIRE(root.getProperty("candidates", {}).getArray()->size() == 256);
    REQUIRE(static_cast<int>(root.getProperty("expired_records", 0)) == 4);
    auto args = json(R"({"project_id":"f56-song","collection":"intentions"})");
    args.getDynamicObject()->setProperty("since_generation", root.getProperty("generation", 0));
    auto data = json("{}"); data.getDynamicObject()->setProperty("intention_id", juce::String(id));
    CollaborationHistoryCommand archive("archive", data); REQUIRE(archive.execute(p));
    std::string error; const auto delta = collaborationHistoryPage(p, args, error);
    REQUIRE(error.empty()); REQUIRE(delta.getProperty("records", {}).getArray()->size() == 1);
    REQUIRE(delta.getProperty("records", {}).getArray()->getReference(0).getProperty("status", "").toString() == "archived");
    REQUIRE(collaborationHistory(p).getProperty("active_intention", "").toString().isEmpty());
}
TEST_CASE("F56: transactional Save As binds continuity and rolls back a blocked sidecar", "[f56]") {
    Guard guard; auto p = song();
    // Normalize the synthetic pre-takes fixture through the existing legacy migration first.
    REQUIRE(deserializeProject(serializeProject(p, 0.0, false), p));
    concern(p); auto id = submit(p);
    REQUIRE(CollaborationWorkspace::instance().reject(id, p));
    const auto root = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("f56-save-" + juce::Uuid().toString());
    REQUIRE(root.createDirectory()); auto first = root.getChildFile("a/song.tocco");
    auto saved = saveProjectTransaction(p, first, nullptr, nullptr); INFO(saved.error); REQUIRE(saved.success);
    auto second = root.getChildFile("b/song.tocco");
    auto copied = saveProjectTransaction(saved.savedProject, second, nullptr, nullptr); INFO(copied.error); REQUIRE(copied.success);
    REQUIRE(copied.projectId == saved.projectId);
    ProjectState loaded; std::string error;
    REQUIRE(deserializeProject(second.loadFileAsString().toStdString(), loaded, &error));
    const auto rebound = serializeProject(loaded, 0.0, false);
    if (projectContentHash(loaded) != copied.contentHash)
        REQUIRE(root.getChildFile("loaded-diagnostic.json").replaceWithText(juce::String(rebound)));
    INFO(root.getFullPathName());
    REQUIRE(validateProjectCommit(second, loaded.projectId, projectContentHash(loaded), error));
    REQUIRE(row(loaded, id).getProperty("status", "").toString() == "rejected");
    auto blocked = root.getChildFile("blocked/song.tocco"); REQUIRE(blocked.getParentDirectory().createDirectory());
    auto sidecar = juce::File(getProjectUndoHistoryFile(blocked.getFullPathName().toStdString()));
    REQUIRE(sidecar.createDirectory()); REQUIRE(sidecar.getChildFile("blocker.txt").replaceWithText("blocked sidecar"));
    const auto failed = saveProjectTransaction(loaded, blocked, nullptr, nullptr); REQUIRE_FALSE(failed.success);
    REQUIRE_FALSE(blocked.existsAsFile()); REQUIRE_FALSE(failed.error.empty());
    REQUIRE(row(loaded, id).getProperty("status", "").toString() == "rejected");
    REQUIRE(root.deleteRecursively());
}
