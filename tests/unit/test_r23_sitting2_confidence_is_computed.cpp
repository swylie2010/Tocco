/**
 * R23 sitting 2 — Every Number Is A Measurement: confidence is computed or absent.
 *
 * WHERE THE EXPECTED VALUES COME FROM (Rule 25). None of them is read back out of
 * Tocco's own output.
 *
 *  - The tempo proof is a COMPARISON, not a threshold fitted to an observation. Two
 *    fixtures go in: a metronomic pulse at a fixed 120 BPM, and the same pulse with
 *    its interval stretched smoothly from 0.50 s to 0.90 s across the take. The
 *    steady one must score materially higher. This is a shape no constant can
 *    satisfy: the code this replaces returned 0.85f for both, and 0.85f is not
 *    "materially higher" than 0.85f. That is the point of writing it this way.
 *
 *    The absolute floor asserted for the steady pulse (> 0.5) is derived, not
 *    observed. The confidence is the autocorrelation at the beat lag divided by the
 *    autocorrelation at zero lag. For a pulse train of K evenly spaced bursts, the
 *    lag-P alignment matches K-1 of the K bursts against each other, so the ratio
 *    approaches (K-1)/K from below — about 0.95 for the ~20 bursts in a 10 s take at
 *    120 BPM. Half of the maximum possible periodicity is a deliberately loose floor
 *    beneath a value the mechanism says should be near 0.95; it is there to catch a
 *    broken denominator, not to encode a measurement.
 *
 *  - The chord proof uses the same logic one level down: a bar holding a clean C
 *    major triad has one template that wins outright, while a bar holding all twelve
 *    pitch classes at equal strength has twenty-four templates that tie. The margin
 *    between best and runner-up is ~0 in the second case BY CONSTRUCTION, whatever
 *    the audio front end does to the numbers.
 *
 *  - The method-label proof reads assets/measurement_methods.json OFF DISK at run
 *    time and compares it against what is compiled in. It deliberately does not
 *    compare the generated header to itself, which would pass no matter how far the
 *    table had drifted from the code.
 *
 *  - The two GenerateVariation proofs assert the cases the old literals could never
 *    produce: a project with no pitched material has NO key agreement ratio (the old
 *    code said 1.0), and a variation whose loudness cannot be measured says so
 *    instead of reporting -14.0f, the streaming target — the single most misleading
 *    value that field could have been given.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <algorithm>
#include <cmath>
#include <set>
#include <string>
#include <vector>

#include <engine/AudioMeasurements.h>
#include <engine/MeasurementMethods.h>
#include <engine/SongAnalyzer.h>
#include <state/CommandVocabulary.h>
#include <state/StateModels.h>

using namespace MusiqueBox;
using Catch::Approx;

namespace {

constexpr double kSampleRate = 44100.0;

/** A pulse train whose inter-onset interval sweeps linearly from one value to
    another. Equal endpoints give a metronome; unequal endpoints give a take that
    never settles on a tempo — which is exactly what "Tocco should not be sure"
    means in audio. Each burst is a short decaying tone so the onset-energy
    envelope has something with shape in it, rather than a single-sample spike. */
juce::AudioBuffer<float> makePulseTrain(double seconds,
                                        double firstIntervalSec,
                                        double lastIntervalSec) {
    const int n = static_cast<int>(kSampleRate * seconds);
    juce::AudioBuffer<float> buf(1, n);
    buf.clear();
    float* d = buf.getWritePointer(0);

    const int burstLen = static_cast<int>(kSampleRate * 0.030); // 30 ms
    double t = 0.0;
    double progress = 0.0;
    while (true) {
        const int start = static_cast<int>(t * kSampleRate);
        if (start + burstLen >= n) break;
        for (int k = 0; k < burstLen; ++k) {
            const double env = std::exp(-8.0 * static_cast<double>(k) / burstLen);
            const double s = std::sin(2.0 * 3.14159265358979323846 * 220.0 * k / kSampleRate);
            d[start + k] += static_cast<float>(0.7 * env * s);
        }
        progress = (seconds > 0.0) ? (t / seconds) : 0.0;
        const double interval = firstIntervalSec + (lastIntervalSec - firstIntervalSec) * progress;
        t += interval;
    }
    return buf;
}

/** A buffer holding a sustained chord built from the given pitch classes, so a
    chroma-based matcher has something unambiguous (or deliberately ambiguous) to
    chew on. Pitch class 0 is C. */
