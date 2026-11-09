/*
==============================================================================
    RemoteService.cpp -- F79 (Away from the Desk): implementation of paired
    companion sessions, bounded command dispatch, disconnect cleanup, scratch
    capture preview/audition/import, and archive handoff reconciliation.
==============================================================================
*/
#include <remote/RemoteService.h>
#include <common/ToccoAudioFormats.h>   // R37 N35: mp3 without its lead-in

#include <agent/SongSwitch.h>
#include <common/AppLogger.h>
#include <common/AppPaths.h>
#include <engine/LoopContentDetector.h>
#include <engine/MediaAdmission.h>
#include <engine/PreviewSources.h>
#include <state/CommandVocabulary.h>
#include <state/ProjectArchive.h>
#include <state/ProjectPersistence.h>
#include <state/PublishService.h>
#include <state/RecordReadiness.h>
#include <state/SongNotes.h>
#include <shadow/ShadowState.h>
#include <ui/ControlHarness.h>
#include <ui/MainComponent.h>

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_cryptography/juce_cryptography.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <sstream>

namespace MusiqueBox {

namespace {

/** Constant-time string comparison for pairing codes, secrets, and bearer tokens. */
bool constantTimeEquals(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i)
        diff |= static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i]);
    return diff == 0;
}

/** Validate ordinary UTF-8 text with no NUL bytes and bounded byte length. */
bool validateUtf8Field(const std::string& text, size_t maxBytes, const char* label, std::string& outError) {
    if (text.size() > maxBytes) {
        outError = std::string(label) + " exceeds the " + std::to_string(maxBytes) + "-byte limit.";
        return false;
    }
    if (text.find('\0') != std::string::npos ||
        !juce::CharPointer_UTF8::isValidString(text.c_str(), static_cast<int>(text.size()))) {
        outError = std::string(label) + " must be valid UTF-8 text without zero bytes.";
        return false;
    }
    return true;
}

/** Build a JSON object with status, code, and human-readable reason. */
juce::var makeStatusObject(const std::string& status, const std::string& code, const std::string& reason) {
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("status", juce::String(status));
    obj->setProperty("code", juce::String(code));
    obj->setProperty("reason", juce::String(reason));
    return juce::var(obj.get());
}

/** Attach song identity and revision metadata to a JSON response object. */
void attachRevisionMeta(juce::var& response, const ProjectState& project, const UndoStack& undoStack) {
    if (auto* obj = response.getDynamicObject()) {
        obj->setProperty("project_id", juce::String(project.projectId));
        obj->setProperty("song_session", static_cast<juce::int64>(currentSongSession()));
        obj->setProperty("current_revision", static_cast<juce::int64>(undoStack.getVersion()));
    }
}

/** Check whether an action name or payload attempts a forbidden capability (Stage 1 security). */
bool isForbiddenCapabilityRequest(const std::string& action, const juce::var& request, std::string& outReason) {
    static const std::set<std::string> kForbiddenActions = {
        "exec", "shell", "run_command", "powershell", "cmd", "bash", "system",
        "read_file", "write_file", "delete_file", "open_project", "save_project",
        "scan_plugins", "install_plugin", "load_vst", "add_insert", "remove_insert",
        "generate_voice", "separate_stems", "analyze_song", "propose_arrangement",
        "generate_variation", "llm", "provider", "eval", "mcp_raw"
    };
    static const std::vector<std::string> kForbiddenPrefixes = {
        "shell_", "shell.", "cmd_", "cmd.", "plugin_", "plugin.", "vst_", "vst.",
        "fs_", "fs.", "file_", "file.", "provider_", "provider.", "ai_", "ai.", "llm_", "llm."
    };
    bool hasForbiddenPrefix = false;
    for (const auto& pfx : kForbiddenPrefixes) {
        if (action.rfind(pfx, 0) == 0) {
            hasForbiddenPrefix = true;
            break;
        }
    }
    if (kForbiddenActions.count(action) > 0 || hasForbiddenPrefix) {
        outReason = "Refused: Remote companion cannot invoke '" + action
                  + "'. Shell, arbitrary filesystem, plugin scan/install, and model/provider calls are forbidden on the remote endpoint.";
        return true;
    }
    if (auto* obj = request.getDynamicObject()) {
        for (const char* forbiddenKey : {"shell_command", "command_line", "plugin_path", "vst_path", "provider_key", "arbitrary_path"}) {
            if (obj->hasProperty(forbiddenKey)) {
                outReason = std::string("Refused: Remote request contains forbidden capability field '")
                          + forbiddenKey + "'.";
                return true;
            }
        }
    }
    return false;
}

/** Check whether a JSON var is a finite number and extract it as double. */
bool readFiniteNumber(const juce::var& container, const char* key, double minVal, double maxVal,
                      double& outValue, std::string& outError) {
    if (!container.hasProperty(key)) {
        outError = std::string("Missing required numeric field '") + key + "'.";
        return false;
    }
    const juce::var v = container[key];
    if (!v.isInt() && !v.isInt64() && !v.isDouble()) {
        outError = std::string("Field '") + key + "' must be a number.";
        return false;
    }
    const double val = static_cast<double>(v);
    if (!std::isfinite(val) || val < minVal || val > maxVal) {
        outError = std::string("Field '") + key + "' must be between "
                 + std::to_string(minVal) + " and " + std::to_string(maxVal) + ".";
        return false;
    }
    outValue = val;
    return true;
}

/** Compute lowercase hex SHA-256 of a file on disk. */
std::string sha256OfFile(const juce::File& file) {
    if (!file.existsAsFile()) return {};
    return juce::SHA256(file).toHexString().toLowerCase().toStdString();
}

/** Compute a deterministic composite SHA-256 for an archive folder. */
std::string sha256OfArchiveFolder(const juce::File& archiveFolder, const juce::File& projectFile) {
    juce::MemoryBlock combined;
    const juce::File contentsJson = archiveFolder.getChildFile(kArchiveContentsJson);
    if (contentsJson.existsAsFile()) {
        juce::MemoryBlock b;
        if (contentsJson.loadFileAsData(b)) combined.append(b.getData(), b.getSize());
    }
    if (projectFile.existsAsFile()) {
        juce::MemoryBlock b;
        if (projectFile.loadFileAsData(b)) combined.append(b.getData(), b.getSize());
    }
    return juce::SHA256(combined.getData(), combined.getSize()).toHexString().toLowerCase().toStdString();
}

/** Deserialize a .tocco song file on disk into `outSong`. */
bool loadProjectStateFromFile(const juce::File& songFile, ProjectState& outSong, std::string* outError) {
    if (!songFile.existsAsFile()) {
        if (outError) *outError = "Song file does not exist: " + songFile.getFullPathName().toStdString();
        return false;
    }
    std::string parseError;
    if (!deserializeProject(songFile.loadFileAsString().toStdString(), outSong, &parseError)) {
        if (outError) *outError = parseError;
        return false;
    }
    outSong.projectFilePath = songFile.getFullPathName().toStdString();
    return true;
}

/** Serialize a ScratchCaptureItem to JSON var. */
juce::var scratchItemToVar(const ScratchCaptureItem& item) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("capture_id", juce::String(item.captureId));
    o->setProperty("title", juce::String::fromUTF8(item.title.c_str()));
    o->setProperty("device_label", juce::String::fromUTF8(item.deviceLabel.c_str()));
    o->setProperty("platform", juce::String::fromUTF8(item.platform.c_str()));
    o->setProperty("created_at", juce::String(item.createdAtIso));
    o->setProperty("sample_rate", item.sampleRate);
    o->setProperty("channels", item.channels);
    o->setProperty("frames", static_cast<juce::int64>(item.numFrames));
    o->setProperty("duration_seconds", item.durationSeconds);
    o->setProperty("sha256", juce::String(item.sha256));
    o->setProperty("wav_path", juce::String(item.wavFilePath));
    o->setProperty("user_notes", juce::String::fromUTF8(item.userNotes.c_str()));
    o->setProperty("musical_intention", juce::String::fromUTF8(item.musicalIntention.c_str()));
    o->setProperty("duplicate_of", juce::String(item.duplicateOfCaptureId));
    o->setProperty("imported_track_id", juce::String(item.importedTrackId));
    o->setProperty("imported_region_id", juce::String(item.importedRegionId));
    o->setProperty("imported_at_beat", item.importedAtBeat);
    return juce::var(o.get());
}

/** Deserialize a ScratchCaptureItem from JSON var. */
bool scratchItemFromVar(const juce::var& v, ScratchCaptureItem& out) {
    if (!v.isObject()) return false;
    out.captureId = v["capture_id"].toString().toStdString();
    out.title = v["title"].toString().toStdString();
    out.deviceLabel = v["device_label"].toString().toStdString();
    out.platform = v["platform"].toString().toStdString();
    out.createdAtIso = v["created_at"].toString().toStdString();
    out.sampleRate = static_cast<int>(v["sample_rate"]);
    out.channels = static_cast<int>(v["channels"]);
    out.numFrames = static_cast<int64_t>(v["frames"]);
    out.durationSeconds = static_cast<double>(v["duration_seconds"]);
    out.sha256 = v["sha256"].toString().toStdString();
    out.wavFilePath = v["wav_path"].toString().toStdString();
    out.userNotes = v["user_notes"].toString().toStdString();
    out.musicalIntention = v["musical_intention"].toString().toStdString();
    out.duplicateOfCaptureId = v["duplicate_of"].toString().toStdString();
    out.importedTrackId = v["imported_track_id"].toString().toStdString();
    out.importedRegionId = v["imported_region_id"].toString().toStdString();
    out.importedAtBeat = v.hasProperty("imported_at_beat") ? static_cast<double>(v["imported_at_beat"]) : -1.0;
    return !out.captureId.empty();
}

/** Serialize an ArchiveHandoffItem to JSON var. */
juce::var archiveHandoffToVar(const ArchiveHandoffItem& item) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("handoff_id", juce::String(item.handoffId));
    o->setProperty("archive_folder", juce::String(item.archiveFolderPath));
    o->setProperty("project_file", juce::String(item.projectFilePath));
    o->setProperty("project_id", juce::String(item.projectId));
    o->setProperty("project_title", juce::String::fromUTF8(item.projectTitle.c_str()));
    o->setProperty("source_revision", juce::String(item.sourceRevision));
    o->setProperty("source_version_number", static_cast<juce::int64>(item.sourceVersionNumber));
    o->setProperty("archive_sha256", juce::String(item.archiveSha256));
    o->setProperty("exported_at", juce::String(item.exportedAtIso));
    o->setProperty("device_label", juce::String::fromUTF8(item.deviceLabel.c_str()));
    o->setProperty("sounds_carried", item.assetCountCopied);
    o->setProperty("named_versions", item.versionCountCopied);
    o->setProperty("conflict_kind", juce::String(item.conflictKind));
    o->setProperty("conflict_sentence", juce::String::fromUTF8(item.conflictSentence.c_str()));
    o->setProperty("reconciled_project_file", juce::String(item.reconciledProjectFilePath));
    o->setProperty("preserved_existing_path", juce::String(item.preservedExistingPath));
    juce::Array<juce::var> probs;
    for (const auto& p : item.selfContainmentProblems) probs.add(juce::String(p));
    o->setProperty("self_containment_problems", probs);
    return juce::var(o.get());
}

/** Deserialize an ArchiveHandoffItem from JSON var. */
bool archiveHandoffFromVar(const juce::var& v, ArchiveHandoffItem& out) {
    if (!v.isObject()) return false;
    out.handoffId = v["handoff_id"].toString().toStdString();
    out.archiveFolderPath = v["archive_folder"].toString().toStdString();
    out.projectFilePath = v["project_file"].toString().toStdString();
    out.projectId = v["project_id"].toString().toStdString();
    out.projectTitle = v["project_title"].toString().toStdString();
    out.sourceRevision = v["source_revision"].toString().toStdString();
    out.sourceVersionNumber = static_cast<uint64_t>(static_cast<juce::int64>(v["source_version_number"]));
    out.archiveSha256 = v["archive_sha256"].toString().toStdString();
    out.exportedAtIso = v["exported_at"].toString().toStdString();
    out.deviceLabel = v["device_label"].toString().toStdString();
    out.assetCountCopied = static_cast<int>(v["sounds_carried"]);
    out.versionCountCopied = static_cast<int>(v["named_versions"]);
    out.conflictKind = v["conflict_kind"].toString().toStdString();
    out.conflictSentence = v["conflict_sentence"].toString().toStdString();
    out.reconciledProjectFilePath = v["reconciled_project_file"].toString().toStdString();
    out.preservedExistingPath = v["preserved_existing_path"].toString().toStdString();
    out.selfContainmentProblems.clear();
    if (auto* arr = v["self_containment_problems"].getArray()) {
        for (const auto& item : *arr) out.selfContainmentProblems.push_back(item.toString().toStdString());
    }
    return !out.handoffId.empty();
}

/** Stop active recording and commit captured takes through UndoStack (matching MCP/GUI). */
bool stopAndCommitIfRecording(ProjectState& project, AudioEngine& engine, UndoStack& undoStack,
                              bool wasRecording, std::string& outError) {
    if (!wasRecording) return true;
    std::vector<AudioEngine::RecordedAudioFile> recordedFiles;
    engine.stopAudioRecording(recordedFiles);
    std::vector<RecordedMidiNote> recordedMidi;
    engine.stopMidiRecording(recordedMidi);
    if (CommitRecordingCommand::hasSomethingToReport(recordedMidi, recordedFiles, engine)) {
        if (!undoStack.executeCommand(
                std::make_unique<CommitRecordingCommand>(recordedMidi, recordedFiles, &engine), project)) {
            outError = "Recording stopped, but the take could not be committed: " + undoStack.getLastErrorMsg();
            return false;
        }
    }
    return true;
}

} // namespace

bool parseStrictDouble(const std::string& text, double minVal, double maxVal,
                       const std::string& fieldLabel, double& outValue, std::string& outError) {
    const std::string trimmed = juce::String(text).trim().toStdString();
    if (trimmed.empty()) {
        outError = fieldLabel + " is required and must be a finite number.";
        return false;
    }
    for (unsigned char c : trimmed) {
        if (c > 127 || std::isspace(c)) {
            outError = fieldLabel + " must be a single valid number without spaces or extra characters.";
            return false;
        }
    }
    char* endPtr = nullptr;
    errno = 0;
    const double val = std::strtod(trimmed.c_str(), &endPtr);
    if (errno == ERANGE || endPtr == trimmed.c_str() || endPtr == nullptr || *endPtr != '\0' || !std::isfinite(val)) {
        outError = fieldLabel + " ('" + trimmed + "') is not a valid finite number.";
        return false;
    }
    if (val < minVal || val > maxVal) {
        outError = fieldLabel + " must be between " + juce::String(minVal, 2).toStdString()
                 + " and " + juce::String(maxVal, 2).toStdString() + ".";
        return false;
    }
    outValue = val;
    return true;
}

bool parseStrictInt(const std::string& text, int minVal, int maxVal,
                    const std::string& fieldLabel, int& outValue, std::string& outError) {
    double asDouble = 0.0;
    if (!parseStrictDouble(text, static_cast<double>(minVal), static_cast<double>(maxVal),
                           fieldLabel, asDouble, outError)) {
        return false;
    }
    if (std::floor(asDouble) != asDouble) {
        outError = fieldLabel + " must be a whole integer.";
        return false;
    }
    outValue = static_cast<int>(asDouble);
    return true;
}

// ==============================================================================
// ImportScratchCaptureCommand
// ==============================================================================

