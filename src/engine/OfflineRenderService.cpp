/*
==============================================================================
    OfflineRenderService.cpp - Unified Offline Rendering Engine Service
    Author: Antigravity / Fable
==============================================================================
*/

#include "engine/OfflineRenderService.h"
#include "engine/WmfAacEncoder.h"
#include "engine/WmfMp3Encoder.h"
#include "engine/MediaAdmission.h"
#include "engine/ResourceReport.h"
#include "engine/PitchAudioIdentity.h"
#include "state/CommandVocabulary.h"
#include "state/PathUtils.h"

namespace MusiqueBox {

static bool isValidSampleRate(int sr) {
    return (sr == 22050 || sr == 32000 || sr == 44100 || sr == 48000 ||
            sr == 88200 || sr == 96000 || sr == 176400 || sr == 192000);
}

namespace {

/** Final output must never use the live engine's temporary forward preview. */
std::string derivativeFailure(const AudioEngine& engine, const std::string& id, bool reversed) {
    const auto timing = engine.getRegionTimingStatus(id);
    const auto stretch = engine.getRegionStretchStatus(id);
    if (timing != StretchStatus::Failed && stretch != StretchStatus::Failed
        && (!reversed || timing == StretchStatus::Ready || stretch == StretchStatus::Ready)) return {};
    return "Export refused: audio preparation failed for region '" + id + "'. "
        + engine.getRegionTimingMessage(id) + " " + engine.getRegionStretchStatusMessage(id);
}

/** Check audible source derivatives, including generated take layers. Frozen
 * tracks already contain the transform and are validated by their file loader. */
std::string preparedAudioFailure(const ProjectState& project, const AudioEngine& engine,
                                  const OfflineRenderParams& params) {
    for (const auto& track : project.tracks) {
        if (track.isMuted || track.isFrozen) continue;
        for (const auto& region : track.regions) {
            if (region.type != RegionType::Audio || region.startBeat >= params.endBeat
                || region.startBeat + region.lengthBeats <= params.startBeat) continue;
            for (const auto& take : region.takes) {
                if (take.takeId != region.activeTakeId && !isLayeredTake(take)) continue;
                if (auto why = pitchAudioRefusal(project, take); !why.empty()) return why;
            }
            if (auto why = derivativeFailure(engine, region.id, region.reversed); !why.empty()) return why;
            for (const auto& take : region.takes) {
                if (!isLayeredTake(take) || take.fileReference.empty()) continue;
                const auto id = layeredTakeTrackId(track, region, take) + "::region";
                if (auto why = derivativeFailure(engine, id, region.reversed); !why.empty()) return why;
            }
        }
    }
    return {};
}

/** Would `frames` of stereo float fit the offline working budget? "" = yes,
    otherwise the sentence (said BEFORE anything is allocated). */
std::string offlineBudgetRefusal(int64_t frames, int sampleRate) {
    const uint64_t budget = ResourceBudget{}.offlineWorkingBytes;
    const auto need = estimateFloatBufferBytes(frames, 2);
    if (need && *need <= budget) return {};
    const double minutes = sampleRate > 0 ? static_cast<double>(frames) / sampleRate / 60.0 : 0.0;
    return "Holding " + juce::String(minutes, 1).toStdString() + " minutes of this song in memory needs "
        + (need ? formatBytesForPerson(*need) : std::string("more than Tocco can count"))
        + ", more than the " + formatBytesForPerson(budget)
        + " Tocco sets aside for it, so it did not start. Export to a file instead, "
          "or choose a shorter range or a lower sample rate.";
}

/** A sink that collects every block into `into`, after the budget says yes. */
RenderSink collectInto(juce::AudioBuffer<float>& into) {
    RenderSink sink;
    sink.begin = [&into](int64_t frames, int sampleRate) -> std::string {
        if (auto why = offlineBudgetRefusal(frames, sampleRate); !why.empty()) return why;
        into.setSize(2, static_cast<int>(std::max<int64_t>(frames, 1)), false, true, false);
        into.clear();
        return {};
    };
    sink.write = [&into, filled = 0](const juce::AudioBuffer<float>& block, int start, int count) mutable {
        into.copyFrom(0, filled, block, 0, start, count);
        into.copyFrom(1, filled, block, 1, start, count);
        filled += count;
        return std::string{};
    };
    return sink;
}

} // namespace

OfflineRenderResult OfflineRenderService::renderToBuffer(const ProjectState& project, const OfflineRenderParams& params) {
    juce::AudioBuffer<float> collected;
    auto res = renderToSink(project, params, collectInto(collected));
    if (!res.success) return res;
    collected.setSize(2, static_cast<int>(res.numSamples), true, true, false);
    res.buffer = std::move(collected);
    return res;
}

OfflineRenderResult OfflineRenderService::renderToSink(const ProjectState& project, const OfflineRenderParams& params,
                                                       const RenderSink& sink) {
    OfflineRenderResult res;
    res.sampleRate = params.sampleRate;
    if (!isValidSampleRate(res.sampleRate)) {
        res.sampleRate = 44100;
    }
    res.startBeat = params.startBeat;
    res.endBeat = params.endBeat;

    if (params.startBeat >= params.endBeat) {
        res.errorMessage = "Render start beat (" + std::to_string(params.startBeat) +
                            ") must be less than end beat (" + std::to_string(params.endBeat) + ").";
        return res;
    }

    double bpm = project.bpm <= 0.0 ? 120.0 : project.bpm;
    // F32c s1: how long a stretch of beats lasts is a question for the tempo map.
    // The scalar form called an eight-beat render of a {0 -> 120, 4 -> 60} song
    // four seconds when it is six, so the twenty-minute ceiling below was being
    // applied to a duration the render was never going to have.
    TempoMap renderTempo = project.tempoMap;
    renderTempo.sortEvents();
    double durationSeconds = renderTempo.beatsToSecondsSpan(params.startBeat, params.endBeat, bpm);
    if (durationSeconds > 1200.0) {
        res.errorMessage = "Render duration (" + std::to_string(durationSeconds) +
                            "s) exceeds the maximum allowed limit of 1200s.";
        return res;
    }
    if ((params.endBeat - params.startBeat) > 4000.0) {
        res.errorMessage = "Render length (" + std::to_string(params.endBeat - params.startBeat) +
                            " beats) exceeds the maximum allowed limit of 4000 beats.";
        return res;
    }
    // F53 s3: the destination is told the length before any engine is built, so a
    // song that would not fit (memory or disk) is refused by arithmetic, at once.
    const int targetSamples = static_cast<int>(std::llround(durationSeconds * res.sampleRate));
    if (sink.begin) {
        if (auto why = sink.begin(targetSamples, res.sampleRate); !why.empty()) {
            res.errorMessage = why;
            return res;
        }
    }

    ProjectState renderProj = project;
    if (params.renderTargetPreFader) {
        if (params.targetTrackOrBusId.empty()) {
            res.errorMessage = "Pre-fader render requires one target track.";
            return res;
        }
        const auto selected = std::find_if(renderProj.tracks.begin(), renderProj.tracks.end(),
            [&](const Track& track) { return track.id == params.targetTrackOrBusId; });
        if (selected == renderProj.tracks.end()) {
            res.errorMessage = "Pre-fader render target does not exist: " + params.targetTrackOrBusId;
            return res;
        }
        if (selected->type == TrackType::Bus) {
            res.errorMessage = "Freeze does not support bus track '" + selected->name + "'.";
            return res;
        }
        for (const auto& insert : selected->inserts) {
            if (!insert.isBypassed && !insert.sidechainTrackId.empty()) {
                res.errorMessage = "Freeze refused: insert '" + insert.id
                    + "' depends on sidechain track '" + insert.sidechainTrackId + "'.";
                return res;
            }
        }
        Track isolated = *selected;
        isolated.volumeDb = 0.0f;
        isolated.pan = 0.0f;
        isolated.vcaGroup = -1;
        isolated.sends.clear();
        isolated.outputTrackId.clear();
        isolated.isMuted = false;
        isolated.isSoloed = false;
        isolated.automationLanes.erase(
            std::remove_if(isolated.automationLanes.begin(), isolated.automationLanes.end(),
                [](const AutomationLane& lane) {
                    return lane.parameterId == "volume" || lane.parameterId == "pan";
                }), isolated.automationLanes.end());
        renderProj.tracks = {std::move(isolated)};
    }
    if (!params.targetTrackOrBusId.empty()) {
        for (auto& trk : renderProj.tracks) {
            if (trk.id != params.targetTrackOrBusId && trk.name != params.targetTrackOrBusId) {
                trk.isMuted = true;
            }
        }
    } else if (!params.targetTrackIds.empty()) {
        for (auto& trk : renderProj.tracks) {
            bool found = std::find(params.targetTrackIds.begin(), params.targetTrackIds.end(), trk.id) != params.targetTrackIds.end();
            if (!found) {
                trk.isMuted = true;
            }
        }
    }

    int blockSize = 512;
    auto offlineEngine = std::make_unique<AudioEngine>();
    offlineEngine->mIsOffline = true;
    offlineEngine->prepareToPlay(res.sampleRate, blockSize);

    // R20 s1: one sync path. This is the same call the live engine makes, so the
    // tempo map, the time-signature map, the project transpose and the master
    // insert chain reach the render. Adding a field to syncProjectGlobalState
    // must reach offline rendering with no edit here.
    offlineEngine->syncProjectGlobalState(renderProj);

    if (!params.includeMasterChain) {
        // Stems are rendered BEFORE the master chain, so summing them reproduces
        // the mix as it was pre-master. Bypass the master inserts and the master
        // fader; a stem must be unchanged by adding a master limiter.
        offlineEngine->updateMasterInserts({});
        offlineEngine->setMasterVolumeDb(0.0f);
        offlineEngine->setMasterMuted(false);
    }

    try {
        if (!syncEngineTracks(renderProj, *offlineEngine, &res.errorMessage)) return res;
    } catch (const std::exception& error) {
        res.errorMessage = std::string("Audio preparation failed; export was not completed: ") + error.what();
        return res;
    }
    res.errorMessage = preparedAudioFailure(renderProj, *offlineEngine, params);
    if (!res.errorMessage.empty()) return res;
    syncEngineMidiNotes(renderProj, *offlineEngine);
    offlineEngine->setTestOscillatorFrequency(0.0f);
    // Install queued hosted-plugin instances while stopped. Instances were
    // already prepared by syncHostedPlugins; this block is the publication
    // barrier before latency is queried or timeline input is consumed.
    juce::AudioBuffer<float> preparationInput(2, blockSize);
    juce::AudioBuffer<float> preparationOutput(2, blockSize);
    juce::MidiBuffer preparationMidi;
    preparationInput.clear();
    preparationOutput.clear();
    offlineEngine->processBlock(preparationInput, preparationOutput, preparationMidi);
    offlineEngine->reclaimSnapshots();

    offlineEngine->setPlayheadBeats(params.startBeat);
    offlineEngine->setPlaying(true);

    // PDC aligns every audible path to the graph maximum. Track insert latency
    // alone is therefore not the output latency when another path or the master
    // owns the maximum.
    int latency = offlineEngine->getGraphMaxLatencySamples();
    res.latencySamples = latency;

    juce::AudioBuffer<float> inputBuffer(2, blockSize);
    inputBuffer.clear();
    juce::AudioBuffer<float> blockBuffer(2, blockSize);
    juce::MidiBuffer midiMessages;

    double currentBeat = params.startBeat;
    int writePos = 0;
    int processedSamples = 0;
    float maxMag = 0.0f;

    while (writePos < targetSamples) {
        if (params.isCancelled && params.isCancelled()) {
            res.errorMessage = "Render cancelled by user.";
            return res;
        }
        if (params.onProgress && (params.endBeat > params.startBeat)) {
            float prog = static_cast<float>((currentBeat - params.startBeat) / (params.endBeat - params.startBeat));
            params.onProgress(std::clamp(prog, 0.0f, 1.0f));
        }

        // F53 s2: long files are read from disk as the render reaches them.
        offlineEngine->prepareStreamsForOfflineBlock(currentBeat, blockSize);
        offlineEngine->processBlock(inputBuffer, blockBuffer, midiMessages);
        const int skip = std::clamp(latency - processedSamples, 0, blockSize);
        const int available = blockSize - skip;
        const int samplesToCopy = std::min(available, targetSamples - writePos);
        if (samplesToCopy > 0) {
            maxMag = std::max(maxMag, blockBuffer.getMagnitude(0, skip, samplesToCopy));
            if (auto why = sink.write(blockBuffer, skip, samplesToCopy); !why.empty()) {
                res.errorMessage = why;
                return res;
            }
            writePos += samplesToCopy;
        }
        processedSamples += blockSize;

        currentBeat = offlineEngine->getPlayheadBeats();
    }

    // F53 s2: a long file is read from disk while it renders. If it stopped reading
    // part way, the rest of it is silence -- that is a failed export, not a quiet one.
    if (auto why = offlineEngine->getStreamFailure(); !why.empty()) {
        res.errorMessage = why + " The export was not finished.";
        return res;
    }
    // Belt and braces: ANY block that found its window empty is a hole in the
    // export, whatever the reason -- refuse rather than hand back a quiet gap.
    if (const auto c = offlineEngine->getMemoryCounters(); c.streamFellBehind + c.streamJumpWaits > 0) {
        res.errorMessage = "Tocco could not read a long audio file in time for "
            + std::to_string(c.streamFellBehind + c.streamJumpWaits)
            + " block(s) of this export, so it was not finished. Please try again.";
        return res;
    }

    res.peakMagnitude = maxMag;
    res.numSamples = writePos;
    res.success = true;

    if (params.onProgress) {
        params.onProgress(1.0f);
    }

    return res;
}

FreezeRenderResult OfflineRenderService::renderFreezeGeneration(
        const ProjectState& project, const std::string& trackId,
        std::function<bool()> isCancelled, std::function<void(float)> onProgress) {
    FreezeRenderResult result;
    const auto track = std::find_if(project.tracks.begin(), project.tracks.end(),
        [&](const Track& candidate) { return candidate.id == trackId; });
    if (track == project.tracks.end()) {
        result.errorMessage = "Freeze track does not exist: " + trackId;
        return result;
    }
    if (track->isFrozen) {
        result.errorMessage = "Track '" + track->name + "' is already frozen.";
        return result;
    }
    double endBeat = 4.0;
    for (const auto& region : track->regions)
        endBeat = std::max(endBeat, region.startBeat + region.lengthBeats);

    const auto root = projectRootDir(project).getChildFile("frozen_audio");
    if (!root.exists() && !root.createDirectory()) {
        result.errorMessage = "Could not create project freeze media directory.";
        return result;
    }
    // The persistent track id is data, not a path component. A loaded project
    // may contain separators or traversal-looking text even though newly
    // generated ids do not, so the private generation name is UUID-only.
    const auto output = root.getChildFile("freeze_" + juce::Uuid().toString() + ".wav");
    if (!output.isAChildOf(root)) {
        result.errorMessage = "Freeze track identity cannot form a project-managed media path.";
        return result;
    }
    OfflineRenderParams params;
    params.startBeat = 0.0;
    params.endBeat = endBeat;
    params.sampleRate = 44100;
    params.targetTrackOrBusId = trackId;
    params.includeMasterChain = false;
    params.renderTargetPreFader = true;
    params.isCancelled = std::move(isCancelled);
    params.onProgress = std::move(onProgress);
    const auto rendered = renderToFile(project, params, output.getFullPathName().toStdString(), 32, "wav");
    if (!rendered.success) {
        result.errorMessage = rendered.errorMessage;
        return result;
    }
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    auto reader = std::unique_ptr<juce::AudioFormatReader>(formats.createReaderFor(output));
    if (!reader || reader->numChannels == 0 || reader->sampleRate <= 0.0
        || reader->lengthInSamples <= 0) {
        output.deleteFile();
        result.errorMessage = "Frozen render could not be reopened as non-empty audio.";
        return result;
    }
    result.success = true;
    result.filePath = output.getFullPathName().toStdString();
    return result;
}

namespace {

/** The three export formats behind one door: open once, write blocks as the
    render makes them, close. Before F53 s3 export rendered the WHOLE song into
    memory first and only then wrote it -- a 20-minute song at 192 kHz asked for
    1.7 GB before a byte reached the disk. */
class ExportWriter {
public:
    enum class Kind { Wav, Mp3, Aac };

