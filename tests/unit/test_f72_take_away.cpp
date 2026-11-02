/*
==============================================================================
    test_f72_take_away.cpp
    F72 -- A Song You Can Take Away. Archive, unfinished saves, export formats,
    stems, song notes and the export writer's failure paths.

    WHAT THIS FILE COSTS (Rule 28). Each case works in its own folder under the
    temp directory and deletes it. It writes a handful of short WAVs (at most a
    few seconds), renders a few seconds of audio offline (the format table case
    renders one short song once per listed combination), constructs at most one
    JobQueue per case and one heaped AudioEngine (autosave case). No
    MainComponent, no AudioEngine on the stack, no plugin scan, no audio device.

    THE NUMBERS, READ OFF THE REQUIREMENT (Rule 25). "A finished song and its
    editable sources can leave the development machine intact": so the proof is
    not "the archive function returned true" but "the archive, MOVED to another
    folder, names no sound that is outside it" -- every clip, take, frozen render
    and imported instrument sample of the original is found inside the moved
    folder, byte-for-byte the original.
==============================================================================
*/

#include <catch2/catch_test_macros.hpp>

#include <engine/AudioEngine.h>
#include <engine/JobQueue.h>
#include <engine/ExportFormats.h>
#include <engine/OfflineRenderService.h>
#include <shadow/ShadowState.h>
#include <common/AppPaths.h>
#include <state/CommandVocabulary.h>
#include <state/LibraryPack.h>
#include <state/PathUtils.h>
#include <state/ProjectArchive.h>
#include <state/ProjectPersistence.h>
#include <state/PublishService.h>
#include <state/SongNotes.h>
#include <state/UndoStack.h>

#include "TestFixtures.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_cryptography/juce_cryptography.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>

using namespace MusiqueBox;

namespace {

constexpr int kRate = 44100;

struct TempFolder {
    juce::File dir;
    explicit TempFolder(const char* name)
        : dir(juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile(name)) {
        dir.deleteRecursively();
        dir.createDirectory();
    }
    ~TempFolder() { dir.deleteRecursively(); }
};

/** `seconds` of a sine at `hz`, mono 16-bit, so each file's bytes differ by its pitch. */
void writeTone(const juce::File& file, float hz, double seconds = 0.5) {
    file.getParentDirectory().createDirectory();
    file.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(new juce::FileOutputStream(file), kRate, 1, 16, {}, 0));
    REQUIRE(writer != nullptr);
    juce::AudioBuffer<float> buf(1, static_cast<int>(seconds * kRate));
    for (int i = 0; i < buf.getNumSamples(); ++i)
        buf.setSample(0, i, 0.5f * std::sin(2.0f * juce::MathConstants<float>::pi * hz * static_cast<float>(i) / kRate));
    writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
}

Region audioRegion(const std::string& id, const std::string& ref) {
    Region region;
    region.id = id;
    region.name = id;
    region.type = RegionType::Audio;
    region.fileReference = ref;
    region.lengthBeats = 1.0;
    return region;
}

/** A saved song holding one of every kind of sound an archive must carry. */
ProjectState songWithEverything(const juce::File& folder) {
    writeTone(folder.getChildFile("audio/clip.wav"), 220.0f);
    writeTone(folder.getChildFile("audio/take_b.wav"), 330.0f);
    writeTone(folder.getChildFile("frozen/keys_freeze.wav"), 440.0f);
    writeTone(folder.getChildFile("instruments/pad/samples/pad_c4.wav"), 261.6f);
    REQUIRE(folder.getChildFile("instruments/pad/pad.sfz").replaceWithText("<region> sample=samples/pad_c4.wav\n"));
    ProjectState song;
    song.projectFilePath = folder.getChildFile("song.tocco").getFullPathName().toStdString();
    song.projectId = "f72-everything";
    Track audio; audio.id = "trk_1"; audio.name = "Vocal"; audio.type = TrackType::Audio;
    auto region = audioRegion("reg_1", "audio/clip.wav");
    Take take; take.takeId = "take_2"; take.fileReference = "audio/take_b.wav";
    region.takes.push_back(take);
    audio.regions.push_back(region);
    Track keys; keys.id = "trk_2"; keys.name = "Keys"; keys.type = TrackType::Midi;
    keys.sfzPath = "instruments/pad/pad.sfz";
    keys.isFrozen = true; keys.frozenFileReference = "frozen/keys_freeze.wav";
    InsertEffect plugin; plugin.id = "fx_1"; plugin.type = EffectType::VstPlugin; plugin.pluginName = "Far Away Synth";
    plugin.pluginPath = folder.getChildFile("no-such/FarAway.clap").getFullPathName().toStdString();
    plugin.pluginAssetPaths = {folder.getChildFile("no-such/bank.wav").getFullPathName().toStdString()};
    keys.inserts.push_back(plugin);
    song.tracks = {audio, keys};
    song.nextTrackId = 3; song.nextRegionId = 2; song.nextTakeId = 3; song.nextInsertId = 2;
    return song;
}

/** A collaboration history holding one candidate still WAITING for a decision ("prepared") and one
    the musician turned down: what an archive must carry, and what a recovery must never grant. */
const char* kPendingHistory = R"({"schema_version":1,"generation":1,"intentions":[],"active_intention":"","expired_records":0,"candidates":[{"id":"waiting-fixture","status":"prepared","generation":1,"concern":"Make room for the vocal","decision_reason":""},{"id":"rejected-fixture","status":"rejected","generation":1,"concern":"Keep the original melody","decision_reason":"The original leaves more space"}]})";

/** The same JSON however it is spaced, so a re-serialised copy compares equal. */
std::string normalJson(const std::string& text) { return juce::JSON::toString(juce::JSON::parse(juce::String(text)), true).toStdString(); }

/** The status the history gives one candidate ("" if it is not there). */
std::string candidateStatus(const std::string& history, const std::string& id) {
    const auto rows = juce::JSON::parse(juce::String(history)).getProperty("candidates", {});
    if (auto* list = rows.getArray())
        for (const auto& row : *list)
            if (row.getProperty("id", "").toString() == juce::String(id)) return row.getProperty("status", "").toString().toStdString();
    return {};
}

bool waitForJob(JobQueue& queue, const std::string& id, Job& out, int seconds = 30) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds); // fixed once (Rule 23)
    while (std::chrono::steady_clock::now() < deadline) {
        if (queue.getJob(id, out) && out.status != JobStatus::Queued && out.status != JobStatus::Running) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

ProjectState reopen(const juce::File& file) {
    ProjectState loaded;
    LoadProjectCommand load(file.getFullPathName().toStdString());
    INFO(load.getErrorMessage());
    REQUIRE(load.execute(loaded));
    return loaded;
}

ArchiveParams archiveInto(const juce::File& folder, const std::string& name) {
    ArchiveParams params;
    params.destinationFolder = folder.getFullPathName().toStdString();
    params.archiveName = name;
    return params;
}

} // namespace

