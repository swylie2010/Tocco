/**
 * ListenPanel.h — GUI perception panel for audio measurements (F26: The Harness Can Hear)
 *
 * Displays peak dBFS, RMS, silence status, clipping count, sample/beat duration,
 * pitch / tonal centre, and spectral flatness for the selected beat range or mix.
 */
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <engine/AudioMeasurements.h>

namespace MusiqueBox {

class ListenPanel : public juce::Component, public juce::Button::Listener {
public:
    ListenPanel(ProjectState& project, AudioEngine& engine);
    ~ListenPanel() override = default;

    void resized() override;
    void paint(juce::Graphics& g) override;
    void buttonClicked(juce::Button* button) override;

    void updateMeasurements(double startBeat, double endBeat, const std::string& targetTrackId = "");

    std::function<void(double startBeat, double endBeat)> onCritiqueRequested;

private:
    ProjectState& mProject;
    AudioEngine& mEngine;

    juce::TextButton mMeasureButton{"Listen / Measure"};
    juce::TextButton mCritiqueButton{"Critique Range (AI)"};
    juce::TextButton mVerifyButton{"Verify Range"};
    juce::Label mRangeLabel;
    juce::Label mPeakLabel;
    juce::Label mRmsLabel;
    juce::Label mSilenceLabel;
    juce::Label mClippingLabel;
    juce::Label mTonalCentreLabel;
    juce::Label mFlatnessLabel;
    juce::Label mDescriptionLabel;

    AudioMeasurements mCurrentMeasurements;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ListenPanel)
};

} // namespace MusiqueBox
