/**
 * DrummerPatternEngine.h
 * Turns a drummer DIRECTION (a DrummerRecipe: style, Soft..Loud, Simple..Busy,
 * swing, fills, which kit families play, seed) into MIDI notes on a real kit.
 *
 * F65 rewrite. How a bar is played:
 *   1. Take the style's groove lanes (DrummerCharacterRegistry.h). When Loud, its
 *      "intense" lanes replace the matching ones; in a varied bar (chosen by the
 *      seed, never bar 1) its "variation" lanes do.
 *   2. Each step plays if its importance clears the Simple..Busy threshold, so a
 *      simpler part loses its least important hits first and keeps the backbeat.
 *   3. Swing moves the off-beat eighths (or sixteenths) later, up to a 2:1 triplet
 *      feel; push/pull moves the whole part ahead of or behind the beat.
 *   4. At section ends a fill replaces the last beat or two -- never outside the
 *      region -- and the next downbeat gets a crash.
 *   5. Each piece becomes a key on the style's kit (DrumKits.h). A family switched
 *      off plays nothing at all; a piece the kit lacks is left out and NAMED.
 *
 * Determinism: every random choice comes from hash(seed, bar, lane, step), not
 * from note ids or a clock. The same recipe and generator version give identical
 * notes, which is what lets a kept take be trusted and a seed be shared.
 *
 * Thread use: message thread only (generation is synchronous; there is no drummer job). Allocates.
 * Never called from the audio thread.
 */
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>
#include <state/StateModels.h>
#include <state/DrumKits.h>
#include <state/DrummerCharacterRegistry.h>
#include <state/DrummerFollower.h>

