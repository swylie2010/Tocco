/**
 * MixReport.h -- F68: the mix at a beat, as the agent is told it.
 * =============================================================================
 * Every number here comes from the same place the engine gets it: volume and pan
 * from the one automation resolver, "heard" from the one solo rule (MixRules.h).
 * The meter sentences are the same strings the mixer shows as tooltips, so the
 * agent and the person are told the same thing about what a meter measures.
 */
#pragma once

#include "AutomationResolver.h"
#include "MixRules.h"
#include "StateModels.h"

#include <juce_core/juce_core.h>

namespace MusiqueBox {

/** What each meter measures (shown as a tooltip and reported to the agent). */
inline constexpr const char* kTrackMeterTap =
    "Track meter: the track after its effects, before its fader and pan.";
inline constexpr const char* kMasterMeterTap =
    "Master meter and loudness: the mix after the master effects and master fader -- what an export contains "
    "(the reference instead while Ref A/B is on). Dim, Mono and the click are not counted.";

inline float laneValueOr(const std::vector<AutomationLane>& lanes, const std::string& id, double beat, float fallback) {
    for (const auto& lane : lanes)
        if (lane.parameterId == id) return automation::valueAt(lane.points, beat, fallback);
    return fallback;
}

inline juce::var trackMixValues(const ProjectState& project, const Track& track, double beat) {
    juce::DynamicObject::Ptr o(new juce::DynamicObject());
    const auto facts = mix::factsFor(track, project.vcaGroups);
    o->setProperty("id", juce::String(track.id));
    o->setProperty("name", juce::String(track.name));
    // The fader as the strip shows it at this beat (its lane wins over the static value);
    // a VCA group's level is a second fader on top, reported on its own so the two agree.
    o->setProperty("volume_db", laneValueOr(track.automationLanes, "volume", beat, track.volumeDb));
    o->setProperty("vca_db", facts.vcaDb);
    o->setProperty("pan", laneValueOr(track.automationLanes, "pan", beat, track.pan));
    o->setProperty("muted", facts.muted);
    o->setProperty("soloed", facts.soloed);
    o->setProperty("heard", mix::heard(track, project.tracks, project.vcaGroups));
    o->setProperty("output", juce::String(track.outputTrackId.empty() ? "master" : track.outputTrackId));
    o->setProperty("automation_mode", juce::String(trackAutomationModeToString(track.automationMode)));
    o->setProperty("meter_measures", juce::String(kTrackMeterTap));
    return juce::var(o.get());
}

inline juce::var mixValuesAt(const ProjectState& project, double beat) {
    juce::DynamicObject::Ptr root(new juce::DynamicObject());
    root->setProperty("beat", beat);
    juce::Array<juce::var> tracks;
    for (const auto& track : project.tracks) tracks.add(trackMixValues(project, track, beat));
    root->setProperty("tracks", tracks);
    juce::DynamicObject::Ptr master(new juce::DynamicObject());
    master->setProperty("volume_db", laneValueOr(project.masterAutomationLanes, "volume", beat, project.masterVolumeDb));
    master->setProperty("muted", project.masterMuted);
    master->setProperty("dimmed", project.masterDimmed);
    master->setProperty("mono", project.masterMono);
    master->setProperty("reference_active", project.referenceTrackActive);
    master->setProperty("meter_measures", juce::String(kMasterMeterTap));
    root->setProperty("master", juce::var(master.get()));
    root->setProperty("solo_active", mix::soloActive(project.tracks, project.vcaGroups));
    return juce::var(root.get());
}

} // namespace MusiqueBox
