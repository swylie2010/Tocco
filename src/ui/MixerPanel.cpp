/**
 * MixerPanel implementation — see MixerPanel.h. A brushed-metal column that
 * stacks the relocated selected-track controls plus master volume. Interim
 * (M2.5 Task 6); the real metal Mixer view is the deferred second pass.
 */
#include <ui/MixerPanel.h>
#include <ui/MetalLookAndFeel.h>
#include <ui/Finish.h>

namespace MusiqueBox {

MixerPanel::MixerPanel(const Widgets& w) : mW(w) {
    mTitleLabel.setText("MIXER", juce::dontSendNotification);
    mTitleLabel.setFont(juce::FontOptions(14.0f, juce::Font::bold));
    mTitleLabel.setJustificationType(juce::Justification::centredLeft);
    addAndMakeVisible(mTitleLabel);

    mTrackNameLabel.setFont(juce::FontOptions(12.0f, juce::Font::bold));
    mTrackNameLabel.setJustificationType(juce::Justification::centredLeft);
    addAndMakeVisible(mTrackNameLabel);

    mPanLabel.setText("Pan", juce::dontSendNotification);
    mInsertLabel.setText("Insert FX", juce::dontSendNotification);
    mInputLabel.setText("Input", juce::dontSendNotification);
    for (auto* l : { &mPanLabel, &mInsertLabel, &mInputLabel }) {
        l->setFont(juce::FontOptions(12.0f));
        addChildComponent(*l); // shown only when a track's routing is set
    }

    // Reparent the shared "selected track" widgets in as children so that
    // showing the panel shows them (G2). addChildComponent keeps each widget's
    // current visibility -- MainComponent::updateParamsPanel owns that (S3).
    auto adopt = [this](juce::Component* c) { if (c) addChildComponent(*c); };
    adopt(mW.volumeLabel);     adopt(mW.volumeSlider);
    adopt(mW.instrumentLabel); adopt(mW.instrumentCombo);
    adopt(mW.presetLabel);     adopt(mW.presetCombo);
    adopt(mW.waveLabel);       adopt(mW.waveCombo);
    adopt(mW.attackLabel);     adopt(mW.attackSlider);
    adopt(mW.decayLabel);      adopt(mW.decaySlider);
    adopt(mW.sustainLabel);    adopt(mW.sustainSlider);
    adopt(mW.releaseLabel);    adopt(mW.releaseSlider);
    adopt(mW.editRegionButton);
    // Master volume shows whenever the panel shows: make it visible now (the
    // panel itself is hidden until the user docks the Mixer column).
    if (mW.masterLabel)  addAndMakeVisible(*mW.masterLabel);
    if (mW.masterSlider) addAndMakeVisible(*mW.masterSlider);

    // Segmented This Track / All Tracks toggle: UI-only (S3) -- these buttons
    // never drive state directly, they just call setMode().
    for (auto* tab : { &mThisTrackTab, &mAllTracksTab }) {
        tab->setClickingTogglesState(false);
        tab->getProperties().set("metalStyle", "chip");
        addAndMakeVisible(*tab);
    }
    mThisTrackTab.onClick = [this] { setMode(Mode::ThisTrack); };
    mAllTracksTab.onClick = [this] { setMode(Mode::AllTracks); };
    addChildComponent(mConsole);             // hidden until AllTracks mode
    applyMode();
}

void MixerPanel::setMode(Mode m) {
    if (mMode == m) return;
    mMode = m;
    applyMode();
    resized();
}

void MixerPanel::applyMode() {
    const bool thisTrack = (mMode == Mode::ThisTrack);
    mConsole.setVisible(!thisTrack);
    mThisTrackTab.setToggleState(thisTrack, juce::dontSendNotification);
    mAllTracksTab.setToggleState(!thisTrack, juce::dontSendNotification);

    if (!thisTrack) {
        // All Tracks: hide the single-track widgets so they can't paint over the
        // console. An opaque console fill isn't enough -- these widgets are
        // raised above the console when MainComponent reparents the per-track
        // routing controls, so they'd bleed through on top.
        hideThisTrackStack();
    } else {
        // This Track: restore the baseline that's visible for every track
        // (name/volume/master), then let MainComponent re-derive the
        // per-track-type widget visibility it owns (rule S3).
        mTrackNameLabel.setVisible(true);
        if (mW.volumeLabel)  mW.volumeLabel->setVisible(true);
        if (mW.volumeSlider) mW.volumeSlider->setVisible(true);
        if (mW.masterLabel)  mW.masterLabel->setVisible(true);
        if (mW.masterSlider) mW.masterSlider->setVisible(true);
        if (onEnterThisTrack) onEnterThisTrack();
    }
}

void MixerPanel::hideThisTrackStack() {
    juce::Component* stack[] = {
        &mTrackNameLabel,
        mW.volumeLabel,     mW.volumeSlider,
        mW.instrumentLabel, mW.instrumentCombo,
        mW.presetLabel,     mW.presetCombo,
        mW.waveLabel,       mW.waveCombo,
        mW.attackLabel,     mW.attackSlider,
        mW.decayLabel,      mW.decaySlider,
        mW.sustainLabel,    mW.sustainSlider,
        mW.releaseLabel,    mW.releaseSlider,
        mW.editRegionButton,
        mW.masterLabel,     mW.masterSlider,
        &mPanLabel, &mInsertLabel, &mInputLabel,
        mPan, mInsert, mInput
    };
    for (auto* c : stack) if (c) c->setVisible(false);
}

void MixerPanel::paint(juce::Graphics& g) {
    // One metal formula (skin rule S4); colours come from the active finish
    // (S2 -- no hardcoded chrome colours here). Grain runs horizontally, the
    // metal's long axis vertical, matching the Loops panel it swaps with.
    const Finish& f = MetalLookAndFeel::activeFinish(*this);
    MetalLookAndFeel::paintCachedPanel(g, *this, getLocalBounds(), f, true, 0.0f);

    mTitleLabel.setColour(juce::Label::textColourId, f.glow);
    mTrackNameLabel.setColour(juce::Label::textColourId, f.ink.withAlpha(0.9f));
    for (auto* l : { &mPanLabel, &mInsertLabel, &mInputLabel }) {
        l->setColour(juce::Label::textColourId, f.ink.withAlpha(0.7f));
    }
}

void MixerPanel::setTrack(const Track& track, bool pluginFailed) {
    if (pluginFailed) {
        mTrackNameLabel.setText(track.name + " (plugin failed)", juce::dontSendNotification);
    } else {
        mTrackNameLabel.setText(track.name, juce::dontSendNotification);
    }
    resized();
}

void MixerPanel::clearTrack() {
    mTrackNameLabel.setText("No track selected", juce::dontSendNotification);
    resized();
}

void MixerPanel::setPerTrackControls(juce::Slider* pan, juce::ComboBox* insert, juce::ComboBox* input) {
    mPan = pan;
    mInsert = insert;
    mInput = input;
    mPanLabel.setVisible(pan != nullptr);
    mInsertLabel.setVisible(insert != nullptr);
    mInputLabel.setVisible(input != nullptr);
    resized();
}

void MixerPanel::layoutPair(juce::Rectangle<int>& area, juce::Label* label,
                            juce::Component* control, int labelH, int controlH) {
    if (control == nullptr || !control->isVisible()) return;
    if (label != nullptr && label->isVisible()) {
        label->setBounds(area.removeFromTop(labelH));
    }
    control->setBounds(area.removeFromTop(controlH));
    area.removeFromTop(4);
}

void MixerPanel::resized() {
    auto area = getLocalBounds().reduced(10);
    mTitleLabel.setBounds(area.removeFromTop(22));

    // Two-position toggle (This Track | All Tracks) under the title.
    auto tabs = area.removeFromTop(26);
    mThisTrackTab.setBounds(tabs.removeFromLeft(tabs.getWidth() / 2).reduced(1));
    mAllTracksTab.setBounds(tabs.reduced(1));
    area.removeFromTop(6);

    if (mMode == Mode::AllTracks) {
        hideThisTrackStack();                // keep single-track widgets off the console
        mConsole.setBounds(area);
        return;                              // console owns the rest of the panel
    }
    mTrackNameLabel.setVisible(true);
    mTrackNameLabel.setBounds(area.removeFromTop(18));
    area.removeFromTop(6);

    // Master volume is pinned to the bottom so it never drifts with the
    // variable-length selected-track stack above it.
    if (mW.masterSlider != nullptr) {
        auto masterArea = area.removeFromBottom(90);
        if (mW.masterLabel) mW.masterLabel->setBounds(masterArea.removeFromTop(18));
        mW.masterSlider->setBounds(masterArea);
        area.removeFromBottom(8);
    }

    // Selected-track controls, top-down. Each pair self-skips when its widget
    // is hidden (MainComponent drives that via updateParamsPanel), matching the
    // old right param strip's "if visible" gating.
    layoutPair(area, mW.volumeLabel,     mW.volumeSlider,    18, 46);
    layoutPair(area, mW.instrumentLabel, mW.instrumentCombo, 16, 24);
    layoutPair(area, mW.presetLabel,     mW.presetCombo,     16, 24);
    layoutPair(area, mW.waveLabel,       mW.waveCombo,       16, 24);
    layoutPair(area, mW.attackLabel,     mW.attackSlider,    15, 18);
    layoutPair(area, mW.decayLabel,      mW.decaySlider,     15, 18);
    layoutPair(area, mW.sustainLabel,    mW.sustainSlider,   15, 18);
    layoutPair(area, mW.releaseLabel,    mW.releaseSlider,   15, 18);
    if (mW.editRegionButton != nullptr && mW.editRegionButton->isVisible()) {
        mW.editRegionButton->setBounds(area.removeFromTop(24));
        area.removeFromTop(6);
    }

    // Per-track routing (owned by MainComponent, reparented in for the
    // selection). Positioned only when set (non-null).
    layoutPair(area, &mPanLabel,    mPan,    15, 20);
    layoutPair(area, &mInsertLabel, mInsert, 15, 24);
    layoutPair(area, &mInputLabel,  mInput,  15, 24);
}

} // namespace MusiqueBox
