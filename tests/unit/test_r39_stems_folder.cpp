/*
 * test_r39_stems_folder.cpp -- R39: "Import a Stems Folder" (src/state/StemsFolderImport.h).
 *
 * A stems folder is the audio and MIDI files one music service exported together; they all start at time 0 on ONE
 * clock. Brought in one file at a time, the MIDI lost its tempo map and slid about a second away from the recordings.
 *
 * Every file here is BUILT AT RUN TIME in a per-run temp folder and deleted afterwards: click WAVs written with
 * JUCE's WAV writer and MIDI files written with juce::MidiFile. Nothing is committed, and none of it is anybody's music.
 *
 * The drift case is the one that matters: a click late in a recording (past 60 s, after three tempo changes) and the
 * MIDI note written for the same moment must SOUND within 10 ms of each other. It is measured by rendering the song,
 * not by reading back the fields the import wrote, so it fails if the recording is stamped with the song's first tempo.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include "TestFixtures.h"
#include <shadow/ShadowState.h>
#include <state/CommandVocabulary.h>
#include <state/SongFeel.h>
#include <state/StemsFolderImport.h>
#include <state/UndoStack.h>
#include <juce_audio_formats/juce_audio_formats.h>

using namespace MusiqueBox;
using namespace MusiqueBox::stems_folder;

namespace {

constexpr int kTicksPerBeat = 480;
constexpr double kSampleRate = 44100.0;
constexpr double kClickBeat = 116.0;   // bar 30, beat 1: after three tempo changes, past one minute

/** One planted tempo step: from this beat on, a beat lasts this many microseconds (how a MIDI file writes tempo). */
struct PlantedTempo { double beat; int microsecondsPerBeat; };

/** 120, 100, 140, 90 and 126 BPM: far enough apart that one flat tempo is seconds wrong by beat 116. */
const std::vector<PlantedTempo>& plantedMap() {
    static const std::vector<PlantedTempo> map{{0, 500000}, {32, 600000}, {64, 428571}, {96, 666667}, {128, 476190}};
    return map;
}

/** Seconds from the start to `beat`, worked out from the planted table alone (none of Tocco's tempo code). */
double plantedSecondsAt(double beat) {
    double seconds = 0.0;
    const auto& map = plantedMap();
    for (size_t i = 0; i < map.size(); ++i) {
        const double end = (i + 1 < map.size()) ? std::min(beat, map[i + 1].beat) : beat;
        if (end > map[i].beat) seconds += (end - map[i].beat) * map[i].microsecondsPerBeat / 1e6;
    }
    return seconds;
}

/** A per-run folder holding the pretend export and the song's own folder; deleted when the test ends, pass or fail. */
struct TempExport {
    juce::File root = juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("tocco_r39_stems", "");
    juce::File stems = root.getChildFile("export");
    juce::File songFolder = root.getChildFile("song");
    TempExport() { REQUIRE(stems.createDirectory()); REQUIRE(songFolder.createDirectory()); }
    ~TempExport() { root.deleteRecursively(); }
    juce::File file(const juce::String& name) const { return stems.getChildFile(name); }
};

/** Writes a mono WAV of `seconds` of silence with one short loud click starting at `clickSeconds` (< 0 = no click). */
void writeClickWav(const juce::File& file, double seconds, double clickSeconds) {
    juce::AudioBuffer<float> audio(1, static_cast<int>(seconds * kSampleRate));
    audio.clear();
    if (clickSeconds >= 0.0)
        for (int i = 0; i < 32; ++i) audio.setSample(0, static_cast<int>(std::lround(clickSeconds * kSampleRate)) + i, 0.9f);
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wav.createWriterFor(new juce::FileOutputStream(file), kSampleRate, 1, 16, {}, 0));
    REQUIRE(writer != nullptr);
    REQUIRE(writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples()));
}

/** The conductor track every file of one export carries: 4/4 and the tempo steps. */
juce::MidiMessageSequence conductorTrack(const std::vector<PlantedTempo>& map) {
    juce::MidiMessageSequence track;
    track.addEvent(juce::MidiMessage::timeSignatureMetaEvent(4, 4), 0.0);
    for (const auto& step : map)
        track.addEvent(juce::MidiMessage::tempoMetaEvent(step.microsecondsPerBeat), step.beat * kTicksPerBeat);
    return track;
}