ImportScratchCaptureCommand::ImportScratchCaptureCommand(ScratchCaptureItem capture,
                                                         std::string targetTrackId,
                                                         double startBeat,
                                                         bool appendToSongNotes,
                                                         AudioEngine* engine)
    : mCapture(std::move(capture)),
      mTargetTrackId(std::move(targetTrackId)),
      mStartBeat(startBeat),
      mAppendToSongNotes(appendToSongNotes),
      mEngine(engine) {}

bool ImportScratchCaptureCommand::execute(ProjectState& project) {
    if (!std::isfinite(mStartBeat) || mStartBeat < 0.0 || mStartBeat > 100000.0) {
        mErrorMsg = "Refusal: Scratch import start beat must be between 0 and 100000.";
        return false;
    }
    const juce::File stagedWav(mCapture.wavFilePath);
    if (!stagedWav.existsAsFile()) {
        mErrorMsg = "Refusal: Staged scratch audio file is missing on disk (" + mCapture.wavFilePath + ").";
        return false;
    }
    if (const std::string actualSha = sha256OfFile(stagedWav);
        !mCapture.sha256.empty() && actualSha != mCapture.sha256) {
        mErrorMsg = "Refusal: Staged scratch audio SHA-256 mismatch; file may have been modified.";
        return false;
    }

    juce::AudioFormatManager formats;
    MusiqueBox::registerToccoFormats(formats);
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(stagedWav));
    if (reader == nullptr) {
        mErrorMsg = "Refusal: Could not decode staged scratch audio '" + stagedWav.getFileName().toStdString() + "'.";
        return false;
    }
    const auto admission = admitWholeDecode(reader.get(), stagedWav, "import scratch idea", wholeDecodeLimitsNow(1));
    if (!admission.admitted()) {
        mErrorMsg = admission.sentence;
        return false;
    }

    const double durationSec = reader->sampleRate > 0.0
        ? static_cast<double>(reader->lengthInSamples) / reader->sampleRate
        : mCapture.durationSeconds;
    if (durationSec <= 0.0 || durationSec > RemoteLimits::kMaxScratchDurationSeconds) {
        mErrorMsg = "Refusal: Scratch audio duration must be between 0 and 120 seconds.";
        return false;
    }

    std::string combinedSongNotes = project.songNotes;
    if (mAppendToSongNotes && (!mCapture.userNotes.empty() || !mCapture.musicalIntention.empty())) {
        std::ostringstream noteBlock;
        if (!combinedSongNotes.empty() && combinedSongNotes.back() != '\n') noteBlock << "\n";
        noteBlock << "[Scratch Idea - " << (mCapture.deviceLabel.empty() ? "Companion" : mCapture.deviceLabel);
        if (!mCapture.createdAtIso.empty()) noteBlock << " " << mCapture.createdAtIso;
        noteBlock << "] " << (mCapture.title.empty() ? mCapture.captureId : mCapture.title);
        if (!mCapture.userNotes.empty()) noteBlock << ": " << mCapture.userNotes;
        if (!mCapture.musicalIntention.empty()) noteBlock << " (Musical question: " << mCapture.musicalIntention << ")";
        combinedSongNotes += noteBlock.str();
        const std::string noteRefusal = songNotesRefusal(combinedSongNotes);
        if (!noteRefusal.empty()) {
            mErrorMsg = "Refusal: " + noteRefusal;
            return false;
        }
    }

    Track* existingTrack = nullptr;
    const bool wantsNewTrack = mTargetTrackId.empty() || mTargetTrackId == "new";
    if (!wantsNewTrack) {
        existingTrack = findTrack(project, mTargetTrackId);
        if (existingTrack == nullptr) {
            mErrorMsg = "Refusal: Destination track '" + mTargetTrackId + "' does not exist in this song.";
            return false;
        }
        if (existingTrack->type != TrackType::Audio) {
            mErrorMsg = "Refusal: Destination track '" + existingTrack->name + "' is not an Audio track.";
            return false;
        }
        if (existingTrack->editLocked) {
            mErrorMsg = "Refusal: Track '" + existingTrack->name + "' is locked. Unlock it or choose a new track.";
            return false;
        }
        if (existingTrack->isFrozen) {
            mErrorMsg = "Refusal: Track '" + existingTrack->name + "' is frozen. Unfreeze it or choose a new track.";
            return false;
        }
    }

    // If the song is saved on disk, copy the original WAV into the project's audio folder so the song owns it.
    std::string chosenFilePath = stagedWav.getFullPathName().toStdString();
    std::string chosenFileRef = chosenFilePath;
    if (!project.projectFilePath.empty()) {
        const juce::File projFile(project.projectFilePath);
        const juce::File audioDir = projFile.getParentDirectory().getChildFile("audio");
        if (const std::string spaceErr = storageRefusal(projFile.getParentDirectory(),
                                                        static_cast<uint64_t>(stagedWav.getSize()),
                                                        kStorageSpareBytes);
            !spaceErr.empty()) {
            mErrorMsg = spaceErr;
            return false;
        }
        if (!audioDir.isDirectory() && !audioDir.createDirectory()) {
            mErrorMsg = "Refusal: Could not create project audio directory for scratch import.";
            return false;
        }
        const std::string safeId = mCapture.captureId.empty() ? "scratch" : mCapture.captureId;
        const juce::File destWav = audioDir.getChildFile("scratch_" + juce::String(safeId) + ".wav");
        if (!stagedWav.copyFileTo(destWav)) {
            mErrorMsg = "Refusal: Could not copy scratch audio into project audio folder.";
            return false;
        }
        mCopiedProjectMediaPath = destWav.getFullPathName().toStdString();
        chosenFilePath = mCopiedProjectMediaPath;
        chosenFileRef = "audio/" + destWav.getFileName().toStdString();
    }

    mPreviousTracks = project.tracks;
    mPreviousSongNotes = project.songNotes;

    if (wantsNewTrack) {
        mCreatedNewTrack = true;
        if (mResolvedTrackId.empty())
            mResolvedTrackId = "trk_scratch_" + juce::Uuid().toString().substring(0, 8).toStdString();
        Track newTrack;
        newTrack.id = mResolvedTrackId;
        newTrack.name = mCapture.title.empty() ? "Scratch Idea" : ("Scratch: " + mCapture.title);
        newTrack.type = TrackType::Audio;
        project.tracks.push_back(std::move(newTrack));
        existingTrack = &project.tracks.back();
    } else {
        mCreatedNewTrack = false;
        mResolvedTrackId = existingTrack->id;
    }

    if (mCreatedRegionId.empty())
        mCreatedRegionId = "reg_scratch_" + juce::Uuid().toString().substring(0, 8).toStdString();

    const double lengthBeats = std::max(0.25, project.tempoMap.beatsSpanForSeconds(mStartBeat, durationSec, project.bpm));
    Region region;
    region.id = mCreatedRegionId;
    region.name = mCapture.title.empty() ? "Scratch Capture" : mCapture.title;
    region.type = RegionType::Audio;
    region.startBeat = mStartBeat;
    region.lengthBeats = lengthBeats;
    region.clipStartBeat = 0.0;
    region.loopOriginalBpm = project.bpm;
    region.fileReference = chosenFileRef;

    Take rootTake;
    rootTake.takeId = "take_" + mCreatedRegionId;
    rootTake.label = region.name;
    rootTake.source = TakeSource::Recorded;
    rootTake.fileReference = chosenFileRef;
    rootTake.capturedLengthBeats = lengthBeats;
    rootTake.sourceBpm = project.bpm;
    region.takes.push_back(std::move(rootTake));
    region.activeTakeId = region.takes.front().takeId;

    existingTrack->regions.push_back(std::move(region));
    project.songNotes = combinedSongNotes;

    if (mEngine != nullptr) {
        std::string syncError;
        syncEngineTracks(project, *mEngine, &syncError);
        mEngine->syncProjectGlobalState(project);
    }

    mResultMsg = "Imported scratch capture '" + (mCapture.title.empty() ? mCapture.captureId : mCapture.title)
               + "' onto track '" + existingTrack->name + "' at beat "
               + juce::String(mStartBeat, 2).toStdString() + ".";
    return true;
}

bool ImportScratchCaptureCommand::undo(ProjectState& project) {
    project.tracks = mPreviousTracks;
    project.songNotes = mPreviousSongNotes;
    if (mEngine != nullptr) {
        std::string syncError;
        syncEngineTracks(project, *mEngine, &syncError);
        mEngine->syncProjectGlobalState(project);
    }
    if (!mCopiedProjectMediaPath.empty()) {
        juce::File copiedFile(mCopiedProjectMediaPath);
        if (copiedFile.existsAsFile()) {
            copiedFile.deleteFile();
        }
    }
    return true;
}

// ==============================================================================
// ReconcileArchiveHandoffCommand
// ==============================================================================

ReconcileArchiveHandoffCommand::ReconcileArchiveHandoffCommand(ArchiveHandoffItem handoff,
                                                               juce::File destinationParentFolder,
                                                               std::string policy,
                                                               std::string openProjectId,
                                                               uint64_t openRevision,
                                                               ArchiveHandoffItem* outReconciled)
    : mHandoff(std::move(handoff)),
      mDestinationParentFolder(std::move(destinationParentFolder)),
      mPolicy(std::move(policy)),
      mOpenProjectId(std::move(openProjectId)),
      mOpenRevision(openRevision),
      mOutReconciled(outReconciled) {}

bool ReconcileArchiveHandoffCommand::execute(ProjectState&) {
    const juce::File srcArchive(mHandoff.archiveFolderPath);
    if (!srcArchive.isDirectory()) {
        mErrorMsg = "Refusal: Staged archive handoff folder does not exist (" + mHandoff.archiveFolderPath + ").";
        return false;
    }
    if (!mHandoff.selfContainmentProblems.empty()) {
        mErrorMsg = "Refusal: Archive handoff is not self-contained: " + mHandoff.selfContainmentProblems.front();
        return false;
    }
    if (!mDestinationParentFolder.isDirectory() && !mDestinationParentFolder.createDirectory()) {
        mErrorMsg = "Refusal: Cannot create handoff destination folder '"
                  + mDestinationParentFolder.getFullPathName().toStdString() + "'.";
        return false;
    }

    const juce::String baseName = srcArchive.getFileName();
    const juce::File directDest = mDestinationParentFolder.getChildFile(baseName);
    const bool destExists = directDest.exists();
    const bool openSongCollision = !mOpenProjectId.empty() && mHandoff.projectId == mOpenProjectId;
    const bool olderOrEqualRevision = openSongCollision && mHandoff.sourceVersionNumber <= mOpenRevision;
    const bool hasConflict = (mHandoff.conflictKind != "none") || destExists || openSongCollision || olderOrEqualRevision;

    const bool keepBothRequested = (mPolicy == "keep_both" || mPolicy == "versioned_import");
    if (hasConflict && !keepBothRequested) {
        std::string why = !mHandoff.conflictSentence.empty()
            ? mHandoff.conflictSentence
            : (destExists
                ? "Destination folder '" + directDest.getFullPathName().toStdString() + "' already exists."
                : "Incoming archive matches the open project or is an older/duplicate transfer.");
        mErrorMsg = "Refusal: Silent overwrite is not permitted (" + why
                  + "). Choose 'keep_both' (versioned import) so both versions are preserved.";
        return false;
    }

    juce::File finalDest = directDest;
    if (hasConflict || finalDest.exists()) {
        if (destExists)
            mHandoff.preservedExistingPath = directDest.getFullPathName().toStdString();
        for (int ver = 2; ver <= 500; ++ver) {
            const juce::File candidate = mDestinationParentFolder.getChildFile(
                baseName + "-handoff-v" + juce::String(ver));
            if (!candidate.exists()) {
                finalDest = candidate;
                break;
            }
        }
    }

    if (finalDest.exists()) {
        mErrorMsg = "Refusal: Could not find an unused versioned folder name in '"
                  + mDestinationParentFolder.getFullPathName().toStdString() + "'.";
        return false;
    }

    const juce::File stagingDir = mDestinationParentFolder.getChildFile(
        ".tocco_handoff_stage_" + juce::Uuid().toString());
    if (!srcArchive.copyDirectoryTo(stagingDir)) {
        stagingDir.deleteRecursively();
        mErrorMsg = "Refusal: Failed to stage archive handoff copy.";
        return false;
    }
    if (!stagingDir.moveFileTo(finalDest)) {
        stagingDir.deleteRecursively();
        mErrorMsg = "Refusal: Failed to publish reconciled archive folder into '"
                  + finalDest.getFullPathName().toStdString() + "'.";
        return false;
    }

    juce::Array<juce::File> toccoFiles = finalDest.findChildFiles(juce::File::findFiles, false, "*.mbx;*.tocco");
    const juce::File reconciledSong = toccoFiles.isEmpty()
        ? finalDest.getChildFile(juce::File(mHandoff.projectFilePath).getFileName())
        : toccoFiles.getFirst();

    ProjectState loaded;
    std::string loadError;
    if (!reconciledSong.existsAsFile() || !loadProjectStateFromFile(reconciledSong, loaded, &loadError)) {
        finalDest.deleteRecursively();
        mErrorMsg = "Refusal: Reconciled archive song file could not be verified: " + loadError;
        return false;
    }
    const auto problems = archiveSelfContainmentProblems(loaded, finalDest);
    if (!problems.empty()) {
        finalDest.deleteRecursively();
        mErrorMsg = "Refusal: Reconciled archive failed self-containment verification: " + problems.front();
        return false;
    }

    mReconciledFolder = finalDest.getFullPathName().toStdString();
    mReconciledProjectFile = reconciledSong.getFullPathName().toStdString();
    mHandoff.reconciledProjectFilePath = mReconciledProjectFile;
    if (mOutReconciled != nullptr)
        *mOutReconciled = mHandoff;
    mResultMsg = "Reconciled archive handoff into '" + mReconciledFolder
               + "' (" + (hasConflict ? "keep_both versioned import" : "clean import") + ").";
    return true;
}

bool ReconcileArchiveHandoffCommand::undo(ProjectState&) {
    if (!mReconciledFolder.empty()) {
        juce::File folder(mReconciledFolder);
        if (folder.isDirectory()) folder.deleteRecursively();
    }
    return true;
}

// ==============================================================================
// RemoteService
// ==============================================================================

#include "RemoteHttpServer.inc"

RemoteService& RemoteService::instance() {
    static RemoteService sInstance;
    return sInstance;
}

juce::File RemoteService::defaultStorageDirectory() {
    return toccoApplicationDataDirectory().getChildFile("remote");
}

RemoteService::RemoteService(juce::File storageDir)
    : mStorageDir(std::move(storageDir)) {
    std::lock_guard<std::mutex> lock(mMutex);
    loadInboxStateLocked();
}

RemoteService::~RemoteService() {
    stopEndpoint();
}

int64_t RemoteService::nowMs() const {
    if (mFixedNowMs.has_value()) return *mFixedNowMs;
    return juce::Time::currentTimeMillis();
}

void RemoteService::setNowMsForTesting(std::optional<int64_t> fixedNowMs) {
    std::lock_guard<std::mutex> lock(mMutex);
    mFixedNowMs = fixedNowMs;
}

void RemoteService::advanceClockForTesting(int64_t deltaMs) {
    std::lock_guard<std::mutex> lock(mMutex);
    if (!mFixedNowMs.has_value())
        mFixedNowMs = juce::Time::currentTimeMillis();
    *mFixedNowMs += deltaMs;
}

void RemoteService::setEnabled(bool enabled, ProjectState* project, AudioEngine* engine) {
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mEnabled = enabled;
        if (!mEnabled) {
            for (auto& [id, session] : mSessionsById) {
                releaseSessionPerformanceStateLocked(session,
                    project ? project : mBoundProject,
                    engine ? engine : mBoundEngine,
                    "remote_disabled");
                session.connected = false;
            }
        }
    }
    if (!enabled) {
        stopEndpoint();
    }
}

