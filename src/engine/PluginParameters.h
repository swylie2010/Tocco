/** F71 saved parameter overlays. Names remain compatible with older projects;
 * repeated/truncated labels use distinct keys so recall cannot merge controls.
 * Message/offline threads only: builds small maps and strings, never audio. */
#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <map>
#include <set>
#include <string>
#include <vector>
#include <cmath>

namespace MusiqueBox {
/** Generate one unambiguous key per exposed parameter, preserving unique names. */
inline std::vector<std::string> pluginParameterKeys(const juce::AudioProcessor& processor) {
    std::map<std::string, int> counts;
    std::set<std::string> reserved;
    std::vector<std::string> keys;
    for (auto* parameter : processor.getParameters()) {
        auto name = parameter->getName(64).toStdString();
        ++counts[name]; reserved.insert(name); keys.push_back(std::move(name));
    }
    for (size_t i = 0; i < keys.size(); ++i) if (keys[i].empty() || counts[keys[i]] > 1) {
        auto key = std::string("@tocco/parameter/") + std::to_string(i);
        while (reserved.count(key)) key += "/";
        reserved.insert(key); keys[i] = std::move(key);
    }
    return keys;
}

/** Snapshot normalized values; opaque vendor state still owns all hidden settings. */
inline std::map<std::string, float> capturedPluginParameters(const juce::AudioProcessor& processor) {
    const auto keys = pluginParameterKeys(processor);
    std::map<std::string, float> values;
    for (int i = 0; i < processor.getParameters().size(); ++i)
        values[keys[static_cast<size_t>(i)]] = processor.getParameters()[i]->getValue();
    return values;
}

/** Restore distinct keys and legacy names. Legacy ambiguous names retain first-match behavior. */
inline void applySavedPluginParameters(juce::AudioProcessor& processor,
    const std::map<std::string, float>& values, bool notify) {
    const auto keys = pluginParameterKeys(processor);
    for (const auto& [key, value] : values) {
        for (int i = 0; i < processor.getParameters().size(); ++i) {
            auto* parameter = processor.getParameters()[i];
            if (keys[static_cast<size_t>(i)] != key && parameter->getName(64).toStdString() != key
                && parameter->getName(100).toStdString() != key) continue;
            if (std::isfinite(value) && std::abs(parameter->getValue() - value) > 0.00001f) {
                if (notify) parameter->setValueNotifyingHost(value);
                else parameter->setValue(value);
            }
            break;
        }
    }
}
}
