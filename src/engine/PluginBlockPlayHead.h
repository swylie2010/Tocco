/** Block-local transport for hosted processors. JUCE permits position queries
 * only during processBlock; the binding restores the prior pointer on exceptions.
 * All storage is on the audio stack: no locks, allocation, or UI state reads. */
#pragma once
#include <juce_audio_processors/juce_audio_processors.h>

namespace MusiqueBox {
class PluginBlockPlayHead final : public juce::AudioPlayHead {
public:
    PluginBlockPlayHead(juce::AudioProcessor& processor, double beat, double bpm,
                       bool playing, bool recording)
        : owner(processor), previous(processor.getPlayHead()) {
        position.setPpqPosition(beat); position.setBpm(bpm);
        position.setIsPlaying(playing); position.setIsRecording(recording);
        owner.setPlayHead(this);
    }
    ~PluginBlockPlayHead() override { owner.setPlayHead(previous); }
    juce::Optional<PositionInfo> getPosition() const override { return position; }
private:
    juce::AudioProcessor& owner;
    juce::AudioPlayHead* previous;
    PositionInfo position;
};
}
