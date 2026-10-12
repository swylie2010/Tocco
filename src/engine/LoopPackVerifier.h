/**
 * LoopPackVerifier.h -- F31c sitting 2. What the shipped loop pack actually is.
 *
 * WHY THIS EXISTS
 * ---------------
 * Tocco installs with a folder of loops so a new user can drag one onto a track
 * and hear music without recording anything. All 128 of them are synthesised --
 * additive sine stacks with names like "Acoustic Drums 120BPM Am" -- and three
 * rounds of work went by without that changing. Sitting 1 built the detector that
 * can tell the difference. This is the part that walks the shipped folder with it
 * and says, per file, what the audio is, what the record CLAIMS it is, and where
 * those two disagree.
 *
 * THE THREE SOURCES IT CROSS-CHECKS
 * ---------------------------------
 *   the audio            -- measured by LoopContentDetector
 *   loops_index.json     -- what the browser shows, including `placeholder`
 *   PROVENANCE.json      -- who made it, with what, under what licence
 *
 * A disagreement between any two of them is a contradiction and is named. The
 * important one, and the reason the flag exists at all: a loop that is NOT marked
 * `placeholder` is a loop the pack presents as real, so it has to have a person in
 * its provenance and it has to measure as played. Neither the flag nor the record
 * can be flipped on its own to make a file look real.
 *
 * WHAT IT IS NOT
 * --------------
 * It is not a licence checker for the whole tree -- THIRD-PARTY-NOTICES.txt and
 * the SFZ sound sets are `tools/check_assets.py`'s business. It reads the loop
 * pack, and it reads it the same way the preflight gate does, from the same
 * thresholds file.
 */
#pragma once

#include <string>
#include <vector>

#include <juce_core/juce_core.h>

#include "engine/LoopContentDetector.h"

namespace MusiqueBox {

/** One loop: what it measured, what the pack says about it, and any disagreement. */
struct LoopPackFileVerdict {
    std::string filename;

    /** What loops_index.json says. A placeholder is a file the pack admits is not
        a recording; the browser draws that label where a person can see it. */
    bool markedPlaceholder{false};
    bool listedInIndex{false};

    /** What PROVENANCE.json says. `generator` is "human", "tool" or "model";
        empty means the file has no provenance entry at all. */
    std::string generator;
    std::string contentClass;
    std::string licence;
    std::string source;

    /** What the audio measured. */
    LoopVerdict verdict{LoopVerdict::Unclassifiable};
    LoopContentMetrics metrics;

    /** The numbers, in a sentence, so a verdict can be read rather than trusted. */
    std::string measurement;

    /** Empty when the three sources agree. Otherwise says which two disagree and how. */
    std::string contradiction;

    bool contradicted() const { return !contradiction.empty(); }
};

/** The whole pack. `ran` false means nothing below it was measured. */
struct LoopPackReport {
    bool ran{false};
    std::string failureReason;

    std::string loopsFolder;
    int total{0};
    int played{0};
    int synthesised{0};
    int unclassifiable{0};
    int markedPlaceholder{0};

    std::vector<LoopPackFileVerdict> files;
    std::vector<std::string> contradictions;

    /** One line a person can read: how many, how many are placeholders, how many
        contradict. Never claims more than was measured. */
    std::string summary() const;

    /** The whole report as text, for the window the menu item opens. */
    std::string reportString() const;

    juce::var toVar() const;
};

class LoopPackVerifier {
public:
    /** assets/loops, found the same way the detector finds assets/. */
    static juce::File defaultLoopsFolder();

    /** Measures every .wav in `loopsFolder` and cross-checks it against
        loops_index.json and assets/PROVENANCE.json. Never throws; a folder that
        cannot be read comes back with `ran` false and a reason.

        This is not fast: it opens and transforms every file, which is about a
        tenth of a second each. Callers on the message thread must say so to the
        user before they start. */
    static LoopPackReport verify(const juce::File& loopsFolder);
    static LoopPackReport verify();
};

} // namespace MusiqueBox
