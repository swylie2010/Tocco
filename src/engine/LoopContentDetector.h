/**
 * LoopContentDetector.h -- F31c sitting 1. Tocco's own answer to "was this played?"
 *
 * WHY THIS EXISTS
 * ---------------
 * Three rounds shipped 128 additive sine stacks as a loop library and three rounds
 * of gate did not notice, because the gate estimated spectral flatness from the
 * zero-crossing rate -- a linear function of pitch and of nothing else, with a
 * cutoff that worked out to 110.25 Hz. It saw round 26's 110 Hz sine and no other
 * synthesised file in existence.
 *
 * This class is the measuring half of the replacement, inside the program, so that
 * "Verify Loop Pack..." is Tocco listening rather than Tocco quoting a script.
 *
 * ONE SET OF NUMBERS, TWO IMPLEMENTATIONS, AND A TEST THAT THEY AGREE
 * -------------------------------------------------------------------
 * Every threshold comes from assets/loop_detector_thresholds.json. Nothing here
 * holds a copy of one, and `loadThresholds` fails rather than defaulting -- a
 * detector that falls back to built-in numbers when its threshold file is missing
 * is a second definition of the thresholds, which is what the single-source rule
 * forbids.
 *
 * The MEASUREMENTS are implemented twice, here and in tools/loop_analysis.py,
 * because the preflight gate must run before anything is built and the app must
 * work on a machine with no Python. F42's spec warned that two implementations of
 * one measurement will disagree, and it was right to: check_assets.py already
 * disagreed with itself. So the two are held to the same labelled corpus by
 * tests/unit/test_f31c_sitting1_detector.cpp, which requires them to return the
 * same verdict for every file in tests/fixtures/loop_corpus and their numbers to
 * agree inside a stated tolerance. If they ever drift, that test goes red.
 *
 * WHAT IS MEASURED
 * ----------------
 * Six quantities. Two of them decide, because two of them are the only ones whose
 * populations separated on the corpus; the other four are measured and reported so
 * a verdict can be read and disputed rather than taken on trust.
 *
 *   harmonic prominence  (decides) -- how far the partials stand above their own
 *                        local skirt, in dB. A synthesised sinusoid stands on the
 *                        quantisation floor and towers 107-124 dB over it; nothing
 *                        recorded in the corpus cleared 47 dB.
 *   inharmonicity        (decides) -- RMS deviation of the partials from the ideal
 *                        integer series on the best-fit fundamental, in cents. A
 *                        stack of exact octaves and fifths is BUILT from that
 *                        series and scores under 4 cents; recorded audio never
 *                        scored under 14.
 *   spectral flatness    (reported) -- FFT-based, median over windowed frames.
 *   noise fraction       (reported) -- the share of energy off the partial peaks.
 *   attack time          (reported) -- 10%-to-90% envelope rise, median over onsets.
 *   high-band roll-off   (reported) -- how far the top octave sits below the
 *                        presence band.
 */
#pragma once

#include <map>
#include <string>
#include <vector>

#include <juce_core/juce_core.h>

namespace MusiqueBox {

/** What one file measured. `classified` false means every number below is meaningless. */
struct LoopContentMetrics {
    bool classified{false};
    /** Why the file could not be classified: unreadable, too short to window, silent.
        Empty while classified. A file that cannot be measured is a refusal, never a pass. */
    std::string unclassifiedReason;

    double spectralFlatness{0.0};
    double noiseFraction{0.0};
    double harmonicProminenceDb{0.0};
    double inharmonicityCents{0.0};
    double attackMs{0.0};
    double highBandRolloffDb{0.0};

    double peak{0.0};
    double seconds{0.0};
    int sampleRate{0};
    int framesAnalysed{0};
};

/** The thresholds, as read from assets/loop_detector_thresholds.json. */
struct LoopDetectorThresholds {
    bool loaded{false};
    /** Why the thresholds could not be read. Empty while loaded. */
    std::string failureReason;

    std::string version;
    /** The axes that decide, in the order the file names them. */
    std::vector<std::string> verdictAxes;
    /** Axis name to the value a PLAYED file must reach or exceed. */
    std::map<std::string, double> minimums;
    /** Axis name to the value a PLAYED file must not exceed. */
    std::map<std::string, double> maximums;

    /** How the signal is measured. Method parameters, not verdict thresholds. */
    std::map<std::string, double> analysis;

    double analysisValue(const std::string& key, double fallback) const;
};

/** The three answers. There is no fourth, and "could not tell" is not a pass. */
enum class LoopVerdict { Played, Synthesised, Unclassifiable };

std::string toString(LoopVerdict verdict);

/** One file's verdict, the numbers behind it, and which axes it failed. */
struct LoopContentVerdict {
    LoopVerdict verdict{LoopVerdict::Unclassifiable};
    LoopContentMetrics metrics;
    /** Axis name to whether the file satisfied it. Empty when unclassifiable. */
    std::map<std::string, bool> axes;
    /** A sentence naming what was measured and what failed, for a person to read. */
    std::string reason;
};

class LoopContentDetector {
public:
    /** The assets folder, found from the working directory or from the executable.
        Walks up to five parents so a test run from build/Debug finds the same file
        the app finds. */
    static juce::File assetsDirectory();

    /** Reads assets/loop_detector_thresholds.json. Never throws; check `loaded`. */
    static LoopDetectorThresholds loadThresholds();
    static LoopDetectorThresholds loadThresholds(const juce::File& file);

    /** Measures one audio file. Never throws: an unreadable file comes back with
        `classified` false and a reason. */
    static LoopContentMetrics measure(const juce::File& file,
                                      const LoopDetectorThresholds& thresholds);

    /** Applies the thresholds to measurements. PLAYED requires EVERY voting axis to
        pass: a majority vote is defeated by gaming the majority, and this project
        has three rounds of history saying which way a gate should err. */
    static LoopContentVerdict classify(const LoopContentMetrics& metrics,
                                       const LoopDetectorThresholds& thresholds);

    /** measure() then classify(). */
    static LoopContentVerdict inspect(const juce::File& file,
                                      const LoopDetectorThresholds& thresholds);
};

} // namespace MusiqueBox
