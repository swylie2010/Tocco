#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>
#include <string>
#include <vector>
#include <map>
#include <functional>
#include <state/StateModels.h>

namespace MusiqueBox {

struct StemSeparationResult {
    bool success{false};
    std::string refusalReason;
    float confidence{0.0f};
    // Isolation estimate for each frequency band, derived from that band's
    // correlation with the remainder of the mix. This is about the result,
    // unlike the old spectral-flatness number which measured only the input.
    std::map<std::string, float> perStemConfidence;
    
    // 4 stem audio buffers: "vocals", "drums", "bass", "other" -- filled ONLY by
    // separateAudioBuffer. The file split (F53 s4, Q10) streams its bands to disk and
    // leaves this empty: the result is copied into jobs and commands, and four
    // whole-song buffers riding along cost ~460 MB per 5-minute take.
    std::map<std::string, juce::AudioBuffer<float>> stems;
    
    // Generated stem audio files (if saved to disk)
    std::map<std::string, juce::File> stemFiles;

    bool usedBandSplit{true};
    bool qualityAvailable{false};
    std::string method{"frequency_band_split"};
    std::string displayLabel{"Frequency-band split (not source separation)"};
    std::string modelName;
    std::string modelVersion;
    std::string license;
    std::string qualityBasis;
    std::string fallbackReason;
    bool observedHandshake{false};
    bool observedProgress{false};
    bool observedTerminalResult{false};
};

struct SeparationQualityReport {
    float sourceCorrelation{0.0f};
    float crossLeakage{1.0f};
    float score{0.0f};
};

// Narrow injection points used by the repair acceptance tests. Production
// callers leave these empty; they make writer failure and mid-publish
// cancellation deterministic without changing the filesystem globally.
struct StemSeparationWriteHooks {
    std::function<bool(const std::string& stemName, size_t stemIndex)> allowWrite;
    std::function<void(const std::string& stemName, size_t stemIndex)> afterWrite;
};

class StemSeparator {
public:
    // Confirms the built-in band splitter is registered. It does not claim an
    // external separator process was launched.
    static std::string validateBandSplitRegistration();
    static std::string validateServiceSocket() { return validateBandSplitRegistration(); }

    // Separates input buffer into 4 stems (vocals, drums, bass, other)
    static StemSeparationResult separateAudioBuffer(const juce::AudioBuffer<float>& inputBuffer,
                                                     double sampleRate,
                                                     std::function<bool()> isCancelled = {});

    // Separates audio file and writes stems to output directory
    static StemSeparationResult separateAudioFile(const juce::File& inputFile,
                                                   const juce::File& outputDir,
                                                   double sampleRate = 44100.0,
                                                   std::function<bool()> isCancelled = {},
                                                   StemSeparationWriteHooks writeHooks = {});

    // Runs the registered heavyweight guest. Only an explicit runtime/model
    // unavailability result may degrade to the built-in band split; a missing
    // executable, crash, timeout, or malformed result remains a named refusal.
    static StemSeparationResult separateAudioFileViaService(
        ProjectState& project,
        const juce::File& inputFile,
        const juce::File& outputDir,
        std::function<bool()> isCancelled = {},
        std::function<void(float)> reportProgress = {});

    static std::string resultLabel(bool usedBandSplit, const std::string& modelName = {});

    // Calculates Pearson correlation between two float signal arrays
    static float calculateCorrelation(const float* signalA, const float* signalB, int numSamples);
    static float calculateBufferCorrelation(const juce::AudioBuffer<float>& bufA,
                                             const juce::AudioBuffer<float>& bufB);
    // Fixture-derived score: reward correlation with the isolated truth and
    // subtract the strongest correlation with any known interfering source.
    // Returning the unchanged mix therefore cannot earn a good score.
    static SeparationQualityReport measureKnownSourceQuality(
        const juce::AudioBuffer<float>& estimate,
        const juce::AudioBuffer<float>& isolatedTruth,
        const std::vector<juce::AudioBuffer<float>>& interferingSources);
};

} // namespace MusiqueBox
