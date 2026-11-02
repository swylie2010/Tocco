/**
 * DrummerCommands.h
 * F65: every change a person or the agent makes to a drummer, as Commands.
 *
 * Three rules this file exists to keep:
 *   1. A change of direction touches only the region asked for. (Before F65 one
 *      slider move re-generated EVERY region on the track and wiped hand edits.)
 *   2. Generating never overwrites: it adds a TAKE and selects it. The previous
 *      take -- hand edits included -- is one click away. Two takes = two choices
 *      to audition; Keep throws the others away. A settings tweak refines the
 *      take being heard only while nobody has edited it by hand.
 *   3. A take records the recipe that made it (DrummerRecipe). Its NOTES are the
 *      truth; nothing re-generates a take behind the person's back.
 *
 * GUI and agent use the same classes. Included at the end of CommandVocabulary.h
 * because it needs that file's helpers (findTrack, syncEngineTracks...).
 * Thread use: message thread.
 */
#pragma once
#include <optional>
#include <state/DrumKits.h>
#include <state/DrummerPatternEngine.h>
#include <state/DrummerFollower.h>
#include <state/TakeWindows.h>

namespace MusiqueBox {

/** What a person changed. Unset fields keep their current value. */
struct DrummerDirectionChange {
    std::optional<std::string> style;
    std::optional<float> intensity, complexity, swing, fills;
    std::optional<unsigned> groups;
    std::optional<uint32_t> seed;
    std::optional<std::string> followTrackId;
};

namespace drummer_cmd {

inline bool inUnitRange(const std::optional<float>& v) { return !v || (std::isfinite(*v) && *v >= 0.0f && *v <= 1.0f); }

/** Why this change cannot be made, or "" -- said before anything moves. */
inline std::string directionRefusal(const DrummerDirectionChange& c) {
    if (c.style && !DrummerCharacterRegistry::getInstance().hasCharacter(*c.style))
        return "No drummer style called '" + *c.style + "' is installed.";
    if (!inUnitRange(c.intensity) || !inUnitRange(c.complexity) || !inUnitRange(c.fills))
        return "Loudness, busyness and fills each run from 0 to 1.";
    if (c.swing && !(std::isfinite(*c.swing) && *c.swing >= -1.0f && *c.swing <= 1.0f))
        return "Swing runs from 0 (straight) to 1 (full triplet swing); -1 means the style's own feel.";
    if (c.groups && (*c.groups & kAllDrumGroups) == 0)
        return "Switch at least one part of the kit on -- with everything off the drummer would play nothing.";
    return {};
}

/** Choosing a style also chooses its kit: the track's instrument becomes that kit's SFZ. */
inline void applyStyle(Track& track, const std::string& rawStyle) {
    const auto& registry = DrummerCharacterRegistry::getInstance();
    track.drummerStyle = registry.resolveId(rawStyle);
    track.drummerSwing = -1.0f;   // a new style starts with its own feel
    if (const auto* style = registry.findCharacter(track.drummerStyle))
        if (const auto* kit = findDrumKit(style->kit)) {
            track.sfzPath = kit->sfzPath;
            track.synthWaveShape = 4;
            track.patchTrimDb = kit->trimDb;
        }
}

inline void applyDirection(Track& track, const DrummerDirectionChange& c) {
    if (c.style) applyStyle(track, *c.style);
    if (c.intensity) track.drummerIntensity = *c.intensity;
    if (c.complexity) track.drummerComplexity = *c.complexity;
    if (c.swing) track.drummerSwing = *c.swing;
    if (c.fills) track.drummerFills = *c.fills;
    if (c.groups) track.drummerGroups = *c.groups & kAllDrumGroups;
    if (c.seed) track.drummerSeed = *c.seed;
    if (c.followTrackId) track.drummerFollowTrackId = *c.followTrackId;
}

/** F65 s3: each region keeps its own direction. Working on a region starts from the
    recipe of the take being heard there, so a tweak to a loud chorus is not rebuilt
    from the quiet verse's settings. Copies that recipe onto the track's fields. */
inline void adoptTakeDirection(Track& track, const Region& region) {
    const Take* heard = takeById(region, region.activeTakeId);
    if (heard == nullptr || heard->drummerRecipe.styleId.empty()) return;
    const auto& r = heard->drummerRecipe;
    track.drummerStyle = r.styleId;
    track.drummerIntensity = r.intensity;
    track.drummerComplexity = r.complexity;
    track.drummerSwing = r.swing;
    track.drummerFills = r.fills;
    track.drummerGroups = r.groups;
    track.drummerSeed = r.seed;
    track.drummerFollowTrackId = r.followTrackId;
}

/** The kit a style plays, or "" when the style is unknown. */
inline std::string kitOfStyle(const std::string& styleId) {
    const auto* style = DrummerCharacterRegistry::getInstance().findCharacter(styleId);
    return style ? style->kit : std::string{};
}

/** The shipped kit this track plays now, or "" (no instrument, or one that is not a kit). */
inline std::string kitOfTrack(const Track& track) {
    for (const auto& kit : shippedDrumKits())
        if (kit.sfzPath == track.sfzPath) return kit.id;
    return {};
}

/** The kit some notes on this track were written for, when it is not `kitId`; nothing
    when every note fits. `replacing` is a take about to be overwritten, so not counted.
    Notes with no recipe (hand-made, or from before F65) were written for the track's kit. */
inline std::optional<std::string> notesForAnotherKit(const Track& track, const std::string& kitId, const Take* replacing) {
    const auto current = kitOfTrack(track);
    for (const auto& r : track.regions) {
        if (r.takes.empty() && !r.midiNotes.empty() && current != kitId) return current;
        for (const auto& t : r.takes) {
            if (&t == replacing || t.midiNotes.empty()) continue;
            const auto kit = t.drummerRecipe.styleId.empty() ? current : kitOfStyle(t.drummerRecipe.styleId);
            if (kit != kitId) return kit;
        }
    }
    return std::nullopt;
}

/** A track plays ONE kit, and a drummer's notes are written for one kit (key 39 is a
    dry snare on the acoustic kit, a clap on the Circuit kit; congas are silent on
    either). So every note on a drummer track is written for the kit the track plays.
    A style on another kit moves the track to that kit -- unless notes written for the
    old kit would stay behind (another part, or a take you can flip back to): then it
    is refused, said before anything moves. Every route to a kit change comes here. */
inline std::string fitTrackToKit(Track& track, const std::string& styleId, const Take* replacing) {
    const auto* kit = findDrumKit(kitOfStyle(styleId));
    if (kit == nullptr || kitOfTrack(track) == kit->id) return {};   // unknown style: generate() refuses, naming it
    if (const auto other = notesForAnotherKit(track, kit->id, replacing)) {
        const auto* old = findDrumKit(*other);
        return "That style plays the " + kit->displayName + ", and this track already has drum parts written for "
             + (old ? "the " + old->displayName : std::string("its current instrument"))
             + " (a part, or a take you can flip back to). A track has one kit -- add a new drummer track for this style.";
    }
    track.sfzPath = kit->sfzPath;
    track.synthWaveShape = 4;
    track.patchTrimDb = kit->trimDb;
    return {};
}

/** Beats in a bar for the generator. Non-4/4 songs get a warning in the drummer panel. */
inline int beatsPerBar(const ProjectState& project) {
    return project.timeSignatureNumerator > 0 ? project.timeSignatureNumerator : 4;
}

/** "Drummer 3 - Straight 8ths": which try, and what made it. */
inline std::string takeLabel(const Region& region, const DrummerRecipe& recipe) {
    int count = 1;
    for (const auto& t : region.takes) if (!t.drummerRecipe.styleId.empty()) ++count;
    const auto* style = DrummerCharacterRegistry::getInstance().findCharacter(recipe.styleId);
    return "Drummer " + std::to_string(count) + " - " + (style ? style->displayName : recipe.styleId);
}

/** Is the take being heard a drummer take nobody has touched? Only such a take may be
    refined in place; an edited, recorded or pre-drummer take is never replaced. */
inline Take* untouchedDrummerTake(Region& region) {
    keepEditsInActiveTake(region);   // an edit made since generation relabels the take "(edited)"
    for (auto& t : region.takes)
        if (t.takeId == region.activeTakeId && !t.drummerRecipe.styleId.empty()
            && t.label.find("(edited)") == std::string::npos) return &t;
    return nullptr;
}

/** What a generation produced besides notes -- for the command's result message. */
struct DrummerOutcome {
    std::string createdTakeId;
    std::vector<std::string> missing;   ///< pieces the kit lacks, left out
    std::string followNote;             ///< "Following Bass (92% ...)." or why it did not follow
};

/** F65 s2: read the part this take should follow (range = the drummer region's span)
    and record what was heard on the recipe. "" = fine; otherwise the command refuses. */
inline std::string readFollow(const ProjectState& project, const Region& region, DrummerRecipe& recipe,
                              std::optional<FollowReading>& reading, std::string& note) {
    if (recipe.followTrackId.empty()) return {};
    const Track* source = nullptr;
    for (const auto& t : project.tracks) if (t.id == recipe.followTrackId) source = &t;
    if (source == nullptr) return "Follow track not found: " + recipe.followTrackId;
    recipe.followStartBeat = region.startBeat;
    recipe.followEndBeat = region.startBeat + region.lengthBeats;
    reading = readFollowedPart(project, *source, recipe.followStartBeat, recipe.followEndBeat, region.startBeat);
    recipe.followRevision = reading->revision;
    recipe.followConfidence = reading->confidence;
    recipe.followUsed = reading->refusal.empty();
    const auto percent = std::to_string(static_cast<int>(std::lround(reading->confidence * 100)));
    note = reading->refusal.empty() ? "Following " + source->name + " (" + percent + "% of its hits on the beat grid)."
                                    : "Not following " + source->name + ": " + reading->refusal + " The drummer kept its own pattern.";
    return {};
}

/** Generate notes into `region` and play them. `refine` = a settings tweak: it rewrites
    the untouched drummer take being heard instead of piling up a take per nudge.
    Otherwise (Generate, Another take, or nothing safe to refine) a new take is added
    and selected; the old notes become a take first, so nothing is lost. */
inline std::string addDrummerTake(ProjectState& project, Track& track, Region& region, DrummerRecipe recipe,
                                  bool fillEveryBar, bool refine, DrummerOutcome& outcome) {
    std::optional<FollowReading> reading;
    const auto followError = readFollow(project, region, recipe, reading, outcome.followNote);
    if (!followError.empty()) return followError;
    Take* target = refine ? untouchedDrummerTake(region) : (keepEditsInActiveTake(region), nullptr);
    if (auto refusal = fitTrackToKit(track, recipe.styleId, target); !refusal.empty()) return refusal;
    auto result = DrummerPatternEngine::generate(recipe, region.lengthBeats, beatsPerBar(project), project.nextNoteId,
                                                 fillEveryBar, reading ? &*reading : nullptr);
    if (!result.refusal.empty()) return result.refusal;
    outcome.missing = result.missingPieces;
    if (target == nullptr) {
        if (region.takes.empty() && !region.midiNotes.empty()) retainOriginalTake(region, "Before the drummer");
        Take take;
        do { take.takeId = "take_" + std::to_string(project.nextTakeId++); } while (takeById(region, take.takeId));
        take.label = takeLabel(region, recipe);
        take.source = TakeSource::Generated;
        take.createdAtMs = juce::Time::currentTimeMillis();
        region.takes.push_back(take);
        target = &region.takes.back();
    }
    target->midiNotes = std::move(result.notes);
    target->capturedLengthBeats = region.lengthBeats;
    target->drummerRecipe = recipe;
    region.clipStartBeat = 0.0;
    applyTakeWindow(region, *target, 0.0);
    outcome.createdTakeId = target->takeId;
    return {};
}

/** The command's result message: what it followed (or why not) and what the kit lacked. Never an error. */
inline std::string outcomeNote(const DrummerOutcome& outcome) {
    std::string text = outcome.followNote;
    if (!outcome.missing.empty()) {
        text += std::string(text.empty() ? "" : " ") + "Not on this kit, so left out:";
        for (size_t i = 0; i < outcome.missing.size(); ++i) text += (i ? ", " : " ") + outcome.missing[i];
        text += ".";
    }
    return text;
}

/** Push the changed track to the audio engine; on failure the caller restores. */
inline bool syncEngine(ProjectState& project, AudioEngine* engine, std::string& error) {
    if (engine == nullptr) return true;
    if (!syncEngineTracks(project, *engine, &error)) return false;
    syncEngineMidiNotes(project, *engine);
    return true;
}

} // namespace drummer_cmd

/** Change how the drummer plays; optionally make a new take in one region at once. */
class SetDrummerDirectionCommand : public DescriptiveCommand {
public:
    SetDrummerDirectionCommand(AudioEngine* engine, std::string trackId, DrummerDirectionChange change, std::string regionId = {})
        : mEngine(engine), mTrackId(std::move(trackId)), mChange(std::move(change)), mRegionId(std::move(regionId)) {}

