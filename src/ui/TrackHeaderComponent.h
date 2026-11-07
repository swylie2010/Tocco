/**
 * TrackHeaderComponent.h -- one track's header tile (M2.5 Task 2).
 *
 * Before this, the left-column track header was painted pixels inside
 * MainComponent, hit-tested by x-coordinate math -- the main source of
 * "interrupting errors" (a click landing on the wrong control). This tile
 * OWNS its hit-testing instead: mute/solo/arm are real juce::TextButtons
 * and the fader a real juce::Slider, each firing its own callback when
 * clicked/dragged. The parent (Task 3) only wires the std::function
 * callbacks -- it never inspects a click coordinate again (skin rule G1).
 *
 * This component is deliberately standalone: it knows nothing about
 * MainComponent, AudioEngine, or UndoStack (S3 -- UI layer only). It reads
 * display fields off a Track snapshot via setTrack() and reports user
 * intent back through callbacks; the parent decides what those intents mean
 * (issue a command, update selection, etc).
 */
#pragma once
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <state/StateModels.h>
#include <ui/Finish.h>
#include <functional>
#include <string>

namespace MusiqueBox {

class TrackHeaderComponent : public juce::Component,
                             public juce::SettableTooltipClient,   // N39: the full name on rollover
                             private juce::Timer {
public:
    TrackHeaderComponent();

    /** Copies display fields off the track snapshot: id, name, type (for the
        sub-type label), colorHex, muted/soloed/armed, volumeDb. Does NOT
        hold a reference to the Track -- the parent owns project state. */
    void setTrack(const Track& t, const std::string& instrumentName = "");
    void setPluginFailed(bool failed);
    const std::string& trackId() const { return mTrackId; }

    // Callbacks the parent wires (G1 -- the tile knows what was clicked, not
    // the parent). All are optional; an unset callback is simply not called.
    std::function<void()> onArmToggled;
    std::function<void()> onMuteToggled;
    std::function<void()> onSoloToggled;
    std::function<void()> onColorSwatch;
    std::function<void()> onRename;
    std::function<void()> onSelect;
    std::function<void()> onMoveUp;
    std::function<void()> onMoveDown;
    std::function<void()> onDelete;
    std::function<void(float)> onVolumeChanged; // dB
    std::function<void(float)> onVolumeDragStarted;
    std::function<void(float)> onVolumeDragEnded;
    std::function<void()> onInstrumentClick;
    std::function<void(bool)> onTimebaseToggled;
    std::function<void(const std::string&)> onNameRenamed;
    std::function<void(const std::string& voiceId)> onVoiceChanged;
    std::function<void(const std::string& voiceId)> onAuditionVoice;
    std::function<void(const MidiNote& note)> onAuditionDrummer;
    /** F65: picking a style here chooses it for the track (same command as the sidebar). */
    std::function<void(const std::string& styleId)> onDrummerStyleChosen;
    std::function<void(int vcaGroup)> onVcaGroupChanged;
    std::function<void(const std::string& presetNameOrPath)> onApplyChannelStripPreset;
    std::function<void()> onSuggestPart;
    std::function<void()> onDoubleTake;
    std::function<void()> onAddShadowVoice;
    std::function<void()> onStackPart;
    std::function<void(bool isSource, bool isDucked)> onDuckingToggled;
    std::function<void()> onFreezeToggled;
    std::function<void()> onEditLockToggled; // F59 s1: "Lock Edits" menu item
    std::function<void(int)> onHearFrozenComparison; // F68 s3: 0 = hear live, 1 = hear frozen, 2 = stop
    /** Why "Suggest a Part" cannot be used now, or "" when it can (greys the item). */
    std::function<std::string()> suggestRefusal;
    std::function<void(const juce::MouseEvent&)> onHeaderDragged;
    std::function<void(const juce::MouseEvent&)> onHeaderDragEnded;

    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;

    static constexpr float kMeterDecayRate = 0.85f;
    static constexpr int kPeakHoldTimeMs = 1500;

    void updateMeter(float rawPeak, int64_t nowMs);
    void clearClip();
    float levelDbForTest() const { return mCurrentLevelDb; }
    float peakHoldDbForTest() const { return mPeakHoldDb; }
    bool isClipLatchedForTest() const { return mClipLatched; }
    void setIsRecording(bool rec);
    bool isRecording() const { return mIsRecording; }
    bool isArmed() const { return mArmed; }
    void setLatencySamples(int totalLatency, int pdcDelay);
    int totalLatencySamples() const { return mTotalLatencySamples; }
    int pdcDelaySamples() const { return mPdcDelaySamples; }

    // Test accessors: bounds for assertions that don't need to drive JUCE's
    // mouse-event machinery, and direct button/slider access for tests that
    // want to trigger a real click/drag through the component's own code.
    juce::Rectangle<int> muteChipBounds() const { return mMuteChip.getBounds(); }
    juce::Rectangle<int> soloChipBounds() const { return mSoloChip.getBounds(); }
    juce::Rectangle<int> armBounds() const { return mArmChip.getBounds(); }
    juce::TextButton& mMuteChipForTest() { return mMuteChip; }
    juce::TextButton& mSoloChipForTest() { return mSoloChip; }
    juce::TextButton& mArmChipForTest() { return mArmChip; }
    juce::TextButton& instrumentChipForTest() { return mInstrumentChip; }
    juce::Slider& mFaderForTest() { return mFader; }
    juce::ComboBox& voiceComboForTest() { return mVoiceCombo; }
    juce::TextButton& auditionButtonForTest() { return mAuditionButton; }
    void serviceAuditionTimerForTest() { timerCallback(); }
    juce::TextButton& duckingChipForTest() { return mDuckingChip; }
    juce::TextButton& freezeChipForTest() { return mFreezeChip; }
    /** F68 s3: the freeze button tells its own story while a freeze runs and when one
        fails (beside the Jobs entry), instead of only the status line saying it. */
    enum class FreezeJob { None, Running, Failed };
    void setFreezeJob(FreezeJob state, const juce::String& why = {});
    FreezeJob freezeJobForTest() const { return mFreezeJob; }
    bool isFrozen() const { return mIsFrozen; }
    bool isEditLocked() const { return mEditLocked; }
    // T3.5: lets tests assert the armed sub-label ("...armed") without
    // parsing painted pixels -- subTypeLabel() itself stays private.
    std::string subTypeLabelForTest() const { return subTypeLabel(); }

    void paint(juce::Graphics&) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent&) override;

private:
    void timerCallback() override;
    void initMuteSoloChips();
    void initArmChip();
    void initFader();
    juce::Colour trackHue() const;
    std::string subTypeLabel() const;
    void startInlineRenaming();
    void commitInlineRenaming();

