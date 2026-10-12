/**
 * LoudnessMeter.cpp — ITU-R BS.1770-4 loudness and true peak (R23 sitting 1)
 */
#include "engine/LoudnessMeter.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace MusiqueBox {

namespace {

constexpr double kPi = 3.14159265358979323846;

/// Below this the signal is treated as digital silence and no dB value is
/// invented for it. 1e-12 in power terms is about -120 dB, the floor the rest
/// of the measurement layer already uses.
constexpr double kSilenceFloor = 1e-12;

} // namespace

// ---------------------------------------------------------------------------
// K-weighting
// ---------------------------------------------------------------------------

Biquad KWeighting::makeShelf(double sampleRate) noexcept {
    // RBJ high-shelf, in the arrangement that reproduces BS.1770-4's table.
    const double K = std::tan(kPi * kShelfF0 / sampleRate);
    const double Vh = std::pow(10.0, kShelfGainDb / 20.0);
    const double Vb = std::pow(Vh, 0.4996667741545416);
    const double a0 = 1.0 + K / kShelfQ + K * K;

    Biquad b;
    b.b0 = (Vh + Vb * K / kShelfQ + K * K) / a0;
    b.b1 = 2.0 * (K * K - Vh) / a0;
    b.b2 = (Vh - Vb * K / kShelfQ + K * K) / a0;
    b.a1 = 2.0 * (K * K - 1.0) / a0;
    b.a2 = (1.0 - K / kShelfQ + K * K) / a0;
    return b;
}

Biquad KWeighting::makeHighPass(double sampleRate) noexcept {
    // The RLB high-pass. Its numerator is exactly (1, -2, 1) — unnormalised —
    // which is what the standard's table shows.
    const double K = std::tan(kPi * kHighPassF0 / sampleRate);
    const double a0 = 1.0 + K / kHighPassQ + K * K;

    Biquad b;
    b.b0 = 1.0;
    b.b1 = -2.0;
    b.b2 = 1.0;
    b.a1 = 2.0 * (K * K - 1.0) / a0;
    b.a2 = (1.0 - K / kHighPassQ + K * K) / a0;
    return b;
}

KWeighting::KWeighting(double sampleRate) noexcept
    : mShelf(makeShelf(sampleRate > 0.0 ? sampleRate : 48000.0)),
      mHighPass(makeHighPass(sampleRate > 0.0 ? sampleRate : 48000.0)) {}

void KWeighting::reset() noexcept {
    mShelf.reset();
    mHighPass.reset();
}

// ---------------------------------------------------------------------------
// True peak — BS.1770-4 Annex 2
// ---------------------------------------------------------------------------

const std::array<std::array<double, LoudnessMeter::kTruePeakPhaseTaps>,
                 LoudnessMeter::kOversampleFactor>&
LoudnessMeter::truePeakPhases() noexcept {
    // Attachment 1 to Annex 2: the 4-phase, 12-tap-per-phase interpolation
    // filter. Phases 2 and 3 are the reversals of phases 1 and 0 — that
    // symmetry is asserted in the unit test, because a mistyped coefficient
    // would otherwise be invisible.
    static const std::array<std::array<double, kTruePeakPhaseTaps>, kOversampleFactor> phases = {{
        {{ 0.0017089843750,  0.0109863281250, -0.0196533203125,  0.0332031250000,
          -0.0594482421875,  0.1373291015625,  0.9721679687500, -0.1022949218750,
           0.0476074218750, -0.0266113281250,  0.0148925781250, -0.0083007812500 }},
        {{-0.0291748046875,  0.0292968750000, -0.0517578125000,  0.0891113281250,
          -0.1665039062500,  0.4650878906250,  0.7797851562500, -0.2003173828125,
           0.1015625000000, -0.0582275390625,  0.0330810546875, -0.0189208984375 }},
        {{-0.0189208984375,  0.0330810546875, -0.0582275390625,  0.1015625000000,
          -0.2003173828125,  0.7797851562500,  0.4650878906250, -0.1665039062500,
           0.0891113281250, -0.0517578125000,  0.0292968750000, -0.0291748046875 }},
        {{-0.0083007812500,  0.0148925781250, -0.0266113281250,  0.0476074218750,
          -0.1022949218750,  0.9721679687500,  0.1373291015625, -0.0594482421875,
           0.0332031250000, -0.0196533203125,  0.0109863281250,  0.0017089843750 }}
    }};
    return phases;
}

