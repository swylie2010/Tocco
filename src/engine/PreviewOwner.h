/**
 * PreviewOwner.h -- R30 stage 2 (A30-04): ONE audible preview, owned in one place.
 * =============================================================================
 * WHY THIS EXISTS. Loops, Versions and Collaboration each used to open their own
 * audio callback on the device. Nothing could know two sounds were playing, so
 * Stop, Play and Record each had to reach into whichever panel might be making
 * noise (F51 patched three call sites and Sowily still found the fourth). The
 * cause was the shape, not the call sites.
 *
 * THE SHAPE. There is exactly ONE preview output callback, owned here. An
 * audition is a juce::AudioSource handed to claim(); claiming replaces whatever
 * was playing. "Two auditions at once" cannot happen, because there is only one
 * place for a source to sit -- that is a property of the structure, not a rule
 * anyone has to remember.
 *
 * WHO CALLS WHAT
 *   claim()    a panel starts an audition. The previous one is stopped first,
 *              exactly once, and its Stopped callback fires so its panel can
 *              clear its "playing" light.
 *   release()  the claimant ends ITS OWN audition (it finished, or the pane
 *              closed). A receipt from a replaced audition does nothing, so a
 *              late release can never silence the sound that replaced it.
 *   stopAll()  Play, Stop, Space, Record, New/Open, comparison start. Silence at
 *              the very next block.
 *   output()   the device-output seam. The device calls it; a test calls the
 *              same door and hears what the device would have been handed.
 *   sweepFinished()  an audition that played to its end is taken off the output
 *              (a timer calls it), so a finished sound never lingers as "playing".
 *   setBeforeClaim() the engine's gate: a version or comparison audition stops the
 *              song first, and is refused while a take is being recorded.
 *
 * THREADS. claim/release/stopAll/state/attachDevice: message thread only (MCP
 * tool calls are marshalled there). The audio callback touches two atomics and
 * the source -- no lock, no allocation, no I/O (CONVENTIONS rule 1). A source is
 * only freed after the audio thread has said it is out of the block.
 * =============================================================================
 */
#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_events/juce_events.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace MusiqueBox {

enum class PreviewKind { None, Loop, Voice, Version, Comparison, Instrument, Take };

/** The word an agent and the status line use for a kind. */
inline const char* previewKindName(PreviewKind kind) {
    switch (kind) {
        case PreviewKind::Take:       return "take";
        case PreviewKind::Instrument: return "instrument";
        case PreviewKind::Loop:       return "loop";
        case PreviewKind::Voice:      return "voice";
        case PreviewKind::Version:    return "version";
        case PreviewKind::Comparison: return "comparison";
        default:                      return "none";
    }
}

/** A receipt for one audition. Only the holder of the CURRENT receipt can end it. */
struct PreviewToken {
    std::uint64_t id{0};
    bool valid() const { return id != 0; }
};

/** What is playing right now, for the GUI and for an agent. */
struct PreviewState {
    PreviewKind kind{PreviewKind::None};
    std::string label;
    std::uint64_t token{0};
    bool stopping{false};   // true only while the outgoing audition's Stopped callback runs
};

class PreviewOwner : private juce::AsyncUpdater {
public:
    using Stopped = std::function<void()>;
    /** Returns a sentence to refuse the audition, or "" to let it start. Runs before anything is changed. */
    using Gate = std::function<std::string(PreviewKind)>;

    PreviewOwner();
    ~PreviewOwner() override;

    /** Where the one output callback is registered. nullptr detaches (stopping any audition first). */
    void attachDevice(juce::AudioDeviceManager* device);

    /** Records the output format. The device calls this on start; a test calls it to open a "speaker". */
    void prepare(double rate, int block) { mRate = rate; mBlock = block; }

    /** The output's sample rate in Hz, refreshed from the open device; 0 when no output is open. */
    int outputRate();

    /** The engine's gate (see Gate). Message thread; set once at construction. */
    void setBeforeClaim(Gate gate) { mGate = std::move(gate); }

