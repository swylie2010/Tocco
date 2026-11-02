#pragma once

/*
 * SongCard.h
 * ==============================================================================
 * Purpose: Represents the provenance record and summary metadata card for a finished song.
 *          Contains title, key, tempo summary, duration, loudness, track list, and
 *          a breakdown of generated/sung parts per F27 s2 rule 5.
 * ==============================================================================
 */

#include <juce_core/juce_core.h>
#include <string>
#include <vector>
#include "state/StateModels.h"
#include "engine/AudioMeasurements.h"

namespace MusiqueBox {

struct GeneratedPartInfo {
    std::string trackId;
    std::string trackName;
    std::string regionId;
    std::string regionName;
    bool isSung{false};
    bool isGenerated{false};
    std::string voiceId;
    std::string serviceId;
    std::string capabilityName;
    std::string separationMethod;
    std::string separationLabel;
    std::string separationModel;
    std::string separationQualityBasis;
    bool separationQualityAvailable{false};
    float separationQuality{0.0f};
};

struct SongCard {
    std::string title;
    double bpm{120.0};
    std::string timeSignature{"4/4"};
    std::string keyRoot{"C"};
    std::string keyScale{"major"};
    double durationSeconds{0.0};
    double durationBeats{0.0};
    int sampleRate{44100};
    std::string tempoSummary{"120 BPM"};
    double tempoMinBpm{120.0};
    double tempoMaxBpm{120.0};
    int tempoChangeCount{0};

    float peakDbFS{-120.0f};
    float rmsDbFS{-120.0f};

    // R23 sitting 1: `integratedLufs` is meaningless unless `loudnessMeasured`
    // is true. It used to default to -14.0f — a value that looks exactly like a
    // master sitting on the streaming target, which is the most misleading
    // default this field could possibly have had.
    bool loudnessMeasured{false};
    float integratedLufs{0.0f};
    bool truePeakMeasured{false};
    float truePeakDbTP{0.0f};
    std::string loudnessAdvice;

    int trackCount{0};
    std::vector<std::string> trackNames;
    std::vector<GeneratedPartInfo> generatedParts;

    std::string createdAtIso;
    std::string sourceRevision; // hash of the exact song snapshot chosen for this export
    std::string sourceVersionId; // empty for the current song
    double rangeStartBeat{0.0};
    double rangeEndBeat{0.0};
    std::string tailMode{"none"};

    // Milestone F43 Sitting 3: Provenance record fields
    std::string derivedFromSource;
    std::string derivationType;
    std::string derivationTimestamp;

    // F72 stage 3: what Finish Song handed over and what the song's sounds are. Plain facts;
    // the card never names an author or writes anything about the song the person did not.
    std::vector<std::string> deliveredFiles;   // file names in the delivery folder
    std::vector<std::string> soundsAndRights;  // one sentence per source of sound
    bool hasSongNotes{false};                  // NOTES.txt was delivered

    static SongCard createFromProject(const ProjectState& project, const AudioMeasurements& measurements,
                                      const std::string& projectTitle = "Untitled", int renderedSampleRate = 44100);
    juce::var toVar() const;
    std::string toJsonString() const;
    std::string toMarkdownString() const;
    bool writeFiles(const std::string& destDirectory, const std::string& baseName = "song_card") const;
};

} // namespace MusiqueBox
