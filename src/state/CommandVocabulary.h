/**
 * CommandVocabulary defines the core, undoable mutation commands for transport,
 * track structures, parameter mixing, and project sessions in MusiqueBox.
 */
#pragma once
#include <algorithm>
#include <memory>
#include <state/Command.h>
#include <state/DrummerPatternEngine.h>
#include <state/PathUtils.h>
#include <state/MidiScanUtils.h>
#include <state/LyricMapper.h>
#include <state/EffectMetadata.h>
#include <engine/AudioEngine.h>
#include <engine/PitchAnalyzer.h>
#include <engine/JobQueue.h>
#include <agent/GuestServiceClient.h>
#include <shadow/ShadowState.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_devices/juce_audio_devices.h>
#include <common/TimeConverter.h>
#include <common/AppLogger.h>
#include <tuple>
#include <cctype>


namespace MusiqueBox {

void syncEngineMidiNotes(const ProjectState& project, AudioEngine& engine);
bool syncEngineTracks(const ProjectState& project, AudioEngine& engine, std::string* outError = nullptr);

// --- HELPER FUNCTIONS ---
inline bool isProjectPristine(const ProjectState& project) {
    if (project.bpm != 120.0) return false;
    if (project.timeSignatureNumerator != 4) return false;
    if (project.timeSignatureDenominator != 4) return false;
    for (const auto& track : project.tracks) {
        if (!track.regions.empty()) {
            return false;
        }
    }
    return true;
}

inline void handleTempoChange(ProjectState& project, double oldBpm, double newBpm) {
    if (oldBpm <= 0.0 || newBpm <= 0.0 || oldBpm == newBpm) return;
    double scaleFactor = newBpm / oldBpm;
    for (auto& track : project.tracks) {
        if (track.type != TrackType::Audio) continue;
        if (!track.isTimebaseMusical) {
            for (auto& r : track.regions) {
                r.startBeat *= scaleFactor;
                r.lengthBeats *= scaleFactor;
                r.clipStartBeat *= scaleFactor;
                r.fadeInBeats *= scaleFactor;
                r.fadeOutBeats *= scaleFactor;
                if (r.loopLengthBeats > 0.0) {
                    r.loopLengthBeats *= scaleFactor;
                }
                if (std::abs(r.loopOriginalBpm - oldBpm) < 1e-4) {
                    r.loopOriginalBpm = newBpm;
                }
                for (auto& ev : r.controllerEvents) {
                    ev.beat *= scaleFactor;
                }
            }
            for (auto& lane : track.automationLanes) {
                for (auto& pt : lane.points) {
                    pt.beat *= scaleFactor;
                }
            }
        }
    }
}

inline std::pair<Track*, Region*> findRegion(ProjectState& project, const std::string& regionId) {
    for (auto& track : project.tracks) {
        for (auto& region : track.regions) {
            if (region.id == regionId) return { &track, &region };
        }
    }
    return { nullptr, nullptr };
}

inline bool isValidKeyRoot(const std::string& root) {
    static const std::vector<std::string> validRoots = {
        "C", "C#", "Db", "D", "D#", "Eb", "E", "F", "F#", "Gb", "G", "G#", "Ab", "A", "A#", "Bb", "B", "Cb"
    };
    return std::find(validRoots.begin(), validRoots.end(), root) != validRoots.end();
}

inline bool isValidKeyScale(const std::string& scale) {
    return scale == "major" || scale == "minor";
}

inline bool parseKeySignature(const std::string& keyStr, std::string& outRoot, std::string& outScale) {
    if (keyStr.empty()) return false;
    
    std::string s = keyStr;
    // Trim leading/trailing whitespace
    s.erase(s.begin(), std::find_if(s.begin(), s.end(), [](unsigned char ch) {
        return !std::isspace(ch);
    }));
    s.erase(std::find_if(s.rbegin(), s.rend(), [](unsigned char ch) {
        return !std::isspace(ch);
    }).base(), s.end());

    if (s.empty()) return false;

    // Detect scale/mode
    bool isLowercaseRoot = (!s.empty() && std::islower(static_cast<unsigned char>(s[0])));
    std::string scale = isLowercaseRoot ? "minor" : "major";
    std::string rootPart = s;

    // Check if it contains "minor" or "min" or ends in "m"
    auto lowercase = [](std::string str) {
        for (auto& c : str) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return str;
    };
    std::string lowerStr = lowercase(s);
    
    if (lowerStr.find("minor") != std::string::npos || lowerStr.find("min") != std::string::npos) {
        scale = "minor";
        size_t pos = lowerStr.find("minor");
        if (pos == std::string::npos) pos = lowerStr.find("min");
        rootPart = s.substr(0, pos);
    } else if (lowerStr.find("major") != std::string::npos || lowerStr.find("maj") != std::string::npos) {
        scale = "major";
        size_t pos = lowerStr.find("major");
        if (pos == std::string::npos) pos = lowerStr.find("maj");
        rootPart = s.substr(0, pos);
    } else if (s.size() > 1 && s.back() == 'm' && s[s.size() - 2] != 'b' && s[s.size() - 2] != 'B') {
        scale = "minor";
        rootPart = s.substr(0, s.size() - 1);
    }

    // Clean rootPart
    rootPart.erase(rootPart.begin(), std::find_if(rootPart.begin(), rootPart.end(), [](unsigned char ch) {
        return !std::isspace(ch);
    }));
    rootPart.erase(std::find_if(rootPart.rbegin(), rootPart.rend(), [](unsigned char ch) {
        return !std::isspace(ch);
    }).base(), rootPart.end());

    if (rootPart.empty()) return false;
    rootPart[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(rootPart[0])));
    if (rootPart.size() > 1) {
        if (rootPart[1] == '#' || rootPart[1] == 'b' || rootPart[1] == 'B') {
            if (rootPart[1] == 'B' || rootPart[1] == 'b') rootPart[1] = 'b';
        }
    }

    if (!isValidKeyRoot(rootPart)) return false;

    outRoot = rootPart;
    outScale = scale;
    return true;
}

inline int getFifthsForKey(const std::string& root, const std::string& scale) {
    std::string key = root;
    if (key == "C" && scale == "major") return 0;
    if (key == "G" && scale == "major") return 1;
    if (key == "D" && scale == "major") return 2;
    if (key == "A" && scale == "major") return 3;
    if (key == "E" && scale == "major") return 4;
    if (key == "B" && scale == "major") return 5;
    if (key == "F#" && scale == "major") return 6;
    if (key == "C#" && scale == "major") return 7;
    if (key == "F" && scale == "major") return -1;
    if (key == "Bb" && scale == "major") return -2;
    if (key == "Eb" && scale == "major") return -3;
    if (key == "Ab" && scale == "major") return -4;
    if (key == "Db" && scale == "major") return -5;
    if (key == "Gb" && scale == "major") return -6;
    if (key == "Cb" && scale == "major") return -7;

    if (key == "A" && scale == "minor") return 0;
    if (key == "E" && scale == "minor") return 1;
    if (key == "B" && scale == "minor") return 2;
    if (key == "F#" && scale == "minor") return 3;
    if (key == "C#" && scale == "minor") return 4;
    if (key == "G#" && scale == "minor") return 5;
    if (key == "D#" && scale == "minor") return 6;
    if (key == "A#" && scale == "minor") return 7;
    if (key == "D" && scale == "minor") return -1;
    if (key == "G" && scale == "minor") return -2;
    if (key == "C" && scale == "minor") return -3;
    if (key == "F" && scale == "minor") return -4;
    if (key == "Bb" && scale == "minor") return -5;
    if (key == "Eb" && scale == "minor") return -6;
    if (key == "Ab" && scale == "minor") return -7;

    return 0;
}

inline void getPitchSpelling(int midiNote, int fifths, std::string& step, int& alter, int& octave) {
    octave = (midiNote / 12) - 1;
    int noteInOctave = midiNote % 12;
    
    if (fifths < 0) {
        switch (noteInOctave) {
            case 0: step = "C"; alter = 0; break;
            case 1: step = "D"; alter = -1; break;
            case 2: step = "D"; alter = 0; break;
            case 3: step = "E"; alter = -1; break;
            case 4: step = "E"; alter = 0; break;
            case 5: step = "F"; alter = 0; break;
            case 6: step = "G"; alter = -1; break;
            case 7: step = "G"; alter = 0; break;
            case 8: step = "A"; alter = -1; break;
            case 9: step = "A"; alter = 0; break;
            case 10: step = "B"; alter = -1; break;
            case 11: step = "B"; alter = 0; break;
            default: step = "C"; alter = 0; break;
        }
    } else {
        switch (noteInOctave) {
            case 0: step = "C"; alter = 0; break;
            case 1: step = "C"; alter = 1; break;
            case 2: step = "D"; alter = 0; break;
            case 3: step = "D"; alter = 1; break;
            case 4: step = "E"; alter = 0; break;
            case 5: step = "F"; alter = 0; break;
            case 6: step = "F"; alter = 1; break;
            case 7: step = "G"; alter = 0; break;
            case 8: step = "G"; alter = 1; break;
            case 9: step = "A"; alter = 0; break;
            case 10: step = "A"; alter = 1; break;
            case 11: step = "B"; alter = 0; break;
            default: step = "C"; alter = 0; break;
        }
    }
}

inline std::string getNoteType(int durationDivisions) {
    switch (durationDivisions) {
        case 96: return "whole";
        case 72: return "half";
        case 64: return "whole";
        case 48: return "half";
        case 36: return "quarter";
        case 32: return "half";
        case 24: return "quarter";
        case 18: return "eighth";
        case 16: return "quarter";
        case 12: return "eighth";
        case 9:  return "16th";
        case 8:  return "eighth";
        case 6:  return "16th";
        case 4:  return "16th";
        case 3:  return "32nd";
        case 2:  return "32nd";
        case 1:  return "64th";
        default: break;
    }
    if (durationDivisions >= 96) return "whole";
    if (durationDivisions >= 48) return "half";
    if (durationDivisions >= 24) return "quarter";
    if (durationDivisions >= 12) return "eighth";
    if (durationDivisions >= 6)  return "16th";
    if (durationDivisions >= 3)  return "32nd";
    return "64th";
}

inline double quantizeToGrid(double beats, double grid = 0.25) {
    if (grid <= 0.0) return beats;
    return std::round(beats / grid) * grid;
}

inline void createBackup(const juce::File& file) {
    if (!file.existsAsFile()) return;
    
    juce::File backupsDir = file.getParentDirectory().getChildFile(".backups");
    
    // Guard against symlinked .backups directory
    if (backupsDir.isSymbolicLink()) {
        std::cerr << "Security Warning: .backups directory is a symbolic link. Skipping backup.\n";
        return;
    }
    
    if (!backupsDir.exists()) {
        backupsDir.createDirectory();
    }
    
    juce::Time now = juce::Time::getCurrentTime();
    juce::String timestamp = now.formatted("%Y%m%d_%H%M%S");
    
    juce::String baseName = file.getFileNameWithoutExtension();
    juce::String ext = file.getFileExtension();
    
    juce::File backupFile = backupsDir.getChildFile(baseName + "_" + timestamp + ext);
    
    // Guard against same-second-collision
    int collisionCounter = 1;
    while (backupFile.existsAsFile() || backupFile.isSymbolicLink()) {
        backupFile = backupsDir.getChildFile(baseName + "_" + timestamp + "_" + juce::String(collisionCounter++) + ext);
    }
    
    // Copy file to backup (skip if target is a symlink)
    if (!backupFile.isSymbolicLink()) {
        file.copyFileTo(backupFile);
    }
    
    // Prune oldest backups (cap at ~20)
    juce::Array<juce::File> backupFiles;
    backupsDir.findChildFiles(backupFiles, juce::File::findFiles, false, baseName + "_*" + ext);
    
    if (backupFiles.size() > 20) {
        std::sort(backupFiles.begin(), backupFiles.end(), [](const juce::File& a, const juce::File& b) {
            return a.getLastModificationTime() < b.getLastModificationTime();
        });
        
        int numToDelete = backupFiles.size() - 20;
        for (int i = 0; i < numToDelete; ++i) {
            backupFiles[i].deleteFile();
        }
    }
}

inline Track* findTrack(ProjectState& project, const std::string& id) {
    for (auto& track : project.tracks) {
        if (track.id == id) {
            return &track;
        }
    }
    return nullptr;
}

inline void updateNextTrackIdFromId(ProjectState& project, const std::string& id) {
    if (id.rfind("trk_", 0) == 0) {
        try {
            int num = std::stoi(id.substr(4));
            project.nextTrackId = std::max(project.nextTrackId, num + 1);
        } catch (...) {}
    }
}

inline void updateNextRegionIdFromId(ProjectState& project, const std::string& id) {
    if (id.rfind("rgn_", 0) == 0) {
        try {
            int num = std::stoi(id.substr(4));
            project.nextRegionId = std::max(project.nextRegionId, num + 1);
        } catch (...) {}
    } else if (id.rfind("reg_", 0) == 0) {
        try {
            int num = std::stoi(id.substr(4));
            project.nextRegionId = std::max(project.nextRegionId, num + 1);
        } catch (...) {}
    }
}

inline void updateNextTakeIdFromId(ProjectState& project, const std::string& id) {
    auto pos = id.rfind("take_");
    if (pos != std::string::npos) {
        try {
            int num = std::stoi(id.substr(pos + 5));
            project.nextTakeId = std::max(project.nextTakeId, num + 1);
        } catch (...) {}
    } else if (id.rfind("tk_", 0) == 0) {
        try {
            int num = std::stoi(id.substr(3));
            project.nextTakeId = std::max(project.nextTakeId, num + 1);
        } catch (...) {}
    }
}

inline void updateNextControllerIdFromId(ProjectState& project, const std::string& id) {
    if (id.rfind("ctrl_", 0) == 0) {
        try {
            int num = std::stoi(id.substr(5));
            project.nextControllerId = std::max(project.nextControllerId, num + 1);
        } catch (...) {}
    }
}

inline void updateNextNoteIdFromId(ProjectState& project, const std::string& id) {
    if (id.rfind("n_", 0) == 0) {
        try {
            int num = std::stoi(id.substr(2));
            project.nextNoteId = std::max(project.nextNoteId, num + 1);
        } catch (...) {}
    }
}

inline void updateNextAutomationPointIdFromId(ProjectState& project, const std::string& id) {
    if (id.rfind("ap_", 0) == 0) {
        try {
            int num = std::stoi(id.substr(3));
            project.nextAutomationPointId = std::max(project.nextAutomationPointId, num + 1);
        } catch (...) {}
    }
}

inline void updateNextInsertIdFromId(ProjectState& project, const std::string& id) {
    try {
        if (id.rfind("fx_", 0) == 0 && id.length() > 3) {
            int num = std::stoi(id.substr(3));
            project.nextInsertId = std::max(project.nextInsertId, num + 1);
        } else if (id.rfind("inst_", 0) == 0 && id.length() > 5) {
            int num = std::stoi(id.substr(5));
            project.nextInsertId = std::max(project.nextInsertId, num + 1);
        }
    } catch (...) {}
}

inline std::string getTrackIdsList(ProjectState& project) {
    std::string list;
    for (size_t i = 0; i < project.tracks.size(); ++i) {
        list += project.tracks[i].id;
        if (i < project.tracks.size() - 1) list += ", ";
    }
    return list.empty() ? "(none)" : list;
}

inline std::string getRegionIdsList(ProjectState& project) {
    std::string list;
    std::vector<std::string> ids;
    for (const auto& track : project.tracks) {
        for (const auto& region : track.regions) {
            ids.push_back(region.id);
        }
    }
    for (size_t i = 0; i < ids.size(); ++i) {
        list += ids[i];
        if (i < ids.size() - 1) list += ", ";
    }
    return list.empty() ? "(none)" : list;
}

// ==========================================
// 1. TRANSPORT COMMANDS
// ==========================================

class TransportPlayCommand : public Command {
public:
    explicit TransportPlayCommand(AudioEngine& engine) : mEngine(engine) {}
    
    bool execute(ProjectState&) override {
        mOldPlaying = mEngine.isPlaying();
        mEngine.setPlaying(true);
        return true;
    }
    
    bool undo(ProjectState&) override {
        mEngine.setPlaying(mOldPlaying);
        return true;
    }
    
    std::string getName() const override { return "Play Transport"; }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return false; }

private:
    AudioEngine& mEngine;
    bool mOldPlaying{false};
};

class TransportStopCommand : public Command {
public:
    explicit TransportStopCommand(AudioEngine& engine) : mEngine(engine) {}
    
    bool execute(ProjectState&) override {
        mOldPlaying = mEngine.isPlaying();
        mEngine.setPlaying(false);
        return true;
    }
    
    bool undo(ProjectState&) override {
        mEngine.setPlaying(mOldPlaying);
        return true;
    }
    
    std::string getName() const override { return "Stop Transport"; }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return false; }

private:
    AudioEngine& mEngine;
    bool mOldPlaying{false};
};

class TransportSeekCommand : public Command {
public:
    TransportSeekCommand(AudioEngine& engine, double positionBeats) 
        : mEngine(engine), mNewPosition(positionBeats) {}
        
    bool execute(ProjectState&) override {
        mOldPosition = mEngine.getPlayheadBeats();
        mEngine.setPlayheadBeats(mNewPosition);
        return true;
    }
    
    bool undo(ProjectState&) override {
        mEngine.setPlayheadBeats(mOldPosition);
        return true;
    }
    
    std::string getName() const override { return "Seek Transport"; }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return false; }

private:
    AudioEngine& mEngine;
    double mNewPosition;
    double mOldPosition{0.0};
};

class SetCycleRegionCommand : public DescriptiveCommand {
public:
    SetCycleRegionCommand(double startBeat, double endBeat, AudioEngine* engine = nullptr)
        : mStartBeat(startBeat), mEndBeat(endBeat), mEngine(engine) {}

    bool execute(ProjectState& project) override {
        if (mStartBeat < 0.0) {
            mErrorMsg = "Cycle start beat (" + std::to_string(mStartBeat) + ") must be >= 0.";
            return false;
        }
        if (mEndBeat - mStartBeat < 0.25) {
            mErrorMsg = "Cycle region length (" + std::to_string(mEndBeat - mStartBeat) + " beats) must be at least 0.25 beats (a sixteenth note at 4/4).";
            return false;
        }
        if (mEndBeat > 4000.0) {
            mErrorMsg = "Cycle end beat (" + std::to_string(mEndBeat) + ") exceeds the maximum allowed limit of 4000 beats.";
            return false;
        }

        mOldStartBeat = project.loopStart;
        mOldEndBeat = project.loopEnd;

        project.loopStart = mStartBeat;
        project.loopEnd = mEndBeat;

        if (mEngine != nullptr) {
            mEngine->setCycleRegion(mStartBeat, mEndBeat);
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        project.loopStart = mOldStartBeat;
        project.loopEnd = mOldEndBeat;

        if (mEngine != nullptr) {
            mEngine->setCycleRegion(mOldStartBeat, mOldEndBeat);
        }
        return true;
    }

    std::string getName() const override { return "Set Cycle Region"; }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return false; }

private:
    double mStartBeat{0.0};
    double mEndBeat{4.0};
    AudioEngine* mEngine{nullptr};
    double mOldStartBeat{0.0};
    double mOldEndBeat{4.0};
};

class SetCycleEnabledCommand : public DescriptiveCommand {
public:
    explicit SetCycleEnabledCommand(bool enabled, AudioEngine* engine = nullptr)
        : mEnabled(enabled), mEngine(engine) {}

    bool execute(ProjectState& project) override {
        mOldEnabled = project.loopActive;
        project.loopActive = mEnabled;

        if (mEngine != nullptr) {
            mEngine->setCycleEnabled(mEnabled);
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        project.loopActive = mOldEnabled;

        if (mEngine != nullptr) {
            mEngine->setCycleEnabled(mOldEnabled);
        }
        return true;
    }

    std::string getName() const override { return "Toggle Cycle Enabled"; }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return false; }

private:
    bool mEnabled{false};
    AudioEngine* mEngine{nullptr};
    bool mOldEnabled{false};
};

class SetTempoCommand : public Command {
public:
    SetTempoCommand(AudioEngine& engine, double bpm) 
        : mEngine(engine), mNewBpm(bpm) {}
        
    bool execute(ProjectState& project) override {
        mOldBpm = project.bpm;
        mEngine.setBpm(mNewBpm);
        project.bpm = mNewBpm;
        handleTempoChange(project, mOldBpm, mNewBpm);
        syncEngineTracks(project, mEngine);
        return true;
    }
    
    bool undo(ProjectState& project) override {
        mEngine.setBpm(mOldBpm);
        project.bpm = mOldBpm;
        handleTempoChange(project, mNewBpm, mOldBpm);
        syncEngineTracks(project, mEngine);
        return true;
    }
    
    std::string getName() const override { return "Change Tempo"; }

private:
    AudioEngine& mEngine;
    double mNewBpm;
    double mOldBpm{120.0};
};

class SetTimeSignatureCommand : public Command {
public:
    SetTimeSignatureCommand(AudioEngine& engine, int numerator, int denominator) 
        : mEngine(engine), mNewNumerator(numerator), mNewDenominator(denominator) {}
        
    bool execute(ProjectState& project) override {
        mOldNumerator = project.timeSignatureNumerator;
        mOldDenominator = project.timeSignatureDenominator;
        project.timeSignatureNumerator = mNewNumerator;
        project.timeSignatureDenominator = mNewDenominator;
        mEngine.setTimeSignature(mNewNumerator, mNewDenominator);
        return true;
    }
    
    bool undo(ProjectState& project) override {
        project.timeSignatureNumerator = mOldNumerator;
        project.timeSignatureDenominator = mOldDenominator;
        mEngine.setTimeSignature(mOldNumerator, mOldDenominator);
        return true;
    }
    
    std::string getName() const override { return "Set Time Signature"; }

private:
    AudioEngine& mEngine;
    int mNewNumerator;
    int mNewDenominator;
    int mOldNumerator{4};
    int mOldDenominator{4};
};

class SetProjectTuningCommand : public Command {
public:
    explicit SetProjectTuningCommand(std::string tuningKey)
        : mTuningKey(tuningKey) {}

    bool execute(ProjectState& project) override {
        mOldTuningKey = project.projectTuning;
        project.projectTuning = mTuningKey;
        return true;
    }

    bool undo(ProjectState& project) override {
        project.projectTuning = mOldTuningKey;
        return true;
    }

    std::string getName() const override { return "Set Project Tuning"; }

private:
    std::string mTuningKey;
    std::string mOldTuningKey;
};

class SetTrackVoiceCommand : public DescriptiveCommand {
public:
    SetTrackVoiceCommand(const std::string& trackId, const std::string& voiceId)
        : mTrackId(trackId), mVoiceId(voiceId) {}

    bool execute(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) {
            mErrorMsg = "Track not found: " + mTrackId;
            return false;
        }
        if (!mVoiceId.empty()) {
            if (auto* client = GuestServiceClient::getActiveInstance()) {
                auto voices = client->getVoicesWithMetadata();
                bool found = false;
                for (const auto& v : voices) {
                    if (v.id == mVoiceId) {
                        found = true;
                        if (!v.isVerified) {
                            mErrorMsg = "Voice '" + mVoiceId + "' is refused: " + (v.rejectionReason.empty() ? "unverifiable license/provenance" : v.rejectionReason);
                            return false;
                        }
                        break;
                    }
                }
                if (!found) {
                    if (voices.empty()) {
                        mErrorMsg = "Voice '" + mVoiceId + "' is refused: guest not started; cannot verify voice";
                    } else {
                        mErrorMsg = "Voice '" + mVoiceId + "' is refused: unknown voice ID or missing verification";
                    }
                    return false;
                }
            }
        }
        mOldVoiceId = track->voiceId;
        track->voiceId = mVoiceId;
        return true;
    }

    bool undo(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) return false;
        track->voiceId = mOldVoiceId;
        return true;
    }

    std::string getName() const override { return "Set Track Voice"; }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return true; }

private:
    std::string mTrackId;
    std::string mVoiceId;
    std::string mOldVoiceId;
};

class SetProjectDefaultVoiceCommand : public DescriptiveCommand {
public:
    explicit SetProjectDefaultVoiceCommand(const std::string& voiceId)
        : mVoiceId(voiceId) {}

    bool execute(ProjectState& project) override {
        if (!mVoiceId.empty()) {
            if (auto* client = GuestServiceClient::getActiveInstance()) {
                auto voices = client->getVoicesWithMetadata();
                bool found = false;
                for (const auto& v : voices) {
                    if (v.id == mVoiceId) {
                        found = true;
                        if (!v.isVerified) {
                            mErrorMsg = "Voice '" + mVoiceId + "' is refused: " + (v.rejectionReason.empty() ? "unverifiable license/provenance" : v.rejectionReason);
                            return false;
                        }
                        break;
                    }
                }
                if (!found) {
                    if (voices.empty()) {
                        mErrorMsg = "Voice '" + mVoiceId + "' is refused: guest not started; cannot verify voice";
                    } else {
                        mErrorMsg = "Voice '" + mVoiceId + "' is refused: unknown voice ID or missing verification";
                    }
                    return false;
                }
            }
        }
        mOldVoiceId = project.defaultVoiceId;
        project.defaultVoiceId = mVoiceId;
        return true;
    }

    bool undo(ProjectState& project) override {
        project.defaultVoiceId = mOldVoiceId;
        return true;
    }

    std::string getName() const override { return "Set Project Default Voice"; }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return false; }

private:
    std::string mVoiceId;
    std::string mOldVoiceId;
};

class SetMetronomeCommand : public Command {
public:
    SetMetronomeCommand(AudioEngine& engine, bool enabled) : mEngine(engine), mEnabled(enabled) {}
    
    bool execute(ProjectState& project) override {
        mOldEnabled = project.metronomeEnabled;
        project.metronomeEnabled = mEnabled;
        mEngine.setMetronomeEnabled(mEnabled);
        return true;
    }
    
    bool undo(ProjectState& project) override {
        project.metronomeEnabled = mOldEnabled;
        mEngine.setMetronomeEnabled(mOldEnabled);
        return true;
    }
    
    std::string getName() const override { return "Toggle Metronome"; }

private:
    AudioEngine& mEngine;
    bool mEnabled;
    bool mOldEnabled{false};
};

class SetCountInCommand : public Command {
public:
    SetCountInCommand(AudioEngine& engine, bool enabled) : mEngine(engine), mEnabled(enabled) {}
    
    bool execute(ProjectState& project) override {
        mOldEnabled = project.countInEnabled;
        project.countInEnabled = mEnabled;
        mEngine.setCountInEnabled(mEnabled);
        return true;
    }
    
    bool undo(ProjectState& project) override {
        project.countInEnabled = mOldEnabled;
        mEngine.setCountInEnabled(mOldEnabled);
        return true;
    }
    
    std::string getName() const override { return "Toggle Count-In"; }

private:
    AudioEngine& mEngine;
    bool mEnabled;
    bool mOldEnabled{false};
};

class SetMasterMuteCommand : public DescriptiveCommand {
public:
    SetMasterMuteCommand(AudioEngine& engine, bool muted)
        : mEngine(engine), mMuted(muted) {}

    bool execute(ProjectState& project) override {
        mOldMuted = project.masterMuted;
        project.masterMuted = mMuted;
        mEngine.setMasterMuted(mMuted);
        return true;
    }

    bool undo(ProjectState& project) override {
        project.masterMuted = mOldMuted;
        mEngine.setMasterMuted(mOldMuted);
        return true;
    }

    std::string getName() const override { return "Toggle Master Mute"; }
    bool affectsMidiNotes() const override { return false; }

private:
    AudioEngine& mEngine;
    bool mMuted;
    bool mOldMuted{false};
};

class SetMasterDimCommand : public DescriptiveCommand {
public:
    SetMasterDimCommand(AudioEngine& engine, bool dimmed)
        : mEngine(engine), mDimmed(dimmed) {}

    bool execute(ProjectState& project) override {
        mOldDimmed = project.masterDimmed;
        project.masterDimmed = mDimmed;
        mEngine.setMasterDimmed(mDimmed);
        return true;
    }

    bool undo(ProjectState& project) override {
        project.masterDimmed = mOldDimmed;
        mEngine.setMasterDimmed(mOldDimmed);
        return true;
    }

    std::string getName() const override { return "Toggle Master Dim"; }
    bool affectsMidiNotes() const override { return false; }

private:
    AudioEngine& mEngine;
    bool mDimmed;
    bool mOldDimmed{false};
};

class SetMasterOutputPairCommand : public DescriptiveCommand {
public:
    SetMasterOutputPairCommand(AudioEngine& engine, int pairIndex)
        : mEngine(engine), mPairIndex(pairIndex) {}

    bool execute(ProjectState& project) override {
        mOldPairIndex = project.masterOutputPair;
        project.masterOutputPair = mPairIndex;
        mEngine.setOutputPair(mPairIndex);
        return true;
    }

    bool undo(ProjectState& project) override {
        project.masterOutputPair = mOldPairIndex;
        mEngine.setOutputPair(mOldPairIndex);
        return true;
    }

    std::string getName() const override { return "Set Master Output Pair"; }
    bool affectsMidiNotes() const override { return false; }

private:
    AudioEngine& mEngine;
    int mPairIndex;
    int mOldPairIndex{0};
};

class AddBusTrackCommand : public DescriptiveCommand {
public:
    AddBusTrackCommand(AudioEngine& engine, const std::string& name = "", const std::string& id = "")
        : mEngine(engine), mName(name), mId(id) {}

    bool execute(ProjectState& project) override {
        if (project.tracks.size() >= AudioEngine::kMaxTracks) {
            mErrorMsg = "Track limit reached (maximum " + std::to_string(AudioEngine::kMaxTracks) + " tracks).";
            return false;
        }
        if (mId.empty()) {
            mId = "trk_" + std::to_string(project.nextTrackId++);
        } else {
            if (findTrack(project, mId) != nullptr) {
                mErrorMsg = "Track with ID '" + mId + "' already exists.";
                return false;
            }
            updateNextTrackIdFromId(project, mId);
        }
        mCreatedTrackId = mId;
        Track track;
        track.id = mCreatedTrackId;
        track.name = mName.empty() ? ("Bus " + (mCreatedTrackId.rfind("trk_", 0) == 0 ? mCreatedTrackId.substr(4) : mCreatedTrackId)) : mName;
        track.type = TrackType::Bus;
        track.volumeDb = 0.0f;
        track.pan = 0.0f;
        project.tracks.push_back(track);
        if (!syncEngineTracks(project, mEngine)) {
            project.tracks.pop_back();
            mErrorMsg = "Failed to sync audio engine tracks.";
            return false;
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        auto it = std::find_if(project.tracks.begin(), project.tracks.end(),
                               [this](const Track& t) { return t.id == mCreatedTrackId; });
        if (it != project.tracks.end()) {
            project.tracks.erase(it);
            return syncEngineTracks(project, mEngine);
        }
        return false;
    }

    std::string getName() const override { return "Add Bus Track"; }
    bool affectsMidiNotes() const override { return false; }
    std::string getCreatedTrackId() const { return mCreatedTrackId; }

private:
    AudioEngine& mEngine;
    std::string mName;
    std::string mId;
    std::string mCreatedTrackId;
};

class SetTrackOutputCommand : public DescriptiveCommand {
public:
    SetTrackOutputCommand(AudioEngine& engine, const std::string& trackId, const std::string& outputTrackId)
        : mEngine(engine), mTrackId(trackId), mOutputTrackId(outputTrackId) {}

    bool execute(ProjectState& project) override {
        auto* track = findTrack(project, mTrackId);
        if (!track) return false;
        mOldOutputTrackId = track->outputTrackId;
        track->outputTrackId = mOutputTrackId;
        syncEngineTracks(project, mEngine);
        return true;
    }

    bool undo(ProjectState& project) override {
        auto* track = findTrack(project, mTrackId);
        if (!track) return false;
        track->outputTrackId = mOldOutputTrackId;
        syncEngineTracks(project, mEngine);
        return true;
    }

    std::string getName() const override { return "Set Track Output Routing"; }
    bool affectsMidiNotes() const override { return false; }

private:
    AudioEngine& mEngine;
    std::string mTrackId;
    std::string mOutputTrackId;
    std::string mOldOutputTrackId;
};

class SetAuxSendCommand : public DescriptiveCommand {
public:
    SetAuxSendCommand(AudioEngine& engine, const std::string& trackId, const std::string& targetTrackId, float sendLevelDb, bool isPreFader = false)
        : mEngine(engine), mTrackId(trackId), mTargetTrackId(targetTrackId), mSendLevelDb(sendLevelDb), mIsPreFader(isPreFader) {}

