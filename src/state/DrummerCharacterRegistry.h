/**
 * DrummerCharacterRegistry.h
 * Loads and manages data-driven Drummer characters from assets/drummers/*.json
 */
#pragma once
#include <string>
#include <vector>
#include <map>
#include <memory>
#include <algorithm>
#include <juce_core/juce_core.h>
#include <common/AppLogger.h>

namespace MusiqueBox {

struct DrummerCharacter {
    std::string id;
    std::string displayName;
    std::string genre;
    std::string kit;
    float swingAmount{0.0f};   // 0.0 - 1.0
    float pushPull{0.0f};      // beat offset (-0.05 to +0.05)
    float kickDensity{0.5f};   // 0.0 - 1.0
    float snareDensity{0.5f};  // 0.0 - 1.0
    float hihatDensity{0.5f};  // 0.0 - 1.0
    float ghostNoteProb{0.1f}; // 0.0 - 1.0
    float accentBoost{0.15f};  // velocity boost
    float velocityVar{0.1f};   // velocity randomness / variance
};

class DrummerCharacterRegistry {
public:
    static DrummerCharacterRegistry& getInstance() {
        static DrummerCharacterRegistry instance;
        return instance;
    }

    void loadCharactersFromDirectory(const juce::File& dir) {
        if (!dir.isDirectory()) return;
        auto files = dir.findChildFiles(juce::File::findFiles, false, "*.json");
        for (const auto& file : files) {
            auto jsonVar = juce::JSON::parse(file);
            if (jsonVar.isObject()) {
                DrummerCharacter character;
                character.id = jsonVar["id"].toString().toStdString();
                character.displayName = jsonVar["displayName"].toString().toStdString();
                character.genre = jsonVar["genre"].toString().toStdString();
                character.kit = jsonVar["kit"].toString().toStdString();
                character.swingAmount = static_cast<float>(jsonVar["swingAmount"]);
                character.pushPull = static_cast<float>(jsonVar["pushPull"]);
                character.kickDensity = static_cast<float>(jsonVar["kickDensity"]);
                character.snareDensity = static_cast<float>(jsonVar["snareDensity"]);
                character.hihatDensity = static_cast<float>(jsonVar["hihatDensity"]);
                character.ghostNoteProb = static_cast<float>(jsonVar["ghostNoteProb"]);
                character.accentBoost = static_cast<float>(jsonVar["accentBoost"]);
                character.velocityVar = static_cast<float>(jsonVar["velocityVar"]);
                if (!character.id.empty()) {
                    mCharacters[character.id] = character;
                }
            }
        }
    }

    void loadDefaultCharacters() {
        juce::File exeDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
        juce::File drummersDir = exeDir.getChildFile("assets").getChildFile("drummers");
        if (!drummersDir.isDirectory()) {
            drummersDir = juce::File::getCurrentWorkingDirectory().getChildFile("assets").getChildFile("drummers");
        }
        if (drummersDir.isDirectory()) {
            loadCharactersFromDirectory(drummersDir);
        }
        if (mCharacters.empty()) {
            mCharacters["jack_rock"] = {"jack_rock", "Jack (Heavy Rock)", "rock", "rock_heavy_kit", 0.0f, 0.01f, 0.8f, 0.8f, 0.9f, 0.1f, 0.2f, 0.08f};
            mCharacters["elvin_jazz"] = {"elvin_jazz", "Elvin (Smooth Jazz)", "jazz", "jazz_brush_kit", 0.55f, -0.01f, 0.3f, 0.4f, 0.6f, 0.4f, 0.1f, 0.25f};
            mCharacters["leo_pop"] = {"leo_pop", "Leo (Funky Pop)", "pop", "pop_tight_kit", 0.15f, 0.0f, 0.6f, 0.7f, 0.8f, 0.3f, 0.15f, 0.12f};
            mCharacters["marcus_metal"] = {"marcus_metal", "Marcus (Double Bass Metal)", "metal", "metal_power_kit", 0.0f, 0.02f, 1.0f, 0.9f, 1.0f, 0.05f, 0.25f, 0.05f};
            mCharacters["chloe_indie"] = {"chloe_indie", "Chloe (Indie Folk)", "indie", "vintage_warm_kit", 0.1f, -0.02f, 0.4f, 0.5f, 0.5f, 0.2f, 0.1f, 0.18f};
            mCharacters["synthia_electronic"] = {"synthia_electronic", "Synthia (808 Electro)", "electronic", "808_synth_kit", 0.0f, 0.0f, 0.7f, 0.6f, 0.95f, 0.0f, 0.05f, 0.02f};
            mCharacters["mateo_latin"] = {"mateo_latin", "Mateo (Latin Percussion)", "latin", "bossa_percussion_kit", 0.2f, 0.015f, 0.5f, 0.6f, 0.85f, 0.35f, 0.2f, 0.15f};
            mCharacters["kai_rnb"] = {"kai_rnb", "Kai (Neo-Soul Pocket)", "rnb", "dilla_lofi_kit", 0.35f, -0.03f, 0.45f, 0.55f, 0.7f, 0.3f, 0.12f, 0.2f};
        }
    }

    bool hasCharacter(const std::string& id) const {
        return mCharacters.find(id) != mCharacters.end();
    }

    DrummerCharacter getCharacter(const std::string& id) const {
        auto it = mCharacters.find(id);
        if (it != mCharacters.end()) {
            return it->second;
        }
        if (!mCharacters.empty()) {
            return mCharacters.begin()->second;
        }
        return {"jack_rock", "Jack (Heavy Rock)", "rock", "rock_heavy_kit", 0.0f, 0.01f, 0.8f, 0.8f, 0.9f, 0.1f, 0.2f, 0.08f};
    }

    std::vector<DrummerCharacter> getAllCharacters() const {
        std::vector<DrummerCharacter> result;
        for (const auto& kv : mCharacters) {
            result.push_back(kv.second);
        }
        return result;
    }

private:
    DrummerCharacterRegistry() {
        loadDefaultCharacters();
    }
    std::map<std::string, DrummerCharacter> mCharacters;
};

} // namespace MusiqueBox