juce::AudioBuffer<float> makeChordTone(double seconds, const std::vector<int>& pitchClasses) {
    const int n = static_cast<int>(kSampleRate * seconds);
    juce::AudioBuffer<float> buf(1, n);
    buf.clear();
    float* d = buf.getWritePointer(0);
    if (pitchClasses.empty()) return buf;

    const double amp = 0.6 / static_cast<double>(pitchClasses.size());
    for (int pc : pitchClasses) {
        // C4 = MIDI 60. Keep everything inside the analyser's 55-1760 Hz window.
        const double freq = 440.0 * std::pow(2.0, (60 + pc - 69) / 12.0);
        for (int k = 0; k < n; ++k) {
            d[k] += static_cast<float>(amp * std::sin(2.0 * 3.14159265358979323846 * freq * k / kSampleRate));
        }
    }
    return buf;
}

juce::File repoFile(const juce::String& relative) {
    return juce::File::getCurrentWorkingDirectory().getChildFile(relative);
}

} // namespace

// ===========================================================================
// Rule 1 — tempo confidence is derived from the evidence
// ===========================================================================

TEST_CASE("R23 s2: a wandering tempo is less certain than a metronome", "[r23_s2][tempo]") {
    const auto steady = makePulseTrain(10.0, 0.50, 0.50);   // a flat 120 BPM
    const auto wandering = makePulseTrain(10.0, 0.50, 0.90); // never settles

    const auto steadyResult = SongAnalyzer::analyzeAudioBuffer(steady, kSampleRate);
    const auto wanderingResult = SongAnalyzer::analyzeAudioBuffer(wandering, kSampleRate);

    // Both were measured at all — an absent confidence is a legitimate answer, but
    // not for two takes that plainly contain onsets.
    REQUIRE(steadyResult.bpmConfidenceMeasured);
    REQUIRE(wanderingResult.bpmConfidenceMeasured);

    INFO("steady=" << steadyResult.bpmConfidence << " wandering=" << wanderingResult.bpmConfidence);

    // Derived, not observed: a pulse train of K bursts aligns K-1 of them at the beat
    // lag, so the ratio should approach (K-1)/K ~ 0.95. Half of the maximum possible
    // periodicity is a loose floor under that.
    REQUIRE(steadyResult.bpmConfidence > 0.5f);

    // THE assertion of this sitting. A constant cannot be materially lower than
    // itself, so the 0.85f this replaces fails here by construction.
    REQUIRE(wanderingResult.bpmConfidence < steadyResult.bpmConfidence * 0.5f);
}

TEST_CASE("R23 s2: silence has no tempo confidence at all", "[r23_s2][tempo]") {
    juce::AudioBuffer<float> silence(1, static_cast<int>(kSampleRate * 5.0));
    silence.clear();

    const auto result = SongAnalyzer::analyzeAudioBuffer(silence, kSampleRate);

    // Nothing was measured, so nothing is claimed. The old code seeded 0.5f here and
    // would have reported it as though it meant something.
    REQUIRE_FALSE(result.bpmConfidenceMeasured);
    REQUIRE(result.bpmConfidence == 0.0f);
}

// ===========================================================================
// Rule 1 — chord confidence is derived from the match margin
// ===========================================================================

TEST_CASE("R23 s2: an ambiguous bar is less certain than a clean triad", "[r23_s2][chord]") {
    const auto cMajor = makeChordTone(6.0, {0, 4, 7});
    const auto allTwelve = makeChordTone(6.0, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11});

    const auto clean = SongAnalyzer::analyzeAudioBuffer(cMajor, kSampleRate);
    const auto muddy = SongAnalyzer::analyzeAudioBuffer(allTwelve, kSampleRate);

    REQUIRE_FALSE(clean.detectedChords.empty());
    REQUIRE_FALSE(muddy.detectedChords.empty());

    float cleanBest = 0.0f;
    for (const auto& c : clean.detectedChords) {
        if (c.confidenceMeasured) cleanBest = std::max(cleanBest, c.confidence);
    }
    float muddyBest = 0.0f;
    for (const auto& c : muddy.detectedChords) {
        if (c.confidenceMeasured) muddyBest = std::max(muddyBest, c.confidence);
    }

    INFO("clean=" << cleanBest << " muddy=" << muddyBest);

    // With all twelve pitch classes present in equal strength every triad template
    // scores the same, so best minus runner-up is ~0 whatever the front end does.
    REQUIRE(muddyBest < 0.05f);
    REQUIRE(cleanBest > muddyBest);
}