TEST_CASE("F72 s1: an archive moved to another folder holds every sound its song names", "[f72][f72_archive]") {
    TempFolder home("ToccoTest_F72_ArchiveHome");
    TempFolder elsewhere("ToccoTest_F72_ArchiveElsewhere");
    const auto song = songWithEverything(home.dir.getChildFile("song"));
    const auto archived = PublishService::archiveProject(song, archiveInto(home.dir.getChildFile("song/archives"), "Take Away"));
    INFO(archived.errorMessage);
    REQUIRE(archived.success);
    CHECK(archived.assetCountCopied == 5); // clip, take, frozen render, the .sfz and its one sample

    const auto moved = elsewhere.dir.getChildFile("Take Away");
    REQUIRE(juce::File(archived.archiveDirectoryPath).moveFileTo(moved));
    const auto reopened = reopen(moved.getChildFile("Take Away.mbx"));
    CHECK(archiveSelfContainmentProblems(reopened, moved).empty());

    // Byte-for-byte the original sounds, not files that merely share their names.
    const juce::File origin(home.dir.getChildFile("song"));
    CHECK(resolveAssetPath(reopened.tracks[0].regions[0].fileReference, reopened).hasIdenticalContentTo(origin.getChildFile("audio/clip.wav")));
    CHECK(resolveAssetPath(reopened.tracks[0].regions[0].takes[0].fileReference, reopened).hasIdenticalContentTo(origin.getChildFile("audio/take_b.wav")));
    CHECK(resolveAssetPath(reopened.tracks[1].frozenFileReference, reopened).hasIdenticalContentTo(origin.getChildFile("frozen/keys_freeze.wav")));
    const auto sfz = resolveAssetPath(reopened.tracks[1].sfzPath, reopened);
    REQUIRE(sfz.isAChildOf(moved));
    CHECK(sfz.getSiblingFile("samples/pad_c4.wav").hasIdenticalContentTo(origin.getChildFile("instruments/pad/samples/pad_c4.wav")));

    // The contents list names the plugin and its file as needed-but-not-included.
    const auto contents = moved.getChildFile(kArchiveContentsText).loadFileAsString();
    CHECK(contents.contains("Far Away Synth"));
    CHECK(contents.contains("NOT found on this computer; not included"));
    CHECK(contents.contains("bank.wav"));
    CHECK(contents.contains("clean Undo"));
    const auto json = juce::JSON::parse(moved.getChildFile(kArchiveContentsJson).loadFileAsString());
    CHECK(json["carried"].getArray()->size() == 4); // clip, take, frozen render, the .sfz (its sample travels inside its folder)
    CHECK_FALSE(moved.getChildFile("FarAway.clap").exists());
}

TEST_CASE("F72 s1: an archive is never merged into an existing folder", "[f72][f72_archive]") {
    TempFolder home("ToccoTest_F72_ArchiveExisting");
    const auto song = songWithEverything(home.dir.getChildFile("song"));
    const auto archives = home.dir.getChildFile("song/archives");
    const auto existing = archives.getChildFile("Take Away");
    REQUIRE(existing.getChildFile("older.txt").create());
    const auto refused = PublishService::archiveProject(song, archiveInto(archives, "Take Away"));
    CHECK_FALSE(refused.success);
    CHECK(refused.errorMessage.find("already exists") != std::string::npos);
    CHECK(existing.getNumberOfChildFiles(juce::File::findFilesAndDirectories) == 1);
}

TEST_CASE("F72 s1: a song with a missing sound is not archived, and nothing is left behind", "[f72][f72_archive]") {
    TempFolder home("ToccoTest_F72_ArchiveMissing");
    auto song = songWithEverything(home.dir.getChildFile("song"));
    REQUIRE(home.dir.getChildFile("song/frozen/keys_freeze.wav").deleteFile());
    const auto archives = home.dir.getChildFile("song/archives");
    const auto refused = PublishService::archiveProject(song, archiveInto(archives, "Take Away"));
    CHECK_FALSE(refused.success);
    CHECK(refused.errorMessage.find("frozen track 'frozen/keys_freeze.wav'") != std::string::npos);
    CHECK(refused.errorMessage.find("Relink") != std::string::npos);
    CHECK(archives.getNumberOfChildFiles(juce::File::findFilesAndDirectories | juce::File::ignoreHiddenFiles, "*") == 0);
}

TEST_CASE("F72 s1 planted: a staged archive missing one sound is refused and never delivered", "[f72][f72_archive]") {
    TempFolder home("ToccoTest_F72_ArchivePlanted");
    const auto song = songWithEverything(home.dir.getChildFile("song"));
    const auto archives = home.dir.getChildFile("song/archives");
    ArchiveOptions plant;
    plant.beforeCheck = [](const juce::File& staging) {
        // The defect a careless copier makes: the song file names a take it did not carry.
        REQUIRE(staging.getChildFile("audio/take_b.wav").deleteFile());
    };
    const auto refused = buildProjectArchive(song, archiveInto(archives, "Take Away"), &plant);
    CHECK_FALSE(refused.success);
    CHECK(refused.errorMessage.find("would not open complete elsewhere") != std::string::npos);
    CHECK(refused.errorMessage.find("take 'audio/take_b.wav'") != std::string::npos);
    CHECK_FALSE(archives.getChildFile("Take Away").exists());
    juce::Array<juce::File> leftovers;
    archives.findChildFiles(leftovers, juce::File::findFilesAndDirectories, false, "*");
    CHECK(leftovers.isEmpty());
}

// ---------------------------------------------------------------------------------------------
// Stage 1: a save cut off part-way
// ---------------------------------------------------------------------------------------------

namespace {

/** A MIDI song saved at `file`, so a second save has an older complete one to fall back on. */
ProjectState savedMidiSong(const juce::File& file, int pitch) {
    ProjectState song;
    song.projectId = "f72-midi";
    Track keys; keys.id = "trk_1"; keys.name = "Keys"; keys.type = TrackType::Midi;
    Region region; region.id = "reg_1"; region.lengthBeats = 4.0;
    MidiNote note; note.id = "note_1"; note.pitch = pitch; note.startBeat = 0.0; note.lengthBeats = 2.0; note.velocity = 0.8f;
    region.midiNotes.push_back(note);
    keys.regions.push_back(region);
    song.tracks.push_back(keys);
    song.nextTrackId = 2; song.nextRegionId = 2; song.nextNoteId = 2;
    const auto saved = saveProjectTransaction(song, file, nullptr, nullptr);
    INFO(saved.error);
    REQUIRE(saved.success);
    return saved.savedProject;
}

std::string openMessage(const juce::File& file, ProjectState& into) {
    LoadProjectCommand load(file.getFullPathName().toStdString());
    INFO(load.getErrorMessage());
    REQUIRE(load.execute(into));
    return load.getResultMessage();
}

} // namespace

