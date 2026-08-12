/**
 * TimeConverter utility providing sample-accurate conversion between
 * musical beats, seconds, and sample indices.
 */
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>

namespace MusiqueBox {

inline double calculateBeatsPerMeasure(int numerator, int denominator) {
    int num = (numerator > 0) ? numerator : 4;
    int den = (denominator > 0) ? denominator : 4;
    return static_cast<double>(num) * (4.0 / static_cast<double>(den));
}

class TimeConverter {
public:
    TimeConverter(double sampleRate = 44100.0, double bpm = 120.0)
        : mSampleRate(44100.0), mBpm(120.0)
    {
        setSampleRate(sampleRate);
        setBpm(bpm);
    }

    void setSampleRate(double rate) {
        // Clamp to positive range to prevent division-by-zero or negative rates
        mSampleRate.store(std::max(1.0, rate), std::memory_order_relaxed);
    }

    void setBpm(double bpm) {
        // Clamp BPM to prevent calculation overflows or halts
        mBpm.store(std::clamp(bpm, 10.0, 999.0), std::memory_order_relaxed);
    }

    double getSampleRate() const { return mSampleRate.load(std::memory_order_relaxed); }
    double getBpm() const { return mBpm.load(std::memory_order_relaxed); }

    double beatsToSeconds(double beats) const {
        // formula: seconds = beats * (60 / BPM)
        return beats * (60.0 / mBpm.load(std::memory_order_relaxed));
    }

    double secondsToBeats(double seconds) const {
        // formula: beats = seconds * (BPM / 60)
        return seconds * (mBpm.load(std::memory_order_relaxed) / 60.0);
    }

    int64_t beatsToSamples(double beats) const {
        // Convert to seconds first, then scale by sample rate
        return static_cast<int64_t>(beatsToSeconds(beats) * mSampleRate.load(std::memory_order_relaxed));
    }

    double samplesToBeats(int64_t samples) const {
        // Convert to seconds first, then scale to beats
        double seconds = static_cast<double>(samples) / mSampleRate.load(std::memory_order_relaxed);
        return secondsToBeats(seconds);
    }

    int64_t secondsToSamples(double seconds) const {
        return static_cast<int64_t>(seconds * mSampleRate.load(std::memory_order_relaxed));
    }

    double samplesToSeconds(int64_t samples) const {
        return static_cast<double>(samples) / mSampleRate.load(std::memory_order_relaxed);
    }

private:
    std::atomic<double> mSampleRate;
    std::atomic<double> mBpm;
};

} // namespace MusiqueBox
