/**
 * AudioMeasurements.h — Honest Perception & Audio Analysis (F26: The Harness Can Hear)
 *
 * Computes peak/RMS dBFS, silence detection, clipping count, sample & beat duration,
 * monophonic pitch & tonal centre (via PitchAnalyzer & MusicTheory), and spectral
 * centroid/flatness over rendered audio buffers.
 */
#pragma once

#include <string>
#include <vector>
#include <memory>
#include <cmath>
#include <algorithm>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>
#include <atomic>
#include <juce_dsp/juce_dsp.h>
#include "engine/PitchAnalyzer.h"
#include "engine/LoudnessMeter.h"
#include "theory/MusicTheory.h"

namespace MusiqueBox {

/** The pitch confidence below which a tonal-centre reading must not be COMPARED.

    R23 sitting 2, rule 3. Above this floor the detected tonal centre is treated as
    a fact and an expectation about it can pass or fail. Below it, the reading is not
    an opinion Tocco holds strongly enough to contradict anyone with: an expectation
    checked against it is reported as UNKNOWN, never as unmet.

    Why 0.45: it is the value AudioMeasurementCalculator has always used to decide
    `confidenceLow` and `unpitched`, derived from YIN's aperiodicity measure - below
    it the analyser already declines to name a pitch at all and reports "Unpitched".
    The number is not new; what is new is that it is named once here and read from
    here, instead of being a bare literal in the middle of a branch where nobody
    could tell it apart from a tuning constant.

    Raising it makes Tocco admit uncertainty more often. Lowering it makes Tocco
    argue with the user about pitches it cannot really hear. */
inline constexpr float kTonalCentreConfidenceFloor = 0.45f;

/** Which of the four measuring passes a caller wants run.

    R27 sitting 2. `compute` did all four every time, and the pitch pass is by far
    the most expensive: YIN over up to 262,144 samples is 512 frames x ~845 lags x
    ~1,600 multiply-adds. The loop browser was paying for it 129 times, on the
    message thread, to answer a question that never mentions pitch -- about a
    hundred seconds per GUI test and a frozen window at every launch of Tocco.

    This is not a "fast mode" that relaxes a check. Each pass here is the same
    code, over the same samples, producing the same numbers; a caller simply says
    which of them its question needs. A pass that did not run leaves its fields at
    their defaults AND clears the flag beside them, so nothing downstream can
    mistake "not measured" for "measured and found nothing" -- which is the whole
    reason `loudnessMeasured` already exists. */
enum class MeasurementStages : unsigned {
    Level    = 1u << 0,  ///< peak, RMS, clipping, silence, duration. Always run.
    Loudness = 1u << 1,  ///< BS.1770-4 integrated LUFS and true peak.
    Pitch    = 1u << 2,  ///< YIN, the pitch-class histogram, and the tonal centre.
    Spectral = 1u << 3,  ///< FFT spectral centroid and flatness.
    All      = Level | Loudness | Pitch | Spectral
};

inline constexpr MeasurementStages operator|(MeasurementStages a, MeasurementStages b) {
    return static_cast<MeasurementStages>(static_cast<unsigned>(a) | static_cast<unsigned>(b));
}

inline constexpr bool wants(MeasurementStages set, MeasurementStages stage) {
    return (static_cast<unsigned>(set) & static_cast<unsigned>(stage)) != 0u;
}

struct AudioMeasurements {
    float peakDbFS{-120.0f};
    float rmsDbFS{-120.0f};
    bool silent{true};
    uint64_t clippingCount{0};
    int64_t durationSamples{0};
    double durationBeats{0.0};
    double durationSeconds{0.0};

    float pitchHz{0.0f};
    float pitchConfidence{0.0f};
    bool confidenceLow{true};
    bool unpitched{true};
    std::string tonalCentre{"Unpitched"};

    float spectralCentroid{0.0f};
    float spectralFlatness{0.0f}; // 0.0 = pure tone, >0.05 = rich/complex signal

    // R27 sitting 2. The honest flags for the two passes that had none. False
    // means the pass did not run, so `tonalCentre` is "Unpitched" and
    // `spectralFlatness` is 0.0f because nobody looked -- not because the audio
    // says so. Deliberately NOT serialised by toVar/fromVar: they describe this
    // measuring pass, not the audio, and a stored measurement is always one that
    // was taken.
    bool pitchMeasured{false};
    bool spectralMeasured{false};

    // R23 sitting 1: real ITU-R BS.1770-4 loudness. `loudnessMeasured` is the
    // honest flag — when it is false, `integratedLufs` carries no meaning and
    // must not be shown, serialised as a number, or advised from.
    // `loudnessUnmeasuredReason` says why, in words Sowily can read.
    bool loudnessMeasured{false};
    float integratedLufs{0.0f};
    int gatedBlockCount{0};
    std::string loudnessUnmeasuredReason;

    // True peak, 4x oversampled per BS.1770-4 Annex 2. This is a different
    // measurement from `peakDbFS` (sample peak) and is never presented as it.
    bool truePeakMeasured{false};
    float truePeakDbTP{0.0f};
    int truePeakOversampleFactor{0};

    std::string describe(double startBeat = 0.0, double endBeat = 0.0, const std::string& targetName = "mix") const;
    juce::var toVar() const;
    std::string toJsonString() const;
    static AudioMeasurements fromVar(const juce::var& v);
    static AudioMeasurements fromJsonString(const std::string& json);
};

class AudioMeasurementCalculator {
public:
    static AudioMeasurements compute(const juce::AudioBuffer<float>& buffer,
                                      double sampleRate,
                                      double durationBeats = 0.0,
                                      const std::string& tuningKey = "equal_temperament",
                                      std::atomic<bool>* cancelToken = nullptr,
                                      int maxSamplesToProcess = 262144,
                                      MeasurementStages stages = MeasurementStages::All);
};

} // namespace MusiqueBox