    bool execute(ProjectState& project) override {
        auto* track = findTrack(project, mTrackId);
        if (!track) return false;
        mExisted = false;
        for (auto& send : track->sends) {
            if (send.targetTrackId == mTargetTrackId) {
                mExisted = true;
                mOldSend = send;
                send.sendLevelDb = mSendLevelDb;
                send.isPreFader = mIsPreFader;
                send.isBypassed = false;
                break;
            }
        }
        if (!mExisted) {
            AuxSend s;
            s.targetTrackId = mTargetTrackId;
            s.sendLevelDb = mSendLevelDb;
            s.isPreFader = mIsPreFader;
            s.isBypassed = false;
            track->sends.push_back(s);
        }
        syncEngineTracks(project, mEngine);
        return true;
    }

    bool undo(ProjectState& project) override {
        auto* track = findTrack(project, mTrackId);
        if (!track) return false;
        if (mExisted) {
            for (auto& send : track->sends) {
                if (send.targetTrackId == mTargetTrackId) {
                    send = mOldSend;
                    break;
                }
            }
        } else {
            track->sends.erase(std::remove_if(track->sends.begin(), track->sends.end(),
                [this](const AuxSend& s) { return s.targetTrackId == mTargetTrackId; }), track->sends.end());
        }
        syncEngineTracks(project, mEngine);
        return true;
    }

    std::string getName() const override { return "Set Aux Send Level"; }
    bool affectsMidiNotes() const override { return false; }

private:
    AudioEngine& mEngine;
    std::string mTrackId;
    std::string mTargetTrackId;
    float mSendLevelDb;
    bool mIsPreFader;
    bool mExisted{false};
    AuxSend mOldSend;
};

class SetTrackVcaGroupCommand : public DescriptiveCommand {
public:
    SetTrackVcaGroupCommand(AudioEngine& engine, const std::string& trackId, int vcaGroup)
        : mEngine(engine), mTrackId(trackId), mVcaGroup(vcaGroup) {}

    bool execute(ProjectState& project) override {
        auto* track = findTrack(project, mTrackId);
        if (!track) return false;
        mOldVcaGroup = track->vcaGroup;
        track->vcaGroup = mVcaGroup;
        syncEngineTracks(project, mEngine);
        return true;
    }

    bool undo(ProjectState& project) override {
        auto* track = findTrack(project, mTrackId);
        if (!track) return false;
        track->vcaGroup = mOldVcaGroup;
        syncEngineTracks(project, mEngine);
        return true;
    }

    std::string getName() const override { return "Set Track VCA Group"; }
    bool affectsMidiNotes() const override { return false; }

private:
    AudioEngine& mEngine;
    std::string mTrackId;
    int mVcaGroup;
    int mOldVcaGroup{-1};
};

class ToggleRecordingCommand : public DescriptiveCommand {
public:
    explicit ToggleRecordingCommand(AudioEngine& engine) : mEngine(engine) {}
    
    bool execute(ProjectState& project) override {
        mOldRecording = mEngine.isRecording();
        mOldPlaying = mEngine.isPlaying();
        mOldPlayheadBeats = mEngine.getPlayheadBeats();
        bool newRecording = !mOldRecording;
        
        if (newRecording) {
            if (mEngine.isCycleEnabled()) {
                mErrorMsg = "Recording during a cycle is not supported yet: disable the cycle (C) or record without it.";
                return false;
            }
            std::map<std::string, AudioEngine::RecordingFileInfo> trackPaths;
            juce::File recordedDir;
            if (!project.projectFilePath.empty()) {
                recordedDir = juce::File(project.projectFilePath).getParentDirectory().getChildFile("recorded_audio");
            } else {
                recordedDir = juce::File::getCurrentWorkingDirectory().getChildFile("recorded_audio");
            }
            
            if (recordedDir.isSymbolicLink()) {
                mErrorMsg = "Security Violation (SEC4): 'recorded_audio' directory is a symbolic link. Recording aborted.";
                return false;
            }
            
            juce::String timeStr = juce::Time::getCurrentTime().formatted("%Y%m%d_%H%M%S");
            
            for (size_t i = 0; i < project.tracks.size(); ++i) {
                const auto& track = project.tracks[i];
                if (track.type == TrackType::Audio && track.isArmed) {
                    juce::File file = recordedDir.getChildFile("track_" + juce::String(track.id) + "_" + timeStr + ".wav");
                    if (file.isSymbolicLink()) {
                        mErrorMsg = "Security Violation (SEC4): Target recording file is a symbolic link. Recording aborted.";
                        return false;
                    }
                    int channel = track.inputChannel >= 0 ? track.inputChannel : 0;
                    trackPaths[track.id] = { file.getFullPathName().toStdString(), channel };
                }
            }
            
            // All SEC4 validation passed, now mutate
            if (!recordedDir.exists()) {
                recordedDir.createDirectory();
            }
            
            double origStartBeat = mOldPlayheadBeats;
            double playheadStart = origStartBeat;
            if (project.countInEnabled) {
                double countInBeats = calculateBeatsPerMeasure(project.timeSignatureNumerator, project.timeSignatureDenominator);
                playheadStart = origStartBeat - countInBeats;
                mEngine.setPlayheadBeats(playheadStart);
            }
            mEngine.setRecording(true);
            mEngine.setPlaying(true);
            
            mEngine.startAudioRecording(trackPaths, origStartBeat);
        } else {
            mEngine.setRecording(false);
        }
        return true;
    }
    
    bool undo(ProjectState& project) override {
        mEngine.setRecording(mOldRecording);
        mEngine.setPlaying(mOldPlaying);
        mEngine.setPlayheadBeats(mOldPlayheadBeats);
        return true;
    }
    
    std::string getName() const override { return "Toggle Recording"; }
    
private:
    AudioEngine& mEngine;
    bool mOldRecording{false};
    bool mOldPlaying{false};
    double mOldPlayheadBeats{0.0};
};

// ==========================================
// 2. TRACK COMMANDS
// ==========================================

class AddTrackCommand : public DescriptiveCommand {
public:
    AddTrackCommand(std::string id, std::string name, TrackType type) 
        : mId(id), mName(name), mType(type) {}
        
    bool execute(ProjectState& project) override {
        if (project.tracks.size() >= AudioEngine::kMaxTracks) {
            mErrorMsg = "Track limit reached (maximum " + std::to_string(AudioEngine::kMaxTracks) + " tracks).";
            return false;
        }
        if (mId.empty()) {
            mId = "trk_" + std::to_string(project.nextTrackId++);
        } else {
            if (findTrack(project, mId) != nullptr) {
                mErrorMsg = "Track with ID '" + mId + "' already exists.";
                return false;
            }
            updateNextTrackIdFromId(project, mId);
        }
        if (mName.empty()) {
            std::string prefix = "Track ";
            if (mType == TrackType::Audio) prefix = "Audio Track ";
            else if (mType == TrackType::Midi) prefix = "MIDI Track ";
            else if (mType == TrackType::Drummer) prefix = "Drummer Track ";
            
            if (mId.rfind("trk_", 0) == 0 && mId.length() >= 4) {
                mName = prefix + mId.substr(4);
            } else {
                mName = prefix + mId;
            }
        }
        Track newTrack{mId, mName, mType, 0.0f, 0.0f, false, false, {}};
        if (mType == TrackType::Drummer) {
            newTrack.sfzPath = "assets/sounds/drum_kit/ColomboADK FreePats 20200530.sfz";
            newTrack.synthWaveShape = 4;
        } else if (mType == TrackType::Midi) {
            newTrack.sfzPath = "assets/sounds/acoustic_piano/PianoFB small 20200401.sfz";
            newTrack.synthWaveShape = 4;
        }
        project.tracks.push_back(newTrack);
        return true;
    }

    std::string getCreatedId() const override { return mId; }
    
    bool undo(ProjectState& project) override {
        auto it = std::find_if(project.tracks.begin(), project.tracks.end(), 
            [this](const Track& t) { return t.id == mId; });
            
        if (it != project.tracks.end()) {
            project.tracks.erase(it);
            return true;
        }
        return false;
    }
    
    std::string getName() const override { return "Add Track"; }

private:
    std::string mId;
    std::string mName;
    TrackType mType;
};

class DeleteTrackCommand : public DescriptiveCommand {
public:
    explicit DeleteTrackCommand(std::string id) : mId(id) {}
    
    bool execute(ProjectState& project) override {
        auto it = std::find_if(project.tracks.begin(), project.tracks.end(), 
            [this](const Track& t) { return t.id == mId; });
            
        if (it != project.tracks.end()) {
            mOriginalIndex = std::distance(project.tracks.begin(), it);
            mDeletedTrack = *it; // Cache deep copy for undo path
            project.tracks.erase(it);
            return true;
        }
        mErrorMsg = "Track with ID '" + mId + "' does not exist. Available track IDs: " + getTrackIdsList(project) + ".";
        return false;
    }
    
    bool undo(ProjectState& project) override {
        // Restore track at original index position to preserve arrangements
        if (mOriginalIndex <= project.tracks.size()) {
            project.tracks.insert(project.tracks.begin() + mOriginalIndex, mDeletedTrack);
            return true;
        }
        return false;
    }
    
    std::string getName() const override { return "Delete Track"; }

private:
    std::string mId;
    size_t mOriginalIndex{0};
    Track mDeletedTrack;
};

class MoveTrackCommand : public DescriptiveCommand {
public:
    MoveTrackCommand(std::string id, bool up) : mId(id), mUp(up) {}
    
    bool execute(ProjectState& project) override {
        auto it = std::find_if(project.tracks.begin(), project.tracks.end(), 
            [this](const Track& t) { return t.id == mId; });
        if (it == project.tracks.end()) return false;
        
        int oldIndex = std::distance(project.tracks.begin(), it);
        int newIndex = mUp ? oldIndex - 1 : oldIndex + 1;
        if (newIndex < 0 || newIndex >= static_cast<int>(project.tracks.size())) return false;
        
        std::swap(project.tracks[oldIndex], project.tracks[newIndex]);
        mActualOldIndex = oldIndex;
        mActualNewIndex = newIndex;
        return true;
    }
    
    bool undo(ProjectState& project) override {
        int size = static_cast<int>(project.tracks.size());
        if (mActualOldIndex < 0 || mActualOldIndex >= size || 
            mActualNewIndex < 0 || mActualNewIndex >= size) {
            return false;
        }
        std::swap(project.tracks[mActualOldIndex], project.tracks[mActualNewIndex]);
        return true;
    }
    
    std::string getName() const override { return mUp ? "Move Track Up" : "Move Track Down"; }

private:
    std::string mId;
    bool mUp;
    int mActualOldIndex{0};
    int mActualNewIndex{0};
};

class RenameTrackCommand : public DescriptiveCommand {
public:
    RenameTrackCommand(std::string id, std::string newName) 
        : mId(id), mNewName(newName) {}
        
    bool execute(ProjectState& project) override {
        if (auto* track = findTrack(project, mId)) {
            mOldName = track->name;
            track->name = mNewName;
            return true;
        }
        mErrorMsg = "Track with ID '" + mId + "' does not exist. Available track IDs: " + getTrackIdsList(project) + ".";
        return false;
    }
    
    bool undo(ProjectState& project) override {
        if (auto* track = findTrack(project, mId)) {
            track->name = mOldName;
            return true;
        }
        return false;
    }
    
    std::string getName() const override { return "Rename Track"; }
    bool affectsMidiNotes() const override { return false; }

private:
    std::string mId;
    std::string mNewName;
    std::string mOldName;
};

class SetTrackTimebaseCommand : public DescriptiveCommand {
public:
    SetTrackTimebaseCommand(std::string trackId, bool isMusical) : mTrackId(trackId), mIsMusical(isMusical) {}

    bool execute(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) return (mErrorMsg = "Track with ID '" + mTrackId + "' does not exist.", false);
        if (track->type != TrackType::Audio) return (mErrorMsg = "Only Audio tracks can have their timebase changed.", false);
        mOldIsMusical = track->isTimebaseMusical;
        track->isTimebaseMusical = mIsMusical;
        mResultMessage = "Set track '" + track->name + "' timebase to " + (mIsMusical ? "Musical" : "Linear") + ".";
        return true;
    }

    bool undo(ProjectState& project) override {
        if (Track* track = findTrack(project, mTrackId)) track->isTimebaseMusical = mOldIsMusical;
        return true;
    }

    std::string getName() const override { return "Set Track Timebase"; }
    std::string getResultMessage() const override { return mResultMessage; }
    std::string getCreatedId() const override { return mTrackId; }

private:
    std::string mTrackId;
    bool mIsMusical;
    bool mOldIsMusical{false};
    std::string mResultMessage;
};

class ArmTrackCommand : public DescriptiveCommand {
public:
    ArmTrackCommand(std::string trackId, bool arm) : mTrackId(trackId), mNewArm(arm) {}
    
    bool execute(ProjectState& project) override {
        if (auto* track = findTrack(project, mTrackId)) {
            mOldArm = track->isArmed;
            track->isArmed = mNewArm;
            return true;
        }
        mErrorMsg = "Track with ID '" + mTrackId + "' does not exist. Available track IDs: " + getTrackIdsList(project) + ".";
        return false;
    }
    
    bool undo(ProjectState& project) override {
        if (auto* track = findTrack(project, mTrackId)) {
            track->isArmed = mOldArm;
            return true;
        }
        return false;
    }
    
    std::string getName() const override { return "Arm Track"; }
    bool affectsMidiNotes() const override { return false; }

private:
    std::string mTrackId;
    bool mNewArm;
    bool mOldArm{false};
};

// ==========================================
// 2.5 AUDIO COMMANDS
// ==========================================

inline double detectBpmFromFilename(const std::string& name) {
    std::string lowerName = name;
    for (auto& c : lowerName) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    
    // Pattern 1: find digits followed by "bpm" or " bpm" or "_bpm"
    size_t bpmPos = lowerName.find("bpm");
    if (bpmPos != std::string::npos) {
        // Look backwards for digits
        size_t idx = bpmPos;
        while (idx > 0 && (lowerName[idx - 1] == ' ' || lowerName[idx - 1] == '_' || lowerName[idx - 1] == '-')) {
            --idx;
        }
        size_t digitEnd = idx;
        while (idx > 0 && std::isdigit(static_cast<unsigned char>(lowerName[idx - 1]))) {
            --idx;
        }
        if (digitEnd > idx) {
            try {
                double val = std::stod(lowerName.substr(idx, digitEnd - idx));
                if (val >= 10.0 && val <= 999.0) {
                    return val;
                }
            } catch (...) {}
        }
        
        // Pattern 2: "bpm" followed by digits (e.g. "bpm120", "bpm_120")
        idx = bpmPos + 3;
        while (idx < lowerName.size() && (lowerName[idx] == ' ' || lowerName[idx] == '_' || lowerName[idx] == '-')) {
            ++idx;
        }
        size_t digitStart = idx;
        while (idx < lowerName.size() && std::isdigit(static_cast<unsigned char>(lowerName[idx]))) {
            ++idx;
        }
        if (idx > digitStart) {
            try {
                double val = std::stod(lowerName.substr(digitStart, idx - digitStart));
                if (val >= 10.0 && val <= 999.0) {
                    return val;
                }
            } catch (...) {}
        }
    }
    
    // Pattern 3: Standalone number surrounded by delimiters (Realistic BPM range: 50 to 220)
    std::string delimiters = " _-.";
    size_t start = 0;
    size_t end = lowerName.find_first_of(delimiters);
    while (end != std::string::npos || start < lowerName.size()) {
        std::size_t len = (end == std::string::npos) ? (lowerName.size() - start) : (end - start);
        std::string token = lowerName.substr(start, len);
        if (!token.empty()) {
            bool allDigits = true;
            for (char c : token) {
                if (!std::isdigit(static_cast<unsigned char>(c))) {
                    allDigits = false;
                    break;
                }
            }
            if (allDigits) {
                try {
                    double val = std::stod(token);
                    if (val >= 50.0 && val <= 220.0) {
                        return val;
                    }
                } catch (...) {}
            }
        }
        if (end == std::string::npos) break;
        start = end + 1;
        end = lowerName.find_first_of(delimiters, start);
    }
    return 0.0;
}

enum class LoopBpmDecision {
    applied,
    ignored,
    question_pending
};

class ImportAudioFileCommand : public DescriptiveCommand {
public:
    static LoopBpmDecision getBpmDecision(double projectBpm, const std::string& filename, double requestedBpm, const std::string& policy, double& outDetectedBpm, std::string& outQuestionText) {
        outDetectedBpm = detectBpmFromFilename(filename);
        outQuestionText = "";
        if (requestedBpm > 0.0) {
            return LoopBpmDecision::applied;
        }
        if (outDetectedBpm > 0.0) {
            if (policy == "apply") {
                return LoopBpmDecision::applied;
            } else if (policy == "ignore") {
                return LoopBpmDecision::ignored;
            } else {
                outQuestionText = "Filename suggests " + std::to_string(static_cast<int>(outDetectedBpm)) + " BPM — stretch this loop to the project tempo? (This changes speed and pitch.)";
                return LoopBpmDecision::question_pending;
            }
        }
        return LoopBpmDecision::ignored;
    }

    ImportAudioFileCommand(std::string trackId, std::string filePath, double startBeat, std::string regionId, double loopOriginalBpm = 0.0,
                           std::string loopBpmPolicy = "",
                           bool isGenerated = false, std::string voiceId = "", std::string modelVersion = "", std::string singingRequestPayload = "",
                           std::string sourceMidiTrackId = "", std::string sourceMidiRegionId = "", double generatedWindowLengthBeats = 0.0)
        : mTrackId(trackId), mFilePath(filePath), mStartBeat(startBeat), mRegionId(regionId), mLoopOriginalBpm(loopOriginalBpm),
          mLoopBpmPolicy(loopBpmPolicy), mIsGenerated(isGenerated), mVoiceId(voiceId), mModelVersion(modelVersion), mSingingRequestPayload(singingRequestPayload),
          mSourceMidiTrackId(sourceMidiTrackId), mSourceMidiRegionId(sourceMidiRegionId), mGeneratedWindowLengthBeats(generatedWindowLengthBeats) {}
        
    std::string getResultMessage() const override { return mResultMessage; }

    bool execute(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) {
            mErrorMsg = "Track with ID '" + mTrackId + "' does not exist. Available track IDs: " + getTrackIdsList(project) + ".";
            return false;
        }
        if (track->type != TrackType::Audio) {
            mErrorMsg = "Track with ID '" + mTrackId + "' is not an Audio track.";
            return false;
        }
        juce::File file(mFilePath);
        if (!file.existsAsFile()) {
            mErrorMsg = "Audio file does not exist: '" + mFilePath + "'.";
            return false;
        }
        try {
            juce::AudioFormatManager fm;
            fm.registerBasicFormats();
            std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(file));
            if (!reader) {
                mErrorMsg = "Failed to parse audio format or create reader for file: '" + mFilePath + "'.";
                return false;
            }
            double lenSec = static_cast<double>(reader->lengthInSamples) / reader->sampleRate;
            TimeConverter tc(reader->sampleRate, project.bpm);
            if (mRegionId.empty()) {
                mRegionId = "rgn_" + std::to_string(project.nextRegionId++);
            } else {
                updateNextRegionIdFromId(project, mRegionId);
            }
            
            double detected = 0.0;
            std::string questionText = "";
            LoopBpmDecision decision = getBpmDecision(project.bpm, file.getFileNameWithoutExtension().toStdString(), mLoopOriginalBpm, mLoopBpmPolicy, detected, questionText);
            
            double finalLoopBpm = mLoopOriginalBpm;
            bool autoBpm = false;
            
            if (mIsGenerated) {
                if (finalLoopBpm <= 0.0) {
                    finalLoopBpm = project.bpm;
                }
            } else {
                if (decision == LoopBpmDecision::applied) {
                    if (mLoopOriginalBpm > 0.0) {
                        finalLoopBpm = mLoopOriginalBpm;
                        if (finalLoopBpm != project.bpm) {
                            autoBpm = true;
                        }
                    } else {
                        finalLoopBpm = detected;
                        autoBpm = true;
                    }
                } else if (decision == LoopBpmDecision::ignored) {
                    finalLoopBpm = project.bpm;
                } else { // question_pending
                    finalLoopBpm = project.bpm; // proceed unstamped
                    mResultMessage = questionText;
                }
            }
            
            std::string displayName = file.getFileNameWithoutExtension().toStdString();
            if (autoBpm) {
                displayName += " (" + std::to_string(static_cast<int>(finalLoopBpm)) + " BPM)";
                displayName += " [Auto-tempo]";
            } else {
                displayName += " [Tempo-locked]";
            }
            
            double lengthBeats = (finalLoopBpm > 0.0) ? (lenSec * finalLoopBpm / 60.0) : tc.secondsToBeats(lenSec);
            if (mIsGenerated && mGeneratedWindowLengthBeats > 0.0) {
                if (lengthBeats < mGeneratedWindowLengthBeats) {
                    lengthBeats = mGeneratedWindowLengthBeats;
                }
            }
            
            Region r{mRegionId, RegionType::Audio, displayName,
                     mStartBeat, lengthBeats, mFilePath, {}, 0.0, finalLoopBpm};
            r.isGenerated = mIsGenerated;
            r.voiceId = mVoiceId;
            r.modelVersion = mModelVersion;
            r.singingRequestPayload = mSingingRequestPayload;
            r.sourceMidiTrackId = mSourceMidiTrackId;
            r.sourceMidiRegionId = mSourceMidiRegionId;
            if (mIsGenerated && mLoopOriginalBpm > 0.0 && std::abs(mLoopOriginalBpm - project.bpm) > 0.001) {
                if (!mResultMessage.empty()) mResultMessage += " ";
                mResultMessage += "Note: Project BPM changed from " + juce::String(mLoopOriginalBpm, 1).toStdString() + " to " + juce::String(project.bpm, 1).toStdString() + " during generation.";
            }

            mOldIsTimebaseMusical = track->isTimebaseMusical;
            bool hasAudioRegions = false;
            for (const auto& reg : track->regions) {
                if (reg.type == RegionType::Audio) {
                    hasAudioRegions = true;
                    break;
                }
            }
            if (!hasAudioRegions) {
                track->isTimebaseMusical = autoBpm;
            } else {
                if (track->isTimebaseMusical && !autoBpm) {
                    if (!mResultMessage.empty()) mResultMessage += " ";
                    mResultMessage += "Note: imported linear file onto a musical track — it will follow tempo.";
                }
            }
            
            track->regions.push_back(r);
            return true;
        } catch (const std::exception& e) {
            mErrorMsg = "Exception during audio import: " + std::string(e.what());
            return false;
        } catch (...) {
            mErrorMsg = "Unknown exception during audio import.";
            return false;
        }
    }
    
    bool undo(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) return false;
        track->isTimebaseMusical = mOldIsTimebaseMusical;
        auto it = std::find_if(track->regions.begin(), track->regions.end(),
            [this](const Region& r) { return r.id == mRegionId; });
        if (it == track->regions.end()) return false;
        track->regions.erase(it);
        return true;
    }
    
    std::string getName() const override { return "Import Audio File"; }
    std::string getCreatedId() const override { return mRegionId; }
    
private:
    std::string mTrackId;
    std::string mFilePath;
    double mStartBeat;
    std::string mRegionId;
    double mLoopOriginalBpm;
    std::string mLoopBpmPolicy;
    bool mIsGenerated;
    std::string mVoiceId;
    std::string mModelVersion;
    std::string mSingingRequestPayload;
    std::string mSourceMidiTrackId;
    std::string mSourceMidiRegionId;
    double mGeneratedWindowLengthBeats;
    bool mOldIsTimebaseMusical{true};
    std::string mResultMessage;
};


inline std::string stripBpmSuffix(const std::string& name) {
    std::string s = name;
    std::string autoSuffix = " [Auto-tempo]";
    if (s.length() > autoSuffix.length() && s.compare(s.length() - autoSuffix.length(), autoSuffix.length(), autoSuffix) == 0) {
        s = s.substr(0, s.length() - autoSuffix.length());
        size_t bpmPos = s.rfind(" (");
        if (bpmPos != std::string::npos) {
            std::string endPart = s.substr(bpmPos);
            if (endPart.length() > 7 && endPart.compare(endPart.length() - 5, 5, " BPM)") == 0) {
                bool digitsOnly = true;
                for (size_t i = 2; i < endPart.length() - 5; ++i) {
                    if (!std::isdigit(static_cast<unsigned char>(endPart[i]))) {
                        digitsOnly = false;
                        break;
                    }
                }
                if (digitsOnly) {
                    s = s.substr(0, bpmPos);
                }
            }
        }
    }
    std::string lockedSuffix = " [Tempo-locked]";
    if (s.length() > lockedSuffix.length() && s.compare(s.length() - lockedSuffix.length(), lockedSuffix.length(), lockedSuffix) == 0) {
        s = s.substr(0, s.length() - lockedSuffix.length());
    }
    return s;
}

class ClearLoopTempoCommand : public DescriptiveCommand {
public:
    ClearLoopTempoCommand(std::string regionId) : mRegionId(regionId) {}

    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) {
            mErrorMsg = "Region not found.";
            return false;
        }
        mOldBpm = region->loopOriginalBpm;
        mOldName = region->name;
        mOldLengthBeats = region->lengthBeats;
        
        region->loopOriginalBpm = 0.0;
        region->name = stripBpmSuffix(mOldName) + " [Tempo-locked]";
        
        juce::File file(region->fileReference);
        juce::AudioFormatManager fm;
        fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(file));
        if (reader) {
            double lenSec = static_cast<double>(reader->lengthInSamples) / reader->sampleRate;
            region->lengthBeats = lenSec * project.bpm / 60.0;
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) return false;
        region->loopOriginalBpm = mOldBpm;
        region->lengthBeats = mOldLengthBeats;
        region->name = mOldName;
        return true;
    }

    std::string getName() const override { return "Clear Loop Tempo"; }

private:
    std::string mRegionId;
    double mOldBpm{0.0};
    std::string mOldName;
    double mOldLengthBeats{0.0};
};

class RegenerateVocalTakeCommand : public DescriptiveCommand {
public:
    RegenerateVocalTakeCommand(std::string regionId, std::string newFilePath, double newFadeIn, double newFadeOut,
                               std::string voiceId, std::string modelVersion, std::string singingRequestPayload,
                               double newStartBeat, double newLengthBeats)
        : mRegionId(regionId), mNewFilePath(newFilePath), mNewFadeIn(newFadeIn), mNewFadeOut(newFadeOut),
          mVoiceId(voiceId), mModelVersion(modelVersion), mSingingRequestPayload(singingRequestPayload),
          mNewStartBeat(newStartBeat), mNewLengthBeats(newLengthBeats) {}

    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region || !track) {
            mErrorMsg = "Region '" + mRegionId + "' not found.";
            return false;
        }
        mOldFilePath = region->fileReference;
        mOldFadeIn = region->fadeInBeats;
        mOldFadeOut = region->fadeOutBeats;
        mOldVoiceId = region->voiceId;
        mOldModelVersion = region->modelVersion;
        mOldSingingRequestPayload = region->singingRequestPayload;
        mOldStartBeat = region->startBeat;
        mOldLengthBeats = region->lengthBeats;
        mOldActiveTakeId = region->activeTakeId;

        // Ensure base take (Take 1) exists if region takes stack is unpopulated
        if (region->takes.empty()) {
            Take initialTake;
            initialTake.takeId = region->id + "_take_1";
            initialTake.label = "Take 1";
            initialTake.source = region->isGenerated ? TakeSource::Generated : TakeSource::Recorded;
            if (region->type == RegionType::Audio) {
                initialTake.fileReference = region->fileReference;
            } else {
                initialTake.midiNotes = region->midiNotes;
                initialTake.controllerEvents = region->controllerEvents;
            }
            region->takes.push_back(initialTake);
            region->activeTakeId = initialTake.takeId;
            mOldActiveTakeId = initialTake.takeId;
        }

        // Land AI regeneration proposal as candidate take
        Take aiTake;
        int takeNum = static_cast<int>(region->takes.size()) + 1;
        aiTake.takeId = region->id + "_take_" + std::to_string(takeNum);
        aiTake.label = "AI Take " + std::to_string(takeNum) + (mVoiceId.empty() ? "" : " (" + mVoiceId + ")");
        aiTake.source = TakeSource::Generated;
        aiTake.fileReference = mNewFilePath;
        aiTake.createdAtMs = juce::Time::currentTimeMillis();

        region->takes.push_back(aiTake);
        mAppendedTakeId = aiTake.takeId;
        region->activeTakeId = aiTake.takeId;

        region->fileReference = mNewFilePath;
        region->fadeInBeats = mNewFadeIn;
        region->fadeOutBeats = mNewFadeOut;
        region->voiceId = mVoiceId;
        region->modelVersion = mModelVersion;
        region->singingRequestPayload = mSingingRequestPayload;
        region->startBeat = mNewStartBeat;
        region->lengthBeats = mNewLengthBeats;

        writeGlobalAppLog("ACCEPTANCE_METRIC", "RegenerateVocalTakeCommand region=" + mRegionId + " voice=" + mVoiceId + " takeId=" + aiTake.takeId);
        return true;
    }

    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region || !track) return false;

        if (!mAppendedTakeId.empty()) {
            auto it = std::find_if(region->takes.begin(), region->takes.end(),
                [&](const Take& t) { return t.takeId == mAppendedTakeId; });
            if (it != region->takes.end()) {
                region->takes.erase(it);
            }
        }

        region->activeTakeId = mOldActiveTakeId;
        region->fileReference = mOldFilePath;
        region->fadeInBeats = mOldFadeIn;
        region->fadeOutBeats = mOldFadeOut;
        region->voiceId = mOldVoiceId;
        region->modelVersion = mOldModelVersion;
        region->singingRequestPayload = mOldSingingRequestPayload;
        region->startBeat = mOldStartBeat;
        region->lengthBeats = mOldLengthBeats;
        return true;
    }

    std::string getName() const override { return "Regenerate Vocal Take"; }

private:
    std::string mRegionId;
    std::string mNewFilePath;
    double mNewFadeIn{0.0};
    double mNewFadeOut{0.0};
    std::string mVoiceId;
    std::string mModelVersion;
    std::string mSingingRequestPayload;
    double mNewStartBeat{0.0};
    double mNewLengthBeats{0.0};

    std::string mOldFilePath;
    double mOldFadeIn{0.0};
    double mOldFadeOut{0.0};
    std::string mOldVoiceId;
    std::string mOldModelVersion;
    std::string mOldSingingRequestPayload;
    double mOldStartBeat{0.0};
    double mOldLengthBeats{0.0};
    std::string mOldActiveTakeId;
    std::string mAppendedTakeId;
};

class SetRegionLoopBpmCommand : public DescriptiveCommand {
public:
    SetRegionLoopBpmCommand(std::string trackId, std::string regionId, double loopBpm)
        : mTrackId(trackId), mRegionId(regionId), mLoopBpm(loopBpm), mOldLoopBpm(0.0), mOldLengthBeats(0.0) {}
        
    bool execute(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) {
            mErrorMsg = "Track with ID '" + mTrackId + "' does not exist.";
            return false;
        }
        auto it = std::find_if(track->regions.begin(), track->regions.end(),
            [this](const Region& r) { return r.id == mRegionId; });
        if (it == track->regions.end()) {
            mErrorMsg = "Region with ID '" + mRegionId + "' not found on track '" + mTrackId + "'.";
            return false;
        }
        mOldLoopBpm = it->loopOriginalBpm;
        mOldLengthBeats = it->lengthBeats;
        
        it->loopOriginalBpm = mLoopBpm;
        if (mLoopBpm > 0.0) {
            double oldBpm = (mOldLoopBpm > 0.0) ? mOldLoopBpm : project.bpm;
            if (oldBpm > 0.0) {
                it->lengthBeats = it->lengthBeats * (mLoopBpm / oldBpm);
            }
        }
        return true;
    }
    
    bool undo(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) return false;
        auto it = std::find_if(track->regions.begin(), track->regions.end(),
            [this](const Region& r) { return r.id == mRegionId; });
        if (it == track->regions.end()) return false;
        it->loopOriginalBpm = mOldLoopBpm;
        it->lengthBeats = mOldLengthBeats;
        return true;
    }
    
    std::string getName() const override { return "Set Region Loop BPM"; }
    
