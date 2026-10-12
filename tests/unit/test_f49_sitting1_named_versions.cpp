/*
==============================================================================
    test_f49_sitting1_named_versions.cpp
    F49 stage 1 -- a named version of the song outlives Undo, keeps its own
    sounds, and comes back exactly.

    WHAT THIS FILE COSTS (Rule 28). Every case works in its own folder under the
    temp directory and deletes it. It writes a handful of 2-4 second WAVs, renders
    a few seconds of audio offline and runs YIN over it, runs two private
    JobQueues (one worker thread each), and constructs ONE MainComponent (unsized,
    so no loop scan) plus one VersionsPanel. No plugin scan, no loop folder. The
    measured cost and the suite duration before and after are in the stage notes.

    THE NUMBERS, READ OFF THE REQUIREMENT (Rule 25). The spec's domain proof:
    "checkpoint a melody ending on C, change it to G, evict ordinary undo history,
    then restore the checkpoint. The reopened project must render C, and a saved
    copy of the later version must still render G."

        C5 = MIDI 72 = 440 * 2^(3/12)  = 523.25 Hz
        G5 = MIDI 79 = 440 * 2^(10/12) = 783.99 Hz

    Those two are a fifth apart (about 700 cents), so a 50-cent window cannot
    mistake one for the other. The song also carries a RECORDING, because a
    version that kept only the notes would pass the melody proof and lose the
    vocal: 440 Hz when the version is kept, then the file at the same path is
    replaced by 660 Hz. Restored, the song must play 440 again; the later copy
    must still play 660. A version that trusted the file NAME plays 660 twice.
==============================================================================
*/

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <engine/AudioEngine.h>
#include <engine/JobQueue.h>
#include <engine/OfflineRenderService.h>
#include <engine/PitchAnalyzer.h>
#include <shadow/ShadowState.h>
#include <state/CommandVocabulary.h>
#include <state/PathUtils.h>
#include <state/ProjectPersistence.h>
#include <state/ProjectVersions.h>
#include <state/UndoStack.h>
#include <state/VersionCommands.h>
#include <ui/AppMenuBarModel.h>
#include <ui/MainComponent.h>
#include <ui/VersionsPanel.h>

#include "TestFixtures.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <mutex>
#include <cstdio>
#include <string>
#include <thread>

using namespace MusiqueBox;

namespace {

constexpr int kRate = 44100;
constexpr double kC5 = 523.2511;
constexpr double kG5 = 783.9909;

/** A folder of its own, deleted however the case ends. */
struct TempSongFolder {
    juce::File dir;
    explicit TempSongFolder(const char* name)
        : dir(juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile(name)) {
        dir.deleteRecursively();
        dir.createDirectory();
    }
    ~TempSongFolder() { dir.deleteRecursively(); }
};

/** Four seconds of a steady sine, written where `file` says. */
void writeTone(const juce::File& file, float hz) {
    file.getParentDirectory().createDirectory();
    file.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(
        new juce::FileOutputStream(file), kRate, 1, 16, {}, 0));
    REQUIRE(writer != nullptr);
    juce::AudioBuffer<float> buf(1, 4 * kRate);
    for (int i = 0; i < buf.getNumSamples(); ++i)
        buf.setSample(0, i, 0.6f * std::sin(2.0f * juce::MathConstants<float>::pi * hz * static_cast<float>(i) / kRate));
    writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
}

