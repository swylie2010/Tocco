/** F58: source ownership inventory before removing a take choice.
 * Sources are always retained by take removal. This read-only inventory names
 * current and Undo owners; version media live in their separate owned store.
 * No recording or source-file garbage collection is authorized by this service.
 */
#pragma once
#include <state/UndoStack.h>
#include <state/PublishService.h>
#include <state/ProjectVersions.h>
#include <state/PathUtils.h>
#include <map>

namespace MusiqueBox {
/** Present each protected source with the owners that prevent physical cleanup. */
inline juce::Array<juce::var> takeSourceOwnerRows(const std::map<std::string, juce::StringArray>& owners) {
    juce::Array<juce::var> rows;
    for (const auto& [path, held] : owners) {
        juce::DynamicObject::Ptr row = new juce::DynamicObject();
        row->setProperty("source", juce::String(path)); row->setProperty("protected_by", held.joinIntoString(", "));
        row->setProperty("may_delete", false); rows.add(juce::var(row.get()));
    }
    return rows;
}
/** Enumerate protected references conservatively, including unresolved paths. */
inline juce::var protectedTakeSources(const ProjectState& song, const UndoStack& history) {
    std::map<std::string, juce::StringArray> owners;
    auto add = [&](const std::string& ref, const std::string& owner) {
        const auto path = resolveAssetPath(ref, song);
        owners[path == juce::File() ? ref : path.getFullPathName().toStdString()].addIfNotAlreadyThere(owner);
    };
    for (const auto& track : song.tracks) for (const auto& region : track.regions) {
        if (region.type == RegionType::Audio) add(region.fileReference, "region " + region.id);
        for (const auto& take : region.takes) if (!take.fileReference.empty()) add(take.fileReference, "take " + take.takeId);
    }
    std::vector<std::string> undo;
    history.collectReferencedFiles(undo, song);
    for (const auto& ref : undo) add(ref, "Undo/Redo");
    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    result->setProperty("protected_sources", takeSourceOwnerRows(owners));
    result->setProperty("version_store_protected", versionStoreFolder(song).getFullPathName());
    result->setProperty("policy", "Take removal deletes a choice only. Original sources, history and kept-version media are protected; no source-file cleanup runs.");
    return juce::var(result.get());
}
} // namespace MusiqueBox
