/** F52 loop audition. All full-file work runs on JobQueue. The source is
 * measured before tempo/pitch processing and its correction is capped again
 * against the prepared audio's peak. No gain is written into an inserted region.
 */
#include <engine/LoopAudition.h>
#include <common/ToccoAudioFormats.h>   // R37 N35: mp3 without its lead-in
#include <engine/SongPitchRender.h>
#include <engine/RegionStretchPlan.h>
#include <engine/OfflineRenderService.h>
#include <state/CommandVocabulary.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>
#include <stdexcept>

namespace MusiqueBox {
namespace {
/** The selected destination's pitch opt-out applies to preview as to insertion. */
bool followsSelectedTrack(const ProjectState& song) {
    for (const auto& track : song.tracks)
        if (std::find(song.selection.selectedTrackIds.begin(), song.selection.selectedTrackIds.end(), track.id)
            != song.selection.selectedTrackIds.end()) return track.followProjectTranspose && track.type != TrackType::Drummer;
    return true;
}
/** MIDI preview and insertion use the selected compatible instrument track. */
Track prepareMidiVoice(const juce::File& file, ProjectState& song, double beat) {
    auto selected = std::find_if(song.tracks.begin(), song.tracks.end(), [&](const auto& t) {
        return t.type == TrackType::Midi && std::find(song.selection.selectedTrackIds.begin(),
            song.selection.selectedTrackIds.end(), t.id) != song.selection.selectedTrackIds.end();
    });
    if (selected == song.tracks.end()) throw std::runtime_error("Select a MIDI instrument track to preview this MIDI loop; its voice is used for insertion too.");
    const auto voice = *selected;
    const auto originalTrackCount = song.tracks.size();
    if (file.getSize() > 2 * 1024 * 1024) throw std::runtime_error("MIDI loop exceeds the 2 MiB preview limit.");
    ImportMidiFileCommand command(voice.id, file.getFullPathName().toStdString(), beat, juce::Uuid().toString().toStdString(), nullptr, "keep", true);
    if (!command.execute(song)) throw std::runtime_error(command.getErrorMessage());
    if (song.tracks.size() != originalTrackCount) throw std::runtime_error("Preview one MIDI part at a time; this file creates multiple tracks.");
    auto renderedTrack = *findTrack(song, voice.id);
    renderedTrack.regions.erase(renderedTrack.regions.begin(), renderedTrack.regions.begin() + voice.regions.size());
    song.tracks = {renderedTrack};
    return renderedTrack;
}
/** Render only the newly imported phrase using the selected instrument. */
LoopAuditionResult renderMidiLoop(const juce::File& file, ProjectState song, double beat,
                                 int rate, const std::function<bool()>& cancel) {
    LoopAuditionResult result;
    const auto voice = prepareMidiVoice(file, song, beat);
    double end = beat;
    for (const auto& region : song.tracks.front().regions) end = std::max(end, region.startBeat + region.lengthBeats);
    if (end <= beat || end - beat > 256) throw std::runtime_error("MIDI loop preview requires 1–256 beats.");
    OfflineRenderParams params; params.startBeat = beat; params.endBeat = end; params.sampleRate = rate;
    params.isCancelled = cancel; params.includeMasterChain = false; params.targetTrackOrBusId = voice.id;
    params.renderTargetPreFader = true;
    auto rendered = OfflineRenderService::renderToBuffer(song, params);
    if (!rendered.success || !rendered.instrumentWarnings.empty()) throw std::runtime_error("MIDI loop voice " + voice.name
        + " could not render: " + (rendered.instrumentWarnings.empty() ? rendered.errorMessage : rendered.instrumentWarnings.front()));
    result.audio = std::make_shared<juce::AudioBuffer<float>>(std::move(rendered.buffer));
    result.preparation.statusLine = "MIDI loop uses selected voice: " + voice.name + ". Insert on this track to keep that sound.";
    result.ok = true; return result;
}
/** Throws named failures before expensive work or delivery. */
void checkpoint(const std::function<bool()>& cancel) {
    if (cancel && cancel()) throw std::runtime_error("Loop preview cancelled.");
}
/** A slow preparation cannot publish after its wall-clock deadline. */
std::function<bool()> boundPreparation(const std::function<bool()>& cancel) {
    const auto deadline = juce::Time::getMillisecondCounterHiRes() + 60000.0;
    return [cancel, deadline] {
        if (juce::Time::getMillisecondCounterHiRes() > deadline)
            throw std::runtime_error("Loop preview preparation exceeded 60 seconds.");
        return cancel && cancel();
    };
}

/** Fixed-size reads bound cancellation latency while decoding. */
std::shared_ptr<juce::AudioBuffer<float>> decode(juce::AudioFormatReader& reader,
    const std::function<bool()>& cancel) {
    if (reader.lengthInSamples <= 0 || reader.lengthInSamples > 4000000 || reader.numChannels < 1
        || reader.numChannels > 2 || reader.sampleRate < 8000 || reader.sampleRate > 192000)
        throw std::runtime_error("Loop preview requires mono/stereo audio, 8-192 kHz, at most 4 million source frames.");
    auto audio = std::make_shared<juce::AudioBuffer<float>>(int(reader.numChannels), int(reader.lengthInSamples));
    for (int offset = 0; offset < audio->getNumSamples(); offset += 32768) {
        checkpoint(cancel); const int count = std::min(32768, audio->getNumSamples() - offset);
        if (!reader.read(audio.get(), offset, count, offset, true, true))
            throw std::runtime_error("Loop preview could not decode the complete phrase.");
    }
    return audio;
}
/** One whole-phrase reading; individual notes/hits are never normalized. */
std::pair<double, double> levels(const juce::AudioBuffer<float>& audio) {
    double energy = 0.0, peak = 0.0;
    for (int c = 0; c < audio.getNumChannels(); ++c) for (int i = 0; i < audio.getNumSamples(); ++i) {
        const double value = audio.getSample(c, i);
        if (!std::isfinite(value)) throw std::runtime_error("Loop preview contains non-finite audio.");
        energy += value * value; peak = std::max(peak, std::abs(value));
    }
    return {std::sqrt(energy / double(audio.getNumSamples() * audio.getNumChannels())), peak};
}
/** Offline sample-rate conversion: the audio callback receives ready data. */
std::shared_ptr<juce::AudioBuffer<float>> resample(std::shared_ptr<juce::AudioBuffer<float>> input,
    double fromRate, int toRate, const std::function<bool()>& cancel) {
    const double requested = std::ceil(input->getNumSamples() * double(toRate) / fromRate);
    if (requested <= 0 || requested > 32000000) throw std::runtime_error("Prepared loop preview exceeds its 32-million-frame limit.");
    if (std::abs(fromRate - toRate) < 0.1) return input;
    const int frames = int(requested);
    juce::MemoryAudioSource memory(*input, false, false);
    juce::ResamplingAudioSource converter(&memory, false, input->getNumChannels());
    converter.setResamplingRatio(fromRate / toRate); converter.prepareToPlay(4096, toRate);
    auto output = std::make_shared<juce::AudioBuffer<float>>(input->getNumChannels(), frames);
    for (int offset = 0; offset < frames; offset += 4096) {
        checkpoint(cancel);
        converter.getNextAudioBlock(juce::AudioSourceChannelInfo(output.get(), offset, std::min(4096, frames - offset)));
    }
    converter.releaseResources(); return output;
}
/** Ask the insertion decision itself whether matching still needs a choice.
 * A filename guess proposes Match; it must never grant import consent. */
std::pair<LoopPreparation, bool> resolvePreparation(const juce::File& file, const ProjectState& song, double beat) {
    const auto annotation = lookupPackAnnotation(file);
    const auto stem = file.getFileNameWithoutExtension().toStdString();
    auto preparation = prepareLoop(stem, {}, annotation, song, beat);
    double detected = 0; std::string question;
    const auto decision = ImportAudioFileCommand::getBpmDecision(preparation.targetBpm,
        stem, 0, "", detected, question, annotation.bpm);
    return {preparation, !preparation.freeTime && decision == LoopBpmDecision::question_pending};
}
/** Describe the exact complete plan and any unresolved insertion choice. */
std::string preparationStatus(const LoopPreparation& prep, double seconds, bool needsChoice) {
    auto text = "Prepared for " + juce::String(seconds, 3).toStdString()
        + " seconds across the song's tempo map; total transpose "
        + detail::signedSemitones(prep.semitones) + " st (including project transpose).";
    if (!prep.keyKnown) text += " Source key unknown; no key matching applied.";
    if (prep.sourceBpm <= 0 && !prep.freeTime) text += " Source tempo unknown; it will play at its own speed.";
    if (needsChoice) text += " Preview proposes Match my song. Choose Match when inserting to hear this result; Keep as recorded uses different timing.";
    return text;
}
/** Use the inserted region's beat span, segmented latency compensation and
 * project transpose. The preview owns the output, never the source file. */
std::shared_ptr<juce::AudioBuffer<float>> prepareAudio(std::shared_ptr<juce::AudioBuffer<float>> raw,
    double fileRate, int rate, const ProjectState& song, double beat, LoopPreparation& prep, bool needsChoice) {
    const double sourceBpm = prep.sourceBpm > 0 ? prep.sourceBpm : prep.targetBpm;
    // A recording has one source tempo; the song map determines its output time.
    const double seconds = raw->getNumSamples() / fileRate;
    const double beats = prep.freeTime ? song.tempoMap.secondsToBeats(song.tempoMap.beatsToSeconds(beat, song.bpm) + seconds, song.bpm) - beat
        : TempoMap{}.secondsToBeats(seconds, sourceBpm);
    auto plan = planRegionStretch(song.tempoMap, song.bpm, beat, beats, fileRate, raw->getNumSamples());
    if (prep.freeTime) { plan.segments = {{raw->getNumSamples(), raw->getNumSamples()}}; plan.ratio = 1; }
    if (plan.segments.empty() || plan.seconds * std::max(fileRate, double(rate)) > 32000000.0)
        throw std::runtime_error("Prepared loop preview exceeds its 32-million-frame limit or has an invalid tempo map.");
    const bool followPitch = !prep.fixedPitch && followsSelectedTrack(song);
    const int initial = followPitch ? song.transpositionMap.valueAtBeat(beat, song.projectTranspose) : 0;
    prep.ratio = plan.ratio; prep.semitones += initial;
    prep.stretching = plan.segments.size() > 1 || std::abs(plan.ratio - 1.0) >= 1e-4;
    prep.transposing = std::abs(prep.semitones) >= 1e-4;
    prep.tempoOutOfRange = false; // segmented insertion does not clamp the initial ratio
    SongPitchChanges changes;
    if (initial != 0) changes.emplace_back(0, initial);
    int previous = initial;
    for (const auto& event : song.transpositionMap.events) {
        if (followPitch && event.startBeat > beat && event.startBeat < beat + beats && event.semitones != previous) {
            changes.emplace_back(song.tempoMap.beatsToSecondsSpan(beat, event.startBeat, song.bpm), event.semitones);
            previous = event.semitones;
        }
    }
    prep.transposing = prep.transposing || !changes.empty();
    prep.statusLine = preparationStatus(prep, plan.seconds, needsChoice);
    if (prep.freeTime) prep.statusLine += " Free-time: recorded speed, no tempo fitting.";
    if (prep.fixedPitch) prep.statusLine += " Fixed pitch: ignores key and song transposition.";
    if (plan.isNative(prep.semitones) && changes.empty()) return raw;
    auto prepared = AudioStretcher::stretchAndTransposeBufferForRegionSegmented(*raw, fileRate, plan.segments, prep.semitones - initial);
    applySongPitchChanges(prepared, fileRate, changes);
    return prepared;
}
/** Both surfaces use the exact measured correction and preparation sentence. */
juce::var metadata(const LoopAuditionResult& result, std::pair<double, double> original, int rate, bool needsChoice) {
    const auto prepared = levels(*result.audio);
    const double target = original.first > 1e-8 ? -20.0 - 20.0 * std::log10(original.first) : 0.0;
    const double headroom = -6.0 - 20.0 * std::log10(std::max(prepared.second, 1e-8));
    const double trim = std::min(juce::jlimit(-6.0, 6.0, target), headroom);
    juce::DynamicObject::Ptr row = new juce::DynamicObject();
    row->setProperty("rms", original.first); row->setProperty("peak", original.second);
    row->setProperty("prepared_peak", prepared.second); row->setProperty("audition_trim_db", trim);
    row->setProperty("insertion_trim_db", 0.0); row->setProperty("sample_rate", rate);
    row->setProperty("frames", result.audio->getNumSamples());
    row->setProperty("ratio", result.preparation.ratio); row->setProperty("semitones", result.preparation.semitones);
    row->setProperty("insertion_loop_bpm_policy", result.preparation.freeTime ? "ignore" : "apply"); row->setProperty("tempo_confirmation_required", needsChoice);
    row->setProperty("source_bpm", result.preparation.sourceBpm);
    row->setProperty("status_line", juce::String(result.preparation.statusLine) + " Audition correction "
        + juce::String(trim, 1) + " dB (preview only; bypass/reset available).");
    return juce::var(row.get());
}
/** One captured snapshot, one job; no worker captures the preview owner. */
auto worker(juce::File file, ProjectState snapshot, double beat, int rate,
    std::shared_ptr<LoopAuditionResult> result) {
    return [file, snapshot, beat, rate, result](std::function<bool()> cancel,
        std::function<void(float)>, std::string& error, std::string& ref) {
        *result = renderLoopAudition(file, snapshot, beat, rate, cancel);
        if (!result->ok) { error = result->error; return false; }
        ref = juce::JSON::toString(result->metadata, true).toStdString(); return true;
    };
}
/** Delivery is on the message thread; stale Stop/New/Open requests cannot play. */
auto completion(std::shared_ptr<LoopAuditionResult> result, PreviewOwner::PreparedDelivery play,
    bool bypass, AuditionLoopCommand::Delivery delivery, std::shared_ptr<std::atomic<bool>> cancelled) {
    auto finish = [result, play, bypass, delivery, cancelled](const Job& job) {
        // Job history retains its closures. Transfer PCM to the consumer so the
        // finished job cannot keep it after Stop, cancellation or failed delivery.
        auto delivered = std::make_shared<LoopAuditionResult>(std::move(*result));
        if (cancelled && cancelled->load()) return;
        if (job.status == JobStatus::Done && play) {
            delivered->source = std::make_shared<VolumeAudioSource>(std::make_unique<SharedBufferSource>(delivered->audio, true));
            delivered->source->setGain(bypass ? 1.0f : juce::Decibels::decibelsToGain(float(delivered->metadata["audition_trim_db"])));
            if (!play(delivered->source, delivered->error)) delivered->ok = false;
        }
        if (delivery) delivery(job, delivered);
    };
    return [finish](const Job& job) {
        if (auto* manager = juce::MessageManager::getInstanceWithoutCreating(); manager && !manager->isThisTheMessageThread())
            juce::MessageManager::callAsync([finish, job] { finish(job); });
        else finish(job);
    };
}
}

LoopAuditionResult renderLoopAudition(const juce::File& file, const ProjectState& song, double beat,
    int rate, const std::function<bool()>& cancel) {
    LoopAuditionResult result;
    const auto boundedCancel = boundPreparation(cancel);
    try {
        if (rate < 8000 || rate > 192000 || !std::isfinite(beat) || beat < 0)
            throw std::runtime_error("Invalid loop preview rate or timeline beat.");
        if (file.hasFileExtension("mid;midi")) {
            result = renderMidiLoop(file, song, beat, rate, boundedCancel);
            result.metadata = metadata(result, levels(*result.audio), rate, false);
            return result;
        }
        checkpoint(boundedCancel); juce::AudioFormatManager formats; MusiqueBox::registerToccoFormats(formats);
        std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
        if (!reader) throw std::runtime_error(file.getFileName().toStdString() + " could not be opened for preview.");
        auto raw = decode(*reader, boundedCancel); const auto original = levels(*raw);
        const auto resolved = resolvePreparation(file, song, beat); result.preparation = resolved.first; checkpoint(boundedCancel);
        auto prepared = prepareAudio(raw, reader->sampleRate, rate, song, beat, result.preparation, resolved.second);
        if (!prepared) throw std::runtime_error("Loop tempo/key preparation failed.");
        result.audio = resample(prepared, reader->sampleRate, rate, boundedCancel); checkpoint(boundedCancel);
        result.metadata = metadata(result, original, rate, resolved.second);
        result.metadata.getDynamicObject()->setProperty("at_beat", beat); result.ok = true;
    } catch (const std::exception& error) { result.error = error.what(); }
    return result;
}

bool AuditionLoopCommand::execute(ProjectState& song) {
    if (mOwner && mOwner->outputRate() <= 0) { mErrorMsg = "No audio output is open for loop preview."; return false; }
    ProjectState snapshot; snapshot.bpm = song.bpm; snapshot.tempoMap = song.tempoMap;
    snapshot.keyRoot = song.keyRoot; snapshot.keyScale = song.keyScale; snapshot.projectTranspose = song.projectTranspose;
    snapshot.transpositionMap = song.transpositionMap;
    if (!followsSelectedTrack(song)) { snapshot.projectTranspose = 0; snapshot.transpositionMap.events.clear(); }
    if (mFile.hasFileExtension("mid;midi")) snapshot = song;
    auto play = mOwner ? mOwner->prepareDelivery(mKind, mFile.getFileName().toStdString(), mStopped) : PreviewOwner::PreparedDelivery{};
    auto result = std::make_shared<LoopAuditionResult>();
    mJob = JobQueue::getSharedJobQueue().enqueue("audition_loop", "Preview " + mFile.getFileName().toStdString(), 5,
        worker(mFile, snapshot, mBeat, mRate, result), completion(result, play, mBypass, mDelivery, mCancelled));
    if (mJob.empty()) { mErrorMsg = "Loop preview could not be queued."; return false; }
    return true;
}
}
