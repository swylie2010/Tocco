/**
 * ListenPanel.cpp — GUI perception panel implementation
 */
#include "ui/ListenPanel.h"

namespace MusiqueBox {

ListenPanel::ListenPanel(ProjectState& project, AudioEngine& engine)
    : mProject(project), mEngine(engine) {
    addAndMakeVisible(mMeasureButton);
    mMeasureButton.addListener(this);

    addAndMakeVisible(mCritiqueButton);
    mCritiqueButton.addListener(this);

    addAndMakeVisible(mVerifyButton);
    mVerifyButton.addListener(this);

    auto setupLabel = [this](juce::Label& lbl, const juce::String& text) {
        lbl.setText(text, juce::dontSendNotification);
        lbl.setFont(juce::Font(12.0f, juce::Font::bold));
        lbl.setColour(juce::Label::textColourId, juce::Colours::lightgrey);
        addAndMakeVisible(lbl);
    };

    setupLabel(mRangeLabel, "Range: 0.0 - 4.0 beats");
    setupLabel(mPeakLabel, "Peak: -120.0 dBFS");
    setupLabel(mRmsLabel, "RMS: -120.0 dBFS");
    setupLabel(mSilenceLabel, "Status: Silent");
    setupLabel(mClippingLabel, "Clipping: 0 samples");
    setupLabel(mTonalCentreLabel, "Tonal Centre: Unpitched");
    setupLabel(mFlatnessLabel, "Spectral Flatness: 0.000");
    setupLabel(mDescriptionLabel, "bars 0.0-4.0 (mix): silent");
}

void ListenPanel::paint(juce::Graphics& g) {
    g.fillAll(juce::Colour(0xff222226));
    g.setColour(juce::Colour(0xff44444c));
    g.drawRect(getLocalBounds(), 1);
    
    g.setColour(juce::Colours::white);
    g.setFont(14.0f);
    g.drawText("PERCEPTION / LISTEN PANEL", 10, 8, getWidth() - 20, 20, juce::Justification::left);
}

void ListenPanel::resized() {
    int y = 35;
    int h = 22;
    int w = getWidth() - 20;

    mMeasureButton.setBounds(10, y, 120, 26);
    mCritiqueButton.setBounds(135, y, 130, 26);
    mVerifyButton.setBounds(270, y, 110, 26);
    mRangeLabel.setBounds(390, y, juce::jmax(10, w - 390), 26);
    y += 32;

    mPeakLabel.setBounds(10, y, w, h); y += h;
    mRmsLabel.setBounds(10, y, w, h); y += h;
    mSilenceLabel.setBounds(10, y, w, h); y += h;
    mClippingLabel.setBounds(10, y, w, h); y += h;
    mTonalCentreLabel.setBounds(10, y, w, h); y += h;
    mFlatnessLabel.setBounds(10, y, w, h); y += h;
    y += 5;
    mDescriptionLabel.setBounds(10, y, w, 36);
}

void ListenPanel::buttonClicked(juce::Button* button) {
    if (button == &mMeasureButton) {
        updateMeasurements(0.0, 4.0, "");
    } else if (button == &mCritiqueButton) {
        if (onCritiqueRequested) {
            onCritiqueRequested(0.0, 4.0);
        }
    } else if (button == &mVerifyButton) {
        VerifyRangeCommand cmd(0.0, 4.0);
        cmd.execute(mProject);
    }
}

void ListenPanel::updateMeasurements(double startBeat, double endBeat, const std::string& targetTrackId) {
    RenderRangeToBufferCommand cmd(startBeat, endBeat, 44100, targetTrackId);
    if (cmd.execute(mProject)) {
        mCurrentMeasurements = AudioMeasurementCalculator::compute(cmd.getBuffer(), 44100, endBeat - startBeat);
        
        mRangeLabel.setText("Range: " + juce::String(startBeat, 1) + " - " + juce::String(endBeat, 1) + " beats", juce::dontSendNotification);
        mPeakLabel.setText("Peak: " + juce::String(mCurrentMeasurements.peakDbFS, 1) + " dBFS", juce::dontSendNotification);
        mRmsLabel.setText("RMS: " + juce::String(mCurrentMeasurements.rmsDbFS, 1) + " dBFS", juce::dontSendNotification);
        
        if (mCurrentMeasurements.silent) {
            mSilenceLabel.setText("Status: SILENT", juce::dontSendNotification);
            mSilenceLabel.setColour(juce::Label::textColourId, juce::Colours::tomato);
        } else {
            mSilenceLabel.setText("Status: ACTIVE / SOUNDED", juce::dontSendNotification);
            mSilenceLabel.setColour(juce::Label::textColourId, juce::Colours::lightgreen);
        }

        mClippingLabel.setText("Clipping: " + juce::String(static_cast<int64_t>(mCurrentMeasurements.clippingCount)) + " samples", juce::dontSendNotification);
        mTonalCentreLabel.setText("Tonal Centre: " + juce::String(mCurrentMeasurements.tonalCentre) + " (" + juce::String(mCurrentMeasurements.pitchHz, 1) + " Hz)", juce::dontSendNotification);
        mFlatnessLabel.setText("Spectral Flatness: " + juce::String(mCurrentMeasurements.spectralFlatness, 3), juce::dontSendNotification);

        std::string descStr = mCurrentMeasurements.describe(startBeat, endBeat, targetTrackId.empty() ? "mix" : targetTrackId);
        mDescriptionLabel.setText(descStr, juce::dontSendNotification);
    }
}

} // namespace MusiqueBox