private:
    std::string mTrackId;
    std::string mRegionId;
    double mLoopBpm;
    double mOldLoopBpm;
    double mOldLengthBeats;
};

// ==========================================
// 2.7 MIDI COMMANDS & SYNC HELPERS
// ==========================================

class ImportMidiFileCommand : public DescriptiveCommand {
public:
    struct TrackData {
        int smfTrackIdx;
        std::vector<MidiNote> notes;
        std::vector<MidiControllerEvent> controllerEvents;
    };

    ImportMidiFileCommand(std::string trackId, std::string filePath, double startBeat, std::string regionId, AudioEngine* engine = nullptr, std::string tempoPolicy = "")
        : mTrackId(trackId), mFilePath(filePath), mStartBeat(startBeat), mRegionId(regionId), mEngine(engine), mTempoPolicy(tempoPolicy) {}
        
    std::string getResultMessage() const override { return mResultMessage; }

    bool execute(ProjectState& project) override {
        if (mHasCached) {
            if (mChangedTempo) {
                mOldBpm = project.bpm;
                project.bpm = mAdoptedBpm;
                if (mEngine) mEngine->setBpm(mAdoptedBpm);
                handleTempoChange(project, mOldBpm, mAdoptedBpm);
            }
            if (mChangedTimeSig) {
                project.timeSignatureNumerator = mAdoptedNum;
                project.timeSignatureDenominator = mAdoptedDen;
            }
            return redoFromCache(project);
        }
        
        initializeExecution();
        Track* targetTrack = nullptr;
        if (!verifyTargetTrack(project, targetTrack)) return false;
        
        juce::MidiFile mf;
        double ppq = 0.0;
        if (!parseMidiFile(mf, ppq)) return false;

        double fileBpm = 120.0;
        int fileNum = 4, fileDen = 4;
        std::vector<TrackData> allTrackNotes;
        
        applyMidiInfo(scanMidiTempos(mf), fileBpm);
        scanTimeSignature(mf, fileNum, fileDen);
        parseTracks(project, mf, ppq, allTrackNotes);

        if (allTrackNotes.empty()) {
            mErrorMsg = "MIDI file '" + mFilePath + "' does not contain any MIDI notes or controller events.";
            return false;
        }

        if (!applyTempoPolicy(project, fileBpm, fileNum, fileDen)) return false;
        materializeTracks(project, targetTrack, allTrackNotes, juce::File(mFilePath));
        snapshotForRedo(project);
        return true;
    }
    
    bool undo(ProjectState& project) override {
        for (const auto& pair : mAddedRegionIds) {
            if (Track* t = findTrack(project, pair.first)) {
                auto it = std::find_if(t->regions.begin(), t->regions.end(),
                    [&pair](const Region& r) { return r.id == pair.second; });
                if (it != t->regions.end()) {
                    t->regions.erase(it);
                }
            }
        }
        
        for (const auto& trackId : mAddedTrackIds) {
            auto it = std::find_if(project.tracks.begin(), project.tracks.end(),
                [&trackId](const Track& t) { return t.id == trackId; });
            if (it != project.tracks.end()) {
                project.tracks.erase(it);
            }
        }

        if (mChangedTempo) {
            project.bpm = mOldBpm;
            handleTempoChange(project, mAdoptedBpm, mOldBpm);
            if (mEngine) {
                syncEngineTracks(project, *mEngine);
                mEngine->setBpm(mOldBpm);
            }
        }
        if (mChangedTimeSig) {
            project.timeSignatureNumerator = mOldNumerator;
            project.timeSignatureDenominator = mOldDenominator;
        }

        return true;
    }
    
    std::string getName() const override { return "Import MIDI File"; }
    std::string getCreatedId() const override { return mRegionId; }
 
private:
    bool verifyTargetTrack(ProjectState& project, Track*& targetTrack) {
        targetTrack = findTrack(project, mTrackId);
        if (!targetTrack) {
            mErrorMsg = "Track with ID '" + mTrackId + "' does not exist. Available track IDs: " + getTrackIdsList(project) + ".";
            return false;
        }
        if (targetTrack->type != TrackType::Midi && targetTrack->type != TrackType::Drummer) {
            mErrorMsg = "Track with ID '" + mTrackId + "' is not a MIDI or Drummer track.";
            return false;
        }
        return true;
    }

    bool parseMidiFile(juce::MidiFile& mf, double& ppq) {
        juce::File file(mFilePath);
        std::unique_ptr<juce::FileInputStream> in(file.createInputStream());
        if (!in || !in->openedOk() || !mf.readFrom(*in)) {
            mErrorMsg = "Failed to parse or open MIDI file: '" + mFilePath + "'.";
            return false;
        }
        short rawFormat = mf.getTimeFormat();
        if (rawFormat < 0) {
            mErrorMsg = "This MIDI file uses SMPTE (absolute-time) division, which Tocco does not support yet. Re-export it with musical (PPQ) division.";
            return false;
        }
        if (rawFormat == 0) {
            mErrorMsg = "Failed to parse MIDI file: invalid time format (0 PPQ) in '" + mFilePath + "'.";
            return false;
        }
        ppq = static_cast<double>(rawFormat);
        return true;
    }

    void scanTimeSignature(const juce::MidiFile& mf, int& fileNum, int& fileDen) {
        fileNum = 4;
        fileDen = 4;
        double firstTimeSigTick = std::numeric_limits<double>::max();
        for (int i = 0; i < mf.getNumTracks(); ++i) {
            if (const auto* seq = mf.getTrack(i)) {
                for (int j = 0; j < seq->getNumEvents(); ++j) {
                    auto* holder = seq->getEventPointer(j);
                    const auto& m = holder->message;
                    if (m.isTimeSignatureMetaEvent() && m.getTimeStamp() < firstTimeSigTick) {
                        firstTimeSigTick = m.getTimeStamp();
                        m.getTimeSignatureInfo(fileNum, fileDen);
                    }
                }
            }
        }
    }

    void parseTracks(ProjectState& project, const juce::MidiFile& mf, double ppq, std::vector<TrackData>& allTrackNotes) {
        for (int i = 0; i < mf.getNumTracks(); ++i) {
            if (const auto* seq = mf.getTrack(i)) {
                std::vector<MidiNote> notes;
                std::vector<MidiControllerEvent> controllerEvents;
                parseMidiSequence(project, *seq, ppq, notes, controllerEvents);
                if (!notes.empty() || !controllerEvents.empty()) {
                    allTrackNotes.push_back({ i, std::move(notes), std::move(controllerEvents) });
                }
            }
        }
    }

    void executeAdopt(ProjectState& project, double fileBpm, int fileNum, int fileDen) {
        mOldBpm = project.bpm;
        mOldNumerator = project.timeSignatureNumerator;
        mOldDenominator = project.timeSignatureDenominator;
        project.bpm = fileBpm;
        project.timeSignatureNumerator = fileNum;
        project.timeSignatureDenominator = fileDen;
        mAdoptedBpm = fileBpm;
        mAdoptedNum = fileNum;
        mAdoptedDen = fileDen;
        mChangedTempo = true;
        mChangedTimeSig = true;
        handleTempoChange(project, mOldBpm, fileBpm);
        if (mEngine) {
            syncEngineTracks(project, *mEngine);
            mEngine->setBpm(fileBpm);
        }
    }

    void composeAdoptResultMessage(bool pristine, double fileBpm, int fileNum, int fileDen) {
        mResultMessage = "Adopted MIDI file tempo of " + formatBpm(fileBpm) + " BPM and time signature " +
                         std::to_string(fileNum) + "/" + std::to_string(fileDen) + (pristine ? " (pristine project)." : ".");
        if (mWasClamped) {
            mResultMessage += " (File claims " + formatBpm(mFirstBpm) + " BPM; clamped to " + formatBpm(fileBpm) + ").";
        }
        if (mNumTempoChanges >= 1) {
            mResultMessage += " Warning: This file changes tempo " + std::to_string(mNumTempoChanges) +
                              " times (from " + formatBpm(mFirstBpm) + " to " +
                              formatBpm(mLastBpm) + " BPM). Tocco currently plays one tempo; timing will drift from the original in those sections.";
        }
    }

    void composeKeepResultMessage(double fileBpm) {
        mResultMessage = "Kept project tempo of " + formatBpm(mOldBpm) + " BPM and time signature " +
                         std::to_string(mOldNumerator) + "/" + std::to_string(mOldDenominator) +
                         "; ignored MIDI file tempo of " + formatBpm(fileBpm) + " BPM.";
        if (mNumTempoChanges >= 1) {
            mResultMessage += " Warning: This file changes tempo " + std::to_string(mNumTempoChanges) +
                              " times (from " + formatBpm(mFirstBpm) + " to " +
                              formatBpm(mLastBpm) + " BPM). Tocco currently plays one tempo; timing will drift from the original in those sections.";
        }
    }

    bool applyTempoPolicy(ProjectState& project, double fileBpm, int fileNum, int fileDen) {
        bool pristine = isProjectPristine(project);
        std::string policy = mTempoPolicy;
        if (pristine) {
            policy = "adopt";
        } else if (policy.empty()) {
            mErrorMsg = "Project is not pristine. A tempo policy ('adopt' or 'keep') must be specified.";
            return false;
        } else if (policy != "adopt" && policy != "keep") {
            mErrorMsg = "Invalid tempo policy '" + policy + "'. Must be 'adopt' or 'keep'.";
            return false;
        }
        
        mOldBpm = project.bpm;
        mOldNumerator = project.timeSignatureNumerator;
        mOldDenominator = project.timeSignatureDenominator;
        
        if (policy == "adopt") {
            executeAdopt(project, fileBpm, fileNum, fileDen);
            composeAdoptResultMessage(pristine, fileBpm, fileNum, fileDen);
        } else {
            composeKeepResultMessage(fileBpm);
        }
        return true;
    }

    double calculateMaxLen(const TrackData& trackNotes) {
        double maxLen = 0.0;
        for (const auto& n : trackNotes.notes) {
            maxLen = std::max(maxLen, n.startBeat + n.lengthBeats);
        }
        for (const auto& e : trackNotes.controllerEvents) {
            maxLen = std::max(maxLen, e.beat);
        }
        return maxLen <= 0.0 ? 4.0 : maxLen;
    }

    Region createImportedRegion(const std::string& regId, const std::string& regName, double maxLen, const TrackData& trackNotes) {
        return Region{regId, RegionType::Midi, regName,
                      mStartBeat, maxLen, "", trackNotes.notes, 0.0, 0.0, 1.0f, 0.0, 0.0, false, 0.0, trackNotes.controllerEvents};
    }

    void materializeTracks(ProjectState& project, Track* targetTrack, const std::vector<TrackData>& allTrackNotes, const juce::File& file) {
        for (size_t k = 0; k < allTrackNotes.size(); ++k) {
            const auto& trackNotes = allTrackNotes[k];
            double maxLen = calculateMaxLen(trackNotes);
            std::string regId;
            if (k == 0) {
                if (mRegionId.empty()) {
                    mRegionId = "rgn_" + std::to_string(project.nextRegionId++);
                } else {
                    updateNextRegionIdFromId(project, mRegionId);
                }
                regId = mRegionId;
                Region r = createImportedRegion(regId, file.getFileNameWithoutExtension().toStdString(), maxLen, trackNotes);
                targetTrack->regions.push_back(r);
                mAddedRegionIds.push_back({ mTrackId, regId });
            } else {
                std::string newTrackId = "trk_" + std::to_string(project.nextTrackId++);
                project.tracks.push_back(Track{newTrackId, targetTrack->name + " " + std::to_string(k + 1), TrackType::Midi, 0.0f, 0.0f, false, false, {}});
                mAddedTrackIds.push_back(newTrackId);
                regId = "rgn_" + std::to_string(project.nextRegionId++);
                Region r = createImportedRegion(regId, file.getFileNameWithoutExtension().toStdString() + " " + std::to_string(k + 1), maxLen, trackNotes);
                project.tracks.back().regions.push_back(r);
                mAddedRegionIds.push_back({ newTrackId, regId });
            }
        }
    }

    void initializeExecution() {
        mAddedTrackIds.clear();
        mAddedRegionIds.clear();
        mChangedTempo = false;
        mChangedTimeSig = false;
        mResultMessage.clear();
        mWasClamped = false;
        mNumTempoChanges = 0;
        mFirstBpm = 120.0;
        mLastBpm = 120.0;
    }

    void applyMidiInfo(const std::vector<TempoEventInfo>& distinctTempos, double& fileBpm) {
        double rawBpm = distinctTempos.empty() ? 120.0 : distinctTempos.front().bpm;
        fileBpm = std::clamp(rawBpm, 10.0, 999.0);
        mWasClamped = (distinctTempos.empty() ? false : (rawBpm != fileBpm));
        mNumTempoChanges = distinctTempos.empty() ? 0 : static_cast<int>(distinctTempos.size()) - 1;
        mFirstBpm = distinctTempos.empty() ? 120.0 : distinctTempos.front().bpm;
        mLastBpm = distinctTempos.empty() ? 120.0 : distinctTempos.back().bpm;
    }

    std::string formatBpm(double bpm) const {
        if (std::abs(bpm - std::round(bpm)) < 1e-4) {
            return std::to_string(static_cast<int>(std::round(bpm)));
        } else {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%.2f", bpm);
            return std::string(buf);
        }
    }

    // After a successful first import, copy the created tracks and the regions
    // added to pre-existing tracks so a later redo can restore them verbatim.
    void snapshotForRedo(ProjectState& project) {
        mCachedCreatedTracks.clear();
        mCachedTargetRegions.clear();
        for (const auto& tid : mAddedTrackIds) {
            if (Track* t = findTrack(project, tid)) mCachedCreatedTracks.push_back(*t);
        }
        for (const auto& pair : mAddedRegionIds) {
            bool onNewTrack = std::find(mAddedTrackIds.begin(), mAddedTrackIds.end(), pair.first) != mAddedTrackIds.end();
            if (onNewTrack) continue; // that region rides along inside its cached track
            if (Track* t = findTrack(project, pair.first)) {
                for (const auto& r : t->regions) {
                    if (r.id == pair.second) { mCachedTargetRegions.push_back({ pair.first, r }); break; }
                }
            }
        }
        mHasCached = true;
    }

    bool redoFromCache(ProjectState& project) {
        // Re-add regions that went onto pre-existing tracks.
        for (const auto& [tid, region] : mCachedTargetRegions) {
            if (Track* t = findTrack(project, tid)) t->regions.push_back(region);
        }
        // Re-create the extra tracks (each already carries its region).
        for (const auto& tr : mCachedCreatedTracks) {
            project.tracks.push_back(tr);
        }
        return true;
    }

    void parseMidiSequence(ProjectState& project, const juce::MidiMessageSequence& seq, double ppq, std::vector<MidiNote>& notes, std::vector<MidiControllerEvent>& controllerEvents) {
        juce::MidiMessageSequence tempSeq = seq;
        tempSeq.updateMatchedPairs();
        
        struct TempLyric {
            double beat;
            std::string text;
        };
        std::vector<TempLyric> tempLyrics;

        for (int i = 0; i < tempSeq.getNumEvents(); ++i) {
            auto* holder = tempSeq.getEventPointer(i);
            if (holder->message.isNoteOn() && holder->noteOffObject) {
                double start = holder->message.getTimeStamp() / ppq;
                double end = holder->noteOffObject->message.getTimeStamp() / ppq;
                notes.push_back(MidiNote{"n_" + std::to_string(project.nextNoteId++),
                                         holder->message.getNoteNumber(),
                                         start, std::max(0.01, end - start),
                                         holder->message.getFloatVelocity(), 0.0, "", false});
            } else if (holder->message.isController()) {
                double beat = holder->message.getTimeStamp() / ppq;
                controllerEvents.push_back(MidiControllerEvent{"ctrl_" + std::to_string(project.nextAutomationPointId++),
                                                               beat, 0,
                                                               holder->message.getControllerNumber(),
                                                               static_cast<float>(holder->message.getControllerValue())});
            } else if (holder->message.isPitchWheel()) {
                double beat = holder->message.getTimeStamp() / ppq;
                float val = (static_cast<float>(holder->message.getPitchWheelValue()) - 8192.0f) / 8191.5f;
                val = std::clamp(val, -1.0f, 1.0f);
                controllerEvents.push_back(MidiControllerEvent{"ctrl_" + std::to_string(project.nextAutomationPointId++),
                                                               beat, 1, 0, val});
            } else if (holder->message.isTextMetaEvent()) {
                double beat = holder->message.getTimeStamp() / ppq;
                juce::String text = holder->message.getTextFromTextMetaEvent();
                if (text.startsWith("lyric:")) {
                    std::string raw = text.toStdString();
                    std::string lyricText = raw.substr(6);
                    tempLyrics.push_back({beat, lyricText});
                } else if (holder->message.getMetaEventType() == 5) {
                    tempLyrics.push_back({beat, text.toStdString()});
                }
            }
        }

        // Match lyrics to nearest notes
        for (const auto& lyr : tempLyrics) {
            MidiNote* bestNote = nullptr;
            double bestDiff = 0.05; // 50 ticks of standard 960 ppq is ~0.05 beats
            for (auto& note : notes) {
                double diff = std::abs(note.startBeat - lyr.beat);
                if (diff < bestDiff) {
                    bestDiff = diff;
                    bestNote = &note;
                }
            }
            if (bestNote != nullptr) {
                bestNote->lyric = lyr.text;
            }
        }
    }


    std::string mTrackId;
    std::string mFilePath;
    double mStartBeat;
    std::string mRegionId;
    AudioEngine* mEngine{nullptr};
    std::string mTempoPolicy;
    std::string mResultMessage;
    
    bool mChangedTempo{false};
    double mOldBpm{120.0};
    double mAdoptedBpm{120.0};
    bool mChangedTimeSig{false};
    int mOldNumerator{4};
    int mOldDenominator{4};
    int mAdoptedNum{4};
    int mAdoptedDen{4};

    bool mWasClamped{false};
    int mNumTempoChanges{0};
    double mFirstBpm{120.0};
    double mLastBpm{120.0};

    std::vector<std::string> mAddedTrackIds;
    std::vector<std::pair<std::string, std::string>> mAddedRegionIds;
    // Redo cache (defect D7): exact tracks/regions from the first execute.
    std::vector<Track> mCachedCreatedTracks;
    std::vector<std::pair<std::string, Region>> mCachedTargetRegions;
    bool mHasCached{false};
};

class RenameRegionCommand : public DescriptiveCommand {
public:
    RenameRegionCommand(std::string id, std::string newName) 
        : mId(id), mNewName(newName) {}
        
    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mId);
        if (region) {
            mOldName = region->name;
            region->name = mNewName;
            return true;
        }
        mErrorMsg = "Region with ID '" + mId + "' does not exist.";
        return false;
    }
    
    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mId);
        if (region) {
            region->name = mOldName;
            return true;
        }
        return false;
    }
    
    std::string getName() const override { return "Rename Region"; }
    bool affectsMidiNotes() const override { return false; }

private:
    std::string mId;
    std::string mNewName;
    std::string mOldName;
};

struct NoteSearchResult {
    Track* track{nullptr};
    Region* region{nullptr};
    MidiNote* note{nullptr};
};

inline NoteSearchResult findNote(ProjectState& project, const std::string& noteId) {
    for (auto& track : project.tracks) {
        for (auto& region : track.regions) {
            if (region.type == RegionType::Midi) {
                for (auto& note : region.midiNotes) {
                    if (note.id == noteId) {
                        return NoteSearchResult{ &track, &region, &note };
                    }
                }
            }
        }
    }
    return NoteSearchResult{ nullptr, nullptr, nullptr };
}


