/*
==============================================================================
    OfflineRenderService.cpp - Unified Offline Rendering Engine Service
    Author: Antigravity / Fable
==============================================================================
*/

#include "engine/OfflineRenderService.h"
#include <common/ToccoAudioFormats.h>   // R37 N35: mp3 without its lead-in
#include "engine/WmfAacEncoder.h"
#include "engine/WmfMp3Encoder.h"
#include "engine/ExportFormats.h"
#include <atomic>
#include <set>
#include <new>
#include "engine/MediaAdmission.h"
#include "engine/ResourceReport.h"
#include "engine/PitchAudioIdentity.h"
#include "state/CommandVocabulary.h"
#include "state/PathUtils.h"

namespace MusiqueBox {

/** N5: the id of the bus a render is aimed at, by id or name, or "" when the target is not a bus. */
static std::string busTargetId(const ProjectState& song, const std::string& target) {
    for (const auto& track : song.tracks)
        if (track.type == TrackType::Bus && (track.id == target || track.name == target)) return track.id;
    return {};
}

static bool isValidSampleRate(int sr) {
    return (sr == 22050 || sr == 32000 || sr == 44100 || sr == 48000 ||
            sr == 88200 || sr == 96000 || sr == 176400 || sr == 192000);
}

namespace {

/**
 * R34 (0.1.2 retest, verify_range on the 26-track stress song): a one-track render muted the
 * other 25 tracks but still LOADED their instruments, and verify_range renders every track in
 * turn -- some 700 instrument loads, five minutes, +400 MB, then a failure. A muted track is
 * not heard and its sends are not fed (AudioEngine::feedSends feeds "a heard track"), so it
 * is left out of the render entirely. Kept: every bus (the target's signal may pass through
 * one), and any muted track another track's insert keys from (a sidechain source).
 * Input/output: the render's own copy of the song. Side effect: shortens its track list.
 */
void dropSilentSources(ProjectState& renderProj) {
    std::set<std::string> keyed;
    for (const auto& trk : renderProj.tracks)
        for (const auto& insert : trk.inserts)
            if (!insert.sidechainTrackId.empty()) keyed.insert(insert.sidechainTrackId);
    auto& tracks = renderProj.tracks;
    tracks.erase(std::remove_if(tracks.begin(), tracks.end(), [&](const Track& trk) {
        return trk.isMuted && trk.type != TrackType::Bus && keyed.count(trk.id) == 0;
    }), tracks.end());
}

/** The bus `first` and every bus it flows on into, stopping at the master or a loop. */
std::set<std::string> busesFrom(const ProjectState& song, std::string first) {
    std::set<std::string> path;
    while (!first.empty() && path.count(first) == 0) {
        const auto bus = std::find_if(song.tracks.begin(), song.tracks.end(), [&](const Track& trk) {
            return trk.id == first && trk.type == TrackType::Bus;
        });
        if (bus == song.tracks.end()) break;
        path.insert(first);
        first = bus->outputTrackId;
    }
    return path;
}

bool sendsInto(const Track& track, const std::string& busId) {
    return std::any_of(track.sends.begin(), track.sends.end(), [&](const AuxSend& send) {
        return !send.isBypassed && send.targetTrackId == busId;
    });
}

/**
 * R36 (0.1.3 retest N1): stems lost every send effect. A stem used to mute everything but its
 * target, buses included, so a reverb bus was silent in every stem, its own too, and a track
 * routed to a bus came out silent. A set of stems must add up to the mix, so each sound
 * belongs to exactly one stem:
 *   - a track's stem is its own output, through any bus it is routed to, without its sends;
 *   - a bus's stem is what SENDS put into it, through that bus and on to the master.
 * The sources behind a bus stem must still play to feed its sends, but their own output must
 * not be heard, so it is pointed at a muted bus that goes nowhere. Solo plays no part here:
 * an export is the whole song, not the moment someone was listening to one track.
 * Input/output: the render's own copy of the song. Side effect: rewrites its routing.
 */
void isolateStem(ProjectState& renderProj, const std::string& targetId) {
    constexpr const char* kDiscard = "__stem_discard";
    const auto target = std::find_if(renderProj.tracks.begin(), renderProj.tracks.end(),
                                     [&](const Track& trk) { return trk.id == targetId; });
    if (target == renderProj.tracks.end()) return;
    const bool busStem = target->type == TrackType::Bus;
    const auto heardBuses = busesFrom(renderProj, busStem ? targetId : target->outputTrackId);
    for (auto& trk : renderProj.tracks) {
        trk.isSoloed = false;
        if (trk.type == TrackType::Bus) {
            if (heardBuses.count(trk.id) == 0) trk.isMuted = true;
        } else if (!busStem) {
            if (trk.id == targetId) trk.sends.clear(); else trk.isMuted = true;
        } else if (!sendsInto(trk, targetId)) {
            trk.isMuted = true;
        } else {
            std::erase_if(trk.sends, [&](const AuxSend& send) { return send.targetTrackId != targetId; });
            trk.outputTrackId = kDiscard;
        }
    }
    dropSilentSources(renderProj);
    if (!busStem) return;
    Track discard;
    discard.id = kDiscard;
    discard.name = kDiscard;
    discard.type = TrackType::Bus;
    discard.isMuted = true;
    // First in the list, so it always gets a slot however full the song is: without a slot the
    // sources' own output would fall through to the master and be heard.
    renderProj.tracks.insert(renderProj.tracks.begin(), std::move(discard));
}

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
    if (params.includeMasterChain) for (const auto& fx : project.masterInserts)
        if (fx.type == EffectType::VstPlugin && !fx.isBypassed && !engine.getPluginInstance("master", fx.id))
            return "Export refused: master plugin '" + fx.pluginName + "' is missing or failed to instantiate; its saved state is retained.";
    for (const auto& track : project.tracks) {
        if (track.isMuted || track.isFrozen) continue;
        for (const auto& fx : track.inserts)
            if (fx.type == EffectType::VstPlugin && !fx.isBypassed && !engine.getPluginInstance(track.id, fx.id))
                return "Export refused: plugin '" + fx.pluginName + "' is missing or failed to instantiate; its saved state is retained.";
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

/** F73: how long one render may be. Until F73 it was 1,200 s and 4,000 beats -- so a
    60-minute song (7,200 beats at 120 BPM) could not be exported at all. A render to a
    FILE streams block by block, so its length costs disk, not memory; the disk and the
    memory budgets (sink.begin, offlineBudgetRefusal) still refuse what will not fit.
    Three hours is a deliberate ceiling, not a technical one: past any song this
    project qualifies, and it bounds how long one job may hold the worker. */
constexpr double kMaxRenderSeconds = 3.0 * 60.0 * 60.0;
/** Beats only bound arithmetic over the timeline; the duration rules. */
constexpr double kMaxRenderBeats = kMaxTimelineBeats;

std::string renderLengthRefusal(double durationSeconds, double beats) {
    if (durationSeconds > kMaxRenderSeconds)
        return "This render is " + juce::String(durationSeconds / 60.0, 1).toStdString()
             + " minutes long; Tocco renders at most 3 hours at a time. Choose a shorter range.";
    if (beats > kMaxRenderBeats)
        return "This render is " + std::to_string(static_cast<int64_t>(beats)) + " beats long; Tocco renders at most "
             + std::to_string(static_cast<int64_t>(kMaxRenderBeats)) + " beats at a time. Choose a shorter range.";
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
    if (auto why = renderLengthRefusal(durationSeconds, params.endBeat - params.startBeat); !why.empty()) {
        res.errorMessage = why;
        return res;
    }
    // F53 s3: the destination is told the length before any engine is built, so a
    // song that would not fit (memory or disk) is refused by arithmetic, at once.
    // F73: 64-bit -- three hours at 192 kHz is within a hair of a 32-bit int's end.
    const int64_t targetSamples = static_cast<int64_t>(std::llround(durationSeconds * res.sampleRate));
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
    if (params.stemIsolation) {
        isolateStem(renderProj, params.targetTrackOrBusId);
    } else if (const auto busId = busTargetId(renderProj, params.targetTrackOrBusId); !busId.empty()) {
        // N5: a bus holds no sound of its own. Muting everything else left it reading -120 dB, so
        // it gets the stem rule: what its sends and routed tracks put into it.
        isolateStem(renderProj, busId);
    } else if (!params.targetTrackOrBusId.empty()) {
        for (auto& trk : renderProj.tracks) {
            if (trk.id != params.targetTrackOrBusId && trk.name != params.targetTrackOrBusId) {
                trk.isMuted = true;
            }
        }
        dropSilentSources(renderProj);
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
    offlineEngine->mClampFinalOutput = !params.keepOverFullScale;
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
    // F64: an instrument that could not load is silent in this render; say which, so
    // a preview, a clip or an export never passes a quiet track off as finished.
    for (const auto& line : juce::StringArray::fromLines(juce::String(offlineEngine->getLastInstrumentWarnings())))
        if (line.isNotEmpty()) res.instrumentWarnings.push_back(line.toStdString());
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
    int64_t writePos = 0;          // F73: 64-bit, like targetSamples
    int64_t processedSamples = 0;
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
        if (offlineEngine->hasPluginProcessingFailure()) {
            res.errorMessage = "Export refused: a plugin failed while processing audio. Its saved state is retained.";
            return res;
        }
        const int skip = static_cast<int>(std::clamp<int64_t>(latency - processedSamples, 0, blockSize));
        const int available = blockSize - skip;
        const int samplesToCopy = static_cast<int>(std::min<int64_t>(available, targetSamples - writePos));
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

double OfflineRenderService::freezeEndBeat(const ProjectState& project, const Track& track) {
    double lastRegionEnd = 4.0;
    for (const auto& region : track.regions)
        lastRegionEnd = std::max(lastRegionEnd, region.startBeat + region.lengthBeats);
    // Seconds along the song's own tempo map, so a slow ending still gets ten real seconds.
    return project.tempoMap.advanceSeconds(lastRegionEnd, kFreezeTailSeconds, project.bpm);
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
    const double endBeat = freezeEndBeat(project, *track);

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
    params.keepOverFullScale = true;   // the fader comes later, at playback
    params.isCancelled = std::move(isCancelled);
    params.onProgress = std::move(onProgress);
    const auto rendered = renderToFile(project, params, output.getFullPathName().toStdString(), 32, "wav");
    if (!rendered.success) {
        result.errorMessage = rendered.errorMessage;
        return result;
    }
    juce::AudioFormatManager formats;
    MusiqueBox::registerToccoFormats(formats);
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

/** F72 stage 3 test seam (OfflineRenderService::setExportFaultForTests). Off unless a test sets it. */
std::atomic<int> gFailExportAtBlock{0};
std::atomic<bool> gFailExportByThrowing{false};
std::atomic<int> gExportBlocksWritten{0};

/** The injected fault, if one is due on this block: "" = none. May throw std::bad_alloc. */
std::string injectedExportFault() {
    const int due = gFailExportAtBlock.load();
    if (due <= 0 || ++gExportBlocksWritten < due) return {};
    gFailExportAtBlock = 0; // one fault per arming, so the retry a test makes can succeed
    if (gFailExportByThrowing.load()) throw std::bad_alloc();
    return "There is not enough space on the disk (injected by a test at block " + std::to_string(due) + ").";
}

/** The export formats behind one door: open once, write blocks as the
    render makes them, close. Before F53 s3 export rendered the WHOLE song into
    memory first and only then wrote it -- a 20-minute song at 192 kHz asked for
    1.7 GB before a byte reached the disk. */
class ExportWriter {
public:
    enum class Kind { Wav, Aiff, Mp3, Aac };

    ExportWriter(Kind kind, int bitDepth, int bitrateKbps, std::string title)
        : mKind(kind), mBitDepth(bitDepth), mBitrate(bitrateKbps), mTitle(std::move(title)) {}
    ~ExportWriter() { close(); }

    /** Roughly how big the finished file will be, for the disk check. */
    uint64_t estimateBytes(int64_t frames, int sampleRate) const {
        if (isPcm())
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
        if (isPcm()) {
            auto stream = std::make_unique<juce::FileOutputStream>(temp);
            if (stream->failedToOpen()) return "Failed to open output stream for file: " + where;
            juce::WavAudioFormat wav;
            juce::AiffAudioFormat aiff;
            juce::AudioFormat& format = mKind == Kind::Aiff ? static_cast<juce::AudioFormat&>(aiff) : wav;
            mWav.reset(format.createWriterFor(stream.get(), sampleRate, 2, mBitDepth, {}, 0));
            if (!mWav) return "Failed to create " + format.getFormatName().toStdString() + " writer for file: " + where;
            stream.release(); // the writer owns the stream from here
        }
        return {};
    }

    bool isPcm() const { return mKind == Kind::Wav || mKind == Kind::Aiff; }

    /** Write `count` frames of `block` from `start`. "" = written.
        Named apart from every other `write` on purpose: the real-time source
        check matches calls by name, and the recorder's writer->write(...) would
        otherwise look like it reaches this offline-only code. */
    std::string appendToExport(const juce::AudioBuffer<float>& block, int start, int count) {
        const auto where = "'" + mFile.getFullPathName().toStdString() + "'.";
        if (auto fault = injectedExportFault(); !fault.empty()) return "Failed to write audio to " + where + " " + fault;
        if (isPcm())
            return mWav->writeFromAudioSampleBuffer(block, start, count)
                ? std::string{} : "Failed to write audio samples to file: " + where;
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

/** "" unless the file name ends in another audio format's ending (song.mp3 asked for as WAV). */
std::string exportExtensionMismatch(const std::string& format, const juce::File& file) {
    const auto ext = file.getFileExtension().toLowerCase().toStdString();
    if (ext.empty()) return {};
    for (const auto& known : {".wav", ".aif", ".aiff", ".mp3", ".m4a", ".aac"}) {
        if (ext != known) continue;
        const auto* chosen = findExportFormat(format);
        const bool same = chosen && (chosen->extension == ext || (ext == ".aif" && chosen->id == "aiff")
                                     || (ext == ".aac" && chosen->id == "m4a"));
        if (same) return {};
        return "The file name ends in " + ext + " but the format chosen is " + format
            + "; the file would not be what its name says. Choose a matching name or format.";
    }
    return {};
}

/** The writer for a format the table lists (exportFormatRefusal has already accepted it). */
ExportWriter::Kind exportKind(const std::string& format) {
    const auto id = canonicalExportFormatId(format);
    if (id == "mp3") return ExportWriter::Kind::Mp3;
    if (id == "m4a") return ExportWriter::Kind::Aac;
    if (id == "aiff") return ExportWriter::Kind::Aiff;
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

    // F72: an export means what it says. A request the format table does not list is refused
    // here, before a byte is written; it is never quietly turned into a different file.
    if (auto refusal = exportFormatRefusal(format, params.sampleRate, bitDepth, bitrateKbps); !refusal.empty()) {
        res.errorMessage = refusal;
        return res;
    }
    if (auto mismatch = exportExtensionMismatch(format, file); !mismatch.empty()) {
        res.errorMessage = mismatch;
        return res;
    }
    const auto kind = exportKind(format);
    const OfflineRenderParams& renderParams = params;
    ExportWriter writer(kind, bitDepth, bitrateKbps, exportTitle(project));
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

void OfflineRenderService::setExportFaultForTests(int failAtBlock, bool throwBadAlloc) {
    gExportBlocksWritten = 0;
    gFailExportByThrowing = throwBadAlloc;
    gFailExportAtBlock = failAtBlock;
}

namespace {

/** The tracks a stem export renders: the chosen ones, or every unmuted track. */
std::vector<const Track*> stemTracks(const ProjectState& project, const std::vector<std::string>& chosen) {
    std::vector<const Track*> out;
    // A bus nothing sends to holds nothing of its own: what is routed through it is in those
    // tracks' stems. Listing it anyway would hand the person a silent file.
    const auto hasOwnSound = [&](const Track& track) {
        return track.type != TrackType::Bus
            || std::any_of(project.tracks.begin(), project.tracks.end(),
                           [&](const Track& other) { return !other.isMuted && sendsInto(other, track.id); });
    };
    for (const auto& track : project.tracks) {
        const bool picked = std::find(chosen.begin(), chosen.end(), track.id) != chosen.end();
        if (chosen.empty() ? (!track.isMuted && hasOwnSound(track)) : picked) out.push_back(&track);
    }
    return out;
}

/** "Lead Vox" -> "Lead_Vox"; a second track with the same name gets "_2", so no stem
    overwrites another (two tracks called "Guitar" used to leave a single Guitar.wav). */
std::string uniqueStemName(const Track& track, std::set<std::string>& taken) {
    std::string base = track.name;
    std::replace_if(base.begin(), base.end(), [](char c) {
        return !std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-';
    }, '_');
    if (base.empty()) base = track.id;
    std::string name = base;
    for (int n = 2; !taken.insert(juce::String(name).toLowerCase().toStdString()).second; ++n)
        name = base + "_" + std::to_string(n);
    return name;
}

/** Puts back every stem already delivered, and the older stem each one replaced. */
void undeliverStems(const juce::File& dest, const juce::File& aside, const std::vector<juce::String>& delivered) {
    for (const auto& done : delivered) {
        dest.getChildFile(done).deleteFile();
        if (aside.getChildFile(done).existsAsFile()) aside.getChildFile(done).moveFileTo(dest.getChildFile(done));
    }
}

/** Moves every staged stem into `dest` together. A stem already there is kept aside and put
    back if any move fails, so a failed export never leaves a mix of old and new stems. */
bool deliverStems(const juce::File& stage, const juce::File& dest, const std::vector<juce::String>& names,
                  std::string& error) {
    const auto aside = stage.getChildFile(".previous");
    aside.createDirectory();
    std::vector<juce::String> delivered;
    for (const auto& name : names) {
        const auto target = dest.getChildFile(name);
        const bool hadOld = target.existsAsFile();
        if ((hadOld && !target.moveFileTo(aside.getChildFile(name))) || !stage.getChildFile(name).moveFileTo(target)) {
            if (hadOld && !target.existsAsFile()) aside.getChildFile(name).moveFileTo(target);
            error = "Could not deliver the stem '" + name.toStdString() + "'; the folder was put back as it was.";
            undeliverStems(dest, aside, delivered);
            return false;
        }
        delivered.push_back(name);
    }
    return true;
}


/** Everything a stem export can refuse before rendering a sample. True = refused, with `error`. */
bool refuseStemExport(const ProjectState& project, const StemExportParams& params, juce::File& destDir,
                      std::vector<const Track*>& tracks, std::string& error) {
    // Stems are files written wherever the caller asked, so the destination goes
    // through the same containment check every other export uses (R21 s1 item 3).
    if (!resolveExportDestination("destination_folder", params.destinationFolder, project, destDir, error)) return true;
    if (auto refusal = exportFormatRefusal(params.format, params.sampleRate, params.bitDepth, params.bitrateKbps); !refusal.empty()) {
        error = "Stems: " + refusal;
        return true;
    }
    tracks = stemTracks(project, params.selectedTrackIds);
    if (tracks.empty()) { error = "No tracks selected or unmuted for stem export."; return true; }
    if (!destDir.isDirectory() && !destDir.createDirectory()) {
        error = "Failed to create or open destination directory: '" + params.destinationFolder + "'.";
        return true;
    }
    return false;
}

} // namespace

StemExportResult OfflineRenderService::exportStems(const ProjectState& project, const StemExportParams& params) {
    StemExportResult result;
    juce::File destDir;
    std::vector<const Track*> tracks;
    if (refuseStemExport(project, params, destDir, tracks, result.errorMessage)) return result;
    // F72: every stem is rendered into a hidden folder first and delivered only when all are
    // done, so a failure or Cancel half-way leaves the destination exactly as it was.
    const auto stage = destDir.getChildFile(".stems-" + juce::Uuid().toString());
    if (!stage.createDirectory()) { result.errorMessage = "Could not prepare the stem export folder."; return result; }
    struct RemoveStage { juce::File f; ~RemoveStage() { f.deleteRecursively(); } } removeStage{stage};
    std::vector<juce::String> names;
    if (!renderStemsInto(project, params, tracks, stage, names, result)) return result;
    if (!deliverStems(stage, destDir, names, result.errorMessage)) return result;
    for (const auto& name : names) result.exportedFilePaths.push_back(destDir.getChildFile(name).getFullPathName().toStdString());
    result.numTracksExported = static_cast<int>(names.size());
    result.success = true;
    if (params.onProgress) params.onProgress(1.0f);
    return result;
}

bool OfflineRenderService::renderStemsInto(const ProjectState& project, const StemExportParams& params,
                                           const std::vector<const Track*>& tracks, const juce::File& stage,
                                           std::vector<juce::String>& names, StemExportResult& result) {
    const auto ext = findExportFormat(params.format)->extension;
    std::set<std::string> taken;
    const int total = static_cast<int>(tracks.size());
    for (int i = 0; i < total; ++i) {
        const auto& track = *tracks[static_cast<size_t>(i)];
        if (params.isCancelled && params.isCancelled()) { result.errorMessage = "Stem export cancelled by user."; return false; }
        const auto name = juce::String(uniqueStemName(track, taken) + ext);
        OfflineRenderParams render;
        render.startBeat = params.startBeat;
        render.endBeat = params.endBeat;
        render.sampleRate = params.sampleRate;
        render.targetTrackOrBusId = track.id;
        render.stemIsolation = true;
        render.includeMasterChain = params.includeMasterChain;
        render.isCancelled = params.isCancelled;
        if (params.onProgress)
            render.onProgress = [params, i, total](float sub) { params.onProgress(std::clamp((i + sub) / total, 0.0f, 1.0f)); };
        const auto rendered = renderToFile(project, render, stage.getChildFile(name).getFullPathName().toStdString(),
                                           params.bitDepth, params.format, params.bitrateKbps);
        if (!rendered.success) {
            result.errorMessage = "Failed to export stem for track '" + track.name + "': " + rendered.errorMessage;
            return false;
        }
        names.push_back(name);
    }
    return true;
}

} // namespace MusiqueBox
