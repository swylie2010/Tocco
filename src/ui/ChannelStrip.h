/**
 * ChannelStrip.h — one channel strip in the All Tracks console (Mixer second
 * pass). Self-contained (rule G1): the fader, pan, and M/S buttons are real
 * juce children that fire their own callbacks; the strip never does coordinate
 * hit-testing. Knows nothing about commands (S3) — it reads a Track snapshot
 * via setTrack() and reports user intent through callbacks. ConsoleView owns a
 * row of these; MainComponent wires the callbacks to existing commands.
 */
#pragma once
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <state/StateModels.h>
#include <functional>
#include <string>

namespace MusiqueBox {

enum class StripWidthMode {
    Narrow = 48,
    Standard = 80,
    Wide = 120
};

class ChannelStrip : public juce::Component, public juce::TooltipClient {
public:
    /** F68: hovering the meter says what it measures; elsewhere nothing (the child controls have their own). */
    juce::String getTooltip() override;
    ChannelStrip();

    void setTrack(const Track& t, const std::string& instrumentName = "");
    void setPluginFailed(bool failed);
    void setStripWidthMode(StripWidthMode mode);
    StripWidthMode stripWidthMode() const { return mWidthMode; }
    const std::string& trackId() const { return mTrackId; }
    void setAvailableBuses(const std::vector<std::pair<std::string, std::string>>& buses);
    void setVolumeQuietly(float db);
    void setPanQuietly(float pan);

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
    std::function<void(const std::string&)> onNameRenamed;
    std::function<void(const std::string&)> onOutputChanged;             // targetTrackId ("" for Master)
    std::function<void(const std::string&, float)> onSendLevelChanged;   // (targetBusId, dB)
    std::function<void(const std::string&, float)> onSendLevelDragStarted;
    std::function<void(const std::string&, float)> onSendLevelDragEnded;
    std::function<void(TrackAutomationMode)> onAutomationModeChanged;
    std::function<void(const std::string& presetNameOrPath)> onApplyChannelStripPreset;

    static constexpr float kMeterDecayRate = 0.85f;
    static constexpr int kPeakHoldTimeMs = 1500;

    void updateMeter(float rawPeak, int64_t nowMs);
    void clearClip();
    void setAutomationModeQuietly(TrackAutomationMode mode, bool isRecording = false);
    float levelDbForTest() const { return mCurrentLevelDb; }
    float peakHoldDbForTest() const { return mPeakHoldDb; }
    bool isClipLatchedForTest() const { return mClipLatched; }

    juce::Slider& faderForTest() { return mFader; }
    juce::Slider& panForTest()   { return mPan; }
    juce::TextButton& muteForTest() { return mMute; }
    juce::TextButton& soloForTest() { return mSolo; }
    juce::TextButton& automationModeBtnForTest() { return mAutomationModeBtn; }
    juce::TextButton& instrumentChipForTest() { return mInstrumentChip; }
    juce::ComboBox& outputSelectorForTest() { return mOutputSelector; }
    juce::Slider& sendRotaryForTest() { return mSendRotary; }
    juce::String nameForTest() const { return mName; }

    void paint(juce::Graphics&) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent&) override;

private:
    juce::Colour stripeColour() const;
    void startInlineRenaming();
    void commitInlineRenaming();
    void updateOutputSelectorItems();
    void updateSendTargetItems();

    std::string mTrackId;
    juce::String mName{"Track"};
    TrackType mType{TrackType::Midi};
    std::string mColorHex;
    bool mMuted{false};
    bool mSoloed{false};
    bool mPluginFailed{false};
    StripWidthMode mWidthMode{StripWidthMode::Standard};
    std::vector<std::pair<std::string, std::string>> mAvailableBuses;
    std::string mOutputTrackId;
    std::string mActiveSendBusId;
    std::string mActiveChannelStripPreset;

    float mCurrentLevelDb{-100.0f};
    float mPeakHoldDb{-100.0f};
    int64_t mPeakHoldTimeMs{0};
    bool mClipLatched{false};
    juce::Rectangle<int> mMeterArea;

    juce::Slider mFader;           // vertical volume, -60..+6 dB
    juce::Slider mPan;             // horizontal, -1..1
    juce::TextButton mMute{"M"};
    juce::TextButton mSolo{"S"};
    juce::TextButton mAutomationModeBtn{"Read"};
    TrackAutomationMode mAutomationMode{TrackAutomationMode::Read};
    bool mIsRecordingGesture{false};
    juce::TextButton mInstrumentChip;
    juce::ComboBox mOutputSelector;
    juce::Slider mSendRotary;
    juce::ComboBox mSendTargetSelector;
    std::unique_ptr<juce::TextEditor> mNameEditor;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ChannelStrip)
};

} // namespace MusiqueBox
