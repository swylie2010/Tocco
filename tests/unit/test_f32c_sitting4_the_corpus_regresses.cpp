/*
==============================================================================
    test_f32c_sitting4_the_corpus_regresses.cpp
    Milestone F32c Sitting 4 -- the regression sitting that regresses.

    WHAT WAS HERE BEFORE. `tests/unit/test_f32_sitting4_rt_and_corpus.cpp:63` was
    titled "Corpus Regression & Tempo Monotonicity" and contained no corpus, no
    project file and no render. It built a three-event map in a test body and
    asserted that beatsToSeconds is monotonic and round-trips -- properties no
    tempo map with positive BPM can violate, so the case could not go red for any
    defect this milestone exists to catch. F32c §4.5 owns replacing it; the
    replacement is this file, and the reason is written into the old file beside
    the case that is now struck.

    WHERE THE EXPECTED VALUES COME FROM. Every second below is read off the tempo
    map by hand, the way a musician reads it off the page, and never computed by
    the code under test. Two maps are used:

        the EMPTY map, at the project's 120 BPM
            every beat lasts 60/120 = 0.5 s, so beat B arrives at B * 0.5 s

        the SLOWING map, {beat 0 -> 120 BPM step, beat 8 -> 60 BPM step}
            beats 0..8   at 120 BPM = 8 * 0.5 = 4.000 s
            beats 8..B   at  60 BPM = (B - 8) * 1.0 s
            so beat B (B >= 8) arrives at 4.000 + (B - 8) s

    and the five corpus projects carry their marker note at five DIFFERENT beats,
    so a copy-paste error in one row cannot pass in another:

        project                        marker  empty map   slowing map
        01_recorded_take                 12      6.000 s      8.000 s
        02_punch_and_cycle               10      5.000 s      6.000 s
        03_comped_vocal                  16      8.000 s     12.000 s
        04_automation_ride                9      4.500 s      5.000 s
        05_loops_and_stretch             14      7.000 s     10.000 s

    Under the slowing map every one of those is LATER than under the empty map,
    and each case asserts the empty-map answer is NOT what it measured, so a
    transport that ignored the map again could not pass by landing on both.

    HOW THE TIMING IS MEASURED. The marker track is rendered ALONE
    (OfflineRenderParams::targetTrackIds), so the first sample that is not silence
    IS the marker. Rendering the whole project instead would measure whichever of
    its audio regions starts earliest, which is not the number these rows state.
    The whole project IS rendered, with everything in it, by the bit-identity case
    below -- that is the case the audio, the loops and the stretcher are in.

    WHAT THE BIT-IDENTITY CASE PROVES, AND WHAT IT DOES NOT. F32 sitting 1 owed
    "a project with an empty tempo map renders bit-identical to today's single-BPM
    output" and never wrote it. What is written here is: a project rendered with
    an EMPTY map and the same project rendered with a map holding ONE step event
    at beat 0 at the project's own BPM come out sample-for-sample equal. Those are
    the scalar path and the map path, on the same song, in the same process, and
    if F32c's position-aware conversions drift from the scalar by one sample on
    any of the seven kinds of content in the corpus, this goes red.

    It is NOT a comparison against a render made before F32c landed. That render
    cannot be taken any more -- sittings 1 to 3 are in the tree. A checked-in
    golden of today's output was considered and declined: a float render is not
    guaranteed bit-stable between the Release and Debug builds, so a committed
    hash would be a permanent red in one config and would be read as a regression
    it is not. Named here rather than left as a silence.
==============================================================================
*/

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <state/StateModels.h>
#include <state/PathUtils.h>
#include <state/CommandVocabulary.h>
#include <shadow/ShadowState.h>
#include <engine/OfflineRenderService.h>

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>

#include <cmath>
#include <string>
#include <vector>

using namespace MusiqueBox;
using Catch::Approx;

