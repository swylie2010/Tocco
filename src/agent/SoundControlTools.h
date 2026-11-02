/**
 * SoundControlTools.h
 * F67: turning an agent's JSON arguments into the same patch-control and arpeggiator
 * commands the sidebar runs (PatchControlCommands.h, ArpeggiatorCommands.h).
 *
 * Nothing here decides music. It reads arguments, refuses malformed ones by name, and
 * builds the change; the commands do the rest exactly as for the GUI. The tools
 * themselves are registered in McpServer.cpp (addSoundControlTools).
 * Thread use: the MCP message handler (main thread).
 */
#pragma once
#include <juce_core/juce_core.h>
#include <state/CommandVocabulary.h>   // brings PatchControlCommands.h and ArpeggiatorCommands.h
#include <shadow/ShadowState.h>

namespace MusiqueBox {

namespace sound_control_tools {

inline bool isNumber(const juce::var& v) { return v.isDouble() || v.isInt() || v.isInt64(); }

/** A finite number argument, if present. Anything else is a named refusal. */
inline bool readNumberArg(const juce::var& args, const char* name, std::optional<float>& out, std::string& error) {
    if (!args.hasProperty(name)) return true;
    const auto v = args[name];
    if (!isNumber(v) || !std::isfinite(static_cast<double>(v))) { error = std::string(name) + " must be a number."; return false; }
    out = static_cast<float>(static_cast<double>(v));
    return true;
}

/** A true/false argument, if present. */
inline bool readBoolArg(const juce::var& args, const char* name, std::optional<bool>& out, std::string& error) {
    if (!args.hasProperty(name)) return true;
    if (!args[name].isBool()) { error = std::string(name) + " must be true or false."; return false; }
    out = static_cast<bool>(args[name]);
    return true;
}

/** set_arpeggiator's arguments onto a change. */
inline bool readArpChange(const juce::var& args, ArpeggiatorChange& change, std::string& error) {
    if (!readBoolArg(args, "enabled", change.enabled, error) || !readBoolArg(args, "latch", change.latch, error)) return false;
    if (args.hasProperty("mode")) {
        ArpMode mode;
        if (!parseArpMode(args["mode"].toString().toStdString(), mode)) { error = "mode must be up, down, up_down or order."; return false; }
        change.mode = mode;
    }
    if (args.hasProperty("rate")) {
        ArpRate rate;
        if (!parseArpRate(args["rate"].toString().toStdString(), rate)) { error = "rate must be 1/4, 1/8, 1/16, 1/32, 1/8T or 1/16T."; return false; }
        change.rate = rate;
    }
    std::optional<float> octaves;
    if (!readNumberArg(args, "octaves", octaves, error) || !readNumberArg(args, "gate", change.gate, error)) return false;
    if (octaves) change.octaves = static_cast<int>(std::lround(*octaves));
    return true;
}

/** edit_patch_control_map's arguments onto an edit. */
inline bool readMapEdit(const juce::var& args, PatchControlMapEdit& edit, std::string& error) {
    edit.action = args.getProperty("action", "").toString().toStdString();
    edit.label = args.getProperty("label", "").toString().toStdString();
    edit.purpose = args.getProperty("purpose", "").toString().toStdString();
    edit.kind = args.getProperty("kind", "").toString().toStdString();
    edit.xLabel = args.getProperty("x_label", "").toString().toStdString();
    edit.yLabel = args.getProperty("y_label", "").toString().toStdString();
    edit.parameterId = args.getProperty("parameter_id", "").toString().toStdString();
    edit.axis = args.getProperty("axis", "x").toString() == "y" ? 1 : 0;
    if (args.hasProperty("curve")) edit.curve = args["curve"].toString().toStdString();
    std::optional<float> lo, hi;
    if (!readNumberArg(args, "min", lo, error) || !readNumberArg(args, "max", hi, error)
        || !readNumberArg(args, "smoothing_ms", edit.smoothingMs, error)) return false;
    if (edit.action == "set_target" && (!lo || !hi || edit.parameterId.empty())) {
        error = "set_target needs parameter_id, min and max.";
        return false;
    }
    edit.minValue = lo.value_or(0.0f);
    edit.maxValue = hi.value_or(1.0f);
    return true;
}

/** record_patch_control_motion's points: [{"beat": 0, "value": 0.2}, ...]. */
inline bool readMotionPoints(const juce::var& args, std::vector<AutomationPoint>& points, std::string& error) {
    auto* list = args.getProperty("points", juce::var()).getArray();
    if (list == nullptr) { error = "points must be a list of {\"beat\": b, \"value\": 0..1}."; return false; }
    for (const auto& p : *list) {
        if (!isNumber(p.getProperty("beat", juce::var())) || !isNumber(p.getProperty("value", juce::var()))) {
            error = "every point needs a numeric beat and value.";
            return false;
        }
        points.push_back({"", static_cast<double>(p["beat"]), static_cast<float>(static_cast<double>(p["value"]))});
    }
    return true;
}

/** list_patch_controls: the track's controls with resolved values, and its arpeggiator. */
inline std::string describeTrack(const Track& track) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("track_id", juce::String(track.id));
    o->setProperty("patch_controls", track.patchControls.controls.empty() ? juce::var() : serializePatchControls(track));
    o->setProperty("arpeggiator", serializeArpeggiator(track.arpeggiator));
    if (track.patchControls.controls.empty())
        o->setProperty("note", "This track's instrument brought no controls. Choose a patch that has some (list_instrument_presets), or add one with edit_patch_control_map.");
    return juce::JSON::toString(juce::var(o.get()), true).toStdString();
}

} // namespace sound_control_tools

} // namespace MusiqueBox
