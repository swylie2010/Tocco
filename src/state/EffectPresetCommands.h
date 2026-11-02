/**
 * EffectPresetCommands.h -- F69: slot reordering, effect reset, and curated effect presets.
 * =========================================================================================
 * Included at the end of CommandVocabulary.h (uses resolveInsertChain, syncInsertChain,
 * parseInsertEffectFromJson, and EffectMetadata.h).
 * Thread use: message thread, through UndoStack.
 */
#pragma once

#include <state/EffectMetadata.h>

namespace MusiqueBox {

/** Information about a single-effect preset in assets/effect_presets/ or assets/channel_strips/. */
struct EffectPresetInfo {
    std::string name;
    std::string filename;
    std::string effectType;
    juce::File file;
};

/** Locate assets/<subDir> relative to the project or executable. */
inline juce::File findAssetsSubDir(const std::string& projectFilePath, const char* subDir) {
    juce::File rootDir = !projectFilePath.empty()
        ? juce::File(projectFilePath).getParentDirectory()
        : juce::File::getCurrentWorkingDirectory();
    juce::File dir = rootDir.getChildFile("assets").getChildFile(subDir);
    if (dir.exists()) return dir;
    return juce::File::getSpecialLocation(juce::File::currentExecutableFile)
        .getParentDirectory().getChildFile("assets").getChildFile(subDir);
}

/** Parse a single-effect preset JSON file into `outFx` and optional `outName`. */
inline bool parseSingleEffectPresetFile(const juce::File& file, InsertEffect& outFx,
                                        std::string* outName = nullptr) {
    const juce::var parsed = juce::JSON::parse(file);
    auto* obj = parsed.getDynamicObject();
    if (obj == nullptr) return false;
    if (outName != nullptr) {
        *outName = obj->hasProperty("name")
            ? obj->getProperty("name").toString().toStdString()
            : file.getFileNameWithoutExtension().toStdString();
    }
    if (obj->hasProperty("inserts") && obj->getProperty("inserts").isArray()) {
        auto* inserts = obj->getProperty("inserts").getArray();
        return inserts != nullptr && inserts->size() == 1
            && parseInsertEffectFromJson(inserts->getReference(0), outFx);
    }
    if (obj->hasProperty("type") || obj->hasProperty("effect_type")) {
        juce::var copy = parsed;
        if (!obj->hasProperty("type")) {
            copy.getDynamicObject()->setProperty("type", obj->getProperty("effect_type"));
        }
        return parseInsertEffectFromJson(copy, outFx);
    }
    return false;
}

/** List all available single-effect presets, optionally filtered by effect type name. */
inline std::vector<EffectPresetInfo> getAvailableEffectPresets(const std::string& projectFilePath = "",
                                                               const std::string& effectTypeFilter = "") {
    std::vector<EffectPresetInfo> result;
    auto collectFromDir = [&](const juce::File& dir, bool requireInsertKind) {
        if (!dir.exists()) return;
        auto files = dir.findChildFiles(juce::File::findFiles, false, "*.json");
        std::sort(files.begin(), files.end(), [](const juce::File& a, const juce::File& b) {
            return a.getFileName().compareIgnoreCase(b.getFileName()) < 0;
        });
        for (const auto& f : files) {
            if (requireInsertKind && !f.getFileName().startsWithIgnoreCase("effect_")) continue;
            InsertEffect fx;
            std::string displayName;
            if (!parseSingleEffectPresetFile(f, fx, &displayName)) continue;
            const std::string typeStr = effectTypeName(fx.type);
            if (!effectTypeFilter.empty() && !juce::String(typeStr).equalsIgnoreCase(juce::String(effectTypeFilter))) {
                continue;
            }
            bool duplicate = false;
            for (const auto& existing : result) {
                if (juce::String(existing.name).equalsIgnoreCase(juce::String(displayName))) {
                    duplicate = true;
                    break;
                }
            }
            if (!duplicate) result.push_back({displayName, f.getFileName().toStdString(), typeStr, f});
        }
    };
    collectFromDir(findAssetsSubDir(projectFilePath, "effect_presets"), false);
    collectFromDir(findAssetsSubDir(projectFilePath, "channel_strips"), true);
    return result;
}

/** Resolve a single-effect preset by display name, filename, or file path. */
inline juce::File resolveEffectPresetFile(const ProjectState& project, const std::string& nameOrPath) {
    juce::File direct(nameOrPath);
    if (direct.existsAsFile()) return direct;
    const auto all = getAvailableEffectPresets(project.projectFilePath);
    const juce::String target(nameOrPath);
    const juce::String targetJson = target.endsWithIgnoreCase(".json") ? target : (target + ".json");
    const juce::String targetUnder = target.replaceCharacter(' ', '_') + ".json";
    for (const auto& info : all) {
        if (juce::String(info.name).equalsIgnoreCase(target)
            || juce::String(info.filename).equalsIgnoreCase(target)
            || juce::String(info.filename).equalsIgnoreCase(targetJson)
            || juce::String(info.filename).equalsIgnoreCase(targetUnder)) {
            return info.file;
        }
    }
    return juce::File();
}

/** Reset an InsertEffect's SOUND to its metadata defaults, keeping what it IS: id, type, bypass,
    sidechain, and who owns it (patch, rig + stage, duck switch). WHY the owners: a reset is a
    change of settings, not of ownership -- before F70's review a reset rig stage stopped belonging
    to its rig, so the next rig left two amps on the track and the rig switch no longer reached it. */
inline void resetInsertEffectToDefaults(InsertEffect& fx) {
    InsertEffect fresh;
    fresh.id = fx.id;
    fresh.type = fx.type;
    fresh.isBypassed = fx.isBypassed;
    fresh.sidechainTrackId = fx.sidechainTrackId;
    fresh.ownerPatch = fx.ownerPatch;
    fresh.ownerRig = fx.ownerRig;
    fresh.rigStage = fx.rigStage;
    fresh.isDuckCompressor = fx.isDuckCompressor;
    fx = std::move(fresh);
    const bool savedBypass = fx.isBypassed;
    const EffectType savedType = fx.type;
    fx.parameters["bypassed"] = savedBypass ? 1.0f : 0.0f;
    for (const auto& meta : getEffectParamMetadata(savedType)) {
        writeInsertParameter(fx, meta.id, meta.defaultValue);
    }
    if (savedType == EffectType::Delay) {
        fx.parameters["sync"] = 0.0f;
        fx.parameters["sync_beats"] = 1.0f;
    }
}

/** Move an insert effect to `targetSlotIndex` on a track, bus, or master chain (F69). */
class MoveInsertEffectCommand : public DescriptiveCommand {
public:
    MoveInsertEffectCommand(AudioEngine& engine, std::string trackId, std::string effectId, int targetSlotIndex)
        : mEngine(engine), mTrackId(std::move(trackId)), mEffectId(std::move(effectId)), mTargetIndex(targetSlotIndex) {}