inline void syncEngineMidiNotes(const ProjectState& project, AudioEngine& engine) {
    std::vector<EngineMidiNote> engineNotes;
    std::vector<EngineMidiControllerEvent> engineControllers;
    for (const auto& track : project.tracks) {
        if (track.type == TrackType::Midi || track.type == TrackType::Drummer) {
            for (const auto& region : track.regions) {
                if (region.type == RegionType::Midi) {
                    double loopLen = (region.loopLengthBeats > 0.0) ? region.loopLengthBeats : region.lengthBeats;
                    if (!region.loopEnabled || loopLen <= 0.0) {
                        for (const auto& note : region.midiNotes) {
                            if (note.startBeat >= 0.0 && note.startBeat < region.lengthBeats) {
                                double end = std::min(region.lengthBeats, note.startBeat + note.lengthBeats);
                                engineNotes.push_back({note.pitch, region.startBeat + note.startBeat,
                                                     region.startBeat + end, note.velocity, track.id, note.pitchOffsetCents});
                            }
                        }
                        for (const auto& evt : region.controllerEvents) {
                            if (evt.beat >= 0.0 && evt.beat <= region.lengthBeats) {
                                engineControllers.push_back({region.startBeat + evt.beat, evt.type, evt.num, evt.value, track.id});
                            }
                        }
                    } else {
                        // Region loop is enabled: repeat notes and controller events across region.lengthBeats
                        for (double offset = 0.0; offset < region.lengthBeats - 1e-4; offset += loopLen) {
                            for (const auto& note : region.midiNotes) {
                                double noteStartInRegion = offset + note.startBeat;
                                if (noteStartInRegion >= 0.0 && noteStartInRegion < region.lengthBeats) {
                                    double endInRegion = std::min(region.lengthBeats, noteStartInRegion + note.lengthBeats);
                                    if (endInRegion > noteStartInRegion) {
                                        engineNotes.push_back({note.pitch, region.startBeat + noteStartInRegion,
                                                             region.startBeat + endInRegion, note.velocity, track.id, note.pitchOffsetCents});
                                    }
                                }
                            }
                            for (const auto& evt : region.controllerEvents) {
                                double evtBeatInRegion = offset + evt.beat;
                                if (evtBeatInRegion >= 0.0 && evtBeatInRegion <= region.lengthBeats) {
                                    engineControllers.push_back({region.startBeat + evtBeatInRegion, evt.type, evt.num, evt.value, track.id});
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    engine.updateMidiNotes(engineNotes, engineControllers);
}

class CommitRecordingCommand : public DescriptiveCommand {
public:
    CommitRecordingCommand(const std::vector<RecordedMidiNote>& midiNotes,
                           const std::vector<AudioEngine::RecordedAudioFile>& audioFiles,
                           AudioEngine* engine = nullptr)
        : mMidiNotes(midiNotes), mAudioFiles(audioFiles), mEngine(engine) {}
        
    bool execute(ProjectState& project) override {
        if (mHasExecuted) {
            // Redo: restore saved notes and regions
            for (const auto& created : mCreatedMidiRegions) {
                Track* track = findTrack(project, created.trackId);
                if (track) {
                    track->regions.push_back(created.region);
                }
            }
            for (const auto& added : mAddedMidiNotes) {
                Track* track = findTrack(project, added.trackId);
                if (track) {
                    for (auto& r : track->regions) {
                        if (r.id == added.regionId) {
                            r.midiNotes.push_back(added.note);
                        }
                    }
                }
            }
            for (const auto& mod : mModifiedMidiRegions) {
                Track* track = findTrack(project, mod.trackId);
                if (track) {
                    for (auto& r : track->regions) {
                        if (r.id == mod.regionId) {
                            r.startBeat = mod.newStartBeat;
                            r.lengthBeats = mod.newLength;
                        }
                    }
                }
            }
            for (const auto& added : mRedoAudioRegions) {
                Track* track = findTrack(project, added.trackId);
                if (track) {
                    track->regions.push_back(added.region);
                }
            }
            if (mEngine) {
                syncEngineMidiNotes(project, *mEngine);
                if (!syncEngineTracks(project, *mEngine, &mErrorMsg)) {
                    revertState(project);
                    return false;
                }
            }
            return true;
        }

        mAddedMidiNotes.clear();
        mCreatedMidiRegions.clear();
        mModifiedMidiRegions.clear();
        mAddedAudioRegions.clear();
        mRedoAudioRegions.clear();
        
        // 1. Process MIDI notes
        std::map<std::string, std::map<int, std::vector<RecordedMidiNote>>> notesByTrackAndPass;
        for (const auto& rn : mMidiNotes) {
            if (project.punchEnabled && (rn.startBeat < project.punchInBeat || rn.startBeat >= project.punchOutBeat)) {
                continue;
            }
            notesByTrackAndPass[rn.trackId][rn.passIndex].push_back(rn);
        }

        for (auto& [trackId, passMap] : notesByTrackAndPass) {
            Track* track = findTrack(project, trackId);
            if (!track || (track->type != TrackType::Midi && track->type != TrackType::Drummer)) continue;

            Region* targetRegion = nullptr;
            if (project.loopActive) {
                for (auto& r : track->regions) {
                    if (r.type == RegionType::Midi && std::abs(r.startBeat - project.loopStart) < 1.0) {
                        targetRegion = &r;
                        break;
                    }
                }
            }

            for (auto& [passIdx, passNotes] : passMap) {
                if (passNotes.empty()) continue;

                if (!targetRegion) {
                    double firstStart = passNotes[0].startBeat;
                    double firstLen = passNotes[0].lengthBeats;
                    std::string rgnId = "rgn_" + std::to_string(project.nextRegionId++);
                    Region newRgn{ rgnId, RegionType::Midi, "Recorded Clip", firstStart, firstLen, "", {} };
                    newRgn.loopOriginalBpm = project.bpm;

                    Take initialTake;
                    initialTake.takeId = rgnId + "_take_1";
                    initialTake.label = "Pass 1";
                    initialTake.source = TakeSource::Recorded;
                    initialTake.createdAtMs = juce::Time::currentTimeMillis();
                    newRgn.takes.push_back(initialTake);
                    newRgn.activeTakeId = initialTake.takeId;

                    track->regions.push_back(newRgn);
                    targetRegion = &track->regions.back();
                    mCreatedMidiRegions.push_back({ track->id, rgnId, newRgn });
                } else if (targetRegion->loopOriginalBpm == 0.0) {
                    targetRegion->loopOriginalBpm = project.bpm;
                }

                Take* activeTake = nullptr;
                if (project.loopActive && passIdx > 0) {
                    Take newTake;
                    int takeNum = static_cast<int>(targetRegion->takes.size()) + 1;
                    newTake.takeId = targetRegion->id + "_take_" + std::to_string(takeNum);
                    newTake.label = "Pass " + std::to_string(takeNum);
                    newTake.source = TakeSource::Recorded;
                    newTake.createdAtMs = juce::Time::currentTimeMillis();

                    std::string prevActive = targetRegion->activeTakeId;
                    targetRegion->takes.push_back(newTake);
                    activeTake = &targetRegion->takes.back();
                    targetRegion->activeTakeId = activeTake->takeId;

                    mAppendedTakes.push_back({ track->id, targetRegion->id, activeTake->takeId, prevActive, "" });
                } else if (!targetRegion->takes.empty()) {
                    activeTake = &targetRegion->takes.back();
                }

                double oldStartBeat = targetRegion->startBeat;
                double oldLength = targetRegion->lengthBeats;

                for (const auto& rn : passNotes) {
                    double relStart = rn.startBeat - targetRegion->startBeat;
                    if (relStart < 0.0) {
                        targetRegion->startBeat += relStart;
                        targetRegion->lengthBeats -= relStart;
                        relStart = 0.0;
                    }
                    double noteEndRel = relStart + rn.lengthBeats;
                    if (noteEndRel > targetRegion->lengthBeats) {
                        targetRegion->lengthBeats = noteEndRel;
                    }

                    std::string noteId = "n_" + std::to_string(project.nextNoteId++);
                    MidiNote note{ noteId, rn.pitch, relStart, rn.lengthBeats, rn.velocity };
                    if (activeTake != nullptr) {
                        activeTake->midiNotes.push_back(note);
                    }
                    if (passIdx == 0) {
                        targetRegion->midiNotes.push_back(note);
                    }
                    mAddedMidiNotes.push_back({ track->id, targetRegion->id, noteId, note });
                }

                if (targetRegion->startBeat != oldStartBeat || targetRegion->lengthBeats != oldLength) {
                    mModifiedMidiRegions.push_back({ track->id, targetRegion->id, oldStartBeat, oldLength, targetRegion->startBeat, targetRegion->lengthBeats });
                }
            }
        }

        // Update stored created-region snapshots with their final parameters
        for (auto& created : mCreatedMidiRegions) {
            Track* track = findTrack(project, created.trackId);
            if (track) {
                for (const auto& r : track->regions) {
                    if (r.id == created.regionId) {
                        created.region.startBeat = r.startBeat;
                        created.region.lengthBeats = r.lengthBeats;
                        break;
                    }
                }
            }
        }

        // 2. Process Audio files
        std::map<std::string, std::vector<AudioEngine::RecordedAudioFile>> audioFilesByTrack;
        for (const auto& recFile : mAudioFiles) {
            audioFilesByTrack[recFile.trackId].push_back(recFile);
        }

        for (auto& [trackId, recFiles] : audioFilesByTrack) {
            Track* track = findTrack(project, trackId);
            if (!track) continue;

            Region* targetRegion = nullptr;
            if (project.loopActive) {
                double cycleStart = recFiles.empty() ? 0.0 : recFiles[0].startBeat;
                for (auto& r : track->regions) {
                    if (r.type == RegionType::Audio && std::abs(r.startBeat - cycleStart) < 1.0) {
                        targetRegion = &r;
                        break;
                    }
                }
            }

            for (size_t p = 0; p < recFiles.size(); ++p) {
                const auto& recFile = recFiles[p];
                double latencyBeats = 0.0;
                double startBeat = recFile.startBeat;
                double durationBeats = 0.5;
                if (mEngine) {
                    double deviceLatencySec = static_cast<double>(mEngine->getInputLatency() + mEngine->getOutputLatency()) / mEngine->getSampleRate();
                    double totalLatencySec = deviceLatencySec + mEngine->getManualLatencyOffsetMs() / 1000.0;
                    TimeConverter tc(mEngine->getSampleRate(), project.bpm);
                    latencyBeats = tc.secondsToBeats(totalLatencySec);
                    startBeat -= latencyBeats;
                    durationBeats = tc.secondsToBeats(recFile.durationSeconds);
                    if (durationBeats <= 0.0) durationBeats = 0.5;
                }
                if (startBeat < 0.0) startBeat = 0.0;

                if (!targetRegion) {
                    std::string regId = "rgn_" + std::to_string(project.nextRegionId++);
                    juce::File file(recFile.filePath);
                    std::string regName = file.getFileNameWithoutExtension().toStdString();
                    Region newReg{ regId, RegionType::Audio, regName, startBeat, durationBeats, recFile.filePath, {} };
                    newReg.loopOriginalBpm = project.bpm;

                    Take initialTake;
                    initialTake.takeId = regId + "_take_1";
                    initialTake.label = "Take 1";
                    initialTake.source = TakeSource::Recorded;
                    initialTake.createdAtMs = juce::Time::currentTimeMillis();
                    initialTake.fileReference = recFile.filePath;
                    newReg.takes.push_back(initialTake);
                    newReg.activeTakeId = initialTake.takeId;

                    track->regions.push_back(newReg);
                    targetRegion = &track->regions.back();
                    mAddedAudioRegions.push_back({ recFile.trackId, regId });
                    mRedoAudioRegions.push_back({ recFile.trackId, newReg });
                } else if (project.loopActive && (p > 0 || !targetRegion->takes.empty())) {
                    Take newTake;
                    int takeNum = static_cast<int>(targetRegion->takes.size()) + 1;
                    newTake.takeId = targetRegion->id + "_take_" + std::to_string(takeNum);
                    newTake.label = "Pass " + std::to_string(takeNum);
                    newTake.source = TakeSource::Recorded;
                    newTake.createdAtMs = juce::Time::currentTimeMillis();
                    newTake.fileReference = recFile.filePath;

                    std::string prevActive = targetRegion->activeTakeId;
                    std::string prevFileRef = targetRegion->fileReference;
                    targetRegion->takes.push_back(newTake);
                    targetRegion->activeTakeId = newTake.takeId;
                    targetRegion->fileReference = recFile.filePath;

                    mAppendedTakes.push_back({ recFile.trackId, targetRegion->id, newTake.takeId, prevActive, prevFileRef });
                }
            }
        }
        
        if (mEngine) {
            syncEngineMidiNotes(project, *mEngine);
            if (!syncEngineTracks(project, *mEngine, &mErrorMsg)) {
                revertState(project);
                return false;
            }
        }
        mHasExecuted = true;
        return true;
    }
    
    bool undo(ProjectState& project) override {
        revertState(project);
        if (mEngine) {
            syncEngineMidiNotes(project, *mEngine);
            if (!syncEngineTracks(project, *mEngine)) {
                juce::Logger::writeToLog("Undo sync failed in CommitRecordingCommand");
            }
        }
        return true;
    }
    
    std::string getName() const override { return "Record"; }
    
private:
    void revertState(ProjectState& project) {
        // Undo appended takes
        for (const auto& app : mAppendedTakes) {
            Track* track = findTrack(project, app.trackId);
            if (!track) continue;
            for (auto& r : track->regions) {
                if (r.id == app.regionId) {
                    auto it = std::find_if(r.takes.begin(), r.takes.end(),
                        [&app](const Take& t) { return t.takeId == app.takeId; });
                    if (it != r.takes.end()) {
                        r.takes.erase(it);
                    }
                    r.activeTakeId = app.prevActiveTakeId;
                    r.fileReference = app.prevFileReference;
                    break;
                }
            }
        }

        // Undo MIDI notes
        for (const auto& added : mAddedMidiNotes) {
            Track* track = findTrack(project, added.trackId);
            if (!track) continue;
            for (auto& r : track->regions) {
                if (r.id == added.regionId) {
                    auto it = std::find_if(r.midiNotes.begin(), r.midiNotes.end(),
                        [&added](const MidiNote& n) { return n.id == added.noteId; });
                    if (it != r.midiNotes.end()) {
                        r.midiNotes.erase(it);
                    }
                    break;
                }
            }
        }
        
        for (const auto& mod : mModifiedMidiRegions) {
            Track* track = findTrack(project, mod.trackId);
            if (!track) continue;
            for (auto& r : track->regions) {
                if (r.id == mod.regionId) {
                    r.startBeat = mod.oldStartBeat;
                    r.lengthBeats = mod.oldLength;
                    break;
                }
            }
        }
        
        for (const auto& created : mCreatedMidiRegions) {
            Track* track = findTrack(project, created.trackId);
            if (!track) continue;
            auto it = std::find_if(track->regions.begin(), track->regions.end(),
                [&created](const Region& r) { return r.id == created.regionId; });
            if (it != track->regions.end()) {
                track->regions.erase(it);
            }
        }
        
        // Undo audio regions
        for (const auto& added : mAddedAudioRegions) {
            Track* track = findTrack(project, added.trackId);
            if (!track) continue;
            auto it = std::find_if(track->regions.begin(), track->regions.end(),
                [&added](const Region& r) { return r.id == added.regionId; });
            if (it != track->regions.end()) {
                track->regions.erase(it);
            }
        }
    }

    struct AppendedTakeInfo {
        std::string trackId;
        std::string regionId;
        std::string takeId;
        std::string prevActiveTakeId;
        std::string prevFileReference;
    };
    std::vector<AppendedTakeInfo> mAppendedTakes;

    struct AddedNoteInfo {
        std::string trackId;
        std::string regionId;
        std::string noteId;
        MidiNote note;
    };
    struct CreatedMidiRegionInfo {
        std::string trackId;
        std::string regionId;
        Region region;
    };
    struct ModifiedMidiRegionInfo {
        std::string trackId;
        std::string regionId;
        double oldStartBeat;
        double oldLength;
        double newStartBeat;
        double newLength;
    };
    struct AddedAudioRegionInfo {
        std::string trackId;
        std::string regionId;
    };
    struct RedoAudioRegionInfo {
        std::string trackId;
        Region region;
    };
    
    std::vector<RecordedMidiNote> mMidiNotes;
    std::vector<AudioEngine::RecordedAudioFile> mAudioFiles;
    AudioEngine* mEngine;
    bool mHasExecuted{false};
    
    std::vector<AddedNoteInfo> mAddedMidiNotes;
    std::vector<CreatedMidiRegionInfo> mCreatedMidiRegions;
    std::vector<ModifiedMidiRegionInfo> mModifiedMidiRegions;
    std::vector<AddedAudioRegionInfo> mAddedAudioRegions;
    std::vector<RedoAudioRegionInfo> mRedoAudioRegions;
};

class SetPunchBoundsCommand : public DescriptiveCommand {
public:
    SetPunchBoundsCommand(double punchInBeat, double punchOutBeat)
        : mPunchIn(punchInBeat), mPunchOut(punchOutBeat) {}

    bool execute(ProjectState& project) override {
        mOldPunchIn = project.punchInBeat;
        mOldPunchOut = project.punchOutBeat;
        project.punchInBeat = mPunchIn;
        project.punchOutBeat = mPunchOut;
        return true;
    }

    bool undo(ProjectState& project) override {
        project.punchInBeat = mOldPunchIn;
        project.punchOutBeat = mOldPunchOut;
        return true;
    }

    std::string getName() const override { return "Set Punch Bounds"; }

private:
    double mPunchIn;
    double mPunchOut;
    double mOldPunchIn{0.0};
    double mOldPunchOut{4.0};
};

class TogglePunchCommand : public DescriptiveCommand {
public:
    TogglePunchCommand(bool enabled) : mEnabled(enabled) {}

    bool execute(ProjectState& project) override {
        mOldEnabled = project.punchEnabled;
        project.punchEnabled = mEnabled;
        return true;
    }

    bool undo(ProjectState& project) override {
        project.punchEnabled = mOldEnabled;
        return true;
    }

    std::string getName() const override { return "Toggle Punch In/Out"; }

private:
    bool mEnabled;
    bool mOldEnabled{false};
};

class SetRegionFadesCommand : public DescriptiveCommand {
public:
    SetRegionFadesCommand(std::string trackId, std::string regionId, double fadeInBeats, double fadeOutBeats)
        : mTrackId(trackId), mRegionId(regionId), mNewFadeIn(fadeInBeats), mNewFadeOut(fadeOutBeats) {}

    bool execute(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) return false;
        for (auto& r : track->regions) {
            if (r.id == mRegionId) {
                mOldFadeIn = r.fadeInBeats;
                mOldFadeOut = r.fadeOutBeats;
                r.fadeInBeats = mNewFadeIn;
                r.fadeOutBeats = mNewFadeOut;
                return true;
            }
        }
        return false;
    }

    bool undo(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) return false;
        for (auto& r : track->regions) {
            if (r.id == mRegionId) {
                r.fadeInBeats = mOldFadeIn;
                r.fadeOutBeats = mOldFadeOut;
                return true;
            }
        }
        return false;
    }

    std::string getName() const override { return "Set Region Fades"; }

private:
    std::string mTrackId;
    std::string mRegionId;
    double mNewFadeIn;
    double mNewFadeOut;
    double mOldFadeIn{0.0};
    double mOldFadeOut{0.0};
};

class JoinRegionsCommand : public DescriptiveCommand {
public:
    JoinRegionsCommand(std::string trackId, std::string regionId1, std::string regionId2)
        : mTrackId(trackId), mRegionId1(regionId1), mRegionId2(regionId2) {}

    bool execute(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) return false;

        auto it1 = std::find_if(track->regions.begin(), track->regions.end(), [&](const Region& r){ return r.id == mRegionId1; });
        auto it2 = std::find_if(track->regions.begin(), track->regions.end(), [&](const Region& r){ return r.id == mRegionId2; });
        if (it1 == track->regions.end() || it2 == track->regions.end()) return false;

        if (it1->type == RegionType::Audio || it2->type == RegionType::Audio) {
            mErrorMsg = "Audio region join is not supported yet; cannot join audio regions";
            return false;
        }

        mSavedRegion1 = *it1;
        mSavedRegion2 = *it2;

        double minStart = std::min(it1->startBeat, it2->startBeat);
        double maxEnd = std::max(it1->startBeat + it1->lengthBeats, it2->startBeat + it2->lengthBeats);

        double r1RelOffset = it1->startBeat - minStart;
        double r2RelOffset = it2->startBeat - minStart;

        std::vector<MidiNote> mergedNotes;
        for (auto n : it1->midiNotes) {
            n.startBeat += r1RelOffset;
            mergedNotes.push_back(n);
        }
        for (auto n : it2->midiNotes) {
            n.startBeat += r2RelOffset;
            mergedNotes.push_back(n);
        }

        it1->startBeat = minStart;
        it1->lengthBeats = maxEnd - minStart;
        it1->midiNotes = mergedNotes;
        it1->name = "Joined Region";

        track->regions.erase(it2);
        return true;
    }

    bool undo(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) return false;
        auto it1 = std::find_if(track->regions.begin(), track->regions.end(), [&](const Region& r){ return r.id == mRegionId1; });
        if (it1 == track->regions.end()) return false;

        *it1 = mSavedRegion1;
        track->regions.push_back(mSavedRegion2);
        return true;
    }

    std::string getName() const override { return "Join Regions"; }

private:
    std::string mTrackId;
    std::string mRegionId1;
    std::string mRegionId2;
    Region mSavedRegion1;
    Region mSavedRegion2;
};

struct RegionClipboardEntry {
    Region region;
    std::string sourceTrackId;
};

class ClipboardManager {
public:
    static ClipboardManager& getInstance() {
        static ClipboardManager instance;
        return instance;
    }

    void copyRegions(const std::vector<RegionClipboardEntry>& entries) {
        mRegionClipboard = entries;
    }

    const std::vector<RegionClipboardEntry>& getRegionClipboard() const {
        return mRegionClipboard;
    }

    void copyNotes(const std::vector<MidiNote>& notes) {
        mNoteClipboard = notes;
    }

    const std::vector<MidiNote>& getNoteClipboard() const {
        return mNoteClipboard;
    }

    bool hasRegions() const { return !mRegionClipboard.empty(); }
    bool hasNotes() const { return !mNoteClipboard.empty(); }

private:
    std::vector<RegionClipboardEntry> mRegionClipboard;
    std::vector<MidiNote> mNoteClipboard;
};

class CopyRegionsCommand : public DescriptiveCommand {
public:
    CopyRegionsCommand(std::string trackId, std::vector<std::string> regionIds)
        : mTrackId(trackId), mRegionIds(regionIds) {}

    bool execute(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) return false;

        std::vector<RegionClipboardEntry> entries;
        for (const auto& rId : mRegionIds) {
            for (const auto& r : track->regions) {
                if (r.id == rId) {
                    entries.push_back({ r, mTrackId });
                    break;
                }
            }
        }
        ClipboardManager::getInstance().copyRegions(entries);
        return true;
    }

    bool undo(ProjectState&) override { return true; }
    std::string getName() const override { return "Copy Regions"; }

private:
    std::string mTrackId;
    std::vector<std::string> mRegionIds;
};

class PasteRegionsCommand : public DescriptiveCommand {
public:
    PasteRegionsCommand(std::string targetTrackId, double pasteBeat)
        : mTargetTrackId(targetTrackId), mPasteBeat(pasteBeat) {}

    bool execute(ProjectState& project) override {
        Track* track = findTrack(project, mTargetTrackId);
        if (!track) return false;

        const auto& clip = ClipboardManager::getInstance().getRegionClipboard();
        if (clip.empty()) return false;

        mPastedRegionIds.clear();
        double minStart = clip[0].region.startBeat;
        for (const auto& entry : clip) {
            if (entry.region.startBeat < minStart) minStart = entry.region.startBeat;
        }

        for (const auto& entry : clip) {
            Region newRgn = entry.region;
            std::string newId = "rgn_" + std::to_string(project.nextRegionId++);
            newRgn.id = newId;
            double offset = entry.region.startBeat - minStart;
            newRgn.startBeat = mPasteBeat + offset;

            track->regions.push_back(newRgn);
            mPastedRegionIds.push_back(newId);
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        Track* track = findTrack(project, mTargetTrackId);
        if (!track) return false;

        for (const auto& pastedId : mPastedRegionIds) {
            auto it = std::find_if(track->regions.begin(), track->regions.end(), [&](const Region& r){ return r.id == pastedId; });
            if (it != track->regions.end()) {
                track->regions.erase(it);
            }
        }
        return true;
    }

    std::string getName() const override { return "Paste Regions"; }

private:
    std::string mTargetTrackId;
    double mPasteBeat;
    std::vector<std::string> mPastedRegionIds;
};

class ReorderTrackCommand : public DescriptiveCommand {
public:
    ReorderTrackCommand(int fromIndex, int toIndex)
        : mFromIndex(fromIndex), mToIndex(toIndex) {}

    bool execute(ProjectState& project) override {
        if (mFromIndex < 0 || mFromIndex >= static_cast<int>(project.tracks.size())) return false;
        if (mToIndex < 0 || mToIndex >= static_cast<int>(project.tracks.size())) return false;
        if (mFromIndex == mToIndex) return true;

        auto track = project.tracks[mFromIndex];
        project.tracks.erase(project.tracks.begin() + mFromIndex);
        project.tracks.insert(project.tracks.begin() + mToIndex, track);
        return true;
    }

    bool undo(ProjectState& project) override {
        if (mFromIndex == mToIndex) return true;
        if (mToIndex < 0 || mToIndex >= static_cast<int>(project.tracks.size())) return false;

        auto track = project.tracks[mToIndex];
        project.tracks.erase(project.tracks.begin() + mToIndex);
        project.tracks.insert(project.tracks.begin() + mFromIndex, track);
        return true;
    }

    std::string getName() const override { return "Reorder Track"; }

private:
    int mFromIndex;
    int mToIndex;
};

inline juce::File resolveAssetFile(const ProjectState& project, const std::string& relativePath) {
    juce::File file(relativePath);
    if (juce::File::isAbsolutePath(relativePath)) return file;
    if (!project.projectFilePath.empty()) {
        juce::File projDir = juce::File(project.projectFilePath).getParentDirectory();
        juce::File resolved = projDir.getChildFile(relativePath);
        if (resolved.exists()) return resolved;
    }
    juce::File execDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
    juce::File resolved = execDir.getChildFile(relativePath);
    if (resolved.exists()) return resolved;
    return juce::File::getCurrentWorkingDirectory().getChildFile(relativePath);
}

inline void syncSingleTrack(const ProjectState& project, const Track& track, AudioEngine& engine, std::vector<AudioEngine::EngineTrackInfo>& engineTracks, std::vector<AudioEngine::EngineAudioRegion>& engineRegions) {
    int meterIdx = const_cast<AudioEngine&>(engine).getOrCreateMeterIndex(track.id);
    int resolvedChannel = track.inputChannel;
    if (track.type != TrackType::Midi && !track.inputDeviceId.empty()) {
        auto currentDevices = juce::MidiInput::getAvailableDevices();
        int foundIdx = -2;
        for (int i = 0; i < currentDevices.size(); ++i) {
            if (currentDevices[i].identifier.toStdString() == track.inputDeviceId) {
                foundIdx = i; break;
            }
        }
        resolvedChannel = foundIdx;
    }
    std::string resolvedSfzPath = "";
    if (!track.sfzPath.empty()) {
        resolvedSfzPath = resolveAssetFile(project, track.sfzPath).getFullPathName().toStdString();
    }
    std::vector<AudioEngine::EngineAuxSend> engineSends;
    for (const auto& s : track.sends) {
        engineSends.push_back({ s.targetTrackId, s.sendLevelDb, s.isPreFader, s.isBypassed });
    }
    engineTracks.push_back({
        track.id, track.type, track.isArmed, track.isMuted, track.isSoloed,
        track.volumeDb, track.pan, meterIdx, track.inserts,
        track.synthAttack, track.synthDecay, track.synthSustain, track.synthRelease, track.synthWaveShape,
        track.automationLanes, resolvedChannel, resolvedSfzPath,
        track.outputTrackId, engineSends, track.vcaGroup
    });
    if (track.type == TrackType::Audio) {
        for (const auto& r : track.regions) {
            if (r.type == RegionType::Audio) {
                engineRegions.push_back({
                    r.id, track.id, r.fileReference, r.startBeat, r.lengthBeats, r.clipStartBeat, r.loopOriginalBpm,
                    r.gain, r.fadeInBeats, r.fadeOutBeats, r.loopEnabled, r.loopLengthBeats, r.loopBpmPolicy
                });
            }
        }
    }
}

inline bool syncEngineTracks(const ProjectState& project, AudioEngine& engine, std::string* outError) {
    std::vector<AudioEngine::EngineTrackInfo> engineTracks;
    std::vector<AudioEngine::EngineAudioRegion> engineRegions;
    for (const auto& track : project.tracks) {
        int meterIdx = const_cast<AudioEngine&>(engine).getOrCreateMeterIndex(track.id);
        if (meterIdx < 0) {
            if (outError) *outError = "Track limit reached (maximum " + std::to_string(AudioEngine::kMaxTracks) + " tracks).";
            return false;
        }
        syncSingleTrack(project, track, engine, engineTracks, engineRegions);
    }
    std::vector<AudioEngine::EngineVcaGroup> engineVcas;
    for (const auto& vca : project.vcaGroups) {
        engineVcas.push_back({ vca.id, vca.name, vca.volumeDb, vca.isMuted, vca.isSoloed });
    }
    std::string syncErr;
    if (!engine.updateTracks(engineTracks, engineVcas, &syncErr)) {
        if (outError) *outError = syncErr;
        return false;
    }
    engine.updateAudioRegions(engineRegions);
    engine.setTimeSignature(project.timeSignatureNumerator, project.timeSignatureDenominator);
    bool success = engine.syncHostedPlugins(engineTracks);
    if (!success && outError) {
        *outError = "Failed to sync insert effect: action queue is full.";
    }
    return success;
}

// ==========================================
// 2.8 REGION EDITING COMMANDS
// ==========================================

class MoveRegionCommand : public DescriptiveCommand {
public:
    MoveRegionCommand(std::string regionId, std::string newTrackId, double newStartBeat)
        : mRegionId(regionId), mNewTrackId(newTrackId), mNewStartBeat(newStartBeat) {}

    bool execute(ProjectState& project) override {
        auto [oldTrack, region] = findRegion(project, mRegionId);
        if (!region) {
            mErrorMsg = "Region with ID '" + mRegionId + "' does not exist. Available region IDs: " + getRegionIdsList(project) + ".";
            return false;
        }
        mOldTrackId = oldTrack->id;
        mOldStartBeat = region->startBeat;
        Track* newTrack = findTrack(project, mNewTrackId);
        if (!newTrack) {
            mErrorMsg = "Destination track with ID '" + mNewTrackId + "' does not exist. Available track IDs: " + getTrackIdsList(project) + ".";
            return false;
        }
        if (newTrack->type != oldTrack->type) {
            mErrorMsg = "Destination track with ID '" + mNewTrackId + "' type mismatch (expected same type as source track).";
            return false;
        }
        region->startBeat = mNewStartBeat;
        if (oldTrack != newTrack) {
            Region temp = *region;
            oldTrack->regions.erase(std::find_if(oldTrack->regions.begin(), oldTrack->regions.end(),
                [this](const Region& r) { return r.id == mRegionId; }));
            newTrack->regions.push_back(temp);
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        auto [currTrack, region] = findRegion(project, mRegionId);
        if (!region) return false;
        region->startBeat = mOldStartBeat;
        Track* oldTrack = findTrack(project, mOldTrackId);
        if (currTrack != oldTrack) {
            Region temp = *region;
            currTrack->regions.erase(std::find_if(currTrack->regions.begin(), currTrack->regions.end(),
                [this](const Region& r) { return r.id == mRegionId; }));
            oldTrack->regions.push_back(temp);
        }
        return true;
    }

    std::string getName() const override { return "Move Region"; }

private:
    std::string mRegionId, mNewTrackId, mOldTrackId;
    double mNewStartBeat{0.0}, mOldStartBeat{0.0};
};

class DeleteRegionCommand : public DescriptiveCommand {
public:
    DeleteRegionCommand(std::string regionId) : mRegionId(regionId) {}

    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) {
            mErrorMsg = "Region with ID '" + mRegionId + "' does not exist. Available region IDs: " + getRegionIdsList(project) + ".";
            return false;
        }
        mOldTrackId = track->id;
        mSavedRegion = *region;
        track->regions.erase(std::find_if(track->regions.begin(), track->regions.end(),
            [this](const Region& r) { return r.id == mRegionId; }));
        return true;
    }

    bool undo(ProjectState& project) override {
        Track* track = findTrack(project, mOldTrackId);
        if (!track) return false;
        track->regions.push_back(mSavedRegion);
        return true;
    }

    std::string getName() const override { return "Delete Region"; }

private:
    std::string mRegionId, mOldTrackId;
    Region mSavedRegion;
};

class SplitRegionCommand : public DescriptiveCommand {
public:
    SplitRegionCommand(std::string regionId, double atBeat, std::string newRegionId = "")
        : mRegionId(regionId), mAtBeat(atBeat), mNewRegionId(newRegionId) {}

    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) {
            mErrorMsg = "Region with ID '" + mRegionId + "' does not exist.";
            return false;
        }
        if (mAtBeat <= region->startBeat || mAtBeat >= region->startBeat + region->lengthBeats) {
            mErrorMsg = "Split position " + std::to_string(mAtBeat) + " is out of bounds.";
            return false;
        }
        mOldLength = region->lengthBeats;
        
        if (mNewRegionId.empty()) {
            mNewRegionId = "rgn_" + std::to_string(project.nextRegionId++);
        } else {
            updateNextRegionIdFromId(project, mNewRegionId);
        }
        
        if (region->type == RegionType::Midi) {
            mSavedNotes = region->midiNotes; // Pre-split notes cache
            mSavedControllerEvents = region->controllerEvents; // Pre-split controller events cache
        }
        
        Region secondPart = *region;
        secondPart.id = mNewRegionId;
        secondPart.startBeat = mAtBeat;
        secondPart.lengthBeats = (region->startBeat + region->lengthBeats) - mAtBeat;
        region->lengthBeats = mAtBeat - region->startBeat;
        double splitRel = mAtBeat - region->startBeat;
        if (region->type == RegionType::Midi) {
            secondPart.midiNotes.clear();
            std::vector<MidiNote> firstNotes;
            for (auto& n : region->midiNotes) {
                if (n.startBeat < splitRel) {
                    if (n.startBeat + n.lengthBeats > splitRel) n.lengthBeats = splitRel - n.startBeat;
                    firstNotes.push_back(n);
                } else {
                    MidiNote n2 = n;
                    n2.startBeat -= splitRel;
                    secondPart.midiNotes.push_back(n2);
                }
            }
            region->midiNotes = firstNotes;

            secondPart.controllerEvents.clear();
            std::vector<MidiControllerEvent> firstEvents;
            for (auto& e : region->controllerEvents) {
                if (e.beat < splitRel) {
                    firstEvents.push_back(e);
                } else {
                    MidiControllerEvent e2 = e;
                    e2.beat -= splitRel;
                    e2.id = "ctrl_" + std::to_string(project.nextNoteId++);
                    secondPart.controllerEvents.push_back(e2);
                }
            }
            region->controllerEvents = firstEvents;
        } else {
            secondPart.clipStartBeat = region->clipStartBeat + splitRel;
        }
        track->regions.push_back(secondPart);
        return true;
    }

    bool undo(ProjectState& project) override {
        auto [track1, reg1] = findRegion(project, mRegionId);
        auto [track2, reg2] = findRegion(project, mNewRegionId);
        if (!reg1 || !reg2 || track1 != track2) return false;
        reg1->lengthBeats = mOldLength;
        if (reg1->type == RegionType::Midi) {
            reg1->midiNotes = mSavedNotes; // Lossless notes restore
            reg1->controllerEvents = mSavedControllerEvents; // Lossless controller events restore
        }
        auto it = std::find_if(track1->regions.begin(), track1->regions.end(),
            [this](const Region& r) { return r.id == mNewRegionId; });
        if (it != track1->regions.end()) {
            track1->regions.erase(it);
        }
        return true;
    }

    std::string getName() const override { return "Split Region"; }
    std::string getCreatedId() const override { return mNewRegionId; }

private:
    std::string mRegionId, mNewRegionId;
    double mAtBeat{0.0}, mOldLength{0.0};
    std::vector<MidiNote> mSavedNotes;
    std::vector<MidiControllerEvent> mSavedControllerEvents;
};

class TrimRegionCommand : public DescriptiveCommand {
public:
    TrimRegionCommand(std::string regionId, double newStartBeat, double newEndBeat)
        : mRegionId(regionId), mNewStartBeat(newStartBeat), mNewEndBeat(newEndBeat) {}

    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) {
            mErrorMsg = "Region with ID '" + mRegionId + "' does not exist. Available region IDs: " + getRegionIdsList(project) + ".";
            return false;
        }
        if (mNewStartBeat >= mNewEndBeat) {
            mErrorMsg = "Trim bounds are invalid (start " + std::to_string(mNewStartBeat) + " must be less than end " + std::to_string(mNewEndBeat) + ").";
            return false;
        }
        mOldStartBeat = region->startBeat;
        mOldLength = region->lengthBeats;
        double shift = mNewStartBeat - region->startBeat;
        region->startBeat = mNewStartBeat;
        region->lengthBeats = mNewEndBeat - mNewStartBeat;
        if (region->type == RegionType::Midi) {
            for (auto& n : region->midiNotes) n.startBeat -= shift;
        } else {
            region->clipStartBeat += shift;
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) return false;
        double shift = mOldStartBeat - region->startBeat;
        region->startBeat = mOldStartBeat;
        region->lengthBeats = mOldLength;
        if (region->type == RegionType::Midi) {
            for (auto& n : region->midiNotes) n.startBeat -= shift;
        } else {
            region->clipStartBeat += shift;
        }
        return true;
    }

    std::string getName() const override { return "Trim Region"; }

private:
    std::string mRegionId;
    double mNewStartBeat{0.0}, mNewEndBeat{0.0};
    double mOldStartBeat{0.0}, mOldLength{0.0};
};

class DuplicateRegionCommand : public DescriptiveCommand {
public:
    DuplicateRegionCommand(std::string regionId, std::string newRegionId, double newStartBeat, std::string targetTrackId = "")
        : mRegionId(regionId), mNewRegionId(newRegionId), mNewStartBeat(newStartBeat), mTargetTrackId(targetTrackId) {}

    bool execute(ProjectState& project) override {
        auto [srcTrack, region] = findRegion(project, mRegionId);
        if (!region) {
            mErrorMsg = "Region with ID '" + mRegionId + "' does not exist.";
            return false;
        }
        Track* destTrack = mTargetTrackId.empty() ? srcTrack : findTrack(project, mTargetTrackId);
        if (!destTrack) {
            mErrorMsg = "Destination track not found.";
            return false;
        }
        if (mHasCached) {
            destTrack->regions.push_back(mCachedDup);
            return true;
        }
        Region dup = *region;
        mNewRegionId = mNewRegionId.empty() ? "rgn_" + std::to_string(project.nextRegionId++) : mNewRegionId;
        updateNextRegionIdFromId(project, mNewRegionId);
        dup.id = mNewRegionId;
        dup.startBeat = mNewStartBeat;
        for (auto& note : dup.midiNotes)
            note.id = "n_" + std::to_string(project.nextNoteId++);
        for (auto& evt : dup.controllerEvents)
            evt.id = "ctrl_" + std::to_string(project.nextNoteId++);
        mCachedDup = dup;
        mHasCached = true;
        destTrack->regions.push_back(dup);
        return true;
    }

    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mNewRegionId);
        if (!region) return false;
        track->regions.erase(std::find_if(track->regions.begin(), track->regions.end(),
            [this](const Region& r) { return r.id == mNewRegionId; }));
        return true;
    }

    std::string getName() const override { return "Duplicate Region"; }
    std::string getCreatedId() const override { return mNewRegionId; }

private:
    std::string mRegionId, mNewRegionId, mTargetTrackId;
    double mNewStartBeat{0.0};
    Region mCachedDup;
    bool mHasCached{false};
};

class PasteRegionCommand : public DescriptiveCommand {
public:
    PasteRegionCommand(std::string trackId, Region regionToPaste, double startBeat, std::string newRegionId = "")
        : mTrackId(trackId), mRegionState(regionToPaste), mStartBeat(startBeat), mNewRegionId(newRegionId) {}

    bool execute(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) {
            mErrorMsg = "Track with ID '" + mTrackId + "' does not exist.";
            return false;
        }
        if (mRegionState.type == RegionType::Audio && track->type != TrackType::Audio) {
            mErrorMsg = "Destination track type mismatch (cannot paste audio region onto non-audio track).";
            return false;
        }
        if (mRegionState.type == RegionType::Midi && track->type != TrackType::Midi && track->type != TrackType::Drummer) {
            mErrorMsg = "Destination track type mismatch (cannot paste MIDI region onto non-MIDI/Drummer track).";
            return false;
        }
        if (mHasCached) {
            track->regions.push_back(mCachedRegion);
            return true;
        }
        Region dup = mRegionState;
        mNewRegionId = mNewRegionId.empty() ? "rgn_" + std::to_string(project.nextRegionId++) : mNewRegionId;
        updateNextRegionIdFromId(project, mNewRegionId);
        dup.id = mNewRegionId;
        dup.startBeat = mStartBeat;
        for (auto& note : dup.midiNotes)
            note.id = "n_" + std::to_string(project.nextNoteId++);
        for (auto& evt : dup.controllerEvents)
            evt.id = "ctrl_" + std::to_string(project.nextNoteId++);
        mCachedRegion = dup;
        mHasCached = true;
        track->regions.push_back(dup);
        return true;
    }

    bool undo(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) return false;
        track->regions.erase(std::find_if(track->regions.begin(), track->regions.end(),
            [this](const Region& r) { return r.id == mNewRegionId; }));
        return true;
    }

    std::string getName() const override { return "Paste Region"; }
    std::string getCreatedId() const override { return mNewRegionId; }

private:
    std::string mTrackId;
    Region mRegionState;
    double mStartBeat{0.0};
    std::string mNewRegionId;
    Region mCachedRegion;
    bool mHasCached{false};
};

class SetRegionSingingPayloadCommand : public DescriptiveCommand {
public:
    SetRegionSingingPayloadCommand(std::string regionId, std::string payloadJson, std::string sourceMidiTrackId = "", std::string sourceMidiRegionId = "")
        : mRegionId(regionId), mPayloadJson(payloadJson), mSourceMidiTrackId(sourceMidiTrackId), mSourceMidiRegionId(sourceMidiRegionId) {}

    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) {
            mErrorMsg = "Region with ID '" + mRegionId + "' does not exist.";
            return false;
        }
        if (region->type != RegionType::Audio) {
            mErrorMsg = "Region with ID '" + mRegionId + "' is not an audio region.";
            return false;
        }
        mOldPayloadJson = region->singingRequestPayload;
        mOldSourceTrackId = region->sourceMidiTrackId;
        mOldSourceRegionId = region->sourceMidiRegionId;

        region->singingRequestPayload = mPayloadJson;
        region->isGenerated = true;
        if (!mSourceMidiTrackId.empty()) region->sourceMidiTrackId = mSourceMidiTrackId;
        if (!mSourceMidiRegionId.empty()) region->sourceMidiRegionId = mSourceMidiRegionId;
        return true;
    }

    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region || region->type != RegionType::Audio) return false;
        region->singingRequestPayload = mOldPayloadJson;
        region->sourceMidiTrackId = mOldSourceTrackId;
        region->sourceMidiRegionId = mOldSourceRegionId;
        return true;
    }

    std::string getName() const override { return "Set Region Singing Payload"; }

private:
    std::string mRegionId;
    std::string mPayloadJson;
    std::string mSourceMidiTrackId;
    std::string mSourceMidiRegionId;

    std::string mOldPayloadJson;
    std::string mOldSourceTrackId;
    std::string mOldSourceRegionId;
};

// ==========================================
// 2.9 MIDI NOTE COMMANDS
// ==========================================

class AddMidiNoteCommand : public DescriptiveCommand {
public:
    AddMidiNoteCommand(std::string regionId, MidiNote note)
        : mRegionId(regionId), mNote(note) {}
    
    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) {
            mErrorMsg = "Region with ID '" + mRegionId + "' does not exist. Available region IDs: " + getRegionIdsList(project) + ". Use the 'create_midi_region' tool to create one first.";
            return false;
        }
        if (region->type != RegionType::Midi) {
            mErrorMsg = "Region with ID '" + mRegionId + "' is not a MIDI region.";
            return false;
        }
        if (mNote.id.empty()) {
            mNote.id = "n_" + std::to_string(project.nextNoteId++);
        } else {
            for (const auto& n : region->midiNotes) {
                if (n.id == mNote.id) {
                    mErrorMsg = "MIDI note with ID '" + mNote.id + "' already exists in region '" + mRegionId + "'.";
                    return false;
                }
            }
            updateNextNoteIdFromId(project, mNote.id);
        }
        region->midiNotes.push_back(mNote);
        return true;
    }
    
    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region || region->type != RegionType::Midi) return false;
        auto it = std::find_if(region->midiNotes.begin(), region->midiNotes.end(),
            [this](const MidiNote& n) { return n.id == mNote.id; });
        if (it == region->midiNotes.end()) return false;
        region->midiNotes.erase(it);
        return true;
    }
    
    std::string getName() const override { return "Add MIDI Note"; }
    std::string getCreatedId() const override { return mNote.id; }
    
