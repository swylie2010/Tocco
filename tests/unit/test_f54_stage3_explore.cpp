/*
==============================================================================
    F54 stage 3: Explore musical options -> the existing Review -> one decision.
    Resource cost: one GUI panel (no window), in-memory songs, one offline
    preview render job (two small WAVs in the job queue's owned temp folder)
    and one named-version checkpoint in a temp folder. No live audio callback.
==============================================================================
*/
#include <catch2/catch_test_macros.hpp>
#include "CollaborationTestHelpers.h"
#include <agent/CollaborationPreview.h>
#include <agent/CollaborationProposals.h>
#include <agent/FocusedMusicalContext.h>
#include <agent/MusicalOptions.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <ui/ExploreOptionsPanel.h>
#include "f54_fixtures.h"
#include <chrono>
#include <thread>

using namespace MusiqueBox;
using namespace F54Fixtures;

namespace {
struct Clean {
    Clean() { MusicalOptionStore::instance().clearForTests(); CollaborationWorkspace::instance().clearForTests(); }
    ~Clean() { MusicalOptionStore::instance().clearForTests(); CollaborationWorkspace::instance().clearForTests(); }
};

bool waitForFinished(JobQueue& queue, const std::string& id, Job& job) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(40);
    while (std::chrono::steady_clock::now() < deadline) {
        if (queue.getJob(id, job) && job.status != JobStatus::Queued && job.status != JobStatus::Running) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

/** Rhythm with its first choices untouched: Half as many / Eighth notes / No swing / Keep accents. */
void askForSparserRhythm(ExploreOptionsPanel& panel) {
    panel.familyCombo().setSelectedId(2, juce::sendNotificationSync);
    panel.intentionEditor().setText("sparser");
    panel.findOptions();
}
} // namespace

TEST_CASE("F54 s3: Explore asks in named choices, says what each kind is for, and refuses a typed non-step", "[f54][gui]") {
    Clean clean;
    auto song = ed3Song();
    ExploreOptionsPanel panel(song, {});
    panel.setSize(640, 640);
    juce::Component* controls[] = {&panel.familyCombo(), &panel.findButton(), &panel.optionCombo(), &panel.sendButton(),
                                   &panel.intentionEditor(), &panel.choice(0), &panel.choice(2)};
    for (auto* c : controls) {
        REQUIRE(c->isVisible());
        REQUIRE(c->getHeight() >= 30);
        REQUIRE(panel.getLocalBounds().contains(c->getBounds()));
    }
    REQUIRE(panel.choice(0).getText() == "Near where they are now");   // a word, never a number box
    REQUIRE(panel.purposeText().contains("Try it when chords sound muddy"));
    panel.familyCombo().setSelectedId(3, juce::sendNotificationSync);
    REQUIRE(panel.stepsEditor().isVisible());
    panel.stepsEditor().setText("0 two 4");
    panel.findOptions();
    REQUIRE(panel.statusText().contains("Steps must be whole numbers"));
    REQUIRE(MusicalOptionStore::instance().countFor(song.projectId) == 0);
}

TEST_CASE("F54 s3: the untouched Voicings form finds options and reports checks as Yes, not 1", "[f54][gui]") {
    // Sowily's first use (2026-10-03) was refused for a blank box, then for 0/1 typed as note numbers.
    Clean clean;
    auto song = conventionalSong(); selectRegion(song, "trk_keys", "keys_8bars");
    ExploreOptionsPanel panel(song, {});
    panel.findOptions();
    INFO(panel.statusText().toStdString());
    REQUIRE(panel.optionCombo().getNumItems() >= 2);
    REQUIRE(panel.resultText().contains("Same chords as before: Yes"));
    for (const auto& line : juce::StringArray::fromLines(panel.resultText())) REQUIRE_FALSE(line.endsWith(": 1"));
    REQUIRE(panel.resultText().contains("Usually"));
}

TEST_CASE("F54 s3: Explore shows concrete changes and what stays fixed; Send creates one review proposal", "[f54][gui]") {
    Clean clean;
    auto song = conventionalSong(); selectRegion(song, "trk_pulse", "pulse_4bars");
    std::string sentId;
    ExploreOptionsPanel panel(song, [&sentId](const std::string& id) { sentId = id; });
    askForSparserRhythm(panel);
    INFO(panel.statusText().toStdString());
    REQUIRE(panel.optionCombo().getNumItems() == 2);
    REQUIRE(panel.resultText().contains("Removed C2 at beat 0.5"));
    REQUIRE(panel.resultText().contains("Protected C2 at beat 0"));
    REQUIRE(panel.resultText().contains("you decide by ear"));
    panel.sendToReview();
    REQUIRE_FALSE(sentId.empty());
    const auto* proposal = CollaborationWorkspace::instance().find(sentId);
    REQUIRE(proposal != nullptr);
    const auto lines = describeProposalChanges(*proposal, song);
    REQUIRE(lines.front().find("remove C2 at beat") != std::string::npos);
    REQUIRE(lines.back().find("Unchanged inside beat 0 to beat 16 on the selected tracks: 16 notes.") != std::string::npos);
    REQUIRE(song.tracks[1].regions[0].midiNotes.size() == 32);   // nothing changes until Keep
}

TEST_CASE("F54 s3: a closed owner never receives the send callback; the proposal still exists", "[f54][gui]") {
    Clean clean;
    auto song = conventionalSong(); selectRegion(song, "trk_pulse", "pulse_4bars");
    auto owner = std::make_unique<juce::Component>();
    juce::Component::SafePointer<juce::Component> watched(owner.get());
    int deliveredToOwner = 0;
    ExploreOptionsPanel panel(song, [watched, &deliveredToOwner](const std::string&) {
        if (watched != nullptr) ++deliveredToOwner;   // the MainComponent route checks its SafePointer the same way
    });
    askForSparserRhythm(panel);
    owner.reset();                                    // the window that opened Explore is gone
    panel.sendToReview();
    REQUIRE(deliveredToOwner == 0);
    REQUIRE(CollaborationWorkspace::instance().pendingCountFor(song.projectId) == 1);
    MusicalOptionStore::instance().clearForProject(song.projectId);   // the song switch's call
    REQUIRE(MusicalOptionStore::instance().countFor(song.projectId) == 0);
}

TEST_CASE("F54 s3: native loop with no model - request, review render, approved Keep, one Undo", "[f54][audio]") {
    Clean clean;
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("ToccoF54Loop_" + juce::Uuid().toString());
    REQUIRE(folder.createDirectory());
    auto song = conventionalSong(); selectRegion(song, "trk_keys", "keys_8bars");
    song.projectFilePath = folder.getChildFile("loop.tocco").getFullPathName().toStdString();
    UndoStack history; JobQueue queue;
    ExploreOptionsPanel panel(song, {});
    panel.choice(1).setSelectedId(1, juce::dontSendNotification);   // Smoothly (small steps)
    panel.findOptions();
    INFO(panel.statusText().toStdString());
    REQUIRE(panel.optionCombo().getNumItems() >= 2);
    panel.sendToReview();
    const auto ids = CollaborationWorkspace::instance().listIdsFor(song);
    REQUIRE(ids.size() == 1);
    auto& workspace = CollaborationWorkspace::instance();
    const auto prepared = workspace.preparePreview(ids[0], song, queue);
    INFO(prepared.error); REQUIRE(prepared);
    Job preview;
    REQUIRE(waitForFinished(queue, prepared.data.getProperty("preview_job_id", "").toString().toStdString(), preview));
    INFO(preview.error); REQUIRE(preview.status == JobStatus::Done);
    auto step = workspace.requestAcceptance(ids[0], song, history, queue, true);
    INFO(step.error); REQUIRE(step);
    Job checkpoint;
    REQUIRE(waitForFinished(queue, step.data.getProperty("checkpoint_job_id", "").toString().toStdString(), checkpoint));
    // The checkpoint records its saved version on the song first; Keep's one Undo returns to exactly this.
    const auto beforeKeep = focusedSongRevision(song);
    step = finishVerifiedKeep(workspace, ids[0], song, history, queue);
    INFO(step.error); REQUIRE(step);
    REQUIRE(step.data.getProperty("status", "").toString() == "accepted");
    REQUIRE(focusedSongRevision(song) != beforeKeep);
    REQUIRE(history.getUndoSize() == 1);
    REQUIRE(history.undo(song));
    REQUIRE(focusedSongRevision(song) == beforeKeep);
    std::string cleanup; removeOwnedCollaborationPreview(preview.resultRef, cleanup);
    queue.shutdown();
    REQUIRE(folder.deleteRecursively());
}
