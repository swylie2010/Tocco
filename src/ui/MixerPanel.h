/**
 * MixerPanel.h — the interim docked-right-column Mixer view (M2.5 Task 6).
 *
 * The design's main window has ONE 280px right column that swaps between the
 * Loops browser (default) and this Mixer panel. MixerPanel is the interim home
 * for every control the design does NOT put in the left-column track tile:
 *   - the selected track's volume / instrument / preset / wave / ADSR + Edit
 *     (relocated from the retired right param strip, layoutParams), and
 *   - the selected track's pan / insert-FX / input-routing plus master volume
 *     (relocated from the retired bottom mixer strip, layoutMixer).
 *
 * It is a plain vertical stack on a brushed-metal background (skin rule S4 via
 * MetalLookAndFeel::drawMetalPanel). This is NOT the final Mixer design — the
 * real metal Mixer view is the deferred "second pass". What matters here is
 * rule G2: every one of those controls stays reachable.
 *
 * MixerPanel positions widgets but never owns their state or listeners:
 * MainComponent stays the juce listener and drives every value/command (rule
 * S3). The shared "selected track" widgets are reparented in as children so
 * that showing the panel shows them; the per-track routing controls are owned
 * by MainComponent's mTrackMixerControls and reparented in for the selection.
 */
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <state/StateModels.h>
#include <ui/ConsoleView.h>
#include <functional>

#include <ui/InsertSlotListComponent.h>
#include <ui/MasterEqCurveComponent.h>

namespace MusiqueBox {

class DrummerControls;

class MixerPanel : public juce::Component, public juce::TooltipClient {
public:
    /** F68: hovering the master meter says what it measures. */
    juce::String getTooltip() override;
    // The single-instance "selected track" widgets relocated from layoutParams
    // plus master volume from layoutMixer. Grouped so the wiring stays in
    // MainComponent while the geometry lives here. All pointers are non-owning.
    struct Widgets {
        juce::Label*   volumeLabel     = nullptr; juce::Slider*   volumeSlider   = nullptr;
        juce::Label*   instrumentLabel = nullptr; juce::ComboBox* instrumentCombo= nullptr;
        juce::Label*   presetLabel     = nullptr; juce::ComboBox* presetCombo    = nullptr;
        juce::Label*   waveLabel       = nullptr; juce::ComboBox* waveCombo      = nullptr;
        juce::Label*   attackLabel     = nullptr; juce::Slider*   attackSlider   = nullptr;
        juce::Label*   decayLabel      = nullptr; juce::Slider*   decaySlider    = nullptr;
        juce::Label*   sustainLabel    = nullptr; juce::Slider*   sustainSlider  = nullptr;
        juce::Label*   releaseLabel    = nullptr; juce::Slider*   releaseSlider  = nullptr;
        juce::Button*  editRegionButton= nullptr;
        juce::Label*   drummerStyleLabel      = nullptr; juce::ComboBox* drummerStyleCombo     = nullptr;
        juce::Label*   drummerIntensityLabel  = nullptr; juce::Slider*   drummerIntensitySlider = nullptr;
        juce::Label*   drummerComplexityLabel = nullptr; juce::Slider*   drummerComplexitySlider= nullptr;
        juce::Button*  drummerFillButton      = nullptr; juce::Button*   drummerGenerateButton  = nullptr;
        juce::Label*   drummerMeterWarningLabel= nullptr;
        // F65: swing, fills, kit parts and takes -- one block, laid out below the sliders.
        DrummerControls* drummerControls = nullptr;
        // F67: opens a MIDI track's patch controls and arpeggiator in their own window. One
        // row here, because the sidebar does not scroll: a tall block would squeeze the
        // routing controls below it to nothing.
        juce::Button* soundControlsButton = nullptr;
        juce::Button* rigButton = nullptr;            // F70
        juce::Label*   masterLabel     = nullptr; juce::Slider*   masterSlider   = nullptr;
        juce::TextButton* masterMuteButton = nullptr;
        juce::TextButton* masterDimButton  = nullptr;
        juce::TextButton* masterMonoButton = nullptr;
        juce::TextButton* masterClipResetButton = nullptr;
        juce::Label*      masterLoudnessLabel   = nullptr;
        // F33c s3: the door that was missing. ImportReferenceTrackCommand was
        // built, tested and reachable only by an agent -- no control anywhere in
        // the program loaded a reference, so Ref A/B and Match LUFS had nothing
        // to work on and Sowily could not perform the milestone's own gate.
        juce::TextButton* referenceLoadButton    = nullptr;
        juce::TextButton* referenceActiveButton  = nullptr;
        juce::TextButton* referenceMatchButton   = nullptr;
        juce::ComboBox*   masterOutputCombo = nullptr;
        // F33c s1 rule 3: the master's own insert chain, and the preset button
        // beside it. Owned by MainComponent, like every other pointer here.
        InsertSlotListComponent* masterInsertList   = nullptr;
        juce::TextButton*        masterPresetButton = nullptr;
    };