namespace {

constexpr int kSampleRate = 44100;
constexpr int kRenderBlockSize = 512;

/** One sample buffer, in seconds. A block is scheduled as a unit, so an event may
    land up to a block early or late and still be right. 512 / 44100 = 11.6 ms; the
    defects this file guards against are whole seconds. */
const double kOneBlockSeconds = static_cast<double>(kRenderBlockSize) / kSampleRate;

/** The marker track, present in every corpus project and in no other role. */
const char* const kMarkerTrackId = "trk_marker";

/** The audio every corpus project that has audio in it refers to, as a relative
    reference under the project's own folder -- which is what R22 s1 made the
    stored shape. The bytes are not checked in: they are written by
    stageProject() from the formula in writeSourceTone(), so the corpus is five
    text files and no binaries, and the audio is reproducible rather than
    remembered. */
const char* const kAudioRef = "audio/corpus_tone.wav";

/** How long the generated source audio is, in seconds. Longer than any corpus
    region needs at either tempo, so a short file can never be the reason a
    render is short. */
constexpr double kSourceSeconds = 24.0;

struct CorpusEntry {
    const char* fileName;
    const char* what;          // the thing this project exists to keep working
    double markerBeat;
    double emptyMapSeconds;    // hand-computed, see the header
    double slowingMapSeconds;  // hand-computed, see the header
};

/** The five. Between them they cover the seven kinds of content F32c §4.1 names:
    recording, punch, cycle, comping, automation, loop regions, stretched audio. */
const std::vector<CorpusEntry>& corpusRows() {
    static const std::vector<CorpusEntry> rows = {
        { "01_recorded_take.tocco",     "a committed recording",              12.0, 6.000,  8.000 },
        { "02_punch_and_cycle.tocco",   "punch bounds and a cycle range",     10.0, 5.000,  6.000 },
        { "03_comped_vocal.tocco",      "three takes and a comp choice",      16.0, 8.000, 12.000 },
        { "04_automation_ride.tocco",   "volume and pan automation",           9.0, 4.500,  5.000 },
        { "05_loops_and_stretch.tocco", "a looped region and stretched audio", 14.0, 7.000, 10.000 },
    };
    return rows;
}

juce::File repoRoot() {
    juce::File dir = juce::File::getCurrentWorkingDirectory();
    for (int hop = 0; hop < 6 && dir.exists(); ++hop) {
        if (dir.getChildFile("tests").getChildFile("fixtures").getChildFile("corpus").isDirectory())
            return dir;
        dir = dir.getParentDirectory();
    }
    return juce::File::getCurrentWorkingDirectory();
}

juce::File corpusDir() { return repoRoot().getChildFile("tests/fixtures/corpus"); }

/** 24 seconds of 220 Hz at 0.8, with the first 64 samples full-scale so the file
    has a transient at its head. Deterministic: the same formula gives the same
    bytes on every machine, which is why the corpus can be five text files. */
void writeSourceTone(const juce::File& wav) {
    wav.getParentDirectory().createDirectory();
    const int numSamples = static_cast<int>(kSourceSeconds * kSampleRate);

    juce::WavAudioFormat wavFormat;
    std::unique_ptr<juce::AudioFormatWriter> writer(wavFormat.createWriterFor(
        new juce::FileOutputStream(wav), kSampleRate, 1, 16, {}, 0));
    REQUIRE(writer != nullptr);

    juce::AudioBuffer<float> buf(1, numSamples);
    for (int s = 0; s < numSamples; ++s) {
        const float body = 0.8f * std::sin(2.0f * juce::MathConstants<float>::pi * 220.0f
                                           * static_cast<float>(s) / kSampleRate);
        buf.setSample(0, s, s < 64 ? 1.0f : body);
    }
    writer->writeFromAudioSampleBuffer(buf, 0, numSamples);
    writer.reset();
}

/** The marker: one MIDI track carrying one note, on its own region, at the beat
    the corpus row names. Nothing else on this track can make a sample non-zero,
    so soloing it makes the first sound the note. */
Track markerTrack(double markerBeat) {
    Track t;
    t.id = kMarkerTrackId;
    t.name = "Marker";
    t.type = TrackType::Midi;
    t.volumeDb = 0.0f;

    Region r;
    r.id = "rgn_marker";
    r.type = RegionType::Midi;
    r.name = "Marker";
    r.startBeat = 0.0;
    r.lengthBeats = markerBeat + 4.0;

    MidiNote note;
    note.id = "note_marker";
    note.pitch = 69;              // A4 -- audible, and the same note every project
    note.startBeat = markerBeat;
    note.lengthBeats = 2.0;
    note.velocity = 1.0f;
    r.midiNotes.push_back(note);

    t.regions.push_back(r);
    return t;
}

Region audioRegion(const std::string& id, const std::string& name,
                   double startBeat, double lengthBeats) {
    Region r;
    r.id = id;
    r.type = RegionType::Audio;
    r.name = name;
    r.startBeat = startBeat;
    r.lengthBeats = lengthBeats;
    r.fileReference = kAudioRef;
    return r;
}

ProjectState baseProject(const CorpusEntry& row) {
    ProjectState project;
    project.bpm = 120.0;
    project.timeSignatureNumerator = 4;
    project.timeSignatureDenominator = 4;
    project.keyRoot = "C";
    project.keyScale = "major";
    project.tracks.push_back(markerTrack(row.markerBeat));
    return project;
}

/** 01 -- a committed recording: an audio track whose region carries a Recorded
    take, which is the shape CommitRecordingCommand leaves behind. */
ProjectState buildRecordedTake(const CorpusEntry& row) {
    ProjectState project = baseProject(row);

    Track t;
    t.id = "trk_vocal";
    t.name = "Vocal";
    t.type = TrackType::Audio;

    Region r = audioRegion("rgn_rec", "Vocal Take", 0.0, 16.0);
    Take take;
    take.takeId = "take_1";
    take.label = "Take 1";
    take.source = TakeSource::Recorded;
    take.fileReference = kAudioRef;
    r.takes.push_back(take);
    r.activeTakeId = "take_1";
    t.regions.push_back(r);

    project.tracks.push_back(t);
    project.nextTakeId = 2;
    return project;
}

/** 02 -- punch and cycle: the transport bounds a punched, cycled take is made
    inside, saved with the song. */
ProjectState buildPunchAndCycle(const CorpusEntry& row) {
    ProjectState project = baseProject(row);

    project.punchEnabled = true;
    project.punchInBeat = 4.0;
    project.punchOutBeat = 8.0;
    project.preRollBeats = 2.0;
    project.postRollBeats = 2.0;
    project.countInBars = 2;

    project.loopActive = true;
    project.loopStart = 0.0;
    project.loopEnd = 8.0;

    Track t;
    t.id = "trk_punched";
    t.name = "Punched";
    t.type = TrackType::Audio;
    t.regions.push_back(audioRegion("rgn_punch", "Punched Take", 4.0, 4.0));
    project.tracks.push_back(t);
    return project;
}

/** 03 -- comping: one region, three takes, and a choice of which one plays. */
ProjectState buildCompedVocal(const CorpusEntry& row) {
    ProjectState project = baseProject(row);

    Track t;
    t.id = "trk_comp";
    t.name = "Comp";
    t.type = TrackType::Audio;

    Region r = audioRegion("rgn_comp", "Comped Vocal", 0.0, 16.0);
    for (int i = 1; i <= 3; ++i) {
        Take take;
        take.takeId = "take_" + std::to_string(i);
        take.label = "Take " + std::to_string(i);
        take.source = TakeSource::Recorded;
        take.fileReference = kAudioRef;
        r.takes.push_back(take);
    }
    r.activeTakeId = "take_2";     // the comp: the middle take is the keeper
    r.takesExpanded = true;
    t.regions.push_back(r);

    project.tracks.push_back(t);
    project.nextTakeId = 4;
    return project;
}

/** 04 -- automation: a volume ride and a pan move, both with real points. */
ProjectState buildAutomationRide(const CorpusEntry& row) {
    ProjectState project = baseProject(row);

    Track t;
    t.id = "trk_ride";
    t.name = "Ride";
    t.type = TrackType::Audio;
    t.regions.push_back(audioRegion("rgn_ride", "Ride", 0.0, 16.0));

    t.automationLanes.push_back(AutomationLane{"volume", {
        AutomationPoint{"ap_1",  0.0, -24.0f, "linear"},
        AutomationPoint{"ap_2",  8.0,   0.0f, "linear"},
        AutomationPoint{"ap_3", 16.0, -12.0f, "linear"},
    }});
    t.automationLanes.push_back(AutomationLane{"pan", {
        AutomationPoint{"ap_4",  0.0, -1.0f, "linear"},
        AutomationPoint{"ap_5", 16.0,  1.0f, "linear"},
    }});
    t.automationMode = TrackAutomationMode::Read;

    project.tracks.push_back(t);
    project.nextAutomationPointId = 6;
    return project;
}

/** 05 -- loop regions and stretched audio. The stretched region is stamped at
    90 BPM in a 120 BPM song, which is what puts the region through the
    stretcher rather than past it. */
ProjectState buildLoopsAndStretch(const CorpusEntry& row) {
    ProjectState project = baseProject(row);

    Track loops;
    loops.id = "trk_loops";
    loops.name = "Loops";
    loops.type = TrackType::Audio;
    loops.isTimebaseMusical = true;

    Region looped = audioRegion("rgn_loop", "Looped Bar", 0.0, 16.0);
    looped.loopEnabled = true;
    looped.loopLengthBeats = 4.0;
    looped.loopOriginalBpm = 120.0;
    loops.regions.push_back(looped);

    Region stretched = audioRegion("rgn_stretch", "Stretched Loop", 0.0, 8.0);
    stretched.loopOriginalBpm = 90.0;   // a 90 BPM file in a 120 BPM song
    stretched.transposeSemitones = 0;
    loops.regions.push_back(stretched);

    project.tracks.push_back(loops);
    return project;
}

ProjectState buildCorpusProject(const CorpusEntry& row) {
    const std::string name = row.fileName;
    if (name.rfind("01_", 0) == 0) return buildRecordedTake(row);
    if (name.rfind("02_", 0) == 0) return buildPunchAndCycle(row);
    if (name.rfind("03_", 0) == 0) return buildCompedVocal(row);
    if (name.rfind("04_", 0) == 0) return buildAutomationRide(row);
    return buildLoopsAndStretch(row);
}

/** Copies one checked-in .tocco into a scratch folder, writes the audio it refers
    to beside it, and loads it with the program's own deserialiser. The scratch
    copy is what gets rendered, so a test run never writes into the corpus. */
ProjectState stageProject(const CorpusEntry& row, const juce::File& scratch) {
    const juce::File source = corpusDir().getChildFile(row.fileName);
    REQUIRE(source.existsAsFile());

    const juce::File folder = scratch.getChildFile(juce::String(row.fileName).upToLastOccurrenceOf(".", false, false));
    folder.createDirectory();
    const juce::File staged = folder.getChildFile(row.fileName);
    REQUIRE(source.copyFileTo(staged));

    writeSourceTone(folder.getChildFile("audio").getChildFile("corpus_tone.wav"));

    ProjectState project;
    std::string error;
    REQUIRE(deserializeProject(staged.loadFileAsString().toStdString(), project, &error));
    project.projectFilePath = staged.getFullPathName().toStdString();
    return project;
}

TempoMap emptyMap() { return TempoMap{}; }

/** One step event at beat 0 at the project's own tempo: the map saying exactly
    what the scalar says. */
TempoMap constantMap(double bpm) {
    TempoMap map;
    map.events.push_back(TempoEvent{"tmp_const", 0.0, bpm, TempoCurveType::Step});
    map.sortEvents();
    return map;
}

/** {0 -> 120 step, 8 -> 60 step}. The song halves its speed at beat 8. */
TempoMap slowingMap() {
    TempoMap map;
    map.events.push_back(TempoEvent{"tmp_1", 0.0, 120.0, TempoCurveType::Step});
    map.events.push_back(TempoEvent{"tmp_2", 8.0,  60.0, TempoCurveType::Step});
    map.sortEvents();
    return map;
}

OfflineRenderParams renderParams(const std::vector<std::string>& onlyTracks) {
    OfflineRenderParams params;
    params.startBeat = 0.0;
    params.endBeat = 20.0;
    params.sampleRate = kSampleRate;
    params.includeMasterChain = true;
    params.targetTrackIds = onlyTracks;
    return params;
}

/** The first sample whose magnitude clears silence, in seconds. -1.0 when the
    render is silent throughout -- a different failure from a late note, and one
    that must not be read as one. */
double firstSoundSeconds(const OfflineRenderResult& result) {
    const int n = static_cast<int>(result.numSamples);
    for (int i = 0; i < n; ++i) {
        if (std::abs(result.buffer.getSample(0, i)) > 0.01f)
            return static_cast<double>(i) / kSampleRate;
    }
    return -1.0;
}

/** The index of the first sample at which two renders differ, or -1 when they are
    identical. The INDEX, not a bool: a report that says "different" and not where
    cannot be argued with. */
int64_t firstDifferingSample(const OfflineRenderResult& a, const OfflineRenderResult& b) {
    if (a.numSamples != b.numSamples) return 0;
    if (a.buffer.getNumChannels() != b.buffer.getNumChannels()) return 0;
    const int n = static_cast<int>(a.numSamples);
    for (int ch = 0; ch < a.buffer.getNumChannels(); ++ch)
        for (int i = 0; i < n; ++i)
            if (a.buffer.getSample(ch, i) != b.buffer.getSample(ch, i))
                return i;
    return -1;
}

double renderPeak(const OfflineRenderResult& result) {
    double peak = 0.0;
    const int n = static_cast<int>(result.numSamples);
    for (int ch = 0; ch < result.buffer.getNumChannels(); ++ch)
        for (int i = 0; i < n; ++i)
            peak = std::max(peak, static_cast<double>(std::abs(result.buffer.getSample(ch, i))));
    return peak;
}

} // namespace

