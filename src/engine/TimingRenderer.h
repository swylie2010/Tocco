#pragma once
/* ---------------------------------------------------------------------------
   TimingRenderer.h -- F48 stage 1: turn a timing map's plan into audio.

   INPUT: a whole decoded recording, and the plan buildTimingSegments (TimingMap.h)
   made from a take's anchors -- "these source samples fill these output samples".
   OUTPUT: one buffer at the file's own rate whose sample 0 is the region's first
   sample on the timeline. The engine plays it the way it plays any stretched
   region (AudioEngine::renderRegionSamples, `hasStretched`).

   ONE STRETCHER FOR THE WHOLE TAKE. The pieces between anchors are not
   stretched separately and glued: a phase vocoder restarted at every anchor
   clicks at every anchor. One signalsmith stretcher runs straight through, and
   only the amount of input it is handed per block changes where the plan says.

   IT IS ON TIME. signalsmith's output trails its input by a fixed latency. The
   older whole-region path (AudioStretcher) does not correct that, which is why a
   stretched loop starts ~0.125 s late (F47 stage 2's deliberate red). This path
   uses the library's own alignment -- `outputSeek` primes the stretcher so the
   next output lines up with the start of the input -- and then always feeds the
   stretcher exactly its look-ahead ahead of where the plan says it should be.
   A timing edit exists to put a note where a person asked; a render that lands
   it a tenth of a second late has not done that. The older path is left alone
   on purpose: correcting it moves every stretched region in every song (Rule 22).

   THREADING: pure function of its inputs, allocates, no locks, no JUCE message
   thread. Runs on the JobQueue worker, or inline in an OFFLINE engine.
   --------------------------------------------------------------------------- */

#include <juce_audio_basics/juce_audio_basics.h>
#include <state/TimingMap.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace MusiqueBox {

/** Everything one render needs, captured by value so a job can own it. */
struct TimingRenderRequest {
    std::shared_ptr<const juce::AudioBuffer<float>> source; // the whole decoded recording
    double fileRate{0.0};
    std::vector<TimingSegment> segments;                     // from buildTimingSegments
    double semitones{0.0};                                   // region + project transpose
    std::string cacheKey;
    bool reversed{false}; // reverse within the plan's source edges, then apply its timing
    bool shortWindow{false};
    std::vector<std::pair<double, double>> pitchChanges;
};

/** A finished render, or the reason there is none. Never both. */
struct TimingRenderResult {
    std::shared_ptr<juce::AudioBuffer<float>> buffer;
    std::string error;
    bool cancelled{false};
};

/**
 * Render a timing map.
 *
 * @param isCancelled  polled between blocks; may be empty.
 * @param onProgress   0..1, called between blocks; may be empty.
 * @param deadlineSeconds  wall-clock bound (Rule 23). Expiry fails loudly with
 *                         how far it got, rather than running forever.
 */
TimingRenderResult renderTimingMap(const TimingRenderRequest& request,
                                   const std::function<bool()>& isCancelled = {},
                                   const std::function<void(float)>& onProgress = {},
                                   double deadlineSeconds = 600.0);

} // namespace MusiqueBox