/** Adds one note: a quarter of a beat long, at `beat`. */
void addNote(juce::MidiMessageSequence& track, int channel, int pitch, double beat) {
    track.addEvent(juce::MidiMessage::noteOn(channel, pitch, static_cast<juce::uint8>(100)), beat * kTicksPerBeat);
    track.addEvent(juce::MidiMessage::noteOff(channel, pitch), (beat + 0.25) * kTicksPerBeat);
}

void writeMidi(const juce::File& file, const std::vector<juce::MidiMessageSequence>& tracks) {
    juce::MidiFile midi;
    midi.setTicksPerQuarterNote(kTicksPerBeat);
    for (const auto& track : tracks) midi.addTrack(track);
    file.deleteFile();   // JUCE's output stream APPENDS to a file that exists; a rewritten fixture must start empty
    juce::FileOutputStream out(file);
    REQUIRE(out.openedOk());
    REQUIRE(midi.writeTo(out));
}

/** The drum file: channel 10, a snare on beats 2 and 4 of 32 bars, and a kick exactly at the click's beat. */
void writeDrumMidi(const juce::File& file, const std::vector<PlantedTempo>& map) {
    juce::MidiMessageSequence drums;
    for (int bar = 0; bar < 32; ++bar) { addNote(drums, 10, 38, bar * 4.0 + 1.0); addNote(drums, 10, 38, bar * 4.0 + 3.0); }
    addNote(drums, 10, 36, kClickBeat);
    writeMidi(file, {conductorTrack(map), drums});
}

/** The keyboard file: ONE electric piano (program 4) split over four tracks of 5 notes each, and one bass track (program 33, 3 notes). */
void writeKeysMidi(const juce::File& file, const std::vector<PlantedTempo>& map) {
    std::vector<juce::MidiMessageSequence> tracks{conductorTrack(map)};
    for (int part = 0; part < 4; ++part) {
        juce::MidiMessageSequence piano;
        piano.addEvent(juce::MidiMessage::programChange(part + 1, 4), 0.0);
        for (int n = 0; n < 5; ++n) addNote(piano, part + 1, 60 + part, n * 4.0 + part);
        tracks.push_back(piano);
    }
    juce::MidiMessageSequence bass;
    bass.addEvent(juce::MidiMessage::programChange(5, 33), 0.0);
    for (int n = 0; n < 3; ++n) addNote(bass, 5, 36, n * 8.0);
    tracks.push_back(bass);
    writeMidi(file, tracks);
}

/**
 * The whole pretend export: three recordings and two MIDI files sharing the planted map. The drum recording is 66 s
 * long with its click at the planted second of kClickBeat. One recording's name carries "132bpm": a trap, because a
 * tempo read from a file name must not stretch a stem.
 */
void writeExport(const TempExport& t) {
    writeClickWav(t.file("Test Song (Drums).wav"), 66.0, plantedSecondsAt(kClickBeat));
    writeClickWav(t.file("Test Song (Bass).wav"), 2.0, -1.0);
    writeClickWav(t.file("Test Song (Keys 132bpm).wav"), 2.0, -1.0);
    writeDrumMidi(t.file("Test Song (Drums).mid"), plantedMap());
    writeKeysMidi(t.file("Test Song (Keys).mid"), plantedMap());
}

/** An empty song whose own folder is inside the temp folder, so brought-in recordings are deleted with it. */
ProjectState emptySongIn(const TempExport& t) {
    ProjectState song;
    song.sandboxProjectRoot = t.songFolder.getFullPathName().toStdString();
    return song;
}

std::string saved(const ProjectState& song) { return serializeProject(song, 0.0, false); }

bool importFolder(ProjectState& song, UndoStack& history, const TempExport& t) {
    return history.executeCommand(std::make_unique<ImportStemsFolderCommand>(t.stems.getFullPathName().toStdString()), song);
}

