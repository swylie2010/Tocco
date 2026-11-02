/**
 * DrummerSections.h
 * F65 stage 3: a drummer for the whole song, section by section.
 *
 * One command lays a drummer region over every song section (ArrangementSection)
 * that has no drum part yet, each with its own direction: how loud follows what
 * the section is called (a chorus louder than a verse, an intro softer), the last
 * section gets lots of fills so the song ends on one, and each section gets its
 * own seed so the verses are not photocopies. Sections that already have a drum
 * part are left exactly as they are.
 *
 * Then it checks every place one drum part meets the next, because that is where
 * a drummer is heard to stumble:
 *   - a DOUBLED hit: the same drum struck twice within a 32nd note across the join;
 *   - a MISSING downbeat: a section whose first beat has no hit at all;
 *   - a HANGING note: a note whose end runs past its region (its note-off would
 *     never come, and a cymbal would be left ringing).
 * Each problem is named with its beat. Thread use: message thread.
 */
#pragma once
#include <cctype>
#include <state/DrummerCommands.h>

namespace MusiqueBox {

/** One problem where drum parts meet, with where it is. */
struct DrummerTransitionProblem {
    std::string kind;    ///< "doubled", "missing_downbeat" or "hanging"
    double songBeat{0};
    std::string detail;
};

namespace drummer_sections {

/** How loud a section is played, from the words in its name. */
inline float intensityFor(const std::string& sectionName) {
    auto has = [&](const char* word) {
        auto lower = juce::String(sectionName).toLowerCase();
        return lower.contains(word);
    };
    if (has("chorus") || has("hook") || has("drop")) return 0.8f;
    if (has("solo")) return 0.7f;
    if (has("bridge") || has("pre")) return 0.6f;
    if (has("intro")) return 0.3f;
    if (has("outro") || has("ending") || has("end")) return 0.5f;
    return 0.45f;   // verse, and anything unnamed
}

/** True when some region on the track already covers part of this span. */
inline bool spanTaken(const Track& track, double start, double length) {
    for (const auto& r : track.regions)
        if (r.startBeat < start + length - 1e-9 && start < r.startBeat + r.lengthBeats - 1e-9) return true;
    return false;
}

inline void checkJoin(const Region& a, const Region& b, std::vector<DrummerTransitionProblem>& out) {
    if (std::abs(a.startBeat + a.lengthBeats - b.startBeat) > 1e-6) return;   // they do not meet
    for (const auto& x : a.midiNotes)
        for (const auto& y : b.midiNotes) {
            const double gap = (b.startBeat + y.startBeat) - (a.startBeat + x.startBeat);
            if (x.pitch == y.pitch && gap >= 0 && gap < 0.125)
                out.push_back({"doubled", b.startBeat, "key " + std::to_string(x.pitch) + " struck twice across the join"});
        }
}

inline void checkRegion(const Region& r, std::vector<DrummerTransitionProblem>& out) {
    if (!r.midiNotes.empty() && std::none_of(r.midiNotes.begin(), r.midiNotes.end(),
                                             [](const MidiNote& n) { return n.startBeat < 1e-6; }))
        out.push_back({"missing_downbeat", r.startBeat, "'" + r.name + "' starts with no hit on its first beat"});
    for (const auto& n : r.midiNotes)
        if (n.startBeat + n.lengthBeats > r.lengthBeats + 1e-9)
            out.push_back({"hanging", r.startBeat + n.startBeat, "a note in '" + r.name + "' runs past the region's end"});
}

} // namespace drummer_sections

/** F65 s3 "changed pack": the take was made by an older version of its style (or of the
    generator) than is installed now. Its notes are kept exactly; this only says so. */
inline std::string olderMakerNote(const Take& take) {
    const auto& r = take.drummerRecipe;
    if (r.styleId.empty()) return {};
    const auto* style = DrummerCharacterRegistry::getInstance().findCharacter(r.styleId);
    if (style == nullptr) return "Made with a drummer style that is no longer installed; its notes are kept as they were.";
    if (r.styleVersion < style->version || r.generatorVersion < kDrummerGeneratorVersion)
        return "Made with an older version of this style; its notes are kept as they were. Another take uses the new one.";
    return {};
}

/** Every doubled hit, missing downbeat and hanging note on one drummer track. */
inline std::vector<DrummerTransitionProblem> drummerTransitionProblems(const Track& track) {
    std::vector<DrummerTransitionProblem> problems;
    auto regions = track.regions;
    std::sort(regions.begin(), regions.end(), [](const Region& a, const Region& b) { return a.startBeat < b.startBeat; });
    for (size_t i = 0; i < regions.size(); ++i) {
        drummer_sections::checkRegion(regions[i], problems);
        if (i + 1 < regions.size()) drummer_sections::checkJoin(regions[i], regions[i + 1], problems);
    }
    return problems;
}

/** Lay a drummer region over every song section that has none, each with its own direction. */
class DrummerForSectionsCommand : public DescriptiveCommand {
public:
    DrummerForSectionsCommand(AudioEngine* engine, std::string trackId) : mEngine(engine), mTrackId(std::move(trackId)) {}

