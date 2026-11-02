/*
==============================================================================
    test_f32c_sitting1_the_clock_follows_the_map.cpp
    Milestone F32c Sitting 1 -- every conversion between beats and seconds says
    where on the timeline it is being asked.

    WHAT THIS FILE COSTS (Rule 28). It renders audio offline and runs eight short
    python processes; it constructs no MainComponent, scans no plugins and touches
    no loop folder. Measured, Release, from the -d yes lines of its own run:

        note at beat 8            0.076 s
        60-second parity render   0.853 s   (three 120-beat renders)
        render ceiling            0.000 s   (refused before it renders)
        backwards along the map   0.000 s
        the gate's eight sections 0.681 s   (one python process each)
                                  -------
                                  1.610 s

    Whole Release suite before this file: 2 m 49 s (169 s, R27 sitting 3's run,
    logs/suite-20260903-133156-Release-shard*.log). After: 2 m 54 s (174 s,
    logs/f32c-s1-release-proof.txt). Debug after: 7 m (419 s).

    THE NUMBERS, READ OFF THE REQUIREMENT (Rule 25). The tempo map used
    throughout is {beat 0 -> 120 BPM, beat 4 -> 60 BPM}, and every expected value
    below is arithmetic a musician would do on paper:

        beats 0 -> 4 at 120 BPM = 4 * 60/120 = 2.000 s
        beats 4 -> 8 at  60 BPM = 4 * 60/60  = 4.000 s
                                               -------
        beat 8 arrives at                      6.000 s

    A transport that resolves every block against beat 0 -- which is what
    TimeConverter::samplesToBeats did, and what this sitting deleted -- puts beat
    8 at 4.000 s instead. The two answers are two whole seconds apart, so no
    tolerance can hide the difference.
==============================================================================
*/

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <common/TimeConverter.h>
#include <engine/OfflineRenderService.h>
#include <state/StateModels.h>
#include <state/TempoMap.h>

#include <juce_audio_formats/juce_audio_formats.h>

#include <array>
#include <cmath>
#include <cstdio>
#include <string>

using namespace MusiqueBox;

