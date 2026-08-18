/**
 * EffectMetadata provides a single source of truth for built-in insert effect
 * parameter metadata (names, units, min/max/default bounds, skew) to prevent
 * drift across GUI controls, tooltips, automation lanes, and MCP schemas.
 */
#pragma once
#include <string>
#include <vector>
#include <algorithm>
#include <cmath>
#include <state/StateModels.h>

namespace MusiqueBox {

struct ParamMeta {
    std::string id;         // e.g. "frequency", "threshold"
    std::string name;       // e.g. "Frequency", "Threshold"
    std::string unit;       // e.g. "Hz", "dB", "ms", "%", ":1"
    float minValue{0.0f};
    float maxValue{1.0f};
    float defaultValue{0.5f};
    float skewFactor{1.0f}; // Mid-point skew factor for non-linear sliders (e.g. logarithmic freq)
};

inline const std::vector<ParamMeta>& getEffectParamMetadata(EffectType type) {
    static const std::vector<ParamMeta> eqParams = {
        { "hp_freq", "Highpass Freq", "Hz", 20.0f, 1000.0f, 20.0f, 0.35f },
        { "hp_q", "Highpass Q", "", 0.1f, 10.0f, 0.707f, 0.5f },
        { "peak_freq", "Peak Freq", "Hz", 20.0f, 20000.0f, 1000.0f, 0.35f },
        { "peak_q", "Peak Q", "", 0.1f, 10.0f, 0.707f, 0.5f },
        { "peak_gain", "Peak Gain", "dB", -24.0f, 24.0f, 0.0f, 1.0f }
    };
    
    static const std::vector<ParamMeta> compParams = {
        { "threshold", "Threshold", "dB", -60.0f, 0.0f, -12.0f, 1.0f },
        { "ratio", "Ratio", ":1", 1.0f, 20.0f, 4.0f, 0.5f },
        { "attack", "Attack", "ms", 0.1f, 100.0f, 10.0f, 0.4f },
        { "release", "Release", "ms", 10.0f, 1000.0f, 100.0f, 0.4f }
    };
    
    static const std::vector<ParamMeta> reverbParams = {
        { "room_size", "Room Size", "%", 0.0f, 1.0f, 0.5f, 1.0f },
        { "damping", "Damping", "%", 0.0f, 1.0f, 0.5f, 1.0f },
        { "wet_level", "Wet Level", "%", 0.0f, 1.0f, 0.33f, 1.0f },
        { "dry_level", "Dry Level", "%", 0.0f, 1.0f, 0.4f, 1.0f },
        { "width", "Width", "%", 0.0f, 1.0f, 1.0f, 1.0f }
    };
    
    static const std::vector<ParamMeta> emptyParams = {};

    switch (type) {
        case EffectType::EQ: return eqParams;
        case EffectType::Compressor: return compParams;
        case EffectType::Reverb: return reverbParams;
        default: return emptyParams;
    }
}

inline const ParamMeta* findParamMeta(EffectType type, const std::string& paramId) {
    const auto& params = getEffectParamMetadata(type);
    for (const auto& p : params) {
        if (p.id == paramId) return &p;
    }
    return nullptr;
}

inline bool validateEffectParamValue(EffectType type, const std::string& paramId, float value, std::string* outError = nullptr) {
    if (type == EffectType::VstPlugin) {
        return true;
    }

    // Bypass is a standard valid parameter for all insert effects
    if (paramId == "bypassed") {
        return true;
    }

    const ParamMeta* meta = findParamMeta(type, paramId);
    if (!meta) {
        if (outError) {
            *outError = "Unknown parameter '" + paramId + "' for effect type.";
        }
        return false;
    }
    if (value < meta->minValue || value > meta->maxValue) {
        if (outError) {
            *outError = "Parameter '" + paramId + "' value " + std::to_string(value) + 
                        " is out of valid range [" + std::to_string(meta->minValue) + 
                        ", " + std::to_string(meta->maxValue) + "].";
        }
        return false;
    }
    return true;
}

} // namespace MusiqueBox
