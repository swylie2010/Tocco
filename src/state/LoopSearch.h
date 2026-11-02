/** Shared, case-insensitive loop search for the browser and agent catalogue.
    Metadata only: no file I/O and no changes to the song or library. */
#pragma once
#include <juce_core/juce_core.h>

namespace MusiqueBox {
/** Both catalogue entries and browser metadata expose the same musical fields. */
template <typename Entry>
bool loopMatchesSearch(const Entry& entry, const juce::String& query) {
    const auto text = query.trim();
    if (text.isEmpty()) return true;
    for (const auto* field : {&entry.name, &entry.filename, &entry.genre, &entry.key, &entry.role})
        if (juce::String(*field).containsIgnoreCase(text)) return true;
    for (const auto& tag : entry.tags)
        if (juce::String(tag).containsIgnoreCase(text)) return true;
    return false;
}
}