TEST_CASE("F72 s1: opening a song names a save that was cut off, and opens the last complete one", "[f72][f72_recovery]") {
    TempFolder folder("ToccoTest_F72_Unfinished");
    const auto file = folder.dir.getChildFile("song.tocco");
    savedMidiSong(file, 60);
    ProjectState opened;
    CHECK(openMessage(file, opened).find("cut off") == std::string::npos); // silent when healthy

    SECTION("cut off before the song file moved: the older song opens, and the folder is named") {
        const auto leftover = folder.dir.getChildFile(".song.tocco.save-1234");
        REQUIRE(leftover.createDirectory());
        REQUIRE(leftover.getChildFile("project.new").replaceWithText("{\"half\": true}"));
        const auto message = openMessage(file, opened);
        CHECK(message.find("was cut off part-way") != std::string::npos);
        CHECK(message.find("was not used") != std::string::npos);
        CHECK(message.find(leftover.getFullPathName().toStdString()) != std::string::npos);
        CHECK(opened.tracks[0].regions[0].midiNotes[0].pitch == 60);
        CHECK(leftover.isDirectory()); // kept for the person to look at, never deleted by opening
    }
    SECTION("cut off while tidying up after the song file moved: said to be complete") {
        REQUIRE(folder.dir.getChildFile(".song.tocco.save-5678/rollback/original.bak").create()); // create() makes the folders
        CHECK(openMessage(file, opened).find("finished but was cut off while tidying up; nothing was lost") != std::string::npos);
    }
}

TEST_CASE("F72 s1: a save that fails part-way (disk full, access denied) leaves the older song whole", "[f72][f72_recovery]") {
    TempFolder folder("ToccoTest_F72_SaveFaults");
    const auto file = folder.dir.getChildFile("song.tocco");
    auto song = songWithEverything(folder.dir);
    REQUIRE(saveProjectTransaction(song, file, nullptr, nullptr).success);
    const auto before = file.loadFileAsString();
    song.bpm = 97.0;
    for (const char* why : {"There is not enough space on the disk.", "Access is denied."}) {
        SaveProjectOptions faulty;
        faulty.copyFile = [why](const juce::File&, const juce::File&, std::string& error) { error = why; return false; };
        // Saving into a NEW folder forces every sound to be copied, so the fault fires mid-save.
        const auto target = folder.dir.getChildFile("moved/song.tocco");
        const auto failed = saveProjectTransaction(song, target, nullptr, nullptr, &faulty);
        CHECK_FALSE(failed.success);
        CHECK(failed.error == why);
        CHECK_FALSE(target.exists());
        juce::Array<juce::File> left;
        target.getParentDirectory().findChildFiles(left, juce::File::findFilesAndDirectories, true, "*");
        CHECK(left.isEmpty()); // no staging folder, no half-copied sound
    }
    CHECK(file.loadFileAsString() == before);
}

TEST_CASE("F72 s1: damaged side files never stop the song opening, and are named", "[f72][f72_recovery]") {
    TempFolder folder("ToccoTest_F72_CorruptSidecars");
    const auto file = folder.dir.getChildFile("song.tocco");
    const auto song = savedMidiSong(file, 64);
    const auto hash = juce::SHA256(file).toHexString().toStdString();
    std::string error;
    REQUIRE(validateProjectCommit(file, song.projectId, hash, error));
    REQUIRE(file.getSiblingFile("song.tocco.commit.json").replaceWithText("{ not json"));
    CHECK_FALSE(validateProjectCommit(file, song.projectId, hash, error));
    CHECK(error == "Project save marker is malformed");
    REQUIRE(juce::File(getProjectUndoHistoryFile(file.getFullPathName().toStdString())).replaceWithText("\x01\x02garbage"));
    REQUIRE(juce::File(getProjectJobQueueFile(file.getFullPathName().toStdString())).replaceWithText("[[[["));
    ProjectState opened;
    openMessage(file, opened); // the song itself still opens: Undo and jobs are separate files
    CHECK(opened.tracks[0].regions[0].midiNotes[0].pitch == 64);
    UndoStack history;
    std::string undoError;
    CHECK_FALSE(history.loadFromFile(getProjectUndoHistoryFile(file.getFullPathName().toStdString()), opened, undoError, song.projectId, hash));
    CHECK_FALSE(undoError.empty());
}

TEST_CASE("F72 s1: a recovered autosave never comes back recording or playing", "[f72][f72_recovery]") {
    TempFolder folder("ToccoTest_F72_Autosave");
    auto song = savedMidiSong(folder.dir.getChildFile("song.tocco"), 62);
    song.collaborationHistoryJson = kPendingHistory; // an AI proposal waiting for a yes or no
    REQUIRE(candidateStatus(song.collaborationHistoryJson, "waiting-fixture") == "prepared");
    // What performAutosave writes in the middle of a recording take.
    const auto autosave = folder.dir.getChildFile("song.tocco.tocco.autosave");
    REQUIRE(autosave.replaceWithText(juce::String(serializeProject(song, 3.0, true, true))));
    ProjectState recovered;
    openMessage(autosave, recovered);
    auto engine = TestFixtures::makeEngine();
    engine->syncProjectGlobalState(recovered);
    CHECK_FALSE(engine->isRecording());
    CHECK_FALSE(engine->isPlaying());
    // The waiting proposal is still waiting: recovering is not a Keep, and nothing was decided.
    CHECK(candidateStatus(recovered.collaborationHistoryJson, "waiting-fixture") == "prepared");
    CHECK(candidateStatus(recovered.collaborationHistoryJson, "rejected-fixture") == "rejected");
    CHECK(recovered.collaborationDecisions.empty());
}

// ---------------------------------------------------------------------------------------------
// Stage 2: exports that mean what they say
// ---------------------------------------------------------------------------------------------

namespace {

constexpr int kFixtureRate = 48000;

/** Two seconds of silence with a single loud sample at the very first and very last frame:
    the "first and last musical events" an export must keep, countable to the sample. */
void writeClickFixture(const juce::File& file) {
    file.getParentDirectory().createDirectory();
    file.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(new juce::FileOutputStream(file), kFixtureRate, 1, 24, {}, 0));
    REQUIRE(writer != nullptr);
    juce::AudioBuffer<float> buf(1, 2 * kFixtureRate);
    buf.clear();
    buf.setSample(0, 0, 0.8f);
    buf.setSample(0, buf.getNumSamples() - 1, 0.8f);
    writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
}

/** At 120 BPM four beats are exactly two seconds: the fixture fills the region end to end. */
ProjectState clickSong(const juce::File& root) {
    writeClickFixture(root.getChildFile("audio/clicks.wav"));
    ProjectState song;
    song.sandboxProjectRoot = root.getFullPathName().toStdString();
    song.bpm = 120.0;
    Track track; track.id = "trk_1"; track.name = "Clicks"; track.type = TrackType::Audio;
    auto region = audioRegion("reg_1", "audio/clicks.wav");
    region.lengthBeats = 4.0;
    track.regions.push_back(region);
    song.tracks.push_back(track);
    song.nextTrackId = 2; song.nextRegionId = 2;
    return song;
}

struct Decoded { int channels{0}; double rate{0}; int bits{0}; juce::AudioBuffer<float> audio; };