namespace {

constexpr int kSampleRate = 44100;
constexpr int kRenderBlockSize = 512;

/** One sample buffer, in seconds: the accuracy the transport can be held to.
    A block is scheduled as a unit, so an event may land up to a block early or
    late and still be right. 512 / 44100 = 11.6 ms, and the defect this file
    guards against is two seconds. */
const double kOneBlockSeconds = static_cast<double>(kRenderBlockSize) / kSampleRate;

TempoMap slowingMap() {
    TempoMap map;
    map.events.push_back(TempoEvent{"tmp_1", 0.0, 120.0, TempoCurveType::Step});
    map.events.push_back(TempoEvent{"tmp_2", 4.0, 60.0, TempoCurveType::Step});
    map.sortEvents();
    return map;
}

/** A song whose only sound is one MIDI note, written at beat 8. Nothing else can
    make a sample non-zero, so the first sample that is not silence IS the note. */
ProjectState oneNoteAtBeatEight(const TempoMap& map) {
    ProjectState project;
    project.bpm = 120.0;
    project.tempoMap = map;

    Track track;
    track.id = "trk_1";
    track.name = "Note";
    track.type = TrackType::Midi;
    track.volumeDb = 0.0f;

    Region region;
    region.id = "rgn_1";
    region.type = RegionType::Midi;
    region.name = "One Note";
    region.startBeat = 0.0;
    region.lengthBeats = 12.0;

    MidiNote note;
    note.id = "note_1";
    note.pitch = 69;          // A4, 440 Hz -- audible and easy to recognise.
    note.startBeat = 8.0;
    note.lengthBeats = 2.0;
    note.velocity = 1.0f;
    region.midiNotes.push_back(note);

    track.regions.push_back(region);
    project.tracks.push_back(track);
    return project;
}

/** The first sample whose magnitude clears silence, in seconds. -1.0 when the
    render is silent throughout, which is a different failure from a late note
    and must not be mistaken for one. */
double firstSoundSeconds(const OfflineRenderResult& result) {
    const int n = static_cast<int>(result.numSamples);
    for (int i = 0; i < n; ++i) {
        if (std::abs(result.buffer.getSample(0, i)) > 0.01f) {
            return static_cast<double>(i) / kSampleRate;
        }
    }
    return -1.0;
}

/** A full-scale 220 Hz tone, long enough to cover a sixty-second render. */
std::string writeTone(const juce::File& dir, double seconds) {
    juce::File wav = dir.getChildFile("f32c_s1_source.wav");
    const int numSamples = static_cast<int>(seconds * kSampleRate);

    juce::WavAudioFormat wavFormat;
    std::unique_ptr<juce::AudioFormatWriter> writer(wavFormat.createWriterFor(
        new juce::FileOutputStream(wav), kSampleRate, 1, 16, {}, 0));
    REQUIRE(writer != nullptr);

    juce::AudioBuffer<float> buf(1, numSamples);
    for (int s = 0; s < numSamples; ++s) {
        buf.setSample(0, s, 0.8f * std::sin(2.0f * juce::MathConstants<float>::pi * 220.0f
                                            * static_cast<float>(s) / kSampleRate));
    }
    writer->writeFromAudioSampleBuffer(buf, 0, numSamples);
    writer.reset();
    return wav.getFullPathName().toStdString();
}

/** Sixty seconds of song with all three kinds of content in it: an audio region,
    a MIDI part, and a volume automation lane that ramps across the whole thing.
    The tempo map is left to the caller -- that is the variable under test. */
ProjectState sixtySecondSong(const std::string& wavPath) {
    ProjectState project;
    project.bpm = 120.0;
    project.projectFilePath = juce::File(juce::String(wavPath)).getParentDirectory()
                                  .getChildFile("f32c_s1.tocco").getFullPathName().toStdString();

    Track audio;
    audio.id = "trk_audio";
    audio.name = "Tone";
    audio.type = TrackType::Audio;
    audio.automationLanes.push_back(AutomationLane{"volume", {
        AutomationPoint{"ap_1", 0.0, -24.0f, "linear"},
        AutomationPoint{"ap_2", 120.0, 0.0f, "linear"},
    }});

    Region region;
    region.id = "rgn_audio";
    region.type = RegionType::Audio;
    region.name = "Tone Region";
    region.startBeat = 0.0;
    region.lengthBeats = 120.0;
    region.fileReference = wavPath;
    Take take;
    take.takeId = "take_1";
    take.fileReference = wavPath;
    region.takes.push_back(take);
    region.activeTakeId = "take_1";
    audio.regions.push_back(region);

    Track midi;
    midi.id = "trk_midi";
    midi.name = "Part";
    midi.type = TrackType::Midi;

    Region part;
    part.id = "rgn_midi";
    part.type = RegionType::Midi;
    part.name = "Part Region";
    part.startBeat = 0.0;
    part.lengthBeats = 120.0;
    for (int beat = 0; beat < 120; beat += 4) {
        MidiNote note;
        note.id = "note_" + std::to_string(beat);
        note.pitch = 60 + (beat % 12);
        note.startBeat = static_cast<double>(beat);
        note.lengthBeats = 1.0;
        note.velocity = 0.7f;
        part.midiNotes.push_back(note);
    }
    midi.regions.push_back(part);

    project.tracks.push_back(audio);
    project.tracks.push_back(midi);
    return project;
}

/** A number that changes if any sample changes. Printed on every run, green or
    red: it is what a later session compares across a change to see whether a
    render moved, and a checksum nobody can read is not evidence. */
double renderChecksum(const OfflineRenderResult& result) {
    double sum = 0.0;
    const int n = static_cast<int>(result.numSamples);
    for (int ch = 0; ch < result.buffer.getNumChannels(); ++ch) {
        for (int i = 0; i < n; ++i) {
            sum += static_cast<double>(result.buffer.getSample(ch, i)) * (i + 1);
        }
    }
    return sum;
}

struct ToolResult {
    int exitCode{-1};
    std::string output;
    bool says(const std::string& fragment) const {
        return output.find(fragment) != std::string::npos;
    }
};

/** Runs a tool from the repository root and captures its exit code and
    everything it printed, so a test can assert WHICH rule refused, and where. */
ToolResult runTool(const std::string& command) {
    ToolResult result;
    const std::string redirected = command + " 2>&1";
#if defined(_WIN32)
    FILE* pipe = _popen(redirected.c_str(), "r");
#else
    FILE* pipe = popen(redirected.c_str(), "r");
#endif
    if (pipe == nullptr) return result;
    std::array<char, 512> buffer{};
    while (std::fgets(buffer.data(), static_cast<int>(buffer.size()), pipe) != nullptr) {
        result.output += buffer.data();
    }
#if defined(_WIN32)
    result.exitCode = _pclose(pipe);
#else
    result.exitCode = pclose(pipe);
#endif
    return result;
}

const char* kFixtures = "tests/fixtures/bpm_arithmetic";

ToolResult checkFixture(const std::string& source, const std::string& allowlist) {
    return runTool(std::string("python tools/check_bpm_arithmetic.py --src ")
                   + kFixtures + "/" + source + " --allowlist " + kFixtures + "/" + allowlist);
}

} // namespace

