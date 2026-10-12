/**
 * ArrangementCanonicalization owns the order and range invariants shared by
 * arrangement editing, playback snapshots, display, and persistence.
 */
#pragma once

#include <algorithm>
#include <cmath>
#include <set>
#include <string>
#include <tuple>
#include <state/StateModels.h>
#include <state/TranspositionAdmission.h>

namespace MusiqueBox {

/** File admission rejects ambiguity; arrangement collisions retain the last sorted event. */
template <typename Event>
inline bool hasCoincidentTimelineEvents(const std::vector<Event>& events) {
    std::set<double> beats;
    for (const auto& event : events)
        if (!beats.insert(event.startBeat).second) return true;
    return false;
}

/** Preserve the established deterministic last-wins policy after a section move. */
template <typename Event>
inline void retainLastTimelineBoundary(std::vector<Event>& events) {
    const auto kept = std::unique(events.rbegin(), events.rend(),
        [](const Event& a, const Event& b) { return a.startBeat == b.startBeat; });
    events.erase(events.begin(), kept.base());
}

inline bool canonicalizeArrangementState(ProjectState& project, std::string& error) {
    auto refuse = [&](const std::string& message) {
        error = "Arrangement refused: " + message;
        return false;
    };
    auto validBeat = [](double beat) { return std::isfinite(beat) && beat >= 0.0; };
    const auto transposeError = project.transpositionMap.validate();
    if (!transposeError.empty()) return refuse(transposeError);
    if (project.projectTranspose < -24 || project.projectTranspose > 24)
        return refuse("project transpose is outside -24 to +24 semitones.");

    if (!std::isfinite(project.bpm) || project.bpm <= 0.0
        || project.timeSignatureNumerator <= 0 || project.timeSignatureDenominator <= 0)
        return refuse("the project tempo or time signature is invalid.");

    for (const auto& section : project.sections) {
        if (!validBeat(section.startBeat) || !std::isfinite(section.lengthBeats)
            || section.lengthBeats < 0.25 || !std::isfinite(section.startBeat + section.lengthBeats))
            return refuse("section '" + section.id + "' has an invalid span.");
    }
    for (const auto& track : project.tracks) {
        for (const auto& region : track.regions) {
            if (!validBeat(region.startBeat) || !std::isfinite(region.lengthBeats)
                || region.lengthBeats < 0.0 || !std::isfinite(region.startBeat + region.lengthBeats))
                return refuse("region '" + region.id + "' has an invalid span.");
        }
        for (const auto& lane : track.automationLanes) {
            for (const auto& point : lane.points) {
                if (!validBeat(point.beat) || !std::isfinite(point.value))
                    return refuse("automation point '" + point.id + "' is not finite or is before beat zero.");
            }
        }
    }
    for (const auto& lane : project.masterAutomationLanes) {
        for (const auto& point : lane.points) {
            if (!validBeat(point.beat) || !std::isfinite(point.value))
                return refuse("master automation point '" + point.id + "' is not finite or is before beat zero.");
        }
    }
    auto validTempo = [&](const TempoEvent& event, const std::string& owner) {
        return validBeat(event.startBeat) && std::isfinite(event.bpm) && event.bpm > 0.0
            ? true : refuse(owner + " event '" + event.id + "' has an invalid beat or tempo.");
    };
    for (const auto& event : project.tempoMap.events) {
        if (!validTempo(event, "tempo map")) return false;
    }
    for (const auto& event : project.songAnalysis.detectedTempoEvents)
        if (!validTempo(event, "detected tempo")) return false;
    for (const auto& event : project.timeSignatureMap.events) {
        if (!validBeat(event.startBeat) || event.numerator <= 0 || event.denominator <= 0)
            return refuse("time-signature event '" + event.id + "' has an invalid beat or signature.");
    }
    for (const auto& marker : project.songAnalysis.sectionMarkers)
        if (!validBeat(marker.beat)) return refuse("analysis marker '" + marker.id + "' has an invalid beat.");
    for (const auto& chord : project.songAnalysis.detectedChords)
        if (!validBeat(chord.beat)) return refuse("an analysis chord has an invalid beat.");

    auto pointLess = [](const AutomationPoint& a, const AutomationPoint& b) {
        return std::tie(a.beat, a.id, a.value, a.curveShape)
             < std::tie(b.beat, b.id, b.value, b.curveShape);
    };
    for (auto& track : project.tracks) {
        std::sort(track.regions.begin(), track.regions.end(), [](const Region& a, const Region& b) {
            return std::tie(a.startBeat, a.id) < std::tie(b.startBeat, b.id);
        });
        for (auto& lane : track.automationLanes)
            std::sort(lane.points.begin(), lane.points.end(), pointLess);
    }
    for (auto& lane : project.masterAutomationLanes)
        std::sort(lane.points.begin(), lane.points.end(), pointLess);
    std::sort(project.sections.begin(), project.sections.end(), [](const ArrangementSection& a,
                                                                   const ArrangementSection& b) {
        return std::tie(a.startBeat, a.id) < std::tie(b.startBeat, b.id);
    });
    project.tempoMap.sortEvents();
    project.timeSignatureMap.sortEvents();
    retainLastTimelineBoundary(project.tempoMap.events);
    retainLastTimelineBoundary(project.timeSignatureMap.events);
    project.transpositionMap.sortEvents();
    const auto expansionError = transpositionExpansionError(project, project.transpositionMap);
    if (!expansionError.empty()) return refuse(expansionError);
    std::sort(project.songAnalysis.detectedTempoEvents.begin(),
              project.songAnalysis.detectedTempoEvents.end(), [](const TempoEvent& a, const TempoEvent& b) {
        return std::tie(a.startBeat, a.id) < std::tie(b.startBeat, b.id);
    });
    std::sort(project.songAnalysis.sectionMarkers.begin(),
              project.songAnalysis.sectionMarkers.end(), [](const SectionMarker& a, const SectionMarker& b) {
        return std::tie(a.beat, a.id) < std::tie(b.beat, b.id);
    });
    std::sort(project.songAnalysis.detectedChords.begin(),
              project.songAnalysis.detectedChords.end(), [](const DetectedChordMarker& a,
                                                             const DetectedChordMarker& b) {
        return std::tie(a.beat, a.chord, a.timeSec, a.confidence, a.confidenceMeasured)
             < std::tie(b.beat, b.chord, b.timeSec, b.confidence, b.confidenceMeasured);
    });
    return true;
}

} // namespace MusiqueBox