Decoded decode(const juce::File& file) {
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    Decoded out;
    if (!reader) return out;
    out.channels = static_cast<int>(reader->numChannels);
    out.rate = reader->sampleRate;
    out.bits = static_cast<int>(reader->bitsPerSample);
    out.audio.setSize(out.channels, static_cast<int>(reader->lengthInSamples));
    reader->read(&out.audio, 0, out.audio.getNumSamples(), 0, true, true);
    return out;
}

/** Index of the first / last frame louder than `floor` on the left channel (-1 = none). */
std::pair<int, int> soundingSpan(const juce::AudioBuffer<float>& audio, float floor = 0.05f) {
    int first = -1, last = -1;
    for (int i = 0; i < audio.getNumSamples(); ++i)
        if (std::abs(audio.getSample(0, i)) > floor) { if (first < 0) first = i; last = i; }
    return {first, last};
}

OfflineRenderResult exportTo(const ProjectState& song, const juce::File& file, double start, double end,
                             int rate, int bits, const std::string& format, int kbps = 192) {
    OfflineRenderParams params;
    params.startBeat = start;
    params.endBeat = end;
    params.sampleRate = rate;
    return OfflineRenderService::renderToFile(song, params, file.getFullPathName().toStdString(), bits, format, kbps);
}

} // namespace

TEST_CASE("F72 s2: the first and last events land on the first and last sample, in WAV and AIFF", "[f72][f72_export]") {
    TempFolder root("ToccoTest_F72_Clicks");
    const auto song = clickSong(root.dir);
    for (const std::string format : {"wav", "aiff"}) {
        const auto file = root.dir.getChildFile("whole" + findExportFormat(format)->extension);
        const auto result = exportTo(song, file, 0.0, 4.0, kFixtureRate, 24, format);
        INFO(format << ": " << result.errorMessage);
        REQUIRE(result.success);
        const auto heard = decode(file);
        CHECK(heard.rate == kFixtureRate);
        CHECK(heard.bits == 24);
        CHECK(heard.audio.getNumSamples() == 2 * kFixtureRate); // 4 beats at 120 BPM, to the sample
        const auto span = soundingSpan(heard.audio);
        CHECK(span.first == 0);
        CHECK(span.second == 2 * kFixtureRate - 1);
    }
    // A range [1, 3) beats is the middle second: both clicks are outside it.
    const auto middle = root.dir.getChildFile("middle.wav");
    REQUIRE(exportTo(song, middle, 1.0, 3.0, kFixtureRate, 24, "wav").success);
    const auto heard = decode(middle);
    CHECK(heard.audio.getNumSamples() == kFixtureRate);
    CHECK(soundingSpan(heard.audio).first == -1);
}

TEST_CASE("F72 s2: a request the format table does not list is refused, and nothing is written", "[f72][f72_export]") {
    TempFolder root("ToccoTest_F72_Refusals");
    const auto song = clickSong(root.dir);
    struct Case { std::string format; int rate; int bits; int kbps; std::string file; std::string says; };
    const std::vector<Case> cases = {
        {"mp3", 96000, 16, 192, "a.mp3", "mp3 export does not offer 96000 Hz"},
        {"wav", 44100, 20, 192, "b.wav", "wav export does not offer 20-bit"},
        {"mp3", 44100, 16, 200, "c.mp3", "mp3 export does not offer 200 kbps"},
        {"aiff", 44100, 32, 192, "d.aiff", "aiff export does not offer 32-bit"},
        {"flac", 44100, 16, 192, "e.flac", "Tocco cannot write 'flac' audio"},
        {"wav", 44100, 16, 192, "f.mp3", "ends in .mp3 but the format chosen is wav"},
    };
    for (const auto& c : cases) {
        const auto file = root.dir.getChildFile(c.file);
        const auto result = exportTo(song, file, 0.0, 4.0, c.rate, c.bits, c.format, c.kbps);
        INFO(c.file << ": " << result.errorMessage);
        CHECK_FALSE(result.success);
        CHECK(result.errorMessage.find(c.says) != std::string::npos);
        CHECK_FALSE(file.exists());
    }
    juce::Array<juce::File> left;
    root.dir.findChildFiles(left, juce::File::findFiles, false, "*.tmp*");
    CHECK(left.isEmpty());
}

TEST_CASE("F72 s2: every combination the format table lists really encodes and decodes here", "[f72][f72_export][f72_formats]") {
    TempFolder root("ToccoTest_F72_FormatTable");
    const auto song = clickSong(root.dir);
    int checked = 0, outsideOnly = 0;
    for (const auto& format : exportFormats()) {
        const auto qualities = format.compressed ? format.bitratesKbps : format.bitDepths;
        for (int rate : format.sampleRates) for (int quality : qualities) {
            const auto file = root.dir.getChildFile(format.id + "_" + std::to_string(rate) + "_" + std::to_string(quality) + format.extension);
            const auto result = exportTo(song, file, 0.0, 4.0, rate, format.compressed ? 16 : quality, format.id,
                                         format.compressed ? quality : 192);
            INFO(file.getFileName() << ": " << result.errorMessage);
            REQUIRE(result.success);
            ++checked;
            juce::AudioFormatManager readers;
            readers.registerBasicFormats();
            if (readers.findFormatForFileExtension(format.extension) == nullptr) {
                // Tocco has no reader for this format (AAC). The file is checked by ffprobe in
                // tests/e2e/test_f72_take_away.py instead; here only that it was written.
                CHECK(file.getSize() > 1000);
                ++outsideOnly;
                file.deleteFile();
                continue;
            }
            const auto heard = decode(file);
            CHECK(heard.rate == rate);
            CHECK(heard.channels == 2);
            // Compressed formats add encoder padding; the length is within 0.15 s of two seconds.
            CHECK(std::abs(heard.audio.getNumSamples() / static_cast<double>(rate) - 2.0) <= (format.compressed ? 0.15 : 0.0));
            CHECK(heard.audio.getMagnitude(0, heard.audio.getNumSamples()) > 0.05f);
            file.deleteFile();
        }
    }
    CHECK(checked == 50);
    CHECK(outsideOnly == 8); // every AAC combination, and nothing else
}

TEST_CASE("F72 s2: the metronome and the reference track never reach an export", "[f72][f72_export]") {
    TempFolder root("ToccoTest_F72_NoClick");
    auto song = clickSong(root.dir);
    REQUIRE(exportTo(song, root.dir.getChildFile("plain.wav"), 0.0, 4.0, kFixtureRate, 32, "wav").success);
    writeTone(root.dir.getChildFile("audio/reference.wav"), 1000.0f, 3.0);
    song.metronomeEnabled = true;
    song.countInEnabled = true;
    song.referenceTrackPath = "audio/reference.wav";
    song.referenceTrackActive = true;
    REQUIRE(exportTo(song, root.dir.getChildFile("with_click.wav"), 0.0, 4.0, kFixtureRate, 32, "wav").success);
    CHECK(root.dir.getChildFile("plain.wav").hasIdenticalContentTo(root.dir.getChildFile("with_click.wav")));
}