    bool execute(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track || track->type != TrackType::Drummer) { mErrorMsg = "Track '" + mTrackId + "' is not a Drummer track."; return false; }
        mErrorMsg = drummer_cmd::directionRefusal(mChange);
        if (!mErrorMsg.empty()) return false;
        mOldTrack = *track;
        if (mChange.style) {
            // The take this change will refine in place no longer counts: it is being replaced.
            const Take* replacing = nullptr;
            for (auto& r : track->regions)
                if (!mRegionId.empty() && r.id == mRegionId && !mChange.seed) replacing = drummer_cmd::untouchedDrummerTake(r);
            mErrorMsg = drummer_cmd::fitTrackToKit(*track, *mChange.style, replacing);
            if (!mErrorMsg.empty()) { *track = mOldTrack; return false; }
        }
        if (const Region* region = regionOnTrack(*track)) drummer_cmd::adoptTakeDirection(*track, *region);
        drummer_cmd::applyDirection(*track, mChange);
        if (!mRegionId.empty() && !regenerate(project, *track)) { *track = mOldTrack; return false; }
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

    std::string getName() const override { return mRegionId.empty() ? "Set Drummer" : "New Drummer Take"; }
    std::string getCreatedId() const override { return mOutcome.createdTakeId; }
    std::string getResultMessage() const override { return drummer_cmd::outcomeNote(mOutcome); }
    const std::vector<std::string>& missingPieces() const { return mOutcome.missing; }
    const std::string& followNote() const { return mOutcome.followNote; }

private:
    const Region* regionOnTrack(const Track& track) const {
        for (const auto& r : track.regions) if (!mRegionId.empty() && r.id == mRegionId) return &r;
        return nullptr;
    }

