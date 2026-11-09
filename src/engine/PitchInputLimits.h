/** F62 shared pitch admission. Worker-side, before any audio allocation. */
#pragma once
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>
#include <string>
namespace MusiqueBox {
/** Return the common refusal for unreadable or oversized material; otherwise empty. */
inline std::string pitchInputRefusal(const juce::AudioFormatReader* reader) {
    if (!reader || !std::isfinite(reader->sampleRate) || reader->sampleRate <= 0
        || reader->sampleRate > 96000 || reader->numChannels < 1 || reader->numChannels > 2
        || reader->lengthInSamples <= 0 || reader->lengthInSamples / reader->sampleRate > 120
        || reader->lengthInSamples * reader->numChannels * 4 > 96 * 1024 * 1024)
        return "Pitch supports mono/stereo recordings up to 120 seconds and 96 kHz (96 MiB decoded).";
    return {};
}

/** Hearing H1: the longest take `analyze_pitch` reads. Reading notes streams the take a piece at a
 *  time (PitchTakeJobs.cpp), so the 96 MiB whole-file bound above does not apply to it; tuning still
 *  decodes the whole take and keeps `pitchInputRefusal`. 20 minutes covers any song with room. */
inline constexpr double kPitchAnalysisMaxSeconds = 20 * 60;

/** Return the refusal for a take `analyze_pitch` cannot read; otherwise empty. */
inline std::string pitchAnalysisRefusal(const juce::AudioFormatReader* reader) {
    if (!reader || !std::isfinite(reader->sampleRate) || reader->sampleRate <= 0
        || reader->sampleRate > 96000 || reader->numChannels < 1 || reader->numChannels > 2
        || reader->lengthInSamples <= 0 || reader->lengthInSamples / reader->sampleRate > kPitchAnalysisMaxSeconds)
        return "Reading notes supports mono/stereo recordings up to 20 minutes and 96 kHz.";
    return {};
}
}