TEST_CASE("F72 s2: stems of two tracks with one name are two files, and they add up to the mix", "[f72][f72_stems]") {
    TempFolder root("ToccoTest_F72_Stems");
    auto song = clickSong(root.dir);
    writeTone(root.dir.getChildFile("audio/tone.wav"), 440.0f, 2.0);
    Track second; second.id = "trk_2"; second.name = "Clicks"; second.type = TrackType::Audio;
    auto region = audioRegion("reg_2", "audio/tone.wav");
    region.lengthBeats = 4.0;
    second.regions.push_back(region);
    song.tracks.push_back(second);
    song.nextTrackId = 3; song.nextRegionId = 3;
    StemExportParams params;
    params.destinationFolder = root.dir.getChildFile("stems").getFullPathName().toStdString();
    params.startBeat = 0.0; params.endBeat = 4.0; params.sampleRate = kFixtureRate; params.bitDepth = 32;
    const auto stems = OfflineRenderService::exportStems(song, params);
    INFO(stems.errorMessage);
    REQUIRE(stems.success);
    REQUIRE(stems.exportedFilePaths.size() == 2);
    CHECK(juce::File(stems.exportedFilePaths[0]).getFileName() == "Clicks.wav");
    CHECK(juce::File(stems.exportedFilePaths[1]).getFileName() == "Clicks_2.wav");
    // With no master processing the mix is the sum of the stems (both start at beat 0).
    const auto mixFile = root.dir.getChildFile("mix.wav");
    REQUIRE(exportTo(song, mixFile, 0.0, 4.0, kFixtureRate, 32, "wav").success);
    const auto mix = decode(mixFile);
    const auto a = decode(juce::File(stems.exportedFilePaths[0]));
    const auto b = decode(juce::File(stems.exportedFilePaths[1]));
    REQUIRE(mix.audio.getNumSamples() == a.audio.getNumSamples());
    float worst = 0.0f;
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < mix.audio.getNumSamples(); ++i)
            worst = std::max(worst, std::abs(mix.audio.getSample(ch, i) - a.audio.getSample(ch, i) - b.audio.getSample(ch, i)));
    CHECK(worst < 1.0e-4f);
}

TEST_CASE("F72 s2: MIDI export carries the key and the sections, and says what it leaves out", "[f72][f72_midi]") {
    TempFolder root("ToccoTest_F72_Midi");
    auto song = savedMidiSong(root.dir.getChildFile("song.tocco"), 60);
    song.keyRoot = "E"; song.keyScale = "minor";            // E minor: one sharp
    song.sections = {{"sec_1", "Verse", 0.0, 4.0}, {"sec_2", "Chorus", 4.0, 4.0}};
    Track audio; audio.id = "trk_9"; audio.name = "Vox"; audio.type = TrackType::Audio;
    song.tracks.push_back(audio);
    const auto file = root.dir.getChildFile("song.mid");
    ExportMidiFileCommand exportMidi(file.getFullPathName().toStdString());
    REQUIRE(exportMidi.execute(song));
    juce::MidiFile read;
    juce::FileInputStream in(file);
    REQUIRE(read.readFrom(in));
    const auto* timeline = read.getTrack(0);
    bool keyFound = false;
    std::vector<std::pair<std::string, double>> markers;
    for (int i = 0; i < timeline->getNumEvents(); ++i) {
        const auto& m = timeline->getEventPointer(i)->message;
        if (m.isKeySignatureMetaEvent()) keyFound = m.getKeySignatureNumberOfSharpsOrFlats() == 1 && !m.isKeySignatureMajorKey();
        if (m.isTextMetaEvent() && m.getMetaEventType() == 6)
            markers.push_back({m.getTextFromTextMetaEvent().toStdString(), m.getTimeStamp() / 960.0});
    }
    CHECK(keyFound);
    REQUIRE(markers.size() == 2);
    CHECK(markers[0] == std::make_pair(std::string("Verse"), 0.0));
    CHECK(markers[1] == std::make_pair(std::string("Chorus"), 4.0));
    CHECK(exportMidi.getResultMessage().find("1 audio or bus track(s) are not in the MIDI file") != std::string::npos);
    CHECK(exportMidi.getResultMessage().find("effects, mixer levels and automation are not in the MIDI file") != std::string::npos);
    song.keyScale = "dorian";
    REQUIRE(exportMidi.execute(song));
    CHECK(exportMidi.getResultMessage().find("has no MIDI key signature") != std::string::npos);
}

TEST_CASE("F72 s2: the key signatures of all twelve majors and minors follow the circle of fifths", "[f72][f72_midi]") {
    // Written out from a music-theory table, not from the arithmetic in the code (Rule 25).
    const std::vector<std::tuple<std::string, std::string, int>> expected = {
        {"C", "major", 0}, {"G", "major", 1}, {"D", "major", 2}, {"A", "major", 3}, {"E", "major", 4}, {"B", "major", 5},
        {"F#", "major", 6}, {"F", "major", -1}, {"Bb", "major", -2}, {"Eb", "major", -3}, {"Ab", "major", -4}, {"Db", "major", -5},
        {"A", "minor", 0}, {"E", "minor", 1}, {"B", "minor", 2}, {"F#", "minor", 3}, {"C#", "minor", 4}, {"G#", "minor", 5},
        {"D#", "minor", 6}, {"D", "minor", -1}, {"G", "minor", -2}, {"C", "minor", -3}, {"F", "minor", -4}, {"Bb", "minor", -5}};
    for (const auto& [root, scale, want] : expected) {
        ProjectState song; song.keyRoot = root; song.keyScale = scale;
        int got = 99; bool minor = false;
        INFO(root << " " << scale);
        REQUIRE(midiKeySignature(song, got, minor));
        CHECK(got == want);
        CHECK(minor == (scale == "minor"));
    }
}

// ---------------------------------------------------------------------------------------------
// Stage 3: notes, Finish Song, and failure inside the real writer
// ---------------------------------------------------------------------------------------------

TEST_CASE("F72 s3: song notes are one Undo, survive save and reopen, and refuse what is not text", "[f72][f72_notes]") {
    TempFolder root("ToccoTest_F72_Notes");
    const auto file = root.dir.getChildFile("song.tocco");
    auto song = savedMidiSong(file, 60);
    const auto emptyFile = file.loadFileAsString();
    CHECK_FALSE(emptyFile.contains("song_notes")); // an older song's file is unchanged by the new field
    UndoStack history;
    // "Café" and an em dash, written as their UTF-8 bytes so the compiler cannot re-encode them.
    const std::string notes = "Bridge needs a new chord.\nCaf\xC3\xA9 take 3 was the one \xE2\x80\x94 keep it.";
    REQUIRE(history.executeCommand(std::make_unique<SetSongNotesCommand>(notes), song));
    CHECK(song.songNotes == notes);
    REQUIRE(history.undo(song));
    CHECK(song.songNotes.empty());
    REQUIRE(history.redo(song));
    REQUIRE(saveProjectTransaction(song, file, &history, nullptr).success);
    ProjectState reopened;
    openMessage(file, reopened);
    CHECK(reopened.songNotes == notes);
    CHECK_FALSE(history.executeCommand(std::make_unique<SetSongNotesCommand>(std::string(kSongNotesMaxBytes + 1, 'x')), song));
    CHECK(history.getLastErrorMsg().find("limited to 64 KB") != std::string::npos);
    CHECK_FALSE(history.executeCommand(std::make_unique<SetSongNotesCommand>(std::string("\xff\xfe bad")), song));
    CHECK(history.getLastErrorMsg().find("ordinary text") != std::string::npos);
    CHECK(song.songNotes == notes);
}