    bool regenerate(ProjectState& project, Track& track) {
        auto it = std::find_if(track.regions.begin(), track.regions.end(), [&](const Region& r) { return r.id == mRegionId; });
        if (it == track.regions.end()) { mErrorMsg = "Region '" + mRegionId + "' is not on this drummer track."; return false; }
        // A new seed IS "Another take": a new choice to compare. Any other change refines.
        const bool refine = !mChange.seed.has_value();
        mErrorMsg = drummer_cmd::addDrummerTake(project, track, *it, DrummerPatternEngine::recipeFromTrack(track), false, refine, mOutcome);
        return mErrorMsg.empty();
    }

    AudioEngine* mEngine;
    std::string mTrackId;
    DrummerDirectionChange mChange;
    std::string mRegionId;
    Track mOldTrack;
    drummer_cmd::DrummerOutcome mOutcome;
};

/** The pre-F65 slider command, kept for older callers. It now re-generates only the
    drummer region that is SELECTED (if any) -- never every region on the track. */
class SetDrummerTrackParamsCommand : public SetDrummerDirectionCommand {
public:
    SetDrummerTrackParamsCommand(AudioEngine* engine, std::string trackId, std::string style, float intensity, float complexity,
                                 std::string regionId = {})
        : SetDrummerDirectionCommand(engine, trackId, makeChange(std::move(style), intensity, complexity), std::move(regionId)) {}
    std::string getName() const override { return "Set Drummer Params"; }

private:
    static DrummerDirectionChange makeChange(std::string style, float intensity, float complexity) {
        DrummerDirectionChange c;
        c.style = std::move(style);
        c.intensity = std::clamp(intensity, 0.0f, 1.0f);
        c.complexity = std::clamp(complexity, 0.0f, 1.0f);
        return c;
    }
};

/** F39's agent command: choose a style (and a part to follow). */
class SetDrummerCharacterCommand : public SetDrummerDirectionCommand {
public:
    SetDrummerCharacterCommand(const std::string& trackId, const std::string& characterId, const std::string& followTrackId = "")
        : SetDrummerDirectionCommand(nullptr, trackId, makeChange(characterId, followTrackId)) {}
    std::string getName() const override { return "Set Drummer Character"; }

private:
    static DrummerDirectionChange makeChange(const std::string& characterId, const std::string& followTrackId) {
        DrummerDirectionChange c;
        c.style = characterId;
        c.followTrackId = followTrackId;
        return c;
    }
};

/** Generate a take into a region (made here if it does not exist yet). */
class GenerateDrummerPatternCommand : public DescriptiveCommand {
public:
    GenerateDrummerPatternCommand(AudioEngine* engine, std::string trackId, std::string regionId, double startBeat, double lengthBeats, bool isFill = false)
        : mEngine(engine), mTrackId(std::move(trackId)), mRegionId(std::move(regionId)), mStartBeat(startBeat), mLengthBeats(lengthBeats), mIsFill(isFill) {}

