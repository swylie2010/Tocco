#pragma once

/*
 * DestinationRegistry.h
 * ==============================================================================
 * Purpose: Manages export destinations loaded dynamically from assets/destinations/*.json.
 *          Destinations are data — adding or customizing export targets is a file change.
 * Thread Safety: Thread-safe read/write using CriticalSection locks.
 * ==============================================================================
 */

#include <juce_core/juce_core.h>
#include <string>
#include <vector>
#include <map>

namespace MusiqueBox {

struct DestinationDefinition {
    std::string id;
    std::string name;
    std::string type{"folder"}; // "folder", "ostinati", "streaming"
    std::string defaultFolder{"exports"};
    std::string format{"wav"};
    int bitDepth{16};
    int bitrateKbps{256};
    float targetLoudnessLufs{-14.0f};
    std::string description;
    juce::File sourceFile;
};

class DestinationRegistry {
public:
    static DestinationRegistry& getInstance();

    void scanDestinationsDirectory(const juce::File& destDir);
    bool scanDefaultDestinationsDirectory();
    bool registerDestinationFromJson(const juce::var& json, const juce::File& sourceFile = juce::File());

    std::vector<DestinationDefinition> getDestinations() const;
    bool findDestination(const std::string& id, DestinationDefinition& outDef) const;
    void clearForTesting();

private:
    DestinationRegistry() = default;
    mutable juce::CriticalSection mLock;
    std::map<std::string, DestinationDefinition> mDestinations;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(DestinationRegistry)
};

} // namespace MusiqueBox