private:
    std::string mRegionId;
    MidiNote mNote;
};

class UpdateMidiNoteCommand : public DescriptiveCommand {
public:
    UpdateMidiNoteCommand(std::string noteId, int pitch, double startBeat, double lengthBeats, float velocity, double pitchOffsetCents = 0.0)
        : mNoteId(noteId), mNewPitch(pitch), mNewStartBeat(startBeat), mNewLengthBeats(lengthBeats), mNewVelocity(velocity), mNewPitchOffsetCents(pitchOffsetCents) {}
        
    bool execute(ProjectState& project) override {
        auto res = findNote(project, mNoteId);
        if (!res.note) {
            mErrorMsg = "MIDI note with ID '" + mNoteId + "' does not exist.";
            return false;
        }
        mOldPitch = res.note->pitch;
        mOldStartBeat = res.note->startBeat;
        mOldLengthBeats = res.note->lengthBeats;
        mOldVelocity = res.note->velocity;
        mOldPitchOffsetCents = res.note->pitchOffsetCents;
        
        res.note->pitch = mNewPitch;
        res.note->startBeat = mNewStartBeat;
        res.note->lengthBeats = mNewLengthBeats;
        res.note->velocity = mNewVelocity;
        res.note->pitchOffsetCents = mNewPitchOffsetCents;
        return true;
    }
    
    bool undo(ProjectState& project) override {
        auto res = findNote(project, mNoteId);
        if (!res.note) return false;
        res.note->pitch = mOldPitch;
        res.note->startBeat = mOldStartBeat;
        res.note->lengthBeats = mOldLengthBeats;
        res.note->velocity = mOldVelocity;
        res.note->pitchOffsetCents = mOldPitchOffsetCents;
        return true;
    }
    
    std::string getName() const override { return "Update MIDI Note"; }
    
private:
    std::string mNoteId;
    int mNewPitch;
    double mNewStartBeat;
    double mNewLengthBeats;
    float mNewVelocity;
    double mNewPitchOffsetCents;
    
    int mOldPitch{60};
    double mOldStartBeat{0.0};
    double mOldLengthBeats{1.0};
    float mOldVelocity{0.8f};
    double mOldPitchOffsetCents{0.0};
};

class BatchUpdateMidiNotesCommand : public Command {
public:
    struct NoteUpdate {
        std::string noteId;
        int newPitch;
        double newStartBeat;
        double newLengthBeats;
        float newVelocity;
        double newPitchOffsetCents{0.0};
        
        int oldPitch{60};
        double oldStartBeat{0.0};
        double oldLengthBeats{1.0};
        float oldVelocity{0.8f};
        double oldPitchOffsetCents{0.0};
    };
    
    explicit BatchUpdateMidiNotesCommand(std::vector<NoteUpdate> updates) : mUpdates(updates) {}
    
    bool execute(ProjectState& project) override {
        for (auto& upd : mUpdates) {
            auto res = findNote(project, upd.noteId);
            if (res.note) {
                upd.oldPitch = res.note->pitch;
                upd.oldStartBeat = res.note->startBeat;
                upd.oldLengthBeats = res.note->lengthBeats;
                upd.oldVelocity = res.note->velocity;
                upd.oldPitchOffsetCents = res.note->pitchOffsetCents;
                
                res.note->pitch = upd.newPitch;
                res.note->startBeat = upd.newStartBeat;
                res.note->lengthBeats = upd.newLengthBeats;
                res.note->velocity = upd.newVelocity;
                res.note->pitchOffsetCents = upd.newPitchOffsetCents;
            }
        }
        return true;
    }
    
    bool undo(ProjectState& project) override {
        for (const auto& upd : mUpdates) {
            auto res = findNote(project, upd.noteId);
            if (res.note) {
                res.note->pitch = upd.oldPitch;
                res.note->startBeat = upd.oldStartBeat;
                res.note->lengthBeats = upd.oldLengthBeats;
                res.note->velocity = upd.oldVelocity;
                res.note->pitchOffsetCents = upd.oldPitchOffsetCents;
            }
        }
        return true;
    }
    
    std::string getName() const override { return "Update MIDI Notes"; }
    
private:
    std::vector<NoteUpdate> mUpdates;
};

class SetNoteLyricCommand : public DescriptiveCommand {
public:
    SetNoteLyricCommand(std::string noteId, std::string lyric, bool isMelisma)
        : mNoteId(noteId), mNewLyric(lyric), mNewIsMelisma(isMelisma) {}
        
    bool execute(ProjectState& project) override {
        auto res = findNote(project, mNoteId);
        if (!res.note) {
            mErrorMsg = "MIDI note with ID '" + mNoteId + "' does not exist.";
            return false;
        }
        mOldLyric = res.note->lyric;
        mOldIsMelisma = res.note->isMelisma;
        
        res.note->lyric = mNewLyric;
        res.note->isMelisma = mNewIsMelisma;
        return true;
    }
    
    bool undo(ProjectState& project) override {
        auto res = findNote(project, mNoteId);
        if (!res.note) return false;
        res.note->lyric = mOldLyric;
        res.note->isMelisma = mOldIsMelisma;
        return true;
    }
    
    std::string getName() const override { return "Set Note Lyric"; }
    bool affectsTracks() const override { return false; }
    
private:
    std::string mNoteId;
    std::string mNewLyric;
    bool mNewIsMelisma;
    
    std::string mOldLyric;
    bool mOldIsMelisma{false};
};

class BatchSetLyricsCommand : public Command {
public:
    struct LyricUpdate {
        std::string noteId;
        std::string newLyric;
        bool newIsMelisma{false};
        
        std::string oldLyric;
        bool oldIsMelisma{false};
    };
    
    explicit BatchSetLyricsCommand(std::vector<LyricUpdate> updates) : mUpdates(updates) {}
    
    bool execute(ProjectState& project) override {
        // Pre-validation pass: ensure all notes exist (all-or-nothing check)
        for (const auto& upd : mUpdates) {
            auto res = findNote(project, upd.noteId);
            if (!res.note) {
                mErrorMsg = "MIDI note with ID '" + upd.noteId + "' does not exist. Batch update aborted.";
                return false;
            }
        }
        
        // Execution pass
        for (auto& upd : mUpdates) {
            auto res = findNote(project, upd.noteId);
            if (res.note) {
                upd.oldLyric = res.note->lyric;
                upd.oldIsMelisma = res.note->isMelisma;
                
                res.note->lyric = upd.newLyric;
                res.note->isMelisma = upd.newIsMelisma;
            }
        }
        return true;
    }
    
    bool undo(ProjectState& project) override {
        for (const auto& upd : mUpdates) {
            auto res = findNote(project, upd.noteId);
            if (res.note) {
                res.note->lyric = upd.oldLyric;
                res.note->isMelisma = upd.oldIsMelisma;
            }
        }
        return true;
    }
    
    std::string getName() const override { return "Batch Set Lyrics"; }
    bool affectsTracks() const override { return false; }
    std::string getErrorMessage() const override { return mErrorMsg; }
    
private:
    std::vector<LyricUpdate> mUpdates;
    std::string mErrorMsg;
};

class DistributeLyricsCommand : public Command {
public:
    DistributeLyricsCommand(std::string regionId, std::vector<std::string> syllables, bool allowPartial = false)
        : mRegionId(std::move(regionId)), mSyllables(std::move(syllables)), mAllowPartial(allowPartial) {}

    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) {
            mErrorMsg = "Region with ID '" + mRegionId + "' does not exist.";
            return false;
        }
        if (region->type != RegionType::Midi) {
            mErrorMsg = "Region with ID '" + mRegionId + "' is not a MIDI region.";
            return false;
        }

        std::vector<tocco::NoteRef> noteRefs;
        for (const auto& n : region->midiNotes) {
            tocco::NoteRef ref;
            ref.id = n.id;
            ref.startBeat = n.startBeat;
            ref.pitch = n.pitch;
            ref.currentLyric = n.lyric;
            ref.currentIsMelisma = n.isMelisma;
            noteRefs.push_back(ref);
        }

        mMappingResult = tocco::mapSyllablesToNotes(noteRefs, mSyllables);
        
        if (!mMappingResult.exact && !mAllowPartial) {
            mErrorMsg = mMappingResult.message;
            return false;
        }

        std::vector<BatchSetLyricsCommand::LyricUpdate> updates;
        for (const auto& assign : mMappingResult.assignments) {
            auto res = findNote(project, assign.noteId);
            if (res.note) {
                BatchSetLyricsCommand::LyricUpdate upd;
                upd.noteId = assign.noteId;
                upd.newLyric = assign.syllable;
                upd.newIsMelisma = assign.isMelisma;
                upd.oldLyric = res.note->lyric;
                upd.oldIsMelisma = res.note->isMelisma;
                updates.push_back(upd);
            }
        }

        mBatchCmd = std::make_unique<BatchSetLyricsCommand>(updates);
        if (!mBatchCmd->execute(project)) {
            mErrorMsg = mBatchCmd->getErrorMessage();
            return false;
        }

        return true;
    }

    bool undo(ProjectState& project) override {
        if (mBatchCmd) {
            return mBatchCmd->undo(project);
        }
        return false;
    }

    std::string getName() const override { return "Distribute Lyrics"; }
    bool affectsTracks() const override { return false; }
    std::string getErrorMessage() const override { return mErrorMsg; }
    tocco::LyricMappingResult getMappingResult() const { return mMappingResult; }

private:
    std::string mRegionId;
    std::vector<std::string> mSyllables;
    bool mAllowPartial{false};
    tocco::LyricMappingResult mMappingResult;
    std::unique_ptr<BatchSetLyricsCommand> mBatchCmd;
    std::string mErrorMsg;
};

class AddMidiControllerEventCommand : public DescriptiveCommand {
public:
    AddMidiControllerEventCommand(std::string regionId, MidiControllerEvent evt)
        : mRegionId(regionId), mEvt(evt) {}
        
    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) {
            mErrorMsg = "Region with ID '" + mRegionId + "' does not exist.";
            return false;
        }
        if (region->type != RegionType::Midi) {
            mErrorMsg = "Region with ID '" + mRegionId + "' is not a MIDI region.";
            return false;
        }
        if (mEvt.id.empty()) {
            mEvt.id = "ctrl_" + std::to_string(project.nextNoteId++);
        }
        region->controllerEvents.push_back(mEvt);
        return true;
    }
    
    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region || region->type != RegionType::Midi) return false;
        auto it = std::find_if(region->controllerEvents.begin(), region->controllerEvents.end(),
            [this](const MidiControllerEvent& e) { return e.id == mEvt.id; });
        if (it == region->controllerEvents.end()) return false;
        region->controllerEvents.erase(it);
        return true;
    }
    
    std::string getName() const override { return "Add MIDI Controller Event"; }
    std::string getCreatedId() const override { return mEvt.id; }
    
private:
    std::string mRegionId;
    MidiControllerEvent mEvt;
};

class UpdateMidiControllerEventCommand : public DescriptiveCommand {
public:
    UpdateMidiControllerEventCommand(std::string regionId, std::string eventId, double beat, int type, int num, float value)
        : mRegionId(regionId), mEventId(eventId), mNewBeat(beat), mNewType(type), mNewNum(num), mNewValue(value) {}
        
    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region || region->type != RegionType::Midi) {
            mErrorMsg = "Region with ID '" + mRegionId + "' does not exist or is not a MIDI region.";
            return false;
        }
        auto it = std::find_if(region->controllerEvents.begin(), region->controllerEvents.end(),
            [this](const MidiControllerEvent& e) { return e.id == mEventId; });
        if (it == region->controllerEvents.end()) {
            mErrorMsg = "Controller event with ID '" + mEventId + "' does not exist.";
            return false;
        }
        mOldBeat = it->beat;
        mOldType = it->type;
        mOldNum = it->num;
        mOldValue = it->value;
        
        it->beat = mNewBeat;
        it->type = mNewType;
        it->num = mNewNum;
        it->value = mNewValue;
        return true;
    }
    
    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region || region->type != RegionType::Midi) return false;
        auto it = std::find_if(region->controllerEvents.begin(), region->controllerEvents.end(),
            [this](const MidiControllerEvent& e) { return e.id == mEventId; });
        if (it == region->controllerEvents.end()) return false;
        
        it->beat = mOldBeat;
        it->type = mOldType;
        it->num = mOldNum;
        it->value = mOldValue;
        return true;
    }
    
    std::string getName() const override { return "Update MIDI Controller Event"; }
    
private:
    std::string mRegionId;
    std::string mEventId;
    double mNewBeat;
    int mNewType;
    int mNewNum;
    float mNewValue;
    
    double mOldBeat{0.0};
    int mOldType{0};
    int mOldNum{0};
    float mOldValue{0.0f};
};

class DeleteMidiControllerEventsCommand : public DescriptiveCommand {
public:
    DeleteMidiControllerEventsCommand(std::string regionId, std::vector<std::string> eventIds)
        : mRegionId(regionId), mEventIds(eventIds) {}
        
    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region || region->type != RegionType::Midi) {
            mErrorMsg = "Region with ID '" + mRegionId + "' does not exist or is not a MIDI region.";
            return false;
        }
        mOriginalEvents = region->controllerEvents;
        std::vector<MidiControllerEvent> remaining;
        for (const auto& e : region->controllerEvents) {
            if (std::find(mEventIds.begin(), mEventIds.end(), e.id) == mEventIds.end()) {
                remaining.push_back(e);
            }
        }
        if (remaining.size() == region->controllerEvents.size()) {
            mErrorMsg = "No controller events deleted. Make sure event IDs exist.";
            return false;
        }
        region->controllerEvents = remaining;
        return true;
    }
    
    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region || region->type != RegionType::Midi) return false;
        region->controllerEvents = mOriginalEvents;
        return true;
    }
    
    std::string getName() const override { return "Delete MIDI Controller Events"; }
    
private:
    std::string mRegionId;
    std::vector<std::string> mEventIds;
    std::vector<MidiControllerEvent> mOriginalEvents;
};

class DeleteMidiNotesCommand : public DescriptiveCommand {
public:
    DeleteMidiNotesCommand(std::string regionId, std::vector<std::string> noteIds)
        : mRegionId(regionId), mNoteIds(noteIds), mUseIdFilter(true) {}
        
    DeleteMidiNotesCommand(std::string regionId, int pitch, double startBeat, double endBeat)
        : mRegionId(regionId), mPitch(pitch), mStart(startBeat), mEnd(endBeat), mUseIdFilter(false) {}
        
    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) {
            mErrorMsg = "Region with ID '" + mRegionId + "' does not exist. Available region IDs: " + getRegionIdsList(project) + ".";
            return false;
        }
        if (region->type != RegionType::Midi) {
            mErrorMsg = "Region with ID '" + mRegionId + "' is not a MIDI region.";
            return false;
        }
        mOriginalNotes = region->midiNotes;
        std::vector<MidiNote> remaining;
        for (const auto& n : region->midiNotes) {
            if (!shouldDeleteNote(n)) remaining.push_back(n);
        }
        if (remaining.size() == region->midiNotes.size()) {
            mErrorMsg = "No MIDI notes deleted. Make sure note_ids exist or filter matches.";
            return false;
        }
        region->midiNotes = remaining;
        return true;
    }
    
    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region || region->type != RegionType::Midi) return false;
        region->midiNotes = mOriginalNotes;
        return true;
    }
    
    std::string getName() const override { return "Delete MIDI Notes"; }
    
private:
    bool shouldDeleteNote(const MidiNote& n) const {
        if (mUseIdFilter) {
            return std::find(mNoteIds.begin(), mNoteIds.end(), n.id) != mNoteIds.end();
        }
        bool pMatch = (mPitch == -1 || n.pitch == mPitch);
        bool sMatch = (mStart < 0.0 || n.startBeat >= mStart);
        bool eMatch = (mEnd < 0.0 || n.startBeat < mEnd);
        return pMatch && sMatch && eMatch;
    }

    std::string mRegionId;
    std::vector<std::string> mNoteIds;
    int mPitch{-1};
    double mStart{-1.0}, mEnd{-1.0};
    bool mUseIdFilter{false};
    std::vector<MidiNote> mOriginalNotes;
};

// ==========================================
// 3. MIXING COMMANDS
// ==========================================

class SetVolumeCommand : public DescriptiveCommand {
public:
    SetVolumeCommand(std::string id, float db) : mId(id), mNewVolume(db) {}
    
    bool execute(ProjectState& project) override {
        if (auto* track = findTrack(project, mId)) {
            mOldVolume = track->volumeDb;
            track->volumeDb = mNewVolume;
            return true;
        }
        mErrorMsg = "Track with ID '" + mId + "' does not exist. Available track IDs: " + getTrackIdsList(project) + ".";
        return false;
    }
    
    bool undo(ProjectState& project) override {
        if (auto* track = findTrack(project, mId)) {
            track->volumeDb = mOldVolume;
            return true;
        }
        return false;
    }
    
    std::string getName() const override { return "Set Volume"; }
    bool affectsMidiNotes() const override { return false; }

private:
    std::string mId;
    float mNewVolume;
    float mOldVolume{0.0f};
};

class SetMasterVolumeCommand : public Command {
public:
    SetMasterVolumeCommand(AudioEngine& engine, float db) : mEngine(engine), mNewVolume(db) {}
    
    bool execute(ProjectState& project) override {
        mOldVolume = project.masterVolumeDb;
        project.masterVolumeDb = mNewVolume;
        mEngine.setMasterVolumeDb(mNewVolume);
        return true;
    }
    
    bool undo(ProjectState& project) override {
        project.masterVolumeDb = mOldVolume;
        mEngine.setMasterVolumeDb(mOldVolume);
        return true;
    }
    
    std::string getName() const override { return "Set Master Volume"; }
    bool affectsMidiNotes() const override { return false; }

private:
    AudioEngine& mEngine;
    float mNewVolume;
    float mOldVolume{0.0f};
};

class SetPanCommand : public DescriptiveCommand {
public:
    SetPanCommand(std::string id, float pan) : mId(id), mNewPan(pan) {}
    
    bool execute(ProjectState& project) override {
        if (auto* track = findTrack(project, mId)) {
            mOldPan = track->pan;
            track->pan = std::clamp(mNewPan, -1.0f, 1.0f);
            return true;
        }
        mErrorMsg = "Track with ID '" + mId + "' does not exist. Available track IDs: " + getTrackIdsList(project) + ".";
        return false;
    }
    
    bool undo(ProjectState& project) override {
        if (auto* track = findTrack(project, mId)) {
            track->pan = mOldPan;
            return true;
        }
        return false;
    }
    
    std::string getName() const override { return "Set Pan"; }
    bool affectsMidiNotes() const override { return false; }

private:
    std::string mId;
    float mNewPan;
    float mOldPan{0.0f};
};

class ToggleMuteCommand : public DescriptiveCommand {
public:
    explicit ToggleMuteCommand(std::string id) : mId(id) {}
    
    bool execute(ProjectState& project) override {
        if (auto* track = findTrack(project, mId)) {
            mOldMuted = track->isMuted;
            track->isMuted = !mOldMuted;
            return true;
        }
        mErrorMsg = "Track with ID '" + mId + "' does not exist. Available track IDs: " + getTrackIdsList(project) + ".";
        return false;
    }
    
    bool undo(ProjectState& project) override {
        if (auto* track = findTrack(project, mId)) {
            track->isMuted = mOldMuted;
            return true;
        }
        return false;
    }
    
    std::string getName() const override { return "Toggle Mute"; }
    bool affectsMidiNotes() const override { return false; }

private:
    std::string mId;
    bool mOldMuted{false};
};

class ToggleSoloCommand : public DescriptiveCommand {
public:
    explicit ToggleSoloCommand(std::string id) : mId(id) {}
    
    bool execute(ProjectState& project) override {
        if (auto* track = findTrack(project, mId)) {
            mOldSoloed = track->isSoloed;
            track->isSoloed = !mOldSoloed;
            return true;
        }
        mErrorMsg = "Track with ID '" + mId + "' does not exist. Available track IDs: " + getTrackIdsList(project) + ".";
        return false;
    }
    
    bool undo(ProjectState& project) override {
        if (auto* track = findTrack(project, mId)) {
            track->isSoloed = mOldSoloed;
            return true;
        }
        return false;
    }
    
    std::string getName() const override { return "Toggle Solo"; }
    bool affectsMidiNotes() const override { return false; }

private:
    std::string mId;
    bool mOldSoloed{false};
};

class SetPluginParameterCommand : public DescriptiveCommand {
public:
    SetPluginParameterCommand(AudioEngine& engine, std::string trackId, std::string pluginId, std::string paramId, float value)
        : mEngine(engine), mTrackId(trackId), mPluginId(pluginId), mParamId(paramId), mNewValue(value) {}
        
    bool execute(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) {
            mErrorMsg = "Track with ID '" + mTrackId + "' does not exist.";
            return false;
        }
        if (!mEngine.isPluginMirrorLoaded(mTrackId, mPluginId)) {
            mErrorMsg = "Plugin insert with ID '" + mPluginId + "' is not loaded or audibly wired on track '" + mTrackId + "'.";
            return false;
        }
        InsertEffect* targetFx = nullptr;
        for (auto& fx : track->inserts) {
            if (fx.id == mPluginId) {
                targetFx = &fx;
                break;
            }
        }
        if (!targetFx) {
            mErrorMsg = "Plugin insert with ID '" + mPluginId + "' not found on track '" + mTrackId + "'.";
            return false;
        }
        
        mOldValue = targetFx->parameters.count(mParamId) ? targetFx->parameters[mParamId] : 0.0f;
        targetFx->parameters[mParamId] = mNewValue;
        if (!syncEngineTracks(project, mEngine, &mErrorMsg)) {
            targetFx->parameters[mParamId] = mOldValue;
            return false;
        }
        return true;
    }
    
    bool undo(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (track) {
            for (auto& fx : track->inserts) {
                if (fx.id == mPluginId) {
                    fx.parameters[mParamId] = mOldValue;
                    if (!syncEngineTracks(project, mEngine)) {
                        juce::Logger::writeToLog("Undo sync failed in SetPluginParameterCommand");
                    }
                    return true;
                }
            }
        }
        return false;
    }
    
    std::string getName() const override { return "Set Plugin Parameter"; }
    bool affectsMidiNotes() const override { return false; }
    
private:
    AudioEngine& mEngine;
    std::string mTrackId;
    std::string mPluginId;
    std::string mParamId;
    float mNewValue;
    float mOldValue{0.0f};
};

class ScanPluginsCommand : public DescriptiveCommand {
public:
    ScanPluginsCommand(AudioEngine& engine) : mEngine(engine) {}
    
    bool execute(ProjectState&) override {
        mEngine.startPluginScan();
        return true;
    }
    
    bool undo(ProjectState&) override {
        return false;
    }
    
    std::string getName() const override { return "Scan Plugins"; }
    
private:
    AudioEngine& mEngine;
};

class AddInsertEffectCommand : public DescriptiveCommand {
public:
    AddInsertEffectCommand(AudioEngine& engine, std::string trackId, InsertEffect effect)
        : mEngine(engine), mTrackId(trackId), mEffect(effect) {}
        
    bool execute(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) {
            mErrorMsg = "Track with ID '" + mTrackId + "' does not exist. Available track IDs: " + getTrackIdsList(project) + ".";
            return false;
        }
        if (mEffect.type == EffectType::VstPlugin) {
            int vstCount = 0;
            for (const auto& fx : track->inserts) {
                if (fx.type == EffectType::VstPlugin) {
                    vstCount++;
                }
            }
            if (vstCount >= TrackDsp::kMaxPluginsPerTrack) {
                mErrorMsg = "Cannot add VST plugin: track exceeds the maximum limit of " + std::to_string(TrackDsp::kMaxPluginsPerTrack) + " VST plugins.";
                return false;
            }
            if (!mEngine.validatePlugin(mEffect.pluginName, mEffect.pluginPath, mErrorMsg)) {
                return false;
            }
        }
        if (mEffect.id.empty()) {
            mEffect.id = "fx_" + std::to_string(project.nextInsertId++);
        } else {
            updateNextInsertIdFromId(project, mEffect.id);
        }
        for (const auto& fx : track->inserts) {
            if (fx.id == mEffect.id) {
                mErrorMsg = "Insert effect with ID '" + mEffect.id + "' already exists on track '" + mTrackId + "'.";
                return false;
            }
        }
        track->inserts.push_back(mEffect);
        if (!syncEngineTracks(project, mEngine, &mErrorMsg)) {
            track->inserts.pop_back();
            return false;
        }
        return true;
    }
    
    bool undo(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) return false;
        auto it = std::find_if(track->inserts.begin(), track->inserts.end(),
            [this](const InsertEffect& fx) { return fx.id == mEffect.id; });
        if (it == track->inserts.end()) return false;
        InsertEffect removed = *it;
        track->inserts.erase(it);
        if (!syncEngineTracks(project, mEngine)) {
            track->inserts.push_back(removed);
            return false;
        }
        return true;
    }
    
    std::string getName() const override { return "Add Insert Effect"; }
    
private:
    AudioEngine& mEngine;
    std::string mTrackId;
    InsertEffect mEffect;
};

class RemoveInsertEffectCommand : public DescriptiveCommand {
public:
    RemoveInsertEffectCommand(AudioEngine& engine, std::string trackId, std::string effectId)
        : mEngine(engine), mTrackId(trackId), mEffectId(effectId) {}
        
    bool execute(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) {
            mErrorMsg = "Track with ID '" + mTrackId + "' does not exist. Available track IDs: " + getTrackIdsList(project) + ".";
            return false;
        }
        auto it = std::find_if(track->inserts.begin(), track->inserts.end(),
            [this](const InsertEffect& fx) { return fx.id == mEffectId; });
        if (it == track->inserts.end()) {
            mErrorMsg = "Insert effect with ID '" + mEffectId + "' does not exist on track '" + mTrackId + "'.";
            return false;
        }
        mSavedEffect = *it;
        track->inserts.erase(it);
        if (!syncEngineTracks(project, mEngine, &mErrorMsg)) {
            track->inserts.push_back(mSavedEffect);
            return false;
        }
        return true;
    }
    
    bool undo(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) return false;
        track->inserts.push_back(mSavedEffect);
        if (!syncEngineTracks(project, mEngine)) {
            track->inserts.pop_back();
            return false;
        }
        return true;
    }
    
    std::string getName() const override { return "Remove Insert Effect"; }
    
private:
    AudioEngine& mEngine;
    std::string mTrackId;
    std::string mEffectId;
    InsertEffect mSavedEffect;
};

class SetTrackInsertsCommand : public DescriptiveCommand {
public:
    SetTrackInsertsCommand(AudioEngine& engine, std::string trackId, std::vector<InsertEffect> newInserts)
        : mEngine(engine), mTrackId(trackId), mNewInserts(std::move(newInserts)) {}
        
    bool execute(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) {
            mErrorMsg = "Track with ID '" + mTrackId + "' does not exist. Available track IDs: " + getTrackIdsList(project) + ".";
            return false;
        }
        int vstCount = 0;
        for (const auto& fx : mNewInserts) {
            if (fx.type == EffectType::VstPlugin) {
                vstCount++;
            }
        }
        if (vstCount > TrackDsp::kMaxPluginsPerTrack) {
            mErrorMsg = "Cannot set inserts: track exceeds the maximum limit of " + std::to_string(TrackDsp::kMaxPluginsPerTrack) + " VST plugins.";
            return false;
        }
        for (const auto& fx : mNewInserts) {
            if (fx.type == EffectType::VstPlugin) {
                if (!mEngine.validatePlugin(fx.pluginName, fx.pluginPath, mErrorMsg)) {
                    return false;
                }
            }
        }
        mOldInserts = track->inserts;
        track->inserts = mNewInserts;
        if (!syncEngineTracks(project, mEngine, &mErrorMsg)) {
            track->inserts = mOldInserts;
            return false;
        }
        return true;
    }
    
    bool undo(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) return false;
        track->inserts = mOldInserts;
        syncEngineTracks(project, mEngine);
        return true;
    }
    
    std::string getName() const override { return "Set Track Inserts"; }
    
private:
    AudioEngine& mEngine;
    std::string mTrackId;
    std::vector<InsertEffect> mNewInserts;
    std::vector<InsertEffect> mOldInserts;
};

class SetInsertEffectParameterCommand : public DescriptiveCommand {
public:
    SetInsertEffectParameterCommand(AudioEngine& engine, std::string trackId, std::string effectId, std::string paramName, float value)
        : mEngine(engine), mTrackId(trackId), mEffectId(effectId), mParamName(paramName), mNewValue(value) {}
        
    bool execute(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) {
            mErrorMsg = "Track with ID '" + mTrackId + "' does not exist. Available track IDs: " + getTrackIdsList(project) + ".";
            return false;
        }
        auto it = std::find_if(track->inserts.begin(), track->inserts.end(),
            [this](const InsertEffect& fx) { return fx.id == mEffectId; });
        if (it == track->inserts.end()) {
            mErrorMsg = "Insert effect with ID '" + mEffectId + "' does not exist on track '" + mTrackId + "'.";
            return false;
        }

        if (!validateEffectParamValue(it->type, mParamName, mNewValue, &mErrorMsg)) {
            return false;
        }

        auto pIt = it->parameters.find(mParamName);
        mOldValue = (pIt != it->parameters.end()) ? pIt->second : 0.0f;
        it->parameters[mParamName] = mNewValue;
        if (!syncEngineTracks(project, mEngine, &mErrorMsg)) {
            it->parameters[mParamName] = mOldValue;
            return false;
        }
        return true;
    }
    
    bool undo(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) return false;
        auto it = std::find_if(track->inserts.begin(), track->inserts.end(),
            [this](const InsertEffect& fx) { return fx.id == mEffectId; });
        if (it == track->inserts.end()) return false;
        it->parameters[mParamName] = mOldValue;
        syncEngineTracks(project, mEngine);
        return true;
    }
    
    std::string getName() const override { return "Set Insert Effect Parameter"; }
    bool affectsMidiNotes() const override { return false; }
    
private:
    AudioEngine& mEngine;
    std::string mTrackId;
    std::string mEffectId;
    std::string mParamName;
    float mNewValue;
    float mOldValue{0.0f};
};

class SetTrackInstrumentCommand : public DescriptiveCommand {
public:
    SetTrackInstrumentCommand(std::string trackId, float attack, float decay, float sustain, float release, int waveShape)
        : mEngine(nullptr), mTrackId(trackId), mAttack(attack), mDecay(decay), mSustain(sustain), mRelease(release), mWaveShape(waveShape), mUsePreset(false), mUsePlugin(false) {}

    SetTrackInstrumentCommand(AudioEngine* engine, std::string trackId, float attack, float decay, float sustain, float release, int waveShape)
        : mEngine(engine), mTrackId(trackId), mAttack(attack), mDecay(decay), mSustain(sustain), mRelease(release), mWaveShape(waveShape), mUsePreset(false), mUsePlugin(false) {}

    SetTrackInstrumentCommand(AudioEngine* engine, std::string trackId, std::string preset)
        : mEngine(engine), mTrackId(trackId), mPreset(preset), mUsePreset(true), mUsePlugin(false) {}

    SetTrackInstrumentCommand(AudioEngine* engine, std::string trackId, std::string pluginName, std::string pluginPath)
        : mEngine(engine), mTrackId(trackId), mPluginName(pluginName), mPluginPath(pluginPath), mUsePreset(false), mUsePlugin(true) {}

