/**
 * MixRules.h -- F68 s1: who is heard, written once for the engine and the agent.
 * =============================================================================
 * The engine mixes ProcessedTrackInfo; the song and the agent hold Track. Both
 * have the same field names for everything these rules read, so the rules are
 * templates and there is ONE copy of them:
 *
 *   - A VCA group adds its level to each member, and its mute/solo count as the
 *     member's own (mixFacts).
 *   - Solo is active while any track is soloed, itself or through its group.
 *   - While solo is active a source track is heard if it is soloed and not muted;
 *     a bus is heard if it is soloed, or if a heard track reaches it through its
 *     output or an active send -- solo a vocal and its reverb return stays.
 *   - Muted always wins.
 *
 * Pure functions: no allocation, safe on the audio thread.
 */
#pragma once

#include "StateModels.h"

namespace MusiqueBox::mix {

struct Facts { bool muted{false}; bool soloed{false}; float vcaDb{0.0f}; };

template <class TrackT, class Vcas>
Facts factsFor(const TrackT& track, const Vcas& vcaGroups) {
    Facts facts{track.isMuted, track.isSoloed, 0.0f};
    if (track.vcaGroup < 0) return facts;
    for (const auto& vca : vcaGroups) {
        if (vca.id != track.vcaGroup) continue;
        facts.vcaDb = vca.volumeDb;
        facts.muted = facts.muted || vca.isMuted;
        facts.soloed = facts.soloed || vca.isSoloed;
        break;
    }
    return facts;
}

template <class Tracks, class Vcas>
bool soloActive(const Tracks& tracks, const Vcas& vcaGroups) {
    for (const auto& track : tracks) if (factsFor(track, vcaGroups).soloed) return true;
    return false;
}

/** True when a heard source track reaches bus `busId` by its output or an active send. */
template <class TrackT>
bool feeds(const TrackT& source, const std::string& busId) {
    if (source.outputTrackId == busId) return true;
    for (const auto& send : source.sends) if (!send.isBypassed && send.targetTrackId == busId) return true;
    return false;
}

template <class TrackT, class Tracks, class Vcas>
bool heard(const TrackT& track, const Tracks& tracks, const Vcas& vcaGroups) {
    const auto facts = factsFor(track, vcaGroups);
    if (facts.muted) return false;
    if (!soloActive(tracks, vcaGroups) || facts.soloed) return true;
    if (track.type != TrackType::Bus) return false;
    for (const auto& source : tracks)
        if (source.type != TrackType::Bus && feeds(source, track.id) && heard(source, tracks, vcaGroups)) return true;
    return false;
}

} // namespace MusiqueBox::mix