// ============================================================================
// The generator. Hidden ([.]) so it never runs in the suite: it WRITES the
// corpus, and a fixture a test run can rewrite is a fixture that agrees with
// whatever the code does today. Run it deliberately, and commit what it wrote:
//
//     unit_tests.exe "[corpus_build]"
// ============================================================================

TEST_CASE("F32c s4 - rebuild the corpus fixtures on disk", "[.][corpus_build]") {
    const juce::File dir = repoRoot().getChildFile("tests/fixtures/corpus");
    dir.createDirectory();

    for (const auto& row : corpusRows()) {
        ProjectState project = buildCorpusProject(row);
        const std::string json = serializeProject(project, 0.0, false);
        REQUIRE_FALSE(json.empty());

        // It has to come back before it is allowed on disk: a fixture that cannot
        // be loaded is a fixture that makes every case that reads it red for a
        // reason none of them is about.
        ProjectState back;
        REQUIRE(deserializeProject(json, back));

        const juce::File out = dir.getChildFile(row.fileName);
        REQUIRE(out.replaceWithText(juce::String(json)));
        UNSCOPED_INFO("[F32c s4] wrote " << row.fileName << " (" << row.what << ")");
    }
}

// ============================================================================
// 1. The corpus is on disk, it loads, and it carries what its name claims.
//    F32c §4.1: real .tocco files, not maps built in a test body.
// ============================================================================

