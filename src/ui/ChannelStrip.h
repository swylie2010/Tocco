/**
 * ChannelStrip.h — one channel strip in the All Tracks console (Mixer second
 * pass). Self-contained (rule G1): the fader, pan, and M/S buttons are real
 * juce children that fire their own callbacks; the strip never does coordinate
 * hit-testing. Knows nothing about commands (S3) — it reads a Track snapshot
 * via setTrack() and reports user intent through callbacks. ConsoleView owns a
 * row of these; MainComponent wires the callbacks to existing commands.
 */
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <state/StateModels.h>
#include <functional>
#include <string>

namespace MusiqueBox {

class ChannelStrip : public juce::Component {
public:
    ChannelStrip();

    /** Copies display fields off the snapshot (id/name/colorHex/volumeDb/pan/
        muted/soloed). Does NOT hold a Track reference. */
    void setTrack(const Track& t, const std::string& instrumentName = "");
    void setPluginFailed(bool failed);
    const std::string& trackId() const { return mTrackId; }

    std::function<void(float)> onVolumeChanged; // dB
    std::function<void(float)> onVolumeDragStarted;
    std::function<void(float)> onVolumeDragEnded;
    std::function<void(float)> onPanChanged;    // -1..1
    std::function<void(float)> onPanDragStarted;
    std::function<void(float)> onPanDragEnded;
    std::function<void()> onMuteToggled;
    std::function<void()> onSoloToggled;
    std::function<void()> onSelect;
    std::function<void()> onInstrumentClick;

    juce::Slider& faderForTest() { return mFader; }
    juce::Slider& panForTest()   { return mPan; }
    juce::TextButton& muteForTest() { return mMute; }
    juce::TextButton& soloForTest() { return mSolo; }
    juce::TextButton& instrumentChipForTest() { return mInstrumentChip; }
    juce::String nameForTest() const { return mName; }

    void paint(juce::Graphics&) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent&) override;

private:
    juce::Colour stripeColour() const;

    std::string mTrackId;
    juce::String mName{"Track"};
    TrackType mType{TrackType::Midi};
    std::string mColorHex;
    bool mMuted{false};
    bool mSoloed{false};
    bool mPluginFailed{false};

    juce::Slider mFader;           // vertical volume, -60..+6 dB
    juce::Slider mPan;             // horizontal, -1..1
    juce::TextButton mMute{"M"};
    juce::TextButton mSolo{"S"};
    juce::TextButton mInstrumentChip;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ChannelStrip)
};

} // namespace MusiqueBox