namespace MusiqueBox {

/** Bump when the same recipe would produce different notes. Kept takes record it. */
inline constexpr int kDrummerGeneratorVersion = 1;

/** What a generation produced, and what it could not do (each named, for the status line). */
struct DrummerResult {
    std::vector<MidiNote> notes;
    std::vector<std::string> missingPieces;   ///< "Clap" -- in the style, not on this kit
    std::string refusal;                      ///< non-empty = nothing was generated, and why
};

namespace drummer_gen {

/** A repeatable 0..1 dice roll for one (seed, bar, lane, step). Same inputs, same roll. */
inline float roll(uint32_t seed, int bar, int lane, int step) {
    uint32_t h = seed * 0x9E3779B1u ^ static_cast<uint32_t>(bar) * 0x85EBCA77u
               ^ static_cast<uint32_t>(lane) * 0xC2B2AE3Du ^ static_cast<uint32_t>(step) * 0x27D4EB2Fu;
    h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12; h *= 0x297A2D39u; h ^= h >> 15;
    return static_cast<float>(h & 0xFFFFFFu) / static_cast<float>(0x1000000u);
}

struct Context {
    const DrummerCharacter& style;
    const DrumKit& kit;
    const DrummerRecipe& recipe;
    double lengthBeats;
    int beatsPerBar;
    float swing;
    bool fillEveryBar;
    int& nextNoteId;
    DrummerResult& out;
    const FollowReading* follow{nullptr};   ///< F65 s2: the part being followed, or none
};

/** Simple (0) keeps only importance 9; Busy (1) plays everything down to 1. */
inline int importanceThreshold(float complexity) {
    return 9 - static_cast<int>(std::lround(std::clamp(complexity, 0.0f, 1.0f) * 8.0f));
}

/** How hard a hit is: importance sets the accent, Soft..Loud scales it, the style humanises it. */
inline float velocityFor(const Context& c, DrumPiece piece, int importance, float dice) {
    const float loud = std::clamp(c.recipe.intensity, 0.0f, 1.0f);
    const float human = (dice - 0.5f) * 2.0f * c.style.velocityVar;
    if (piece == DrumPiece::Ghost) return std::clamp(0.16f + 0.12f * loud + human * 0.5f, 0.05f, 0.4f);
    const float accent = 0.42f + 0.065f * static_cast<float>(importance);
    return std::clamp(accent * (0.55f + 0.45f * loud) + human, 0.05f, 1.0f);
}

/** Where a step lands in beats inside its bar, after swing. Only off-beat notes move. */
inline double swungOffset(const Context& c, int step) {
    const bool eighthGrid = c.style.swingGrid == 8;
    const bool offBeat = eighthGrid ? (step % 4 == 2) : (step % 2 == 1);
    if (!offBeat) return step / 4.0;
    const double pairLength = eighthGrid ? 1.0 : 0.5;     // beats in one long+short pair
    return step / 4.0 + c.swing * (2.0 / 3.0 - 0.5) * pairLength;
}

/** A family switched off plays nothing; a piece missing from the kit is named once. */
inline bool pieceAllowed(Context& c, DrumPiece piece, bool reportMissing) {
    if (!drumGroupEnabled(c.recipe.groups, drumPieceInfo(piece).group)) return false;
    if (c.kit.keyFor(piece) >= 0) return true;
    const std::string label = drumPieceInfo(piece).label;
    auto& missing = c.out.missingPieces;
    if (reportMissing && std::find(missing.begin(), missing.end(), label) == missing.end()) missing.push_back(label);
    return false;
}

inline void emit(Context& c, DrumPiece piece, double beat, float velocity) {
    // A hit pushed past the region's end belongs to the NEXT region's downbeat: drop it.
    // (Clamping it to the end used to stack it right on top of that downbeat -- a doubled hit.)
    // The kick holds the grid; the rest of the kit leans behind or ahead of it. Pushing the
    // kick too left every part starting on silence -- its downbeat sat late (F65 s3).
    if (piece != DrumPiece::Kick) beat = std::max(0.0, beat + c.style.pushPull);
    if (beat >= c.lengthBeats) return;
    MidiNote note;
    note.id = "n_" + std::to_string(c.nextNoteId++);
    note.pitch = c.kit.keyFor(piece);
    note.startBeat = beat;
    // The kit's samples are one-shots, so length only matters to editors and to note-off --
    // which must come before the region ends, or a cymbal is left hanging.
    note.lengthBeats = std::min(0.25, c.lengthBeats - beat);
    note.velocity = velocity;
    c.out.notes.push_back(note);
}

/** Replace any lane in `base` whose piece also appears in `over` (an all-rest lane removes it). */
inline void overrideLanes(std::vector<DrummerLane>& base, const std::vector<DrummerLane>& over) {
    for (const auto& lane : over) {
        auto it = std::find_if(base.begin(), base.end(), [&](const DrummerLane& l) { return l.piece == lane.piece; });
        if (it != base.end()) *it = lane;
        else base.push_back(lane);
    }
}

/** The followed part's strong hits in this bar, as sixteenth steps (swing undone). */
inline std::vector<bool> followedSteps(const Context& c, int bar) {
    std::vector<bool> steps(static_cast<size_t>(c.beatsPerBar * 4), false);
    if (c.follow == nullptr || c.follow->onsets.empty()) return steps;
    // "Strong" = within 80% of the part's loudest hit: an evenly played part is followed
    // on every hit, an accented one only on its accents.
    float loudest = 0.0f;
    for (const auto& o : c.follow->onsets) loudest = std::max(loudest, o.strength);
    const double barStart = static_cast<double>(bar) * c.beatsPerBar;
    for (const auto& o : c.follow->onsets) {
        if (o.strength < 0.8f * loudest || o.beat < barStart - 0.1 || o.beat >= barStart + c.beatsPerBar - 0.1) continue;
        for (int step = 0; step < static_cast<int>(steps.size()); ++step)
            if (std::abs(barStart + swungOffset(c, step) - o.beat) <= 0.07) steps[static_cast<size_t>(step)] = true;
    }
    return steps;
}

inline bool isAccentPiece(DrumPiece p) {
    return p == DrumPiece::ClosedHat || p == DrumPiece::OpenHat || p == DrumPiece::Ride || p == DrumPiece::Shaker;
}

/** The follow rule (DrummerFollower.h): kick follows the part's strong hits, never on 2 or 4;
    optional kicks the part does not support go; hats/ride/shaker accent where the part hits. */
inline void applyFollow(const Context& c, int bar, std::vector<DrummerLane>& lanes) {
    const auto hits = followedSteps(c, bar);
    if (std::none_of(hits.begin(), hits.end(), [](bool b) { return b; })) return;
    auto kick = std::find_if(lanes.begin(), lanes.end(), [](const DrummerLane& l) { return l.piece == DrumPiece::Kick; });
    for (int step = 0; step < static_cast<int>(hits.size()) && step < kDrummerStepsPerBar; ++step) {
        const bool hit = hits[static_cast<size_t>(step)];
        const bool backbeat = step % 8 == 4;   // beats 2 and 4 belong to the snare
        if (kick != lanes.end()) {
            auto& k = kick->steps[static_cast<size_t>(step)];
            if (hit && !backbeat) k = std::max(k, 9);
            else if (k < 9) k = 0;
        }
        for (auto& lane : lanes)
            if (hit && isAccentPiece(lane.piece) && lane.steps[static_cast<size_t>(step)] > 0) lane.steps[static_cast<size_t>(step)] = 9;
    }
}

/** The lanes one bar plays: groove, then Loud's lanes, then the seed's variation, then the follow rule. */
inline std::vector<DrummerLane> lanesForBar(const Context& c, int bar) {
    auto lanes = c.style.groove;
    if (c.recipe.intensity >= 0.65f) overrideLanes(lanes, c.style.intense);
    const float varyChance = 0.15f + 0.35f * c.recipe.complexity;
    if (bar > 0 && !c.style.variation.empty() && roll(c.recipe.seed, bar, 999, 0) < varyChance)
        overrideLanes(lanes, c.style.variation);
    applyFollow(c, bar, lanes);
    return lanes;
}

/** Play one bar's groove, stopping where a fill takes over (fillFrom, in song beats). */
inline void playGrooveBar(Context& c, int bar, double fillFrom) {
    const int threshold = importanceThreshold(c.recipe.complexity);
    const double barStart = static_cast<double>(bar) * c.beatsPerBar;
    const auto lanes = lanesForBar(c, bar);
    for (size_t li = 0; li < lanes.size(); ++li) {
        const auto& lane = lanes[li];
        if (lane.isEmpty() || !pieceAllowed(c, lane.piece, true)) continue;
        for (int step = 0; step < c.beatsPerBar * 4; ++step) {
            const int importance = lane.steps[static_cast<size_t>(step % kDrummerStepsPerBar)];
            const double beat = barStart + swungOffset(c, step);
            if (importance == 0 || importance < threshold || beat >= fillFrom || beat >= c.lengthBeats) continue;
            emit(c, lane.piece, beat, velocityFor(c, lane.piece, importance, roll(c.recipe.seed, bar, static_cast<int>(lane.piece), step)));
        }
    }
}

/** The fill's beats in this bar, or {end, end} for no fill. Fills sit at section/cycle ends. */
inline std::pair<double, double> fillWindow(const Context& c, int bar, int bars) {
    const double barEnd = std::min(static_cast<double>(bar + 1) * c.beatsPerBar, c.lengthBeats);
    if (c.recipe.fills <= 0.0f && !c.fillEveryBar) return {barEnd, barEnd};
    const int period = c.recipe.fills > 0.5f ? 4 : 8;
    const bool sectionEnd = c.fillEveryBar || bar == bars - 1 || (bar + 1) % period == 0;
    if (!sectionEnd) return {barEnd, barEnd};
    const double length = (c.recipe.fills > 0.75f || c.fillEveryBar) ? 2.0 : 1.0;
    return {std::max(static_cast<double>(bar) * c.beatsPerBar, barEnd - length), barEnd};
}

/** The pieces a fill of this kind uses, in playing order -- or empty when none are allowed. */
inline std::vector<DrumPiece> fillPieces(Context& c, const std::string& kind) {
    using P = DrumPiece;
    std::vector<DrumPiece> chosen;
    const std::vector<DrumPiece> wanted = kind == "congas" ? std::vector<P>{P::CongaHigh, P::CongaMute, P::CongaLow}
                                        : kind == "toms"   ? std::vector<P>{P::TomHigh, P::TomMid, P::TomLow}
                                                           : std::vector<P>{P::Snare};
    for (auto piece : wanted) if (pieceAllowed(c, piece, false)) chosen.push_back(piece);
    if (chosen.empty() && kind != "snare_roll") return fillPieces(c, "snare_roll");   // toms off: a snare roll instead
    return chosen;
}

/** Sixteenths across the fill, rising in force; the seed picks which of two shapes. */
inline bool playFill(Context& c, int bar, double from, double to) {
    const auto pieces = fillPieces(c, c.style.fill);
    if (pieces.empty() || to - from < 0.25) return false;
    const int count = static_cast<int>(std::lround((to - from) * 4.0));
    const bool alternate = roll(c.recipe.seed, bar, 777, 0) < 0.5f && pieceAllowed(c, DrumPiece::Snare, false);
    for (int i = 0; i < count; ++i) {
        const bool snareHit = alternate && (i % 4 < 2) && c.style.fill == "toms";
        const auto piece = snareHit ? DrumPiece::Snare : pieces[static_cast<size_t>(i * static_cast<int>(pieces.size()) / count)];
        const float rise = 0.55f + 0.4f * static_cast<float>(i) / std::max(1, count - 1);
        emit(c, piece, from + i * 0.25, std::clamp(rise * (0.6f + 0.4f * c.recipe.intensity), 0.05f, 1.0f));
    }
    return true;
}

/** A crash marks a section's first downbeat when Loud, and the downbeat after every fill. */
inline void playCrash(Context& c, double beat) {
    if (beat < c.lengthBeats && pieceAllowed(c, DrumPiece::Crash, false))
        emit(c, DrumPiece::Crash, beat, std::clamp(0.7f + 0.3f * c.recipe.intensity, 0.05f, 1.0f));
}

/** Two hits of one drum closer than a 32nd note are one hit doubled (a style's crash
    lane meeting a section crash, say). Keep the louder; a drummer has one stick per drum. */
inline void removeDoubledHits(std::vector<MidiNote>& notes) {
    std::stable_sort(notes.begin(), notes.end(), [](const MidiNote& a, const MidiNote& b) {
        return a.pitch != b.pitch ? a.pitch < b.pitch : a.startBeat < b.startBeat; });
    std::vector<MidiNote> kept;
    for (const auto& n : notes) {
        if (!kept.empty() && kept.back().pitch == n.pitch && n.startBeat - kept.back().startBeat < 0.125) {
            if (n.velocity > kept.back().velocity) kept.back().velocity = n.velocity;
            continue;
        }
        kept.push_back(n);
    }
    notes.swap(kept);
}

inline void playAllBars(Context& c) {
    const int bars = static_cast<int>(std::ceil(c.lengthBeats / c.beatsPerBar - 1e-9));
    if (c.recipe.intensity >= 0.6f) playCrash(c, 0.0);
    for (int bar = 0; bar < bars; ++bar) {
        const auto [from, to] = fillWindow(c, bar, bars);
        const bool filled = from < to && playFill(c, bar, from, to);
        playGrooveBar(c, bar, filled ? from : to + 1.0);
        if (filled) playCrash(c, static_cast<double>(bar + 1) * c.beatsPerBar);
    }
}

} // namespace drummer_gen

class DrummerPatternEngine {
public:
    struct DrummerStyleInfo {
        std::string id;
        std::string displayName;
        std::string description;
    };

