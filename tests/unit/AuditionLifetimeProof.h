/** F52 review regression: retained job history must not own finished PCM.
 * Runs published audition commands with bounded message delivery, observing
 * actual shared-buffer destruction rather than a process-RSS threshold. */
#pragma once
#include <engine/JobQueue.h>
#include <engine/PreviewOwner.h>
#include "MessageDispatchProof.h"

template<class Result> struct AuditionLifetimeProbe {
    std::shared_ptr<const Result> delivered;
    std::weak_ptr<juce::AudioBuffer<float>> audio;
};

/** Keep the caller's receipt explicitly, independent of the job's lifetime. */
template<class Result> auto keepAuditionReceipt(std::shared_ptr<AuditionLifetimeProbe<Result>> probe) {
    return [probe](const MusiqueBox::Job&, std::shared_ptr<const Result> result) {
        probe->audio = result->audio; probe->delivered = std::move(result);
    };
}

/** The consumer may retain PCM; after it and the output stop, history may not. */
template<class Result> void requireAuditionReleased(const std::string& id, MusiqueBox::PreviewOwner& owner,
    const std::shared_ptr<AuditionLifetimeProbe<Result>>& probe, bool stoppedBeforeDelivery) {
    const double deadline = juce::Time::getMillisecondCounterHiRes() + 5000.0;
    while (!probe->delivered && juce::Time::getMillisecondCounterHiRes() < deadline) pumpProofMessages(10);
    REQUIRE(probe->delivered != nullptr);
    REQUIRE(probe->delivered->audio != nullptr);
    CHECK(probe->delivered->ok == !stoppedBeforeDelivery);
    CHECK_FALSE(probe->audio.expired());
    probe->delivered.reset();
    if (!stoppedBeforeDelivery) CHECK_FALSE(probe->audio.expired()); // live output owns it
    owner.stopAll(); pumpProofMessages(10);
    CHECK(probe->audio.expired());
    MusiqueBox::Job retained;
    REQUIRE(MusiqueBox::JobQueue::getSharedJobQueue().getJob(id, retained));
    CHECK(retained.status == MusiqueBox::JobStatus::Done);
    CHECK_FALSE(retained.resultRef.empty()); // history and measurements survive
}