    bool execute(ProjectState& project) override {
        auto* track = findTrack(project, mTrackId);
        if (!track) {
            mErrorMsg = "Track with ID '" + mTrackId + "' does not exist. Available track IDs: " + getTrackIdsList(project) + ".";
            return false;
        }
        if (track->type != TrackType::Midi && track->type != TrackType::Drummer) {
            mErrorMsg = "Track with ID '" + mTrackId + "' is not a MIDI or Drummer track.";
            return false;
        }
        mOldAttack = track->synthAttack;
        mOldDecay = track->synthDecay;
        mOldSustain = track->synthSustain;
        mOldRelease = track->synthRelease;
        mOldWaveShape = track->synthWaveShape;
        mOldSfzPath = track->sfzPath;
        mOldInserts = track->inserts;
        bool ok = false;
        if (mUsePreset) ok = executePreset(project, track);
        else if (mUsePlugin) ok = executePlugin(project, track);
        else ok = executeRaw(track);
        if (ok && mEngine != nullptr) {
            if (!syncEngineTracks(project, *mEngine, &mErrorMsg)) {
                track->synthAttack = mOldAttack;
                track->synthDecay = mOldDecay;
                track->synthSustain = mOldSustain;
                track->synthRelease = mOldRelease;
                track->synthWaveShape = mOldWaveShape;
                track->sfzPath = mOldSfzPath;
                track->inserts = mOldInserts;
                return false;
            }
        }
        return ok;
    }

    bool undo(ProjectState& project) override {
        auto* track = findTrack(project, mTrackId);
        if (!track) return false;
        track->synthAttack = mOldAttack;
        track->synthDecay = mOldDecay;
        track->synthSustain = mOldSustain;
        track->synthRelease = mOldRelease;
        track->synthWaveShape = mOldWaveShape;
        track->sfzPath = mOldSfzPath;
        track->inserts = mOldInserts;
        if (mEngine != nullptr) {
            syncEngineTracks(project, *mEngine);
        }
        return true;
    }

    std::string getName() const override { return "Set Track Instrument"; }

private:
    bool executeRaw(Track* track) {
        track->inserts.erase(
            std::remove_if(track->inserts.begin(), track->inserts.end(),
                [](const InsertEffect& fx) { return fx.type == EffectType::VstPlugin && fx.isInstrument; }),
            track->inserts.end()
        );
        track->synthAttack = mAttack;
        track->synthDecay = mDecay;
        track->synthSustain = mSustain;
        track->synthRelease = mRelease;
        track->synthWaveShape = mWaveShape;
        track->sfzPath = "";
        return true;
    }

    bool executePlugin(ProjectState& project, Track* track) {
        InsertEffect fx;
        fx.type = EffectType::VstPlugin;
        fx.pluginName = mPluginName;
        fx.pluginPath = mPluginPath;
        if (mEngine != nullptr) {
            if (!mEngine->validatePlugin(fx.pluginName, fx.pluginPath, mErrorMsg)) {
                return false;
            }
        }
        fx.id = "inst_" + std::to_string(project.nextInsertId++);
        fx.isInstrument = true;
        fx.stateBase64 = "";
        track->inserts.erase(
            std::remove_if(track->inserts.begin(), track->inserts.end(),
                [](const InsertEffect& fx) { return fx.type == EffectType::VstPlugin && fx.isInstrument; }),
            track->inserts.end()
        );
        track->inserts.insert(track->inserts.begin(), fx);
        track->sfzPath = "";
        return true;
    }

    bool executePreset(ProjectState& project, Track* track) {
        if (mPreset.find("..") != std::string::npos) {
            mErrorMsg = "Security Violation: Preset name or path '" + mPreset + "' cannot contain '..'.";
            return false;
        }
        bool isDirectSfz = (mPreset.length() >= 4 && mPreset.substr(mPreset.length() - 4) == ".sfz");
        if (isDirectSfz) return applySfzPreset(project, track, mPreset);
        if (mPreset.find('/') != std::string::npos || mPreset.find('\\') != std::string::npos) {
            mErrorMsg = "Security Violation: Invalid preset name '" + mPreset + "'.";
            return false;
        }
        juce::File presetFile = findPresetFile(project);
        if (!presetFile.existsAsFile()) {
            mErrorMsg = "Preset '" + mPreset + "' not found in assets/presets/.";
            return false;
        }
        juce::var parsedJson = juce::JSON::parse(presetFile);
        auto* obj = parsedJson.getDynamicObject();
        if (!obj) {
            mErrorMsg = "Preset JSON is not valid: '" + presetFile.getFullPathName().toStdString() + "'.";
            return false;
        }
        std::string type = obj->getProperty("type").toString().toStdString();
        if (type == "synth") return applySynthPreset(track, obj);
        if (type == "sfz" || type == "sampler") {
            std::string pathVal = obj->hasProperty("sfz_path") ? obj->getProperty("sfz_path").toString().toStdString() : (obj->hasProperty("sfzPath") ? obj->getProperty("sfzPath").toString().toStdString() : "");
            return applySfzPreset(project, track, pathVal);
        }
        if (type == "vst") return applyVstPreset(project, track, obj);
        mErrorMsg = "Unknown preset type '" + type + "' in preset file.";
        return false;
    }

    juce::File findPresetFile(const ProjectState& project) {
        juce::File rootDir = !project.projectFilePath.empty() ? juce::File(project.projectFilePath).getParentDirectory() : juce::File::getCurrentWorkingDirectory();
        juce::File presetDir = rootDir.getChildFile("assets").getChildFile("presets");
        if (!presetDir.exists()) {
            presetDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory().getChildFile("assets").getChildFile("presets");
        }
        juce::File presetFile = presetDir.getChildFile(mPreset + ".json");
        if (!presetFile.existsAsFile()) {
            juce::String underscoreName = juce::String(mPreset).replaceCharacter(' ', '_');
            presetFile = presetDir.getChildFile(underscoreName + ".json");
        }
        if (!presetFile.existsAsFile()) {
            juce::String lowerName = juce::String(mPreset).toLowerCase();
            presetFile = presetDir.getChildFile(lowerName + ".json");
            if (!presetFile.existsAsFile()) {
                lowerName = lowerName.replaceCharacter(' ', '_');
                presetFile = presetDir.getChildFile(lowerName + ".json");
            }
        }
        return presetFile;
    }

    bool applySynthPreset(Track* track, juce::DynamicObject* obj) {
        track->inserts.erase(
            std::remove_if(track->inserts.begin(), track->inserts.end(),
                [](const InsertEffect& fx) { return fx.type == EffectType::VstPlugin && fx.isInstrument; }),
            track->inserts.end()
        );
        track->synthAttack = obj->hasProperty("attack") ? static_cast<float>(obj->getProperty("attack")) : 0.004f;
        track->synthDecay = obj->hasProperty("decay") ? static_cast<float>(obj->getProperty("decay")) : 0.1f;
        track->synthSustain = obj->hasProperty("sustain") ? static_cast<float>(obj->getProperty("sustain")) : 0.65f;
        track->synthRelease = obj->hasProperty("release") ? static_cast<float>(obj->getProperty("release")) : 0.15f;
        int ws = obj->hasProperty("wave_shape") ? static_cast<int>(obj->getProperty("wave_shape")) : (obj->hasProperty("waveShape") ? static_cast<int>(obj->getProperty("waveShape")) : 0);
        track->synthWaveShape = ws;
        track->sfzPath = "";
        return true;
    }

    bool applySfzPreset(const ProjectState& project, Track* track, const std::string& pathVal) {
        if (pathVal.find("..") != std::string::npos) {
            mErrorMsg = "Security Violation: Path contains parent directory references '..': '" + pathVal + "'";
            return false;
        }
        juce::File resolvedFile = resolveAssetFile(project, pathVal);
        std::string resolvedPath = resolvedFile.getFullPathName().toStdString();
        if (!isPathSafe(resolvedPath, project)) {
            mErrorMsg = "Security Violation (SEC2): Path is invalid or outside project root: '" + resolvedPath + "'.";
            return false;
        }
        if (mEngine != nullptr) {
            std::vector<SampledInstrumentSound> outSounds;
            if (!mEngine->validateAndParseSFZ(resolvedPath, outSounds, mErrorMsg)) {
                return false;
            }
        }
        track->inserts.erase(
            std::remove_if(track->inserts.begin(), track->inserts.end(),
                [](const InsertEffect& fx) { return fx.type == EffectType::VstPlugin && fx.isInstrument; }),
            track->inserts.end()
        );
        track->synthWaveShape = 4;
        track->sfzPath = pathVal;
        return true;
    }

    bool applyVstPreset(ProjectState& project, Track* track, juce::DynamicObject* obj) {
        InsertEffect fx;
        fx.type = EffectType::VstPlugin;
        fx.pluginName = obj->getProperty("plugin_name").toString().toStdString();
        fx.pluginPath = obj->getProperty("plugin_path").toString().toStdString();
        if (mEngine != nullptr) {
            if (!mEngine->validatePlugin(fx.pluginName, fx.pluginPath, mErrorMsg)) {
                return false;
            }
        }
        fx.id = "inst_" + std::to_string(project.nextInsertId++);
        fx.isInstrument = true;
        fx.stateBase64 = obj->getProperty("state_base64").toString().toStdString();
        if (obj->hasProperty("parameters")) {
            if (auto* pObj = obj->getProperty("parameters").getDynamicObject()) {
                for (const auto& prop : pObj->getProperties()) {
                    fx.parameters[prop.name.toString().toStdString()] = static_cast<float>(prop.value);
                }
            }
        }
        track->inserts.erase(
            std::remove_if(track->inserts.begin(), track->inserts.end(),
                [](const InsertEffect& fx) { return fx.type == EffectType::VstPlugin && fx.isInstrument; }),
            track->inserts.end()
        );
        track->inserts.insert(track->inserts.begin(), fx);
        track->sfzPath = "";
        return true;
    }

    AudioEngine* mEngine{nullptr};
    std::string mTrackId;
    float mAttack{0.1f}, mDecay{0.1f}, mSustain{0.8f}, mRelease{0.3f};
    int mWaveShape{0};
    std::string mPreset;
    std::string mPluginName;
    std::string mPluginPath;
    bool mUsePreset{false};
    bool mUsePlugin{false};

    float mOldAttack{0.1f}, mOldDecay{0.1f}, mOldSustain{0.8f}, mOldRelease{0.3f};
    int mOldWaveShape{0};
    std::string mOldSfzPath;
    std::vector<InsertEffect> mOldInserts;
};

class ImportFileCompositeCommand : public Command {
public:
    ImportFileCompositeCommand(std::string filePath, double startBeat, std::string targetTrackId, bool isMidi, std::string trackName, AudioEngine* engine = nullptr, std::string tempoPolicy = "", double loopOriginalBpm = 0.0, std::string loopBpmPolicy = "")
        : mFilePath(filePath), mStartBeat(startBeat), mTargetTrackId(targetTrackId), mIsMidi(isMidi), mTrackName(trackName), mEngine(engine), mTempoPolicy(tempoPolicy), mLoopOriginalBpm(loopOriginalBpm), mLoopBpmPolicy(loopBpmPolicy) {}

    std::string getResultMessage() const override { return mResultMessage; }

    bool execute(ProjectState& project) override {
        if (mImportCmd) {
            if (mCreatedTrack && mCreatedTrackCmd) {
                if (!mCreatedTrackCmd->execute(project)) {
                    mErrorMsg = mCreatedTrackCmd->getErrorMessage();
                    return false;
                }
            }
            if (!mImportCmd->execute(project)) {
                mErrorMsg = mImportCmd->getErrorMessage();
                if (mCreatedTrack && mCreatedTrackCmd) {
                    mCreatedTrackCmd->undo(project);
                }
                return false;
            }
            mResultMessage = mImportCmd->getResultMessage();
            return true;
        }

        mCreatedTrack = false;
        mCreatedRegionId = "";
        mResultMessage.clear();
        
        std::string trackId = mTargetTrackId;
        if (trackId.empty()) {
            auto addCmd = std::make_unique<AddTrackCommand>("", mTrackName, mIsMidi ? TrackType::Midi : TrackType::Audio);
            if (!addCmd->execute(project)) {
                mErrorMsg = addCmd->getErrorMessage();
                return false;
            }
            trackId = addCmd->getCreatedId();
            mCreatedTrackCmd = std::move(addCmd);
            mCreatedTrack = true;
        }
        
        std::unique_ptr<Command> importCmd;
        if (mIsMidi) {
            importCmd = std::make_unique<ImportMidiFileCommand>(trackId, mFilePath, mStartBeat, "", mEngine, mTempoPolicy);
        } else {
            importCmd = std::make_unique<ImportAudioFileCommand>(trackId, mFilePath, mStartBeat, "", mLoopOriginalBpm, mLoopBpmPolicy);
        }
        
        if (!importCmd->execute(project)) {
            mErrorMsg = importCmd->getErrorMessage();
            if (mCreatedTrack && mCreatedTrackCmd) {
                mCreatedTrackCmd->undo(project);
            }
            return false;
        }
        
        mCreatedRegionId = importCmd->getCreatedId();
        mResultMessage = importCmd->getResultMessage();
        mImportCmd = std::move(importCmd);
        mResolvedTrackId = trackId;
        return true;
    }

    bool undo(ProjectState& project) override {
        if (mImportCmd) {
            mImportCmd->undo(project);
        }
        if (mCreatedTrack && mCreatedTrackCmd) {
            mCreatedTrackCmd->undo(project);
        }
        return true;
    }

    std::string getName() const override { return mIsMidi ? "Import MIDI File" : "Import Audio File"; }
    std::string getErrorMessage() const override { return mErrorMsg; }
    std::string getCreatedId() const override { return mCreatedRegionId; }
    std::string getResolvedTrackId() const { return mResolvedTrackId; }

private:
    std::string mFilePath;
    double mStartBeat;
    std::string mTargetTrackId;
    bool mIsMidi;
    std::string mTrackName;
    std::string mErrorMsg;
    AudioEngine* mEngine{nullptr};
    std::string mTempoPolicy;
    std::string mResultMessage;
    double mLoopOriginalBpm{0.0};
    std::string mLoopBpmPolicy;
    
    bool mCreatedTrack{false};
    std::unique_ptr<Command> mCreatedTrackCmd;
    std::unique_ptr<Command> mImportCmd;
    std::string mCreatedRegionId;
    std::string mResolvedTrackId;
};

class NewProjectCommand : public Command {
public:
    bool execute(ProjectState& project) override {
        mOldProject = project;
        std::string sandboxRoot = project.sandboxProjectRoot;
        project = ProjectState{};
        project.sandboxProjectRoot = sandboxRoot;
        return true;
    }
    bool undo(ProjectState& project) override {
        project = mOldProject;
        return true;
    }
    std::string getName() const override { return "New Project"; }

private:
    ProjectState mOldProject;
};

class SaveProjectCommand : public DescriptiveCommand {
public:
    explicit SaveProjectCommand(std::string path) : mPath(path) {}
    
    bool execute(ProjectState& project) override {
        juce::File file{juce::String(mPath)};
        // Never follow a pre-planted symlink at the output path: doing so would
        // let the delete/overwrite land on an arbitrary file outside the folder
        // (defect S3 / SEC4). Mirrors the guard on the recording path.
        if (file.isSymbolicLink()) {
            mErrorMsg = "Security Violation (S3): Project output path is a symbolic link. Save aborted.";
            return false;
        }

        juce::File tmpFile = file.getParentDirectory().getChildFile(file.getFileName() + ".tmp");
        if (tmpFile.isSymbolicLink()) {
            mErrorMsg = "Security Violation (S3): Temp project file path is a symbolic link. Save aborted.";
            return false;
        }
        if (tmpFile.existsAsFile()) {
            tmpFile.deleteFile();
        }

        {
            std::unique_ptr<juce::FileOutputStream> out(tmpFile.createOutputStream());
            if (!out || !out->openedOk()) {
                mErrorMsg = "Failed to create or open output stream for temp project file: '" + tmpFile.getFullPathName().toStdString() + "'.";
                return false;
            }
            std::string json = serializeProject(project, 0.0, false);
            if (!out->write(json.data(), json.size())) {
                mErrorMsg = "Failed to write json data to temp project file.";
                tmpFile.deleteFile();
                return false;
            }
            out->flush();
        }

        if (file.existsAsFile()) {
            // Safety net: keep a timestamped backup in .backups/
            createBackup(file);
            file.deleteFile(); // Delete the original file right before moving to ensure moveFileTo succeeds on Windows
        }

        if (!tmpFile.moveFileTo(file)) {
            mErrorMsg = "Failed to replace project file with saved temp file.";
            return false;
        }

        // Run garbage collection on .generated/ WAV files
        juce::File rootDir = file.getParentDirectory();
        juce::File genDir = rootDir.getChildFile(".generated");
        if (genDir.exists() && genDir.isDirectory()) {
            std::vector<std::string> referencedFiles;
            for (const auto& track : project.tracks) {
                for (const auto& region : track.regions) {
                    if (region.type == RegionType::Audio && !region.fileReference.empty()) {
                        referencedFiles.push_back(juce::File(region.fileReference).getFullPathName().toStdString());
                    }
                }
            }

            juce::Array<juce::File> filesInGen;
            genDir.findChildFiles(filesInGen, juce::File::TypesOfFileToFind::findFiles, false, "*.wav");
            for (const auto& f : filesInGen) {
                std::string fPath = f.getFullPathName().toStdString();
                bool isReferenced = false;
                for (const auto& ref : referencedFiles) {
                    if (ref == fPath) {
                        isReferenced = true;
                        break;
                    }
                }
                if (!isReferenced) {
                    f.deleteFile();
                }
            }
        }

        return true;
    }
    
    bool undo(ProjectState&) override { return true; }
    std::string getName() const override { return "Save Project"; }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return false; }

private:
    std::string mPath;
};

class LoadProjectCommand : public DescriptiveCommand {
public:
    explicit LoadProjectCommand(std::string path, AudioEngine* engine = nullptr) 
        : mPath(path), mEngine(engine) {}
    
    bool execute(ProjectState& project) override {
        juce::File file{juce::String(mPath)};
        if (!file.existsAsFile()) {
            mErrorMsg = "Project file does not exist: '" + mPath + "'.";
            return false;
        }
        std::unique_ptr<juce::FileInputStream> in(file.createInputStream());
        if (in && in->openedOk()) {
            std::string json = in->readEntireStreamAsString().toStdString();
            ProjectState tempProject;
            bool success = deserializeProject(json, tempProject);
            if (!success) {
                mErrorMsg = "Failed to parse project JSON or schema mismatch for file: '" + mPath + "'.";
                return false;
            }
            
            // Walk tracks, regions, takes, notes, controllerEvents, points, inserts and raise next_*_id counters
            for (const auto& track : tempProject.tracks) {
                updateNextTrackIdFromId(tempProject, track.id);
                for (const auto& r : track.regions) {
                    updateNextRegionIdFromId(tempProject, r.id);
                    for (const auto& note : r.midiNotes) {
                        updateNextNoteIdFromId(tempProject, note.id);
                    }
                    for (const auto& ctrl : r.controllerEvents) {
                        updateNextControllerIdFromId(tempProject, ctrl.id);
                    }
                    for (const auto& tk : r.takes) {
                        updateNextTakeIdFromId(tempProject, tk.takeId);
                        for (const auto& note : tk.midiNotes) {
                            updateNextNoteIdFromId(tempProject, note.id);
                        }
                        for (const auto& ctrl : tk.controllerEvents) {
                            updateNextControllerIdFromId(tempProject, ctrl.id);
                        }
                    }
                }
                for (const auto& fx : track.inserts) {
                    updateNextInsertIdFromId(tempProject, fx.id);
                }
                for (const auto& lane : track.automationLanes) {
                    for (const auto& pt : lane.points) {
                        updateNextAutomationPointIdFromId(tempProject, pt.id);
                    }
                }
            }
            
            // Set project runtime paths first so path validation below anchors correctly (S-4)
            tempProject.projectFilePath = mPath;
            tempProject.sandboxProjectRoot = project.sandboxProjectRoot;
            
            // Validate and clean each audio region file reference
            for (auto& track : tempProject.tracks) {
                if (track.type == TrackType::Audio) {
                    for (auto& r : track.regions) {
                        if (r.type == RegionType::Audio) {
                            juce::File resolved;
                            if (!isPathSafe(r.fileReference, tempProject, resolved, true)) {
                                mErrorMsg = "Security Violation (SEC2): Path is outside project root or unsafe: '" + r.fileReference + "'.";
                                return false;
                            }
                            r.fileReference = resolved.getFullPathName().toStdString();
                        }
                    }
                }
            }

            // Validate VST3 plugins if engine is provided
            if (mEngine != nullptr) {
                for (const auto& track : tempProject.tracks) {
                    for (const auto& fx : track.inserts) {
                        if (fx.type == EffectType::VstPlugin) {
                            if (!mEngine->validatePlugin(fx.pluginName, fx.pluginPath, mErrorMsg)) {
                                return false;
                            }
                        }
                    }
                }
            }
            
            project = std::move(tempProject);
            return true;
        }
        mErrorMsg = "Failed to open input stream for project file: '" + mPath + "'.";
        return false;
    }
    
    bool undo(ProjectState&) override { return true; }
    std::string getName() const override { return "Load Project"; }
    bool shouldClearUndoHistory() const override { return true; }
    
private:
    std::string mPath;
    AudioEngine* mEngine;
};

class RenderToFileCommand : public DescriptiveCommand {
public:
    RenderToFileCommand(std::string filePath, double startBeat, double endBeat, int sampleRate, int bitDepth)
        : mFilePath(filePath), mStartBeat(startBeat), mEndBeat(endBeat), mSampleRate(sampleRate), mBitDepth(bitDepth) {}

    bool execute(ProjectState& project) override {
        // F15: Clamp sample rate and bit depth to standard sets, and cap render duration/beats
        if (mSampleRate != 22050 && mSampleRate != 32000 && mSampleRate != 44100 &&
            mSampleRate != 48000 && mSampleRate != 88200 && mSampleRate != 96000 &&
            mSampleRate != 176400 && mSampleRate != 192000) {
            mSampleRate = 44100;
        }
        if (mBitDepth != 16 && mBitDepth != 24 && mBitDepth != 32) {
            mBitDepth = 16;
        }
        double bpm = project.bpm;
        if (bpm <= 0.0) bpm = 120.0;
        double durationSeconds = (mEndBeat - mStartBeat) * (60.0 / bpm);
        if (durationSeconds > 1200.0) {
            mErrorMsg = "Render duration (" + std::to_string(durationSeconds) + "s) exceeds the maximum allowed limit of 1200s.";
            return false;
        }
        if ((mEndBeat - mStartBeat) > 4000.0) {
            mErrorMsg = "Render length (" + std::to_string(mEndBeat - mStartBeat) + " beats) exceeds the maximum allowed limit of 4000 beats.";
            return false;
        }

        if (mStartBeat >= mEndBeat) {
            mErrorMsg = "Render start beat (" + std::to_string(mStartBeat) + ") must be less than end beat (" + std::to_string(mEndBeat) + ").";
            return false;
        }
        juce::File file(mFilePath);
        // Never follow a pre-planted symlink at the render target (defect S3 /
        // SEC4); mirrors the recording-path and save-path guards.
        if (file.isSymbolicLink()) {
            mErrorMsg = "Security Violation (S3): Render output path is a symbolic link. Render aborted.";
            return false;
        }
        if (file.existsAsFile()) {
            createBackup(file);
            file.deleteFile();
        }
        std::unique_ptr<juce::FileOutputStream> out(file.createOutputStream());
        if (!out) {
            mErrorMsg = "Failed to create or open output file stream: '" + mFilePath + "'.";
            return false;
        }
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> writer(
            wav.createWriterFor(out.release(), mSampleRate, 2, mBitDepth, {}, 0)
        );
        if (!writer) {
            mErrorMsg = "Failed to initialize WAV writer for file: '" + mFilePath + "'.";
            return false;
        }
        AudioEngine offlineEngine;
        offlineEngine.mIsOffline = true;
        int blockSize = 512;
        offlineEngine.prepareToPlay(mSampleRate, blockSize);
        offlineEngine.setBpm(project.bpm);
        offlineEngine.setMasterVolumeDb(project.masterVolumeDb);
        offlineEngine.setPlayheadBeats(mStartBeat);
        offlineEngine.setPlaying(true);
        bool tracksSync = syncEngineTracks(project, offlineEngine, &mErrorMsg);
        if (!tracksSync) {
            return false;
        }
        syncEngineMidiNotes(project, offlineEngine);
        offlineEngine.setTestOscillatorFrequency(0.0f);
        juce::AudioBuffer<float> inputBuffer(2, blockSize);
        inputBuffer.clear();
        juce::AudioBuffer<float> buffer(2, blockSize);
        juce::MidiBuffer midiMessages;
        double currentBeat = mStartBeat;
        float maxMag = 0.0f;
        while (currentBeat < mEndBeat) {
            offlineEngine.processBlock(inputBuffer, buffer, midiMessages);
            maxMag = std::max(maxMag, buffer.getMagnitude(0, blockSize));
            if (!writer->writeFromAudioSampleBuffer(buffer, 0, blockSize)) {
                mErrorMsg = "Failed to write audio data to file: '" + mFilePath + "'.";
                return false;
            }
            currentBeat = offlineEngine.getPlayheadBeats();
        }
        return true;
    }

    bool undo(ProjectState&) override { return true; }
    std::string getName() const override { return "Render to File"; }

private:
    std::string mFilePath;
    double mStartBeat{0.0}, mEndBeat{4.0};
    int mSampleRate{44100}, mBitDepth{16};
};

class ExportMidiFileCommand : public DescriptiveCommand {
public:
    ExportMidiFileCommand(std::string filePath)
        : mFilePath(filePath) {}

    bool execute(ProjectState& project) override {
        juce::File file(mFilePath);
        if (file.isSymbolicLink()) {
            mErrorMsg = "Security Violation (S3): Export output path is a symbolic link. Export aborted.";
            return false;
        }
        if (file.existsAsFile()) {
            createBackup(file);
            file.deleteFile();
        }
        
        std::unique_ptr<juce::FileOutputStream> out(file.createOutputStream());
        if (!out || !out->openedOk()) {
            mErrorMsg = "Failed to create or open output file stream: '" + mFilePath + "'.";
            return false;
        }
        
        juce::MidiFile mf;
        mf.setTicksPerQuarterNote(960);
        
        // Track 0 is the tempo / time signature track
        juce::MidiMessageSequence tempoTrack;
        tempoTrack.addEvent(juce::MidiMessage::tempoMetaEvent(60000000.0 / project.bpm), 0.0);
        tempoTrack.addEvent(juce::MidiMessage::timeSignatureMetaEvent(project.timeSignatureNumerator, project.timeSignatureDenominator), 0.0);
        mf.addTrack(tempoTrack);
        
        int trackIdx = 0;
        for (const auto& track : project.tracks) {
            if (track.type != TrackType::Midi && track.type != TrackType::Drummer) {
                continue;
            }
            
            juce::MidiMessageSequence trackSeq;
            trackSeq.addEvent(juce::MidiMessage::textMetaEvent(3, track.name), 0.0);
            
            // Assign channel 10 for Drummer tracks, and track-specific MIDI channels 1-16 (skipping 10) for others
            int midiChannel = 1;
            if (track.type == TrackType::Drummer) {
                midiChannel = 10;
            } else {
                int dynamicChan = 1 + (trackIdx % 15);
                if (dynamicChan >= 10) {
                    dynamicChan++;
                }
                midiChannel = dynamicChan;
            }
            trackIdx++;
            
            for (const auto& region : track.regions) {
                double regionStart = region.startBeat;
                for (const auto& note : region.midiNotes) {
                    double noteStartProject = regionStart + note.startBeat;
                    double noteEndProject = noteStartProject + note.lengthBeats;
                    
                    juce::uint8 velocityByte = static_cast<juce::uint8>(juce::jlimit(0, 127, static_cast<int>(note.velocity * 127.0f)));
                    
                    auto noteOn = juce::MidiMessage::noteOn(midiChannel, note.pitch, velocityByte);
                    noteOn.setTimeStamp(noteStartProject * 960.0);
                    trackSeq.addEvent(noteOn);
                    
                    auto noteOff = juce::MidiMessage::noteOff(midiChannel, note.pitch);
                    noteOff.setTimeStamp(noteEndProject * 960.0);
                    trackSeq.addEvent(noteOff);
                    
                    // Export the note's lyric as a standard Lyric Meta Event (Type 0x05)
                    if (!note.lyric.empty()) {
                        auto lyricMsg = juce::MidiMessage::textMetaEvent(5, note.lyric);
                        lyricMsg.setTimeStamp(noteStartProject * 960.0);
                        trackSeq.addEvent(lyricMsg);
                    }
                }
                for (const auto& evt : region.controllerEvents) {
                    double evtTimeProject = regionStart + evt.beat;
                    if (evt.type == 0) { // CC
                        auto msg = juce::MidiMessage::controllerEvent(midiChannel, evt.num, static_cast<int>(evt.value));
                        msg.setTimeStamp(evtTimeProject * 960.0);
                        trackSeq.addEvent(msg);
                    } else if (evt.type == 1) { // PitchBend
                        int pbVal = static_cast<int>((evt.value + 1.0f) * 8191.5f);
                        pbVal = std::clamp(pbVal, 0, 16383);
                        auto msg = juce::MidiMessage::pitchWheel(midiChannel, pbVal);
                        msg.setTimeStamp(evtTimeProject * 960.0);
                        trackSeq.addEvent(msg);
                    }
                }
            }
            
            trackSeq.updateMatchedPairs();
            mf.addTrack(trackSeq);
        }
        
        if (!mf.writeTo(*out)) {
            mErrorMsg = "Failed to write MIDI data to file: '" + mFilePath + "'.";
            return false;
        }
        
        return true;
    }

    bool undo(ProjectState&) override { return true; }
    std::string getName() const override { return "Export MIDI File"; }

private:
    std::string mFilePath;
};

class SetProjectKeyCommand : public Command {
public:
    SetProjectKeyCommand(std::string keyRoot, std::string keyScale)
        : mNewRoot(keyRoot), mNewScale(keyScale) {}

    bool execute(ProjectState& project) override {
        mOldRoot = project.keyRoot;
        mOldScale = project.keyScale;
        project.keyRoot = mNewRoot;
        project.keyScale = mNewScale;
        return true;
    }

    bool undo(ProjectState& project) override {
        project.keyRoot = mOldRoot;
        project.keyScale = mOldScale;
        return true;
    }

    std::string getName() const override { return "Set Project Key"; }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return false; }

private:
    std::string mNewRoot;
    std::string mNewScale;
    std::string mOldRoot{"C"};
    std::string mOldScale{"major"};
};

inline void parseSyllable(const std::string& rawLyric, std::string& syllabic, std::string& cleanText) {
    if (rawLyric.empty()) {
        syllabic = "";
        cleanText = "";
        return;
    }
    bool startsWithHyphen = (rawLyric.front() == '-');
    bool endsWithHyphen = (rawLyric.back() == '-');
    
    if (startsWithHyphen && endsWithHyphen) {
        syllabic = "middle";
        cleanText = (rawLyric.length() > 2) ? rawLyric.substr(1, rawLyric.length() - 2) : "";
    } else if (startsWithHyphen) {
        syllabic = "end";
        cleanText = rawLyric.substr(1);
    } else if (endsWithHyphen) {
        syllabic = "begin";
        cleanText = rawLyric.substr(0, rawLyric.length() - 1);
    } else {
        syllabic = "single";
        cleanText = rawLyric;
    }
}

class ExportMusicXmlCommand : public DescriptiveCommand {
public:
    ExportMusicXmlCommand(std::string filePath, std::string trackId = "")
        : mFilePath(filePath), mTrackId(trackId) {}

