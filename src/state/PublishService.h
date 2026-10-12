#pragma once

/*
 * PublishService.h
 * ==============================================================================
 * Purpose: Single source of honesty for song publishing, project archiving, and export handoffs.
 *          Handles master rendering, loudness measurement, relative-path asset packaging,
 *          song card generation, and destination target resolution.
 * ==============================================================================
 */

#include <juce_core/juce_core.h>
#include <string>
#include <vector>
#include <functional>
#include "state/StateModels.h"
#include "state/SongCard.h"
#include "state/DestinationRegistry.h"
#include "engine/OfflineRenderService.h"

namespace MusiqueBox {

struct ArchiveParams {
    std::string destinationFolder;
    std::string archiveName{"MyProjectArchive"};
};

struct ArchiveResult {
    bool success{false};
    std::string errorMessage;
    std::string archiveDirectoryPath;
    std::string projectFilePath;
    int assetCountCopied{0};
    int versionCountCopied{0}; // F49 s2: named versions carried beside the archived song
};

struct PublishParams {
    std::string destinationId{"local_folder"};
    std::string destinationFolder;
    std::string format{"wav"};
    int bitDepth{16};
    int bitrateKbps{256};
    int sampleRate{44100};
    double startBeat{0.0};
    double endBeat{0.0}; // 0.0 = project length
    std::string sourceVersionId; // empty = current song; otherwise a kept vNNNN
    std::string tailMode{"none"}; // none, fixed, or auto
    double tailSeconds{0.0}; // fixed length, or auto maximum
    bool archiveProject{false};
    bool exportStems{false};
    std::function<bool()> isCancelled;
    std::function<void(float)> onProgress;
};

struct PublishResult {
    bool success{false};
    std::string errorMessage;
    std::string exportedAudioPath;
    std::string sourceRevision;
    std::string sourceVersionId;
    double renderedSeconds{0.0};
    std::string songCardDirectoryPath;
    SongCard songCard;
    ArchiveResult archiveResult;
    StemExportResult stemResult;
};

struct ExportLyricsParams {
    std::string destinationFolder;
    std::string filename{"lyrics.json"};
};

struct ExportLyricsResult {
    bool success{false};
    std::string errorMessage;
    std::string lyricsFilePath;
    int syllableCount{0};
};

struct OstinatiExportParams {
    std::string destinationFolder;
    std::string format{"wav"};
    int bitDepth{24};
};

struct OstinatiExportResult {
    bool success{false};
    std::string errorMessage;
    std::string exportDirectoryPath;
    PublishResult publishResult;
    ExportLyricsResult lyricsResult;
};

class PublishService {
public:
    static std::vector<std::string> collectReferencedAssetPaths(const ProjectState& project);

    static ArchiveResult archiveProject(const ProjectState& project, const ArchiveParams& params);

    static PublishResult publishSong(const ProjectState& project, const PublishParams& params);

    static ExportLyricsResult exportLyrics(const ProjectState& project, const ExportLyricsParams& params);

    static OstinatiExportResult exportForOstinati(const ProjectState& project, const OstinatiExportParams& params);
};

} // namespace MusiqueBox