double LoudnessMeter::truePeakDbTP(const juce::AudioBuffer<float>& buffer,
                                   std::atomic<bool>* cancelToken) {
    const int numChannels = buffer.getNumChannels();
    const int numSamples = buffer.getNumSamples();
    if (numChannels <= 0 || numSamples <= 0) {
        return -std::numeric_limits<double>::infinity();
    }

    const auto& phases = truePeakPhases();

    // Every interpolated sample obeys |y| <= (max |x| in the 12-sample window)
    // * (largest phase L1 norm). So a stretch of audio whose sample peak is
    // small enough cannot possibly contain the true peak, and can be skipped
    // outright. This is exact pruning, not sampling: the answer is identical to
    // filtering every sample, which matters because a true peak measured over
    // part of the signal is not a true peak. Without it a three-minute render
    // costs 48 multiplies a sample in a Debug build, which is slow enough that
    // the honest measurement would get quietly capped instead.
    double l1Max = 0.0;
    for (int p = 0; p < kOversampleFactor; ++p) {
        double l1 = 0.0;
        for (int k = 0; k < kTruePeakPhaseTaps; ++k) {
            l1 += std::abs(phases[static_cast<std::size_t>(p)][static_cast<std::size_t>(k)]);
        }
        l1Max = std::max(l1Max, l1);
    }

    constexpr int kChunk = 4096;
    double maxAbs = 0.0;

    for (int ch = 0; ch < numChannels; ++ch) {
        const float* data = buffer.getReadPointer(ch);

        for (int chunkStart = 0; chunkStart < numSamples; chunkStart += kChunk) {
            if (cancelToken && cancelToken->load()) {
                return -std::numeric_limits<double>::infinity();
            }
            const int chunkEnd = std::min(numSamples, chunkStart + kChunk);

            // Include the taps that reach back before the chunk, so the bound
            // covers every window the chunk's outputs actually read.
            const int lookback = std::max(0, chunkStart - (kTruePeakPhaseTaps - 1));
            double chunkMax = 0.0;
            for (int n = lookback; n < chunkEnd; ++n) {
                chunkMax = std::max(chunkMax, std::abs(static_cast<double>(data[n])));
            }
            if (chunkMax * l1Max <= maxAbs) {
                continue;
            }

            // A circular window of the last kTruePeakPhaseTaps inputs, newest
            // first, so no per-sample shuffling is needed.
            std::array<double, kTruePeakPhaseTaps> history{};
            history.fill(0.0);
            std::size_t newest = 0;
            for (int n = lookback; n < chunkStart; ++n) {
                newest = (newest + kTruePeakPhaseTaps - 1) % kTruePeakPhaseTaps;
                history[newest] = static_cast<double>(data[n]);
            }

            for (int n = chunkStart; n < chunkEnd; ++n) {
                newest = (newest + kTruePeakPhaseTaps - 1) % kTruePeakPhaseTaps;
                history[newest] = static_cast<double>(data[n]);

                for (int p = 0; p < kOversampleFactor; ++p) {
                    double acc = 0.0;
                    for (int k = 0; k < kTruePeakPhaseTaps; ++k) {
                        acc += phases[static_cast<std::size_t>(p)][static_cast<std::size_t>(k)]
                             * history[(newest + static_cast<std::size_t>(k)) % kTruePeakPhaseTaps];
                    }
                    maxAbs = std::max(maxAbs, std::abs(acc));
                }
            }
        }
    }

    if (maxAbs <= kSilenceFloor) {
        return -std::numeric_limits<double>::infinity();
    }
    return 20.0 * std::log10(maxAbs);
}

// ---------------------------------------------------------------------------
// Integrated loudness — BS.1770-4 clauses 2 and 3
// ---------------------------------------------------------------------------

double LoudnessMeter::channelWeight(int channelIndex, int numChannels) noexcept {
    // G = 1.0 for left, right and centre; 1.41 for the two surround channels.
    // Anything Tocco produces today is mono or stereo, so this is 1.0 in
    // practice; the rule is written out rather than assumed so that a future
    // surround render is weighted correctly instead of quietly wrongly.
    if (numChannels >= 5 && (channelIndex == 3 || channelIndex == 4)) {
        return 1.41;
    }
    return 1.0;
}

