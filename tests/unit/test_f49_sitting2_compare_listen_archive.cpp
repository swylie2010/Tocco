/*
==============================================================================
    test_f49_sitting2_compare_listen_archive.cpp
    F49 stage 2 -- compare two versions, listen to one without putting it in
    the song, see what a restore would change first, and carry versions in an
    Archive that is then moved somewhere else.

    WHAT THIS FILE COSTS (Rule 28). Every case works in its own folder under the
    temp directory and deletes it. It writes a few 4-second WAVs, renders a few
    seconds of audio offline (auditions are capped by the song's own length
    here: 4 beats at 120 BPM = 2 s) and runs YIN over it, constructs one
    AudioEngine (for the effect command) and one JobQueue, and two
    VersionsPanels with no audio device. No MainComponent, no plugin scan, no
    loop folder. The measured cost is in the stage notes.

    THE NUMBERS, READ OFF THE REQUIREMENT (Rule 25). Spec §2's independent proof:
    "compare two versions with one changed note, one renamed section and a
    master EQ change; all three appear once with stable IDs." So the comparison
    must hold EXACTLY three lines, each naming the id of the thing that changed:
    note_3 (C5 -> G5, a fifth), sec_1 ("Verse" -> "Chorus"), fx_1 (peak gain
    0 -> 3). A comparison that also reported the region the note is in, or the
    song, or the version's selection, would print four or more and fail.

    Listening: a version kept a 440 Hz take; the file at the same path now holds
    660 Hz. "Do not overwrite the live graph merely to audition an older
    version" -- so the audition of the version must measure 440, the audition
    of the song now must measure 660, and the song's JSON must be byte-identical
    before and after. A listener that trusted the file NAME hears 660 twice.
==============================================================================
*/

#include <catch2/catch_test_macros.hpp>

#include <engine/AudioEngine.h>
#include <engine/JobQueue.h>
#include <engine/PitchAnalyzer.h>
#include <shadow/ShadowState.h>
#include <state/CommandVocabulary.h>
#include <state/PathUtils.h>
#include <state/ProjectPersistence.h>
#include <state/ProjectVersions.h>
#include <state/PublishService.h>
#include <state/UndoStack.h>
#include <state/VersionCommands.h>
#include <state/VersionCompare.h>
#include <state/VersionReview.h>
#include <ui/VersionsPanel.h>

#include "TestFixtures.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

using namespace MusiqueBox;

namespace {

constexpr int kRate = 44100;

struct TempSongFolder {
    juce::File dir;
    explicit TempSongFolder(const char* name)
        : dir(juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile(name)) {
        dir.deleteRecursively();
        dir.createDirectory();
    }
    ~TempSongFolder() { dir.deleteRecursively(); }
};

void writeTone(const juce::File& file, float hz) {
    file.getParentDirectory().createDirectory();
    file.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(new juce::FileOutputStream(file), kRate, 1, 16, {}, 0));
    REQUIRE(writer != nullptr);
    juce::AudioBuffer<float> buf(1, 4 * kRate);
    for (int i = 0; i < buf.getNumSamples(); ++i)
        buf.setSample(0, i, 0.6f * std::sin(2.0f * juce::MathConstants<float>::pi * hz * static_cast<float>(i) / kRate));
    writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
}

Track melodyTrack(int lastPitch) {
    Track melody;
    melody.id = "trk_melody"; melody.name = "Melody"; melody.type = TrackType::Midi;
    Region notes;
    notes.id = "rgn_melody"; notes.name = "Tune"; notes.type = RegionType::Midi; notes.lengthBeats = 4.0;
    const int pitches[3] = {76, 74, lastPitch};
    for (int i = 0; i < 3; ++i) {
        MidiNote n;
        n.id = "note_" + std::to_string(i + 1);
        n.pitch = pitches[i]; n.startBeat = i; n.lengthBeats = i == 2 ? 2.0 : 1.0; n.velocity = 1.0f;
        notes.midiNotes.push_back(n);
    }
    melody.regions.push_back(notes);
    return melody;
}

Track takeTrack() {
    Track vocal;
    vocal.id = "trk_take"; vocal.name = "Take"; vocal.type = TrackType::Audio;
    Region take;
    take.id = "rgn_take"; take.type = RegionType::Audio; take.lengthBeats = 4.0;
    take.fileReference = "audio/take.wav";
    Take t; t.takeId = "take_1"; t.fileReference = "audio/take.wav";
    take.takes.push_back(t); take.activeTakeId = "take_1";
    vocal.regions.push_back(take);
    return vocal;
}