bool RemoteService::isEnabled() const {
    std::lock_guard<std::mutex> lock(mMutex);
    return mEnabled;
}

juce::var RemoteService::createInvitation(const std::string& deviceHint, int64_t ttlMs) {
    std::lock_guard<std::mutex> lock(mMutex);
    if (!mEnabled) {
        return makeStatusObject("refused", "remote_disabled",
            "Refusal: Remote companion control is disabled. Enable Remote Control in View > Remote & Companion first.");
    }
    std::string hintError;
    if (!validateUtf8Field(deviceHint, 256, "Device hint", hintError)) {
        return makeStatusObject("refused", "invalid_device_hint", "Refusal: " + hintError);
    }
    const int64_t clampedTtl = std::clamp<int64_t>(ttlMs, 1000, 30 * 60 * 1000);
    const int64_t now = nowMs();

    RemoteInvitation inv;
    inv.invitationId = "inv_" + juce::Uuid().toString().substring(0, 12).toStdString();
    juce::Random rng(now ^ static_cast<int64_t>(juce::Uuid().hash()));
    const int partA = 100 + rng.nextInt(900);
    const int partB = 100 + rng.nextInt(900);
    inv.pairingCode = std::to_string(partA) + "-" + std::to_string(partB);
    inv.invitationSecret = juce::Uuid().toString().toStdString();
    inv.deviceHint = deviceHint;
    inv.createdAtMs = now;
    inv.expiresAtMs = now + clampedTtl;
    inv.consumed = false;

    mInvitations[inv.invitationId] = inv;

    juce::DynamicObject::Ptr out = new juce::DynamicObject();
    out->setProperty("status", "ok");
    out->setProperty("invitation_id", juce::String(inv.invitationId));
    out->setProperty("pairing_code", juce::String(inv.pairingCode));
    out->setProperty("invitation_secret", juce::String(inv.invitationSecret));
    out->setProperty("device_hint", juce::String::fromUTF8(inv.deviceHint.c_str()));
    out->setProperty("created_at_ms", static_cast<juce::int64>(inv.createdAtMs));
    out->setProperty("expires_at_ms", static_cast<juce::int64>(inv.expiresAtMs));
    out->setProperty("ttl_ms", static_cast<juce::int64>(clampedTtl));
    return juce::var(out.get());
}

juce::var RemoteService::requestPairing(const std::string& invitationId,
                                        const std::string& pairingCode,
                                        const std::string& invitationSecret,
                                        const std::string& clientLabel,
                                        const std::string& platform) {
    std::lock_guard<std::mutex> lock(mMutex);
    if (!mEnabled) {
        return makeStatusObject("refused", "remote_disabled",
            "Refusal: Remote companion control is disabled on the desktop.");
    }
    std::string fieldError;
    if (clientLabel.empty() || !validateUtf8Field(clientLabel, 128, "Client label", fieldError) ||
        !validateUtf8Field(platform, 64, "Platform", fieldError)) {
        return makeStatusObject("refused", "invalid_client_metadata",
            "Refusal: Companion must provide a valid client_label and platform.");
    }

    auto it = mInvitations.find(invitationId);
    if (it == mInvitations.end()) {
        return makeStatusObject("refused", "invitation_not_found",
            "Refusal: Pairing invitation '" + invitationId + "' was not found.");
    }
    RemoteInvitation& inv = it->second;
    const int64_t now = nowMs();
    if (now > inv.expiresAtMs) {
        return makeStatusObject("refused", "invitation_expired",
            "Refusal: Pairing invitation has expired. Generate a new invitation at the desktop.");
    }
    if (inv.consumed) {
        return makeStatusObject("refused", "invitation_already_used",
            "Refusal: Pairing invitation was already used. Each invitation is single-use.");
    }
    if (!constantTimeEquals(inv.pairingCode, pairingCode) ||
        (!inv.invitationSecret.empty() && !invitationSecret.empty() &&
         !constantTimeEquals(inv.invitationSecret, invitationSecret))) {
        return makeStatusObject("refused", "invalid_pairing_code",
            "Refusal: Pairing code or invitation secret did not match.");
    }

    inv.consumed = true;
    RemoteSession session;
    session.sessionId = "sess_" + juce::Uuid().toString().substring(0, 12).toStdString();
    session.sessionToken = "tok_" + juce::Uuid().toString().toStdString() + "_" + juce::Uuid().toString().toStdString();
    session.pollSecret = "poll_" + juce::Uuid().toString().toStdString();
    session.invitationId = invitationId;
    session.clientLabel = clientLabel;
    session.platform = platform.empty() ? "companion_web" : platform;
    session.status = RemoteSessionStatus::PendingConfirmation;
    session.createdAtMs = now;
    session.lastSeenMs = now;
    inv.consumedBySessionId = session.sessionId;

    mSessionsById[session.sessionId] = session;

    juce::DynamicObject::Ptr out = new juce::DynamicObject();
    out->setProperty("status", "pending_confirmation");
    out->setProperty("code", "awaiting_desktop_confirmation");
    out->setProperty("session_id", juce::String(session.sessionId));
    // Only this reply carries the poll secret; status summaries never do.
    out->setProperty("poll_secret", juce::String(session.pollSecret));
    out->setProperty("reason", "Pairing requested. Confirm the pairing on the Tocco desktop window to activate control.");
    return juce::var(out.get());
}

juce::var RemoteService::pollPairing(const std::string& sessionId, const std::string& pollSecret) {
    std::lock_guard<std::mutex> lock(mMutex);
    auto it = mSessionsById.find(sessionId);
    if (it == mSessionsById.end() || pollSecret.empty() ||
        !constantTimeEquals(it->second.pollSecret, pollSecret)) {
        return makeStatusObject("refused", "session_not_found",
            "Refusal: No pairing request matches this device. Request pairing again.");
    }
    RemoteSession& session = it->second;
    if (session.status == RemoteSessionStatus::PendingConfirmation) {
        return makeStatusObject("pending_confirmation", "awaiting_desktop_confirmation",
            "Waiting for the pairing to be confirmed on the Tocco desktop window.");
    }
    if (session.status != RemoteSessionStatus::Active) {
        return makeStatusObject("refused", "pairing_not_active",
            "Refusal: This pairing is " + std::string(remoteSessionStatusToString(session.status)) + ".");
    }
    if (session.tokenDelivered) {
        return makeStatusObject("refused", "token_already_delivered",
            "Refusal: This pairing was already collected. Pair again from the desktop.");
    }
    session.tokenDelivered = true;
    juce::DynamicObject::Ptr out = new juce::DynamicObject();
    out->setProperty("status", "ok");
    out->setProperty("code", "pairing_confirmed");
    out->setProperty("session_id", juce::String(session.sessionId));
    out->setProperty("session_token", juce::String(session.sessionToken));
    out->setProperty("reason", "Paired. This device can now control Tocco.");
    return juce::var(out.get());
}

juce::var RemoteService::confirmPairing(const std::string& sessionId, bool accept) {
    std::lock_guard<std::mutex> lock(mMutex);
    auto it = mSessionsById.find(sessionId);
    if (it == mSessionsById.end()) {
        return makeStatusObject("refused", "session_not_found",
            "Refusal: Pending pairing session '" + sessionId + "' was not found.");
    }
    RemoteSession& session = it->second;
    if (session.status != RemoteSessionStatus::PendingConfirmation) {
        return makeStatusObject("refused", "session_not_pending",
            "Refusal: Session '" + sessionId + "' is already " + remoteSessionStatusToString(session.status) + ".");
    }
    if (!accept) {
        session.status = RemoteSessionStatus::Rejected;
        session.connected = false;
        mSessionIdByToken.erase(session.sessionToken);
        return makeStatusObject("ok", "pairing_rejected",
            "Pairing request from '" + session.clientLabel + "' was rejected.");
    }

    session.status = RemoteSessionStatus::Active;
    session.connected = true;
    session.lastSeenMs = nowMs();
    mSessionIdByToken[session.sessionToken] = session.sessionId;

    juce::DynamicObject::Ptr out = new juce::DynamicObject();
    out->setProperty("status", "ok");
    out->setProperty("code", "pairing_confirmed");
    out->setProperty("session_id", juce::String(session.sessionId));
    out->setProperty("session_token", juce::String(session.sessionToken));
    out->setProperty("client_label", juce::String::fromUTF8(session.clientLabel.c_str()));
    out->setProperty("reason", "Paired '" + juce::String::fromUTF8(session.clientLabel.c_str()) + "' for bounded remote control.");
    return juce::var(out.get());
}

void RemoteService::releaseSessionPerformanceStateLocked(RemoteSession& session,
                                                         ProjectState* project,
                                                         AudioEngine* engine,
                                                         const std::string& /*reason*/) {
    ProjectState* proj = project ? project : mBoundProject;
    AudioEngine* eng = engine ? engine : mBoundEngine;

    if (!session.heldNotes.empty()) {
        for (const auto& held : session.heldNotes) {
            if (eng != nullptr) {
                eng->recordIncomingMidiMessage(juce::MidiMessage::noteOff(held.channel, held.pitch), -1);
                eng->triggerLiveNoteOff(held.trackMeterIndex, held.pitch, true);
            }
            if (auto* mainComp = ControlHarness::activeSurface()) {
                mainComp->getMidiCollectorForTest().addMessageToQueue(
                    juce::MidiMessage::noteOff(held.channel, held.pitch, 0.0f));
            }
        }
        session.heldNotes.clear();
        if (eng != nullptr) {
            eng->releaseLiveArpeggios();
        }
    }

    bool resyncNeeded = false;
    if (session.activeMixGesture.has_value() && session.activeMixGesture->active) {
        if (proj != nullptr) {
            if (Track* t = findTrack(*proj, session.activeMixGesture->trackId)) {
                if (session.activeMixGesture->parameterId == "volume")
                    t->volumeDb = session.activeMixGesture->initialValue;
                else
                    t->pan = session.activeMixGesture->initialValue;
            }
        }
        if (eng != nullptr) {
            eng->clearLiveFaderOverrides();
        }
        session.activeMixGesture.reset();
        resyncNeeded = true;
    }

    if (session.activePatchGesture && session.activePatchGesture->active()) {
        session.activePatchGesture->cancel();
        session.activePatchGesture.reset();
        session.activePatchGestureTrackId.clear();
        resyncNeeded = true;
    }

    if (resyncNeeded && proj != nullptr && eng != nullptr) {
        std::string syncError;
        syncEngineTracks(*proj, *eng, &syncError);
        eng->syncProjectGlobalState(*proj);
    }
}

juce::var RemoteService::revokeSession(const std::string& sessionIdOrToken,
                                       ProjectState* project,
                                       AudioEngine* engine) {
    std::lock_guard<std::mutex> lock(mMutex);
    std::string resolvedId = sessionIdOrToken;
    if (auto tokIt = mSessionIdByToken.find(sessionIdOrToken); tokIt != mSessionIdByToken.end()) {
        resolvedId = tokIt->second;
    }
    auto it = mSessionsById.find(resolvedId);
    if (it == mSessionsById.end()) {
        return makeStatusObject("refused", "session_not_found",
            "Refusal: Remote session '" + sessionIdOrToken + "' was not found.");
    }
    RemoteSession& session = it->second;
    releaseSessionPerformanceStateLocked(session, project, engine, "session_revoked");
    session.status = RemoteSessionStatus::Revoked;
    session.connected = false;
    mSessionIdByToken.erase(session.sessionToken);

    return makeStatusObject("ok", "session_revoked",
        "Revoked remote session for '" + session.clientLabel + "' and released any held notes or gestures.");
}

juce::var RemoteService::revokeAllSessions(ProjectState* project, AudioEngine* engine) {
    std::lock_guard<std::mutex> lock(mMutex);
    int count = 0;
    for (auto& [id, session] : mSessionsById) {
        if (session.status == RemoteSessionStatus::Active ||
            session.status == RemoteSessionStatus::PendingConfirmation) {
            releaseSessionPerformanceStateLocked(session, project, engine, "revoke_all");
            session.status = RemoteSessionStatus::Revoked;
            session.connected = false;
            ++count;
        }
    }
    mSessionIdByToken.clear();
    return makeStatusObject("ok", "all_sessions_revoked",
        "Revoked " + std::to_string(count) + " remote session(s) and released all held notes and gestures.");
}

juce::var RemoteService::disconnectSession(const std::string& sessionIdOrToken,
                                           const std::string& reason,
                                           ProjectState* project,
                                           AudioEngine* engine) {
    std::lock_guard<std::mutex> lock(mMutex);
    std::string resolvedId = sessionIdOrToken;
    if (auto tokIt = mSessionIdByToken.find(sessionIdOrToken); tokIt != mSessionIdByToken.end()) {
        resolvedId = tokIt->second;
    }
    auto it = mSessionsById.find(resolvedId);
    if (it == mSessionsById.end()) {
        return makeStatusObject("refused", "session_not_found",
            "Refusal: Remote session '" + sessionIdOrToken + "' was not found.");
    }
    RemoteSession& session = it->second;
    releaseSessionPerformanceStateLocked(session, project, engine, reason.empty() ? "disconnect" : reason);
    session.connected = false;

    juce::DynamicObject::Ptr out = new juce::DynamicObject();
    out->setProperty("status", "ok");
    out->setProperty("code", "session_disconnected");
    out->setProperty("session_id", juce::String(session.sessionId));
    out->setProperty("reason", "Session disconnected cleanly; held notes and incomplete gestures were released.");
    return juce::var(out.get());
}

int RemoteService::sweepExpiredSessions(ProjectState& project, AudioEngine& engine, int64_t timeoutMs) {
    std::lock_guard<std::mutex> lock(mMutex);
    const int64_t now = nowMs();
    int cleaned = 0;
    for (auto& [id, session] : mSessionsById) {
        if (session.status == RemoteSessionStatus::Active && session.connected &&
            (now - session.lastSeenMs) > timeoutMs) {
            releaseSessionPerformanceStateLocked(session, &project, &engine, "heartbeat_timeout");
            session.connected = false;
            ++cleaned;
        }
    }
    return cleaned;
}

void RemoteService::reconcileSongContext(ProjectState& project, AudioEngine& engine) {
    std::lock_guard<std::mutex> lock(mMutex);
    const uint64_t songSess = currentSongSession();
    if (mLastSeenProjectId.empty() && mLastSeenSongSession == 0) {
        mLastSeenProjectId = project.projectId;
        mLastSeenSongSession = songSess;
        return;
    }
    if (project.projectId != mLastSeenProjectId || songSess != mLastSeenSongSession) {
        for (auto& [id, session] : mSessionsById) {
            releaseSessionPerformanceStateLocked(session, &project, &engine, "project_switched");
            session.boundProjectId = project.projectId;
            session.boundSongSession = songSess;
        }
        mLastSeenProjectId = project.projectId;
        mLastSeenSongSession = songSess;
    }
}

void RemoteService::cancelActiveGestures(AudioEngine& engine, ProjectState* project) {
    std::lock_guard<std::mutex> lock(mMutex);
    for (auto& [id, session] : mSessionsById) {
        releaseSessionPerformanceStateLocked(session, project, &engine, "song_switched");
    }
}

juce::var RemoteService::handleRemoteJsonString(const std::string& jsonText,
                                                ProjectState& project,
                                                AudioEngine& engine,
                                                UndoStack& undoStack) {
    if (jsonText.size() > RemoteLimits::kMaxControlJsonBytes) {
        return makeStatusObject("refused", "payload_too_large",
            "Refusal: Remote control JSON exceeds 64 KB limit.");
    }
    juce::var parsed;
    if (juce::JSON::parse(juce::String::fromUTF8(jsonText.c_str(), static_cast<int>(jsonText.size())), parsed).failed()
        || !parsed.isObject()) {
        return makeStatusObject("refused", "malformed_json",
            "Refusal: Remote request body is not a valid JSON object.");
    }
    return handleRemoteRequest(parsed, project, engine, undoStack);
}