LoudnessResult LoudnessMeter::measure(const juce::AudioBuffer<float>& buffer,
                                      double sampleRate,
                                      std::atomic<bool>* cancelToken) {
    LoudnessResult result;

    const int numChannels = buffer.getNumChannels();
    const int numSamples = buffer.getNumSamples();

    if (numChannels <= 0 || numSamples <= 0) {
        result.unmeasuredReason = "no audio was rendered";
        return result;
    }
    if (sampleRate <= 0.0) {
        result.unmeasuredReason = "sample rate is unknown";
        return result;
    }

    // True peak first, and unconditionally. It is a per-sample maximum, so it
    // is defined for ANY length of audio — unlike integrated loudness, which
    // needs at least one 400 ms gating block. Measuring it here means a buffer
    // too short to gate still reports the peak it genuinely has, instead of
    // dropping both numbers because only one of them was unavailable.
    result.truePeakDbTP = truePeakDbTP(buffer, cancelToken);
    result.truePeakMeasured = std::isfinite(result.truePeakDbTP);
    result.oversampleFactor = kOversampleFactor;

    const int blockLength = static_cast<int>(std::lround(kBlockSeconds * sampleRate));
    const int hop = blockLength / kBlockOverlapSteps;
    if (blockLength <= 0 || hop <= 0) {
        result.unmeasuredReason = "sample rate is too low to form a 400 ms block";
        return result;
    }
    if (numSamples < blockLength) {
        // BS.1770-4 integrated loudness is undefined for programme shorter than
        // one gating block. Saying so is the honest answer; inventing a figure
        // from a partial block is exactly what this milestone exists to remove.
        result.unmeasuredReason = "audio is shorter than one 400 ms gating block";
        return result;
    }

    // Stage 1: one streaming pass per channel, accumulating the mean square of
    // each 100 ms sub-block.
    //
    // A 400 ms gating block at a 100 ms hop is exactly four consecutive
    // sub-blocks, and since the sub-blocks are equal length, the mean over the
    // block is the mean of their four means. So keeping per-sub-block means is
    // not an approximation — it gives the same numbers as filtering into a
    // full-length buffer and re-summing each window.
    //
    // It is also the difference between a measurement that costs something and
    // one that costs too much. The first version of this function held the
    // whole K-weighted signal (a std::vector<double> per channel: 128 MB for a
    // three-minute stereo render) and re-read every sample four times, once per
    // overlapping window. That made AudioMeasurementCalculator::compute() slow
    // enough to push the [routing] tests from seconds to 286 s.
    const int subBlockLength = blockLength / kBlockOverlapSteps; // 100 ms
    const int numSubBlocks = numSamples / subBlockLength;
    if (numSubBlocks < kBlockOverlapSteps) {
        result.unmeasuredReason = "audio is shorter than one 400 ms gating block";
        return result;
    }

    // meanSquare[channel][subBlock] -- one double per 100 ms, not per sample.
    std::vector<std::vector<double>> subBlockMeanSquare(
        static_cast<std::size_t>(numChannels),
        std::vector<double>(static_cast<std::size_t>(numSubBlocks), 0.0));

    for (int ch = 0; ch < numChannels; ++ch) {
        if (cancelToken && cancelToken->load()) {
            result.unmeasuredReason = "measurement was cancelled";
            return result;
        }
        KWeighting filter(sampleRate);
        const float* data = buffer.getReadPointer(ch);
        std::vector<double>& out = subBlockMeanSquare[static_cast<std::size_t>(ch)];

        int n = 0;
        for (int sb = 0; sb < numSubBlocks; ++sb) {
            double sumSquares = 0.0;
            for (int i = 0; i < subBlockLength; ++i, ++n) {
                const double v = filter.process(static_cast<double>(data[n]));
                sumSquares += v * v;
            }
            out[static_cast<std::size_t>(sb)] = sumSquares / static_cast<double>(subBlockLength);
        }
    }

    // Stage 2: the loudness of every 400 ms block, at a 100 ms hop.
    const int numBlocks = numSubBlocks - kBlockOverlapSteps + 1;
    std::vector<double> blockPower;   // sum over channels of G_i * z_i
    std::vector<double> blockLoudness;
    blockPower.reserve(static_cast<std::size_t>(numBlocks));
    blockLoudness.reserve(static_cast<std::size_t>(numBlocks));

    for (int b = 0; b < numBlocks; ++b) {
        double power = 0.0;
        for (int ch = 0; ch < numChannels; ++ch) {
            const std::vector<double>& out = subBlockMeanSquare[static_cast<std::size_t>(ch)];
            double meanSquare = 0.0;
            for (int k = 0; k < kBlockOverlapSteps; ++k) {
                meanSquare += out[static_cast<std::size_t>(b + k)];
            }
            meanSquare /= static_cast<double>(kBlockOverlapSteps);
            power += channelWeight(ch, numChannels) * meanSquare;
        }
        blockPower.push_back(power);
        blockLoudness.push_back(power > kSilenceFloor
                                    ? kOffsetDb + 10.0 * std::log10(power)
                                    : -std::numeric_limits<double>::infinity());
    }

    // Stage 3: the absolute gate at -70 LKFS.
    double absoluteGatedSum = 0.0;
    int absoluteGatedCount = 0;
    for (std::size_t i = 0; i < blockPower.size(); ++i) {
        if (blockLoudness[i] > kAbsoluteGateLkfs) {
            absoluteGatedSum += blockPower[i];
            ++absoluteGatedCount;
        }
    }
    if (absoluteGatedCount == 0) {
        result.unmeasuredReason = "every block fell below the -70 LKFS absolute gate (the audio is silent)";
        return result;
    }

    // Stage 4: the relative gate, 10 LU below the absolute-gated level.
    const double absoluteGatedPower = absoluteGatedSum / static_cast<double>(absoluteGatedCount);
    const double relativeThreshold = kOffsetDb + 10.0 * std::log10(absoluteGatedPower) + kRelativeGateLu;

    double gatedSum = 0.0;
    int gatedCount = 0;
    for (std::size_t i = 0; i < blockPower.size(); ++i) {
        if (blockLoudness[i] > kAbsoluteGateLkfs && blockLoudness[i] > relativeThreshold) {
            gatedSum += blockPower[i];
            ++gatedCount;
        }
    }
    if (gatedCount == 0) {
        result.unmeasuredReason = "no block survived the relative gate";
        return result;
    }

    const double gatedPower = gatedSum / static_cast<double>(gatedCount);
    result.integratedLufs = kOffsetDb + 10.0 * std::log10(gatedPower);
    result.gatedBlockCount = gatedCount;
    result.measured = true;
    return result;
}

