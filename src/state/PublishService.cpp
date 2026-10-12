/*
 * PublishService.cpp
 * ==============================================================================
 * Purpose: Implementation of PublishService for project archiving and song publishing.
 * ==============================================================================
 */

#include "state/PublishService.h"
#include "state/PathUtils.h"
#include "state/ProjectVersions.h"
#include "state/LyricMapper.h"
#include "shadow/ShadowState.h"
#include "engine/AudioMeasurements.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_cryptography/juce_cryptography.h>
#include <unordered_set>
#include <map>
#include <cmath>

namespace MusiqueBox {

static void collectTrackAssets(const Track& trk, std::vector<std::string>& out) {
    for (const auto& reg : trk.regions) {
        if (!reg.fileReference.empty()) out.push_back(reg.fileReference);
        for (const auto& tk : reg.takes) {
            if (!tk.fileReference.empty()) out.push_back(tk.fileReference);
        }
    }
}

std::vector<std::string> PublishService::collectReferencedAssetPaths(const ProjectState& project) {
    std::vector<std::string> rawPaths;
    if (!project.referenceTrackPath.empty()) rawPaths.push_back(project.referenceTrackPath);
    for (const auto& trk : project.tracks) {
        collectTrackAssets(trk, rawPaths);
    }
    std::vector<std::string> unique;
    std::unordered_set<std::string> seen;
    for (const auto& p : rawPaths) {
        if (seen.insert(p).second) unique.push_back(p);
    }
    return unique;
}

// R22 s1 rule 5: collectReferencedAssetPaths had zero callers -- dead code that
// looked like a safety net. It gathers the takes and the reference track as well
// as the regions, and this function used to ignore all three, so an archive of a
// song with comped takes arrived on the other machine with the takes uncopied and
// absolute paths baked in, and resolveAssetPath then refused them with no error.
// The archive now copies exactly what that function returns.
static bool buildArchivedState(const ProjectState& orig, const juce::File& recDir,
                               ProjectState& arch, int& copyCount, std::string& error) {
    arch = orig;
    copyCount = 0;

    std::map<std::string, std::string> rewritten;
    for (const auto& ref : PublishService::collectReferencedAssetPaths(orig)) {
        juce::File src = juce::File::isAbsolutePath(ref) ? juce::File(ref) : resolveAssetPath(ref, orig);
        if (!src.existsAsFile()) { error = "Archive asset is missing: " + ref; return false; }

        juce::File dest = recDir.getChildFile(src.getFileName());
        // Two different sources can share a filename ("vocal.wav" twice); the
        // second must not silently overwrite the first inside the archive.
        for (int suffix = 2; suffix < 1000 && dest.existsAsFile() && !dest.hasIdenticalContentTo(src); ++suffix) {
            dest = recDir.getChildFile(src.getFileNameWithoutExtension()
                                       + "_" + juce::String(suffix) + src.getFileExtension());
        }
        if (dest.existsAsFile() && !dest.hasIdenticalContentTo(src)) {
            error = "Could not choose a unique archive name for asset: " + ref; return false;
        }
        if (!dest.existsAsFile() && !src.copyFileTo(dest)) {
            error = "Could not copy archive asset: " + ref; return false;
        }

        rewritten[ref] = "recorded_audio/" + dest.getFileName().toStdString();
        copyCount++;
    }

    auto rewrite = [&rewritten](std::string& ref) {
        auto it = rewritten.find(ref);
        if (it != rewritten.end()) ref = it->second;
    };
    rewrite(arch.referenceTrackPath);
    for (auto& trk : arch.tracks) {
        for (auto& reg : trk.regions) {
            rewrite(reg.fileReference);
            for (auto& tk : reg.takes) {
                rewrite(tk.fileReference);
            }
        }
    }
    return true;
}

ArchiveResult PublishService::archiveProject(const ProjectState& project, const ArchiveParams& params) {
    ArchiveResult res;
    juce::File destFolder;
    // A refusal is a refusal. This used to fall back to the raw argument when the
    // resolver returned nothing, which turned "I will not resolve that" into
    // "proceed unchecked" (R21 s1 item 2).
    if (!resolveExportDestination("destination_folder", params.destinationFolder, project, destFolder, res.errorMessage)) {
        return res;
    }
    if (!isSafeFileName(params.archiveName)) {
        res.errorMessage = fileNameRefusal("archive_name", params.archiveName);
        return res;
    }

    juce::File archiveDir = destFolder.getChildFile(params.archiveName);
    if (!archiveDir.createDirectory()) {
        res.errorMessage = "Failed to create archive directory: " + archiveDir.getFullPathName().toStdString();
        return res;
    }
    juce::File recDir = archiveDir.getChildFile("recorded_audio");
    recDir.createDirectory();

    int count = 0;
    ProjectState archState;
    if (!buildArchivedState(project, recDir, archState, count, res.errorMessage)) return res;
    juce::File mbxFile = archiveDir.getChildFile(params.archiveName + ".mbx");
    archState.projectFilePath = mbxFile.getFullPathName().toStdString();
    archState.sandboxProjectRoot = archiveDir.getFullPathName().toStdString();

    std::string jsonStr = serializeProject(archState, 0.0, false);
    bool writeOk = writeJobFileAtomically(mbxFile.getFullPathName().toStdString(), [&jsonStr](const std::string& tmp) {
        juce::File f(tmp);
        return f.replaceWithText(juce::String(jsonStr));
    });

    if (!writeOk) {
        res.errorMessage = "Failed to write project archive file";
        return res;
    }
    // F49 s2: the song's named versions travel with it. They sit beside the archived
    // file under that file's name, which is where the store is looked for on reopen,
    // so they survive the archive folder being moved anywhere. An archive that
    // silently left the versions behind would look complete and not be.
    std::string versionsError;
    if (!copyVersionStore(versionStoreFolder(project), versionStoreFolder(archState), res.versionCountCopied, versionsError)) {
        res.errorMessage = "The archive's song and sounds were written, but its named versions were not: " + versionsError;
        return res;
    }
    res.success = true;
    res.archiveDirectoryPath = archiveDir.getFullPathName().toStdString();
    res.projectFilePath = mbxFile.getFullPathName().toStdString();
    res.assetCountCopied = count;
    return res;
}

static void applyPublishDefaults(const ProjectState& project, PublishParams& p, DestinationDefinition& destDef) {
    DestinationRegistry::getInstance().scanDefaultDestinationsDirectory();
    if (DestinationRegistry::getInstance().findDestination(p.destinationId, destDef)) {
        if (p.destinationFolder.empty()) p.destinationFolder = destDef.defaultFolder;
        if (p.format == "wav" && !destDef.format.empty()) p.format = destDef.format;
        p.bitDepth = destDef.bitDepth;
        p.bitrateKbps = destDef.bitrateKbps;
    }
    if (p.destinationFolder.empty()) p.destinationFolder = "exports";
}

/** Resolve the selected immutable song before any output path is touched. */
static bool selectPublishSource(const ProjectState& current, const PublishParams& params,
                                ProjectState& source, PublishResult& result) {
    source = current;
    if (params.sourceVersionId.empty()) {
        const auto json = versionSnapshotJson(current);
        result.sourceRevision = juce::SHA256(json.data(), json.size()).toHexString().toStdString();
        return true;
    }
    const auto prep = prepareVersionSong(current, params.sourceVersionId, SoundPlacement::AuditionCopy, {});
    if (!prep.ok) { result.errorMessage = prep.error; return false; }
    if (!prep.unavailable.empty() || !prep.missingProcessing.empty()) {
        result.errorMessage = "The chosen version cannot be published: "
            + (!prep.unavailable.empty() ? prep.unavailable.front() : prep.missingProcessing.front());
        return false;
    }
    source = prep.restored;
    result.sourceRevision = prep.version.revision;
    result.sourceVersionId = prep.version.id;
    return true;
}

/** A decoded file, rather than an encoder return code, establishes delivery. */
static bool verifyPublishedAudio(const juce::File& file, const OfflineRenderResult& rendered,
                                 const std::string& format, std::string& error) {
    juce::AudioFormatManager manager;
    manager.registerBasicFormats();
    auto reader = std::unique_ptr<juce::AudioFormatReader>(manager.createReaderFor(file));
    if (!reader) {
        error = "Could not decode the finished " + format + " file; the export was not accepted.";
        return false;
    }
    const double actual = static_cast<double>(reader->lengthInSamples) / reader->sampleRate;
    const double expected = static_cast<double>(rendered.numSamples) / rendered.sampleRate;
    const double tolerance = format == "wav" ? 1.0 / rendered.sampleRate : 0.15;
    if (reader->numChannels != 2 || std::abs(reader->sampleRate - rendered.sampleRate) > 1.0
        || std::abs(actual - expected) > tolerance) {
        error = "Decoded " + format + " has a different channel count, rate or duration from the rendered song.";
        return false;
    }
    juce::AudioBuffer<float> probe(2, 8192);
    float decodedPeak = 0.0f;
    for (juce::int64 pos = 0; pos < reader->lengthInSamples; pos += 8192) {
        const int count = static_cast<int>(std::min<juce::int64>(8192, reader->lengthInSamples - pos));
        if (!reader->read(&probe, 0, count, pos, true, true)) {
            error = "Could not read decoded samples from the finished " + format + " file.";
            return false;
        }
        decodedPeak = std::max(decodedPeak, probe.getMagnitude(0, count));
    }
    if (rendered.peakMagnitude > 0.001f && decodedPeak < 0.001f) {
        error = "The finished " + format + " decoded as silence, although the rendered song has sound.";
        return false;
    }
    return true;
}

/** Determine a bounded tail along the source song's own tempo map. */
static bool setPublishTail(const ProjectState& source, const PublishParams& params,
                           OfflineRenderParams& render, std::string& error) {
    if (params.tailMode == "none") return true;
    if (params.tailMode != "fixed" && params.tailMode != "auto") {
        error = "Tail must be none, fixed or auto."; return false;
    }
    if (!std::isfinite(params.tailSeconds) || params.tailSeconds <= 0.0 || params.tailSeconds > 30.0) {
        error = "Tail limit must be greater than zero and no more than 30 seconds."; return false;
    }
    const double cap = source.tempoMap.advanceSeconds(render.endBeat, params.tailSeconds, source.bpm);
    if (params.tailMode == "fixed") { render.endBeat = cap; return true; }
    OfflineRenderParams probe = render;
    probe.endBeat = cap;
    const auto audio = OfflineRenderService::renderToBuffer(source, probe);
    if (!audio.success) { error = "Could not measure the auto tail: " + audio.errorMessage; return false; }
    const int base = static_cast<int>(std::llround(source.tempoMap.beatsToSecondsSpan(
        render.startBeat, render.endBeat, source.bpm) * audio.sampleRate));
    int lastSound = base;
    for (int i = base; i < audio.buffer.getNumSamples(); ++i) {
        if (std::abs(audio.buffer.getSample(0, i)) > 0.0001f
            || std::abs(audio.buffer.getSample(1, i)) > 0.0001f) lastSound = i;
    }
    const double seconds = std::min(params.tailSeconds,
        std::max(0.0, static_cast<double>(lastSound - base) / audio.sampleRate + 0.5));
    render.endBeat = source.tempoMap.advanceSeconds(render.endBeat, seconds, source.bpm);
    return true;
}

/** Nothing reaches the chosen folder until every requested artifact is ready. */
static bool commitPublishArtifacts(const juce::File& stage, const juce::File& outDir,
                                   const std::vector<juce::String>& names, std::string& error) {
    const auto old = stage.getChildFile(".previous");
    if (!old.createDirectory()) { error = "Could not stage the previous export for safety."; return false; }
    std::vector<juce::String> committed;
    for (const auto& name : names) {
        const auto target = outDir.getChildFile(name);
        const auto backup = old.getChildFile(name);
        const bool hadOld = target.exists();
        if (hadOld && (target.isSymbolicLink() || !target.moveFileTo(backup))) {
            error = "Could not keep the previous '" + name.toStdString() + "' safe.";
            break;
        }
        if (!stage.getChildFile(name).moveFileTo(target)) {
            if (hadOld) backup.moveFileTo(target);
            error = "Could not deliver '" + name.toStdString() + "'; the previous export was kept.";
            break;
        }
        committed.push_back(name);
    }
    if (error.empty()) return true;
    for (auto it = committed.rbegin(); it != committed.rend(); ++it) {
        const auto target = outDir.getChildFile(*it);
        if (target.isDirectory()) target.deleteRecursively(); else target.deleteFile();
        const auto backup = old.getChildFile(*it);
        if (backup.exists()) backup.moveFileTo(target);
    }
    return false;
}

PublishResult PublishService::publishSong(const ProjectState& project, const PublishParams& params) {
    // F40c: every fact below describes this exact render request; no 32-beat
    // excerpt or default-rate metadata is allowed to stand in for the song.
    PublishResult res;
    ProjectState source;
    if (!selectPublishSource(project, params, source, res)) return res;
    PublishParams p = params;
    DestinationDefinition destDef;
    applyPublishDefaults(project, p, destDef);
    if (p.format != "wav" && p.format != "mp3" && p.format != "m4a" && p.format != "aac") {
        res.errorMessage = "Finish Song does not support the requested audio format: " + p.format;
        return res;
    }

    juce::File outDir;
    if (!resolveExportDestination("destination_folder", p.destinationFolder, project, outDir, res.errorMessage)) {
        return res;
    }
    if (!outDir.isDirectory() && !outDir.createDirectory()) {
        res.errorMessage = "Could not create the publish folder."; return res;
    }
    const auto stage = outDir.getChildFile(".publish-" + juce::Uuid().toString());
    if (!stage.createDirectory()) { res.errorMessage = "Could not prepare the publish folder."; return res; }
    struct RemoveStage { juce::File path; ~RemoveStage() { if (path != juce::File()) path.deleteRecursively(); } } removeStage{stage};

    std::string songTitle = project.projectFilePath.empty() ? "master_export" : juce::File(project.projectFilePath).getFileNameWithoutExtension().toStdString();
    const juce::String audioName = juce::String(songTitle + "." + p.format);
    std::string audioPath = stage.getChildFile(audioName).getFullPathName().toStdString();

    OfflineRenderParams rParams;
    rParams.startBeat = p.startBeat;
    rParams.sampleRate = p.sampleRate;
    rParams.isCancelled = p.isCancelled;
    rParams.onProgress = p.onProgress;
    const double projectEnd = getLastRegionEnd(source);
    if (projectEnd <= 0.0) { res.errorMessage = "Cannot publish a project with no regions."; return res; }
    rParams.endBeat = p.endBeat == 0.0 ? projectEnd : p.endBeat;
    if (!std::isfinite(rParams.startBeat) || !std::isfinite(rParams.endBeat)
        || rParams.startBeat < 0.0 || rParams.endBeat > projectEnd || rParams.endBeat <= rParams.startBeat) {
        res.errorMessage = "Publish range must stay inside the song (0 to " + std::to_string(projectEnd) + " beats).";
        return res;
    }
    if (!setPublishTail(source, p, rParams, res.errorMessage)) return res;

    OfflineRenderResult renderRes = OfflineRenderService::renderToFile(source, rParams, audioPath, p.bitDepth, p.format, p.bitrateKbps,
        /*keepRenderedAudio=*/true); // the song card measures loudness from these samples
    if (!renderRes.success) {
        res.errorMessage = "Master render failed: " + renderRes.errorMessage;
        return res;
    }
    if (!verifyPublishedAudio(juce::File(audioPath), renderRes, p.format, res.errorMessage)) return res;

    AudioMeasurements meas = AudioMeasurementCalculator::compute(renderRes.buffer, renderRes.sampleRate, renderRes.endBeat - renderRes.startBeat);
    SongCard card = SongCard::createFromProject(source, meas, songTitle, renderRes.sampleRate);
    card.sourceRevision = res.sourceRevision;
    card.sourceVersionId = res.sourceVersionId;
    card.rangeStartBeat = rParams.startBeat;
    card.rangeEndBeat = rParams.endBeat;
    card.tailMode = p.tailMode;
    if (!card.writeFiles(stage.getFullPathName().toStdString(), "song_card")) {
        res.errorMessage = "Failed to write song card files.";
        return res;
    }
    if (p.isCancelled && p.isCancelled()) { res.errorMessage = "Publish cancelled."; return res; }

    if (p.archiveProject) {
        ArchiveParams aParams;
        aParams.destinationFolder = stage.getFullPathName().toStdString();
        aParams.archiveName = songTitle + "_Archive";
        res.archiveResult = archiveProject(source, aParams);
        if (!res.archiveResult.success) {
            res.errorMessage = "Archive failed: " + res.archiveResult.errorMessage;
            return res;
        }
    }

    if (p.exportStems) {
        StemExportParams sParams;
        sParams.startBeat = rParams.startBeat;
        sParams.endBeat = rParams.endBeat;
        sParams.sampleRate = rParams.sampleRate;
        sParams.destinationFolder = stage.getChildFile("stems").getFullPathName().toStdString();
        sParams.format = p.format;
        sParams.isCancelled = p.isCancelled;
        sParams.onProgress = p.onProgress;
        res.stemResult = OfflineRenderService::exportStems(source, sParams);
        if (!res.stemResult.success) {
            res.errorMessage = "Stem export failed: " + res.stemResult.errorMessage;
            return res;
        }
    }

    if (p.isCancelled && p.isCancelled()) { res.errorMessage = "Publish cancelled."; return res; }
    std::vector<juce::String> artifacts{audioName, "song_card.json", "SONG_CARD.md"};
    if (p.archiveProject) artifacts.push_back(juce::String(songTitle + "_Archive"));
    if (p.exportStems) artifacts.push_back("stems");
    if (!commitPublishArtifacts(stage, outDir, artifacts, res.errorMessage)) {
        juce::Array<juce::File> backups;
        stage.getChildFile(".previous").findChildFiles(backups, juce::File::findFilesAndDirectories, false);
        if (!backups.isEmpty()) {
            res.errorMessage += " Previous files are safe in '" + stage.getFullPathName().toStdString() + "'.";
            removeStage.path = juce::File();
        }
        return res;
    }

    res.success = true;
    res.exportedAudioPath = outDir.getChildFile(audioName).getFullPathName().toStdString();
    res.renderedSeconds = static_cast<double>(renderRes.numSamples) / renderRes.sampleRate;
    res.songCardDirectoryPath = outDir.getFullPathName().toStdString();
    if (p.archiveProject) {
        const auto archive = outDir.getChildFile(juce::String(songTitle + "_Archive"));
        res.archiveResult.archiveDirectoryPath = archive.getFullPathName().toStdString();
        res.archiveResult.projectFilePath = archive.getChildFile(juce::String(songTitle + "_Archive.mbx")).getFullPathName().toStdString();
    }
    if (p.exportStems) {
        for (auto& path : res.stemResult.exportedFilePaths)
            path = outDir.getChildFile("stems").getChildFile(juce::File(path).getFileName()).getFullPathName().toStdString();
    }
    res.songCard = card;
    return res;
}

ExportLyricsResult PublishService::exportLyrics(const ProjectState& project, const ExportLyricsParams& params) {
    ExportLyricsResult res;
    juce::File outDir;
    if (!resolveExportDestination("destination_folder", params.destinationFolder, project, outDir, res.errorMessage)) {
        return res;
    }
    std::string fname = params.filename.empty() ? "lyrics.json" : params.filename;
    if (!isSafeFileName(fname)) {
        res.errorMessage = fileNameRefusal("filename", fname);
        return res;
    }
    outDir.createDirectory();

    juce::File jsonFile = outDir.getChildFile(fname);

    juce::DynamicObject::Ptr rootObj = new juce::DynamicObject();
    if (!project.ostinatiProjectId.empty()) {
        rootObj->setProperty("ostinati_project_id", juce::String(project.ostinatiProjectId));
    }
    rootObj->setProperty("bpm", project.bpm);
    rootObj->setProperty("time_signature", juce::String(std::to_string(project.timeSignatureNumerator) + "/" + std::to_string(project.timeSignatureDenominator)));

    juce::Array<juce::var> tracksArr;
    int totalSyllableCount = 0;

    for (const auto& trk : project.tracks) {
        juce::DynamicObject::Ptr trkObj = new juce::DynamicObject();
        trkObj->setProperty("track_id", juce::String(trk.id));
        trkObj->setProperty("track_name", juce::String(trk.name));

        juce::Array<juce::var> syllablesArr;
        for (const auto& reg : trk.regions) {
            for (const auto& note : reg.midiNotes) {
                double absStartBeat = reg.startBeat + note.startBeat;
                double absEndBeat = absStartBeat + note.lengthBeats;

                double startTimeSec = project.tempoMap.beatsToSeconds(absStartBeat, project.bpm);
                double endTimeSec = project.tempoMap.beatsToSeconds(absEndBeat, project.bpm);
                double durationSec = std::max(0.001, endTimeSec - startTimeSec);

                juce::DynamicObject::Ptr sObj = new juce::DynamicObject();
                sObj->setProperty("note_id", juce::String(note.id));
                sObj->setProperty("region_id", juce::String(reg.id));
                sObj->setProperty("pitch", note.pitch);
                sObj->setProperty("start_beat", absStartBeat);
                sObj->setProperty("length_beats", note.lengthBeats);
                sObj->setProperty("start_time_seconds", startTimeSec);
                sObj->setProperty("duration_seconds", durationSec);
                sObj->setProperty("syllable", juce::String(note.lyric));
                sObj->setProperty("is_melisma", note.isMelisma);

                if (!note.lyric.empty()) totalSyllableCount++;
                syllablesArr.add(juce::var(sObj.get()));
            }
        }
        trkObj->setProperty("syllables", syllablesArr);
        tracksArr.add(juce::var(trkObj.get()));
    }

    rootObj->setProperty("total_syllables", totalSyllableCount);
    rootObj->setProperty("tracks", tracksArr);

    juce::String jsonText = juce::JSON::toString(juce::var(rootObj.get()), false);
    bool writeOk = writeJobFileAtomically(jsonFile.getFullPathName().toStdString(), [&jsonText](const std::string& tmp) {
        juce::File f(tmp);
        return f.replaceWithText(jsonText);
    });

    if (!writeOk) {
        res.errorMessage = "Failed to write lyrics JSON file: " + jsonFile.getFullPathName().toStdString();
        return res;
    }

    res.success = true;
    res.lyricsFilePath = jsonFile.getFullPathName().toStdString();
    res.syllableCount = totalSyllableCount;
    return res;
}

OstinatiExportResult PublishService::exportForOstinati(const ProjectState& project, const OstinatiExportParams& params) {
    OstinatiExportResult res;
    juce::File baseDir;
    if (!resolveExportDestination("destination_folder", params.destinationFolder, project, baseDir, res.errorMessage)) {
        return res;
    }

    std::string title = project.projectFilePath.empty() ? "ostinati_export" : juce::File(project.projectFilePath).getFileNameWithoutExtension().toStdString();
    juce::File targetDir = baseDir.getChildFile("ostinati_" + title);
    targetDir.createDirectory();

    PublishParams pParams;
    pParams.destinationFolder = targetDir.getFullPathName().toStdString();
    pParams.format = params.format;
    pParams.bitDepth = params.bitDepth;
    pParams.archiveProject = true;
    pParams.exportStems = true;

    PublishResult pubRes = publishSong(project, pParams);
    if (!pubRes.success) {
        res.errorMessage = "Ostinati export failed during master/stems publish: " + pubRes.errorMessage;
        return res;
    }

    ExportLyricsParams lParams;
    lParams.destinationFolder = targetDir.getFullPathName().toStdString();
    lParams.filename = "lyrics.json";

    ExportLyricsResult lyrRes = exportLyrics(project, lParams);
    if (!lyrRes.success) {
        res.errorMessage = "Ostinati export failed during lyrics export: " + lyrRes.errorMessage;
        return res;
    }

    res.success = true;
    res.exportDirectoryPath = targetDir.getFullPathName().toStdString();
    res.publishResult = pubRes;
    res.lyricsResult = lyrRes;
    return res;
}

} // namespace MusiqueBox