TEST_CASE("R23 s2: a silent bar reports no chord and no confidence", "[r23_s2][chord]") {
    juce::AudioBuffer<float> silence(1, static_cast<int>(kSampleRate * 6.0));
    silence.clear();

    const auto result = SongAnalyzer::analyzeAudioBuffer(silence, kSampleRate);
    for (const auto& c : result.detectedChords) {
        // Silence used to be given the song's key with a confidence of 0.88f, putting
        // a chord on screen that the audio does not contain.
        REQUIRE_FALSE(c.confidenceMeasured);
        REQUIRE(c.chord.empty());
    }
}

// ===========================================================================
// Rule 3 — a low-confidence measurement is UNKNOWN, not UNMET
// ===========================================================================

TEST_CASE("R23 s2: an unhearable tonal centre is unknown, not unmet", "[r23_s2][verify]") {
    ProjectState project;
    Track trk;
    trk.id = "trk_quiet";
    trk.name = "Quiet Track";
    Region reg;
    reg.startBeat = 0.0;
    reg.lengthBeats = 4.0;
    trk.regions.push_back(reg);
    project.tracks.push_back(trk);

    RangeExpectation exp;
    exp.expectedTonalCentre = "C";

    VerifyRangeCommand cmd(0.0, 4.0, exp);
    REQUIRE(cmd.execute(project));

    const auto& res = cmd.getResult();
    REQUIRE(res.mixMeasurements.confidenceLow);

    // The range holds nothing the analyser can hear a pitch in, so Tocco does not
    // know whether the expectation held. Saying "unmet" would be reporting the
    // absence of a measurement as a failed prediction.
    REQUIRE_FALSE(res.expectationsUnknown.empty());
    REQUIRE(res.expectationsUnmet.empty());

    // And it says WHY it does not know, naming the floor it fell under.
    REQUIRE(res.expectationsUnknown[0].find("confidence floor") != std::string::npos);
}

// ===========================================================================
// Rule 2 — the fabricated result constants are gone
// ===========================================================================

TEST_CASE("R23 s2: a variation with no pitched material has no key agreement", "[r23_s2][variation]") {
    ProjectState project;
    project.serviceBudget = 100;
    Track t1;
    t1.id = "trk_1";
    t1.name = "Empty";
    Region r1;
    r1.id = "reg_1";
    r1.lengthBeats = 16.0;
    // No MIDI notes at all: there is no pitch content to agree about.
    t1.regions.push_back(r1);
    project.tracks.push_back(t1);

    GenerateVariationCommand cmd("density_shift", 0.50);
    REQUIRE(cmd.execute(project));
    const auto& res = cmd.getResult();

    // The old code returned 1.0 here — perfect key agreement between two things that
    // have no key. A ratio of nothing to nothing is not 1.0; it is absent.
    REQUIRE_FALSE(res.keyAgreementMeasured);
    REQUIRE(res.keyAgreementRatio == 0.0);
}

TEST_CASE("R23 s2: key agreement is measured where there is pitch to measure", "[r23_s2][variation]") {
    ProjectState project;
    project.serviceBudget = 100;
    Track t1;
    t1.id = "trk_1";
    t1.name = "Synth";
    Region r1;
    r1.id = "reg_1";
    r1.lengthBeats = 16.0;
    r1.midiNotes = { {"n1", 60, 0.0, 1.0, 0.7f}, {"n2", 64, 1.0, 1.0, 0.7f} };
    t1.regions.push_back(r1);
    project.tracks.push_back(t1);

    GenerateVariationCommand cmd("density_shift", 0.50);
    REQUIRE(cmd.execute(project));
    const auto& res = cmd.getResult();

    // density_shift changes velocities only, so every pitch class keeps its share and
    // the honest measured answer here really is 1.0. What makes this different from
    // the literal it replaces is the flag beside it, and the test above, where the
    // same code path is asked a question a constant could not answer.
    REQUIRE(res.keyAgreementMeasured);
    REQUIRE(res.keyAgreementRatio == Approx(1.0));
}

