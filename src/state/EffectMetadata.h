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
    
    static const std::vector<ParamMeta> delayParams = {
        { "delay_ms", "Delay Time", "ms", 1.0f, 2000.0f, 200.0f, 0.4f },
        { "feedback", "Feedback", "%", 0.0f, 0.95f, 0.3f, 1.0f },
        { "mix", "Mix", "%", 0.0f, 1.0f, 0.33f, 1.0f }
    };

    static const std::vector<ParamMeta> chorusParams = {
        { "rate", "Rate", "Hz", 0.1f, 10.0f, 1.5f, 0.4f },
        { "depth", "Depth", "ms", 0.0f, 20.0f, 5.0f, 0.5f },
        { "mix", "Mix", "%", 0.0f, 1.0f, 0.4f, 1.0f }
    };

    static const std::vector<ParamMeta> limiterParams = {
        { "ceiling", "Ceiling", "dB", -24.0f, 0.0f, -0.1f, 1.0f },
        { "release", "Release", "ms", 1.0f, 1000.0f, 100.0f, 0.4f }
    };

    static const std::vector<ParamMeta> ampSimParams = {
        { "gain", "Gain", "", 0.0f, 10.0f, 3.0f, 1.0f },
        { "bass", "Bass", "dB", -12.0f, 12.0f, 0.0f, 1.0f },
        { "mid", "Mid", "dB", -12.0f, 12.0f, 0.0f, 1.0f },
        { "treble", "Treble", "dB", -12.0f, 12.0f, 0.0f, 1.0f },
        { "presence", "Presence", "dB", -12.0f, 12.0f, 0.0f, 1.0f },
        { "master", "Master", "", 0.0f, 2.0f, 1.0f, 1.0f },
        { "cab_sim", "Cab Sim", "", 0.0f, 1.0f, 1.0f, 1.0f }
    };

    static const std::vector<ParamMeta> pedalboardParams = {
        { "overdrive_enable", "Overdrive Enable", "", 0.0f, 1.0f, 0.0f, 1.0f },
        { "overdrive_drive", "Overdrive Drive", "", 0.0f, 10.0f, 3.0f, 1.0f },
        { "overdrive_tone", "Overdrive Tone", "dB", -12.0f, 12.0f, 0.0f, 1.0f },
        { "overdrive_level", "Overdrive Level", "", 0.0f, 2.0f, 1.0f, 1.0f },
        { "fuzz_enable", "Fuzz Enable", "", 0.0f, 1.0f, 0.0f, 1.0f },
        { "fuzz_fuzz", "Fuzz Drive", "", 0.0f, 10.0f, 5.0f, 1.0f },
        { "fuzz_tone", "Fuzz Tone", "dB", -12.0f, 12.0f, 0.0f, 1.0f },
        { "fuzz_level", "Fuzz Level", "", 0.0f, 2.0f, 1.0f, 1.0f },
        { "phaser_enable", "Phaser Enable", "", 0.0f, 1.0f, 0.0f, 1.0f },
        { "phaser_rate", "Phaser Rate", "Hz", 0.1f, 10.0f, 1.0f, 0.5f },
        { "phaser_depth", "Phaser Depth", "%", 0.0f, 1.0f, 0.5f, 1.0f },
        { "phaser_feedback", "Phaser Feedback", "%", 0.0f, 0.95f, 0.3f, 1.0f },
        { "flanger_enable", "Flanger Enable", "", 0.0f, 1.0f, 0.0f, 1.0f },
        { "flanger_rate", "Flanger Rate", "Hz", 0.1f, 5.0f, 0.5f, 0.5f },
        { "flanger_depth", "Flanger Depth", "ms", 0.1f, 10.0f, 3.0f, 0.5f },
        { "flanger_feedback", "Flanger Feedback", "%", 0.0f, 0.95f, 0.4f, 1.0f },
        { "tremolo_enable", "Tremolo Enable", "", 0.0f, 1.0f, 0.0f, 1.0f },
        { "tremolo_rate", "Tremolo Rate", "Hz", 0.5f, 15.0f, 4.0f, 0.5f },
        { "tremolo_depth", "Tremolo Depth", "%", 0.0f, 1.0f, 0.5f, 1.0f },
        { "autowah_enable", "Auto-Wah Enable", "", 0.0f, 1.0f, 0.0f, 1.0f },
        { "autowah_sens", "Auto-Wah Sens", "%", 0.0f, 1.0f, 0.5f, 1.0f },
        { "autowah_freq", "Auto-Wah Freq", "Hz", 200.0f, 4000.0f, 1000.0f, 0.4f },
        { "gate_enable", "Gate Enable", "", 0.0f, 1.0f, 0.0f, 1.0f },
        { "gate_threshold", "Gate Threshold", "dB", -80.0f, 0.0f, -45.0f, 1.0f },
        { "gate_release", "Gate Release", "ms", 10.0f, 1000.0f, 100.0f, 0.4f }
    };

    static const std::vector<ParamMeta> gateParams = {
        { "threshold", "Threshold", "dB", -80.0f, 0.0f, -45.0f, 1.0f },
        { "release", "Release", "ms", 10.0f, 1000.0f, 100.0f, 0.4f }
    };

    static const std::vector<ParamMeta> deesserParams = {
        { "freq", "Frequency", "Hz", 3000.0f, 10000.0f, 6500.0f, 0.4f },
        { "threshold", "Threshold", "dB", -60.0f, 0.0f, -20.0f, 1.0f },
        { "amount", "Amount", "%", 0.0f, 100.0f, 50.0f, 1.0f }
    };

    static const std::vector<ParamMeta> saturationParams = {
        { "drive", "Drive", "", 1.0f, 10.0f, 3.0f, 1.0f },
        { "warmth", "Warmth", "dB", -6.0f, 6.0f, 0.0f, 1.0f },
        { "mix", "Mix", "", 0.0f, 1.0f, 1.0f, 1.0f }
    };

    static const std::vector<ParamMeta> stereoWidthParams = {
        { "width", "Width", "%", 0.0f, 200.0f, 100.0f, 1.0f }
    };

    static const std::vector<ParamMeta> pitchShiftParams = {
        { "semitones", "Semitones", "st", -12.0f, 12.0f, 0.0f, 1.0f },
        { "cents", "Cents", "ct", -100.0f, 100.0f, 0.0f, 1.0f }
    };

    static const std::vector<ParamMeta> modDelayParams = {
        { "delay_ms", "Time", "ms", 10.0f, 1000.0f, 250.0f, 0.4f },
        { "rate", "Rate", "Hz", 0.1f, 10.0f, 1.0f, 0.5f },
        { "depth", "Depth", "ms", 0.0f, 10.0f, 3.0f, 0.5f },
        { "feedback", "Feedback", "%", 0.0f, 0.95f, 0.4f, 1.0f },
        { "mix", "Mix", "%", 0.0f, 1.0f, 0.33f, 1.0f }
    };

    static const std::vector<ParamMeta> emptyParams = {};

    switch (type) {
        case EffectType::EQ: return eqParams;
        case EffectType::Compressor: return compParams;
        case EffectType::Reverb: return reverbParams;
        case EffectType::Delay: return delayParams;
        case EffectType::Chorus: return chorusParams;
        case EffectType::Limiter: return limiterParams;
        case EffectType::AmpSim: return ampSimParams;
        case EffectType::Pedalboard: return pedalboardParams;
        case EffectType::Gate: return gateParams;
        case EffectType::DeEsser: return deesserParams;
        case EffectType::Saturation: return saturationParams;
        case EffectType::StereoWidth: return stereoWidthParams;
        case EffectType::PitchShift: return pitchShiftParams;
        case EffectType::ModulationDelay: return modDelayParams;
        default: return emptyParams;
    }
}

/** The automation parameter table is the metadata table. Adding ParamMeta
    automatically makes that id discoverable by automation consumers. */
inline std::vector<std::string> getAutomatableEffectParameterIds(EffectType type) {
    std::vector<std::string> ids;
    const auto& metadata = getEffectParamMetadata(type);
    ids.reserve(metadata.size());
    for (const auto& param : metadata) ids.push_back(param.id);
    return ids;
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
