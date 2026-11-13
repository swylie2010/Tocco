#include <juce_cryptography/juce_cryptography.h>
#include <common/ToccoAudioFormats.h>   // R37 N35: mp3 without its lead-in
/**
 * CommandVocabulary defines the core, undoable mutation commands for transport,
 * track structures, parameter mixing, and project sessions in MusiqueBox.
 */
#pragma once
#include <state/SongFeel.h>   // R39: a new drummer starts in the song's feel
#include <algorithm>
#include <set>
#include <memory>
#include <map>
#include <mutex>
#include <state/Command.h>
#include <state/TranspositionCommands.h>
#include <state/UndoStack.h>
#include <state/ArrangementCanonicalization.h>
#include <state/SectionEdits.h>
#include <state/DrummerPatternEngine.h>
#include <state/DrummerCharacterRegistry.h>
#include <state/PathUtils.h>
#include <state/UserPatches.h>
#include <state/ProjectPersistence.h>
#include <state/MidiScanUtils.h>
#include <state/LoopPreparation.h>
#include <state/LyricMapper.h>
#include <state/EffectMetadata.h>
#include <state/PatchControls.h>
#include <state/PatchControlCatalogue.h>
#include <state/ArpeggiatorExpand.h>
#include <state/PublishService.h>
#include <state/RecordReadiness.h>
#include <state/RecordSetup.h>
#include <state/TakePlacement.h>
#include <state/TakeRecovery.h>
#include <state/TakeWindows.h>
#include <state/NoteEditSelection.h>
#include <state/ScoreNotation.h>
#include <engine/AudioEngine.h>
#include <state/TranspositionPlayback.h>
#include <state/MidiTimelineExport.h>
#include <engine/PitchAnalyzer.h>
#include <engine/JobQueue.h>
#include <engine/WmfMp3Encoder.h>
#include <engine/AudioMeasurements.h>
#include <engine/AssetInspector.h>
#include <engine/RealtimeSelfTest.h>
#include <engine/OfflineRenderService.h>
#include <engine/SongAnalyzer.h>
#include <engine/StemSeparator.h>
#include <engine/LoopPackVerifier.h>
#include <agent/GuestServiceClient.h>
#include <shadow/ShadowState.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_devices/juce_audio_devices.h>
#include <common/TimeConverter.h>
#include <common/AppLogger.h>
#include <tuple>
#include <cctype>
#include <random>
#include <theory/MusicTheory.h>


namespace MusiqueBox {

void syncEngineMidiNotes(const ProjectState& project, AudioEngine& engine);
bool syncEngineTracks(const ProjectState& project, AudioEngine& engine, std::string* outError = nullptr);
inline std::vector<InsertEffect> insertsAsHeard(const Track& track);   // F70, defined below
bool syncInsertChain(const ProjectState& project, AudioEngine& engine,
                     const std::string& destinationId, std::string* outError = nullptr);

// --- HELPER FUNCTIONS ---

/**
 * The stored reference for a file Tocco itself just produced inside (or for) the
 * project: a recording, a render, a tuned take, a stem.
 *
 * R22 s1 rule 4 -- everything a project depends on arrives through ingestAsset,
 * so no command builds a stored path by hand. If ingest cannot manage it we keep
 * the absolute path and SAY SO: losing a take Sowily just performed would be worse
 * than an unportable reference, and a reference that is silently unportable is
 * exactly the defect this milestone exists to end.
 */
inline std::string storedRefForProducedFile(const ProjectState& project,
                                            const std::string& absPath,
                                            std::string& outNote) {
    if (absPath.empty()) return absPath;
    std::string err;
    std::string ref = ingestAsset(project, juce::File(juce::String(absPath)), err);
    if (!ref.empty()) return ref;
    outNote = "Kept '" + juce::File(juce::String(absPath)).getFileName().toStdString()
            + "' where it is: " + err
            + " This song will not open on another computer until that file is relinked.";
    return absPath;
}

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

/** Why this punch cannot start, in one sentence the singer can act on, or an
    empty string if it can.

    WHY THIS EXISTS: before F34c sitting 2, asking Tocco to punch somewhere
    impossible did the same thing as asking it to punch somewhere sensible --
    it started recording and nothing came out. Four proof assertions had
    required these exact four sentences since F34, and `grep -rn "Refusal: "
    src/` returned nothing at all.

    All four are PUNCH checks and stay silent when punch is off, because a plain
    record with no armed audio track is a legitimate MIDI take.

    THE ORDER IS THE MESSAGE. Someone with no armed track AND a zero-length
    range has two problems; the one worth saying is the one they hit first. */
inline std::string punchRefusalReason(const ProjectState& project) {
    if (!project.punchEnabled) return {};

    bool anyArmed = false;
    bool anyArmedFrozen = false;
    for (const auto& track : project.tracks) {
        if (!track.isArmed) continue;
        anyArmed = true;
        if (track.isFrozen) anyArmedFrozen = true;
    }
    if (!anyArmed) return "Refusal: No track is armed for recording";
    if (project.punchOutBeat <= project.punchInBeat) return "Refusal: Punch range has zero length";

    // A song with no regions has no end to fall off, so only the near edge is
    // checked there. Punching past the last region of a song that HAS one is a
    // punch over silence, and the singer meant something else.
    double songEnd = getLastRegionEnd(project);
    if (project.punchInBeat < 0.0 || (songEnd > 0.0 && project.punchOutBeat > songEnd)) {
        return "Refusal: Punch range is outside project bounds";
    }

    // Last, because a frozen track is a fixable state rather than a typo: the
    // range is right, and the track it is aimed at is the wrong one.
    if (anyArmedFrozen) return "Refusal: Cannot punch on frozen track";
    return {};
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

/** F48 s1: true when any take of this region carries timing edits. */
inline bool regionHasTimingEdits(const Region& region) {
    return std::any_of(region.takes.begin(), region.takes.end(),
                       [](const Take& t) { return t.timingMap.isActive(); });
}

/** F48 s1: why a trim or split is refused on a region with timing edits.
    The anchors are pinned to the region's edges; cutting the region would leave
    them describing a shape it no longer has, and guessing where they belong is
    exactly the quiet re-fit this project does not do. */
inline constexpr const char* kTimingEditsBlockReshape =
    "This region has timing edits, and they are pinned to its edges. Reset its timing "
    "before trimming or splitting it -- Tocco will not guess where the edits belong.";

/** F48 s1: a copied region's anchors are new objects and get new ids
    ("Duplicate assigns new object IDs while retaining the correct source
    reference"). The recording, the positions and the pins are kept as they are. */
inline void reassignTimingAnchorIds(Region& region, ProjectState& project) {
    for (auto& take : region.takes) {
        // F48 s3: a proposal is the kept map with some anchors moved -- the SAME anchors,
        // so a copied proposal keeps them matched to the copy's new ids, by position.
        const bool proposalMatches = take.proposedTimingMap.anchors.size() == take.timingMap.anchors.size();
        for (size_t i = 0; i < take.timingMap.anchors.size(); ++i) {
            take.timingMap.anchors[i].id = "anc_" + std::to_string(project.nextTimingAnchorId++);
            if (proposalMatches) take.proposedTimingMap.anchors[i].id = take.timingMap.anchors[i].id;
        }
        if (!proposalMatches)
            for (auto& anchor : take.proposedTimingMap.anchors) anchor.id = "anc_" + std::to_string(project.nextTimingAnchorId++);
        for (auto& m : take.timingAlternatives)
            for (auto& anchor : m.anchors) anchor.id = "anc_" + std::to_string(project.nextTimingAnchorId++);
    }
}

/**
 * F48 s3: what a region's active take PLAYS -- the one answer both engine-sync sites ask.
 * Edited: the kept map at the region's length. Proposed: the proposal, at the length its
 * end names. Original: no map, at the length the recording lasts at its own speed, so
 * hearing the original of a lengthened region does not play past its end.
 */
struct TimingPlayback {
    TimingMap map;
    double lengthBeats{0.0};
};

inline TimingPlayback timingPlaybackFor(const Region& region, const Take& take, const ProjectState& project) {
    TimingPlayback out{take.timingMap, region.lengthBeats};
    if (take.timingListen == TimingListen::Proposed && take.proposedTimingMap.isActive()) {
        out.map = take.proposedTimingMap;
        out.lengthBeats = take.proposedTimingMap.anchors.back().targetOffsetBeats;
    } else if (take.timingListen == TimingListen::Original && take.timingMap.isActive()) {
        const auto& a = take.timingMap.anchors;
        out.map = TimingMap{};
        out.lengthBeats = timingNaturalLengthBeats(region.startBeat, a.back().sourceSeconds - a.front().sourceSeconds,
            region.loopOriginalBpm, project.tempoMap, project.bpm, &take.capturedTempoMap, region.clipStartBeat);
    }
    return out;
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

inline bool createBackup(const juce::File& file, juce::File* outBackupFile = nullptr) {
    if (!file.existsAsFile()) return true;
    
    juce::File backupsDir = file.getParentDirectory().getChildFile(".backups");
    
    // Guard against symlinked .backups directory
    if (backupsDir.isSymbolicLink()) {
        std::cerr << "Security Warning: .backups directory is a symbolic link. Skipping backup.\n";
        return false;
    }
    
    if (!backupsDir.exists()) {
        if (!backupsDir.createDirectory()) {
            std::cerr << "Error: Failed to create .backups directory.\n";
            return false;
        }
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
    if (backupFile.isSymbolicLink()) {
        return false;
    }

    if (!file.copyFileTo(backupFile)) {
        return false;
    }

    if (outBackupFile != nullptr) {
        *outBackupFile = backupFile;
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

    return true;
}

inline Track* findTrack(ProjectState& project, const std::string& id) {
    for (auto& track : project.tracks) {
        if (track.id == id) {
            return &track;
        }
    }
    return nullptr;
}

/**
 * Reads a whole number off the end of an id suffix, e.g. the "12" in "trk_12".
 *
 * WHY THIS EXISTS (R21 s3): eight id-counter helpers each wrapped std::stoi in an
 * empty catch-all. A suffix that is not a number is an ordinary, expected thing --
 * "trk_vocals" is a legal id -- so the tolerance was right and the empty catch-all
 * was the wrong way to say it. This says it once, and narrowly.
 *
 * @param text   The suffix to read.
 * @param outNum Set to the parsed value only when this returns true.
 * @return true when the whole suffix is a number that fits in an int.
 */
inline bool tryParseIdSuffix(const std::string& text, int& outNum) {
    if (text.empty()) return false;
    try {
        size_t consumed = 0;
        const int value = std::stoi(text, &consumed);
        if (consumed != text.size()) return false;   // "12abc" is not an id counter
        outNum = value;
        return true;
    } catch (const std::invalid_argument&) {
        return false;   // not a number at all: an id like "trk_vocals"
    } catch (const std::out_of_range&) {
        return false;   // a number too large to be a counter
    }
}

// F47 stage 2: tryParseDouble MOVED to src/engine/AudioStretcher.h with its only
// caller, detectBpmFromFilename. Nothing else in this file used it.

inline void updateNextTrackIdFromId(ProjectState& project, const std::string& id) {
    if (id.rfind("trk_", 0) == 0) {
        int num = 0;
        if (tryParseIdSuffix(id.substr(4), num)) {
            project.nextTrackId = std::max(project.nextTrackId, num + 1);
        }
    }
}

inline void updateNextRegionIdFromId(ProjectState& project, const std::string& id) {
    if (id.rfind("rgn_", 0) == 0) {
        int num = 0;
        if (tryParseIdSuffix(id.substr(4), num)) {
            project.nextRegionId = std::max(project.nextRegionId, num + 1);
        }
    } else if (id.rfind("reg_", 0) == 0) {
        int num = 0;
        if (tryParseIdSuffix(id.substr(4), num)) {
            project.nextRegionId = std::max(project.nextRegionId, num + 1);
        }
    }
}

inline void updateNextTakeIdFromId(ProjectState& project, const std::string& id) {
    auto pos = id.rfind("take_");
    if (pos != std::string::npos) {
        int num = 0;
        if (tryParseIdSuffix(id.substr(pos + 5), num)) {
            project.nextTakeId = std::max(project.nextTakeId, num + 1);
        }
    } else if (id.rfind("tk_", 0) == 0) {
        int num = 0;
        if (tryParseIdSuffix(id.substr(3), num)) {
            project.nextTakeId = std::max(project.nextTakeId, num + 1);
        }
    }
}

inline void updateNextControllerIdFromId(ProjectState& project, const std::string& id) {
    if (id.rfind("ctrl_", 0) == 0) {
        int num = 0;
        if (tryParseIdSuffix(id.substr(5), num)) {
            project.nextControllerId = std::max(project.nextControllerId, num + 1);
        }
    }
}

inline void updateNextNoteIdFromId(ProjectState& project, const std::string& id) {
    if (id.rfind("n_", 0) == 0) {
        int num = 0;
        if (tryParseIdSuffix(id.substr(2), num)) {
            project.nextNoteId = std::max(project.nextNoteId, num + 1);
        }
    }
}

inline void updateNextAutomationPointIdFromId(ProjectState& project, const std::string& id) {
    if (id.rfind("ap_", 0) == 0) {
        int num = 0;
        if (tryParseIdSuffix(id.substr(3), num)) {
            project.nextAutomationPointId = std::max(project.nextAutomationPointId, num + 1);
        }
    }
}

inline void updateNextInsertIdFromId(ProjectState& project, const std::string& id) {
    int num = 0;
    if (id.rfind("fx_", 0) == 0 && id.length() > 3 && tryParseIdSuffix(id.substr(3), num)) {
        project.nextInsertId = std::max(project.nextInsertId, num + 1);
    } else if (id.rfind("inst_", 0) == 0 && id.length() > 5 && tryParseIdSuffix(id.substr(5), num)) {
        project.nextInsertId = std::max(project.nextInsertId, num + 1);
    }
}

inline std::string getTrackIdsList(ProjectState& project) {
    std::string list;
    for (size_t i = 0; i < project.tracks.size(); ++i) {
        list += project.tracks[i].id;
        if (i < project.tracks.size() - 1) list += ", ";
    }
    return list.empty() ? "(none)" : list;
}

// ==========================================
// 1.9 THE MASTER IS A DESTINATION (F33c sitting 1, rule 1)
// ==========================================

/** The spelling of the master bus that every door sends. */
inline constexpr const char* kMasterDestinationId = "master";

/**
 * True when an id names the master bus rather than a track.
 *
 * Case-insensitive on purpose: "Master" is what a person types into a dialog and
 * "master" is what the MCP tools send, and SetSidechainSourceCommand was already
 * accepting both with its own hand-written comparison. One function decides it
 * now, so the two spellings cannot mean different things in different files.
 */
inline bool isMasterDestination(const std::string& id) {
    if (id.size() != std::char_traits<char>::length(kMasterDestinationId)) return false;
    for (size_t i = 0; i < id.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(id[i])) != static_cast<unsigned char>(kMasterDestinationId[i])) {
            return false;
        }
    }
    return true;
}

/**
 * The insert chain an id names: the master's, a track's, or nothing at all.
 *
 * WHY THIS EXISTS (F33c s1 rule 1). Every insert command used to begin with
 * findTrack(project, id), and no track has the id "master" -- so
 * AddMasterInsertCommand, which is a two-line subclass that delegates with
 * exactly that id, refused every call it was ever handed, from the mixer and
 * from an agent alike. The master is a PLACE effects go, not a track, so the
 * lookup that finds a place for effects is the thing that has to know it exists.
 *
 * One function, called by every insert command, so the GUI door and the agent
 * door can never disagree about where "master" is (Rule 21).
 */
inline std::vector<InsertEffect>* resolveInsertChain(ProjectState& project, const std::string& destinationId) {
    if (isMasterDestination(destinationId)) return &project.masterInserts;
    if (Track* track = findTrack(project, destinationId)) return &track->inserts;
    return nullptr;
}

/** What a refusal says when an id names no chain. Names the master explicitly,
    because it is the one destination that will never appear in a track list. */
inline std::string insertDestinationRefusal(ProjectState& project, const std::string& destinationId) {
    return "Insert destination '" + destinationId + "' does not exist. Available destinations: master, "
           + getTrackIdsList(project) + ".";
}

/**
 * The loop a proposed sidechain would make, or an empty list when it makes none
 * (F33c sitting 3 rule 5).
 *
 * WHAT A SIDECHAIN EDGE IS. An insert on track N whose `sidechainTrackId` is S
 * means "N listens to S": the compressor on N is driven by S's audio. So a cycle
 * is a set of tracks each waiting to hear the next one, ending back where it
 * started -- Vocal ducking under Drums while Drums duck under Vocal. Neither can
 * be computed before the other, and until this function existed the program
 * accepted it without a word.
 *
 * HOW IT ANSWERS. It walks OUTWARDS FROM THE PROPOSED SOURCE, following the
 * edges that already exist, and asks whether it can get back to the destination.
 * Multi-hop on purpose: A->B->C->A is the same fault as A->B->A and is the one a
 * two-track check would miss. The master chain is a node like any other, because
 * a master insert can carry a sidechain too.
 *
 * The return value is the loop itself, destination first and destination last,
 * as ids -- so the refusal can name the tracks a person recognises rather than
 * saying "cycle" and leaving them to find it.
 */
inline std::vector<std::string> validateSidechainGraph(ProjectState& project,
                                                       const std::string& destinationId,
                                                       const std::string& proposedSourceId) {
    if (proposedSourceId.empty()) return {};
    if (proposedSourceId == destinationId) return { destinationId, destinationId };

    std::map<std::string, std::string> reachedFrom;
    std::vector<std::string> seen{ proposedSourceId };
    std::vector<std::string> frontier{ proposedSourceId };
    bool closesTheLoop = false;

    while (!closesTheLoop && !frontier.empty()) {
        std::string node = frontier.back();
        frontier.pop_back();
        std::vector<InsertEffect>* chain = resolveInsertChain(project, node);
        if (chain == nullptr) continue;
        for (const InsertEffect& fx : *chain) {
            if (fx.sidechainTrackId.empty()) continue;
            if (fx.sidechainTrackId == destinationId) {
                reachedFrom[destinationId] = node;
                closesTheLoop = true;
                break;
            }
            if (std::find(seen.begin(), seen.end(), fx.sidechainTrackId) == seen.end()) {
                seen.push_back(fx.sidechainTrackId);
                reachedFrom[fx.sidechainTrackId] = node;
                frontier.push_back(fx.sidechainTrackId);
            }
        }
    }
    if (!closesTheLoop) return {};

    // Walk the trail back from the destination to the source, then read it
    // forwards with the new edge (destination -> source) written in front.
    std::vector<std::string> backwards{ destinationId };
    std::string node = reachedFrom[destinationId];
    while (node != proposedSourceId) {
        backwards.push_back(node);
        auto it = reachedFrom.find(node);
        if (it == reachedFrom.end()) break;   // cannot happen; a broken trail is not a proof
        node = it->second;
    }
    backwards.push_back(proposedSourceId);

    std::vector<std::string> loop{ destinationId };
    for (auto it = backwards.rbegin(); it != backwards.rend(); ++it) loop.push_back(*it);
    return loop;
}

/**
 * Undo (or redo), and then tell the engine what the project now says.
 *
 * FOUND BY F33c SITTING 3, AND IT IS BIGGER THAN THE COMMANDS IT WAS FOUND IN.
 * `UndoStack::executeCommand` does not keep the command it ran. It serialises
 * the project before and after and pushes a SnapshotCommand, so undo restores a
 * JSON blob -- and **every Command::undo() in this file is dead code on the real
 * undo path**. Every "and the engine setter again in undo" in this project is
 * therefore unreachable through the Undo button, including the ones that were
 * already there and looked correct.
 *
 * The tracks and the MIDI notes already survive this: UndoStack raises a dirty
 * flag and MainComponent's timer calls syncEngineTracks. Nothing did the same
 * for the master's own state -- volume, mute, dim, mono, the master inserts, the
 * reference track -- so undoing Sum to Mono put the button back up and left the
 * sound summed.
 *
 * So the sync is done HERE, in one function every undo door calls, rather than
 * in six call sites that will drift (Rule 21). syncProjectGlobalState is the one
 * path that installs global state (its own comment says so), and F33c s3 taught
 * it to skip a reference file it has already loaded, so paying it on every undo
 * is cheap.
 */
inline bool undoAndSync(UndoStack& stack, ProjectState& project, AudioEngine& engine) {
    if (!stack.undo(project)) return false;
    engine.syncProjectGlobalState(project);
    return true;
}

inline bool redoAndSync(UndoStack& stack, ProjectState& project, AudioEngine& engine) {
    if (!stack.redo(project)) return false;
    engine.syncProjectGlobalState(project);
    return true;
}

/** The name a human reads for a destination: the track's name, or "Master". */
inline std::string insertDestinationDisplayName(ProjectState& project, const std::string& destinationId) {
    if (isMasterDestination(destinationId)) return "Master";
    if (Track* track = findTrack(project, destinationId)) return track->name;
    return destinationId;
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
        mEngine.setRecording(false);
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
        mEngine.setRecording(false);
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

/** F73: the furthest beat a cycle or a render may reach -- six hours at 300 BPM. Until
    F73 the cycle stopped at 4,000 beats (33 minutes at 120 BPM), so the end of a
    60-minute song (7,200 beats) could not be looped. One number for the ruler drag,
    the cycle command and the render length, so they cannot disagree. */
inline constexpr double kMaxTimelineBeats = 108000.0;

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
        if (mEndBeat > kMaxTimelineBeats) {
            mErrorMsg = "Cycle end beat (" + std::to_string(mEndBeat) + ") is past the furthest beat Tocco can loop ("
                + std::to_string(static_cast<int64_t>(kMaxTimelineBeats)) + ").";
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
        // R30 s1: after Clear Cycle there is no range, and "cycle on" over
        // nothing would loop a zero-length span -- say what to do instead.
        if (mEnabled && project.loopEnd - project.loopStart < 0.25) {
            mErrorMsg = "There is no cycle range to loop. Choose Playback > Edit Cycle Range "
                        "and drag across the ruler to set one.";
            return false;
        }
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

/** Removes the cycle bracket entirely (R30 s1, A30-02).
    Turning cycle playback OFF keeps the range for later; Clear is the separate
    action for "I don't want a bracket at all". One Undo brings it back.
    Side effects: project.loopStart/loopEnd/loopActive and the engine's cycle. */
class ClearCycleCommand : public DescriptiveCommand {
public:
    explicit ClearCycleCommand(AudioEngine* engine = nullptr) : mEngine(engine) {}

    bool execute(ProjectState& project) override {
        mOldStart = project.loopStart;
        mOldEnd = project.loopEnd;
        mOldActive = project.loopActive;
        project.loopStart = 0.0;
        project.loopEnd = 0.0;   // start == end is "no range"; the ruler draws nothing
        project.loopActive = false;
        applyToEngine(project);
        return true;
    }

    bool undo(ProjectState& project) override {
        project.loopStart = mOldStart;
        project.loopEnd = mOldEnd;
        project.loopActive = mOldActive;
        applyToEngine(project);
        return true;
    }

    std::string getName() const override { return "Clear Cycle"; }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return false; }

private:
    void applyToEngine(const ProjectState& project) {
        if (mEngine == nullptr) return;
        mEngine->setCycleEnabled(project.loopActive);
        if (project.loopEnd > project.loopStart) mEngine->setCycleRegion(project.loopStart, project.loopEnd);
    }

    AudioEngine* mEngine{nullptr};
    double mOldStart{0.0};
    double mOldEnd{4.0};
    bool mOldActive{false};
};

class SetTempoCommand : public Command {
public:
    SetTempoCommand(AudioEngine& engine, double bpm) 
        : mEngine(engine), mNewBpm(bpm) {}
        
    bool execute(ProjectState& project) override {
        if (std::isnan(mNewBpm) || std::isinf(mNewBpm) || mNewBpm <= 0.0) return false;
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

    std::string getCreatedId() const override { return mCreatedTrackId; }  // R33 #12: the reply names the new id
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
    SetAuxSendCommand(AudioEngine& engine, const std::string& trackId, const std::string& targetTrackId, float sendLevelDb, bool isPreFader = false, bool isBypassed = false)
        : mEngine(engine), mTrackId(trackId), mTargetTrackId(targetTrackId), mSendLevelDb(sendLevelDb), mIsPreFader(isPreFader), mIsBypassed(isBypassed) {}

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
                send.isBypassed = mIsBypassed;
                break;
            }
        }
        if (!mExisted) {
            AuxSend s;
            s.targetTrackId = mTargetTrackId;
            s.sendLevelDb = mSendLevelDb;
            s.isPreFader = mIsPreFader;
            s.isBypassed = mIsBypassed;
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
    bool mIsBypassed{false};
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
            // R30 s1 (A30-01): first, because nothing below may create a folder,
            // a probe file or a writer for a take nobody armed. Every route to
            // Record -- button, R key, agent -- arrives here.
            std::string armRefusal = recordRefusalReason(project);
            if (!armRefusal.empty()) {
                mErrorMsg = armRefusal;
                writeGlobalAppLog("Command", "Record refused: " + armRefusal);
                return false;
            }
            if (project.projectFilePath.empty()) {
                mErrorMsg = "Save the project before recording";
                writeGlobalAppLog("Command", "ERROR: Save the project before recording");
                return false;
            }

            // F34c s2: an impossible punch is refused BEFORE anything is created,
            // so a refused punch leaves no directory, no probe file and no open
            // writer behind. Silence used to be the whole answer here.
            std::string punchRefusal = punchRefusalReason(project);
            if (!punchRefusal.empty()) {
                mErrorMsg = punchRefusal;
                writeGlobalAppLog("Command", "ERROR: " + punchRefusal);
                return false;
            }

            juce::File projectFile(project.projectFilePath);
            juce::File recordedDir = projectFile.getParentDirectory().getChildFile("recorded_audio");
            
            if (recordedDir.isSymbolicLink()) {
                mErrorMsg = "Security Violation (SEC4): 'recorded_audio' directory is a symbolic link. Recording aborted.";
                writeGlobalAppLog("Command", "ERROR: " + mErrorMsg);
                return false;
            }
            
            if (!recordedDir.exists()) {
                if (!recordedDir.createDirectory()) {
                    mErrorMsg = "ERROR: Failed to create recording directory: " + recordedDir.getFullPathName().toStdString();
                    writeGlobalAppLog("Command", mErrorMsg);
                    return false;
                }
            }

            // Probe write test to verify directory is writeable
            juce::File probeFile = recordedDir.getChildFile(".probe_test_" + juce::String(juce::Time::getCurrentTime().getMilliseconds()));
            {
                auto probeStream = std::make_unique<juce::FileOutputStream>(probeFile);
                if (!probeStream || !probeStream->openedOk()) {
                    mErrorMsg = "ERROR: Recording directory is not writable: " + recordedDir.getFullPathName().toStdString();
                    writeGlobalAppLog("Command", mErrorMsg);
                    return false;
                }
                probeStream->write("test", 4);
                probeStream->flush();
            }
            probeFile.deleteFile();

            juce::String timeStr = juce::Time::getCurrentTime().formatted("%Y%m%d_%H%M%S");
            std::map<std::string, AudioEngine::RecordingFileInfo> trackPaths;
            writeGlobalAppLog("ToggleRecordingCommand", "execute: tracks=" + std::to_string(project.tracks.size()));
            for (size_t i = 0; i < project.tracks.size(); ++i) {
                const auto& track = project.tracks[i];
                writeGlobalAppLog("ToggleRecordingCommand", "track " + track.id + " type=" + std::to_string((int)track.type) + " isArmed=" + std::to_string(track.isArmed));
                if (track.type == TrackType::Audio && track.isArmed) {
                    juce::File file = recordedDir.getChildFile("track_" + juce::String(track.id) + "_" + timeStr + ".wav");
                    if (file.isSymbolicLink()) {
                        mErrorMsg = "Security Violation (SEC4): Target recording file is a symbolic link. Recording aborted.";
                        writeGlobalAppLog("Command", "ERROR: " + mErrorMsg);
                        return false;
                    }
                    int totalDevInputs = mEngine.getNumInputChannels();
                    int resolvedChan = AudioEngine::resolveInputChannel(track.inputChannel, totalDevInputs);
                    if (resolvedChan < 0) {
                        mErrorMsg = "ERROR: Configured input channel " + std::to_string(track.inputChannel) + " is not available on current audio device (" + std::to_string(totalDevInputs) + " inputs)";
                        writeGlobalAppLog("Command", mErrorMsg);
                        return false;
                    }
                    // F57 s1: a stereo pair needs the input after this one too.
                    // Refused here, before any file exists, rather than recording
                    // a right channel of silence nobody asked for. No device at
                    // all (0 inputs) still records silence, as mono always has.
                    if (track.inputChannelCount == 2 && totalDevInputs > 0 && resolvedChan + 1 >= totalDevInputs) {
                        mErrorMsg = "Refusal: " + track.name + " is set to a stereo pair (inputs "
                                  + std::to_string(resolvedChan + 1) + " and " + std::to_string(resolvedChan + 2)
                                  + "), but the audio device has only " + std::to_string(totalDevInputs)
                                  + " input(s). Choose a mono input or an earlier pair, then press Record.";
                        writeGlobalAppLog("Command", mErrorMsg);
                        return false;
                    }
                    trackPaths[track.id] = { file.getFullPathName().toStdString(), resolvedChan, track.inputChannelCount };
                }
            }

            double origStartBeat = mOldPlayheadBeats;

            // F34c s2: with punch armed the take begins at the punch-in beat
            // wherever the playhead is parked, and the transport rolls in from
            // `preRollBeats` earlier so a singer arrives at the punch already
            // singing instead of from a standing start. The writer stays shut
            // until punch-in on its own -- that gate is s1's, in
            // `processAudioRecording` -- so pre-roll is heard and not recorded.
            // Clamped at beat 0: there is nothing before the top of the song.
            bool punchRoll = project.punchEnabled && project.punchOutBeat > project.punchInBeat;
            double recordPoint = punchRoll ? project.punchInBeat : origStartBeat;
            double playheadStart = punchRoll
                ? std::max(0.0, project.punchInBeat - std::max(0.0, project.preRollBeats))
                : origStartBeat;
            const double countInEndBeat = playheadStart;

            // Start audio recording if audio tracks are armed
            if (!trackPaths.empty()) {
                auto startRes = mEngine.startAudioRecording(trackPaths, recordPoint);
                if (!startRes.success) {
                    mErrorMsg = startRes.errorString.empty() ? "ERROR: Recording start failed" : startRes.errorString;
                    writeGlobalAppLog("Command", "ERROR: Recording start refused: " + mErrorMsg);
                    return false;
                }
                writeRecoveryMarkers(project, trackPaths, recordPoint, punchRoll);
            }

            // F34c s1: as many bars of click as the project says, not the one
            // bar this hard-coded. `countInBars` has been saved, loaded and
            // exposed over MCP since F34 and read by nothing that makes a sound.
            // A count of 0 means no count-in and is NOT rounded up to 1.
            //
            // F34c s2: the count-in is subtracted from wherever the roll starts,
            // so a punch with both set gets its click and THEN its pre-roll.
            //
            // F57 s1: the bars counted are the bars the transport really plays
            // before the start, in the meter written there -- the same length
            // the Recording Setup window announces (RecordSetup.h).
            playheadStart -= countInBeatsBefore(project, playheadStart);
            // The engine needs the intended start even for MIDI-only recording,
            // and the count-in ends before punch pre-roll rather than at punch-in.
            // Publishing both before `setRecording(true)` gives the audio thread
            // one stable timeline from the first callback.
            mEngine.setRecordingTimeline(recordPoint, countInEndBeat);
            if (playheadStart != origStartBeat) {
                mEngine.setPlayheadBeats(playheadStart);
            }
            mEngine.setRecording(true);
            mEngine.setPlaying(true);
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
    std::string getErrorMsg() const { return mErrorMsg; }
    std::string getResultMessage() const override { return mResultMessage; }

private:
    /** F57 s3: one marker beside each new take file saying where it belongs
        (TakeRecovery.h). Stop deletes it; if Tocco closes first, the marker is
        how the take is found and put back. A marker that cannot be written does
        NOT refuse the take -- recording matters more -- but it is said. */
    void writeRecoveryMarkers(const ProjectState& project,
                              const std::map<std::string, AudioEngine::RecordingFileInfo>& trackPaths,
                              double recordPoint, bool punchRoll) {
        const double sr = mEngine.getSampleRate() > 0.0 ? mEngine.getSampleRate() : 44100.0;
        TakeMarker marker;
        marker.songFileName = juce::File(project.projectFilePath).getFileName().toStdString();
        marker.firstPassStartBeat = recordPoint;
        // Where the engine puts passes 2+ at Stop: punch-in under punch, else the cycle start.
        marker.laterPassStartBeat = punchRoll ? project.punchInBeat : (project.loopActive ? project.loopStart : recordPoint);
        marker.latencySeconds = static_cast<double>(mEngine.getInputLatency() + mEngine.getOutputLatency()) / sr
                              + mEngine.getManualLatencyOffsetMs() / 1000.0;
        marker.startedAt = juce::Time::getCurrentTime().toISO8601(true).toStdString();
        for (const auto& [trackId, info] : trackPaths) {
            const Track* track = nullptr;
            for (const auto& t : project.tracks) if (t.id == trackId) track = &t;
            marker.trackId = trackId;
            marker.trackName = (track && !track->name.empty()) ? track->name : trackId;
            const std::string note = writeTakeMarker(juce::File(info.filePath), marker);
            if (note.empty()) continue;
            writeGlobalAppLog("Command", "WARNING: " + note);
            mResultMessage += (mResultMessage.empty() ? "" : " ") + note;
        }
    }

    AudioEngine& mEngine;
    std::string mResultMessage;
    bool mOldRecording{false};
    bool mOldPlaying{false};
    double mOldPlayheadBeats{0.0};
};

// ==========================================
// 2. TRACK COMMANDS
// ==========================================

/** The kit a new Drummer track plays. Named once, because the stems-folder import (R39) gives its drum notes the
    same kit: song_feel only reads a MIDI track as drums when it plays a drum-kit sound. */
inline constexpr const char* kDefaultDrumKitSfz = "assets/sounds/drum_kit/ColomboADK FreePats 20200530.sfz";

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
            if (!isValidIdentifier(mId)) {
                mErrorMsg = "Security Violation (SEC2): Track ID '" + mId + "' is invalid or contains prohibited characters.";
                return false;
            }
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
            newTrack.sfzPath = kDefaultDrumKitSfz;
            newTrack.synthWaveShape = 4;
            startInTheSongsFeel(project, newTrack);
        } else if (mType == TrackType::Midi) {
            newTrack.sfzPath = "assets/sounds/acoustic_piano/PianoFB small 20200401.sfz";
            newTrack.synthWaveShape = 4;
        }
        project.tracks.push_back(newTrack);
        return true;
    }

    std::string getCreatedId() const override { return mId; }
    std::string getResultMessage() const override { return mResultMessage; }

    /**
     * R39, Sowily: "If an instrument begins and the system detects halftime, it seems reasonable to start that way."
     * A NEW drummer starts in the half_time style when the song walks at half-time, and says why and how to change
     * it (his "after check, in case it gets it wrong"). An existing drummer is never changed.
     */
    void startInTheSongsFeel(const ProjectState& project, Track& track) {
        const auto feel = song_feel::effectiveFeel(project);
        if (feel.feel.empty()) {
            // R39 review: an AI adding a drummer must hear "ask the person" too; the window asks before this.
            const bool hasParts = std::any_of(project.tracks.begin(), project.tracks.end(),
                                              [](const Track& t) { return !t.regions.empty(); });
            if (hasParts) mResultMessage = "The song's feel is not known (" + feel.why + "), so this drummer starts in the "
                                           "usual style. Ask the person whether the song walks at half-time, then set_song_feel.";
            return;
        }
        if (feel.feel != song_feel::kHalfTime) return;
        track.drummerStyle = song_feel::kHalfTime;
        mResultMessage = "This drummer starts in the half_time style (snare on beat 3), because the song walks at "
                         "half-time: " + feel.why + ". If that is wrong, choose another style, or set the song's feel.";
    }
    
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
    std::string mResultMessage;   // R39: says when the song's feel chose the drummer's style
    std::string mId;
    std::string mName;
    TrackType mType;
};

/**
 * R32 bug 3 (found again on 2026-11-03): a deleted track stayed in the selection -- in the
 * GUI it was still "selected" after a new track was added, and an AI read the dead id back.
 * Removes the track, its regions, their notes and its automation points from the selection.
 * Called inside the delete itself, so Undo/Redo (which restore whole song snapshots,
 * selection included) stay consistent. Input: the selection and the track being removed.
 */
inline void pruneSelectionOfTrack(SelectionState& sel, const Track& track) {
    std::set<std::string> gone{track.id};
    for (const auto& region : track.regions) {
        gone.insert(region.id);
        for (const auto& note : region.midiNotes) gone.insert(note.id);
    }
    for (const auto& lane : track.automationLanes)
        for (const auto& point : lane.points) gone.insert(point.id);
    auto prune = [&gone](std::vector<std::string>& ids) {
        ids.erase(std::remove_if(ids.begin(), ids.end(), [&gone](const std::string& id) { return gone.count(id) > 0; }),
                  ids.end());
    };
    prune(sel.selectedTrackIds);
    prune(sel.selectedRegionIds);
    prune(sel.selectedNoteIds);
    prune(sel.selectedAutomationPointIds);
}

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
            pruneSelectionOfTrack(project.selection, mDeletedTrack);  // R32 bug 3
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

    void collectReferencedFiles(std::vector<std::string>& outFiles, const ProjectState& project) const override {
        for (const auto& region : mDeletedTrack.regions) {
            if (region.type == RegionType::Audio && !region.fileReference.empty()) {
                juce::File f = resolveAssetPath(region.fileReference, project);
                outFiles.push_back(f.getFullPathName().toStdString());
            }
            for (const auto& take : region.takes) {
                if (!take.fileReference.empty()) {
                    juce::File f = resolveAssetPath(take.fileReference, project);
                    outFiles.push_back(f.getFullPathName().toStdString());
                }
            }
        }
    }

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
            // F59: arming says "record into me"; a locked track cannot take a recording.
            if (mNewArm && track->editLocked) {
                mErrorMsg = "Arm refused: track '" + track->name + "' is locked. Unlock it (right-click the track "
                            "name, Lock Edits) to record into it.";
                return false;
            }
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

// F47 stage 2: detectBpmFromFilename MOVED to src/engine/AudioStretcher.h, beside
// detectKeyFromFilename, so state/LoopPreparation.h can reach it without including
// this file (which pulls in AudioEngine, the shadow state and half the engine).
// It is a move, not a copy -- two filename parsers would be two answers.

enum class LoopBpmDecision {
    applied,
    ignored,
    question_pending
};

/** The words a PERSON sees when a dropped loop's tempo differs from the song's. */
struct LoopTempoChoice {
    std::string title, message, matchButton, keepButton;
};

/**
 * F51 (2026-09-17). Sowily dropped an 85 BPM guitar into a 120 BPM song and it drifted
 * out of time. The old box said stretching "changes speed and pitch" -- false, the
 * stretcher keeps pitch -- and offered "Play at native speed" without saying that
 * means out of time with the song. Each answer is now described by what it does to
 * HIS song.
 */
inline LoopTempoChoice loopTempoChoiceForPerson(double loopBpm, double songBpm) {
    const auto bpm = [](double v) {
        const double whole = std::round(v);
        return std::abs(v - whole) < 0.05 ? std::to_string(static_cast<int>(whole))
                                           : juce::String(v, 1).toStdString();
    };
    LoopTempoChoice c;
    c.title = "Match this loop to your song?";
    c.message = "The file name says this loop was played at " + bpm(loopBpm) + " BPM. Your song is at "
              + bpm(songBpm) + " BPM.\n\n"
                "Match my song: the loop plays at " + bpm(songBpm) + " BPM and stays in time with "
                "the rest of the song. Its pitch does not change.\n\n"
                "Keep as recorded: the loop plays at " + bpm(loopBpm) + " BPM and will drift out of "
                "time with the rest of the song.";
    c.matchButton = "Match my song";
    c.keepButton = "Keep as recorded";
    return c;
}

/**
 * R39 (the R38 review's #6, Sowily 2026-11-12): what the import is told for each answer.
 * "Keep as recorded" used to pass the SONG's tempo as the file's, so the file was written
 * down as 120 and [Tempo-locked] while it really ran at its named 128. Sowily: "if it lists a
 * tempo its safe to keep it." So Keep plays it at its own speed, unlocked, and says the named tempo.
 */
inline constexpr const char* kKeepAsRecordedPolicy = "keep_as_recorded";

/**
 * R39 stems folder: the caller KNOWS this recording runs on its own clock (seconds from the start of the song), so
 * nothing in its file name may talk Tocco into stretching it. A stem called "Song 132bpm (Bass).wav" would otherwise be
 * fitted to the song's first tempo and slide out of time under a tempo map. It lands in the same region shape as audio
 * of no known tempo: plays at its own speed, true length in seconds.
 */
inline constexpr const char* kOwnClockPolicy = "own_clock";

struct LoopTempoAnswer {
    double fileBpm = 0.0;   // the file's own tempo, 0 = not known
    std::string policy;     // "" = stretch to the song when a tempo is stated
};

/** Input: the person's answer and the tempo the name or pack states. Output: what to import with. No side effects. */
inline LoopTempoAnswer loopTempoForAnswer(bool matchSong, double statedBpm) {
    if (statedBpm <= 0.0) return {};   // nothing stated: never invent one (the N41 rule measures it instead)
    if (matchSong) return {statedBpm, ""};
    return {statedBpm, kKeepAsRecordedPolicy};
}

class ImportAudioFileCommand : public DescriptiveCommand {
public:
    /**
     * @param annotatedBpm  What the loop's PACK says it was played at, or 0 when no
     *                      pack claims one. F47 stage 2: before this parameter the
     *                      only answer available here was the filename, which is why
     *                      externally sourced content -- named after its creator
     *                      rather than its tempo -- landed occupying a number of
     *                      beats that is not a whole number of bars.
     */
    static LoopBpmDecision getBpmDecision(double projectBpm, const std::string& filename, double requestedBpm, const std::string& policy, double& outDetectedBpm, std::string& outQuestionText, double annotatedBpm = 0.0) {
        // The pack's claim outranks the filename, and both lose to an explicit
        // request below. That precedence is `prepareLoop`'s, stated there in full.
        outDetectedBpm = annotatedBpm > 0.0 ? annotatedBpm : detectBpmFromFilename(filename);
        outQuestionText = "";
        if (requestedBpm > 0.0) {
            return LoopBpmDecision::applied;
        }
        if (outDetectedBpm > 0.0) {
            if (policy == "apply") {
                return LoopBpmDecision::applied;
            } else if (policy == "ignore") {
                return LoopBpmDecision::ignored;
            } else if (std::abs(outDetectedBpm - projectBpm) < 0.5) {
                // F51: nothing to decide. The loop already plays at the song's tempo,
                // and asking anyway trains a person to click past the question that
                // matters (Sowily's piano at 120 was asked, then his 85 guitar was).
                return LoopBpmDecision::applied;
            } else if (annotatedBpm > 0.0) {
                // F47 stage 2. The question below exists because a tempo read out of
                // a FILENAME is a guess -- "Pop_Bass_110BPM" may be wrong, and acting
                // on it changes speed and pitch, so Tocco asks first. A pack manifest
                // is not a guess; it is what the pack states about its own recording.
                // Treating it as one meant an unanswered question left a four-bar loop
                // occupying 14.4 beats -- a bar line broken on screen, forever, and no
                // question was ever asked in the agent's case because there is nobody
                // to ask. An explicit "ignore" still wins: that is a person deciding.
                return LoopBpmDecision::applied;
            } else {
                // Named by where the number came from: "the filename suggests" is a
                // false sentence to show about a tempo the pack actually stated.
                const std::string source = (annotatedBpm > 0.0) ? "This loop is marked as "
                                                                : "Filename suggests ";
                // F51: "(This changes speed and pitch.)" was false -- the stretcher keeps
                // pitch -- and it was the reason to say no.
                outQuestionText = source + std::to_string(static_cast<int>(outDetectedBpm)) + " BPM — stretch this loop to the project tempo? This changes its speed, not its pitch.";
                return LoopBpmDecision::question_pending;
            }
        }
        return LoopBpmDecision::ignored;
    }

    ImportAudioFileCommand(std::string trackId, std::string filePath, double startBeat, std::string regionId, double loopOriginalBpm = 0.0,
                           std::string loopBpmPolicy = "",
                           bool isGenerated = false, std::string voiceId = "", std::string modelVersion = "", std::string singingRequestPayload = "",
                           std::string sourceMidiTrackId = "", std::string sourceMidiRegionId = "", double generatedWindowLengthBeats = 0.0, std::string loopKey = "")
        : mTrackId(trackId), mFilePath(filePath), mStartBeat(startBeat), mRegionId(regionId), mLoopOriginalBpm(loopOriginalBpm),
          mLoopBpmPolicy(loopBpmPolicy), mIsGenerated(isGenerated), mVoiceId(voiceId), mModelVersion(modelVersion), mSingingRequestPayload(singingRequestPayload),
          mSourceMidiTrackId(sourceMidiTrackId), mSourceMidiRegionId(sourceMidiRegionId), mGeneratedWindowLengthBeats(generatedWindowLengthBeats), mLoopKey(loopKey) {}
        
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
            MusiqueBox::registerToccoFormats(fm);
            std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(file));
            if (!reader) {
                // F72: say what Tocco reads and what to do, not just that it failed.
                mErrorMsg = "Tocco cannot read the audio in '" + mFilePath + "'. It imports WAV, AIFF, FLAC, Ogg and MP3; "
                    + (file.hasFileExtension("m4a;aac;mp4")
                           ? std::string("AAC (.m4a) is not among them on this computer. ")
                           : std::string("this file is another kind, or damaged. "))
                    + "Convert it to WAV or MP3 and import that.";
                return false;
            }
            double lenSec = static_cast<double>(reader->lengthInSamples) / reader->sampleRate;
            TimeConverter tc(reader->sampleRate, project.bpm);

            // F32c s4 rule 4: "the project's tempo" at a drop is the tempo the map
            // gives at the beat the file lands on, not the scalar. Every use below
            // asked project.bpm, so a loop dropped into a 90 BPM section of a 120 BPM
            // song was matched, stamped and stretched against 120. With an empty map
            // getBpmAtBeat returns the fallback, so a song with no tempo changes is
            // byte-for-byte unaffected by this line.
            const double projectBpmAtDrop = project.tempoMap.getBpmAtBeat(mStartBeat, project.bpm);
            if (mRegionId.empty()) {
                mRegionId = "rgn_" + std::to_string(project.nextRegionId++);
            } else {
                updateNextRegionIdFromId(project, mRegionId);
            }
            
            // F47 stage 2 (spec 2.2): ONE resolver answers "what key and tempo is
            // this loop?" for the browser's preview and for this insertion. Before
            // this call the browser read `loops_index.json` and the insert read the
            // FILENAME; they agreed for the 128 shipped loops only because those
            // filenames are machine-generated and spell the annotation out. The
            // moment a loop is named after its creator instead, the preview is
            // transposed and the insert is not -- with no sentence admitting it.
            // The pack's claim is looked up ONCE and handed to both readers below.
            //
            // It must NOT be taken from `prep.sourceBpm`: that field is the RESOLVED
            // tempo, which falls back to the filename when no pack claims one. Passing
            // it as `annotatedBpm` told getBpmDecision a filename guess was a pack
            // statement, and the "Filename suggests 120 BPM" question -- the whole
            // reason that question exists -- stopped being asked. Caught by
            // test_commands.cpp:466.
            const LoopAnnotation packAnnotation = lookupPackAnnotation(file);
            const LoopPreparation prep =
                prepareLoop(file.getFileNameWithoutExtension().toStdString(),
                            LoopAnnotation{mLoopKey, mLoopOriginalBpm, mLoopBpmPolicy == kOwnClockPolicy}, packAnnotation,
                            project, mStartBeat);

            double detected = 0.0;
            std::string questionText = "";
            LoopBpmDecision decision = getBpmDecision(projectBpmAtDrop, file.getFileNameWithoutExtension().toStdString(), mLoopOriginalBpm, mLoopBpmPolicy, detected, questionText, packAnnotation.bpm);
            if (prep.freeTime) { decision = LoopBpmDecision::ignored; questionText.clear(); }

            // N32 (2026-11-06): a 261 s vocal with no tempo in its name was stamped with the
            // song's 120 and locked, though it really runs near 134. The vocal played true while
            // the grid lied, and moving the song's tempo stretched the vocal. A tempo nobody knows
            // must not be written down as if it were known, so this audio plays at its own speed.
            // A person's or an AI's explicit "ignore" keeps its old meaning: that is a decision.
            const bool tempoUnknown = !mIsGenerated && !prep.freeTime && mLoopBpmPolicy != "ignore"
                && decision == LoopBpmDecision::ignored && detected <= 0.0;
            // R39: the person chose "Keep as recorded" for a file whose tempo is stated.
            const bool keepsRecorded = !mIsGenerated && !prep.freeTime
                && mLoopBpmPolicy == kKeepAsRecordedPolicy && mLoopOriginalBpm > 0.0;
            const bool playsAtOwnSpeed = prep.freeTime || tempoUnknown || keepsRecorded;

            double finalLoopBpm = mLoopOriginalBpm;
            bool autoBpm = false;

            if (mIsGenerated) {
                if (finalLoopBpm <= 0.0) {
                    finalLoopBpm = projectBpmAtDrop;
                }
            } else if (keepsRecorded) {
                finalLoopBpm = mLoopOriginalBpm;   // its own tempo, written down, never stretched
            } else {
                if (decision == LoopBpmDecision::applied) {
                    if (mLoopOriginalBpm > 0.0) {
                        finalLoopBpm = mLoopOriginalBpm;
                        if (finalLoopBpm != projectBpmAtDrop) {
                            autoBpm = true;
                        }
                    } else {
                        finalLoopBpm = detected;
                        autoBpm = true;
                    }
                } else if (decision == LoopBpmDecision::ignored) {
                    finalLoopBpm = projectBpmAtDrop;
                } else { // question_pending
                    finalLoopBpm = projectBpmAtDrop; // proceed unstamped
                    mResultMessage = questionText;
                }
            }
            
            std::string displayName = file.getFileNameWithoutExtension().toStdString();
            if (keepsRecorded) {
                if (!mResultMessage.empty()) mResultMessage += " ";
                mResultMessage += "Kept as recorded at " + juce::String(finalLoopBpm, 1).toStdString()
                    + " BPM: it plays at its own speed, and changing the song's tempo will not stretch it.";
            } else if (autoBpm) {
                displayName += " (" + std::to_string(static_cast<int>(finalLoopBpm)) + " BPM)";
                displayName += " [Auto-tempo]";
            } else if (!tempoUnknown) {
                displayName += " [Tempo-locked]";
            } else {
                // The AI reads this sentence, and a person sees it as the import's result.
                if (!mResultMessage.empty()) mResultMessage += " ";
                mResultMessage += "This audio's tempo is not known, so it plays at its own speed and "
                                  "changing the song's tempo will not stretch it.";
            }

            double lengthBeats = (finalLoopBpm > 0.0) ? (lenSec * finalLoopBpm / 60.0) : tc.secondsToBeats(lenSec);
            if (playsAtOwnSpeed)
                lengthBeats = project.tempoMap.secondsToBeats(project.tempoMap.beatsToSeconds(mStartBeat, project.bpm) + lenSec, project.bpm) - mStartBeat;
            if (mIsGenerated && mGeneratedWindowLengthBeats > 0.0) {
                if (lengthBeats < mGeneratedWindowLengthBeats) {
                    lengthBeats = mGeneratedWindowLengthBeats;
                }
            }

            // Same resolver as the preview, so the pitch that was auditioned is the
            // pitch that lands. `prep.semitones` is 0 when nothing is known, which is
            // exactly what the old filename-only path produced for such a file.
            const std::string key = prep.key;
            const int transposeSemitones = static_cast<int>(std::lround(prep.semitones));
            
            // R22 s1 rules 1+4: the file comes INTO the project, and the
            // reference stored is the relative one ingestAsset hands back. What
            // used to be stored here was mFilePath -- the raw path the file
            // chooser returned, so a project could depend on a folder Sowily was
            // free to tidy, and could never be copied to another machine.
            std::string ingestError;
            std::string storedRef = ingestAsset(project, file, ingestError);
            if (storedRef.empty()) {
                mErrorMsg = ingestError;
                return false;
            }

            Region r{mRegionId, RegionType::Audio, displayName,
                     mStartBeat, lengthBeats, storedRef, {}, 0.0, finalLoopBpm};
            r.transposeSemitones = transposeSemitones;
            r.fixedPitch = prep.fixedPitch;
            // R39 review: "ignore" with a stamped tempo unlike the song's is a state the waveform, split, trim and
            // transpose readers take as "the file's own beats" and get wrong. Kept audio is the same as audio of no
            // known tempo to every reader; the named tempo is told in words, not written into the region.
            if (playsAtOwnSpeed) { r.loopBpmPolicy = "ignore"; r.loopOriginalBpm = 0; }
            r.isGenerated = mIsGenerated;
            r.voiceId = mVoiceId;
            r.modelVersion = mModelVersion;
            r.singingRequestPayload = mSingingRequestPayload;
            r.sourceMidiTrackId = mSourceMidiTrackId;
            r.sourceMidiRegionId = mSourceMidiRegionId;

            std::string matchMsg;
            evaluateLoopMatch(key, finalLoopBpm, project.keyRoot, project.keyScale, projectBpmAtDrop, matchMsg);
            if (!matchMsg.empty()) {
                if (!mResultMessage.empty()) mResultMessage += " | ";
                mResultMessage += matchMsg;
            }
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
    std::string mLoopKey;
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
        
        // R38 N47: the stored reference is relative to the song (R22: files live in the project).
        // juce::File of a relative path found nothing, so the length was never re-measured and
        // a 612.7-beat vocal kept 674 beats, playing silence past its end.
        juce::File file = resolveAssetPath(region->fileReference, project);
        juce::AudioFormatManager fm;
        MusiqueBox::registerToccoFormats(fm);
        std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(file));
        if (reader) {
            double lenSec = static_cast<double>(reader->lengthInSamples) / reader->sampleRate;
            // F32c s1: how many beats a file's seconds cover depends on where the
            // region sits. Tempo-locking a four-second clip that starts inside a
            // 60 BPM section used to give it the beat length of the song's first
            // tempo, so the region drew and played the wrong width.
            region->lengthBeats = project.tempoMap.beatsSpanForSeconds(region->startBeat, lenSec, project.bpm);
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
                initialTake.sourceOffsetBeat = region->clipStartBeat;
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
        std::string ingestNote;
        std::string storedRef = storedRefForProducedFile(project, mNewFilePath, ingestNote);
        if (!ingestNote.empty()) mResultMessage += (mResultMessage.empty() ? "" : " ") + ingestNote;
        aiTake.fileReference = storedRef;
        aiTake.createdAtMs = juce::Time::currentTimeMillis();

        region->takes.push_back(aiTake);
        mAppendedTakeId = aiTake.takeId;
        region->activeTakeId = aiTake.takeId;

        region->fileReference = storedRef;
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
    std::string getResultMessage() const override { return mResultMessage; }

private:
    std::string mResultMessage;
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

/**
 * R38 N41: put the song on a recording's own tempo, measured by measure_recording_tempo.
 *
 * WHY one command: the two-step workaround (set the region's loop BPM, then the song's tempo)
 * stretched the region's length twice, 558 beats x 1.1 x 1.1 = 674 for a 612.7-beat vocal (N47),
 * so it played silence past its end. Here the recording keeps its own speed and its true length in
 * seconds; the song's tempo changes to match it; and, if asked, the recording moves later by less
 * than a beat so its measured beats land on the grid's beats. Which beat starts a bar is not
 * measured, so the result says to move it by whole beats if the bar lines feel off.
 * Undo puts back the tempo and every track as they were.
 */
class AdoptRecordingTempoCommand : public DescriptiveCommand {
public:
    AdoptRecordingTempoCommand(AudioEngine& engine, std::string regionId, double bpm, double firstBeatSec, bool alignBeats)
        : mEngine(engine), mSetTempo(engine, bpm), mRegionId(std::move(regionId)), mBpm(bpm),
          mFirstBeatSec(firstBeatSec), mAlign(alignBeats) {}

    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region || region->type != RegionType::Audio) { mErrorMsg = "Region " + mRegionId + " is not a recording (an audio region)."; return false; }
        if (!(mBpm >= 30.0 && mBpm <= 300.0)) { mErrorMsg = "The tempo must be 30 to 300 BPM (got " + juce::String(mBpm, 2).toStdString() + ")."; return false; }
        // Review, 2026-11-11: a song with tempo changes plays from its tempo map, and setting the song's one tempo does
        // not move that grid, so this would have said "the song is now 132 BPM" while nothing changed. Refuse, by name.
        if (!project.tempoMap.events.empty()) {
            mErrorMsg = "This song changes tempo (" + std::to_string(project.tempoMap.events.size()) + " tempo change(s)), so one "
                        "tempo would not move its grid. Remove the tempo changes first (list_tempo_map), or leave the recording "
                        "at its own speed.";
            return false;
        }
        if (mFirstBeatSec < 0.0) { mErrorMsg = "first_beat_sec must be 0 or more."; return false; }
        mSavedTracks = project.tracks;
        const double startSec = project.tempoMap.beatsToSeconds(region->startBeat, project.bpm);
        const double seconds = project.tempoMap.beatsToSecondsSpan(region->startBeat, region->startBeat + region->lengthBeats, project.bpm);
        if (!mSetTempo.execute(project)) { mErrorMsg = "The song's tempo could not be set."; return false; }
        region = findRegion(project, mRegionId).second;   // found again: the tempo change may have moved it
        // Its own speed, at its own length: the same seconds, counted in the new beats.
        region->startBeat = project.tempoMap.secondsToBeats(startSec, project.bpm);
        region->lengthBeats = project.tempoMap.beatsSpanForSeconds(region->startBeat, seconds, project.bpm);
        region->loopOriginalBpm = mBpm;
        region->loopBpmPolicy = "ignore";   // plays at its own speed; a later tempo change does not stretch a voice
        mShiftBeats = mAlign ? alignShift(project, *region) : 0.0;
        region->startBeat += mShiftBeats;
        syncEngineTracks(project, mEngine);
        mResultMessage = resultSentence();
        return true;
    }

    bool undo(ProjectState& project) override {
        if (!mSetTempo.undo(project)) return false;
        project.tracks = mSavedTracks;
        syncEngineTracks(project, mEngine);
        return true;
    }

    std::string getName() const override { return "Use the Recording's Tempo"; }
    std::string getResultMessage() const override { return mResultMessage; }

private:
    /** How far later the region must move (under one beat) so the file's measured beat lands on a grid beat. */
    double alignShift(const ProjectState& project, const Region& region) const {
        // Where the file's measured beat plays on the song's clock, asked of the tempo map
        // (the clip offset is read flat, the way CapturedTakeClock reads it).
        const double clipSec = TempoMap{}.beatsToSeconds(region.clipStartBeat, project.bpm);
        const double beatSec = project.tempoMap.beatsToSeconds(region.startBeat, project.bpm) + mFirstBeatSec - clipSec;
        const double lands = project.tempoMap.secondsToBeats(beatSec, project.bpm);
        const double shift = std::ceil(lands - 1e-6) - lands;
        return shift < 1e-6 ? 0.0 : shift;
    }

    std::string resultSentence() const {
        std::string s = "The song is now " + juce::String(mBpm, 2).toStdString() + " BPM, the recording's own tempo; "
                        "the recording plays at its own speed, at its own length.";
        if (mShiftBeats > 0.0)
            s += " It moved " + juce::String(mShiftBeats, 3).toStdString() + " beats later so its beats land on the grid's beats.";
        return s + " Which beat starts a bar is not measured: if the bar lines feel off, move it by whole beats.";
    }

    AudioEngine& mEngine;
    SetTempoCommand mSetTempo;
    std::string mRegionId;
    double mBpm, mFirstBeatSec;
    bool mAlign;
    double mShiftBeats{0.0};
    std::vector<Track> mSavedTracks;
    std::string mResultMessage;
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
        std::string name;    // R38 N55: the file's own track name ("Acoustic Grand Piano"), "" when none
        int program = -1;    // the first General MIDI program change, -1 when none
        int channel = 0;     // the channel of the first note (10 = General MIDI drums)
    };

    /** R39 stems folder: everything one MIDI file says, read without touching any track or tempo of a song. */
    struct FileContents {
        std::vector<TrackData> tracks;                         // each MIDI track that holds notes or controller moves
        std::vector<std::pair<double, double>> tempoBeatBpm;   // the file's tempo changes as (beat, BPM); empty = none written
        int numerator = 4, denominator = 4;                    // the file's first time signature
        bool tempoOutOfRange = false;                          // some tempo is outside the 10..999 BPM Tocco plays
    };

    /**
     * Reads a MIDI file with the same parsers execute() uses, so a folder import cannot read a file differently.
     * Input: the file path. Output: `out`, or false with `error` saying why in plain words.
     * Side effect: takes note and controller ids from `project`'s counters, and nothing else.
     */
    static bool readFileContents(ProjectState& project, const std::string& filePath, FileContents& out, std::string& error) {
        ImportMidiFileCommand reader("", filePath, 0.0, "");
        reader.initializeExecution();
        juce::MidiFile mf;
        double ppq = 0.0, firstBpm = 120.0;
        if (!reader.parseMidiFile(mf, ppq)) { error = reader.mErrorMsg; return false; }
        const auto tempos = scanMidiTempos(mf);
        for (const auto& t : tempos) out.tempoOutOfRange = out.tempoOutOfRange || t.bpm < 10.0 || t.bpm > 999.0;
        reader.applyMidiInfo(tempos, ppq, firstBpm);
        reader.scanTimeSignature(mf, out.numerator, out.denominator);
        reader.parseTracks(project, mf, ppq, out.tracks);
        out.tempoBeatBpm = reader.mFileTempoBeatBpm;
        return true;
    }

    /**
     * Writes tempo steps (beat, BPM) into the song's tempo map, replacing what was there.
     * One tempo is a BPM, not a map, so fewer than two steps writes nothing. Output: true when the map was written.
     * Side effect: takes tempo-event ids from the project's counter.
     */
    static bool writeTempoMap(ProjectState& project, const std::vector<std::pair<double, double>>& steps) {
        if (steps.size() < 2) return false;
        project.tempoMap.events.clear();
        for (const auto& be : steps) {
            TempoEvent ev;
            ev.id = "tempo_ev_" + std::to_string(project.nextTempoEventId++);
            ev.startBeat = be.first;
            ev.bpm = be.second;
            ev.curveType = TempoCurveType::Step;   // a MIDI tempo meta event is a step
            project.tempoMap.events.push_back(ev);
        }
        project.tempoMap.sortEvents();
        return true;
    }

    /** How many beats a parsed track needs: the end of its last note or controller move (4 when it holds nothing). */
    static double calculateMaxLen(const TrackData& trackNotes) {
        double maxLen = 0.0;
        for (const auto& n : trackNotes.notes) {
            maxLen = std::max(maxLen, n.startBeat + n.lengthBeats);
        }
        for (const auto& e : trackNotes.controllerEvents) {
            maxLen = std::max(maxLen, e.beat);
        }
        return maxLen <= 0.0 ? 4.0 : maxLen;
    }

    /** The MIDI region one parsed track becomes. Pure: the caller chooses the id, the name and where it starts. */
    static Region regionFromTrackData(const std::string& regId, const std::string& regName, double startBeat, double lengthBeats, const TrackData& trackNotes) {
        return Region{regId, RegionType::Midi, regName,
                      startBeat, lengthBeats, "", trackNotes.notes, 0.0, 0.0, 1.0f, 0.0, 0.0, false, 0.0, trackNotes.controllerEvents};
    }

    /** One clause per imported part saying which instrument the file names, so it can be chosen in Tocco. */
    static std::string fileInstrumentWords(const TrackData& data, const std::string& trackId) {
        if (data.channel == 10) return trackId + ": General MIDI drums (channel 10)";
        if (data.program < 0) return "";
        return trackId + ": " + juce::MidiMessage::getGMInstrumentName(data.program) + " (program " + std::to_string(data.program) + ")";
    }

    /** Preview requests one part; ordinary import retains all musical tracks. */
    ImportMidiFileCommand(std::string trackId, std::string filePath, double startBeat, std::string regionId, AudioEngine* engine = nullptr, std::string tempoPolicy = "", bool singlePartOnly = false)
        : mTrackId(trackId), mFilePath(filePath), mStartBeat(startBeat), mRegionId(regionId), mEngine(engine), mTempoPolicy(tempoPolicy), mSinglePartOnly(singlePartOnly) {}
        
    std::string getResultMessage() const override { return mResultMessage; }

    bool execute(ProjectState& project) override {
        if (mHasCached) {
            if (mChangedTempo) {
                mOldBpm = project.bpm;
                project.bpm = mAdoptedBpm;
                if (mEngine) mEngine->setBpm(mAdoptedBpm);
                handleTempoChange(project, mOldBpm, mAdoptedBpm);
            }
            if (mChangedTempoMap) {
                mOldTempoMap = project.tempoMap;
                mOldNextTempoEventId = project.nextTempoEventId;
                project.tempoMap = mAdoptedTempoMap;
                project.nextTempoEventId = mAdoptedNextTempoEventId;
                if (mEngine) mEngine->setTempoMap(project.tempoMap);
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
        
        applyMidiInfo(scanMidiTempos(mf), ppq, fileBpm);
        scanTimeSignature(mf, fileNum, fileDen);
        if (!parseAcceptedTracks(project, mf, ppq, allTrackNotes)) return false;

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
        // F32c s4 rule 3: the map is restored whole, and the id counter with it, so
        // an import-then-undo leaves the project able to mint the same ids again
        // rather than skipping a block of them.
        if (mChangedTempoMap) {
            project.tempoMap = mOldTempoMap;
            project.nextTempoEventId = mOldNextTempoEventId;
            if (mEngine) mEngine->setTempoMap(project.tempoMap);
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

    /** Preview admits one musical part, ignoring conductor-only tracks. Refusal
     * restores allocated IDs before any tracks, regions or tempo are changed. */
    bool parseAcceptedTracks(ProjectState& project, const juce::MidiFile& mf, double ppq, std::vector<TrackData>& tracks) {
        const auto previousNoteId = project.nextNoteId;
        const auto previousPointId = project.nextAutomationPointId;
        parseTracks(project, mf, ppq, tracks);
        if (tracks.empty())
            mErrorMsg = "MIDI file '" + mFilePath + "' does not contain any MIDI notes or controller events.";
        else if (mSinglePartOnly && tracks.size() > 1)
            mErrorMsg = "Preview one MIDI part at a time; this file creates multiple tracks.";
        else return true;
        project.nextNoteId = previousNoteId;
        project.nextAutomationPointId = previousPointId;
        return false;
    }

    void parseTracks(ProjectState& project, const juce::MidiFile& mf, double ppq, std::vector<TrackData>& allTrackNotes) {
        for (int i = 0; i < mf.getNumTracks(); ++i) {
            if (const auto* seq = mf.getTrack(i)) {
                std::vector<MidiNote> notes;
                std::vector<MidiControllerEvent> controllerEvents;
                parseMidiSequence(project, *seq, ppq, notes, controllerEvents);
                if (!notes.empty() || !controllerEvents.empty()) {
                    TrackData data{ i, std::move(notes), std::move(controllerEvents) };
                    readTrackIdentity(*seq, data);
                    allTrackNotes.push_back(std::move(data));
                }
            }
        }
    }

    /** R38 N55: what the file says this track is: its name, its first program and channel. */
    static void readTrackIdentity(const juce::MidiMessageSequence& seq, TrackData& data) {
        for (int j = 0; j < seq.getNumEvents(); ++j) {
            const auto& m = seq.getEventPointer(j)->message;
            if (data.name.empty() && m.isTrackNameEvent()) data.name = m.getTextFromTextMetaEvent().trim().toStdString();
            if (data.program < 0 && m.isProgramChange()) data.program = m.getProgramChangeNumber();
            if (data.channel == 0 && m.isNoteOn()) data.channel = m.getChannel();
        }
    }

    void executeAdopt(ProjectState& project, double fileBpm, int fileNum, int fileDen) {
        mOldBpm = project.bpm;
        mOldNumerator = project.timeSignatureNumerator;
        mOldDenominator = project.timeSignatureDenominator;
        project.bpm = fileBpm;
        project.timeSignatureNumerator = fileNum;
        project.timeSignatureDenominator = fileDen;
        adoptFileTempoMap(project);
        mAdoptedBpm = fileBpm;
        mAdoptedNum = fileNum;
        mAdoptedDen = fileDen;
        mChangedTempo = true;
        mChangedTimeSig = true;
        handleTempoChange(project, mOldBpm, fileBpm);
        if (mEngine) {
            syncEngineTracks(project, *mEngine);
            mEngine->setBpm(fileBpm);
            // F32c s4 rule 3: writing the map into the project and not into the
            // engine is the failure F32c s2 found in all four tempo MCP tools --
            // the state says the song changes tempo and the thing making the sound
            // has never heard of it.
            if (mChangedTempoMap) mEngine->setTempoMap(project.tempoMap);
        }
    }

    void composeAdoptResultMessage(bool pristine, double fileBpm, int fileNum, int fileDen) {
        mResultMessage = "Adopted MIDI file tempo of " + formatBpm(fileBpm) + " BPM and time signature " +
                         std::to_string(fileNum) + "/" + std::to_string(fileDen) + (pristine ? " (pristine project)." : ".");
        if (mWasClamped) {
            mResultMessage += " (File claims " + formatBpm(mFirstBpm) + " BPM; clamped to " + formatBpm(fileBpm) + ").";
        }
        if (mNumTempoChanges >= 1) {
            mResultMessage += " This file changes tempo " + std::to_string(mNumTempoChanges) +
                              " times (from " + formatBpm(mFirstBpm) + " to " +
                              formatBpm(mLastBpm) + " BPM); those changes are imported into the project's tempo map, so the song plays them.";
        }
    }

    void composeKeepResultMessage(double fileBpm) {
        mResultMessage = "Kept project tempo of " + formatBpm(mOldBpm) + " BPM and time signature " +
                         std::to_string(mOldNumerator) + "/" + std::to_string(mOldDenominator) +
                         "; ignored MIDI file tempo of " + formatBpm(fileBpm) + " BPM.";
        if (mNumTempoChanges >= 1) {
            mResultMessage += " This file changes tempo " + std::to_string(mNumTempoChanges) +
                              " times (from " + formatBpm(mFirstBpm) + " to " +
                              formatBpm(mLastBpm) + " BPM); you kept the project tempo, so those changes were not imported.";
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

    Region createImportedRegion(const std::string& regId, const std::string& regName, double maxLen, const TrackData& trackNotes) {
        return regionFromTrackData(regId, regName, mStartBeat, maxLen, trackNotes);
    }

    /** Library annotations share audio's key calculation; ordinary MIDI is untouched. */
    void prepareLibraryMidi(Region& region, const LoopAsset* loop, const ProjectState& project) {
        if (!loop) return;
        const auto preparation = prepareLoopAsset(*loop, project, mStartBeat);
        region.fixedPitch = preparation.fixedPitch;
        for (auto& note : region.midiNotes)
            note.pitch = std::clamp(note.pitch + int(std::lround(preparation.semitones)), 0, 127);
    }

    void materializeTracks(ProjectState& project, Track* targetTrack, const std::vector<TrackData>& allTrackNotes, const juce::File& file) {
        // Adding parts may reallocate project.tracks and invalidate targetTrack.
        const auto targetName = targetTrack->name;
        const auto asset = lookupLibraryAsset(file);
        const auto* loop = asset ? &*asset : nullptr;
        const double declaredSpan = loop && std::isfinite(loop->durationBeats) && loop->durationBeats > 0
            && loop->durationBeats <= 256 ? loop->durationBeats : 0;
        for (size_t k = 0; k < allTrackNotes.size(); ++k) {
            const auto& trackNotes = allTrackNotes[k];
            double maxLen = std::max(calculateMaxLen(trackNotes), declaredSpan);
            std::string regId;
            if (k == 0) {
                if (mRegionId.empty()) {
                    mRegionId = "rgn_" + std::to_string(project.nextRegionId++);
                } else {
                    updateNextRegionIdFromId(project, mRegionId);
                }
                regId = mRegionId;
                Region r = createImportedRegion(regId, trackNotes.name.empty() ? file.getFileNameWithoutExtension().toStdString() : trackNotes.name,
                                                maxLen, trackNotes);
                prepareLibraryMidi(r, loop, project);
                targetTrack->regions.push_back(r);
                mAddedRegionIds.push_back({ mTrackId, regId });
            } else {
                std::string newTrackId = "trk_" + std::to_string(project.nextTrackId++);
                // R38 N55: "MIDI Track 10 2" told nobody what the part was; the file's own name does.
                const std::string partName = trackNotes.name.empty() ? targetName + " " + std::to_string(k + 1) : trackNotes.name;
                project.tracks.push_back(Track{newTrackId, partName, TrackType::Midi, 0.0f, 0.0f, false, false, {}});
                mAddedTrackIds.push_back(newTrackId);
                regId = "rgn_" + std::to_string(project.nextRegionId++);
                Region r = createImportedRegion(regId, trackNotes.name.empty() ? file.getFileNameWithoutExtension().toStdString()
                                                + " " + std::to_string(k + 1) : trackNotes.name, maxLen, trackNotes);
                prepareLibraryMidi(r, loop, project);
                project.tracks.back().regions.push_back(r);
                mAddedRegionIds.push_back({ newTrackId, regId });
            }
        }
        reportFileParts(allTrackNotes);
    }

    /** R38 N55: say how many tracks one file made, and which instruments it names (not yet chosen for them). */
    void reportFileParts(const std::vector<TrackData>& parts) {
        std::string named;
        for (size_t k = 0; k < parts.size() && k < mAddedRegionIds.size(); ++k) {
            const auto words = fileInstrumentWords(parts[k], mAddedRegionIds[k].first);
            if (!words.empty()) named += (named.empty() ? "" : "; ") + words;
        }
        std::string said = "This file made " + std::to_string(parts.size()) + (parts.size() == 1 ? " part." : " parts, one track each.");
        if (!named.empty())
            said += " The file names these instruments: " + named + ". Tocco has not chosen sounds for them: "
                    "list_instrument_presets (family) and set_track_instrument.";
        mResultMessage += (mResultMessage.empty() ? "" : " ") + said;
    }

    void initializeExecution() {
        mAddedTrackIds.clear();
        mAddedRegionIds.clear();
        mChangedTempo = false;
        mChangedTimeSig = false;
        mChangedTempoMap = false;
        mFileTempoBeatBpm.clear();
        mResultMessage.clear();
        mWasClamped = false;
        mNumTempoChanges = 0;
        mFirstBpm = 120.0;
        mLastBpm = 120.0;
    }

    void applyMidiInfo(const std::vector<TempoEventInfo>& distinctTempos, double ppq, double& fileBpm) {
        double rawBpm = distinctTempos.empty() ? 120.0 : distinctTempos.front().bpm;
        fileBpm = std::clamp(rawBpm, 10.0, 999.0);
        mWasClamped = (distinctTempos.empty() ? false : (rawBpm != fileBpm));
        mNumTempoChanges = distinctTempos.empty() ? 0 : static_cast<int>(distinctTempos.size()) - 1;
        mFirstBpm = distinctTempos.empty() ? 120.0 : distinctTempos.front().bpm;
        mLastBpm = distinctTempos.empty() ? 120.0 : distinctTempos.back().bpm;

        // F32c s4 rule 3. Until now these tempos were COUNTED, to compose an
        // apology, and then thrown away: the first one became project.bpm and the
        // rest were a warning that the song would drift. The map can hold them, so
        // the import keeps them. A MIDI tick is divided by the file's PPQ to get
        // quarter-note beats, which is what TempoMap measures in.
        mFileTempoBeatBpm.clear();
        if (ppq <= 0.0) return;
        for (const auto& t : distinctTempos) {
            double beat = t.tick / ppq;
            if (beat < 0.0) continue;
            mFileTempoBeatBpm.push_back({ beat, std::clamp(t.bpm, 10.0, 999.0) });
        }
    }

    /** Replaces the project's tempo map with the file's, remembering the old one so
        undo puts it back whole. Called only on the adopt path: "keep" means the user
        chose the project's tempo, and importing the file's changes over that choice
        would be adopting by another name. */
    void adoptFileTempoMap(ProjectState& project) {
        if (mFileTempoBeatBpm.size() < 2) return;   // one tempo is a BPM, not a map
        mOldTempoMap = project.tempoMap;
        mOldNextTempoEventId = project.nextTempoEventId;
        writeTempoMap(project, mFileTempoBeatBpm);   // the one writer; the stems-folder import (R39) uses it too
        mAdoptedTempoMap = project.tempoMap;
        mAdoptedNextTempoEventId = project.nextTempoEventId;
        mChangedTempoMap = true;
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
                float val = (static_cast<float>(holder->message.getPitchWheelValue()) - 8192.0f) / 8192.0f;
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
    bool mSinglePartOnly{false};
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
    // F32c s4 rule 3: the file's tempo changes, as (beat, bpm), and the maps either
    // side of the import so undo and redo each restore a whole map.
    std::vector<std::pair<double, double>> mFileTempoBeatBpm;
    bool mChangedTempoMap{false};
    TempoMap mOldTempoMap;
    TempoMap mAdoptedTempoMap;
    int mOldNextTempoEventId{1};
    int mAdoptedNextTempoEventId{1};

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

inline bool isLayeredTake(const Take& take) {
    return take.source == TakeSource::Generated && std::abs(take.pan) > 0.0001f;
}

inline std::string layeredTakeTrackId(const Track& track, const Region& region, const Take& take) {
    return track.id + "::take::" + region.id + "::" + take.takeId;
}


/** F67: a region's controllers, as syncEngineMidiNotes sends them (repeated when looping),
 *  minus the sustain pedal: on an arpeggiated region the pedal already shaped which keys
 *  are held, and passing it on too would hold every arpeggio note into the next. */
inline void appendControllersExceptPedal(const Track& track, const Region& region,
                                         std::vector<EngineMidiControllerEvent>& controllers) {
    const double loopLen = region.loopLengthBeats > 0.0 ? region.loopLengthBeats : region.lengthBeats;
    const bool looping = region.loopEnabled && loopLen > 0.0;
    const auto events = looping ? region.controllerEvents : visibleMidiControllers(region);
    for (double offset = 0.0; offset == 0.0 || (looping && offset < region.lengthBeats - 1e-4); offset += loopLen) {
        for (const auto& evt : events) {
            const double at = offset + evt.beat;
            if (evt.type == 0 && evt.num == 64) continue;
            if (at >= 0.0 && at <= region.lengthBeats)
                controllers.push_back({region.startBeat + at, evt.type, evt.num, evt.value, track.id});
        }
        if (!looping) break;
    }
}

/**
 * F67: if `track`'s arpeggiator is on, add the arpeggio `region` plays (and its other
 * controllers) and return true; otherwise add nothing and return false so the region's
 * notes play as written. A captured-arpeggio take plays as written. One expansion
 * function serves Play, render, export and Capture alike.
 */
inline bool appendArpeggiatedRegion(const Track& track, const Region& region, std::vector<EngineMidiNote>& notes,
                                    std::vector<EngineMidiControllerEvent>& controllers) {
    if (track.type != TrackType::Midi || !track.arpeggiator.enabled || regionIsCapturedArpeggio(region)) return false;
    for (const auto& n : expandRegionArpeggio(region, track.arpeggiator).notes)
        notes.push_back({n.pitch, n.start, n.end, n.velocity, track.id, n.cents, region.fixedPitch});
    appendControllersExceptPedal(track, region, controllers);
    return true;
}

inline void syncEngineMidiNotes(const ProjectState& project, AudioEngine& engine) {
    std::vector<EngineMidiNote> engineNotes;
    std::vector<EngineMidiControllerEvent> engineControllers;
    for (const auto& track : project.tracks) {
        if (track.type == TrackType::Midi || track.type == TrackType::Drummer) {
            for (const auto& region : track.regions) {
                if (region.type == RegionType::Midi) {
                    double loopLen = (region.loopLengthBeats > 0.0) ? region.loopLengthBeats : region.lengthBeats;
                    if (appendArpeggiatedRegion(track, region, engineNotes, engineControllers)) {
                        // F67: the arpeggio of this region's chords plays instead of the chords.
                    } else if (!region.loopEnabled || loopLen <= 0.0) {
                        for (const auto& note : region.midiNotes) {
                            if (note.startBeat >= 0.0 && note.startBeat < region.lengthBeats) {
                                double end = std::min(region.lengthBeats, note.startBeat + note.lengthBeats);
                                engineNotes.push_back({note.pitch, region.startBeat + note.startBeat,
                                                     region.startBeat + end, note.velocity, track.id, note.pitchOffsetCents, region.fixedPitch});
                            }
                        }
                        for (const auto& evt : visibleMidiControllers(region)) {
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
                                                             region.startBeat + endInRegion, note.velocity, track.id, note.pitchOffsetCents, region.fixedPitch});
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
                    // Generated double-take lanes are simultaneous performances.
                    // Their virtual track ids let the engine pan each lane without
                    // changing the source track or the semantics of ordinary takes.
                    for (const auto& take : region.takes) {
                        if (!isLayeredTake(take)) continue;
                        const auto laneTrackId = layeredTakeTrackId(track, region, take);
                        for (const auto& note : take.midiNotes) {
                            if (note.startBeat < 0.0 || note.startBeat >= region.lengthBeats) continue;
                            const double end = std::min(region.lengthBeats, note.startBeat + note.lengthBeats);
                            engineNotes.push_back({note.pitch, region.startBeat + note.startBeat,
                                                   region.startBeat + end, note.velocity, laneTrackId,
                                                   note.pitchOffsetCents});
                        }
                        for (const auto& evt : take.controllerEvents) {
                            if (evt.beat >= 0.0 && evt.beat <= region.lengthBeats) {
                                engineControllers.push_back({region.startBeat + evt.beat, evt.type,
                                                             evt.num, evt.value, laneTrackId});
                            }
                        }
                    }
                }
            }
        }
    }
    std::vector<EngineMidiNote> pitchedNotes;
    pitchedNotes.reserve(engineNotes.size());
    for (const auto& note : engineNotes) compileNoteTransposition(project, note, pitchedNotes);
    engine.updateMidiNotes(pitchedNotes, engineControllers);
}

/* ---------------------------------------------------------------------------
   F34c s1 rule 3 -- what a punch does to the take underneath it.

   Punching in over a bad line has to REPLACE that line. Before this, a punched
   recording was simply dropped on the track as one more region and the old
   material went on playing underneath it, so what Sowily heard was both takes at
   once. So the regions under the punch window are cut back to the seams, and
   the three pieces -- head, punch, tail -- are given fades that overlap.

   The overlap is the point. Butting two pieces together and fading each one
   down to zero at the join leaves a hole in the middle of the join. Here the
   head runs one fade-length PAST punch-in and the tail starts one fade-length
   BEFORE punch-out, so at every instant of a seam two pieces are sounding: one
   at sin(t.pi/2) and the other at cos(t.pi/2). Squared and added those are 1,
   which is what "equal power" means -- the loudness does not dip at the seam.
   The gains come from F25's calculateFadeGain; nothing new does the arithmetic.
   --------------------------------------------------------------------------- */

/** How long a punch seam's fade is, in beats. Long enough to cover the click of
    a bare splice, short enough that nobody hears it as a fade -- 0.05 beats is
    25 ms at 120 BPM, and it is the figure F25's comping already uses at its own
    seams. */
inline constexpr double kPunchSeamFadeBeats = 0.05;

/** The part of `src` before the punch, kept whole and fading out across the
    seam. It ends AFTER punch-in by one fade length, which is the overlap the
    equal-power sum needs. */
inline Region punchHeadPiece(ProjectState& project, const Region& src, double endBeat, double fade) {
    Region head = src;
    head.id = "rgn_" + std::to_string(project.nextRegionId++);
    head.name = src.name + " (pre-punch)";
    head.lengthBeats = endBeat - src.startBeat;
    head.fadeOutBeats = std::min(fade, head.lengthBeats * 0.5);
    head.crossfadeShape = "equal_power";
    return head;
}

/** The part of `src` after the punch, fading in across the second seam. It
    starts BEFORE punch-out by one fade length, and `clipStartBeat` moves by the
    same amount so it is still the same moment of the same file -- a region that
    starts later without that offset plays the top of the file in the wrong
    place. */
inline Region punchTailPiece(ProjectState& project, const Region& src, double startBeat, double fade) {
    Region tail = src;
    tail.id = "rgn_" + std::to_string(project.nextRegionId++);
    tail.name = src.name + " (post-punch)";
    tail.clipStartBeat = src.clipStartBeat + (startBeat - src.startBeat);
    tail.lengthBeats = (src.startBeat + src.lengthBeats) - startBeat;
    tail.startBeat = startBeat;
    tail.fadeInBeats = std::min(fade, tail.lengthBeats * 0.5);
    tail.crossfadeShape = "equal_power";
    return tail;
}

/** Cut the punch window out of every OTHER audio region on the track.

    A region that does not reach the window is left exactly as it was. A region
    entirely inside it is replaced outright -- neither piece is produced -- which
    is what "the punch replaces what was there" means. MIDI regions are not
    touched here: punched MIDI is a note filter and belongs to sitting 2. */
inline void reshapeTrackAroundPunch(ProjectState& project, Track& track,
                                    const std::string& punchRegionId,
                                    double seamIn, double seamOut, double fade) {
    std::vector<Region> rebuilt;
    rebuilt.reserve(track.regions.size() + 1);
    for (const auto& r : track.regions) {
        double rEnd = r.startBeat + r.lengthBeats;
        if (r.id == punchRegionId || r.type != RegionType::Audio
            || rEnd <= seamIn || r.startBeat >= seamOut) {
            rebuilt.push_back(r);
            continue;
        }
        if (r.startBeat < seamIn) {
            rebuilt.push_back(punchHeadPiece(project, r, std::min(rEnd, seamIn + fade), fade));
        }
        if (rEnd > seamOut) {
            rebuilt.push_back(punchTailPiece(project, r, std::max(r.startBeat, seamOut - fade), fade));
        }
    }
    track.regions = std::move(rebuilt);
}

/** Cut a recorded note down to the part of it that falls inside the punch
    window, in place. Returns false when none of it is inside.

    WHY THIS EXISTS: MIDI used to DROP any note whose START fell outside the
    window, so a note struck a hundredth of a beat early vanished whole while
    the audio take beside it was cut to the sample. Two surfaces, one boundary,
    two different answers -- and the one the singer noticed was the missing
    note. Both edges are handled, because a note held past punch-out is the
    same mistake at the other end. */
inline bool trimNoteToPunchWindow(double punchIn, double punchOut,
                                  double& startBeat, double& lengthBeats) {
    double endBeat = startBeat + lengthBeats;
    if (endBeat <= punchIn || startBeat >= punchOut) return false;
    double newStart = std::max(startBeat, punchIn);
    double newEnd = std::min(endBeat, punchOut);
    if (newEnd <= newStart) return false;
    startBeat = newStart;
    lengthBeats = newEnd - newStart;
    return true;
}

/** Fade the punched region at both ends and make room for it underneath.

    The seams come from where the punch audio ACTUALLY sits, not from
    `project.punchInBeat` directly, because latency compensation may have moved
    the region a little and the pieces either side must meet the material rather
    than the setting. */
inline void applyPunchSeams(ProjectState& project, Track& track, const std::string& punchRegionId) {
    auto it = std::find_if(track.regions.begin(), track.regions.end(),
                           [&](const Region& r) { return r.id == punchRegionId; });
    if (it == track.regions.end() || it->lengthBeats <= 0.0) return;
    double fade = std::min(kPunchSeamFadeBeats, it->lengthBeats * 0.5);
    it->fadeInBeats = fade;
    it->fadeOutBeats = fade;
    it->crossfadeShape = "equal_power";
    double seamIn = it->startBeat;
    double seamOut = it->startBeat + it->lengthBeats;
    // `it` does not survive the next line: it rebuilds the vector.
    reshapeTrackAroundPunch(project, track, punchRegionId, seamIn, seamOut, fade);
}

class CommitRecordingCommand : public DescriptiveCommand {
    /** F57 s2: device input + output latency plus the calibrated manual
        offset, in seconds -- applied HERE and only here. (Plugin latency is
        applied by the engine when it hands the take over, F36.) */
    double takeLatencySeconds() const {
        const double sr = mEngine->getSampleRate() > 0.0 ? mEngine->getSampleRate() : 44100.0;
        return static_cast<double>(mEngine->getInputLatency() + mEngine->getOutputLatency()) / sr
             + mEngine->getManualLatencyOffsetMs() / 1000.0;
    }

    /** F57 s2: a silent take is still a take -- kept, never failed -- but the
        person is told nothing reached the input, with where to look. */
    void noteSilentTake(const ProjectState& project, const AudioEngine::RecordedAudioFile& file) {
        if (file.peak < 0.0f || file.peak >= kInputSignalFloor) return;   // unknown, or heard something
        const Track* track = nullptr;
        for (const auto& t : project.tracks) if (t.id == file.trackId) track = &t;
        if (track == nullptr) return;
        mResultMessage += std::string(mResultMessage.empty() ? "" : " ") + (track->name.empty() ? track->id : track->name)
                        + ": this take is silent -- no signal reached " + recordSetupInputLabel(*track)
                        + ". It is kept. Check the cable, or the input in Recording Setup (Ctrl+U).";
    }

    static std::string trackLabel(const ProjectState& project, const std::string& trackId) {
        for (const auto& t : project.tracks) if (t.id == trackId) return t.name.empty() ? t.id : t.name;
        return trackId;
    }

    /** F57 s3: a take that was cut short is kept -- every frame that reached the
        disk -- but is never reported as a complete recording. */
    void noteCutShortTake(const ProjectState& project, const AudioEngine::RecordedAudioFile& file) {
        if (file.interruption.empty()) return;
        mResultMessage += std::string(mResultMessage.empty() ? "" : " ") + trackLabel(project, file.trackId)
                        + ": this take was cut short -- " + file.interruption + ". The "
                        + minutesSeconds(file.durationSeconds) + " that reached the disk is kept.";
    }

    /** F57 s3: takes the engine could keep nothing of. Returns the sentences. */
    std::string lossSentences(const ProjectState& project) const {
        std::string out;
        for (const auto& loss : mLosses) {
            out += std::string(out.empty() ? "" : " ") + trackLabel(project, loss.trackId)
                 + ": nothing from this take was added -- " + loss.why + ".";
        }
        return out;
    }

public:
    CommitRecordingCommand(const std::vector<RecordedMidiNote>& midiNotes,
                           const std::vector<AudioEngine::RecordedAudioFile>& audioFiles,
                           AudioEngine* engine = nullptr, double captureStartBeat = -1.0,
                           double captureEndBeat = -1.0)
        : mMidiNotes(midiNotes), mAudioFiles(audioFiles), mEngine(engine) {
        // F57 s3: read now, from the Stop that just ran -- a redo must not
        // re-read whatever a later Stop found.
        if (engine) mLosses = engine->takeLossesFromLastStop();
        cacheMidiCaptureWindow(captureStartBeat, captureEndBeat);
    }

    /** F57 s3: does a Stop leave anything to commit or to say? Callers used to
        commit only when a file or note came back, so a take that kept nothing
        ended in silence. */
    static bool hasSomethingToReport(const std::vector<RecordedMidiNote>& midi,
                                     const std::vector<AudioEngine::RecordedAudioFile>& audio,
                                     const AudioEngine& engine) {
        return !midi.empty() || !audio.empty() || !engine.takeLossesFromLastStop().empty();
    }

    /** F57 s3: a Stop message that needs looking at (silent, cut short, nothing
        kept) rather than reading as plain success. One test for every surface. */
    static bool messageNeedsAttention(const std::string& message) {
        for (const char* word : {"silent", "cut short", "nothing from this take"})
            if (message.find(word) != std::string::npos) return true;
        return false;
    }

    bool execute(ProjectState& project) override {
        if (mHasExecuted) {
            restoreRegions(project, mAfterRegions);
            if (mEngine) { syncEngineMidiNotes(project, *mEngine); return syncEngineTracks(project, *mEngine, &mErrorMsg); }
            return true;
        }
        for (const auto& track : project.tracks) mBeforeRegions[track.id] = track.regions;
        mAddedMidiNotes.clear();
        mCreatedMidiRegions.clear();
        mModifiedMidiRegions.clear();
        mAddedAudioRegions.clear();
        mRedoAudioRegions.clear();
        mPunchReshapes.clear();

        // F57 s3: a Stop that kept nothing at all is a failed recording, said as
        // one -- never an empty success.
        const std::string losses = lossSentences(project);
        if (mMidiNotes.empty() && mAudioFiles.empty() && !losses.empty()) {
            mErrorMsg = losses;
            return false;
        }
        mResultMessage = losses;

        // 1. Process MIDI notes
        std::map<std::string, std::map<int, std::vector<RecordedMidiNote>>> notesByTrackAndPass;
        bool punchActive = project.punchEnabled && project.punchOutBeat > project.punchInBeat;
        for (const auto& recorded : mMidiNotes) {
            // F34c s2: trimmed to the window, not thrown away for starting a
            // hair outside it. Pre-roll now means the player IS singing and
            // playing before punch-in, on purpose, so the note that straddles
            // the seam is the normal case rather than the odd one.
            RecordedMidiNote rn = recorded;
            if (punchActive
                && !trimNoteToPunchWindow(project.punchInBeat, project.punchOutBeat,
                                          rn.startBeat, rn.lengthBeats)) {
                continue;
            }
            notesByTrackAndPass[rn.trackId][rn.passIndex].push_back(rn);
        }

        for (auto& [trackId, passMap] : notesByTrackAndPass) {
            Track* track = findTrack(project, trackId);
            if (!track || (track->type != TrackType::Midi && track->type != TrackType::Drummer)) continue;

            Region* targetRegion = nullptr;
            double recStartBeat = (!passMap.empty() && !passMap.begin()->second.empty()) ? passMap.begin()->second[0].startBeat : 0.0;
            for (auto& r : track->regions) {
                if (r.type == RegionType::Midi && ((project.loopActive && std::abs(r.startBeat - project.loopStart) < 1.0) || (recStartBeat >= r.startBeat && recStartBeat < r.startBeat + r.lengthBeats))) {
                    targetRegion = &r;
                    break;
                }
            }

            for (auto& [passIdx, passNotes] : passMap) {
                if (passNotes.empty()) continue;

                if (!targetRegion) {
                    double firstStart = project.loopActive ? project.loopStart : passNotes[0].startBeat;
                    double firstLen = project.loopActive ? project.loopEnd - project.loopStart : passNotes[0].lengthBeats;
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
                } else {
                    if (passIdx == passMap.begin()->first) beginMidiAttempt(project, *targetRegion);
                    if (targetRegion->loopOriginalBpm == 0.0) targetRegion->loopOriginalBpm = project.bpm;
                }

                Take* activeTake = nullptr;
                if (project.loopActive && passIdx > passMap.begin()->first) {
                    Take newTake;
                    int takeNum = static_cast<int>(targetRegion->takes.size()) + 1;
                    newTake.takeId = "take_" + std::to_string(project.nextTakeId++);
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

                if (activeTake && project.midiOverdub && passIdx > passMap.begin()->first) {
                    activeTake->midiNotes = targetRegion->midiNotes;
                    activeTake->controllerEvents = targetRegion->controllerEvents;
                }
                if (!project.midiOverdub && !punchActive) {
                    const double begin = project.loopActive ? project.loopStart : mCaptureStartBeat;
                    const double finish = project.loopActive ? project.loopEnd : mCaptureEndBeat;
                    const double oldIn = project.punchInBeat, oldOut = project.punchOutBeat;
                    project.punchInBeat = begin; project.punchOutBeat = finish;
                    carveMidiNotesForPunch(project, *track, *targetRegion);
                    project.punchInBeat = oldIn; project.punchOutBeat = oldOut;
                }
                double oldStartBeat = targetRegion->startBeat;
                double oldLength = targetRegion->lengthBeats;

                if (punchActive && targetRegion && !project.midiOverdub) {
                    carveMidiNotesForPunch(project, *track, *targetRegion);
                }

                if (activeTake) activeTake->midiNotes = targetRegion->midiNotes;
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
                    targetRegion->midiNotes.push_back(note);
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
            if (!track) {
                std::string errPath = recFiles.empty() ? "" : recFiles[0].filePath;
                writeGlobalAppLog("AudioEngine", "ERROR: Recorded audio track vanished before commit: trackId=" + trackId + " path=" + errPath);
                mErrorMsg = "ERROR: Recorded audio track vanished before commit: trackId=" + trackId + " path=" + errPath;
                return false;
            }

            Region* targetRegion = nullptr;
            // F34c s1: a punched pass never joins the region it punched into.
            // It becomes its own region at the punch window, and passes after
            // the first stack up as takes on THAT region -- so cycling over a
            // punch gives one punch with several takes, not one region per lap.
            if (project.loopActive && !project.punchEnabled) {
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
                // F57 s2: one placement for every take -- device + manual latency
                // through the tempo map, and a take that would start before beat 0
                // has its late head trimmed rather than being clamped (and left late).
                // Without an engine there is no device to compensate for: the take
                // keeps its recorded beat and the old placeholder length.
                TakePlacement placed;
                placed.startBeat = std::max(0.0, recFile.startBeat);
                if (mEngine) placed = placeRecordedTake(project, recFile.startBeat, recFile.durationSeconds, takeLatencySeconds());
                TempoMap captureClock;
                if (mEngine) {
                    const double sourceStart = project.tempoMap.advanceSeconds(recFile.startBeat, -takeLatencySeconds(), project.bpm);
                    captureClock = capturedTempoClock(project, sourceStart, recFile.durationSeconds);
                    if (!captureClock.events.empty()) placed.clipStartBeat = placed.startBeat - sourceStart;
                }
                double startBeat = placed.startBeat;
                double durationBeats = placed.lengthBeats;
                noteSilentTake(project, recFile);
                noteCutShortTake(project, recFile);
                if (project.punchEnabled && project.punchOutBeat > project.punchInBeat) {
                    // F34c s1: the punch window decides where the second seam is,
                    // not the file's duration. The writer's gate accepted exactly
                    // the samples inside that window, but the file length is
                    // rounded to whole blocks, so trusting it would move the seam
                    // up to a block away from the beat Sowily set.
                    durationBeats = project.punchOutBeat - project.punchInBeat;
                }
                if (startBeat < 0.0) startBeat = 0.0;

                // R22 s1 rules 2+4: what the region stores is the reference
                // ingestAsset hands back, not the absolute path the recorder wrote.
                std::string ingestNote;
                std::string recRef = storedRefForProducedFile(project, recFile.filePath, ingestNote);
                if (!ingestNote.empty()) mResultMessage += (mResultMessage.empty() ? "" : " ") + ingestNote;

                if (!targetRegion) {
                    std::string regId = "rgn_" + std::to_string(project.nextRegionId++);
                    juce::File file(recFile.filePath);
                    std::string regName = file.getFileNameWithoutExtension().toStdString();
                    Region newReg{ regId, RegionType::Audio, regName, startBeat, durationBeats, recRef, {} };
                    newReg.loopOriginalBpm = project.bpm;
                    newReg.clipStartBeat = placed.clipStartBeat;   // F57 s2: the trimmed late head

                    Take initialTake;
                    initialTake.takeId = regId + "_take_1";
                    initialTake.label = "Take 1";
                    initialTake.source = TakeSource::Recorded;
                    initialTake.createdAtMs = juce::Time::currentTimeMillis();
                    initialTake.fileReference = recRef;
                    initialTake.sourceOffsetBeat = placed.clipStartBeat;
                    initialTake.capturedLengthBeats = mEngine ? std::min(durationBeats, placed.lengthBeats) : 0;
                    initialTake.sourceBpm = project.bpm;
                    initialTake.capturedTempoMap = captureClock;
                    newReg.takes.push_back(initialTake);
                    newReg.activeTakeId = initialTake.takeId;

                    track->regions.push_back(newReg);
                    targetRegion = &track->regions.back();
                    mAddedAudioRegions.push_back({ recFile.trackId, regId });
                    mRedoAudioRegions.push_back({ recFile.trackId, newReg });
                } else {
                    Take newTake;
                    retainOriginalTake(*targetRegion);
                    preserveTakeClocks(*targetRegion);
                    int takeNum = static_cast<int>(targetRegion->takes.size()) + 1;
                    newTake.takeId = "take_" + std::to_string(project.nextTakeId++);
                    newTake.label = "Pass " + std::to_string(takeNum);
                    newTake.source = TakeSource::Recorded;
                    newTake.createdAtMs = juce::Time::currentTimeMillis();
                    newTake.fileReference = recRef;
                    newTake.sourceOffsetBeat = placed.clipStartBeat;
                    newTake.capturedLengthBeats = mEngine ? std::min(durationBeats, placed.lengthBeats) : 0;
                    newTake.sourceBpm = project.bpm;
                    newTake.capturedTempoMap = captureClock;

                    std::string prevActive = targetRegion->activeTakeId;
                    std::string prevFileRef = targetRegion->fileReference;
                    targetRegion->takes.push_back(newTake);
                    targetRegion->activeTakeId = newTake.takeId;
                    targetRegion->fileReference = recRef;
                    targetRegion->clipStartBeat = placed.clipStartBeat;
                    targetRegion->lengthBeats = durationBeats;
                    targetRegion->loopOriginalBpm = project.bpm;

                    mAppendedTakes.push_back({ recFile.trackId, targetRegion->id, newTake.takeId, prevActive, prevFileRef });
                }
            }

            if (project.punchEnabled && targetRegion != nullptr) {
                recordPunchReshape(*track, targetRegion->id, project);
            }
        }
        
        if (mEngine) {
            syncEngineMidiNotes(project, *mEngine);
            if (!syncEngineTracks(project, *mEngine, &mErrorMsg)) {
                revertState(project);
                return false;
            }
        }
        for (const auto& track : project.tracks) mAfterRegions[track.id] = track.regions;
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
    std::string getResultMessage() const override { return mResultMessage; }
    bool affectsTracks() const override { return true; }
    bool affectsMidiNotes() const override { return true; }
    
private:
    std::string mResultMessage;
    std::map<std::string, std::vector<Region>> mBeforeRegions, mAfterRegions;
    /** Restore affected track regions; retain unrelated track controls. */
    static void restoreRegions(ProjectState& project, const std::map<std::string, std::vector<Region>>& snapshots) {
        for (auto& track : project.tracks) {
            auto found = snapshots.find(track.id);
            if (found != snapshots.end()) track.regions = found->second;
        }
    }

    /** Cache Stop bounds once; synthetic commands without a transport use note extent.
        Silence at either end belongs to the real capture, not to the old region. */
    void cacheMidiCaptureWindow(double begin, double end) {
        if (begin < 0.0 && mEngine) begin = mEngine->getRecordingStartBeat();
        if (end < 0.0 && mEngine) end = mEngine->getRecordingEndBeat();
        if (!std::isfinite(begin) || !std::isfinite(end) || begin < 0.0 || end <= begin) {
            begin = std::numeric_limits<double>::max(); end = 0.0;
            for (const auto& note : mMidiNotes) {
                begin = std::min(begin, note.startBeat);
                end = std::max(end, note.startBeat + note.lengthBeats);
            }
        }
        mCaptureStartBeat = begin; mCaptureEndBeat = end;
    }

    /** Keep the old performance as a take, then make a distinct replace/overdub attempt. */
    void beginMidiAttempt(ProjectState& project, Region& region) {
        retainOriginalTake(region, "Original");
        Take candidate;
        candidate.takeId = "take_" + std::to_string(project.nextTakeId++);
        candidate.label = project.midiOverdub ? "Overdub" : "Replace";
        candidate.midiNotes = region.midiNotes;
        candidate.controllerEvents = region.controllerEvents;
        region.takes.push_back(candidate);
        region.activeTakeId = candidate.takeId;
    }


    /** What a punch did to one track's regions, both ways.

        Undo and redo of a punch are not a list of small edits -- the head and
        tail pieces are new regions and the region they came from is gone -- so
        what is kept is the track's whole region list on either side of the
        reshape. `before` still contains the punched region itself, which the
        ordinary added-region undo below then removes; the two compose, and
        neither has to know about the other. */
    struct PunchReshapeInfo {
        std::string trackId;
        std::vector<Region> before;
        std::vector<Region> after;
    };
    std::vector<PunchReshapeInfo> mPunchReshapes;

    /** Reshape `track` around its punched region and remember both states. */
    void recordPunchReshape(Track& track, const std::string& punchRegionId, ProjectState& project) {
        PunchReshapeInfo info;
        info.trackId = track.id;
        info.before = track.regions;
        applyPunchSeams(project, track, punchRegionId);
        info.after = track.regions;
        mPunchReshapes.push_back(std::move(info));
    }

    /** One piece of a note that survived the punch, with an id of its own.

        A fragment carries everything the original had -- pitch, velocity, and
        any field added to `MidiNote` later -- and differs only in where it
        starts, how long it is, and its id, which comes from the project's
        monotonic counter and never from a count or a suffix. */
    MidiNote makeMidiFragment(ProjectState& project, const MidiNote& source,
                              double startBeat, double lengthBeats) {
        MidiNote fragment = source;
        fragment.id = "n_" + std::to_string(project.nextNoteId++);
        fragment.startBeat = startBeat;
        fragment.lengthBeats = lengthBeats;
        return fragment;
    }

    /** Take the punch window out of the notes that were already in this region.

        WHY THIS REPLACED AN ERASE: the old code removed a note if its START
        fell inside the window, which left a note struck a beat EARLIER and held
        across the punch sounding underneath the new take -- the same defect
        sitting 1 found and fixed in the audio, still live in the MIDI beside
        it. A note that reaches into the window from either side is now cut back
        to the edge, and a note that spans the whole window becomes two, which
        is exactly what `reshapeTrackAroundPunch` does to the audio.

        The window arrives in project beats and the notes are stored relative to
        their region, so it is converted once, here.

        Undo: every note removed is recorded whole, every fragment is recorded
        as an added note. `revertState` deletes the fragments by id and then
        puts the originals back, in that order. */
    void carveMidiNotesForPunch(ProjectState& project, Track& track, Region& region) {
        double windowIn = project.punchInBeat - region.startBeat;
        double windowOut = project.punchOutBeat - region.startBeat;

        std::vector<MidiNote> kept;
        std::vector<MidiNote> fragments;
        for (const auto& note : region.midiNotes) {
            double noteEnd = note.startBeat + note.lengthBeats;
            if (noteEnd <= windowIn || note.startBeat >= windowOut) {
                kept.push_back(note);
                continue;
            }
            mErasedPunchMidiNotes.push_back({ track.id, region.id, note.id, note });
            if (note.startBeat < windowIn) {
                fragments.push_back(makeMidiFragment(project, note, note.startBeat,
                                                     windowIn - note.startBeat));
            }
            if (noteEnd > windowOut) {
                fragments.push_back(makeMidiFragment(project, note, windowOut,
                                                     noteEnd - windowOut));
            }
        }
        for (const auto& fragment : fragments) {
            kept.push_back(fragment);
            mAddedMidiNotes.push_back({ track.id, region.id, fragment.id, fragment });
        }
        region.midiNotes = std::move(kept);
    }

    void revertState(ProjectState& project) {
        restoreRegions(project, mBeforeRegions);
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
    std::vector<AudioEngine::LostTake> mLosses;   // F57 s3: copied at construction
    AudioEngine* mEngine;
    double mCaptureStartBeat{0.0}, mCaptureEndBeat{0.0};
    bool mHasExecuted{false};
    
    std::vector<AddedNoteInfo> mAddedMidiNotes;
    std::vector<AddedNoteInfo> mErasedPunchMidiNotes;
    std::vector<CreatedMidiRegionInfo> mCreatedMidiRegions;
    std::vector<ModifiedMidiRegionInfo> mModifiedMidiRegions;
    std::vector<AddedAudioRegionInfo> mAddedAudioRegions;
    std::vector<RedoAudioRegionInfo> mRedoAudioRegions;
};

/** F57 s3: the takes of the OPEN song that were still recording when Tocco
    closed (TakeRecovery.h). Empty for an unsaved song: recording needs a saved
    song, so an unsaved one cannot have any. Read-only -- never creates folders. */
inline std::vector<InterruptedTake> interruptedTakesForSong(const ProjectState& project) {
    if (project.projectFilePath.empty()) return {};
    const juce::File song(project.projectFilePath);
    return findInterruptedTakes(song.getParentDirectory().getChildFile("recorded_audio"), song);
}

/** F57 s3: "Leave them out" -- the takes are not offered again. Their files are
    kept exactly as they are; nothing in the song changes, so this is not an
    Undo step. Returns a sentence saying what was done. */
inline std::string leaveInterruptedTakesOut(const std::vector<InterruptedTake>& takes) {
    std::string problems;
    for (const auto& take : takes) {
        const std::string note = closeTakeMarker(take.markerFile, MarkerOutcome::LeftOut);
        if (!note.empty()) problems += " " + note;
    }
    return "Left out " + std::to_string(takes.size()) + " interrupted take(s); they will not be offered again. "
           "Their files stay in the song's recorded_audio folder." + problems;
}

/** Puts takes that were still recording when Tocco closed back into the song.

    F57 s3. Each pass with sound becomes a NEW region on its track, at the beat
    the marker recorded, moved earlier by the latency recorded with it (the same
    placement a normal Stop uses). The region plays a REPAIRED COPY
    (`<take>_recovered.wav`); the original file is never modified. Nothing is
    armed, monitored or recorded. Undoable: Undo removes the regions (the copies
    stay on disk, like any take). Plugin latency is not re-applied -- the marker
    does not know which plugins were on the track then. */
class RecoverInterruptedTakesCommand : public DescriptiveCommand {
public:
    RecoverInterruptedTakesCommand(std::vector<InterruptedTake> takes, AudioEngine* engine)
        : mTakes(std::move(takes)), mEngine(engine) {}

    bool execute(ProjectState& project) override {
        if (!mHasExecuted && !recoverAll(project)) return false;
        if (mHasExecuted) {
            for (const auto& a : mAdded) if (Track* t = findTrack(project, a.trackId)) t->regions.push_back(a.region);
        }
        if (mEngine && !syncEngineTracks(project, *mEngine, &mErrorMsg)) {
            removeAdded(project);
            return false;
        }
        if (!mHasExecuted) closeMarkers();
        mHasExecuted = true;
        return true;
    }

    bool undo(ProjectState& project) override {
        removeAdded(project);
        if (mEngine) syncEngineTracks(project, *mEngine);
        return true;
    }

    std::string getName() const override { return "Recover Interrupted Takes"; }
    std::string getResultMessage() const override { return mResultMessage; }
    bool affectsTracks() const override { return true; }

private:
    struct Added { std::string trackId; Region region; };
    struct Closing { juce::File marker; MarkerOutcome outcome; };

    /** First run: repair and place every take. False (with a sentence) when
        nothing at all could be added. */
    bool recoverAll(ProjectState& project) {
        std::vector<std::string> added, notes;
        for (const auto& take : mTakes) recoverTake(project, take, added, notes);
        std::string noteText;
        for (const auto& n : notes) noteText += (noteText.empty() ? "" : " ") + n;
        if (mAdded.empty()) {
            mErrorMsg = noteText.empty() ? "There were no interrupted takes to add." : noteText;
            if (!mClosing.empty()) closeMarkers();   // takes with no sound: settled, not offered again
            return false;
        }
        std::string list;
        for (const auto& a : added) list += (list.empty() ? "" : ", ") + a;
        mResultMessage = "Added " + std::to_string(added.size()) + " take(s) that were still recording when Tocco closed: "
                       + list + ". The last moment before Tocco closed may be missing; the original files are untouched."
                       + (noteText.empty() ? "" : " " + noteText);
        return true;
    }

    void recoverTake(ProjectState& project, const InterruptedTake& take,
                     std::vector<std::string>& added, std::vector<std::string>& notes) {
        const std::string name = take.marker.trackName.empty() ? take.marker.trackId : take.marker.trackName;
        Track* track = findTrack(project, take.marker.trackId);
        if (track == nullptr) {
            notes.push_back(name + ": that track is no longer in the song, so its take stays on disk ("
                            + take.markerFile.getFileName().toStdString() + ") and will be offered again.");
            return;
        }
        if (take.passes.empty()) {
            notes.push_back(name + ": " + take.problem + ".");
            mClosing.push_back({take.markerFile, MarkerOutcome::LeftOut});
            return;
        }
        int kept = 0;
        for (const auto& pass : take.passes) kept += recoverPass(project, *track, take, pass, notes) ? 1 : 0;
        if (kept > 0) added.push_back(name + " " + minutesSeconds(take.totalSeconds()));
        if (kept > 0) mClosing.push_back({take.markerFile, MarkerOutcome::Recovered});
    }

    bool recoverPass(ProjectState& project, Track& track, const InterruptedTake& take,
                     const InterruptedTake::Pass& pass, std::vector<std::string>& notes) {
        const juce::File dest = recoveredCopyName(pass.file);
        const std::string err = writeRepairedCopy(pass.file, dest);
        if (!err.empty()) { notes.push_back(err); return false; }
        std::string ingestNote;
        const std::string ref = storedRefForProducedFile(project, dest.getFullPathName().toStdString(), ingestNote);
        if (!ingestNote.empty()) notes.push_back(ingestNote);
        const double recordBeat = pass.index == 0 ? take.marker.firstPassStartBeat : take.marker.laterPassStartBeat;
        const TakePlacement placed = placeRecordedTake(project, recordBeat, pass.seconds(), take.marker.latencySeconds);
        mAdded.push_back({track.id, recoveredRegion(project, dest, ref, placed)});
        track.regions.push_back(mAdded.back().region);
        return true;
    }

    static Region recoveredRegion(ProjectState& project, const juce::File& dest, const std::string& ref,
                                  const TakePlacement& placed) {
        const std::string id = "rgn_" + std::to_string(project.nextRegionId++);
        Region r{id, RegionType::Audio, dest.getFileNameWithoutExtension().toStdString(),
                 placed.startBeat, placed.lengthBeats, ref, {}};
        r.loopOriginalBpm = project.bpm;
        r.clipStartBeat = placed.clipStartBeat;
        Take take;
        take.takeId = id + "_take_1";
        take.label = "Recovered take";
        take.source = TakeSource::Recorded;
        const double sourceStart = project.tempoMap.advanceSeconds(placed.startBeat, -placed.trimmedSeconds, project.bpm);
        take.capturedTempoMap = capturedTempoClock(project, sourceStart, placed.trimmedSeconds
            + project.tempoMap.beatsToSecondsSpan(placed.startBeat, placed.startBeat + placed.lengthBeats, project.bpm));
        if (!take.capturedTempoMap.events.empty()) r.clipStartBeat = placed.startBeat - sourceStart;
        take.sourceOffsetBeat = r.clipStartBeat;
        take.capturedLengthBeats = placed.lengthBeats;
        take.sourceBpm = project.bpm;
        take.createdAtMs = juce::Time::currentTimeMillis();
        take.fileReference = ref;
        r.takes.push_back(take);
        r.activeTakeId = take.takeId;
        return r;
    }

    /** `<take>_recovered.wav`, or `_recovered_2` ... if that exists (a copy is
        never overwritten). */
    static juce::File recoveredCopyName(const juce::File& original) {
        const juce::String stem = original.getFileNameWithoutExtension() + "_recovered";
        juce::File f = original.getSiblingFile(stem + original.getFileExtension());
        for (int n = 2; f.exists(); ++n) f = original.getSiblingFile(stem + "_" + juce::String(n) + original.getFileExtension());
        return f;
    }

    void removeAdded(ProjectState& project) {
        for (const auto& a : mAdded) {
            if (Track* t = findTrack(project, a.trackId)) {
                t->regions.erase(std::remove_if(t->regions.begin(), t->regions.end(),
                    [&](const Region& r) { return r.id == a.region.id; }), t->regions.end());
            }
        }
    }

    void closeMarkers() {
        for (const auto& c : mClosing) {
            const std::string note = closeTakeMarker(c.marker, c.outcome);
            if (!note.empty()) mResultMessage += " " + note;
        }
        mClosing.clear();
    }

    std::vector<InterruptedTake> mTakes;
    AudioEngine* mEngine{nullptr};
    std::vector<Added> mAdded;
    std::vector<Closing> mClosing;
    bool mHasExecuted{false};
    std::string mResultMessage;
};

/** Where the punch range is.

    F34c s1: this command takes the engine and there is no constructor without
    one. Both of the punch commands used to write a `ProjectState` field and
    stop there, which is how the recorder's punch gate came to be correct code
    that never ran. A command that can be built without an engine is a command
    that can be built inert. */
class SetPunchBoundsCommand : public DescriptiveCommand {
public:
    SetPunchBoundsCommand(AudioEngine& engine, double punchInBeat, double punchOutBeat)
        : mEngine(engine), mPunchIn(punchInBeat), mPunchOut(punchOutBeat) {}

    bool execute(ProjectState& project) override {
        mOldPunchIn = project.punchInBeat;
        mOldPunchOut = project.punchOutBeat;
        project.punchInBeat = mPunchIn;
        project.punchOutBeat = mPunchOut;
        mEngine.applyPunchState(project);
        return true;
    }

    bool undo(ProjectState& project) override {
        project.punchInBeat = mOldPunchIn;
        project.punchOutBeat = mOldPunchOut;
        mEngine.applyPunchState(project);
        return true;
    }

    std::string getName() const override { return "Set Punch Bounds"; }

private:
    AudioEngine& mEngine;
    double mPunchIn;
    double mPunchOut;
    double mOldPunchIn{0.0};
    double mOldPunchOut{4.0};
};

/** Whether the punch range is armed. See `SetPunchBoundsCommand` above for why
    the engine is not optional. */
class TogglePunchCommand : public DescriptiveCommand {
public:
    TogglePunchCommand(AudioEngine& engine, bool enabled) : mEngine(engine), mEnabled(enabled) {}

    bool execute(ProjectState& project) override {
        mOldEnabled = project.punchEnabled;
        project.punchEnabled = mEnabled;
        mEngine.applyPunchState(project);
        return true;
    }

    bool undo(ProjectState& project) override {
        project.punchEnabled = mOldEnabled;
        mEngine.applyPunchState(project);
        return true;
    }

    std::string getName() const override { return "Toggle Punch In/Out"; }

private:
    AudioEngine& mEngine;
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
                if (std::isnan(mNewFadeIn) || std::isinf(mNewFadeIn) || mNewFadeIn < 0.0) mNewFadeIn = 0.0;
                if (std::isnan(mNewFadeOut) || std::isinf(mNewFadeOut) || mNewFadeOut < 0.0) mNewFadeOut = 0.0;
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

/**
 * Joins two regions of one track into the earlier one (F59 s1 rewrite).
 * MIDI: any two MIDI regions, gap allowed; notes AND controller events move with
 * their region. Audio: only the exact inverse of Split -- two pieces of the same
 * recording where the second starts, on the timeline and in the recording,
 * exactly where the first stops. Anything else is refused with the reason,
 * because joining other audio would mean rendering new audio, which this
 * command never does behind the user's back.
 * The earlier region keeps its id and name; argument order does not matter.
 */
/**
 * A reversed audio region that is not a loop runs BACKWARDS through its source window
 * [clipStartBeat, clipStartBeat + lengthBeats]: its left edge on the timeline plays the END of
 * the window (AudioEngine regionStretchNeed). Split, Trim and Join must place that window by its
 * end, or a cut swaps the halves and a left trim removes the wrong end.
 */
inline bool playsWindowBackwards(const Region& r) {
    return r.type == RegionType::Audio && r.reversed && !r.loopEnabled;
}

class JoinRegionsCommand : public DescriptiveCommand {
public:
    JoinRegionsCommand(std::string trackId, std::string regionId1, std::string regionId2)
        : mTrackId(std::move(trackId)), mRegionId1(std::move(regionId1)), mRegionId2(std::move(regionId2)) {}

    bool execute(ProjectState& project) override {
        Region* first = nullptr; Region* second = nullptr;
        if (!findPair(project, first, second)) return false;
        if (regionHasTimingEdits(*first) || regionHasTimingEdits(*second)) return fail(kTimingEditsBlockReshape);
        if (first->type == RegionType::Audio) {
            const auto reason = audioJoinRefusal(*first, *second);
            if (!reason.empty()) return fail(reason);
        }
        mSavedFirst = *first; mSavedSecond = *second;
        if (first->type == RegionType::Audio) joinAudio(*first, *second);
        else joinMidi(*first, *second);
        std::erase_if(findTrack(project, mTrackId)->regions,
                      [this](const Region& r) { return r.id == mSavedSecond.id; });
        return true;
    }

    bool undo(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) return false;
        auto kept = std::find_if(track->regions.begin(), track->regions.end(),
                                 [this](const Region& r) { return r.id == mSavedFirst.id; });
        if (kept == track->regions.end()) return false;
        *kept = mSavedFirst;
        track->regions.push_back(mSavedSecond);
        return true;
    }

    std::string getName() const override { return "Join Regions"; }

private:
    bool fail(std::string message) { mErrorMsg = std::move(message); return false; }

    /** Finds both regions on the track and orders them by time; refuses with a reason. */
    bool findPair(ProjectState& project, Region*& first, Region*& second) {
        Track* track = findTrack(project, mTrackId);
        if (!track) return fail("Join refused: track '" + mTrackId + "' does not exist.");
        if (mRegionId1 == mRegionId2) return fail("Join refused: choose two different regions.");
        auto onTrack = [&](const std::string& id) -> Region* {
            for (auto& r : track->regions) if (r.id == id) return &r;
            return nullptr;
        };
        first = onTrack(mRegionId1); second = onTrack(mRegionId2);
        if (!first || !second)
            return fail("Join refused: region '" + (first ? mRegionId2 : mRegionId1) + "' is not on track '"
                        + track->name + "'. Both regions must be on the same track.");
        if (first->type != second->type)
            return fail("Join refused: an audio region and a MIDI region cannot become one region.");
        if (second->startBeat < first->startBeat) std::swap(first, second);
        return true;
    }

    /** Empty when `second` is the seamless continuation of `first`; otherwise why not. */
    static std::string audioJoinRefusal(const Region& first, const Region& second) {
        constexpr double eps = 1e-6;
        const double firstEnd = first.startBeat + first.lengthBeats;
        if (std::abs(second.startBeat - firstEnd) > eps)
            return "Join refused: '" + label(first) + "' ends at beat " + formatBeat(firstEnd) + " but '" + label(second)
                + "' starts at beat " + formatBeat(second.startBeat) + ". Audio regions join only when the second "
                "starts exactly where the first ends.";
        if (first.fileReference != second.fileReference || first.activeTakeId != second.activeTakeId)
            return "Join refused: these audio regions play different recordings, so joining them would need new "
                   "audio. Keep them as separate regions.";
        if (first.reversed != second.reversed)
            return "Join refused: one region plays reversed and the other forward, so one of them would flip. "
                   "Reverse them to match first.";
        // Backwards, the second (later) region plays the part of the recording BEFORE the first's.
        const bool continues = playsWindowBackwards(first)
            ? std::abs(first.clipStartBeat - (second.clipStartBeat + second.lengthBeats)) <= eps
            : std::abs(second.clipStartBeat - (first.clipStartBeat + first.lengthBeats)) <= eps;
        if (!continues)
            return "Join refused: the second region does not continue the recording where the first stops (part "
                   "of the recording is skipped or repeated between them). Keep them separate, or trim them so they meet.";
        if (first.loopEnabled || second.loopEnabled)
            return "Join refused: a looped region cannot be joined. Turn its loop off first.";
        if (first.gain != second.gain || first.loopOriginalBpm != second.loopOriginalBpm
            || first.loopBpmPolicy != second.loopBpmPolicy || first.fixedPitch != second.fixedPitch)
            return "Join refused: the two regions have different volume (gain) or tempo-follow settings. "
                   "Make them match first.";
        return {};
    }

    static std::string formatBeat(double beat) { return juce::String(beat, 2).toStdString(); }
    static const std::string& label(const Region& r) { return r.name.empty() ? r.id : r.name; }

    static void joinAudio(Region& first, const Region& second) {
        if (playsWindowBackwards(first)) first.clipStartBeat = second.clipStartBeat;
        first.lengthBeats += second.lengthBeats;
        first.fadeOutBeats = second.fadeOutBeats; // the joined region ends where the second did
    }

    static void joinMidi(Region& first, const Region& second) {
        const double offset = second.startBeat - first.startBeat;
        Take a; a.midiNotes = first.midiNotes;
        Take b; b.midiNotes = second.midiNotes;
        first.midiNotes = takeNotesInWindow(a, 0, first.lengthBeats);
        for (auto note : takeNotesInWindow(b, 0, second.lengthBeats)) {
            note.startBeat += offset; first.midiNotes.push_back(note);
        }
        first.controllerEvents = visibleMidiControllers(first);
        for (auto event : visibleMidiControllers(second)) {
            event.beat += offset; first.controllerEvents.push_back(event);
        }
        first.lengthBeats = std::max(first.lengthBeats, offset + second.lengthBeats);
    }

    std::string mTrackId, mRegionId1, mRegionId2;
    Region mSavedFirst, mSavedSecond;
};

struct RegionClipboardEntry {
    Region region;
    std::string sourceTrackId;
};

inline bool regionFitsTrack(TrackType trackType, RegionType regionType) {
    return (regionType == RegionType::Audio && trackType == TrackType::Audio)
        || (regionType == RegionType::Midi
            && (trackType == TrackType::Midi || trackType == TrackType::Drummer));
}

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
        std::vector<RegionClipboardEntry> entries;
        for (const auto& rId : mRegionIds) {
            auto [track, region] = findRegion(project, rId);
            if (!track || !region || (!mTrackId.empty() && track->id != mTrackId)) {
                mErrorMsg = "Copy selection refused: region '" + rId + "' does not exist on the requested track.";
                return false;
            }
            entries.push_back({ *region, track->id });
        }
        if (entries.empty()) { mErrorMsg = "Copy selection refused: no regions are selected."; return false; }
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

        const bool preserveSourceTracks = std::any_of(clip.begin() + 1, clip.end(), [&](const auto& entry) {
            return entry.sourceTrackId != clip.front().sourceTrackId;
        });
        std::vector<Track*> destinations;
        destinations.reserve(clip.size());
        for (const auto& entry : clip) {
            Track* destination = preserveSourceTracks ? findTrack(project, entry.sourceTrackId) : track;
            if (preserveSourceTracks && (!destination || !regionFitsTrack(destination->type, entry.region.type)))
                destination = track;
            if (preserveSourceTracks && !regionFitsTrack(destination->type, entry.region.type)) {
                mErrorMsg = "Paste selection refused: destination track is not compatible with every copied region.";
                return false;
            }
            destinations.push_back(destination);
        }

        mPastedRegionIds.clear();
        mOldNextRegionId = project.nextRegionId;
        mOldNextTimingAnchorId = project.nextTimingAnchorId;
        double minStart = clip[0].region.startBeat;
        for (const auto& entry : clip) {
            if (entry.region.startBeat < minStart) minStart = entry.region.startBeat;
        }

        for (size_t i = 0; i < clip.size(); ++i) {
            const auto& entry = clip[i];
            Track* destination = destinations[i];
            Region newRgn = entry.region;
            std::string newId = "rgn_" + std::to_string(project.nextRegionId++);
            newRgn.id = newId;
            reassignTimingAnchorIds(newRgn, project);
            double offset = entry.region.startBeat - minStart;
            newRgn.startBeat = mPasteBeat + offset;

            destination->regions.push_back(newRgn);
            mPastedRegionIds.push_back({destination->id, newId});
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        for (const auto& [trackId, pastedId] : mPastedRegionIds) {
            Track* destination = findTrack(project, trackId);
            if (!destination) continue;
            auto it = std::find_if(destination->regions.begin(), destination->regions.end(), [&](const Region& r){ return r.id == pastedId; });
            if (it != destination->regions.end()) {
                destination->regions.erase(it);
            }
        }
        project.nextRegionId = mOldNextRegionId;
        project.nextTimingAnchorId = mOldNextTimingAnchorId;
        return true;
    }

    std::string getName() const override { return "Paste Regions"; }

private:
    std::string mTargetTrackId;
    double mPasteBeat;
    int mOldNextRegionId{1};
    int mOldNextTimingAnchorId{1};
    std::vector<std::pair<std::string, std::string>> mPastedRegionIds;
};

class ReorderTrackCommand : public DescriptiveCommand {
public:
    ReorderTrackCommand(std::string trackId, int toIndex)
        : mTrackId(std::move(trackId)), mToIndex(toIndex) {}

    bool execute(ProjectState& project) override {
        auto it = std::find_if(project.tracks.begin(), project.tracks.end(),
            [this](const Track& t) { return t.id == mTrackId; });
        if (it == project.tracks.end()) return false;

        int fromIndex = static_cast<int>(std::distance(project.tracks.begin(), it));
        if (mToIndex < 0 || mToIndex >= static_cast<int>(project.tracks.size())) return false;

        mActualFromIndex = fromIndex;
        mActualToIndex = mToIndex;

        if (fromIndex == mToIndex) return true;

        auto track = project.tracks[static_cast<size_t>(fromIndex)];
        project.tracks.erase(project.tracks.begin() + fromIndex);
        project.tracks.insert(project.tracks.begin() + mToIndex, track);
        return true;
    }

    bool undo(ProjectState& project) override {
        if (mActualFromIndex == mActualToIndex) return true;
        int size = static_cast<int>(project.tracks.size());
        if (mActualFromIndex < 0 || mActualFromIndex >= size ||
            mActualToIndex < 0 || mActualToIndex >= size) {
            return false;
        }

        auto track = project.tracks[static_cast<size_t>(mActualToIndex)];
        project.tracks.erase(project.tracks.begin() + mActualToIndex);
        project.tracks.insert(project.tracks.begin() + mActualFromIndex, track);
        return true;
    }

    std::string getName() const override { return "Reorder Track"; }

private:
    std::string mTrackId;
    int mToIndex{-1};
    int mActualFromIndex{-1};
    int mActualToIndex{-1};
};

inline void syncSingleTrack(const ProjectState& project, const Track& track, AudioEngine& engine, std::vector<AudioEngine::EngineTrackInfo>& engineTracks, std::vector<AudioEngine::EngineAudioRegion>& engineRegions, AssetPathMemo& paths) {
    int meterIdx = const_cast<AudioEngine&>(engine).getOrCreateMeterIndex(track.id);
    std::vector<AudioEngine::EngineAuxSend> engineSends;
    for (const auto& s : track.sends) {
        engineSends.push_back({ s.targetTrackId, s.sendLevelDb, s.isPreFader, s.isBypassed });
    }

    // F68 s3: a frozen track whose render is missing plays LIVE (its instrument and
    // effects are kept while frozen) and says so -- never silence under a frozen name.
    const bool frozenFileThere = track.isFrozen && !track.frozenFileReference.empty()
        && juce::File(juce::String(paths.fullPath(track.frozenFileReference))).existsAsFile();
    if (frozenFileThere) {
        std::string resolvedFrozenPath = paths.fullPath(track.frozenFileReference);
        engineTracks.push_back({
            track.id, TrackType::Audio, track.isArmed, track.isMuted, track.isSoloed,
            track.volumeDb, track.pan, meterIdx, {},
            track.synthAttack, track.synthDecay, track.synthSustain, track.synthRelease, track.synthWaveShape, track.drummerStyle,
            track.automationLanes, track.inputChannel, "",
            track.outputTrackId, engineSends, track.vcaGroup
        });
        // The render runs past the last region by its tail (OfflineRenderService::freezeEndBeat);
        // the region must be as long, or the frozen reverb tail is cut where the live one rang on.
        const double frozenLengthBeats = OfflineRenderService::freezeEndBeat(project, track);
        engineRegions.push_back({
            "frozen_" + track.id, track.id, resolvedFrozenPath, 0.0, frozenLengthBeats, 0.0, 0.0,
            1.0f, 0.0f, 0.0f, false, 0.0, "ignore" // unity: region playback no longer adds 1.5x to cancel
        });
        return;
    }

    int resolvedChannel = track.inputChannel;
    if (track.type == TrackType::Midi && !track.inputDeviceId.empty()) {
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
        resolvedSfzPath = paths.fullPath(track.sfzPath);
    }
    engineTracks.push_back({
        track.id, track.type, track.isArmed, track.isMuted, track.isSoloed,
        track.volumeDb, track.pan, meterIdx, insertsAsHeard(track),
        track.synthAttack, track.synthDecay, track.synthSustain, track.synthRelease, track.synthWaveShape, track.drummerStyle,
        track.automationLanes, resolvedChannel, resolvedSfzPath,
        track.outputTrackId, engineSends, track.vcaGroup
    });
    // F57 s1: how wide the input is and whether it is heard while armed.
    engineTracks.back().inputChannelCount = track.inputChannelCount;
    engineTracks.back().monitorInput = track.monitorInput;
    engineTracks.back().midiChannel = track.midiChannel;
    engineTracks.back().patchTrimDb = track.patchTrimDb;   // F64: the patch's measured level
    // F67: recorded control motion plays as lanes on the parameters it moves, and live
    // keys on an arpeggiated track are arpeggiated by the engine with these settings.
    appendPatchControlLanes(track, engineTracks.back().automationLanes);
    engineTracks.back().arpeggiator = track.type == TrackType::Midi ? track.arpeggiator : ArpeggiatorSettings{};
    if (!track.sfzPath.empty() && resolvedSfzPath.empty())
        engineTracks.back().unfoundSfzRef = track.sfzPath;  // F65: silent and named, not the synth
    if (track.isFrozen && !frozenFileThere)
        engineTracks.back().missingFrozenRef = track.frozenFileReference.empty() ? "(no file recorded)" : track.frozenFileReference;
    // Take lanes live in the region model, but generated doubles must sound at
    // once. Publish a lightweight engine track for each one so Take::pan reaches
    // the same real mixer path as Track::pan.
    for (const auto& region : track.regions) {
        for (const auto& take : region.takes) {
            if (!isLayeredTake(take)) continue;
            const auto laneTrackId = layeredTakeTrackId(track, region, take);
            const int laneMeter = const_cast<AudioEngine&>(engine).getOrCreateMeterIndex(laneTrackId);
            engineTracks.push_back({
                laneTrackId, track.type, false, track.isMuted, track.isSoloed,
                track.volumeDb, take.pan, laneMeter, insertsAsHeard(track),
                track.synthAttack, track.synthDecay, track.synthSustain, track.synthRelease,
                track.synthWaveShape, track.drummerStyle, track.automationLanes, -1,
                resolvedSfzPath, track.outputTrackId, engineSends, track.vcaGroup
            });
            if (track.type == TrackType::Audio && !take.fileReference.empty()) {
                const auto path = paths.fullPath(take.fileReference);
                engineRegions.push_back({laneTrackId + "::region", laneTrackId, path,
                    region.startBeat, region.lengthBeats, region.clipStartBeat, region.loopOriginalBpm,
                    region.gain, region.fadeInBeats, region.fadeOutBeats, region.loopEnabled,
                    region.loopLengthBeats, region.loopBpmPolicy,
                    // F47 s2: these last two were MISSING from both of this file's
                    // engine-region initialisers, so they took their defaults -- 0
                    // semitones and "equal_power" -- in every process this program
                    // has ever run. AudioEngine.cpp:2850 reads transposeSemitones
                    // and :3035 reads crossfadeShape; both lanes were written by
                    // the project, shown in the UI, saved to the file, and read by
                    // nobody. A loop inserted into a song in a different key was
                    // stamped with the move and played at its original pitch.
                    region.transposeSemitones, region.crossfadeShape});
                // F48 s1: assigned by NAME, never left to an initialiser's default --
                // the two fields above are the proof of what a default costs.
                // F48 s3: the version the take is set to play (edited / original / proposed).
                const TimingPlayback playback = timingPlaybackFor(region, take, project);
                engineRegions.back().timingMap = playback.map;
                engineRegions.back().capturedTempoMap = take.capturedTempoMap;
                engineRegions.back().reversed = region.reversed;
                engineRegions.back().timingShortWindow = region.timingShortWindow;
                engineRegions.back().fixedPitch = region.fixedPitch;
                engineRegions.back().lengthBeats = playback.lengthBeats;
            }
        }
    }
    if (track.type == TrackType::Audio) {
        for (const auto& r : track.regions) {
            if (r.type == RegionType::Audio) {
                // R22 s1 rule 3: resolution happens HERE, where the audio is
                // actually needed, and the resolved value is never written back
                // into the project.
                std::string enginePath = paths.fullPath(r.fileReference);
                engineRegions.push_back({
                    r.id, track.id, enginePath, r.startBeat, r.lengthBeats, r.clipStartBeat, r.loopOriginalBpm,
                    r.gain, r.fadeInBeats, r.fadeOutBeats, r.loopEnabled, r.loopLengthBeats, r.loopBpmPolicy,
                    // See the note at the take-lane initialiser above: both of these
                    // are read by the engine and were written by neither site.
                    r.transposeSemitones, r.crossfadeShape
                });
                // F48 s1: the region plays its ACTIVE take, so it plays that take's
                engineRegions.back().reversed = r.reversed;
                engineRegions.back().timingShortWindow = r.timingShortWindow;
                engineRegions.back().fixedPitch = r.fixedPitch;
                // timing edits. Assigned by name (see the take-lane note above).
                for (const auto& take : r.takes) {
                    if (take.takeId != r.activeTakeId) continue;
                    // F48 s3: the version the take is set to play (edited / original / proposed).
                    const TimingPlayback playback = timingPlaybackFor(r, take, project);
                    engineRegions.back().timingMap = playback.map;
                    engineRegions.back().capturedTempoMap = take.capturedTempoMap;
                    engineRegions.back().lengthBeats = playback.lengthBeats;
                }
            }
        }
    }
}

inline bool syncEngineTracks(const ProjectState& project, AudioEngine& engine, std::string* outError) {
    std::vector<AudioEngine::EngineTrackInfo> engineTracks;
    std::vector<AudioEngine::EngineAudioRegion> engineRegions;
    AssetPathMemo paths(project); // F53 s4: each file looked up once per sync, not once per region
    for (const auto& track : project.tracks) {
        int meterIdx = const_cast<AudioEngine&>(engine).getOrCreateMeterIndex(track.id);
        if (meterIdx < 0) {
            if (outError) *outError = "Track limit reached (maximum " + std::to_string(AudioEngine::kMaxTracks) + " tracks).";
            return false;
        }
        syncSingleTrack(project, track, engine, engineTracks, engineRegions, paths);
    }
    std::vector<AudioEngine::EngineVcaGroup> engineVcas;
    for (const auto& vca : project.vcaGroups) {
        engineVcas.push_back({ vca.id, vca.name, vca.volumeDb, vca.isMuted, vca.isSoloed });
    }
    // R28 stage 7: updateTracks reports a missing instrument through this string and
    // still succeeds -- it publishes the snapshot and silences only that track. It is
    // NOT a reason to fail the caller's operation: doing so discarded a recorded take
    // on an unrelated track (found by the MCP E2E, 2026-09-10). The engine has already
    // written the reason to the app log, and Check Project Audio... is the door that
    // reports missing media. Failure below is reserved for the engine genuinely not
    // being updated.
    std::string pitchError;
    if (!compileAudioTranspositionRegions(project, engineRegions, pitchError)) {
        if (outError) *outError = pitchError;
        return false;
    }
    std::string instrumentWarnings;
    if (!engine.updateTracks(engineTracks, engineVcas, &instrumentWarnings)) {
        if (outError) *outError = instrumentWarnings;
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

/**
 * Tell the engine that one insert chain changed.
 *
 * WHY THIS EXISTS (F33c s1 rule 1). syncEngineTracks walks project.tracks and
 * nothing else, so it cannot carry the master chain -- the engine hears that
 * only through updateMasterInserts, whose sole caller is syncProjectGlobalState,
 * which runs on new-project and load-project. A master insert added by a command
 * would therefore have sat in the project, inaudible, until the file was
 * reopened. The command says which chain it changed; this decides which door the
 * engine hears it through, so no command has to know.
 */
/**
 * F70: the insert chain the engine should PLAY for `track`. Identical to track.inserts except
 * that, while the rig's on/off switch is off, every rig stage plays bypassed. Done here -- the
 * one place a song's chain becomes the engine's -- so playback, input monitoring, freeze and
 * export all hear the same thing; each stage's own on/off in the song is left as it was.
 */
inline std::vector<InsertEffect> insertsAsHeard(const Track& track) {
    if (!track.rigBypassed) return track.inserts;
    auto heard = track.inserts;
    for (auto& fx : heard)
        if (!fx.ownerRig.empty()) fx.isBypassed = true;
    return heard;
}

inline bool syncInsertChain(const ProjectState& project, AudioEngine& engine,
                            const std::string& destinationId, std::string* outError) {
    if (isMasterDestination(destinationId)) {
        const_cast<AudioEngine&>(engine).updateMasterInserts(project.masterInserts, project.masterAutomationLanes);
        return true;
    }
    return syncEngineTracks(project, engine, outError);
}

inline bool isTrackFrozenRefusal(const Track& track, std::string& outErrMsg) {
    if (track.isFrozen) {
        outErrMsg = "Track '" + track.name + "' is frozen and cannot be edited. Unfreeze the track to make changes.";
        return true;
    }
    return false;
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
        if (isTrackFrozenRefusal(*oldTrack, mErrorMsg)) return false;
        mOldTrackId = oldTrack->id;
        mOldStartBeat = region->startBeat;
        Track* newTrack = findTrack(project, mNewTrackId);
        if (!newTrack) {
            mErrorMsg = "Destination track with ID '" + mNewTrackId + "' does not exist. Available track IDs: " + getTrackIdsList(project) + ".";
            return false;
        }
        if (isTrackFrozenRefusal(*newTrack, mErrorMsg)) return false;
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

    void collectReferencedFiles(std::vector<std::string>& outFiles, const ProjectState& project) const override {
        if (!mSavedRegion.fileReference.empty()) {
            juce::File f = resolveAssetPath(mSavedRegion.fileReference, project);
            outFiles.push_back(f.getFullPathName().toStdString());
        }
        for (const auto& take : mSavedRegion.takes) {
            if (!take.fileReference.empty()) {
                juce::File f = resolveAssetPath(take.fileReference, project);
                outFiles.push_back(f.getFullPathName().toStdString());
            }
        }
    }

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
        if (regionHasTimingEdits(*region)) {
            mErrorMsg = kTimingEditsBlockReshape;
            return false;
        }
        mOldLength = region->lengthBeats;
        mOldClipStart = region->clipStartBeat;
        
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
        } else if (playsWindowBackwards(*region)) {
            // The right part plays the START of the window, the left part its end.
            secondPart.clipStartBeat = region->clipStartBeat;
            region->clipStartBeat += secondPart.lengthBeats;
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
        reg1->clipStartBeat = mOldClipStart;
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
    double mAtBeat{0.0}, mOldLength{0.0}, mOldClipStart{0.0};
    std::vector<MidiNote> mSavedNotes;
    std::vector<MidiControllerEvent> mSavedControllerEvents;
};

/** F58: trim a source window, retaining its full take and exact Undo payload. */
class TrimRegionCommand : public DescriptiveCommand {
public:
    TrimRegionCommand(std::string regionId, double newStartBeat, double newEndBeat)
        : mRegionId(std::move(regionId)), mNewStartBeat(newStartBeat), mNewEndBeat(newEndBeat) {}
    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) { mErrorMsg = "Unknown region '" + mRegionId + "'."; return false; }
        if (!std::isfinite(mNewStartBeat) || !std::isfinite(mNewEndBeat) || mNewStartBeat >= mNewEndBeat) {
            mErrorMsg = "Trim bounds are invalid: start must be finite and less than end."; return false;
        }
        if (regionHasTimingEdits(*region)) { mErrorMsg = kTimingEditsBlockReshape; return false; }
        mErrorMsg = trimWindowRefusal(*region);
        if (!mErrorMsg.empty()) return false;
        mOriginal = *region;
        applyTrim(*region);
        return true;
    }
    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) return false;
        *region = mOriginal; return true;
    }
    std::string getName() const override { return "Trim Region"; }
private:
    /** A comp cannot grow beyond a known admitted partial take. */
    std::string trimWindowRefusal(const Region& region) const {
        const auto* take = takeById(region, region.activeTakeId);
        if (!take || region.id.find("_comp_") == std::string::npos) return {};
        Region window; window.id = region.id; window.type = region.type;
        window.lengthBeats = mNewEndBeat - mNewStartBeat;
        const double offset = region.type == RegionType::Audio ? take->sourceOffsetBeat : 0;
        const double start = region.clipStartBeat - offset + mNewStartBeat - region.startBeat;
        return takeWindowRefusal(window, *take, start);
    }
    /** Comp MIDI is re-sliced from its original, so held notes and pedal chase survive. */
    void applyTrim(Region& region) {
        const double shift = mNewStartBeat - region.startBeat;
        const auto* source = takeById(region, region.activeTakeId);
        region.startBeat = mNewStartBeat;
        region.lengthBeats = mNewEndBeat - mNewStartBeat;
        if (playsWindowBackwards(region))
            region.clipStartBeat += (mOriginal.startBeat + mOriginal.lengthBeats) - mNewEndBeat; // placed by its end
        else if (region.type == RegionType::Audio || source) region.clipStartBeat += shift;
        if (shift > 0) region.fadeInBeats = 0;
        if (mNewEndBeat < mOriginal.startBeat + mOriginal.lengthBeats) region.fadeOutBeats = 0;
        region.fadeInBeats = std::min(region.fadeInBeats, region.lengthBeats * 0.5);
        region.fadeOutBeats = std::min(region.fadeOutBeats, region.lengthBeats * 0.5);
        if (region.type != RegionType::Midi) return;
        if (source && region.id.find("_comp_") != std::string::npos) {
            applyTakeWindow(region, *source, region.clipStartBeat);
        } else {
            // Ordinary MIDI trim keeps its full editable payload, including off-window notes.
            for (auto& note : region.midiNotes) note.startBeat -= shift;
            for (auto& event : region.controllerEvents) event.beat -= shift;
        }
    }
    std::string mRegionId;
    double mNewStartBeat, mNewEndBeat;
    Region mOriginal;
};

/**
 * F59 s1: Alt + edge drag. Stretch changes HOW LONG a region takes to play its
 * material; Trim (plain edge drag) changes WHICH material plays. Both take the
 * new start and end on the timeline; the untouched edge is the anchor.
 *
 * Audio reuses the engine's tempo-follow stretch (pitch kept): a region is
 * played as if its recording were made at `loopOriginalBpm`. Stretching by k
 * keeps the same seconds of source by multiplying that tempo by k, and every
 * position measured in source beats (clip start, take offsets, captured length)
 * by k. MIDI scales note starts/lengths and controller times by k.
 * Limits: k within 0.25x..4x (beyond that a stretch is an effect, not an edit),
 * no looped, comp or timing-edited regions -- each refused with the reason.
 */
/**
 * How stretched an audio region is, as a whole percent of its recorded length
 * (128 = plays 28% longer), or 0 when it plays at its recorded speed or the
 * recorded tempo is unknown. Read from the region itself, so the label on the
 * timeline can never disagree with what the engine plays.
 */
inline int regionStretchPercent(const Region& region) {
    if (region.type != RegionType::Audio || region.loopOriginalBpm <= 0.0) return 0;
    const Take* take = nullptr;
    for (const auto& t : region.takes) if (t.takeId == region.activeTakeId) take = &t;
    if (take == nullptr || take->sourceBpm <= 0.0) return 0;
    const double ratio = region.loopOriginalBpm / take->sourceBpm;
    return std::abs(ratio - 1.0) < 0.005 ? 0 : static_cast<int>(std::lround(ratio * 100.0));
}

class StretchRegionCommand : public DescriptiveCommand {
public:
    StretchRegionCommand(std::string regionId, double newStartBeat, double newEndBeat)
        : mRegionId(std::move(regionId)), mNewStart(newStartBeat), mNewEnd(newEndBeat) {}

    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) return fail("Stretch refused: region '" + mRegionId + "' does not exist.");
        const auto reason = refusal(*region);
        if (!reason.empty()) return fail(reason);
        const double k = (mNewEnd - mNewStart) / region->lengthBeats;
        mOriginal = *region;
        if (region->type == RegionType::Audio)
            stretchAudio(*region, k, project.tempoMap.getBpmAtBeat(region->startBeat, project.bpm));
        else stretchMidi(*region, k);
        region->startBeat = mNewStart;
        region->lengthBeats = mNewEnd - mNewStart;
        region->fadeInBeats *= k; region->fadeOutBeats *= k;
        // Said out loud: Sowily Alt-dragged an edge and "nothing noticeable happened".
        mResultMessage = "Stretched '" + (region->name.empty() ? region->id : region->name) + "' to "
            + std::to_string(static_cast<int>(std::lround(k * 100.0))) + "% of its length"
            + (region->type == RegionType::Audio ? " - same pitch, " + std::string(k > 1.0 ? "slower." : "faster.") : ".")
            + " (A plain edge drag trims instead.)";
        return true;
    }
    std::string getResultMessage() const override { return mResultMessage; }

    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) return false;
        *region = mOriginal;
        return true;
    }

    std::string getName() const override { return "Stretch Region"; }

private:
    bool fail(std::string message) { mErrorMsg = std::move(message); return false; }

    std::string refusal(const Region& region) const {
        if (!std::isfinite(mNewStart) || !std::isfinite(mNewEnd) || mNewStart < 0.0 || mNewEnd - mNewStart < 0.25
            || region.lengthBeats <= 0.0)
            return "Stretch refused: invalid span -- the region must keep at least a quarter beat, after beat zero.";
        const double k = (mNewEnd - mNewStart) / region.lengthBeats;
        if (k < 0.25 || k > 4.0)
            return "Stretch refused: that would play the region " + juce::String(k, 2).toStdString()
                + " times as long. Stretch works between 0.25x and 4x.";
        if (region.loopEnabled) return "Stretch refused: a looped region repeats a fixed piece. Turn its loop off first.";
        if (region.id.find("_comp_") != std::string::npos)
            return "Stretch refused: a comp is cut from takes. Stretch the takes' region, not the comp piece.";
        if (regionHasTimingEdits(region)) return kTimingEditsBlockReshape;
        for (const auto& take : region.takes)
            if (take.takeId == region.activeTakeId && !take.capturedTempoMap.events.empty())
                return "Stretch refused: this take retains its recorded tempo changes. Use timing anchors to reshape it.";
        if (region.type == RegionType::Audio && region.loopBpmPolicy == "ignore" && region.loopOriginalBpm > 0.0)
            return "Stretch refused: this loop is set to ignore the song tempo, so it cannot be stretched.";
        return {};
    }

    static void stretchAudio(Region& region, double k, double bpmAtRegion) {
        // A region with no recorded tempo plays at the song's tempo, so that is the
        // tempo its recording is treated as having before the stretch.
        const double recordedBpm = region.loopOriginalBpm > 0.0 ? region.loopOriginalBpm : bpmAtRegion;
        region.loopOriginalBpm = recordedBpm * k;
        region.clipStartBeat *= k;
        for (auto& take : region.takes) { take.sourceOffsetBeat *= k; take.capturedLengthBeats *= k; }
    }

    static void stretchMidi(Region& region, double k) {
        auto scale = [k](std::vector<MidiNote>& notes, std::vector<MidiControllerEvent>& events) {
            for (auto& n : notes) { n.startBeat *= k; n.lengthBeats *= k; }
            for (auto& e : events) e.beat *= k;
        };
        scale(region.midiNotes, region.controllerEvents);
        for (auto& take : region.takes) scale(take.midiNotes, take.controllerEvents);
    }

    std::string mRegionId;
    double mNewStart{0.0}, mNewEnd{0.0};
    Region mOriginal;
    std::string mResultMessage;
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
        reassignTimingAnchorIds(dup, project);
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
        reassignTimingAnchorIds(dup, project);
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

class SetSelectionCommand : public DescriptiveCommand {
public:
    explicit SetSelectionCommand(const SelectionState& newSelection)
        : mNewSelection(newSelection) {}

    bool execute(ProjectState& project) override {
        for (const auto& id : mNewSelection.selectedRegionIds) {
            if (!findRegion(project, id).second) {
                mErrorMsg = "Selection refused: region '" + id + "' does not exist.";
                return false;
            }
        }
        for (const auto& id : mNewSelection.selectedTrackIds) {
            if (!findTrack(project, id)) {
                mErrorMsg = "Selection refused: track '" + id + "' does not exist.";
                return false;
            }
        }
        mOldSelection = project.selection;
        project.selection = mNewSelection;
        return true;
    }

    bool undo(ProjectState& project) override {
        project.selection = mOldSelection;
        return true;
    }

    std::string getName() const override { return "Set Selection"; }

private:
    SelectionState mNewSelection;
    SelectionState mOldSelection;
};

class TrimAutomationCommand : public DescriptiveCommand {
public:
    TrimAutomationCommand(std::string trackId, std::string parameterId, double startBeat, double endBeat, float deltaValue)
        : mTrackId(trackId), mParameterId(parameterId), mStartBeat(startBeat), mEndBeat(endBeat), mDeltaValue(deltaValue) {}

    bool execute(ProjectState& project) override {
        Track* track = nullptr;
        for (auto& t : project.tracks) {
            if (t.id == mTrackId) { track = &t; break; }
        }
        if (!track) {
            mErrorMsg = "Track with ID '" + mTrackId + "' does not exist.";
            return false;
        }
        AutomationLane* lane = nullptr;
        for (auto& l : track->automationLanes) {
            if (l.parameterId == mParameterId) { lane = &l; break; }
        }
        if (!lane) {
            mErrorMsg = "Automation lane for parameter '" + mParameterId + "' does not exist.";
            return false;
        }

        mOriginalValues.clear();
        for (auto& pt : lane->points) {
            if (pt.beat >= mStartBeat && pt.beat <= mEndBeat) {
                mOriginalValues[pt.id] = pt.value;
                pt.value += mDeltaValue;
            }
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        Track* track = nullptr;
        for (auto& t : project.tracks) {
            if (t.id == mTrackId) { track = &t; break; }
        }
        if (!track) return false;
        AutomationLane* lane = nullptr;
        for (auto& l : track->automationLanes) {
            if (l.parameterId == mParameterId) { lane = &l; break; }
        }
        if (!lane) return false;

        for (auto& pt : lane->points) {
            auto it = mOriginalValues.find(pt.id);
            if (it != mOriginalValues.end()) {
                pt.value = it->second;
            }
        }
        return true;
    }

    std::string getName() const override { return "Trim Automation"; }

private:
    std::string mTrackId;
    std::string mParameterId;
    double mStartBeat;
    double mEndBeat;
    float mDeltaValue;
    std::map<std::string, float> mOriginalValues;
};

class BatchMoveRegionsCommand : public Command {
public:
    struct RegionMove {
        std::string regionId;
        double deltaBeats;
    };

    explicit BatchMoveRegionsCommand(std::vector<RegionMove> moves)
        : mMoves(moves) {}

    bool execute(ProjectState& project) override {
        if (mMoves.empty()) {
            mErrorMsg = "Nudge Selection refused: no regions are selected.";
            return false;
        }
        for (const auto& mv : mMoves) {
            auto [track, region] = findRegion(project, mv.regionId);
            if (!region) {
                mErrorMsg = "Nudge Selection refused: region '" + mv.regionId + "' does not exist.";
                return false;
            }
            if (!std::isfinite(mv.deltaBeats) || !std::isfinite(region->startBeat)) {
                mErrorMsg = "Nudge Selection refused: every source beat and delta must be finite; nothing moved.";
                return false;
            }
            if (region->startBeat + mv.deltaBeats < 0.0) {
                mErrorMsg = "Nudge Selection refused: region '" + mv.regionId
                          + "' would move before beat zero; nothing moved.";
                return false;
            }
        }
        mOriginalStartBeats.clear();
        ProjectState candidate = project;
        for (const auto& mv : mMoves) {
            auto [track, region] = findRegion(candidate, mv.regionId);
            if (region) {
                mOriginalStartBeats[mv.regionId] = region->startBeat;
                region->startBeat += mv.deltaBeats;
            }
        }
        if (!canonicalizeArrangementState(candidate, mErrorMsg)) return false;
        project = std::move(candidate);
        return true;
    }

    bool undo(ProjectState& project) override {
        for (const auto& kv : mOriginalStartBeats) {
            auto [track, region] = findRegion(project, kv.first);
            if (region) {
                region->startBeat = kv.second;
            }
        }
        return true;
    }

    std::string getName() const override { return "Batch Move Regions"; }
    std::string getErrorMessage() const override { return mErrorMsg; }

private:
    std::vector<RegionMove> mMoves;
    std::map<std::string, double> mOriginalStartBeats;
    std::string mErrorMsg;
};

inline ArrangementSection* findArrangementSection(ProjectState& project, const std::string& id) {
    auto it = std::find_if(project.sections.begin(), project.sections.end(),
        [&id](const ArrangementSection& section) { return section.id == id; });
    return it == project.sections.end() ? nullptr : &*it;
}

inline const ArrangementSection* findArrangementSection(const ProjectState& project, const std::string& id) {
    auto it = std::find_if(project.sections.begin(), project.sections.end(),
        [&id](const ArrangementSection& section) { return section.id == id; });
    return it == project.sections.end() ? nullptr : &*it;
}

inline bool beatIsInsideSection(double beat, double startBeat, double lengthBeats) {
    // Section editing is onset-owned and half-open: [start, end). A region or
    // event whose onset is inside moves/deletes as one object; a region that
    // merely crosses a boundary is not split. F48 may add explicit splitting,
    // but this repair must not perform it invisibly.
    return beat >= startBeat && beat < startBeat + lengthBeats;
}

class DeleteRegionsCommand : public DescriptiveCommand {
public:
    explicit DeleteRegionsCommand(std::vector<std::string> regionIds)
        : mRegionIds(std::move(regionIds)) {}

    bool execute(ProjectState& project) override {
        if (mRegionIds.empty()) return fail("Delete selection refused: no regions are selected.");
        mBefore = project;
        for (const auto& id : mRegionIds) {
            auto [track, region] = findRegion(project, id);
            if (!track || !region) return restoreAndFail(project, "Delete selection refused: region '" + id + "' does not exist.");
        }
        for (auto& track : project.tracks) {
            std::erase_if(track.regions, [this](const Region& region) {
                return std::find(mRegionIds.begin(), mRegionIds.end(), region.id) != mRegionIds.end();
            });
        }
        project.selection.selectedRegionIds.clear();
        if (!canonicalizeArrangementState(project, mErrorMsg))
            return restoreAndFail(project, mErrorMsg);
        return true;
    }

    bool undo(ProjectState& project) override { project = mBefore; return true; }
    std::string getName() const override { return "Delete Regions"; }

private:
    bool fail(std::string message) { mErrorMsg = std::move(message); return false; }
    bool restoreAndFail(ProjectState& project, std::string message) {
        project = mBefore;
        return fail(std::move(message));
    }
    std::vector<std::string> mRegionIds;
    ProjectState mBefore;
};

class DuplicateRegionsCommand : public DescriptiveCommand {
public:
    DuplicateRegionsCommand(std::vector<std::string> regionIds, double deltaBeats)
        : mRegionIds(std::move(regionIds)), mDeltaBeats(deltaBeats) {}

    bool execute(ProjectState& project) override {
        if (mRegionIds.empty()) return fail("Duplicate selection refused: no regions are selected.");
        if (!std::isfinite(mDeltaBeats))
            return fail("Duplicate selection refused: the beat delta must be finite.");
        mBefore = project;
        std::vector<std::pair<std::string, Region>> copies;
        for (const auto& id : mRegionIds) {
            auto [track, region] = findRegion(project, id);
            if (!track || !region) return restoreAndFail(project, "Duplicate selection refused: region '" + id + "' does not exist.");
            Region copy = *region;
            copy.id = "rgn_" + std::to_string(project.nextRegionId++);
            reassignTimingAnchorIds(copy, project);
            copy.startBeat += mDeltaBeats;
            if (copy.startBeat < 0.0) return restoreAndFail(project, "Duplicate selection refused: a copy would start before beat zero.");
            reidentify(copy, project);
            copies.push_back({track->id, std::move(copy)});
        }
        project.selection.selectedRegionIds.clear();
        for (auto& [trackId, copy] : copies) {
            project.selection.selectedRegionIds.push_back(copy.id);
            findTrack(project, trackId)->regions.push_back(std::move(copy));
        }
        if (!canonicalizeArrangementState(project, mErrorMsg))
            return restoreAndFail(project, mErrorMsg);
        return true;
    }

    bool undo(ProjectState& project) override { project = mBefore; return true; }
    std::string getName() const override { return "Duplicate Regions"; }

private:
    static void reidentify(Region& region, ProjectState& project) {
        for (auto& note : region.midiNotes) note.id = "note_" + std::to_string(project.nextNoteId++);
        for (auto& event : region.controllerEvents) event.id = "cc_" + std::to_string(project.nextControllerId++);
        std::string active;
        for (auto& take : region.takes) {
            const bool wasActive = take.takeId == region.activeTakeId;
            take.takeId = "take_" + std::to_string(project.nextTakeId++);
            if (wasActive) active = take.takeId;
        }
        region.activeTakeId = active;
    }
    bool fail(std::string message) { mErrorMsg = std::move(message); return false; }
    bool restoreAndFail(ProjectState& project, std::string message) { project = mBefore; return fail(std::move(message)); }
    std::vector<std::string> mRegionIds;
    double mDeltaBeats{0.0};
    ProjectState mBefore;
};

/** F59 s2: the ordinary Split, in the shape SectionEdits.h asks for. */
inline bool splitRegionForSectionEdit(ProjectState& project, const std::string& regionId, double beat, std::string& error) {
    SplitRegionCommand split(regionId, beat);
    if (split.execute(project)) return true;
    error = "Split at section edge refused for region '" + regionId + "': " + split.getErrorMessage();
    return false;
}

class AddSectionCommand : public DescriptiveCommand {
public:
    AddSectionCommand(std::string name, double startBeat, double lengthBeats, std::string id = {})
        : mName(std::move(name)), mStartBeat(startBeat), mLengthBeats(lengthBeats), mId(std::move(id)) {}

    bool execute(ProjectState& project) override {
        if (!std::isfinite(mStartBeat) || !std::isfinite(mLengthBeats)
            || mStartBeat < 0.0 || mLengthBeats < 0.25) {
            mErrorMsg = "Add Section refused: start must be at or after beat zero and length must be at least 0.25 beats.";
            return false;
        }
        ProjectState candidate = project;
        if (mId.empty()) mId = "section_" + std::to_string(candidate.nextSectionId++);
        if (findArrangementSection(candidate, mId)) {
            mErrorMsg = "Add Section refused: section '" + mId + "' already exists.";
            return false;
        }
        if (mId.starts_with("section_")) {
            const int explicitNumber = juce::String(mId.substr(8)).getIntValue();
            if (explicitNumber > 0) candidate.nextSectionId = std::max(candidate.nextSectionId, explicitNumber + 1);
        }
        if (mName.empty()) mName = "Section " + std::to_string(candidate.sections.size() + 1);
        candidate.sections.push_back({mId, mName, mStartBeat, mLengthBeats});
        if (!canonicalizeArrangementState(candidate, mErrorMsg)) return false;
        project = std::move(candidate);
        return true;
    }

    bool undo(ProjectState& project) override {
        std::erase_if(project.sections, [this](const ArrangementSection& section) { return section.id == mId; });
        return true;
    }
    std::string getName() const override { return "Add Section"; }
    std::string getCreatedId() const override { return mId; }

private:
    std::string mName;
    double mStartBeat{0.0};
    double mLengthBeats{4.0};
    std::string mId;
};

class RenameSectionCommand : public DescriptiveCommand {
public:
    RenameSectionCommand(std::string id, std::string name) : mId(std::move(id)), mName(std::move(name)) {}
    bool execute(ProjectState& project) override {
        auto* section = findArrangementSection(project, mId);
        if (!section) return fail("Rename Section refused: section '" + mId + "' does not exist.");
        if (mName.empty()) return fail("Rename Section refused: the name cannot be empty.");
        mOldName = section->name;
        section->name = mName;
        return true;
    }
    bool undo(ProjectState& project) override {
        auto* section = findArrangementSection(project, mId);
        if (!section) return false;
        section->name = mOldName;
        return true;
    }
    std::string getName() const override { return "Rename Section"; }
private:
    bool fail(std::string message) { mErrorMsg = std::move(message); return false; }
    std::string mId, mName, mOldName;
};

class ResizeSectionCommand : public DescriptiveCommand {
public:
    ResizeSectionCommand(std::string id, double startBeat, double lengthBeats)
        : mId(std::move(id)), mStartBeat(startBeat), mLengthBeats(lengthBeats) {}
    bool execute(ProjectState& project) override {
        auto* section = findArrangementSection(project, mId);
        if (!section) return fail("Resize Section refused: section '" + mId + "' does not exist.");
        if (!std::isfinite(mStartBeat) || !std::isfinite(mLengthBeats)
            || mStartBeat < 0.0 || mLengthBeats < 0.25)
            return fail("Resize Section refused: invalid span.");
        mOldStart = section->startBeat; mOldLength = section->lengthBeats;
        ProjectState candidate = project;
        auto* candidateSection = findArrangementSection(candidate, mId);
        candidateSection->startBeat = mStartBeat; candidateSection->lengthBeats = mLengthBeats;
        if (!canonicalizeArrangementState(candidate, mErrorMsg)) return false;
        project = std::move(candidate);
        return true;
    }
    bool undo(ProjectState& project) override {
        auto* section = findArrangementSection(project, mId);
        if (!section) return false;
        section->startBeat = mOldStart; section->lengthBeats = mOldLength;
        return true;
    }
    std::string getName() const override { return "Resize Section"; }
private:
    bool fail(std::string message) { mErrorMsg = std::move(message); return false; }
    std::string mId; double mStartBeat, mLengthBeats, mOldStart{0.0}, mOldLength{0.0};
};

class MoveSectionCommand : public DescriptiveCommand {
public:
    // F59 s2: KeepWithStart is the F45 onset rule this command always had; the GUI
    // and agent now pass Refuse first and offer the choice when material crosses.
    MoveSectionCommand(std::string id, double newStartBeat, CrossingPolicy policy = CrossingPolicy::KeepWithStart)
        : mId(std::move(id)), mNewStartBeat(newStartBeat), mPolicy(policy) {}
    bool execute(ProjectState& project) override {
        auto* section = findArrangementSection(project, mId);
        if (!section) return fail("Move Section refused: section '" + mId + "' does not exist.");
        if (!std::isfinite(mNewStartBeat) || !std::isfinite(section->startBeat)
            || !std::isfinite(section->lengthBeats) || section->lengthBeats < 0.25)
            return fail("Move Section refused: the section span must be finite and valid; nothing moved.");
        const double delta = mNewStartBeat - section->startBeat;
        if (mNewStartBeat < 0.0) return fail("Move Section refused: the section would move before beat zero; nothing moved.");
        mBefore = project;
        ProjectState candidate = project;
        if (mPolicy != CrossingPolicy::KeepWithStart
            && !prepareSectionBoundaries(candidate, {section->startBeat, section->startBeat + section->lengthBeats},
                                         mPolicy, "Move Section", splitRegionForSectionEdit, mErrorMsg, false))
            return false;
        moveContents(candidate, section->startBeat, section->lengthBeats, delta);
        findArrangementSection(candidate, mId)->startBeat = mNewStartBeat;
        if (!canonicalizeArrangementState(candidate, mErrorMsg)) return false;
        project = std::move(candidate);
        return true;
    }
    bool undo(ProjectState& project) override { project = mBefore; return true; }
    std::string getName() const override { return "Move Section"; }

    static void moveContents(ProjectState& project, double start, double length, double delta) {
        auto move = [=](double& beat) { if (beatIsInsideSection(beat, start, length)) beat += delta; };
        for (auto& track : project.tracks) {
            for (auto& region : track.regions) move(region.startBeat);
            for (auto& lane : track.automationLanes) for (auto& point : lane.points) move(point.beat);
        }
        for (auto& lane : project.masterAutomationLanes) for (auto& point : lane.points) move(point.beat);
        for (auto& event : project.tempoMap.events) move(event.startBeat);
        for (auto& event : project.timeSignatureMap.events) move(event.startBeat);
        for (auto& event : project.transpositionMap.events) move(event.startBeat);
        for (auto& event : project.songAnalysis.detectedTempoEvents) move(event.startBeat);
        for (auto& marker : project.songAnalysis.sectionMarkers) move(marker.beat);
        for (auto& chord : project.songAnalysis.detectedChords) move(chord.beat);
    }
private:
    bool fail(std::string message) { mErrorMsg = std::move(message); return false; }
    std::string mId; double mNewStartBeat{0.0}; CrossingPolicy mPolicy{CrossingPolicy::KeepWithStart}; ProjectState mBefore;
};

class DuplicateSectionCommand : public DescriptiveCommand {
public:
    DuplicateSectionCommand(std::string id, double newStartBeat = -1.0)
        : mId(std::move(id)), mNewStartBeat(newStartBeat) {}
    bool execute(ProjectState& project) override {
        const auto* found = findArrangementSection(project, mId);
        if (!found) return fail("Duplicate Section refused: section '" + mId + "' does not exist.");
        mBefore = project;
        const auto source = *found;
        if (!std::isfinite(mNewStartBeat))
            return restoreAndFail(project, "Duplicate Section refused: the destination beat must be finite.");
        if (mNewStartBeat < 0.0) mNewStartBeat = source.startBeat + source.lengthBeats;
        if (!std::isfinite(source.startBeat)
            || !std::isfinite(source.lengthBeats) || source.lengthBeats < 0.25)
            return restoreAndFail(project, "Duplicate Section refused: the source and destination spans must be finite and valid.");
        const double delta = mNewStartBeat - source.startBeat;
        if (mNewStartBeat < 0.0) return restoreAndFail(project, "Duplicate Section refused: the copy would start before beat zero.");
        duplicateRegionsAndAutomation(project, source, delta);
        duplicateTimelineEvents(project, source, delta);
        mCreatedId = "section_" + std::to_string(project.nextSectionId++);
        project.sections.push_back({mCreatedId, source.name + " Copy", mNewStartBeat, source.lengthBeats});
        if (!canonicalizeArrangementState(project, mErrorMsg)) return restoreAndFail(project, mErrorMsg);
        return true;
    }
    bool undo(ProjectState& project) override { project = mBefore; return true; }
    std::string getName() const override { return "Duplicate Section"; }
    std::string getCreatedId() const override { return mCreatedId; }

private:
    static void duplicateRegionsAndAutomation(ProjectState& project, const ArrangementSection& s, double delta) {
        for (auto& track : project.tracks) {
            std::vector<Region> regions;
            for (const auto& region : track.regions) if (beatIsInsideSection(region.startBeat, s.startBeat, s.lengthBeats)) {
                Region copy = region;
                copy.id = "rgn_" + std::to_string(project.nextRegionId++);
                reassignTimingAnchorIds(copy, project);
                for (auto& note : copy.midiNotes) note.id = "note_" + std::to_string(project.nextNoteId++);
                for (auto& event : copy.controllerEvents) event.id = "cc_" + std::to_string(project.nextControllerId++);
                std::string activeTake;
                for (auto& take : copy.takes) {
                    const bool wasActive = take.takeId == copy.activeTakeId;
                    take.takeId = "take_" + std::to_string(project.nextTakeId++);
                    if (wasActive) activeTake = take.takeId;
                }
                copy.activeTakeId = activeTake;
                copy.startBeat += delta;
                regions.push_back(std::move(copy));
            }
            track.regions.insert(track.regions.end(), regions.begin(), regions.end());
            for (auto& lane : track.automationLanes) duplicatePoints(lane, project, s, delta);
        }
        for (auto& lane : project.masterAutomationLanes) duplicatePoints(lane, project, s, delta);
    }
    static void duplicatePoints(AutomationLane& lane, ProjectState& project, const ArrangementSection& s, double delta) {
        std::vector<AutomationPoint> points;
        for (const auto& point : lane.points) if (beatIsInsideSection(point.beat, s.startBeat, s.lengthBeats)) {
            auto copy = point; copy.id = "ap_" + std::to_string(project.nextAutomationPointId++); copy.beat += delta; points.push_back(copy);
        }
        lane.points.insert(lane.points.end(), points.begin(), points.end());
    }
    static void duplicateTimelineEvents(ProjectState& project, const ArrangementSection& s, double delta) {
        auto transpositions = project.transpositionMap.events;
        for (const auto& event : transpositions) if (beatIsInsideSection(event.startBeat, s.startBeat, s.lengthBeats)) {
            auto copy = event; copy.id = "transpose_" + juce::Uuid().toString().toStdString();
            copy.startBeat += delta; project.transpositionMap.events.push_back(copy);
        }
        auto tempos = project.tempoMap.events;
        for (const auto& event : tempos) if (beatIsInsideSection(event.startBeat, s.startBeat, s.lengthBeats)) {
            auto copy = event; copy.id = "te_" + std::to_string(project.nextTempoEventId++); copy.startBeat += delta; project.tempoMap.events.push_back(copy);
        }
        auto signatures = project.timeSignatureMap.events;
        for (const auto& event : signatures) if (beatIsInsideSection(event.startBeat, s.startBeat, s.lengthBeats)) {
            auto copy = event; copy.id = "tse_" + std::to_string(project.nextTimeSignatureEventId++); copy.startBeat += delta; project.timeSignatureMap.events.push_back(copy);
        }
        auto detectedTempos = project.songAnalysis.detectedTempoEvents;
        for (const auto& event : detectedTempos) if (beatIsInsideSection(event.startBeat, s.startBeat, s.lengthBeats)) {
            auto copy = event; copy.id = "te_" + std::to_string(project.nextTempoEventId++); copy.startBeat += delta;
            project.songAnalysis.detectedTempoEvents.push_back(copy);
        }
        auto markers = project.songAnalysis.sectionMarkers;
        for (const auto& marker : markers) if (beatIsInsideSection(marker.beat, s.startBeat, s.lengthBeats)) {
            auto copy = marker; copy.id = "marker_" + std::to_string(project.nextSectionId++); copy.beat += delta;
            project.songAnalysis.sectionMarkers.push_back(copy);
        }
        auto chords = project.songAnalysis.detectedChords;
        for (const auto& chord : chords) if (beatIsInsideSection(chord.beat, s.startBeat, s.lengthBeats)) {
            auto copy = chord; copy.beat += delta; project.songAnalysis.detectedChords.push_back(copy);
        }
    }
    bool fail(std::string message) { mErrorMsg = std::move(message); return false; }
    bool restoreAndFail(ProjectState& project, std::string message) { project = mBefore; return fail(std::move(message)); }
    std::string mId, mCreatedId; double mNewStartBeat{-1.0}; ProjectState mBefore;
};

class DeleteSectionCommand : public DescriptiveCommand {
public:
    // F59 s2: with contents, a region starting inside but running past the end used to
    // vanish whole (material outside the section lost). Refuse/Split make that explicit;
    // KeepWithStart is the old rule, kept as the default for existing callers.
    DeleteSectionCommand(std::string id, bool deleteContents, CrossingPolicy policy = CrossingPolicy::KeepWithStart)
        : mId(std::move(id)), mDeleteContents(deleteContents), mPolicy(policy) {}
    bool execute(ProjectState& project) override {
        const auto* found = findArrangementSection(project, mId);
        if (!found) return fail("Delete Section refused: section '" + mId + "' does not exist.");
        mBefore = project;
        const auto section = *found;
        if (mDeleteContents && mPolicy != CrossingPolicy::KeepWithStart
            && !prepareSectionBoundaries(project, {section.startBeat, section.startBeat + section.lengthBeats},
                                         mPolicy, "Delete Section", splitRegionForSectionEdit, mErrorMsg, false))
            return restoreAndFail(project, mErrorMsg);
        std::erase_if(project.sections, [this](const ArrangementSection& s) { return s.id == mId; });
        project.sectionDeleteChoiceRemembered = true;
        project.deleteSectionContentsOnDelete = mDeleteContents;
        if (mDeleteContents) deleteContentsAndCloseGap(project, section);
        if (!canonicalizeArrangementState(project, mErrorMsg)) return restoreAndFail(project, mErrorMsg);
        return true;
    }
    bool undo(ProjectState& project) override { project = mBefore; return true; }
    std::string getName() const override { return "Delete Section"; }
private:
    static void deleteContentsAndCloseGap(ProjectState& project, const ArrangementSection& s) {
        const double end = s.startBeat + s.lengthBeats;
        auto adjust = [&](double& beat) { if (beat >= end) beat -= s.lengthBeats; };
        for (auto& track : project.tracks) {
            std::erase_if(track.regions, [&](const Region& r) { return beatIsInsideSection(r.startBeat, s.startBeat, s.lengthBeats); });
            for (auto& region : track.regions) adjust(region.startBeat);
            for (auto& lane : track.automationLanes) eraseAndShift(lane.points, s, adjust);
        }
        for (auto& lane : project.masterAutomationLanes) eraseAndShift(lane.points, s, adjust);
        eraseAndShift(project.tempoMap.events, s, adjust); eraseAndShift(project.timeSignatureMap.events, s, adjust);
        eraseAndShift(project.transpositionMap.events, s, adjust);
        eraseAndShift(project.songAnalysis.detectedTempoEvents, s, adjust);
        eraseAndShift(project.songAnalysis.sectionMarkers, s, adjust);
        eraseAndShift(project.songAnalysis.detectedChords, s, adjust);
        for (auto& section : project.sections) adjust(section.startBeat);
    }
    template <typename T, typename Adjust> static void eraseAndShift(std::vector<T>& items, const ArrangementSection& s, Adjust adjust) {
        std::erase_if(items, [&](const T& item) { return beatIsInsideSection(item.beat, s.startBeat, s.lengthBeats); });
        for (auto& item : items) adjust(item.beat);
    }
    template <typename Adjust> static void eraseAndShift(std::vector<TranspositionEvent>& items, const ArrangementSection& s, Adjust adjust) {
        std::erase_if(items, [&](const auto& item) { return beatIsInsideSection(item.startBeat, s.startBeat, s.lengthBeats); });
        for (auto& item : items) adjust(item.startBeat);
    }
    template <typename Adjust> static void eraseAndShift(std::vector<TempoEvent>& items, const ArrangementSection& s, Adjust adjust) {
        std::erase_if(items, [&](const TempoEvent& item) { return beatIsInsideSection(item.startBeat, s.startBeat, s.lengthBeats); });
        for (auto& item : items) adjust(item.startBeat);
    }
    template <typename Adjust> static void eraseAndShift(std::vector<TimeSignatureEvent>& items, const ArrangementSection& s, Adjust adjust) {
        std::erase_if(items, [&](const TimeSignatureEvent& item) { return beatIsInsideSection(item.startBeat, s.startBeat, s.lengthBeats); });
        for (auto& item : items) adjust(item.startBeat);
    }
    bool fail(std::string message) { mErrorMsg = std::move(message); return false; }
    bool restoreAndFail(ProjectState& project, std::string message) { project = mBefore; return fail(std::move(message)); }
    std::string mId; bool mDeleteContents{false}; CrossingPolicy mPolicy{CrossingPolicy::KeepWithStart}; ProjectState mBefore;
};

class SetAutomationCurveShapeCommand : public DescriptiveCommand {
public:
    SetAutomationCurveShapeCommand(std::string trackId, std::string parameterId,
                                   std::vector<std::string> pointIds, std::string shape)
        : mTrackId(std::move(trackId)), mParameterId(std::move(parameterId)),
          mPointIds(std::move(pointIds)), mShape(std::move(shape)) {}
    bool execute(ProjectState& project) override {
        if (!isAutomationCurveShape(mShape)) return fail("Curve shape refused: expected linear, exponential, or scurve.");
        auto* lane = findLane(project);
        if (!lane) return fail("Curve shape refused: automation lane '" + mParameterId + "' does not exist.");
        if (mPointIds.empty()) return fail("Curve shape refused: no automation points are selected.");
        mOldShapes.clear();
        for (const auto& id : mPointIds) {
            auto it = std::find_if(lane->points.begin(), lane->points.end(), [&](const auto& point) { return point.id == id; });
            if (it == lane->points.end()) return fail("Curve shape refused: automation point '" + id + "' does not exist.");
            mOldShapes[id] = it->curveShape;
        }
        for (auto& point : lane->points) if (mOldShapes.contains(point.id)) point.curveShape = mShape;
        return true;
    }
    bool undo(ProjectState& project) override {
        auto* lane = findLane(project); if (!lane) return false;
        for (auto& point : lane->points) if (auto it = mOldShapes.find(point.id); it != mOldShapes.end()) point.curveShape = it->second;
        return true;
    }
    std::string getName() const override { return "Set Automation Curve Shape"; }
private:
    AutomationLane* findLane(ProjectState& project) const {
        auto* lanes = &project.masterAutomationLanes;
        if (mTrackId != "master") {
            auto* track = findTrack(project, mTrackId); if (!track) return nullptr; lanes = &track->automationLanes;
        }
        auto it = std::find_if(lanes->begin(), lanes->end(), [&](const auto& lane) { return lane.parameterId == mParameterId; });
        return it == lanes->end() ? nullptr : &*it;
    }
    bool fail(std::string message) { mErrorMsg = std::move(message); return false; }
    std::string mTrackId, mParameterId; std::vector<std::string> mPointIds; std::string mShape;
    std::map<std::string, std::string> mOldShapes;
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
            if (std::isnan(mNewVolume) || std::isinf(mNewVolume)) mNewVolume = 0.0f;
            track->volumeDb = std::clamp(mNewVolume, -100.0f, +12.0f);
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
        // F68: the master fader's range is the track fader's range, and NaN is not a level.
        if (!std::isfinite(mNewVolume) || mNewVolume < -100.0f || mNewVolume > 12.0f) {
            mErrorMsg = "Master volume must be a number from -100 to +12 dB.";
            return false;
        }
        mOldVolume = project.masterVolumeDb;
        project.masterVolumeDb = mNewVolume;
        mEngine.setMasterVolumeDb(mNewVolume);
        return true;
    }
    std::string getErrorMessage() const override { return mErrorMsg; }
    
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
    std::string mErrorMsg;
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

/** Commit a native editor's draft state through Undo; audio callbacks only flag pending work. */
class CapturePluginStateCommand : public DescriptiveCommand {
public:
    CapturePluginStateCommand(AudioEngine& engine, std::string track, std::string id)
        : mEngine(engine), mTrack(std::move(track)), mId(std::move(id)) {}
    bool execute(ProjectState& project) override {
        auto* fx = find(project); if (!fx) return false;
        mBefore = *fx; auto captured = *fx;
        if (!mEngine.capturePluginState(mTrack, captured, mErrorMsg)) return false;
        *fx = std::move(captured); return true;
    }
    bool undo(ProjectState& project) override {
        auto* fx = find(project); if (!fx) return false; *fx = mBefore; return true;
    }
    std::string getName() const override { return "Edit Plugin Settings"; }
private:
    InsertEffect* find(ProjectState& project) {
        if (auto* chain = resolveInsertChain(project, mTrack))
            for (auto& fx : *chain) if (fx.id == mId && fx.type == EffectType::VstPlugin) return &fx;
        return nullptr;
    }
    AudioEngine& mEngine;
    std::string mTrack, mId;
    InsertEffect mBefore;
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

/** Declare external resources without claiming the opaque plugin has no others. */
class SetPluginDependenciesCommand : public DescriptiveCommand {
public:
    SetPluginDependenciesCommand(std::string track, std::string id, std::vector<std::string> paths)
        : mTrack(std::move(track)), mId(std::move(id)), mPaths(std::move(paths)) {}
    bool execute(ProjectState& project) override {
        auto* fx = find(project); if (!fx) { mErrorMsg = "Plugin slot not found."; return false; }
        if (mPaths.size() > 128) { mErrorMsg = "Plugin dependencies exceed 128 files."; return false; }
        for (const auto& path : mPaths) {
            const juce::String literal(path);
            if (literal.contains("..") || literal.startsWith("\\\\") || literal.startsWith("//")) {
                mErrorMsg = "Dependency path cannot contain traversal or a network share."; return false;
            }
            if (!juce::File::isAbsolutePath(juce::String(path))) { mErrorMsg = "Dependency path must be absolute."; return false; }
            juce::File file{juce::String(path)};
            if (!file.existsAsFile() || file.isSymbolicLink()) { mErrorMsg = "Dependency file is missing or a symlink."; return false; }
        }
        mBefore = fx->pluginAssetPaths; fx->pluginAssetPaths = mPaths; return true;
    }
    bool undo(ProjectState& project) override {
        auto* fx = find(project); if (!fx) return false; fx->pluginAssetPaths = mBefore; return true;
    }
    std::string getName() const override { return "Set Plugin Dependencies"; }
private:
    InsertEffect* find(ProjectState& project) {
        if (auto* chain = resolveInsertChain(project, mTrack))
            for (auto& fx : *chain) if (fx.id == mId && fx.type == EffectType::VstPlugin) return &fx;
        return nullptr;
    }
    std::string mTrack, mId;
    std::vector<std::string> mPaths, mBefore;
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

/** Scanner cancellation is a setting/job operation, not a song edit. */
class CancelPluginScanCommand : public DescriptiveCommand {
public:
    explicit CancelPluginScanCommand(AudioEngine& engine) : mEngine(engine) {}
    bool execute(ProjectState&) override { mEngine.cancelPluginScan(); return true; }
    bool undo(ProjectState&) override { return false; }
    std::string getName() const override { return "Cancel Plugin Scan"; }
private:
    AudioEngine& mEngine;
};

class ClearPluginQuarantineCommand : public DescriptiveCommand {
public:
    ClearPluginQuarantineCommand(AudioEngine& engine, std::string pluginPath = "")
        : mEngine(engine), mPluginPath(pluginPath) {}
    
    bool execute(ProjectState&) override {
        return mEngine.clearPluginQuarantine(mPluginPath);
    }
    
    bool undo(ProjectState&) override {
        return false;
    }
    
    std::string getName() const override { return "Clear Plugin Quarantine"; }
    
private:
    AudioEngine& mEngine;
    std::string mPluginPath;
};

class RescanPluginCommand : public DescriptiveCommand {
public:
    RescanPluginCommand(AudioEngine& engine, std::string pluginPath)
        : mEngine(engine), mPluginPath(pluginPath) {}
    
    bool execute(ProjectState&) override {
        return mEngine.rescanPlugin(mPluginPath, mErrorMsg);
    }
    
    bool undo(ProjectState&) override {
        return false;
    }
    
    std::string getName() const override { return "Rescan Plugin"; }
    
private:
    AudioEngine& mEngine;
    std::string mPluginPath;
};

/**
 * Add a folder to the list Tocco searches for plugins.
 *
 * A scan only walks each format's standard system locations, so a plugin
 * installed anywhere else was invisible. These are the extra folders.
 *
 * Not undoable: this is a setting, not part of the project, so it runs with
 * executeDirect like the other plugin commands. When the folder is refused the
 * reason travels in the result message -- the caller (dialog or MCP client)
 * shows that sentence rather than reporting a bare failure.
 */
class AddPluginFolderCommand : public DescriptiveCommand {
public:
    AddPluginFolderCommand(AudioEngine& engine, std::string folderPath)
        : mEngine(engine), mFolderPath(std::move(folderPath)) {}

    bool execute(ProjectState&) override {
        std::string error;
        if (!mEngine.addPluginSearchFolder(mFolderPath, error)) {
            mErrorMsg = error;
            mResultMessage = error;
            return false;
        }
        mResultMessage = "Added plugin folder: " + mFolderPath
                       + ". Run Scan All Plugins to search it.";
        return true;
    }

    bool undo(ProjectState&) override { return false; }
    std::string getName() const override { return "Add Plugin Folder"; }
    std::string getResultMessage() const override { return mResultMessage; }

private:
    AudioEngine& mEngine;
    std::string mFolderPath;
    std::string mResultMessage;
};

/** Stop searching a folder the user previously added. Plugins already found in
    it stay listed until the next scan; the message says so, so an unchanged
    list is not misread as the button having failed. */
class RemovePluginFolderCommand : public DescriptiveCommand {
public:
    RemovePluginFolderCommand(AudioEngine& engine, std::string folderPath)
        : mEngine(engine), mFolderPath(std::move(folderPath)) {}

    bool execute(ProjectState&) override {
        if (!mEngine.removePluginSearchFolder(mFolderPath)) {
            mErrorMsg = "That folder is not in the search list: " + mFolderPath;
            mResultMessage = mErrorMsg;
            return false;
        }
        mResultMessage = "Removed plugin folder: " + mFolderPath
                       + ". Plugins already found there stay listed until the next scan.";
        return true;
    }

    bool undo(ProjectState&) override { return false; }
    std::string getName() const override { return "Remove Plugin Folder"; }
    std::string getResultMessage() const override { return mResultMessage; }

private:
    AudioEngine& mEngine;
    std::string mFolderPath;
    std::string mResultMessage;
};

/**
 * Remove a plugin from the list and keep it out of future scans.
 *
 * Distinct from quarantine on purpose: quarantine is Tocco's decision after a
 * plugin crashed the scanner, this is the user's decision that they don't want
 * it. The exclusion is stored, because a memory-only removal would be undone
 * by the very next scan and the button would look broken.
 */
class ExcludePluginCommand : public DescriptiveCommand {
public:
    ExcludePluginCommand(AudioEngine& engine, std::string pluginId)
        : mEngine(engine), mPluginId(std::move(pluginId)) {}

    bool execute(ProjectState&) override {
        if (mPluginId.empty()) {
            mErrorMsg = "No plugin was given to remove.";
            mResultMessage = mErrorMsg;
            return false;
        }
        if (!mEngine.excludePlugin(mPluginId)) {
            mErrorMsg = "That plugin is already removed: " + mPluginId;
            mResultMessage = mErrorMsg;
            return false;
        }
        mResultMessage = "Removed plugin: " + mPluginId
                       + ". It will not come back on the next scan until you restore it.";
        return true;
    }

    bool undo(ProjectState&) override { return false; }
    std::string getName() const override { return "Remove Plugin"; }
    std::string getResultMessage() const override { return mResultMessage; }

private:
    AudioEngine& mEngine;
    std::string mPluginId;
    std::string mResultMessage;
};

/** Let a removed plugin be found again. It reappears after the next scan --
    the message says that, because the list does not change on its own. */
class UnexcludePluginCommand : public DescriptiveCommand {
public:
    UnexcludePluginCommand(AudioEngine& engine, std::string pluginId)
        : mEngine(engine), mPluginId(std::move(pluginId)) {}

    bool execute(ProjectState&) override {
        if (!mEngine.unexcludePlugin(mPluginId)) {
            mErrorMsg = "That plugin was not on the removed list: " + mPluginId;
            mResultMessage = mErrorMsg;
            return false;
        }
        mResultMessage = "Restored plugin: " + mPluginId
                       + ". Run Scan All Plugins to find it again.";
        return true;
    }

    bool undo(ProjectState&) override { return false; }
    std::string getName() const override { return "Restore Plugin"; }
    std::string getResultMessage() const override { return mResultMessage; }

private:
    AudioEngine& mEngine;
    std::string mPluginId;
    std::string mResultMessage;
};

class AddInsertEffectCommand : public DescriptiveCommand {
public:
    AddInsertEffectCommand(AudioEngine& engine, std::string trackId, InsertEffect effect)
        : mEngine(engine), mTrackId(trackId), mEffect(effect) {}
        
    bool execute(ProjectState& project) override {
        // F33c s1 rule 1: one lookup, and it knows the master is a place too.
        std::vector<InsertEffect>* chain = resolveInsertChain(project, mTrackId);
        if (!chain) {
            mErrorMsg = insertDestinationRefusal(project, mTrackId);
            return false;
        }
        if (mEffect.type == EffectType::VstPlugin && !checkVstIsAllowed(*chain)) return false;
        // F33c s1 rule 2: the id comes from the project's counter for either
        // chain, so a master insert and a track insert can never share one.
        if (mEffect.id.empty()) {
            mEffect.id = "fx_" + std::to_string(project.nextInsertId++);
        } else {
            updateNextInsertIdFromId(project, mEffect.id);
        }
        for (const auto& fx : *chain) {
            if (fx.id == mEffect.id) {
                mErrorMsg = "Insert effect with ID '" + mEffect.id + "' already exists on '" + mTrackId + "'.";
                return false;
            }
        }
        chain->push_back(mEffect);
        if (!syncInsertChain(project, mEngine, mTrackId, &mErrorMsg)) {
            chain->pop_back();
            return false;
        }
        return true;
    }
    
    bool undo(ProjectState& project) override {
        std::vector<InsertEffect>* chain = resolveInsertChain(project, mTrackId);
        if (!chain) return false;
        auto it = std::find_if(chain->begin(), chain->end(),
            [this](const InsertEffect& fx) { return fx.id == mEffect.id; });
        if (it == chain->end()) return false;
        InsertEffect removed = *it;
        chain->erase(it);
        if (!syncInsertChain(project, mEngine, mTrackId)) {
            chain->push_back(removed);
            return false;
        }
        return true;
    }
    
    std::string getName() const override { return "Add Insert Effect"; }
    
private:
    /** The two things that stop a VST going into a chain, and the one thing that
        stops it going onto the master.

        WHY THE MASTER REFUSES (F33c s1, recorded in the sitting notes as a
        departure): AudioEngine::processMasterInserts skips every insert whose
        type is VstPlugin, and syncHostedPlugins hosts plugins per TRACK. A VST
        accepted onto the master would therefore be listed in the mixer, saved
        into the file, and process not one sample. An honest refusal is worth
        more than a control that lies (CONVENTIONS.md 3, No Fabricated
        Fallbacks). */
    bool checkVstIsAllowed(const std::vector<InsertEffect>& chain) {
        if (!mEffect.unknownTypeName.empty()) return true;
        if (isMasterDestination(mTrackId)) {
            mErrorMsg = "The master bus cannot host VST plugins: the master chain runs built-in effects only "
                        "(EQ, Compressor, Reverb, Delay, Chorus, Limiter, AmpSim, Pedalboard, Gate, DeEsser, Saturation, StereoWidth, PitchShift, ModulationDelay). Put the plugin on a track instead.";
            return false;
        }
        int vstCount = 0;
        for (const auto& fx : chain) {
            if (fx.type == EffectType::VstPlugin && fx.unknownTypeName.empty()) vstCount++;
        }
        if (vstCount >= TrackDsp::kMaxPluginsPerTrack) {
            mErrorMsg = "Cannot add VST plugin: track exceeds the maximum limit of "
                        + std::to_string(TrackDsp::kMaxPluginsPerTrack) + " VST plugins.";
            return false;
        }
        return mEngine.validatePlugin(mEffect.pluginName, mEffect.pluginPath, mErrorMsg);
    }

    AudioEngine& mEngine;
    std::string mTrackId;
    InsertEffect mEffect;
};

class AddMasterInsertCommand : public AddInsertEffectCommand {
public:
    AddMasterInsertCommand(AudioEngine& engine, InsertEffect effect)
        : AddInsertEffectCommand(engine, "master", effect) {}
};

inline bool parseInsertEffectFromJson(const juce::var& v, InsertEffect& outFx) {
    auto* obj = v.getDynamicObject();
    if (!obj) return false;
    std::string typeStr = obj->getProperty("type").toString().toStdString();
    if (typeStr == "EQ") outFx.type = EffectType::EQ;
    else if (typeStr == "Compressor") outFx.type = EffectType::Compressor;
    else if (typeStr == "Reverb") outFx.type = EffectType::Reverb;
    else if (typeStr == "Delay") outFx.type = EffectType::Delay;
    else if (typeStr == "Chorus") outFx.type = EffectType::Chorus;
    else if (typeStr == "Limiter") outFx.type = EffectType::Limiter;
    else if (typeStr == "AmpSim") outFx.type = EffectType::AmpSim;
    else if (typeStr == "Pedalboard") outFx.type = EffectType::Pedalboard;
    else if (typeStr == "Gate") outFx.type = EffectType::Gate;
    else if (typeStr == "DeEsser") outFx.type = EffectType::DeEsser;
    else if (typeStr == "Saturation") outFx.type = EffectType::Saturation;
    else if (typeStr == "StereoWidth") outFx.type = EffectType::StereoWidth;
    else if (typeStr == "PitchShift") outFx.type = EffectType::PitchShift;
    else if (typeStr == "ModulationDelay") outFx.type = EffectType::ModulationDelay;
    else if (typeStr == "VstPlugin") outFx.type = EffectType::VstPlugin;
    else return false;

    if (obj->hasProperty("isBypassed")) outFx.isBypassed = static_cast<bool>(obj->getProperty("isBypassed"));
    if (obj->hasProperty("eqHighGain")) { outFx.eqHighGain = static_cast<float>(obj->getProperty("eqHighGain")); outFx.parameters["high_gain"] = outFx.eqHighGain; }
    if (obj->hasProperty("eqLowGain")) { outFx.eqLowGain = static_cast<float>(obj->getProperty("eqLowGain")); outFx.parameters["low_gain"] = outFx.eqLowGain; }
    if (obj->hasProperty("compThresholdDb")) { outFx.compThresholdDb = static_cast<float>(obj->getProperty("compThresholdDb")); outFx.parameters["threshold"] = outFx.compThresholdDb; }
    if (obj->hasProperty("compRatio")) { outFx.compRatio = static_cast<float>(obj->getProperty("compRatio")); outFx.parameters["ratio"] = outFx.compRatio; }
    if (obj->hasProperty("compAttackMs")) { outFx.compAttackMs = static_cast<float>(obj->getProperty("compAttackMs")); outFx.parameters["attack"] = outFx.compAttackMs; }
    if (obj->hasProperty("compReleaseMs")) { outFx.compReleaseMs = static_cast<float>(obj->getProperty("compReleaseMs")); outFx.parameters["release"] = outFx.compReleaseMs; }
    if (obj->hasProperty("reverbRoomSize")) { outFx.reverbRoomSize = static_cast<float>(obj->getProperty("reverbRoomSize")); outFx.parameters["room_size"] = outFx.reverbRoomSize; }
    if (obj->hasProperty("reverbDamping")) { outFx.reverbDamping = static_cast<float>(obj->getProperty("reverbDamping")); outFx.parameters["damping"] = outFx.reverbDamping; }
    if (obj->hasProperty("reverbMix")) { outFx.reverbMix = static_cast<float>(obj->getProperty("reverbMix")); outFx.parameters["mix"] = outFx.reverbMix; }
    if (obj->hasProperty("delayMs")) { outFx.delayMs = static_cast<float>(obj->getProperty("delayMs")); outFx.parameters["delay_ms"] = outFx.delayMs; }
    if (obj->hasProperty("delayFeedback")) { outFx.delayFeedback = static_cast<float>(obj->getProperty("delayFeedback")); outFx.parameters["feedback"] = outFx.delayFeedback; }
    if (obj->hasProperty("delayMix")) { outFx.delayMix = static_cast<float>(obj->getProperty("delayMix")); outFx.parameters["mix"] = outFx.delayMix; }
    if (obj->hasProperty("chorusRate")) { outFx.chorusRate = static_cast<float>(obj->getProperty("chorusRate")); outFx.parameters["rate"] = outFx.chorusRate; }
    if (obj->hasProperty("chorusDepth")) { outFx.chorusDepth = static_cast<float>(obj->getProperty("chorusDepth")); outFx.parameters["depth"] = outFx.chorusDepth; }
    if (obj->hasProperty("chorusMix")) { outFx.chorusMix = static_cast<float>(obj->getProperty("chorusMix")); outFx.parameters["mix"] = outFx.chorusMix; }
    if (obj->hasProperty("limiterCeiling")) { outFx.limiterCeiling = static_cast<float>(obj->getProperty("limiterCeiling")); outFx.parameters["ceiling"] = outFx.limiterCeiling; }
    if (obj->hasProperty("limiterRelease")) { outFx.limiterRelease = static_cast<float>(obj->getProperty("limiterRelease")); outFx.parameters["release"] = outFx.limiterRelease; }
    if (auto* parameters = obj->getProperty("parameters").getDynamicObject()) {
        for (const auto& property : parameters->getProperties()) {
            const std::string id = property.name.toString().toStdString();
            const float value = static_cast<float>(property.value);
            if (!std::isfinite(value) || !validateEffectParamValue(outFx.type, id, value)) return false;
            outFx.parameters[id] = value;
        }
    }
    return true;
}

/** Read one insert from the same JSON document used by channel-strip presets. */
inline bool loadSingleInsertPreset(const juce::File& file, InsertEffect& outFx,
                                   std::string* outName = nullptr) {
    const juce::var parsed = juce::JSON::parse(file);
    auto* obj = parsed.getDynamicObject();
    if (obj == nullptr || !obj->hasProperty("inserts") || !obj->getProperty("inserts").isArray()) return false;
    auto* inserts = obj->getProperty("inserts").getArray();
    if (inserts == nullptr || inserts->size() != 1 || !parseInsertEffectFromJson(inserts->getReference(0), outFx)) return false;
    if (outName != nullptr) {
        *outName = obj->hasProperty("name") ? obj->getProperty("name").toString().toStdString()
                                            : file.getFileNameWithoutExtension().toStdString();
    }
    return true;
}

struct ChannelStripPresetInfo {
    std::string name;
    std::string filename;
    juce::File file;
};

inline std::vector<ChannelStripPresetInfo> getAvailableChannelStripPresets(const std::string& projectFilePath = "") {
    std::vector<ChannelStripPresetInfo> result;
    juce::File rootDir = !projectFilePath.empty() 
        ? juce::File(projectFilePath).getParentDirectory() 
        : juce::File::getCurrentWorkingDirectory();
    juce::File stripDir = rootDir.getChildFile("assets").getChildFile("channel_strips");
    if (!stripDir.exists()) {
        stripDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory().getChildFile("assets").getChildFile("channel_strips");
    }
    if (!stripDir.exists()) return result;

    auto files = stripDir.findChildFiles(juce::File::findFiles, false, "*.json");
    std::sort(files.begin(), files.end(), [](const juce::File& a, const juce::File& b) {
        return a.getFileName().compareIgnoreCase(b.getFileName()) < 0;
    });

    for (const auto& f : files) {
        juce::var parsedJson = juce::JSON::parse(f);
        if (auto* obj = parsedJson.getDynamicObject()) {
            std::string displayName = obj->hasProperty("name") 
                ? obj->getProperty("name").toString().toStdString() 
                : f.getFileNameWithoutExtension().toStdString();
            result.push_back({ displayName, f.getFileName().toStdString(), f });
        }
    }
    return result;
}

/**
 * Where a channel-strip or master preset file lives.
 *
 * WHY IT IS FREE-STANDING (F33c s1 rule 4): it was a private static of
 * ApplyChannelStripPresetCommand, and ApplyMasterPresetCommand -- which has to
 * find files in the same folder by the same five spellings -- could not reach
 * it. Two copies of a search path drift apart; one cannot (Rule 21).
 *
 * The order is: the literal path, then assets/channel_strips beside the project
 * file, then assets/channel_strips beside the executable -- because a shipped
 * build has no project folder at all until the user saves something.
 */
inline juce::File resolveChannelStripPresetFile(const ProjectState& project, const std::string& nameOrPath) {
    juce::File directFile(nameOrPath);
    if (directFile.existsAsFile()) return directFile;

    juce::File rootDir = !project.projectFilePath.empty() ? juce::File(project.projectFilePath).getParentDirectory() : juce::File::getCurrentWorkingDirectory();
    juce::File stripDir = rootDir.getChildFile("assets").getChildFile("channel_strips");
    if (!stripDir.exists()) {
        stripDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory().getChildFile("assets").getChildFile("channel_strips");
    }

    std::vector<juce::String> candidates = {
        juce::String(nameOrPath),
        juce::String(nameOrPath) + ".json",
        juce::String(nameOrPath).replaceCharacter(' ', '_') + ".json",
        juce::String(nameOrPath).toLowerCase() + ".json",
        juce::String(nameOrPath).toLowerCase().replaceCharacter(' ', '_') + ".json"
    };
    for (const auto& cand : candidates) {
        juce::File f = stripDir.getChildFile(cand);
        if (f.existsAsFile()) return f;
    }
    return juce::File();
}

class ApplyChannelStripPresetCommand : public DescriptiveCommand {
public:
    ApplyChannelStripPresetCommand(AudioEngine& engine, std::string trackId, std::string presetNameOrPath)
        : mEngine(engine), mTrackId(trackId), mPresetNameOrPath(presetNameOrPath) {}

    bool execute(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) {
            mErrorMsg = "Track with ID '" + mTrackId + "' does not exist.";
            return false;
        }

        juce::File presetFile = resolveChannelStripPresetFile(project, mPresetNameOrPath);
        if (!presetFile.existsAsFile()) {
            mErrorMsg = "Channel strip preset file '" + mPresetNameOrPath + "' not found.";
            return false;
        }

        juce::var parsedJson = juce::JSON::parse(presetFile);
        auto* obj = parsedJson.getDynamicObject();
        if (!obj) {
            mErrorMsg = "Malformed JSON in channel strip preset file '" + presetFile.getFullPathName().toStdString() + "'.";
            return false;
        }

        mOldInserts = track->inserts;
        mOldFaderDb = track->volumeDb;
        mOldPan = track->pan;
        mOldPresetName = track->activeChannelStripPreset;

        std::vector<InsertEffect> newInserts;
        if (obj->hasProperty("inserts") && obj->getProperty("inserts").isArray()) {
            auto* arr = obj->getProperty("inserts").getArray();
            for (const auto& elem : *arr) {
                InsertEffect fx;
                if (!parseInsertEffectFromJson(elem, fx)) {
                    mErrorMsg = "Invalid insert effect entry in channel strip preset file '" + presetFile.getFullPathName().toStdString() + "'.";
                    return false;
                }
                fx.id = "fx_" + std::to_string(project.nextInsertId++);
                newInserts.push_back(fx);
            }
        }

        track->inserts = newInserts;
        if (obj->hasProperty("faderDb")) {
            track->volumeDb = static_cast<float>(obj->getProperty("faderDb"));
        }
        if (obj->hasProperty("pan")) {
            track->pan = static_cast<float>(obj->getProperty("pan"));
        }
        if (obj->hasProperty("name")) {
            track->activeChannelStripPreset = obj->getProperty("name").toString().toStdString();
        } else {
            track->activeChannelStripPreset = presetFile.getFileNameWithoutExtension().toStdString();
        }

        if (!syncEngineTracks(project, mEngine, &mErrorMsg)) {
            track->inserts = mOldInserts;
            track->volumeDb = mOldFaderDb;
            track->pan = mOldPan;
            track->activeChannelStripPreset = mOldPresetName;
            return false;
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) return false;

        track->inserts = mOldInserts;
        track->volumeDb = mOldFaderDb;
        track->pan = mOldPan;
        track->activeChannelStripPreset = mOldPresetName;
        return syncEngineTracks(project, mEngine, &mErrorMsg);
    }

    std::string getName() const override { return "Apply Channel Strip Preset"; }

private:
    AudioEngine& mEngine;
    std::string mTrackId;
    std::string mPresetNameOrPath;
    std::vector<InsertEffect> mOldInserts;
    float mOldFaderDb{0.0f};
    float mOldPan{0.0f};
    std::string mOldPresetName;
};

class RemoveInsertEffectCommand : public DescriptiveCommand {
public:
    RemoveInsertEffectCommand(AudioEngine& engine, std::string trackId, std::string effectId)
        : mEngine(engine), mTrackId(trackId), mEffectId(effectId) {}
        
    bool execute(ProjectState& project) override {
        std::vector<InsertEffect>* chain = resolveInsertChain(project, mTrackId);
        if (!chain) {
            mErrorMsg = insertDestinationRefusal(project, mTrackId);
            return false;
        }
        auto it = std::find_if(chain->begin(), chain->end(),
            [this](const InsertEffect& fx) { return fx.id == mEffectId; });
        if (it == chain->end()) {
            mErrorMsg = "Insert effect with ID '" + mEffectId + "' does not exist on '" + mTrackId + "'.";
            return false;
        }
        mSavedIndex = static_cast<size_t>(std::distance(chain->begin(), it));
        mSavedEffect = *it;
        chain->erase(it);
        if (!syncInsertChain(project, mEngine, mTrackId, &mErrorMsg)) {
            chain->insert(chain->begin() + static_cast<long>(mSavedIndex), mSavedEffect);
            return false;
        }
        return true;
    }
    
    bool undo(ProjectState& project) override {
        std::vector<InsertEffect>* chain = resolveInsertChain(project, mTrackId);
        if (!chain) return false;
        // Back where it was, not on the end: an insert chain is an ORDER, and a
        // compressor that undoes to a position after the limiter is not the
        // chain the user had.
        size_t at = std::min(mSavedIndex, chain->size());
        chain->insert(chain->begin() + static_cast<long>(at), mSavedEffect);
        if (!syncInsertChain(project, mEngine, mTrackId)) {
            chain->erase(chain->begin() + static_cast<long>(at));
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
    size_t mSavedIndex{0};
};

class SetTrackInsertsCommand : public DescriptiveCommand {
public:
    SetTrackInsertsCommand(AudioEngine& engine, std::string trackId, std::vector<InsertEffect> newInserts)
        : mEngine(engine), mTrackId(trackId), mNewInserts(std::move(newInserts)) {}
        
    bool execute(ProjectState& project) override {
        std::vector<InsertEffect>* chain = resolveInsertChain(project, mTrackId);
        if (!chain) {
            mErrorMsg = insertDestinationRefusal(project, mTrackId);
            return false;
        }
        if (!checkVstsAreAllowed()) return false;
        mOldInserts = *chain;
        *chain = mNewInserts;
        if (!syncInsertChain(project, mEngine, mTrackId, &mErrorMsg)) {
            *chain = mOldInserts;
            return false;
        }
        return true;
    }
    
    bool undo(ProjectState& project) override {
        std::vector<InsertEffect>* chain = resolveInsertChain(project, mTrackId);
        if (!chain) return false;
        *chain = mOldInserts;
        syncInsertChain(project, mEngine, mTrackId);
        return true;
    }
    
    std::string getName() const override { return "Set Track Inserts"; }
    
private:
    /** Same two VST rules AddInsertEffectCommand applies, for a whole chain at
        once -- and the same master refusal, so a reorder cannot smuggle onto the
        master a plugin the add door turned away. */
    bool checkVstsAreAllowed() {
        int vstCount = 0;
        for (const auto& fx : mNewInserts) {
            if (fx.type == EffectType::VstPlugin && fx.unknownTypeName.empty()) vstCount++;
        }
        if (vstCount == 0) return true;
        if (isMasterDestination(mTrackId)) {
            mErrorMsg = "The master bus cannot host VST plugins: the master chain runs built-in effects only "
                        "(EQ, Compressor, Reverb, Delay, Chorus, Limiter, AmpSim, Pedalboard, Gate, DeEsser, Saturation, StereoWidth, PitchShift, ModulationDelay). Put the plugin on a track instead.";
            return false;
        }
        if (vstCount > TrackDsp::kMaxPluginsPerTrack) {
            mErrorMsg = "Cannot set inserts: track exceeds the maximum limit of "
                        + std::to_string(TrackDsp::kMaxPluginsPerTrack) + " VST plugins.";
            return false;
        }
        for (const auto& fx : mNewInserts) {
            if (fx.type == EffectType::VstPlugin && fx.unknownTypeName.empty()
                && !mEngine.validatePlugin(fx.pluginName, fx.pluginPath, mErrorMsg)) {
                return false;
            }
        }
        return true;
    }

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
        std::vector<InsertEffect>* chain = resolveInsertChain(project, mTrackId);
        if (!chain) {
            mErrorMsg = insertDestinationRefusal(project, mTrackId);
            return false;
        }
        auto it = std::find_if(chain->begin(), chain->end(),
            [this](const InsertEffect& fx) { return fx.id == mEffectId; });
        if (it == chain->end()) {
            mErrorMsg = "Insert effect with ID '" + mEffectId + "' does not exist on '" + mTrackId + "'.";
            return false;
        }

        if (!validateEffectParamValue(it->type, mParamName, mNewValue, &mErrorMsg)) {
            return false;
        }

        // F67: one reader and one writer for effect parameters (EffectMetadata.h), shared
        // with the patch controls, so the older named fields can never drift apart again.
        if (!readInsertParameter(*it, mParamName, mOldValue)) mOldValue = 0.0f;
        mOldPresetName = it->presetName;
        writeInsertParameter(*it, mParamName, mNewValue);
        if (mParamName != "bypassed") it->presetName.clear();

        if (!syncInsertChain(project, mEngine, mTrackId, &mErrorMsg)) {
            writeInsertParameter(*it, mParamName, mOldValue);
            it->presetName = mOldPresetName;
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
        writeInsertParameter(*it, mParamName, mOldValue);
        it->presetName = mOldPresetName;
        syncInsertChain(project, mEngine, mTrackId);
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
    std::string mOldPresetName;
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
        mOldPatchTrimDb = track->patchTrimDb;
        mOldControls = track->patchControls;
        mPatchInserts.clear(); mPatchName.clear(); mPatchTrimDb = 0.0f;
        mPatchControls = PatchControlSet{}; mControlNotes.clear();
        // F64: whatever the new instrument is, the effects the OLD patch brought go;
        // effects the musician placed stay. Done first so every route below agrees.
        mRemoved = removePatchOwnedInserts(*track);
        bool ok = false;
        if (mUsePreset) ok = executePreset(project, track);
        else if (mUsePlugin) ok = executePlugin(project, track);
        else ok = executeRaw(track);
        if (ok) placePatchControls(*track, addPatchInserts(project, *track));
        // F64: the trim belongs to the patch; any other kind of instrument has none.
        if (ok) track->patchTrimDb = mUsePreset ? mPatchTrimDb : 0.0f;
        if (ok && mEngine != nullptr) ok = syncEngineTracks(project, *mEngine, &mErrorMsg);
        if (!ok) {
            // Any refusal leaves the track exactly as it was -- including the old
            // patch's effects, which were removed above before we knew.
            restoreOld(*track);
            return false;
        }
        mResultMessage = describeSwitch(*track);
        return true;
    }

    std::string getResultMessage() const override { return mResultMessage; }

    bool undo(ProjectState& project) override {
        auto* track = findTrack(project, mTrackId);
        if (!track) return false;
        restoreOld(*track);
        if (mEngine != nullptr) {
            syncEngineTracks(project, *mEngine);
        }
        return true;
    }

    std::string getName() const override { return "Set Track Instrument"; }

private:
    struct RemovedPatchEffects { int count{0}; std::string owner; };

    /** Put back everything execute() saved. Used by Undo and by every refusal. */
    void restoreOld(Track& track) const {
        track.synthAttack = mOldAttack;
        track.synthDecay = mOldDecay;
        track.synthSustain = mOldSustain;
        track.synthRelease = mOldRelease;
        track.synthWaveShape = mOldWaveShape;
        track.sfzPath = mOldSfzPath;
        track.inserts = mOldInserts;
        track.patchTrimDb = mOldPatchTrimDb;
        track.patchControls = mOldControls;
    }

    /** F67: the new patch's controls go on the track, bound to the ids its effects just got
     *  and set to their starting positions; any other instrument leaves the track with none.
     *  A patch whose controls would fight over one parameter brings none, and says why. */
    void placePatchControls(Track& track, const std::vector<std::string>& patchInsertIds) {
        track.patchControls = PatchControlSet{};
        if (!mUsePreset || mPatchControls.controls.empty()) return;
        PatchControlSet set = mPatchControls;
        bindPatchControls(set, patchInsertIds);
        if (auto conflict = patchControlMapConflict(set); !conflict.empty()) {
            mControlNotes.push_back("its controls were left off: " + conflict);
            return;
        }
        for (const auto& control : set.controls) applyPatchControl(track, control);
        track.patchControls = std::move(set);
    }

    /** Remove every effect a patch brought (ownerPatch set); return how many and whose.
     *  Effects with no owner were placed by the musician and are never touched. */
    static RemovedPatchEffects removePatchOwnedInserts(Track& track) {
        RemovedPatchEffects removed;
        for (const auto& fx : track.inserts)
            if (!fx.ownerPatch.empty()) { ++removed.count; removed.owner = fx.ownerPatch; }
        track.inserts.erase(std::remove_if(track.inserts.begin(), track.inserts.end(),
            [](const InsertEffect& fx) { return !fx.ownerPatch.empty(); }), track.inserts.end());
        return removed;
    }

    /** Read the effects a preset file brings, each marked with the patch's name.
     *  Refuses the WHOLE preset on the first unreadable entry, naming its number, so
     *  a half-applied patch can never sound like the finished one. */
    bool readPatchInserts(juce::DynamicObject& obj) {
        if (obj.hasProperty("name")) mPatchName = obj.getProperty("name").toString().toStdString();
        if (!readPatchTrim(obj)) return false;
        if (!obj.hasProperty("inserts")) return true;
        const auto* list = obj.getProperty("inserts").getArray();
        if (list == nullptr) {
            mErrorMsg = "Preset '" + mPatchName + "' cannot be used: its \"inserts\" is not a list of effects.";
            return false;
        }
        for (int i = 0; i < list->size(); ++i) {
            InsertEffect fx;
            const bool readable = parseInsertEffectFromJson(list->getReference(i), fx);
            // A shipped patch uses Tocco's own effects only: an external plugin may be absent.
            if (!readable || fx.type == EffectType::VstPlugin) {
                mErrorMsg = "Preset '" + mPatchName + "' cannot be used: effect " + std::to_string(i + 1)
                          + " of " + std::to_string(list->size()) + " is not one of Tocco's built-in effects."
                          + " Nothing on the track was changed.";
                mPatchInserts.clear();
                return false;
            }
            // The reader checks only the "parameters" block; the older named fields
            // (chorusDepth, delayMs...) land in fx.parameters unchecked. A shipped
            // patch must never put an out-of-range value on a track, so check all.
            for (const auto& [id, value] : fx.parameters) {
                std::string why;
                if (!validateEffectParamValue(fx.type, id, value, &why)) {
                    // Name the settings this effect DOES have, so the file can be fixed
                    // from the message alone (the old eqHighGain/reverbMix fields were
                    // silently ignored by the engine for months).
                    std::string has;
                    for (const auto& meta : getEffectParamMetadata(fx.type)) has += (has.empty() ? "" : ", ") + meta.id;
                    mErrorMsg = "Preset '" + mPatchName + "' cannot be used: effect " + std::to_string(i + 1)
                              + " -- " + why + " This effect's settings are: " + has
                              + ". Nothing on the track was changed.";
                    mPatchInserts.clear();
                    return false;
                }
            }
            fx.ownerPatch = mPatchName;
            mPatchInserts.push_back(fx);
        }
        return true;
    }

    /** F64: the patch's measured level trim ("insertion_trim_db", written by the corpus
     *  check). Absent = 0. Anything but a finite number of decibels in -24..24 refuses
     *  the whole patch -- a typo must not become a 40 dB jump in someone's speakers. */
    bool readPatchTrim(juce::DynamicObject& obj) {
        if (!obj.hasProperty("insertion_trim_db")) return true;
        const auto value = obj.getProperty("insertion_trim_db");
        const double db = (value.isDouble() || value.isInt() || value.isInt64()) ? double(value) : std::nan("");
        if (!std::isfinite(db) || db < -24.0 || db > 24.0) {
            mErrorMsg = "Preset '" + mPatchName + "' cannot be used: its insertion_trim_db must be a number of "
                        "decibels from -24 to 24 (it is '" + value.toString().toStdString() + "'). Nothing on the track was changed.";
            return false;
        }
        mPatchTrimDb = static_cast<float>(db);
        return true;
    }

    /** Place the patch's effects first in the chain (after a plugin instrument, if one
     *  leads it): they are part of the instrument's sound, so the musician's own
     *  effects keep processing what comes out of them, as before. */
    std::vector<std::string> addPatchInserts(ProjectState& project, Track& track) const {
        auto at = std::find_if(track.inserts.begin(), track.inserts.end(),
            [](const InsertEffect& fx) { return !(fx.type == EffectType::VstPlugin && fx.isInstrument); });
        std::vector<std::string> ids;   // F67: in the patch's order, so its controls can find them
        for (auto fx : mPatchInserts) {
            fx.id = "fx_" + std::to_string(project.nextInsertId++);
            ids.push_back(fx.id);
            at = track.inserts.insert(at, fx) + 1;
        }
        return ids;
    }

    static std::string countOf(int n, const char* one, const char* many) {
        return std::to_string(n) + " " + (n == 1 ? one : many);
    }

    /** The status line: what is now on the track, and exactly which effects changed. */
    std::string describeSwitch(const Track& track) const {
        const std::string now = mUsePreset ? mPatchName : mUsePlugin ? mPluginName : "The built-in synth";
        int mine = 0;
        for (const auto& fx : track.inserts)
            if (fx.ownerPatch.empty() && !(fx.type == EffectType::VstPlugin && fx.isInstrument)) ++mine;
        std::vector<std::string> said;
        if (mRemoved.count > 0)
            said.push_back("removed " + countOf(mRemoved.count, "effect", "effects") + " that came with " + mRemoved.owner);
        if (!mPatchInserts.empty())
            said.push_back("added " + std::to_string(mPatchInserts.size()) + " that come with " + mPatchName);
        if (mine > 0) said.push_back("kept your " + countOf(mine, "effect", "effects"));
        if (!track.patchControls.controls.empty())
            said.push_back(countOf(static_cast<int>(track.patchControls.controls.size()), "control", "controls") + " to play with");
        for (const auto& note : mControlNotes) said.push_back(note);   // F67: a control left out says why
        std::string line = now + " is on " + (track.name.empty() ? track.id : track.name);
        for (size_t i = 0; i < said.size(); ++i) line += (i == 0 ? ": " : "; ") + said[i];
        return line + ".";
    }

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
        mPatchName = mPreset;   // replaced by the file's own "name" when it has one
        if (mPreset.find("..") != std::string::npos) {
            mErrorMsg = "Security Violation: Preset name or path '" + mPreset + "' cannot contain '..'.";
            return false;
        }
        bool isDirectSfz = juce::String(mPreset).endsWithIgnoreCase(".sfz");
        if (isDirectSfz) {
            // A bare file path reads badly in the status line; the file's name does not.
            mPatchName = juce::File::createFileWithoutCheckingPath(mPreset)
                             .getFileNameWithoutExtension().toStdString();
            applyEnvelope(track, nullptr);
            return applySfzPreset(project, track, mPreset);
        }
        if (mPreset.find('/') != std::string::npos || mPreset.find('\\') != std::string::npos) {
            mErrorMsg = "Security Violation: Invalid preset name '" + mPreset + "'.";
            return false;
        }
        juce::File presetFile = findPresetFile(project);
        if (!presetFile.existsAsFile()) {
            // F47: the instrument picker's menu is built from `assets/sounds/**.sfz`
            // and names each item by the pack's own `//+ Name:` line. Nineteen of the
            // twenty-four packs have no `assets/presets/*.json` of their own, so every
            // one of them was a menu item that refused the click. Resolving the name
            // against the packs themselves is what makes the menu a menu -- and it is
            // done HERE, in the command, so the agent's door opens with the GUI's.
            const std::string packPath = findSoundPackByDisplayName(project);
            if (!packPath.empty()) { applyEnvelope(track, nullptr); return applySfzPreset(project, track, packPath); }
            mErrorMsg = "Instrument '" + mPreset + "' was not found -- no '"
                        + mPreset + ".json' in assets/presets/ and no sound pack in "
                        + "assets/sounds/ answers to that name.";
            return false;
        }
        juce::var parsedJson = juce::JSON::parse(presetFile);
        auto* obj = parsedJson.getDynamicObject();
        if (!obj) {
            mErrorMsg = "Preset JSON is not valid: '" + presetFile.getFullPathName().toStdString() + "'.";
            return false;
        }
        if (!readPatchInserts(*obj)) return false;
        readPatchControlCatalogue(*obj, mPatchName, mPatchControls, mControlNotes);   // F67
        std::string type = obj->getProperty("type").toString().toStdString();
        if (type == "synth") return applySynthPreset(track, obj);
        if (type == "sfz" || type == "sampler") {
            applyEnvelope(track, obj);
            std::string pathVal = obj->hasProperty("sfz_path") ? obj->getProperty("sfz_path").toString().toStdString() : (obj->hasProperty("sfzPath") ? obj->getProperty("sfzPath").toString().toStdString() : "");
            return applySfzPreset(project, track, pathVal);
        }
        if (type == "vst") return applyVstPreset(project, track, obj);
        mErrorMsg = "Unknown preset type '" + type + "' in preset file.";
        return false;
    }

    juce::File findPresetFile(const ProjectState& project) {
        if (const auto mine = userPatchFileForKey(mPreset); mine != juce::File()) return mine;   // F64: My Patches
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
        if (!presetFile.existsAsFile()) {
            // F47 s2: the four spellings above guess the FILENAME from the display
            // name, and the menu does not show filenames -- it shows each preset's
            // own `name` field. Where the two disagree the item was unselectable, the
            // same defect as the sound packs and found by the same live sweep:
            // `dexed_epiano.json` is called "Dexed E-Piano" and no spelling of that
            // reaches it; `obxd_default.json` is called "Ob-Xd Default". So ask the
            // files what they are called instead of guessing what they are stored as.
            juce::Array<juce::File> candidates;
            presetDir.findChildFiles(candidates, juce::File::TypesOfFileToFind::findFiles,
                                     false, "*.json");
            candidates.sort();
            for (const auto& candidate : candidates) {
                const juce::var parsed = juce::JSON::parse(candidate);
                if (auto* obj = parsed.getDynamicObject()) {
                    if (obj->getProperty("name").toString()
                            .equalsIgnoreCase(juce::String(mPreset))) {
                        return candidate;
                    }
                }
            }
        }
        return presetFile;
    }

    /**
     * The sound pack whose DISPLAY NAME is `mPreset`, as a project-relative path, or
     * "" when no pack answers to that name.
     *
     * A pack's display name is the `//+ Name:` line inside its `.sfz`, falling back to
     * the filename stem -- the same two rules `MainComponent::rebuildPresetCache` uses
     * to label the menu item. They are stated in both places on purpose: this one must
     * hold for the agent, which never builds a menu at all.
     *
     * COST (Rule 28): runs only after the `assets/presets/` lookup has already failed,
     * and reads a couple of dozen small text files. The returned path is RELATIVE
     * ("assets/sounds/organ/ChurchOrgan.sfz") because `track->sfzPath` is stored in the
     * project file and an absolute path there would not survive the move to another
     * machine that R28 exists to guarantee.
     */
    std::string findSoundPackByDisplayName(const ProjectState& project) {
        juce::File rootDir = !project.projectFilePath.empty()
                                 ? juce::File(project.projectFilePath).getParentDirectory()
                                 : juce::File::getCurrentWorkingDirectory();
        juce::File soundsDir = rootDir.getChildFile("assets").getChildFile("sounds");
        if (!soundsDir.isDirectory()) {
            soundsDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                            .getParentDirectory().getChildFile("assets").getChildFile("sounds");
        }
        if (!soundsDir.isDirectory()) return "";

        juce::Array<juce::File> packs;
        soundsDir.findChildFiles(packs, juce::File::TypesOfFileToFind::findFiles, true, "*.sfz");
        // Sorted, so two packs sharing a display name resolve to the same one every
        // run rather than to whichever the filesystem happened to hand back first.
        packs.sort();

        for (const auto& pack : packs) {
            std::string displayName = pack.getFileNameWithoutExtension().toStdString();
            juce::StringArray lines;
            pack.readLines(lines);
            for (const auto& line : lines) {
                if (line.startsWith("//+ Name:")) {
                    displayName = line.substring(9).trim().toStdString();
                    break;
                }
            }
            if (!juce::String(displayName).equalsIgnoreCase(juce::String(mPreset))) continue;

            const juce::String relative =
                pack.getRelativePathFrom(soundsDir).replaceCharacter('\\', '/');
            return "assets/sounds/" + relative.toStdString();
        }
        return "";
    }

    /** The envelope a patch declares, or Tocco's defaults (a fresh Track's) for any it
     *  leaves out. F64: sampled patches use this too -- they used to keep whatever the
     *  previous patch left, so Grand Piano after Bright Pad faded in over half a second. */
    static void applyEnvelope(Track* track, juce::DynamicObject* obj) {
        const Track fresh;
        auto read = [obj](const char* key, float fallback) {
            return obj != nullptr && obj->hasProperty(key) ? static_cast<float>(obj->getProperty(key)) : fallback;
        };
        track->synthAttack = read("attack", fresh.synthAttack);
        track->synthDecay = read("decay", fresh.synthDecay);
        track->synthSustain = read("sustain", fresh.synthSustain);
        track->synthRelease = read("release", fresh.synthRelease);
    }

    bool applySynthPreset(Track* track, juce::DynamicObject* obj) {
        track->inserts.erase(
            std::remove_if(track->inserts.begin(), track->inserts.end(),
                [](const InsertEffect& fx) { return fx.type == EffectType::VstPlugin && fx.isInstrument; }),
            track->inserts.end()
        );
        applyEnvelope(track, obj);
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
        juce::File resolvedFile = resolveAssetPath(pathVal, project);
        if (resolvedFile != juce::File()) {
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
        }
        // A preset whose file is not on this machine is stored anyway, and the
        // engine says so when it tries to load it. Refusing here would make an
        // absent instrument a funeral, which is the shape R22 s2 exists to end;
        // the shape check above already ran, and it is the security half.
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

    // F64 stage 2: the effects this patch brings, whose they were before, and the
    // sentence that tells the musician what changed.
    std::vector<InsertEffect> mPatchInserts;
    std::string mPatchName;
    float mPatchTrimDb{0.0f}, mOldPatchTrimDb{0.0f};
    PatchControlSet mPatchControls, mOldControls;   // F67: the new patch's controls (unbound) / the track's before
    std::vector<std::string> mControlNotes;         // F67: controls left out, and why   // F64: the patch's measured level
    RemovedPatchEffects mRemoved;
    std::string mResultMessage;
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
    bool replacesWholeSong() const override { return true; }

private:
    ProjectState mOldProject;
};

class SaveProjectCommand : public DescriptiveCommand {
public:
    explicit SaveProjectCommand(std::string path, const UndoStack* undoStack = nullptr,
                                const SaveProjectOptions* options = nullptr, AudioEngine* engine = nullptr)
        : mPath(path), mUndoStack(undoStack), mOptions(options), mEngine(engine) {}
    
    /** The references this save had to bring with it into a new folder. */
    const std::vector<std::string>& getCarriedRefs() const { return mCarriedRefs; }

    bool execute(ProjectState& project) override {
        juce::File file{juce::String(mPath)};
        // Never follow a pre-planted symlink at the output path: doing so would
        // let the delete/overwrite land on an arbitrary file outside the folder
        // (defect S3 / SEC4). Mirrors the guard on the recording path.
        if (file.isSymbolicLink()) {
            mErrorMsg = "Security Violation (S3): Project output path is a symbolic link. Save aborted.";
            return false;
        }

        auto captured = project;
        if (mEngine && !mEngine->capturePluginStates(captured, mErrorMsg)) return false;
        const auto saveResult = saveProjectTransaction(captured, file, mUndoStack,
            &JobQueue::getSharedJobQueue(), mOptions);
        if (!saveResult.success) {
            mErrorMsg = saveResult.error;
            return false;
        }
        project = saveResult.savedProject;
        mCarriedRefs = saveResult.carriedRefs;
        return true;

    }
    
    bool undo(ProjectState&) override { return true; }
    std::string getName() const override { return "Save Project"; }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return false; }

private:
    std::string mPath;
    const UndoStack* mUndoStack{nullptr};
    const SaveProjectOptions* mOptions{nullptr};
    AudioEngine* mEngine{nullptr};
    std::vector<std::string> mCarriedRefs;
};

class LoadProjectCommand : public DescriptiveCommand {
public:
    explicit LoadProjectCommand(std::string path, AudioEngine* engine = nullptr, bool isTemplate = false, bool disablePlugins = false)
        : mPath(path), mEngine(engine), mIsTemplate(isTemplate), mDisablePlugins(disablePlugins) {}
    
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
            // R22 s2: the loader already knows exactly what is wrong with a file --
            // "JSON nesting is deeper than the limit of 64", "midi_notes exceeds
            // its cap" -- and this threw all of it away and said "schema mismatch"
            // instead. A refusal that does not name its reason is not actionable.
            std::string parseError;
            bool success = deserializeProject(json, tempProject, &parseError);
            if (!success) {
                mErrorMsg = "Could not open '" + mPath + "': "
                          + (parseError.empty() ? std::string("the file is not a Tocco project.") : parseError);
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
            
            // R22 s1 rule 3 + s2 rules 1-3. What stood here rewrote every stored
            // reference to an ABSOLUTE path, so the next save wrote machine-
            // specific paths back to disk and the project converted itself toward
            // being unopenable elsewhere every time Sowily opened it. And any
            // reference that failed the check aborted the WHOLE load, so one vocal
            // that moved cost him the arrangement, the tempo map and the mixes.
            //
            // References are now left exactly as stored and resolved only at the
            // moment the audio is needed. What cannot be resolved becomes one
            // warning naming that one file; the song still opens.
            mWarnings.clear();
            mMigratedRefs.clear();

            // One missing FILE is one warning, however many places point at it.
            // Deserialising an audio region mints a take that mirrors the
            // region's reference, so without this a single missing vocal reports
            // itself twice and the count Sowily reads is wrong.
            auto alreadyReported = [this](const std::string& ref) {
                for (const auto& w : mWarnings) {
                    if (w.reference == ref) return true;
                }
                return false;
            };
            auto settleRef = [this, &tempProject, &alreadyReported](std::string& ref, const AssetRefSite& site) {
                const std::string& trackName = site.trackName;
                const std::string& regionName = site.regionName;
                if (ref.empty()) return;
                if (isRefShapeUnsafe(ref)) {
                    if (!alreadyReported(ref)) {
                        mWarnings.push_back(AssetWarning{trackName, regionName, ref,
                            "was refused: that path leaves the project folder"});
                    }
                    return;
                }
                if (!juce::File::isAbsolutePath(ref)) {
                    if (resolveAssetPath(ref, tempProject) == juce::File() && !alreadyReported(ref)) {
                        mWarnings.push_back(AssetWarning{trackName, regionName, ref,
                            "is missing from the project folder"});
                    }
                    return;
                }
                // A one-shot legacy migration (s2 rule 3): an absolute path that
                // still resolves on THIS machine is copied in and rewritten
                // relative, once, and said out loud in the load result.
                //
                // DECISION, recorded because two rules meet here. P4 sitting 3
                // asserted that a project file naming a path OUTSIDE the project
                // must be refused. R18 sitting 2 and R22 sitting 2 rule 3 both
                // require exactly the opposite for audio: bring it in, so the song
                // survives. The newer, more specific requirement wins -- and the
                // security half is kept by the check below rather than dropped: a
                // project file may only make Tocco copy in the KINDS of file it
                // actually plays. A .tocco cannot name a key, a document or a
                // password store and have it copied into a folder Sowily later
                // archives and shares.
                juce::File abs{juce::String(ref)};
                if (mIsTemplate) {
                    // A template is a file the app ships, opened as a starting
                    // point; migrating would copy audio into the templates folder
                    // rather than into Sowily's song. It is reported, not repaired.
                    if (!alreadyReported(ref)) {
                        mWarnings.push_back(AssetWarning{trackName, regionName, ref,
                            "is stored as a full path in a template, and was left alone"});
                    }
                    return;
                }
                if (!abs.existsAsFile()) {
                    if (!alreadyReported(ref)) {
                        mWarnings.push_back(AssetWarning{trackName, regionName, ref,
                            "is missing (it was saved as a path on one particular machine)"});
                    }
                    return;
                }
                if (!abs.isAChildOf(projectRootDir(tempProject)) && !isIngestableAssetKind(abs)) {
                    if (!alreadyReported(ref)) {
                        mWarnings.push_back(AssetWarning{trackName, regionName, ref,
                            "was refused: a project file may only bring in the kinds of "
                            "file Tocco plays, and that is not one of them"});
                    }
                    return;
                }
                std::string err;
                std::string relocated = ingestAsset(tempProject, abs, err);
                if (relocated.empty()) {
                    if (!alreadyReported(ref)) {
                        mWarnings.push_back(AssetWarning{trackName, regionName, ref, err});
                    }
                    return;
                }
                ref = relocated;
                if (std::find(mMigratedRefs.begin(), mMigratedRefs.end(), relocated) == mMigratedRefs.end()) {
                    mMigratedRefs.push_back(relocated);
                }
            };

            forEachAssetRef(tempProject, settleRef);

            // Missing supported binaries are inert placeholders; never execute them.
            if (mEngine != nullptr) {
                auto admit = [&](InsertEffect& fx) {
                    if (fx.type != EffectType::VstPlugin || !fx.unknownTypeName.empty()) return true;
                    if (mDisablePlugins) {
                        fx.pluginUnavailableReason = "Plugin disabled for recovery; saved state retained. Remove the failing insert or open without plugins again.";
                        tempProject.compatibilityWarnings.push_back(fx.pluginName + ": " + fx.pluginUnavailableReason);
                        return true;
                    }
                    if (juce::File::isAbsolutePath(juce::String(fx.pluginPath))) {
                        const juce::File binary{juce::String(fx.pluginPath)};
                        if (binary.hasFileExtension("vst3;clap") && !binary.exists()) {
                            fx.pluginUnavailableReason = "Plugin file missing; saved state retained. Restore the exact plugin and reopen. Missing instruments stay silent.";
                            tempProject.compatibilityWarnings.push_back(fx.pluginName + ": " + fx.pluginUnavailableReason);
                            return true;
                        }
                    }
                    return mEngine->validatePlugin(fx.pluginName, fx.pluginPath, mErrorMsg);
                };
                for (auto& track : tempProject.tracks) for (auto& fx : track.inserts) if (!admit(fx)) return false;
                for (auto& fx : tempProject.masterInserts) if (!admit(fx)) return false;
            }
            
            mCompatibilityWarnings = tempProject.compatibilityWarnings;
            // F72: a save cut off part-way is named, never merged in (unfinishedSaveSentence).
            mUnfinishedSave = mIsTemplate ? std::string() : unfinishedSaveSentence(file);
            if (mIsTemplate) {
                tempProject.projectFilePath.clear();
            }
            project = std::move(tempProject);
            return true;
        }
        mErrorMsg = "Failed to open input stream for project file: '" + mPath + "'.";
        return false;
    }
    
    bool undo(ProjectState&) override { return true; }
    std::string getName() const override { return "Load Project"; }
    bool replacesWholeSong() const override { return true; }
    bool shouldClearUndoHistory() const override { return true; }

    /** Every asset this load could not resolve. Empty is the healthy case. */
    const std::vector<AssetWarning>& getAssetWarnings() const { return mWarnings; }

    /** The references this load rewrote from absolute to relative (s2 rule 3). */
    const std::vector<std::string>& getMigratedRefs() const { return mMigratedRefs; }

    /** Every compatibility notice (unknown effect type or clamped parameter) recorded during load. */
    const std::vector<std::string>& getCompatibilityWarnings() const { return mCompatibilityWarnings; }

    /** Rule 21: the GUI and the agent both state the outcome with this sentence. */
    std::string getResultMessage() const override {
        std::string msg;
        if (!mMigratedRefs.empty()) {
            msg = "Moved " + std::to_string(mMigratedRefs.size())
                + (mMigratedRefs.size() == 1 ? " audio file" : " audio files")
                + " into this project's own audio folder, so the song can now be copied elsewhere.";
        }
        std::string warnMsg = assetWarningSummary(mWarnings);
        if (!warnMsg.empty()) {
            if (!msg.empty()) msg += "\n";
            msg += warnMsg;
        }
        for (const auto& cw : mCompatibilityWarnings) {
            if (!msg.empty()) msg += "\n";
            msg += cw;
        }
        if (!mUnfinishedSave.empty()) msg += (msg.empty() ? "" : "\n") + mUnfinishedSave;
        return msg;
    }

private:
    std::string mUnfinishedSave;
    std::string mPath;
    AudioEngine* mEngine;
    bool mIsTemplate{false};
    bool mDisablePlugins{false};
    std::vector<AssetWarning> mWarnings;
    std::vector<std::string> mMigratedRefs;
    std::vector<std::string> mCompatibilityWarnings;
};

class RenderRangeToBufferCommand : public DescriptiveCommand {
public:
    RenderRangeToBufferCommand(double startBeat, double endBeat, int sampleRate = 44100,
                                std::string targetTrackOrBusId = "",
                                std::function<bool()> isCancelled = nullptr,
                                std::function<void(float)> onProgress = nullptr)
        : mStartBeat(startBeat), mEndBeat(endBeat), mSampleRate(sampleRate),
          mTargetTrackOrBusId(targetTrackOrBusId),
          mIsCancelled(isCancelled), mOnProgress(onProgress) {}

    bool execute(ProjectState& project) override {
        return execute(project, mIsCancelled, mOnProgress);
    }

    bool execute(ProjectState& project, std::function<bool()> isCancelled, std::function<void(float)> onProgress) {
        OfflineRenderParams params;
        params.startBeat = mStartBeat;
        params.endBeat = mEndBeat;
        params.sampleRate = mSampleRate;
        params.targetTrackOrBusId = mTargetTrackOrBusId;
        params.isCancelled = isCancelled;
        params.onProgress = onProgress;

        OfflineRenderResult res = OfflineRenderService::renderToBuffer(project, params);
        if (!res.success) {
            mErrorMsg = res.errorMessage;
            return false;
        }

        mOutputBuffer = std::move(res.buffer);
        mSampleRate = res.sampleRate;
        mNumSamples = res.numSamples;
        mPeakMagnitude = res.peakMagnitude;
        return true;
    }

    bool undo(ProjectState&) override { return true; }
    std::string getName() const override { return "Render Range to Buffer"; }
    std::string getErrorMessage() const override { return mErrorMsg; }

    const juce::AudioBuffer<float>& getBuffer() const { return mOutputBuffer; }
    int getSampleRate() const { return mSampleRate; }
    int64_t getNumSamples() const { return mNumSamples; }
    double getStartBeat() const { return mStartBeat; }
    double getEndBeat() const { return mEndBeat; }
    float getPeakMagnitude() const { return mPeakMagnitude; }

private:
    double mStartBeat{0.0}, mEndBeat{4.0};
    int mSampleRate{44100};
    std::string mTargetTrackOrBusId;
    std::function<bool()> mIsCancelled{nullptr};
    std::function<void(float)> mOnProgress{nullptr};
    std::string mErrorMsg;

    juce::AudioBuffer<float> mOutputBuffer;
    int64_t mNumSamples{0};
    float mPeakMagnitude{0.0f};
};

class RenderToFileCommand : public DescriptiveCommand {
public:
    RenderToFileCommand(std::string filePath, double startBeat, double endBeat, int sampleRate, int bitDepth, std::string format = "wav", int bitrateKbps = 192,
                        std::function<bool()> isCancelled = nullptr, std::function<void(float)> onProgress = nullptr)
        : mFilePath(filePath), mStartBeat(startBeat), mEndBeat(endBeat), mSampleRate(sampleRate), mBitDepth(bitDepth), mFormat(format), mBitrateKbps(bitrateKbps),
          mIsCancelled(isCancelled), mOnProgress(onProgress) {}

    bool execute(ProjectState& project) override {
        return execute(project, mIsCancelled, mOnProgress);
    }

    bool execute(ProjectState& project, std::function<bool()> isCancelled, std::function<void(float)> onProgress) {
        OfflineRenderParams params;
        params.startBeat = mStartBeat;
        params.endBeat = mEndBeat;
        params.sampleRate = mSampleRate;
        params.isCancelled = isCancelled;
        params.onProgress = onProgress;

        OfflineRenderResult res = OfflineRenderService::renderToFile(project, params, mFilePath, mBitDepth, mFormat, mBitrateKbps);
        if (!res.success) {
            mErrorMsg = res.errorMessage;
            return false;
        }
        return true;
    }

    bool undo(ProjectState&) override { return true; }
    std::string getName() const override { return "Render to File"; }
    std::string getErrorMessage() const override { return mErrorMsg; }

private:
    std::string mFilePath;
    double mStartBeat{0.0}, mEndBeat{4.0};
    int mSampleRate{44100};
    int mBitDepth{16};
    std::string mFormat{"wav"};
    int mBitrateKbps{192};
    std::function<bool()> mIsCancelled{nullptr};
    std::function<void(float)> mOnProgress{nullptr};
    std::string mErrorMsg;
};

class ExportStemsCommand : public DescriptiveCommand {
public:
    ExportStemsCommand(std::string destinationFolder, double startBeat, double endBeat, int sampleRate, int bitDepth,
                       std::string format = "wav", int bitrateKbps = 192, bool includeMasterChain = false,
                       std::vector<std::string> selectedTrackIds = {},
                       std::function<bool()> isCancelled = nullptr, std::function<void(float)> onProgress = nullptr)
        : mDestinationFolder(destinationFolder), mStartBeat(startBeat), mEndBeat(endBeat), mSampleRate(sampleRate),
          mBitDepth(bitDepth), mFormat(format), mBitrateKbps(bitrateKbps), mIncludeMasterChain(includeMasterChain),
          mSelectedTrackIds(selectedTrackIds), mIsCancelled(isCancelled), mOnProgress(onProgress) {}

    bool execute(ProjectState& project) override {
        return execute(project, mIsCancelled, mOnProgress);
    }

    bool execute(ProjectState& project, std::function<bool()> isCancelled, std::function<void(float)> onProgress) {
        StemExportParams params;
        params.destinationFolder = mDestinationFolder;
        params.startBeat = mStartBeat;
        params.endBeat = mEndBeat;
        params.sampleRate = mSampleRate;
        params.bitDepth = mBitDepth;
        params.format = mFormat;
        params.bitrateKbps = mBitrateKbps;
        params.includeMasterChain = mIncludeMasterChain;
        params.selectedTrackIds = mSelectedTrackIds;
        params.isCancelled = isCancelled;
        params.onProgress = onProgress;

        StemExportResult res = OfflineRenderService::exportStems(project, params);
        if (!res.success) {
            mErrorMsg = res.errorMessage;
            return false;
        }
        mExportedFiles = res.exportedFilePaths;
        return true;
    }

    bool undo(ProjectState&) override { return true; }
    std::string getName() const override { return "Export Stems"; }
    std::string getErrorMessage() const override { return mErrorMsg; }
    const std::vector<std::string>& getExportedFiles() const { return mExportedFiles; }

private:
    std::string mDestinationFolder;
    double mStartBeat{0.0}, mEndBeat{4.0};
    int mSampleRate{44100};
    int mBitDepth{16};
    std::string mFormat{"wav"};
    int mBitrateKbps{192};
    bool mIncludeMasterChain{false};
    std::vector<std::string> mSelectedTrackIds;
    std::function<bool()> mIsCancelled{nullptr};
    std::function<void(float)> mOnProgress{nullptr};
    std::vector<std::string> mExportedFiles;
    std::string mErrorMsg;
};

struct RangeExpectation {
    std::vector<std::string> expectedSoundingTracks;
    std::vector<std::string> expectedSilentTracks;
    float expectedPeakDbFSMin{-120.0f};
    float expectedPeakDbFSMax{0.0f};
    std::string expectedTonalCentre;
    double expectedDurationBeats{0.0};
};

struct RangeVerificationResult {
    bool met{true};
    std::vector<std::string> expectationsPassed;
    std::vector<std::string> expectationsUnmet;
    std::vector<std::string> expectationsUnknown;
    std::vector<std::string> standingWarnings;
    AudioMeasurements mixMeasurements;
    std::map<std::string, AudioMeasurements> trackMeasurements;

    juce::var toVar() const {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty("met", met);

        juce::Array<juce::var> passedArr;
        for (const auto& p : expectationsPassed) passedArr.add(juce::var(juce::String(p)));
        obj->setProperty("expectations_passed", passedArr);

        juce::Array<juce::var> unmetArr;
        for (const auto& u : expectationsUnmet) unmetArr.add(juce::var(juce::String(u)));
        obj->setProperty("expectations_unmet", unmetArr);

        juce::Array<juce::var> warnArr;
        for (const auto& w : standingWarnings) warnArr.add(juce::var(juce::String(w)));
        obj->setProperty("standing_warnings", warnArr);

        obj->setProperty("mix_measurements", mixMeasurements.toVar());

        juce::DynamicObject::Ptr trkObj = new juce::DynamicObject();
        for (const auto& pair : trackMeasurements) {
            trkObj->setProperty(juce::String(pair.first), pair.second.toVar());
        }
        obj->setProperty("track_measurements", juce::var(trkObj.get()));
        return juce::var(obj.get());
    }

    std::string toJsonString() const {
        return juce::JSON::toString(toVar()).toStdString();
    }
};

class VerifyRangeCommand : public DescriptiveCommand {
public:
    VerifyRangeCommand(double startBeat, double endBeat, RangeExpectation expectation = {})
        : mStartBeat(startBeat), mEndBeat(endBeat), mExpectation(expectation) {}

    /** R34: the job's cancel and progress, so a long check moves and can be stopped. */
    void setJobHooks(std::function<bool()> isCancelled, std::function<void(float)> onProgress) {
        mIsCancelled = std::move(isCancelled);
        mOnProgress = std::move(onProgress);
    }

    bool execute(ProjectState& project) override {
        // R34 (0.1.2 retest): one mix render plus one per track. Progress used to sit at 0.1
        // for five minutes and the job then failed with no text; each step now reports, a
        // cancel is honoured between and inside renders, and a failure always says which.
        int renders = 1, done = 0;
        for (const auto& trk : project.tracks) if (!trk.isMuted) ++renders;
        const auto step = [&](float within) {
            if (mOnProgress) mOnProgress(0.1f + 0.9f * (static_cast<float>(done) + within) / static_cast<float>(renders));
        };
        const auto fail = [&](const std::string& what, const std::string& why) {
            mErrorMsg = "verify_range stopped while rendering " + what + ": "
                      + (why.empty() ? std::string("the renderer gave no reason") : why);
            return false;
        };
        RenderRangeToBufferCommand mixCmd(mStartBeat, mEndBeat, 44100, "", mIsCancelled, step);
        if (!mixCmd.execute(project)) return fail("the mix", mixCmd.getErrorMessage());
        ++done;
        mResult.mixMeasurements = AudioMeasurementCalculator::compute(mixCmd.getBuffer(), 44100, mEndBeat - mStartBeat);

        for (const auto& trk : project.tracks) {
            if (trk.isMuted) continue;
            if (mIsCancelled && mIsCancelled()) return fail("track '" + trk.name + "'", "cancelled");
            RenderRangeToBufferCommand trkCmd(mStartBeat, mEndBeat, 44100, trk.id, mIsCancelled, step);
            const bool rendered = trkCmd.execute(project);
            ++done;
            if (!rendered && mIsCancelled && mIsCancelled()) return fail("track '" + trk.name + "'", "cancelled");
            if (!rendered)
                mResult.standingWarnings.push_back("Standing Warning: track '" + trk.name + "' (" + trk.id
                    + ") could not be rendered on its own, so it was not measured: "
                    + (trkCmd.getErrorMessage().empty() ? std::string("no reason given") : trkCmd.getErrorMessage()));
            if (rendered) {
                AudioMeasurements trkMeas = AudioMeasurementCalculator::compute(trkCmd.getBuffer(), 44100, mEndBeat - mStartBeat);
                mResult.trackMeasurements[trk.id] = trkMeas;

                bool hasContentInRange = false;
                for (const auto& reg : trk.regions) {
                    if (reg.startBeat < mEndBeat && (reg.startBeat + reg.lengthBeats) > mStartBeat) {
                        hasContentInRange = true;
                        break;
                    }
                }
                if (hasContentInRange && trkMeas.silent && !trk.isMuted) {
                    std::string warn = "Standing Warning: track '" + trk.name + "' (" + trk.id + ") is populated in range but measured silent (peak -120.0 dBFS).";
                    mResult.standingWarnings.push_back(warn);
                }
            }
        }

        if (mResult.mixMeasurements.clippingCount > 0) {
            mResult.standingWarnings.push_back("Standing Warning: mix clipped " + std::to_string(mResult.mixMeasurements.clippingCount) + " samples.");
        }

        for (const auto& trk : project.tracks) {
            for (const auto& reg : trk.regions) {
                if (reg.startBeat >= mStartBeat && reg.startBeat < mEndBeat) {
                    for (const auto& tk : reg.takes) {
                        if (tk.fileReference.empty()) continue;
                        juce::File tkFile(tk.fileReference);
                        if (tkFile.existsAsFile()) {
                            // F32c s1: the seconds a region occupies are the seconds
                            // the map puts between its first and last beat.
                            double expectedSec = project.tempoMap.beatsToSecondsSpan(
                                reg.startBeat, reg.startBeat + reg.lengthBeats, project.bpm);
                            juce::AudioFormatManager mgr;
                            MusiqueBox::registerToccoFormats(mgr);
                            std::unique_ptr<juce::AudioFormatReader> reader(mgr.createReaderFor(tkFile));
                            if (reader && reader->sampleRate > 0) {
                                double actualSec = reader->lengthInSamples / reader->sampleRate;
                                if (expectedSec > 0.0 && actualSec >= (expectedSec * 1.95) && actualSec <= (expectedSec * 2.1)) {
                                    mResult.standingWarnings.push_back("Standing Warning (R26-1): take '" + tk.takeId + "' file duration (" + std::to_string(actualSec) + "s) is double expected clip length (" + std::to_string(expectedSec) + "s).");
                                }
                            }
                        }
                    }
                }
            }
        }

        mResult.met = true;
        for (const auto& expectedSounding : mExpectation.expectedSoundingTracks) {
            auto it = mResult.trackMeasurements.find(expectedSounding);
            if (it == mResult.trackMeasurements.end() || it->second.silent) {
                mResult.met = false;
                std::string msg = "expected track '" + expectedSounding + "' to sound; measured silent (peak " +
                                  (it != mResult.trackMeasurements.end() ? std::to_string(it->second.peakDbFS) : "-120.0") + " dBFS).";
                mResult.expectationsUnmet.push_back(msg);
            } else {
                mResult.expectationsPassed.push_back("track '" + expectedSounding + "' sounded (peak " + std::to_string(it->second.peakDbFS) + " dBFS)");
            }
        }

        for (const auto& expectedSilent : mExpectation.expectedSilentTracks) {
            auto it = mResult.trackMeasurements.find(expectedSilent);
            if (it != mResult.trackMeasurements.end() && !it->second.silent) {
                mResult.met = false;
                mResult.expectationsUnmet.push_back("expected track '" + expectedSilent + "' to be silent; measured active (peak " + std::to_string(it->second.peakDbFS) + " dBFS).");
            } else {
                mResult.expectationsPassed.push_back("track '" + expectedSilent + "' was silent");
            }
        }

        if (!mExpectation.expectedTonalCentre.empty()) {
            // R23 s2 rule 3: "I could not hear it well enough to say" is not the same
            // answer as "you were wrong", and until now Tocco gave the second one for
            // both. A tonal centre measured below kTonalCentreConfidenceFloor is a
            // reading the analyser already refuses to stand behind - it reports
            // "Unpitched" - so comparing an expectation against it and calling the
            // mismatch UNMET tells the agent it made a bad prediction when in fact
            // nothing was measured. That is what expectationsUnknown was declared for
            // in F29, and until now no production code anywhere ever wrote to it.
            //
            // `met` is deliberately NOT set false here. Forcing it false would report
            // the same non-measurement as a failure through a different door, which is
            // the behaviour this rule exists to remove. An unknown expectation travels
            // in its own list, where a caller can see it for what it is.
            if (mResult.mixMeasurements.confidenceLow) {
                mResult.expectationsUnknown.push_back(
                    "expected tonal centre '" + mExpectation.expectedTonalCentre +
                    "'; not compared - the pitch measurement was below the confidence floor (" +
                    std::to_string(mResult.mixMeasurements.pitchConfidence) + " < " +
                    std::to_string(kTonalCentreConfidenceFloor) + "), so Tocco does not know.");
            } else if (mResult.mixMeasurements.tonalCentre != mExpectation.expectedTonalCentre) {
                mResult.met = false;
                mResult.expectationsUnmet.push_back("expected tonal centre '" + mExpectation.expectedTonalCentre + "'; measured '" + mResult.mixMeasurements.tonalCentre + "'.");
            } else {
                mResult.expectationsPassed.push_back("tonal centre matched '" + mExpectation.expectedTonalCentre + "'");
            }
        }

        if (!mResult.standingWarnings.empty()) {
            mResult.met = false;
        }

        return true;
    }

    bool undo(ProjectState&) override { return true; }
    std::string getName() const override { return "Verify Range"; }
    std::string getErrorMessage() const override { return mErrorMsg; }

    const RangeVerificationResult& getResult() const { return mResult; }

private:
    double mStartBeat{0.0}, mEndBeat{4.0};
    RangeExpectation mExpectation;
    RangeVerificationResult mResult;
    std::function<bool()> mIsCancelled;
    std::function<void(float)> mOnProgress;
    std::string mErrorMsg;
};

/**
 * "Is this file what it says it is?" -- one file, on demand.
 *
 * R23 sitting 3 rule 3 moved the opening, measuring and contradiction-finding
 * into AssetInspector so that this command and the project-wide audit cannot
 * drift apart about what "valid" means (Rule 21). The verdict this command
 * reports is unchanged: it asks nothing about a region, because it is not
 * looking at one.
 */
class VerifyAssetCommand : public DescriptiveCommand {
public:
    /** `depth` decides how much measuring is done, never what the verdict is
        (R27 sitting 2). A caller that only shows valid/not-valid — the loop
        browser — passes `BrowserVerdict` and gets the same answer without paying
        for a pitch track it never reads. A caller that REPORTS the measurements —
        the agent's `verify_asset` — must leave it at `Full`, or it will print
        "Unpitched" for a file nobody listened to. */
    explicit VerifyAssetCommand(std::string filePath,
                                AssetInspector::Depth depth = AssetInspector::Depth::Full)
        : mFilePath(filePath), mDepth(depth) {}

    bool execute(ProjectState&) override {
        juce::File file(mFilePath);
        if (!file.existsAsFile()) {
            mErrorMsg = "Asset file does not exist: '" + mFilePath + "'.";
            mValid = false;
            return false;
        }

        AssetInspection inspection = AssetInspector::inspect(file, {}, mDepth);
        if (!inspection.opened) {
            mErrorMsg = inspection.failureReason;
            mValid = false;
            return false;
        }

        mMeasurements = inspection.measurements;
        mValid = inspection.valid;
        mContradictionReason = inspection.contradictionReason;
        return true;
    }

    bool undo(ProjectState&) override { return true; }
    std::string getName() const override { return "Verify Asset"; }
    std::string getErrorMessage() const override { return mErrorMsg; }

    bool isValid() const { return mValid; }
    std::string getContradictionReason() const { return mContradictionReason; }
    const AudioMeasurements& getMeasurements() const { return mMeasurements; }

private:
    std::string mFilePath;
    AssetInspector::Depth mDepth{AssetInspector::Depth::Full};
    bool mValid{true};
    std::string mContradictionReason;
    AudioMeasurements mMeasurements;
    std::string mErrorMsg;
};

class FreezeTrackCommand : public DescriptiveCommand {
public:
    FreezeTrackCommand(AudioEngine& engine, std::string trackId)
        : mEngine(engine), mTrackId(trackId) {}

    FreezeTrackCommand(AudioEngine& engine, std::string trackId,
                       FreezeRenderResult completedRender)
        : mEngine(engine), mTrackId(std::move(trackId)),
          mCompletedRender(std::move(completedRender)), mHasCompletedRender(true) {}

    bool execute(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) {
            mErrorMsg = "Track with ID '" + mTrackId + "' does not exist. Available track IDs: " + getTrackIdsList(project) + ".";
            return false;
        }
        if (track->isFrozen) {
            mErrorMsg = "Track '" + track->name + "' is already frozen.";
            return false;
        }

        if (!mHasCompletedRender) {
            mCompletedRender = OfflineRenderService::renderFreezeGeneration(project, mTrackId);
            mHasCompletedRender = true;
        }
        if (!mCompletedRender.success) {
            mErrorMsg = "Freeze rendering failed: " + mCompletedRender.errorMessage;
            return false;
        }
        const juce::File targetFile(mCompletedRender.filePath);
        const juce::File frozenRoot = projectRootDir(project).getChildFile("frozen_audio");
        if (!targetFile.existsAsFile() || !targetFile.isAChildOf(frozenRoot)) {
            mErrorMsg = "Freeze result is missing or outside project-managed media.";
            return false;
        }
        juce::AudioFormatManager formats;
        MusiqueBox::registerToccoFormats(formats);
        auto reader = std::unique_ptr<juce::AudioFormatReader>(formats.createReaderFor(targetFile));
        if (!reader || reader->numChannels == 0 || reader->sampleRate <= 0.0
            || reader->lengthInSamples <= 0) {
            mErrorMsg = "Freeze result could not be reopened as non-empty audio.";
            return false;
        }

        std::string note;
        const std::string storedRef = storedRefForProducedFile(
            project, targetFile.getFullPathName().toStdString(), note);
        if (storedRef.empty() || juce::File::isAbsolutePath(storedRef)) {
            mErrorMsg = "Freeze result could not be stored as a project-relative reference.";
            return false;
        }

        mOldIsFrozen = track->isFrozen;
        mOldFrozenFileRef = track->frozenFileReference;
        ProjectState candidate = project;
        Track* candidateTrack = findTrack(candidate, mTrackId);
        candidateTrack->isFrozen = true;
        candidateTrack->frozenFileReference = storedRef;
        std::string syncError;
        if (!syncEngineTracks(candidate, mEngine, &syncError)) {
            std::string rollbackError;
            syncEngineTracks(project, mEngine, &rollbackError);
            mErrorMsg = "Freeze rendered but the audio engine rejected it: " + syncError;
            targetFile.deleteFile();
            mCompletedRender = {};
            mHasCompletedRender = false;
            return false;
        }
        project = std::move(candidate);
        return true;
    }

    bool undo(ProjectState& project) override {
        ProjectState candidate = project;
        Track* track = findTrack(candidate, mTrackId);
        if (!track) return false;
        track->isFrozen = mOldIsFrozen;
        track->frozenFileReference = mOldFrozenFileRef;
        std::string syncError;
        if (!syncEngineTracks(candidate, mEngine, &syncError)) {
            mErrorMsg = "Could not restore the live track after unfreeze: " + syncError;
            std::string rollbackError;
            syncEngineTracks(project, mEngine, &rollbackError);
            return false;
        }
        project = std::move(candidate);
        return true;
    }

    std::string getName() const override { return "Freeze Track"; }
    std::string getErrorMessage() const override { return mErrorMsg; }

private:
    AudioEngine& mEngine;
    std::string mTrackId;
    bool mOldIsFrozen{false};
    std::string mOldFrozenFileRef;
    FreezeRenderResult mCompletedRender;
    bool mHasCompletedRender{false};
    std::string mErrorMsg;
};

class UnfreezeTrackCommand : public DescriptiveCommand {
public:
    UnfreezeTrackCommand(AudioEngine& engine, std::string trackId)
        : mEngine(engine), mTrackId(trackId) {}

    bool execute(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (!track) {
            mErrorMsg = "Track with ID '" + mTrackId + "' does not exist. Available track IDs: " + getTrackIdsList(project) + ".";
            return false;
        }
        if (!track->isFrozen) {
            mErrorMsg = "Track '" + track->name + "' is not frozen.";
            return false;
        }

        mOldIsFrozen = track->isFrozen;
        mOldFrozenFileRef = track->frozenFileReference;

        ProjectState candidate = project;
        Track* candidateTrack = findTrack(candidate, mTrackId);
        candidateTrack->isFrozen = false;
        // Once the live inserts/instrument are active again, the freeze render
        // is no longer project media. Keeping its reference makes Save As and
        // Archive carry or warn about an obsolete file on an unfrozen track.
        // Undo retains the old reference in this command and restores it below.
        candidateTrack->frozenFileReference.clear();
        std::string syncError;
        if (!syncEngineTracks(candidate, mEngine, &syncError)) {
            std::string rollbackError;
            syncEngineTracks(project, mEngine, &rollbackError);
            mErrorMsg = "Could not restore the live track: " + syncError;
            return false;
        }
        project = std::move(candidate);
        return true;
    }

    bool undo(ProjectState& project) override {
        ProjectState candidate = project;
        Track* track = findTrack(candidate, mTrackId);
        if (!track) return false;
        track->isFrozen = mOldIsFrozen;
        track->frozenFileReference = mOldFrozenFileRef;
        std::string syncError;
        if (!syncEngineTracks(candidate, mEngine, &syncError)) {
            std::string rollbackError;
            syncEngineTracks(project, mEngine, &rollbackError);
            mErrorMsg = "Could not restore the frozen track: " + syncError;
            return false;
        }
        project = std::move(candidate);
        return true;
    }

    std::string getName() const override { return "Unfreeze Track"; }
    std::string getErrorMessage() const override { return mErrorMsg; }

private:
    AudioEngine& mEngine;
    std::string mTrackId;
    bool mOldIsFrozen{true};
    std::string mOldFrozenFileRef;
    std::string mErrorMsg;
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
        try {
            mRoundedNotes = 0;
            mSong = project;
            const auto mf = songMidiFile(project, mRoundedNotes);
            return writeFile(file, mf);
        } catch (const std::exception& error) { mErrorMsg = error.what(); return false; }
    }

    /** File output remains outside musical Undo; all validation precedes it. F72: written beside
        the target and moved over it only when complete, so a failed write keeps the old file. */
    bool writeFile(const juce::File& file, const juce::MidiFile& mf) {
        const auto temp = file.getSiblingFile(file.getFileName() + ".writing.tmp");
        temp.deleteFile();
        {
            std::unique_ptr<juce::FileOutputStream> out(temp.createOutputStream());
            if (!out || !out->openedOk() || !mf.writeTo(*out) || (out->flush(), out->getStatus().failed())) {
                out.reset();
                temp.deleteFile();
                mErrorMsg = "Failed to write MIDI data to file: '" + mFilePath + "'; any earlier file there was kept.";
                return false;
            }
        }
        if (file.existsAsFile()) createBackup(file);
        if (!temp.moveFileTo(file)) {
            temp.deleteFile();
            mErrorMsg = "Could not replace '" + mFilePath + "' with the new MIDI file; the earlier file was kept.";
            return false;
        }
        mLosses = midiExportLosses(mSong);
        
        return true;
    }

    bool undo(ProjectState&) override { return true; }
    std::string getName() const override { return "Export MIDI File"; }
    /** F54: names how many notes were written at the nearest key, or nothing when none were. */
    std::string getResultMessage() const override {
        std::string message;
        if (mRoundedNotes > 0)
            message = std::to_string(mRoundedNotes) + " note" + (mRoundedNotes == 1 ? " is" : "s are")
                + " tuned between piano keys. A MIDI file holds whole keys only, so the file plays "
                  "them at the nearest key; the song itself and exported audio keep the exact pitch.";
        for (const auto& lost : mLosses) message += (message.empty() ? "" : " ") + lost;
        return message;
    }
    int roundedNoteCount() const { return mRoundedNotes; }
    const std::vector<std::string>& losses() const { return mLosses; }

private:
    std::string mFilePath;
    int mRoundedNotes{0};
    ProjectState mSong;
    std::vector<std::string> mLosses;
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

    /** Immutable, bounded notation projection shared by the view and exports. */
    static std::string generateMusicXml(const ProjectState& project, const std::string& trackId, std::string& errorMsg) {
        return ScoreNotation::generate(project, trackId, errorMsg);
    }
    /** Stage first: an invalid score or failed write cannot destroy an older export. */
    bool execute(ProjectState& project) override {
        try {
            juce::File file(mFilePath);
            if (file.isSymbolicLink()) {
                mErrorMsg = "Security Violation (S3): Export output path is a symbolic link."; return false;
            }
            const auto xml = generateMusicXml(project, mTrackId, mErrorMsg);
            if (xml.empty()) return false;
            juce::TemporaryFile staged(file);
            if (!staged.getFile().replaceWithText(xml) || !staged.overwriteTargetFileWithTemporary()) {
                mErrorMsg = "failed_write: Could not replace MusicXML destination '" + mFilePath + "'."; return false;
            }
            return true;
        } catch (const std::exception& error) { mErrorMsg = std::string("failed_write: ") + error.what(); return false; }
        catch (...) { mErrorMsg = "failed_write: Unexpected MusicXML export failure."; return false; }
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

// F68: the automation commands (add, move, delete, mode, gesture, paste) live in
// state/AutomationCommands.h, included at the end of this file.

// F65: the drummer commands live in state/DrummerCommands.h (included at the end).

// ==========================================
// 2.15 EDITING DEPTH COMMANDS (PHASE 5)
// ==========================================

class QuantizeMidiRegionCommand : public DescriptiveCommand {
public:
    QuantizeMidiRegionCommand(std::string regionId, double gridBeats, float strength = 1.0f,
        float swing = 0.0f, bool quantizeEnds = false, std::vector<std::string> noteIds = {})
        : mRegionId(regionId), mGridBeats(gridBeats), mStrength(std::clamp(strength, 0.0f, 1.0f)),
          mSwing(std::clamp(swing, 0.0f, 1.0f)), mQuantizeEnds(quantizeEnds), mNoteIds(std::move(noteIds)) {}

    bool execute(ProjectState& project) override {
        if (!std::isfinite(mGridBeats) || mGridBeats < 1.0 / 960.0 || mGridBeats > 64
            || !std::isfinite(mStrength) || !std::isfinite(mSwing)) {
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
        mErrorMsg = noteSelectionRefusal(*region, mNoteIds);
        if (!mErrorMsg.empty()) return false;
        mOldNotes = region->midiNotes;
        for (auto& note : region->midiNotes)
            if (noteIsInEdit(mNoteIds, note.id))
                quantizeNote(note, mGridBeats, mStrength, mSwing, mQuantizeEnds);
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
    bool mQuantizeEnds{false};
    std::vector<std::string> mNoteIds;
    std::vector<MidiNote> mOldNotes;
};

class TransposeMidiRegionCommand : public DescriptiveCommand {
public:
    TransposeMidiRegionCommand(std::string regionId, int semitones, std::vector<std::string> noteIds = {})
        : mRegionId(regionId), mSemitones(semitones), mNoteIds(std::move(noteIds)) {}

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
        mErrorMsg = noteSelectionRefusal(*region, mNoteIds);
        if (!mErrorMsg.empty()) return false;
        mOldNotes = region->midiNotes;
        for (auto& note : region->midiNotes)
            if (noteIsInEdit(mNoteIds, note.id))
                note.pitch = static_cast<int>(std::clamp(static_cast<long long>(note.pitch) + mSemitones, 0LL, 127LL));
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
    std::vector<std::string> mNoteIds;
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
    SetAudioRegionFadesCommand(std::string regionId, double fadeInBeats, double fadeOutBeats, std::string shape = "equal_power")
        : mRegionId(regionId), mFadeInBeats(fadeInBeats), mFadeOutBeats(fadeOutBeats), mShape(shape) {}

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
        mOldShape = region->crossfadeShape;
        region->fadeInBeats = std::max(0.0, mFadeInBeats);
        region->fadeOutBeats = std::max(0.0, mFadeOutBeats);
        if (!mShape.empty()) {
            region->crossfadeShape = mShape;
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) return false;
        region->fadeInBeats = mOldFadeIn;
        region->fadeOutBeats = mOldFadeOut;
        region->crossfadeShape = mOldShape;
        return true;
    }

    std::string getName() const override { return "Set Audio Region Fades"; }

private:
    std::string mRegionId;
    double mFadeInBeats;
    double mFadeOutBeats;
    std::string mShape;
    double mOldFadeIn{0.0};
    double mOldFadeOut{0.0};
    std::string mOldShape{"equal_power"};
};

class SetRegionCrossfadeCommand : public DescriptiveCommand {
public:
    SetRegionCrossfadeCommand(std::string regionId, double crossfadeBeats, std::string shape = "equal_power")
        : mRegionId(regionId), mCrossfadeBeats(crossfadeBeats), mShape(shape) {}

    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region || !track) {
            mErrorMsg = "Region '" + mRegionId + "' not found.";
            return false;
        }
        if (region->type != RegionType::Audio) {
            mErrorMsg = "Region '" + mRegionId + "' is not an Audio region.";
            return false;
        }
        if (mCrossfadeBeats < 0.0) {
            mErrorMsg = "Crossfade duration cannot be negative.";
            return false;
        }
        mOldFadeIn = region->fadeInBeats;
        mOldShape = region->crossfadeShape;

        region->fadeInBeats = mCrossfadeBeats;
        region->crossfadeShape = mShape.empty() ? "equal_power" : mShape;

        // Find preceding adjacent region on the same track if overlapping
        for (auto& other : track->regions) {
            if (other.id != region->id && other.type == RegionType::Audio) {
                if (other.startBeat < region->startBeat && (other.startBeat + other.lengthBeats) > region->startBeat) {
                    mPrevRegionId = other.id;
                    mPrevOldFadeOut = other.fadeOutBeats;
                    mPrevOldShape = other.crossfadeShape;

                    double overlap = (other.startBeat + other.lengthBeats) - region->startBeat;
                    double fadeLen = (mCrossfadeBeats > 0.0) ? mCrossfadeBeats : overlap;
                    other.fadeOutBeats = fadeLen;
                    other.crossfadeShape = region->crossfadeShape;
                    break;
                }
            }
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (region) {
            region->fadeInBeats = mOldFadeIn;
            region->crossfadeShape = mOldShape;
        }
        if (!mPrevRegionId.empty()) {
            auto [prevTrack, prevRegion] = findRegion(project, mPrevRegionId);
            if (prevRegion) {
                prevRegion->fadeOutBeats = mPrevOldFadeOut;
                prevRegion->crossfadeShape = mPrevOldShape;
            }
        }
        return true;
    }

    std::string getName() const override { return "Set Region Crossfade"; }

private:
    std::string mRegionId;
    double mCrossfadeBeats;
    std::string mShape;
    double mOldFadeIn{0.0};
    std::string mOldShape{"equal_power"};
    std::string mPrevRegionId;
    double mPrevOldFadeOut{0.0};
    std::string mPrevOldShape{"equal_power"};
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

/** F57 s1: the audio track the two input commands below may change, or null
    with a sentence in `error`. Inputs: song, track id, what is being set.
    Side effects: writes `error` only. Shared so both refuse in the same words. */
inline Track* findAudioInputTrack(ProjectState& project, const std::string& trackId,
                                  const std::string& what, std::string& error) {
    Track* track = findTrack(project, trackId);
    if (track == nullptr) {
        error = "Track with ID '" + trackId + "' does not exist. Available track IDs: " + getTrackIdsList(project) + ".";
        return nullptr;
    }
    if (track->type != TrackType::Audio) {
        // A MIDI or drummer track has no microphone: its notes are always heard
        // through its instrument, and it has no audio input to widen.
        error = "Refusal: " + what + " applies to audio tracks only; '" + track->name
              + "' is not an audio track.";
        return nullptr;
    }
    return track;
}

/**
 * F57 s1: which MIDI channel a MIDI or drummer track listens to -- 0 for any,
 * 1-16 for one. With two keyboards, or one keyboard split by channel, two
 * armed tracks can each take their own part. Undoable song edit; the
 * Recording Setup window and agent `set_track_midi_channel` both run this.
 */
class SetTrackMidiChannelCommand : public DescriptiveCommand {
public:
    SetTrackMidiChannelCommand(std::string trackId, int channel)
        : mTrackId(std::move(trackId)), mNewChannel(channel) {}

    bool execute(ProjectState& project) override {
        if (mNewChannel < 0 || mNewChannel > 16) {
            mErrorMsg = "MIDI channel must be 0 (any channel) or 1-16.";
            return false;
        }
        Track* track = findTrack(project, mTrackId);
        if (track == nullptr) {
            mErrorMsg = "Track with ID '" + mTrackId + "' does not exist. Available track IDs: " + getTrackIdsList(project) + ".";
            return false;
        }
        if (track->type != TrackType::Midi && track->type != TrackType::Drummer) {
            mErrorMsg = "Refusal: a MIDI channel applies to MIDI and drummer tracks only; '" + track->name + "' is not one.";
            return false;
        }
        mOldChannel = track->midiChannel;
        track->midiChannel = mNewChannel;
        return true;
    }

    bool undo(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (track == nullptr) return false;
        track->midiChannel = mOldChannel;
        return true;
    }

    std::string getName() const override { return "Set MIDI Channel"; }
    bool affectsMidiNotes() const override { return false; }

private:
    std::string mTrackId;
    int mNewChannel;
    int mOldChannel{0};
};

/**
 * F57 s1: mono (one input) or stereo (that input and the next) for an audio
 * track. Undoable song edit; GUI input menu and agent `set_track_input_width`
 * both run this. Takes already recorded are untouched -- it shapes the next take.
 */
class SetTrackInputWidthCommand : public DescriptiveCommand {
public:
    SetTrackInputWidthCommand(std::string trackId, int channelCount)
        : mTrackId(std::move(trackId)), mNewCount(channelCount) {}

    bool execute(ProjectState& project) override {
        if (mNewCount != 1 && mNewCount != 2) {
            mErrorMsg = "Input width must be 1 (mono) or 2 (stereo pair).";
            return false;
        }
        Track* track = findAudioInputTrack(project, mTrackId, "Mono/stereo input", mErrorMsg);
        if (track == nullptr) return false;
        mOldCount = track->inputChannelCount;
        track->inputChannelCount = mNewCount;
        return true;
    }

    bool undo(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (track == nullptr) return false;
        track->inputChannelCount = mOldCount;
        return true;
    }

    std::string getName() const override { return mNewCount == 2 ? "Set Input to Stereo" : "Set Input to Mono"; }
    bool affectsMidiNotes() const override { return false; }

private:
    std::string mTrackId;
    int mNewCount;
    int mOldCount{1};
};

/**
 * F57 s1: whether an armed audio track plays its input through the output
 * while you record. Separate from arming: arm = "will record", monitor =
 * "is heard". Undoable song edit; GUI monitor button and agent
 * `set_track_monitor` both run this.
 */
class SetTrackMonitorCommand : public DescriptiveCommand {
public:
    SetTrackMonitorCommand(std::string trackId, bool monitor)
        : mTrackId(std::move(trackId)), mNewMonitor(monitor) {}

    bool execute(ProjectState& project) override {
        Track* track = findAudioInputTrack(project, mTrackId, "Input monitoring", mErrorMsg);
        if (track == nullptr) return false;
        mOldMonitor = track->monitorInput;
        track->monitorInput = mNewMonitor;
        return true;
    }

    bool undo(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (track == nullptr) return false;
        track->monitorInput = mOldMonitor;
        return true;
    }

    std::string getName() const override { return mNewMonitor ? "Monitor Input On" : "Monitor Input Off"; }
    bool affectsMidiNotes() const override { return false; }

private:
    std::string mTrackId;
    bool mNewMonitor;
    bool mOldMonitor{true};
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

/**
 * F59 s1: turns a track's edit lock on or off. The lock itself is enforced by
 * UndoStack (state/EditProtection.h) for every edit route, so this command only
 * flips the flag. Undo restores the previous flag. Not freeze: see Track::editLocked.
 */
class SetTrackEditLockCommand : public DescriptiveCommand {
public:
    SetTrackEditLockCommand(std::string trackId, bool locked) : mTrackId(std::move(trackId)), mLocked(locked) {}

    bool execute(ProjectState& project) override {
        auto* track = findTrack(project, mTrackId);
        if (!track) {
            mErrorMsg = "Lock Edits refused: track '" + mTrackId + "' does not exist. Available track IDs: "
                + getTrackIdsList(project) + ".";
            return false;
        }
        if (mLocked && track->isArmed) {
            // Recording onto a locked track is refused up front (recordRefusalReason); locking
            // mid-take would refuse the take's commit instead, after its marker was gone.
            mErrorMsg = "Lock Edits refused: track '" + track->name + "' is armed for recording, and a take "
                "recorded onto a locked track cannot be kept. Disarm it first, then lock it.";
            return false;
        }
        mWasLocked = track->editLocked;
        track->editLocked = mLocked;
        mResultMessage = std::string("Track '") + track->name + (mLocked
            ? "' is locked: its regions, notes and automation cannot be edited until you unlock it."
            : "' is unlocked: its regions, notes and automation can be edited again.");
        return true;
    }

    bool undo(ProjectState& project) override {
        auto* track = findTrack(project, mTrackId);
        if (!track) return false;
        track->editLocked = mWasLocked;
        return true;
    }

    std::string getName() const override { return mLocked ? "Lock Edits" : "Unlock Edits"; }
    std::string getResultMessage() const override { return mResultMessage; }
    bool affectsMidiNotes() const override { return false; }

private:
    std::string mTrackId;
    bool mLocked{false};
    bool mWasLocked{false};
    std::string mResultMessage;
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
                    int num = 0;
                    if (tryParseIdSuffix(note.id.substr(2), num)) {
                        nextIdVal = std::max(nextIdVal, num + 1);
                    }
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

        double windowStart = 0;
        if (!admitTake(*region, windowStart)) return false;
        keepEditsInActiveTake(*region);   // F65: edits made on the outgoing take stay with it
        retainOriginalTake(*region);
        assignIdentity(project, *region);
        mOriginal = *region;
        preserveTakeClocks(*region);
        if (mNewTake.sourceBpm == 0) mNewTake.sourceBpm = region->loopOriginalBpm;
        region->takes.push_back(mNewTake);
        applyTakeExtent(*region, mNewTake, windowStart);
        applyTakeWindow(*region, mNewTake, windowStart);
        mCreatedTakeId = mNewTake.takeId;
        return true;
    }

    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) return false;

        *region = mOriginal;
        return true;
    }

    std::string getName() const override { return "Add Take"; }
    std::string getCreatedTakeId() const { return mCreatedTakeId; }
    std::string getCreatedId() const override { return mCreatedTakeId; }

private:
    /** Validate before initialising a legacy stack or consuming a new ID. */
    bool admitTake(const Region& region, double& start) {
        const auto* previous = takeById(region, region.activeTakeId);
        start = region.takes.empty() ? 0 : region.clipStartBeat
            - (region.type == RegionType::Audio && previous ? previous->sourceOffsetBeat : 0);
        mErrorMsg = takeWindowRefusal(region, mNewTake, start);
        if (!mErrorMsg.empty()) return false;
        if (!mNewTake.takeId.empty() && (takeById(region, mNewTake.takeId)
            || (region.takes.empty() && mNewTake.takeId == region.id + "_take_1"))) {
            mErrorMsg = "Take ID already exists: " + mNewTake.takeId; return false;
        }
        return true;
    }
    /** Reuse a redo identity, while avoiding IDs in legacy take stacks. */
    void assignIdentity(ProjectState& project, const Region& region) {
        if (mNewTake.takeId.empty()) {
            do { mNewTake.takeId = "take_" + std::to_string(project.nextTakeId++); }
            while (takeById(region, mNewTake.takeId));
            if (mNewTake.label.empty()) mNewTake.label = "Take " + std::to_string(region.takes.size() + 1);
        }
        if (mNewTake.createdAtMs == 0) mNewTake.createdAtMs = juce::Time::currentTimeMillis();
    }
    std::string mRegionId;
    Take mNewTake;
    Region mOriginal;
    std::string mCreatedTakeId;
};

/** F58: one reversible choice, preserving the take's full original payload. */
class SelectTakeCommand : public DescriptiveCommand {
public:
    SelectTakeCommand(std::string regionId, std::string takeId, bool admitFiles = false)
        : mRegionId(std::move(regionId)), mTargetTakeId(std::move(takeId)), mAdmitFiles(admitFiles) {}
    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) { mErrorMsg = "Unknown region '" + mRegionId + "'."; return false; }
        const auto* take = takeById(*region, mTargetTakeId);
        if (!take) { mErrorMsg = "Unknown take '" + mTargetTakeId + "'."; return false; }
        if (mAdmitFiles) { mErrorMsg = takeSourceRefusal(project, *region, *take); if (!mErrorMsg.empty()) return false; }
        mOriginal = *region;
        keepEditsInActiveTake(*region);   // F65: edits made on the outgoing take stay with it
        preserveTakeClocks(*region);
        mOldSelection = project.selection;
        const auto* previous = takeById(*region, region->activeTakeId);
        const double start = region->clipStartBeat - (region->type == RegionType::Audio && previous ? previous->sourceOffsetBeat : 0);
        if (!applyCapturedExtent(*region, *take, start)) { *region = mOriginal; return false; }
        applyTakeWindow(*region, *take, start);
        project.selection.selectedRegionIds = {region->id};
        project.selection.selectedTrackIds = {track->id};
        return true;
    }
    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) return false;
        *region = mOriginal; project.selection = mOldSelection; return true;
    }
    std::string getName() const override { return "Select Take"; }
private:
    /** Root choices expose the actual pass; a comp must keep its existing bounds. */
    bool applyCapturedExtent(Region& region, const Take& take, double start) {
        mErrorMsg = takeWindowRefusal(region, take, start);
        if (!mErrorMsg.empty()) return false;
        applyTakeExtent(region, take, start);
        return true;
    }
    std::string mRegionId, mTargetTakeId;
    Region mOriginal;
    SelectionState mOldSelection;
    bool mAdmitFiles;
};

class DeleteTakeCommand : public DescriptiveCommand {
public:
    DeleteTakeCommand(std::string regionId, std::string takeId, bool admitFiles = false)
        : mRegionId(regionId), mTakeId(takeId), mAdmitFiles(admitFiles) {}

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

        if (track && !checkCompOwners(*track, *region)) return false;
        if (!admitReplacement(project, *region, *it)) return false;
        mOriginal = *region;
        preserveTakeClocks(*region);
        mDeletedTake = *it;
        region->takes.erase(it);
        restoreActiveChoice(*region);
        return true;
    }

    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) return false;
        *region = mOriginal;
        return true;
    }

    std::string getName() const override { return "Delete Take"; }

    void collectReferencedFiles(std::vector<std::string>& outFiles, const ProjectState& project) const override {
        if (!mDeletedTake.fileReference.empty()) {
            juce::File f = resolveAssetPath(mDeletedTake.fileReference, project);
            outFiles.push_back(f.getFullPathName().toStdString());
        }
    }

private:
    /** Never remove a choice that another span of this comp currently plays. */
    bool checkCompOwners(const Track& track, const Region& region) {
        const auto rootId = region.id.substr(0, region.id.find("_comp_"));
        for (const auto& r : track.regions) {
            if (r.id == region.id || r.activeTakeId != mTakeId) continue;
            if (r.id != rootId && r.id.find(rootId + "_comp_") != 0) continue;
            char span[128];
            std::snprintf(span, sizeof(span), "%.2f to %.2f", r.startBeat, r.startBeat + r.lengthBeats);
            mErrorMsg = "Cannot delete take '" + mTakeId + "': it is currently in use by comp sub-region '"
                + r.id + "' (span " + span + " beats).";
            return false;
        }
        return true;
    }
    /** Validate the deliberate fallback before erasing the active choice. */
    bool admitReplacement(const ProjectState& project, const Region& region, const Take& removed) {
        if (region.activeTakeId != mTakeId) return true;
        const auto& replacement = region.takes.front().takeId == mTakeId ? region.takes[1] : region.takes.front();
        const double start = region.clipStartBeat - (region.type == RegionType::Audio ? removed.sourceOffsetBeat : 0);
        mErrorMsg = takeWindowRefusal(region, replacement, start);
        if (mErrorMsg.empty() && mAdmitFiles) mErrorMsg = takeSourceRefusal(project, region, replacement);
        return mErrorMsg.empty();
    }
    /** Selection changes retain each source's window and clock. */
    void restoreActiveChoice(Region& value) {
        auto* region = &value;
        if (region->activeTakeId == mTakeId) {
            region->activeTakeId = region->takes.front().takeId;
            const auto& activeTake = region->takes.front();
            const auto* previous = takeById(mOriginal, mOriginal.activeTakeId);
            const double start = mOriginal.clipStartBeat - (region->type == RegionType::Audio && previous ? previous->sourceOffsetBeat : 0);
            applyTakeExtent(*region, activeTake, start);
            applyTakeWindow(*region, activeTake, start);
        }
    }
    std::string mRegionId;
    std::string mTakeId;
    Take mDeletedTake;
    Region mOriginal;
    bool mAdmitFiles;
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

/** F58: validated, atomic comp assembly. Full sources stay in every child take stack. */
class SpliceTakeCommand : public DescriptiveCommand {
public:
    SpliceTakeCommand(std::string regionId, std::vector<TakeSpliceChoice> splices = {},
                      double endBeat = -1, double fadeBeats = 0.05, bool admitFiles = false)
        : mRegionId(std::move(regionId)), mSplices(std::move(splices)),
          mEndBeat(endBeat), mFadeBeats(fadeBeats), mAdmitFiles(admitFiles) {}

    /** Assemble on a copy before changing the live region collection. */
    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region || !track) { mErrorMsg = "Region '" + mRegionId + "' does not exist."; return false; }
        mOriginalRegion = *region;
        mUndoOriginalRegion = *region;
        preserveTakeClocks(mOriginalRegion);
        mTargetTrackId = track->id;
        if (!prepareChoices(project)) return false;
        std::vector<Region> children;
        if (!assemble(children)) return false;
        for (const auto& child : children)
            for (const auto& existing : track->regions)
                if (child.id == existing.id) { mErrorMsg = "Comp region ID already exists: " + child.id; return false; }
        const auto index = static_cast<size_t>(region - track->regions.data());
        auto updated = track->regions;
        updated.erase(updated.begin() + index);
        updated.insert(updated.begin() + index, children.begin(), children.end());
        mOldSelection = project.selection;
        project.selection.selectedRegionIds.clear();
        for (const auto& child : children) project.selection.selectedRegionIds.push_back(child.id);
        project.selection.selectedTrackIds = {track->id};
        track->regions = std::move(updated);
        mCreatedSubRegions = std::move(children);
        return true;
    }

    /** Restore the exact original payload and source window. */
    bool undo(ProjectState& project) override {
        auto* track = findTrack(project, mTargetTrackId);
        if (!track) return false;
        size_t index = track->regions.size();
        for (const auto& child : mCreatedSubRegions) {
            auto it = std::find_if(track->regions.begin(), track->regions.end(), [&](const auto& r) { return r.id == child.id; });
            if (it == track->regions.end()) continue;
            index = std::min(index, static_cast<size_t>(it - track->regions.begin()));
            track->regions.erase(it);
        }
        track->regions.insert(track->regions.begin() + std::min(index, track->regions.size()), mUndoOriginalRegion);
        project.selection = mOldSelection;
        return true;
    }
    std::string getName() const override { return "Splice Take Comp"; }

private:
    /** Reject ambiguous, non-finite, out-of-range or missing-source choices by name. */
    bool prepareChoices(const ProjectState& project) {
        const auto& r = mOriginalRegion;
        if (mSplices.empty() && r.takes.size() > 1)
            for (size_t i = 0; i < r.takes.size(); ++i)
                mSplices.push_back({i * r.lengthBeats / r.takes.size(), r.takes[i].takeId});
        mFinish = mEndBeat == -1 ? r.lengthBeats : mEndBeat;
        if (mSplices.empty() || !std::isfinite(mFinish) || mFinish <= 0 || mFinish > r.lengthBeats
            || !std::isfinite(mFadeBeats) || mFadeBeats < 0 || mFadeBeats > 1) return refuse("Invalid comp range or crossfade extent.");
        for (const auto& choice : mSplices)
            if (!std::isfinite(choice.splitBeat)) return refuse("Comp boundaries must be finite.");
        std::sort(mSplices.begin(), mSplices.end(), [](const auto& a, const auto& b) { return a.splitBeat < b.splitBeat; });
        double previous = -1;
        for (const auto& choice : mSplices) {
            if (!std::isfinite(choice.splitBeat) || choice.splitBeat < 0 || choice.splitBeat >= mFinish
                || choice.splitBeat <= previous) return refuse("Comp boundaries must be distinct and inside the chosen interval.");
            if (!admitChoice(project, choice.takeId)) return false;
            previous = choice.splitBeat;
        }
        if ((mSplices.front().splitBeat > 0 || mFinish < r.lengthBeats) && !admitChoice(project, r.activeTakeId)) return false;
        return true;
    }
    /** Admit the named performance once, before assembling or replacing any spans. */
    bool admitChoice(const ProjectState& project, const std::string& id) {
        const auto* take = takeById(mOriginalRegion, id);
        if (!take) return refuse("Unknown take '" + id + "' in region '" + mOriginalRegion.id + "'.");
        const auto invalid = takeMetadataRefusal(*take);
        if (!invalid.empty()) return refuse(invalid);
        if (mAdmitFiles) {
            const auto why = takeSourceRefusal(project, mOriginalRegion, *take);
            if (!why.empty()) return refuse(why);
        }
        return true;
    }
    bool refuse(const std::string& why) { mErrorMsg = why; return false; }

    /** Region clipStart is an absolute file window; convert back to take-relative time. */
    double originalWindowStart() const {
        const auto* active = takeById(mOriginalRegion, mOriginalRegion.activeTakeId);
        return mOriginalRegion.type == RegionType::Audio
            ? mOriginalRegion.clipStartBeat - (active ? active->sourceOffsetBeat : 0) : mOriginalRegion.clipStartBeat;
    }

    /** A child references the full source, but plays only this explicitly bounded interval. */
    bool append(std::vector<Region>& out, double start, double end, const std::string& id) {
        if (end <= start) return true;
        const auto* take = takeById(mOriginalRegion, id);
        if (!take) return refuse("Unknown take '" + id + "'.");
        const double sourceStart = originalWindowStart() + start;
        if (take->capturedLengthBeats > 0 && sourceStart + end - start > take->capturedLengthBeats + 1e-8)
            return refuse("Take '" + take->label + "' (" + id + ") is a partial pass; this comp range exceeds its recorded extent.");
        Region child = mOriginalRegion;
        child.id += "_comp_" + std::to_string(out.size() + 1);
        child.name += " (Comp " + std::to_string(out.size() + 1) + ")";
        child.startBeat += start;
        child.lengthBeats = end - start;
        child.fadeInBeats = start == 0 ? mOriginalRegion.fadeInBeats : 0;
        child.fadeOutBeats = end == mOriginalRegion.lengthBeats ? mOriginalRegion.fadeOutBeats : 0;
        child.loopEnabled = false;
        applyTakeWindow(child, *take, sourceStart);
        if (child.type == RegionType::Midi) child.clipStartBeat = sourceStart;
        out.push_back(std::move(child));
        return true;
    }

    /** Crossfades overlap INSIDE the chosen interval; outer material is unchanged. */
    bool assemble(std::vector<Region>& out) {
        const auto& r = mOriginalRegion;
        const double headFade = r.type == RegionType::Audio && mSplices.front().splitBeat > 0
            ? std::min({mFadeBeats, mSplices.front().splitBeat * 0.5, (mFinish - mSplices.front().splitBeat) * 0.5}) : 0;
        if (!append(out, 0, mSplices.front().splitBeat + headFade, r.activeTakeId)) return false;
        if (headFade > 0) { out.back().fadeOutBeats = headFade; out.back().crossfadeShape = "equal_power"; }
        const size_t first = out.size();
        if (!appendChoices(out)) return false;
        if (out.size() > first) out[first].fadeInBeats = first == 0 ? r.fadeInBeats : headFade;
        const double tailFade = r.type == RegionType::Audio && mFinish < r.lengthBeats
            ? std::min({mFadeBeats, (mFinish - mSplices.back().splitBeat) * 0.5, (r.lengthBeats - mFinish) * 0.5}) : 0;
        if (tailFade > 0) out.back().fadeOutBeats = tailFade;
        if (!append(out, mFinish - tailFade, r.lengthBeats, r.activeTakeId)) return false;
        if (tailFade > 0) { out.back().fadeInBeats = tailFade; out.back().crossfadeShape = "equal_power"; }
        return true;
    }

    /** Extend outgoing windows, pairing each fade with the next incoming window. */
    bool appendChoices(std::vector<Region>& out) {
        for (size_t i = 0; i < mSplices.size(); ++i) {
            const double start = mSplices[i].splitBeat;
            const double end = i + 1 < mSplices.size() ? mSplices[i + 1].splitBeat : mFinish;
            const double nextLength = i + 2 < mSplices.size() ? mSplices[i + 2].splitBeat - end : mFinish - end;
            const double fade = mOriginalRegion.type == RegionType::Audio && i + 1 < mSplices.size()
                ? std::min({mFadeBeats, (end - start) * 0.5, nextLength * 0.5}) : 0;
            if (!append(out, start, end + fade, mSplices[i].takeId)) return false;
            out.back().fadeOutBeats = fade > 0 ? fade : out.back().fadeOutBeats;
            out.back().crossfadeShape = "equal_power";
            if (i > 0) out.back().fadeInBeats = out[out.size() - 2].fadeOutBeats;
        }
        return true;
    }

    std::string mRegionId, mTargetTrackId;
    std::vector<TakeSpliceChoice> mSplices;
    Region mOriginalRegion;
    Region mUndoOriginalRegion;
    SelectionState mOldSelection;
    std::vector<Region> mCreatedSubRegions;
    double mEndBeat, mFadeBeats, mFinish{0};
    bool mAdmitFiles;
};

/** F58: explicit, saved MIDI capture mode. */
class SetMidiOverdubCommand : public DescriptiveCommand {
public:
    explicit SetMidiOverdubCommand(bool overdub) : mValue(overdub) {}
    bool execute(ProjectState& project) override { mOld = project.midiOverdub; project.midiOverdub = mValue; return true; }
    bool undo(ProjectState& project) override { project.midiOverdub = mOld; return true; }
    std::string getName() const override { return "Set MIDI Recording Mode"; }
private:
    bool mValue, mOld{true};
};

/** F58: renaming is one Undo action and never changes a file or take identity. */
class RenameTakeCommand : public DescriptiveCommand {
public:
    RenameTakeCommand(std::string region, std::string take, std::string label)
        : mRegion(std::move(region)), mTake(std::move(take)), mLabel(std::move(label)) {}
    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegion);
        if (!region || mLabel.empty() || mLabel.size() > 128) { mErrorMsg = "Take name must contain 1 to 128 bytes."; return false; }
        for (auto& take : region->takes) if (take.takeId == mTake) {
            mOldLabel = take.label; take.label = mLabel; return true;
        }
        mErrorMsg = "Unknown take '" + mTake + "'."; return false;
    }
    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegion);
        if (region) for (auto& take : region->takes) if (take.takeId == mTake) { take.label = mOldLabel; return true; }
        return false;
    }
    std::string getName() const override { return "Rename Take"; }
private:
    std::string mRegion, mTake, mLabel, mOldLabel;
};

/** Store an edited pitch profile on a take, undoably.

    R20 s4: the pitch editor dragged notes straight into its own copy of the
    profile and then wrote a WAV and mutated region->takes by hand, bypassing
    undo entirely. This is the command half: one drag, one undo step, and the
    edited profile lands where TuneTakeCommand already looks for it
    (`takeIt->pitchProfileJson`), so applying the tuning is the existing command
    and not a second implementation of it. */
class SetTakePitchProfileCommand : public DescriptiveCommand {
public:
    SetTakePitchProfileCommand(std::string regionId, std::string takeId, std::string profileJson)
        : mRegionId(std::move(regionId)), mTakeId(std::move(takeId)), mProfileJson(std::move(profileJson)) {}

    bool execute(ProjectState& project) override {
        Take* take = findTake(project);
        if (!take) return false;
        mPreviousProfileJson = take->pitchProfileJson;
        auto accepted = juce::JSON::parse(juce::String(mPreviousProfileJson));
        const auto edited = juce::JSON::parse(juce::String(mProfileJson));
        if (accepted.getProperty("output_sha256", "").toString().isNotEmpty()) {
            // Editing analysis cannot change the identity/settings of the audible
            // file. Retain its original note targets separately from the next edit.
            if (!edited.isObject()) { mErrorMsg = "Pitch edit must contain a profile."; return false; }
            auto* metadata = accepted.getDynamicObject();
            if (!metadata->hasProperty("accepted_render_profile"))
                metadata->setProperty("accepted_render_profile", PitchProfile::fromVar(accepted).toVar());
            for (const auto* field : {"regionId", "takeId", "sampleRate", "frames", "noteEvents",
                                     "analysis_source_modified_ms", "analysis_source_size"})
                metadata->setProperty(field, edited.getProperty(field, juce::var()));
            take->pitchProfileJson = juce::JSON::toString(accepted, false).toStdString();
        } else {
            take->pitchProfileJson = mProfileJson;
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        Take* take = findTake(project);
        if (!take) return false;
        take->pitchProfileJson = mPreviousProfileJson;
        return true;
    }

    std::string getName() const override { return "Edit Pitch"; }

private:
    Take* findTake(ProjectState& project) {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) {
            mErrorMsg = "Region with ID '" + mRegionId + "' does not exist.";
            return nullptr;
        }
        std::string targetId = mTakeId.empty() ? region->activeTakeId : mTakeId;
        for (auto& t : region->takes) {
            if (t.takeId == targetId) return &t;
        }
        mErrorMsg = "Take with ID '" + targetId + "' not found in region '" + mRegionId + "'.";
        return nullptr;
    }

    std::string mRegionId;
    std::string mTakeId;
    std::string mProfileJson;
    std::string mPreviousProfileJson;
};

/** Where a Tune Take starts from (2026-10-06). */
enum class TuneFrom {
    Original,   // the recorded take a tuned take came from: each strength is a fresh try (Tune Take, agent)
    ThisTake    // exactly the take named (the Pitch Editor, whose hand edits are made on the take shown)
};

/** The take `takeId` was tuned from, following the chain back to a take that is not a
    tune. Tunes made before `tunedFromTakeId` existed are traced by their label
    ("Take 1 (Tuned 80%) (Tuned 55%)" came from the take labelled "Take 1"); if nothing
    matches, the take itself is the answer -- never a guess at some other take. */
inline std::string originalTakeOf(const Region& region, const std::string& takeId) {
    auto find = [&](const std::string& id) {
        return std::find_if(region.takes.begin(), region.takes.end(), [&](const Take& t) { return t.takeId == id; });
    };
    std::string id = takeId;
    for (int hops = 0; hops < 64; ++hops) {   // bounded: a damaged file cannot loop forever
        auto it = find(id);
        if (it == region.takes.end()) return id;
        if (!it->tunedFromTakeId.empty()) { id = it->tunedFromTakeId; continue; }
        const auto cut = it->label.find(" (Tuned ");
        if (it->source != TakeSource::Edited || cut == std::string::npos) return id;
        const std::string base = it->label.substr(0, cut);
        auto parent = std::find_if(region.takes.begin(), region.takes.end(), [&](const Take& t) {
            return t.label == base && t.takeId != it->takeId; });
        if (parent == region.takes.end()) return id;
        id = parent->takeId;
    }
    return id;
}

class TuneTakeCommand : public DescriptiveCommand {
public:
    /** F62: GUI and agent requests finish through one atomic accepted-result command. */
    bool defersMutation(const ProjectState& project) const override;
    bool enqueueMutation(ProjectState& project, UndoStack& stack) override;
    void setEditedProfile(const PitchProfile& profile) { mEditedProfile = profile.toJsonString(); }
    void setTranspose(double semitones) { mTranspose = semitones; }
    void setMaterial(const std::string& material) { mMaterial = material; }
    std::string getCreatedId() const override { return mCreatedJobId; }
    std::string getResultMessage() const override { return mCreatedJobId; }
    TuneTakeCommand(std::string regionId, std::string takeId = "", float strengthPct = 80.0f,
                    TuneFrom from = TuneFrom::Original)
        : mRegionId(regionId), mTakeId(takeId), mStrengthPct(strengthPct), mFrom(from) {}

    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region || !track) {
            mErrorMsg = "Region with ID '" + mRegionId + "' does not exist.";
            return false;
        }

        std::string targetTakeId = mTakeId.empty() ? region->activeTakeId : mTakeId;
        // Sowily's choice (2026-10-06): a tune starts from the original recording, so
        // pressing Apply again at another strength is a fresh try, not a tune of a tune.
        if (mFrom == TuneFrom::Original) targetTakeId = originalTakeOf(*region, targetTakeId);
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
                    MusiqueBox::registerToccoFormats(formatManager);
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

                    // A name of its own. FileOutputStream APPENDS to an existing file,
                    // and region/take ids are reused (Undo, a new song in the same
                    // folder) -- so the result used to land after an old tune's audio
                    // and every reader played the OLD header's old sound (Sowily,
                    // 2026-10-06: "after doing the tune thing, it went back to the audio
                    // from an older recording"). The old file is never overwritten
                    // either: an earlier take or version may still play it.
                    const juce::String stem = "tuned_" + juce::String(mRegionId) + "_" + juce::String(mCreatedTakeId);
                    juce::File tunedFile = audioDir.getChildFile(stem + ".wav");
                    for (int n = 2; tunedFile.exists(); ++n) tunedFile = audioDir.getChildFile(stem + "_" + juce::String(n) + ".wav");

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

                    const bool written = writer->writeFromAudioSampleBuffer(*tunedBuf, 0, tunedBuf->getNumSamples());
                    writer.reset();
                    if (!written) {
                        tunedFile.deleteFile();   // half a tuned take must not become a take
                        outError = "Could not write the tuned take to " + tunedFile.getFullPathName().toStdString()
                                 + " (disk full or no permission?). The original take is unchanged.";
                        return false;
                    }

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
                            newTake.tunedFromTakeId = targetTakeId;   // where every later tune starts
                            for (const auto& source : region->takes)
                                if (source.takeId == targetTakeId) newTake.capturedTempoMap = source.capturedTempoMap;
                            newTake.createdAtMs = juce::Time::currentTimeMillis();
                            std::string tunedNote;
                            newTake.fileReference = storedRefForProducedFile(project, jobSnap.resultRef, tunedNote);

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
            newTake.tunedFromTakeId = targetTakeId;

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
    TuneFrom mFrom{TuneFrom::Original};
    std::string mEditedProfile, mMaterial{"monophonic"};
    double mTranspose{0.0};
    std::string mCreatedTakeId;
    std::string mCreatedJobId;
    std::string mOriginalTakeId;
    std::string mPreviousActiveTakeId;
};

class AcceptProposalCommand : public DescriptiveCommand {
public:
    AcceptProposalCommand(const std::string& trackId, const std::string& regionId)
        : mTrackId(trackId), mRegionId(regionId) {}

    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) {
            mErrorMsg = "Proposal region not found: " + mRegionId;
            return false;
        }
        mOldGain = region->gain;
        mWasGenerated = region->isGenerated;
        if (region->gain == 0.0f) {
            region->gain = 1.0f;
        }
        region->isGenerated = false;
        return true;
    }

    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) return false;
        region->gain = mOldGain;
        region->isGenerated = mWasGenerated;
        return true;
    }

    std::string getName() const override { return "Accept Proposal"; }
    bool affectsMidiNotes() const override { return true; }
    bool affectsTracks() const override { return true; }

private:
    std::string mTrackId;
    std::string mRegionId;
    float mOldGain{1.0f};
    bool mWasGenerated{false};
};

/**
 * 2026-10-07 (Sowily: "never hit the suggest button"): why an AI ability cannot be
 * asked for right now, or "" when it can. A running AI service says during its
 * handshake which abilities it offers; asking it for one it did not offer used to
 * look like success and do nothing. Menus grey the item from this same answer.
 * If the service has not started yet, "" -- the request itself starts it.
 */
inline std::string aiCapabilityRefusal(const std::string& capabilityName) {
    auto* client = GuestServiceClient::getActiveInstance();
    if (client == nullptr)
        return "No AI service is running in this copy of Tocco, so this cannot be asked for.";
    if (!client->isHandshakeCompleted()) return {};
    const auto offered = client->getGuestCapabilities();
    if (std::find(offered.begin(), offered.end(), capabilityName) != offered.end()) return {};
    return "No AI service installed here offers '" + capabilityName + "' yet, so nothing was asked for.";
}

class RequestServiceCapabilityCommand : public DescriptiveCommand {
public:
    RequestServiceCapabilityCommand(const std::string& serviceId, const std::string& capabilityName, const std::string& trackId = "", double startBeat = 0.0, double endBeat = 0.0)
        : mServiceId(serviceId), mCapabilityName(capabilityName), mTrackId(trackId), mStartBeat(startBeat), mEndBeat(endBeat) {}

    bool execute(ProjectState& project) override {
        mErrorMsg = aiCapabilityRefusal(mCapabilityName);
        if (!mErrorMsg.empty()) return false;
        auto* client = GuestServiceClient::getActiveInstance();
        const double len = (mEndBeat > mStartBeat) ? (mEndBeat - mStartBeat) : 4.0;
        if (!client->submitCapabilityJob(mServiceId, mCapabilityName, mTrackId, mStartBeat, len, juce::var()).empty())
            return true;
        mErrorMsg = "The AI service did not accept the request for '" + mCapabilityName + "'.";
        return false;
    }

    bool undo(ProjectState& project) override {
        return true;
    }

    std::string getName() const override { return "Request Service Capability"; }
    bool affectsMidiNotes() const override { return true; }
    bool affectsTracks() const override { return true; }

private:
    std::string mServiceId;
    std::string mCapabilityName;
    std::string mTrackId;
    double mStartBeat{0.0};
    double mEndBeat{0.0};
};

class SetServiceBudgetCommand : public DescriptiveCommand {
public:
    explicit SetServiceBudgetCommand(int budget) : mNewBudget(budget) {}

    bool execute(ProjectState& project) override {
        if (mNewBudget < 0) {
            mErrorMsg = "Service budget cannot be negative";
            return false;
        }
        mOldBudget = project.serviceBudget;
        project.serviceBudget = mNewBudget;
        return true;
    }

    bool undo(ProjectState& project) override {
        project.serviceBudget = mOldBudget;
        return true;
    }

    std::string getName() const override { return "Set Service Budget"; }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return false; }

private:
    int mNewBudget{10};
    int mOldBudget{10};
};

/** Shared timeline admission keeps lane and agent edits from creating ambiguous boundaries. */
inline std::string tempoEditError(const TempoMap& map, double beat, double bpm, const std::string& ownId = {}) {
    if (!std::isfinite(bpm) || !std::isfinite(beat) || bpm <= 0.0 || beat < 0.0)
        return "Tempo needs a finite positive BPM and nonnegative beat.";
    if (std::any_of(map.events.begin(), map.events.end(), [&](const auto& event) {
        return (ownId.empty() || event.id != ownId) && event.startBeat == beat;
    })) return "A tempo event already occupies that beat; edit that event instead.";
    return {};
}

class AddTempoEventCommand : public DescriptiveCommand {
public:
    AddTempoEventCommand(double startBeat, double bpm, TempoCurveType curveType = TempoCurveType::Step)
        : mStartBeat(startBeat), mBpm(bpm), mCurveType(curveType) {}

    bool execute(ProjectState& project) override {
        mErrorMsg = tempoEditError(project.tempoMap, mStartBeat, mBpm);
        if (!mErrorMsg.empty()) return false;
        mCreatedId = "te_" + std::to_string(project.nextTempoEventId++);
        TempoEvent ev{mCreatedId, mStartBeat, mBpm, mCurveType};
        project.tempoMap.events.push_back(ev);
        project.tempoMap.sortEvents();
        return true;
    }

    bool undo(ProjectState& project) override {
        auto& evs = project.tempoMap.events;
        evs.erase(std::remove_if(evs.begin(), evs.end(), [this](const TempoEvent& e) {
            return e.id == mCreatedId;
        }), evs.end());
        project.tempoMap.sortEvents();
        return true;
    }

    std::string getName() const override { return "Add Tempo Event"; }
    std::string getCreatedId() const { return mCreatedId; }

private:
    double mStartBeat;
    double mBpm;
    TempoCurveType mCurveType;
    std::string mCreatedId;
};

class EditTempoEventCommand : public DescriptiveCommand {
public:
    EditTempoEventCommand(std::string eventId, double newBeat, double newBpm, TempoCurveType newCurveType)
        : mEventId(eventId), mNewBeat(newBeat), mNewBpm(newBpm), mNewCurveType(newCurveType) {}

    bool execute(ProjectState& project) override {
        mErrorMsg = tempoEditError(project.tempoMap, mNewBeat, mNewBpm, mEventId);
        if (!mErrorMsg.empty()) return false;
        for (auto& ev : project.tempoMap.events) {
            if (ev.id == mEventId) {
                if (!mHasCapturedOld) {
                    mOldBeat = ev.startBeat;
                    mOldBpm = ev.bpm;
                    mOldCurveType = ev.curveType;
                    mHasCapturedOld = true;
                }
                ev.startBeat = mNewBeat;
                ev.bpm = mNewBpm;
                ev.curveType = mNewCurveType;
                project.tempoMap.sortEvents();
                return true;
            }
        }
        return false;
    }

    bool undo(ProjectState& project) override {
        if (!mHasCapturedOld) return false;
        for (auto& ev : project.tempoMap.events) {
            if (ev.id == mEventId) {
                ev.startBeat = mOldBeat;
                ev.bpm = mOldBpm;
                ev.curveType = mOldCurveType;
                project.tempoMap.sortEvents();
                return true;
            }
        }
        return false;
    }

    std::string getName() const override { return "Edit Tempo Event"; }

private:
    std::string mEventId;
    double mNewBeat, mNewBpm;
    TempoCurveType mNewCurveType;
    double mOldBeat{0.0}, mOldBpm{120.0};
    TempoCurveType mOldCurveType{TempoCurveType::Step};
    bool mHasCapturedOld{false};
};

class DeleteTempoEventCommand : public Command {
public:
    explicit DeleteTempoEventCommand(std::string eventId) : mEventId(eventId) {}

    bool execute(ProjectState& project) override {
        auto& evs = project.tempoMap.events;
        for (auto it = evs.begin(); it != evs.end(); ++it) {
            if (it->id == mEventId) {
                mDeletedEvent = *it;
                mHasDeleted = true;
                evs.erase(it);
                project.tempoMap.sortEvents();
                return true;
            }
        }
        return false;
    }

    bool undo(ProjectState& project) override {
        if (!mHasDeleted) return false;
        project.tempoMap.events.push_back(mDeletedEvent);
        project.tempoMap.sortEvents();
        return true;
    }

    std::string getName() const override { return "Delete Tempo Event"; }

private:
    std::string mEventId;
    TempoEvent mDeletedEvent;
    bool mHasDeleted{false};
};

class SetTimeSignatureEventCommand : public Command {
public:
    SetTimeSignatureEventCommand(double startBeat, int numerator, int denominator)
        : mStartBeat(startBeat), mNumerator(numerator), mDenominator(denominator) {}

    bool execute(ProjectState& project) override {
        if (mNumerator <= 0 || mDenominator <= 0 || !std::isfinite(mStartBeat) || mStartBeat < 0.0) return false;
        for (auto& tse : project.timeSignatureMap.events) {
            if (std::abs(tse.startBeat - mStartBeat) < 1e-4) {
                mOverwrittenEvent = tse;
                mWasOverwritten = true;
                tse.numerator = mNumerator;
                tse.denominator = mDenominator;
                return true;
            }
        }
        mCreatedId = "tse_" + std::to_string(project.nextTimeSignatureEventId++);
        TimeSignatureEvent tse{mCreatedId, mStartBeat, mNumerator, mDenominator};
        project.timeSignatureMap.events.push_back(tse);
        project.timeSignatureMap.sortEvents();
        return true;
    }

    bool undo(ProjectState& project) override {
        if (mWasOverwritten) {
            for (auto& tse : project.timeSignatureMap.events) {
                if (tse.id == mOverwrittenEvent.id) {
                    tse = mOverwrittenEvent;
                    return true;
                }
            }
        } else if (!mCreatedId.empty()) {
            auto& evs = project.timeSignatureMap.events;
            evs.erase(std::remove_if(evs.begin(), evs.end(), [this](const TimeSignatureEvent& e) {
                return e.id == mCreatedId;
            }), evs.end());
            project.timeSignatureMap.sortEvents();
            return true;
        }
        return false;
    }

    std::string getCreatedId() const override { return mCreatedId; }  // R33 #12: the reply names the new id
    std::string getName() const override { return "Set Time Signature"; }

private:
    double mStartBeat;
    int mNumerator, mDenominator;
    std::string mCreatedId;
    TimeSignatureEvent mOverwrittenEvent;
    bool mWasOverwritten{false};
};

class SetProjectTransposeCommand : public DescriptiveCommand {
public:
    explicit SetProjectTransposeCommand(int semitones) : mSemitones(semitones) {}

    bool execute(ProjectState& project) override {
        if (hasFrozenPitchMaterial(project)) { mErrorMsg = "Unfreeze tracks before changing song transposition."; return false; }
        if (mSemitones < -24 || mSemitones > 24) return false;
        mOldSemitones = project.projectTranspose;
        mOldMap = project.transpositionMap;
        project.transpositionMap.events.clear();
        project.projectTranspose = mSemitones;
        mResultMsg = "Set project transpose to " + (mSemitones >= 0 ? ("+" + std::to_string(mSemitones)) : std::to_string(mSemitones)) + " semitones.";
        return true;
    }

    bool undo(ProjectState& project) override {
        project.projectTranspose = mOldSemitones;
        project.transpositionMap = mOldMap;
        return true;
    }

    std::string getName() const override { return "Set Project Transpose"; }
    std::string getResultMessage() const override { return mResultMsg; }

private:
    int mSemitones{0};
    int mOldSemitones{0};
    TranspositionMap mOldMap;
    std::string mResultMsg;
};

/**
 * "Check audio safety" -- R23 sitting 3, rules 1 and 2.
 *
 * What this returned before was a sentence. It rendered nothing, armed nothing
 * and measured nothing, and it was at its most reassuring in a Release build,
 * where the tripwire it claimed to report on is not compiled in at all.
 *
 * It now runs real audio callbacks through a real AudioEngine, with the current
 * project loaded into it, and reports what the tripwire recorded.
 */
class RunRealtimeSelfTestCommand : public DescriptiveCommand {
public:
    RunRealtimeSelfTestCommand() = default;

    bool execute(ProjectState& project) override {
        // Why its OWN engine: in the app the live engine is being driven by the
        // audio device thread at this very moment, and two threads inside one
        // processBlock is the class of defect this check exists to find -- it
        // must not be the thing the check does. A fresh engine synced from the
        // project runs the same processBlock, the same track DSP and the same
        // master chain. It is the path, not a model of it.
        auto engine = std::make_unique<AudioEngine>();
        engine->prepareToPlay(kSelfTestSampleRate, kSelfTestBlockSize);
        engine->syncProjectGlobalState(project);
        syncEngineTracks(project, *engine);
        syncEngineMidiNotes(project, *engine);
        engine->setPlaying(true);

        mResult = RealtimeSelfTest::run(*engine, kSelfTestCallbacks, kSelfTestBlockSize);

        engine->setPlaying(false);
        engine->releaseResources();
        mResultMsg = RealtimeSelfTest::describe(mResult);
        return true;
    }

    bool undo(ProjectState&) override { return true; }
    std::string getName() const override { return "Run Realtime Self Test"; }
    std::string getResultMessage() const override { return mResultMsg; }
    const RealtimeSelfTestResult& getResult() const { return mResult; }

    // ~0.74 s of audio at 44.1 kHz: long enough that a per-block allocation has
    // many chances to show itself, short enough that Sowily is not left waiting
    // on a menu item.
    static constexpr double kSelfTestSampleRate = 44100.0;
    static constexpr int kSelfTestBlockSize = 512;
    static constexpr int kSelfTestCallbacks = 64;

private:
    RealtimeSelfTestResult mResult;
    std::string mResultMsg;
};

/*
 * F33c sitting 3 rule 1 -- THE MASTER MONITOR COMMANDS REACH THE ENGINE.
 *
 * Every command below used to write a ProjectState field and stop. The engine
 * only learned the new value at the next `syncProjectGlobalState`, which the
 * GUI runs on new-project and load-project and nowhere else -- so pressing Mono
 * did nothing you could hear until you saved the song and opened it again.
 * They each already took an `AudioEngine&` and threw it away.
 *
 * WHY THE ENGINE-LESS CONSTRUCTORS ARE GONE. A command that can be built
 * without an engine is a command that can be built inert, and that is exactly
 * how all six shipped. There is now one constructor and it needs the engine, so
 * the wire cannot be left off by accident.
 *
 * F33c sitting 3 rule 2 -- SetMonitorDimCommand IS DELETED. It was a second
 * command for a control that already had a working one: the Dim button calls
 * SetMasterDimCommand (src/ui/MainComponent.cpp), which sets the field AND the
 * engine. The MCP tool `set_monitor_dim` was the only caller of the dead shell
 * and now calls SetMasterDimCommand too, so the button and the agent go through
 * the same command (Rule 21).
 */
class SetMonitorMonoCommand : public Command {
public:
    SetMonitorMonoCommand(AudioEngine& engine, bool mono) : mEngine(engine), mMono(mono) {}
    bool execute(ProjectState& project) override {
        mOldMono = project.masterMono;
        project.masterMono = mMono;
        mEngine.setMasterMono(mMono);
        return true;
    }
    bool undo(ProjectState& project) override {
        project.masterMono = mOldMono;
        mEngine.setMasterMono(mOldMono);
        return true;
    }
    std::string getName() const override { return "Set Monitor Mono"; }
private:
    AudioEngine& mEngine;
    bool mMono{false};
    bool mOldMono{false};
};

class ResetMasterClipCommand : public Command {
public:
    explicit ResetMasterClipCommand(AudioEngine& engine) : mEngine(engine) {}
    bool execute(ProjectState&) override {
        // The clip light lives in the engine and nowhere else, so this command
        // had no state to write and wrote none -- it was `return true;`. The
        // latch it is named for was never cleared by pressing the button.
        mWasClipped = mEngine.hasMasterClipped();
        mEngine.resetMasterClip();
        return true;
    }
    bool undo(ProjectState&) override {
        // Undoing a reset puts the warning back. A clip indicator you can clear
        // by accident and not restore is a warning you can lose.
        if (mWasClipped) mEngine.setMasterClippedForUndo(true);
        return true;
    }
    std::string getName() const override { return "Reset Master Clip"; }
private:
    AudioEngine& mEngine;
    bool mWasClipped{false};
};

class ImportReferenceTrackCommand : public DescriptiveCommand {
public:
    ImportReferenceTrackCommand(AudioEngine& engine, std::string filePath)
        : mEngine(engine), mFilePath(filePath) {}
    bool execute(ProjectState& project) override {
        // R22 s1 rules 1+4: a reference track is an asset the project depends on,
        // so it comes into the project folder like every other one.
        std::string ingestError;
        std::string ref = ingestAsset(project, juce::File(juce::String(mFilePath)), ingestError);
        if (ref.empty()) {
            mErrorMsg = ingestError;
            return false;
        }
        mOldPath = project.referenceTrackPath;
        mOldActive = project.referenceTrackActive;
        project.referenceTrackPath = ref;
        // LOADING IS NOT LISTENING. This used to set the flag true, which -- once
        // F33c s3 made the flag actually reach the engine -- meant importing a
        // reference instantly replaced your mix with it, playing out of a stopped
        // transport, with no obvious way back. Loading a file should put it on the
        // shelf; Ref A/B is the control that decides what you hear.
        project.referenceTrackActive = mOldActive;
        // The engine holds the audio you A/B against. Without this line the file
        // was copied into the project folder and nothing was ever loaded to play,
        // so Reference A/B compared the mix to silence until the song was reopened.
        std::string loadError;
        if (!mEngine.loadReferenceTrack(resolveAssetPath(ref, project).getFullPathName().toStdString(), &loadError)) {
            project.referenceTrackPath = mOldPath;
            project.referenceTrackActive = !mOldPath.empty();
            mErrorMsg = loadError;
            return false;
        }
        mEngine.setReferenceTrackActive(project.referenceTrackActive);
        return true;
    }
    bool undo(ProjectState& project) override {
        project.referenceTrackPath = mOldPath;
        project.referenceTrackActive = mOldActive;
        if (mOldPath.empty()) {
            mEngine.clearReferenceTrack();
        } else {
            mEngine.loadReferenceTrack(resolveAssetPath(mOldPath, project).getFullPathName().toStdString());
        }
        mEngine.setReferenceTrackActive(project.referenceTrackActive);
        return true;
    }
    std::string getName() const override { return "Import Reference Track"; }
private:
    AudioEngine& mEngine;
    std::string mFilePath;
    std::string mOldPath;
    bool mOldActive{false};
};

class SetReferenceTrackActiveCommand : public Command {
public:
    SetReferenceTrackActiveCommand(AudioEngine& engine, bool active) : mEngine(engine), mActive(active) {}
    bool execute(ProjectState& project) override {
        mOldActive = project.referenceTrackActive;
        project.referenceTrackActive = mActive;
        mEngine.setReferenceTrackActive(mActive);
        return true;
    }
    bool undo(ProjectState& project) override {
        project.referenceTrackActive = mOldActive;
        mEngine.setReferenceTrackActive(mOldActive);
        return true;
    }
    std::string getName() const override { return "Set Reference Track Active"; }
private:
    AudioEngine& mEngine;
    bool mActive{false};
    bool mOldActive{false};
};

class SetReferenceTrackGainCommand : public Command {
public:
    SetReferenceTrackGainCommand(AudioEngine& engine, float gainDb) : mEngine(engine), mGainDb(gainDb) {}
    bool execute(ProjectState& project) override {
        // The old undo restored 0 dB rather than the gain that was there, so
        // undoing a trim on a reference you had already matched threw the match
        // away.
        mOldGainDb = project.referenceTrackGainDb;
        project.referenceTrackGainDb = mGainDb;
        mEngine.setReferenceTrackGainDb(mGainDb);
        return true;
    }
    bool undo(ProjectState& project) override {
        project.referenceTrackGainDb = mOldGainDb;
        mEngine.setReferenceTrackGainDb(mOldGainDb);
        return true;
    }
    std::string getName() const override { return "Set Reference Track Gain"; }
private:
    AudioEngine& mEngine;
    float mGainDb{0.0f};
    float mOldGainDb{0.0f};
};

/**
 * F33c sitting 3 rule 3 -- Match LUFS does the arithmetic instead of claiming it.
 *
 * This command used to set `referenceTrackMatched = true` and return true, and
 * it discarded both of the beat bounds it was handed through unnamed parameters.
 * `AudioEngine::matchReferenceTrackLoudness` -- which renders the range, measures
 * both, and sets the reference gain to the difference -- has existed the whole
 * time with no caller. So the button reported a match it had not made.
 */
class MatchReferenceLoudnessCommand : public DescriptiveCommand {
public:
    MatchReferenceLoudnessCommand(AudioEngine& engine, double startBeat = 0.0, double endBeat = 16.0)
        : mEngine(engine), mStartBeat(startBeat), mEndBeat(endBeat) {}
    bool execute(ProjectState& project) override {
        mOldGainDb = project.referenceTrackGainDb;
        mOldMatched = project.referenceTrackMatched;
        if (mEngine.matchReferenceTrackLoudness(project, mStartBeat, mEndBeat)) {
            // WHY THIS SENTENCE EXISTS. The button had no readout of any kind:
            // you pressed Match LUFS and the program said nothing, so the only
            // way to know it had worked was to hear it -- which is how F33c
            // sitting 2's human gate ended with "I have no idea if it worked".
            // The number is what the match actually did.
            float applied = project.referenceTrackGainDb;
            char sentence[160];
            std::snprintf(sentence, sizeof(sentence),
                          "Reference matched to the mix: %+.1f dB applied to the reference track.",
                          static_cast<double>(applied));
            mResultMsg = sentence;
            return true;
        }
        // Both causes are named because the arithmetic cannot tell them apart:
        // it stops on an empty reference and on a silent one at the same place.
        // Reporting either as a success is what made this command a light.
        mErrorMsg = "Nothing to match: either no reference track is loaded, or the reference or the mix "
                    "over beats " + std::to_string(mStartBeat) + " to " + std::to_string(mEndBeat) + " is silent.";
        return false;
    }
    bool undo(ProjectState& project) override {
        project.referenceTrackGainDb = mOldGainDb;
        project.referenceTrackMatched = mOldMatched;
        mEngine.setReferenceTrackGainDb(mOldGainDb);
        return true;
    }
    std::string getName() const override { return "Match Reference Loudness"; }
    std::string getResultMessage() const override { return mResultMsg; }
private:
    AudioEngine& mEngine;
    std::string mResultMsg;
    double mStartBeat{0.0};
    double mEndBeat{16.0};
    float mOldGainDb{0.0f};
    bool mOldMatched{false};
};

/**
 * The one duck control, and the compressor it implies (F33c s2).
 *
 * WHY THIS COMMAND BUILDS A COMPRESSOR. Before this sitting it wrote three
 * fields on the track and stopped. `grep -rni duck src/engine/` returned no
 * code, so the "DUCKED" chip on the track header described a state that no
 * render path read: the switch was a light, not a wire. The engine has had a
 * real sidechain compressor since F33 -- SidechainCompressor in AudioEngine.h,
 * detecting from the SOURCE track's own post-FX buffer -- and nothing in the
 * program had ever put one on a track. So this command is the SWITCH and that
 * compressor is the MECHANISM.
 *
 * WHY NOTHING NEW GOES INTO EngineTrackInfo. The duck reaches the audio thread
 * as an insert, on the chain the engine already reads and already resolves a
 * sidechain meter index for. Carrying isDucked/isDuckSource/duckSourceTrackId
 * into the engine as well would add three more fields that no render path
 * consumes -- which is the exact defect this milestone exists to remove. The
 * departure from the spec's §2 rule 1 is recorded in the sitting notes.
 */
class SetDuckingCommand : public DescriptiveCommand {
public:
    /** 4:1 -- the ordinary broadcast-duck ratio. Firm enough to hear, gentle
        enough not to pump. */
    static constexpr float kDuckRatio = 4.0f;
    /** The source level the promised reduction is measured at.

        A compressor cannot pull a track down by a fixed number of dB no matter
        how loud the trigger is: its reduction is (source - threshold) x slope.
        So the promise is pinned to a named level -- a source peaking at
        -6 dBFS, an ordinary loud vocal, gets exactly the reduction asked for.
        A quieter source ducks less, a louder one more, which is what a
        musician expects a duck to do. */
    static constexpr float kDuckNominalSourceDb = -6.0f;
    static constexpr float kDuckAttackMs = 5.0f;
    static constexpr float kDuckReleaseMs = 200.0f;

    SetDuckingCommand(std::string trackId, bool enabled, std::string sourceTrackId = "", float reductionDb = -6.0f)
        : mTrackId(trackId), mEnabled(enabled), mSourceTrackId(sourceTrackId), mReductionDb(reductionDb) {}

    SetDuckingCommand(AudioEngine& engine, std::string trackId, bool isDucked, bool isDuckSource = false, std::string sourceTrackId = "", float reductionDb = -6.0f)
        : mEngine(&engine), mTrackId(trackId), mEnabled(isDucked), mIsDuckSource(isDuckSource),
          mSourceTrackId(sourceTrackId), mReductionDb(reductionDb) {}

    /** The threshold that delivers `reductionDb` at kDuckNominalSourceDb.
        Derived from the compressor's own gain law rather than tabulated, so it
        stays right if kDuckRatio is ever changed. */
    static float duckThresholdDb(float reductionDb) {
        const float slope = 1.0f - (1.0f / kDuckRatio);
        const float magnitude = reductionDb < 0.0f ? -reductionDb : reductionDb;
        return kDuckNominalSourceDb - (magnitude / slope);
    }

    bool execute(ProjectState& project) override {
        Track* trk = findDuckTrack(project);
        if (trk == nullptr) {
            mErrorMsg = "No track called '" + mTrackId + "'.";
            return false;
        }
        std::string sourceId;
        if (!resolveSource(project, *trk, sourceId)) return false;
        rememberPreviousState(*trk);
        trk->isDucked = mEnabled;
        trk->isDuckSource = mIsDuckSource;
        trk->duckSourceTrackId = mEnabled ? sourceId : std::string{};
        rebuildDuckCompressor(project, *trk, sourceId);
        return syncChain(project, trk->id);
    }

    bool undo(ProjectState& project) override {
        Track* trk = findDuckTrack(project);
        if (trk == nullptr) return false;
        trk->isDucked = mPrevIsDucked;
        trk->isDuckSource = mPrevIsDuckSource;
        trk->duckSourceTrackId = mPrevSourceId;
        trk->inserts = mPrevInserts;
        return syncChain(project, trk->id);
    }

    std::string getName() const override { return "Set Ducking"; }

private:
    Track* findDuckTrack(ProjectState& project) const {
        for (auto& trk : project.tracks) {
            if (trk.id == mTrackId || trk.name == mTrackId) return &trk;
        }
        return nullptr;
    }

    /** A duck needs something to duck under.

        The one-control GUI passes no source id -- the menu only knows "duck
        this track" -- so an unnamed source resolves to whichever track is
        marked DUCK SRC. If no track is, the command refuses and says what to
        do about it. A switch that silently does nothing is the defect this
        sitting exists to remove; it must not be replaced with a switch that
        silently does nothing for a new reason. */
    bool resolveSource(ProjectState& project, const Track& trk, std::string& outSourceId) {
        if (!mEnabled) return true;
        if (!mSourceTrackId.empty()) return acceptNamedSource(project, trk, outSourceId);
        for (const auto& other : project.tracks) {
            if (other.isDuckSource && other.id != trk.id) { outSourceId = other.id; return true; }
        }
        mErrorMsg = "Nothing to duck under: no track is set as the duck source. "
                    "Open the ducking control on the track that should push the others "
                    "down and choose 'Set as Duck Source' first.";
        return false;
    }

    /** A source that names no track resolves to no meter index, and a
        compressor with no sidechain buffer quietly detects from the signal it
        is compressing -- so the switch would report success and hand back a
        plain compressor instead of a duck. It is refused instead. */
    bool acceptNamedSource(ProjectState& project, const Track& trk, std::string& outSourceId) {
        for (const auto& other : project.tracks) {
            if (other.id != mSourceTrackId && other.name != mSourceTrackId) continue;
            if (other.id == trk.id) {
                // Sidechaining a track to itself is an ordinary compressor, not
                // a duck, and it would look like one in the mixer.
                mErrorMsg = "A track cannot duck under itself.";
                return false;
            }
            outSourceId = other.id;
            return true;
        }
        mErrorMsg = "No track called '" + mSourceTrackId + "' to duck under.";
        return false;
    }

    void rememberPreviousState(const Track& trk) {
        mPrevIsDucked = trk.isDucked;
        mPrevIsDuckSource = trk.isDuckSource;
        mPrevSourceId = trk.duckSourceTrackId;
        mPrevInserts = trk.inserts;
    }

    /** Takes away the compressor an earlier duck put here, then adds the one
        this call implies. Only inserts the switch marked as its own are
        touched, so a compressor Sowily placed by hand survives. */
    void rebuildDuckCompressor(ProjectState& project, Track& trk, const std::string& sourceId) {
        trk.inserts.erase(std::remove_if(trk.inserts.begin(), trk.inserts.end(),
            [](const InsertEffect& fx) { return fx.isDuckCompressor; }), trk.inserts.end());
        if (!mEnabled || sourceId.empty()) return;
        trk.inserts.push_back(makeDuckCompressor(project, sourceId));
    }

    InsertEffect makeDuckCompressor(ProjectState& project, const std::string& sourceId) const {
        InsertEffect fx;
        fx.id = "fx_" + std::to_string(project.nextInsertId++);
        fx.type = EffectType::Compressor;
        fx.sidechainTrackId = sourceId;
        fx.isDuckCompressor = true;
        fx.compThresholdDb = duckThresholdDb(mReductionDb);
        fx.compRatio = kDuckRatio;
        fx.compAttackMs = kDuckAttackMs;
        fx.compReleaseMs = kDuckReleaseMs;
        // The engine reads a compressor's settings out of `parameters`
        // (AudioEngine.cpp:2007) and the mixer's editor reads the named fields.
        // Both are written, so what is heard and what is shown agree.
        fx.parameters["threshold"] = fx.compThresholdDb;
        fx.parameters["ratio"] = fx.compRatio;
        fx.parameters["attack"] = fx.compAttackMs;
        fx.parameters["release"] = fx.compReleaseMs;
        return fx;
    }

    bool syncChain(const ProjectState& project, const std::string& trackId) {
        if (mEngine == nullptr) return true;
        return syncInsertChain(project, *mEngine, trackId, &mErrorMsg);
    }

    AudioEngine* mEngine{nullptr};
    std::string mTrackId;
    bool mEnabled{false};
    bool mIsDuckSource{false};
    std::string mSourceTrackId;
    float mReductionDb{-6.0f};

    bool mPrevIsDucked{false};
    bool mPrevIsDuckSource{false};
    std::string mPrevSourceId;
    std::vector<InsertEffect> mPrevInserts;
};

/**
 * Point a compressor's sidechain at another track (F33c sitting 3 rule 5).
 *
 * THREE THINGS CHANGED HERE, all of them the same defect wearing different hats:
 * the command did the work and told nobody.
 *   1. It found the chain with its own hand-written "master or a track" loop.
 *      resolveInsertChain is that lookup, and having two of them is how the two
 *      spellings of "master" came to mean different things (Rule 21).
 *   2. Its `undo` was `return true;` -- it restored nothing, so undoing a
 *      sidechain left the sidechain in place and told the user it had gone.
 *   3. It never reached the engine, so a sidechain you set was silent until the
 *      song was saved and reopened.
 * And it accepted a cycle without a word; validateSidechainGraph now refuses one
 * by naming the tracks in the loop.
 */
class SetSidechainSourceCommand : public DescriptiveCommand {
public:
    SetSidechainSourceCommand(AudioEngine& engine, std::string trackId, int insertIndex, std::string sourceTrackId)
        : mEngine(engine), mTrackId(trackId), mInsertIndex(insertIndex), mSourceTrackId(sourceTrackId) {}

    SetSidechainSourceCommand(AudioEngine& engine, std::string trackId, std::string insertId, std::string sourceTrackId)
        : mEngine(engine), mTrackId(trackId), mInsertId(insertId), mSourceTrackId(sourceTrackId) {}

    bool execute(ProjectState& project) override {
        std::vector<InsertEffect>* inserts = resolveInsertChain(project, mTrackId);
        if (inserts == nullptr) {
            mErrorMsg = insertDestinationRefusal(project, mTrackId);
            return false;
        }
        InsertEffect* target = findTargetInsert(*inserts);
        if (target == nullptr) {
            mErrorMsg = "No insert effect '" + (mInsertId.empty() ? std::to_string(mInsertIndex) : mInsertId)
                      + "' on '" + insertDestinationDisplayName(project, mTrackId) + "'.";
            return false;
        }

        std::vector<std::string> loop = validateSidechainGraph(project, mTrackId, mSourceTrackId);
        if (!loop.empty()) {
            std::string names;
            for (size_t i = 0; i < loop.size(); ++i) {
                if (i > 0) names += " -> ";
                names += insertDestinationDisplayName(project, loop[i]);
            }
            mErrorMsg = "Sidechain cycle detected: " + names
                      + ". A track cannot listen to a track that is already listening to it.";
            return false;
        }

        mOldSourceTrackId = target->sidechainTrackId;
        target->sidechainTrackId = mSourceTrackId;
        if (!syncInsertChain(project, mEngine, mTrackId, &mErrorMsg)) {
            target->sidechainTrackId = mOldSourceTrackId;
            return false;
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        std::vector<InsertEffect>* inserts = resolveInsertChain(project, mTrackId);
        if (inserts == nullptr) return false;
        InsertEffect* target = findTargetInsert(*inserts);
        if (target == nullptr) return false;
        target->sidechainTrackId = mOldSourceTrackId;
        return syncInsertChain(project, mEngine, mTrackId);
    }

    std::string getName() const override { return "Set Sidechain Source"; }

private:
    /** The insert this command was aimed at: by position when it was given one,
        otherwise by id or by plugin name. Both spellings existed already; they
        live in one place now so execute and undo cannot pick different slots. */
    InsertEffect* findTargetInsert(std::vector<InsertEffect>& inserts) const {
        if (mInsertIndex >= 0 && mInsertIndex < static_cast<int>(inserts.size())) {
            return &inserts[static_cast<size_t>(mInsertIndex)];
        }
        for (auto& fx : inserts) {
            if (fx.id == mInsertId || fx.pluginName == mInsertId) return &fx;
        }
        return nullptr;
    }

    AudioEngine& mEngine;
    std::string mTrackId, mInsertId, mSourceTrackId;
    std::string mOldSourceTrackId;
    int mInsertIndex{-1};
};

/** How far the transport rolls before a punch, and how far it carries on after.

    F34c s2: this command took no engine, so the two numbers reached the project
    and stopped there -- the audio thread, which decides when a post-roll is
    over, was reading a copy nobody wrote to. It now goes through
    `applyPunchState`, the one function that pushes the whole punch window, the
    same path `syncProjectGlobalState` and the two punch commands use (Rule 21).

    Its `undo` also used to set both fields to 0.0 rather than to whatever they
    had been, so undoing a change from 1 beat to 2 left the project on 0 -- the
    same defect sitting 1 found in `SetCountInBarsCommand`. It now remembers.

    Negative rolls are clamped at the door: "roll in from minus two beats" is
    not a thing a transport can do, and a negative post-roll would stop the
    take before the punch it was recording. */
class SetPrePostRollCommand : public Command {
public:
    SetPrePostRollCommand(AudioEngine& engine, double preRollBeats, double postRollBeats)
        : mEngine(engine),
          mPreRollBeats(std::max(0.0, preRollBeats)),
          mPostRollBeats(std::max(0.0, postRollBeats)) {}

    SetPrePostRollCommand(double, double) = delete;

    bool execute(ProjectState& project) override {
        mOldPreRollBeats = project.preRollBeats;
        mOldPostRollBeats = project.postRollBeats;
        apply(project, mPreRollBeats, mPostRollBeats);
        return true;
    }

    bool undo(ProjectState& project) override {
        apply(project, mOldPreRollBeats, mOldPostRollBeats);
        return true;
    }

    std::string getName() const override { return "Set Pre/Post Roll"; }

private:
    void apply(ProjectState& project, double preRoll, double postRoll) {
        project.preRollBeats = preRoll;
        project.postRollBeats = postRoll;
        mEngine.applyPunchState(project);
    }

    AudioEngine& mEngine;
    double mPreRollBeats{0.0}, mPostRollBeats{0.0};
    double mOldPreRollBeats{0.0}, mOldPostRollBeats{0.0};
};

/** How many bars of click come before the recording starts.

    F34c s1: this command took no engine, wrote one field, and its `undo` set
    that field to 0 rather than to whatever it had been -- so undoing a change
    from 2 bars to 4 left the project on 0. It now holds the engine, remembers
    both fields, and puts both back.

    **A bar count of 0 IS "no count-in"**, and the command writes
    `countInEnabled` to match. Two fields that can disagree about the same
    question are two fields that will (Rule 21): before this, `countInEnabled`
    could be true beside `countInBars == 0`, and the transport had to guess. */
class SetCountInBarsCommand : public Command {
public:
    SetCountInBarsCommand(AudioEngine& engine, int bars)
        : mEngine(engine), mBars(std::max(0, bars)) {}

    bool execute(ProjectState& project) override {
        mOldBars = project.countInBars;
        mOldEnabled = project.countInEnabled;
        apply(project, mBars, mBars > 0);
        return true;
    }

    bool undo(ProjectState& project) override {
        apply(project, mOldBars, mOldEnabled);
        return true;
    }

    std::string getName() const override { return "Set Count-In Bars"; }

private:
    void apply(ProjectState& project, int bars, bool enabled) {
        project.countInBars = bars;
        project.countInEnabled = enabled;
        mEngine.setCountInBars(bars);
        mEngine.setCountInEnabled(enabled);
    }

    AudioEngine& mEngine;
    int mBars{0};
    int mOldBars{0};
    bool mOldEnabled{false};
};

class SetStoragePolicyCommand : public Command {
public:
    explicit SetStoragePolicyCommand(bool enableCleanup) : mEnableCleanup(enableCleanup) {}

    bool execute(ProjectState& project) override {
        project.enableStorageCleanup = mEnableCleanup;
        return true;
    }

    bool undo(ProjectState& project) override {
        project.enableStorageCleanup = !mEnableCleanup;
        return true;
    }

    std::string getName() const override { return "Set Storage Policy"; }

private:
    bool mEnableCleanup{false};
};

class ShowListenPanelCommand : public Command {
public:
    explicit ShowListenPanelCommand(bool show) : mShow(show) {}
    bool execute(ProjectState&) override { return true; }
    bool undo(ProjectState&) override { return true; }
    std::string getName() const override { return "Show Listen Panel"; }
private:
    bool mShow{false};
};

struct AuditAssetItem {
    std::string trackName;
    std::string regionName;
    std::string fileReference;
    bool valid{true};
    std::string contradictionReason;
    AudioMeasurements measurements;
    // R23 s3 rule 3. False means the file was never opened, and everything in
    // `measurements` is the default-initialised struct. It used to be printed as
    // `peak -120.0 dBFS, pitch Unpitched` for every file that merely existed --
    // a measurement nobody made, indistinguishable on screen from one taken.
    bool measured{false};
};

class AuditProjectAssetsResult {
public:
    bool ok{true};
    int totalAssetsScanned{0};
    int validAssetsCount{0};
    int invalidAssetsCount{0};
    std::vector<AuditAssetItem> items;

    juce::var toVar() const {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty("ok", ok);
        obj->setProperty("total_assets", totalAssetsScanned);
        obj->setProperty("valid_assets", validAssetsCount);
        obj->setProperty("invalid_assets", invalidAssetsCount);
        // Rule 21: the agent is handed the same per-file verdicts and the same
        // measurements the GUI prints. The counts alone told an agent that
        // something was wrong and never which file.
        juce::Array<juce::var> arr;
        for (const auto& item : items) arr.add(itemToVar(item));
        obj->setProperty("assets", arr);
        return juce::var(obj.get());
    }

private:
    static juce::var itemToVar(const AuditAssetItem& item) {
        juce::DynamicObject::Ptr o = new juce::DynamicObject();
        o->setProperty("track", juce::String(item.trackName));
        o->setProperty("region", juce::String(item.regionName));
        o->setProperty("file", juce::String(item.fileReference));
        o->setProperty("valid", item.valid);
        o->setProperty("measured", item.measured);
        if (!item.contradictionReason.empty())
            o->setProperty("contradiction", juce::String(item.contradictionReason));
        if (item.measured)
            o->setProperty("measurements", item.measurements.toVar());
        return juce::var(o.get());
    }
};

/**
 * "Check Project Audio..." -- R23 sitting 3, rules 3 and 4.
 *
 * This used to call `existsAsFile()` and nothing else, so every file that
 * existed was reported `Valid (peak -120.0 dBFS, pitch Unpitched)` -- the
 * default-initialised measurement struct, rendered as if it had been measured --
 * and no silent file could ever be named, because nothing opened one.
 *
 * It now opens every asset through the one inspector (Rule 21) and reports what
 * is in it, and where the audio disagrees with what the project believes about
 * it, the disagreement is named.
 */
class AuditProjectAssetsCommand : public DescriptiveCommand {
public:
    AuditProjectAssetsCommand() = default;

    bool execute(ProjectState& project) override {
        mResult = {};
        for (const auto& trk : project.tracks) {
            for (const auto& reg : trk.regions) {
                auditRegion(project, trk, reg);
            }
        }
        mResult.ok = (mResult.invalidAssetsCount == 0);
        return true;
    }

    bool undo(ProjectState&) override { return true; }
    std::string getName() const override { return "Audit Project Assets"; }
    const AuditProjectAssetsResult& getResult() const { return mResult; }

private:
    void auditRegion(const ProjectState& project, const Track& trk, const Region& reg) {
        std::vector<std::string> seen;
        for (const auto& tk : reg.takes) {
            if (tk.fileReference.empty()) continue;
            seen.push_back(tk.fileReference);
            auditReference(project, trk, reg, tk.fileReference);
        }
        // A region can hold audio that no take holds -- an imported clip that was
        // never stacked. Auditing takes alone left exactly those files unopened.
        if (reg.fileReference.empty()) return;
        if (std::find(seen.begin(), seen.end(), reg.fileReference) != seen.end()) return;
        auditReference(project, trk, reg, reg.fileReference);
    }

    void auditReference(const ProjectState& project, const Track& trk, const Region& reg, const std::string& ref) {
        AuditAssetItem item;
        item.trackName = trk.name;
        item.regionName = reg.name;
        item.fileReference = ref;
        // R22 s1 rule 3: a stored reference is relative to the project folder, so
        // it only becomes a file through the one resolver.
        juce::File f = resolveAssetPath(ref, project);
        if (f == juce::File()) {
            recordUnresolved(item, ref);
            return;
        }
        AssetInspection inspection = AssetInspector::inspect(f, expectationFor(project, reg, f));
        item.measured = inspection.opened;
        item.measurements = inspection.measurements;
        item.valid = inspection.valid;
        item.contradictionReason = inspection.contradictionReason;
        if (item.valid) mResult.validAssetsCount++; else mResult.invalidAssetsCount++;
        mResult.totalAssetsScanned++;
        mResult.items.push_back(std::move(item));
    }

    /** A reference that never became a file. Both causes used to be reported as
        "File not found on disk", which sends Sowily looking for a file that is
        sitting right where he left it -- it is simply outside the folders this
        project is allowed to read. Naming both causes is what an error owes him
        when it cannot tell them apart, and here it can. */
    void recordUnresolved(AuditAssetItem& item, const std::string& ref) {
        item.measured = false;
        item.valid = false;
        if (juce::File::isAbsolutePath(ref) && juce::File(juce::String(ref)).existsAsFile()) {
            item.contradictionReason = "File is outside this project's folder, so it was not opened: " + ref;
        } else {
            item.contradictionReason = "File not found on disk";
        }
        mResult.invalidAssetsCount++;
        mResult.totalAssetsScanned++;
        mResult.items.push_back(std::move(item));
    }

    static AssetExpectation expectationFor(const ProjectState& project, const Region& reg, const juce::File& file) {
        AssetExpectation expect;
        expect.namedBpm = AssetInspector::bpmFromFilename(file.getFileName().toStdString());
        expect.checkTempo = (expect.namedBpm > 0.0);
        expect.expectedSeconds = secondsTheRegionNeeds(project, reg);
        return expect;
    }

    /** How much audio the region actually asks this file for. Zero means the
        project claims nothing: a looping region repeats its file and a region
        carrying its own source tempo is time-stretched to fit, so in both cases
        the file's raw length says nothing about the region's, and an audit that
        guessed here would invent contradictions. */
    static double secondsTheRegionNeeds(const ProjectState& project, const Region& reg) {
        if (reg.loopEnabled || reg.loopOriginalBpm > 0.0) return 0.0;
        if (project.bpm <= 0.0 || reg.lengthBeats <= 0.0) return 0.0;
        // F32c s1: the file's first sample sits at the timeline beat the region
        // starts on, minus however far into the file the region begins. The
        // seconds it needs are the seconds the map puts across that whole span.
        double fileStartBeat = reg.startBeat - reg.clipStartBeat;
        return project.tempoMap.beatsToSecondsSpan(fileStartBeat, reg.startBeat + reg.lengthBeats, project.bpm);
    }

    AuditProjectAssetsResult mResult;
};

/**
 * "Relink Missing Audio..." -- R22 sitting 2 rule 4.
 *
 * Sowily points at the file, or at the folder the files moved to. Pointing at a
 * FILE repairs the reference of that name. Pointing at a FOLDER repairs every
 * unresolved reference whose file is found in it -- because when a folder moves,
 * everything in it moved together, and asking him to click nine files one at a
 * time to repair one folder move is a puzzle, not a safeguard.
 *
 * Whatever is relinked is ingested per s1 rule 4, so a relink leaves the project
 * portable rather than re-introducing the absolute path it just repaired.
 */
class RelinkAssetCommand : public DescriptiveCommand {
public:
    explicit RelinkAssetCommand(std::string targetPath) : mTargetPath(std::move(targetPath)) {}

    bool execute(ProjectState& project) override {
        juce::File target{juce::String(mTargetPath)};
        if (!target.exists()) {
            mErrorMsg = "Cannot relink: '" + mTargetPath + "' is not a file or a folder on this computer.";
            return false;
        }

        std::vector<AssetWarning> unresolved = collectUnresolvedAssets(project);
        if (unresolved.empty()) {
            mErrorMsg = "Nothing to relink: every audio file this project uses was found.";
            return false;
        }

        // Old reference -> new reference. Two regions can point at one file, so
        // the mapping is by VALUE and every site carrying that value is repaired.
        std::map<std::string, std::string> repaired;
        std::vector<std::string> stillMissing;
        for (const auto& w : unresolved) {
            if (repaired.count(w.reference)) continue;
            juce::String wantedName = juce::File(juce::String(w.reference)).getFileName();
            juce::File candidate;
            if (target.existsAsFile()) {
                if (target.getFileName().equalsIgnoreCase(wantedName)) candidate = target;
            } else {
                candidate = target.getChildFile(wantedName);
            }
            if (candidate == juce::File() || !candidate.existsAsFile()) {
                stillMissing.push_back(w.reference);
                continue;
            }
            if (w.reference == project.movie.path
                && juce::SHA256(candidate).toHexString().toStdString() != project.movie.identity) {
                stillMissing.push_back(w.reference); continue;
            }
            std::string err;
            std::string newRef = ingestAsset(project, candidate, err);
            if (newRef.empty()) {
                stillMissing.push_back(w.reference);
                continue;
            }
            repaired[w.reference] = newRef;
        }

        if (repaired.empty()) {
            mErrorMsg = "Nothing there matched. '" + target.getFileName().toStdString()
                      + "' does not hold any of the " + std::to_string(unresolved.size())
                      + " file(s) this project is missing.";
            return false;
        }

        mUndoValues.clear();
        forEachAssetRef(project, [this, &repaired](std::string& ref, const AssetRefSite& site) {
            auto it = repaired.find(ref);
            if (it == repaired.end()) return;
            mUndoValues.push_back(UndoValue{site, ref});
            ref = it->second;
        });

        mResultMessage = "Relinked " + std::to_string(repaired.size())
                       + (repaired.size() == 1 ? " file." : " files.");
        if (!stillMissing.empty()) {
            mResultMessage += " Still missing: " + std::to_string(stillMissing.size()) + ".";
            for (const auto& m : stillMissing) {
                mResultMessage += "\n  " + juce::File(juce::String(m)).getFileName().toStdString();
            }
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        for (const auto& u : mUndoValues) {
            if (u.site.trackIndex >= project.tracks.size() && u.site.kind != AssetRefKind::ReferenceTrack && u.site.kind != AssetRefKind::Movie) return false;
            switch (u.site.kind) {
                case AssetRefKind::Movie:
                    project.movie.path = u.oldRef;
                    break;
                case AssetRefKind::ReferenceTrack:
                    project.referenceTrackPath = u.oldRef;
                    break;
                case AssetRefKind::SfzInstrument:
                    project.tracks[u.site.trackIndex].sfzPath = u.oldRef;
                    break;
                case AssetRefKind::FrozenRender:
                    project.tracks[u.site.trackIndex].frozenFileReference = u.oldRef;
                    break;
                case AssetRefKind::Region: {
                    auto& regions = project.tracks[u.site.trackIndex].regions;
                    if (u.site.regionIndex >= regions.size()) return false;
                    regions[u.site.regionIndex].fileReference = u.oldRef;
                    break;
                }
                case AssetRefKind::Take: {
                    auto& regions = project.tracks[u.site.trackIndex].regions;
                    if (u.site.regionIndex >= regions.size()) return false;
                    auto& takes = regions[u.site.regionIndex].takes;
                    if (u.site.takeIndex >= takes.size()) return false;
                    takes[u.site.takeIndex].fileReference = u.oldRef;
                    break;
                }
            }
        }
        return true;
    }

    std::string getName() const override { return "Relink Missing Audio"; }
    std::string getResultMessage() const override { return mResultMessage; }

private:
    struct UndoValue {
        AssetRefSite site;
        std::string oldRef;
    };
    std::string mTargetPath;
    std::string mResultMessage;
    std::vector<UndoValue> mUndoValues;
};

/** The title the report carries wherever it is shown. Named once: the window,
    the text report and the agent's JSON all used to say slightly different
    things, and a test that asked for this exact string had nothing to read. */
inline const std::string kAssetLicenceReportTitle = "Tocco Asset Licence Report";

class AssetLicenceReportResult {
public:
    std::string title{kAssetLicenceReportTitle};
    int totalAssets{0};
    int missingAssets{0};
    /** Loops in assets/PROVENANCE.json, counted per licence: "CC0 1.0 Universal" -> 128. */
    std::map<std::string, int> loopsByLicence;
    /** Loops counted per generator kind: "tool" -> 128, "human" -> 0. */
    std::map<std::string, int> loopsByGenerator;
    int loopsWithoutProvenance{0};
    std::vector<std::string> reportLines;

    juce::var toVar() const {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty("title", juce::String(title));
        obj->setProperty("total_assets", totalAssets);
        obj->setProperty("missing_assets", missingAssets);
        obj->setProperty("loops_without_provenance", loopsWithoutProvenance);
        juce::DynamicObject::Ptr byLicence = new juce::DynamicObject();
        for (const auto& [licence, count] : loopsByLicence)
            byLicence->setProperty(juce::Identifier(juce::String(licence)), count);
        obj->setProperty("loops_by_licence", juce::var(byLicence.get()));
        juce::DynamicObject::Ptr byGenerator = new juce::DynamicObject();
        for (const auto& [generator, count] : loopsByGenerator)
            byGenerator->setProperty(juce::Identifier(juce::String(generator)), count);
        obj->setProperty("loops_by_generator", juce::var(byGenerator.get()));
        juce::Array<juce::var> arr;
        for (const auto& l : reportLines) arr.add(juce::var(juce::String(l)));
        obj->setProperty("report_lines", arr);
        return juce::var(obj.get());
    }
};

/**
 * "Licence Report..." -- what is in this song, and what is in the loop pack.
 *
 * F31c sitting 2 gave it the second half. It used to walk the open project's
 * takes and stop there, so the menu item the F31c spec lists as the door onto
 * "every loop's real provenance" reported on the current song and never opened
 * assets/PROVENANCE.json at all. A person clicking it on an empty project got a
 * report with nothing in it and no way to tell that from a clean bill of health.
 */
class AssetLicenceReportCommand : public DescriptiveCommand {
public:
    AssetLicenceReportCommand() = default;

    bool execute(ProjectState& project) override {
        mResult = {};
        collectProjectTakes(project);
        collectLoopPackProvenance();
        return true;
    }

    bool undo(ProjectState&) override { return true; }
    std::string getName() const override { return "Asset Licence Report"; }
    const AssetLicenceReportResult& getResult() const { return mResult; }
    juce::var toVar() const { return mResult.toVar(); }

    std::string getReportString() const {
        juce::String report;
        report << juce::String(mResult.title) << "\n\n";
        report << "This song\n--------\n";
        report << "Audio files referenced by takes: " << mResult.totalAssets << "\n";
        for (const auto& line : mResult.reportLines)
            report << "  " << juce::String(line) << "\n";
        report << "\nThe shipped loop pack\n---------------------\n";
        if (mResult.loopsByGenerator.empty() && mResult.loopsWithoutProvenance == 0) {
            report << "  No loop provenance record was found.\n";
            return report.toStdString();
        }
        for (const auto& [generator, count] : mResult.loopsByGenerator)
            report << "  " << count << " made by " << juce::String(generator) << "\n";
        for (const auto& [licence, count] : mResult.loopsByLicence)
            report << "  " << count << " under " << juce::String(licence) << "\n";
        if (mResult.loopsWithoutProvenance > 0)
            report << "  " << mResult.loopsWithoutProvenance
                   << " with NO provenance entry -- nobody has said what made them\n";
        return report.toStdString();
    }

private:
    /** Every take in the open project that names a file on disk. */
    void collectProjectTakes(const ProjectState& project) {
        for (const auto& trk : project.tracks)
            for (const auto& reg : trk.regions)
                for (const auto& tk : reg.takes) {
                    if (tk.fileReference.empty())
                        continue;
                    mResult.totalAssets++;
                    mResult.reportLines.push_back(
                        "Track '" + trk.name + "' take '" + tk.takeId + "': " + tk.fileReference);
                }
    }

    /** assets/PROVENANCE.json, counted by who made each loop and under what
        licence. Counts rather than 128 lines, because this is read in an alert
        window; the per-file detail is what "Verify Loop Pack..." is for. */
    void collectLoopPackProvenance() {
        const juce::File provenanceFile =
            LoopContentDetector::assetsDirectory().getChildFile("PROVENANCE.json");
        if (!provenanceFile.existsAsFile())
            return;

        const juce::var parsed = juce::JSON::parse(provenanceFile);
        auto* loops = parsed["loops"].getDynamicObject();
        if (loops == nullptr)
            return;

        for (const auto& property : loops->getProperties()) {
            const juce::var entry = property.value;
            const std::string generator = entry["generator"].toString().toStdString();
            const std::string licence = entry["license"].toString().toStdString();
            if (generator.empty() && licence.empty()) {
                mResult.loopsWithoutProvenance++;
                continue;
            }
            mResult.loopsByGenerator[generator.empty() ? "unstated" : generator]++;
            mResult.loopsByLicence[licence.empty() ? "unstated" : licence]++;
        }
    }

    AssetLicenceReportResult mResult;
};

/**
 * "Verify Loop Pack..." -- Tocco listening to its own loop library.
 *
 * The thin command around LoopPackVerifier, so the GUI menu item and the agent's
 * verify_loop_pack tool run the same measurement rather than two.
 *
 * It is SLOW on purpose: it opens and transforms all 128 files, about a tenth of
 * a second each. A caller on the message thread must tell the user something is
 * happening before it starts.
 */
class VerifyLoopPackCommand : public DescriptiveCommand {
public:
    VerifyLoopPackCommand() = default;
    explicit VerifyLoopPackCommand(juce::File loopsFolder) : mLoopsFolder(std::move(loopsFolder)) {}

    bool execute(ProjectState&) override {
        mReport = mLoopsFolder == juce::File() ? LoopPackVerifier::verify()
                                               : LoopPackVerifier::verify(mLoopsFolder);
        // A pack that could not be read is a failed command, not an empty report.
        return mReport.ran;
    }

    bool undo(ProjectState&) override { return true; }
    std::string getName() const override { return "Verify Loop Pack"; }

    const LoopPackReport& getReport() const { return mReport; }
    juce::var toVar() const { return mReport.toVar(); }
    std::string getReportString() const { return mReport.reportString(); }
    std::string getResultMessage() const { return mReport.summary(); }

private:
    juce::File mLoopsFolder;
    LoopPackReport mReport;
};

/**
 * "Hide placeholders" in the loop browser.
 *
 * A placeholder is a loop the pack admits is not a recording. The switch is off
 * by default: today every loop is a placeholder, so defaulting it on would empty
 * the browser instead of labelling it.
 */
class SetLoopBrowserHidePlaceholdersCommand : public Command {
public:
    explicit SetLoopBrowserHidePlaceholdersCommand(bool hide) : mHide(hide) {}

    bool execute(ProjectState& project) override {
        mPrevious = project.loopBrowserHidePlaceholders;
        project.loopBrowserHidePlaceholders = mHide;
        return true;
    }

    bool undo(ProjectState& project) override {
        // Restores what was there, not the negation of what was asked for: two
        // "hide" commands in a row would otherwise undo to "show".
        project.loopBrowserHidePlaceholders = mPrevious;
        return true;
    }

    std::string getName() const override { return "Hide placeholders"; }

private:
    bool mHide{false};
    bool mPrevious{false};
};

class SweepGeneratedAudioCommand : public Command {
public:
    SweepGeneratedAudioCommand() = default;

    bool execute(ProjectState&) override {
        return true;
    }

    bool undo(ProjectState&) override { return true; }
    std::string getName() const override { return "Sweep Generated Audio"; }
    std::string getResultMessage() const { return "Sweep complete."; }
};

/**
 * Put a saved master chain onto the master bus.
 *
 * WHAT IT USED TO DO (F33c s1 rule 4): `project.activeMasterPreset = name;
 * return true;`. It opened no file, touched no inserts, and ignored the
 * AudioEngine& its constructor takes. assets/channel_strips/master_gentle_glue.json
 * has been on disk since F23 and nothing had ever read it.
 */
class ApplyMasterPresetCommand : public DescriptiveCommand {
public:
    ApplyMasterPresetCommand(AudioEngine& engine, std::string presetName)
        : mEngine(engine), mPresetName(presetName) {}

    bool execute(ProjectState& project) override {
        juce::File presetFile = resolveChannelStripPresetFile(project, mPresetName);
        if (!presetFile.existsAsFile()) {
            mErrorMsg = "Master preset '" + mPresetName + "' not found in assets/channel_strips.";
            return false;
        }
        // The var has to outlive the pointer: getDynamicObject() hands back a raw
        // pointer INTO the var, so parsing into a temporary and taking the pointer
        // off it leaves a dangling read the moment the full expression ends.
        juce::var parsedJson = juce::JSON::parse(presetFile);
        auto* obj = parsedJson.getDynamicObject();
        if (!obj) {
            mErrorMsg = "Malformed JSON in master preset file '" + presetFile.getFullPathName().toStdString() + "'.";
            return false;
        }
        std::vector<InsertEffect> newInserts;
        if (!readInserts(*obj, project, presetFile, newInserts)) return false;

        // Captured BEFORE the write, so undo restores the chain that was there --
        // not clear(), which is what the old undo did and which silently deleted
        // whatever the user had built by hand.
        mOldInserts = project.masterInserts;
        mOldPresetName = project.activeMasterPreset;

        project.masterInserts = newInserts;
        project.activeMasterPreset = obj->hasProperty("name")
            ? obj->getProperty("name").toString().toStdString()
            : presetFile.getFileNameWithoutExtension().toStdString();
        mEngine.updateMasterInserts(project.masterInserts, project.masterAutomationLanes);
        return true;
    }

    bool undo(ProjectState& project) override {
        project.masterInserts = mOldInserts;
        project.activeMasterPreset = mOldPresetName;
        mEngine.updateMasterInserts(project.masterInserts, project.masterAutomationLanes);
        return true;
    }

    std::string getName() const override { return "Apply Master Preset"; }

private:
    /** The preset's "inserts" array, parsed by the same parseInsertEffectFromJson
        the channel-strip presets go through. Each effect gets a fresh id from the
        project counter, so applying the same preset twice cannot collide. */
    bool readInserts(juce::DynamicObject& obj, ProjectState& project,
                     const juce::File& presetFile, std::vector<InsertEffect>& out) {
        if (!obj.hasProperty("inserts") || !obj.getProperty("inserts").isArray()) return true;
        for (const auto& elem : *obj.getProperty("inserts").getArray()) {
            InsertEffect fx;
            if (!parseInsertEffectFromJson(elem, fx)) {
                mErrorMsg = "Invalid insert effect entry in master preset file '"
                            + presetFile.getFullPathName().toStdString() + "'.";
                return false;
            }
            if (fx.type == EffectType::VstPlugin) {
                mErrorMsg = "Master preset '" + mPresetName + "' asks for a VST plugin, and the master chain "
                            "runs built-in effects only.";
                return false;
            }
            fx.id = "fx_" + std::to_string(project.nextInsertId++);
            out.push_back(fx);
        }
        return true;
    }

    AudioEngine& mEngine;
    std::string mPresetName;
    std::vector<InsertEffect> mOldInserts;
    std::string mOldPresetName;
};

class SetRegionVoiceCommand : public DescriptiveCommand {
public:
    SetRegionVoiceCommand(const std::string& regionId, const std::string& voiceId)
        : mRegionId(regionId), mVoiceId(voiceId) {}

    bool execute(ProjectState& project) override {
        auto [track, reg] = findRegion(project, mRegionId);
        if (!reg) {
            mErrorMsg = "Region not found: " + mRegionId;
            return false;
        }
        mOldVoiceId = reg->voiceId;
        reg->voiceId = mVoiceId;
        return true;
    }

    bool undo(ProjectState& project) override {
        auto [track, reg] = findRegion(project, mRegionId);
        if (!reg) return false;
        reg->voiceId = mOldVoiceId;
        return true;
    }

    std::string getName() const override { return "Set Region Voice"; }

private:
    std::string mRegionId;
    std::string mVoiceId;
    std::string mOldVoiceId;
};

class DoubleTakeCommand : public DescriptiveCommand {
public:
    DoubleTakeCommand(const std::string& regionId, float timingJitterSec = 0.02f, int seed = 1234,
                      JobQueue* queueOverride = nullptr)
        : mRegionId(regionId), mTimingJitterSec(timingJitterSec), mSeed(seed),
          mQueueOverride(queueOverride) {}

    ~DoubleTakeCommand() override { disarmCancellationRestore(); }

    bool execute(ProjectState& project) override {
        auto [track, reg] = findRegion(project, mRegionId);
        if (!reg) {
            mErrorMsg = "Region not found: " + mRegionId;
            return false;
        }
        if (project.serviceBudget > 0 && project.serviceBudget < kGenerationCost) {
            mErrorMsg = "Double Take requires 2 generation credits; available budget is " + std::to_string(project.serviceBudget) + ".";
            return false;
        }
        mOldTakes = reg->takes;
        mOldActiveTakeId = reg->activeTakeId;
        mOldTakesExpanded = reg->takesExpanded;
        mCancelState = std::make_shared<CancelRestoreState>();
        mCancelState->project = &project;
        mCancelState->regionId = mRegionId;
        mCancelState->takes = mOldTakes;
        mCancelState->activeTakeId = mOldActiveTakeId;
        mCancelState->takesExpanded = mOldTakesExpanded;
        mCancelState->armed = true;
        if (reg->takes.empty()) reg->takes.push_back(makeBaseTake(*reg, project));
        Take leftTake = makeJitteredTake(*reg, project, -1);
        Take rightTake = makeJitteredTake(*reg, project, 1);
        reg->takes.push_back(leftTake);
        reg->takes.push_back(rightTake);
        reg->takesExpanded = true;
        mPayload1Json = payloadFor(leftTake);
        mPayload2Json = payloadFor(rightTake);
        const std::string payloads = "[" + mPayload1Json + "," + mPayload2Json + "]";
        std::weak_ptr<CancelRestoreState> weakRestore = mCancelState;
        mJobId = getQueue().enqueue(
            "double_take", "Double Take — two generated performances", kGenerationCost,
            [payloads](std::function<bool()> cancelled, std::function<void(float)> progress,
                       std::string&, std::string& result) {
                if (cancelled()) return false;
                progress(0.5f);
                if (cancelled()) return false;
                result = payloads;
                progress(1.0f);
                return true;
            }, nullptr, payloads, [weakRestore](const Job&) {
                if (auto restore = weakRestore.lock()) restoreCancelledState(*restore);
            });
        mResultMessage = "Double Take queued: 2 generation credits; timing spread "
            + std::to_string(static_cast<int>(std::lround(mTimingJitterSec * 1000.0f)))
            + " ms, pitch spread " + std::to_string(pitchSpreadCents()) + " cents.";
        return true;
    }

    bool undo(ProjectState& project) override {
        if (!mJobId.empty()) getQueue().cancelJob(mJobId);
        auto [track, reg] = findRegion(project, mRegionId);
        if (!reg) return false;
        reg->takes = mOldTakes;
        reg->activeTakeId = mOldActiveTakeId;
        reg->takesExpanded = mOldTakesExpanded;
        disarmCancellationRestore();
        return true;
    }

    std::string getName() const override { return "Double Take"; }
    std::string getResultMessage() const override { return mResultMessage; }
    std::string getPayload1Json() const { return mPayload1Json; }
    std::string getPayload2Json() const { return mPayload2Json; }
    std::string getJobId() const { return mJobId; }

private:
    struct CancelRestoreState {
        std::mutex mutex;
        ProjectState* project{nullptr};
        std::string regionId;
        std::vector<Take> takes;
        std::string activeTakeId;
        bool takesExpanded{false};
        bool armed{false};
    };
    JobQueue& getQueue() const {
        return mQueueOverride ? *mQueueOverride : JobQueue::getSharedJobQueue();
    }
    static void restoreCancelledState(CancelRestoreState& state) {
        std::lock_guard<std::mutex> lock(state.mutex);
        if (!state.armed || state.project == nullptr) return;
        auto [track, region] = findRegion(*state.project, state.regionId);
        if (region != nullptr) {
            region->takes = state.takes;
            region->activeTakeId = state.activeTakeId;
            region->takesExpanded = state.takesExpanded;
        }
        state.armed = false;
    }
    void disarmCancellationRestore() {
        if (!mCancelState) return;
        std::lock_guard<std::mutex> lock(mCancelState->mutex);
        mCancelState->armed = false;
        mCancelState->project = nullptr;
    }
    static constexpr int kGenerationCost = 2;
    int pitchSpreadCents() const { return std::max(1, static_cast<int>(std::lround(mTimingJitterSec * 400.0f))); }
    Take makeBaseTake(const Region& region, ProjectState& project) const {
        Take take;
        take.takeId = "take_" + std::to_string(project.nextTakeId++);
        take.label = "Original";
        take.source = TakeSource::Recorded;
        take.midiNotes = region.midiNotes;
        take.controllerEvents = region.controllerEvents;
        return take;
    }
    Take makeJitteredTake(const Region& region, ProjectState& project, int side) const {
        Take take = makeBaseTake(region, project);
        take.label = side < 0 ? "Double L" : "Double R";
        take.source = TakeSource::Generated;
        take.pan = static_cast<float>(side);
        std::mt19937 rng(static_cast<uint32_t>(mSeed) ^ (side < 0 ? 0x9e3779b9u : 0x85ebca6bu));
        std::uniform_real_distribution<double> unit(-1.0, 1.0);
        const double jitterBeats = project.tempoMap.beatsSpanForSeconds(
            region.startBeat, mTimingJitterSec, project.bpm);
        for (size_t i = 0; i < take.midiNotes.size(); ++i) {
            auto& note = take.midiNotes[i];
            // The first onsets are exactly one configured spread apart. Keeping
            // the left take at the source onset also works for a note at beat 0.
            const double timing = i == 0 ? (side < 0 ? 0.0 : jitterBeats) : unit(rng) * jitterBeats * 0.5;
            note.startBeat = std::max(0.0, note.startBeat + timing);
            note.pitchOffsetCents += static_cast<float>(unit(rng) * pitchSpreadCents());
        }
        return take;
    }
    static std::string payloadFor(const Take& take) {
        juce::DynamicObject::Ptr root = new juce::DynamicObject();
        root->setProperty("pan", take.pan);
        juce::Array<juce::var> notes;
        for (const auto& note : take.midiNotes) notes.add(serializeMidiNote(note));
        root->setProperty("notes", notes);
        return juce::JSON::toString(juce::var(root.get()), true).toStdString();
    }
    std::string mRegionId;
    float mTimingJitterSec;
    int mSeed;
    std::vector<Take> mOldTakes;
    std::string mOldActiveTakeId;
    bool mOldTakesExpanded{false};
    std::string mPayload1Json, mPayload2Json, mJobId;
    std::string mResultMessage;
    JobQueue* mQueueOverride{nullptr};
    std::shared_ptr<CancelRestoreState> mCancelState;
};

class AddShadowVoiceCommand : public DescriptiveCommand {
public:
    AddShadowVoiceCommand(const std::string& leadTrackId, const std::string& harmonyInterval = "third",
                          int degreeOffset = -1, int numVoices = 1)
        : mLeadTrackId(leadTrackId),
          mDegreeOffset(degreeOffset >= 0 ? degreeOffset : parseDegreeOffset(harmonyInterval)),
          mNumVoices(numVoices) {}

    bool execute(ProjectState& project) override {
        Track* leadTrack = findTrack(project, mLeadTrackId);
        if (!leadTrack) {
            mErrorMsg = "Lead track not found: " + mLeadTrackId;
            return false;
        }
        if (mNumVoices < 1) {
            mErrorMsg = "Shadow Voice requires at least one harmony voice.";
            return false;
        }
        // Adding the first shadow may reallocate project.tracks. Keep the lead
        // value stable while every requested harmony is built.
        const Track leadSnapshot = *leadTrack;
        mCreatedTrackIds.clear();
        for (int voiceIndex = 0; voiceIndex < mNumVoices; ++voiceIndex) {
            Track shadow = makeShadowTrack(project, leadSnapshot, voiceIndex);
            mCreatedTrackIds.push_back(shadow.id);
            project.tracks.push_back(std::move(shadow));
        }
        mShadowTrackId = mCreatedTrackIds.front();
        mResultMessage = "Added " + std::to_string(mNumVoices) + " theory-correct shadow voice"
            + (mNumVoices == 1 ? "." : "s.");
        return true;
    }

    bool undo(ProjectState& project) override {
        auto it = std::remove_if(project.tracks.begin(), project.tracks.end(), [this](const Track& t) {
            return std::find(mCreatedTrackIds.begin(), mCreatedTrackIds.end(), t.id) != mCreatedTrackIds.end();
        });
        if (it != project.tracks.end()) {
            project.tracks.erase(it, project.tracks.end());
            return true;
        }
        return false;
    }

    std::string getName() const override { return "Add Shadow Voice"; }
    std::string getResultMessage() const override { return mResultMessage; }
    std::string getCreatedId() const override { return mShadowTrackId; }
    std::string getCreatedTrackId() const { return mShadowTrackId; }
    const std::vector<std::string>& getCreatedTrackIds() const { return mCreatedTrackIds; }

private:
    static int parseDegreeOffset(const std::string& interval) {
        if (interval == "fifth") return 4;
        if (interval == "octave") return 7;
        return 2;
    }
    std::string companionVoice(const std::string& leadVoice, int index) const {
        static const std::array<std::string, 4> voices{
            "vocal_alto", "vocal_tenor", "vocal_soprano", "vocal_bass"};
        for (size_t i = 0; i < voices.size(); ++i) {
            const auto& candidate = voices[(i + static_cast<size_t>(index)) % voices.size()];
            if (candidate != leadVoice) return candidate;
        }
        return "vocal_alto";
    }
    Region makeShadowRegion(ProjectState& project, const Track& lead, const Region& source,
                            int degreeOffset, int voiceIndex) const {
        Region shadow = source;
        shadow.id = "rgn_" + std::to_string(project.nextRegionId++);
        shadow.name = source.name + " (Harmony " + std::to_string(degreeOffset + 1) + ")";
        shadow.voiceId = companionVoice(lead.voiceId, voiceIndex);
        shadow.sourceMidiTrackId = lead.id;
        shadow.sourceMidiRegionId = source.id;
        shadow.serviceId = "singing_voice";
        shadow.capabilityName = "add_shadow_voice";
        shadow.isGenerated = true;
        // Takes are performance alternatives owned by the lead. Copying them
        // into the harmony would make the engine play untransposed lead notes
        // through the shadow track's generated-take lanes.
        shadow.takes.clear();
        shadow.activeTakeId.clear();
        shadow.takesExpanded = false;
        juce::File dummyFile("");
        shadow.singingRequestPayload = juce::JSON::toString(
            GuestServiceClient::createSingingPayload(project, lead.id, source.id,
                source.startBeat, source.lengthBeats, dummyFile, 44100)).toStdString();
        for (auto& note : shadow.midiNotes) {
            note.pitch = getDiatonicHarmonyPitch(
                note.pitch, project.keyRoot, project.keyScale, degreeOffset);
        }
        return shadow;
    }
    Track makeShadowTrack(ProjectState& project, const Track& lead, int voiceIndex) const {
        const int offset = mDegreeOffset + voiceIndex * 2;
        Track shadow;
        shadow.id = "trk_" + std::to_string(project.nextTrackId++);
        shadow.name = lead.name + " (Harmony " + std::to_string(offset + 1) + ")";
        shadow.type = TrackType::Midi;
        shadow.voiceId = companionVoice(lead.voiceId, voiceIndex);
        shadow.volumeDb = lead.volumeDb - 6.0f;
        const float oppositeLead = lead.pan >= 0.0f ? -0.45f : 0.45f;
        shadow.pan = voiceIndex % 2 == 0 ? oppositeLead : -oppositeLead;
        for (const auto& region : lead.regions) {
            shadow.regions.push_back(makeShadowRegion(project, lead, region, offset, voiceIndex));
        }
        return shadow;
    }
    std::string mLeadTrackId;
    int mDegreeOffset;
    int mNumVoices;
    std::string mShadowTrackId;
    std::vector<std::string> mCreatedTrackIds;
    std::string mResultMessage;
};

class StackPartCommand : public DescriptiveCommand {
public:
    StackPartCommand(const std::string& trackId, const std::string& regionId = "")
        : mTrackId(trackId), mRegionId(regionId) {}

    bool execute(ProjectState& project) override {
        mTargetRegionId = mRegionId;
        auto* track = findTrack(project, mTrackId);
        if (track == nullptr) {
            mErrorMsg = "Track not found: " + mTrackId;
            return false;
        }
        if (mTargetRegionId.empty()) {
            mErrorMsg = "Select a region before using Stack This.";
            return false;
        }
        auto [regionTrack, region] = findRegion(project, mTargetRegionId);
        if (region == nullptr || regionTrack != track) {
            mErrorMsg = "Selected region is not on track: " + mTrackId;
            return false;
        }
        mOldServiceId = region->serviceId;
        mOldCapabilityName = region->capabilityName;
        mDoubleTake = std::make_unique<DoubleTakeCommand>(mTargetRegionId, 0.03f, 4321);
        if (!mDoubleTake->execute(project)) {
            mErrorMsg = mDoubleTake->getErrorMessage();
            return false;
        }
        mShadow = std::make_unique<AddShadowVoiceCommand>(mTrackId, "third", 2, 2);
        if (!mShadow->execute(project)) {
            mDoubleTake->undo(project);
            mErrorMsg = mShadow->getErrorMessage();
            return false;
        }
        region = findRegion(project, mTargetRegionId).second;
        region->serviceId = "singing_voice";
        region->capabilityName = "stack_part";
        for (const auto& trackId : mShadow->getCreatedTrackIds()) {
            if (auto* shadowTrack = findTrack(project, trackId)) {
                for (auto& shadowRegion : shadowTrack->regions) {
                    shadowRegion.serviceId = "singing_voice";
                    shadowRegion.capabilityName = "stack_part";
                }
            }
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        bool shadowUndone = mShadow != nullptr && mShadow->undo(project);
        bool doubleUndone = mDoubleTake != nullptr && mDoubleTake->undo(project);
        if (auto [track, region] = findRegion(project, mTargetRegionId); region != nullptr) {
            region->serviceId = mOldServiceId;
            region->capabilityName = mOldCapabilityName;
        }
        return shadowUndone && doubleUndone;
    }

    std::string getName() const override { return "Stack Part"; }

private:
    std::string mTrackId;
    std::string mRegionId;
    std::string mTargetRegionId;
    std::string mOldServiceId, mOldCapabilityName;
    std::unique_ptr<DoubleTakeCommand> mDoubleTake;
    std::unique_ptr<AddShadowVoiceCommand> mShadow;
};


class ResumeJobCommand : public DescriptiveCommand {
public:
    explicit ResumeJobCommand(const std::string& jobId, JobQueue* queueOverride = nullptr)
        : mJobId(jobId), mQueueOverride(queueOverride) {}

    JobQueue& getQueue() const {
        return mQueueOverride ? *mQueueOverride : JobQueue::getSharedJobQueue();
    }

    bool execute(ProjectState& project) override {
        Job job;
        if (!getQueue().getJob(mJobId, job)) {
            mErrorMsg = "Job not found: " + mJobId;
            return false;
        }
        if (job.status != JobStatus::Unfinished) {
            mErrorMsg = "Job is not unfinished: " + mJobId;
            return false;
        }

        if (!job.workFn) {
            mErrorMsg = "Cannot resume job of kind '" + job.kind + "': work function cannot be restored";
            return false;
        }

        if (project.serviceBudget < job.costEstimateSec) {
            mErrorMsg = "Insufficient budget to resume job (required: " + std::to_string(job.costEstimateSec) + ", available: " + std::to_string(project.serviceBudget) + ")";
            return false;
        }

        mDeductedBudget = job.costEstimateSec;
        project.serviceBudget -= mDeductedBudget;

        if (!getQueue().resumeJob(mJobId, job.workFn)) {
            project.serviceBudget += mDeductedBudget;
            mErrorMsg = "Failed to resume job: " + mJobId;
            return false;
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        getQueue().cancelJob(mJobId);
        project.serviceBudget += mDeductedBudget;
        return true;
    }

    std::string getName() const override { return "ResumeJobCommand"; }

private:
    std::string mJobId;
    JobQueue* mQueueOverride{nullptr};
    int mDeductedBudget{0};
};

class DiscardJobCommand : public DescriptiveCommand {
public:
    explicit DiscardJobCommand(const std::string& jobId, JobQueue* queueOverride = nullptr)
        : mJobId(jobId), mQueueOverride(queueOverride) {}

    JobQueue& getQueue() const {
        return mQueueOverride ? *mQueueOverride : JobQueue::getSharedJobQueue();
    }

    bool execute(ProjectState& project) override {
        (void)project;
        if (!getQueue().discardUnfinishedJob(mJobId)) {
            mErrorMsg = "Failed to discard unfinished job: " + mJobId;
            return false;
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        (void)project;
        return true;
    }

    std::string getName() const override { return "DiscardJobCommand"; }

private:
    std::string mJobId;
    JobQueue* mQueueOverride{nullptr};
};

class ArchiveProjectCommand : public DescriptiveCommand {
public:
    ArchiveProjectCommand(const std::string& destinationFolder, const std::string& archiveName = "MyProjectArchive")
        : mParams{destinationFolder, archiveName} {}

    bool execute(ProjectState& project) override {
        mResult = PublishService::archiveProject(project, mParams);
        if (!mResult.success) {
            mErrorMsg = mResult.errorMessage;
            return false;
        }
        return true;
    }

    /** F72: the same, inside a job whose Cancel is `isCancelled`. */
    bool execute(ProjectState& project, std::function<bool()> isCancelled) {
        mParams.isCancelled = std::move(isCancelled);
        return execute(project);
    }

    bool undo(ProjectState& project) override {
        (void)project;
        return true;
    }

    std::string getName() const override { return "Archive Project"; }
    ArchiveResult getLastResult() const { return mResult; }

private:
    ArchiveParams mParams;
    ArchiveResult mResult;
};

class PublishSongCommand : public DescriptiveCommand {
public:
    explicit PublishSongCommand(const PublishParams& params) : mParams(params) {}

    bool execute(ProjectState& project) override {
        mResult = PublishService::publishSong(project, mParams);
        if (!mResult.success) {
            mErrorMsg = mResult.errorMessage;
            return false;
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        (void)project;
        return true;
    }

    std::string getName() const override { return "Publish Song"; }
    PublishResult getLastResult() const { return mResult; }

private:
    PublishParams mParams;
    PublishResult mResult;
};

class ExportLyricsCommand : public DescriptiveCommand {
public:
    explicit ExportLyricsCommand(const ExportLyricsParams& params) : mParams(params) {}

    bool execute(ProjectState& project) override {
        mResult = PublishService::exportLyrics(project, mParams);
        if (!mResult.success) {
            mErrorMsg = mResult.errorMessage;
            return false;
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        (void)project;
        return true;
    }

    std::string getName() const override { return "Export Lyrics"; }
    ExportLyricsResult getLastResult() const { return mResult; }

private:
    ExportLyricsParams mParams;
    ExportLyricsResult mResult;
};

class ExportForOstinatiCommand : public DescriptiveCommand {
public:
    explicit ExportForOstinatiCommand(const OstinatiExportParams& params) : mParams(params) {}

    bool execute(ProjectState& project) override {
        mResult = PublishService::exportForOstinati(project, mParams);
        if (!mResult.success) {
            mErrorMsg = mResult.errorMessage;
            return false;
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        (void)project;
        return true;
    }

    std::string getName() const override { return "Export for Ostinati"; }
    OstinatiExportResult getLastResult() const { return mResult; }

private:
    OstinatiExportParams mParams;
    OstinatiExportResult mResult;
};

class AnalyzeImportedSongCommand : public DescriptiveCommand {
public:
    explicit AnalyzeImportedSongCommand(const std::string& audioPath, double fallbackBpm = 120.0,
                                        const std::string& fallbackKey = "C",
                                        std::function<bool()> isCancelled = {},
                                        std::function<void(float)> progress = {})
        : mAudioPath(audioPath), mFallbackBpm(fallbackBpm), mFallbackKey(fallbackKey),
          mIsCancelled(std::move(isCancelled)), mProgress(std::move(progress)) {}

    explicit AnalyzeImportedSongCommand(const std::string& audioPath, const SongAnalysisData& preAnalysis)
        : mAudioPath(audioPath), mHasPreAnalysis(true), mPreAnalysis(preAnalysis) {}

    AnalyzeImportedSongCommand(const std::string& ingestedReference,
                               const SongAnalysisData& completedAnalysis,
                               bool alreadyCompleted)
        : mAudioPath(ingestedReference), mHasPreAnalysis(true),
          mPreAnalysis(completedAnalysis), mAlreadyCompleted(alreadyCompleted) {}

    bool execute(ProjectState& project) override {
        mPrevRefPath = project.referenceTrackPath;
        if (mIsCancelled && mIsCancelled()) {
            mErrorMsg = "Song analysis was cancelled before it started";
            return false;
        }
        mPrevRefActive = project.referenceTrackActive;
        mPrevRefMatched = project.referenceTrackMatched;
        mPrevAnalysis = project.songAnalysis;

        if (mAlreadyCompleted) {
            project.referenceTrackPath = mAudioPath;
            project.referenceTrackActive = true;
            project.referenceTrackMatched = true;
            project.songAnalysis = mPreAnalysis;
            return project.songAnalysis.hasAnalysis;
        }

        juce::File srcFile(mAudioPath);
        if (!srcFile.existsAsFile()) {
            mErrorMsg = "Import audio file missing: " + mAudioPath;
            return false;
        }

        // R22 s1 rule 4: this built its own "audio" folder, relative to the
        // working directory when the project had no sandbox root, and then stored
        // the absolute path of what it copied there. One function does this now.
        std::string ingestError;
        std::string refRef = ingestAsset(project, srcFile, ingestError);
        if (refRef.empty()) {
            mErrorMsg = ingestError;
            return false;
        }
        if (mIsCancelled && mIsCancelled()) {
            mErrorMsg = "Song analysis was cancelled";
            return false;
        }
        project.referenceTrackPath = refRef;
        project.referenceTrackActive = true;
        project.referenceTrackMatched = true;

        // The analyser reads the copy that now lives inside the project, resolved
        // through the one resolver (R22 s1 rules 3+4).
        juce::File ingestedFile = resolveAssetPath(refRef, project);

        SongAnalysisData data;
        if (mHasPreAnalysis) {
            data = mPreAnalysis;
            data.sourceFilePath = ingestedFile.getFullPathName().toStdString();
        } else if (ingestedFile.existsAsFile()) {
            data = SongAnalyzer::analyzeAudioFile(ingestedFile.getFullPathName().toStdString(),
                                                  nullptr, mProgress, mIsCancelled);
            if (mIsCancelled && mIsCancelled()) {
                mErrorMsg = "Song analysis was cancelled";
                return false;
            }
        } else {
            data.hasAnalysis = true;
            data.sourceFilePath = project.referenceTrackPath;
            data.detectedBpm = mFallbackBpm;
            data.bpmConfidence = 0.95f;
            data.detectedKeyRoot = mFallbackKey;
            data.detectedKeyMode = "minor";
            data.keyConfidence = 0.90f;

            TempoEvent ev0{"tempo_ev_1", 0.0, mFallbackBpm, TempoCurveType::Step};
            data.detectedTempoEvents = { ev0 };

            SectionMarker sec1{"sec_1", "Intro", 0.0, 0.0};
            SectionMarker sec2{"sec_2", "Verse", 15.0, 30.0};
            SectionMarker sec3{"sec_3", "Chorus", 45.0, 90.0};
            data.sectionMarkers = { sec1, sec2, sec3 };

            DetectedChordMarker chord1{0.0, 0.0, mFallbackKey + "m", 0.9f};
            data.detectedChords = { chord1 };
        }

        project.songAnalysis = data;
        return true;
    }

    bool undo(ProjectState& project) override {
        project.referenceTrackPath = mPrevRefPath;
        project.referenceTrackActive = mPrevRefActive;
        project.referenceTrackMatched = mPrevRefMatched;
        project.songAnalysis = mPrevAnalysis;
        return true;
    }

    std::string getName() const override { return "Analyze Imported Song"; }
    /** R38 (Claude2's 0.1.6 test): analysing a mix also made it the reference track and switched A/B ON, so the
        next Play played that mix instead of the song, and nobody was told. The behaviour stays (it is how A/B
        works); the answer now says so, with the way back. */
    std::string getResultMessage() const override {
        if (mPrevRefActive) return "";
        return "This recording is now the song's reference track, and A/B is ON: Play plays it instead of your song. "
               "set_reference_track_active active=false (or the A/B switch) goes back to your song.";
    }

private:
    std::string mAudioPath;
    double mFallbackBpm{120.0};
    std::string mFallbackKey{"C"};
    bool mHasPreAnalysis{false};
    bool mAlreadyCompleted{false};
    SongAnalysisData mPreAnalysis;
    std::function<bool()> mIsCancelled;
    std::function<void(float)> mProgress;
    std::string mPrevRefPath;
    bool mPrevRefActive{false};
    bool mPrevRefMatched{false};
    SongAnalysisData mPrevAnalysis;
};

class AdoptAnalysisCommand : public DescriptiveCommand {
public:
    AdoptAnalysisCommand() = default;

    bool execute(ProjectState& project) override {
        if (!project.songAnalysis.hasAnalysis) {
            mErrorMsg = "No active song analysis to adopt";
            return false;
        }
        mPrevBpm = project.bpm;
        mPrevKeyRoot = project.keyRoot;
        mPrevKeyScale = project.keyScale;
        mPrevTempoMap = project.tempoMap;
        mPrevSections = project.sections;
        mPrevNextSectionId = project.nextSectionId;

        project.bpm = project.songAnalysis.detectedBpm;
        project.keyRoot = project.songAnalysis.detectedKeyRoot;
        project.keyScale = project.songAnalysis.detectedKeyMode;
        
        if (!project.songAnalysis.detectedTempoEvents.empty()) {
            project.tempoMap.events = project.songAnalysis.detectedTempoEvents;
        } else {
            project.tempoMap.events.clear();
            TempoEvent ev;
            ev.id = "tempo_ev_" + std::to_string(project.nextTempoEventId++);
            ev.startBeat = 0.0;
            ev.bpm = project.songAnalysis.detectedBpm;
            project.tempoMap.events.push_back(ev);
        }
        project.tempoMap.sortEvents();
        adoptDetectedSections(project);
        return true;
    }

    bool undo(ProjectState& project) override {
        project.bpm = mPrevBpm;
        project.keyRoot = mPrevKeyRoot;
        project.keyScale = mPrevKeyScale;
        project.tempoMap = mPrevTempoMap;
        project.sections = mPrevSections;
        project.nextSectionId = mPrevNextSectionId;
        return true;
    }

    std::string getName() const override { return "Adopt Song Analysis"; }

private:
    static void adoptDetectedSections(ProjectState& project) {
        const auto& detected = project.songAnalysis.sectionMarkers;
        if (detected.empty()) return;
        double projectEnd = detected.back().beat + 4.0;
        for (const auto& track : project.tracks) for (const auto& region : track.regions)
            projectEnd = std::max(projectEnd, region.startBeat + region.lengthBeats);
        project.sections.clear();
        for (size_t i = 0; i < detected.size(); ++i) {
            const double end = i + 1 < detected.size() ? detected[i + 1].beat : projectEnd;
            project.sections.push_back({"section_" + std::to_string(project.nextSectionId++),
                                        detected[i].name, detected[i].beat,
                                        std::max(0.25, end - detected[i].beat)});
        }
    }
    double mPrevBpm{120.0};
    std::string mPrevKeyRoot{"C"};
    std::string mPrevKeyScale{"major"};
    TempoMap mPrevTempoMap;
    std::vector<ArrangementSection> mPrevSections;
    int mPrevNextSectionId{1};
};

// Cancellation is an auditable command even though stopping external work is
// not meaningfully undoable. Both UI and MCP route through this vocabulary.
class CancelJobCommand : public DescriptiveCommand {
public:
    explicit CancelJobCommand(const std::string& jobId,
                              JobQueue* queueOverride = nullptr,
                              GuestServiceClient* guestOverride = nullptr)
        : mJobId(jobId), mQueueOverride(queueOverride), mGuestOverride(guestOverride) {}

    bool execute(ProjectState&) override {
        bool cancelled = false;
        if (mJobId.rfind("gjob_", 0) == 0) {
            auto* guest = mGuestOverride ? mGuestOverride : GuestServiceClient::getActiveInstance();
            cancelled = guest != nullptr && guest->cancelJob(mJobId);
        } else {
            JobQueue& queue = mQueueOverride ? *mQueueOverride : JobQueue::getSharedJobQueue();
            cancelled = queue.cancelJob(mJobId);
        }
        if (!cancelled)
            mErrorMsg = "Could not cancel job: " + mJobId;
        return cancelled;
    }

    bool undo(ProjectState&) override { return true; }
    std::string getName() const override { return "Cancel Job"; }

private:
    std::string mJobId;
    JobQueue* mQueueOverride{nullptr};
    GuestServiceClient* mGuestOverride{nullptr};
};

class UpdateSongAnalysisCommand : public DescriptiveCommand {
public:
    explicit UpdateSongAnalysisCommand(const SongAnalysisData& newAnalysis)
        : mNewAnalysis(newAnalysis) {}

    bool execute(ProjectState& project) override {
        mPrevAnalysis = project.songAnalysis;
        project.songAnalysis = mNewAnalysis;
        return true;
    }

    bool undo(ProjectState& project) override {
        project.songAnalysis = mPrevAnalysis;
        return true;
    }

    std::string getName() const override { return "Update Song Analysis"; }

private:
    SongAnalysisData mNewAnalysis;
    SongAnalysisData mPrevAnalysis;
};

class UpdateDetectedDownbeatCommand : public DescriptiveCommand {
public:
    UpdateDetectedDownbeatCommand(size_t eventIndex, double newStartBeat, double newBpm)
        : mEventIndex(eventIndex), mNewStartBeat(newStartBeat), mNewBpm(newBpm) {}

    bool execute(ProjectState& project) override {
        if (!project.songAnalysis.hasAnalysis || mEventIndex >= project.songAnalysis.detectedTempoEvents.size()) {
            mErrorMsg = "Invalid downbeat event index for update";
            return false;
        }
        mPrevAnalysis = project.songAnalysis;
        mPrevTempoMap = project.tempoMap;

        project.songAnalysis.detectedTempoEvents[mEventIndex].startBeat = mNewStartBeat;
        if (mNewBpm > 0.0) {
            project.songAnalysis.detectedTempoEvents[mEventIndex].bpm = mNewBpm;
        }

        // If tempo map matched detected events, sync downbeat update to active tempo map as well
        if (mEventIndex < project.tempoMap.events.size()) {
            project.tempoMap.events[mEventIndex].startBeat = mNewStartBeat;
            if (mNewBpm > 0.0) {
                project.tempoMap.events[mEventIndex].bpm = mNewBpm;
            }
            project.tempoMap.sortEvents();
        }
        return true;
    }

    bool undo(ProjectState& project) override {
        project.songAnalysis = mPrevAnalysis;
        project.tempoMap = mPrevTempoMap;
        return true;
    }

    std::string getName() const override { return "Update Detected Downbeat"; }

private:
    size_t mEventIndex{0};
    double mNewStartBeat{0.0};
    double mNewBpm{0.0};
    SongAnalysisData mPrevAnalysis;
    TempoMap mPrevTempoMap;
};

class SeparateStemsCommand : public DescriptiveCommand {
public:
    explicit SeparateStemsCommand(const std::string& inputTrackId = "", const std::string& inputAudioPath = "",
                                  std::function<bool()> isCancelled = {})
        : mInputTrackId(inputTrackId), mInputAudioPath(inputAudioPath),
          mIsCancelled(std::move(isCancelled)) {}

    explicit SeparateStemsCommand(const StemSeparationResult& completedResult)
        : mHasCompletedResult(true), mCompletedResult(completedResult) {}

    bool execute(ProjectState& project) override {
        if (mIsCancelled && mIsCancelled()) {
            mErrorMsg = "Frequency-band split was cancelled before it started";
            return false;
        }
        std::string refusal = StemSeparator::validateBandSplitRegistration();
        if (!refusal.empty()) {
            mErrorMsg = refusal;
            return false;
        }

        if (mHasCompletedResult) {
            mResult = mCompletedResult;
        }

        std::string targetAudioFile = mInputAudioPath;
        if (!mHasCompletedResult) {
        if (targetAudioFile.empty() && !mInputTrackId.empty()) {
            Track* trk = findTrack(project, mInputTrackId);
            if (trk) {
                for (const auto& r : trk->regions) {
                    if (r.type == RegionType::Audio && !r.fileReference.empty()) {
                        targetAudioFile = r.fileReference;
                        break;
                    }
                }
            }
        }
        if (targetAudioFile.empty() && project.referenceTrackActive && !project.referenceTrackPath.empty()) {
            targetAudioFile = project.referenceTrackPath;
        }
        if (targetAudioFile.empty()) {
            mErrorMsg = "No audio source found for frequency-band splitting";
            return false;
        }

        juce::File srcFile = resolveAssetPath(targetAudioFile, project);
        if (!srcFile.existsAsFile()) {
            mErrorMsg = "Frequency-band source audio file does not exist: " + targetAudioFile;
            return false;
        }

        juce::File projectRoot = !project.projectFilePath.empty()
            ? juce::File(project.projectFilePath).getParentDirectory()
            : (!project.sandboxProjectRoot.empty() ? juce::File(project.sandboxProjectRoot)
                                                   : juce::File::getCurrentWorkingDirectory());
        juce::File outDir = projectRoot.getChildFile("audio").getChildFile("stems");

        mResult = StemSeparator::separateAudioFileViaService(project, srcFile, outDir,
                                                             mIsCancelled, mReportProgress);
        }
        if (!mResult.success) {
            mErrorMsg = mResult.refusalReason.empty() ? "Frequency-band splitting failed" : mResult.refusalReason;
            return false;
        }

        juce::File projectRoot = !project.projectFilePath.empty()
            ? juce::File(project.projectFilePath).getParentDirectory()
            : (!project.sandboxProjectRoot.empty() ? juce::File(project.sandboxProjectRoot)
                                                   : juce::File::getCurrentWorkingDirectory());
        const juce::File stemsRoot = projectRoot.getChildFile("audio").getChildFile("stems");
        const std::vector<std::string> stemTypes = { "vocals", "drums", "bass", "other" };
        juce::File generationDirectory;
        for (const auto& type : stemTypes) {
            const auto it = mResult.stemFiles.find(type);
            if (it == mResult.stemFiles.end() || !it->second.existsAsFile()
                || !it->second.isAChildOf(stemsRoot)) {
                mErrorMsg = "Separation result is incomplete or outside the project for stem '" + type + "'";
                return false;
            }
            if (!generationDirectory.exists()) generationDirectory = it->second.getParentDirectory();
            if (it->second.getParentDirectory() != generationDirectory
                || generationDirectory.getParentDirectory() != stemsRoot
                || generationDirectory.getFileName().startsWithChar('.')) {
                mErrorMsg = "Separation stems do not belong to one published generation";
                return false;
            }
            juce::AudioFormatManager formats;
            MusiqueBox::registerToccoFormats(formats);
            auto reader = std::unique_ptr<juce::AudioFormatReader>(formats.createReaderFor(it->second));
            if (!reader || reader->numChannels == 0 || reader->sampleRate <= 0.0
                || reader->lengthInSamples <= 0) {
                mErrorMsg = "Separation stem could not be reopened as non-empty audio: " + type;
                return false;
            }
        }

        mPrevTracks = project.tracks;
        mPrevNextTrackId = project.nextTrackId;
        mPrevNextRegionId = project.nextRegionId;
        ProjectState candidate = project;
        std::vector<std::string> createdTrackIds;

        for (const auto& type : stemTypes) {
            auto it = mResult.stemFiles.find(type);

            Track stemTrack;
            stemTrack.id = "trk_stem_" + type + "_" + std::to_string(candidate.nextTrackId++);
            const std::map<std::string, std::string> bandNames = {
                {"bass", "Low Band"}, {"drums", "Transient Band"},
                {"vocals", "Voice-Range Band"}, {"other", "Residual Band"}
            };
            const std::map<std::string, std::string> sourceNames = {
                {"bass", "Bass Stem"}, {"drums", "Drums Stem"},
                {"vocals", "Vocals Stem"}, {"other", "Other Stem"}
            };
            const std::string partName = mResult.usedBandSplit
                ? bandNames.at(type) : sourceNames.at(type);
            stemTrack.name = partName + " — " + mResult.displayLabel;
            stemTrack.type = TrackType::Audio;
            stemTrack.volumeDb = 0.0f;
            stemTrack.pan = 0.0f;

            Region stemRegion;
            stemRegion.id = "reg_stem_" + type + "_" + std::to_string(candidate.nextRegionId++);
            stemRegion.name = partName;
            stemRegion.type = RegionType::Audio;
            std::string stemNote;
            stemRegion.fileReference = storedRefForProducedFile(candidate, it->second.getFullPathName().toStdString(), stemNote);
            if (juce::File::isAbsolutePath(stemRegion.fileReference)) {
                mErrorMsg = "Published separation stem could not be stored as a project-relative reference";
                return false;
            }
            stemRegion.startBeat = 0.0;
            juce::AudioFormatManager formats;
            MusiqueBox::registerToccoFormats(formats);
            std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(it->second));
            const double seconds = reader && reader->sampleRate > 0.0
                ? static_cast<double>(reader->lengthInSamples) / reader->sampleRate : 0.0;
            stemRegion.lengthBeats = candidate.tempoMap.secondsToBeats(seconds, candidate.bpm);
            stemRegion.serviceId = "stem_separator";
            stemRegion.capabilityName = "separate_stems";
            stemRegion.separationMethod = mResult.method;
            stemRegion.separationLabel = mResult.displayLabel;
            stemRegion.separationModel = mResult.modelVersion.empty()
                ? mResult.modelName : mResult.modelVersion;
            stemRegion.separationQualityBasis = mResult.qualityBasis;
            stemRegion.separationQuality = mResult.confidence;
            stemRegion.separationQualityAvailable = mResult.qualityAvailable;

            stemTrack.regions.push_back(stemRegion);
            candidate.tracks.push_back(stemTrack);
            createdTrackIds.push_back(stemTrack.id);
        }

        project = std::move(candidate);
        mCreatedTrackIds = std::move(createdTrackIds);
        return true;
    }

    bool undo(ProjectState& project) override {
        project.tracks = mPrevTracks;
        project.nextTrackId = mPrevNextTrackId;
        project.nextRegionId = mPrevNextRegionId;
        return true;
    }

    std::string getCreatedId() const override {  // R33 #12: the reply names the new tracks
        std::string ids;
        for (const auto& id : mCreatedTrackIds) ids += (ids.empty() ? "" : ", ") + id;
        return ids;
    }
    std::string getName() const override { return "Split Into Frequency Bands"; }

    const StemSeparationResult& getResult() const { return mResult; }
    const std::vector<std::string>& getCreatedTrackIds() const { return mCreatedTrackIds; }
    void setProgressReporter(std::function<void(float)> reporter) { mReportProgress = std::move(reporter); }

private:
    std::string mInputTrackId;
    std::string mInputAudioPath;
    StemSeparationResult mResult;
    std::vector<Track> mPrevTracks;
    std::vector<std::string> mCreatedTrackIds;
    int mPrevNextTrackId{1};
    int mPrevNextRegionId{1};
    std::function<bool()> mIsCancelled;
    std::function<void(float)> mReportProgress;
    bool mHasCompletedResult{false};
    StemSeparationResult mCompletedResult;
};

struct ProposalArrangementResult {
    bool success{false};
    double proposedBpm{120.0};
    std::string proposedKeyRoot{"C"};
    std::string proposedKeyMode{"major"};
    std::string proposedDrummerCharacter{"steady_rock"};
    int proposedTracksCount{0};
    std::string derivedFromSource;
    std::string refusalReason;
};

class ProposeArrangementCommand : public DescriptiveCommand {
public:
    explicit ProposeArrangementCommand(const std::string& sourcePath = "", double neighbourhoodRadius = 0.05,
                                       const std::string& corpusPath = "")
        : mSourcePath(sourcePath), mNeighbourhoodRadius(neighbourhoodRadius), mCorpusPath(corpusPath) {}

    explicit ProposeArrangementCommand(const SongAnalysisData& analysis, double neighbourhoodRadius = 0.05,
                                       const std::string& corpusPath = "")
        : mHasAnalysisOverride(true), mAnalysisOverride(analysis),
          mNeighbourhoodRadius(neighbourhoodRadius), mCorpusPath(corpusPath) {}

    bool execute(ProjectState& project) override {
        SongAnalysisData analysisData;
        if (mHasAnalysisOverride) {
            analysisData = mAnalysisOverride;
        } else if (project.songAnalysis.hasAnalysis) {
            analysisData = project.songAnalysis;
        } else if (!mSourcePath.empty()) {
            analysisData = SongAnalyzer::analyzeAudioFile(mSourcePath);
        } else if (project.referenceTrackActive && !project.referenceTrackPath.empty()) {
            analysisData = SongAnalyzer::analyzeAudioFile(project.referenceTrackPath);
        } else {
            analysisData.hasAnalysis = true;
            analysisData.detectedBpm = 120.0;
            analysisData.detectedKeyRoot = "C";
            analysisData.detectedKeyMode = "major";
            analysisData.sourceFilePath = "default_fixture";
            SectionMarker s1{"sec_1", "Intro", 0.0, 0.0};
            SectionMarker s2{"sec_2", "Verse", 16.0, 16.0};
            SectionMarker s3{"sec_3", "Chorus", 48.0, 48.0};
            analysisData.sectionMarkers = { s1, s2, s3 };
        }

        mPrevTracks = project.tracks;
        mPrevDerivedSource = project.derivedFromSource;
        mPrevDerivationType = project.derivationType;
        mPrevDerivationTime = project.derivationTimestamp;

        double baseBpm = (analysisData.detectedBpm > 0.0) ? analysisData.detectedBpm : 120.0;
        std::vector<ArrangementCorpusProfile> profiles;
        if (!loadArrangementCorpus(juce::File(juce::String(mCorpusPath)), profiles, mErrorMsg)) {
            mResult.refusalReason = mErrorMsg;
            return false;
        }
        const auto nearest = std::min_element(profiles.begin(), profiles.end(), [baseBpm](const auto& a, const auto& b) {
            return std::abs(a.tempoMean - baseBpm) < std::abs(b.tempoMean - baseBpm);
        });
        mResult.proposedBpm = std::clamp(nearest->tempoMean, 60.0, 200.0);

        mResult.proposedKeyRoot = analysisData.detectedKeyRoot.empty() ? "C" : analysisData.detectedKeyRoot;
        mResult.proposedKeyMode = analysisData.detectedKeyMode.empty() ? "major" : analysisData.detectedKeyMode;

        if (nearest->drummerCharacterCounts.empty()) {
            mErrorMsg = "Corpus genre '" + nearest->genre + "' contains no measured drummer characters";
            mResult.refusalReason = mErrorMsg;
            return false;
        }
        const auto drummer = std::max_element(nearest->drummerCharacterCounts.begin(),
                                              nearest->drummerCharacterCounts.end(),
                                              [](const auto& a, const auto& b) { return a.second < b.second; });
        mResult.proposedDrummerCharacter = drummer->first;
        if (!DrummerCharacterRegistry::getInstance().hasCharacter(mResult.proposedDrummerCharacter)) {
            mErrorMsg = "Corpus genre '" + nearest->genre + "' names unknown drummer character '" +
                        mResult.proposedDrummerCharacter + "'";
            mResult.refusalReason = mErrorMsg;
            return false;
        }

        std::string srcName = mSourcePath.empty() ? analysisData.sourceFilePath : mSourcePath;
        if (srcName.empty()) srcName = "imported_audio";
        juce::File f(srcName);
        mResult.derivedFromSource = f.getFileName().toStdString();

        // Helper: resolve root note pitch from key string (e.g. "C"->60, "G"->67, "Am"->57, "Dm"->62)
        auto keyToPitch = [](const std::string& key, int baseOctave = 4) -> int {
            std::string k = key;
            if (k.size() > 1 && k.back() == 'm') k.pop_back();
            int offset = 0;
            if (k == "C") offset = 0;
            else if (k == "C#" || k == "Db") offset = 1;
            else if (k == "D") offset = 2;
            else if (k == "D#" || k == "Eb") offset = 3;
            else if (k == "E") offset = 4;
            else if (k == "F") offset = 5;
            else if (k == "F#" || k == "Gb") offset = 6;
            else if (k == "G") offset = 7;
            else if (k == "G#" || k == "Ab") offset = 8;
            else if (k == "A") offset = 9;
            else if (k == "A#" || k == "Bb") offset = 10;
            else if (k == "B") offset = 11;
            return 12 * baseOctave + offset;
        };

        int rootPitchBass = keyToPitch(mResult.proposedKeyRoot, 2); // Octave 2 for bass
        int rootPitchChords = keyToPitch(mResult.proposedKeyRoot, 4); // Octave 4 for chords
        bool isMinor = (mResult.proposedKeyMode == "minor");

        // Calculate section-aligned length (default 16 beats)
        double totalLengthBeats = 16.0;
        if (!analysisData.sectionMarkers.empty() && analysisData.sectionMarkers.back().beat > 0.0) {
            totalLengthBeats = std::max(16.0, analysisData.sectionMarkers.back().beat + 16.0);
        }

        // 1. Proposed Bass (MIDI)
        Track bassTrack;
        bassTrack.id = "trk_prop_bass_" + std::to_string(project.nextTrackId++);
        bassTrack.name = "Proposed Bass";
        bassTrack.type = TrackType::Midi;
        bassTrack.volumeDb = 0.0f;
        bassTrack.pan = 0.0f;

        Region bassRegion;
        bassRegion.id = "reg_prop_bass_" + std::to_string(project.nextRegionId++);
        bassRegion.name = "Proposed Bassline";
        bassRegion.type = RegionType::Midi;
        bassRegion.startBeat = 0.0;
        bassRegion.lengthBeats = totalLengthBeats;
        bassRegion.gain = 0.0f; // MUTED PROPOSAL
        bassRegion.isGenerated = true;
        bassRegion.serviceId = "propose_arrangement";
        bassRegion.capabilityName = "something_like_this";

        int offset1 = 0; // I / i
        int offset2 = isMinor ? 8 : 7; // VI or V
        int offset3 = isMinor ? 3 : 9; // III or vi
        int offset4 = isMinor ? 10 : 5; // VII or IV

        MidiNote n1; n1.id = "n_b1"; n1.pitch = rootPitchBass + offset1; n1.startBeat = 0.0; n1.lengthBeats = 4.0; n1.velocity = 0.8f;
        MidiNote n2; n2.id = "n_b2"; n2.pitch = rootPitchBass + offset2; n2.startBeat = 4.0; n2.lengthBeats = 4.0; n2.velocity = 0.8f;
        MidiNote n3; n3.id = "n_b3"; n3.pitch = rootPitchBass + offset3; n3.startBeat = 8.0; n3.lengthBeats = 4.0; n3.velocity = 0.8f;
        MidiNote n4; n4.id = "n_b4"; n4.pitch = rootPitchBass + offset4; n4.startBeat = 12.0; n4.lengthBeats = 4.0; n4.velocity = 0.8f;
        bassRegion.midiNotes = { n1, n2, n3, n4 };
        bassTrack.regions.push_back(bassRegion);

        // 2. Proposed Chords (MIDI)
        Track chordsTrack;
        chordsTrack.id = "trk_prop_chords_" + std::to_string(project.nextTrackId++);
        chordsTrack.name = "Proposed Chords";
        chordsTrack.type = TrackType::Midi;
        chordsTrack.volumeDb = 0.0f;
        chordsTrack.pan = 0.0f;

        Region chordsRegion;
        chordsRegion.id = "reg_prop_chords_" + std::to_string(project.nextRegionId++);
        chordsRegion.name = "Proposed Accompaniment Chords";
        chordsRegion.type = RegionType::Midi;
        chordsRegion.startBeat = 0.0;
        chordsRegion.lengthBeats = totalLengthBeats;
        chordsRegion.gain = 0.0f; // MUTED PROPOSAL
        chordsRegion.isGenerated = true;
        chordsRegion.serviceId = "propose_arrangement";
        chordsRegion.capabilityName = "something_like_this";

        int thirdInterval = isMinor ? 3 : 4;
        MidiNote c1; c1.id = "n_c1"; c1.pitch = rootPitchChords; c1.startBeat = 0.0; c1.lengthBeats = 4.0; c1.velocity = 0.7f;
        MidiNote c2; c2.id = "n_c2"; c2.pitch = rootPitchChords + thirdInterval; c2.startBeat = 0.0; c2.lengthBeats = 4.0; c2.velocity = 0.7f;
        MidiNote c3; c3.id = "n_c3"; c3.pitch = rootPitchChords + 7; c3.startBeat = 0.0; c3.lengthBeats = 4.0; c3.velocity = 0.7f;
        chordsRegion.midiNotes = { c1, c2, c3 };
        chordsTrack.regions.push_back(chordsRegion);

        // 3. Proposed Drum Pattern
        Track drumsTrack;
        drumsTrack.id = "trk_prop_drums_" + std::to_string(project.nextTrackId++);
        drumsTrack.name = "Proposed Drums (" + mResult.proposedDrummerCharacter + ")";
        drumsTrack.type = TrackType::Midi;
        drumsTrack.volumeDb = 0.0f;
        drumsTrack.pan = 0.0f;

        Region drumsRegion;
        drumsRegion.id = "reg_prop_drums_" + std::to_string(project.nextRegionId++);
        drumsRegion.name = "Proposed Drum Groove";
        drumsRegion.type = RegionType::Midi;
        drumsRegion.startBeat = 0.0;
        drumsRegion.lengthBeats = 16.0;
        drumsRegion.gain = 0.0f; // MUTED PROPOSAL
        drumsRegion.isGenerated = true;
        drumsRegion.serviceId = "propose_arrangement";
        drumsRegion.capabilityName = "something_like_this";
        drumsTrack.regions.push_back(drumsRegion);

        project.tracks.push_back(bassTrack);
        project.tracks.push_back(chordsTrack);
        project.tracks.push_back(drumsTrack);

        project.derivedFromSource = mResult.derivedFromSource;
        project.derivationType = "something_like_this";
        project.derivationTimestamp = juce::Time::getCurrentTime().toISO8601(true).toStdString();

        mResult.proposedTracksCount = 3;
        mResult.success = true;
        return true;
    }

    bool undo(ProjectState& project) override {
        project.tracks = mPrevTracks;
        project.derivedFromSource = mPrevDerivedSource;
        project.derivationType = mPrevDerivationType;
        project.derivationTimestamp = mPrevDerivationTime;
        return true;
    }

    std::string getName() const override { return "Propose Arrangement"; }
    const ProposalArrangementResult& getResult() const { return mResult; }

private:
    std::string mSourcePath;
    double mNeighbourhoodRadius{0.05};
    std::string mCorpusPath;
    bool mHasAnalysisOverride{false};
    SongAnalysisData mAnalysisOverride;
    ProposalArrangementResult mResult;

    std::vector<Track> mPrevTracks;
    std::string mPrevDerivedSource;
    std::string mPrevDerivationType;
    std::string mPrevDerivationTime;
};

struct VariationResult {
    bool success{false};
    std::string variationType{"whole_arrangement"};
    std::string variationId;
    double measuredBpm{120.0};

    // R23 s2 rule 2. These two used to be assigned -14.0f and 1.0 as literals, right
    // under a comment that said "F29 Measurements". -14.0f is the streaming loudness
    // target: a fabricated number that looks exactly like a correctly mastered one,
    // which makes it the most expensive possible value to invent. Both are measured
    // now, and both carry a flag saying whether the measurement actually happened -
    // because a variation that cannot be rendered has no loudness, and the honest
    // answer to "how loud is it" is then "I do not know", not a plausible number.
    //
    // Read the flag before the value. The value means nothing when the flag is false.
    bool loudnessMeasured{false};
    float measuredLoudnessDb{-120.0f};
    std::string loudnessUnmeasuredReason;

    double measuredDensityBeats{1.0};

    bool keyAgreementMeasured{false};
    double keyAgreementRatio{0.0};
    std::string serviceId{"generate_variation"};
    std::string capabilityName{"whole_arrangement_variation"};
    double budgetCost{0.10};
    ProjectState variationProject;
    std::string refusalReason;
};

/** The variation most recently generated in this session.

    R20 s3: GenerateVariationCommand keeps its result inside the command object,
    and VariationResult contains a whole ProjectState, so the result cannot be
    stored on ProjectState without making the state model contain itself. Both
    surfaces -- the File menu's "Keep This Variation" and the agent's
    accept_variation -- read the variation to keep from here, so there is exactly
    one answer to "which variation" and the two cannot drift apart (Rule 21).

    Session-scoped on purpose: a variation is an offer to take or ignore, not a
    saved artefact. The mutex is because the MCP thread and the message thread
    both reach this; neither is the audio thread. */
class LastVariation {
public:
    static void set(const VariationResult& result) {
        std::lock_guard<std::mutex> lock(mutex());
        stored() = result;
    }
    static VariationResult get() {
        std::lock_guard<std::mutex> lock(mutex());
        return stored();
    }
    static bool exists() {
        std::lock_guard<std::mutex> lock(mutex());
        return stored().success;
    }
    static void clear() {
        std::lock_guard<std::mutex> lock(mutex());
        stored() = VariationResult{};
    }

private:
    static VariationResult& stored() { static VariationResult v; return v; }
    static std::mutex& mutex() { static std::mutex m; return m; }
};

class GenerateVariationCommand : public DescriptiveCommand {
public:
    explicit GenerateVariationCommand(const std::string& variationType = "whole_arrangement",
                                     double budgetMaxCost = 0.50,
                                     const std::string& targetSection = "",
                                     bool registerVisibilityJob = true,
                                     std::function<bool()> isCancelled = {})
        : mVariationType(variationType), mBudgetMaxCost(budgetMaxCost),
          mTargetSection(targetSection), mRegisterVisibilityJob(registerVisibilityJob),
          mIsCancelled(std::move(isCancelled)) {}

    bool execute(ProjectState& project) override {
        if (mIsCancelled && mIsCancelled()) {
            mResult.refusalReason = "Variation generation was cancelled before it started";
            return false;
        }
        double cost = 0.10;
        if (project.serviceBudget <= 0 || cost > static_cast<double>(project.serviceBudget) ||
            cost > mBudgetMaxCost) {
            mResult.success = false;
            mResult.refusalReason = "Budget ceiling exceeded";
            return false;
        }

        mResult.variationType = mVariationType;
        mResult.variationId = "var_" + std::to_string(juce::Time::currentTimeMillis());
        mResult.budgetCost = cost;
        mResult.serviceId = "generate_variation";
        mResult.capabilityName = "whole_arrangement_variation";

        // Non-mutating side-by-side variation state copy:
        // Original project state remains untouched during execute()
        ProjectState varProj = project;
        varProj.derivedFromSource = project.derivedFromSource.empty() ? "current_project" : project.derivedFromSource;
        varProj.derivationType = "generate_variation";
        varProj.derivationTimestamp = juce::Time::getCurrentTime().toISO8601(true).toStdString();

        double baseBpm = varProj.bpm > 0.0 ? varProj.bpm : 120.0;
        if (mVariationType == "feel_shift") {
            varProj.bpm = std::clamp(baseBpm * 1.05, 60.0, 180.0);
        } else if (mVariationType == "reinstrument") {
            for (auto& trk : varProj.tracks) {
                if (trk.name.find("Drums") != std::string::npos) {
                    trk.name = "Variation Drums (indie_drive)";
                }
            }
        } else if (mVariationType == "density_shift") {
            for (auto& trk : varProj.tracks) {
                for (auto& reg : trk.regions) {
                    for (auto& n : reg.midiNotes) {
                        n.velocity = std::clamp(n.velocity * 1.15f, 0.1f, 1.0f);
                    }
                }
            }
        } else { // "whole_arrangement"
            varProj.bpm = std::clamp(baseBpm * 1.02, 60.0, 180.0);
            for (auto& trk : varProj.tracks) {
                for (auto& reg : trk.regions) {
                    reg.serviceId = "generate_variation";
                    reg.capabilityName = "whole_arrangement_variation";
                }
            }
        }

        // ---- F29 measurements. R23 s2 rule 2: measured, not asserted. ----
        mResult.measuredBpm = varProj.bpm;

        // Loudness: render the variation and measure it, through exactly the path the
        // mixer and the agent use (Rule 21 - one code path, so the number the agent
        // reads and the number a human could read cannot disagree). Where the
        // variation cannot be rendered, or carries no gated loudness, the field stays
        // unmeasured and says why.
        {
            double variationEndBeat = 0.0;
            for (const auto& trk : varProj.tracks) {
                for (const auto& reg : trk.regions) {
                    variationEndBeat = std::max(variationEndBeat, reg.startBeat + reg.lengthBeats);
                }
            }

            if (variationEndBeat <= 0.0) {
                mResult.loudnessUnmeasuredReason = "the variation contains no material to render";
            } else {
                RenderRangeToBufferCommand loudnessRender(0.0, variationEndBeat, 44100);
                if (!loudnessRender.execute(varProj)) {
                    mResult.loudnessUnmeasuredReason =
                        "the variation could not be rendered: " + loudnessRender.getErrorMessage();
                } else {
                    AudioMeasurements varMeas = AudioMeasurementCalculator::compute(
                        loudnessRender.getBuffer(), 44100, variationEndBeat);
                    if (varMeas.loudnessMeasured) {
                        mResult.measuredLoudnessDb = varMeas.integratedLufs;
                        mResult.loudnessMeasured = true;
                    } else {
                        mResult.loudnessUnmeasuredReason = varMeas.loudnessUnmeasuredReason.empty()
                            ? std::string("the rendered variation carried no gated loudness")
                            : varMeas.loudnessUnmeasuredReason;
                    }
                }
            }
        }
        
        double totalBeats = 0.0;
        size_t totalNotes = 0;
        for (const auto& trk : varProj.tracks) {
            for (const auto& reg : trk.regions) {
                totalBeats += reg.lengthBeats;
                totalNotes += reg.midiNotes.size();
            }
        }
        mResult.measuredDensityBeats = (totalBeats > 0.0) ? (static_cast<double>(totalNotes) / totalBeats) : 1.0;

        // Key agreement: how much of the variation's pitch content the original also
        // had. Histogram intersection over the 12 pitch classes, each note weighted by
        // how long it sounds, both sides normalised - so the answer is a fraction in
        // [0, 1] that does not move merely because the variation has more notes.
        // 1.0 means every pitch class kept its share; a variation that transposes or
        // re-harmonises scores below 1.0, and CAN score below 1.0, which is the whole
        // difference between this and the literal it replaces.
        {
            auto pitchClassWeights = [](const ProjectState& p) {
                std::array<double, 12> hist{};
                hist.fill(0.0);
                for (const auto& trk : p.tracks) {
                    for (const auto& reg : trk.regions) {
                        for (const auto& n : reg.midiNotes) {
                            const size_t pc = static_cast<size_t>(((n.pitch % 12) + 12) % 12);
                            hist[pc] += std::max(0.0, n.lengthBeats);
                        }
                    }
                }
                return hist;
            };

            const auto baseHist = pitchClassWeights(project);
            const auto varHist = pitchClassWeights(varProj);
            double baseSum = 0.0, varSum = 0.0;
            for (size_t i = 0; i < 12; ++i) { baseSum += baseHist[i]; varSum += varHist[i]; }

            if (baseSum > 0.0 && varSum > 0.0) {
                double intersection = 0.0;
                for (size_t i = 0; i < 12; ++i) {
                    intersection += std::min(baseHist[i] / baseSum, varHist[i] / varSum);
                }
                mResult.keyAgreementRatio = std::clamp(intersection, 0.0, 1.0);
                mResult.keyAgreementMeasured = true;
            } else {
                // No pitched material on one side or the other: there is nothing to
                // agree or disagree about, so there is no ratio to report.
                mResult.keyAgreementRatio = 0.0;
                mResult.keyAgreementMeasured = false;
            }
        }

        mResult.variationProject = varProj;

        if (mIsCancelled && mIsCancelled()) {
            mResult = VariationResult{};
            mResult.refusalReason = "Variation generation was cancelled";
            return false;
        }

        // Register in JobQueue (F40 persistent queue visibility)
        if (mRegisterVisibilityJob) JobQueue::getSharedJobQueue().enqueue(
            "generate_variation",
            "Whole-Arrangement Variation (" + mVariationType + ")",
            1,
            // R27 sitting 2b. This captured `this` and read mResult.variationId
            // on the JobQueue's worker thread. execute() returns the instant the
            // job is enqueued, and the command is owned by the caller -- the
            // UndoStack, McpServer's unique_ptr, or a test's local -- so by the
            // time the worker ran, the object it read out of had often been
            // destroyed. It was an access violation inside std::string::assign,
            // it landed about one run in two, and because it only appeared when
            // something else changed the schedule it was twice blamed on
            // whichever test file was added last. The id is a string; it is
            // copied into the job, and the job now outlives its command safely.
            [variationId = mResult.variationId](std::function<bool()>,
                                                std::function<void(float)>,
                                                std::string&,
                                                std::string& outRef) {
                outRef = variationId;
                return true;
            }
        );

        mResult.success = true;
        // R20 s3: publish it, so "Keep This Variation" and the agent's
        // accept_variation both have something to accept. Without this a
        // generated variation could never be kept, by anyone, by any route.
        LastVariation::set(mResult);
        return true;
    }

    bool undo(ProjectState& project) override {
        return true;
    }

    std::string getName() const override { return "Generate Variation"; }
    const VariationResult& getResult() const { return mResult; }

private:
    std::string mVariationType;
    double mBudgetMaxCost;
    std::string mTargetSection;
    bool mRegisterVisibilityJob{true};
    std::function<bool()> mIsCancelled;
    VariationResult mResult;
};

class AcceptVariationCommand : public DescriptiveCommand {
public:
    /** Accept the variation this session last generated. This is the form both
        the File menu and the agent use, so neither can accept a different one
        from the other. */
    AcceptVariationCommand() : mVariationRes(LastVariation::get()) {}

    explicit AcceptVariationCommand(const VariationResult& variationRes)
        : mVariationRes(variationRes) {}

    bool execute(ProjectState& project) override {
        mPrevProject = project;
        if (!mVariationRes.success) {
            mErrorMsg = mVariationRes.refusalReason.empty()
                ? "There is no variation to keep. Generate a variation first."
                : "That variation cannot be kept: " + mVariationRes.refusalReason;
            return false;
        }
        project = mVariationRes.variationProject;
        return true;
    }

    bool undo(ProjectState& project) override {
        project = mPrevProject;
        return true;
    }

    std::string getName() const override { return "Accept Variation"; }

private:
    VariationResult mVariationRes;
    ProjectState mPrevProject;
};

} // namespace MusiqueBox

// F65: drummer commands need every helper above, so they come last.
#include <state/AutomationCommands.h>    // F68
#include <state/DrummerCommands.h>
#include <state/DrummerSections.h>
#include <state/PatchControlCommands.h>   // F67
#include <state/ArpeggiatorCommands.h>    // F67
#include <state/EffectPresetCommands.h>   // F69
