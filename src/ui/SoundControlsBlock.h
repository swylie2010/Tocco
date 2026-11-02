/**
 * SoundControlsBlock.h
 * F67: the sidebar block under a MIDI track's instrument -- the patch's playable controls
 * (knobs, on/off switches, a two-way pad) and the track's arpeggiator.
 *
 * Named choices, not number boxes ("1/8 note", "Up and down", "Legato"), and each control
 * says what you hear ("Dark and woody, or bright and biting") and whether it is in charge
 * right now ("Set by hand", "Automated", "Unavailable: ..."). Text is never below 14 px.
 *
 * This component decides nothing. It shows a Track and reports what the hand did through
 * callbacks; MainComponent turns each into the same commands the agent tools run
 * (PatchControlCommands.h via PatchControlGesture.h, ArpeggiatorCommands.h).
 * Thread use: message thread.
 */
#pragma once
#include <functional>
#include <memory>
#include <vector>
#include <juce_gui_basics/juce_gui_basics.h>
#include <state/CommandVocabulary.h>

namespace MusiqueBox {

/** A square you drag a dot around in: left-right is one sound, down-up another. */
class ControlPad : public juce::Component, public juce::SettableTooltipClient {
public:
    std::function<void()> onGrab;
    std::function<void(float x, float y)> onMove;
    std::function<void(float x, float y)> onLetGo;

    void setPosition(float x, float y) { mX = x; mY = y; repaint(); }
    void setAxisNames(const juce::String& x, const juce::String& y) { mXName = x; mYName = y; repaint(); }
    float xForTest() const { return mX; }
    float yForTest() const { return mY; }

    void paint(juce::Graphics& g) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;

private:
    void follow(const juce::MouseEvent& e);
    float mX{0.5f}, mY{0.5f};
    juce::String mXName, mYName;
    bool mHeld{false};
};

class SoundControlsBlock : public juce::Component {
public:
    SoundControlsBlock();

    /** Show this track's controls and arpeggiator. `region` = the selected MIDI region on
        this track (nullptr = none), which Capture as MIDI works on. */
    void show(const Track& track, const Region* region);

    /** While a control is being dragged, show where the heard sound is (the glide). */
    void showHeard(const std::string& controlId, float x, float y);

    int preferredHeight() const;
    void resized() override;
    void paint(juce::Graphics& g) override;

    std::function<void(const std::string& controlId)> onGrab;
    std::function<void(const std::string& controlId, float x, float y)> onMove;
    std::function<void(const std::string& controlId, float x, float y)> onLetGo;
    std::function<void(const std::string& controlId, bool on)> onSwitch;
    std::function<void(const ArpeggiatorChange&)> onArpeggiator;
    std::function<void()> onCapture;
    std::function<bool()> onEscape;   ///< Escape pressed in the block: cancel a drag (true = handled)

    bool keyPressed(const juce::KeyPress& key) override;

    // Test doors: the same objects a click reaches.
    juce::Slider* knobForTest(const std::string& id);
    juce::ToggleButton* switchForTest(const std::string& id);
    ControlPad* padForTest(const std::string& id);
    juce::String statusForTest(const std::string& id) const;
    juce::ToggleButton& arpOnForTest() { return mArpOn; }
    juce::ToggleButton& latchForTest() { return mLatch; }
    juce::ComboBox& modeForTest() { return mMode; }
    juce::ComboBox& rateForTest() { return mRate; }
    juce::ComboBox& octavesForTest() { return mOctaves; }
    juce::ComboBox& gateForTest() { return mGate; }
    juce::TextButton& captureForTest() { return mCapture; }
    juce::String headingForTest() const { return mHeading.getText(); }

private:
    struct ControlView {
        std::string id;
        PatchControlKind kind{PatchControlKind::Knob};
        std::unique_ptr<juce::Slider> knob;
        std::unique_ptr<juce::ToggleButton> toggle;
        std::unique_ptr<ControlPad> pad;
        juce::Label name, status;
    };

    void rebuildControls(const Track& track);
    void showControlValues(const Track& track);
    void buildArpeggiatorChoices();
    void showArpeggiator(const Track& track, const Region* region);
    void reportArp();
    std::unique_ptr<ControlView> makeView(const PatchControl& control);
    void wireKnob(ControlView& view);
    void wirePad(ControlView& view);
    int controlsHeight() const;
    void layoutControls(juce::Rectangle<int>& area);
    void layoutArpeggiator(juce::Rectangle<int>& area);
    const ControlView* viewFor(const std::string& id) const;

    juce::Label mHeading, mArpHeading, mNoControls;
    std::vector<std::unique_ptr<ControlView>> mViews;
    std::string mShownSet;   // patch name + map revision + count: rebuild only when the map changes
    juce::ToggleButton mArpOn{"Arpeggiator"}, mLatch{"Latch"};
    juce::ComboBox mMode, mRate, mOctaves, mGate;
    juce::Label mModeLabel{{}, "Order"}, mRateLabel{{}, "Speed"}, mOctavesLabel{{}, "Range"}, mGateLabel{{}, "Length"};
    juce::TextButton mCapture{"Capture as MIDI"};
    juce::Label mCaptureNote;
    bool mDragging{false};
};

} // namespace MusiqueBox
