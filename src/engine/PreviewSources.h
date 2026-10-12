/**
 * PreviewSources.h -- sources a panel can hand to PreviewOwner::claim().
 *
 * SharedBufferSource plays a rendered buffer once, from its start. It KEEPS the
 * buffer alive itself (a shared_ptr), because the owner may free the source at a
 * moment the panel that rendered it knows nothing about. Being a
 * PositionableAudioSource is what lets PreviewOwner::sweepFinished() notice the
 * audition has played to its end and take it off the output.
 */
#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <memory>
#include <atomic>

namespace MusiqueBox {

/** One atomic preview gain; prepared child ownership never changes on the audio thread. */
class VolumeAudioSource : public juce::AudioSource {
public:
    explicit VolumeAudioSource(std::unique_ptr<juce::AudioSource> inputSource)
        : source(std::move(inputSource)) {}

    void prepareToPlay(int samplesPerBlockExpected, double sampleRate) override {
        if (source) source->prepareToPlay(samplesPerBlockExpected, sampleRate);
    }

    void releaseResources() override {
        if (source) source->releaseResources();
    }

    void getNextAudioBlock(const juce::AudioSourceChannelInfo& bufferToFill) override {
        if (source) {
            source->getNextAudioBlock(bufferToFill);
            bufferToFill.buffer->applyGain(bufferToFill.startSample, bufferToFill.numSamples, gain.load());
        }
    }

    void setGain(float newGain) {
        gain.store(newGain);
    }

private:
    std::unique_ptr<juce::AudioSource> source;
    std::atomic<float> gain{1.0f};
};

class SharedBufferSource : public juce::PositionableAudioSource {
public:
    explicit SharedBufferSource(std::shared_ptr<juce::AudioBuffer<float>> buffer, bool looping = false)
        : mBuffer(std::move(buffer)), mInner(*mBuffer, false, looping) {}

    void prepareToPlay(int block, double rate) override { mInner.prepareToPlay(block, rate); }
    void releaseResources() override { mInner.releaseResources(); }
    void getNextAudioBlock(const juce::AudioSourceChannelInfo& info) override { mInner.getNextAudioBlock(info); }
    void setNextReadPosition(juce::int64 newPosition) override { mInner.setNextReadPosition(newPosition); }
    juce::int64 getNextReadPosition() const override { return mInner.getNextReadPosition(); }
    juce::int64 getTotalLength() const override { return mInner.getTotalLength(); }
    bool isLooping() const override { return mInner.isLooping(); }
    void setLooping(bool looping) override { mInner.setLooping(looping); }

private:
    std::shared_ptr<juce::AudioBuffer<float>> mBuffer;   // declared first: mInner points into it
    juce::MemoryAudioSource mInner;
};

} // namespace MusiqueBox
