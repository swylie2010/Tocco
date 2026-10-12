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
}