    std::string mTrackId;
    std::string mName{"Track"};
    TrackType mType{TrackType::Midi};
    std::string mColorHex;
    bool mMuted{false};
    bool mSoloed{false};
    bool mArmed{false};
    bool mIsRecording{false};
    bool mIsFrozen{false};
    bool mEditLocked{false};
    float mVolumeDb{0.0f};
    bool mPluginFailed{false};
    bool mIsTimebaseMusical{true};
    int mVcaGroup{0};
    std::string mActiveChannelStripPreset;
    bool mIsDuckSource{false};
    bool mIsDucked{false};
    std::string mDuckSourceTrackId;
    std::string mDrummerCharacterId{"straight_acoustic"};
    std::vector<std::string> mDrummerStyleIds;   // F65: combo item i+1 -> style id (items show names)
    std::vector<MidiNote> mDrummerAuditionNotes;
    std::size_t mDrummerAuditionIndex{0};
    int64_t mDrummerAuditionStartedMs{0};
    int mTotalLatencySamples{0};
    int mPdcDelaySamples{0};

    float mCurrentLevelDb{-100.0f};
    float mPeakHoldDb{-100.0f};
    int64_t mPeakHoldTimeMs{0};
    bool mClipLatched{false};
    juce::Rectangle<int> mMeterArea;

    // Real child components (rule G1): each owns its own hit-testing and
    // fires a callback from its own onClick/onValueChange -- the tile never
    // does manual x-coordinate hit-testing against a painted rectangle.
    juce::TextButton mMuteChip{"M"};
    juce::TextButton mSoloChip{"S"};
    juce::TextButton mArmChip{juce::String::charToString(0x25cf)}; // filled dot glyph
    juce::TextButton mDuckingChip{"DUCK"};
    juce::TextButton mFreezeChip{juce::String::fromUTF8("❄")};
    FreezeJob mFreezeJob{FreezeJob::None};
    juce::String mFreezeFailure;
    void paintFreezeChip();
    juce::Slider mFader;
    juce::TextButton mInstrumentChip;
    juce::TextButton mTimebaseChip;
    juce::ComboBox mVoiceCombo;
    juce::TextButton mAuditionButton{juce::String::fromUTF8("▶")};

    // Cached by resized(), read by paint() -- the band where name/sub-type
    // text is drawn (text itself needs no hit-testing, so it stays painted).
    juce::Rectangle<int> mTextArea;
    std::unique_ptr<juce::TextEditor> mNameEditor;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TrackHeaderComponent)
};

} // namespace MusiqueBox