    GenerateDrummerPatternCommand(const std::string& trackId, const std::string& characterId, double durationBeats = 16.0, const std::string& followTrackId = "")
        : mEngine(nullptr), mTrackId(trackId), mStartBeat(0.0), mLengthBeats(durationBeats), mCharacterId(characterId), mFollowTrackId(followTrackId) {}

    bool execute(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track || track->type != TrackType::Drummer) { mErrorMsg = "Track with ID '" + mTrackId + "' is not a Drummer track."; return false; }
        if (!admitRegionId(project)) return false;
        mOldTrack = *track;
        Region* region = findOrCreateRegion(project, *track);
        if (region == nullptr || !generateInto(project, *track, *region)) { *track = mOldTrack; return false; }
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

    std::string getName() const override { return mIsFill ? "Generate Drum Fill" : "Generate Drum Pattern"; }
    std::string getResultMessage() const override { return drummer_cmd::outcomeNote(mOutcome); }
    /** The region the take went into (made or found) -- what an agent asked "what did you make?" needs. */
    std::string getCreatedId() const override { return mCreatedRegionId.empty() ? mTargetRegionId : mCreatedRegionId; }
    std::string getCreatedTakeId() const { return mOutcome.createdTakeId; }
    const std::vector<std::string>& missingPieces() const { return mOutcome.missing; }
    const std::string& followNote() const { return mOutcome.followNote; }
    /** For this take only: a style other than the track's, and/or a part to follow ("" = unchanged). */
    void setStyleAndFollow(std::string styleId, std::string followTrackId) {
        mCharacterId = std::move(styleId);
        mFollowTrackId = std::move(followTrackId);
    }

private:
    /** A region id that belongs to another track is never overwritten. */
    bool admitRegionId(ProjectState& project) {
        if (mRegionId.empty()) return true;
        auto [owner, region] = findRegion(project, mRegionId);
        if (region == nullptr || (owner && owner->id == mTrackId)) return true;
        mErrorMsg = (owner && owner->type != TrackType::Drummer) ? "Cannot overwrite non-drummer region with ID '" + mRegionId + "'."
                                                                 : "Region '" + mRegionId + "' exists on track '" + (owner ? owner->id : "") + "' (not the target track).";
        return false;
    }

