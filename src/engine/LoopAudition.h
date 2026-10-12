/** F52 loop audition: bounded decoding/stretching/resampling on JobQueue.
 * GUI and agent share the same preparation resolver, source and preview owner.
 * The worker owns a small tempo/key snapshot; it never reads the live song.
 */
#pragma once
#include <engine/InstrumentAudition.h>
#include <engine/PreviewSources.h>
#include <state/LoopPreparation.h>

namespace MusiqueBox {
struct LoopAuditionResult {
    bool ok{false}; std::string error;
    LoopPreparation preparation;
    juce::var metadata;
    std::shared_ptr<juce::AudioBuffer<float>> audio;
    std::shared_ptr<VolumeAudioSource> source;
};
/** Worker only. Decode one whole phrase (<=4 million source frames), measure
 * its RMS/peak, apply shared tempo/key preparation, then convert device rate. */
LoopAuditionResult renderLoopAudition(const juce::File&, const ProjectState&, double beat,
    int outputRate, const std::function<bool()>& cancelled = {});
/** Queues preparation without editing the song or its Undo history. */
class AuditionLoopCommand : public DescriptiveCommand {
public:
    using Delivery = std::function<void(const Job&, std::shared_ptr<const LoopAuditionResult>)>;
    AuditionLoopCommand(juce::File file, double beat, int rate, bool bypass, PreviewOwner* owner = nullptr,
        Delivery delivery = {}, PreviewKind kind = PreviewKind::Loop, PreviewOwner::Stopped stopped = {},
        std::shared_ptr<std::atomic<bool>> cancelled = {})
        : mFile(file), mBeat(beat), mRate(rate), mBypass(bypass), mOwner(owner),
          mDelivery(std::move(delivery)), mKind(kind), mStopped(std::move(stopped)), mCancelled(std::move(cancelled)) {}
    bool execute(ProjectState&) override;
    bool undo(ProjectState&) override { return true; }
    std::string getName() const override { return "Audition Loop"; }
    std::string getCreatedId() const override { return mJob; }
    std::string getResultMessage() const override { return "Preparing loop preview (" + mJob + ")."; }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return false; }
private:
    juce::File mFile; double mBeat; int mRate; bool mBypass; PreviewOwner* mOwner;
    Delivery mDelivery; PreviewKind mKind; PreviewOwner::Stopped mStopped; std::string mJob;
    std::shared_ptr<std::atomic<bool>> mCancelled;
};
}
