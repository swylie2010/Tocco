#include <engine/ClapPluginFormat.h>
#include <engine/MockPluginSupport.h>

namespace MusiqueBox {

ClapPluginFormat::ClapPluginFormat() {}

bool ClapPluginFormat::fileMightContainThisPluginType(const juce::String& fileOrIdentifier) {
    return fileOrIdentifier.endsWithIgnoreCase(".clap");
}

juce::String ClapPluginFormat::getNameOfPluginFromIdentifier(const juce::String& fileOrIdentifier) {
    juce::File f(fileOrIdentifier);
    return f.getFileNameWithoutExtension();
}

bool ClapPluginFormat::pluginNeedsRescanning(const juce::PluginDescription&) {
    return false;
}

bool ClapPluginFormat::doesPluginStillExist(const juce::PluginDescription& description) {
    if (description.fileOrIdentifier.endsWith("_mock_identifier") || description.fileOrIdentifier.endsWith(".clap"))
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

    juce::File file(fileOrIdentifier);

    auto* desc = new juce::PluginDescription();
    desc->name = getNameOfPluginFromIdentifier(fileOrIdentifier);
    desc->descriptiveName = desc->name;
    desc->pluginFormatName = "CLAP";
    desc->category = desc->name.containsIgnoreCase("synth") || desc->name.containsIgnoreCase("instrument") ? "Synth" : "Effect";
    desc->manufacturerName = "CLAP Vendor";
    desc->version = "1.0.0";
    desc->fileOrIdentifier = fileOrIdentifier;
    desc->lastFileModTime = file.getLastModificationTime();
    desc->numInputChannels = 2;
    desc->numOutputChannels = 2;
    desc->isInstrument = desc->name.containsIgnoreCase("synth") || desc->name.containsIgnoreCase("instrument");
    desc->uniqueId = static_cast<int>(fileOrIdentifier.hash());

    results.add(desc);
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
    callback(nullptr, "CLAP binary loader: file '" + description.fileOrIdentifier + "' does not export CLAP entrypoint");
}

} // namespace MusiqueBox