TEST_CASE("F72 s3: Finish Song writes exactly the quality asked for, the notes, and who owns each sound", "[f72][f72_finish]") {
    TempFolder root("ToccoTest_F72_Finish");
    auto song = clickSong(root.dir);
    song.songNotes = "Mixed on headphones \xE2\x80\x94 check the low end.";
    PublishParams params;
    params.destinationFolder = root.dir.getChildFile("finished").getFullPathName().toStdString();
    params.bitDepth = 24;              // the window offers "WAV 24-bit"; the destination's default is 16
    params.sampleRate = kFixtureRate;
    const auto published = PublishService::publishSong(song, params);
    INFO(published.errorMessage);
    REQUIRE(published.success);
    const auto heard = decode(juce::File(published.exportedAudioPath));
    CHECK(heard.bits == 24);
    CHECK(heard.rate == kFixtureRate);
    const auto folder = root.dir.getChildFile("finished");
    CHECK(folder.getChildFile(kSongNotesFileName).loadFileAsString() == juce::String::fromUTF8(song.songNotes.c_str()));
    const auto card = folder.getChildFile("SONG_CARD.md").loadFileAsString();
    CHECK(card.contains("NOTES.txt"));
    CHECK(card.contains("are the musician's own"));
    CHECK(card.contains("Nothing was uploaded, emailed or published"));
    CHECK_FALSE(card.containsIgnoreCase("author"));
    CHECK(published.deliveredFiles.size() == 4); // audio, song_card.json, SONG_CARD.md, NOTES.txt

    // AAC cannot be read back by Tocco, so Finish Song (which proves each file by decoding it)
    // refuses it before rendering, and says where AAC can still be written.
    params.format = "m4a"; params.bitrateKbps = 192;
    params.destinationFolder = root.dir.getChildFile("aac").getFullPathName().toStdString();
    const auto aac = PublishService::publishSong(song, params);
    CHECK_FALSE(aac.success);
    CHECK(aac.errorMessage.find("Export Audio can still write AAC") != std::string::npos);
    CHECK_FALSE(root.dir.getChildFile("aac").getChildFile("song_card.json").exists());
}

TEST_CASE("F72 s3: a disk filling or memory running out inside the writer keeps the earlier export", "[f72][f72_faults]") {
    TempFolder root("ToccoTest_F72_WriterFaults");
    const auto song = clickSong(root.dir);
    const auto file = root.dir.getChildFile("song.wav");
    REQUIRE(exportTo(song, file, 0.0, 4.0, kFixtureRate, 16, "wav").success);
    const auto good = juce::SHA256(file).toHexString();
    auto nothingLeft = [&] {
        juce::Array<juce::File> left;
        file.getParentDirectory().findChildFiles(left, juce::File::findFiles, false, "*.tmp*");
        return left.isEmpty();
    };

    // A full disk is a failure the writer REPORTS: success false, the reason in words.
    OfflineRenderService::setExportFaultForTests(2, false);
    const auto full = exportTo(song, file, 0.0, 4.0, kFixtureRate, 24, "wav");
    OfflineRenderService::setExportFaultForTests(0);
    CHECK_FALSE(full.success);
    CHECK(full.errorMessage.find("not enough space on the disk") != std::string::npos);
    CHECK(juce::SHA256(file).toHexString() == good);
    CHECK(nothingLeft());

    // Running out of memory is NOT caught by the writer, on purpose: std::bad_alloc leaves
    // renderToFile (its temp-file guard deletes the half-written file on the way out) and the job
    // queue turns it into a failed job with a sentence (JobQueue.cpp, "ran out of memory").
    OfflineRenderService::setExportFaultForTests(2, true);
    CHECK_THROWS_AS(exportTo(song, file, 0.0, 4.0, kFixtureRate, 24, "wav"), std::bad_alloc);
    OfflineRenderService::setExportFaultForTests(0);
    CHECK(juce::SHA256(file).toHexString() == good);
    CHECK(nothingLeft());

    // ...and through the real job route, a person sees a FAILED job saying so, not a crash.
    JobQueue queue;
    OfflineRenderService::setExportFaultForTests(2, true);
    const auto id = queue.enqueue("export_audio", "Export Audio", 5,
        [copy = ProjectState(song), file](std::function<bool()> cancelled, std::function<void(float)> progress, std::string& error, std::string&) mutable {
            RenderToFileCommand command(file.getFullPathName().toStdString(), 0.0, 4.0, kFixtureRate, 24);
            const bool ok = command.execute(copy, cancelled, progress);
            if (!ok) error = command.getErrorMessage();
            return ok;
        });
    Job job;
    REQUIRE(waitForJob(queue, id, job));
    OfflineRenderService::setExportFaultForTests(0);
    queue.shutdown();
    CHECK(job.status == JobStatus::Failed);
    CHECK(job.error.find("ran out of memory") != std::string::npos);
    CHECK(juce::SHA256(file).toHexString() == good);
    CHECK(nothingLeft());
}

TEST_CASE("F72 s3: Cancel stops an archive between steps and leaves nothing; a cancelled job says Cancelled", "[f72][f72_faults][f72_archive]") {
    TempFolder home("ToccoTest_F72_ArchiveCancel");
    const auto song = songWithEverything(home.dir.getChildFile("song"));
    const auto archives = home.dir.getChildFile("song/archives");
    for (int stopAt = 1; stopAt <= 3; ++stopAt) {   // before the copy, after it, after the check
        int asked = 0;
        auto params = archiveInto(archives, "Cancelled");
        params.isCancelled = [&asked, stopAt] { return ++asked >= stopAt; };
        const auto cancelled = PublishService::archiveProject(song, params);
        INFO("cancel at check " << stopAt);
        CHECK_FALSE(cancelled.success);
        CHECK(cancelled.errorMessage == "Archive cancelled; nothing was written.");
        juce::Array<juce::File> left;
        archives.findChildFiles(left, juce::File::findFilesAndDirectories, false, "*");
        CHECK(left.isEmpty());
    }

    // The job route: the queue's Cancel reaches the archive, and the job's status is Cancelled.
    JobQueue queue;
    std::atomic<bool> started{false}, release{false};
    const auto id = queue.enqueue("archive_project", "Archive Project", 5,
        [&, copy = song](std::function<bool()> cancelled, std::function<void(float)>, std::string& error, std::string&) mutable {
            started = true;
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10); // Rule 23
            while (!release && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            ArchiveProjectCommand command(archives.getFullPathName().toStdString(), "Job Cancelled");
            const bool ok = command.execute(copy, cancelled);
            if (!ok) error = command.getErrorMessage();
            return ok;
        });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!started && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    REQUIRE(started);
    REQUIRE(queue.cancelJob(id));
    release = true;
    Job job;
    REQUIRE(waitForJob(queue, id, job));
    queue.shutdown();
    CHECK(job.status == JobStatus::Cancelled);
    CHECK_FALSE(archives.getChildFile("Job Cancelled").exists());
}