/** E5, D5, then a held last note on beats 2-4; plus the recording on its own track. */
ProjectState melodyEndingOn(int lastPitch, const juce::File& song) {
    ProjectState project;
    project.bpm = 120.0;
    project.projectFilePath = song.getFullPathName().toStdString();

    Track melody;
    melody.id = "trk_melody"; melody.name = "Melody"; melody.type = TrackType::Midi;
    Region notes;
    notes.id = "rgn_melody"; notes.type = RegionType::Midi; notes.startBeat = 0.0; notes.lengthBeats = 4.0;
    const int pitches[3] = {76, 74, lastPitch};
    const double starts[3] = {0.0, 1.0, 2.0}, lengths[3] = {1.0, 1.0, 2.0};
    for (int i = 0; i < 3; ++i) {
        MidiNote n;
        n.id = "note_" + std::to_string(i + 1);
        n.pitch = pitches[i]; n.startBeat = starts[i]; n.lengthBeats = lengths[i]; n.velocity = 1.0f;
        notes.midiNotes.push_back(n);
    }
    melody.regions.push_back(notes);

    Track vocal;
    vocal.id = "trk_take"; vocal.name = "Take"; vocal.type = TrackType::Audio;
    Region take;
    take.id = "rgn_take"; take.type = RegionType::Audio; take.startBeat = 0.0; take.lengthBeats = 4.0;
    take.fileReference = "audio/take.wav";
    Take t; t.takeId = "take_1"; t.fileReference = "audio/take.wav";
    take.takes.push_back(t); take.activeTakeId = "take_1";
    vocal.regions.push_back(take);

    project.tracks = {melody, vocal};
    project.nextNoteId = 4; project.nextTrackId = 3; project.nextRegionId = 3; project.nextTakeId = 2;
    return project;
}

/** The median voiced pitch of one track over a beat range, in Hz (-1 when nothing voiced). */
double pitchOf(const ProjectState& project, const std::string& trackId, double fromBeat, double toBeat) {
    OfflineRenderParams params;
    params.startBeat = fromBeat; params.endBeat = toBeat; params.sampleRate = kRate;
    params.targetTrackIds = {trackId};
    const auto res = OfflineRenderService::renderToBuffer(project, params);
    REQUIRE(res.success);
    juce::AudioBuffer<float> mono(1, static_cast<int>(res.numSamples));
    mono.copyFrom(0, 0, res.buffer, 0, 0, static_cast<int>(res.numSamples));
    auto profile = PitchAnalyzer::analyzeBuffer(mono, kRate, "rgn", "take");
    std::vector<double> voiced;
    for (const auto& f : profile.frames)
        if (f.f0Hz > 0.0f && f.confidence >= 0.65f) voiced.push_back(f.f0Hz);
    if (voiced.empty()) return -1.0;
    std::sort(voiced.begin(), voiced.end());
    return voiced[voiced.size() / 2];
}

double cents(double measured, double expected) {
    return measured <= 0.0 ? 1.0e6 : std::abs(1200.0 * std::log2(measured / expected));
}

/** The melody's last note and the recording, as heard. */
struct Heard { double lastNote; double take; };
Heard hear(const ProjectState& project) {
    // From beat 2, where the last note is struck: a render that starts after a note-on hears nothing of it.
    return {pitchOf(project, "trk_melody", 2.0, 4.0), pitchOf(project, "trk_take", 0.5, 3.5)};
}

ProjectState loadFromDisk(const juce::File& file) {
    ProjectState loaded;
    LoadProjectCommand load(file.getFullPathName().toStdString());
    REQUIRE(load.execute(loaded));
    return loaded;
}

VersionWriteResult keepVersion(const ProjectState& project, const std::string& label) {
    const auto plan = planVersion(project, label, "");
    REQUIRE(plan.ok);
    auto written = writeVersion(plan, {}, {});
    INFO(written.error);
    REQUIRE(written.ok);
    return written;
}

/** Restores the way the app does: prepare, then ONE command through the UndoStack. */
bool restoreThroughStack(UndoStack& stack, ProjectState& project, const std::string& id, RestorePreparation* out = nullptr) {
    auto outcome = std::make_shared<RestoreJobOutcome>();
    outcome->expectedSongHash = projectContentHash(project);
    outcome->preparation = prepareRestore(project, id, {});
    if (out) *out = outcome->preparation;
    INFO("prepareRestore said: " << outcome->preparation.error);
    CHECK(outcome->preparation.ok);
    return stack.executeCommand(std::make_unique<RestoreVersionCommand>(outcome), project);
}