    Region* findOrCreateRegion(ProjectState& project, Track& track) {
        for (auto& r : track.regions) if (!mRegionId.empty() && r.id == mRegionId) return &r;
        if (mRegionId.empty())
            for (auto& r : track.regions) if (std::abs(r.startBeat - mStartBeat) < 0.001) return &r;
        if (!(mLengthBeats > 0.0)) { mErrorMsg = "A drum part needs a length."; return nullptr; }
        if (mCreatedRegionId.empty()) mCreatedRegionId = mRegionId.empty() ? "rgn_" + std::to_string(project.nextRegionId++) : mRegionId;
        updateNextRegionIdFromId(project, mCreatedRegionId);
        Region r{mCreatedRegionId, RegionType::Midi, mIsFill ? "Drum Fill" : "Drum Pattern", mStartBeat, mLengthBeats, "", {}};
        track.regions.push_back(r);
        return &track.regions.back();
    }

    bool generateInto(ProjectState& project, Track& track, Region& region) {
        auto recipe = DrummerPatternEngine::recipeFromTrack(track);
        if (!mCharacterId.empty()) {
            const auto* style = DrummerCharacterRegistry::getInstance().findCharacter(mCharacterId);
            recipe.styleId = style ? style->id : mCharacterId;   // unknown: generate() refuses, naming it
            recipe.styleVersion = style ? style->version : 0;
        }
        if (!mFollowTrackId.empty()) recipe.followTrackId = mFollowTrackId;
        mTargetRegionId = region.id;
        mErrorMsg = drummer_cmd::addDrummerTake(project, track, region, recipe, mIsFill, false, mOutcome);
        return mErrorMsg.empty();
    }

