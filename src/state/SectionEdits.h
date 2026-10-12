/**
 * SectionEdits -- F59 stage 2. Moving whole song sections as a unit.
 *
 * HOW IT FITS: the section commands in CommandVocabulary.h (reorder, insert a
 * duplicate, move, delete) build a candidate copy of the song, call the steps
 * here, canonicalize it (ArrangementCanonicalization.h) and only then replace
 * the song. Nothing here touches the engine, the GUI or a file. The GUI's
 * confirm step and the agent's preview_section_edit both read
 * previewSectionEdit(), so a person and an agent see the same list.
 *
 * THE RULES, in one place:
 *  - Ranges are half-open [start, end) and owned by ONSET (the F45 rule):
 *    anything that starts exactly on a boundary belongs to the piece on its right.
 *  - A region that crosses a boundary is never cut silently. The caller picks:
 *    Refuse (the default -- the refusal names every crossing region),
 *    KeepWithStart (it travels whole with the piece it starts in), or
 *    SplitAtBoundaries (it is split there with the ordinary Split first).
 *  - Automation keeps its shape: every lane that changes inside the edit gets a
 *    point at each boundary holding the value in force there (and one a hair
 *    before it for the piece on the left), so each piece carries its own curve.
 *  - Tempo and signature events travel with their piece. A boundary event that
 *    restates the tempo/signature in force is added only when the map has
 *    events -- a one-tempo song stays a one-tempo song.
 *
 * Side effects: functions taking `ProjectState&` change only that copy.
 */
#pragma once

#include <algorithm>
#include <cmath>
#include <set>
#include <string>
#include <tuple>
#include <vector>
#include <state/StateModels.h>
#include <juce_core/juce_core.h>