bool waitForJob(JobQueue& queue, const std::string& id, Job& out, int seconds = 30) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);  // fixed once (Rule 23)
    while (std::chrono::steady_clock::now() < deadline) {
        if (queue.getJob(id, out) && out.status != JobStatus::Queued && out.status != JobStatus::Running) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

} // namespace

TEST_CASE("F49 s1: a melody kept ending on C comes back as C after Undo has forgotten it, and the later copy still plays G",
          "[f49][f49_sitting1][domain][render]") {
    TempSongFolder folder("ToccoTest_F49_S1_Domain");
    const auto song = folder.dir.getChildFile("song.tocco");
    writeTone(folder.dir.getChildFile("audio/take.wav"), 440.0f);

    ProjectState project = melodyEndingOn(72, song);
    UndoStack stack(3);
    REQUIRE(saveProjectTransaction(project, song, &stack, nullptr).success);

    const auto heardC = hear(project);
    std::printf("[F49 s1] as kept: last note %.2f Hz, take %.2f Hz\n", heardC.lastNote, heardC.take);
    REQUIRE(cents(heardC.lastNote, kC5) < 50.0);   // the fixture is what it says, or nothing below means anything
    REQUIRE(cents(heardC.take, 440.0) < 50.0);

    const auto kept = keepVersion(project, "Ending on C");
    CHECK(kept.version.id == "v0001");
    REQUIRE(kept.version.media.size() == 1);        // the region and its take name ONE file
    CHECK(kept.version.media[0].status == VersionMediaStatus::Kept);

    // The later version: the last note becomes G, and the recording at the same path is replaced.
    REQUIRE(stack.executeCommand(std::make_unique<UpdateMidiNoteCommand>("note_3", 79, 2.0, 2.0, 1.0f), project));
    writeTone(folder.dir.getChildFile("audio/take.wav"), 660.0f);
    for (int i = 0; i < 4; ++i)
        REQUIRE(stack.executeCommand(std::make_unique<RenameTrackCommand>("trk_melody", "Melody " + std::to_string(i)), project));
    REQUIRE(stack.getUndoSize() == 3);

    // Undo really has forgotten the C: undoing everything it still holds leaves G.
    while (stack.canUndo()) REQUIRE(stack.undo(project));
    CHECK(cents(hear(project).lastNote, kG5) < 50.0);
    while (stack.canRedo()) REQUIRE(stack.redo(project));

    const auto later = folder.dir.getChildFile("later.tocco");
    REQUIRE(saveProjectTransaction(project, later, &stack, nullptr).success);

    RestorePreparation prep;
    REQUIRE(restoreThroughStack(stack, project, "v0001", &prep));
    CHECK(prep.unavailable.empty());
    REQUIRE(prep.broughtBack.size() == 1);        // the 660 Hz file at the old path is NOT the kept sound
    CHECK(prep.broughtBack[0] != "audio/take.wav");

    const auto restored = hear(project);
    std::printf("[F49 s1] restored: last note %.2f Hz, take %.2f Hz (sound brought back as %s)\n",
                restored.lastNote, restored.take, prep.broughtBack[0].c_str());
    CHECK(cents(restored.lastNote, kC5) < 50.0);
    CHECK(cents(restored.take, 440.0) < 50.0);

    // Reopened from disk, not just held in memory.
    REQUIRE(saveProjectTransaction(project, song, &stack, nullptr).success);
    const auto reopened = hear(loadFromDisk(song));
    std::printf("[F49 s1] reopened: last note %.2f Hz, take %.2f Hz\n", reopened.lastNote, reopened.take);
    CHECK(cents(reopened.lastNote, kC5) < 50.0);
    CHECK(cents(reopened.take, 440.0) < 50.0);

    const auto laterHeard = hear(loadFromDisk(later));
    std::printf("[F49 s1] later copy: last note %.2f Hz, take %.2f Hz\n", laterHeard.lastNote, laterHeard.take);
    CHECK(cents(laterHeard.lastNote, kG5) < 50.0);
    CHECK(cents(laterHeard.take, 660.0) < 50.0);

    // The restore is ONE Undo step, and Undo gives back G.
    REQUIRE(stack.undo(project));
    CHECK(cents(hear(project).lastNote, kG5) < 50.0);
}

