/**
 * PatchControlModel.h
 * F67 stage 1: the data a patch's musician-facing controls are made of.
 *
 * A patch (assets/presets/*.json) can carry a handful of controls -- "Tone", "Room",
 * a two-way "Space" pad -- each of which moves one or more real parameters of the
 * patch's own effects (or the built-in synth's envelope). When a patch is chosen,
 * its controls are copied onto the Track as a PatchControlSet and saved with the song.
 *
 * This file holds only the plain types and the curve arithmetic, with no knowledge of
 * Tracks, so StateModels.h can include it. Finding a target on a track, checking it
 * and writing it lives in PatchControls.h. Reading a patch file lives in
 * PatchControlCatalogue.h. Thread use: main thread only (state, never the audio thread).
 */
#pragma once
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace MusiqueBox {

/** What a person touches: a knob (0..1), an on/off toggle, or a pad (x and y, each 0..1). */
enum class PatchControlKind { Knob, Toggle, Pad };

inline const char* patchControlKindName(PatchControlKind kind) {
    switch (kind) {
        case PatchControlKind::Toggle: return "toggle";
        case PatchControlKind::Pad: return "pad";
        case PatchControlKind::Knob: default: return "knob";
    }
}

/** "knob" / "toggle" / "pad" -> kind. False for anything else (the caller names it). */
inline bool parsePatchControlKind(const std::string& text, PatchControlKind& out) {
    if (text == "knob") { out = PatchControlKind::Knob; return true; }
    if (text == "toggle") { out = PatchControlKind::Toggle; return true; }
    if (text == "pad") { out = PatchControlKind::Pad; return true; }
    return false;
}

/** One parameter a control moves, and how a control position becomes its value. */
struct PatchControlTarget {
    // On a track: "fx_12:peak_gain" (an effect's parameter, the same id automation
    // uses) or "synth:attack". Empty when the patch's target could not be bound.
    std::string parameterId;
    // What the patch file said ("effect 2 (EQ): peak_gain"), so an unavailable target
    // can still say what it was meant to move.
    std::string authored;
    int axis{0};                    // 0 = knob / toggle / pad x; 1 = pad y
    float minValue{0.0f};           // the value at position 0
    float maxValue{1.0f};           // the value at position 1 (may be below minValue)
    std::string curve{"linear"};    // "linear", "exponential" or "smooth"
    // Set when the target could not be bound to the track at all (e.g. the patch
    // names an effect it does not have). Never cleared by re-pointing elsewhere.
    std::string unboundReason;
};

/** One musician-facing control and the parameters it moves. */
struct PatchControl {
    std::string id;                 // "tone" -- stable, used by the agent and the lanes
    std::string label;              // "Tone"
    std::string purpose;            // what you hear: "Darker to brighter"
    PatchControlKind kind{PatchControlKind::Knob};
    std::string xLabel;             // pad only: what left-right does ("Room")
    std::string yLabel;             // pad only: what down-up does ("Shimmer")
    float value{0.5f};              // knob / toggle / pad x position, 0..1
    float valueY{0.5f};             // pad y position, 0..1
    float defaultValue{0.5f};
    float defaultValueY{0.5f};
    float smoothingMs{40.0f};       // how long the heard value takes to glide (time constant)
    std::vector<PatchControlTarget> targets;
};

/** The controls a track carries, copied from its patch. Versioned data. */
struct PatchControlSet {
    static constexpr int kSchema = 1;
    int schema{kSchema};
    std::string patchName;          // the patch that authored them ("Bright Grand")
    int catalogueVersion{0};        // the patch file's "controls_version"
    int mapRevision{0};             // +1 on every map edit, so two saves of a map can be told apart
    std::vector<PatchControl> controls;
};

/** Limits a set may not exceed (a patch file or a song file is untrusted input). */
namespace PatchControlLimits {
    constexpr int kMaxControlsPerSet = 16;
    constexpr int kMaxTargetsPerControl = 8;
    constexpr float kMinSmoothingMs = 0.0f;
    constexpr float kMaxSmoothingMs = 2000.0f;
}

/** Empty when the curve and range can be used; otherwise why not, in words. */
inline std::string controlCurveProblem(const PatchControlTarget& target) {
    if (!std::isfinite(target.minValue) || !std::isfinite(target.maxValue))
        return "its range is not a pair of numbers";
    if (target.curve == "linear" || target.curve == "smooth") return {};
    if (target.curve != "exponential") return "its curve '" + target.curve + "' is not linear, exponential or smooth";
    // Equal ratios need both ends on the same side of zero, and not at zero.
    if (target.minValue <= 0.0f || target.maxValue <= 0.0f)
        return "an exponential curve needs both ends above zero";
    return {};
}

/**
 * The value a control position gives a target.
 * Input: a usable target (controlCurveProblem empty) and a position (clamped to 0..1).
 * Output: linear = straight line; exponential = equal ratios per equal turn (right for
 * Hz and ms, which the ear hears in ratios); smooth = gentle at both ends (smoothstep).
 */
inline float applyControlCurve(const PatchControlTarget& target, float position) {
    const double t = std::clamp(static_cast<double>(std::isfinite(position) ? position : 0.0f), 0.0, 1.0);
    const double lo = target.minValue, hi = target.maxValue;
    if (target.curve == "exponential") return static_cast<float>(lo * std::pow(hi / lo, t));
    if (target.curve == "smooth") return static_cast<float>(lo + (hi - lo) * (t * t * (3.0 - 2.0 * t)));
    return static_cast<float>(lo + (hi - lo) * t);
}

/** The position this control is at for one axis (a toggle reads as exactly 0 or 1). */
inline float controlPosition(const PatchControl& control, int axis) {
    const float raw = axis == 1 ? control.valueY : control.value;
    if (control.kind == PatchControlKind::Toggle) return raw >= 0.5f ? 1.0f : 0.0f;
    return std::clamp(raw, 0.0f, 1.0f);
}

/** The control in a set with this id, or nullptr. */
inline const PatchControl* findPatchControl(const PatchControlSet& set, const std::string& id) {
    for (const auto& control : set.controls)
        if (control.id == id) return &control;
    return nullptr;
}

inline PatchControl* findPatchControl(PatchControlSet& set, const std::string& id) {
    for (auto& control : set.controls)
        if (control.id == id) return &control;
    return nullptr;
}

/** The automation lane id that carries a control's recorded motion for one axis. */
inline std::string patchControlLaneId(const PatchControl& control, int axis) {
    if (control.kind != PatchControlKind::Pad) return "control:" + control.id;
    return "control:" + control.id + (axis == 1 ? ":y" : ":x");
}

} // namespace MusiqueBox
