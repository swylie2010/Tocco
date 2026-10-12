#pragma once
/* ---------------------------------------------------------------------------
   TimingAnalysisJobs.h -- F48 stage 2: the two slow things the Timing editor
   needs, done off the message thread.

   1. TRANSIENT DETECTION ("timing_transients"): decode the take's recording and
      run detectTransients (TransientDetector.h) over the part the region shows.
      The Timing editor's "Detect" button and the agent's `detect_transients`
      tool queue exactly this job, so both see the same result (Rule 21).
   2. WAVEFORM PEAKS ("timing_waveform"): decode the recording once and keep the
      loudest and quietest sample of every 256, so the editor can redraw the
      waveform on every mouse move of a drag without reading millions of samples.

   WHY A MAILBOX INSTEAD OF A CALLBACK. JobQueue delivers `onComplete` on the
   message thread in the app but directly on the worker thread in headless tests
   (JobQueue.cpp, workerLoop). A component touched from a worker thread is a
   crash that only happens in tests -- or only in the app. So the work function
   writes its result into a small locked box shared with the editor, and the
   editor collects it on ITS thread (a timer in the app, a direct call in a test).
   Nothing captures the component (JobQueue.h's lifetime rule).

   Neither job ever changes the project. Detection is a reading, not an edit:
   a person turns a transient into an anchor, the detector never does.
   --------------------------------------------------------------------------- */

#include <engine/JobQueue.h>
#include <engine/TransientDetector.h>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace MusiqueBox {

/** Everything a detection job needs, resolved on the message thread beforehand. */
struct TransientJobInput {
    std::string regionId;
    std::string takeId;
    std::string filePath;      // absolute, already resolved
    double sourceStartSeconds{0.0};
    double sourceEndSeconds{0.0};
    double sensitivity{0.5};
    ProjectJobContext context;
    bool reversed{false}; // analyse the prepared source window, in its timing coordinates
};

/** Where a finished job leaves its result. Lock `mutex` to read or write. */
struct TransientMailbox {
    TransientJobInput input; // immutable request identity, set before queueing
    std::mutex mutex;
    bool finished{false};
    bool ok{false};
    std::string error;
    TransientAnalysis analysis;
};

/** Min/max of every `samplesPerBin` samples, all channels folded together. */
struct WaveformPeaks {
    double sampleRate{0.0};
    int64_t lengthSamples{0};
    int samplesPerBin{256};
    std::vector<float> mins;
    std::vector<float> maxs;
};

struct WaveformMailbox {
    std::mutex mutex;
    bool finished{false};
    bool ok{false};
    std::string error;
    WaveformPeaks peaks;
};

/** Longest recording either job will decode. Past it the job refuses by name
    rather than asking for gigabytes of memory. */
inline constexpr double kTimingAnalysisMaxSeconds = 20.0 * 60.0;

/**
 * Queue transient detection. Returns the job id ("" if the queue refused it).
 * `mailbox` may be null (the agent reads the job record's `result_ref` JSON
 * instead). Either way the JSON is transientAnalysisToJson's.
 */
std::string enqueueTransientAnalysis(const TransientJobInput& input, std::shared_ptr<TransientMailbox> mailbox);

/** Queue waveform peaks for one recording. Returns the job id. */
std::string enqueueTimingWaveform(const std::string& filePath, std::shared_ptr<WaveformMailbox> mailbox);

/** Build peaks from a decoded buffer. Pure; exposed for tests. */
WaveformPeaks buildWaveformPeaks(const juce::AudioBuffer<float>& buffer, double sampleRate, int samplesPerBin = 256);

} // namespace MusiqueBox