TEST_CASE("F49 s1: a restore keeps how Sowily is working and never mints an id the song already used",
          "[f49][f49_sitting1][restore]") {
    TempSongFolder folder("ToccoTest_F49_S1_WorkingState");
    const auto song = folder.dir.getChildFile("song.tocco");
    writeTone(folder.dir.getChildFile("audio/take.wav"), 440.0f);
    ProjectState project = melodyEndingOn(72, song);
    project.projectId = "song-identity-1";
    UndoStack stack;
    keepVersion(project, "Early");

    project.loopStart = 8.0; project.loopEnd = 12.0; project.loopActive = true;
    project.punchInBeat = 9.0; project.punchEnabled = true; project.metronomeEnabled = true;
    project.nextNoteId = 40; project.nextRegionId = 12;
    project.selection.selectedRegionIds = {"rgn_melody"};
    const auto path = project.projectFilePath;

    REQUIRE(restoreThroughStack(stack, project, "v0001"));
    CHECK(project.projectFilePath == path);
    CHECK(project.projectId == "song-identity-1");
    CHECK(project.loopStart == 8.0); CHECK(project.loopEnd == 12.0); CHECK(project.loopActive);
    CHECK(project.punchInBeat == 9.0); CHECK(project.punchEnabled); CHECK(project.metronomeEnabled);
    CHECK(project.nextNoteId == 40);   // the song had reached 40; the version remembered 4
    CHECK(project.nextRegionId == 12);
    CHECK(project.selection.selectedRegionIds.empty());
}

TEST_CASE("F49 s1: each sound is kept once, and deleting a version removes only what nothing else needs",
          "[f49][f49_sitting1][media]") {
    TempSongFolder folder("ToccoTest_F49_S1_Media");
    const auto song = folder.dir.getChildFile("song.tocco");
    const auto take = folder.dir.getChildFile("audio/take.wav");
    writeTone(take, 440.0f);
    ProjectState project = melodyEndingOn(72, song);

    const auto first = keepVersion(project, "First");
    const auto second = keepVersion(project, "Second, same sounds");
    CHECK(second.version.id == "v0002");
    const auto store = versionStoreFolder(project);
    CHECK(store.getChildFile("media").getNumberOfChildFiles(juce::File::findFiles) == 1);

    std::int64_t freed = 0;
    std::string error;
    REQUIRE(deleteVersion(store, "v0001", freed, error));
    CHECK(freed == 0);                                                // v0002 still names it
    CHECK(store.getChildFile("media").getNumberOfChildFiles(juce::File::findFiles) == 1);
    REQUIRE(deleteVersion(store, "v0002", freed, error));
    CHECK(freed == first.version.media[0].bytes);
    CHECK(store.getChildFile("media").getNumberOfChildFiles(juce::File::findFiles) == 0);
    CHECK(take.existsAsFile());                                       // the song's own audio is never touched

    // A counter lost with the versions still never hands out an id twice.
    const auto third = keepVersion(project, "Third");
    CHECK(third.version.id == "v0003");
    store.getChildFile("versions.json").deleteFile();
    CHECK(keepVersion(project, "Fourth").version.id == "v0004");
    CHECK(listVersions(store).versions.size() == 2);
}