    /**
     * Starts an audition, replacing any other. Returns a receipt, or an invalid one with a
     * sentence in *why when it cannot play (no output open, nothing to play, gate refused).
     */
    PreviewToken claim(PreviewKind kind, const std::string& label,
                       std::shared_ptr<juce::AudioSource> source, Stopped onStopped = {},
                       std::string* why = nullptr);

    /** The claimant ends its own audition. A stale or repeated receipt is ignored. */
    void release(PreviewToken token);

    /** Ends whatever is playing (Stop, Play, Record, New/Open...). Silence from the next block. */
    void stopAll();

    /** Ends an audition whose source has played to its end (looping ones never finish). */
    void sweepFinished();

    /** Begin async preparation. Stop/Play/New/Open/another claim invalidates its
        delivery; a worker that finishes late cannot resurrect an audition. */
    using PreparedDelivery = std::function<bool(std::shared_ptr<juce::AudioSource>, std::string&)>;
    PreparedDelivery prepareDelivery(PreviewKind kind, const std::string& label, Stopped stopped = {});

    PreviewState state() const { return {mKind, mLabel, mToken, mStopping}; }

    /** The device-output seam -- the one callback the device (or a test) drives. */
    juce::AudioIODeviceCallback& output() { return mOutput; }

private:
    /** The single callback. Forwards to the owner; never allocates or locks. */
    struct Output : juce::AudioIODeviceCallback {
        explicit Output(PreviewOwner& o) : owner(o) {}
        void audioDeviceAboutToStart(juce::AudioIODevice* d) override {
            if (d) owner.prepare(d->getCurrentSampleRate(), d->getCurrentBufferSizeSamples());
        }
        void audioDeviceStopped() override { owner.deviceStopped(); }
        void audioDeviceIOCallbackWithContext(const float* const*, int, float* const* out, int outs,
                                              int n, const juce::AudioIODeviceCallbackContext&) override {
            owner.fill(out, outs, n);
        }
        PreviewOwner& owner;
    };

    /** Audio thread. Two atomics and the source; the source is never freed while mBusy is set. */
    void fill(float* const* out, int outs, int n) {
        for (int c = 0; c < outs; ++c) juce::FloatVectorOperations::clear(out[c], n);
        mBusy.store(true);
        if (auto* source = mLive.load()) {
            juce::AudioBuffer<float> view(out, outs, n);
            source->getNextAudioBlock(juce::AudioSourceChannelInfo(&view, 0, n));
        }
        mBusy.store(false);
    }

    std::string refusalFor(PreviewKind kind, const std::shared_ptr<juce::AudioSource>& source);
    void retireCurrent(bool notify);
    void waitForBlockToFinish(std::shared_ptr<juce::AudioSource>& source);
    void registerOutput();
    void unregisterOutput();

    /** Device closed or changed under us: any thread may say so; the message thread ends the audition. */
    void deviceStopped() { if (!mRemoving) triggerAsyncUpdate(); }
    void handleAsyncUpdate() override { stopAll(); }

    std::shared_ptr<uint64_t> mPreparation = std::make_shared<uint64_t>(0);
    Output mOutput;
    juce::AudioDeviceManager* mDevice{nullptr};
    double mRate{0.0};
    int mBlock{512};
    bool mRegistered{false};
    bool mRemoving{false};
    bool mStopping{false};
    PreviewKind mKind{PreviewKind::None};
    std::string mLabel;
    Stopped mStopped;
    Gate mGate;
    juce::PositionableAudioSource* mPositionable{nullptr};   // non-null when the source can say it has ended
    std::uint64_t mToken{0};
    std::uint64_t mLastId{0};
    std::shared_ptr<juce::AudioSource> mSource;
    std::vector<std::shared_ptr<juce::AudioSource>> mParked;
    std::atomic<juce::AudioSource*> mLive{nullptr};
    std::atomic<bool> mBusy{false};
};

} // namespace MusiqueBox
