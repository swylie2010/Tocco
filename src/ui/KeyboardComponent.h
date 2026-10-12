#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <functional>

namespace MusiqueBox {

class KeyboardComponent : public juce::Component,
                          public juce::MidiKeyboardStateListener,
                          private juce::AsyncUpdater
{
public:
    KeyboardComponent(juce::MidiKeyboardState& state);
    ~KeyboardComponent() override;

    // --- MidiKeyboardStateListener ---
    void handleNoteOn(juce::MidiKeyboardState* state, int midiChannel, int midiNoteNumber, float velocity) override;
    void handleNoteOff(juce::MidiKeyboardState* state, int midiChannel, int midiNoteNumber, float velocity) override;

    // --- AsyncUpdater ---
    void handleAsyncUpdate() override;

    // --- Component overrides ---
    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseDrag(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;
    void mouseExit(const juce::MouseEvent& event) override;

    // Callbacks to trigger note on/off from mouse clicks
    std::function<void(int, float)> onNoteOn;
    std::function<void(int, double, float)> onNoteOnWithCents;
    std::function<void(int)> onNoteOff;
    std::function<void()> onHide;
    std::function<void(int)> onOctaveChanged;
    std::function<void(int)> onSoundChanged;

    void updateSounds(const juce::ComboBox& sourceCombo);
    void setOctave(int octave);
    void setVelocity(float val);
    float getVelocity() const { return static_cast<float>(mVelocitySlider.getValue()); }
    bool isQuarterToneActive() const { return mQuarterToneActive; }
    void setQuarterToneActive(bool active);

    // Test accessors
    const juce::TextButton& getHideButton() const { return mHideButton; }
    const juce::TextButton& getOctaveDownButton() const { return mOctaveDownButton; }
    const juce::TextButton& getOctaveUpButton() const { return mOctaveUpButton; }
    const juce::TextButton& getQuarterToneButton() const { return mQuarterToneButton; }
    const juce::Slider& getVelocitySlider() const { return mVelocitySlider; }
    const juce::ComboBox& getSoundPicker() const { return mSoundPicker; }
    int getBaseOctave() const { return mBaseOctave; }

private:
    juce::MidiKeyboardState& mKeyboardState;

    // Left Cluster UI elements
    juce::TextButton mHideButton{"KEYS v hide"};
    juce::Label mMidiStatusLabel;
    juce::TextButton mOctaveDownButton{"-"};
    juce::TextButton mOctaveUpButton{"+"};
    juce::TextButton mQuarterToneButton{juce::String::fromUTF8("¼ Tone")};
    juce::Label mOctaveValLabel;
    juce::Slider mVelocitySlider;
    juce::Label mVelocityLabel{"Vel", "Vel"};

    // Right Cluster UI elements
    juce::ComboBox mSoundPicker;
    juce::Label mSoundLabel{"Sound", "Sound"};
    juce::Label mHintLabel;

    int mBaseOctave{4};
    int mCurrentPressedNote{-1};
    bool mQuarterToneActive{false};

    // Helper bounds getters
    juce::Rectangle<int> getKeyWellBounds() const;
    int getNoteAtPosition(juce::Point<float> pos) const;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(KeyboardComponent)
};

} // namespace MusiqueBox