juce::var RemoteService::handleRemoteRequest(const juce::var& request,
                                             ProjectState& project,
                                             AudioEngine& engine,
                                             UndoStack& undoStack) {
    const double startHiResMs = juce::Time::getMillisecondCounterHiRes();
    reconcileSongContext(project, engine);

    std::lock_guard<std::mutex> lock(mMutex);
    if (!request.isObject()) {
        return makeStatusObject("refused", "invalid_request", "Refusal: Remote request must be a JSON object.");
    }

    const std::string action = request["action"].toString().toStdString();
    if (action.empty()) {
        return makeStatusObject("refused", "missing_action", "Refusal: Remote request must name an 'action'.");
    }

    // 1. Check forbidden capabilities first so shell/file/plugin/provider probes are always named as security refusals.
    std::string forbiddenReason;
    if (isForbiddenCapabilityRequest(action, request, forbiddenReason)) {
        auto resp = makeStatusObject("refused", "forbidden_capability", forbiddenReason);
        attachRevisionMeta(resp, project, undoStack);
        return resp;
    }

    // 2. Check remote enablement.
    if (!mEnabled) {
        auto resp = makeStatusObject("refused", "remote_disabled",
            "Refusal: Remote companion control is disabled on the desktop.");
        attachRevisionMeta(resp, project, undoStack);
        return resp;
    }

    // 3. Validate pairing session / bearer token.
    const std::string token = request["session_token"].toString().toStdString();
    if (token.empty()) {
        auto resp = makeStatusObject("refused", "unpaired_client",
            "Refusal: Missing session_token. Pair this device with Tocco at the desktop first.");
        attachRevisionMeta(resp, project, undoStack);
        return resp;
    }

    RemoteSession* sessionPtr = nullptr;
    if (auto tokIt = mSessionIdByToken.find(token); tokIt != mSessionIdByToken.end()) {
        if (auto sessIt = mSessionsById.find(tokIt->second); sessIt != mSessionsById.end())
            sessionPtr = &sessIt->second;
    } else {
        for (auto& [id, candidate] : mSessionsById) {
            if (constantTimeEquals(candidate.sessionToken, token)) {
                sessionPtr = &candidate;
                break;
            }
        }
    }

    if (sessionPtr == nullptr) {
        auto resp = makeStatusObject("refused", "unpaired_client",
            "Refusal: Unknown or unpaired session_token.");
        attachRevisionMeta(resp, project, undoStack);
        return resp;
    }

    if (sessionPtr->status == RemoteSessionStatus::PendingConfirmation) {
        auto resp = makeStatusObject("refused", "pairing_not_confirmed",
            "Refusal: Pairing has not been confirmed at the desktop yet.");
        attachRevisionMeta(resp, project, undoStack);
        return resp;
    }
    if (sessionPtr->status == RemoteSessionStatus::Revoked ||
        sessionPtr->status == RemoteSessionStatus::Rejected) {
        auto resp = makeStatusObject("refused", "session_revoked",
            "Refusal: This companion session has been revoked at the desktop.");
        attachRevisionMeta(resp, project, undoStack);
        return resp;
    }

    RemoteSession& session = *sessionPtr;
    session.lastSeenMs = nowMs();
    session.connected = true;

    // 4. Sequence & Idempotency checks (packet duplication & out-of-order protection).
    const std::string reqId = request["request_id"].toString().toStdString();
    if (!reqId.empty()) {
        if (auto cacheIt = session.requestIdReplies.find(reqId); cacheIt != session.requestIdReplies.end()) {
            juce::var replay = cacheIt->second.clone();
            if (auto* o = replay.getDynamicObject()) o->setProperty("duplicate_replayed", true);
            return replay;
        }
    }

    uint64_t seq = 0;
    if (request.hasProperty("sequence")) {
        const juce::var seqVar = request["sequence"];
        if (!seqVar.isInt() && !seqVar.isInt64()) {
            auto resp = makeStatusObject("refused", "invalid_sequence",
                "Refusal: 'sequence' must be a positive integer.");
            attachRevisionMeta(resp, project, undoStack);
            return resp;
        }
        const int64_t rawSeq = static_cast<int64_t>(seqVar);
        if (rawSeq <= 0) {
            auto resp = makeStatusObject("refused", "invalid_sequence",
                "Refusal: 'sequence' must be >= 1.");
            attachRevisionMeta(resp, project, undoStack);
            return resp;
        }
        seq = static_cast<uint64_t>(rawSeq);
        if (auto seqIt = session.sequenceReplies.find(seq); seqIt != session.sequenceReplies.end()) {
            const std::string prevAction = session.sequenceActions[seq];
            if (prevAction.empty() || prevAction == action) {
                juce::var replay = seqIt->second.clone();
                if (auto* o = replay.getDynamicObject()) o->setProperty("duplicate_replayed", true);
                return replay;
            }
        }
        if (seq <= session.lastSequence) {
            auto resp = makeStatusObject("refused", "out_of_order_sequence",
                "Refusal: Out-of-order packet (sequence " + std::to_string(seq)
                + " arrived after sequence " + std::to_string(session.lastSequence) + ").");
            if (auto* o = resp.getDynamicObject())
                o->setProperty("last_sequence", static_cast<juce::int64>(session.lastSequence));
            attachRevisionMeta(resp, project, undoStack);
            return resp;
        }
    }

    // 5. Song identity & revision conflict checks for mutating actions.
    const bool isReadOnly = (action == "get_state" || action == "heartbeat");
    if (!isReadOnly) {
        if (request.hasProperty("project_id")) {
            const std::string reqProjId = request["project_id"].toString().toStdString();
            if (!reqProjId.empty() && !project.projectId.empty() && reqProjId != project.projectId) {
                releaseSessionPerformanceStateLocked(session, &project, &engine, "project_switched");
                auto resp = makeStatusObject("conflict", "project_switched",
                    "Conflict: The desktop switched to a different song ('" + project.projectId
                    + "'). Companion state has been refreshed; no changes were made to the new song.");
                attachRevisionMeta(resp, project, undoStack);
                return resp;
            }
        }
        if (request.hasProperty("song_session")) {
            const uint64_t reqSongSess = static_cast<uint64_t>(static_cast<juce::int64>(request["song_session"]));
            if (reqSongSess != 0 && reqSongSess != currentSongSession()) {
                releaseSessionPerformanceStateLocked(session, &project, &engine, "project_switched");
                auto resp = makeStatusObject("conflict", "project_switched",
                    "Conflict: The desktop opened or created a different song session.");
                if (auto* o = resp.getDynamicObject())
                    o->setProperty("current_song", buildBoundedSongStateVarLocked(project, engine, undoStack));
                attachRevisionMeta(resp, project, undoStack);
                return resp;
            }
        }
        // Stopping and playing notes edit nothing in the song, and a note-off or
        // Stop refused over a stale revision leaves sound ringing. They skip the check.
        const bool releasesOrPlaysSound = action == "transport.stop" ||
            action.rfind("performance.", 0) == 0 || action.rfind("session.", 0) == 0;
        if (request.hasProperty("expected_revision") && !releasesOrPlaysSound) {
            const juce::var revVar = request["expected_revision"];
            if (!revVar.isInt() && !revVar.isInt64()) {
                auto resp = makeStatusObject("refused", "invalid_revision",
                    "Refusal: 'expected_revision' must be an integer.");
                attachRevisionMeta(resp, project, undoStack);
                return resp;
            }
            const int64_t expectedRev = static_cast<int64_t>(revVar);
            if (expectedRev >= 0 && static_cast<uint64_t>(expectedRev) != undoStack.getVersion()) {
                auto resp = makeStatusObject("conflict", "revision_conflict",
                    "Conflict: Desktop song is at revision " + std::to_string(undoStack.getVersion())
                    + " (companion expected " + std::to_string(expectedRev)
                    + "). Local desktop edits are authoritative; refresh companion state.");
                if (auto* o = resp.getDynamicObject()) {
                    o->setProperty("expected_revision", static_cast<juce::int64>(expectedRev));
                    o->setProperty("current_song", buildBoundedSongStateVarLocked(project, engine, undoStack));
                }
                attachRevisionMeta(resp, project, undoStack);
                return resp;
            }
        }
    }

    session.boundProjectId = project.projectId;
    session.boundSongSession = currentSongSession();
    if (seq > session.lastSequence)
        session.lastSequence = seq;

    juce::var response = dispatchAuthenticatedActionLocked(session, action, request, project, engine, undoStack);
    attachRevisionMeta(response, project, undoStack);
    const double elapsedMs = std::max(0.0, juce::Time::getMillisecondCounterHiRes() - startHiResMs);
    if (auto* o = response.getDynamicObject()) {
        o->setProperty("session_id", juce::String(session.sessionId));
        o->setProperty("sequence", static_cast<juce::int64>(session.lastSequence));
        o->setProperty("duplicate_replayed", false);
        o->setProperty("tocco_handled_ms", elapsedMs);
        if (!o->hasProperty("song"))
            o->setProperty("song", buildBoundedSongStateVarLocked(project, engine, undoStack));
    }

    if (seq > 0) {
        session.sequenceReplies[seq] = response.clone();
        session.sequenceActions[seq] = action;
        while (session.sequenceReplies.size() > RemoteLimits::kMaxCachedSequenceReplies) {
            session.sequenceActions.erase(session.sequenceReplies.begin()->first);
            session.sequenceReplies.erase(session.sequenceReplies.begin());
        }
    }
    if (!reqId.empty()) {
        session.requestIdReplies[reqId] = response.clone();
        while (session.requestIdReplies.size() > RemoteLimits::kMaxCachedSequenceReplies)
            session.requestIdReplies.erase(session.requestIdReplies.begin());
    }

    return response;
}

