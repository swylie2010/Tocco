/** F78 bounded, offline practice comparison. No audio-thread calls; no recording retention. */
#pragma once
#include <string>
#include <vector>
#include <functional>
namespace MusiqueBox {
/** A performed or independently authored expected onset in seconds.
 * Captured unknown pitch is -1 with confidence zero; expected notes never use -1. */
struct PracticeEvent { int midiNote{60}; double onsetSeconds{0}; double confidence{1}; double cents{0}; };
/** Explicit comparison settings, retained with any optional history entry. */
struct PracticeSettings {
    double timingToleranceSeconds{.08}, inputCompensationSeconds{0};
    double pitchToleranceCents{50}, minConfidence{.8};
};
/** Capture availability is separate from performance quality. */
struct PracticeCapture {
    std::vector<PracticeEvent> events;
    bool deviceAvailable{true}, permissionGranted{true}, signalPresent{true}, polyphonic{false};
    bool cancelled{false};
    bool timedOut{false};
};
/** One event disposition; indices -1 mean that side has no corresponding event. */
struct PracticeEventResult { std::string kind; int expectedIndex{-1}, observedIndex{-1}; double offsetSeconds{0}; };
/** No aggregate correctness percentage is invented for unsupported input. */
struct PracticeFeedback {
    std::string status{"not_assessed"}, reason;
    int matched{0}, early{0}, late{0}, missed{0}, extra{0}, uncertain{0};
    std::vector<PracticeEventResult> details;
};
/** Pure bounded comparison; allocates, and must run outside the audio callback. */
PracticeFeedback comparePractice(const std::vector<PracticeEvent>& expected,
                                const PracticeCapture& capture, const PracticeSettings& settings = {});
/** Offline isolated-note analysis using the shared tuner; max120 seconds,8–96kHz.
 * Sustained20ms quiet separates attacks independently of pitch-window size.
 * No legato/polyphonic inference; up to six100ms windows per segment, two must agree.
 * One fixed15second wall deadline covers the complete call. */
PracticeCapture detectPracticeAudio(const float* samples, int count, double sampleRate,
    const std::function<bool()>& cancelled = {});
}