    ExportWriter(Kind kind, int bitDepth, int bitrateKbps, std::string title)
        : mKind(kind), mBitDepth(bitDepth), mBitrate(bitrateKbps), mTitle(std::move(title)) {}
    ~ExportWriter() { close(); }

    /** Roughly how big the finished file will be, for the disk check. */
    uint64_t estimateBytes(int64_t frames, int sampleRate) const {
        if (mKind == Kind::Wav)
            return static_cast<uint64_t>(std::max<int64_t>(frames, 0)) * 2u * static_cast<uint64_t>(mBitDepth / 8) + 44u;
        const double seconds = sampleRate > 0 ? static_cast<double>(frames) / sampleRate : 0.0;
        return static_cast<uint64_t>(seconds * mBitrate * 1000.0 / 8.0);
    }

    /** Open `temp` for stereo at `sampleRate`. "" = ready, otherwise the sentence. */
    std::string open(const juce::File& temp, int sampleRate) {
        mFile = temp;
        const auto where = "'" + temp.getFullPathName().toStdString() + "'.";
        if (mKind == Kind::Mp3 && !mMp3.open(temp, sampleRate, 2, mBitrate, mTitle))
            return "Failed to initialize MP3 encoder for file: " + where;
        if (mKind == Kind::Aac && !mAac.open(temp, sampleRate, 2, mBitrate, mTitle))
            return "Failed to initialize AAC encoder for file: " + where;
        if (mKind == Kind::Wav) {
            auto stream = std::make_unique<juce::FileOutputStream>(temp);
            if (stream->failedToOpen()) return "Failed to open output stream for file: " + where;
            juce::WavAudioFormat wav;
            mWav.reset(wav.createWriterFor(stream.get(), sampleRate, 2, mBitDepth, {}, 0));
            if (!mWav) return "Failed to create WAV writer for file: " + where;
            stream.release(); // the writer owns the stream from here
        }
        return {};
    }