    /** The styles a person can choose, in reading order. Empty when none loaded (said so by the UI). */
    static std::vector<DrummerStyleInfo> getAvailableStyles() {
        std::vector<DrummerStyleInfo> styles;
        for (const auto& c : DrummerCharacterRegistry::getInstance().getAllCharacters())
            styles.push_back({c.id, c.displayName, c.description});
        return styles;
    }

    /** The direction a drummer track holds now, as a recipe for its next take. */
    static DrummerRecipe recipeFromTrack(const Track& track) {
        DrummerRecipe r;
        r.generatorVersion = kDrummerGeneratorVersion;
        r.styleId = DrummerCharacterRegistry::getInstance().resolveId(track.drummerStyle);
        if (const auto* style = DrummerCharacterRegistry::getInstance().findCharacter(track.drummerStyle))
            r.styleVersion = style->version;
        r.intensity = track.drummerIntensity;
        r.complexity = track.drummerComplexity;
        r.swing = track.drummerSwing;
        r.fills = track.drummerFills;
        r.groups = track.drummerGroups;
        r.seed = track.drummerSeed;
        r.followTrackId = track.drummerFollowTrackId;
        return r;
    }

    /** THE generator. Every GUI button and agent tool reaches notes through here. */
    static DrummerResult generate(const DrummerRecipe& recipe, double lengthBeats, int beatsPerBar,
                                  int& nextNoteId, bool fillEveryBar = false, const FollowReading* follow = nullptr) {
        DrummerResult result;
        const auto* style = DrummerCharacterRegistry::getInstance().findCharacter(recipe.styleId);
        if (style == nullptr) { result.refusal = "No drummer style called '" + recipe.styleId + "' is installed."; return result; }
        return generate(*style, recipe, lengthBeats, beatsPerBar, nextNoteId, fillEveryBar, follow);
    }