// ---------------------------------------------------------------------------
// Short-term loudness — the live readout
// ---------------------------------------------------------------------------

void ShortTermLoudnessMeter::prepare(double sampleRate) {
    mSampleRate = (sampleRate > 0.0) ? sampleRate : 48000.0;
    mSubBlockLength = std::max(1, static_cast<int>(std::lround(kSubBlockSeconds * mSampleRate)));
    for (std::size_t ch = 0; ch < kMaxChannels; ++ch) {
        mFilters[ch] = KWeighting(mSampleRate);
    }
    reset();
}

void ShortTermLoudnessMeter::reset() noexcept {
    mRing.fill(0.0);
    mRingWrite = 0;
    mRingFilled = 0;
    mSubBlockSumSquares = 0.0;
    mSubBlockSamples = 0;
    for (std::size_t ch = 0; ch < kMaxChannels; ++ch) {
        mFilters[ch].reset();
    }
    mHasMeasurement.store(false, std::memory_order_relaxed);
    mShortTermLufs.store(0.0f, std::memory_order_relaxed);
}

void ShortTermLoudnessMeter::processBlock(const juce::AudioBuffer<float>& buffer, int numSamples) noexcept {
    // Audio thread. No allocation, no locks, no I/O (CONVENTIONS.md §1).
    const int numChannels = std::min(buffer.getNumChannels(), static_cast<int>(kMaxChannels));
    if (numChannels <= 0 || numSamples <= 0) {
        return;
    }
    const int available = std::min(numSamples, buffer.getNumSamples());

    for (int n = 0; n < available; ++n) {
        double power = 0.0;
        for (int ch = 0; ch < numChannels; ++ch) {
            const double v = mFilters[static_cast<std::size_t>(ch)]
                                 .process(static_cast<double>(buffer.getReadPointer(ch)[n]));
            // Channel weight is 1.0 for the stereo master; see
            // LoudnessMeter::channelWeight for the general rule.
            power += v * v;
        }
        mSubBlockSumSquares += power;

        if (++mSubBlockSamples >= mSubBlockLength) {
            mRing[mRingWrite] = mSubBlockSumSquares / static_cast<double>(mSubBlockLength);
            mRingWrite = (mRingWrite + 1) % kRingSize;
            if (mRingFilled < kRingSize) {
                ++mRingFilled;
            }
            mSubBlockSumSquares = 0.0;
            mSubBlockSamples = 0;

            double windowSum = 0.0;
            for (std::size_t i = 0; i < mRingFilled; ++i) {
                windowSum += mRing[i];
            }
            const double meanPower = windowSum / static_cast<double>(mRingFilled);
            if (meanPower > kSilenceFloor) {
                mShortTermLufs.store(
                    static_cast<float>(LoudnessMeter::kOffsetDb + 10.0 * std::log10(meanPower)),
                    std::memory_order_relaxed);
            } else {
                mShortTermLufs.store(-120.0f, std::memory_order_relaxed);
            }
            mHasMeasurement.store(true, std::memory_order_relaxed);
        }
    }
}

bool ShortTermLoudnessMeter::getShortTermLufs(float& outLufs) const noexcept {
    if (!mHasMeasurement.load(std::memory_order_relaxed)) {
        return false;
    }
    outLufs = mShortTermLufs.load(std::memory_order_relaxed);
    return true;
}

} // namespace MusiqueBox