TEST_CASE("F49 s1: a refusal says why and changes nothing",
          "[f49][f49_sitting1][refusals]") {
    TempSongFolder folder("ToccoTest_F49_S1_Refusals");
    const auto song = folder.dir.getChildFile("song.tocco");
    const auto take = folder.dir.getChildFile("audio/take.wav");
    writeTone(take, 440.0f);

    SECTION("a song that was never saved has nowhere to keep versions") {
        ProjectState unsaved = melodyEndingOn(72, song);
        unsaved.projectFilePath.clear();
        SaveNamedVersionCommand cmd("Anything", "");
        CHECK_FALSE(cmd.execute(unsaved));
        CHECK(cmd.getErrorMessage() == versionsNeedSavedSongSentence());
        CHECK_FALSE(folder.dir.getChildFile("song.tocco.versions").exists());
    }
    SECTION("names and ids are checked before anything touches the disk") {
        ProjectState project = melodyEndingOn(72, song);
        CHECK_FALSE(planVersion(project, "   ", "").ok);
        CHECK_FALSE(planVersion(project, std::string(81, 'x'), "").ok);
        CHECK_FALSE(versionStoreFolder(project).exists());
        ProjectVersion v;
        std::string error;
        CHECK_FALSE(findVersion(versionStoreFolder(project), "../song", v, error));
        CHECK(error.find("not a version id") != std::string::npos);
        RenameVersionCommand rename("v0009", "New name", "");
        CHECK_FALSE(rename.execute(project));
        CHECK(rename.getErrorMessage().find("no version v0009") != std::string::npos);
    }
    SECTION("a restore prepared before the song changed is not applied over the change") {
        ProjectState project = melodyEndingOn(72, song);
        UndoStack stack;
        keepVersion(project, "Kept");
        auto outcome = std::make_shared<RestoreJobOutcome>();
        outcome->expectedSongHash = projectContentHash(project);
        outcome->preparation = prepareRestore(project, "v0001", {});
        REQUIRE(outcome->preparation.ok);
        REQUIRE(stack.executeCommand(std::make_unique<RenameTrackCommand>("trk_melody", "Renamed meanwhile"), project));
        const auto before = serializeProject(project, 0.0, false);
        CHECK_FALSE(stack.executeCommand(std::make_unique<RestoreVersionCommand>(outcome), project));
        CHECK(stack.getLastErrorMsg().find("changed while version v0001 was being prepared") != std::string::npos);
        CHECK(serializeProject(project, 0.0, false) == before);
        CHECK(stack.getUndoSize() == 1);
    }
    SECTION("a version from a different song is not restored into this one") {
        ProjectState other = melodyEndingOn(72, song);
        other.projectId = "other-song";
        keepVersion(other, "Other song's version");
        ProjectState project = melodyEndingOn(79, song);
        project.projectId = "this-song";
        const auto prep = prepareRestore(project, "v0001", {});
        CHECK_FALSE(prep.ok);
        CHECK(prep.error.find("different song") != std::string::npos);
    }
    SECTION("a damaged kept sound is named, and a file that merely shares its name is not played instead") {
        ProjectState project = melodyEndingOn(72, song);
        const auto kept = keepVersion(project, "Kept");
        const auto copy = versionStoreFolder(project).getChildFile("media").getChildFile(juce::String(kept.version.media[0].sha256));
        REQUIRE(copy.replaceWithText("not audio any more"));
        writeTone(take, 660.0f);   // a DIFFERENT recording now sits at audio/take.wav
        UndoStack stack;
        RestorePreparation prep;
        REQUIRE(restoreThroughStack(stack, project, "v0001", &prep));
        REQUIRE(prep.unavailable.size() == 1);
        CHECK(prep.unavailable[0].find("missing or damaged") != std::string::npos);
        const auto heard = pitchOf(project, "trk_take", 0.5, 3.5);
        std::printf("[F49 s1] damaged kept sound: the take now measures %.2f Hz (660 would be the look-alike)\n", heard);
        CHECK(cents(heard, 660.0) > 50.0);
        CHECK_FALSE(collectUnresolvedAssets(project).empty());   // the song says a sound is missing
    }
}

