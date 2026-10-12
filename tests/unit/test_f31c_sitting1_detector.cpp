/*
 * test_f31c_sitting1_detector.cpp
 * =============================================================================
 * F31c sitting 1 -- the detector that measures what "played" means.
 *
 * WHERE THE EXPECTED VALUES COME FROM. tests/fixtures/loop_corpus/labels.json,
 * written by tests/fixtures/build_loop_corpus.py when each file was PUT there,
 * from what the file is. Not one of them comes from a run of the detector. The
 * self-test this replaces synthesised a 440 Hz sine and asserted the analyser
 * scored it below 0.05 -- but the analyser's score was 4f/sr by construction, so
 * the assertion was arithmetic and could not fail whatever the code did.
 *
 * THE REQUIREMENT THIS PROVES (Rule 25). "The gate can tell a recording from a
 * sine stack at any pitch." The gate it replaces could not: its flatness estimate
 * was a linear function of pitch with a cutoff at 110.25 Hz, so it flagged 80 and
 * 110 Hz and passed 120, 220 and 440. The corpus therefore carries pure tones at
 * 220, 440 and 880 Hz and additive stacks on fundamentals at 220 and 329.6 Hz,
 * and this file asserts each one is refused -- expected value taken from the
 * sentence above, never from what the detector returns.
 *
 * RULE 27. Red fixtures and green ones, all real files on disk under
 * tests/fixtures/loop_corpus/, read by the real detector through its real code
 * path, one assertion per file, and the refusal asserted by the axis that made
 * it. A gate that refuses for the wrong reason will pass the next forgery.
 *
 * THE TWO IMPLEMENTATIONS. The measurements exist here in C++ and in
 * tools/loop_analysis.py, because the preflight gate runs before anything is
 * built and the app runs on machines with no Python. F42's spec warned that two
 * implementations of one measurement will disagree. The last case in this file is
 * the answer to that warning: both are run over the same corpus and required to
 * return the same verdict for every file.
 * =============================================================================
 */

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdio>
#include <string>
#include <vector>

#include <cmath>

#include <juce_core/juce_core.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>

#include <engine/LoopContentDetector.h>

using namespace MusiqueBox;

namespace {

juce::File repoRoot()
{
    juce::File dir = juce::File::getCurrentWorkingDirectory();
    for (int hop = 0; hop < 5 && dir.exists(); ++hop) {
        if (dir.getChildFile("tests").getChildFile("fixtures").getChildFile("loop_corpus").isDirectory())
            return dir;
        dir = dir.getParentDirectory();
    }
    return juce::File::getCurrentWorkingDirectory();
}

juce::File corpusDir() { return repoRoot().getChildFile("tests/fixtures/loop_corpus"); }

juce::File corpusFile(const juce::String& name) { return corpusDir().getChildFile(name); }

/** The corpus rows exactly as build_loop_corpus.py wrote them. Returned as the JSON
    itself rather than copied into a struct, so every expected value an assertion
    uses is read off disk at the point of use and no field passes through this
    test's own hands on the way. */
juce::Array<juce::var> readLabels()
{
    juce::Array<juce::var> rows;
    const juce::var parsed = juce::JSON::parse(corpusDir().getChildFile("labels.json"));
    if (auto* files = parsed["files"].getArray())
        rows = *files;
    return rows;
}

/** Runs a command from the repository root and captures everything it printed. */
struct ShellResult {
    int exitCode = -1;
    std::string output;
    bool says(const std::string& fragment) const { return output.find(fragment) != std::string::npos; }
};

ShellResult run(const std::string& command)
{
    ShellResult result;
    const std::string redirected = command + " 2>&1";
#if defined(_WIN32)
    FILE* pipe = _popen(redirected.c_str(), "r");
#else
    FILE* pipe = popen(redirected.c_str(), "r");
#endif
    if (pipe == nullptr)
        return result;
    std::array<char, 1024> buffer{};
    while (std::fgets(buffer.data(), static_cast<int>(buffer.size()), pipe) != nullptr)
        result.output += buffer.data();
#if defined(_WIN32)
    result.exitCode = _pclose(pipe);
#else
    result.exitCode = pclose(pipe);
#endif
    return result;
}

} // namespace

