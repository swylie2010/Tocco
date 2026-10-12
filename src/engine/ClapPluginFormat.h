#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

namespace MusiqueBox {

class ClapPluginFormat : public juce::AudioPluginFormat {
public:
    ClapPluginFormat();
    ~ClapPluginFormat() override = default;

    juce::String getName() const override { return "CLAP"; }
    bool canScanForPlugins() const override { return true; }
    bool isPackage() const { return false; }

    bool pluginNeedsRescanning(const juce::PluginDescription& description) override;
    bool doesPluginStillExist(const juce::PluginDescription& description) override;
    bool isTrivialToScan() const override { return false; }

    void findAllTypesForFile(juce::OwnedArray<juce::PluginDescription>& results,
                             const juce::String& fileOrIdentifier) override;

    bool fileMightContainThisPluginType(const juce::String& fileOrIdentifier) override;
    juce::String getNameOfPluginFromIdentifier(const juce::String& fileOrIdentifier) override;
    bool pluginCanBeAddedToKnownList(const juce::PluginDescription& description) {
        return description.pluginFormatName == "CLAP";
    }

    juce::FileSearchPath getDefaultLocationsToSearch() override;

    juce::StringArray searchPathsForPlugins(const juce::FileSearchPath& searchPath,
                                            bool recursive,
                                            bool allowPluginsWhichRequireFileSearch) override;

    void createPluginInstance(const juce::PluginDescription& description,
                              double initialSampleRate,
                              int initialBufferSize,
                              PluginCreationCallback callback) override;

    bool requiresUnblockedMessageThreadDuringCreation(const juce::PluginDescription&) const override {
        return false;
    }
};

} // namespace MusiqueBox
