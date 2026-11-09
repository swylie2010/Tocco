/**
 * Hearing H1 -- Tocco reads a whole vocal, not its first two minutes.
 *
 * WHY: the first real song (R37) was a 261 s vocal. `analyze_pitch` refused anything over 120 s,
 * so the AI scoring it could not read the second half of the singer's line. Notes are now read
 * a piece at a time. These tests build their own audio (a sine that changes note every few
 * seconds); none of Sowily's audio is used.
 *
 * How the parts fit: `writeSteps` makes the file, `songWith` puts it in a song as one take,
 * `analyze` runs the real `analyze_pitch` job and parses its JSON answer.
 */
#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <state/PitchTakeJobs.h>
#include <engine/PitchAnalyzer.h>
#include <engine/NoteKeyReading.h>
#include <agent/HearingCheck.h>
#include <engine/JobQueue.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_events/juce_events.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

using namespace MusiqueBox;

namespace {
constexpr double kRate = 16000;   // low rate: the same analysis, a quarter of the work

/** A mono wav of `pitches` (MIDI), each held `stepSeconds` with a breath at its end. Output: the file. Side effects: writes it. */
juce::File writeSteps(const juce::File& dir, const std::vector<int>& pitches, double stepSeconds) {
    const int perStep = static_cast<int>(stepSeconds * kRate);
    juce::AudioBuffer<float> audio(1, perStep * static_cast<int>(pitches.size()));
    double phase = 0;
    for (size_t s = 0; s < pitches.size(); ++s) {
        const double hz = 440.0 * std::pow(2.0, (pitches[s] - 69) / 12.0);
        for (int i = 0; i < perStep; ++i) {
            // A quarter-second breath ends each note, so these cases test reading length, not
            // splitting; splitting a phrase sung without a breath has its own case below.
            const bool breath = i >= perStep - static_cast<int>(0.25 * kRate);
            audio.setSample(0, static_cast<int>(s) * perStep + i, breath ? 0.0f : static_cast<float>(0.5 * std::sin(phase)));
            phase += 2 * juce::MathConstants<double>::pi * hz / kRate;
        }
    }
    const auto file = dir.getChildFile("steps.wav");
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(new juce::FileOutputStream(file), kRate, 1, 16, {}, 0));
    REQUIRE(writer);
    writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples());
    return file;
}

/** A song holding `file` as track t1's only take. Tests must keep the song under the working folder. */
ProjectState songWith(const juce::File& dir, const juce::File& file) {
    ProjectState song;
    song.projectFilePath = dir.getChildFile("song.tocco").getFullPathName().toStdString();
    Track track; track.id = "t1"; track.name = "Vocal"; track.type = TrackType::Audio;
    Region region; region.id = "r1"; region.type = RegionType::Audio; region.lengthBeats = 4;
    region.fileReference = file.getFileName().toStdString();
    Take take; take.takeId = "take_1"; take.fileReference = region.fileReference; take.source = TakeSource::Recorded;
    region.takes.push_back(take); region.activeTakeId = "take_1";
    track.regions.push_back(region);
    song.tracks.push_back(track);
    return song;
}

/** Runs `analyze_pitch` on r1 and waits for it. Output: the parsed profile. */
PitchProfile analyze(const ProjectState& song) {
    std::string error;
    const auto id = enqueuePitchAnalysis(song, "r1", "", nullptr, error);
    INFO(error);
    REQUIRE_FALSE(id.empty());
    Job job;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(4);
    while (std::chrono::steady_clock::now() < deadline) {
        if (JobQueue::getSharedJobQueue().getJob(id, job) && job.status != JobStatus::Queued && job.status != JobStatus::Running) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    INFO(job.error);
    REQUIRE(job.status == JobStatus::Done);
    // The answer an AI reads carries the key of these notes, with no song change.
    CHECK(static_cast<bool>(juce::JSON::parse(job.resultRef).getProperty("key_reading", {}).getProperty("known", false)));
    return PitchProfile::fromJsonString(job.resultRef);
}

juce::File freshDir(const char* name) {
    auto dir = juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp").getNonexistentChildFile(name, "");
    REQUIRE(dir.createDirectory());
    return dir;
}
} // namespace

