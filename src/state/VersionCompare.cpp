/*
==============================================================================
    VersionCompare.cpp -- the comparison described in VersionCompare.h.

    Reading order: what is skipped and what is a collection (the two tables)
    -> how a value is put into words -> one property -> one thing -> a list
    of things -> the whole song.
==============================================================================
*/
#include "VersionCompare.h"

#include <shadow/ShadowState.h>

#include <algorithm>
#include <cmath>
#include <set>

namespace MusiqueBox {
namespace {

/** A list inside a thing whose items are things of their own, matched by `idKey`. */
struct Collection { const char* key; const char* idKey; const char* area; };

const std::vector<Collection>& collectionsOf(const std::string& area)
{
    static const std::vector<Collection> song{{"tempo_events", "id", "tempo_change"},
        {"time_signature_events", "id", "time_signature_change"}, {"sections", "id", "section"},
        {"master_inserts", "id", "master_effect"}, {"master_automation_lanes", "parameter_id", "master_automation"},
        {"timing_grooves", "id", "groove"}};
    static const std::vector<Collection> track{{"regions", "id", "region"}, {"inserts", "id", "effect"},
        {"automation_lanes", "parameter_id", "automation"}, {"sends", "target_track_id", "send"}};
    static const std::vector<Collection> region{{"midi_notes", "id", "note"},
        {"controller_events", "id", "controller_event"}, {"takes", "take_id", "take"}};
    static const std::vector<Collection> take{{"midi_notes", "id", "note"}, {"controller_events", "id", "controller_event"}};
    static const std::vector<Collection> none;
    if (area == "song") return song;
    if (area == "track") return track;
    if (area == "region") return region;
    if (area == "take") return take;
    return none;
}

/** Properties that describe how someone is working or looking, not the music. */
bool isSkipped(const std::string& area, const std::string& key)
{
    static const std::set<std::string> song{"metronome_enabled", "count_in_enabled", "pre_roll_beats", "post_roll_beats",
        "count_in_bars", "playhead_beats", "is_playing", "is_recording", "manual_latency_offset_ms", "active_track_id",
        "active_region_id", "state_hash", "schema_version", "plugin_scan_status", "scanned_plugins", "mirror_desync_count",
        "project_id", "enable_storage_cleanup", "loop_browser_hide_placeholders", "section_delete_choice_remembered",
        "delete_section_contents_on_delete", "controls_geometry"};
    static const std::set<std::string> track{"geometry", "is_armed", "row_height", "input_channel", "input_device_id"};
    static const std::set<std::string> region{"geometry", "is_stale", "stale_reason", "takes_expanded"};
    if (area == "song") {
        for (const char* prefix : {"next_", "selected_", "loop_", "punch_", "reported_"})
            if (key.rfind(prefix, 0) == 0) return true;
        return song.count(key) > 0;
    }
    if (area == "track") return track.count(key) > 0;
    if (area == "region") return region.count(key) > 0;
    return key == "geometry";
}

bool isCollection(const std::string& area, const std::string& key)
{
    for (const auto& c : collectionsOf(area)) if (key == c.key) return true;
    return false;
}

/** What the comparison needs to put a value into words. */
struct Context {
    TimeSignatureMap signatures;
    int numerator{4};
    int denominator{4};
};

std::string trimmedNumber(double value)
{
    auto text = juce::String(value, 3);
    if (text.containsChar('.')) text = text.trimCharactersAtEnd("0").trimCharactersAtEnd(".");
    return text.toStdString();
}

std::string barPosition(double beat, const Context& ctx)
{
    const auto pos = ctx.signatures.barAtBeat(beat, ctx.numerator, ctx.denominator);
    return "bar " + std::to_string(pos.bar) + ", beat " + trimmedNumber(pos.beatInBar + 1.0);
}

bool isSoundKey(const std::string& key)
{
    return key == "file_reference" || key == "frozen_file_reference" || key == "reference_track_path";
}

std::string soundWords(const juce::String& identity)
{
    if (identity.isEmpty()) return "no sound";
    if (identity.startsWith("missing:")) return "a missing sound ('" + identity.substring(8).toStdString() + "')";
    if (identity.startsWith("sound:")) return "recording #" + identity.substring(6, 14).toStdString();
    return "'" + identity.toStdString() + "'";
}

bool isPositionKey(const std::string& key)
{
    return key == "start_beat" || key == "end_beat" || key == "beat";
}

std::string formatValue(const std::string& key, const juce::var& v, const Context& ctx)
{
    if (v.isVoid() || v.isUndefined()) return "(none)";
    if (key == "pitch" && (v.isInt() || v.isDouble() || v.isInt64())) return midiNoteName(static_cast<int>(v));
    if (isSoundKey(key)) return soundWords(v.toString());
    if (v.isBool()) return static_cast<bool>(v) ? "on" : "off";
    if (auto* arr = v.getArray()) return std::to_string(arr->size()) + (arr->size() == 1 ? " item" : " items");
    if (v.isObject()) return "settings";
    if (v.isString()) return "'" + v.toString().toStdString() + "'";
    const double number = static_cast<double>(v);
    if (isPositionKey(key)) return barPosition(number, ctx);
    if (juce::String(key).endsWithIgnoreCase("_db")) return trimmedNumber(number) + " dB";
    if (juce::String(key).endsWith("_beats")) return trimmedNumber(number) + " beats";
    return trimmedNumber(number);
}

/** "volume_db" -> "volume", "eqHighGain" -> "eq high gain": the property's name in words. */
std::string label(const std::string& key)
{
    if (key == "volume_db") return "volume";
    if (key == "is_muted") return "mute";
    if (key == "is_soloed") return "solo";
    if (key == "is_bypassed") return "bypass";
    if (key == "owner_patch") return "came with instrument";   // F64 patch-owned effects
    if (isSoundKey(key)) return "sound";
    juce::String out;
    for (auto c : juce::String(key)) {
        if (c == '_') { out << ' '; continue; }
        if (juce::CharacterFunctions::isUpperCase(c)) out << ' ' << juce::CharacterFunctions::toLowerCase(c);
        else out << c;
    }
    return out.toStdString();
}

/** A value long enough to be data rather than a setting (plugin state, a pitch profile). */
bool isBulky(const juce::var& a, const juce::var& b)
{
    return (a.isString() && a.toString().length() > 80) || (b.isString() && b.toString().length() > 80);
}

std::string jsonOf(const juce::var& v) { return juce::JSON::toString(v, true).toStdString(); }

/** The ids of the active take on each side, whose notes and sound the region already carries. */
struct Mirror { std::string fromActive, toActive; };

bool isMirroredTakeField(const std::string& area, const std::string& key, const std::string& id, const Mirror& mirror)
{
    if (area != "take" || id.empty() || id != mirror.fromActive || id != mirror.toActive) return false;
    return key == "midi_notes" || key == "controller_events" || key == "file_reference";
}

std::vector<std::string> propertyNames(const juce::var& a, const juce::var& b)
{
    std::vector<std::string> names;
    for (const auto* obj : {a.getDynamicObject(), b.getDynamicObject()}) {
        if (obj == nullptr) continue;
        for (const auto& prop : obj->getProperties()) {
            const auto name = prop.name.toString().toStdString();
            if (std::find(names.begin(), names.end(), name) == names.end()) names.push_back(name);
        }
    }
    return names;
}

/**
 * A property that is itself a small object. A flat one (an effect's `parameters`:
 * "high_gain" -> 3) is spelled out value by value, because "parameters changed"
 * tells a person nothing; one holding lists (a timing map) is one line.
 */
void objectDetails(const std::string& key, const juce::var& a, const juce::var& b, const Context& ctx,
                   std::vector<std::string>& details)
{
    std::vector<std::string> inner;
    for (const auto& sub : propertyNames(a, b)) {
        const auto av = a.getProperty(juce::Identifier(juce::String(sub)), juce::var());
        const auto bv = b.getProperty(juce::Identifier(juce::String(sub)), juce::var());
        if (jsonOf(av) == jsonOf(bv)) continue;
        if (av.isObject() || bv.isObject() || av.isArray() || bv.isArray() || isBulky(av, bv)) {
            details.push_back(label(key) + " changed");
            return;
        }
        inner.push_back(label(sub) + ": " + formatValue(sub, av, ctx) + " -> " + formatValue(sub, bv, ctx));
    }
    details.insert(details.end(), inner.begin(), inner.end());
}

bool skipProperty(const std::string& area, const std::string& key, const juce::var& b, const std::string& id, const Mirror& mirror)
{
    if (isSkipped(area, key) || isCollection(area, key) || key == "id") return true;
    if (area == "region" && key == "lyrics" && b.getProperty("type", "") == "midi") return true;  // derived from the notes
    return isMirroredTakeField(area, key, id, mirror);
}

std::vector<std::string> propertyDetails(const juce::var& a, const juce::var& b, const std::string& area,
                                         const std::string& id, const Mirror& mirror, const Context& ctx)
{
    std::vector<std::string> details;
    for (const auto& key : propertyNames(a, b)) {
        if (skipProperty(area, key, b, id, mirror)) continue;
        const auto av = a.getProperty(juce::Identifier(juce::String(key)), juce::var());
        const auto bv = b.getProperty(juce::Identifier(juce::String(key)), juce::var());
        if (jsonOf(av) == jsonOf(bv)) continue;
        const bool sameSizeLists = av.isArray() && bv.isArray() && av.size() == bv.size();
        if (av.isObject() || bv.isObject()) objectDetails(key, av, bv, ctx, details);
        else if (isBulky(av, bv) || sameSizeLists) details.push_back(label(key) + " changed");
        else details.push_back(label(key) + ": " + formatValue(key, av, ctx) + " -> " + formatValue(key, bv, ctx));
    }
    return details;
}

std::string idOf(const juce::var& item, const char* idKey) { return item.getProperty(idKey, "").toString().toStdString(); }

/** How a person names a thing: its name if it has one, otherwise where it sits. */
std::string displayName(const std::string& area, const juce::var& item, const Context& ctx)
{
    const auto name = item.getProperty("name", "").toString();
    if (name.isNotEmpty()) return "'" + name.toStdString() + "'";
    if (area == "take" && item.getProperty("label", "").toString().isNotEmpty())
        return "'" + item.getProperty("label", "").toString().toStdString() + "'";
    if (area == "effect" || area == "master_effect") {
        const auto plugin = item.getProperty("plugin_name", "").toString();
        return (plugin.isNotEmpty() ? plugin : item.getProperty("type", "").toString()).toStdString();
    }
    if (item.hasProperty("start_beat")) return "at " + barPosition(static_cast<double>(item.getProperty("start_beat", 0.0)), ctx);
    if (item.hasProperty("beat")) return "at " + barPosition(static_cast<double>(item.getProperty("beat", 0.0)), ctx);
    return {};
}

std::string areaWords(const std::string& area)
{
    if (area == "song") return "The song";
    auto words = juce::String(area).replaceCharacter('_', ' ');
    return (words.substring(0, 1).toUpperCase() + words.substring(1)).toStdString();
}

void finishSentence(SongChange& c, const std::string& display)
{
    std::string text = c.where.empty() ? std::string() : c.where + ": ";
    text += (c.where.empty() ? areaWords(c.area) : juce::String(areaWords(c.area)).toLowerCase().toStdString());
    if (!display.empty()) text += " " + display;
    if (!c.id.empty() && c.area != "song") text += " (" + c.id + ")";
    text += " " + c.change;
    if (!c.details.empty()) {
        text += ": ";
        for (size_t i = 0; i < c.details.size(); ++i) text += (i ? "; " : "") + c.details[i];
    }
    c.sentence = text + ".";
}

struct Walk {
    const Context& ctx;
    std::vector<SongChange>& out;