TEST_CASE("F72 s2: MP3 and AAC are offered only where Windows has their encoder", "[f72][f72_export]") {
    // Asked of Windows on this computer (MFTEnumEx), not assumed. This machine has both; an "N"
    // edition of Windows would not, and the refusal sentence names why.
    CHECK(exportEncoderAvailable("wav"));
    CHECK(exportEncoderAvailable("aiff"));
    CHECK(exportEncoderAvailable("mp3"));
    CHECK(exportEncoderAvailable("m4a"));
    CHECK_FALSE(exportEncoderAvailable("flac"));
    CHECK(missingEncoderSentence("mp3").find("Media Feature Pack") != std::string::npos);
    CHECK(missingEncoderSentence("aac").find("cannot write m4a here") != std::string::npos);
}

TEST_CASE("F72 s3: a stem export that fails or is cancelled half-way leaves the folder exactly as it was", "[f72][f72_faults][f72_stems]") {
    TempFolder root("ToccoTest_F72_StemFaults");
    auto song = clickSong(root.dir);
    Track second = song.tracks[0]; second.id = "trk_2"; second.name = "Second";
    second.regions[0].id = "reg_2";
    song.tracks.push_back(second);
    const auto stemsDir = root.dir.getChildFile("stems");
    StemExportParams params;
    params.destinationFolder = stemsDir.getFullPathName().toStdString();
    params.endBeat = 4.0; params.sampleRate = kFixtureRate;
    REQUIRE(OfflineRenderService::exportStems(song, params).success);
    const auto first = juce::SHA256(stemsDir.getChildFile("Clicks.wav")).toHexString();
    params.bitDepth = 24; // a different export, so a half-delivered one would show

    // The fault lands in the SECOND stem's writer: the first stem is already rendered.
    const int blocksPerStem = static_cast<int>(std::ceil(2.0 * kFixtureRate / 512.0));
    OfflineRenderService::setExportFaultForTests(blocksPerStem + 2);
    const auto failed = OfflineRenderService::exportStems(song, params);
    OfflineRenderService::setExportFaultForTests(0);
    CHECK_FALSE(failed.success);
    CHECK(failed.errorMessage.find("Second") != std::string::npos);
    CHECK(juce::SHA256(stemsDir.getChildFile("Clicks.wav")).toHexString() == first);

    int calls = 0;
    params.isCancelled = [&calls] { return ++calls > 3; };
    const auto cancelled = OfflineRenderService::exportStems(song, params);
    CHECK_FALSE(cancelled.success);
    CHECK(cancelled.errorMessage.find("cancel") != std::string::npos);
    CHECK(juce::SHA256(stemsDir.getChildFile("Clicks.wav")).toHexString() == first);
    juce::Array<juce::File> everything;
    stemsDir.findChildFiles(everything, juce::File::findFilesAndDirectories, false, "*");
    CHECK(everything.size() == 2); // Clicks.wav and Second.wav from the first export, no staging folder
}

TEST_CASE("F72 s3: an archive carries the notes as NOTES.txt beside the song", "[f72][f72_notes][f72_archive]") {
    TempFolder home("ToccoTest_F72_ArchiveNotes");
    auto song = songWithEverything(home.dir.getChildFile("song"));
    song.songNotes = "Take 2 is the keeper.";
    const auto archived = PublishService::archiveProject(song, archiveInto(home.dir.getChildFile("song/archives"), "With Notes"));
    INFO(archived.errorMessage);
    REQUIRE(archived.success);
    CHECK(juce::File(archived.archiveDirectoryPath).getChildFile(kSongNotesFileName).loadFileAsString() == "Take 2 is the keeper.");
}

TEST_CASE("F72 s3: an archive opened where its loop pack is not installed still plays the song's own copy", "[f72][f72_archive]") {
    TempFolder home("ToccoTest_F72_ArchivePack");
    const auto fixture = juce::File::getCurrentWorkingDirectory().getChildFile("tests/fixtures/f52_packs/valid");
    const auto source = home.dir.getChildFile("pack-source");
    REQUIRE(fixture.copyDirectoryTo(source));
    auto manifest = juce::JSON::parse(source.getChildFile("tocco-pack.json"));
    const auto id = "f72-" + juce::Uuid().toString();
    manifest.getDynamicObject()->setProperty("id", id);
    REQUIRE(source.getChildFile("tocco-pack.json").replaceWithText(juce::JSON::toString(manifest)));
    REQUIRE(installLibraryPack(source)["status"].toString() == "installed");
    const auto installedLoop = toccoApplicationDataDirectory().getChildFile("library_packs").getChildFile(id).getChildFile("loops/pulse.wav");
    REQUIRE(installedLoop.existsAsFile());
    const auto loopBytes = installedLoop.loadFileAsString();

    ProjectState song;
    song.projectFilePath = home.dir.getChildFile("song/song.tocco").getFullPathName().toStdString();
    Track track; track.id = "audio"; track.type = TrackType::Audio; track.name = "Loop"; song.tracks.push_back(track);
    ImportAudioFileCommand insert("audio", installedLoop.getFullPathName().toStdString(), 0, "loop", 100, "apply");
    INFO(insert.getErrorMessage());
    REQUIRE(insert.execute(song));
    REQUIRE(saveProjectTransaction(song, juce::File(song.projectFilePath), nullptr, nullptr).success);
    const auto archived = PublishService::archiveProject(song, archiveInto(home.dir.getChildFile("song/archives"), "Pack Song"));
    INFO(archived.errorMessage);
    REQUIRE(archived.success);

    REQUIRE(removeLibraryPack(id)["status"].toString() == "removed");   // the optional pack is gone
    CHECK_FALSE(installedLoop.existsAsFile());
    const auto reopened = reopen(juce::File(archived.projectFilePath));
    const auto sound = resolveAssetPath(reopened.tracks[0].regions[0].fileReference, reopened);
    CHECK(sound.isAChildOf(juce::File(archived.archiveDirectoryPath)));
    CHECK(sound.loadFileAsString() == loopBytes);                     // the song's own copy, intact
}

