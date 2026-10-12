/** One visible policy for every project picker and extension decision. */
#pragma once

#include <juce_core/juce_core.h>

namespace MusiqueBox {

inline juce::String projectFileWildcard()
{
    return "*.tocco;*.json;*.mbx";
}

inline juce::String preferredProjectExtension()
{
    return ".tocco";
}

inline bool isSupportedProjectFile(const juce::File& file)
{
    const auto ext = file.getFileExtension().toLowerCase();
    return ext == ".tocco" || ext == ".json" || ext == ".mbx";
}

inline juce::File withPreferredProjectExtension(const juce::File& chosen)
{
    if (chosen == juce::File() || isSupportedProjectFile(chosen)) return chosen;
    return chosen.withFileExtension(preferredProjectExtension());
}

} // namespace MusiqueBox
