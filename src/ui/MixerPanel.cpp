/**
 * MixerPanel implementation — see MixerPanel.h. A brushed-metal column that
 * stacks the relocated selected-track controls plus master volume. Interim
 * (M2.5 Task 6); the real metal Mixer view is the deferred second pass.
 */
#include <ui/MixerPanel.h>
#include <ui/MetalLookAndFeel.h>
#include <ui/Finish.h>
#include <common/AppLogger.h>

namespace MusiqueBox {

MixerPanel::MixerPanel(const Widgets& w) : mW(w) {
    writeGlobalAppLog("MixerPanel", "Constructor entry");
    mTitleLabel.setText("MIXER", juce::dontSendNotification);
    mTitleLabel.setFont(juce::Font(14.0f, juce::Font::bold));
    mTitleLabel.setJustificationType(juce::Justification::centredLeft);
    addAndMakeVisible(mTitleLabel);

    mTrackNameLabel.setFont(juce::Font(12.0f, juce::Font::bold));
    mTrackNameLabel.setJustificationType(juce::Justification::centredLeft);
    addAndMakeVisible(mTrackNameLabel);

    mPanLabel.setText("Pan", juce::dontSendNotification);
    mInsertLabel.setText("Insert FX", juce::dontSendNotification);
    mInputLabel.setText("Input", juce::dontSendNotification);
    for (auto* l : { &mPanLabel, &mInsertLabel, &mInputLabel }) {
        l->setFont(juce::Font(12.0f));
        addChildComponent(*l); // shown only when a track's routing is set
    }
    writeGlobalAppLog("MixerPanel", "Labels created");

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
    adopt(mW.drummerStyleLabel);      adopt(mW.drummerStyleCombo);
    adopt(mW.drummerIntensityLabel);  adopt(mW.drummerIntensitySlider);
    adopt(mW.drummerComplexityLabel); adopt(mW.drummerComplexitySlider);
    adopt(mW.drummerFillButton);      adopt(mW.drummerGenerateButton);
    adopt(mW.drummerMeterWarningLabel);
    writeGlobalAppLog("MixerPanel", "Adopt completed");

    if (mW.masterLabel)       addAndMakeVisible(*mW.masterLabel);
    if (mW.masterSlider)      addAndMakeVisible(*mW.masterSlider);
    if (mW.masterMuteButton)  addAndMakeVisible(*mW.masterMuteButton);
    if (mW.masterDimButton)   addAndMakeVisible(*mW.masterDimButton);
    if (mW.masterOutputCombo) addAndMakeVisible(*mW.masterOutputCombo);
    writeGlobalAppLog("MixerPanel", "Master controls adopt completed");

    for (auto* tab : { &mThisTrackTab, &mAllTracksTab }) {
        tab->setClickingTogglesState(false);
        tab->getProperties().set("metalStyle", "chip");
        addAndMakeVisible(*tab);
    }
    mThisTrackTab.onClick = [this] { setMode(Mode::ThisTrack); };
    mAllTracksTab.onClick = [this] { setMode(Mode::AllTracks); };
    addChildComponent(mConsole);             // hidden until AllTracks mode
    writeGlobalAppLog("MixerPanel", "Tabs & Console setup done");
    applyMode();
    writeGlobalAppLog("MixerPanel", "Constructor finished successfully");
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
        if (mW.volumeLabel)       mW.volumeLabel->setVisible(true);
        if (mW.volumeSlider)      mW.volumeSlider->setVisible(true);
        if (mW.masterLabel)       mW.masterLabel->setVisible(true);
        if (mW.masterSlider)      mW.masterSlider->setVisible(true);
        if (mW.masterMuteButton)  mW.masterMuteButton->setVisible(true);
        if (mW.masterDimButton)   mW.masterDimButton->setVisible(true);
        if (mW.masterOutputCombo) mW.masterOutputCombo->setVisible(true);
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
        mW.masterMuteButton, mW.masterDimButton, mW.masterOutputCombo,
        &mPanLabel, &mInsertLabel, &mInputLabel,
        mPan, mInsertList, mInput
    };
    for (auto* c : stack) if (c) c->setVisible(false);
}

void MixerPanel::updateMasterMeter(float rawPeakL, float rawPeakR, int64_t nowMs) {
    float peak = std::max(rawPeakL, rawPeakR);
    float targetDb = (peak > 0.00001f) ? juce::Decibels::gainToDecibels(peak) : -100.0f;
    targetDb = std::clamp(targetDb, -100.0f, 6.0f);

    if (targetDb >= 0.0f) {
        mMasterClipLatched = true;
    }

    if (targetDb > mMasterCurrentLevelDb) {
        mMasterCurrentLevelDb = targetDb;
    } else {
        mMasterCurrentLevelDb = mMasterCurrentLevelDb * ChannelStrip::kMeterDecayRate + targetDb * (1.0f - ChannelStrip::kMeterDecayRate);
    }

    if (mMasterCurrentLevelDb > mMasterPeakHoldDb) {
        mMasterPeakHoldDb = mMasterCurrentLevelDb;
        mMasterPeakHoldTimeMs = nowMs;
    } else if (nowMs - mMasterPeakHoldTimeMs > ChannelStrip::kPeakHoldTimeMs) {
        mMasterPeakHoldDb = mMasterCurrentLevelDb;
    }
    repaint(mMasterMeterArea);
}

void MixerPanel::clearMasterClip() {
    mMasterClipLatched = false;
    repaint(mMasterMeterArea);
}