    /** Same, from a style the caller supplies (tests, and user-authored styles later). */
    static DrummerResult generate(const DrummerCharacter& style, const DrummerRecipe& recipe, double lengthBeats,
                                  int beatsPerBar, int& nextNoteId, bool fillEveryBar = false,
                                  const FollowReading* follow = nullptr) {
        DrummerResult result;
        const auto* kit = findDrumKit(style.kit);
        if (kit == nullptr) { result.refusal = "The kit '" + style.kit + "' this style plays is not installed."; return result; }
        if (!(lengthBeats > 0.0) || !std::isfinite(lengthBeats)) { result.refusal = "A drum part needs a length."; return result; }
        const bool following = follow != nullptr && follow->refusal.empty();
        // The drummer swings as much as the part it follows (a straight part straightens it)
        // -- unless the person chose a swing. -1 = the part has too few off-beats to tell.
        const float ownSwing = (following && follow->swing >= 0.0) ? static_cast<float>(follow->swing) : style.swingAmount;
        const float swing = recipe.swing < 0.0f ? ownSwing : std::clamp(recipe.swing, 0.0f, 1.0f);
        drummer_gen::Context c{style, *kit, recipe, lengthBeats, std::clamp(beatsPerBar, 1, 16), swing,
                               fillEveryBar, nextNoteId, result, following ? follow : nullptr};
        drummer_gen::playAllBars(c);
        drummer_gen::removeDoubledHits(result.notes);
        std::stable_sort(result.notes.begin(), result.notes.end(),
                         [](const MidiNote& a, const MidiNote& b) { return a.startBeat < b.startBeat; });
        return result;
    }