TEST_CASE("F32c s1: a note written at beat 8 sounds at 6.000 seconds, not 4.000",
          "[f32c][f32c_sitting1][tempo][render]") {
    ProjectState project = oneNoteAtBeatEight(slowingMap());

    OfflineRenderParams params;
    params.startBeat = 0.0;
    params.endBeat = 12.0;
    params.sampleRate = kSampleRate;

    OfflineRenderResult res = OfflineRenderService::renderToBuffer(project, params);
    REQUIRE(res.success);
    REQUIRE(res.numSamples > 0);

    const double onset = firstSoundSeconds(res);
    UNSCOPED_INFO("first sound at " << onset << " s; the map puts beat 8 at 6.000 s "
                  "and a clock counting from beat 0 puts it at 4.000 s");
    std::printf("[F32c s1] note at beat 8 sounded at %.4f s (map says 6.0000, flat 120 says 4.0000)\n",
                onset);

    // Silence would satisfy "not at 4 seconds" without proving anything.
    REQUIRE(onset > 0.0);

    // 6.000 s is read off the tempo map by hand (see the header), not computed
    // by anything this test calls.
    REQUIRE(std::abs(onset - 6.000) <= kOneBlockSeconds);

    // And it is not the answer a clock that counts from beat 0 gives.
    REQUIRE(std::abs(onset - 4.000) > kOneBlockSeconds);
}

TEST_CASE("F32c s1: a song with no tempo map renders exactly as a song at one tempo does",
          "[f32c][f32c_sitting1][tempo][render]") {
    // The requirement in Sowily's words: nothing that did not have a tempo map
    // sounds any different than it did before. Sixty seconds, with audio, MIDI
    // and automation in it, rendered through the map path and through the
    // no-map path, sample for sample.
    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                             .getChildFile("ToccoTest_F32c_Sitting1");
    if (tempDir.exists()) tempDir.deleteRecursively();
    tempDir.createDirectory();
    const std::string wavPath = writeTone(tempDir, 65.0);

    OfflineRenderParams params;
    params.startBeat = 0.0;
    params.endBeat = 120.0;   // 120 beats at 120 BPM = 60.000 seconds
    params.sampleRate = kSampleRate;

    ProjectState noMap = sixtySecondSong(wavPath);
    REQUIRE(noMap.tempoMap.events.empty());

    ProjectState oneTempo = sixtySecondSong(wavPath);
    oneTempo.tempoMap.events.push_back(TempoEvent{"tmp_1", 0.0, 120.0, TempoCurveType::Step});

    OfflineRenderResult without = OfflineRenderService::renderToBuffer(noMap, params);
    OfflineRenderResult with = OfflineRenderService::renderToBuffer(oneTempo, params);
    REQUIRE(without.success);
    REQUIRE(with.success);

    const double bare = renderChecksum(without);
    std::printf("[F32c s1] 60 s parity render: %lld samples, peak %.6f, checksum %.6f\n",
                static_cast<long long>(without.numSamples),
                static_cast<double>(without.peakMagnitude), bare);

    // A silent render would pass every comparison below without proving one.
    REQUIRE(without.peakMagnitude > 0.01f);
    REQUIRE(std::abs(static_cast<double>(without.numSamples) / kSampleRate - 60.0) <= kOneBlockSeconds);

    REQUIRE(with.numSamples == without.numSamples);
    const int n = static_cast<int>(without.numSamples);
    for (int i = 0; i < n; ++i) {
        REQUIRE(with.buffer.getSample(0, i) == without.buffer.getSample(0, i));
        REQUIRE(with.buffer.getSample(1, i) == without.buffer.getSample(1, i));
    }

    // And the comparison can fail: the same song at half that tempo is twice as
    // long. Without this, "the two renders match" would also be true of a
    // renderer that ignored the map entirely, which is the defect, not the fix.
    ProjectState halfTempo = sixtySecondSong(wavPath);
    halfTempo.tempoMap.events.push_back(TempoEvent{"tmp_1", 0.0, 60.0, TempoCurveType::Step});
    OfflineRenderResult slow = OfflineRenderService::renderToBuffer(halfTempo, params);
    REQUIRE(slow.success);
    REQUIRE(std::abs(static_cast<double>(slow.numSamples) / kSampleRate - 120.0) <= kOneBlockSeconds);

    tempDir.deleteRecursively();
}

