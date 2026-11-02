/**
 * PatchControlCatalogue.h
 * F67 stage 1: reading the "controls" a patch file declares.
 *
 * A patch file is untrusted input (anyone can drop one in assets/presets or save their
 * own). So nothing here throws or guesses: a control that cannot be understood is left
 * out with a note saying why, and a target that cannot be understood is kept but marked
 * unbound with its reason, so the panel shows "unavailable" instead of quietly moving
 * something else. The notes go into the instrument switch's status line.
 *
 * The result still names effects by the patch's own numbering ("insert:2:peak_gain");
 * bindPatchControls (PatchControls.h) turns that into this track's effect ids once the
 * patch's effects have been placed. Thread use: main thread.
 */
#pragma once
#include <juce_core/juce_core.h>
#include <state/PatchControlModel.h>

namespace MusiqueBox {

namespace patch_catalogue_detail {

inline bool isNumber(const juce::var& v) { return v.isDouble() || v.isInt() || v.isInt64(); }

/** A finite number from the file, or false. */
inline bool readFinite(const juce::var& v, float& out) {
    if (!isNumber(v)) return false;
    const double d = static_cast<double>(v);
    if (!std::isfinite(d)) return false;
    out = static_cast<float>(d);
    return true;
}

/** Where a target points: {"insert": 2, "param": "peak_gain"} or {"synth": "attack"}. */
inline std::string readTargetRef(juce::DynamicObject& obj, PatchControlTarget& target) {
    if (obj.hasProperty("synth")) {
        const auto param = obj.getProperty("synth").toString().toStdString();
        target.parameterId = "synth:" + param;
        target.authored = "synth: " + param;
        return {};
    }
    const auto index = obj.getProperty("insert");
    const auto param = obj.getProperty("param").toString().toStdString();
    if (!isNumber(index) || param.empty()) return "it names neither {\"insert\": n, \"param\": ...} nor {\"synth\": ...}";
    const int n = static_cast<int>(index);
    target.parameterId = "insert:" + std::to_string(n) + ":" + param;
    target.authored = "effect " + std::to_string(n) + ": " + param;
    return {};
}

/** One target. Never fails: a target it cannot read comes back unbound with the reason. */
inline PatchControlTarget readTarget(const juce::var& v, int number) {
    PatchControlTarget target;
    auto* obj = v.getDynamicObject();
    if (obj == nullptr) { target.unboundReason = "target " + std::to_string(number) + " is not an object"; return target; }
    std::string why = readTargetRef(*obj, target);
    target.axis = obj->getProperty("axis").toString() == "y" ? 1 : 0;
    if (obj->hasProperty("curve")) target.curve = obj->getProperty("curve").toString().toStdString();
    if (why.empty() && !(readFinite(obj->getProperty("min"), target.minValue) && readFinite(obj->getProperty("max"), target.maxValue)))
        why = "its min and max must be numbers";
    if (!why.empty()) { target.unboundReason = "target " + std::to_string(number) + ": " + why; target.parameterId.clear(); }
    return target;
}

/** "default": 0.3 for a knob/toggle, [x, y] for a pad. Absent or unreadable = the middle. */
inline void readDefaultPosition(juce::DynamicObject& obj, PatchControl& control) {
    const auto d = obj.getProperty("default");
    float x = 0.5f, y = 0.5f;
    if (auto* pair = d.getArray(); pair != nullptr && pair->size() == 2) {
        readFinite(pair->getReference(0), x);
        readFinite(pair->getReference(1), y);
    } else {
        readFinite(d, x);
    }
    control.defaultValue = control.value = std::clamp(x, 0.0f, 1.0f);
    control.defaultValueY = control.valueY = std::clamp(y, 0.0f, 1.0f);
}

/** The words of a control: id, label, purpose and (pads) the two axis names. */
inline std::string readControlWords(juce::DynamicObject& obj, PatchControl& control) {
    control.id = obj.getProperty("id").toString().toStdString();
    control.label = obj.getProperty("label").toString().toStdString();
    control.purpose = obj.getProperty("purpose").toString().toStdString();
    control.xLabel = obj.getProperty("x_label").toString().toStdString();
    control.yLabel = obj.getProperty("y_label").toString().toStdString();
    if (control.id.empty() || control.label.empty()) return "it needs an \"id\" and a \"label\"";
    if (!parsePatchControlKind(obj.getProperty("kind").toString().toStdString(), control.kind))
        return "its kind must be knob, toggle or pad";
    return {};
}

/** One control. Empty string = read; otherwise why it was left out. */
inline std::string readControl(const juce::var& v, PatchControl& control) {
    auto* obj = v.getDynamicObject();
    if (obj == nullptr) return "it is not an object";
    if (auto why = readControlWords(*obj, control); !why.empty()) return why;
    readDefaultPosition(*obj, control);
    float smoothing = control.smoothingMs;
    if (obj->hasProperty("smoothing_ms") && readFinite(obj->getProperty("smoothing_ms"), smoothing))
        control.smoothingMs = std::clamp(smoothing, PatchControlLimits::kMinSmoothingMs, PatchControlLimits::kMaxSmoothingMs);
    auto* targets = obj->getProperty("targets").getArray();
    if (targets == nullptr || targets->isEmpty()) return "it moves nothing (no \"targets\")";
    if (targets->size() > PatchControlLimits::kMaxTargetsPerControl) return "it has more than 8 targets";
    for (int i = 0; i < targets->size(); ++i) control.targets.push_back(readTarget(targets->getReference(i), i + 1));
    return {};
}

} // namespace patch_catalogue_detail

/**
 * Read a patch file's controls.
 * Input: the patch's JSON object. Output: `set` (patch name, catalogue version, controls,
 * still in the patch's own effect numbering) and `notes` (one line per control left out).
 * A patch with no "controls" gives an empty set and no notes.
 */
inline void readPatchControlCatalogue(juce::DynamicObject& patch, const std::string& patchName,
                                      PatchControlSet& set, std::vector<std::string>& notes) {
    using namespace patch_catalogue_detail;
    set = PatchControlSet{};
    set.patchName = patchName;
    float version = 0.0f;
    if (readFinite(patch.getProperty("controls_version"), version)) set.catalogueVersion = static_cast<int>(version);
    auto* list = patch.getProperty("controls").getArray();
    if (list == nullptr) return;
    for (int i = 0; i < list->size(); ++i) {
        if (static_cast<int>(set.controls.size()) >= PatchControlLimits::kMaxControlsPerSet) {
            notes.push_back("controls after the 16th were left out");
            break;
        }
        PatchControl control;
        if (auto why = readControl(list->getReference(i), control); !why.empty())
            notes.push_back("control " + std::to_string(i + 1) + " was left out: " + why);
        else
            set.controls.push_back(std::move(control));
    }
}

} // namespace MusiqueBox