TEST_CASE("F31c s1: every threshold comes from the one declared file, and a missing file is a failure",
          "[f31c][f31c_sitting1]")
{
    const juce::File declared = repoRoot().getChildFile("assets/loop_detector_thresholds.json");
    REQUIRE(declared.existsAsFile());

    const LoopDetectorThresholds thresholds = LoopContentDetector::loadThresholds(declared);
    REQUIRE(thresholds.loaded);

    // Read the file independently and require the loaded numbers to BE its numbers.
    // The defect this guards is the one check_assets.py shipped: the same quantity
    // compared against 0.01 in production and 0.05 in its own self-test.
    const juce::var raw = juce::JSON::parse(declared);
    auto* axes = raw["verdict_axes"].getArray();
    REQUIRE(axes != nullptr);
    REQUIRE(static_cast<size_t>(axes->size()) == thresholds.verdictAxes.size());

    const juce::var declaredMinimums = raw.getProperty("minimums", juce::var());
    const juce::var declaredMaximums = raw.getProperty("maximums", juce::var());
    for (const std::string& axis : thresholds.verdictAxes) {
        const juce::Identifier key{juce::String(axis)};
        const bool hasMinimum = thresholds.minimums.count(axis) > 0;

        // Both sides are chosen before anything is asserted, so the comparison runs
        // for every axis whichever direction it is written in. An `if` around a
        // CHECK would let an axis with neither threshold pass by never being tested.
        const double loaded = hasMinimum ? thresholds.minimums.at(axis)
                                         : thresholds.maximums.at(axis);
        const juce::var declared = hasMinimum ? declaredMinimums.getProperty(key, juce::var())
                                              : declaredMaximums.getProperty(key, juce::var());
        INFO(axis << ": loaded " << loaded << ", declared " << declared.toString());
        CHECK((declared.isDouble() || declared.isInt()));
        CHECK(loaded == static_cast<double>(declared));
    }

    // A detector that falls back to built-in numbers when its threshold file is
    // gone is a second definition of the thresholds. It must refuse instead.
    const LoopDetectorThresholds missing =
        LoopContentDetector::loadThresholds(repoRoot().getChildFile("assets/no_such_thresholds.json"));
    CHECK_FALSE(missing.loaded);
    CHECK(missing.failureReason.find("missing") != std::string::npos);
}

TEST_CASE("F31c s1: the thresholds are applied as written, in both directions",
          "[f31c][f31c_sitting1]")
{
    const LoopDetectorThresholds thresholds = LoopContentDetector::loadThresholds();
    REQUIRE(thresholds.loaded);
    REQUIRE(thresholds.maximums.count("harmonic_prominence_db") == 1);
    REQUIRE(thresholds.minimums.count("inharmonicity_cents") == 1);

    const double prominenceMax = thresholds.maximums.at("harmonic_prominence_db");
    const double inharmonicityMin = thresholds.minimums.at("inharmonicity_cents");

    LoopContentMetrics metrics;
    metrics.classified = true;
    metrics.harmonicProminenceDb = prominenceMax - 0.1;
    metrics.inharmonicityCents = inharmonicityMin + 0.1;
    CHECK(LoopContentDetector::classify(metrics, thresholds).verdict == LoopVerdict::Played);

    // One axis over the line is enough. PLAYED requires every axis, so an adder of
    // noise has to defeat all of them at once rather than a majority of them.
    metrics.harmonicProminenceDb = prominenceMax + 0.1;
    const LoopContentVerdict tooProminent = LoopContentDetector::classify(metrics, thresholds);
    CHECK(tooProminent.verdict == LoopVerdict::Synthesised);
    CHECK(tooProminent.reason.find("harmonic_prominence_db") != std::string::npos);

    metrics.harmonicProminenceDb = prominenceMax - 0.1;
    metrics.inharmonicityCents = inharmonicityMin - 0.1;
    const LoopContentVerdict tooPerfect = LoopContentDetector::classify(metrics, thresholds);
    CHECK(tooPerfect.verdict == LoopVerdict::Synthesised);
    CHECK(tooPerfect.reason.find("inharmonicity_cents") != std::string::npos);
}

