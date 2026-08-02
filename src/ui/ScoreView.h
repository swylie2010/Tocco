#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <state/StateModels.h>
#include <vrv/toolkit.h>
#include <memory>
#include <string>

namespace MusiqueBox {

class ScoreView : public juce::Component, public juce::ComboBox::Listener, public juce::Slider::Listener {
public:
    ScoreView(ProjectState& project, std::function<void()> onCloseCallback);
    ~ScoreView() override;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void visibilityChanged() override;

    void refreshScore();
    void printScore();

    // Listener callbacks
    void comboBoxChanged(juce::ComboBox* comboBox) override;
    void sliderValueChanged(juce::Slider* slider) override;
    void sliderDragStarted(juce::Slider* slider) override {}
    void sliderDragEnded(juce::Slider* slider) override;

private:
    void updatePageLabel();
    void loadVerovio();
    void renderCurrentPage();

    ProjectState& mProject;
    std::function<void()> mOnClose;

    std::unique_ptr<vrv::Toolkit> mToolkit;
    bool mVerovioLoaded = false;
    std::string mCurrentSvg;
    std::unique_ptr<juce::Drawable> mCurrentDrawable;

    int mCurrentPage = 1;
    int mTotalPages = 1;
    double mZoomScale = 40.0; // Verovio scale option (default ~40)
    std::string mSelectedTrackId = ""; // empty = all tracks

    // UI elements
    juce::TextButton mCloseButton{ "Close" };
    juce::TextButton mPrintButton{ "Print" };
    juce::TextButton mPrevPageButton{ "<" };
    juce::TextButton mNextPageButton{ ">" };
    juce::Label mPageLabel;
    juce::ComboBox mTrackSelector;
    juce::Slider mZoomSlider;
    juce::Label mZoomLabel;
    
    std::unique_ptr<juce::FileChooser> mFileChooser;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ScoreView)
};

} // namespace MusiqueBox