TEST_CASE("F49 s1: saving and restoring run as jobs, a version is not an edit, and a cancelled save leaves nothing",
          "[f49][f49_sitting1][jobs]") {
    TempSongFolder folder("ToccoTest_F49_S1_Jobs");
    const auto song = folder.dir.getChildFile("song.tocco");
    writeTone(folder.dir.getChildFile("audio/take.wav"), 440.0f);
    ProjectState project = melodyEndingOn(72, song);
    UndoStack stack;
    JobQueue queue;

    const auto jsonBefore = serializeProject(project, 0.0, false);
    SaveNamedVersionCommand save("Through the queue", "a note", {}, &queue);
    REQUIRE(save.execute(project));
    Job job;
    REQUIRE(waitForJob(queue, save.getCreatedId(), job));
    CHECK(job.status == JobStatus::Done);
    CHECK(job.resultRef.find("\"v0001\"") != std::string::npos);
    CHECK(serializeProject(project, 0.0, false) == jsonBefore);
    CHECK(stack.getUndoSize() == 0);
    CHECK_FALSE(stack.hasUnsavedChanges());

    // Hold the worker so the next save is still queued when it is cancelled.
    std::atomic<bool> release{false};
    const auto holdId = queue.enqueue("hold", "hold", 1, [&release](auto, auto, std::string&, std::string&) {
        while (!release.load()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        return true;
    });
    SaveNamedVersionCommand cancelled("Never kept", "", {}, &queue);
    REQUIRE(cancelled.execute(project));
    REQUIRE(queue.cancelJob(cancelled.getCreatedId()));
    release = true;
    REQUIRE(waitForJob(queue, holdId, job));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(listVersions(versionStoreFolder(project)).versions.size() == 1);
    CHECK(versionStoreFolder(project).findChildFiles(juce::File::findDirectories, false, ".staging-*").isEmpty());

    // The restore job keeps a safety version first; the commit happens here, on "the message thread".
    REQUIRE(stack.executeCommand(std::make_unique<UpdateMidiNoteCommand>("note_3", 79, 2.0, 2.0, 1.0f), project));
    // With no JUCEApplication the queue delivers on its worker thread (JobQueue.cpp), so the
    // hand-over is guarded here the way the app's message thread would not need.
    struct Mailbox { std::mutex m; std::shared_ptr<const RestoreJobOutcome> outcome; };
    auto mailbox = std::make_shared<Mailbox>();
    RequestRestoreVersionCommand request("v0001",
        [mailbox](const Job&, std::shared_ptr<const RestoreJobOutcome> o) {
            std::lock_guard<std::mutex> lock(mailbox->m);
            mailbox->outcome = o;
        }, &queue);
    REQUIRE(request.execute(project));
    REQUIRE(waitForJob(queue, request.getCreatedId(), job));
    INFO("restore job said: " << job.error);
    REQUIRE(job.status == JobStatus::Done);
    std::shared_ptr<const RestoreJobOutcome> outcome;
    for (int i = 0; i < 400 && !outcome; ++i) {
        { std::lock_guard<std::mutex> lock(mailbox->m); outcome = mailbox->outcome; }
        if (!outcome) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(outcome);

    auto engineOwner = TestFixtures::makeEngine();
    const auto record = commitPreparedRestore(stack, project, *engineOwner, job, outcome);
    INFO(record.sentence);
    REQUIRE(record.applied);
    CHECK(cents(pitchOf(project, "trk_melody", 2.0, 4.0), kC5) < 50.0);
    RestoreCommitRecord found;
    REQUIRE(findRestoreCommit(job.jobId, found));
    CHECK(found.applied);
    const auto listing = listVersions(versionStoreFolder(project));
    REQUIRE(listing.versions.size() == 2);
    CHECK(listing.versions[1].origin == "safety_before_restore");
    CHECK(listing.versions[1].label == "Before restoring \"Through the queue\"");
    CHECK(record.sentence.find(listing.versions[1].id) != std::string::npos);
}

TEST_CASE("F49 s1: File > Save Named Version... and Versions... are wired, and the Versions window draws its rows",
          "[f49][f49_sitting1][gui]") {
    TempSongFolder folder("ToccoTest_F49_S1_Gui");
    const auto song = folder.dir.getChildFile("song.tocco");
    writeTone(folder.dir.getChildFile("audio/take.wav"), 440.0f);

    // The menu names both items, in the File menu, beside Save.
    AppMenuBarModel::Callbacks none;
    AppMenuBarModel model(none);
    juce::StringArray fileItems;
    const juce::PopupMenu fileMenu = model.getMenuForIndex(0, "File");   // the iterator holds a reference
    for (juce::PopupMenu::MenuItemIterator it(fileMenu); it.next();)
        fileItems.add(it.getItem().text);
    CHECK(fileItems.contains("Save Named Version..."));
    CHECK(fileItems.contains("Versions..."));
    CHECK(fileItems.indexOf("Save Named Version...") == fileItems.indexOf("Save Project As...") + 1);

    // The door itself, on a song that was never saved: it refuses in words a person sees.
    ProjectState unsaved;
    auto engineOwner = TestFixtures::makeEngine();
    UndoStack stack;
    {
        auto main = TestFixtures::makeMainComponent(unsaved, *engineOwner, stack);
        CHECK(main->menuActionIsWiredForTest(AppMenuBarModel::kFileSaveNamedVersion));
        CHECK(main->menuActionIsWiredForTest(AppMenuBarModel::kFileShowVersions));
        main->invokeMenuActionForTest(0, AppMenuBarModel::kFileSaveNamedVersion);
        CHECK(main->getStatusText().toStdString() == versionsNeedSavedSongSentence());
    }

    // The window over a song with two versions: two rows, newest first, real bounds, a sentence at the foot.
    ProjectState project = melodyEndingOn(72, song);
    keepVersion(project, "Vocal I like");
    keepVersion(project, "Brighter chorus");
    std::string restored;
    VersionsPanel::Actions actions;
    actions.restore = [&restored](const ProjectVersion& v) { restored = v.id; };
    VersionsPanel panel(versionStoreFolder(project), actions);
    panel.setSize(720, 460);
    REQUIRE(panel.rowCount() == 2);
    CHECK(panel.rowAt(0)->version().label == "Brighter chorus");
    CHECK(panel.rowAt(1)->version().label == "Vocal I like");
    for (int i = 0; i < 2; ++i) {
        CHECK(panel.rowAt(i)->getHeight() >= 60);
        CHECK(panel.rowAt(i)->restoreButton().getWidth() >= 60);
        CHECK(panel.rowAt(i)->getLocalBounds().contains(panel.rowAt(i)->deleteButton().getBounds()));
    }
    CHECK(panel.statusText().find("2 versions") != std::string::npos);
    // triggerClick() only POSTS a click, and this test process has no dispatch loop
    // (JUCE_MODAL_LOOPS_PERMITTED is 0), so the button's own handler is called.
    REQUIRE(panel.rowAt(1)->restoreButton().onClick);
    panel.rowAt(1)->restoreButton().onClick();
    CHECK(restored == "v0001");

    // Hidden instrument, run by hand: draws the window as a person would see it, to look at.
    if (const char* shot = std::getenv("TOCCO_F49_SNAPSHOT")) {
        const juce::Image image = panel.createComponentSnapshot(panel.getLocalBounds(), true, 1.0f);
        const juce::File shotFile{juce::String(shot)};
        juce::FileOutputStream out{shotFile};
        out.setPosition(0); out.truncate();
        juce::PNGImageFormat().writeImageToStream(image, out);
    }

    VersionsPanel empty(juce::File(), {});
    CHECK(empty.rowCount() == 0);
    CHECK_FALSE(empty.saveNewButton().isEnabled());
    CHECK(empty.statusText() == versionsNeedSavedSongSentence());
}