    AudioEngine* mEngine;
    std::string mTrackId, mRegionId;
    double mStartBeat{0.0}, mLengthBeats{16.0};
    bool mIsFill{false};
    std::string mCharacterId, mFollowTrackId;
    std::string mCreatedRegionId, mTargetRegionId;
    Track mOldTrack;
    drummer_cmd::DrummerOutcome mOutcome;
};

/** Keep the take you are hearing; the other tries are deleted (one Undo brings them back). */
class KeepDrummerTakeCommand : public DescriptiveCommand {
public:
    explicit KeepDrummerTakeCommand(std::string regionId) : mRegionId(std::move(regionId)) {}

    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region || !track || track->type != TrackType::Drummer) { mErrorMsg = "Region '" + mRegionId + "' is not a drummer region."; return false; }
        if (region->takes.size() < 2) { mErrorMsg = "There is only one take here -- nothing else to throw away."; return false; }
        mOriginal = *region;
        keepEditsInActiveTake(*region);
        std::vector<Take> kept;
        for (auto& t : region->takes) if (t.takeId == region->activeTakeId) kept.push_back(t);
        if (kept.empty()) { *region = mOriginal; mErrorMsg = "No take is selected in this region."; return false; }
        region->takes = std::move(kept);
        return true;
    }

    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) return false;
        *region = mOriginal;
        return true;
    }

    std::string getName() const override { return "Keep Drummer Take"; }

private:
    std::string mRegionId;
    Region mOriginal;
};

} // namespace MusiqueBox
