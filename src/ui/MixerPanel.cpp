/**
 * MixerPanel implementation — see MixerPanel.h. A brushed-metal column that
 * stacks the relocated selected-track controls plus master volume. Interim
 * (M2.5 Task 6); the real metal Mixer view is the deferred second pass.
 * F33c s1 rule 3: the master strip now carries its own insert list and a
 * "Master Preset" button. MainComponent owns and wires both; this file gives
 * them somewhere to be.
 */
#include <state/MixReport.h>   // F68: what the master meter measures
#include <ui/MixerPanel.h>
#include <ui/DrummerControls.h>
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

    mCpuMeterLabel.setText("CPU: 0%", juce::dontSendNotification);
    mCpuMeterLabel.setFont(juce::Font(11.0f, juce::Font::bold));
    mCpuMeterLabel.setColour(juce::Label::textColourId, juce::Colours::lightgrey);
    mCpuMeterLabel.setJustificationType(juce::Justification::centredRight);
    addAndMakeVisible(mCpuMeterLabel);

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
    adopt(mW.drummerControls);
    adopt(mW.soundControlsButton);
    adopt(mW.rigButton);   // F70
    writeGlobalAppLog("MixerPanel", "Adopt completed");

    if (mW.masterLabel)              addAndMakeVisible(*mW.masterLabel);
    if (mW.masterSlider)             addAndMakeVisible(*mW.masterSlider);
    if (mW.masterMuteButton)         addAndMakeVisible(*mW.masterMuteButton);
    if (mW.masterDimButton)          addAndMakeVisible(*mW.masterDimButton);
    if (mW.masterMonoButton)         addAndMakeVisible(*mW.masterMonoButton);
    if (mW.masterClipResetButton)    addAndMakeVisible(*mW.masterClipResetButton);
    if (mW.masterLoudnessLabel)      addAndMakeVisible(*mW.masterLoudnessLabel);
    if (mW.referenceLoadButton)       addAndMakeVisible(*mW.referenceLoadButton);
    if (mW.referenceActiveButton)     addAndMakeVisible(*mW.referenceActiveButton);
    if (mW.referenceMatchButton)      addAndMakeVisible(*mW.referenceMatchButton);
    if (mW.masterOutputCombo)        addAndMakeVisible(*mW.masterOutputCombo);
    if (mW.masterInsertList)         addAndMakeVisible(*mW.masterInsertList);
    if (mW.masterPresetButton) {
        // The panel owns how a control READS, MainComponent owns what it does
        // (rule S3). Naming it here is also what makes the manifest entry
        // "Master Preset" -> MixerPanel.cpp true rather than approximately true.
        mW.masterPresetButton->setButtonText("Master Preset");
        addAndMakeVisible(*mW.masterPresetButton);
    }
    mMasterInsertLabel.setText("Master Inserts", juce::dontSendNotification);
    mMasterInsertLabel.setFont(juce::Font(12.0f));
    addAndMakeVisible(mMasterInsertLabel);
    addAndMakeVisible(mMasterEqCurveComponent);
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
        if (mW.volumeLabel)            mW.volumeLabel->setVisible(true);
        if (mW.volumeSlider)           mW.volumeSlider->setVisible(true);
        if (mW.masterLabel)            mW.masterLabel->setVisible(true);
        if (mW.masterSlider)           mW.masterSlider->setVisible(true);
        if (mW.masterMuteButton)       mW.masterMuteButton->setVisible(true);
        if (mW.masterDimButton)        mW.masterDimButton->setVisible(true);
        if (mW.masterMonoButton)       mW.masterMonoButton->setVisible(true);
        if (mW.masterClipResetButton)  mW.masterClipResetButton->setVisible(true);
        if (mW.masterLoudnessLabel)    mW.masterLoudnessLabel->setVisible(true);
        if (mW.referenceLoadButton)     mW.referenceLoadButton->setVisible(true);
        if (mW.referenceActiveButton)   mW.referenceActiveButton->setVisible(true);
        if (mW.referenceMatchButton)    mW.referenceMatchButton->setVisible(true);
        if (mW.masterOutputCombo)      mW.masterOutputCombo->setVisible(true);
        if (mW.masterInsertList)       mW.masterInsertList->setVisible(true);
        if (mW.masterPresetButton)     mW.masterPresetButton->setVisible(true);
        mMasterInsertLabel.setVisible(true);
        mMasterEqCurveComponent.setVisible(true);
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
        mW.masterMuteButton, mW.masterDimButton, mW.masterMonoButton,
        mW.masterClipResetButton, mW.masterLoudnessLabel,
        mW.referenceLoadButton, mW.referenceActiveButton, mW.referenceMatchButton, mW.masterOutputCombo,
        mW.masterInsertList, mW.masterPresetButton, &mMasterInsertLabel,
        &mPanLabel, &mInsertLabel, &mInputLabel,
        mPan, mInsertList, mInput,
        &mMasterEqCurveComponent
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