juce::var RemoteService::dispatchAuthenticatedActionLocked(RemoteSession& session,
                                                           const std::string& action,
                                                           const juce::var& request,
                                                           ProjectState& project,
                                                           AudioEngine& engine,
                                                           UndoStack& undoStack) {
    if (action == "get_state" || action == "heartbeat" || action == "session.heartbeat" || action == "session.status") {
        juce::var out = makeStatusObject("ok", "state_snapshot", "Companion state snapshot.");
        if (auto* o = out.getDynamicObject()) {
            o->setProperty("song", buildBoundedSongStateVarLocked(project, engine, undoStack));
        }
        return out;
    }

    if (action == "transport_play" || action == "transport.play") {
        if (!undoStack.executeDirect(std::make_unique<TransportPlayCommand>(engine), project)) {
            return makeStatusObject("refused", "command_refused", undoStack.getLastErrorMsg());
        }
        return makeStatusObject("ok", "transport_playing", "Playback started.");
    }

    if (action == "transport_stop" || action == "transport.stop") {
        const bool wasRecording = engine.isRecording();
        if (!undoStack.executeDirect(std::make_unique<TransportStopCommand>(engine), project)) {
            return makeStatusObject("refused", "command_refused", undoStack.getLastErrorMsg());
        }
        std::string commitErr;
        if (!stopAndCommitIfRecording(project, engine, undoStack, wasRecording, commitErr)) {
            return makeStatusObject("refused", "commit_failed", commitErr);
        }
        releaseSessionPerformanceStateLocked(session, &project, &engine, "transport_stop");
        return makeStatusObject("ok", "transport_stopped", "Playback stopped.");
    }

    if (action == "transport_seek" || action == "transport.seek") {
        double beats = 0.0;
        std::string numErr;
        const char* beatKey = request.hasProperty("position_beats") ? "position_beats" : "beat";
        if (!readFiniteNumber(request, beatKey, 0.0, 100000.0, beats, numErr)) {
            return makeStatusObject("refused", "invalid_argument", "Refusal: " + numErr);
        }
        const bool wasRecording = engine.isRecording();
        if (!undoStack.executeDirect(std::make_unique<TransportSeekCommand>(engine, beats), project)) {
            return makeStatusObject("refused", "command_refused", undoStack.getLastErrorMsg());
        }
        std::string commitErr;
        if (!stopAndCommitIfRecording(project, engine, undoStack, wasRecording, commitErr)) {
            return makeStatusObject("refused", "commit_failed", commitErr);
        }
        return makeStatusObject("ok", "transport_sought",
            "Playhead moved to beat " + juce::String(beats, 2).toStdString() + ".");
    }

    if (action == "set_cycle" || action == "transport.set_loop") {
        if (request.hasProperty("start_beat") || request.hasProperty("end_beat")) {
            double startBeat = project.loopStart;
            double endBeat = project.loopEnd;
            std::string numErr;
            if (!readFiniteNumber(request, "start_beat", 0.0, 100000.0, startBeat, numErr) ||
                !readFiniteNumber(request, "end_beat", 0.25, 100000.0, endBeat, numErr) ||
                endBeat <= startBeat) {
                return makeStatusObject("refused", "invalid_cycle_range",
                    "Refusal: Cycle start_beat and end_beat must be finite numbers with end_beat > start_beat.");
            }
            if (!undoStack.executeCommand(
                    std::make_unique<SetCycleRegionCommand>(startBeat, endBeat, &engine), project)) {
                return makeStatusObject("refused", "command_refused", undoStack.getLastErrorMsg());
            }
        }
        if (request.hasProperty("enabled")) {
            if (!request["enabled"].isBool()) {
                return makeStatusObject("refused", "invalid_argument", "Refusal: 'enabled' must be boolean.");
            }
            const bool en = static_cast<bool>(request["enabled"]);
            if (!undoStack.executeCommand(std::make_unique<SetCycleEnabledCommand>(en, &engine), project)) {
                return makeStatusObject("refused", "command_refused", undoStack.getLastErrorMsg());
            }
        }
        return makeStatusObject("ok", "cycle_updated", "Cycle settings updated.");
    }

    if (action == "set_metronome" || action == "transport.set_metronome") {
        if (!request.hasProperty("enabled") || !request["enabled"].isBool()) {
            return makeStatusObject("refused", "invalid_argument", "Refusal: 'enabled' must be boolean.");
        }
        const bool en = static_cast<bool>(request["enabled"]);
        if (!undoStack.executeCommand(std::make_unique<SetMetronomeCommand>(engine, en), project)) {
            return makeStatusObject("refused", "command_refused", undoStack.getLastErrorMsg());
        }
        return makeStatusObject("ok", "metronome_updated", en ? "Metronome on." : "Metronome off.");
    }

    if (action == "set_count_in" || action == "transport.set_count_in") {
        if (!request.hasProperty("enabled") || !request["enabled"].isBool()) {
            return makeStatusObject("refused", "invalid_argument", "Refusal: 'enabled' must be boolean.");
        }
        const bool en = static_cast<bool>(request["enabled"]);
        if (!undoStack.executeCommand(std::make_unique<SetCountInCommand>(engine, en), project)) {
            return makeStatusObject("refused", "command_refused", undoStack.getLastErrorMsg());
        }
        return makeStatusObject("ok", "count_in_updated", en ? "Count-in on." : "Count-in off.");
    }

    if (action == "arm_track" || action == "mix.set_arm") {
        const std::string trackId = request["track_id"].toString().toStdString();
        const char* armKey = request.hasProperty("armed") ? "armed" : "enabled";
        if (trackId.empty() || !request.hasProperty(armKey) || !request[armKey].isBool()) {
            return makeStatusObject("refused", "invalid_argument",
                "Refusal: arm_track requires 'track_id' and boolean 'armed' (or 'enabled').");
        }
        const bool armed = static_cast<bool>(request[armKey]);
        if (!undoStack.executeCommand(std::make_unique<ArmTrackCommand>(trackId, armed), project)) {
            return makeStatusObject("refused", "command_refused", undoStack.getLastErrorMsg());
        }
        std::string syncErr;
        syncEngineTracks(project, engine, &syncErr);
        return makeStatusObject("ok", "track_arm_updated",
            armed ? ("Track '" + trackId + "' armed for recording.") : ("Track '" + trackId + "' disarmed."));
    }

    if (action == "toggle_record" || action == "transport.record") {
        const bool wasRecording = engine.isRecording();
        if (!wasRecording) {
            const std::string refusal = recordRefusalReason(project);
            if (!refusal.empty()) {
                return makeStatusObject("refused", "record_not_ready", refusal);
            }
            if (project.projectFilePath.empty()) {
                return makeStatusObject("refused", "project_unsaved",
                    "Refusal: Save the project at the desktop (Ctrl+S) before starting a recording.");
            }
        }
        if (!undoStack.executeDirect(std::make_unique<ToggleRecordingCommand>(engine), project)) {
            return makeStatusObject("refused", "record_refused", undoStack.getLastErrorMsg());
        }
        std::string commitErr;
        if (!stopAndCommitIfRecording(project, engine, undoStack, wasRecording, commitErr)) {
            return makeStatusObject("refused", "commit_failed", commitErr);
        }
        const auto targets = armedRecordTargets(project);
        return makeStatusObject("ok", wasRecording ? "recording_stopped" : "recording_started",
            wasRecording ? "Recording stopped and committed."
                         : ("Recording started on: " + describeRecordTargets(targets)));
    }

    if (action == "mix_set_volume" || action == "mix.set_gain") {
        const std::string trackId = request["track_id"].toString().toStdString();
        double volDb = 0.0;
        std::string numErr;
        const char* dbKey = request.hasProperty("volume_db") ? "volume_db" : "value_db";
        if (trackId.empty() || !readFiniteNumber(request, dbKey, -100.0, 12.0, volDb, numErr)) {
            return makeStatusObject("refused", "invalid_argument",
                "Refusal: mix_set_volume requires track_id and volume_db/value_db (-100..12 dB). " + numErr);
        }
        if (!undoStack.executeCommand(
                std::make_unique<SetVolumeCommand>(trackId, static_cast<float>(volDb)), project)) {
            return makeStatusObject("refused", "command_refused", undoStack.getLastErrorMsg());
        }
        std::string syncErr;
        syncEngineTracks(project, engine, &syncErr);
        return makeStatusObject("ok", "volume_updated", "Track volume updated.");
    }

    if (action == "mix_set_pan" || action == "mix.set_pan") {
        const std::string trackId = request["track_id"].toString().toStdString();
        double pan = 0.0;
        std::string numErr;
        const char* panKey = request.hasProperty("pan") ? "pan" : "value";
        if (trackId.empty() || !readFiniteNumber(request, panKey, -1.0, 1.0, pan, numErr)) {
            return makeStatusObject("refused", "invalid_argument",
                "Refusal: mix_set_pan requires track_id and pan/value (-1..1). " + numErr);
        }
        if (!undoStack.executeCommand(
                std::make_unique<SetPanCommand>(trackId, static_cast<float>(pan)), project)) {
            return makeStatusObject("refused", "command_refused", undoStack.getLastErrorMsg());
        }
        std::string syncErr;
        syncEngineTracks(project, engine, &syncErr);
        return makeStatusObject("ok", "pan_updated", "Track pan updated.");
    }

    if (action == "mix_toggle_mute" || action == "mix.set_mute") {
        const std::string trackId = request["track_id"].toString().toStdString();
        if (trackId.empty()) {
            return makeStatusObject("refused", "invalid_argument", "Refusal: mix_toggle_mute requires track_id.");
        }
        const Track* t = findTrack(project, trackId);
        if (t != nullptr && request.hasProperty("enabled") && request["enabled"].isBool()) {
            const bool wantMuted = static_cast<bool>(request["enabled"]);
            if (t->isMuted == wantMuted) {
                return makeStatusObject("ok", "mute_toggled", "Track mute already at requested state.");
            }
        }
        if (!undoStack.executeCommand(std::make_unique<ToggleMuteCommand>(trackId), project)) {
            return makeStatusObject("refused", "command_refused", undoStack.getLastErrorMsg());
        }
        std::string syncErr;
        syncEngineTracks(project, engine, &syncErr);
        return makeStatusObject("ok", "mute_toggled", "Track mute toggled.");
    }

    if (action == "mix_toggle_solo" || action == "mix.set_solo") {
        const std::string trackId = request["track_id"].toString().toStdString();
        if (trackId.empty()) {
            return makeStatusObject("refused", "invalid_argument", "Refusal: mix_toggle_solo requires track_id.");
        }
        const Track* t = findTrack(project, trackId);
        if (t != nullptr && request.hasProperty("enabled") && request["enabled"].isBool()) {
            const bool wantSoloed = static_cast<bool>(request["enabled"]);
            if (t->isSoloed == wantSoloed) {
                return makeStatusObject("ok", "solo_toggled", "Track solo already at requested state.");
            }
        }
        if (!undoStack.executeCommand(std::make_unique<ToggleSoloCommand>(trackId), project)) {
            return makeStatusObject("refused", "command_refused", undoStack.getLastErrorMsg());
        }
        std::string syncErr;
        syncEngineTracks(project, engine, &syncErr);
        return makeStatusObject("ok", "solo_toggled", "Track solo toggled.");
    }

    if (action == "mix_gesture_begin" || action == "mix_gesture_move" ||
        action == "mix_gesture_end" || action == "mix_gesture_cancel" ||
        action == "mix.gesture_begin" || action == "mix.gesture_move" ||
        action == "mix.gesture_end" || action == "mix.gesture_cancel") {
        const bool isBegin = (action == "mix_gesture_begin" || action == "mix.gesture_begin");
        const bool isMove  = (action == "mix_gesture_move"  || action == "mix.gesture_move");
        const bool isCancel = (action == "mix_gesture_cancel" || action == "mix.gesture_cancel");
        if (isCancel) {
            if (session.activeMixGesture.has_value()) {
                if (Track* t = findTrack(project, session.activeMixGesture->trackId)) {
                    if (session.activeMixGesture->parameterId == "volume")
                        t->volumeDb = session.activeMixGesture->initialValue;
                    else
                        t->pan = session.activeMixGesture->initialValue;
                }
            }
            engine.clearLiveFaderOverrides();
            session.activeMixGesture.reset();
            return makeStatusObject("ok", "mix_gesture_cancelled", "Mix gesture cancelled; song value restored.");
        }
        std::string trackId = request["track_id"].toString().toStdString();
        if (trackId.empty() && session.activeMixGesture.has_value())
            trackId = session.activeMixGesture->trackId;
        std::string rawParam = request.hasProperty("parameter_id")
            ? request["parameter_id"].toString().toStdString()
            : request["parameter"].toString().toStdString();
        if (rawParam == "gain_db") rawParam = "volume";
        if (rawParam.empty() && session.activeMixGesture.has_value())
            rawParam = session.activeMixGesture->parameterId;
        const std::string paramId = rawParam;

        Track* track = findTrack(project, trackId);
        if (track == nullptr || (paramId != "volume" && paramId != "pan")) {
            return makeStatusObject("refused", "invalid_mix_gesture",
                "Refusal: Mix gesture requires a valid track_id and parameter_id ('volume'/'gain_db' or 'pan').");
        }
        double val = (paramId == "volume") ? track->volumeDb : track->pan;
        std::string numErr;
        if (request.hasProperty("value")) {
            const double lo = (paramId == "volume") ? -100.0 : -1.0;
            const double hi = (paramId == "volume") ? 12.0 : 1.0;
            if (!readFiniteNumber(request, "value", lo, hi, val, numErr)) {
                return makeStatusObject("refused", "invalid_argument", "Refusal: " + numErr);
            }
        }
        if (isBegin) {
            RemoteMixGesture g;
            g.trackId = trackId;
            g.parameterId = paramId;
            g.initialValue = (paramId == "volume") ? track->volumeDb : track->pan;
            g.currentValue = static_cast<float>(val);
            g.startedRevision = undoStack.getVersion();
            g.startedProjectId = project.projectId;
            g.startedSongSession = currentSongSession();
            g.active = true;
            session.activeMixGesture = g;
            engine.setLiveFaderOverride(trackId, paramId, g.currentValue);
            return makeStatusObject("ok", "mix_gesture_started", "Live mix gesture started.");
        }
        if (!session.activeMixGesture.has_value() || !session.activeMixGesture->active ||
            session.activeMixGesture->trackId != trackId || session.activeMixGesture->parameterId != paramId) {
            return makeStatusObject("refused", "no_active_mix_gesture",
                "Refusal: No matching mix gesture is active for this session.");
        }
        session.activeMixGesture->currentValue = static_cast<float>(val);
        if (isMove) {
            if (paramId == "volume") track->volumeDb = session.activeMixGesture->currentValue;
            else track->pan = session.activeMixGesture->currentValue;
            engine.setLiveFaderOverride(trackId, paramId, session.activeMixGesture->currentValue);
            return makeStatusObject("ok", "mix_gesture_moved", "Live mix value updated.");
        }
        // mix_gesture_end
        const float finalVal = session.activeMixGesture->currentValue;
        // Restore initial value on track before executing Undo command so Undo restores initialValue!
        if (paramId == "volume") track->volumeDb = session.activeMixGesture->initialValue;
        else track->pan = session.activeMixGesture->initialValue;
        engine.clearLiveFaderOverrides();
        session.activeMixGesture.reset();
        bool ok = false;
        if (paramId == "volume")
            ok = undoStack.executeCommand(std::make_unique<SetVolumeCommand>(trackId, finalVal), project);
        else
            ok = undoStack.executeCommand(std::make_unique<SetPanCommand>(trackId, finalVal), project);
        if (!ok) {
            return makeStatusObject("refused", "command_refused", undoStack.getLastErrorMsg());
        }
        std::string syncErr;
        syncEngineTracks(project, engine, &syncErr);
        return makeStatusObject("ok", "mix_gesture_committed", "Mix gesture committed in one Undo step.");
    }

    if (action == "patch_set_control") {
        const std::string trackId = request["track_id"].toString().toStdString();
        const std::string controlId = request["control_id"].toString().toStdString();
        double valX = 0.0;
        std::string numErr;
        if (trackId.empty() || controlId.empty() || !readFiniteNumber(request, "value", 0.0, 1.0, valX, numErr)) {
            return makeStatusObject("refused", "invalid_argument",
                "Refusal: patch_set_control requires track_id, control_id, and value (0..1). " + numErr);
        }
        std::optional<float> valY;
        if (request.hasProperty("value_y")) {
            double rawY = 0.0;
            if (!readFiniteNumber(request, "value_y", 0.0, 1.0, rawY, numErr)) {
                return makeStatusObject("refused", "invalid_argument", "Refusal: " + numErr);
            }
            valY = static_cast<float>(rawY);
        }
        if (!undoStack.executeCommand(
                std::make_unique<SetPatchControlCommand>(&engine, trackId, controlId, static_cast<float>(valX), valY),
                project)) {
            return makeStatusObject("refused", "command_refused", undoStack.getLastErrorMsg());
        }
        return makeStatusObject("ok", "patch_control_updated", undoStack.getLastResultMessage());
    }

    if (action == "patch_gesture_begin" || action == "patch_gesture_move" ||
        action == "patch_gesture_end" || action == "patch_gesture_cancel") {
        if (action == "patch_gesture_cancel") {
            if (session.activePatchGesture) session.activePatchGesture->cancel();
            session.activePatchGesture.reset();
            session.activePatchGestureTrackId.clear();
            std::string syncErr;
            syncEngineTracks(project, engine, &syncErr);
            return makeStatusObject("ok", "patch_gesture_cancelled", "Patch control gesture cancelled.");
        }
        const std::string trackId = request["track_id"].toString().toStdString();
        const std::string controlId = request["control_id"].toString().toStdString();
        if (action == "patch_gesture_begin") {
            auto gesture = std::make_shared<PatchControlGesture>();
            const Track* track = findTrack(project, trackId);
            const bool recMotion = engine.isPlaying() && track != nullptr &&
                                   track->automationMode != TrackAutomationMode::Read;
            const std::string err = gesture->begin(project, trackId, controlId, recMotion,
                                                   engine.getPlayheadBeats(), static_cast<double>(nowMs()));
            if (!err.empty()) {
                return makeStatusObject("refused", "patch_gesture_refused", "Refusal: " + err);
            }
            session.activePatchGesture = gesture;
            session.activePatchGestureTrackId = trackId;
            session.activePatchGestureRevision = undoStack.getVersion();
            return makeStatusObject("ok", "patch_gesture_started", "Patch control gesture started.");
        }
        if (!session.activePatchGesture || !session.activePatchGesture->active() ||
            session.activePatchGestureTrackId != trackId ||
            (!controlId.empty() && session.activePatchGesture->controlId() != controlId)) {
            return makeStatusObject("refused", "no_active_patch_gesture",
                "Refusal: No matching patch control gesture is active for this session.");
        }
        std::optional<float> handX, handY;
        std::string numErr;
        if (request.hasProperty("value")) {
            double vx = 0.0;
            if (!readFiniteNumber(request, "value", 0.0, 1.0, vx, numErr))
                return makeStatusObject("refused", "invalid_argument", "Refusal: " + numErr);
            handX = static_cast<float>(vx);
        }
        if (request.hasProperty("value_y")) {
            double vy = 0.0;
            if (!readFiniteNumber(request, "value_y", 0.0, 1.0, vy, numErr))
                return makeStatusObject("refused", "invalid_argument", "Refusal: " + numErr);
            handY = static_cast<float>(vy);
        }
        if (action == "patch_gesture_move") {
            const ProjectState* preview = session.activePatchGesture->move(
                project, handX, handY, engine.getPlayheadBeats(), static_cast<double>(nowMs()));
            if (preview == nullptr) {
                const std::string stale = session.activePatchGesture->staleReason();
                session.activePatchGesture->cancel();
                session.activePatchGesture.reset();
                std::string syncErr;
                syncEngineTracks(project, engine, &syncErr);
                return makeStatusObject("conflict", "stale_patch_gesture",
                    stale.empty() ? "Patch control changed underneath the drag; cancelled safely." : stale);
            }
            std::string syncErr;
            syncEngineTracks(*preview, engine, &syncErr);
            return makeStatusObject("ok", "patch_gesture_moved", "Patch control preview updated.");
        }
        // patch_gesture_end
        if (handX.has_value() || handY.has_value()) {
            session.activePatchGesture->move(
                project, handX, handY, engine.getPlayheadBeats(), static_cast<double>(nowMs()));
        }
        std::string whyNot;
        auto cmd = session.activePatchGesture->end(project, &engine, engine.getPlayheadBeats(), whyNot);
        session.activePatchGesture.reset();
        session.activePatchGestureTrackId.clear();
        if (!cmd) {
            std::string syncErr;
            syncEngineTracks(project, engine, &syncErr);
            return makeStatusObject("conflict", "stale_patch_gesture",
                whyNot.empty() ? "Patch control gesture could not commit." : whyNot);
        }
        if (!undoStack.executeCommand(std::move(cmd), project)) {
            return makeStatusObject("refused", "command_refused", undoStack.getLastErrorMsg());
        }
        return makeStatusObject("ok", "patch_gesture_committed", undoStack.getLastResultMessage());
    }

    if (action == "sound.set_xy" || action == "sound.set_controls") {
        const std::string trackId = request["track_id"].toString().toStdString();
        Track* track = findTrack(project, trackId);
        if (track == nullptr) {
            return makeStatusObject("refused", "invalid_argument", "Refusal: Unknown track_id '" + trackId + "'.");
        }
        std::string numErr;
        if (action == "sound.set_xy") {
            double x = 0.5, y = 0.5;
            if (!readFiniteNumber(request, "x", 0.0, 1.0, x, numErr) ||
                !readFiniteNumber(request, "y", 0.0, 1.0, y, numErr)) {
                return makeStatusObject("refused", "invalid_argument", "Refusal: " + numErr);
            }
            for (const auto& ctrl : track->patchControls.controls) {
                if (ctrl.kind == PatchControlKind::Pad) {
                    if (!undoStack.executeCommand(
                            std::make_unique<SetPatchControlCommand>(
                                &engine, trackId, ctrl.id, static_cast<float>(x), static_cast<float>(y)),
                            project)) {
                        return makeStatusObject("refused", "command_refused", undoStack.getLastErrorMsg());
                    }
                    return makeStatusObject("ok", "patch_control_updated", undoStack.getLastResultMessage());
                }
            }
            const float attack = std::clamp(0.004f + static_cast<float>(1.0 - x) * 0.5f, 0.001f, 2.0f);
            const float release = std::clamp(0.05f + static_cast<float>(y) * 1.0f, 0.005f, 4.0f);
            if (!undoStack.executeCommand(
                    std::make_unique<SetTrackInstrumentCommand>(
                        &engine, trackId, attack, track->synthDecay, track->synthSustain, release, track->synthWaveShape),
                    project)) {
                return makeStatusObject("refused", "command_refused", undoStack.getLastErrorMsg());
            }
            return makeStatusObject("ok", "sound_xy_updated", "Updated sound XY controls.");
        } else {
            double att = track->synthAttack;
            double dec = track->synthDecay;
            double sus = track->synthSustain;
            double rel = track->synthRelease;
            if (request.hasProperty("attack") && !readFiniteNumber(request, "attack", 0.0, 4.0, att, numErr)) {
                return makeStatusObject("refused", "invalid_argument", "Refusal: " + numErr);
            }
            if (request.hasProperty("release") && !readFiniteNumber(request, "release", 0.0, 4.0, rel, numErr)) {
                return makeStatusObject("refused", "invalid_argument", "Refusal: " + numErr);
            }
            if (request.hasProperty("decay") && !readFiniteNumber(request, "decay", 0.0, 4.0, dec, numErr)) {
                return makeStatusObject("refused", "invalid_argument", "Refusal: " + numErr);
            }
            if (request.hasProperty("sustain") && !readFiniteNumber(request, "sustain", 0.0, 1.0, sus, numErr)) {
                return makeStatusObject("refused", "invalid_argument", "Refusal: " + numErr);
            }
            if (request.hasProperty("brightness")) {
                double bright = 0.5;
                if (!readFiniteNumber(request, "brightness", 0.0, 1.0, bright, numErr)) {
                    return makeStatusObject("refused", "invalid_argument", "Refusal: " + numErr);
                }
                if (!request.hasProperty("decay")) {
                    dec = std::clamp(0.05 + bright * 1.95, 0.001, 4.0);
                }
                for (auto& ctrl : track->patchControls.controls) {
                    const juce::String lbl = juce::String(ctrl.id + " " + ctrl.label).toLowerCase();
                    if (lbl.contains("bright") || lbl.contains("tone") || lbl.contains("cutoff")) {
                        ctrl.value = std::clamp(static_cast<float>(bright), 0.0f, 1.0f);
                        applyPatchControl(*track, ctrl);
                    }
                }
            }
            if (request.hasProperty("resonance")) {
                double reso = 0.25;
                if (!readFiniteNumber(request, "resonance", 0.0, 1.0, reso, numErr)) {
                    return makeStatusObject("refused", "invalid_argument", "Refusal: " + numErr);
                }
                if (!request.hasProperty("sustain")) {
                    sus = std::clamp(reso, 0.0, 1.0);
                }
                for (auto& ctrl : track->patchControls.controls) {
                    const juce::String lbl = juce::String(ctrl.id + " " + ctrl.label).toLowerCase();
                    if (lbl.contains("reso") || lbl.contains("bite") || lbl.contains("peak")) {
                        ctrl.value = std::clamp(static_cast<float>(reso), 0.0f, 1.0f);
                        applyPatchControl(*track, ctrl);
                    }
                }
            }
            if (!undoStack.executeCommand(
                    std::make_unique<SetTrackInstrumentCommand>(
                        &engine, trackId, std::clamp(static_cast<float>(att), 0.001f, 2.0f),
                        std::clamp(static_cast<float>(dec), 0.001f, 4.0f),
                        std::clamp(static_cast<float>(sus), 0.0f, 1.0f),
                        std::clamp(static_cast<float>(rel), 0.005f, 4.0f), track->synthWaveShape),
                    project)) {
                return makeStatusObject("refused", "command_refused", undoStack.getLastErrorMsg());
            }
            return makeStatusObject("ok", "sound_controls_updated", "Updated sound controls.");
        }
    }

    if (action == "set_arpeggiator" || action == "sound.set_arpeggiator") {
        const std::string trackId = request["track_id"].toString().toStdString();
        if (trackId.empty()) {
            return makeStatusObject("refused", "invalid_argument", "Refusal: set_arpeggiator requires track_id.");
        }
        ArpeggiatorChange change;
        if (request.hasProperty("enabled")) {
            if (!request["enabled"].isBool())
                return makeStatusObject("refused", "invalid_argument", "Refusal: 'enabled' must be boolean.");
            change.enabled = static_cast<bool>(request["enabled"]);
        }
        if (request.hasProperty("latch")) {
            if (!request["latch"].isBool())
                return makeStatusObject("refused", "invalid_argument", "Refusal: 'latch' must be boolean.");
            change.latch = static_cast<bool>(request["latch"]);
        }
        if (request.hasProperty("mode")) {
            ArpMode mode;
            if (!parseArpMode(request["mode"].toString().toStdString(), mode))
                return makeStatusObject("refused", "invalid_argument", "Refusal: mode must be up, down, up_down or order.");
            change.mode = mode;
        }
        if (request.hasProperty("rate")) {
            ArpRate rate;
            if (!parseArpRate(request["rate"].toString().toStdString(), rate))
                return makeStatusObject("refused", "invalid_argument", "Refusal: rate must be 1/4, 1/8, 1/16, 1/32, 1/8T or 1/16T.");
            change.rate = rate;
        }
        if (!undoStack.executeCommand(std::make_unique<SetArpeggiatorCommand>(&engine, trackId, change), project)) {
            return makeStatusObject("refused", "command_refused", undoStack.getLastErrorMsg());
        }
        return makeStatusObject("ok", "arpeggiator_updated", undoStack.getLastResultMessage());
    }

    if (action == "midi_note_on" || action == "midi_note_off" || action == "midi_all_notes_off" ||
        action == "performance.note_on" || action == "performance.note_off" || action == "performance.all_notes_off") {
        if (action == "midi_all_notes_off" || action == "performance.all_notes_off") {
            releaseSessionPerformanceStateLocked(session, &project, &engine, "midi_all_notes_off");
            return makeStatusObject("ok", "all_notes_off", "All held remote notes released.");
        }
        double rawPitch = 60.0;
        std::string numErr;
        if (!readFiniteNumber(request, "pitch", 0.0, 127.0, rawPitch, numErr) ||
            std::floor(rawPitch) != rawPitch) {
            return makeStatusObject("refused", "invalid_pitch", "Refusal: MIDI pitch must be an integer 0..127.");
        }
        const int pitch = static_cast<int>(rawPitch);
        int channel = 1;
        if (request.hasProperty("channel")) {
            double rawCh = 1.0;
            if (!readFiniteNumber(request, "channel", 1.0, 16.0, rawCh, numErr) || std::floor(rawCh) != rawCh)
                return makeStatusObject("refused", "invalid_channel", "Refusal: MIDI channel must be an integer 1..16.");
            channel = static_cast<int>(rawCh);
        }
        std::string targetTrackId = request["track_id"].toString().toStdString();
        int meterIndex = -1;
        if (!targetTrackId.empty()) {
            meterIndex = engine.getOrCreateMeterIndex(targetTrackId);
        } else {
            for (const auto& t : project.tracks) {
                if ((t.type == TrackType::Midi || t.type == TrackType::Drummer) && t.isArmed) {
                    targetTrackId = t.id;
                    meterIndex = engine.getOrCreateMeterIndex(t.id);
                    break;
                }
            }
            if (meterIndex < 0 && !project.tracks.empty()) {
                for (const auto& t : project.tracks) {
                    if (t.type == TrackType::Midi || t.type == TrackType::Drummer) {
                        targetTrackId = t.id;
                        meterIndex = engine.getOrCreateMeterIndex(t.id);
                        break;
                    }
                }
            }
        }
        if (meterIndex < 0) meterIndex = 0;

        if (action == "midi_note_on" || action == "performance.note_on") {
            double vel = 0.8;
            if (request.hasProperty("velocity")) {
                if (!readFiniteNumber(request, "velocity", 0.01, 1.0, vel, numErr))
                    return makeStatusObject("refused", "invalid_velocity", "Refusal: velocity must be 0.01..1.0.");
            }
            engine.recordIncomingMidiMessage(juce::MidiMessage::noteOn(channel, pitch, static_cast<float>(vel)), -1);
            engine.triggerLiveNoteOn(meterIndex, pitch, static_cast<float>(vel));
            if (auto* mainComp = ControlHarness::activeSurface()) {
                mainComp->getMidiCollectorForTest().addMessageToQueue(
                    juce::MidiMessage::noteOn(channel, pitch, static_cast<float>(vel)));
            }
            session.heldNotes.insert({targetTrackId, meterIndex, channel, pitch});
            return makeStatusObject("ok", "note_on",
                "Note on: " + juce::MidiMessage::getMidiNoteName(pitch, true, true, 4).toStdString());
        } else {
            engine.recordIncomingMidiMessage(juce::MidiMessage::noteOff(channel, pitch), -1);
            engine.triggerLiveNoteOff(meterIndex, pitch, true);
            if (auto* mainComp = ControlHarness::activeSurface()) {
                mainComp->getMidiCollectorForTest().addMessageToQueue(
                    juce::MidiMessage::noteOff(channel, pitch, 0.0f));
            }
            session.heldNotes.erase({targetTrackId, meterIndex, channel, pitch});
            // Also erase any matching pitch on this channel regardless of trackId resolution.
            for (auto it = session.heldNotes.begin(); it != session.heldNotes.end(); ) {
                if (it->channel == channel && it->pitch == pitch) {
                    engine.triggerLiveNoteOff(it->trackMeterIndex, it->pitch, true);
                    it = session.heldNotes.erase(it);
                } else {
                    ++it;
                }
            }
            return makeStatusObject("ok", "note_off",
                "Note off: " + juce::MidiMessage::getMidiNoteName(pitch, true, true, 4).toStdString());
        }
    }

    if (action == "scratch_stage_capture" || action == "scratch.upload") {
        const std::string title = request["title"].toString().toStdString();
        const std::string userNotes = request["user_notes"].toString().toStdString();
        const std::string intention = request["musical_intention"].toString().toStdString();
        const std::string expectedSha = request["sha256"].toString().toLowerCase().toStdString();
        const bool keepBoth = request.hasProperty("keep_both") && static_cast<bool>(request["keep_both"]);
        const std::string wavBase64 = request["wav_base64"].toString().toStdString();
        if (wavBase64.empty()) {
            return makeStatusObject("refused", "missing_audio",
                "Refusal: scratch_stage_capture requires wav_base64 audio data.");
        }
        juce::MemoryOutputStream outStream;
        if (!juce::Base64::convertFromBase64(outStream, wavBase64) || outStream.getDataSize() == 0) {
            return makeStatusObject("refused", "invalid_base64",
                "Refusal: wav_base64 could not be decoded.");
        }
        const std::string clientLbl = session.clientLabel;
        const std::string plat = session.platform;
        // Stage directly using our temporary file path under mStorageDir:
        const juce::File tmpDir = mStorageDir.getChildFile("scratch_tmp");
        tmpDir.createDirectory();
        const juce::File tmpWav = tmpDir.getChildFile("upload_" + juce::Uuid().toString() + ".wav");
        if (!tmpWav.replaceWithData(outStream.getData(), outStream.getDataSize())) {
            return makeStatusObject("refused", "write_failed", "Refusal: Could not write temporary scratch upload.");
        }
        if (!expectedSha.empty() && sha256OfFile(tmpWav) != expectedSha) {
            tmpWav.deleteFile();
            return makeStatusObject("refused", "sha256_mismatch",
                "Refusal: Uploaded scratch audio SHA-256 did not match expected digest.");
        }
        // Validate and stage via internal logic:
        mMutex.unlock();
        juce::var stagedResult = stageScratchCapture(tmpWav, title, userNotes, clientLbl, plat, intention, keepBoth);
        tmpWav.deleteFile();
        mMutex.lock();
        return stagedResult;
    }

    return makeStatusObject("refused", "unknown_action",
        "Refusal: Action '" + action + "' is not part of the bounded remote companion vocabulary.");
}