TEST_CASE("F32c s1: the twenty-minute render ceiling is measured on the map, not on the scalar",
          "[f32c][f32c_sitting1][tempo][render]") {
    // F73 moved the ceiling from 20 minutes to 3 hours (10,800 s); the rule this case
    // guards -- the ceiling is judged on the tempo map -- is unchanged. Its title keeps
    // the old name so its history can be followed. 8,000 beats of a song whose tempo
    // drops to 30 BPM at beat 200, by hand:
    //   beats    0 ->  200 at 120 BPM =  200 * 60/120 =    100 s
    //   beats  200 -> 8000 at  30 BPM = 7800 * 60/30  = 15,600 s
    //                                                   ----------
    //                                                   15,700 s = 261.7 minutes
    // The scalar answer -- 8000 beats at the project's 120 BPM -- is 4,000 s, under the
    // 10,800-second ceiling, while 15,700 is over it.
    ProjectState project;
    project.bpm = 120.0;
    project.tempoMap.events.push_back(TempoEvent{"tmp_1", 0.0, 120.0, TempoCurveType::Step});
    project.tempoMap.events.push_back(TempoEvent{"tmp_2", 200.0, 30.0, TempoCurveType::Step});
    project.tempoMap.sortEvents();

    // The two facts that make this case mean anything, stated separately so a
    // future edit to either number cannot quietly make the case vacuous.
    REQUIRE(8000.0 * (60.0 / 120.0) < 10800.0);
    REQUIRE(project.tempoMap.beatsToSecondsSpan(0.0, 8000.0, 120.0) > 10800.0);

    OfflineRenderParams params;
    params.startBeat = 0.0;
    params.endBeat = 8000.0;
    params.sampleRate = kSampleRate;

    OfflineRenderResult res = OfflineRenderService::renderToBuffer(project, params);
    REQUIRE_FALSE(res.success);
    REQUIRE(res.errorMessage.find("at most 3 hours") != std::string::npos);
    REQUIRE(res.errorMessage.find("261.7 minutes") != std::string::npos);
}

