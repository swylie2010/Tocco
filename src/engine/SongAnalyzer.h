/**
 * SongAnalyzer.h — In-DAW MIR Listening & Song Analysis (F43: Tocco Hears A Song)
 *
 * Provides offline, non-blocking analysis of imported audio files into an editable
 * picture: tempo map (BPM & downbeats), key root & mode (Krumhansl-Schmuckler profile
 * matching aligned with F42's measure.py), chord progression, and section markers.
 */
#pragma once

#include <string>
#include <vector>
#include <atomic>
#include <functional>
#include <memory>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>
#include "state/StateModels.h"

namespace MusiqueBox {

class SongAnalyzer {
public:
    /**
     * Performs MIR analysis on an audio buffer.
     * Aligned with F42's measure.py reference algorithm.
     */
    static SongAnalysisData analyzeAudioBuffer(const juce::AudioBuffer<float>& buffer,
                                               double sampleRate,
                                               std::atomic<bool>* cancelToken = nullptr,
                                               std::function<void(float)> progressCb = nullptr,
                                               std::function<bool()> cancelCheck = nullptr);

    /**
     * Reads an audio file from disk and performs full MIR analysis.
     * F53 s3: when there is no analysis, `whyNot` (if given) says why in a sentence.
     */
    static SongAnalysisData analyzeAudioFile(const std::string& filePath,
                                             std::atomic<bool>* cancelToken = nullptr,
                                             std::function<void(float)> progressCb = nullptr,
                                             std::function<bool()> cancelCheck = nullptr,
                                             std::string* whyNot = nullptr);

    // Serialization & JSON conversions
    static juce::var toVar(const SongAnalysisData& data);
    static SongAnalysisData fromVar(const juce::var& v);
    static std::string toJson(const SongAnalysisData& data);
    static SongAnalysisData fromJson(const std::string& jsonString);

    // Key correlation profiles (Krumhansl-Schmuckler, matching F42 measure.py)
    static const double KrumhanslMajorProfile[12];
    static const double KrumhanslMinorProfile[12];
    static const char* KeyNames[12];
};

} // namespace MusiqueBox