void MixerPanel::updateCpuMeter(double cpuLoadFraction) {
    int percent = static_cast<int>(std::round(std::clamp(cpuLoadFraction, 0.0, 1.0) * 100.0));
    mCpuMeterLabel.setText("CPU: " + juce::String(percent) + "%", juce::dontSendNotification);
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
    for (auto* l : { &mPanLabel, &mInsertLabel, &mInputLabel, &mMasterInsertLabel }) {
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

/** How much room the master insert stack needs: its label, the slot list at
    whatever height its rows ask for, and the preset button under it. Zero when
    MainComponent has not handed the panel a list -- a headless test, or the
    All Tracks mode. */
int MixerPanel::masterInsertStackHeight() const {
    if (mW.masterInsertList == nullptr || !mW.masterInsertList->isVisible()) return 0;
    int h = 15 + mW.masterInsertList->getOptimalHeight() + 4;
    if (mW.masterPresetButton != nullptr && mW.masterPresetButton->isVisible()) h += 22 + 4;
    return h;
}

/** Label, slot list, preset button -- top-down, off the top of the master area,
    so the master's own chain sits directly under the word MASTER. */
void MixerPanel::layoutMasterInsertStack(juce::Rectangle<int>& masterArea) {
    if (mW.masterInsertList == nullptr || !mW.masterInsertList->isVisible()) return;
    mMasterInsertLabel.setBounds(masterArea.removeFromTop(15));
    mW.masterInsertList->setBounds(masterArea.removeFromTop(mW.masterInsertList->getOptimalHeight()));
    masterArea.removeFromTop(4);
    if (mW.masterPresetButton != nullptr && mW.masterPresetButton->isVisible()) {
        mW.masterPresetButton->setBounds(masterArea.removeFromTop(22));
        masterArea.removeFromTop(4);
    }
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
    auto titleArea = area.removeFromTop(22);
    mTitleLabel.setBounds(titleArea.removeFromLeft(std::max(0, titleArea.getWidth() - 70)));
    mCpuMeterLabel.setBounds(titleArea);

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

    // Master volume, EQ curve, reference track & monitoring controls pinned to bottom.
    if (mW.masterSlider != nullptr) {
        auto masterArea = area.removeFromBottom(220 + masterInsertStackHeight());
        if (mW.masterLabel) mW.masterLabel->setBounds(masterArea.removeFromTop(18));

        layoutMasterInsertStack(masterArea);

        // Master EQ Curve
        if (mMasterEqCurveComponent.isVisible()) {
            mMasterEqCurveComponent.setBounds(masterArea.removeFromTop(55).reduced(1));
            masterArea.removeFromTop(4);
        }

        // Row 1: OutputCombo, Mute, Dim, Mono
        auto row1 = masterArea.removeFromTop(26); // 24px targets after the 1px inset
        int itemW1 = row1.getWidth() / 4;
        if (mW.masterOutputCombo && mW.masterOutputCombo->isVisible()) {
            mW.masterOutputCombo->setBounds(row1.removeFromLeft(itemW1).reduced(1));
        }
        if (mW.masterMuteButton && mW.masterMuteButton->isVisible()) {
            mW.masterMuteButton->setBounds(row1.removeFromLeft(itemW1).reduced(1));
        }
        if (mW.masterDimButton && mW.masterDimButton->isVisible()) {
            mW.masterDimButton->setBounds(row1.removeFromLeft(itemW1).reduced(1));
        }
        if (mW.masterMonoButton && mW.masterMonoButton->isVisible()) {
            mW.masterMonoButton->setBounds(row1.reduced(1));
        }
        masterArea.removeFromTop(4);

        // Row 2: Ref A/B, Match LUFS, Loudness readout, Clip Reset
        auto row2 = masterArea.removeFromTop(26);
        int itemW2 = row2.getWidth() / 4;
        if (mW.referenceActiveButton && mW.referenceActiveButton->isVisible()) {
            mW.referenceActiveButton->setBounds(row2.removeFromLeft(itemW2).reduced(1));
        }
        if (mW.referenceMatchButton && mW.referenceMatchButton->isVisible()) {
            mW.referenceMatchButton->setBounds(row2.removeFromLeft(itemW2).reduced(1));
        }
        if (mW.masterLoudnessLabel && mW.masterLoudnessLabel->isVisible()) {
            mW.masterLoudnessLabel->setBounds(row2.removeFromLeft(itemW2).reduced(1));
        }
        if (mW.masterClipResetButton && mW.masterClipResetButton->isVisible()) {
            mW.masterClipResetButton->setBounds(row2.reduced(1));
        }
        masterArea.removeFromTop(4);

        // Row 3: load a reference song. A row of its own, full width, because
        // squeezing a fifth control into row 2 would shrink all five -- and the
        // label has to be readable enough to say what the thing IS to somebody
        // who has never used a reference track.
        if (mW.referenceLoadButton && mW.referenceLoadButton->isVisible()) {
            mW.referenceLoadButton->setBounds(masterArea.removeFromTop(26).reduced(1));
            masterArea.removeFromTop(4);
        }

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
    if (mW.soundControlsButton != nullptr && mW.soundControlsButton->isVisible()) {   // F67
        mW.soundControlsButton->setBounds(area.removeFromTop(26));
        area.removeFromTop(6);
    }
    if (mW.rigButton != nullptr && mW.rigButton->isVisible()) {   // F70: audio tracks only
        mW.rigButton->setBounds(area.removeFromTop(26));
        area.removeFromTop(6);
    }
    layoutPair(area, mW.drummerStyleLabel,      mW.drummerStyleCombo,     16, 24);
    layoutPair(area, mW.drummerIntensityLabel,  mW.drummerIntensitySlider, 15, 18);
    layoutPair(area, mW.drummerComplexityLabel, mW.drummerComplexitySlider,15, 18);
    if (mW.drummerControls != nullptr && mW.drummerControls->isVisible()) {
        mW.drummerControls->setBounds(area.removeFromTop(mW.drummerControls->preferredHeight()));
        area.removeFromTop(4);
    }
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

juce::String MixerPanel::getTooltip() {
    return mMasterMeterArea.contains(getMouseXYRelative()) ? juce::String(kMasterMeterTap) : juce::String();
}

} // namespace MusiqueBox