TEST_CASE("F32c s1: a position moved backwards by a number of seconds stays on the map",
          "[f32c][f32c_sitting1][tempo]") {
    // Recording latency compensation moves a take EARLIER by however long the
    // sound took to arrive. Under a tempo map that is a different number of beats
    // depending on where the take sits, which is why advanceSeconds takes a
    // starting position and why it accepts a negative amount.
    TimeConverter converter(kSampleRate, 120.0);
    converter.setTempoMap(slowingMap());

    // Beat 8 is at 6.000 s. One second earlier is 5.000 s, which is 2.000 s of
    // 120 BPM (4 beats) plus 3.000 s of 60 BPM (3 beats) = beat 7.
    REQUIRE(converter.advanceSeconds(8.0, -1.0) == Catch::Approx(7.0).margin(1e-9));
    // Six seconds earlier is the beginning.
    REQUIRE(converter.advanceSeconds(8.0, -6.0) == Catch::Approx(0.0).margin(1e-9));
    // Forwards from beat 0, one second is two beats: the song starts at 120.
    REQUIRE(converter.advanceSeconds(0.0, 1.0) == Catch::Approx(2.0).margin(1e-9));
    // Before beat 0 is the count-in, which runs at the tempo in force at beat 0.
    REQUIRE(converter.advanceSeconds(0.0, -1.0) == Catch::Approx(-2.0).margin(1e-9));

    // 44,100 samples is one second at this rate, so the sample form must agree
    // with the seconds form exactly.
    REQUIRE(converter.advanceBeats(8.0, -kSampleRate) == Catch::Approx(7.0).margin(1e-9));
    REQUIRE(converter.advanceBeats(8.0, 0) == 8.0);

    // With no map at all, the answer is plain constant-tempo arithmetic. This is
    // the assertion that says a song without a tempo map is untouched.
    TimeConverter plain(kSampleRate, 120.0);
    REQUIRE(plain.advanceSeconds(4.0, 1.0) == Catch::Approx(6.0).margin(1e-12));
    REQUIRE(plain.advanceSeconds(4.0, -1.0) == Catch::Approx(2.0).margin(1e-12));
}

TEST_CASE("F32c s1: the BPM arithmetic gate refuses a conversion that does not ask the map",
          "[f32c][f32c_sitting1][gate]") {
    // Rule 27: a gate this project has only ever seen say yes is not evidence.
    // Each fixture below is a real file on disk, read by the real checker through
    // its real code path, and each refusal is asserted by name.
    SECTION("the plain shape is refused, and the refusal names the file") {
        ToolResult res = checkFixture("forge_scalar_conversion.cpp", "allowlist_with_reason.txt");
        REQUIRE(res.exitCode != 0);
        REQUIRE(res.says("forge_scalar_conversion.cpp:7"));
        REQUIRE(res.says("a 60.0 conversion outside"));
        REQUIRE(res.says("REFUSED"));
    }

    SECTION("the same conversion spread over three lines is refused too") {
        ToolResult res = checkFixture("forge_split_over_lines.cpp", "allowlist_with_reason.txt");
        REQUIRE(res.exitCode != 0);
        REQUIRE(res.says("forge_split_over_lines.cpp:9"));
    }

    SECTION("a conversion inside a brace initialiser is refused") {
        ToolResult res = checkFixture("forge_brace_initialiser.cpp", "allowlist_with_reason.txt");
        REQUIRE(res.exitCode != 0);
        REQUIRE(res.says("forge_brace_initialiser.cpp:10"));
    }

    SECTION("a listed site is accepted, and the acceptance says what it accepted") {
        ToolResult res = checkFixture("accept_file_tempo.cpp", "allowlist_with_reason.txt");
        REQUIRE(res.exitCode == 0);
        REQUIRE(res.says("ACCEPTED"));
        REQUIRE(res.says("1 conversion(s) where a scalar is the right answer"));
    }

    SECTION("a clamp bound and a comparison are not conversions and need no exemption") {
        ToolResult res = checkFixture("accept_not_a_conversion.cpp", "allowlist_with_reason.txt");
        REQUIRE(res.exitCode == 0);
        REQUIRE(res.says("0 conversion(s) where a scalar is the right answer"));
    }

    SECTION("an exemption with no argument behind it is refused") {
        ToolResult res = checkFixture("accept_file_tempo.cpp", "allowlist_without_reason.txt");
        REQUIRE(res.exitCode != 0);
        REQUIRE(res.says("an exemption with no argument behind it is a name on a list"));
    }

    SECTION("an exemption that matches nothing is refused") {
        ToolResult res = checkFixture("accept_file_tempo.cpp", "allowlist_stale.txt");
        REQUIRE(res.exitCode != 0);
        REQUIRE(res.says("nothing matches"));
        REQUIRE(res.says("carrying the exemption forward"));
    }

    SECTION("the tree it is actually guarding passes") {
        ToolResult res = runTool("python tools/check_bpm_arithmetic.py");
        std::printf("[F32c s1] %s", res.output.c_str());
        REQUIRE(res.exitCode == 0);
        REQUIRE(res.says("0 unlisted"));
    }
}
