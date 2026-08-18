#pragma once
#include <juce_audio_basics/juce_audio_basics.h>
#include <signalsmith-stretch.h>
#include <algorithm>
#include <vector>
#include <atomic>
#include <cmath>
#include <string>

namespace MusiqueBox {

enum class StretchStatus {
    None,
    Ready,
    Pending,
    Failed
};

inline std::string getStretchStatusMessage(StretchStatus status, double currentBpm = 0.0, double originalBpm = 0.0) {
    int targetBpmInt = static_cast<int>(std::round(currentBpm));
    switch (status) {
        case StretchStatus::Ready:
            return "Stretched to " + std::to_string(targetBpmInt) + " BPM";
        case StretchStatus::Pending:
            return "Stretching to " + std::to_string(targetBpmInt) + " BPM… (playing varispeed preview)";
        case StretchStatus::Failed:
            return "Stretch failed (playing varispeed fallback)";
        case StretchStatus::None:
        default:
            return "";
    }
}

class AudioStretcher {
public:
    static inline std::atomic<int> sStretchCallCount{0};

    static void resetCallCount() {
        sStretchCallCount.store(0);
    }

    static int getCallCount() {
        return sStretchCallCount.load();
    }

    static std::shared_ptr<juce::AudioBuffer<float>> stretchBufferForRegion(
        const juce::AudioBuffer<float>& sourceBuf,
        double fileSR,
        double ratio)
    {
        if (sourceBuf.getNumSamples() == 0 || sourceBuf.getNumChannels() == 0) {
            return nullptr;
        }

        // Clamp ratio to sane range [0.25, 4.0] (matching T4 BPM bounds)
        double clampedRatio = std::clamp(ratio, 0.25, 4.0);

        // Short-circuit for 1.0 (or within small epsilon)
        if (std::abs(clampedRatio - 1.0) < 1e-4) {
            return std::make_shared<juce::AudioBuffer<float>>(sourceBuf);
        }

        sStretchCallCount.fetch_add(1);

        int numChans = sourceBuf.getNumChannels();
        int inputSamples = sourceBuf.getNumSamples();
        int outputSamples = static_cast<int>(std::round(inputSamples / clampedRatio));

        if (outputSamples <= 0) {
            return std::make_shared<juce::AudioBuffer<float>>(sourceBuf);
        }

        signalsmith::stretch::SignalsmithStretch<float> stretcher;
        stretcher.presetDefault(numChans, fileSR);

        auto outputBuf = std::make_shared<juce::AudioBuffer<float>>(numChans, outputSamples);
        outputBuf->clear();

        std::vector<const float*> inputPointers(numChans);
        std::vector<float*> outputPointers(numChans);
        for (int c = 0; c < numChans; ++c) {
            inputPointers[c] = sourceBuf.getReadPointer(c);
            outputPointers[c] = outputBuf->getWritePointer(c);
        }

        stretcher.process(inputPointers, inputSamples, outputPointers, outputSamples);
        return outputBuf;
    }
};

} // namespace MusiqueBox