/** The melody, one section and one master EQ: the three things spec §2's proof changes. */
ProjectState songWithSectionAndEq(const juce::File& song) {
    ProjectState project;
    project.projectFilePath = song.getFullPathName().toStdString();
    project.projectId = "song-f49-s2";
    project.tracks = {melodyTrack(72)};
    project.sections = {ArrangementSection{"sec_1", "Verse", 0.0, 4.0}};
    InsertEffect eq;
    eq.id = "fx_1"; eq.type = EffectType::EQ; eq.parameters["peak_gain"] = 0.0f;
    project.masterInserts = {eq};
    project.nextNoteId = 4; project.nextTrackId = 2; project.nextRegionId = 2; project.nextSectionId = 2; project.nextInsertId = 2;
    return project;
}

/** Only the recording, so a render of the whole song is the take and nothing else. */
ProjectState songWithOnlyTake(const juce::File& song) {
    ProjectState project;
    project.projectFilePath = song.getFullPathName().toStdString();
    project.projectId = "song-f49-s2-take";
    project.tracks = {takeTrack()};
    project.nextTrackId = 2; project.nextRegionId = 2; project.nextTakeId = 2;
    return project;
}

VersionWriteResult keepVersion(const ProjectState& project, const std::string& label) {
    const auto plan = planVersion(project, label, "");
    REQUIRE(plan.ok);
    auto written = writeVersion(plan, {}, {});
    INFO(written.error);
    REQUIRE(written.ok);
    return written;
}

SongComparison compareOrFail(const ProjectState& current, const std::string& from, const std::string& to) {
    const auto result = compareVersionSides(current, from, to, {});
    INFO("compareVersionSides said: " << result.error);
    REQUIRE(result.ok);
    for (const auto& c : result.comparison.changes) std::printf("[F49 s2]   %s\n", c.sentence.c_str());
    return result.comparison;
}

const SongChange* findChange(const SongComparison& c, const std::string& area, const std::string& id) {
    for (const auto& change : c.changes) if (change.area == area && change.id == id) return &change;
    return nullptr;
}

bool anyDetailContains(const SongChange& change, const std::string& text) {
    for (const auto& d : change.details) if (d.find(text) != std::string::npos) return true;
    return false;
}

double pitchOfBuffer(const juce::AudioBuffer<float>& buffer, int rate) {
    juce::AudioBuffer<float> mono(1, buffer.getNumSamples());
    mono.copyFrom(0, 0, buffer, 0, 0, buffer.getNumSamples());
    auto profile = PitchAnalyzer::analyzeBuffer(mono, rate, "rgn", "take");
    std::vector<double> voiced;
    for (const auto& f : profile.frames) if (f.f0Hz > 0.0f && f.confidence >= 0.65f) voiced.push_back(f.f0Hz);
    if (voiced.empty()) return -1.0;
    std::sort(voiced.begin(), voiced.end());
    return voiced[voiced.size() / 2];
}

double cents(double measured, double expected) {
    return measured <= 0.0 ? 1.0e6 : std::abs(1200.0 * std::log2(measured / expected));
}

AuditionResult listenTo(const ProjectState& current, const std::string& side) {
    AuditionRequest request;
    request.side = side;
    request.keepBuffer = true;
    auto result = renderVersionAudition(current, request, {}, {});
    INFO("renderVersionAudition said: " << result.error);
    REQUIRE(result.ok);
    REQUIRE(result.buffer);
    return result;
}

bool restoreThroughStack(UndoStack& stack, ProjectState& project, const std::string& id) {
    auto outcome = std::make_shared<RestoreJobOutcome>();
    outcome->expectedSongHash = projectContentHash(project);
    outcome->preparation = prepareRestore(project, id, {});
    INFO("prepareRestore said: " << outcome->preparation.error);
    REQUIRE(outcome->preparation.ok);
    return stack.executeCommand(std::make_unique<RestoreVersionCommand>(outcome), project);
}