namespace MusiqueBox {

/** What to do with a region that crosses an edit boundary. */
enum class CrossingPolicy { Refuse, KeepWithStart, SplitAtBoundaries };

/** Reads the agent/GUI word for a policy. Empty means Refuse. False on an unknown word. */
inline bool parseCrossingPolicy(const std::string& text, CrossingPolicy& out) {
    if (text.empty() || text == "refuse") { out = CrossingPolicy::Refuse; return true; }
    if (text == "keep_with_start") { out = CrossingPolicy::KeepWithStart; return true; }
    if (text == "split_at_boundaries") { out = CrossingPolicy::SplitAtBoundaries; return true; }
    return false;
}

/** A read-only account of what a section edit would touch. */
struct SectionEditPreview {
    std::vector<std::string> trackIds;          // tracks with material that would move
    std::vector<std::string> regionIds;         // regions that move (by onset)
    std::vector<std::string> crossingRegionIds; // regions crossing a boundary
    int automationPoints{0};
    int timelineEvents{0};                      // tempo + signature + markers + chords
};

namespace section_edit_detail {

/** "A hair before" a boundary, in beats: about half a microsecond at 120 BPM. */
inline constexpr double kEdgeEpsilon = 1e-6;

inline bool insideRange(double beat, double start, double end) { return beat >= start && beat < end; }

inline bool crossesBoundary(const Region& region, double boundary) {
    return region.startBeat < boundary - 1e-9 && region.startBeat + region.lengthBeats > boundary + 1e-9;
}

/** The value a lane holds at `beat`, using the same curve rule as the engine. */
inline float laneValueAt(const AutomationLane& lane, double beat) {
    const auto& pts = lane.points;
    if (beat <= pts.front().beat) return pts.front().value;
    if (beat >= pts.back().beat) return pts.back().value;
    const auto upper = std::upper_bound(pts.begin(), pts.end(), beat,
        [](double b, const AutomationPoint& p) { return b < p.beat; });
    const auto& p1 = *(upper - 1);
    const auto& p2 = *upper;
    const double range = p2.beat - p1.beat;
    if (range <= 0.0) return p1.value;
    const double t = automationCurveProgress(p1.curveShape, (beat - p1.beat) / range);
    return p1.value + static_cast<float>(t) * (p2.value - p1.value);
}

/** True when this lane's value changes anywhere between the outer boundaries. */
inline bool laneMovesInside(const AutomationLane& lane, double start, double end) {
    if (lane.points.empty()) return false;
    for (const auto& p : lane.points) if (p.beat >= start && p.beat <= end) return true;
    return laneValueAt(lane, start) != laneValueAt(lane, end);
}

inline bool hasPointAt(const AutomationLane& lane, double beat) {
    for (const auto& p : lane.points) if (std::abs(p.beat - beat) < 1e-9) return true;
    return false;
}

/** Adds one point; ids come from the song's counter so they never collide. */
inline void addPoint(AutomationLane& lane, ProjectState& project, double beat, float value) {
    AutomationPoint point;
    point.id = "ap_" + std::to_string(project.nextAutomationPointId++);
    point.beat = beat; point.value = value;
    lane.points.push_back(point);
}

/** Pins one lane at every boundary so each piece keeps its own curve. */
inline void pinLane(AutomationLane& lane, ProjectState& project, const std::vector<double>& boundaries) {
    if (!laneMovesInside(lane, boundaries.front(), boundaries.back())) return;
    std::vector<std::pair<double, float>> pins;
    for (double b : boundaries) {
        if (b - kEdgeEpsilon >= 0.0 && !hasPointAt(lane, b - kEdgeEpsilon)) pins.push_back({b - kEdgeEpsilon, laneValueAt(lane, b)});
        if (!hasPointAt(lane, b)) pins.push_back({b, laneValueAt(lane, b)});
    }
    for (const auto& [beat, value] : pins) addPoint(lane, project, beat, value);
    std::sort(lane.points.begin(), lane.points.end(),
              [](const AutomationPoint& a, const AutomationPoint& b) { return std::tie(a.beat, a.id) < std::tie(b.beat, b.id); });
}

inline void pinAutomation(ProjectState& project, const std::vector<double>& boundaries) {
    for (auto& track : project.tracks) for (auto& lane : track.automationLanes) pinLane(lane, project, boundaries);
    for (auto& lane : project.masterAutomationLanes) pinLane(lane, project, boundaries);
}

/** True when some event of this map starts inside [start, end]. */
template <typename Event>
bool changesInside(const std::vector<Event>& events, double start, double end) {
    return std::any_of(events.begin(), events.end(),
                       [&](const Event& e) { return e.startBeat >= start && e.startBeat <= end; });
}

/** Restates tempo and signature at each boundary, only when that map changes
    inside the edited range. A restated signature starts a bar, so restating it
    where nothing changes would put a short bar into a song that had none. */
inline void pinTimeline(ProjectState& project, const std::vector<double>& boundaries) {
    const auto tempos = project.tempoMap.events;
    const auto signatures = project.timeSignatureMap.events;
    const auto transpositions = project.transpositionMap;
    const bool pinTempo = changesInside(tempos, boundaries.front(), boundaries.back());
    const bool pinSignature = changesInside(signatures, boundaries.front(), boundaries.back());
    for (double b : boundaries) {
        auto atBeat = [b](double beat) { return std::abs(beat - b) < 1e-9; };
        if (changesInside(transpositions.events, boundaries.front(), boundaries.back())
            && std::none_of(transpositions.events.begin(), transpositions.events.end(),
                [&](const auto& e) { return atBeat(e.startBeat); })) {
            project.transpositionMap.events.push_back({"transpose_" + juce::Uuid().toString().toStdString(), b,
                transpositions.valueAtBeat(b, project.projectTranspose)});
        }
        if (pinTempo && std::none_of(tempos.begin(), tempos.end(), [&](const TempoEvent& e) { return atBeat(e.startBeat); })) {
            TempoEvent restated; restated.id = "te_" + std::to_string(project.nextTempoEventId++);
            restated.startBeat = b; restated.bpm = project.tempoMap.getBpmAtBeat(b, project.bpm);
            project.tempoMap.events.push_back(restated);
        }
        if (pinSignature && std::none_of(signatures.begin(), signatures.end(),
                                                [&](const TimeSignatureEvent& e) { return atBeat(e.startBeat); })) {
            const auto sig = project.timeSignatureMap.valueAtBeat(b, project.timeSignatureNumerator, project.timeSignatureDenominator);
            project.timeSignatureMap.events.push_back({"tse_" + std::to_string(project.nextTimeSignatureEventId++), b, sig.numerator, sig.denominator});
        }
    }
    project.tempoMap.sortEvents();
    project.timeSignatureMap.sortEvents();
    project.transpositionMap.sortEvents();
}

/** Every (region, boundary) pair where a region crosses one of the boundaries. */
inline std::vector<std::pair<std::string, double>> crossings(const ProjectState& project,
                                                             const std::vector<double>& boundaries) {
    std::vector<std::pair<std::string, double>> found;
    for (const auto& track : project.tracks)
        for (const auto& region : track.regions)
            for (double b : boundaries) if (crossesBoundary(region, b)) found.push_back({region.id, b});
    return found;
}

/** The refusal that names each crossing region (by name, then id) once. */
inline std::string crossingRefusal(const ProjectState& project, const std::vector<std::pair<std::string, double>>& found,
                                   const std::string& action) {
    std::set<std::string> seen;
    std::string names;
    for (const auto& [id, boundary] : found) {
        if (!seen.insert(id).second) continue;
        std::string label = id;
        for (const auto& t : project.tracks) for (const auto& r : t.regions)
            if (r.id == id && !r.name.empty()) label = r.name + " (" + t.name + ")";
        names += (names.empty() ? "'" : ", '") + label + "'";
    }
    return action + " refused: " + names + (seen.size() == 1 ? " crosses" : " cross") + " a section edge. Choose "
        "'Split at section edges' to cut there, or 'Keep with start' to move each whole with the section it starts in.";
}

/** Moves every onset-owned thing by deltaFor(onset). One list, so no kind is forgotten. */
template <typename DeltaFor>
void shiftByOnset(ProjectState& project, DeltaFor deltaFor) {
    auto move = [&](double& beat) { beat += deltaFor(beat); };
    for (auto& track : project.tracks) {
        for (auto& region : track.regions) move(region.startBeat);
        for (auto& lane : track.automationLanes) for (auto& p : lane.points) move(p.beat);
    }
    for (auto& lane : project.masterAutomationLanes) for (auto& p : lane.points) move(p.beat);
    for (auto& e : project.tempoMap.events) move(e.startBeat);
    for (auto& e : project.timeSignatureMap.events) move(e.startBeat);
    for (auto& e : project.transpositionMap.events) move(e.startBeat);
    for (auto& e : project.songAnalysis.detectedTempoEvents) move(e.startBeat);
    for (auto& m : project.songAnalysis.sectionMarkers) move(m.beat);
    for (auto& c : project.songAnalysis.detectedChords) move(c.beat);
    for (auto& s : project.sections) move(s.startBeat);
}

} // namespace section_edit_detail

/**
 * What an edit over these boundaries would touch. Material that moves is the
 * material whose onset lies in [boundaries.front(), boundaries.back()), or from
 * `boundaries.back()` on when `movesEverythingAfter` (insert and delete ripple).
 * Changes nothing.
 */
inline SectionEditPreview previewSectionEdit(const ProjectState& project, const std::vector<double>& boundaries,
                                             bool movesEverythingAfter) {
    using namespace section_edit_detail;
    SectionEditPreview out;
    const double start = boundaries.front();
    const double end = movesEverythingAfter ? 1e300 : boundaries.back();
    std::set<std::string> crossingIds;
    for (const auto& [id, b] : crossings(project, boundaries)) crossingIds.insert(id);
    out.crossingRegionIds.assign(crossingIds.begin(), crossingIds.end());
    for (const auto& track : project.tracks) {
        bool touched = false;
        for (const auto& r : track.regions)
            if (insideRange(r.startBeat, start, end)) { out.regionIds.push_back(r.id); touched = true; }
        for (const auto& lane : track.automationLanes) for (const auto& p : lane.points)
            if (insideRange(p.beat, start, end)) { ++out.automationPoints; touched = true; }
        if (touched || std::any_of(track.regions.begin(), track.regions.end(),
                                   [&](const Region& r) { return crossingIds.count(r.id) > 0; }))
            out.trackIds.push_back(track.id);
    }
    for (const auto& e : project.tempoMap.events) out.timelineEvents += insideRange(e.startBeat, start, end);
    for (const auto& e : project.timeSignatureMap.events) out.timelineEvents += insideRange(e.startBeat, start, end);
    for (const auto& e : project.transpositionMap.events) out.timelineEvents += insideRange(e.startBeat, start, end);
    for (const auto& m : project.songAnalysis.sectionMarkers) out.timelineEvents += insideRange(m.beat, start, end);
    return out;
}

/**
 * Applies the crossing policy over these boundaries, then (when `pinShapes`)
 * pins automation and the timeline there. Reorder and insert-duplicate pin,
 * because they put pieces next to new neighbours; a plain move-to-beat and a
 * delete keep their F45 behaviour and only gain the crossing check. `split` is the ordinary Split, injected so this file does
 * not depend on the command layer: split(project, regionId, beat, error).
 * Returns false with `error` set when the edit must not go ahead.
 */
template <typename Split>
bool prepareSectionBoundaries(ProjectState& candidate, const std::vector<double>& boundaries, CrossingPolicy policy,
                              const std::string& action, Split split, std::string& error, bool pinShapes = true) {
    using namespace section_edit_detail;
    auto found = crossings(candidate, boundaries);
    if (!found.empty() && policy == CrossingPolicy::Refuse) {
        error = crossingRefusal(candidate, found, action);
        return false;
    }
    // Splitting the first crossing can leave its right half crossing a later boundary,
    // so ask again after each split until nothing crosses.
    for (int guard = 0; policy == CrossingPolicy::SplitAtBoundaries && !found.empty(); ++guard) {
        if (guard > 10000 || !split(candidate, found.front().first, found.front().second, error)) {
            if (error.empty()) error = action + " refused: a crossing region could not be split.";
            return false;
        }
        found = crossings(candidate, boundaries);
    }
    if (pinShapes) {
        pinAutomation(candidate, boundaries);
        pinTimeline(candidate, boundaries);
    }
    return true;
}

/** Swaps [a, m) and [m, b): the left piece moves right by (b - m), the right piece left by (m - a). */
inline void rotateSectionRange(ProjectState& project, double a, double m, double b) {
    section_edit_detail::shiftByOnset(project, [=](double onset) {
        if (onset >= a && onset < m) return b - m;
        if (onset >= m && onset < b) return a - m;
        return 0.0;
    });
}

/** Opens `length` beats of empty song at `at`: everything starting there or later moves later. */
inline void insertSongSpace(ProjectState& project, double at, double length) {
    section_edit_detail::shiftByOnset(project, [=](double onset) { return onset >= at ? length : 0.0; });
}

/** The section with this id, or null. */
inline const ArrangementSection* sectionById(const ProjectState& project, const std::string& id) {
    for (const auto& s : project.sections) if (s.id == id) return &s;
    return nullptr;
}

/** Where the last section ends (0 for a song with none). */
inline double sectionsEndBeat(const ProjectState& project) {
    double end = 0.0;
    for (const auto& s : project.sections) end = std::max(end, s.startBeat + s.lengthBeats);
    return end;
}

/**
 * The rotation [a, m) <-> [m, b) that moves `sectionId` to just before
 * `beforeSectionId` (empty = after the last section). One function, used by the
 * command AND by both previews, so what is previewed is what happens.
 * Returns false with a sentence in `error` when the move is impossible or a no-op.
 */
inline bool reorderRotation(const ProjectState& project, const std::string& sectionId, const std::string& beforeSectionId,
                            double& a, double& m, double& b, std::string& error) {
    const auto* section = sectionById(project, sectionId);
    if (!section) { error = "Move Section refused: section '" + sectionId + "' does not exist."; return false; }
    const double start = section->startBeat, end = start + section->lengthBeats;
    double target = sectionsEndBeat(project);
    if (!beforeSectionId.empty()) {
        const auto* before = sectionById(project, beforeSectionId);
        if (!before) { error = "Move Section refused: section '" + beforeSectionId + "' does not exist."; return false; }
        target = before->startBeat;
    }
    if (target >= start - 1e-9 && target <= end + 1e-9) {
        error = "Move Section refused: '" + section->name + "' is already there.";
        return false;
    }
    if (target < start) { a = target; m = start; b = end; } else { a = start; m = end; b = target; }
    return true;
}

/** Which edit a preview describes. */
enum class SectionEditKind { Reorder, Duplicate, Delete, Move };

/**
 * The boundaries an edit uses and whether everything after them ripples.
 * Same numbers the commands use. False with `error` on a bad id or a no-op.
 */
inline bool sectionEditBoundaries(const ProjectState& project, const std::string& sectionId, SectionEditKind kind,
                                  const std::string& beforeSectionId, std::vector<double>& boundaries,
                                  bool& ripple, std::string& error) {
    if (kind == SectionEditKind::Reorder) {
        double a = 0, m = 0, b = 0;
        if (!reorderRotation(project, sectionId, beforeSectionId, a, m, b, error)) return false;
        boundaries = {a, m, b}; ripple = false;
        return true;
    }
    const auto* section = sectionById(project, sectionId);
    if (!section) { error = "Section edit refused: section '" + sectionId + "' does not exist."; return false; }
    boundaries = {section->startBeat, section->startBeat + section->lengthBeats};
    ripple = kind != SectionEditKind::Move;
    return true;
}

} // namespace MusiqueBox
