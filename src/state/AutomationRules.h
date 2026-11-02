/**
 * AutomationRules.h -- F68 s2: what an automation point is allowed to be, and
 * which automation modes Tocco actually supports.
 * =============================================================================
 * WHY THIS FILE. Before F68 an automation point could be placed at beat NaN, at a
 * negative beat, at "+400 dB", or as the third point on one beat (which made the
 * value at that beat depend on how std::sort happened to order them). Every
 * route -- the lane under the mouse, the agent, paste -- now asks these functions
 * first, and a refusal names the rule it broke, so the person or agent can fix
 * the request instead of guessing.
 *
 * RANGES (the same numbers the controls themselves use):
 *   volume       -100 .. +12 dB   (the fader's own range, SetVolumeCommand)
 *   pan          -1 .. +1         (hard left .. hard right)
 *   control:<id> 0 .. 1           (an F67 sound control's position)
 *   <fx>:<param> the effect parameter's range from EffectMetadata.h
 *   anything else (a hosted plugin's parameter) must only be a finite number.
 *
 * MODES. Read, Touch and Latch. All three PLAY the lane; Touch and Latch also
 * record while the transport plays (Touch until you let go, Latch until Stop).
 * "Write" is not supported: it used to appear in the menu and behaved exactly
 * like Latch, which is not what the word promises (erase from the moment Play is
 * pressed). A song saved with Write opens as Latch -- the behaviour it always had.
 */
#pragma once

#include "EffectMetadata.h"
#include "StateModels.h"

#include <cmath>
#include <optional>
#include <string>
#include <vector>

namespace MusiqueBox::automation {

struct ParamRange {
    bool known{false};     // false = a plugin parameter we cannot describe; finite is all we check
    float min{0.0f};
    float max{1.0f};
    std::string unit;
};

/** The effect `fx_N` (or any insert id) a lane id like "fx_3:peak_gain" refers to. */
inline const InsertEffect* insertForLane(const std::vector<InsertEffect>& inserts, const std::string& paramId) {
    const auto colon = paramId.find(':');
    if (colon == std::string::npos) return nullptr;
    const auto insertId = paramId.substr(0, colon);
    for (const auto& fx : inserts) if (fx.id == insertId) return &fx;
    return nullptr;
}

/** The range a lane's values must stay inside. */
inline ParamRange rangeFor(const std::vector<InsertEffect>& inserts, const std::string& paramId) {
    if (paramId == "volume") return {true, -100.0f, 12.0f, "dB"};
    if (paramId == "pan") return {true, -1.0f, 1.0f, ""};
    if (paramId.rfind("control:", 0) == 0) return {true, 0.0f, 1.0f, ""};
    if (const auto* fx = insertForLane(inserts, paramId)) {
        if (const auto* meta = findParamMeta(fx->type, paramId.substr(paramId.find(':') + 1)))
            return {true, meta->minValue, meta->maxValue, meta->unit};
    }
    return {};
}

inline std::string formatRange(const ParamRange& r) {
    auto num = [](float v) { auto s = std::to_string(v); s.erase(s.find_last_not_of('0') + 1); if (s.back() == '.') s.pop_back(); return s; };
    return num(r.min) + " to " + num(r.max) + (r.unit.empty() ? "" : " " + r.unit);
}

/** "" when the value may be written to `paramId`, otherwise the sentence why not. */
inline std::string checkValue(const std::vector<InsertEffect>& inserts, const std::string& paramId, float value) {
    if (!std::isfinite(value)) return "Automation value for '" + paramId + "' must be a number.";
    const auto range = rangeFor(inserts, paramId);
    if (range.known && (value < range.min || value > range.max))
        return "Automation value " + std::to_string(value) + " is outside '" + paramId
             + "' (" + formatRange(range) + ").";
    return {};
}

/** "" when a point may sit at `beat` in `lane` (ignoring point `movingId`), otherwise why not.
    At most two points share a beat: a step (arriving value, leaving value). */
inline std::string checkBeat(const AutomationLane* lane, double beat, const std::string& movingId = {}) {
    if (!std::isfinite(beat) || beat < 0.0) return "Automation points must sit at beat 0 or later.";
    if (lane == nullptr) return {};
    std::vector<std::string> there;
    for (const auto& p : lane->points)
        if (p.id != movingId && std::abs(p.beat - beat) < 1.0e-9) there.push_back(p.id);
    if (there.size() < 2) return {};
    return "Beat " + std::to_string(beat) + " already holds a step (points '" + there[0] + "' and '"
         + there[1] + "'); a beat can hold at most two points.";
}

/** Read, Touch or Latch from a word; nothing for anything else (including "Write"). */
inline std::optional<TrackAutomationMode> supportedMode(const std::string& word) {
    if (word == "Read" || word == "read") return TrackAutomationMode::Read;
    if (word == "Touch" || word == "touch") return TrackAutomationMode::Touch;
    if (word == "Latch" || word == "latch") return TrackAutomationMode::Latch;
    return std::nullopt;
}

inline constexpr const char* kSupportedModesSentence = "Automation modes are Read, Touch and Latch.";

} // namespace MusiqueBox::automation