const Track* trackNamed(const ProjectState& song, const std::string& name) {
    for (const auto& track : song.tracks) if (track.name == name) return &track;
    return nullptr;
}

/** The second at which the track's sound first gets loud between two beats, found by RENDERING it; -1 when it never does. */
double renderedClickSeconds(ProjectState& song, const std::string& trackId, double fromBeat, double toBeat) {
    RenderRangeToBufferCommand render(fromBeat, toBeat, static_cast<int>(kSampleRate), trackId);
    REQUIRE(render.execute(song));
    const auto& sound = render.getBuffer();
    for (int i = 0; i < sound.getNumSamples(); ++i)
        if (std::abs(sound.getSample(0, i)) > 0.2f)
            return song.tempoMap.beatsToSeconds(fromBeat, song.bpm) + i / static_cast<double>(render.getSampleRate());
    return -1.0;
}

} // namespace

TEST_CASE("A stems folder lands at beat 0 on the folder's own tempo map, merged and muted", "[r39_stems]") {
    TempExport t; writeExport(t);
    ProjectState song = emptySongIn(t); UndoStack history(10);
    REQUIRE(importFolder(song, history, t));

    // The song's tempo map is the planted one, step for step (a MIDI file stores microseconds, hence the margin).
    REQUIRE(song.tempoMap.events.size() == plantedMap().size());
    for (size_t i = 0; i < plantedMap().size(); ++i) {
        CHECK(song.tempoMap.events[i].startBeat == Catch::Approx(plantedMap()[i].beat));
        CHECK(song.tempoMap.events[i].bpm == Catch::Approx(60e6 / plantedMap()[i].microsecondsPerBeat).margin(0.001));
    }
    CHECK(song.bpm == Catch::Approx(120.0));
    CHECK(song.timeSignatureNumerator == 4);

    // Three instruments from six MIDI tracks, then three recordings: six tracks, each with one region at beat 0.
    REQUIRE(song.tracks.size() == 6);
    for (const auto& track : song.tracks) {
        REQUIRE(track.regions.size() == 1);
        CHECK(track.regions[0].startBeat == 0.0);
        CHECK(track.regions[0].serviceId == song_feel::kStemsFolderService);
        CHECK(track.isMuted == (track.type == TrackType::Midi));   // the notes are for reading; the recordings play
    }

    // The electric piano that was split over four tracks is ONE track holding all twenty notes.
    const Track* piano = trackNamed(song, "Electric Piano 1 (notes)");
    REQUIRE(piano != nullptr);
    CHECK(piano->regions[0].midiNotes.size() == 20);
    REQUIRE(trackNamed(song, "Electric Bass (finger) (notes)") != nullptr);
    CHECK(trackNamed(song, "Electric Bass (finger) (notes)")->regions[0].midiNotes.size() == 3);
    const Track* drumNotes = trackNamed(song, "Drums (notes)");
    REQUIRE(drumNotes != nullptr);
    CHECK(drumNotes->sfzPath.find("drum") != std::string::npos);   // song_feel reads only a drum-kit sound as drums

    // Every recording plays at its own speed: no tempo stamped, length = its true seconds through the tempo map.
    for (const std::string name : {"Drums", "Bass", "Keys 132bpm"}) {
        const Track* track = trackNamed(song, name);
        REQUIRE(track != nullptr);
        const Region& region = track->regions[0];
        CHECK(region.loopBpmPolicy == "ignore");
        CHECK(region.loopOriginalBpm == 0.0);
        CHECK(region.transposeSemitones == 0);
        CHECK(region.name == name);   // no "[Tempo-locked]" or "[Auto-tempo]" label
        const double seconds = name == "Drums" ? 66.0 : 2.0;
        CHECK(song.tempoMap.beatsToSeconds(region.lengthBeats, song.bpm) == Catch::Approx(seconds).margin(0.001));
        CHECK_FALSE(juce::File::isAbsolutePath(juce::String(region.fileReference)));   // it came INTO the song's folder
    }
}