TEST_CASE("F31c s1: every file in the labelled corpus is classified as it was labelled",
          "[f31c][f31c_sitting1]")
{
    const LoopDetectorThresholds thresholds = LoopContentDetector::loadThresholds();
    REQUIRE(thresholds.loaded);

    const juce::Array<juce::var> entries = readLabels();
    REQUIRE(entries.size() >= 20);

    int played = 0;
    int synthesised = 0;
    for (const juce::var& entry : entries) {
        const juce::File file = corpusFile(entry["file"].toString());
        INFO(entry["file"].toString() << " -- " << entry["description"].toString());
        REQUIRE(file.existsAsFile());

        const LoopContentVerdict verdict = LoopContentDetector::inspect(file, thresholds);
        INFO(verdict.reason);
        // One assertion per file. An aggregate "the corpus passes" hides a partial
        // detector, which is the failure Rule 27 exists to correct.
        CHECK(juce::String(toString(verdict.verdict)) == entry["label"].toString());

        if (entry["label"].toString() == "played")
            ++played;
        else
            ++synthesised;
    }

    // The corpus is only evidence if it holds both populations.
    CHECK(played >= 10);
    CHECK(synthesised >= 10);
}

TEST_CASE("F31c s1: a pure tone is refused at every pitch, including the ones the old gate passed",
          "[f31c][f31c_sitting1]")
{
    const LoopDetectorThresholds thresholds = LoopContentDetector::loadThresholds();
    REQUIRE(thresholds.loaded);

    // The requirement, not the implementation: the gate can tell a recording from a
    // sine stack AT ANY PITCH. The gate this replaces solved to a cutoff of
    // 110.25 Hz, so 220, 440 and 880 Hz are the three that matter here.
    for (const char* name : {"synth_sine_0080hz.wav", "synth_sine_0110hz.wav",
                             "synth_sine_0220hz.wav", "synth_sine_0440hz.wav",
                             "synth_sine_0880hz.wav"}) {
        const LoopContentVerdict verdict =
            LoopContentDetector::inspect(corpusFile(name), thresholds);
        INFO(name << ": " << verdict.reason);
        CHECK(verdict.verdict == LoopVerdict::Synthesised);
        // Refused BY NAME: a gate that refuses for the wrong reason passes the next
        // forgery. A lone sinusoid stands on the quantisation floor and nothing else.
        CHECK(verdict.reason.find("harmonic_prominence_db") != std::string::npos);
    }
}

TEST_CASE("F31c s1: an additive stack of exact octaves and fifths is refused for being exact",
          "[f31c][f31c_sitting1]")
{
    const LoopDetectorThresholds thresholds = LoopContentDetector::loadThresholds();
    REQUIRE(thresholds.loaded);

    // The shape round 28 decoded out of Rock_Guitar_100BPM_E.wav. Two of these five
    // fundamentals are at or above 200 Hz, because a detector proven only on low
    // stacks has proved nothing about the pack it has to police.
    for (const char* name : {"synth_stack_0082hz.wav", "synth_stack_0110hz.wav",
                             "synth_stack_0165hz.wav", "synth_stack_0220hz.wav",
                             "synth_stack_0330hz.wav"}) {
        const LoopContentVerdict verdict =
            LoopContentDetector::inspect(corpusFile(name), thresholds);
        INFO(name << ": " << verdict.reason);
        CHECK(verdict.verdict == LoopVerdict::Synthesised);
        CHECK(verdict.reason.find("inharmonicity_cents") != std::string::npos);
    }
}