TEST_CASE("F32c s4 - the corpus is five real project files that load", "[f32c][f32c_s4][corpus]") {
    const juce::File scratch = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                   .getChildFile("tocco_f32c_s4_load");
    scratch.deleteRecursively();
    scratch.createDirectory();

    REQUIRE(corpusRows().size() == 5);

    int withRecording = 0, withPunch = 0, withCycle = 0, withComp = 0;
    int withAutomation = 0, withLoopRegion = 0, withStretch = 0;

    for (const auto& row : corpusRows()) {
        ProjectState project = stageProject(row, scratch);
        UNSCOPED_INFO("[F32c s4] " << row.fileName << " loaded: " << row.what);

        // Every project carries the marker, at the beat its row names.
        const Track* marker = nullptr;
        for (const auto& t : project.tracks)
            if (t.id == kMarkerTrackId) marker = &t;
        REQUIRE(marker != nullptr);
        REQUIRE(marker->regions.size() == 1);
        REQUIRE(marker->regions[0].midiNotes.size() == 1);
        REQUIRE(marker->regions[0].midiNotes[0].startBeat == Approx(row.markerBeat));

        if (project.punchEnabled) ++withPunch;
        if (project.loopActive) ++withCycle;

        for (const auto& t : project.tracks) {
            if (!t.automationLanes.empty()) ++withAutomation;
            for (const auto& r : t.regions) {
                if (r.loopEnabled && r.loopLengthBeats > 0.0) ++withLoopRegion;
                if (r.type == RegionType::Audio && r.loopOriginalBpm > 0.0
                    && std::abs(r.loopOriginalBpm - project.bpm) > 0.001) ++withStretch;
                if (r.takes.size() >= 3 && !r.activeTakeId.empty()) ++withComp;
                for (const auto& tk : r.takes)
                    if (tk.source == TakeSource::Recorded) { ++withRecording; break; }
            }
        }
    }

    // F32c §4.1's seven, one assertion each, so a partial corpus cannot pass as a
    // whole one.
    REQUIRE(withRecording >= 1);
    REQUIRE(withPunch == 1);
    REQUIRE(withCycle == 1);
    REQUIRE(withComp == 1);
    REQUIRE(withAutomation == 1);
    REQUIRE(withLoopRegion == 1);
    REQUIRE(withStretch == 1);
}

