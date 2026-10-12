#pragma once
/* ---------------------------------------------------------------------------
   TransientDetector.h -- F48 stage 2: where a recording's level jumps.

   WHAT IT IS. A "transient" here is a sudden rise in loudness: a drum hit, a
   picked string, a consonant. It is NOT a beat. A take can have a transient on
   every beat, between beats, or on none of them, and this file never says which
   -- it takes no tempo at all, on purpose, so it cannot invent a beat grid just
   because the song has a BPM (F48 spec section 2.3 and its negative tests).

   HOW IT DECIDES. The recording is cut into 10 ms slices, 5 ms apart. For each
   slice we compare its loudness with the average of the 50 ms just before it.
   A rise of at least `minimum rise` dB is a candidate; the biggest rise within
   30 ms wins. Sensitivity moves that minimum between 12 dB (only obvious hits)
   and 3 dB (nearly everything). Separately, and NOT moved by sensitivity, a rise
   of 10 dB or more is called CLEAR; anything smaller is shown as UNCERTAIN, so
   raising sensitivity finds more candidates but never makes them more certain.

   WHY THOSE NUMBERS. White noise measured in 10 ms slices wobbles by well under
   1 dB, so even the most sensitive setting (3 dB) does not fire on steady noise,
   a held note or a clipped hiss. A stick hit in a quiet room rises 20-60 dB; a
   strummed guitar in a busy mix, roughly 6-15 dB -- which is why the default
   (7.5 dB) finds it and the CLEAR bar (10 dB) is honest about the quieter ones.

   HOW IT FITS. Pure: no files, no threads, no project. The analysis job
   (TransientAnalysisJob.h) decodes the recording and calls this on the
   JobQueue; the Timing editor and the agent's `detect_transients` both read the
   one result and the one summary sentence below (Rule 21).
   --------------------------------------------------------------------------- */

#include <juce_audio_basics/juce_audio_basics.h>
#include <functional>
#include <string>
#include <vector>

namespace MusiqueBox {

/** One sudden rise in level, at a moment of the recording FILE. */
struct DetectedTransient {
    double sourceSeconds{0.0}; // where the rise starts, seconds into the file
    double riseDb{0.0};        // how far above the 50 ms before it the level jumped
    bool clear{false};         // riseDb >= kTransientClearRiseDb
};

/** What the detector can honestly say about a stretch of recording. */
enum class TransientVerdict {
    NotRun,     // nobody has asked yet
    Silent,     // nothing above the silence floor: there is nothing to find
    NoneFound,  // there is sound, but no rise big enough at this sensitivity
    Uncertain,  // candidates exist, none of them clear
    Found       // at least one clear transient
};

struct TransientAnalysis {
    TransientVerdict verdict{TransientVerdict::NotRun};
    double sensitivity{0.5};
    double sourceStartSeconds{0.0};
    double sourceEndSeconds{0.0};
    std::vector<DetectedTransient> transients;

    int clearCount() const;
};

inline constexpr double kTransientClearRiseDb = 10.0;
inline constexpr double kTransientSilenceFloorDb = -60.0;

/** The smallest rise counted as a candidate at this sensitivity (0 = least, 1 = most). */
double transientMinimumRiseDb(double sensitivity);

/**
 * Find transients in [startSeconds, endSeconds) of a decoded recording.
 *
 * `buffer` is the whole file (the 50 ms before `startSeconds` is read from it
 * when it exists; before the file begins counts as silence). Every channel is
 * listened to. `isCancelled` is asked every few thousand slices; when it says yes
 * the result comes back with verdict NotRun and no transients. Allocates the
 * result vectors; call from a worker thread.
 */
TransientAnalysis detectTransients(const juce::AudioBuffer<float>& buffer, double sampleRate,
                                   double startSeconds, double endSeconds, double sensitivity,
                                   const std::function<bool()>& isCancelled = {});

/** The one sentence every surface shows for a result (Rule 21). Never says "beat". */
std::string transientSummary(const TransientAnalysis& analysis);

/** Stable short word for the verdict, for JSON: not_run/silent/none_found/uncertain/found. */
const char* transientVerdictLabel(TransientVerdict verdict);

/** JSON round trip, so the agent's job result and the editor read one shape. */
std::string transientAnalysisToJson(const TransientAnalysis& analysis);
bool transientAnalysisFromJson(const std::string& json, TransientAnalysis& out);

} // namespace MusiqueBox