    /** Pre-F65 call shape, kept for older callers: style id + the two original sliders. */
    static std::vector<MidiNote> generate(const std::string& style, float intensity, float complexity,
                                          double lengthBeats, int& nextNoteId, bool forceFill = false,
                                          const std::vector<MidiNote>& followNotes = {}) {
        DrummerRecipe r;
        r.styleId = style;
        r.intensity = intensity;
        r.complexity = complexity;
        auto notes = generate(r, lengthBeats, 4, nextNoteId, forceFill).notes;
        applyFollowTrackAlignment(notes, followNotes);
        return notes;
    }

    /** F39's follower, kept until F65 stage 2 replaces it: kick/snare snap to a nearby onset. */
    static void applyFollowTrackAlignment(std::vector<MidiNote>& notes, const std::vector<MidiNote>& followNotes) {
        if (followNotes.empty()) return;
        std::vector<double> onsets;
        for (const auto& fn : followNotes) onsets.push_back(fn.startBeat);
        std::sort(onsets.begin(), onsets.end());
        for (auto& n : notes) {
            if (n.pitch != 36 && n.pitch != 38) continue;
            for (double onset : onsets)
                if (std::abs(n.startBeat - onset) <= 0.35) { n.startBeat = onset; n.velocity = std::min(1.0f, n.velocity + 0.15f); break; }
        }
    }
};

} // namespace MusiqueBox