TEST_CASE("H1: analyze_pitch reads a vocal longer than two minutes to its end", "[hearing][h1]") {
    juce::ScopedJuceInitialiser_GUI gui;
    const auto dir = freshDir("tocco_h1_long");
    // 160 s: eight 20 s notes; the last three start at 100, 120 and 140 s. Before H1 the whole take was refused.
    const std::vector<int> pitches{57, 60, 64, 67, 62, 65, 69, 71};
    const auto profile = analyze(songWith(dir, writeSteps(dir, pitches, 20)));
    REQUIRE_FALSE(profile.frames.empty());
    CHECK(profile.frames.back().timeSec > 159);
    std::vector<int> late;
    for (const auto& note : profile.noteEvents) if (note.startSec > 99) late.push_back(note.targetPitch);
    CHECK(late == std::vector<int>{65, 69, 71});
    dir.deleteRecursively();
}

TEST_CASE("H1: reading in pieces gives the same notes as reading the take whole", "[hearing][h1]") {
    juce::ScopedJuceInitialiser_GUI gui;
    const auto dir = freshDir("tocco_h1_same");
    // 100 s with a note change every 7 s, so changes fall near the 60 s seam between pieces.
    const std::vector<int> pitches{55, 57, 59, 60, 62, 64, 65, 67, 69, 71, 72, 74, 76, 77, 79};
    const auto file = writeSteps(dir, pitches, 100.0 / 15);
    const auto pieces = analyze(songWith(dir, file));

    juce::AudioFormatManager formats; formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    REQUIRE(reader);
    juce::AudioBuffer<float> whole(1, static_cast<int>(reader->lengthInSamples));
    reader->read(&whole, 0, whole.getNumSamples(), 0, true, false);
    PitchAnalyzer::Options options;   // the job's settings at 16 kHz
    options.frameSize = static_cast<int>(std::round(2048 * kRate / 44100));
    options.hopSize = static_cast<int>(std::round(512 * kRate / 44100));
    const auto once = PitchAnalyzer::analyzeBuffer(whole, kRate, "r1", "take_1", "equal_temperament", options);

    REQUIRE(pieces.frames.size() == once.frames.size());
    int differ = 0;
    for (size_t i = 0; i < once.frames.size(); ++i)
        if (std::abs(pieces.frames[i].f0Hz - once.frames[i].f0Hz) > 0.01f
            || std::abs(pieces.frames[i].timeSec - once.frames[i].timeSec) > 1e-6) ++differ;
    CHECK(differ == 0);
    REQUIRE(pieces.noteEvents.size() == once.noteEvents.size());
    for (size_t i = 0; i < once.noteEvents.size(); ++i) CHECK(pieces.noteEvents[i].targetPitch == once.noteEvents[i].targetPitch);
    dir.deleteRecursively();
}

TEST_CASE("H1: the key is read from the singer's own notes, every matching scale named", "[hearing][h1]") {
    // The first real song's case (N38): a line in F minor pentatonic, which the whole-mix reading called C major.
    std::vector<PitchNoteEvent> line;
    double at = 0;
    for (int pitch : {65, 68, 70, 72, 75, 72, 70, 68, 65, 65, 77, 75, 72, 65}) {
        PitchNoteEvent n; n.startSec = at; n.durationSec = pitch % 12 == 5 ? 1.5 : 0.75; n.targetPitch = pitch;
        line.push_back(n); at += n.durationSec + 0.2;
    }
    const auto k = readKeyFromNotes(line);
    REQUIRE(k.known);
    CHECK(k.coreNotes.front() == "F");                       // the most-sung note leads
    auto core = k.coreNotes; std::sort(core.begin(), core.end());
    CHECK(core == std::vector<std::string>{"A#", "C", "D#", "F", "G#"});
    INFO("scales: " << juce::StringArray([&] { juce::StringArray a; for (auto& x : k.scales) a.add(x); return a; }()).joinIntoString(", "));
    REQUIRE(k.scales.size() >= 2);
    CHECK(k.scales.front() == "F Pentatonic Minor");          // most-sung root first
    CHECK(std::find(k.scales.begin(), k.scales.end(), "G# Pentatonic Major") != k.scales.end());
    CHECK(k.best == "F minor");
    CHECK(k.bestFit > k.runnerUpFit);

    CHECK_FALSE(readKeyFromNotes({}).known);                  // nothing sung: no key, said plainly
    const auto none = keyReadingToVar(readKeyFromNotes({}));
    CHECK(none.getProperty("note", "").toString().contains("No confident notes"));
}