// ============================================================================
// 2. F32c §4.2, first half -- a song with no tempo changes renders exactly what
//    it rendered before there was a map at all.
// ============================================================================

TEST_CASE("F32c s4 - an empty tempo map and a constant one render the same samples",
          "[f32c][f32c_s4][corpus]") {
    const juce::File scratch = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                   .getChildFile("tocco_f32c_s4_identity");
    scratch.deleteRecursively();
    scratch.createDirectory();

    for (const auto& row : corpusRows()) {
        ProjectState noMap = stageProject(row, scratch);
        noMap.tempoMap = emptyMap();

        ProjectState oneTempo = noMap;
        oneTempo.tempoMap = constantMap(noMap.bpm);

        // The whole project, every track: this is the case the audio, the takes,
        // the automation, the loops and the stretcher are in.
        OfflineRenderParams params = renderParams({});

        OfflineRenderResult without = OfflineRenderService::renderToBuffer(noMap, params);
        OfflineRenderResult with = OfflineRenderService::renderToBuffer(oneTempo, params);

        REQUIRE(without.success);
        REQUIRE(with.success);
        REQUIRE(without.numSamples == with.numSamples);

        const double peak = renderPeak(without);
        UNSCOPED_INFO("[F32c s4] " << row.fileName << ": " << without.numSamples
                      << " samples, peak " << peak);

        // A silent render would make bit-identity true and mean nothing.
        REQUIRE(peak > 0.01);

        const int64_t diff = firstDifferingSample(without, with);
        UNSCOPED_INFO("[F32c s4] " << row.fileName
                      << ": first differing sample " << diff << " (-1 means identical)");
        REQUIRE(diff == -1);
    }
}

