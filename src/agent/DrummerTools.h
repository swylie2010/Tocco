/**
 * DrummerTools.h
 * F65: turning an agent's JSON arguments into the same drummer commands the
 * drummer panel runs, and describing the styles for an agent to choose from.
 *
 * Nothing here decides music. It reads arguments, refuses malformed ones by name,
 * and builds a DrummerDirectionChange; DrummerCommands.h does the rest exactly as
 * it does for the GUI. Thread use: the MCP message handler (main thread).
 */
#pragma once
#include <juce_core/juce_core.h>
#include <state/CommandVocabulary.h>   // brings DrummerCommands.h after the helpers it needs

namespace MusiqueBox {

namespace drummer_tools {

/** A number argument in 0..1, if present. Anything else is a named refusal. */
inline bool readUnit(const juce::var& args, const char* name, std::optional<float>& out, std::string& error) {
    if (!args.hasProperty(name)) return true;
    const auto v = args[name];
    if (!(v.isDouble() || v.isInt() || v.isInt64())) { error = std::string(name) + " must be a number from 0 to 1."; return false; }
    out = static_cast<float>(static_cast<double>(v));
    return true;
}

/** kit_parts: {"kick": true, "hihat": false, ...} switched onto the track's current set. */
inline bool readKitParts(const juce::var& args, unsigned current, std::optional<unsigned>& out, std::string& error) {
    if (!args.hasProperty("kit_parts")) return true;
    auto* parts = args["kit_parts"].getDynamicObject();
    if (parts == nullptr) { error = "kit_parts must be an object such as {\"hihat\": false}."; return false; }
    unsigned groups = current;
    for (const auto& prop : parts->getProperties()) {
        int found = -1;
        for (int g = 0; g < kDrumGroupCount; ++g)
            if (prop.name.toString() == drumGroupId(static_cast<DrumGroup>(g))) found = g;
        if (found < 0) { error = "Unknown kit part '" + prop.name.toString().toStdString() + "' (kick, snare, hihat, cymbals, toms, percussion)."; return false; }
        if (!prop.value.isBool()) { error = "kit_parts values are true or false."; return false; }
        groups = static_cast<bool>(prop.value) ? (groups | (1u << found)) : (groups & ~(1u << found));
    }
    out = groups;
    return true;
}

/** Every direction argument the tools accept, onto a change for `track`. */
inline bool readDirection(const juce::var& args, const Track& track, DrummerDirectionChange& change, std::string& error) {
    if (args.hasProperty("style")) change.style = args["style"].toString().toStdString();
    if (!readUnit(args, "intensity", change.intensity, error) || !readUnit(args, "complexity", change.complexity, error)
        || !readUnit(args, "fills", change.fills, error)) return false;
    if (args.hasProperty("swing")) {
        const auto v = args["swing"];
        if (v.toString() == "style") change.swing = -1.0f;
        else if (v.isDouble() || v.isInt() || v.isInt64()) change.swing = static_cast<float>(static_cast<double>(v));
        else { error = "swing is a number from 0 (straight) to 1 (full triplet swing), or \"style\"."; return false; }
    }
    if (!readKitParts(args, track.drummerGroups, change.groups, error)) return false;
    if (args.hasProperty("seed")) change.seed = static_cast<uint32_t>(static_cast<juce::int64>(args["seed"]) & 0xFFFFFFFF);
    if (static_cast<bool>(args.getProperty("another_take", false))) change.seed = track.drummerSeed + 1u;
    if (args.hasProperty("follow_track_id")) change.followTrackId = args["follow_track_id"].toString().toStdString();
    return true;
}

/** What list_drummer_styles returns: each style, what it plays, and on which kit. */
inline juce::var describeStyles() {
    juce::Array<juce::var> rows;
    for (const auto& c : DrummerCharacterRegistry::getInstance().getAllCharacters()) {
        juce::DynamicObject::Ptr row = new juce::DynamicObject();
        row->setProperty("id", juce::String(c.id));
        row->setProperty("name", juce::String(c.displayName));
        row->setProperty("plays", juce::String(c.description));
        row->setProperty("version", c.version);
        row->setProperty("own_swing", c.swingAmount);
        if (const auto* kit = findDrumKit(c.kit)) {
            row->setProperty("kit", juce::String(kit->displayName));
            row->setProperty("kit_is_synthesized", kit->synthesized);
        }
        rows.add(juce::var(row.get()));
    }
    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    result->setProperty("styles", rows);
    juce::Array<juce::var> parts;
    for (int g = 0; g < kDrumGroupCount; ++g) parts.add(juce::String(drumGroupId(static_cast<DrumGroup>(g))));
    result->setProperty("kit_parts", parts);
    return juce::var(result.get());
}

} // namespace drummer_tools
} // namespace MusiqueBox