TEST_CASE("F72 s2: a fixed tail keeps the reverb ringing after the last click, and only the reverb", "[f72][f72_export]") {
    TempFolder root("ToccoTest_F72_Tail");
    auto dry = clickSong(root.dir);
    auto wet = dry;
    InsertEffect reverb; reverb.id = "fx_1"; reverb.type = EffectType::Reverb;
    reverb.reverbRoomSize = 0.9f; reverb.reverbMix = 0.5f;
    wet.tracks[0].inserts.push_back(reverb);
    wet.nextInsertId = 2;
    auto finish = [&](const ProjectState& song, const std::string& folder, const std::string& tail) {
        PublishParams params;
        params.destinationFolder = root.dir.getChildFile(folder).getFullPathName().toStdString();
        params.sampleRate = kFixtureRate; params.bitDepth = 32; params.tailMode = tail; params.tailSeconds = 2.0;
        const auto published = PublishService::publishSong(song, params);
        INFO(published.errorMessage);
        REQUIRE(published.success);
        return decode(juce::File(published.exportedAudioPath));
    };
    const auto none = finish(wet, "none", "none");
    const auto tail = finish(wet, "tail", "fixed");
    const auto dryTail = finish(dry, "drytail", "fixed");
    CHECK(none.audio.getNumSamples() == 2 * kFixtureRate);         // 4 beats at 120 BPM
    CHECK(std::abs(tail.audio.getNumSamples() - 4 * kFixtureRate) <= 1); // + 2 seconds of tail
    const int after = 2 * kFixtureRate + kFixtureRate / 10;          // from 0.1 s after the last click
    const float ringing = tail.audio.getMagnitude(0, after, tail.audio.getNumSamples() - after);
    const float silence = dryTail.audio.getMagnitude(0, after, dryTail.audio.getNumSamples() - after);
    INFO("reverb tail peak " << ringing << ", dry tail peak " << silence);
    CHECK(ringing > 0.001f);
    CHECK(silence < 1.0e-6f);
}

TEST_CASE("F72 s2: stems add up to the mix only when the master adds no non-linear processing", "[f72][f72_stems]") {
    TempFolder root("ToccoTest_F72_StemsNonlinear");
    auto song = clickSong(root.dir);
    writeTone(root.dir.getChildFile("audio/tone.wav"), 440.0f, 2.0);
    Track second; second.id = "trk_2"; second.name = "Tone"; second.type = TrackType::Audio;
    auto region = audioRegion("reg_2", "audio/tone.wav"); region.lengthBeats = 4.0;
    second.regions.push_back(region);
    song.tracks.push_back(second);
    InsertEffect drive; drive.id = "fx_9"; drive.type = EffectType::Saturation; drive.parameters["drive"] = 8.0f;
    song.masterInserts.push_back(drive);
    song.nextTrackId = 3; song.nextRegionId = 3; song.nextInsertId = 10;
    StemExportParams params;
    params.destinationFolder = root.dir.getChildFile("stems").getFullPathName().toStdString();
    params.endBeat = 4.0; params.sampleRate = kFixtureRate; params.bitDepth = 32;
    REQUIRE(OfflineRenderService::exportStems(song, params).success);
    const auto mixFile = root.dir.getChildFile("mix.wav");
    REQUIRE(exportTo(song, mixFile, 0.0, 4.0, kFixtureRate, 32, "wav").success);
    const auto mix = decode(mixFile);
    const auto a = decode(root.dir.getChildFile("stems/Clicks.wav"));
    const auto b = decode(root.dir.getChildFile("stems/Tone.wav"));
    float worst = 0.0f;
    for (int i = 0; i < mix.audio.getNumSamples(); ++i)
        worst = std::max(worst, std::abs(mix.audio.getSample(0, i) - a.audio.getSample(0, i) - b.audio.getSample(0, i)));
    // Stems are taken before the master (the default and the stated policy), so a saturating
    // master makes the finished mix differ from their sum; the difference is the master's.
    // Printed so the suite log carries the figure the notes quote.
    std::printf("[F72] largest mix-minus-stems difference with a saturating master: %.5f\n", worst);
    CHECK(worst > 0.01f);
}

TEST_CASE("F72 s1: an archive keeps tuning, automation, collaboration history and patch/pack versions", "[f72][f72_archive]") {
    TempFolder home("ToccoTest_F72_ArchiveKeeps");
    auto song = songWithEverything(home.dir.getChildFile("song"));
    song.projectTuning = "just_intonation_major";
    AutomationLane lane; lane.parameterId = "volume";
    lane.points = {{"ap_1", 0.0, -6.0f, "linear"}, {"ap_2", 2.0, 0.0f, "scurve"}};
    song.tracks[0].automationLanes.push_back(lane);
    song.nextAutomationPointId = 3;
    song.tracks[1].sfzPath.clear(); // keep this case about the song's data, not its instrument
    song.collaborationHistoryJson = kPendingHistory;
    // F55: the style pack (id, version, content hash) that made a kept option -- its "pack version".
    CollaborationDecision kept; kept.proposalId = "kept-fixture"; kept.author = "guest"; kept.sourceRevision = "rev-1";
    kept.generatorJson = R"({"pack_id":"codex.sparse-offbeat-support","version":"2","content_sha256":"ab12cd34","alternative":"B","seed":11})";
    song.collaborationDecisions.push_back(kept);
    // F67: the patch the track's controls came from, and that patch file's controls version.
    song.tracks[1].patchControls.patchName = "Bright Grand";
    song.tracks[1].patchControls.catalogueVersion = 3;
    song.tracks[1].patchControls.mapRevision = 2;
    {   // one real control: a set with none is not saved at all (ShadowState, F67), as before F72
        PatchControl tone; tone.id = "tone"; tone.label = "Tone"; tone.purpose = "Darker to brighter";
        PatchControlTarget target; target.parameterId = "synth:attack"; target.authored = "synth attack";
        tone.targets = {target};
        song.tracks[1].patchControls.controls.push_back(tone);
    }
    const auto archived = PublishService::archiveProject(song, archiveInto(home.dir.getChildFile("song/archives"), "Keeps"));
    INFO(archived.errorMessage);
    REQUIRE(archived.success);
    const auto reopened = reopen(juce::File(archived.projectFilePath));
    CHECK(reopened.projectTuning == "just_intonation_major");
    REQUIRE(reopened.tracks[0].automationLanes.size() == 1);
    CHECK(reopened.tracks[0].automationLanes[0].points.size() == 2);
    CHECK(reopened.tracks[0].automationLanes[0].points[1].curveShape == "scurve");
    REQUIRE_FALSE(reopened.collaborationHistoryJson.empty());
    CHECK(normalJson(reopened.collaborationHistoryJson) == normalJson(song.collaborationHistoryJson));
    CHECK(candidateStatus(reopened.collaborationHistoryJson, "waiting-fixture") == "prepared");
    REQUIRE(reopened.collaborationDecisions.size() == 1);
    CHECK(normalJson(reopened.collaborationDecisions[0].generatorJson) == normalJson(kept.generatorJson));
    CHECK(reopened.tracks[1].patchControls.patchName == "Bright Grand");
    CHECK(reopened.tracks[1].patchControls.catalogueVersion == 3);
    CHECK(reopened.tracks[1].patchControls.mapRevision == 2);
    REQUIRE(reopened.tracks[1].patchControls.controls.size() == 1);
    CHECK(reopened.tracks[1].patchControls.controls[0].id == "tone");
    CHECK(reopened.projectId == song.projectId); // the same song, carried, not a new one
}