void MixerPanel::mouseDown(const juce::MouseEvent& e) {
    if (mMasterMeterArea.contains(e.getPosition()) && mMasterClipLatched) {
        clearMasterClip();
    }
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

    if (!mMasterMeterArea.isEmpty() && mMode == Mode::ThisTrack) {
        g.setColour(juce::Colours::black.withAlpha(0.6f));
        g.fillRect(mMasterMeterArea);
        g.setColour(f.line.withAlpha(0.5f));
        g.drawRect(mMasterMeterArea, 1);

        juce::Rectangle<int> fillArea = mMasterMeterArea.reduced(2);
        float normVal = (mMasterCurrentLevelDb - (-60.0f)) / (6.0f - (-60.0f));
        normVal = std::clamp(normVal, 0.0f, 1.0f);

        int fillH = static_cast<int>(fillArea.getHeight() * normVal);
        if (fillH > 0) {
            juce::Rectangle<int> levelRect = fillArea.removeFromBottom(fillH);
            juce::ColourGradient grad(
                mMasterClipLatched ? juce::Colours::red : juce::Colours::green,
                static_cast<float>(levelRect.getX()), static_cast<float>(levelRect.getBottom()),
                mMasterClipLatched ? juce::Colours::red : juce::Colours::yellow,
                static_cast<float>(levelRect.getX()), static_cast<float>(levelRect.getY()), false);
            g.setGradientFill(grad);
            g.fillRect(levelRect);
        }

        float normPeak = (mMasterPeakHoldDb - (-60.0f)) / (6.0f - (-60.0f));
        normPeak = std::clamp(normPeak, 0.0f, 1.0f);
        int peakY = mMasterMeterArea.getBottom() - 2 - static_cast<int>((mMasterMeterArea.getHeight() - 4) * normPeak);
        g.setColour(mMasterClipLatched ? juce::Colours::red : juce::Colours::white);
        g.drawHorizontalLine(peakY, static_cast<float>(mMasterMeterArea.getX() + 2), static_cast<float>(mMasterMeterArea.getRight() - 2));

        if (mMasterClipLatched) {
            g.setColour(juce::Colours::red);
            g.fillRect(mMasterMeterArea.getX() + 2, mMasterMeterArea.getY() + 2, mMasterMeterArea.getWidth() - 4, 4);
        }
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

void MixerPanel::setPerTrackControls(juce::Slider* pan, InsertSlotListComponent* insertList, juce::ComboBox* input) {
    mPan = pan;
    mInsertList = insertList;
    mInput = input;
    mPanLabel.setVisible(pan != nullptr);
    mInsertLabel.setVisible(insertList != nullptr);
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

    // Master volume and routing are pinned to the bottom.
    if (mW.masterSlider != nullptr) {
        auto masterArea = area.removeFromBottom(115);
        if (mW.masterLabel) mW.masterLabel->setBounds(masterArea.removeFromTop(18));

        auto topRow = masterArea.removeFromTop(24);
        int comboW = topRow.getWidth() / 2;
        if (mW.masterOutputCombo && mW.masterOutputCombo->isVisible()) {
            mW.masterOutputCombo->setBounds(topRow.removeFromLeft(comboW).reduced(1));
        }
        int btnW = topRow.getWidth() / 2;
        if (mW.masterMuteButton && mW.masterMuteButton->isVisible()) {
            mW.masterMuteButton->setBounds(topRow.removeFromLeft(btnW).reduced(1));
        }
        if (mW.masterDimButton && mW.masterDimButton->isVisible()) {
            mW.masterDimButton->setBounds(topRow.reduced(1));
        }
        masterArea.removeFromTop(4);

        auto sliderAndMeter = masterArea;
        mMasterMeterArea = sliderAndMeter.removeFromRight(14);
        mW.masterSlider->setBounds(sliderAndMeter);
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
    layoutPair(area, mW.drummerStyleLabel,      mW.drummerStyleCombo,     16, 24);
    layoutPair(area, mW.drummerIntensityLabel,  mW.drummerIntensitySlider, 15, 18);
    layoutPair(area, mW.drummerComplexityLabel, mW.drummerComplexitySlider,15, 18);
    if (mW.drummerFillButton != nullptr && mW.drummerFillButton->isVisible()) {
        auto btnRow = area.removeFromTop(24);
        int halfW = (btnRow.getWidth() - 4) / 2;
        mW.drummerFillButton->setBounds(btnRow.removeFromLeft(halfW));
        if (mW.drummerGenerateButton != nullptr && mW.drummerGenerateButton->isVisible()) {
            btnRow.removeFromLeft(4);
            mW.drummerGenerateButton->setBounds(btnRow);
        }
        area.removeFromTop(4);
    } else if (mW.drummerGenerateButton != nullptr && mW.drummerGenerateButton->isVisible()) {
        mW.drummerGenerateButton->setBounds(area.removeFromTop(24));
        area.removeFromTop(4);
    }
    if (mW.drummerMeterWarningLabel != nullptr && mW.drummerMeterWarningLabel->isVisible()) {
        mW.drummerMeterWarningLabel->setBounds(area.removeFromTop(16));
        area.removeFromTop(4);
    }

    // Per-track routing (owned by MainComponent, reparented in for the
    // selection). Positioned only when set (non-null).
    layoutPair(area, &mPanLabel,    mPan,    15, 20);

    if (mInsertList != nullptr && mInsertList->isVisible()) {
        if (mInsertLabel.isVisible()) mInsertLabel.setBounds(area.removeFromTop(15));
        int optH = mInsertList->getOptimalHeight();
        mInsertList->setBounds(area.removeFromTop(optH));
        area.removeFromTop(4);
    }

    layoutPair(area, &mInputLabel,  mInput,  15, 24);
}

} // namespace MusiqueBox