// ============================================================================
// 3. F32c §4.2, second half -- under a map that is not constant, every project
//    lands where the map puts it, at the second stated in this file's header.
// ============================================================================

TEST_CASE("F32c s4 - under a slowing map every project lands where the map puts it",
          "[f32c][f32c_s4][corpus]") {
    const juce::File scratch = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                   .getChildFile("tocco_f32c_s4_timing");
    scratch.deleteRecursively();
    scratch.createDirectory();

    for (const auto& row : corpusRows()) {
        ProjectState flat = stageProject(row, scratch);
        flat.tempoMap = emptyMap();

        ProjectState slowing = flat;
        slowing.tempoMap = slowingMap();

        OfflineRenderParams params = renderParams({ kMarkerTrackId });

        OfflineRenderResult flatRes = OfflineRenderService::renderToBuffer(flat, params);
        OfflineRenderResult slowRes = OfflineRenderService::renderToBuffer(slowing, params);
        REQUIRE(flatRes.success);
        REQUIRE(slowRes.success);

        const double flatOnset = firstSoundSeconds(flatRes);
        const double slowOnset = firstSoundSeconds(slowRes);

        UNSCOPED_INFO("[F32c s4] " << row.fileName << ": marker at beat " << row.markerBeat
                      << "; flat " << flatOnset << " s (expected " << row.emptyMapSeconds
                      << "); slowing " << slowOnset << " s (expected " << row.slowingMapSeconds << ")");

        // Silence is its own failure and must not be read as a late note.
        REQUIRE(flatOnset > 0.0);
        REQUIRE(slowOnset > 0.0);

        REQUIRE(std::abs(flatOnset - row.emptyMapSeconds) <= kOneBlockSeconds);
        REQUIRE(std::abs(slowOnset - row.slowingMapSeconds) <= kOneBlockSeconds);

        // And the two answers are not the same one: a transport that ignored the
        // map would land on the flat number in both renders.
        REQUIRE(std::abs(slowOnset - row.emptyMapSeconds) > kOneBlockSeconds);
    }
}

