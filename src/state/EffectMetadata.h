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
    /** F70: a parameter that is a CHOICE, not an amount (which amp, which cabinet). Entry k names
        the value minValue + k, so a person picks a word and the song stores a whole number.
        Empty for every ordinary knob. */
    std::vector<std::string> choices{};
};

/** The word for `value` of a choice parameter, or "" when `meta` is not a choice. */
inline std::string choiceLabel(const ParamMeta& meta, float value) {
    if (meta.choices.empty()) return {};
    const int k = static_cast<int>(std::lround(value - meta.minValue));
    return meta.choices[static_cast<size_t>(std::clamp(k, 0, static_cast<int>(meta.choices.size()) - 1))];
}

inline std::string effectTypeName(EffectType type) {
    switch (type) {
        case EffectType::EQ: return "EQ";
        case EffectType::Compressor: return "Compressor";
        case EffectType::Reverb: return "Reverb";
        case EffectType::Delay: return "Delay";
        case EffectType::Chorus: return "Chorus";
        case EffectType::Limiter: return "Limiter";
        case EffectType::AmpSim: return "AmpSim";
        case EffectType::Pedalboard: return "Pedalboard";
        case EffectType::Gate: return "Gate";
        case EffectType::DeEsser: return "DeEsser";
        case EffectType::Saturation: return "Saturation";
        case EffectType::StereoWidth: return "StereoWidth";
        case EffectType::PitchShift: return "PitchShift";
        case EffectType::ModulationDelay: return "ModulationDelay";
        case EffectType::VstPlugin: return "VstPlugin";
    }
    return "Unknown";
}