    explicit MixerPanel(const Widgets& w);

    // This Track shows the shared selected-track control stack (above); All
    // Tracks shows the ConsoleView. Toggled via the segmented tabs at the top.
    enum class Mode { ThisTrack, AllTracks };
    void setMode(Mode m);
    Mode mode() const { return mMode; }
    ConsoleView& console() { return mConsole; }

    // Hide every selected-track ("This Track") widget. Called when entering All
    // Tracks mode: those widgets are children of MixerPanel and get raised above
    // the console when MainComponent reparents the per-track routing controls,
    // so an opaque console fill alone can't cover them -- they must be hidden.
    void hideThisTrackStack();

    // Set by MainComponent to updateParamsPanel(): when the user returns to This
    // Track mode, MixerPanel restores the always-visible baseline (name/volume/
    // master) itself and calls this so MainComponent re-derives the correct
    // per-track-type widget visibility it owns (rule S3).
    std::function<void()> onEnterThisTrack;

    MasterEqCurveComponent& masterEqCurve() { return mMasterEqCurveComponent; }

    void updateMasterMeter(float rawPeakL, float rawPeakR, int64_t nowMs);
    void updateCpuMeter(double cpuLoadFraction);
    void clearMasterClip();
    float masterLevelDbForTest() const { return mMasterCurrentLevelDb; }
    float masterPeakHoldDbForTest() const { return mMasterPeakHoldDb; }
    bool isMasterClipLatchedForTest() const { return mMasterClipLatched; }

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;

    // Reflect the selected track in the panel header and relayout. Value and
    // visibility of the shared widgets are driven by MainComponent (S3); this
    // only updates the header label so the user knows whose controls these are.
    void setTrack(const Track& track, bool pluginFailed = false);
    void clearTrack();

    // The selected track's per-track routing controls, owned by MainComponent's
    // mTrackMixerControls and reparented in as children. Pass nullptrs to show
    // no selection. MixerPanel positions them; MainComponent keeps the wiring.
    void setPerTrackControls(juce::Slider* pan, InsertSlotListComponent* insertList, juce::ComboBox* input);

    // Test accessor: the header text set by setTrack()/clearTrack(), so a
    // headless test can assert the panel actually shows whose controls these
    // are (rather than reading juce internals directly).
    juce::String trackNameForTest() const { return mTrackNameLabel.getText(); }

private:
    Widgets mW;
    juce::Label mTitleLabel;
    juce::Label mTrackNameLabel;
    juce::Label mPanLabel;
    juce::Label mInsertLabel;
    juce::Label mMasterInsertLabel;
    juce::Label mInputLabel;
    juce::Label mCpuMeterLabel;
    juce::Slider*   mPan        = nullptr;
    InsertSlotListComponent* mInsertList = nullptr;
    juce::ComboBox* mInput      = nullptr;
    MasterEqCurveComponent mMasterEqCurveComponent;

    float mMasterCurrentLevelDb{-100.0f};
    float mMasterPeakHoldDb{-100.0f};
    int64_t mMasterPeakHoldTimeMs{0};
    bool mMasterClipLatched{false};
    juce::Rectangle<int> mMasterMeterArea;

    // Lay out an optional label + control pair, consuming from the top of area.
    // Skips the row entirely when the control is null or hidden so the stack
    // stays compact (mirrors the old layoutParams "if visible" gating).
    // F33c s1 rule 3: how tall the master insert stack is, and where it goes.
    // Split out so resized() does not grow another twenty lines.
    int masterInsertStackHeight() const;
    void layoutMasterInsertStack(juce::Rectangle<int>& masterArea);

    void layoutPair(juce::Rectangle<int>& area, juce::Label* label,
                    juce::Component* control, int labelH, int controlH);

    Mode mMode{ Mode::ThisTrack };
    juce::TextButton mThisTrackTab{"This Track"};
    juce::TextButton mAllTracksTab{"All Tracks"};
    ConsoleView mConsole;
    void applyMode();                        // show/hide sub-views + retint tabs

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MixerPanel)
};

} // namespace MusiqueBox
