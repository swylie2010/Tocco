#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <engine/PitchAnalyzer.h>
#include <theory/MusicTheory.h>
#include <memory>
#include <string>
#include <vector>

namespace MusiqueBox {

class PitchEditorComponent : public juce::Component,
                             public juce::Slider::Listener,
                             public juce::Button::Listener {
public:
    PitchEditorComponent(ProjectState& project, UndoStack& undoStack, std::function<void()> onCloseCallback);
    ~PitchEditorComponent() override;

    void setRegion(const std::string& trackId, const std::string& regionId);
    void analyzePitchAsync();

    void paint(juce::Graphics& g) override;
    void resized() override;
    void sliderValueChanged(juce::Slider* slider) override;
    void buttonClicked(juce::Button* button) override;

    void mouseDown(const juce::MouseEvent& event) override;
    void mouseDrag(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;

    // Public test & inspection helpers
    const PitchProfile& getProfile() const { return mProfile; }
    void setCorrectionStrength(float strengthPct) { mCorrectionStrengthSlider.setValue(strengthPct); }
    void setVibratoControl(float vibrato) { mVibratoSlider.setValue(vibrato); }
    void quantizeToScale();
    std::string applyTuningAndCreateTake();
    bool commitProfileEdit();
    void refreshFromProject();
    void showOriginal();
    const std::string& getStatusText() const { return mStatusText; }
    int getSelectedNoteIndex() const { return mSelectedNoteIndex; }
    void setSelectedNoteIndex(int idx) { mSelectedNoteIndex = idx; repaint(); }

private:
    void drawWaveformAndPitch(juce::Graphics& g);
    int findClickedNoteIndex(const juce::Point<float>& pos) const;

    ProjectState& mProject;
    UndoStack& mUndoStack;
    std::function<void()> mOnClose;

    std::string mTrackId;
    std::string mRegionId;
    PitchProfile mProfile;
    bool mIsAnalyzing{false};
    uint64_t mAnalysisRevision{0};
    std::string mAnalysisJob, mStatusText, mAnalyzedPath, mSeenProfileJson;
    int64_t mAnalyzedSize{0}, mAnalyzedModified{0};
    std::shared_ptr<int> mLifetime{std::make_shared<int>(0)};

    int mSelectedNoteIndex{-1};
    bool mIsDraggingNote{false};
    juce::Point<float> mDragStartPos;
    int mDragStartPitch{60};

    // UI Controls
    juce::TextButton mCloseButton{"Close"};
    juce::Slider mCorrectionStrengthSlider;
    juce::Label mStrengthLabel{"Strength", "Strength:"};
    juce::Slider mVibratoSlider;
    juce::Label mVibratoLabel{"Vibrato", "Vibrato:"};
    juce::TextButton mQuantizeScaleButton{"Quantize to Scale"};
    juce::TextButton mApplyButton{"Apply Tuning"};
    juce::TextButton mOriginalButton{"Original"};
    juce::TextButton mCancelButton{"Analyze"};
    juce::ComboBox mTranspose;
    juce::Label mCapability;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PitchEditorComponent)
};

} // namespace MusiqueBox