juce::var RemoteService::buildBoundedSongStateVarLocked(const ProjectState& project,
                                                        const AudioEngine& engine,
                                                        const UndoStack& undoStack) const {
    juce::DynamicObject::Ptr song = new juce::DynamicObject();
    song->setProperty("project_id", juce::String(project.projectId));
    song->setProperty("session_id", static_cast<juce::int64>(currentSongSession()));
    song->setProperty("song_session", static_cast<juce::int64>(currentSongSession()));
    song->setProperty("revision", static_cast<juce::int64>(undoStack.getVersion()));
    song->setProperty("project_saved", !project.projectFilePath.empty());
    song->setProperty("playing", engine.isPlaying());
    song->setProperty("is_playing", engine.isPlaying());
    song->setProperty("recording", engine.isRecording());
    song->setProperty("is_recording", engine.isRecording());
    song->setProperty("playhead_beats", engine.getPlayheadBeats());
    song->setProperty("bpm", project.bpm);
    song->setProperty("cycle_enabled", project.loopActive);
    song->setProperty("loop_active", project.loopActive);
    song->setProperty("cycle_start_beat", project.loopStart);
    song->setProperty("cycle_end_beat", project.loopEnd);
    song->setProperty("metronome_enabled", project.metronomeEnabled);
    song->setProperty("count_in_enabled", project.countInEnabled);

    const auto targets = armedRecordTargets(project);
    song->setProperty("armed_track_count", static_cast<int>(targets.size()));
    song->setProperty("armed_summary", juce::String::fromUTF8(describeRecordTargets(targets).c_str()));
    song->setProperty("record_refusal", juce::String::fromUTF8(recordRefusalReason(project).c_str()));

    juce::Array<juce::var> tracksArr;
    for (const auto& t : project.tracks) {
        juce::DynamicObject::Ptr tr = new juce::DynamicObject();
        tr->setProperty("id", juce::String(t.id));
        tr->setProperty("name", juce::String::fromUTF8(t.name.c_str()));
        tr->setProperty("type", t.type == TrackType::Audio ? "audio"
                              : (t.type == TrackType::Midi ? "midi"
                              : (t.type == TrackType::Drummer ? "drummer" : "bus")));
        tr->setProperty("volume_db", t.volumeDb);
        tr->setProperty("pan", t.pan);
        tr->setProperty("muted", t.isMuted);
        tr->setProperty("soloed", t.isSoloed);
        tr->setProperty("armed", t.isArmed);
        tr->setProperty("input_label", juce::String::fromUTF8(recordInputLabel(t).c_str()));
        tr->setProperty("arpeggiator_enabled", t.arpeggiator.enabled);
        tr->setProperty("synth_attack", t.synthAttack);
        tr->setProperty("synth_decay", t.synthDecay);
        tr->setProperty("synth_sustain", t.synthSustain);
        tr->setProperty("synth_release", t.synthRelease);

        juce::Array<juce::var> controlsArr;
        for (const auto& ctrl : t.patchControls.controls) {
            juce::DynamicObject::Ptr c = new juce::DynamicObject();
            c->setProperty("id", juce::String(ctrl.id));
            c->setProperty("label", juce::String::fromUTF8(ctrl.label.c_str()));
            c->setProperty("kind", juce::String(patchControlKindName(ctrl.kind)));
            c->setProperty("value", ctrl.value);
            c->setProperty("value_y", ctrl.valueY);
            controlsArr.add(juce::var(c.get()));
        }
        tr->setProperty("patch_controls", controlsArr);
        tracksArr.add(juce::var(tr.get()));
    }
    song->setProperty("tracks", tracksArr);
    return juce::var(song.get());
}