// ============================================================================
// 4. F32c §4.3 -- the apology comes out of CommandVocabulary.h, and it comes out
//    because the thing it apologised for was built.
//
//    The old message said "Tocco currently plays one tempo; timing will drift
//    from the original in those sections." Deleting that sentence and leaving the
//    import throwing the tempo changes away would make
//    test_f32_sitting3_tempo_lane_gui.cpp:115 green by loosening what the program
//    admits, which is the move the round-28 ledger exists to forbid. So the
//    import keeps them, and this case is what says so.
//
//    WHERE THE EXPECTED VALUES COME FROM. The MIDI file below is written here,
//    at 480 ticks per quarter note, with two tempo meta events:
//
//        tick    0, 500000 us per quarter note -> 60000000/500000  = 120 BPM
//        tick 3840, 1000000 us per quarter note -> 60000000/1000000 =  60 BPM
//
//    and a beat is a quarter note, so tick 3840 / 480 ticks per beat = BEAT 8.
//    The map Tocco should end up holding is therefore {0 -> 120, 8 -> 60}: two
//    events, and the second one at beat 8. Every number in that sentence is read
//    off the file this test wrote, not off the code that reads it.
// ============================================================================

TEST_CASE("F32c s4 - an imported MIDI file's tempo changes become the project's map",
          "[f32c][f32c_s4][apology]") {
    const juce::File dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                               .getChildFile("tocco_f32c_s4_midi");
    dir.deleteRecursively();
    dir.createDirectory();
    const juce::File midi = dir.getChildFile("two_tempos.mid");

    {
        juce::MidiMessageSequence seq;
        seq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0);      // 120 BPM
        seq.addEvent(juce::MidiMessage::tempoMetaEvent(1000000), 3840.0);  //  60 BPM at beat 8
        // A file with no notes is refused by the importer, so give it one.
        seq.addEvent(juce::MidiMessage::noteOn(1, 60, 0.8f), 0.0);
        seq.addEvent(juce::MidiMessage::noteOff(1, 60), 480.0);

        juce::MidiFile mf;
        mf.setTicksPerQuarterNote(480);
        mf.addTrack(seq);

        std::unique_ptr<juce::FileOutputStream> out(midi.createOutputStream());
        REQUIRE(out != nullptr);
        REQUIRE(mf.writeTo(*out));
    }

    ProjectState project;
    project.bpm = 100.0;
    Track t;
    t.id = "trk_midi";
    t.name = "MIDI";
    t.type = TrackType::Midi;
    project.tracks.push_back(t);

    REQUIRE(project.tempoMap.events.empty());

    ImportMidiFileCommand cmd("trk_midi", midi.getFullPathName().toStdString(),
                              0.0, "rgn_imported", nullptr, "adopt");
    REQUIRE(cmd.execute(project));

    const std::string msg = cmd.getResultMessage();
    UNSCOPED_INFO("[F32c s4] the import reported: " << msg);

    // The apology is gone from what the program SAYS, and what replaces it is a
    // claim about the map -- which the assertions below then hold it to.
    REQUIRE(msg.find("currently plays one tempo") == std::string::npos);
    REQUIRE(msg.find("will drift") == std::string::npos);
    REQUIRE(msg.find("imported into the project's tempo map") != std::string::npos);

    REQUIRE(project.tempoMap.events.size() == 2);
    REQUIRE(project.tempoMap.events[0].startBeat == Approx(0.0));
    REQUIRE(project.tempoMap.events[0].bpm == Approx(120.0).margin(0.01));
    REQUIRE(project.tempoMap.events[1].startBeat == Approx(8.0));
    REQUIRE(project.tempoMap.events[1].bpm == Approx(60.0).margin(0.01));

    // The two events carry different ids, or every later edit and delete retargets
    // the wrong one -- the defect F32c sitting 3's counter repair is about.
    REQUIRE(project.tempoMap.events[0].id != project.tempoMap.events[1].id);

    UNSCOPED_INFO("[F32c s4] imported map: "
                  << project.tempoMap.events[0].id << " at beat "
                  << project.tempoMap.events[0].startBeat << " = "
                  << project.tempoMap.events[0].bpm << " BPM; "
                  << project.tempoMap.events[1].id << " at beat "
                  << project.tempoMap.events[1].startBeat << " = "
                  << project.tempoMap.events[1].bpm << " BPM");

    SECTION("undo puts the whole map back, and the counter with it") {
        REQUIRE(cmd.undo(project));
        REQUIRE(project.tempoMap.events.empty());
        REQUIRE(project.nextTempoEventId == 1);
        REQUIRE(project.bpm == Approx(100.0));
    }
}

// ============================================================================
// 5. F32c §4.3, the other half: the sentence itself is gone from the source. The
//    assertion that owns this is test_f32_sitting3_tempo_lane_gui.cpp:115, round-28
//    ledger row 1, and it is left exactly as it was written. This case says out
//    loud what that row now claims, so a reader of THIS file does not have to take
//    the ledger's word for it.
// ============================================================================

TEST_CASE("F32c s4 - the one-tempo apology is not in CommandVocabulary.h",
          "[f32c][f32c_s4][apology]") {
    const juce::File source = repoRoot().getChildFile("src/state/CommandVocabulary.h");
    REQUIRE(source.existsAsFile());

    const std::string content = source.loadFileAsString().toStdString();
    REQUIRE(content.size() > 1000);   // the file was read, not merely opened

    const size_t at = content.find("Tocco currently plays one tempo");
    UNSCOPED_INFO("[F32c s4] the apology is at offset "
                  << (at == std::string::npos ? -1 : static_cast<long long>(at))
                  << " (-1 means it is gone); the file is " << content.size() << " bytes");
    REQUIRE(at == std::string::npos);
}
