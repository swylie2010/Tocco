/*
 * ValueRules.cpp -- see ValueRules.h for why these values are refused, not clamped.
 * The ranges are the ones Tocco already clamped to, so nothing that worked before is lost:
 * the difference is that an out-of-range value now gets a sentence instead of a quiet change.
 */
#include "ValueRules.h"

#include <theory/MusicTheory.h>
#include <theory/TuningMath.h>
#include <cmath>
#include <functional>
#include <map>
#include <set>

namespace MusiqueBox {
namespace {

using Rule = std::function<std::string(const juce::var&, const ProjectState&)>;

std::string num(double v) { return juce::String(v, 3).trimCharactersAtEnd("0").trimCharactersAtEnd(".").toStdString(); }

bool given(const juce::var& args, const char* key) {
    auto* o = args.getDynamicObject();
    return o != nullptr && o->hasProperty(key) && !o->getProperty(key).isVoid();
}

/** "<key> must be from lo to hi; asked for v." when a given number is outside [lo, hi]. */
std::string outside(const juce::var& args, const char* key, double lo, double hi, const char* what) {
    if (!given(args, key)) return {};
    const double v = static_cast<double>(args[key]);
    if (std::isfinite(v) && v >= lo && v <= hi) return {};
    return std::string(what) + " must be from " + num(lo) + " to " + num(hi) + "; asked for " + num(v) + ".";
}

const Track* trackById(const ProjectState& song, const std::string& id) {
    for (const auto& t : song.tracks) if (t.id == id) return &t;
    return nullptr;
}

const Region* regionById(const ProjectState& song, const std::string& id) {
    for (const auto& t : song.tracks) for (const auto& r : t.regions) if (r.id == id) return &r;
    return nullptr;
}

/** True when audio leaving `from` (by its output or its sends) can arrive back at `to`. */
bool reaches(const ProjectState& song, const std::string& from, const std::string& to, std::set<std::string>& seen) {
    if (from == to) return true;
    if (!seen.insert(from).second) return false;
    const Track* t = trackById(song, from);
    if (t == nullptr) return false;
    if (!t->outputTrackId.empty() && t->outputTrackId != "master" && reaches(song, t->outputTrackId, to, seen)) return true;
    for (const auto& s : t->sends) if (reaches(song, s.targetTrackId, to, seen)) return true;
    return false;
}

/** Refuses a route source -> target that would feed a track back into itself. */
std::string loopRefusal(const ProjectState& song, const std::string& source, const std::string& target) {
    if (target.empty() || target == "master") return {};
    std::set<std::string> seen;
    if (source == target) return "A track cannot be routed into itself; that makes a feedback loop.";
    if (reaches(song, target, source, seen))
        return "Routing " + source + " to " + target + " would feed " + target + "'s output back into "
               + source + " (a feedback loop). Choose a bus that does not lead back here.";
    return {};
}

std::string tempoRule(const juce::var& a, const ProjectState&) { return outside(a, "bpm", 10.0, 999.0, "Tempo (bpm)"); }

std::string transposeRegionRule(const juce::var& a, const ProjectState& song) {
    const Region* r = regionById(song, a["region_id"].toString().toStdString());
    if (r == nullptr) return {};  // the command names a missing region itself
    std::set<std::string> only;
    if (auto* ids = a["note_ids"].getArray()) for (const auto& v : *ids) only.insert(v.toString().toStdString());
    const int semis = static_cast<int>(a["semitones"]);
    for (const auto& n : r->midiNotes) {
        if (!only.empty() && !only.count(n.id)) continue;
        const int moved = n.pitch + semis;
        if (moved < 0 || moved > 127)
            return "Transposing by " + std::to_string(semis) + " would move note " + std::to_string(n.pitch)
                   + " to " + std::to_string(moved) + ", outside MIDI's 0 to 127. Nothing was changed.";
    }
    return {};
}

std::string noteRule(const juce::var& note, const Region& region, int index) {
    const std::string at = "notes[" + std::to_string(index) + "]: ";
    for (const char* key : {"pitch", "start_beat", "length_beats", "velocity"}) {
        const auto v = note[key];
        if (!v.isVoid() && !(v.isInt() || v.isInt64() || v.isDouble()))
            return at + "'" + key + "' must be a JSON number.";
    }
    const double velocity = static_cast<double>(note["velocity"]);
    if (!note["velocity"].isVoid() && !(std::isfinite(velocity) && velocity >= 0.0 && velocity <= 1.0))
        return at + "velocity must be from 0 to 1 (1 = loudest; MIDI 100 is about 0.79); asked for " + num(velocity) + ".";
    const double length = static_cast<double>(note["length_beats"]);
    if (!note["length_beats"].isVoid() && !(std::isfinite(length) && length > 0.0))
        return at + "length_beats must be more than 0; asked for " + num(length) + ".";
    const double start = static_cast<double>(note["start_beat"]);
    if (std::isfinite(start) && start < 0.0)
        return at + "start_beat must be 0 or later (beats count from the region's start); asked for " + num(start) + ".";
    // A looped region repeats a pattern that may be longer than the region itself, so only an
    // unlooped region's end is a hard edge: a note starting there would never play.
    if (!region.loopEnabled && std::isfinite(start) && start >= region.lengthBeats - 1e-9)
        return at + "start_beat " + num(start) + " is at or past the region's end (it is "
               + num(region.lengthBeats) + " beats long; note beats count from the region's start).";
    return {};
}

std::string addNotesRule(const juce::var& a, const ProjectState& song) {
    const Region* r = regionById(song, a["region_id"].toString().toStdString());
    auto* notes = a["notes"].getArray();
    if (r == nullptr || notes == nullptr) return {};
    for (int i = 0; i < notes->size(); ++i) {
        const std::string why = noteRule(notes->getReference(i), *r, i);
        if (!why.empty()) return why;
    }
    return {};
}

std::string colourRule(const juce::var& a, const ProjectState&) {
    const juce::String c = a["color_hex"].toString().trim();
    if (c.isEmpty()) return {};
    const juce::String digits = c.startsWith("#") ? c.substring(1) : c;
    if ((digits.length() == 6 || digits.length() == 8) && digits.containsOnly("0123456789abcdefABCDEF")) return {};
    return "color_hex must look like #ff8844 (or be empty for the default colour); asked for \"" + c.toStdString() + "\".";
}

std::string tuningRule(const juce::var& a, const ProjectState& song) {
    const std::string key = a["tuning"].toString().toStdString();
    const auto& known = getAvailableTunings();
    if (known.empty() || findTuningSystem(song, key) != nullptr) return {};
    std::string names;
    for (const auto& t : known) { if (t.key == key) return {}; names += (names.empty() ? "" : ", ") + t.key; }
    return "Unknown tuning \"" + key + "\". Known: " + names + ".";
}

/** N6: one MIDI controller event. CC is 0-127 on a controller 0-127; a bend is -1 to 1. */
std::string controllerRule(const juce::var& a, const ProjectState&) {
    const bool bend = static_cast<int>(a["type"]) == 1;
    if (given(a, "type") && static_cast<int>(a["type"]) != 0 && !bend)
        return "type must be 0 (CC) or 1 (PitchBend); asked for " + a["type"].toString().toStdString() + ".";
    const std::string number = outside(a, "num", 0.0, 127.0, "Controller number");
    if (!number.empty()) return number;
    if (!given(a, "type")) return outside(a, "value", -1.0, 127.0, "Value");   // an update may keep its type
    return bend ? outside(a, "value", -1.0, 1.0, "PitchBend value") : outside(a, "value", 0.0, 127.0, "CC value");
}

/** N6: a fade is a length, so it cannot be negative, nor longer than its region. */
std::string fadeRule(const juce::var& a, const ProjectState& song) {
    const Region* r = regionById(song, a["region_id"].toString().toStdString());
    const double most = r != nullptr ? r->lengthBeats : 1e9;
    const std::string in = outside(a, "fade_in_beats", 0.0, most, "fade_in_beats");
    return in.empty() ? outside(a, "fade_out_beats", 0.0, most, "fade_out_beats") : in;
}

std::string punchRule(const juce::var& a, const ProjectState&) {
    const double in = static_cast<double>(a["punch_in_beat"]), out = static_cast<double>(a["punch_out_beat"]);
    if (in < 0.0) return "punch_in_beat must be 0 or later; asked for " + num(in) + ".";
    if (out <= in) return "punch_out_beat must come after punch_in_beat (" + num(in) + "); asked for " + num(out) + ".";
    return {};
}

std::string automationRule(const juce::var& a, const ProjectState& song) {
    const std::string id = a["parameter_id"].toString().toStdString();
    for (const char* prefix : {"volume", "pan", "insert_", "insert:", "fx", "plugin_", "synth:", "send"})
        if (id.rfind(prefix, 0) == 0) return {};
    if (const Track* t = trackById(song, a["track_id"].toString().toStdString()))
        for (const auto& lane : t->automationLanes) if (lane.parameterId == id) return {};
    return "Unknown automation parameter \"" + id + "\". Use volume, pan, fx_N:<param>, insert_N_<param>, "
           "plugin_<id>_<index> or synth:<param>.";
}

/** Names are shown in the window and saved in the song: no control characters (tab, newline...). */
std::string nameRule(const juce::var& a, const ProjectState&) {
    const juce::String name = a["new_name"].toString();
    for (int i = 0; i < name.length(); ++i)
        if (name[i] < 32 || name[i] == 127)
            return "new_name contains a control character (code " + std::to_string(static_cast<int>(name[i]))
                   + " at position " + std::to_string(i + 1) + "); names must be plain text.";
    return {};
}

const std::map<std::string, Rule>& rules() {
    static const std::map<std::string, Rule> table{
        {"set_tempo", tempoRule},
        {"rename_track", nameRule},
        {"add_tempo_event", tempoRule},
        {"edit_tempo_event", tempoRule},
        {"transpose_midi_region", transposeRegionRule},
        {"add_notes", addNotesRule},
        {"set_volume", [](const juce::var& a, const ProjectState&) { return outside(a, "volume_db", -100.0, 12.0, "Volume (dB)"); }},
        {"set_master_volume", [](const juce::var& a, const ProjectState&) { return outside(a, "volume_db", -100.0, 12.0, "Volume (dB)"); }},
        {"set_pan", [](const juce::var& a, const ProjectState&) { return outside(a, "pan", -1.0, 1.0, "Pan"); }},
        {"set_track_color", colourRule},
        {"set_project_tuning", tuningRule},
        {"set_count_in", [](const juce::var& a, const ProjectState&) { return outside(a, "count_in_bars", 0.0, 16.0, "Count-in (bars)"); }},
        {"set_track_row_height", [](const juce::var& a, const ProjectState&) { return outside(a, "height", 40.0, 200.0, "Row height (pixels)"); }},
        {"set_master_output_pair", [](const juce::var& a, const ProjectState&) { return outside(a, "pair_index", 0.0, 31.0, "Output pair"); }},
        {"set_punch_bounds", punchRule},
        {"add_midi_controller_event", controllerRule},
        {"update_midi_controller_event", controllerRule},
        {"set_audio_region_fades", fadeRule},
        {"set_audio_region_gain", [](const juce::var& a, const ProjectState&) { return outside(a, "gain", 0.0, 16.0, "Region gain"); }},
        {"create_midi_region", [](const juce::var& a, const ProjectState&) { return outside(a, "length_beats", 1e-6, 1e9, "length_beats"); }},
        {"set_track_instrument", [](const juce::var& a, const ProjectState&) {
            for (const char* key : {"attack", "decay", "release"}) {
                const std::string why = outside(a, key, 0.01, 2.0, key);
                if (!why.empty()) return why;
            }
            return outside(a, "sustain", 0.0, 1.0, "sustain"); }},
        {"add_automation_point", automationRule},
        {"set_aux_send", [](const juce::var& a, const ProjectState& s) {
            // N6: a send must land on something that carries audio; a MIDI track plays notes, not sends.
            const Track* target = trackById(s, a["target_track_id"].toString().toStdString());
            if (target != nullptr && target->type == TrackType::Midi)
                return std::string("A send cannot go to a MIDI track. Send to a bus instead.");
            const std::string level = outside(a, "send_level_db", -100.0, 6.0, "Send level (dB)");
            return level.empty() ? loopRefusal(s, a["track_id"].toString().toStdString(), a["target_track_id"].toString().toStdString()) : level; }},
        {"set_track_output", [](const juce::var& a, const ProjectState& s) {
            return loopRefusal(s, a["track_id"].toString().toStdString(), a["output_track_id"].toString().toStdString()); }},
    };
    return table;
}

} // namespace

std::string valueRuleRefusal(const std::string& tool, const juce::var& args, const ProjectState& song) {
    const auto& table = rules();
    const auto it = table.find(tool);
    if (it == table.end() || args.getDynamicObject() == nullptr) return {};
    try {
        return it->second(args, song);
    } catch (const std::exception& e) {
        return std::string("Tocco could not check these values: ") + e.what();
    }
}

} // namespace MusiqueBox