juce::var RemoteService::getStatusSnapshot(const ProjectState& project,
                                           const AudioEngine& engine,
                                           const UndoStack& undoStack) const {
    std::lock_guard<std::mutex> lock(mMutex);
    juce::DynamicObject::Ptr out = new juce::DynamicObject();
    out->setProperty("status", "ok");
    out->setProperty("enabled", mEnabled);
    out->setProperty("endpoint_running", mHttpServer != nullptr && mEndpointPort > 0);
    out->setProperty("endpoint_port", mEndpointPort);
    out->setProperty("endpoint_bind_address", juce::String(mEndpointBindAddress));

    juce::Array<juce::var> urlsArr;
    if (mHttpServer != nullptr && mEndpointPort > 0) {
        urlsArr.add(juce::String("http://127.0.0.1:" + std::to_string(mEndpointPort) + "/"));
        if (mEndpointBindAddress != "127.0.0.1")
            urlsArr.add(juce::String("http://" + mEndpointBindAddress + ":" + std::to_string(mEndpointPort) + "/"));
    }
    out->setProperty("endpoint_urls", urlsArr);

    juce::Array<juce::var> invArr;
    for (const auto& [id, inv] : mInvitations) {
        juce::DynamicObject::Ptr row = new juce::DynamicObject();
        row->setProperty("invitation_id", juce::String(inv.invitationId));
        row->setProperty("pairing_code", juce::String(inv.pairingCode));
        row->setProperty("device_hint", juce::String::fromUTF8(inv.deviceHint.c_str()));
        row->setProperty("expires_at_ms", static_cast<juce::int64>(inv.expiresAtMs));
        row->setProperty("consumed", inv.consumed);
        invArr.add(juce::var(row.get()));
    }
    out->setProperty("invitations", invArr);

    juce::Array<juce::var> sessArr;
    for (const auto& [id, sess] : mSessionsById) {
        juce::DynamicObject::Ptr row = new juce::DynamicObject();
        row->setProperty("session_id", juce::String(sess.sessionId));
        row->setProperty("client_label", juce::String::fromUTF8(sess.clientLabel.c_str()));
        row->setProperty("platform", juce::String::fromUTF8(sess.platform.c_str()));
        row->setProperty("status", juce::String(remoteSessionStatusToString(sess.status)));
        row->setProperty("connected", sess.connected);
        row->setProperty("last_seen_ms", static_cast<juce::int64>(sess.lastSeenMs));
        row->setProperty("last_sequence", static_cast<juce::int64>(sess.lastSequence));
        row->setProperty("held_notes_count", static_cast<int>(sess.heldNotes.size()));
        row->setProperty("active_mix_gesture", sess.activeMixGesture.has_value() && sess.activeMixGesture->active);
        row->setProperty("active_patch_gesture", sess.activePatchGesture != nullptr && sess.activePatchGesture->active());
        sessArr.add(juce::var(row.get()));
    }
    out->setProperty("sessions", sessArr);

    juce::Array<juce::var> scratchArr;
    for (const auto& item : mScratchInbox) scratchArr.add(scratchItemToVar(item));
    out->setProperty("scratch_captures", scratchArr);

    juce::Array<juce::var> archiveArr;
    for (const auto& item : mArchiveInbox) archiveArr.add(archiveHandoffToVar(item));
    out->setProperty("archive_handoffs", archiveArr);

    out->setProperty("song", buildBoundedSongStateVarLocked(project, engine, undoStack));
    return juce::var(out.get());
}

// ==============================================================================
// Stage 3: Scratch Idea Capture & Handoff
// ==============================================================================

juce::var RemoteService::stageScratchCaptureBytes(const void* wavBytes,
                                                  size_t wavSize,
                                                  const std::string& title,
                                                  const std::string& userNotes,
                                                  const std::string& deviceLabel,
                                                  const std::string& platform,
                                                  const std::string& musicalIntention,
                                                  const std::string& expectedSha256,
                                                  bool allowDuplicateKeepBoth) {
    if (wavBytes == nullptr || wavSize == 0) {
        return makeStatusObject("refused", "empty_audio", "Refusal: Scratch capture audio payload is empty.");
    }
    if (static_cast<int64_t>(wavSize) > RemoteLimits::kMaxScratchWavBytes) {
        return makeStatusObject("refused", "audio_too_large",
            "Refusal: Scratch capture exceeds 24 MiB limit.");
    }
    const juce::File tmpDir = mStorageDir.getChildFile("scratch_tmp");
    if (!tmpDir.isDirectory() && !tmpDir.createDirectory()) {
        return makeStatusObject("refused", "storage_error", "Refusal: Could not create temporary staging directory.");
    }
    const juce::File tmpFile = tmpDir.getChildFile("stage_" + juce::Uuid().toString() + ".wav");
    if (!tmpFile.replaceWithData(wavBytes, wavSize)) {
        return makeStatusObject("refused", "storage_error", "Refusal: Could not write scratch capture bytes.");
    }
    if (!expectedSha256.empty() && sha256OfFile(tmpFile) != juce::String(expectedSha256).toLowerCase().toStdString()) {
        tmpFile.deleteFile();
        return makeStatusObject("refused", "sha256_mismatch",
            "Refusal: Scratch capture SHA-256 digest did not match expected value.");
    }
    juce::var result = stageScratchCapture(tmpFile, title, userNotes, deviceLabel, platform,
                                           musicalIntention, allowDuplicateKeepBoth);
    tmpFile.deleteFile();
    return result;
}

juce::var RemoteService::stageScratchCapture(const juce::File& sourceWavFile,
                                             const std::string& title,
                                             const std::string& userNotes,
                                             const std::string& deviceLabel,
                                             const std::string& platform,
                                             const std::string& musicalIntention,
                                             bool allowDuplicateKeepBoth) {
    std::lock_guard<std::mutex> lock(mMutex);
    std::string fieldErr;
    if (!validateUtf8Field(title, 256, "Scratch title", fieldErr) ||
        !validateUtf8Field(userNotes, RemoteLimits::kMaxUserNoteBytes, "User notes", fieldErr) ||
        !validateUtf8Field(deviceLabel, 128, "Device label", fieldErr) ||
        !validateUtf8Field(platform, 64, "Platform", fieldErr) ||
        !validateUtf8Field(musicalIntention, 1024, "Musical intention", fieldErr)) {
        return makeStatusObject("refused", "invalid_metadata", "Refusal: " + fieldErr);
    }

    if (!sourceWavFile.existsAsFile() || sourceWavFile.getSize() <= 0) {
        return makeStatusObject("refused", "missing_audio_file",
            "Refusal: Scratch audio file does not exist or is empty.");
    }
    if (sourceWavFile.getSize() > RemoteLimits::kMaxScratchWavBytes) {
        return makeStatusObject("refused", "audio_too_large",
            "Refusal: Scratch audio file exceeds 24 MiB limit.");
    }

    const juce::File scratchDir = mStorageDir.getChildFile("scratch");
    if (!scratchDir.isDirectory() && !scratchDir.createDirectory()) {
        return makeStatusObject("refused", "storage_error",
            "Refusal: Could not create remote scratch inbox folder.");
    }
    if (const std::string diskRefusal = storageRefusal(scratchDir,
                                                       static_cast<uint64_t>(sourceWavFile.getSize()),
                                                       kStorageSpareBytes);
        !diskRefusal.empty()) {
        return makeStatusObject("refused", "insufficient_storage", diskRefusal);
    }

    juce::AudioFormatManager formats;
    MusiqueBox::registerToccoFormats(formats);
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(sourceWavFile));
    if (reader == nullptr) {
        return makeStatusObject("refused", "unsupported_audio_format",
            "Refusal: Scratch audio must be a valid readable WAV file.");
    }
    if (reader->numChannels < 1 || reader->numChannels > 2 ||
        reader->sampleRate < 8000.0 || reader->sampleRate > 96000.0 ||
        reader->lengthInSamples <= 0) {
        return makeStatusObject("refused", "unsupported_audio_stream",
            "Refusal: Scratch audio must be 1 or 2 channels at 8000..96000 Hz.");
    }
    const double durationSeconds = static_cast<double>(reader->lengthInSamples) / reader->sampleRate;
    if (durationSeconds > RemoteLimits::kMaxScratchDurationSeconds) {
        return makeStatusObject("refused", "scratch_too_long",
            "Refusal: Scratch capture exceeds the 120-second limit.");
    }
    const auto admission = admitWholeDecode(reader.get(), sourceWavFile, "stage scratch capture", wholeDecodeLimitsNow(1));
    if (!admission.admitted()) {
        return makeStatusObject("refused", admission.code, admission.sentence);
    }
    reader.reset();

    const std::string digest = sha256OfFile(sourceWavFile);
    std::string duplicateOf;
    for (const auto& existing : mScratchInbox) {
        if (existing.sha256 == digest && existing.userNotes == userNotes) {
            duplicateOf = existing.captureId;
            break;
        }
    }
    if (!duplicateOf.empty() && !allowDuplicateKeepBoth) {
        juce::DynamicObject::Ptr conflict = new juce::DynamicObject();
        conflict->setProperty("status", "conflict");
        conflict->setProperty("code", "duplicate_scratch_capture");
        conflict->setProperty("duplicate_of", juce::String(duplicateOf));
        conflict->setProperty("reason",
            "Refusal: An identical scratch capture ('" + juce::String(duplicateOf)
            + "') is already staged. Silent overwrite is refused; pass keep_both=true to stage a second copy.");
        return juce::var(conflict.get());
    }

    ScratchCaptureItem item;
    item.captureId = "scr_" + juce::Uuid().toString().substring(0, 10).toStdString();
    item.title = title.empty() ? ("Idea " + std::to_string(mScratchInbox.size() + 1)) : title;
    if (!duplicateOf.empty())
        item.title += " (Copy)";
    item.deviceLabel = deviceLabel.empty() ? "Companion" : deviceLabel;
    item.platform = platform.empty() ? "companion_web" : platform;
    item.createdAtIso = juce::Time::getCurrentTime().toISO8601(true).toStdString();
    item.sha256 = digest;
    item.userNotes = userNotes;
    item.musicalIntention = musicalIntention;
    item.duplicateOfCaptureId = duplicateOf;

    const juce::File stagedWav = scratchDir.getChildFile(juce::String(item.captureId) + ".wav");
    if (!sourceWavFile.copyFileTo(stagedWav)) {
        return makeStatusObject("refused", "copy_failed",
            "Refusal: Could not copy scratch audio into quarantine inbox.");
    }

    std::unique_ptr<juce::AudioFormatReader> verifyReader(formats.createReaderFor(stagedWav));
    if (verifyReader == nullptr || sha256OfFile(stagedWav) != digest) {
        stagedWav.deleteFile();
        return makeStatusObject("refused", "verification_failed",
            "Refusal: Staged scratch audio failed post-copy verification.");
    }
    item.sampleRate = static_cast<int>( std::lround(verifyReader->sampleRate) );
    item.channels = static_cast<int>(verifyReader->numChannels);
    item.numFrames = verifyReader->lengthInSamples;
    item.durationSeconds = static_cast<double>(verifyReader->lengthInSamples) / verifyReader->sampleRate;
    item.wavFilePath = stagedWav.getFullPathName().toStdString();
    verifyReader.reset();

    mScratchInbox.push_back(item);
    while (mScratchInbox.size() > RemoteLimits::kMaxStagingItems)
        mScratchInbox.erase(mScratchInbox.begin());
    saveInboxStateLocked();

    juce::DynamicObject::Ptr out = new juce::DynamicObject();
    out->setProperty("status", "ok");
    out->setProperty("code", "scratch_staged");
    out->setProperty("capture_id", juce::String(item.captureId));
    out->setProperty("capture", scratchItemToVar(item));
    out->setProperty("reason",
        "Scratch idea '" + juce::String::fromUTF8(item.title.c_str())
        + "' staged in desktop inbox. Preview destination and import when ready.");
    return juce::var(out.get());
}

std::vector<ScratchCaptureItem> RemoteService::listScratchCaptures() const {
    std::lock_guard<std::mutex> lock(mMutex);
    return mScratchInbox;
}

bool RemoteService::getScratchCapture(const std::string& captureId, ScratchCaptureItem& outItem) const {
    std::lock_guard<std::mutex> lock(mMutex);
    for (const auto& item : mScratchInbox) {
        if (item.captureId == captureId) {
            outItem = item;
            return true;
        }
    }
    return false;
}

ScratchDestinationPreview RemoteService::previewScratchDestination(const ProjectState& project,
                                                                   const std::string& captureId,
                                                                   const std::string& targetTrackId,
                                                                   double startBeat,
                                                                   bool appendToSongNotes) const {
    std::lock_guard<std::mutex> lock(mMutex);
    ScratchDestinationPreview preview;
    preview.captureId = captureId;
    preview.destinationStartBeat = startBeat;
    preview.willAppendSongNotes = appendToSongNotes;

    const ScratchCaptureItem* found = nullptr;
    for (const auto& item : mScratchInbox) {
        if (item.captureId == captureId) {
            found = &item;
            break;
        }
    }
    if (found == nullptr) {
        preview.refusalReason = "Refusal: Scratch capture '" + captureId + "' is not in the staging inbox.";
        return preview;
    }
    if (!std::isfinite(startBeat) || startBeat < 0.0 || startBeat > 100000.0) {
        preview.refusalReason = "Refusal: Start beat must be a finite number between 0 and 100000.";
        return preview;
    }

    const bool wantsNew = targetTrackId.empty() || targetTrackId == "new";
    if (wantsNew) {
        preview.createsNewTrack = true;
        preview.destinationTrackId = "new";
        preview.destinationTrackName = found->title.empty() ? "Scratch Idea" : ("Scratch: " + found->title);
    } else {
        const Track* t = findTrack(const_cast<ProjectState&>(project), targetTrackId);
        if (t == nullptr) {
            preview.refusalReason = "Refusal: Destination track '" + targetTrackId + "' does not exist.";
            return preview;
        }
        if (t->type != TrackType::Audio) {
            preview.refusalReason = "Refusal: Track '" + t->name + "' is not an Audio track.";
            return preview;
        }
        if (t->editLocked) {
            preview.refusalReason = "Refusal: Track '" + t->name + "' is locked.";
            return preview;
        }
        if (t->isFrozen) {
            preview.refusalReason = "Refusal: Track '" + t->name + "' is frozen.";
            return preview;
        }
        preview.createsNewTrack = false;
        preview.destinationTrackId = t->id;
        preview.destinationTrackName = t->name;
    }

    preview.durationSeconds = found->durationSeconds;
    const double lengthBeats = std::max(0.25, project.tempoMap.beatsSpanForSeconds(startBeat, found->durationSeconds, project.bpm));
    preview.destinationEndBeat = startBeat + lengthBeats;
    const BarPosition barPos = project.timeSignatureMap.barAtBeat(
        startBeat, project.timeSignatureNumerator, project.timeSignatureDenominator);
    preview.destinationBar = barPos.bar;
    preview.destinationBeatInBar = barPos.beatInBar + 1.0;

    std::string combinedNotes = project.songNotes;
    if (appendToSongNotes && (!found->userNotes.empty() || !found->musicalIntention.empty())) {
        combinedNotes += "\n[Scratch Idea] " + found->title + ": " + found->userNotes + " " + found->musicalIntention;
        if (const std::string noteErr = songNotesRefusal(combinedNotes); !noteErr.empty()) {
            preview.refusalReason = "Refusal: " + noteErr;
            return preview;
        }
    }
    preview.resultingSongNotesBytes = combinedNotes.size();
    preview.valid = true;

    std::ostringstream summary;
    summary << "Will import '" << found->title << "' (" << juce::String(found->durationSeconds, 2)
            << " s, " << found->sampleRate << " Hz, " << found->channels << " ch) into "
            << (preview.createsNewTrack ? "new Audio track '" : "Audio track '")
            << preview.destinationTrackName << "' at Bar " << preview.destinationBar
            << " Beat " << juce::String(preview.destinationBeatInBar, 2)
            << " (beat " << juce::String(preview.destinationStartBeat, 2) << " to "
            << juce::String(preview.destinationEndBeat, 2) << ")";
    if (appendToSongNotes && !found->userNotes.empty())
        summary << ", appending user notes (" << found->userNotes.size() << " bytes) to Song Notes";
    summary << ". One Undo step removes the import.";
    preview.summarySentence = summary.str();
    return preview;
}

