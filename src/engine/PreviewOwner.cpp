/**
 * PreviewOwner.cpp -- the message-thread half of the one preview output.
 * See PreviewOwner.h for why there is exactly one, and for who calls what.
 *
 * Every method here runs on the message thread. The audio thread never enters
 * this file: it runs PreviewOwner::fill (in the header), which only reads the two
 * atomics mLive and mBusy that this file sets.
 */
#include <engine/PreviewOwner.h>

namespace MusiqueBox {

PreviewOwner::PreviewOwner() : mOutput(*this) {}

PreviewOwner::~PreviewOwner() {
    mPreparation.reset();
    cancelPendingUpdate();
    attachDevice(nullptr);
}

void PreviewOwner::attachDevice(juce::AudioDeviceManager* device) {
    stopAll();
    mDevice = device;
}

int PreviewOwner::outputRate() {
    if (auto* device = mDevice ? mDevice->getCurrentAudioDevice() : nullptr)
        prepare(device->getCurrentSampleRate(), device->getCurrentBufferSizeSamples());
    return static_cast<int>(mRate);
}

std::string PreviewOwner::refusalFor(PreviewKind kind, const std::shared_ptr<juce::AudioSource>& source) {
    if (mStopping) return "Another audition is still stopping.";
    if (outputRate() <= 0) return "No audio output is open, so it cannot be played.";
    if (!source) return "There is nothing to play.";
    // The gate goes last: it may STOP THE SONG, and nothing should be stopped for a claim that was
    // going to be refused anyway.
    return mGate ? mGate(kind) : std::string();
}

PreviewToken PreviewOwner::claim(PreviewKind kind, const std::string& label,
                                 std::shared_ptr<juce::AudioSource> source, Stopped onStopped,
                                 std::string* why) {
    if (const auto refusal = refusalFor(kind, source); !refusal.empty()) {
        if (why) *why = refusal;
        return {};
    }
    if (mPreparation) ++*mPreparation;
    // Prepared BEFORE it is visible to the audio thread, so its first block is a real one.
    source->prepareToPlay(mBlock, mRate);
    retireCurrent(true);
    mSource = std::move(source);
    mPositionable = dynamic_cast<juce::PositionableAudioSource*>(mSource.get());
    mKind = kind;
    mLabel = label;
    mStopped = std::move(onStopped);
    mToken = ++mLastId;
    mLive.store(mSource.get());
    registerOutput();
    return {mToken};
}

void PreviewOwner::release(PreviewToken token) {
    if (!token.valid() || token.id != mToken) return;   // stale or repeated: not this audition's to end
    retireCurrent(false);
    unregisterOutput();
}

void PreviewOwner::stopAll() {
    if (mPreparation) ++*mPreparation;
    retireCurrent(true);
    unregisterOutput();
}

void PreviewOwner::sweepFinished() {
    if (mToken == 0 || mPositionable == nullptr || mPositionable->isLooping()) return;
    const auto total = mPositionable->getTotalLength();
    if (total > 0 && mPositionable->getNextReadPosition() >= total) stopAll();
}

void PreviewOwner::retireCurrent(bool notify) {
    if (mToken == 0) return;
    mLive.store(nullptr);                       // the audio thread sees silence from its next block
    auto source = std::move(mSource);
    mPositionable = nullptr;
    waitForBlockToFinish(source);
    auto stopped = std::move(mStopped);
    mToken = 0;
    mKind = PreviewKind::None;
    mLabel.clear();
    mStopped = {};
    if (notify && stopped) {
        mStopping = true;                       // state() says "stopping" while its owner is told
        stopped();
        mStopping = false;
    }
}

void PreviewOwner::waitForBlockToFinish(std::shared_ptr<juce::AudioSource>& source) {
    for (int i = 0; i < 500 && mBusy.load(); ++i) juce::Thread::sleep(1);
    if (mBusy.load()) {                         // a stalled device: never free a source it may still hold
        mParked.push_back(std::move(source));
        return;
    }
    source->releaseResources();
    source.reset();
}

void PreviewOwner::registerOutput() {
    if (!mDevice || mRegistered) return;
    mDevice->addAudioCallback(&mOutput);
    mRegistered = true;
}

void PreviewOwner::unregisterOutput() {
    if (mToken != 0 || !mRegistered) return;
    mRemoving = true;                           // our own removal is not a "device stopped" event
    if (mDevice) mDevice->removeAudioCallback(&mOutput);
    mRemoving = false;
    mRegistered = false;
}

PreviewOwner::PreparedDelivery PreviewOwner::prepareDelivery(PreviewKind kind, const std::string& label, Stopped stopped) {
    stopAll();
    const auto revision = *mPreparation;
    std::weak_ptr<uint64_t> alive = mPreparation;
    return [alive, revision, owner = this, kind, label, stopped](std::shared_ptr<juce::AudioSource> source, std::string& why) {
        auto current = alive.lock();
        if (!current || *current != revision) {
            why = "Preview cancelled or replaced while preparing."; return false;
        }
        return owner->claim(kind, label, std::move(source), stopped, &why).valid();
    };
}

} // namespace MusiqueBox
