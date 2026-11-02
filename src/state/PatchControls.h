/**
 * PatchControls.h
 * F67 stage 1: finding a patch control's targets on a track, writing them, and saying
 * truthfully what is there.
 *
 * How the pieces fit:
 *   PatchControlModel.h      the plain types and the curve arithmetic
 *   PatchControlCatalogue.h  reads "controls" out of a patch file
 *   PatchControls.h (this)   binds them to a track's real effects, resolves, applies
 *   PatchControlCommands.h   the commands (one Undo each) that GUI and agent both run
 *   ShadowState.h            saves the set and publishes resolveControl() to the agent
 *
 * The one precedence rule (plan §2.5): the last deliberate act on a parameter wins, and
 * the control says so. This file never decides who wins; it only reports, per target,
 * whether the track agrees with the control (`agrees`) and whether a lane is playing it
 * (`automated`). Thread use: main thread only.
 */
#pragma once
#include <array>
#include <cstdlib>
#include <map>
#include <set>
#include <state/StateModels.h>
#include <state/AutomationResolver.h>
#include <state/EffectMetadata.h>

namespace MusiqueBox {

/** The synth envelope settings a control may move, and the range each may take. */
struct SynthTargetRange { const char* id; float lo; float hi; };

inline const std::array<SynthTargetRange, 4>& synthTargetRanges() {
    // Seconds (attack/decay/release) and a level (sustain), matching what the engine
    // envelope accepts; wider than the old sliders so a patch's own 5 ms attack fits.
    static const std::array<SynthTargetRange, 4> ranges{{
        {"attack", 0.001f, 2.0f}, {"decay", 0.001f, 4.0f}, {"sustain", 0.0f, 1.0f}, {"release", 0.005f, 4.0f}}};
    return ranges;
}

/** Split "fx_12:peak_gain" into owner "fx_12" and parameter "peak_gain". False if no colon. */
inline bool splitParameterId(const std::string& id, std::string& owner, std::string& param) {
    const auto colon = id.rfind(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 >= id.size()) return false;
    owner = id.substr(0, colon);
    param = id.substr(colon + 1);
    return true;
}

/** Where one target lives on a track; `problem` says why it cannot be used, if it cannot. */
struct TargetSlot {
    InsertEffect* effect{nullptr};
    float* synthField{nullptr};
    std::string param;
    float lo{0.0f};
    float hi{1.0f};
    std::string problem;
};

namespace patch_control_detail {

/**
 * The id of a later, playing effect of the same built-in kind, or "".
 * WHY: AudioEngine::classifyBuiltInInserts keeps ONE effect of each kind per track (one
 * filter slot, one reverb...) and the last one wins. A control moving an earlier one would
 * change a number nobody hears -- so such a target is reported unavailable instead.
 */
inline std::string shadowingInsert(const Track& track, size_t index) {
    const auto& fx = track.inserts[index];
    if (fx.type == EffectType::VstPlugin) return {};
    for (size_t j = index + 1; j < track.inserts.size(); ++j) {
        const auto& later = track.inserts[j];
        const auto bypass = later.parameters.find("bypassed");
        const bool playing = bypass == later.parameters.end() || bypass->second <= 0.5f;
        if (later.type == fx.type && playing) return later.id;
    }
    return {};
}

inline float* synthField(Track& track, const std::string& param) {
    if (param == "attack") return &track.synthAttack;
    if (param == "decay") return &track.synthDecay;
    if (param == "sustain") return &track.synthSustain;
    if (param == "release") return &track.synthRelease;
    return nullptr;
}

inline TargetSlot locateSynth(Track& track, const std::string& param) {
    TargetSlot slot;
    slot.param = param;
    slot.synthField = synthField(track, param);
    if (slot.synthField == nullptr) { slot.problem = "the synth has no setting '" + param + "'"; return slot; }
    for (const auto& r : synthTargetRanges())
        if (param == r.id) { slot.lo = r.lo; slot.hi = r.hi; }
    return slot;
}

inline TargetSlot locateEffect(Track& track, const std::string& owner, const std::string& param) {
    TargetSlot slot;
    slot.param = param;
    size_t at = 0;
    for (size_t i = 0; i < track.inserts.size(); ++i)
        if (track.inserts[i].id == owner) { slot.effect = &track.inserts[i]; at = i; }
    if (slot.effect == nullptr) { slot.problem = "its effect " + owner + " is no longer on the track"; return slot; }
    if (auto later = shadowingInsert(track, at); !later.empty()) {
        slot.problem = "the engine plays only the last " + effectTypeToString(slot.effect->type)
                     + " on a track, and " + later + " comes after " + owner + ", so this one is not heard";
        slot.effect = nullptr;
        return slot;
    }
    if (param == "bypassed") { slot.lo = 0.0f; slot.hi = 1.0f; return slot; }
    const auto* meta = findParamMeta(slot.effect->type, param);
    if (meta == nullptr) {
        slot.problem = "a " + effectTypeToString(slot.effect->type) + " has no setting '" + param + "'";
        slot.effect = nullptr;
        return slot;
    }
    slot.lo = meta->minValue;
    slot.hi = meta->maxValue;
    return slot;
}

} // namespace patch_control_detail

/** Find a target ("fx_12:peak_gain" or "synth:attack") on a track. Changes nothing. */
inline TargetSlot locateTarget(Track& track, const std::string& parameterId) {
    std::string owner, param;
    if (!splitParameterId(parameterId, owner, param)) {
        TargetSlot slot;
        slot.problem = "'" + parameterId + "' does not name an effect setting or a synth setting";
        return slot;
    }
    if (owner == "synth") return patch_control_detail::locateSynth(track, param);
    return patch_control_detail::locateEffect(track, owner, param);
}

/** Why a target cannot be used on this track, or empty when it can. */
inline std::string patchTargetProblem(const Track& track, const PatchControlTarget& target) {
    if (!target.unboundReason.empty()) return target.unboundReason;
    if (auto curve = controlCurveProblem(target); !curve.empty()) return curve;
    auto slot = locateTarget(const_cast<Track&>(track), target.parameterId);   // read only
    if (!slot.problem.empty()) return slot.problem;
    const float lo = std::min(target.minValue, target.maxValue), hi = std::max(target.minValue, target.maxValue);
    if (lo < slot.lo - 1e-4f || hi > slot.hi + 1e-4f)
        return "its range " + std::to_string(target.minValue) + ".." + std::to_string(target.maxValue)
             + " goes outside what '" + slot.param + "' accepts (" + std::to_string(slot.lo) + ".." + std::to_string(slot.hi) + ")";
    return {};
}

/** The value a target has on the track right now. False when it cannot be found. */
inline bool readTargetValue(const Track& track, const std::string& parameterId, float& out) {
    auto slot = locateTarget(const_cast<Track&>(track), parameterId);   // read only
    if (!slot.problem.empty()) return false;
    if (slot.synthField != nullptr) { out = *slot.synthField; return true; }
    return readInsertParameter(*slot.effect, slot.param, out);
}

/** True when the track has an automation lane with points for this parameter. */
inline bool trackHasLaneFor(const Track& track, const std::string& parameterId) {
    for (const auto& lane : track.automationLanes)
        if (lane.parameterId == parameterId && !lane.points.empty()) return true;
    return false;
}

/** One target, as the panel and the agent are told about it (Rule 21: one function for both). */
struct ResolvedTarget {
    std::string parameterId;
    std::string authored;
    int axis{0};
    float implied{0.0f};     // what the control's position says it should be
    float actual{0.0f};      // what is on the track
    bool available{false};
    std::string reason;      // why not available
    bool agrees{false};      // actual == implied (false = set by hand since the control moved)
    bool automated{false};   // a lane plays this parameter during playback
};

/** Every target of a control, resolved against the track as it is now. Changes nothing. */
inline std::vector<ResolvedTarget> resolvePatchControl(const Track& track, const PatchControl& control) {
    std::vector<ResolvedTarget> out;
    for (const auto& target : control.targets) {
        ResolvedTarget r{target.parameterId, target.authored, target.axis};
        r.reason = patchTargetProblem(track, target);
        r.available = r.reason.empty();
        if (r.available) {
            r.implied = applyControlCurve(target, controlPosition(control, target.axis));
            readTargetValue(track, target.parameterId, r.actual);
            const float span = std::max(1e-6f, std::abs(target.maxValue - target.minValue));
            r.agrees = std::abs(r.actual - r.implied) <= span * 1e-4f;
            r.automated = trackHasLaneFor(track, target.parameterId);
        }
        out.push_back(std::move(r));
    }
    return out;
}

/**
 * Write the values a control's position implies onto every available target.
 * Unavailable targets are skipped -- never re-pointed. Side effect: changes `track`.
 * Returns how many parameters were written. (Defined in PatchControls.cpp: one file to
 * change, and rebuild, when the mapping itself is under test.)
 */
int applyPatchControl(Track& track, const PatchControl& control);

/**
 * The words shown under a control, and given to the agent as "status": unavailable (why),
 * automated, playing recorded motion, set by hand, or -- when it is in charge -- what you hear.
 * Rule 21: the panel and the agent read this one sentence.
 */
std::string patchControlStatusLine(const Track& track, const PatchControl& control);

/** Empty when the set is well formed; otherwise the first conflict, naming both sides. */
inline std::string patchControlMapConflict(const PatchControlSet& set) {
    std::map<std::string, std::string> owner;   // parameter id -> "Tone" (or "Space (up-down)")
    std::set<std::string> ids;
    for (const auto& control : set.controls) {
        if (control.id.empty()) return "a control has no id";
        if (!ids.insert(control.id).second) return "two controls are both called '" + control.id + "'";
        for (const auto& target : control.targets) {
            if (target.axis == 1 && control.kind != PatchControlKind::Pad)
                return "'" + control.label + "' is not a pad, so it has no up-down axis";
            if (target.parameterId.empty()) continue;   // unbound: nothing to fight over
            const std::string who = control.label + (control.kind == PatchControlKind::Pad ? (target.axis ? " (up-down)" : " (left-right)") : "");
            auto [it, fresh] = owner.emplace(target.parameterId, who);
            if (!fresh) return who + " and " + it->second + " would both move " + target.parameterId
                              + "; one parameter can follow only one control";
        }
    }
    return {};
}

/**
 * Turn a patch's own references ("insert:2:peak_gain" = the patch's 2nd effect) into the
 * ids that effect got on this track ("fx_31:peak_gain"). `patchInsertIds` lists the
 * track ids of the patch's effects in the patch's order. A reference to an effect the
 * patch does not have is kept, unbound, with the reason -- never pointed elsewhere.
 */
inline void bindPatchControls(PatchControlSet& set, const std::vector<std::string>& patchInsertIds) {
    for (auto& control : set.controls)
        for (auto& target : control.targets) {
            const std::string prefix = "insert:";
            if (target.parameterId.rfind(prefix, 0) != 0) continue;   // synth:..., already bound
            std::string owner, param;
            splitParameterId(target.parameterId, owner, param);
            const int n = std::atoi(owner.substr(prefix.size()).c_str());
            if (n < 1 || n > static_cast<int>(patchInsertIds.size())) {
                target.unboundReason = "the patch has no effect " + owner.substr(prefix.size());
                target.parameterId.clear();
                continue;
            }
            target.parameterId = patchInsertIds[static_cast<size_t>(n - 1)] + ":" + param;
        }
}

/** A lane's value at a beat -- F68: the ONE resolver the engine plays (state/AutomationResolver.h),
 *  so a step (two points on one beat) reads the same here as it sounds. `side` picks which value of
 *  a step: Before = arriving at it, After (default) = leaving it. */
inline float controlLaneValueAt(const AutomationLane& lane, double beat,
                                automation::Side side = automation::Side::After) {
    return automation::valueAt(lane.points, beat, 0.0f, side);
}

/**
 * F67 s3: recorded control motion, as lanes on the parameters it moves, for the engine.
 * The song stores only the control's own lane ("control:tone"); this is computed at every
 * engine sync, so editing the map re-shapes the motion. Skipped, and reported elsewhere:
 * unavailable targets, synth targets (the engine does not automate the envelope), and any
 * parameter that already has its own lane (a hand-drawn lane wins). Output appended to
 * `lanes`; at most 4096 points per lane, one every 1/32 beat or wider. (PatchControls.cpp)
 */
void appendPatchControlLanes(const Track& track, std::vector<AutomationLane>& lanes);

} // namespace MusiqueBox