TEST_CASE("H1: what_can_you_hear names each recording and the layers Tocco cannot give", "[hearing][h1]") {
    juce::ScopedJuceInitialiser_GUI gui;
    const auto dir = freshDir("tocco_h1_check");
    auto song = songWith(dir, writeSteps(dir, {60, 62}, 80));           // one 160 s recording
    const auto text = hearingCheck(song);
    INFO(text);
    CHECK(text.find("\"Vocal\" (track t1), region r1, take take_1: 2:40 long.") != std::string::npos);
    CHECK(text.find("Notes and key: yes. analyze_pitch region_id=r1") != std::string::npos);
    CHECK(text.find("no lyrics are in the song") != std::string::npos);
    CHECK(text.find("Tocco cannot read the words yet: no speech reader is installed") != std::string::npos);
    CHECK(text.find("ask_to_install_speech_reader") != std::string::npos);
    CHECK(text.find("Delivery") != std::string::npos);
    CHECK(text.find("Tocco never measures this") != std::string::npos);

    // H2 part 2: a recording's words are listed with where they came from, or with "not recorded" for old songs.
    song.tracks[0].regions[0].lyrics = "words typed by a person";
    CHECK(hearingCheck(song).find("\"Vocal\", region r1: 5 word(s). Where they came from was not recorded") != std::string::npos);
    song.tracks[0].regions[0].lyricsSource = "Typed or corrected by the person in Tocco's Words window, 2026-11-08.";
    CHECK(hearingCheck(song).find("region r1: 5 word(s). Source: Typed or corrected by the person") != std::string::npos);

    song.tracks[0].regions[0].takes[0].fileReference = "gone.wav";     // a missing file is said, not skipped
    CHECK(hearingCheck(song).find("missing or unreadable") != std::string::npos);

    ProjectState empty;
    CHECK(hearingCheck(empty).find("- none. The song has no recorded audio") != std::string::npos);
    dir.deleteRecursively();
}

namespace {
/** Pitch frames every 512 samples at 44.1 kHz, voiced, following `midiAt(seconds)`. */
template <class Curve> std::vector<PitchFrame> framesFollowing(double seconds, Curve midiAt) {
    std::vector<PitchFrame> frames;
    for (double t = 0; t < seconds; t += 512.0 / 44100) {
        PitchFrame f; f.timeSec = t; f.confidence = 0.95f;
        f.f0Hz = static_cast<float>(440.0 * std::pow(2.0, (midiAt(t) - 69) / 12.0));
        frames.push_back(f);
    }
    return frames;
}
} // namespace

TEST_CASE("H1: a phrase sung without a breath reads as its notes, and vibrato stays one note", "[hearing][h1]") {
    // Legato: C D E F, 2 s each, no silence between. Before this fix: one note.
    const int line[] = {60, 62, 64, 65};
    const auto legato = PitchAnalyzer::segmentNotes(framesFollowing(8, [&](double t) { return double(line[std::min(3, int(t / 2))]); }), 44100, 512);
    std::vector<int> heard;
    for (const auto& n : legato) heard.push_back(n.targetPitch);
    CHECK(heard == std::vector<int>{60, 62, 64, 65});
    REQUIRE(legato.size() == 4);
    CHECK(std::abs(legato[2].startSec - 4.0) < 0.1);           // the split lands where the singer moved

    // One A held 3 s with a full semitone of vibrato each way at 5.5 swings a second: still one note.
    const auto vibrato = PitchAnalyzer::segmentNotes(framesFollowing(3, [](double t) {
        return 69 + 1.0 * std::sin(2 * juce::MathConstants<double>::pi * 5.5 * t); }), 44100, 512);
    REQUIRE(vibrato.size() == 1);
    CHECK(vibrato[0].targetPitch == 69);
}