    bool execute(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track || track->type != TrackType::Drummer) { mErrorMsg = "Track '" + mTrackId + "' is not a Drummer track."; return false; }
        if (project.sections.empty()) { mErrorMsg = "This song has no sections yet. Mark its verse, chorus and so on first, or make one drum part with Generate."; return false; }
        mOldTrack = *track;
        mMade.clear();
        for (size_t i = 0; i < project.sections.size(); ++i)
            if (!layOne(project, *track, project.sections[i], i + 1 == project.sections.size(), static_cast<uint32_t>(i))) {
                *track = mOldTrack;
                return false;
            }
        mProblems = drummerTransitionProblems(*track);
        if (!drummer_cmd::syncEngine(project, mEngine, mErrorMsg)) { *track = mOldTrack; return false; }
        return true;
    }

    bool undo(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) return false;
        *track = mOldTrack;
        std::string ignored;
        drummer_cmd::syncEngine(project, mEngine, ignored);
        return true;
    }

    std::string getName() const override { return "Drummer For Every Section"; }
    std::string getResultMessage() const override;
    const std::vector<DrummerTransitionProblem>& problems() const { return mProblems; }
    const std::vector<std::string>& madeFor() const { return mMade; }

private:
    bool layOne(ProjectState& project, Track& track, const ArrangementSection& section, bool last, uint32_t index) {
        if (section.lengthBeats <= 0 || drummer_sections::spanTaken(track, section.startBeat, section.lengthBeats)) return true;
        Region region{"rgn_" + std::to_string(project.nextRegionId++), RegionType::Midi, "Drums: " + section.name,
                      section.startBeat, section.lengthBeats, "", {}};
        updateNextRegionIdFromId(project, region.id);
        auto recipe = DrummerPatternEngine::recipeFromTrack(track);
        recipe.intensity = drummer_sections::intensityFor(section.name);
        if (last) recipe.fills = 1.0f;
        recipe.seed = track.drummerSeed + index;
        drummer_cmd::DrummerOutcome outcome;
        mErrorMsg = drummer_cmd::addDrummerTake(project, track, region, recipe, false, false, outcome);
        if (!mErrorMsg.empty()) return false;
        track.regions.push_back(std::move(region));
        mMade.push_back(section.name);
        return true;
    }

    AudioEngine* mEngine;
    std::string mTrackId;
    Track mOldTrack;
    std::vector<std::string> mMade;
    std::vector<DrummerTransitionProblem> mProblems;
};

inline std::string DrummerForSectionsCommand::getResultMessage() const {
    std::string text = mMade.empty() ? "Every section already has a drum part; nothing was changed."
                                     : "Drums made for " + std::to_string(mMade.size()) + " section(s).";
    if (mProblems.empty()) return text + " Joins checked: no doubled hits, every part lands on its first beat, no hanging notes.";
    text += " Joins checked -- " + std::to_string(mProblems.size()) + " problem(s):";
    for (const auto& p : mProblems) text += " " + p.detail + " (beat " + std::to_string(static_cast<int>(p.songBeat)) + ");";
    return text;
}

} // namespace MusiqueBox
