/**
 * LoudnessMeter.h — ITU-R BS.1770-4 loudness and true peak (R23 sitting 1)
 *
 * Why this file exists: until R23, Tocco had no LUFS. `SongCard.cpp` produced a
 * "LUFS" figure by adding 0.5 dB to an unweighted RMS reading, and emitted
 * mastering advice from it. K-weighting is a pair of filters applied to the
 * signal; its effect on a given piece of music is not a constant and cannot be
 * one. This file implements the actual definition so that every loudness number
 * Tocco shows is a number Tocco measured.
 *
 * Two measurements live here, and they are not interchangeable:
 *
 *   - INTEGRATED loudness (LUFS), gated per BS.1770-4. Offline, over a whole
 *     rendered buffer. This is the number a streaming service compares against
 *     -14 LUFS, and the only one mastering advice may be derived from.
 *   - SHORT-TERM loudness (LUFS-S), a 3-second sliding window with no gating.
 *     Real-time safe, for the moving readout on the mixer's master strip.
 *
 * A short-term reading is not an integrated reading and this file never lets one
 * be labelled as the other.
 */
#pragma once

#include "engine/MeasurementMethods.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <string>
#include <vector>
#include <juce_audio_basics/juce_audio_basics.h>

namespace MusiqueBox {

/**
 * One second-order section, transposed direct form II, in double precision.
 *
 * Double precision is not a luxury here: the RLB high-pass has its poles at
 * roughly 38 Hz, which at 44.1 kHz sits them very close to the unit circle
 * (a2 = 0.990...). In float, the rounding of those coefficients moves the pole
 * enough to bias the measurement.
 */
struct Biquad {
    double b0{1.0}, b1{0.0}, b2{0.0};
    double a1{0.0}, a2{0.0};
    double z1{0.0}, z2{0.0};

    void reset() noexcept { z1 = 0.0; z2 = 0.0; }

