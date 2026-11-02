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
    std::function<bool()> isCancelled; // F72: the job's Cancel; checked between steps
};

struct ArchiveResult {
    bool success{false};
    std::string errorMessage;
    std::string archiveDirectoryPath;
    std::string projectFilePath;
    int assetCountCopied{0};
    int versionCountCopied{0}; // F49 s2: named versions carried beside the archived song
    std::string contentsPath;              // F72: ARCHIVE_CONTENTS.md inside the archive
    std::vector<std::string> dependencies; // F72: plugins/plugin files named, not carried
};

struct PublishParams {
    std::string destinationId{"local_folder"};
    std::string destinationFolder;
    std::string format; // F72: "" = the destination's format (wav when it names none)
    // F72: 0 = "the destination's default". A value the caller chose is never overwritten:
    // Finish Song offered "WAV 24-bit" while the destination quietly wrote 16-bit.
    int bitDepth{0};
    int bitrateKbps{0};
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
    std::vector<std::string> deliveredFiles; // F72: every file/folder delivered, full paths
    std::vector<std::string> dependencies;   // F72: plugins and plugin files the song relies on
};

/** F72: the song notes file Finish Song and Export Song Notes write, beside the audio. */
constexpr const char* kSongNotesFileName = "NOTES.txt";

/** F72: writes `notes` as UTF-8 text (with a BOM, so Notepad shows accents correctly). */
bool writeSongNotesFile(const juce::File& file, const std::string& notes, std::string& error);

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
