/** F60 selection validation shared by note commands. Pure message-thread helpers;
 * no engine access. Empty selection means the explicitly requested whole region.
 * A stale ID refuses the entire edit before any live note changes.
 */
#pragma once
#include <state/StateModels.h>
#include <algorithm>
#include <cmath>
#include <map>

namespace MusiqueBox {
/** Decide membership without allocating or changing selection order. */
inline bool noteIsInEdit(const std::vector<std::string>& ids, const std::string& id) {
    return ids.empty() || std::find(ids.begin(), ids.end(), id) != ids.end();
}

/** Validate scope once so a typo cannot silently produce a partial edit. */
inline std::string noteSelectionRefusal(const Region& region, const std::vector<std::string>& ids) {
    for (const auto& id : ids)
        if (std::none_of(region.midiNotes.begin(), region.midiNotes.end(),
            [&](const auto& note) { return note.id == id; }))
            return "Note '" + id + "' is not in region '" + region.id + "'.";
    return {};
}

/** Quantize starts independently from optional end snapping. Original end is
 * captured first; enabling end snapping means snapping the performed end,
 * not an end that was already displaced by moving its onset. */
inline void quantizeNote(MidiNote& note, double grid, float strength, float swing, bool ends) {
    const double originalEnd = note.startBeat + note.lengthBeats;
    const double step = std::round(note.startBeat / grid);
    double target = step * grid;
    if (std::fmod(std::abs(step), 2.0) > 0.5) target += grid * 0.33 * swing;
    note.startBeat = std::max(0.0, note.startBeat + (target - note.startBeat) * strength);
    if (ends) {
        const double end = originalEnd + (std::round(originalEnd / grid) * grid - originalEnd) * strength;
        note.lengthBeats = std::max(0.1, end - note.startBeat);
    }
}

/** Project one visible controller window. Chase existing earlier values, then
 * release held sustain/bend at the tail. Original editable events remain intact. */
inline std::vector<MidiControllerEvent> visibleMidiControllers(const Region& region) {
    auto sorted = region.controllerEvents;
    std::stable_sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.beat < b.beat; });
    std::map<std::pair<int, int>, MidiControllerEvent> previous, final;
    std::vector<MidiControllerEvent> result;
    for (auto event : sorted) {
        const auto key = std::make_pair(event.type, event.num);
        if (event.beat < 0) { previous[key] = event; final[key] = event; }
        else if (event.beat <= region.lengthBeats) {
            if (event.beat == 0) previous.erase(key);
            result.push_back(event); final[key] = event;
        }
    }
    for (auto& [key, event] : previous) { event.beat = 0; result.insert(result.begin(), event); }
    for (const auto& [key, event] : final)
        if ((key == std::pair{0, 64} && event.value >= 64) || (key.first == 1 && event.value != 0))
            result.push_back({region.id + "_window_release_" + std::to_string(key.first), region.lengthBeats, key.first, key.second, 0});
    return result;
}
}