    /** Write `count` frames of `block` from `start`. "" = written.
        Named apart from every other `write` on purpose: the real-time source
        check matches calls by name, and the recorder's writer->write(...) would
        otherwise look like it reaches this offline-only code. */
    std::string appendToExport(const juce::AudioBuffer<float>& block, int start, int count) {
        const auto where = "'" + mFile.getFullPathName().toStdString() + "'.";
        if (mKind == Kind::Wav)
            return mWav->writeFromAudioSampleBuffer(block, start, count)
                ? std::string{} : "Failed to write audio samples to WAV file: " + where;
        // The encoders read from sample 0, so hand them just these frames.
        mScratch.setSize(2, count, false, false, true);
        mScratch.copyFrom(0, 0, block, 0, start, count);
        mScratch.copyFrom(1, 0, block, 1, start, count);
        const bool ok = mKind == Kind::Mp3 ? mMp3.writeBlock(mScratch, count) : mAac.writeBlock(mScratch, count);
        return ok ? std::string{} : std::string(mKind == Kind::Mp3 ? "Failed to write MP3" : "Failed to write AAC")
            + " audio data to file: " + where;
    }

    /** Finish the file (the WAV header, the encoder's tail). Safe to call twice. */
    void close() {
        mWav.reset();
        mMp3.close();
        mAac.close();
    }

private:
    Kind mKind;
    int mBitDepth;
    int mBitrate;
    std::string mTitle;
    juce::File mFile;
    WmfMp3Encoder mMp3;
    WmfAacEncoder mAac;
    std::unique_ptr<juce::AudioFormatWriter> mWav;
    juce::AudioBuffer<float> mScratch;
};

ExportWriter::Kind exportKind(const std::string& format, const juce::File& file) {
    const auto ext = file.getFileExtension();
    if (format == "mp3" || ext.equalsIgnoreCase(".mp3")) return ExportWriter::Kind::Mp3;
    if (format == "aac" || format == "m4a" || ext.equalsIgnoreCase(".aac") || ext.equalsIgnoreCase(".m4a"))
        return ExportWriter::Kind::Aac;
    return ExportWriter::Kind::Wav;
}

std::string exportTitle(const ProjectState& project) {
    return project.projectFilePath.empty() ? "Untitled Project"
        : juce::File(project.projectFilePath).getFileNameWithoutExtension().toStdString();
}

/** The sink export renders into: disk check, then the file; plus the kept copy
    when asked (both see the same blocks, so they cannot disagree). */
RenderSink exportSink(ExportWriter& writer, const juce::File& destination, const juce::File& temp,
                      RenderSink* keep) {
    RenderSink sink;
    sink.begin = [&writer, destination, temp, keep](int64_t frames, int rate) -> std::string {
        if (keep != nullptr)
            if (auto why = keep->begin(frames, rate); !why.empty()) return why;
        if (auto why = storageRefusal(destination, writer.estimateBytes(frames, rate), kStorageSpareBytes);
            !why.empty())
            return why;
        return writer.open(temp, rate);
    };
    sink.write = [&writer, keep](const juce::AudioBuffer<float>& block, int start, int count) -> std::string {
        if (keep != nullptr) keep->write(block, start, count);
        return writer.appendToExport(block, start, count);
    };
    return sink;
}

} // namespace

OfflineRenderResult OfflineRenderService::renderToFile(const ProjectState& project,
                                                        const OfflineRenderParams& params,
                                                        const std::string& filePath,
                                                        int bitDepth,
                                                        const std::string& format,
                                                        int bitrateKbps,
                                                        bool keepRenderedAudio) {
    OfflineRenderResult res;
    juce::File file(filePath);
    if (file.isSymbolicLink()) {
        res.errorMessage = "Security Violation (S3): Render output path is a symbolic link. Render aborted.";
        return res;
    }
    // Written beside the target and moved over it only when complete (R18 s3).
    const juce::File tempFile = file.getParentDirectory().getChildFile(
        file.getFileNameWithoutExtension() + ".render.tmp" + file.getFileExtension());
    tempFile.deleteFile();
    // F53 review: memory running out mid-render throws past the failure branch
    // below, so the half-written temp file is deleted on the way out too.
    // Declared before the writer so the writer lets go of the file first.
    struct TempFileGuard {
        const juce::File& f;
        ~TempFileGuard() { f.deleteFile(); }
    } tempGuard{tempFile};

    const auto kind = exportKind(format, file);
    OfflineRenderParams renderParams = params;
    // The Windows MP3/AAC encoders take 32-48 kHz only.
    if (kind != ExportWriter::Kind::Wav && (renderParams.sampleRate > 48000 || renderParams.sampleRate < 32000))
        renderParams.sampleRate = 44100;
    const int depth = (bitDepth == 16 || bitDepth == 24 || bitDepth == 32) ? bitDepth : 16;
    const int rate = (bitrateKbps == 128 || bitrateKbps == 192 || bitrateKbps == 256 || bitrateKbps == 320) ? bitrateKbps : 256;

    ExportWriter writer(kind, depth, rate, exportTitle(project));
    juce::AudioBuffer<float> kept;
    RenderSink keep = collectInto(kept);
    res = renderToSink(project, renderParams, exportSink(writer, file, tempFile, keepRenderedAudio ? &keep : nullptr));
    writer.close();

    if (res.success) {
        file.deleteFile();
        if (!tempFile.moveFileTo(file)) {
            res.success = false;
            res.errorMessage = "Failed to move temporary render file to target destination: '"
                + file.getFullPathName().toStdString() + "'.";
        }
    }
    if (!res.success) {
        tempFile.deleteFile(); // never leave a half-written export behind
        return res;
    }
    if (keepRenderedAudio) {
        kept.setSize(2, static_cast<int>(res.numSamples), true, true, false);
        res.buffer = std::move(kept);
    }
    return res;
}

StemExportResult OfflineRenderService::exportStems(const ProjectState& project, const StemExportParams& params) {
    StemExportResult result;
    juce::File destDir;
    // Stems are files written wherever the caller asked, so the destination goes
    // through the same containment check every other export uses (R21 s1 item 3).
    if (!resolveExportDestination("destination_folder", params.destinationFolder, project, destDir, result.errorMessage)) {
        return result;
    }
    if (!destDir.isDirectory() && !destDir.createDirectory()) {
        result.errorMessage = "Failed to create or open destination directory: '" + params.destinationFolder + "'.";
        return result;
    }

    std::vector<const Track*> tracksToExport;
    for (const auto& trk : project.tracks) {
        if (!params.selectedTrackIds.empty()) {
            bool isSelected = std::find(params.selectedTrackIds.begin(), params.selectedTrackIds.end(), trk.id) != params.selectedTrackIds.end();
            if (isSelected) {
                tracksToExport.push_back(&trk);
            }
        } else {
            if (!trk.isMuted) {
                tracksToExport.push_back(&trk);
            }
        }
    }

    if (tracksToExport.empty()) {
        result.errorMessage = "No tracks selected or unmuted for stem export.";
        return result;
    }

    std::string ext = (params.format == "mp3") ? ".mp3" : ((params.format == "aac" || params.format == "m4a") ? ".m4a" : ".wav");
    int totalTracks = static_cast<int>(tracksToExport.size());

    for (int i = 0; i < totalTracks; ++i) {
        if (params.isCancelled && params.isCancelled()) {
            result.errorMessage = "Stem export cancelled by user.";
            return result;
        }

        const auto* trk = tracksToExport[i];
        std::string safeName = trk->name;
        std::replace_if(safeName.begin(), safeName.end(), [](char c) {
            return !std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-';
        }, '_');
        if (safeName.empty()) safeName = trk->id;

        juce::File outputFile = destDir.getChildFile(safeName + ext);

        OfflineRenderParams renderParams;
        renderParams.startBeat = params.startBeat;
        renderParams.endBeat = params.endBeat;
        renderParams.sampleRate = params.sampleRate;
        renderParams.targetTrackOrBusId = trk->id;
        renderParams.includeMasterChain = params.includeMasterChain;
        renderParams.isCancelled = params.isCancelled;

        if (params.onProgress) {
            renderParams.onProgress = [params, i, totalTracks](float subProg) {
                float overallProg = (static_cast<float>(i) + subProg) / static_cast<float>(totalTracks);
                params.onProgress(std::clamp(overallProg, 0.0f, 1.0f));
            };
        }

        OfflineRenderResult renderRes = renderToFile(project, renderParams, outputFile.getFullPathName().toStdString(),
                                                     params.bitDepth, params.format, params.bitrateKbps);

        if (!renderRes.success) {
            result.errorMessage = "Failed to export stem for track '" + trk->name + "': " + renderRes.errorMessage;
            return result;
        }

        result.exportedFilePaths.push_back(outputFile.getFullPathName().toStdString());
    }

    result.numTracksExported = static_cast<int>(result.exportedFilePaths.size());
    result.success = true;
    if (params.onProgress) {
        params.onProgress(1.0f);
    }
    return result;
}

} // namespace MusiqueBox