inline const std::vector<ParamMeta>& getEffectParamMetadata(EffectType type) {
    static const std::vector<ParamMeta> eqParams = {
        { "hp_freq", "Highpass Freq", "Hz", 20.0f, 1000.0f, 20.0f, 0.35f },
        { "hp_q", "Highpass Q", "", 0.1f, 10.0f, 0.707f, 0.5f },
        { "low_freq", "Low Shelf Freq", "Hz", 20.0f, 1000.0f, 100.0f, 0.35f },
        { "low_gain", "Low Shelf Gain", "dB", -24.0f, 24.0f, 0.0f, 1.0f },
        { "peak_freq", "Peak Freq", "Hz", 20.0f, 20000.0f, 1000.0f, 0.35f },
        { "peak_q", "Peak Q", "", 0.1f, 10.0f, 0.707f, 0.5f },
        { "peak_gain", "Peak Gain", "dB", -24.0f, 24.0f, 0.0f, 1.0f },
        { "high_freq", "High Shelf Freq", "Hz", 1000.0f, 20000.0f, 6000.0f, 0.35f },
        { "high_gain", "High Shelf Gain", "dB", -24.0f, 24.0f, 0.0f, 1.0f },
        { "lp_freq", "Lowpass Freq", "Hz", 1000.0f, 20000.0f, 20000.0f, 0.35f },
        { "lp_q", "Lowpass Q", "", 0.1f, 10.0f, 0.707f, 0.5f }
    };
    
    static const std::vector<ParamMeta> compParams = {
        { "threshold", "Threshold", "dB", -60.0f, 0.0f, -12.0f, 1.0f },
        { "ratio", "Ratio", ":1", 1.0f, 20.0f, 4.0f, 0.5f },
        { "attack", "Attack", "ms", 0.1f, 100.0f, 10.0f, 0.4f },
        { "release", "Release", "ms", 10.0f, 1000.0f, 100.0f, 0.4f },
        { "makeup_gain", "Makeup Gain", "dB", -12.0f, 24.0f, 0.0f, 1.0f }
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
        { "mix", "Mix", "%", 0.0f, 1.0f, 0.33f, 1.0f },
        { "sync", "Tempo Sync", "", 0.0f, 1.0f, 0.0f, 1.0f },
        { "sync_beats", "Sync Division", "beats", 0.0625f, 16.0f, 1.0f, 0.5f }
    };

    static const std::vector<ParamMeta> chorusParams = {
        { "rate", "Rate", "Hz", 0.1f, 10.0f, 1.5f, 0.4f },
        { "depth", "Depth", "ms", 0.0f, 20.0f, 5.0f, 0.5f },
        { "mix", "Mix", "%", 0.0f, 1.0f, 0.4f, 1.0f }
    };

    static const std::vector<ParamMeta> limiterParams = {
        { "ceiling", "Ceiling (Sample Peak)", "dB", -24.0f, 0.0f, -0.1f, 1.0f },
        { "release", "Release", "ms", 1.0f, 1000.0f, 100.0f, 0.4f }
    };

    // F70: amp_model and cab_model are choices (GuitarAmp.h names them); an insert saved before
    // F70 has no amp_model and the engine keeps it on the Classic amp. A NEW or reset amp starts
    // on Guitar - Clean with the cabinet that matches it.
    static const std::vector<ParamMeta> ampSimParams = {
        { "amp_model", "Amp", "", 0.0f, 6.0f, 1.0f, 1.0f,
          { "Classic (before F70)", "Guitar - Clean", "Guitar - Edge of Breakup", "Guitar - High Gain",
            "Bass - Clean", "Bass - Warm", "Bass - Driven" } },
        { "input_gain", "Input", "dB", -12.0f, 12.0f, 0.0f, 1.0f },
        { "gain", "Gain", "", 0.0f, 10.0f, 3.0f, 1.0f },
        { "bass", "Bass", "dB", -12.0f, 12.0f, 0.0f, 1.0f },
        { "mid", "Mid", "dB", -12.0f, 12.0f, 0.0f, 1.0f },
        { "treble", "Treble", "dB", -12.0f, 12.0f, 0.0f, 1.0f },
        { "presence", "Presence", "dB", -12.0f, 12.0f, 0.0f, 1.0f },
        { "master", "Output", "", 0.0f, 2.0f, 1.0f, 1.0f },
        { "cab_model", "Cabinet", "", -1.0f, 5.0f, -1.0f, 1.0f,
          { "Matches the amp", "No cabinet (direct)", "1x12 open back", "2x12 closed back",
            "4x12 closed back", "Bass 1x15", "Bass 4x10" } },
        { "mic_position", "Mic (centre-edge)", "", 0.0f, 1.0f, 0.0f, 1.0f },
        { "cab_sim", "Cabinet On", "", 0.0f, 1.0f, 1.0f, 1.0f }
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
        { "attack", "Attack", "ms", 0.1f, 100.0f, 1.0f, 0.4f },
        { "hold", "Hold", "ms", 0.0f, 500.0f, 20.0f, 0.5f },
        { "release", "Release", "ms", 10.0f, 1000.0f, 100.0f, 0.4f },
        { "range", "Range", "dB", -80.0f, 0.0f, -80.0f, 1.0f }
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

/**
 * The value an effect's parameter has right now, the way the engine reads it: the
 * "parameters" entry when there is one, else the older named field, else the default.
 * Returns false when the effect has no such parameter.
 */
inline bool readInsertParameter(const InsertEffect& fx, const std::string& paramId, float& out) {
    if (auto it = fx.parameters.find(paramId); it != fx.parameters.end()) { out = it->second; return true; }
    if (paramId == "bypassed") { out = fx.isBypassed ? 1.0f : 0.0f; return true; }
    if (paramId == "low_gain" && fx.type == EffectType::EQ) { out = fx.eqLowGain; return true; }
    if (paramId == "high_gain" && fx.type == EffectType::EQ) { out = fx.eqHighGain; return true; }
    if (paramId == "delay_ms") { out = fx.delayMs; return true; }
    if (paramId == "feedback") { out = fx.delayFeedback; return true; }
    if (paramId == "mix") { out = fx.type == EffectType::Chorus ? fx.chorusMix : fx.delayMix; return true; }
    if (paramId == "rate") { out = fx.chorusRate; return true; }
    if (paramId == "depth") { out = fx.chorusDepth; return true; }
    if (paramId == "ceiling") { out = fx.limiterCeiling; return true; }
    if (paramId == "release" && fx.type == EffectType::Limiter) { out = fx.limiterRelease; return true; }
    if (paramId == "release" && fx.type == EffectType::Compressor) { out = fx.compReleaseMs; return true; }
    // F70: an amp saved before F70 has no amp_model and the engine plays it as Classic (0). The
    // metadata default (Guitar - Clean) is what a NEW amp gets; reporting it here would show the
    // wrong amp and make an Undo write Clean into an old song.
    if (paramId == "amp_model" && fx.type == EffectType::AmpSim) { out = 0.0f; return true; }
    const auto* meta = findParamMeta(fx.type, paramId);
    if (meta == nullptr) return false;
    out = meta->defaultValue;
    return true;
}

/**
 * Write one effect parameter, keeping the older named fields in step so every reader
 * (engine, file, editor) sees the same number. No range check here: callers validate
 * with validateEffectParamValue first. Side effect: changes `fx` only.
 */
inline void writeInsertParameter(InsertEffect& fx, const std::string& paramId, float value) {
    fx.parameters[paramId] = value;
    if (paramId == "bypassed") fx.isBypassed = (value >= 0.5f);
    else if (paramId == "low_gain" && fx.type == EffectType::EQ) fx.eqLowGain = value;
    else if (paramId == "high_gain" && fx.type == EffectType::EQ) fx.eqHighGain = value;
    else if (paramId == "delay_ms") fx.delayMs = value;
    else if (paramId == "feedback") fx.delayFeedback = value;
    else if (paramId == "mix") { fx.delayMix = value; fx.chorusMix = value; }
    else if (paramId == "rate") fx.chorusRate = value;
    else if (paramId == "depth") fx.chorusDepth = value;
    else if (paramId == "ceiling") fx.limiterCeiling = value;
    else if (paramId == "release" && fx.type == EffectType::Limiter) fx.limiterRelease = value;
}

} // namespace MusiqueBox
