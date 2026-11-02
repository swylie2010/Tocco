#include <engine/ClapPluginFormat.h>
#include <engine/MockPluginSupport.h>
#include <engine/ClapHost.h>

namespace MusiqueBox {

ClapPluginFormat::ClapPluginFormat() {}

bool ClapPluginFormat::fileMightContainThisPluginType(const juce::String& fileOrIdentifier) {
    return fileOrIdentifier.endsWithIgnoreCase(".clap");
}

juce::String ClapPluginFormat::getNameOfPluginFromIdentifier(const juce::String& fileOrIdentifier) {
    juce::File f(fileOrIdentifier);
    return f.getFileNameWithoutExtension();
}

bool ClapPluginFormat::pluginNeedsRescanning(const juce::PluginDescription& d) {
    return juce::File(d.fileOrIdentifier).getLastModificationTime() != d.lastFileModTime;
}

bool ClapPluginFormat::doesPluginStillExist(const juce::PluginDescription& description) {
    if (MockPlugins::enabled() && description.fileOrIdentifier.startsWith("Mock CLAP"))
        return true;
    return juce::File(description.fileOrIdentifier).existsAsFile();
}

juce::FileSearchPath ClapPluginFormat::getDefaultLocationsToSearch() {
    juce::FileSearchPath path;
#if JUCE_WINDOWS
    path.add(juce::File("C:\\Program Files\\Common Files\\CLAP"));
    juce::String localAppData = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getFullPathName();
    if (localAppData.isNotEmpty()) {
        path.add(juce::File(localAppData).getChildFile("Programs").getChildFile("CLAP"));
    }
#elif JUCE_MAC
    path.add(juce::File("/Library/Audio/Plug-Ins/CLAP"));
    path.add(juce::File("~/Library/Audio/Plug-Ins/CLAP"));
#else
    path.add(juce::File("/usr/lib/clap"));
    path.add(juce::File("~/.clap"));
#endif
    return path;
}

juce::StringArray ClapPluginFormat::searchPathsForPlugins(const juce::FileSearchPath& searchPath,
                                                         bool recursive,
                                                         bool /*allowPluginsWhichRequireFileSearch*/) {
    juce::StringArray result;
    juce::Array<juce::File> files;
    searchPath.findChildFiles(files, juce::File::findFiles, recursive, "*.clap");
    for (const auto& file : files) {
        result.add(file.getFullPathName());
    }
    return result;
}

void ClapPluginFormat::findAllTypesForFile(juce::OwnedArray<juce::PluginDescription>& results,
                                            const juce::String& fileOrIdentifier) {
    if (!fileMightContainThisPluginType(fileOrIdentifier))
        return;

    discoverClap(fileOrIdentifier, results);
}

void ClapPluginFormat::createPluginInstance(const juce::PluginDescription& description,
                                             double initialSampleRate,
                                             int initialBufferSize,
                                             PluginCreationCallback callback) {
    if (MockPlugins::enabled()) {
        if (auto mock = MockPlugins::create(description)) {
            callback(std::move(mock), "");
            return;
        }
    }
    std::unique_ptr<juce::AudioPluginInstance> instance;
    juce::String error;
    try {
        instance = loadClap(description);
        instance->setRateAndBufferSizeDetails(initialSampleRate, initialBufferSize);
    } catch (const std::exception& e) { error = e.what(); }
      catch (...) { error = "CLAP initialization failed with an unknown exception."; }
    callback(std::move(instance), error);
}

} // namespace MusiqueBox