TEST_CASE("R23 s2: an unmeasurable variation loudness says so, not -14 LUFS", "[r23_s2][variation]") {
    ProjectState project;
    project.serviceBudget = 100;
    Track t1;
    t1.id = "trk_1";
    t1.name = "Synth";
    Region r1;
    r1.id = "reg_1";
    r1.lengthBeats = 16.0;
    r1.midiNotes = { {"n1", 60, 0.0, 1.0, 0.7f} };
    t1.regions.push_back(r1);
    project.tracks.push_back(t1);

    GenerateVariationCommand cmd("density_shift", 0.50);
    REQUIRE(cmd.execute(project));
    const auto& res = cmd.getResult();

    // Whichever way the render goes in a headless test, ONE thing must hold: the
    // number and the flag agree, and an unmeasured loudness is never reported as
    // -14.0f — the streaming target, and the value most likely to be mistaken for a
    // correctly mastered master.
    if (res.loudnessMeasured) {
        REQUIRE(res.measuredLoudnessDb > -120.0f);
        REQUIRE(res.loudnessUnmeasuredReason.empty());
    } else {
        REQUIRE_FALSE(res.loudnessUnmeasuredReason.empty());
        REQUIRE(res.measuredLoudnessDb != -14.0f);
    }
}

// ===========================================================================
// Rules 4 and 5 — one definition, both sides
// ===========================================================================

TEST_CASE("R23 s2: the compiled method labels match the table on disk", "[r23_s2][methods]") {
    // Read the source of truth off disk. Comparing the generated header against
    // itself would pass however far the two had drifted.
    juce::File table = repoFile("assets/measurement_methods.json");
    REQUIRE(table.existsAsFile());

    juce::var parsed = juce::JSON::parse(table.loadFileAsString());
    REQUIRE(parsed.isObject());
    juce::var methods = parsed.getProperty("methods", juce::var());
    REQUIRE(methods.isObject());
    auto* methodsObj = methods.getDynamicObject();
    REQUIRE(methodsObj != nullptr);

    // Same number of methods on both sides: a method added to the table without
    // regenerating the header is exactly the drift this guards.
    REQUIRE(methodsObj->getProperties().size() == static_cast<int>(MeasurementMethods::kAll.size()));

    for (const auto& entry : MeasurementMethods::kAll) {
        INFO("method id: " << entry.id);
        juce::var fromDisk = methods.getProperty(juce::Identifier(entry.id), juce::var());
        REQUIRE(fromDisk.isObject());
        REQUIRE(fromDisk.getProperty("label", juce::var()).toString().toStdString()
                == std::string(entry.label));
    }
}

TEST_CASE("R23 s2: the analyser reports labels that exist in the table", "[r23_s2][methods]") {
    std::set<std::string> known;
    for (const auto& entry : MeasurementMethods::kAll) known.insert(entry.label);

    const auto analysis = SongAnalyzer::analyzeAudioBuffer(makePulseTrain(6.0, 0.5, 0.5), kSampleRate);

    REQUIRE_FALSE(analysis.bpmMethod.empty());
    REQUIRE_FALSE(analysis.keyMethod.empty());
    REQUIRE_FALSE(analysis.sectionMethod.empty());
    REQUIRE(known.count(analysis.bpmMethod) == 1);
    REQUIRE(known.count(analysis.keyMethod) == 1);
    REQUIRE(known.count(analysis.sectionMethod) == 1);

    // F43c replaced fixed duration slicing with measured novelty. The exact method
    // label remains governed by the table above, and generic section names still
    // avoid claiming a musical form that no classifier detected.
    REQUIRE(analysis.sectionMethod.find("novelty") != std::string::npos);
    for (const auto& sec : analysis.sectionMarkers) {
        REQUIRE(sec.name.rfind("Section ", 0) == 0);
    }
}

TEST_CASE("R23 s2: measure.py writes no method label of its own", "[r23_s2][methods]") {
    // The Python analyser must take its labels from the shared table, not from
    // literals beside each measurement — which is how the two sides drifted into
    // calling the same arithmetic "novelty_segmentation" and a fixed division.
    juce::File measurePy = repoFile("tools/library_survey/measure.py");
    REQUIRE(measurePy.existsAsFile());

    const juce::String source = measurePy.loadFileAsString();
    REQUIRE(source.contains("method_label("));
    // A hardcoded label would appear as a quoted string on the "method" key.
    REQUIRE_FALSE(source.contains("\"method\": \""));
}