TEST_CASE("A late click in a stem's recording and its MIDI note sound within 10 ms of each other", "[r39_stems]") {
    TempExport t; writeExport(t);
    ProjectState song = emptySongIn(t); UndoStack history(10);
    REQUIRE(importFolder(song, history, t));
    REQUIRE(plantedSecondsAt(kClickBeat) > 60.0);   // the fixture really is "late in the song"

    // Where the MIDI note sits, in seconds, through the SONG's tempo map.
    const Track* drumNotes = trackNamed(song, "Drums (notes)");
    REQUIRE(drumNotes != nullptr);
    double noteSeconds = -1.0;
    for (const auto& note : drumNotes->regions[0].midiNotes)
        if (note.pitch == 36) noteSeconds = song.tempoMap.beatsToSeconds(note.startBeat, song.bpm);
    CHECK(noteSeconds == Catch::Approx(plantedSecondsAt(kClickBeat)).margin(0.001));

    // Where the recording's click is HEARD: render the recording's track around it and find the click.
    const Track* drums = trackNamed(song, "Drums");
    REQUIRE(drums != nullptr);
    const double heardSeconds = renderedClickSeconds(song, drums->id, kClickBeat - 8.0, kClickBeat + 8.0);
    INFO("MIDI note at " << noteSeconds << " s; the recording's click is heard at " << heardSeconds << " s");
    REQUIRE(heardSeconds >= 0.0);
    CHECK(std::abs(heardSeconds - noteSeconds) < 0.010);
}

TEST_CASE("MIDI files that disagree on the tempo are refused by name and the song is unchanged", "[r39_stems]") {
    TempExport t; writeExport(t);
    auto otherClock = plantedMap();
    otherClock[2].microsecondsPerBeat = 400000;   // 150 BPM from beat 64 where the drum file says 140
    writeKeysMidi(t.file("Test Song (Keys).mid"), otherClock);

    ProjectState song = emptySongIn(t); UndoStack history(10);
    const std::string before = saved(song);
    CHECK_FALSE(importFolder(song, history, t));
    const std::string why = history.getLastErrorMsg();
    CHECK(why.find("Test Song (Drums).mid") != std::string::npos);
    CHECK(why.find("Test Song (Keys).mid") != std::string::npos);
    CHECK(why.find("nothing was imported") != std::string::npos);
    CHECK(saved(song) == before);
    CHECK(song.tracks.empty());
}

TEST_CASE("A song that already has parts is refused and unchanged", "[r39_stems]") {
    TempExport t; writeExport(t);
    ProjectState song = emptySongIn(t); UndoStack history(10);
    REQUIRE(history.executeCommand(std::make_unique<AddTrackCommand>("trk_mine", "Mine", TrackType::Midi), song));
    findTrack(song, "trk_mine")->regions.push_back(Region{"rgn_mine", RegionType::Midi, "Mine", 0.0, 4.0, "", {}});
    const std::string before = saved(song);

    CHECK_FALSE(importFolder(song, history, t));
    CHECK(history.getLastErrorMsg().find("already has parts") != std::string::npos);
    CHECK(history.getLastErrorMsg().find("File > New") != std::string::npos);
    CHECK(saved(song) == before);
    CHECK_FALSE(previewPlan(song, t.stems).refusal.empty());   // the preview says the same, before anyone presses Import
}

TEST_CASE("One Undo takes a stems folder back out exactly, and a preview changes nothing", "[r39_stems]") {
    TempExport t; writeExport(t);
    ProjectState song = emptySongIn(t); UndoStack history(10);
    const std::string before = saved(song);

    const Plan plan = previewPlan(song, t.stems);
    REQUIRE(plan.refusal.empty());
    CHECK(describe(plan).find("5 files; 6 MIDI tracks merged into 3 instruments; tempo map adopted (4 changes); all at beat 0; "
                              "the MIDI tracks are muted: they are for reading.") == 0);
    CHECK(saved(song) == before);
    CHECK_FALSE(t.songFolder.getChildFile("audio").exists());   // a preview copies no file into the song either

    REQUIRE(importFolder(song, history, t));
    CHECK(saved(song) != before);
    CHECK(history.getUndoSize() == 1);   // the whole folder is one step
    REQUIRE(history.undo(song));
    CHECK(saved(song) == before);

    // The command's own undo (what a failed composite would call) is exact too.
    ImportStemsFolderCommand direct(t.stems.getFullPathName().toStdString());
    REQUIRE(direct.execute(song));
    REQUIRE(direct.undo(song));
    CHECK(saved(song) == before);
}

