/** F58: bounded take audition through the existing renderer and PreviewOwner.
 * Queues an immutable isolated song. Stop, New/Open and take changes invalidate
 * prepared delivery. No audition changes the active take or writes a recording.
 */
#pragma once
#include <state/CommandVocabulary.h>
#include <engine/PreviewSources.h>

namespace MusiqueBox {

/** Preview the current listening window, rather than expanding a trimmed root take. */
inline bool selectTakeForAudition(ProjectState& copy, Region& region, const std::string& takeId, std::string& error) {
    const double listeningLength = region.lengthBeats;
    SelectTakeCommand select(region.id, takeId, true);
    if (!select.execute(copy)) { error = select.getErrorMessage(); return false; }
    region.lengthBeats = std::min(listeningLength, region.lengthBeats);
    const auto* take = takeById(region, takeId);
    const double start = region.clipStartBeat - (region.type == RegionType::Audio ? take->sourceOffsetBeat : 0);
    applyTakeWindow(region, *take, start);
    return true;
}

/** Prepare a selected take on a copy, keeping the live song and Undo untouched. */
inline bool prepareTakeAudition(ProjectState& copy, const std::string& regionId,
                               const std::string& takeId, OfflineRenderParams& params, std::string& error) {
    auto [track, region] = findRegion(copy, regionId);
    if (!track || !region) { error = "Unknown audition region '" + regionId + "'."; return false; }
    if (!selectTakeForAudition(copy, *region, takeId, error)) return false;
    params.startBeat = region->startBeat;
    params.endBeat = region->startBeat + region->lengthBeats;
    params.targetTrackOrBusId = track->id;
    params.includeMasterChain = false;
    params.renderTargetPreFader = true;
    TimeConverter converter(44100, copy.bpm);
    converter.setTempoMap(copy.tempoMap);
    if (converter.beatsToSeconds(params.endBeat) - converter.beatsToSeconds(params.startBeat) > 120) {
        error = "Take audition is limited to two minutes; trim a listening region first."; return false;
    }
    Track chosen = *track;
    chosen.regions = {*region};
    copy.tracks = {std::move(chosen)};
    return true;
}

/** Preview command intentionally executes directly, outside musical history. */
class AuditionTakeCommand : public DescriptiveCommand {
public:
    AuditionTakeCommand(std::string region, std::string take, PreviewOwner* owner = nullptr)
        : mRegion(std::move(region)), mTake(std::move(take)), mOwner(owner) {}
    bool execute(ProjectState& project) override {
        auto copy = std::make_shared<ProjectState>(project);
        OfflineRenderParams params;
        params.sampleRate = mOwner ? static_cast<int>(mOwner->outputRate()) : 44100;
        if (params.sampleRate < 8000) { mErrorMsg = "No audio output is open for take audition."; return false; }
        if (!prepareTakeAudition(*copy, mRegion, mTake, params, mErrorMsg)) return false;
        auto outcome = std::make_shared<OfflineRenderResult>();
        auto play = mOwner ? mOwner->prepareDelivery(PreviewKind::Take, mTake) : PreviewOwner::PreparedDelivery{};
        mJob = JobQueue::getSharedJobQueue().enqueue("audition_take", "Hear " + mTake, 5,
            work(copy, params, outcome), completion(outcome, play));
        if (mJob.empty()) { mErrorMsg = "Take audition queue is full."; return false; }
        return true;
    }
    bool undo(ProjectState&) override { return true; }
    std::string getName() const override { return "Audition Take"; }
    std::string getCreatedId() const override { return mJob; }
    std::string getResultMessage() const override { return "Preparing take audition (" + mJob + ")."; }
    bool affectsTracks() const override { return false; }
    bool affectsMidiNotes() const override { return false; }
private:
    /** Worker has its own wall-clock deadline, independent of progress messages. */
    static std::function<bool(std::function<bool()>, std::function<void(float)>, std::string&, std::string&)> work(std::shared_ptr<const ProjectState> song, OfflineRenderParams params,
                     std::shared_ptr<OfflineRenderResult> outcome) {
        return [song, params, outcome](std::function<bool()> cancelled, std::function<void(float)> progress,
                                       std::string& error, std::string& result) mutable {
            const double deadline = juce::Time::getMillisecondCounterHiRes() + 60000;
            params.isCancelled = [cancelled, deadline] { return cancelled() || juce::Time::getMillisecondCounterHiRes() >= deadline; };
            params.onProgress = std::move(progress);
            *outcome = OfflineRenderService::renderToBuffer(*song, params);
            if (!outcome->success) { error = "Take audition: " + outcome->errorMessage; return false; }
            juce::DynamicObject::Ptr data = new juce::DynamicObject();
            data->setProperty("frames", outcome->numSamples);
            data->setProperty("sample_rate", outcome->sampleRate);
            data->setProperty("start_beat", params.startBeat);
            data->setProperty("end_beat", params.endBeat);
            data->setProperty("peak", outcome->peakMagnitude);
            result = juce::JSON::toString(juce::var(data.get())).toStdString();
            return true;
        };
    }
    /** Move PCM out of job history; late playback uses PreviewOwner's weak receipt. */
    static std::function<void(const Job&)> completion(std::shared_ptr<OfflineRenderResult> outcome, PreviewOwner::PreparedDelivery play) {
        return [outcome, play](const Job& job) {
            if (job.status != JobStatus::Done) return;
            auto pcm = std::make_shared<juce::AudioBuffer<float>>(std::move(outcome->buffer));
            auto finish = [pcm, play] {
                if (!play) return;
                std::string why;
                play(std::make_shared<SharedBufferSource>(pcm), why);
            };
            if (auto* manager = juce::MessageManager::getInstanceWithoutCreating(); manager && !manager->isThisTheMessageThread())
                juce::MessageManager::callAsync(finish);
            else finish();
        };
    }
    std::string mRegion, mTake, mJob;
    PreviewOwner* mOwner;
};
} // namespace MusiqueBox