    double process(double x) noexcept {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

/**
 * The two-stage K-weighting filter of BS.1770-4: a high-frequency shelving
 * filter modelling the acoustic effect of a head, followed by the RLB
 * high-pass.
 *
 * The standard publishes its coefficients only at 48 kHz. Rather than ship that
 * one table and silently mis-measure at every other rate, both stages are
 * derived from the analog prototype parameters at whatever rate is in use. At
 * 48 kHz that derivation reproduces the published table to fourteen decimal
 * places, which is the check `test_r23_sitting1_loudness_is_measured.cpp` makes.
 */
class KWeighting {
public:
    /// Analog prototype constants. These are the values that regenerate the
    /// standard's own 48 kHz table exactly; they are not tuning knobs.
    static constexpr double kShelfF0 = 1681.974450955533;
    static constexpr double kShelfGainDb = 3.999843853973347;
    static constexpr double kShelfQ = 0.7071752369554196;
    static constexpr double kHighPassF0 = 38.13547087602444;
    static constexpr double kHighPassQ = 0.5003270373238773;

    explicit KWeighting(double sampleRate) noexcept;

    void reset() noexcept;

    double process(double x) noexcept { return mHighPass.process(mShelf.process(x)); }

    static Biquad makeShelf(double sampleRate) noexcept;
    static Biquad makeHighPass(double sampleRate) noexcept;

private:
    Biquad mShelf;
    Biquad mHighPass;
};

/**
 * What a completed offline measurement found.
 *
 * `measured` is the honest flag: when it is false the loudness fields carry no
 * meaning and must not be shown, advised from, or serialised as numbers. A
 * measurement that could not be made is a state, never a plausible default.
 */
struct LoudnessResult {
    bool measured{false};
    double integratedLufs{0.0};
    int gatedBlockCount{0};

    bool truePeakMeasured{false};
    double truePeakDbTP{0.0};
    int oversampleFactor{0};

    /// Why no measurement, when `measured` is false. Empty when it succeeded.
    std::string unmeasuredReason;
};

/**
 * Offline BS.1770-4 measurement over a rendered buffer.
 */
class LoudnessMeter {
public:
    /// The standard's constants, named rather than sprinkled through the code.
    static constexpr double kOffsetDb = -0.691;          ///< BS.1770-4 eq. (2)
    static constexpr double kAbsoluteGateLkfs = -70.0;   ///< absolute gate
    static constexpr double kRelativeGateLu = -10.0;     ///< relative gate, below the ungated level
    static constexpr double kBlockSeconds = 0.400;       ///< gating block length
    static constexpr int kBlockOverlapSteps = 4;         ///< 75% overlap => a 100 ms hop
    static constexpr int kOversampleFactor = 4;          ///< BS.1770-4 Annex 2 minimum
    static constexpr int kTruePeakPhaseTaps = 12;

    /// Method strings. One definition, so the C++ and Python sides cannot drift
    /// apart into two labels for the same computation (R23 sitting 2 rule 5).
    // R23 s2 rule 5: the label comes from assets/measurement_methods.json via the
    // generated header, not from a literal here. Two implementations that each name
    // their own method drift; these two now cannot.
    static const char* integratedMethodLabel() noexcept { return MeasurementMethods::kLoudnessBs1770GatedLabel; }
    static const char* truePeakMethodLabel() noexcept { return MeasurementMethods::kTruePeakOversampled4xLabel; }
    static const char* shortTermMethodLabel() noexcept { return "ITU-R BS.1770-4 K-weighted 3 s short-term, ungated"; }

    /**
     * Measure integrated loudness and true peak over a whole buffer.
     *
     * @param cancelToken  optional; when it goes true the result comes back
     *                     unmeasured with a reason, never half-measured.
     */
    static LoudnessResult measure(const juce::AudioBuffer<float>& buffer,
                                  double sampleRate,
                                  std::atomic<bool>* cancelToken = nullptr);

    /// Per-channel weighting G_i. Left/right/centre are 1.0; the surround
    /// channels are 1.41. Tocco is stereo today, so this only ever returns 1.0,
    /// but the standard's rule is written down rather than assumed.
    static double channelWeight(int channelIndex, int numChannels) noexcept;

    /// 4x oversampled inter-sample peak, in dBTP. Returns -infinity for silence.
    static double truePeakDbTP(const juce::AudioBuffer<float>& buffer,
                               std::atomic<bool>* cancelToken = nullptr);

    /// The polyphase interpolation filter of BS.1770-4 Annex 2, phase-major.
    static const std::array<std::array<double, kTruePeakPhaseTaps>, kOversampleFactor>& truePeakPhases() noexcept;
};

/**
 * Sliding 3-second short-term loudness, safe to run on the audio thread.
 *
 * Real-time constraints (CONVENTIONS.md §1): every buffer this class owns is
 * sized in `prepare()` on the message thread and never resized afterwards.
 * `processBlock()` allocates nothing, locks nothing and performs no I/O; it
 * publishes through one relaxed atomic, which the GUI timer reads.
 */
class ShortTermLoudnessMeter {
public:
    static constexpr double kWindowSeconds = 3.0;
    static constexpr double kSubBlockSeconds = 0.100;
    static constexpr std::size_t kMaxChannels = 2;
    static constexpr std::size_t kRingSize =
        static_cast<std::size_t>(kWindowSeconds / kSubBlockSeconds); // 30 sub-blocks

    /// Message thread only. Sets filter coefficients and clears history.
    void prepare(double sampleRate);

    /// Audio thread. Allocation-free.
    void processBlock(const juce::AudioBuffer<float>& buffer, int numSamples) noexcept;

    /// Message thread. Returns false when nothing has been measured yet, in
    /// which case the caller must say so rather than print a number.
    bool getShortTermLufs(float& outLufs) const noexcept;

    /// Message thread. Forgets the measurement so the readout returns to
    /// "not measured" rather than freezing on a stale figure.
    void reset() noexcept;

private:
    std::array<KWeighting, kMaxChannels> mFilters{KWeighting{48000.0}, KWeighting{48000.0}};
    std::array<double, kRingSize> mRing{};
    std::size_t mRingWrite{0};
    std::size_t mRingFilled{0};
    double mSubBlockSumSquares{0.0};
    int mSubBlockSamples{0};
    int mSubBlockLength{4800};
    int mChannelsPrepared{0};
    double mSampleRate{48000.0};

    std::atomic<float> mShortTermLufs{0.0f};
    std::atomic<bool> mHasMeasurement{false};
};

} // namespace MusiqueBox
