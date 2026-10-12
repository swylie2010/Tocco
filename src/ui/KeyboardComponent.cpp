#include <ui/KeyboardComponent.h>
#include <ui/MetalLookAndFeel.h>
#include <ui/Finish.h>
#include <common/AppLogger.h>

namespace MusiqueBox {

KeyboardComponent::KeyboardComponent(juce::MidiKeyboardState& state)
    : mKeyboardState(state)
{
    setTitle("On-screen musical keyboard");
    auto logK = [](const std::string& msg) {
        writeGlobalAppLog("KeyboardComp", msg);
    };
    logK("Constructor entry");
    try {
        mHideButton.getProperties().set("metalStyle", "chip");
        mHideButton.setTitle("Hide on-screen keyboard");
        mHideButton.onClick = [this] { if (onHide) onHide(); };
        addAndMakeVisible(mHideButton);
        logK("mHideButton done");

        mMidiStatusLabel.setFont(juce::Font(9.5f));
        mMidiStatusLabel.setJustificationType(juce::Justification::centredLeft);
        mMidiStatusLabel.setText("Keys Active", juce::dontSendNotification);
        addAndMakeVisible(mMidiStatusLabel);
        logK("mMidiStatusLabel done");

        mOctaveDownButton.getProperties().set("metalStyle", "chip");
        mOctaveDownButton.setTitle("Lower keyboard octave");
        mOctaveDownButton.onClick = [this] { if (onOctaveChanged) onOctaveChanged(mBaseOctave - 1); };
        addAndMakeVisible(mOctaveDownButton);

        mOctaveUpButton.getProperties().set("metalStyle", "chip");
        mOctaveUpButton.setTitle("Raise keyboard octave");
        mOctaveUpButton.onClick = [this] { if (onOctaveChanged) onOctaveChanged(mBaseOctave + 1); };
        addAndMakeVisible(mOctaveUpButton);

        mOctaveValLabel.setFont(juce::Font(11.0f, juce::Font::bold));
        mOctaveValLabel.setJustificationType(juce::Justification::centred);
        addAndMakeVisible(mOctaveValLabel);
        setOctave(4);
        logK("Octave buttons & labels done");

        mQuarterToneButton.getProperties().set("metalStyle", "chip");
        mQuarterToneButton.setTitle("Quarter-tone keyboard mode");
        mQuarterToneButton.setClickingTogglesState(true);
        mQuarterToneButton.onClick = [this] {
            mQuarterToneActive = mQuarterToneButton.getToggleState();
        };
        addAndMakeVisible(mQuarterToneButton);

        // Velocity Slider
        mVelocitySlider.setSliderStyle(juce::Slider::LinearHorizontal);
        mVelocitySlider.setRange(0.0, 1.0, 0.01);
        mVelocitySlider.setValue(0.8);
        mVelocitySlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        mVelocitySlider.setScrollWheelEnabled(true);
        mVelocitySlider.setDoubleClickReturnValue(true, 0.8);
        mVelocitySlider.setTooltip("Keys velocity");
        mVelocitySlider.setTitle("Keyboard note velocity");
        addAndMakeVisible(mVelocitySlider);

        mVelocityLabel.setFont(juce::Font(9.5f));
        mVelocityLabel.setJustificationType(juce::Justification::centredLeft);
        addAndMakeVisible(mVelocityLabel);

        // Sound Picker Combo
        mSoundPicker.setEditableText(false);
        mSoundPicker.setTitle("Keyboard sound");
        mSoundPicker.onChange = [this] { if (onSoundChanged) onSoundChanged(mSoundPicker.getSelectedId()); };
        addAndMakeVisible(mSoundPicker);

        mSoundLabel.setFont(juce::Font(9.5f));
        mSoundLabel.setJustificationType(juce::Justification::centredLeft);
        addAndMakeVisible(mSoundLabel);

        // Hint Label
        mHintLabel.setFont(juce::Font(9.5f));
        mHintLabel.setJustificationType(juce::Justification::centred);
        mHintLabel.setText("A-L keys play too", juce::dontSendNotification);
        addAndMakeVisible(mHintLabel);

        // Listen to MIDI Keyboard State
        mKeyboardState.addListener(this);
        logK("Constructor finished successfully");
    } catch (const std::exception& e) {
        logK("EXCEPTIONAL ERROR in KeyboardComponent: " + std::string(e.what()));
    } catch (...) {
        logK("UNKNOWN EXCEPTIONAL ERROR in KeyboardComponent");
    }
}

KeyboardComponent::~KeyboardComponent()
{
    mKeyboardState.removeListener(this);
}

void KeyboardComponent::handleNoteOn(juce::MidiKeyboardState*, int, int, float)
{
    triggerAsyncUpdate();
}

void KeyboardComponent::handleNoteOff(juce::MidiKeyboardState*, int, int, float)
{
    triggerAsyncUpdate();
}

void KeyboardComponent::handleAsyncUpdate()
{
    repaint();
}

void KeyboardComponent::updateSounds(const juce::ComboBox& sourceCombo)
{
    mSoundPicker.clear(juce::dontSendNotification);
    for (int i = 0; i < sourceCombo.getNumItems(); ++i)
    {
        mSoundPicker.addItem(sourceCombo.getItemText(i), sourceCombo.getItemId(i));
    }
    mSoundPicker.setSelectedId(sourceCombo.getSelectedId(), juce::dontSendNotification);
}

void KeyboardComponent::setOctave(int octave)
{
    mBaseOctave = juce::jlimit(1, 9, octave);
    mOctaveValLabel.setText("Oct: " + juce::String(mBaseOctave), juce::dontSendNotification);
    repaint();
}

void KeyboardComponent::setQuarterToneActive(bool active)
{
    mQuarterToneActive = active;
    mQuarterToneButton.setToggleState(active, juce::dontSendNotification);
    repaint();
}

void KeyboardComponent::setVelocity(float val)
{
    mVelocitySlider.setValue(juce::jlimit(0.0, 1.0, static_cast<double>(val)), juce::dontSendNotification);
}

juce::Rectangle<int> KeyboardComponent::getKeyWellBounds() const
{
    return getLocalBounds().withTrimmedLeft(150).withTrimmedRight(130).reduced(4, 8);
}

int KeyboardComponent::getNoteAtPosition(juce::Point<float> pos) const
{
    auto keyWell = getKeyWellBounds().toFloat();
    if (!keyWell.contains(pos)) return -1;

    float whiteKeyWidth = keyWell.getWidth() / 22.0f;
    int startNote = (mBaseOctave - 1) * 12;

    // 1. Check black keys first (since they are drawn on top)
    for (int i = 0; i < 21; ++i)
    {
        int step = i % 7;
        if (step == 0 || step == 1 || step == 3 || step == 4 || step == 5)
        {
            float blackKeyW = whiteKeyWidth * 0.5f;
            float blackKeyH = keyWell.getHeight() * 0.6f;
            float blackKeyX = keyWell.getX() + (i + 1) * whiteKeyWidth - (blackKeyW / 2.0f);
            juce::Rectangle<float> rect(blackKeyX, keyWell.getY(), blackKeyW, blackKeyH);

            if (rect.contains(pos))
            {
                int blackKeyNotes[] = { 1, 3, -1, 6, 8, 10, -1 };
                return startNote + (i / 7) * 12 + blackKeyNotes[step];
            }
        }
    }

    // 2. Check white keys
    for (int i = 0; i < 22; ++i)
    {
        float x = keyWell.getX() + i * whiteKeyWidth;
        juce::Rectangle<float> rect(x, keyWell.getY(), whiteKeyWidth - 1.0f, keyWell.getHeight());

        if (rect.contains(pos))
        {
            int whiteKeyNotes[] = { 0, 2, 4, 5, 7, 9, 11 };
            return startNote + (i / 7) * 12 + whiteKeyNotes[i % 7];
        }
    }

    return -1;
}

void KeyboardComponent::paint(juce::Graphics& g)
{
    const Finish& f = MetalLookAndFeel::activeFinish(*this);
    
    // Draw brushed metal panel (horizontal grain, S4)
    MetalLookAndFeel::paintCachedPanel(g, *this, getLocalBounds(), f, false, 0.0f);

    // Draw MIDI indicator LED (green dot)
    // Left edge offset, vertically centered in the left cluster
    g.setColour(juce::Colours::black.withAlpha(0.4f));
    g.fillEllipse(12.0f, 38.0f, 8.0f, 8.0f);
    
    // Live green dot: radial gradient when note active, or standard solid green with glow
    juce::Colour ledColor = juce::Colour(0xff1b5e20); // dark green
    if (mKeyboardState.isNoteOn(1, 0) || mKeyboardState.isNoteOn(2, 0) || true) {
        // If there are midi devices or active, let it glow
        ledColor = juce::Colour(0xff4fe3c1).interpolatedWith(f.glow, 0.5f); // Matches glow
    }
    
    juce::ColourGradient ledGrad(ledColor.interpolatedWith(juce::Colours::white, 0.4f), 15.0f, 41.0f,
                                 ledColor, 20.0f, 46.0f, true);
    g.setGradientFill(ledGrad);
    g.fillEllipse(13.0f, 39.0f, 6.0f, 6.0f);

    // Draw Key Well border
    auto keyWell = getKeyWellBounds().toFloat();
    g.setColour(f.line.withAlpha(0.6f));
    g.drawRoundedRectangle(keyWell.expanded(1.0f), 5.0f, 1.0f);
    g.setColour(juce::Colours::black.withAlpha(0.8f));
    g.fillRoundedRectangle(keyWell, 5.0f);

    // Key dimensions
    float whiteKeyWidth = keyWell.getWidth() / 22.0f;
    int startNote = (mBaseOctave - 1) * 12;

    // Paint White Keys
    for (int i = 0; i < 22; ++i)
    {
        float x = keyWell.getX() + i * whiteKeyWidth;
        juce::Rectangle<float> rect(x, keyWell.getY(), whiteKeyWidth - 1.0f, keyWell.getHeight());

        int whiteKeyNotes[] = { 0, 2, 4, 5, 7, 9, 11 };
        int note = startNote + (i / 7) * 12 + whiteKeyNotes[i % 7];
        bool isDown = mKeyboardState.isNoteOn(1, note) || mKeyboardState.isNoteOn(2, note) || mKeyboardState.isNoteOn(0, note);

        juce::Path p;
        p.addRoundedRectangle(rect.getX(), rect.getY(), rect.getWidth(), rect.getHeight(), 4.0f, 4.0f, false, false, true, true);

        if (isDown)
        {
            // Active state gradient (#A5D8FF → #5DA8EC → #3B8FD4) + Glow
            juce::ColourGradient cg(juce::Colour(0xffa5d8ff), rect.getX(), rect.getY(),
                                     juce::Colour(0xff3b8fd4), rect.getX(), rect.getBottom(), false);
            cg.addColour(0.5, juce::Colour(0xff5da8ec));
            g.setGradientFill(cg);
            g.fillPath(p);

            // 14px blue glow overlay
            g.setColour(juce::Colour(0x6fc6ff).withAlpha(0.4f));
            g.drawRoundedRectangle(rect, 4.0f, 2.0f);
        }
        else
        {
            // Inactive state gradient (#F5F6F8 → #D9DDE2 (80%) → #C2C7CE)
            juce::ColourGradient cg(juce::Colour(0xfff5f6f8), rect.getX(), rect.getY(),
                                     juce::Colour(0xffc2c7ce), rect.getX(), rect.getBottom(), false);
            cg.addColour(0.8, juce::Colour(0xffd9dde2));
            g.setGradientFill(cg);
            g.fillPath(p);

            // Border
            g.setColour(juce::Colours::black.withAlpha(0.15f));
            g.strokePath(p, juce::PathStrokeType(1.0f));
        }
    }

    // Paint Black Keys (on top of white keys)
    for (int i = 0; i < 21; ++i)
    {
        int step = i % 7;
        if (step == 0 || step == 1 || step == 3 || step == 4 || step == 5)
        {
            float blackKeyW = whiteKeyWidth * 0.5f;
            float blackKeyH = keyWell.getHeight() * 0.6f;
            float blackKeyX = keyWell.getX() + (i + 1) * whiteKeyWidth - (blackKeyW / 2.0f);
            juce::Rectangle<float> rect(blackKeyX, keyWell.getY(), blackKeyW, blackKeyH);

            int blackKeyNotes[] = { 1, 3, -1, 6, 8, 10, -1 };
            int note = startNote + (i / 7) * 12 + blackKeyNotes[step];
            bool isDown = mKeyboardState.isNoteOn(1, note) || mKeyboardState.isNoteOn(2, note) || mKeyboardState.isNoteOn(0, note);

            juce::Path p;
            p.addRoundedRectangle(rect.getX(), rect.getY(), rect.getWidth(), rect.getHeight(), 2.0f, 2.0f, false, false, true, true);

            if (isDown)
            {
                // Active state gradient (#6FC6FF → #2A6FB8)
                juce::ColourGradient cg(juce::Colour(0xff6fc6ff), rect.getX(), rect.getY(),
                                         juce::Colour(0xff2a6fb8), rect.getX(), rect.getBottom(), false);
                g.setGradientFill(cg);
                g.fillPath(p);
            }
            else
            {
                // Inactive state gradient (#2A2D34 → #101216)
                juce::ColourGradient cg(juce::Colour(0xff2a2d34), rect.getX(), rect.getY(),
                                         juce::Colour(0xff101216), rect.getX(), rect.getBottom(), false);
                g.setGradientFill(cg);
                g.fillPath(p);

                // Border
                g.setColour(juce::Colours::black.withAlpha(0.3f));
                g.strokePath(p, juce::PathStrokeType(1.0f));
            }
        }
    }
}

void KeyboardComponent::resized()
{
    auto area = getLocalBounds();
    auto left = area.removeFromLeft(150).reduced(8, 6);
    auto right = area.removeFromRight(130).reduced(8, 6);

    // Left Cluster Layout
    mHideButton.setBounds(left.removeFromTop(20));
    left.removeFromTop(4);
    
    // MIDI status dot is drawn in paint(), label next to it
    mMidiStatusLabel.setBounds(left.removeFromTop(16).withTrimmedLeft(18));
    left.removeFromTop(4);

    auto octRow = left.removeFromTop(22);
    mOctaveDownButton.setBounds(octRow.removeFromLeft(20));
    octRow.removeFromLeft(2);
    mOctaveValLabel.setBounds(octRow.removeFromLeft(42));
    octRow.removeFromLeft(2);
    mOctaveUpButton.setBounds(octRow.removeFromLeft(20));
    octRow.removeFromLeft(4);
    mQuarterToneButton.setBounds(octRow);

    left.removeFromTop(4);
    auto velRow = left.removeFromTop(16);
    mVelocityLabel.setBounds(velRow.removeFromLeft(24));
    mVelocitySlider.setBounds(velRow);

    // Right Cluster Layout
    mSoundLabel.setBounds(right.removeFromTop(14));
    mSoundPicker.setBounds(right.removeFromTop(24));
    right.removeFromTop(12);
    mHintLabel.setBounds(right);
}

void KeyboardComponent::mouseDown(const juce::MouseEvent& event)
{
    int note = getNoteAtPosition(event.position);
    if (note != -1)
    {
        mCurrentPressedNote = note;
        float velocity = static_cast<float>(mVelocitySlider.getValue());
        double cents = mQuarterToneActive ? 50.0 : 0.0;
        if (onNoteOnWithCents) onNoteOnWithCents(note, cents, velocity);
        else if (onNoteOn) onNoteOn(note, velocity);
    }
}

void KeyboardComponent::mouseDrag(const juce::MouseEvent& event)
{
    int note = getNoteAtPosition(event.position);
    if (note != mCurrentPressedNote)
    {
        if (mCurrentPressedNote != -1)
        {
            if (onNoteOff) onNoteOff(mCurrentPressedNote);
        }
        mCurrentPressedNote = note;
        if (note != -1)
        {
            float velocity = static_cast<float>(mVelocitySlider.getValue());
            double cents = mQuarterToneActive ? 50.0 : 0.0;
            if (onNoteOnWithCents) onNoteOnWithCents(note, cents, velocity);
            else if (onNoteOn) onNoteOn(note, velocity);
        }
    }
}

void KeyboardComponent::mouseUp(const juce::MouseEvent&)
{
    if (mCurrentPressedNote != -1)
    {
        if (onNoteOff) onNoteOff(mCurrentPressedNote);
        mCurrentPressedNote = -1;
    }
}

void KeyboardComponent::mouseExit(const juce::MouseEvent&)
{
    if (mCurrentPressedNote != -1)
    {
        if (onNoteOff) onNoteOff(mCurrentPressedNote);
        mCurrentPressedNote = -1;
    }
}

} // namespace MusiqueBox