    static std::string generateMusicXml(const ProjectState& project, const std::string& trackId, std::string& errorMsg) {
        std::vector<const Track*> tracksToExport;
        if (!trackId.empty()) {
            const Track* matchedTrack = nullptr;
            for (const auto& t : project.tracks) {
                if (t.id == trackId) {
                    matchedTrack = &t;
                    break;
                }
            }
            if (!matchedTrack) {
                errorMsg = "Track with ID '" + trackId + "' does not exist.";
                return "";
            }
            if (matchedTrack->type != TrackType::Midi && matchedTrack->type != TrackType::Drummer) {
                errorMsg = "Track with ID '" + trackId + "' is not a MIDI or Drummer track.";
                return "";
            }
            tracksToExport.push_back(matchedTrack);
        } else {
            for (const auto& t : project.tracks) {
                if (t.type == TrackType::Midi || t.type == TrackType::Drummer) {
                    tracksToExport.push_back(&t);
                }
            }
        }

        if (tracksToExport.empty()) {
            errorMsg = "No MIDI or Drummer tracks found to export.";
            return "";
        }

        std::unique_ptr<juce::XmlElement> score = std::make_unique<juce::XmlElement>("score-partwise");
        score->setAttribute("version", "4.0");

        juce::XmlElement* partList = score->createNewChildElement("part-list");
        for (const auto* t : tracksToExport) {
            juce::XmlElement* scorePart = partList->createNewChildElement("score-part");
            scorePart->setAttribute("id", "P" + t->id);
            juce::XmlElement* partName = scorePart->createNewChildElement("part-name");
            partName->addTextElement(t->name);
            
            juce::String nameStr(t->name);
            if (nameStr.startsWith("MIDI Track") || nameStr.startsWith("Audio Track") || 
                nameStr.startsWith("Drummer Track") || nameStr.startsWith("Track") || nameStr.isEmpty()) {
                partName->setAttribute("print-object", "no");
            }
        }

        double beatsPerMeasure = calculateBeatsPerMeasure(project.timeSignatureNumerator, project.timeSignatureDenominator);

        double maxEndBeat = 4.0;
        for (const auto* t : tracksToExport) {
            for (const auto& region : t->regions) {
                for (const auto& note : region.midiNotes) {
                    double end = region.startBeat + note.startBeat + note.lengthBeats;
                    if (end > maxEndBeat) maxEndBeat = end;
                }
            }
        }

        double totalBeats = quantizeToGrid(maxEndBeat, beatsPerMeasure);
        if (totalBeats < maxEndBeat) {
            totalBeats += beatsPerMeasure;
        }
        
        // Hard cap at 4000 measures to prevent infinite loop / memory exhaustion
        const double maxAllowedBeats = 4000.0 * beatsPerMeasure;
        if (totalBeats > maxAllowedBeats) {
            totalBeats = maxAllowedBeats;
        }

        int fifths = getFifthsForKey(project.keyRoot, project.keyScale);

        for (const auto* t : tracksToExport) {
            juce::XmlElement* part = score->createNewChildElement("part");
            part->setAttribute("id", "P" + t->id);

            double pitchSum = 0.0;
            int noteCount = 0;
            for (const auto& region : t->regions) {
                for (const auto& note : region.midiNotes) {
                    pitchSum += note.pitch;
                    noteCount++;
                }
            }
            bool isBass = (noteCount > 0 && (pitchSum / noteCount) < 57.0);

            struct LocalNote {
                int pitch;
                double start;
                double end;
                bool tieStart;
                bool tieStop;
                std::string lyric;
                bool isMelisma{false};
            };

            int measureNumber = 1;
            double mStart = 0.0;
            while (mStart < totalBeats && measureNumber <= 4000) {
                double mEnd = mStart + beatsPerMeasure;
                juce::XmlElement* measure = part->createNewChildElement("measure");
                measure->setAttribute("number", std::to_string(measureNumber));

                if (measureNumber == 1) {
                    juce::XmlElement* attrs = measure->createNewChildElement("attributes");
                    attrs->createNewChildElement("divisions")->addTextElement("24");

                    juce::XmlElement* key = attrs->createNewChildElement("key");
                    key->createNewChildElement("fifths")->addTextElement(std::to_string(fifths));
                    key->createNewChildElement("mode")->addTextElement(project.keyScale);

                    juce::XmlElement* time = attrs->createNewChildElement("time");
                    time->createNewChildElement("beats")->addTextElement(std::to_string(project.timeSignatureNumerator));
                    time->createNewChildElement("beat-type")->addTextElement(std::to_string(project.timeSignatureDenominator));

                    juce::XmlElement* clef = attrs->createNewChildElement("clef");
                    if (isBass) {
                        clef->createNewChildElement("sign")->addTextElement("F");
                        clef->createNewChildElement("line")->addTextElement("4");
                    } else {
                        clef->createNewChildElement("sign")->addTextElement("G");
                        clef->createNewChildElement("line")->addTextElement("2");
                    }
                }

                std::vector<LocalNote> localNotes;
                for (const auto& region : t->regions) {
                    for (const auto& note : region.midiNotes) {
                        double noteStart = region.startBeat + note.startBeat;
                        double noteEnd = noteStart + note.lengthBeats;

                        double qStart = quantizeToGrid(noteStart, 0.25);
                        double qEnd = quantizeToGrid(noteEnd, 0.25);
                        if (qEnd <= qStart) qEnd = qStart + 0.25;

                        if (qEnd > mStart && qStart < mEnd) {
                            LocalNote ln;
                            ln.pitch = note.pitch;
                            ln.start = std::max(qStart - mStart, 0.0);
                            ln.end = std::min(qEnd - mStart, beatsPerMeasure);
                            ln.tieStop = (qStart < mStart);
                            ln.tieStart = (qEnd > mEnd);
                            ln.lyric = note.lyric;
                            ln.isMelisma = note.isMelisma;
                            localNotes.push_back(ln);
                        }
                    }
                }

                std::sort(localNotes.begin(), localNotes.end(), [](const LocalNote& a, const LocalNote& b) {
                    if (a.start != b.start) return a.start < b.start;
                    return a.pitch > b.pitch;
                });

                std::vector<double> uniqueStarts;
                for (const auto& ln : localNotes) {
                    if (uniqueStarts.empty() || uniqueStarts.back() != ln.start) {
                        uniqueStarts.push_back(ln.start);
                    }
                }

                double localLastEnd = 0.0;
                for (size_t i = 0; i < uniqueStarts.size(); ++i) {
                    double currStart = uniqueStarts[i];

                    std::vector<LocalNote> group;
                    double shortestEnd = 999999.0;
                    for (const auto& ln : localNotes) {
                        if (ln.start == currStart) {
                            group.push_back(ln);
                            if (ln.end < shortestEnd) shortestEnd = ln.end;
                        }
                    }

                    double nextStart = (i + 1 < uniqueStarts.size()) ? uniqueStarts[i + 1] : beatsPerMeasure;
                    double chordDur = std::min(shortestEnd - currStart, nextStart - currStart);
                    if (chordDur < 0.25) chordDur = 0.25;
                    if (currStart + chordDur > beatsPerMeasure) chordDur = beatsPerMeasure - currStart;

                    if (currStart > localLastEnd) {
                        double restDur = currStart - localLastEnd;
                        int restDivs = static_cast<int>(std::round(restDur * 24.0));
                        if (restDivs > 0) {
                            juce::XmlElement* noteNode = measure->createNewChildElement("note");
                            noteNode->createNewChildElement("rest");
                            noteNode->createNewChildElement("duration")->addTextElement(std::to_string(restDivs));
                            noteNode->createNewChildElement("type")->addTextElement(getNoteType(restDivs));
                            if (restDivs == 9 || restDivs == 18 || restDivs == 36 || restDivs == 72 || restDivs == 144) {
                                noteNode->createNewChildElement("dot");
                            }
                        }
                    }

                    int chordDivs = static_cast<int>(std::round(chordDur * 24.0));
                    for (size_t g = 0; g < group.size(); ++g) {
                        const auto& ln = group[g];
                        juce::XmlElement* noteNode = measure->createNewChildElement("note");
                        if (g > 0) {
                            noteNode->createNewChildElement("chord");
                        }

                        juce::XmlElement* pitchNode = noteNode->createNewChildElement("pitch");
                        std::string step;
                        int alter = 0;
                        int octave = 0;
                        getPitchSpelling(ln.pitch, fifths, step, alter, octave);

                        pitchNode->createNewChildElement("step")->addTextElement(step);
                        if (alter != 0) {
                            pitchNode->createNewChildElement("alter")->addTextElement(std::to_string(alter));
                        }
                        pitchNode->createNewChildElement("octave")->addTextElement(std::to_string(octave));

                        noteNode->createNewChildElement("duration")->addTextElement(std::to_string(chordDivs));
                        noteNode->createNewChildElement("voice")->addTextElement("1");
                        noteNode->createNewChildElement("type")->addTextElement(getNoteType(chordDivs));
                        if (chordDivs == 9 || chordDivs == 18 || chordDivs == 36 || chordDivs == 72 || chordDivs == 144) {
                            noteNode->createNewChildElement("dot");
                        }

                        if (ln.tieStop) {
                            juce::XmlElement* tie = noteNode->createNewChildElement("tie");
                            tie->setAttribute("type", "stop");
                        }
                        if (ln.tieStart) {
                            juce::XmlElement* tie = noteNode->createNewChildElement("tie");
                            tie->setAttribute("type", "start");
                        }

                        if (ln.tieStop || ln.tieStart) {
                            juce::XmlElement* notations = noteNode->createNewChildElement("notations");
                            if (ln.tieStop) {
                                juce::XmlElement* tied = notations->createNewChildElement("tied");
                                tied->setAttribute("type", "stop");
                            }
                            if (ln.tieStart) {
                                juce::XmlElement* tied = notations->createNewChildElement("tied");
                                tied->setAttribute("type", "start");
                            }
                        }

                        if (!ln.tieStop) {
                            if (!ln.lyric.empty()) {
                                std::string syllabic;
                                std::string cleanText;
                                parseSyllable(ln.lyric, syllabic, cleanText);
                                
                                juce::XmlElement* lyricNode = noteNode->createNewChildElement("lyric");
                                lyricNode->createNewChildElement("syllabic")->addTextElement(syllabic);
                                lyricNode->createNewChildElement("text")->addTextElement(cleanText);
                            } else if (ln.isMelisma) {
                                juce::XmlElement* lyricNode = noteNode->createNewChildElement("lyric");
                                lyricNode->createNewChildElement("extend");
                            }
                        }
                    }

                    localLastEnd = currStart + chordDur;
                }

                if (localLastEnd < beatsPerMeasure) {
                    double restDur = beatsPerMeasure - localLastEnd;
                    int restDivs = static_cast<int>(std::round(restDur * 24.0));
                    if (restDivs > 0) {
                        juce::XmlElement* noteNode = measure->createNewChildElement("note");
                        noteNode->createNewChildElement("rest");
                        noteNode->createNewChildElement("duration")->addTextElement(std::to_string(restDivs));
                        noteNode->createNewChildElement("type")->addTextElement(getNoteType(restDivs));
                        if (restDivs == 9 || restDivs == 18 || restDivs == 36 || restDivs == 72 || restDivs == 144) {
                            noteNode->createNewChildElement("dot");
                        }
                    }
                }

                mStart = mEnd;
                measureNumber++;
            }
        }

        std::string xmlHeader = R"(<?xml version="1.0" encoding="UTF-8" standalone="no"?>
<!DOCTYPE score-partwise PUBLIC
    "-//Recordare//DTD MusicXML 4.0 Partwise//EN"
    "http://www.musicxml.org/dtds/partwise.dtd">
)";
        std::string xmlBody = score->toString(juce::XmlElement::TextFormat().withoutHeader()).toStdString();
        return xmlHeader + xmlBody;
    }

    bool execute(ProjectState& project) override {
        juce::File file(mFilePath);
        if (file.isSymbolicLink()) {
            mErrorMsg = "Security Violation (S3): Export output path is a symbolic link. Export aborted.";
            return false;
        }
        if (file.existsAsFile()) {
            createBackup(file);
            file.deleteFile();
        }

        std::unique_ptr<juce::FileOutputStream> out(file.createOutputStream());
        if (!out || !out->openedOk()) {
            mErrorMsg = "Failed to create or open output file stream: '" + mFilePath + "'.";
            return false;
        }

        std::string xml = generateMusicXml(project, mTrackId, mErrorMsg);
        if (xml.empty()) {
            return false;
        }

        out->write(xml.data(), xml.size());
        return true;
    }

    bool undo(ProjectState&) override { return true; }
    std::string getName() const override { return "Export MusicXML File"; }

private:
    std::string mFilePath;
    std::string mTrackId;
};

// ==========================================
// 8. AUTOMATION COMMANDS
// ==========================================

class AddAutomationPointCommand : public DescriptiveCommand {
public:
    AddAutomationPointCommand(std::string trackId, std::string parameterId, double beat, float value, std::string id = "")
        : mTrackId(trackId), mParameterId(parameterId), mBeat(beat), mValue(value), mId(id) {}

    bool execute(ProjectState& project) override {
        auto* track = findTrack(project, mTrackId);
        if (!track) {
            mErrorMsg = "Track with ID '" + mTrackId + "' does not exist. Available track IDs: " + getTrackIdsList(project) + ".";
            return false;
        }

        // If ID is empty, auto-generate one
        if (mId.empty()) {
            mId = "ap_" + std::to_string(project.nextAutomationPointId++);
        } else {
            updateNextAutomationPointIdFromId(project, mId);
        }

        // Find or create lane
        AutomationLane* targetLane = nullptr;
        for (auto& lane : track->automationLanes) {
            if (lane.parameterId == mParameterId) {
                targetLane = &lane;
                break;
            }
        }
        if (!targetLane) {
            track->automationLanes.push_back({mParameterId, {}});
            targetLane = &track->automationLanes.back();
            mCreatedLane = true;
        } else {
            mCreatedLane = false;
        }

        // Check if ID already exists in this lane
        for (const auto& pt : targetLane->points) {
            if (pt.id == mId) {
                mErrorMsg = "Automation point with ID '" + mId + "' already exists.";
                // Revert generator state if we auto-created
                if (mId.rfind("ap_", 0) == 0) {
                    try {
                        int num = std::stoi(mId.substr(3));
                        if (project.nextAutomationPointId == num + 1) {
                            project.nextAutomationPointId--;
                        }
                    } catch(...) {}
                }
                return false;
            }
        }

        // Insert point and sort points by beat
        targetLane->points.push_back({mId, mBeat, mValue});
        std::sort(targetLane->points.begin(), targetLane->points.end(), [](const AutomationPoint& a, const AutomationPoint& b) {
            return a.beat < b.beat;
        });

        return true;
    }

    bool undo(ProjectState& project) override {
        auto* track = findTrack(project, mTrackId);
        if (!track) return false;

        for (auto it = track->automationLanes.begin(); it != track->automationLanes.end(); ++it) {
            if (it->parameterId == mParameterId) {
                auto& points = it->points;
                auto ptIt = std::find_if(points.begin(), points.end(), [this](const AutomationPoint& p) {
                    return p.id == mId;
                });
                if (ptIt != points.end()) {
                    points.erase(ptIt);
                    if (mCreatedLane && points.empty()) {
                        track->automationLanes.erase(it);
                    }
                    return true;
                }
                break;
            }
        }
        return false;
    }

    std::string getName() const override { return "Add Automation Point"; }
    std::string getCreatedId() const override { return mId; }

private:
    std::string mTrackId;
    std::string mParameterId;
    double mBeat;
    float mValue;
    std::string mId;
    bool mCreatedLane{false};
};

class MoveAutomationPointCommand : public DescriptiveCommand {
public:
    MoveAutomationPointCommand(std::string trackId, std::string parameterId, std::string pointId, double newBeat, float newValue)
        : mTrackId(trackId), mParameterId(parameterId), mPointId(pointId), mNewBeat(newBeat), mNewValue(newValue) {}

    bool execute(ProjectState& project) override {
        auto* track = findTrack(project, mTrackId);
        if (!track) {
            mErrorMsg = "Track with ID '" + mTrackId + "' does not exist.";
            return false;
        }

        for (auto& lane : track->automationLanes) {
            if (lane.parameterId == mParameterId) {
                for (auto& pt : lane.points) {
                    if (pt.id == mPointId) {
                        mOldBeat = pt.beat;
                        mOldValue = pt.value;
                        pt.beat = mNewBeat;
                        pt.value = mNewValue;

                        // Re-sort points
                        std::sort(lane.points.begin(), lane.points.end(), [](const AutomationPoint& a, const AutomationPoint& b) {
                            return a.beat < b.beat;
                        });
                        return true;
                    }
                }
                mErrorMsg = "Automation point with ID '" + mPointId + "' does not exist in lane '" + mParameterId + "'.";
                return false;
            }
        }
        mErrorMsg = "Automation lane '" + mParameterId + "' does not exist on track '" + mTrackId + "'.";
        return false;
    }

    bool undo(ProjectState& project) override {
        auto* track = findTrack(project, mTrackId);
        if (!track) return false;

        for (auto& lane : track->automationLanes) {
            if (lane.parameterId == mParameterId) {
                for (auto& pt : lane.points) {
                    if (pt.id == mPointId) {
                        pt.beat = mOldBeat;
                        pt.value = mOldValue;

                        // Re-sort points
                        std::sort(lane.points.begin(), lane.points.end(), [](const AutomationPoint& a, const AutomationPoint& b) {
                            return a.beat < b.beat;
                        });
                        return true;
                    }
                }
                break;
            }
        }
        return false;
    }

    std::string getName() const override { return "Move Automation Point"; }

private:
    std::string mTrackId;
    std::string mParameterId;
    std::string mPointId;
    double mNewBeat;
    float mNewValue;
    double mOldBeat{0.0};
    float mOldValue{0.0f};
};

class DeleteAutomationPointCommand : public DescriptiveCommand {
public:
    DeleteAutomationPointCommand(std::string trackId, std::string parameterId, std::string pointId)
        : mTrackId(trackId), mParameterId(parameterId), mPointId(pointId) {}

    bool execute(ProjectState& project) override {
        auto* track = findTrack(project, mTrackId);
        if (!track) {
            mErrorMsg = "Track with ID '" + mTrackId + "' does not exist.";
            return false;
        }

        for (auto& lane : track->automationLanes) {
            if (lane.parameterId == mParameterId) {
                auto it = std::find_if(lane.points.begin(), lane.points.end(), [this](const AutomationPoint& p) {
                    return p.id == mPointId;
                });
                if (it != lane.points.end()) {
                    mOldBeat = it->beat;
                    mOldValue = it->value;
                    lane.points.erase(it);
                    return true;
                }
                mErrorMsg = "Automation point with ID '" + mPointId + "' does not exist in lane '" + mParameterId + "'.";
                return false;
            }
        }
        mErrorMsg = "Automation lane '" + mParameterId + "' does not exist on track '" + mTrackId + "'.";
        return false;
    }

    bool undo(ProjectState& project) override {
        auto* track = findTrack(project, mTrackId);
        if (!track) return false;

        for (auto& lane : track->automationLanes) {
            if (lane.parameterId == mParameterId) {
                lane.points.push_back({mPointId, mOldBeat, mOldValue});
                std::sort(lane.points.begin(), lane.points.end(), [](const AutomationPoint& a, const AutomationPoint& b) {
                    return a.beat < b.beat;
                });
                return true;
            }
        }
        return false;
    }

    std::string getName() const override { return "Delete Automation Point"; }

private:
    std::string mTrackId;
    std::string mParameterId;
    std::string mPointId;
    double mOldBeat{0.0};
    float mOldValue{0.0f};
};

// F19: Set Track Automation Mode
class SetTrackAutomationModeCommand : public DescriptiveCommand {
public:
    SetTrackAutomationModeCommand(std::string trackId, TrackAutomationMode mode)
        : mTrackId(trackId), mNewMode(mode) {}

    SetTrackAutomationModeCommand(std::string trackId, std::string modeStr)
        : mTrackId(trackId), mNewMode(stringToTrackAutomationMode(modeStr)) {}

    bool execute(ProjectState& project) override {
        auto* track = findTrack(project, mTrackId);
        if (!track) {
            mErrorMsg = "Track with ID '" + mTrackId + "' does not exist.";
            return false;
        }

        mPreviousMode = track->automationMode;
        track->automationMode = mNewMode;
        return true;
    }

    bool undo(ProjectState& project) override {
        auto* track = findTrack(project, mTrackId);
        if (!track) return false;

        track->automationMode = mPreviousMode;
        return true;
    }

    std::string getName() const override { return "Set Track Automation Mode"; }

private:
    std::string mTrackId;
    TrackAutomationMode mNewMode{TrackAutomationMode::Read};
    TrackAutomationMode mPreviousMode{TrackAutomationMode::Read};
};

inline std::vector<AutomationPoint> thinAutomationPoints(const std::vector<AutomationPoint>& rawPoints, float epsilon = 0.001f) {
    if (rawPoints.size() <= 2) return rawPoints;

    std::vector<AutomationPoint> result;
    result.push_back(rawPoints.front());

    for (size_t i = 1; i < rawPoints.size() - 1; ++i) {
        const auto& prev = result.back();
        const auto& curr = rawPoints[i];
        const auto& next = rawPoints[i + 1];

        double dtTotal = next.beat - prev.beat;
        if (std::abs(dtTotal) < 1e-9) continue;

        double tRatio = (curr.beat - prev.beat) / dtTotal;
        float interpolatedValue = prev.value + static_cast<float>(tRatio * (next.value - prev.value));

        if (std::abs(curr.value - interpolatedValue) > epsilon) {
            result.push_back(curr);
        }
    }

    result.push_back(rawPoints.back());
    return result;
}

// F19: Write Automation Gesture (committed on release/stop as one undoable command)
class WriteAutomationGestureCommand : public DescriptiveCommand {
public:
    WriteAutomationGestureCommand(std::string trackId, std::string parameterId, std::vector<AutomationPoint> points, float epsilon = 0.001f)
        : mTrackId(trackId), mParameterId(parameterId), mNewPoints(thinAutomationPoints(points, epsilon)) {}

    bool execute(ProjectState& project) override {
        auto* track = findTrack(project, mTrackId);
        if (!track) {
            mErrorMsg = "Track with ID '" + mTrackId + "' does not exist.";
            return false;
        }

        if (mNewPoints.empty()) {
            mErrorMsg = "Cannot write empty automation gesture.";
            return false;
        }

        AutomationLane* targetLane = nullptr;
        for (auto& lane : track->automationLanes) {
            if (lane.parameterId == mParameterId) {
                targetLane = &lane;
                break;
            }
        }
        if (!targetLane) {
            track->automationLanes.push_back({mParameterId, {}});
            targetLane = &track->automationLanes.back();
            mCreatedLane = true;
        } else {
            mCreatedLane = false;
        }

        mPreviousPoints = targetLane->points;

        for (auto& pt : mNewPoints) {
            if (pt.id.empty()) {
                pt.id = "ap_" + std::to_string(project.nextAutomationPointId++);
            } else {
                updateNextAutomationPointIdFromId(project, pt.id);
            }
        }

        double startBeat = mNewPoints.front().beat;
        double endBeat = mNewPoints.back().beat;

        std::vector<AutomationPoint> updatedLanePoints;
        for (const auto& pt : targetLane->points) {
            if (pt.beat < startBeat - 1e-6 || pt.beat > endBeat + 1e-6) {
                updatedLanePoints.push_back(pt);
            }
        }

        updatedLanePoints.insert(updatedLanePoints.end(), mNewPoints.begin(), mNewPoints.end());
        std::sort(updatedLanePoints.begin(), updatedLanePoints.end(), [](const AutomationPoint& a, const AutomationPoint& b) {
            return a.beat < b.beat;
        });

        targetLane->points = updatedLanePoints;
        return true;
    }

    bool undo(ProjectState& project) override {
        auto* track = findTrack(project, mTrackId);
        if (!track) return false;

        for (auto it = track->automationLanes.begin(); it != track->automationLanes.end(); ++it) {
            if (it->parameterId == mParameterId) {
                if (mCreatedLane && mPreviousPoints.empty()) {
                    track->automationLanes.erase(it);
                } else {
                    it->points = mPreviousPoints;
                }
                return true;
            }
        }
        return false;
    }

    std::string getName() const override { return "Write Automation Gesture"; }

private:
    std::string mTrackId;
    std::string mParameterId;
    std::vector<AutomationPoint> mNewPoints;
    std::vector<AutomationPoint> mPreviousPoints;
    bool mCreatedLane{false};
};

class SetDrummerTrackParamsCommand : public DescriptiveCommand {
public:
    SetDrummerTrackParamsCommand(AudioEngine* engine, std::string trackId, std::string style, float intensity, float complexity)
        : mEngine(engine), mTrackId(trackId), mStyle(style), mIntensity(intensity), mComplexity(complexity) {}

    bool execute(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track || track->type != TrackType::Drummer) {
            mErrorMsg = "Track with ID '" + mTrackId + "' is not a Drummer track.";
            return false;
        }
        mOldStyle = track->drummerStyle;
        mOldIntensity = track->drummerIntensity;
        mOldComplexity = track->drummerComplexity;
        mOldRegions = track->regions;
        track->drummerStyle = mStyle;
        track->drummerIntensity = std::clamp(mIntensity, 0.0f, 1.0f);
        track->drummerComplexity = std::clamp(mComplexity, 0.0f, 1.0f);
        regenerateTrackRegions(track, project);
        if (mEngine != nullptr) {
            if (!syncEngineTracks(project, *mEngine, &mErrorMsg)) {
                track->drummerStyle = mOldStyle;
                track->drummerIntensity = mOldIntensity;
                track->drummerComplexity = mOldComplexity;
                track->regions = mOldRegions;
                return false;
            }
            syncEngineMidiNotes(project, *mEngine);
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) return false;
        track->drummerStyle = mOldStyle;
        track->drummerIntensity = mOldIntensity;
        track->drummerComplexity = mOldComplexity;
        track->regions = mOldRegions;
        if (mEngine != nullptr) {
            syncEngineTracks(project, *mEngine);
            syncEngineMidiNotes(project, *mEngine);
        }
        return true;
    }

    std::string getName() const override { return "Set Drummer Params"; }

private:
    void regenerateTrackRegions(Track* track, ProjectState& project) {
        for (auto& region : track->regions) {
            if (region.type == RegionType::Midi) {
                region.midiNotes = DrummerPatternEngine::generate(
                    track->drummerStyle, track->drummerIntensity, track->drummerComplexity,
                    region.lengthBeats, project.nextNoteId
                );
            }
        }
    }

    AudioEngine* mEngine;
    std::string mTrackId;
    std::string mStyle;
    float mIntensity;
    float mComplexity;

    std::string mOldStyle;
    float mOldIntensity{0.5f};
    float mOldComplexity{0.5f};
    std::vector<Region> mOldRegions;
};

class GenerateDrummerPatternCommand : public DescriptiveCommand {
public:
    GenerateDrummerPatternCommand(AudioEngine* engine, std::string trackId, std::string regionId, double startBeat, double lengthBeats, bool isFill = false)
        : mEngine(engine), mTrackId(trackId), mRegionId(regionId), mStartBeat(startBeat), mLengthBeats(lengthBeats), mIsFill(isFill) {}

    bool execute(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track || track->type != TrackType::Drummer) {
            mErrorMsg = "Track with ID '" + mTrackId + "' is not a Drummer track.";
            return false;
        }
        
        if (!mRegionId.empty()) {
            auto [foundTrack, foundRegion] = findRegion(project, mRegionId);
            if (foundRegion != nullptr) {
                if (foundTrack == nullptr || foundTrack->type != TrackType::Drummer) {
                    mErrorMsg = "Cannot overwrite non-drummer region with ID '" + mRegionId + "'.";
                    return false;
                }
            }
        }
        
        mOldRegions = track->regions;
        bool ok = true;
        Region* targetRegion = findOrCreateRegion(track, project, ok);
        if (!ok || !targetRegion) {
            return false;
        }
        
        targetRegion->midiNotes = DrummerPatternEngine::generate(
            track->drummerStyle, track->drummerIntensity, track->drummerComplexity,
            targetRegion->lengthBeats, project.nextNoteId, mIsFill
        );
        if (mEngine != nullptr) {
            if (!syncEngineTracks(project, *mEngine, &mErrorMsg)) {
                track->regions = mOldRegions;
                return false;
            }
            syncEngineMidiNotes(project, *mEngine);
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) return false;
        track->regions = mOldRegions;
        if (mEngine != nullptr) {
            syncEngineTracks(project, *mEngine);
            syncEngineMidiNotes(project, *mEngine);
        }
        return true;
    }

    std::string getName() const override { return mIsFill ? "Generate Drum Fill" : "Generate Drum Pattern"; }
    std::string getCreatedId() const override { return mCreatedRegionId; }

private:
    Region* findOrCreateRegion(Track* track, ProjectState& project, bool& success) {
        success = true;
        if (!mRegionId.empty()) {
            for (auto& r : track->regions) {
                if (r.id == mRegionId) return &r;
            }
            auto [otherTrack, otherReg] = findRegion(project, mRegionId);
            if (otherReg != nullptr) {
                mErrorMsg = "Region '" + mRegionId + "' exists on track '" + (otherTrack ? otherTrack->id : "") + "' (not the target track).";
                success = false;
                return nullptr;
            }
        }
        for (auto& r : track->regions) {
            if (std::abs(r.startBeat - mStartBeat) < 0.001) return &r;
        }
        std::string rId;
        if (!mCreatedRegionId.empty()) {
            rId = mCreatedRegionId;
        } else {
            rId = mRegionId.empty() ? "rgn_" + std::to_string(project.nextRegionId++) : mRegionId;
            mCreatedRegionId = rId;
        }
        updateNextRegionIdFromId(project, rId);
        Region r{ rId, RegionType::Midi, mIsFill ? "Drum Fill" : "Drum Pattern", mStartBeat, mLengthBeats, "", {} };
        track->regions.push_back(r);
        return &track->regions.back();
    }

    AudioEngine* mEngine;
    std::string mTrackId;
    std::string mRegionId;
    double mStartBeat;
    double mLengthBeats;
    bool mIsFill;

    std::string mCreatedRegionId;
    std::vector<Region> mOldRegions;
};

// ==========================================
// 2.15 EDITING DEPTH COMMANDS (PHASE 5)
// ==========================================

class QuantizeMidiRegionCommand : public DescriptiveCommand {
public:
    QuantizeMidiRegionCommand(std::string regionId, double gridBeats, float strength = 1.0f, float swing = 0.0f, bool quantizeEnds = true)
        : mRegionId(regionId), mGridBeats(gridBeats), mStrength(std::clamp(strength, 0.0f, 1.0f)), mSwing(std::clamp(swing, 0.0f, 1.0f)), mQuantizeEnds(quantizeEnds) {}

    bool execute(ProjectState& project) override {
        if (mGridBeats <= 0.0) {
            mErrorMsg = "Grid division must be positive.";
            return false;
        }
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) {
            mErrorMsg = "Region '" + mRegionId + "' not found.";
            return false;
        }
        if (region->type != RegionType::Midi) {
            mErrorMsg = "Region '" + mRegionId + "' is not a MIDI region.";
            return false;
        }
        mOldNotes = region->midiNotes;
        for (auto& note : region->midiNotes) {
            long long stepIndex = static_cast<long long>(std::round(note.startBeat / mGridBeats));
            double targetStart = stepIndex * mGridBeats;
            if (stepIndex % 2 != 0 && mSwing > 0.0f) {
                targetStart += mGridBeats * 0.33 * static_cast<double>(mSwing);
            }
            double finalStart = note.startBeat + (targetStart - note.startBeat) * static_cast<double>(mStrength);
            note.startBeat = std::max(0.0, finalStart);

            if (mQuantizeEnds) {
                double endBeat = note.startBeat + note.lengthBeats;
                double targetEnd = std::round(endBeat / mGridBeats) * mGridBeats;
                double finalEnd = endBeat + (targetEnd - endBeat) * static_cast<double>(mStrength);
                note.lengthBeats = std::max(0.1, finalEnd - note.startBeat);
            }
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) return false;
        region->midiNotes = mOldNotes;
        return true;
    }

    std::string getName() const override { return "Quantize MIDI Region"; }

private:
    std::string mRegionId;
    double mGridBeats;
    float mStrength{1.0f};
    float mSwing{0.0f};
    bool mQuantizeEnds{true};
    std::vector<MidiNote> mOldNotes;
};

class TransposeMidiRegionCommand : public DescriptiveCommand {
public:
    TransposeMidiRegionCommand(std::string regionId, int semitones)
        : mRegionId(regionId), mSemitones(semitones) {}

    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) {
            mErrorMsg = "Region '" + mRegionId + "' not found.";
            return false;
        }
        if (region->type != RegionType::Midi) {
            mErrorMsg = "Region '" + mRegionId + "' is not a MIDI region.";
            return false;
        }
        mOldNotes = region->midiNotes;
        for (auto& note : region->midiNotes) {
            note.pitch = std::clamp(note.pitch + mSemitones, 0, 127);
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) return false;
        region->midiNotes = mOldNotes;
        return true;
    }

    std::string getName() const override { return "Transpose MIDI Region"; }

private:
    std::string mRegionId;
    int mSemitones;
    std::vector<MidiNote> mOldNotes;
};

