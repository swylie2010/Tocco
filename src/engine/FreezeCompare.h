/**
 * FreezeCompare.h -- F68 s3: hear (and measure) a frozen track against itself live.
 * =============================================================================
 * WHY. Freezing replaces a track's instrument and effects with a recording of
 * them. The promise is that nothing audible changes. This renders the SAME bars
 * of the track twice, alone and through its own fader stage -- once as it plays
 * now (frozen audio) and once with the freeze lifted (instrument + effects live) --
 * and reports the largest sample difference in dB. Either version can be heard
 * through PreviewOwner, one at a time, so the ear can check what the number says.
 *
 * Neither render touches the song: both work on copies. Bounded: at most 64 beats.
 * NOT for the message thread: on the simplest track it took 0.148 s for 32 beats and
 * 0.214 s for 64 (F68 review 1), so both the window and the agent run it as a job.
 */
#pragma once

#include "OfflineRenderService.h"

#include <cmath>
#include <memory>

namespace MusiqueBox {

struct FreezeComparison {
    bool ok{false};
    std::string error;
    std::shared_ptr<juce::AudioBuffer<float>> frozen;
    std::shared_ptr<juce::AudioBuffer<float>> live;
    float largestDifferenceDb{-200.0f};   // 20 log10 max |frozen - live|, dBFS
    float peakDb{-200.0f};                // the louder render's peak, for scale
};

namespace freeze_compare {

inline Track* trackIn(ProjectState& song, const std::string& id) {
    for (auto& t : song.tracks) if (t.id == id) return &t;
    return nullptr;
}

inline std::shared_ptr<juce::AudioBuffer<float>> renderAlone(const ProjectState& song, const std::string& trackId,
                                                             double start, double end, std::string& error) {
    OfflineRenderParams params;
    params.startBeat = start;
    params.endBeat = end;
    params.targetTrackOrBusId = trackId;   // every other track muted
    params.includeMasterChain = false;     // the track itself, not the master's effects
    auto result = OfflineRenderService::renderToBuffer(song, params);
    if (!result.success) { error = result.errorMessage; return nullptr; }
    return std::make_shared<juce::AudioBuffer<float>>(std::move(result.buffer));
}

inline float largestDifference(const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b) {
    float worst = 0.0f;
    const int n = std::min(a.getNumSamples(), b.getNumSamples());
    for (int c = 0; c < std::min(a.getNumChannels(), b.getNumChannels()); ++c)
        for (int s = 0; s < n; ++s) worst = std::max(worst, std::abs(a.getSample(c, s) - b.getSample(c, s)));
    return worst;
}

} // namespace freeze_compare

/** Renders [startBeat, startBeat + beats) of a frozen track both ways. The song is not changed. */
inline FreezeComparison compareFreeze(const ProjectState& project, const std::string& trackId,
                                      double startBeat, double beats = 32.0) {
    FreezeComparison out;
    ProjectState liveSong = project;
    auto* track = freeze_compare::trackIn(liveSong, trackId);
    if (track == nullptr || !track->isFrozen) { out.error = "Only a frozen track can be compared with itself live."; return out; }
    if (!std::isfinite(startBeat) || startBeat < 0.0 || !(beats > 0.0) || beats > 64.0) {
        out.error = "Compare a stretch of 1 to 64 beats from beat 0 or later."; return out;
    }
    track->isFrozen = false;   // the copy only: the instrument and effects play live
    out.frozen = freeze_compare::renderAlone(project, trackId, startBeat, startBeat + beats, out.error);
    if (out.frozen) out.live = freeze_compare::renderAlone(liveSong, trackId, startBeat, startBeat + beats, out.error);
    if (!out.frozen || !out.live) return out;
    out.largestDifferenceDb = juce::Decibels::gainToDecibels(freeze_compare::largestDifference(*out.frozen, *out.live), -200.0f);
    out.peakDb = juce::Decibels::gainToDecibels(std::max(out.frozen->getMagnitude(0, out.frozen->getNumSamples()),
                                                         out.live->getMagnitude(0, out.live->getNumSamples())), -200.0f);
    out.ok = true;
    return out;
}

/** The sentence the status line and the agent both get. */
inline std::string freezeComparisonSentence(const FreezeComparison& c, const std::string& trackName) {
    if (!c.ok) return "Could not compare '" + trackName + "': " + c.error;
    const auto db = [](float v) { return std::to_string(static_cast<int>(std::lround(v))); };
    if (c.peakDb < -90.0f) return "'" + trackName + "' is silent in these bars, frozen and live alike.";
    return "'" + trackName + "': frozen and live differ by at most " + db(c.largestDifferenceDb) + " dB (the track peaks at "
         + db(c.peakDb) + " dB). " + (c.largestDifferenceDb < -60.0f ? "No audible difference." : "Listen to both.");
}

} // namespace MusiqueBox