    void entity(const juce::var& a, const juce::var& b, const std::string& area, const std::string& id,
                const std::string& where, const Mirror& mirror);
    void collection(const juce::var& a, const juce::var& b, const Collection& rule, const std::string& where, const Mirror& mirror);
    void addedOrRemoved(const juce::var& item, const Collection& rule, const std::string& where, const char* change);
};

std::string childWhere(const std::string& where, const std::string& area, const std::string& display, const std::string& id)
{
    if (area == "song") return where;
    const std::string noun = areaWords(area);
    const std::string name = display.empty() ? id : display;   // a name keeps its capitals
    return where.empty() ? noun + " " + name
                         : where + ", " + juce::String(noun).toLowerCase().toStdString() + " " + name;
}

void Walk::entity(const juce::var& a, const juce::var& b, const std::string& area, const std::string& id,
                  const std::string& where, const Mirror& mirror)
{
    SongChange change{area, "changed", id, where, propertyDetails(a, b, area, id, mirror, ctx), {}};
    const auto display = area == "song" ? std::string() : displayName(area, b, ctx);
    if (!change.details.empty()) { finishSentence(change, display); out.push_back(change); }
    const auto inner = childWhere(where, area, display, id);
    const Mirror childMirror{a.getProperty("active_take_id", "").toString().toStdString(),
                             b.getProperty("active_take_id", "").toString().toStdString()};
    for (const auto& rule : collectionsOf(area)) {
        if (isMirroredTakeField(area, rule.key, id, mirror)) continue;
        collection(a.getProperty(rule.key, juce::var()), b.getProperty(rule.key, juce::var()), rule, inner, childMirror);
    }
}

void Walk::addedOrRemoved(const juce::var& item, const Collection& rule, const std::string& where, const char* change)
{
    SongChange c{rule.area, change, idOf(item, rule.idKey), where, {}, {}};
    if (auto* notes = item.getProperty("midi_notes", juce::var()).getArray(); notes && !notes->isEmpty())
        c.details.push_back("with " + std::to_string(notes->size()) + (notes->size() == 1 ? " note" : " notes"));
    finishSentence(c, displayName(rule.area, item, ctx));
    out.push_back(c);
}

void Walk::collection(const juce::var& a, const juce::var& b, const Collection& rule, const std::string& where, const Mirror& mirror)
{
    const auto* from = a.getArray();
    const auto* to = b.getArray();
    auto find = [&rule](const juce::Array<juce::var>* list, const std::string& id) -> const juce::var* {
        if (list) for (const auto& item : *list) if (idOf(item, rule.idKey) == id) return &item;
        return nullptr;
    };
    if (from) for (const auto& item : *from) {
        const auto id = idOf(item, rule.idKey);
        if (const auto* match = find(to, id)) entity(item, *match, rule.area, id, where, mirror);
        else addedOrRemoved(item, rule, where, "removed");
    }
    if (to) for (const auto& item : *to)
        if (find(from, idOf(item, rule.idKey)) == nullptr) addedOrRemoved(item, rule, where, "added");
}

/** The song as JSON with each sound reference replaced by what the sound IS. */
juce::var songAsCompared(const ProjectState& song, const SoundIdentity& sounds)
{
    ProjectState copy = song;
    copy.selection = SelectionState{};
    if (sounds) forEachAssetRef(copy, [&sounds](std::string& ref, const AssetRefSite& site) {
        if (!ref.empty()) ref = sounds(ref, site.kind);
    });
    return juce::JSON::parse(juce::String(serializeProject(copy, 0.0, false)));
}

void walkTopLevel(Walk& walk, const juce::var& a, const juce::var& b)
{
    walk.entity(a.getProperty("project_metadata", juce::var()), b.getProperty("project_metadata", juce::var()),
                "song", {}, {}, {});
    walk.collection(a.getProperty("tracks", juce::var()), b.getProperty("tracks", juce::var()), {"tracks", "id", "track"}, {}, {});
    walk.collection(a.getProperty("vca_groups", juce::var()), b.getProperty("vca_groups", juce::var()),
                    {"vca_groups", "id", "vca_group"}, {}, {});
}

} // namespace

std::string midiNoteName(int pitch)
{
    static const char* names[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    const int clamped = std::clamp(pitch, 0, 127);
    return std::string(names[clamped % 12]) + std::to_string(clamped / 12 - 1);
}

std::string SongComparison::summary() const
{
    std::string text = changes.empty()
        ? "No differences in the music between " + fromLabel + " and " + toLabel + "."
        : std::to_string(changes.size()) + (changes.size() == 1 ? " difference" : " differences")
          + " from " + fromLabel + " to " + toLabel + ".";
    if (!warnings.empty())
        text += " " + std::to_string(warnings.size()) + (warnings.size() == 1 ? " thing" : " things") + " cannot be supplied: "
              + warnings.front();
    return text;
}

SongComparison compareSongs(const ProjectState& from, const ProjectState& to,
                            const SoundIdentity& fromSounds, const SoundIdentity& toSounds)
{
    SongComparison result;
    const Context ctx{to.timeSignatureMap, to.timeSignatureNumerator, to.timeSignatureDenominator};
    Walk walk{ctx, result.changes};
    walkTopLevel(walk, songAsCompared(from, fromSounds), songAsCompared(to, toSounds));
    return result;
}

std::string describeComparison(const SongComparison& comparison, size_t maxLines)
{
    std::string text = comparison.summary();
    for (size_t i = 0; i < comparison.changes.size() && i < maxLines; ++i)
        text += "\n  - " + comparison.changes[i].sentence;
    if (comparison.changes.size() > maxLines)
        text += "\n  ... and " + std::to_string(comparison.changes.size() - maxLines) + " more.";
    if (!comparison.warnings.empty()) {
        text += "\nCannot be supplied:";
        for (const auto& w : comparison.warnings) text += "\n  - " + w;
    }
    return text;
}

juce::var songComparisonToVar(const SongComparison& comparison)
{
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("from", juce::String(comparison.fromLabel));
    root->setProperty("to", juce::String(comparison.toLabel));
    root->setProperty("summary", juce::String(comparison.summary()));
    juce::Array<juce::var> changes, warnings;
    for (const auto& c : comparison.changes) {
        juce::DynamicObject::Ptr o = new juce::DynamicObject();
        o->setProperty("area", juce::String(c.area));
        o->setProperty("change", juce::String(c.change));
        o->setProperty("id", juce::String(c.id));
        o->setProperty("where", juce::String(c.where));
        juce::Array<juce::var> details;
        for (const auto& d : c.details) details.add(juce::String(d));
        o->setProperty("details", details);
        o->setProperty("sentence", juce::String(c.sentence));
        changes.add(juce::var(o.get()));
    }
    for (const auto& w : comparison.warnings) warnings.add(juce::String(w));
    root->setProperty("changes", changes);
    root->setProperty("warnings", warnings);
    return juce::var(root.get());
}

} // namespace MusiqueBox