TEST_CASE("After a stems folder import the song's feel is read from the muted drum notes", "[r39_stems]") {
    TempExport t; writeExport(t);
    ProjectState song = emptySongIn(t); UndoStack history(10);
    CHECK(song_feel::effectiveFeel(song).feel.empty());   // nothing to read yet
    REQUIRE(importFolder(song, history, t));
    const auto feel = song_feel::effectiveFeel(song);
    CHECK(feel.feel == song_feel::kNormal);   // the planted snare is on 2 and 4
    CHECK(feel.from == "drums");

    // The exception is for the stems copy only: a drum part somebody muted still does not set the walk.
    Track* drumNotes = findTrack(song, trackNamed(song, "Drums (notes)")->id);
    drumNotes->regions[0].serviceId.clear();
    CHECK(song_feel::effectiveFeel(song).feel.empty());
}

TEST_CASE("A folder with no MIDI keeps the song's tempo and still plays each recording at its own speed", "[r39_stems]") {
    TempExport t;
    writeClickWav(t.file("Take (Guitar).wav"), 2.0, -1.0);
    writeClickWav(t.file("Take (Voice).wav"), 3.0, -1.0);
    ProjectState song = emptySongIn(t); UndoStack history(10);
    song.bpm = 90.0;
    REQUIRE(importFolder(song, history, t));
    CHECK(song.bpm == 90.0);
    CHECK(song.tempoMap.events.empty());
    REQUIRE(trackNamed(song, "Guitar") != nullptr);
    CHECK(trackNamed(song, "Guitar")->regions[0].lengthBeats == Catch::Approx(3.0));   // 2 s at 90 BPM
    CHECK(history.getLastResultMessage().find("no MIDI files, so the song keeps its own tempo") != std::string::npos);
}

TEST_CASE("An empty folder is refused with what to do", "[r39_stems]") {
    TempExport t;
    ProjectState song = emptySongIn(t); UndoStack history(10);
    CHECK_FALSE(importFolder(song, history, t));
    CHECK(history.getLastErrorMsg().find("holds no audio or MIDI files") != std::string::npos);
}

TEST_CASE("The AI's reply stays under 1 KB even with 40 MIDI tracks and long names", "[r39_stems]") {
    TempExport t;
    std::vector<juce::MidiMessageSequence> tracks{conductorTrack(plantedMap())};
    for (int program = 0; program < 40; ++program) {   // forty different instruments: nothing merges
        juce::MidiMessageSequence track;
        track.addEvent(juce::MidiMessage::programChange(1 + program % 9, program), 0.0);
        addNote(track, 1 + program % 9, 60, program);
        tracks.push_back(track);
    }
    writeMidi(t.file("A Very Long Song Title That Goes On And On (Everything).mid"), tracks);
    for (int i = 0; i < 6; ++i)
        writeClickWav(t.file("A Very Long Song Title That Goes On And On (Backing Vocals Number " + juce::String(i) + ").wav"), 1.0, -1.0);

    ProjectState song = emptySongIn(t);
    const Plan plan = previewPlan(song, t.stems);
    REQUIRE(plan.refusal.empty());
    const std::string preview = aiReply(describe(plan), true);
    INFO(preview);
    CHECK(preview.size() < 1024);
    CHECK(aiReply(describe(plan), false).size() < 1024);
    CHECK(preview.find("Preview, nothing has changed yet.") == 0);
    CHECK(preview.find("7 files; 40 MIDI tracks merged into 40 instruments") != std::string::npos);
    CHECK(preview.find(" more.") != std::string::npos);   // 46 parts never fit in 16 lines
    CHECK(std::count(preview.begin(), preview.end(), '\n') <= kMaxPartLines + 2);

    UndoStack history(10);
    REQUIRE(importFolder(song, history, t));
    CHECK(song.tracks.size() == 46);
}
