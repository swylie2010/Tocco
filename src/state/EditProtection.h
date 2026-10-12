/**
 * EditProtection -- F59 stage 1. Decides whether an edit changed a track that
 * promised not to change.
 *
 * HOW IT FITS: every GUI and agent edit runs as a Command through
 * UndoStack::executeCommand, which already takes a JSON snapshot of the song
 * before and after the command (that pair IS the Undo entry). UndoStack hands
 * both snapshots here. If a protected track's arrangement differs, UndoStack
 * puts the "before" song back and reports the sentence this file returns.
 * Undo and Redo ask the same question about the song they would produce.
 *
 * WHY HERE AND NOT IN EACH COMMAND: there are dozens of commands that touch
 * regions, notes and automation. A guard written into each one is a guard
 * some future command forgets (freeze was guarded in exactly ONE of them).
 * Comparing results catches every route, including ones not written yet.
 *
 * Two different promises, two different sentences:
 *  - editLocked: regions (with their notes, controllers and takes) and
 *    automation stay as they are, and the track itself is not deleted.
 *  - isFrozen: regions stay as they are, because the track plays a render of
 *    them and an edit would be silently inaudible until Unfreeze.
 * Mixer controls (volume, pan, mute, solo, name, colour) are never protected.
 *
 * Cost: parses two snapshots only when some track is protected; otherwise it
 * returns at the first scan of the song.
 */
#pragma once

#include <string>
#include <juce_core/juce_core.h>
#include <state/StateModels.h>

namespace MusiqueBox {

/** True when any track is locked or frozen, so the snapshot comparison is worth doing.
    Input: the song. Output: bool. Side effects: none. */
inline bool songHasProtectedTracks(const ProjectState& project) {
    for (const auto& track : project.tracks)
        if (track.editLocked || track.isFrozen) return true;
    return false;
}

namespace edit_protection_detail {

/** The track object with this id inside a parsed snapshot, or a void var. */
inline juce::var trackInSnapshot(const juce::var& snapshot, const juce::String& id) {
    if (auto* tracks = snapshot.getProperty("tracks", {}).getArray())
        for (const auto& track : *tracks)
            if (track.getProperty("id", {}).toString() == id) return track;
    return {};
}

/** A stable text form of one property, so two snapshots can be compared exactly.
    A region's "takes_expanded" is view state (is the takes lane open?), not the
    arrangement, so it is left out: opening a locked track's takes is not an edit. */
inline juce::String propertyText(const juce::var& track, const char* key) {
    const auto value = juce::JSON::parse(juce::JSON::toString(track.getProperty(key, {}), true)); // a private copy
    if (auto* items = value.getArray())
        for (auto& item : *items)
            if (auto* object = item.getDynamicObject()) object->removeProperty("takes_expanded");
    return juce::JSON::toString(value, true);
}

/** The one wording for a protected-track refusal, shared by UndoStack and the GUI. */
inline std::string refusalSentence(const std::string& name, const std::string& action, bool locked) {
    if (locked)
        return action + " refused: track '" + name + "' is locked. Unlock it (right-click the track name, "
               "Unlock Edits) to change its regions, notes or automation.";
    return action + " refused: track '" + name + "' is frozen, so it plays its frozen audio and the edit "
           "would not be heard. Unfreeze it to change its regions or notes.";
}

/** The refusal sentence for one protected track inside a parsed snapshot. */
inline std::string refusalFor(const juce::var& track, const std::string& action, bool locked) {
    const auto name = track.getProperty("name", track.getProperty("id", {})).toString().toStdString();
    return refusalSentence(name, action, locked);
}

/** Empty when this one protected track kept its promise; otherwise the refusal. */
inline std::string checkOneTrack(const juce::var& before, const juce::var& afterSnapshot,
                                 const std::string& action) {
    const bool locked = static_cast<bool>(before.getProperty("edit_locked", false));
    const bool frozen = static_cast<bool>(before.getProperty("is_frozen", false));
    if (!locked && !frozen) return {};
    const auto after = trackInSnapshot(afterSnapshot, before.getProperty("id", {}).toString());
    // A frozen track may be deleted (old behaviour); a locked one may not.
    if (after.isVoid()) return locked ? refusalFor(before, action, true) : std::string{};
    if (propertyText(before, "regions") != propertyText(after, "regions"))
        return refusalFor(before, action, locked);
    if (locked && propertyText(before, "automation_lanes") != propertyText(after, "automation_lanes"))
        return refusalFor(before, action, true);
    return {};
}

} // namespace edit_protection_detail

/**
 * For the GUI, BEFORE a gesture starts: the sentence to show when this track
 * would refuse an edit of its regions, or empty when it would not.
 * Inputs: the track and the gesture's name. Output: sentence or "". No side effects.
 */
inline std::string protectedTrackRefusal(const Track& track, const std::string& action) {
    if (!track.editLocked && !track.isFrozen) return {};
    return edit_protection_detail::refusalSentence(track.name.empty() ? track.id : track.name, action,
                                                   track.editLocked);
}

/**
 * Compares the song before and after one edit.
 * Inputs: the two snapshots UndoStack already made, and the edit's name for the
 * sentence. Protection is read from BEFORE, so unlocking is itself allowed.
 * Output: empty string when nothing protected changed; otherwise the refusal.
 * Side effects: none.
 */
inline std::string protectedEditRefusal(const std::string& jsonBefore, const std::string& jsonAfter,
                                        const std::string& action) {
    const auto before = juce::JSON::parse(juce::String(jsonBefore));
    const auto after = juce::JSON::parse(juce::String(jsonAfter));
    if (auto* tracks = before.getProperty("tracks", {}).getArray())
        for (const auto& track : *tracks) {
            auto refusal = edit_protection_detail::checkOneTrack(track, after, action);
            if (!refusal.empty()) return refusal;
        }
    return {};
}

} // namespace MusiqueBox