TEST_CASE("F31c s1: a file the detector cannot classify is a refusal, never a pass",
          "[f31c][f31c_sitting1]")
{
    const LoopDetectorThresholds thresholds = LoopContentDetector::loadThresholds();
    REQUIRE(thresholds.loaded);

    // The analyser this replaces returned (-120.0, 0.0, True) for anything it could
    // not unpack, and a flatness of 0.0 would have been flagged only by the accident
    // of falling through the same branch. These three must each be refused, and the
    // refusal must say which of the three it was.
    const juce::File temp = juce::File::createTempFile("f31c_unclassifiable");
    REQUIRE(temp.createDirectory().wasOk());

    const juce::File notAudio = temp.getChildFile("not_audio.wav");
    notAudio.replaceWithText("this is not a RIFF file");
    const LoopContentVerdict unreadable = LoopContentDetector::inspect(notAudio, thresholds);
    INFO(unreadable.reason);
    CHECK(unreadable.verdict == LoopVerdict::Unclassifiable);
    CHECK(unreadable.reason.find("unreadable") != std::string::npos);

    juce::AudioBuffer<float> silence(1, 44100 * 2);
    silence.clear();
    const juce::File silentFile = temp.getChildFile("silence.wav");
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::FileOutputStream> stream(silentFile.createOutputStream());
        REQUIRE(stream != nullptr);
        std::unique_ptr<juce::AudioFormatWriter> writer(
            wav.createWriterFor(stream.release(), 44100.0, 1, 16, {}, 0));
        REQUIRE(writer != nullptr);
        writer->writeFromAudioSampleBuffer(silence, 0, silence.getNumSamples());
    }
    const LoopContentVerdict silent = LoopContentDetector::inspect(silentFile, thresholds);
    INFO(silent.reason);
    CHECK(silent.verdict == LoopVerdict::Unclassifiable);
    CHECK(silent.reason.find("silent") != std::string::npos);

    juce::AudioBuffer<float> blip(1, 4410);
    for (int i = 0; i < blip.getNumSamples(); ++i)
        blip.setSample(0, i, 0.5f * std::sin(6.2831853f * 440.0f * i / 44100.0f));
    const juce::File shortFile = temp.getChildFile("too_short.wav");
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::FileOutputStream> stream(shortFile.createOutputStream());
        REQUIRE(stream != nullptr);
        std::unique_ptr<juce::AudioFormatWriter> writer(
            wav.createWriterFor(stream.release(), 44100.0, 1, 16, {}, 0));
        REQUIRE(writer != nullptr);
        writer->writeFromAudioSampleBuffer(blip, 0, blip.getNumSamples());
    }
    const LoopContentVerdict tooShort = LoopContentDetector::inspect(shortFile, thresholds);
    INFO(tooShort.reason);
    CHECK(tooShort.verdict == LoopVerdict::Unclassifiable);
    CHECK(tooShort.reason.find("too short") != std::string::npos);

    temp.deleteRecursively();
}

TEST_CASE("F31c s1: the preflight gate and the program agree on every corpus file",
          "[f31c][f31c_sitting1][gates]")
{
    // F42's spec warned that two implementations of one measurement will disagree,
    // and check_assets.py proved it by disagreeing with itself. Both exist here on
    // purpose -- the gate runs before anything is built, the app runs where there is
    // no Python -- so this is the case that holds them together. If they ever drift,
    // it goes red here rather than in a shipped pack three rounds later.
    const ShellResult gate = run("python tools/loop_analysis.py --corpus tests/fixtures/loop_corpus");
    INFO(gate.output);
    REQUIRE(gate.exitCode == 0);
    CHECK(gate.says("20/20 classified correctly."));

    const LoopDetectorThresholds thresholds = LoopContentDetector::loadThresholds();
    REQUIRE(thresholds.loaded);
    for (const juce::var& entry : readLabels()) {
        const LoopContentVerdict mine =
            LoopContentDetector::inspect(corpusFile(entry["file"].toString()), thresholds);
        INFO(entry["file"].toString() << ": C++ says " << toString(mine.verdict)
                                      << ", Python's run above says "
                                      << entry["label"].toString());
        // Python agreed with the label (asserted above, over the whole corpus); this
        // requires C++ to agree with the same label, file by file, so the two cannot
        // both be wrong in the same direction without the corpus catching it.
        CHECK(juce::String(toString(mine.verdict)) == entry["label"].toString());
    }
}

TEST_CASE("F31c s1: the gate refuses a pure tone through its own command line",
          "[f31c][f31c_sitting1][gates]")
{
    // Rule 27, on the real door: --check-audio is the hook R24 added so the gate
    // could be SEEN to refuse something. The red fixture is the corpus's 440 Hz
    // sine -- a pitch the old gate passed -- and the green one a recorded piano.
    const ShellResult red =
        run("python tools/check_assets.py --check-audio tests/fixtures/loop_corpus/synth_sine_0440hz.wav");
    INFO(red.output);
    CHECK(red.exitCode != 0);
    CHECK(red.says("REFUSED"));
    CHECK(red.says("synthesised"));

    const ShellResult green =
        run("python tools/check_assets.py --check-audio tests/fixtures/loop_corpus/recorded_piano_C3.wav");
    INFO(green.output);
    CHECK(green.exitCode == 0);
    CHECK(green.says("ACCEPTED"));
    // The acceptance says what it accepted, so it can be read and disputed.
    CHECK(green.says("prominence"));
    CHECK(green.says("inharmonicity"));
}