    bool execute(ProjectState& project) override {
        std::vector<InsertEffect>* chain = resolveInsertChain(project, mTrackId);
        if (!chain) { mErrorMsg = insertDestinationRefusal(project, mTrackId); return false; }
        auto it = std::find_if(chain->begin(), chain->end(),
            [this](const InsertEffect& fx) { return fx.id == mEffectId; });
        if (it == chain->end()) {
            mErrorMsg = "Insert effect with ID '" + mEffectId + "' does not exist on '" + mTrackId + "'.";
            return false;
        }
        if (mTargetIndex < 0 || mTargetIndex >= static_cast<int>(chain->size())) {
            mErrorMsg = "Target slot index " + std::to_string(mTargetIndex) + " is out of range [0, "
                      + std::to_string(static_cast<int>(chain->size()) - 1) + "].";
            return false;
        }
        mOldIndex = static_cast<int>(std::distance(chain->begin(), it));
        if (mOldIndex == mTargetIndex) return true;
        InsertEffect moved = *it;
        chain->erase(it);
        chain->insert(chain->begin() + mTargetIndex, moved);
        if (!syncInsertChain(project, mEngine, mTrackId, &mErrorMsg)) {
            chain->erase(chain->begin() + mTargetIndex);
            chain->insert(chain->begin() + mOldIndex, moved);
            return false;
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        std::vector<InsertEffect>* chain = resolveInsertChain(project, mTrackId);
        if (!chain) return false;
        auto it = std::find_if(chain->begin(), chain->end(),
            [this](const InsertEffect& fx) { return fx.id == mEffectId; });
        if (it == chain->end()) return false;
        InsertEffect moved = *it;
        chain->erase(it);
        const int idx = std::clamp(mOldIndex, 0, static_cast<int>(chain->size()));
        chain->insert(chain->begin() + idx, moved);
        return syncInsertChain(project, mEngine, mTrackId, &mErrorMsg);
    }

    std::string getName() const override { return "Move Insert Effect"; }

private:
    AudioEngine& mEngine;
    std::string mTrackId;
    std::string mEffectId;
    int mTargetIndex{0};
    int mOldIndex{0};
};

/** Reset an insert effect's parameters to its metadata defaults (F69). */
class ResetInsertEffectCommand : public DescriptiveCommand {
public:
    ResetInsertEffectCommand(AudioEngine& engine, std::string trackId, std::string effectId)
        : mEngine(engine), mTrackId(std::move(trackId)), mEffectId(std::move(effectId)) {}

