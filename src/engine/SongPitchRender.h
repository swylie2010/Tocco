/** Apply time-varying song offsets to an already timed derivative, never source
 * media. A change starts at its output sample with a 5 ms equal-gain transition.
 * Worker/offline only; each changed span uses the established Signalsmith path.
 */
#pragma once
#include <engine/AudioStretcher.h>
#include <engine/MediaAdmission.h>

namespace MusiqueBox {
using SongPitchChanges = std::vector<std::pair<double, double>>;

/** Exact serialized schedule belongs to every derived cache identity. */
inline std::string songPitchIdentity(const SongPitchChanges& changes) {
    std::string result;
    for (const auto& [seconds, amount] : changes)
        result += "|pitch:" + juce::String(seconds, 17).toStdString() + ":" + juce::String(amount, 17).toStdString();
    return result;
}

/** Begin at the preceding output value so returning to zero also has no step. */
inline void blendSongPitchSpan(juce::AudioBuffer<float>& audio, const juce::AudioBuffer<float>* shifted,
                               int begin, int end, double rate, int shiftedOffset = 0) {
    const int fade = std::min(end - begin, std::max(1, static_cast<int>(rate * 0.005)));
    for (int c = 0; c < audio.getNumChannels(); ++c) {
        const float previous = begin > 0 ? audio.getSample(c, begin - 1) : 0;
        auto* target = audio.getWritePointer(c, begin);
        const auto* source = shifted ? shifted->getReadPointer(c, shiftedOffset) : target;
        for (int s = 0; s < end - begin; ++s) {
            const float mix = std::min(1.0f, static_cast<float>(s) / fade);
            target[s] = previous + mix * (source[s] - previous);
        }
    }
}

/** Analysis sees neighboring unmodified audio; only the event-owned span is kept. */
inline std::shared_ptr<juce::AudioBuffer<float>> shiftSongPitchSpan(const juce::AudioBuffer<float>& original,
                                                                  double rate, int begin, int end, double semitones, int padding) {
    juce::AudioBuffer<float> context(original.getNumChannels(), end - begin + 2 * padding);
    context.clear();
    const int first = std::max(0, begin - padding);
    const int last = std::min(original.getNumSamples(), end + padding);
    for (int c = 0; c < original.getNumChannels(); ++c)
        context.copyFrom(c, first - begin + padding, original, c, first, last - first);
    return AudioStretcher::stretchAndTransposeBufferForRegionSegmented(context, rate,
        {{context.getNumSamples(), context.getNumSamples()}}, semitones);
}

/** Include the original copy and two context buffers before allocating them. */
inline bool songPitchMemoryAvailable(const juce::AudioBuffer<float>& audio, double rate) {
    if (!std::isfinite(rate) || rate <= 0 || rate > 1000000 || audio.getNumSamples() > 500000000) return false;
    const uint64_t extraFrames = static_cast<uint64_t>(audio.getNumSamples()) * 3
        + static_cast<uint64_t>(std::ceil(rate * 0.25)) * 4;
    const uint64_t bytes = extraFrames * audio.getNumChannels() * sizeof(float);
    const auto limits = wholeDecodeLimitsNow();
    return !limits.commitAvailable || bytes + limits.commitReserveBytes <= *limits.commitAvailable;
}

/** Return false on a failed derivative; do not report unshifted audio as ready. */
inline bool applySongPitchChanges(std::shared_ptr<juce::AudioBuffer<float>>& audio,
                                  double rate, const SongPitchChanges& changes) {
    if (!audio) return false;
    if (changes.empty()) return true;
    try {
        if (!songPitchMemoryAvailable(*audio, rate)) { audio.reset(); return false; }
        const juce::AudioBuffer<float> original(*audio);
        const int padding = static_cast<int>(std::ceil(rate * 0.25));
        const int total = audio->getNumSamples();
        for (size_t i = 0; i < changes.size(); ++i) {
            const int begin = static_cast<int>(std::clamp(std::round(changes[i].first * rate), 0.0, static_cast<double>(total)));
            const int end = i + 1 < changes.size() ? static_cast<int>(std::clamp(std::round(changes[i + 1].first * rate), 0.0, static_cast<double>(total))) : total;
            if (end <= begin) continue;
            std::shared_ptr<juce::AudioBuffer<float>> shifted;
            if (changes[i].second != 0) {
                shifted = shiftSongPitchSpan(original, rate, begin, end, changes[i].second, padding);
                if (!shifted) { audio.reset(); return false; }
            }
            blendSongPitchSpan(*audio, shifted.get(), begin, end, rate, padding);
        }
        return true;
    } catch (const std::exception&) { audio.reset(); return false; }
}
} // namespace MusiqueBox