class SetAudioRegionGainCommand : public DescriptiveCommand {
public:
    SetAudioRegionGainCommand(std::string regionId, float gain)
        : mRegionId(regionId), mGain(gain) {}

    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) {
            mErrorMsg = "Region '" + mRegionId + "' not found.";
            return false;
        }
        if (region->type != RegionType::Audio) {
            mErrorMsg = "Region '" + mRegionId + "' is not an Audio region.";
            return false;
        }
        mOldGain = region->gain;
        region->gain = std::max(0.0f, mGain);
        return true;
    }

    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) return false;
        region->gain = mOldGain;
        return true;
    }

    std::string getName() const override { return "Set Audio Region Gain"; }

private:
    std::string mRegionId;
    float mGain;
    float mOldGain{1.0f};
};

class SetAudioRegionFadesCommand : public DescriptiveCommand {
public:
    SetAudioRegionFadesCommand(std::string regionId, double fadeInBeats, double fadeOutBeats)
        : mRegionId(regionId), mFadeInBeats(fadeInBeats), mFadeOutBeats(fadeOutBeats) {}

    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) {
            mErrorMsg = "Region '" + mRegionId + "' not found.";
            return false;
        }
        if (region->type != RegionType::Audio) {
            mErrorMsg = "Region '" + mRegionId + "' is not an Audio region.";
            return false;
        }
        mOldFadeIn = region->fadeInBeats;
        mOldFadeOut = region->fadeOutBeats;
        region->fadeInBeats = std::max(0.0, mFadeInBeats);
        region->fadeOutBeats = std::max(0.0, mFadeOutBeats);
        return true;
    }

    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) return false;
        region->fadeInBeats = mOldFadeIn;
        region->fadeOutBeats = mOldFadeOut;
        return true;
    }

    std::string getName() const override { return "Set Audio Region Fades"; }

private:
    std::string mRegionId;
    double mFadeInBeats;
    double mFadeOutBeats;
    double mOldFadeIn{0.0};
    double mOldFadeOut{0.0};
};

class SetRegionLoopCommand : public DescriptiveCommand {
public:
    SetRegionLoopCommand(std::string regionId, bool loopEnabled, double loopLengthBeats)
        : mRegionId(regionId), mLoopEnabled(loopEnabled), mLoopLengthBeats(loopLengthBeats) {}

    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) {
            mErrorMsg = "Region '" + mRegionId + "' not found.";
            return false;
        }
        mOldLoopEnabled = region->loopEnabled;
        mOldLoopLengthBeats = region->loopLengthBeats;
        region->loopEnabled = mLoopEnabled;
        region->loopLengthBeats = std::max(0.0, mLoopLengthBeats);
        return true;
    }

    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) return false;
        region->loopEnabled = mOldLoopEnabled;
        region->loopLengthBeats = mOldLoopLengthBeats;
        return true;
    }

    std::string getName() const override { return "Set Region Loop"; }

private:
    std::string mRegionId;
    bool mLoopEnabled;
    double mLoopLengthBeats;
    bool mOldLoopEnabled{false};
    double mOldLoopLengthBeats{0.0};
};

// Per-track input selection (Phase 5 Session 3), the last item on the P5
// editing-depth list. -1 means "auto" (engine falls back to track index,
// the pre-existing behavior); any value >= -1 is otherwise accepted here,
// since the number of physical inputs is a device fact the command layer
// has no way to validate against.
class SetTrackInputChannelCommand : public DescriptiveCommand {
public:
    SetTrackInputChannelCommand(std::string trackId, int channel, std::string deviceId = "")
        : mTrackId(trackId), mNewChannel(channel), mNewDeviceId(deviceId) {}

    bool execute(ProjectState& project) override {
        if (mNewChannel < -1) {
            mErrorMsg = "Input channel must be -1 (auto) or a non-negative channel index.";
            return false;
        }
        if (auto* track = findTrack(project, mTrackId)) {
            mOldChannel = track->inputChannel;
            mOldDeviceId = track->inputDeviceId;
            track->inputChannel = mNewChannel;
            track->inputDeviceId = mNewDeviceId;
            return true;
        }
        mErrorMsg = "Track with ID '" + mTrackId + "' does not exist. Available track IDs: " + getTrackIdsList(project) + ".";
        return false;
    }

    bool undo(ProjectState& project) override {
        if (auto* track = findTrack(project, mTrackId)) {
            track->inputChannel = mOldChannel;
            track->inputDeviceId = mOldDeviceId;
            return true;
        }
        return false;
    }

    std::string getName() const override { return "Set Track Input Channel"; }
    bool affectsMidiNotes() const override { return false; }

private:
    std::string mTrackId;
    int mNewChannel;
    std::string mNewDeviceId;
    int mOldChannel{-1};
    std::string mOldDeviceId;
};

// Row height is clamped to [kMinTrackRowHeight, kMaxTrackRowHeight] so a
// resize drag or an MCP call can never shrink a row below the point where
// its fixed-position header controls (arm button, meter) start overlapping,
// or grow it enough to make the track list unusable.
constexpr float kMinTrackRowHeight = 40.0f;
constexpr float kMaxTrackRowHeight = 200.0f;

class SetTrackRowHeightCommand : public DescriptiveCommand {
public:
    SetTrackRowHeightCommand(std::string trackId, float height) : mTrackId(trackId), mNewHeight(height) {}

    bool execute(ProjectState& project) override {
        if (auto* track = findTrack(project, mTrackId)) {
            mOldHeight = track->rowHeight;
            track->rowHeight = std::clamp(mNewHeight, kMinTrackRowHeight, kMaxTrackRowHeight);
            return true;
        }
        mErrorMsg = "Track with ID '" + mTrackId + "' does not exist. Available track IDs: " + getTrackIdsList(project) + ".";
        return false;
    }

    bool undo(ProjectState& project) override {
        if (auto* track = findTrack(project, mTrackId)) {
            track->rowHeight = mOldHeight;
            return true;
        }
        return false;
    }

    std::string getName() const override { return "Set Track Row Height"; }
    bool affectsMidiNotes() const override { return false; }

private:
    std::string mTrackId;
    float mNewHeight;
    float mOldHeight{45.0f};
};

class SetTrackColorCommand : public DescriptiveCommand {
public:
    SetTrackColorCommand(std::string trackId, std::string colorHex) : mTrackId(trackId), mNewColorHex(colorHex) {}

    bool execute(ProjectState& project) override {
        if (auto* track = findTrack(project, mTrackId)) {
            mOldColorHex = track->colorHex;
            track->colorHex = mNewColorHex;
            return true;
        }
        mErrorMsg = "Track with ID '" + mTrackId + "' does not exist. Available track IDs: " + getTrackIdsList(project) + ".";
        return false;
    }

    bool undo(ProjectState& project) override {
        if (auto* track = findTrack(project, mTrackId)) {
            track->colorHex = mOldColorHex;
            return true;
        }
        return false;
    }

    std::string getName() const override { return "Set Track Color"; }
    bool affectsMidiNotes() const override { return false; }

private:
    std::string mTrackId;
    std::string mNewColorHex;
    std::string mOldColorHex;
};

class CreateMidiRegionCommand : public DescriptiveCommand {
public:
    CreateMidiRegionCommand(std::string trackId, double startBeat, double lengthBeats, std::string regionId = "")
        : mTrackId(trackId), mStartBeat(startBeat), mLengthBeats(lengthBeats), mRegionId(regionId) {}

    bool execute(ProjectState& project) override {
        Track* targetTrack = findTrack(project, mTrackId);
        if (!targetTrack) {
            mErrorMsg = "Track with ID '" + mTrackId + "' does not exist. Available track IDs: " + getTrackIdsList(project) + ".";
            return false;
        }
        if (targetTrack->type != TrackType::Midi) {
            mErrorMsg = "Track with ID '" + mTrackId + "' is not a MIDI track.";
            return false;
        }

        if (mMintedRegionId.empty()) {
            mMintedRegionId = mRegionId.empty() ? "rgn_" + std::to_string(project.nextRegionId++) : mRegionId;
        }
        
        Region r;
        r.id = mMintedRegionId;
        r.type = RegionType::Midi;
        r.name = "MIDI Region";
        r.startBeat = mStartBeat;
        r.lengthBeats = mLengthBeats;
        
        targetTrack->regions.push_back(r);
        return true;
    }

    bool undo(ProjectState& project) override {
        Track* targetTrack = findTrack(project, mTrackId);
        if (!targetTrack) return false;
        
        auto it = std::find_if(targetTrack->regions.begin(), targetTrack->regions.end(),
                               [&](const Region& r) { return r.id == mMintedRegionId; });
        if (it != targetTrack->regions.end()) {
            targetTrack->regions.erase(it);
            return true;
        }
        return false;
    }

    std::string getName() const override { return "Create MIDI Region"; }
    std::string getCreatedId() const override { return mMintedRegionId; }

private:
    std::string mTrackId;
    double mStartBeat;
    double mLengthBeats;
    std::string mRegionId;
    std::string mMintedRegionId;
};

class BatchAddMidiNotesCommand : public DescriptiveCommand {
public:
    BatchAddMidiNotesCommand(std::string regionId, std::vector<MidiNote> notes)
        : mRegionId(regionId), mNotes(notes) {}

    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) {
            mErrorMsg = "Region with ID '" + mRegionId + "' does not exist. Available region IDs: " + getRegionIdsList(project) + ". Use the 'create_midi_region' tool to create one first.";
            return false;
        }
        if (region->type != RegionType::Midi) {
            mErrorMsg = "Region with ID '" + mRegionId + "' is not a MIDI region.";
            return false;
        }

        // 1. Validation pass
        std::vector<MidiNote> validatedNotes = mNotes;
        int nextIdVal = project.nextNoteId;
        
        for (auto& note : validatedNotes) {
            if (note.id.empty()) {
                note.id = "n_" + std::to_string(nextIdVal++);
            } else {
                for (const auto& n : region->midiNotes) {
                    if (n.id == note.id) {
                        mErrorMsg = "MIDI note with ID '" + note.id + "' already exists in region '" + mRegionId + "'.";
                        return false;
                    }
                }
                int matches = 0;
                for (const auto& other : validatedNotes) {
                    if (!other.id.empty() && other.id == note.id) {
                        matches++;
                    }
                }
                if (matches > 1) {
                    mErrorMsg = "Duplicate MIDI note ID '" + note.id + "' in batch input.";
                    return false;
                }
                
                // Track ID updates to nextNoteId
                if (note.id.rfind("n_", 0) == 0) {
                    try {
                        int num = std::stoi(note.id.substr(2));
                        nextIdVal = std::max(nextIdVal, num + 1);
                    } catch (...) {}
                }
            }
        }
        
        // 2. Execution pass (cannot fail)
        mAddedNotes = validatedNotes;
        for (const auto& note : mAddedNotes) {
            region->midiNotes.push_back(note);
        }
        project.nextNoteId = nextIdVal;
        return true;
    }

    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region || region->type != RegionType::Midi) return false;

        for (const auto& note : mAddedNotes) {
            auto it = std::find_if(region->midiNotes.begin(), region->midiNotes.end(),
                [&](const MidiNote& n) { return n.id == note.id; });
            if (it != region->midiNotes.end()) {
                region->midiNotes.erase(it);
            }
        }
        return true;
    }

    std::string getName() const override { return "Batch Add MIDI Notes"; }

private:
    std::string mRegionId;
    std::vector<MidiNote> mNotes;
    std::vector<MidiNote> mAddedNotes;
};

// ============================================================================
// F14: TAKE COMMANDS (AddTakeCommand, SelectTakeCommand, DeleteTakeCommand, SpliceTakeCommand)
// ============================================================================

class AddTakeCommand : public DescriptiveCommand {
public:
    AddTakeCommand(std::string regionId, Take take)
        : mRegionId(regionId), mNewTake(take) {}

    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) {
            mErrorMsg = "Region with ID '" + mRegionId + "' does not exist.";
            return false;
        }

        // Ensure active take payload matches current region payload if takes vector is unpopulated
        if (region->takes.empty()) {
            Take initialTake;
            initialTake.takeId = region->id + "_take_1";
            initialTake.label = "Take 1";
            initialTake.source = region->isGenerated ? TakeSource::Generated : TakeSource::Recorded;
            if (region->type == RegionType::Audio) {
                initialTake.fileReference = region->fileReference;
            } else {
                initialTake.midiNotes = region->midiNotes;
                initialTake.controllerEvents = region->controllerEvents;
            }
            region->takes.push_back(initialTake);
            region->activeTakeId = initialTake.takeId;
        }

        if (mNewTake.takeId.empty()) {
            int takeNum = static_cast<int>(region->takes.size()) + 1;
            mNewTake.takeId = region->id + "_take_" + std::to_string(takeNum);
            if (mNewTake.label.empty()) {
                mNewTake.label = "Take " + std::to_string(takeNum);
            }
        }
        if (mNewTake.createdAtMs == 0) {
            mNewTake.createdAtMs = juce::Time::currentTimeMillis();
        }

        mPreviousActiveTakeId = region->activeTakeId;
        region->takes.push_back(mNewTake);
        region->activeTakeId = mNewTake.takeId;

        // Apply new take payload to region active view
        if (region->type == RegionType::Audio) {
            region->fileReference = mNewTake.fileReference;
        } else {
            region->midiNotes = mNewTake.midiNotes;
            region->controllerEvents = mNewTake.controllerEvents;
        }
        mCreatedTakeId = mNewTake.takeId;
        return true;
    }

    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) return false;

        auto it = std::find_if(region->takes.begin(), region->takes.end(),
            [&](const Take& t) { return t.takeId == mCreatedTakeId; });
        if (it != region->takes.end()) {
            region->takes.erase(it);
        }
        region->activeTakeId = mPreviousActiveTakeId;

        // Restore active take payload
        auto activeIt = std::find_if(region->takes.begin(), region->takes.end(),
            [&](const Take& t) { return t.takeId == region->activeTakeId; });
        if (activeIt != region->takes.end()) {
            if (region->type == RegionType::Audio) {
                region->fileReference = activeIt->fileReference;
            } else {
                region->midiNotes = activeIt->midiNotes;
                region->controllerEvents = activeIt->controllerEvents;
            }
        }
        return true;
    }

    std::string getName() const override { return "Add Take"; }
    std::string getCreatedTakeId() const { return mCreatedTakeId; }

private:
    std::string mRegionId;
    Take mNewTake;
    std::string mPreviousActiveTakeId;
    std::string mCreatedTakeId;
};

class SelectTakeCommand : public DescriptiveCommand {
public:
    SelectTakeCommand(std::string regionId, std::string takeId)
        : mRegionId(regionId), mTargetTakeId(takeId) {}

    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) {
            mErrorMsg = "Region with ID '" + mRegionId + "' does not exist.";
            return false;
        }

        auto it = std::find_if(region->takes.begin(), region->takes.end(),
            [&](const Take& t) { return t.takeId == mTargetTakeId; });
        if (it == region->takes.end()) {
            mErrorMsg = "Take with ID '" + mTargetTakeId + "' does not exist in region '" + mRegionId + "'.";
            return false;
        }

        mPreviousActiveTakeId = region->activeTakeId;
        region->activeTakeId = mTargetTakeId;

        if (region->type == RegionType::Audio) {
            region->fileReference = it->fileReference;
        } else {
            region->midiNotes = it->midiNotes;
            region->controllerEvents = it->controllerEvents;
        }

        // Acceptance Metric (V-4): Log winner take source to app log
        std::string srcStr = (it->source == TakeSource::Generated) ? "AI_Generated" :
                             ((it->source == TakeSource::Edited) ? "Edited" : "Human_Recorded");
        writeGlobalAppLog("ACCEPTANCE_METRIC", "SelectTakeCommand region=" + mRegionId + " take=" + mTargetTakeId + " source=" + srcStr);

        return true;
    }

    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) return false;

        region->activeTakeId = mPreviousActiveTakeId;
        auto it = std::find_if(region->takes.begin(), region->takes.end(),
            [&](const Take& t) { return t.takeId == mPreviousActiveTakeId; });
        if (it != region->takes.end()) {
            if (region->type == RegionType::Audio) {
                region->fileReference = it->fileReference;
            } else {
                region->midiNotes = it->midiNotes;
                region->controllerEvents = it->controllerEvents;
            }
        }
        return true;
    }

    std::string getName() const override { return "Select Take"; }

private:
    std::string mRegionId;
    std::string mTargetTakeId;
    std::string mPreviousActiveTakeId;
};

class DeleteTakeCommand : public DescriptiveCommand {
public:
    DeleteTakeCommand(std::string regionId, std::string takeId)
        : mRegionId(regionId), mTakeId(takeId) {}

    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) {
            mErrorMsg = "Region with ID '" + mRegionId + "' does not exist.";
            return false;
        }
        if (region->takes.size() <= 1) {
            mErrorMsg = "Cannot delete the sole take of a region.";
            return false;
        }

        auto it = std::find_if(region->takes.begin(), region->takes.end(),
            [&](const Take& t) { return t.takeId == mTakeId; });
        if (it == region->takes.end()) {
            mErrorMsg = "Take with ID '" + mTakeId + "' does not exist in region '" + mRegionId + "'.";
            return false;
        }

        mDeletedTake = *it;
        mDeletedIndex = static_cast<int>(std::distance(region->takes.begin(), it));
        mPreviousActiveTakeId = region->activeTakeId;

        region->takes.erase(it);
        if (region->activeTakeId == mTakeId) {
            region->activeTakeId = region->takes.front().takeId;
            const auto& activeTake = region->takes.front();
            if (region->type == RegionType::Audio) {
                region->fileReference = activeTake.fileReference;
            } else {
                region->midiNotes = activeTake.midiNotes;
                region->controllerEvents = activeTake.controllerEvents;
            }
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) return false;

        if (mDeletedIndex >= 0 && mDeletedIndex <= static_cast<int>(region->takes.size())) {
            region->takes.insert(region->takes.begin() + mDeletedIndex, mDeletedTake);
        } else {
            region->takes.push_back(mDeletedTake);
        }
        region->activeTakeId = mPreviousActiveTakeId;

        auto it = std::find_if(region->takes.begin(), region->takes.end(),
            [&](const Take& t) { return t.takeId == region->activeTakeId; });
        if (it != region->takes.end()) {
            if (region->type == RegionType::Audio) {
                region->fileReference = it->fileReference;
            } else {
                region->midiNotes = it->midiNotes;
                region->controllerEvents = it->controllerEvents;
            }
        }
        return true;
    }

    std::string getName() const override { return "Delete Take"; }

private:
    std::string mRegionId;
    std::string mTakeId;
    Take mDeletedTake;
    int mDeletedIndex{-1};
    std::string mPreviousActiveTakeId;
};

class ToggleTakeLanesCommand : public DescriptiveCommand {
public:
    explicit ToggleTakeLanesCommand(std::string regionId) : mRegionId(regionId) {}

    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) {
            mErrorMsg = "Region with ID '" + mRegionId + "' does not exist.";
            return false;
        }
        mOldExpanded = region->takesExpanded;
        region->takesExpanded = !mOldExpanded;
        return true;
    }

    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) return false;
        region->takesExpanded = mOldExpanded;
        return true;
    }

    std::string getName() const override { return "Toggle Take Lanes"; }

private:
    std::string mRegionId;
    bool mOldExpanded{false};
};

struct TakeSpliceChoice {
    double splitBeat{0.0}; // position relative to region startBeat
    std::string takeId;
};

class SpliceTakeCommand : public DescriptiveCommand {
public:
    SpliceTakeCommand(std::string regionId, std::vector<TakeSpliceChoice> splices)
        : mRegionId(regionId), mSplices(splices) {}

    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region || !track) {
            mErrorMsg = "Region with ID '" + mRegionId + "' does not exist.";
            return false;
        }

        mOriginalRegion = *region;
        mTargetTrackId = track->id;

        std::vector<Region> newSubRegions;
        double origStart = region->startBeat;
        double totalEnd = region->startBeat + region->lengthBeats;

        std::sort(mSplices.begin(), mSplices.end(), [](const TakeSpliceChoice& a, const TakeSpliceChoice& b) {
            return a.splitBeat < b.splitBeat;
        });

        if (!mSplices.empty() && mSplices[0].splitBeat > 0.001) {
            Region preSub = *region;
            preSub.id = region->id + "_comp_1";
            preSub.name = region->name + " (Comp 1)";
            preSub.startBeat = origStart;
            preSub.lengthBeats = mSplices[0].splitBeat;
            if (preSub.lengthBeats > region->lengthBeats) preSub.lengthBeats = region->lengthBeats;
            preSub.clipStartBeat = region->clipStartBeat;
            
            auto tkIt = std::find_if(preSub.takes.begin(), preSub.takes.end(),
                [&](const Take& t) { return t.takeId == preSub.activeTakeId; });
            if (tkIt != preSub.takes.end()) {
                if (preSub.type == RegionType::Audio) {
                    preSub.fileReference = tkIt->fileReference;
                } else {
                    preSub.midiNotes.clear();
                    double preStartRel = 0.0;
                    double preEndRel = preSub.lengthBeats;
                    for (const auto& n : tkIt->midiNotes) {
                        if (n.startBeat >= preStartRel && n.startBeat < preEndRel) {
                            preSub.midiNotes.push_back(n);
                        }
                    }
                }
            }
            newSubRegions.push_back(preSub);
        }

        int subIdx = newSubRegions.empty() ? 1 : 2;
        for (size_t i = 0; i < mSplices.size(); ++i) {
            double subStart = origStart + mSplices[i].splitBeat;
            if (subStart < origStart) subStart = origStart;
            if (subStart >= totalEnd) break;

            double nextSplit = (i + 1 < mSplices.size()) ? (origStart + mSplices[i + 1].splitBeat) : totalEnd;
            if (nextSplit > totalEnd) nextSplit = totalEnd;

            double subLen = nextSplit - subStart;
            if (subLen <= 0.001) continue;

            Region sub = *region;
            int currentSubIdx = subIdx++;
            sub.id = region->id + "_comp_" + std::to_string(currentSubIdx);
            sub.name = region->name + " (Comp " + std::to_string(currentSubIdx) + ")";
            sub.startBeat = subStart;
            sub.lengthBeats = subLen;
            sub.clipStartBeat = region->clipStartBeat + mSplices[i].splitBeat;
            sub.activeTakeId = mSplices[i].takeId;

            auto tkIt = std::find_if(sub.takes.begin(), sub.takes.end(),
                [&](const Take& t) { return t.takeId == mSplices[i].takeId; });
            if (tkIt != sub.takes.end()) {
                if (sub.type == RegionType::Audio) {
                    sub.fileReference = tkIt->fileReference;
                } else {
                    sub.midiNotes.clear();
                    double subStartRel = mSplices[i].splitBeat;
                    double subEndRel = subStartRel + subLen;
                    for (const auto& n : tkIt->midiNotes) {
                        if (n.startBeat >= subStartRel && n.startBeat < subEndRel) {
                            MidiNote rebased = n;
                            rebased.startBeat -= subStartRel;
                            sub.midiNotes.push_back(rebased);
                        }
                    }
                }
            }
            newSubRegions.push_back(sub);
        }

        if (newSubRegions.empty()) {
            mErrorMsg = "No valid sub-regions produced by splice choices.";
            return false;
        }

        auto regIt = std::find_if(track->regions.begin(), track->regions.end(),
            [&](const Region& r) { return r.id == mRegionId; });
        if (regIt != track->regions.end()) {
            size_t insertIdx = static_cast<size_t>(std::distance(track->regions.begin(), regIt));
            std::vector<Region> updatedRegions;
            updatedRegions.reserve(track->regions.size() - 1 + newSubRegions.size());
            for (size_t k = 0; k < track->regions.size(); ++k) {
                if (k == insertIdx) {
                    for (const auto& sub : newSubRegions) {
                        updatedRegions.push_back(sub);
                    }
                } else {
                    updatedRegions.push_back(track->regions[k]);
                }
            }
            track->regions = std::move(updatedRegions);
        }
        mCreatedSubRegions = newSubRegions;
        return true;
    }

    bool undo(ProjectState& project) override {
        Track* track = findTrack(project, mTargetTrackId);
        if (!track) {
            auto [t, r] = findRegion(project, mOriginalRegion.id);
            track = t;
        }
        if (!track) return false;

        // Remove created sub-regions and remember position
        size_t insertPos = 0;
        bool foundPos = false;
        for (const auto& sub : mCreatedSubRegions) {
            auto it = std::find_if(track->regions.begin(), track->regions.end(),
                [&](const Region& r) { return r.id == sub.id; });
            if (it != track->regions.end()) {
                if (!foundPos) {
                    insertPos = std::distance(track->regions.begin(), it);
                    foundPos = true;
                }
                track->regions.erase(it);
            }
        }
        // Restore original region at original position
        if (foundPos && insertPos <= track->regions.size()) {
            track->regions.insert(track->regions.begin() + insertPos, mOriginalRegion);
        } else {
            track->regions.push_back(mOriginalRegion);
        }
        return true;
    }

    std::string getName() const override { return "Splice Take Comp"; }

private:
    std::string mRegionId;
    std::vector<TakeSpliceChoice> mSplices;
    Region mOriginalRegion;
    std::string mTargetTrackId;
    std::vector<Region> mCreatedSubRegions;
};

class TuneTakeCommand : public DescriptiveCommand {
public:
    TuneTakeCommand(std::string regionId, std::string takeId = "", float strengthPct = 80.0f)
        : mRegionId(regionId), mTakeId(takeId), mStrengthPct(strengthPct) {}

    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region || !track) {
            mErrorMsg = "Region with ID '" + mRegionId + "' does not exist.";
            return false;
        }

        std::string targetTakeId = mTakeId.empty() ? region->activeTakeId : mTakeId;
        auto takeIt = std::find_if(region->takes.begin(), region->takes.end(),
            [&](const Take& t) { return t.takeId == targetTakeId; });
        if (takeIt == region->takes.end()) {
            mErrorMsg = "Take with ID '" + targetTakeId + "' not found in region '" + mRegionId + "'.";
            return false;
        }

        mOriginalTakeId = targetTakeId;
        mPreviousActiveTakeId = region->activeTakeId;

        if (region->type == RegionType::Audio) {
            juce::File audioFile(takeIt->fileReference);
            if (!audioFile.existsAsFile()) {
                audioFile = resolveAssetPath(takeIt->fileReference, project);
            }

            juce::File audioDir = resolveAudioDir(project);
            if (!audioDir.isDirectory()) audioDir.createDirectory();

            mCreatedTakeId = "take_" + std::to_string(project.nextTakeId++);
            std::string fileRefStr = audioFile.getFullPathName().toStdString();
            std::string projTuningStr = project.projectTuning;
            std::string pitchProfileJsonStore = takeIt->pitchProfileJson;
            std::string targetLabel = takeIt->label;

            std::string jobId = JobQueue::getSharedJobQueue().enqueue(
                "pitch_tune",
                "True Pitch: " + region->name,
                2,
                [fileRefStr, projTuningStr, mRegionId = mRegionId, targetTakeId, mStrengthPct = mStrengthPct, audioDir, mCreatedTakeId = mCreatedTakeId, pitchProfileJsonStore](
                    std::function<bool()> isCancelled,
                    std::function<void(float)> updateProgress,
                    std::string& outError,
                    std::string& outResultRef) -> bool
                {
                    updateProgress(0.1f);
                    juce::File audioFile(fileRefStr);
                    juce::AudioFormatManager formatManager;
                    formatManager.registerBasicFormats();
                    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(audioFile));

                    if (!reader) {
                        outError = "Failed to open audio file for take '" + targetTakeId + "': " + fileRefStr;
                        return false;
                    }

                    juce::AudioBuffer<float> sourceBuf(reader->numChannels, static_cast<int>(reader->lengthInSamples));
                    reader->read(&sourceBuf, 0, static_cast<int>(reader->lengthInSamples), 0, true, true);

                    if (isCancelled()) { outError = "Cancelled"; return false; }
                    updateProgress(0.3f);

                    PitchProfile profile;
                    if (!pitchProfileJsonStore.empty()) {
                        profile = PitchProfile::fromJsonString(pitchProfileJsonStore);
                    } else {
                        profile = PitchAnalyzer::analyzeBuffer(sourceBuf, reader->sampleRate, mRegionId, targetTakeId, projTuningStr);
                    }

                    if (isCancelled()) { outError = "Cancelled"; return false; }
                    updateProgress(0.7f);

                    auto tunedBuf = PitchAnalyzer::tuneAudioBuffer(sourceBuf, reader->sampleRate, profile, mStrengthPct, projTuningStr);

                    juce::File tunedFile = audioDir.getChildFile("tuned_" + mRegionId + "_" + mCreatedTakeId + ".wav");

                    juce::WavAudioFormat wavFormat;
                    std::unique_ptr<juce::AudioFormatWriter> writer(wavFormat.createWriterFor(
                        new juce::FileOutputStream(tunedFile),
                        reader->sampleRate,
                        tunedBuf->getNumChannels(),
                        16, {}, 0));

                    if (!writer) {
                        outError = "Failed to write tuned audio file to " + tunedFile.getFullPathName().toStdString();
                        return false;
                    }

                    writer->writeFromAudioSampleBuffer(*tunedBuf, 0, tunedBuf->getNumSamples());
                    writer.reset();

                    updateProgress(1.0f);
                    outResultRef = tunedFile.getFullPathName().toStdString();
                    return true;
                },
                [mRegionId = mRegionId, mCreatedTakeId = mCreatedTakeId, targetLabel, targetTakeId, mStrengthPct = mStrengthPct, &project](const Job& jobSnap) {
                    if (jobSnap.status == JobStatus::Done) {
                        auto [track, region] = findRegion(project, mRegionId);
                        if (region) {
                            Take newTake;
                            newTake.takeId = mCreatedTakeId;
                            newTake.label = targetLabel.empty() ? "Take " + targetTakeId : targetLabel;
                            newTake.label += " (Tuned " + std::to_string(static_cast<int>(mStrengthPct)) + "%)";
                            newTake.source = TakeSource::Edited;
                            newTake.createdAtMs = juce::Time::currentTimeMillis();
                            newTake.fileReference = jobSnap.resultRef;

                            region->takes.push_back(newTake);
                            region->activeTakeId = mCreatedTakeId;
                            region->fileReference = newTake.fileReference;
                        }
                    }
                }
            );
            mCreatedJobId = jobId;
        } else {
            Take newTake = *takeIt;
            mCreatedTakeId = "take_" + std::to_string(project.nextTakeId++);
            newTake.takeId = mCreatedTakeId;
            newTake.label += " (Tuned " + std::to_string(static_cast<int>(mStrengthPct)) + "%)";
            newTake.source = TakeSource::Edited;

            float alpha = std::clamp(mStrengthPct / 100.0f, 0.0f, 1.0f);
            for (auto& note : newTake.midiNotes) {
                double edoOffset = getCentsOffsetForPitchAndTuning(note.pitch, project.projectTuning);
                note.pitchOffsetCents = (1.0f - alpha) * note.pitchOffsetCents + alpha * edoOffset;
            }

            region->takes.push_back(newTake);
            region->activeTakeId = mCreatedTakeId;
            region->midiNotes = newTake.midiNotes;
            region->controllerEvents = newTake.controllerEvents;
        }

        writeGlobalAppLog("ACCEPTANCE_METRIC", "TuneTakeCommand region=" + mRegionId + " sourceTake=" + targetTakeId + " createdTake=" + mCreatedTakeId + " strength=" + std::to_string(mStrengthPct));
        return true;
    }

    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) return false;

        region->activeTakeId = mPreviousActiveTakeId;

        auto it = std::find_if(region->takes.begin(), region->takes.end(),
            [&](const Take& t) { return t.takeId == mCreatedTakeId; });
        if (it != region->takes.end()) {
            region->takes.erase(it);
        }

        auto activeIt = std::find_if(region->takes.begin(), region->takes.end(),
            [&](const Take& t) { return t.takeId == region->activeTakeId; });
        if (activeIt != region->takes.end()) {
            if (region->type == RegionType::Audio) {
                region->fileReference = activeIt->fileReference;
            } else {
                region->midiNotes = activeIt->midiNotes;
                region->controllerEvents = activeIt->controllerEvents;
            }
        }
        return true;
    }

    std::string getName() const override { return "Tune Take"; }
    std::string getCreatedTakeId() const { return mCreatedTakeId; }
    std::string getCreatedJobId() const { return mCreatedJobId; }

private:
    std::string mRegionId;
    std::string mTakeId;
    float mStrengthPct{80.0f};
    std::string mCreatedTakeId;
    std::string mCreatedJobId;
    std::string mOriginalTakeId;
    std::string mPreviousActiveTakeId;
};

} // namespace MusiqueBox