ProjectState loadFromDisk(const juce::File& file) {
    ProjectState loaded;
    LoadProjectCommand load(file.getFullPathName().toStdString());
    INFO(load.getErrorMessage());
    REQUIRE(load.execute(loaded));
    return loaded;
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

TEST_CASE("F49 s2: one changed note, one renamed section and a master EQ change appear once each, by stable id, and survive restore, Undo and reopening",
          "[f49][f49_sitting2][domain][compare]") {
    TempSongFolder folder("ToccoTest_F49_S2_Compare");
    const auto song = folder.dir.getChildFile("song.tocco");
    ProjectState project = songWithSectionAndEq(song);
    UndoStack stack;
    auto engine = TestFixtures::makeEngine();
    REQUIRE(saveProjectTransaction(project, song, &stack, nullptr).success);
    keepVersion(project, "Ending on C");

    REQUIRE(stack.executeCommand(std::make_unique<UpdateMidiNoteCommand>("note_3", 79, 2.0, 2.0, 1.0f), project));
    REQUIRE(stack.executeCommand(std::make_unique<RenameSectionCommand>("sec_1", "Chorus"), project));
    REQUIRE(stack.executeCommand(std::make_unique<SetInsertEffectParameterCommand>(*engine, "master", "fx_1", "peak_gain", 3.0f), project));
    keepVersion(project, "Brighter chorus");

    const auto c = compareOrFail(project, "v0001", "v0002");
    CHECK(c.changes.size() == 3);
    const auto* note = findChange(c, "note", "note_3");
    REQUIRE(note != nullptr);
    CHECK(note->change == "changed");
    CHECK(anyDetailContains(*note, "pitch: C5 -> G5"));
    const auto* section = findChange(c, "section", "sec_1");
    REQUIRE(section != nullptr);
    CHECK(anyDetailContains(*section, "name: 'Verse' -> 'Chorus'"));
    const auto* eq = findChange(c, "master_effect", "fx_1");
    REQUIRE(eq != nullptr);
    CHECK(anyDetailContains(*eq, "peak gain: 0 -> 3"));
    CHECK(songComparisonToVar(c)["changes"].size() == 3);   // the agent's JSON says the same

    // The song as it is now IS the later version, so nothing differs.
    CHECK(compareOrFail(project, "v0002", kCurrentSongSide).changes.empty());

    // Restore v0001: the song now matches it and differs from v0002 by the same three.
    REQUIRE(restoreThroughStack(stack, project, "v0001"));
    CHECK(compareOrFail(project, kCurrentSongSide, "v0001").changes.empty());
    CHECK(compareOrFail(project, kCurrentSongSide, "v0002").changes.size() == 3);
    REQUIRE(stack.undo(project));
    CHECK(compareOrFail(project, kCurrentSongSide, "v0002").changes.empty());

    // A fresh process: the song and both versions come back from disk, and still compare.
    REQUIRE(saveProjectTransaction(project, song, &stack, nullptr).success);
    const ProjectState reopened = loadFromDisk(song);
    CHECK(listVersions(versionStoreFolder(reopened)).versions.size() == 2);
    CHECK(compareOrFail(reopened, "v0001", "v0002").changes.size() == 3);
    CHECK(compareOrFail(reopened, kCurrentSongSide, "v0002").changes.empty());
}

TEST_CASE("F49 s2: a recording is compared by its sound, not its file name",
          "[f49][f49_sitting2][compare][media]") {
    TempSongFolder folder("ToccoTest_F49_S2_Sounds");
    const auto song = folder.dir.getChildFile("song.tocco");
    const auto take = folder.dir.getChildFile("audio/take.wav");
    writeTone(take, 440.0f);
    ProjectState project = songWithOnlyTake(song);
    keepVersion(project, "The 440 take");

    writeTone(take, 660.0f);   // same name, different recording
    const auto changed = compareOrFail(project, "v0001", kCurrentSongSide);
    REQUIRE(changed.changes.size() == 1);
    CHECK(changed.changes[0].area == "region");
    CHECK(changed.changes[0].id == "rgn_take");
    CHECK(anyDetailContains(changed.changes[0], "sound: recording #"));

    UndoStack stack;
    REQUIRE(restoreThroughStack(stack, project, "v0001"));   // brought back under a new name, same bytes
    CHECK(project.tracks[0].regions[0].fileReference != "audio/take.wav");
    CHECK(compareOrFail(project, "v0001", kCurrentSongSide).changes.empty());
}

TEST_CASE("F49 s2: listening to a version plays what it kept, the song now plays what it holds, and neither changes the song",
          "[f49][f49_sitting2][audition][render]") {
    TempSongFolder folder("ToccoTest_F49_S2_Listen");
    const auto song = folder.dir.getChildFile("song.tocco");
    const auto take = folder.dir.getChildFile("audio/take.wav");
    writeTone(take, 440.0f);
    ProjectState project = songWithOnlyTake(song);
    keepVersion(project, "The 440 take");
    writeTone(take, 660.0f);

    const auto before = serializeProject(project, 0.0, false);
    const auto version = listenTo(project, "v0001");
    const auto now = listenTo(project, kCurrentSongSide);
    const double versionHz = pitchOfBuffer(*version.buffer, version.sampleRate);
    const double nowHz = pitchOfBuffer(*now.buffer, now.sampleRate);
    std::printf("[F49 s2] audition: version %.2f Hz, song now %.2f Hz; %s | %s\n", versionHz, nowHz,
                version.sentence.c_str(), now.sentence.c_str());
    CHECK(cents(versionHz, 440.0) < 50.0);
    CHECK(cents(nowHz, 660.0) < 50.0);
    CHECK(serializeProject(project, 0.0, false) == before);     // the live song was never given the version
    CHECK(project.tracks[0].regions[0].fileReference == "audio/take.wav");

    // Labelled, same range, written where the agent is told, and nothing kept in the song's audio folder.
    CHECK(version.sentence.find("'The 440 take' (v0001)") != std::string::npos);
    CHECK(now.sentence.find("the song as it is now") != std::string::npos);
    CHECK(version.startBeat == now.startBeat);
    CHECK(version.endBeat == now.endBeat);
    CHECK(version.endBeat == 4.0);
    CHECK(juce::File(juce::String(version.filePath)).existsAsFile());
    CHECK(folder.dir.getChildFile("audio").getNumberOfChildFiles(juce::File::findFiles) == 1);

    SECTION("the cycle bracket, when it is on, is the range") {
        project.loopActive = true; project.loopStart = 1.0; project.loopEnd = 3.0;
        const auto cycle = listenTo(project, "v0001");
        CHECK(cycle.startBeat == 1.0);
        CHECK(cycle.endBeat == 3.0);
        CHECK(std::abs(cycle.seconds - 1.0) < 0.01);   // two beats at 120 BPM
    }
}

TEST_CASE("F49 s2: what a version cannot supply is named before a restore, and nothing plays in its place",
          "[f49][f49_sitting2][refusals][media]") {
    TempSongFolder folder("ToccoTest_F49_S2_Missing");
    const auto song = folder.dir.getChildFile("song.tocco");
    const auto take = folder.dir.getChildFile("audio/take.wav");
    writeTone(take, 440.0f);

    SECTION("a damaged kept sound") {
        ProjectState project = songWithOnlyTake(song);
        const auto kept = keepVersion(project, "Kept");
        const auto copy = versionStoreFolder(project).getChildFile("media").getChildFile(juce::String(kept.version.media[0].sha256));
        REQUIRE(copy.replaceWithText("not audio any more"));
        writeTone(take, 660.0f);   // a look-alike now sits at the old path

        const auto review = compareOrFail(project, kCurrentSongSide, "v0001");
        REQUIRE(review.warnings.size() == 1);
        CHECK(review.warnings[0] == keptSoundDamagedSentence("audio/take.wav"));
        CHECK(describeComparison(review, 12).find("Cannot be supplied:") != std::string::npos);

        const auto heard = listenTo(project, "v0001");
        const double hz = pitchOfBuffer(*heard.buffer, heard.sampleRate);
        std::printf("[F49 s2] damaged version auditioned: %.2f Hz (660 would be the look-alike); %s\n", hz, heard.sentence.c_str());
        CHECK(cents(hz, 660.0) > 50.0);
        CHECK(heard.unavailable.size() == 1);
        CHECK(heard.sentence.find("cannot be heard") != std::string::npos);
    }
    SECTION("an instrument and a plugin that are not on this computer") {
        ProjectState project = songWithOnlyTake(song);
        project.tracks[0].sfzPath = "instruments/NotHere.sfz";
        InsertEffect plugin;
        plugin.id = "fx_9"; plugin.type = EffectType::VstPlugin; plugin.pluginName = "Gone Reverb";
        plugin.pluginPath = folder.dir.getChildFile("NoSuch.vst3").getFullPathName().toStdString();
        project.masterInserts = {plugin};
        keepVersion(project, "With gear");
        const auto review = compareOrFail(project, kCurrentSongSide, "v0001");
        CHECK(std::find(review.warnings.begin(), review.warnings.end(),
                        missingInstrumentSentence("Take", "instruments/NotHere.sfz")) != review.warnings.end());
        CHECK(std::find(review.warnings.begin(), review.warnings.end(),
                        missingPluginSentence("the master", "Gone Reverb", plugin.pluginPath)) != review.warnings.end());
        const auto prep = prepareRestore(project, "v0001", {});
        REQUIRE(prep.ok);
        CHECK(prep.missingProcessing.size() == 2);
    }
    SECTION("a side that is not a version, and a song never saved") {
        ProjectState project = songWithOnlyTake(song);
        CHECK(compareVersionSides(project, "../song", kCurrentSongSide, {}).error.find("neither a version id") != std::string::npos);
        project.projectFilePath.clear();
        CompareVersionsCommand compare(kCurrentSongSide, "v0001");
        CHECK_FALSE(compare.execute(project));
        CHECK(compare.getErrorMessage() == versionsNeedSavedSongSentence());
    }
}

TEST_CASE("F49 s2: an Archive carries the versions, and they restore after the archive is moved elsewhere",
          "[f49][f49_sitting2][archive]") {
    TempSongFolder folder("ToccoTest_F49_S2_Archive");
    TempSongFolder elsewhere("ToccoTest_F49_S2_Archive_Moved");
    const auto song = folder.dir.getChildFile("song.tocco");
    const auto take = folder.dir.getChildFile("audio/take.wav");
    writeTone(take, 440.0f);
    ProjectState project = songWithOnlyTake(song);
    UndoStack stack;
    REQUIRE(saveProjectTransaction(project, song, &stack, nullptr).success);
    keepVersion(project, "The 440 take");
    writeTone(take, 660.0f);
    AuditionRequest request;
    request.side = "v0001";
    REQUIRE(renderVersionAudition(project, request, {}, {}).ok);   // leaves a .audition folder that must NOT travel

    const auto archived = PublishService::archiveProject(project, {"archives", "SongArchive"});
    INFO(archived.errorMessage);
    REQUIRE(archived.success);
    CHECK(archived.versionCountCopied == 1);
    const juce::File archiveDir(juce::String(archived.archiveDirectoryPath));
    CHECK_FALSE(archiveDir.getChildFile("SongArchive.mbx.versions").getChildFile(".audition").exists());

    const auto moved = elsewhere.dir.getChildFile("SongArchive");
    REQUIRE(archiveDir.moveFileTo(moved));
    ProjectState reopened = loadFromDisk(moved.getChildFile("SongArchive.mbx"));
    REQUIRE(listVersions(versionStoreFolder(reopened)).versions.size() == 1);
    CHECK(compareOrFail(reopened, "v0001", kCurrentSongSide).changes.size() == 1);   // 440 kept, 660 archived

    UndoStack movedStack;
    REQUIRE(restoreThroughStack(movedStack, reopened, "v0001"));
    const auto heard = listenTo(reopened, kCurrentSongSide);
    const double hz = pitchOfBuffer(*heard.buffer, heard.sampleRate);
    std::printf("[F49 s2] restored inside the moved archive: %.2f Hz\n", hz);
    CHECK(cents(hz, 440.0) < 50.0);

    SECTION("a damaged kept sound stops the archive and says so") {
        const auto store = versionStoreFolder(project);
        const auto kept = store.getChildFile("media").findChildFiles(juce::File::findFiles, false);
        REQUIRE(kept.size() == 1);
        REQUIRE(kept[0].replaceWithText("damaged"));
        const auto refused = PublishService::archiveProject(project, {"archives", "Second"});
        CHECK_FALSE(refused.success);
        CHECK(refused.errorMessage.find("named versions were not") != std::string::npos);
        CHECK(refused.errorMessage.find("damaged") != std::string::npos);
    }
}

TEST_CASE("F49 s2: compare and listen run as jobs that change nothing, and the Versions window offers both",
          "[f49][f49_sitting2][jobs][gui]") {
    TempSongFolder folder("ToccoTest_F49_S2_Jobs");
    const auto song = folder.dir.getChildFile("song.tocco");
    writeTone(folder.dir.getChildFile("audio/take.wav"), 440.0f);
    ProjectState project = songWithOnlyTake(song);
    keepVersion(project, "Vocal I like");
    UndoStack stack;
    JobQueue queue;
    const auto before = serializeProject(project, 0.0, false);

    CompareVersionsCommand compare("v0001", kCurrentSongSide, {}, &queue);
    REQUIRE(compare.execute(project));
    Job job;
    REQUIRE(waitForJob(queue, compare.getCreatedId(), job));
    INFO(job.error);
    CHECK(job.status == JobStatus::Done);
    const auto parsed = juce::JSON::parse(juce::String(job.resultRef));
    CHECK(parsed.hasProperty("changes"));
    CHECK(parsed["summary"].toString().startsWith("No differences"));

    AuditionRequest request;
    request.side = "v0001";
    AuditionVersionCommand listen(request, {}, &queue);
    REQUIRE(listen.execute(project));
    REQUIRE(waitForJob(queue, listen.getCreatedId(), job));
    CHECK(job.status == JobStatus::Done);
    CHECK(static_cast<double>(juce::JSON::parse(juce::String(job.resultRef))["peak"]) > 0.1);
    CHECK(serializeProject(project, 0.0, false) == before);
    CHECK(stack.getUndoSize() == 0);
    CHECK_FALSE(stack.hasUnsavedChanges());

    // The window: every row has Listen and Compare beside Restore, inside the row, and each calls its action.
    std::string listened, compared;
    bool listenedNow = false;
    VersionsPanel::Actions actions;
    actions.listen = [&listened](const ProjectVersion& v) { listened = v.id; };
    actions.compare = [&compared](const ProjectVersion& v) { compared = v.id; };
    actions.listenNow = [&listenedNow] { listenedNow = true; };
    keepVersion(project, "Brighter chorus");
    VersionsPanel panel(versionStoreFolder(project), actions);
    panel.setSize(900, 600);
    REQUIRE(panel.rowCount() == 2);
    for (int i = 0; i < 2; ++i) {
        auto* row = panel.rowAt(i);
        for (auto* b : {&row->listenButton(), &row->compareButton(), &row->restoreButton(), &row->deleteButton()}) {
            CHECK(b->getWidth() >= 70);
            CHECK(row->getLocalBounds().contains(b->getBounds()));
        }
        CHECK_FALSE(row->listenButton().getBounds().intersects(row->compareButton().getBounds()));
    }
    // triggerClick() only POSTS a click and this process has no dispatch loop, so the handlers are called.
    panel.rowAt(1)->listenButton().onClick();
    panel.rowAt(0)->compareButton().onClick();
    panel.listenNowButton().onClick();
    CHECK(listened == "v0001");
    CHECK(compared == "v0002");
    CHECK(listenedNow);
    CHECK(panel.detailsBox().getHeight() >= 100);

    panel.showDetails(describeComparison(compareOrFail(project, "v0001", kCurrentSongSide), 200));
    CHECK(panel.detailsText().find("No differences") != std::string::npos);
    CHECK_FALSE(panel.playAudition(std::make_shared<juce::AudioBuffer<float>>(1, 10), "Playing x."));
    CHECK(panel.statusText().find("No audio output is open") != std::string::npos);

    if (const char* shot = std::getenv("TOCCO_F49S2_SNAPSHOT")) {
        panel.showDetails("1 difference from 'Vocal I like' (v0001) to the song as it is now.\n"
                          "  - Track 'Take': region at bar 1, beat 1 (rgn_take) changed: sound: recording #1a2b3c4d -> recording #9f8e7d6c.");
        panel.say("Playing 'Vocal I like' (v0001), from bar 1, beat 1 to bar 2, beat 1 (2.0 s). Press Stop to stop.");
        const juce::Image image = panel.createComponentSnapshot(panel.getLocalBounds(), true, 1.0f);
        juce::FileOutputStream out{juce::File{juce::String(shot)}};
        out.setPosition(0); out.truncate();
        juce::PNGImageFormat().writeImageToStream(image, out);
    }
}
