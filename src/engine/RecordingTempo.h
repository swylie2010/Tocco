/**
 * RecordingTempo.h -- measure the tempo of a recording from its sound, with no AI call.
 *
 * WHY (R38 N41, Claude2's 0.1.6 test): two songs in a row, a vocal was stamped with the song's
 * default 120 BPM, though one ran at 134 and the other at 132. The grid lied, a tempo change would
 * have stretched the voice, and every bar number Tocco gave the AI was off. Claude2 measured 132.0
 * with a few seconds of arithmetic and wrote the recipe down; Sowily asked that Tocco do this itself
 * and "only tell you it did that". This is that recipe, in Tocco.
 *
 * How it works, in plain words:
 *  1. Listen for "something new starts here": the rise in loudness, band by band, from one short
 *     slice of sound to the next (spectral flux). Drums, consonants and plucks all make such rises.
 *  2. Ask which spacing between rises repeats the most (autocorrelation), for every tempo from
 *     60 to 200 BPM, counting a beat, two beats and four beats apart.
 *  3. Sharpen the best tempo to 0.05 BPM by laying a comb of beats over the rises and sliding it,
 *     which also finds where beat 1 falls (the phase).
 *  4. Read each minute on its own, to say whether the tempo is steady.
 * Half and double tempo look alike to this method; the answer prefers 70-180 BPM and names the
 * other reading, so a person can be asked when the two are close. It never decides for anyone: the
 * caller decides what to do with a reading, and a low-confidence one is reported as not known.
 */
#pragma once

#include <string>
#include <vector>

namespace MusiqueBox {

struct TempoReading {
    bool known = false;        // false: nothing steady enough to trust was found
    double bpm = 0;            // the tempo, to 0.05 BPM
    double firstBeatSec = 0;   // where a beat falls, seconds into the recording
    double confidence = 0;     // 0..1: how much the best spacing stands out from the rest
    bool steady = false;       // every minute read within 1.5% of the whole
    double otherBpm = 0;       // the half or double reading, when it scored close (else 0)
    std::vector<double> perMinuteBpm;
    std::string why;           // why it is not known, in words
};

/**
 * Input: mono samples and their rate. Output: the reading. Side effects: none.
 * Reads at most the first 12 minutes; shorter than 8 seconds is not read (too few beats).
 */
TempoReading measureRecordingTempo(const std::vector<float>& mono, double sampleRate);

/** Input: an audio file. Output: its reading (mixed to mono). Side effects: reads the file. */
TempoReading measureFileTempo(const std::string& path);

/** One sentence about a reading, for the person and the AI ("Tocco measured this recording at ..."). */
std::string tempoReadingSentence(const TempoReading& r);

} // namespace MusiqueBox
