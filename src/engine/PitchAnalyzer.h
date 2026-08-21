/**
 * PitchAnalyzer.h — Monophonic Pitch Analysis & Note Segmentation (F18: True Pitch)
 *
 * Implements YIN monophonic pitch detection, frame analysis, and note segmentation
 * mapped to project tunings (via MusicTheory.h).
 */
#pragma once

#include <string>
#include <vector>
#include <memory>
#include <cmath>
#include <algorithm>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>
#include <state/StateModels.h>
#include <theory/MusicTheory.h>

namespace MusiqueBox {

struct PitchFrame {
    double timeSec{0.0};
    float f0Hz{0.0f};       // Detected fundamental frequency in Hz (0.0 if unvoiced)
    float confidence{0.0f}; // Periodicity confidence 0.0 - 1.0
};

struct PitchNoteEvent {
    double startSec{0.0};
    double durationSec{0.0};
    double medianF0Hz{0.0};
    int targetPitch{60};       // MIDI pitch number
    double targetF0Hz{440.0};  // Target frequency in Hz based on project tuning
    double offsetCents{0.0};   // Deviation from target frequency in cents
};

struct PitchProfile {
    std::string regionId;
    std::string takeId;
    double sampleRate{44100.0};
    std::vector<PitchFrame> frames;
    std::vector<PitchNoteEvent> noteEvents;

    juce::var toVar() const;
    static PitchProfile fromVar(const juce::var& v);
    std::string toJsonString() const;
    static PitchProfile fromJsonString(const std::string& json);
};

class PitchAnalyzer {
public:
    struct Options {
        int frameSize{2048};
        int hopSize{512};
        float minFrequency{50.0f};   // Lowest detectable f0 (~G1)
        float maxFrequency{1200.0f}; // Highest detectable f0 (~D6)
        float threshold{0.15f};      // YIN difference threshold
        float confidenceFloor{0.65f};// Minimum confidence for voiced frame
    };

    // Analyze mono audio buffer and return PitchProfile
    static PitchProfile analyzeBuffer(const juce::AudioBuffer<float>& buffer,
                                      double sampleRate,
                                      const std::string& regionId,
                                      const std::string& takeId,
                                      const std::string& tuningKey = "equal_temperament",
                                      Options options = Options());

    // Segment pitch frames into note events and map to target tuning
    static std::vector<PitchNoteEvent> segmentNotes(const std::vector<PitchFrame>& frames,
                                                     double sampleRate,
                                                     int hopSize,
                                                     const std::string& tuningKey = "equal_temperament",
                                                     float confidenceFloor = 0.65f);

    // Render pitch-corrected audio buffer from PitchProfile & target strength
    static std::shared_ptr<juce::AudioBuffer<float>> tuneAudioBuffer(
        const juce::AudioBuffer<float>& sourceBuf,
        double sampleRate,
        const PitchProfile& profile,
        float strengthPct = 80.0f,
        const std::string& tuningKey = "equal_temperament",
        float transitionMs = 20.0f);
};

} // namespace MusiqueBox
