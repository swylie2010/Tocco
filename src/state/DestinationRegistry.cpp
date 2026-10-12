/*
 * DestinationRegistry.cpp
 * ==============================================================================
 * Purpose: Implementation of DestinationRegistry for loading export destination definitions.
 * ==============================================================================
 */

#include "state/DestinationRegistry.h"

namespace MusiqueBox {

DestinationRegistry& DestinationRegistry::getInstance() {
    static DestinationRegistry instance;
    return instance;
}

void DestinationRegistry::clearForTesting() {
    const juce::ScopedLock lock(mLock);
    mDestinations.clear();
}

bool DestinationRegistry::registerDestinationFromJson(const juce::var& json, const juce::File& sourceFile) {
    if (!json.isObject()) return false;

    auto* obj = json.getDynamicObject();
    if (!obj || !obj->hasProperty("id")) return false;

    DestinationDefinition def;
    def.id = obj->getProperty("id").toString().toStdString();
    def.name = obj->getProperty("name").toString().toStdString();
    def.type = obj->getProperty("type").toString().toStdString();
    def.defaultFolder = obj->getProperty("default_folder").toString().toStdString();
    def.format = obj->getProperty("format").toString().toStdString();
    def.bitDepth = static_cast<int>(obj->getProperty("bit_depth"));
    def.bitrateKbps = static_cast<int>(obj->getProperty("bitrate_kbps"));
    def.targetLoudnessLufs = static_cast<float>(static_cast<double>(obj->getProperty("target_loudness_lufs")));
    def.description = obj->getProperty("description").toString().toStdString();
    def.sourceFile = sourceFile;

    if (def.id.empty()) return false;

    const juce::ScopedLock lock(mLock);
    mDestinations[def.id] = def;
    return true;
}

void DestinationRegistry::scanDestinationsDirectory(const juce::File& destDir) {
    if (!destDir.isDirectory()) return;

    auto files = destDir.findChildFiles(juce::File::findFiles, false, "*.json");
    for (const auto& file : files) {
        auto parsed = juce::JSON::parse(file);
        if (parsed.isObject()) {
            registerDestinationFromJson(parsed, file);
        }
    }
}

bool DestinationRegistry::scanDefaultDestinationsDirectory() {
    juce::File exeDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
    juce::File assetsDestDir = exeDir.getChildFile("assets").getChildFile("destinations");
    if (!assetsDestDir.isDirectory()) {
        assetsDestDir = juce::File::getCurrentWorkingDirectory().getChildFile("assets").getChildFile("destinations");
    }
    scanDestinationsDirectory(assetsDestDir);
    const juce::ScopedLock lock(mLock);
    return !mDestinations.empty();
}

std::vector<DestinationDefinition> DestinationRegistry::getDestinations() const {
    const juce::ScopedLock lock(mLock);
    std::vector<DestinationDefinition> result;
    result.reserve(mDestinations.size());
    for (const auto& kv : mDestinations) {
        result.push_back(kv.second);
    }
    return result;
}

bool DestinationRegistry::findDestination(const std::string& id, DestinationDefinition& outDef) const {
    const juce::ScopedLock lock(mLock);
    auto it = mDestinations.find(id);
    if (it == mDestinations.end()) return false;
    outDef = it->second;
    return true;
}

} // namespace MusiqueBox