bool RemoteService::auditionScratchCapture(const std::string& captureId,
                                           PreviewOwner& previewOwner,
                                           std::string& outError) const {
    ScratchCaptureItem item;
    if (!getScratchCapture(captureId, item)) {
        outError = "Refusal: Scratch capture '" + captureId + "' was not found.";
        return false;
    }
    const juce::File wavFile(item.wavFilePath);
    if (!wavFile.existsAsFile()) {
        outError = "Refusal: Staged scratch audio file is missing on disk.";
        return false;
    }
    juce::AudioFormatManager formats;
    MusiqueBox::registerToccoFormats(formats);
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(wavFile));
    if (reader == nullptr) {
        outError = "Refusal: Could not decode staged scratch audio for audition.";
        return false;
    }
    const auto admission = admitWholeDecode(reader.get(), wavFile, "audition scratch capture", wholeDecodeLimitsNow(1));
    if (!admission.admitted()) {
        outError = admission.sentence;
        return false;
    }
    auto pcm = std::make_shared<juce::AudioBuffer<float>>(
        static_cast<int>(reader->numChannels), static_cast<int>(reader->lengthInSamples));
    if (!reader->read(pcm.get(), 0, pcm->getNumSamples(), 0, true, reader->numChannels > 1)) {
        outError = "Refusal: Could not read scratch audio samples for audition.";
        return false;
    }
    if (previewOwner.outputRate() <= 0) {
        previewOwner.prepare(reader->sampleRate, 512);
    }
    auto source = std::make_shared<SharedBufferSource>(pcm);
    const PreviewToken token = previewOwner.claim(
        PreviewKind::Take, "Scratch: " + item.title, source, {}, &outError);
    return token.valid();
}

bool RemoteService::importScratchCapture(
    const std::string& captureId,
    const std::string& targetTrackId,
    double startBeat,
    bool appendToSongNotes,
    ProjectState& project,
    AudioEngine& engine,
    UndoStack& undoStack,
    std::string& outError,
    std::string* outCreatedId,
    std::function<bool(std::unique_ptr<Command>, std::string*)> customExecutor) {
    ScratchCaptureItem item;
    if (!getScratchCapture(captureId, item)) {
        outError = "Refusal: Scratch capture '" + captureId + "' was not found in the staging inbox.";
        return false;
    }
    const auto preview = previewScratchDestination(project, captureId, targetTrackId, startBeat, appendToSongNotes);
    if (!preview.valid) {
        outError = preview.refusalReason;
        return false;
    }

    auto cmd = std::make_unique<ImportScratchCaptureCommand>(
        item, targetTrackId, startBeat, appendToSongNotes, &engine);
    std::string createdRegionId;
    const bool ok = customExecutor
        ? customExecutor(std::move(cmd), &createdRegionId)
        : undoStack.executeCommand(std::move(cmd), project, &createdRegionId);
    if (!ok) {
        outError = undoStack.getLastErrorMsg().empty()
            ? "Scratch capture import was refused."
            : undoStack.getLastErrorMsg();
        return false;
    }

    if (outCreatedId != nullptr)
        *outCreatedId = createdRegionId;

    {
        std::lock_guard<std::mutex> lock(mMutex);
        for (auto& entry : mScratchInbox) {
            if (entry.captureId == captureId) {
                entry.importedRegionId = createdRegionId;
                entry.importedAtBeat = startBeat;
                for (const auto& t : project.tracks) {
                    for (const auto& r : t.regions) {
                        if (r.id == createdRegionId) {
                            entry.importedTrackId = t.id;
                            break;
                        }
                    }
                }
                break;
            }
        }
        saveInboxStateLocked();
    }
    return true;
}

// ==============================================================================
// Stage 3: Portable Project Archive Handoff & Reconciliation
// ==============================================================================

bool RemoteService::exportProjectArchiveForHandoff(const ProjectState& project,
                                                   const juce::File& destinationRoot,
                                                   const std::string& archiveName,
                                                   const std::string& deviceLabel,
                                                   uint64_t currentVersion,
                                                   ArchiveHandoffItem& outItem,
                                                   std::string& outError) {
    if (archiveName.empty()) {
        outError = "Refusal: Archive name cannot be empty.";
        return false;
    }
    ArchiveParams params;
    params.destinationFolder = destinationRoot.getFullPathName().toStdString();
    params.archiveName = archiveName;

    const ArchiveResult res = buildProjectArchive(project, params);
    if (!res.success) {
        outError = res.errorMessage;
        return false;
    }

    const juce::File archiveDir(res.archiveDirectoryPath);
    const juce::File songFile(res.projectFilePath);

    ArchiveHandoffItem item;
    item.handoffId = "arc_" + juce::Uuid().toString().substring(0, 10).toStdString();
    item.archiveFolderPath = res.archiveDirectoryPath;
    item.projectFilePath = res.projectFilePath;
    item.projectId = project.projectId;
    item.projectTitle = archiveName;
    item.sourceRevision = "v" + std::to_string(currentVersion);
    item.sourceVersionNumber = currentVersion;
    item.archiveSha256 = sha256OfArchiveFolder(archiveDir, songFile);
    item.exportedAtIso = juce::Time::getCurrentTime().toISO8601(true).toStdString();
    item.deviceLabel = deviceLabel.empty() ? "Desktop" : deviceLabel;
    item.assetCountCopied = res.assetCountCopied;
    item.versionCountCopied = res.versionCountCopied;
    item.conflictKind = "none";

    {
        std::lock_guard<std::mutex> lock(mMutex);
        mArchiveInbox.push_back(item);
        saveInboxStateLocked();
    }
    outItem = item;
    return true;
}

bool RemoteService::stageIncomingArchiveHandoff(const juce::File& archiveFolder,
                                                const std::string& deviceLabel,
                                                uint64_t sourceVersion,
                                                const ProjectState& openProject,
                                                uint64_t openVersion,
                                                const juce::File& targetParentFolder,
                                                ArchiveHandoffItem& outItem,
                                                std::string& outError) {
    if (!archiveFolder.isDirectory()) {
        outError = "Refusal: Incoming archive folder '" + archiveFolder.getFullPathName().toStdString() + "' does not exist.";
        return false;
    }
    juce::Array<juce::File> toccoFiles = archiveFolder.findChildFiles(juce::File::findFiles, false, "*.mbx;*.tocco");
    if (toccoFiles.isEmpty()) {
        outError = "Refusal: Incoming archive folder contains no .mbx or .tocco song file.";
        return false;
    }
    const juce::File songFile = toccoFiles.getFirst();
    ProjectState archivedProject;
    std::string loadErr;
    if (!loadProjectStateFromFile(songFile, archivedProject, &loadErr)) {
        outError = "Refusal: Incoming archive song file is unreadable: " + loadErr;
        return false;
    }
    const auto problems = archiveSelfContainmentProblems(archivedProject, archiveFolder);
    if (!problems.empty()) {
        outError = "Refusal: Incoming archive is incomplete: " + problems.front();
        return false;
    }

    const std::string digest = sha256OfArchiveFolder(archiveFolder, songFile);

    ArchiveHandoffItem item;
    item.handoffId = "arc_" + juce::Uuid().toString().substring(0, 10).toStdString();
    item.archiveFolderPath = archiveFolder.getFullPathName().toStdString();
    item.projectFilePath = songFile.getFullPathName().toStdString();
    item.projectId = archivedProject.projectId;
    item.projectTitle = songFile.getFileNameWithoutExtension().toStdString();
    item.sourceRevision = "v" + std::to_string(sourceVersion);
    item.sourceVersionNumber = sourceVersion;
    item.archiveSha256 = digest;
    item.exportedAtIso = juce::Time::getCurrentTime().toISO8601(true).toStdString();
    item.deviceLabel = deviceLabel.empty() ? "Companion" : deviceLabel;
    item.selfContainmentProblems = problems;

    std::lock_guard<std::mutex> lock(mMutex);
    for (const auto& existing : mArchiveInbox) {
        if (!digest.empty() && existing.archiveSha256 == digest) {
            item.conflictKind = "duplicate_transfer";
            item.conflictSentence = "Incoming archive has the exact same SHA-256 as staged handoff '"
                                  + existing.handoffId + "'. Silent overwrite is refused; choose keep_both.";
            break;
        }
    }
    if (item.conflictKind == "none" && !openProject.projectId.empty() &&
        archivedProject.projectId == openProject.projectId) {
        if (sourceVersion <= openVersion) {
            item.conflictKind = "older_or_divergent_transfer";
            item.conflictSentence = "Incoming archive is at revision v" + std::to_string(sourceVersion)
                                  + " while the open desktop song is at v" + std::to_string(openVersion)
                                  + ". Silent overwrite is refused; choose keep_both (versioned import).";
        } else {
            item.conflictKind = "open_project_collision";
            item.conflictSentence = "Incoming archive shares project_id '" + openProject.projectId
                                  + "' with the currently open desktop song. Choose keep_both to import as a sibling version.";
        }
    }
    if (item.conflictKind == "none" && targetParentFolder.getFullPathName().isNotEmpty() &&
        targetParentFolder.getChildFile(archiveFolder.getFileName()).exists()) {
        item.conflictKind = "destination_exists";
        item.conflictSentence = "Destination folder '"
                              + targetParentFolder.getChildFile(archiveFolder.getFileName()).getFullPathName().toStdString()
                              + "' already exists. Silent overwrite is refused; choose keep_both.";
    }

    mArchiveInbox.push_back(item);
    while (mArchiveInbox.size() > RemoteLimits::kMaxStagingItems)
        mArchiveInbox.erase(mArchiveInbox.begin());
    saveInboxStateLocked();
    outItem = item;
    return true;
}

std::vector<ArchiveHandoffItem> RemoteService::listArchiveHandoffs() const {
    std::lock_guard<std::mutex> lock(mMutex);
    return mArchiveInbox;
}

bool RemoteService::reconcileArchiveHandoff(
    const std::string& handoffId,
    const juce::File& destinationParentFolder,
    const std::string& policy,
    ProjectState& openProject,
    uint64_t openVersion,
    UndoStack& undoStack,
    ArchiveHandoffItem& outItem,
    std::string& outError,
    std::function<bool(std::unique_ptr<Command>, std::string*)> customExecutor) {
    ArchiveHandoffItem found;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        bool exists = false;
        for (const auto& item : mArchiveInbox) {
            if (item.handoffId == handoffId) {
                found = item;
                exists = true;
                break;
            }
        }
        if (!exists) {
            outError = "Refusal: Archive handoff '" + handoffId + "' was not found in the staging inbox.";
            return false;
        }
    }

    ArchiveHandoffItem reconciledCopy = found;
    auto cmd = std::make_unique<ReconcileArchiveHandoffCommand>(
        found, destinationParentFolder, policy, openProject.projectId, openVersion, &reconciledCopy);
    std::string createdPath;
    const bool ok = customExecutor
        ? customExecutor(std::move(cmd), &createdPath)
        : undoStack.executeCommand(std::move(cmd), openProject, &createdPath);
    if (!ok) {
        outError = undoStack.getLastErrorMsg().empty()
            ? "Refusal: Silent overwrite is not permitted. Choose 'keep_both' (versioned import)."
            : undoStack.getLastErrorMsg();
        return false;
    }

    outItem = reconciledCopy;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        for (auto& entry : mArchiveInbox) {
            if (entry.handoffId == handoffId) {
                entry.reconciledProjectFilePath = outItem.reconciledProjectFilePath;
                entry.preservedExistingPath = outItem.preservedExistingPath;
                break;
            }
        }
        saveInboxStateLocked();
    }
    return true;
}

void RemoteService::saveInboxStateLocked() const {
    try {
        if (!mStorageDir.isDirectory() && !mStorageDir.createDirectory()) return;
        juce::DynamicObject::Ptr root = new juce::DynamicObject();
        root->setProperty("schema_version", 1);
        juce::Array<juce::var> scratchArr;
        for (const auto& s : mScratchInbox) scratchArr.add(scratchItemToVar(s));
        root->setProperty("scratch_inbox", scratchArr);
        juce::Array<juce::var> archiveArr;
        for (const auto& a : mArchiveInbox) archiveArr.add(archiveHandoffToVar(a));
        root->setProperty("archive_inbox", archiveArr);

        const juce::String jsonText = juce::JSON::toString(juce::var(root.get()), true);
        if (jsonText.getNumBytesAsUTF8() > 512 * 1024) return;
        const juce::File targetFile = mStorageDir.getChildFile("remote-inbox.json");
        juce::TemporaryFile tmp(targetFile);
        if (tmp.getFile().replaceWithText(jsonText))
            tmp.overwriteTargetFileWithTemporary();
    } catch (...) {
        // Non-fatal persistence failure; in-memory state remains intact.
    }
}

void RemoteService::loadInboxStateLocked() {
    mScratchInbox.clear();
    mArchiveInbox.clear();
    const juce::File targetFile = mStorageDir.getChildFile("remote-inbox.json");
    if (!targetFile.existsAsFile() || targetFile.getSize() > 512 * 1024) return;
    juce::var parsed;
    if (juce::JSON::parse(targetFile.loadFileAsString(), parsed).failed() || !parsed.isObject()) return;
    if (auto* arr = parsed["scratch_inbox"].getArray()) {
        for (const auto& entry : *arr) {
            ScratchCaptureItem item;
            if (scratchItemFromVar(entry, item) && mScratchInbox.size() < RemoteLimits::kMaxStagingItems)
                mScratchInbox.push_back(std::move(item));
        }
    }
    if (auto* arr = parsed["archive_inbox"].getArray()) {
        for (const auto& entry : *arr) {
            ArchiveHandoffItem item;
            if (archiveHandoffFromVar(entry, item) && mArchiveInbox.size() < RemoteLimits::kMaxStagingItems)
                mArchiveInbox.push_back(std::move(item));
        }
    }
}

} // namespace MusiqueBox