    bool execute(ProjectState& project) override {
        std::vector<InsertEffect>* chain = resolveInsertChain(project, mTrackId);
        if (!chain) { mErrorMsg = insertDestinationRefusal(project, mTrackId); return false; }
        auto it = std::find_if(chain->begin(), chain->end(),
            [this](const InsertEffect& fx) { return fx.id == mEffectId; });
        if (it == chain->end()) {
            mErrorMsg = "Insert effect with ID '" + mEffectId + "' does not exist on '" + mTrackId + "'.";
            return false;
        }
        mOldEffect = *it;
        resetInsertEffectToDefaults(*it);
        if (!syncInsertChain(project, mEngine, mTrackId, &mErrorMsg)) {
            *it = mOldEffect;
            return false;
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        std::vector<InsertEffect>* chain = resolveInsertChain(project, mTrackId);
        if (!chain) return false;
        auto it = std::find_if(chain->begin(), chain->end(),
            [this](const InsertEffect& fx) { return fx.id == mEffectId; });
        if (it == chain->end()) return false;
        *it = mOldEffect;
        return syncInsertChain(project, mEngine, mTrackId, &mErrorMsg);
    }

    std::string getName() const override { return "Reset Insert Effect"; }

private:
    AudioEngine& mEngine;
    std::string mTrackId;
    std::string mEffectId;
    InsertEffect mOldEffect;
};

/** Apply a curated single-effect preset to an existing insert slot (F69). */
class ApplyEffectPresetCommand : public DescriptiveCommand {
public:
    ApplyEffectPresetCommand(AudioEngine& engine, std::string trackId, std::string effectId, std::string presetNameOrPath)
        : mEngine(engine), mTrackId(std::move(trackId)), mEffectId(std::move(effectId)), mPresetName(std::move(presetNameOrPath)) {}

    bool execute(ProjectState& project) override {
        std::vector<InsertEffect>* chain = resolveInsertChain(project, mTrackId);
        if (!chain) { mErrorMsg = insertDestinationRefusal(project, mTrackId); return false; }
        auto it = std::find_if(chain->begin(), chain->end(),
            [this](const InsertEffect& fx) { return fx.id == mEffectId; });
        if (it == chain->end()) {
            mErrorMsg = "Insert effect with ID '" + mEffectId + "' does not exist on '" + mTrackId + "'.";
            return false;
        }
        juce::File file = resolveEffectPresetFile(project, mPresetName);
        if (!file.existsAsFile()) {
            mErrorMsg = "Effect preset '" + mPresetName + "' not found.";
            return false;
        }
        InsertEffect parsedFx;
        std::string displayName;
        if (!parseSingleEffectPresetFile(file, parsedFx, &displayName)) {
            mErrorMsg = "Effect preset '" + mPresetName + "' could not be parsed.";
            return false;
        }
        if (parsedFx.type != it->type) {
            mErrorMsg = "Preset '" + displayName + "' is for " + std::string(effectTypeName(parsedFx.type))
                      + ", but effect '" + mEffectId + "' is " + std::string(effectTypeName(it->type)) + ".";
            return false;
        }
        mOldEffect = *it;
        resetInsertEffectToDefaults(*it);
        for (const auto& [paramId, val] : parsedFx.parameters) {
            if (paramId != "bypassed") writeInsertParameter(*it, paramId, val);
        }
        it->presetName = displayName;
        if (!syncInsertChain(project, mEngine, mTrackId, &mErrorMsg)) {
            *it = mOldEffect;
            return false;
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        std::vector<InsertEffect>* chain = resolveInsertChain(project, mTrackId);
        if (!chain) return false;
        auto it = std::find_if(chain->begin(), chain->end(),
            [this](const InsertEffect& fx) { return fx.id == mEffectId; });
        if (it == chain->end()) return false;
        *it = mOldEffect;
        return syncInsertChain(project, mEngine, mTrackId, &mErrorMsg);
    }

    std::string getName() const override { return "Apply Effect Preset"; }

private:
    AudioEngine& mEngine;
    std::string mTrackId;
    std::string mEffectId;
    std::string mPresetName;
    InsertEffect mOldEffect;
};

} // namespace MusiqueBox
