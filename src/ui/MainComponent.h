/**
 * MainComponent provides the primary GUI window design for MusiqueBox,
 * hosting transport controls, track management buttons, fader sliders,
 * and binding directly to default audio hardware.
 */
#pragma once
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <state/StateModels.h>
#include <state/StalenessEvaluator.h>
#include <engine/AudioEngine.h>
#include <state/UndoStack.h>
#include <ui/PianoRollEditor.h>
#include <ui/TimelineTransform.h>
#include <ui/LayoutMetrics.h>
#include <ui/LoopBrowserPanel.h>
#include <ui/MixerPanel.h>
#include <ui/TrackHeaderComponent.h>
#include <ui/Finish.h>
#include <ui/MetalLookAndFeel.h>
#include <ui/LcdDisplay.h>
#include <ui/MetalStatusBar.h>
#include <ui/JobTrayPanel.h>
#include <ui/AppMenuBarModel.h>
#include <ui/KeyboardComponent.h>
#include <ui/ScoreView.h>
#include <agent/GuestServiceClient.h>
#include <memory>
#include <map>



namespace MusiqueBox {

class HelpContentComponent : public juce::Component {
public:
    HelpContentComponent();
    void paint(juce::Graphics& g) override;
private:
    void drawPanelsHelp(juce::Graphics& g, juce::Rectangle<int> area);
    void drawShortcutRows(juce::Graphics& g, juce::Rectangle<int> area);
    std::vector<std::pair<std::string, std::string>> keyboardShortcutList() const;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(HelpContentComponent)
};

class HelpWindow : public juce::DocumentWindow {
public:
    HelpWindow(const juce::String& name, std::function<void()> onCloseCallback)
        : DocumentWindow(name, juce::Colour(0xff12131c), DocumentWindow::allButtons),
          mOnClose(onCloseCallback) {
        setUsingNativeTitleBar(true);
        setResizable(true, true);
    }

    void closeButtonPressed() override {
        if (mOnClose) mOnClose();
    }
private:
    std::function<void()> mOnClose;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(HelpWindow)
};

class PluginWindow : public juce::DocumentWindow {
public:
    PluginWindow(const juce::String& name, std::function<void()> onCloseCallback)
        : DocumentWindow(name, juce::Colour(0xff12131c), DocumentWindow::allButtons),
          mOnClose(onCloseCallback) {
        setUsingNativeTitleBar(true);
        setResizable(true, true);
    }

    void closeButtonPressed() override {
        if (mOnClose) mOnClose();
    }
private:
    std::function<void()> mOnClose;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PluginWindow)
};


// A Viewport that deliberately refuses the mouse wheel. The arrange view keeps
// the single source of truth for vertical scroll (mVerticalScrollY); if this
// viewport also scrolled itself, the tiles and the arrange rows would drift
// apart. Returning false lets the wheel event bubble up to
// MainComponent::mouseWheelMove, which moves both together (rule G3).
class NonScrollingViewport : public juce::Viewport {
public:
    // Skip Viewport's own wheel handling and defer to Component's default, which
    // passes the event up to the parent (MainComponent). That keeps the arrange
    // view the single source of truth for vertical scroll (mVerticalScrollY).
    void mouseWheelMove(const juce::MouseEvent& e,
                        const juce::MouseWheelDetails& wheel) override {
        juce::Component::mouseWheelMove(e, wheel);
    }
};

class PlayheadComponent : public juce::Component {
public:
    PlayheadComponent() {
        setInterceptsMouseClicks(false, false);
    }
    
    void paint(juce::Graphics& g) override {
        const Finish& f = MetalLookAndFeel::activeFinish(*this);
        float playheadX = 5.0f;
        float top = 0.0f;
        float bottom = static_cast<float>(getHeight());
        
        g.setColour(f.glow.withAlpha(0.25f));
        g.fillRect(playheadX - 1.5f, top, 3.0f, bottom - top);
        g.setColour(f.glow);
        g.drawVerticalLine(static_cast<int>(playheadX), top, bottom);
        juce::Path tri;
        tri.addTriangle(playheadX - 5.0f, top, playheadX + 5.0f, top, playheadX, top + 7.0f);
        g.fillPath(tri);
    }
private:
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PlayheadComponent)
};

class MainComponent : public juce::Component,
                      public juce::Button::Listener,
                      public juce::Slider::Listener,
                      public juce::ComboBox::Listener,
                      public juce::Timer,
                      public juce::AudioIODeviceCallback,
                      public juce::MidiInputCallback,
                      public juce::FileDragAndDropTarget,
                      public juce::DragAndDropTarget,
                      public juce::DragAndDropContainer,
                      public MusiqueBox::GuestServiceClientListener {
public:
    MainComponent(ProjectState& project, AudioEngine& engine, UndoStack& undoStack);
    ~MainComponent() override;

    void triggerExit();
    
    // --- GuestServiceClientListener overrides ---
    void onJobProgress(const std::string& jobId, float fraction, const std::string& stage) override;
    void onJobFinished(const std::string& jobId, const std::string& audioFile, const std::string& trackId, double startBeat, double lengthBeats) override;
    void onJobFailed(const std::string& jobId, const std::string& reason) override;
    void onJobCancelled(const std::string& jobId) override;
    void onGuestStatusChanged(bool isAlive) override;
    void askToGenerateVoiceFromRegion(const std::string& sourceMidiRegionId);
    void checkTruncationAndGenerate(const std::string& audioTrackId, double sb, double lb, int p, const std::string& midiTrackId, const std::string& midiRegionId);
    void startSvsGenerationExplicit(const std::string& trackId, double startBeat, double lengthBeats, int pitch, const std::string& sourceMidiTrackId, const std::string& sourceMidiRegionId);
    void showToolbarGenerateDialog();
    void gatherSvsOptions(std::vector<std::pair<std::string, std::string>>& midiOptions, std::vector<std::string>& audioTrackIds, juce::StringArray& audioItems);
    void regenerateVocalTake(const std::string& regionId, bool fromCurrentNotes);
    bool executeCommandWithGUIFeedback(std::unique_ptr<Command> cmd);

    void updateMidiDevices();
    void createNewProject();
    void openProject();
    void openProjectFile(const std::string& path);
    bool saveProject();
    bool saveProjectAs();
    void loadProjectFromFile(const juce::File& file);
    double getBeatForX(float x) const;

     juce::String getFlashMessage() const { return mFlashMessage; }
     int getFlashMessageTicks() const { return mFlashMessageTicks; }
     juce::TextButton& getPlayButton() { return mPlayButton; }
     juce::TextButton& getStopButton() { return mStopButton; }
     juce::TextButton& getAddTrackButton() { return mAddTrackButton; }
     juce::TextButton& getAddAudioTrackButton() { return mAddAudioTrackButton; }
     juce::TextButton& getRecordButton() { return mRecordButton; }
     juce::TextButton& getMetronomeButton() { return mMetronomeButton; }
     juce::TextButton& getCountInButton() { return mCountInButton; }
     juce::TextButton& getAudioSettingsButton() { return mAudioSettingsButton; }
     juce::TextButton& getCalibrateButton() { return mCalibrateButton; }
     juce::Slider& getManualLatencySlider() { return mManualLatencySlider; }
     juce::Slider& getTempoSlider() { return mTempoSlider; }
     juce::Slider& getVolumeSlider() { return mVolumeSlider; }
     juce::AudioDeviceManager* getDeviceManagerPtr() { return mDeviceManager.get(); }
     juce::AudioDeviceManager& getDeviceManager() { return *mDeviceManager; }
     juce::TextButton& getAutomationButton() { return mAutomationButton; }
     juce::ComboBox& getAutomationParamCombo() { return mAutomationParamCombo; }
     juce::ComboBox* getTrackInputCombo(const std::string& trackId);
     bool isAutomationModeActive() const { return mAutomationMode; }
     void toggleAutomationMode(bool active);
     void updateAutomationParamCombo();
     std::string getActiveAutomationParamId() const;
     float getYForValue(float value, float yPos, const std::string& paramId) const;
     float getValueForY(float y, float yPos, const std::string& paramId) const;
     float getTopBarHeight() const;

    // --- Component Lifecycle ---
    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDoubleClick(const juce::MouseEvent& event) override;
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseDrag(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;
    void mouseMove(const juce::MouseEvent& event) override;
    void mouseWheelMove(const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel) override;

    // --- Listener callbacks ---
    void buttonClicked(juce::Button* button) override;
    void sliderValueChanged(juce::Slider* slider) override;
    void sliderDragStarted(juce::Slider* slider) override;
    void sliderDragEnded(juce::Slider* slider) override;
    void comboBoxChanged(juce::ComboBox* comboBox) override;
    void timerCallback() override;

    // --- AudioIODeviceCallback Implementation ---
    void audioDeviceAboutToStart(juce::AudioIODevice* device) override;
    void audioDeviceIOCallbackWithContext(const float* const* inputChannelData, int numInputChannels,
                                          float* const* outputChannelData, int numOutputChannels,
                                          int numSamples, const juce::AudioIODeviceCallbackContext& context) override;
    void audioDeviceStopped() override;

    // --- Keyboard callbacks ---
    bool keyPressed(const juce::KeyPress& key) override;
    bool keyStateChanged(bool isKeyDown) override;

    // --- FileDragAndDropTarget Implementation ---
    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void fileDragEnter(const juce::StringArray& files, int x, int y) override;
    void fileDragMove(const juce::StringArray& files, int x, int y) override;
    void fileDragExit(const juce::StringArray& files) override;
    void filesDropped(const juce::StringArray& files, int x, int y) override;

    // --- DragAndDropTarget Implementation ---
    bool isInterestedInDragSource(const SourceDetails& dragSourceDetails) override;
    void itemDragEnter(const SourceDetails& dragSourceDetails) override;
    void itemDragMove(const SourceDetails& dragSourceDetails) override;
    void itemDragExit(const SourceDetails& dragSourceDetails) override;
    void itemDropped(const SourceDetails& dragSourceDetails) override;

    // --- MidiInputCallback Implementation ---
    void handleIncomingMidiMessage(juce::MidiInput* source, const juce::MidiMessage& message) override;

    // --- Loop Browser Public Getters for Testing ---
    juce::TextButton& getLoopBrowserButton() { return mLoopBrowserButton; }
    bool isLoopBrowserVisible() const { return mLoopBrowserVisible; }
    bool isHelpOverlayVisible() const { return mHelpWindow != nullptr; }
    LoopBrowserPanel* getLoopBrowserPanel() { return mLoopBrowserPanel.get(); }

    // --- Task 6 right-column test accessors ---
    // The docked Mixer panel that swaps with the Loops browser, and whether it
    // is the visible right column right now. arrangeRightXForTest exposes the
    // private arrange right edge so a headless test can assert the 280 dock.
    MixerPanel* getMixerPanelForTest() { return mMixerPanel.get(); }
    bool mixerPanelVisibleForTest() const { return mMixerPanel && mMixerPanel->isVisible(); }
    juce::TextButton& getMixerToggleButtonForTest() { return mMixerToggleButton; }
    juce::ComboBox& getInstrumentPickerComboForTest() { return mInstrumentPickerCombo; }
    juce::Slider& getMasterVolumeSliderForTest() { return mMasterVolumeSlider; }
    float arrangeRightXForTest() const { return arrangeRightX(); }
    KeyboardComponent* getKeyboardComponentForTest() { return mKeyboardComponent.get(); }
    juce::MidiKeyboardState& getKeyboardStateForTest() { return mKeyboardState; }
    juce::TextButton& getMusicalTypingButtonForTest() { return mMusicalTypingButton; }
    juce::MidiMessageCollector& getMidiCollectorForTest() { return mMidiCollector; }

    // Test accessor: the left-column tile for track `index`, or nullptr if out
    // of range. Lets a headless test assert the column stacks one tile per
    // track without driving JUCE's paint/mouse machinery.
    TrackHeaderComponent* trackHeaderTileForTest(int index) const {
        return (index >= 0 && index < static_cast<int>(mTrackHeaders.size()))
                   ? mTrackHeaders[static_cast<size_t>(index)].get()
                   : nullptr;
    }

    // Test accessor: track `trackIndex`'s per-track pan routing widget (owned
    // by mTrackMixerControls, reparented into the docked Mixer panel by
    // layoutMixerPanelPerTrack for whichever track is active). Lets a headless
    // test assert the widget follows track selection rather than staying
    // wired to whichever track was active when the panel last laid out.
    juce::Slider* panSliderForTest(int trackIndex) const {
        return (trackIndex >= 0 && trackIndex < static_cast<int>(mTrackMixerControls.size()))
                   ? mTrackMixerControls[static_cast<size_t>(trackIndex)].panSlider.get()
                   : nullptr;
    }

    // Mixer second pass Task 4 test accessor: the All Tracks console housed by
    // mMixerPanel, so a headless test can drive a channel strip's fader/pan/
    // mute/solo directly and assert it reaches the same commands the track
    // tiles use, without needing the console visible or the tabs clicked.
    ConsoleView& mixerConsoleForTest() { return mMixerPanel->console(); }

    // --- Task 7 test accessors ---
    // The 7 top-level menu names the always-visible menu bar exposes, and
    // whether a given collectGeometries() id (e.g. "file_btn") is still part
    // of the serialized toolbar geometry -- lets a headless test assert the
    // menu bar is wired up and the standalone File button is really gone,
    // without driving JUCE's popup/mouse machinery.
    juce::StringArray menuBarNamesForTest() const {
        return mMenuBarModel ? mMenuBarModel->getMenuBarNames() : juce::StringArray();
    }
    bool toolbarHasControlForTest(const std::string& id) {
        auto geom = collectGeometries();
        return geom.find(id) != geom.end();
    }
    // Drives a specific menu action exactly as if picked from the always-
    // visible menu bar (see AppMenuBarModel::MenuItemId). JUCE's PopupMenu is
    // an async native popup a headless test can't click into, so this is the
    // only way to exercise "menu item X reaches method Y" without a live UI.
    void invokeMenuActionForTest(int topLevelMenuIndex, int menuItemId) {
        if (mMenuBarModel) mMenuBarModel->menuItemSelected(menuItemId, topLevelMenuIndex);
    }

    // --- Plugin Editor Window Management (Milestone F6) ---
    void openPluginEditor(const std::string& trackId, const std::string& pluginId);
    void openBuiltInInsertEditor(const std::string& trackId, const std::string& insertId);
    void closePluginEditor(const std::string& trackId, const std::string& pluginId);
    void closeAllPluginEditors();
    void closePluginEditorsForTrack(const std::string& trackId);
    size_t openPluginWindowCountForTest() const { return mPluginWindows.size(); }
    PluginWindow* getPluginWindowForTest(const std::string& trackId, const std::string& pluginId) const {
        auto key = trackId + ":" + pluginId;
        auto it = mPluginWindows.find(key);
        return (it != mPluginWindows.end()) ? it->second.get() : nullptr;
    }


    // --- UX1 test getters ---
    juce::TextButton& getScissorsButtonForTest() { return mScissorsButton; }
    juce::TextButton& getUndoButtonForTest() { return mUndoButton; }
    juce::TextButton& getRedoButtonForTest() { return mRedoButton; }
    juce::TextButton& getPlayButtonForTest() { return mPlayButton; }
    juce::TextButton& getStopButtonForTest() { return mStopButton; }
    juce::TextButton& getRecordButtonForTest() { return mRecordButton; }
    LcdDisplay& getLcdForTest() { return mLcd; }
    juce::ComboBox& getSnapComboForTest() { return mSnapCombo; }
    juce::TextButton& getMetronomeButtonForTest() { return mMetronomeButton; }
    juce::TextButton& getCountInButtonForTest() { return mCountInButton; }
    juce::TextButton& getMenuButtonForTest() { return mMenuButton; }
    juce::TextButton& getOverflowButtonForTest() { return mOverflowButton; }
    juce::TextButton& getPanelsButtonForTest() { return mPanelsButton; }
    juce::TextButton& getHelpButtonForTest() { return mHelpButton; }
    juce::TextButton& getFinishButtonForTest() { return mFinishButton; }
    juce::TextButton& getAutomationButtonForTest() { return mAutomationButton; }
    juce::TextButton& getLoopBrowserButtonForTest() { return mLoopBrowserButton; }

private:
    void initWidgets();
    void initButtons();
    void initSliders();
    void initSynthSliders();
    void initMenuBar();
    void initTooltips();
    void layoutWidgets();
    void triggerAddTrackCommand();
    void triggerAddAudioTrackCommand();
    void triggerAddDrummerTrackCommand();
    void triggerAddBusTrackCommand();
    void triggerImportFileDialog();
    void triggerExportCommand();
    void triggerExportMidiCommand();
    void triggerExportMusicXmlCommand();
    void drawTrack(juce::Graphics& g, int index, const Track& track);
    juce::Colour trackBaseColor(const Track& track) const;
    void showTrackColorPicker(const std::string& trackId);
    void promptRenameTrack(const std::string& trackId);
    void showRegionContextMenu(Region& r, Track& track, juce::Point<float> pos);
    void handleRegionMenuResult(int result, const std::string& rId, const std::string& trackId);
    void handleRegionMenuResultExtended(int result, const std::string& rId, const std::string& trackId, Region* region);
    void askToRenameRegion(const std::string& rId);
    void showDistributeLyricsDialog(const std::string& rId);
    void showEmptySpaceContextMenu(Track& track, double clickBeat);
    int getTrackIndex(const std::string& trackId) const;
    void drawPlayhead(juce::Graphics& g);
    void drawVerticalScrollbar(juce::Graphics& g);
    
    bool isSupportedFile(const juce::File& file);
    void showPianoRoll(bool show);
    void toggleScoreView();
    void setMainControlsVisible(bool visible);
    void setSidebarVisible(bool visible);
    void toggleBottomControls();
    void setParamsVisible(bool visible);
    void setMixerControlsVisible(bool visible);
    void drawModeBanner(juce::Graphics& g);
    void updateMusicalTypingButtonText();
    bool checkAndExitModes(int keyCode);
    bool handleMusicalTyping(int keyCode);
    void layoutTopBarSingleRow(juce::Rectangle<int> topBarArea);
    void layoutTopBarDoubleRow(juce::Rectangle<int> topBarArea);
    // Task 7: getTopBarHeight() (public, many call sites treat it as "top of
    // body area") now covers the always-visible menu-bar strip PLUS the
    // toolbar row(s) below it. toolbarRowHeight() is just the toolbar-row
    // part (66/100 responsive tiers, unchanged from before this task), which
    // resized() still needs on its own to size layoutTopBar{Single,Double}Row.
    float toolbarRowHeight() const;
    float getMenuBarHeight() const;
    double getRulerBeatSpacing() const;
    void drawRulerTicks(juce::Graphics& g, int topBarHeight, float timelineStartX, float maxTimelineWidth);
    void showHelpWindow();
    void showAboutWindow();
    std::unique_ptr<HelpWindow> mHelpWindow;
    std::map<std::string, std::unique_ptr<PluginWindow>> mPluginWindows;


    // --- References ---
    ProjectState& mProject;
    AudioEngine& mEngine;
    UndoStack& mUndoStack;

    // --- Metal UI skin (roadmap v9 M1) ---
    // Declared before the widgets it paints; released via setLookAndFeel(nullptr)
    // in the destructor so no child ever outlives its LookAndFeel.
    MetalLookAndFeel mMetalLnf;
    LcdDisplay mLcd;
    PlayheadComponent mPlayhead;
    int mCurrentTimerHz{60};
    
    // Slide-away right drawer for narrow screens
    class RightDrawer : public juce::Component {
    public:
        RightDrawer(MainComponent& owner) : mOwner(owner) {}
        void paint(juce::Graphics& g) override;
        void resized() override;
    private:
        MainComponent& mOwner;
    };
    
    RightDrawer mDrawer{*this};
    bool mDrawerOpen{false};
    
    juce::TextButton mMenuButton{"☰"};
    juce::TextButton mPanelsButton{"Panels ▾"};
    juce::TextButton mOverflowButton{"⋯"};

    // Task 7: the always-visible menu bar. mMenuBarModel is declared FIRST so
    // it outlives mMenuBar (members destroy in reverse declaration order) --
    // MenuBarComponent holds a raw, non-owning pointer to its model and must
    // never outlive it.
    std::unique_ptr<AppMenuBarModel> mMenuBarModel;
    juce::MenuBarComponent mMenuBar;
    juce::TextButton mFinishButton{ "Finish" };
    void showFinishMenu();
    void showSetProjectKeyMenu();
    void applyFinish(FinishId id, bool save);
    juce::File getUiSettingsFile();
    void loadUiSettings();
    void saveUiSettings();
    int getFullTierWidth() const;
    int getCondensedTierWidth() const;
    void tagButtonStyles();
    void setToolbarLabeled(bool labeled);
    void updateToolbarLayout();
    void layoutToolbar(juce::Rectangle<int> topBarArea);
    void updateLcdFromEngine();
    void updateStatusBarFromDevices();
    juce::String buildMidiStatusText() const;
    juce::String buildAudioFailureText() const;

    // --- Audio Hardware Device ---
    std::unique_ptr<juce::AudioDeviceManager> mDeviceManager;

    /** Why the sound card could not be opened, or empty if it opened fine.
        Held because JUCE reports the reason exactly once, at startup, and the
        status bar is built later -- discarding it here would leave the user
        staring at a DAW that makes no sound with nothing on screen saying why. */
    juce::String mAudioDeviceFailure;

    // --- GUI Widgets ---
    juce::TextButton mPlayButton{"Play"};
    juce::TextButton mStopButton{"Stop"};
    juce::TextButton mRecordButton{"Record"};
    juce::TextButton mMetronomeButton{"Click"};
    juce::TextButton mCountInButton{"Count-In"};
    juce::TextButton mUndoButton{"Undo"};
    juce::TextButton mRedoButton{"Redo"};
    juce::TextButton mAddTrackButton{"Add Midi Track"};
    juce::TextButton mAddAudioTrackButton{"Add Audio Track"};
    juce::TextButton mImportButton{"Import"};
    juce::TextButton mGenerateButton{"Generate"};
    juce::ComboBox mVoiceCombo;
    juce::Label mVoiceLabel{"Voice", "Voice"};
    double mProgressFraction{0.0};
    juce::Component::SafePointer<juce::AlertWindow> mProgressWindow;
    juce::TextButton mExportButton{"Export"};
    juce::TextButton mAudioSettingsButton{"Audio Settings"};
    juce::TextButton mCalibrateButton{"Calibrate Latency"};
    juce::TextButton mEditRegionButton{"Edit"};
    juce::TextButton mMusicalTypingButton;
    juce::TextButton mHelpButton{"?"};
    juce::Slider mManualLatencySlider;
    juce::Label mManualLatencyLabel{"Offset (ms)"};
    juce::TextButton mToggleControlsButton{"Hide Controls"};
    bool mBottomControlsVisible{true};
    std::unique_ptr<juce::FileChooser> mFileChooser;

    juce::Slider mVolumeSlider;
    juce::Slider mTempoSlider;

    juce::Label mPlayheadLabel;
    juce::Label mArmedTrackLabel;
    juce::Label mVolumeLabel{"Vol (dB)"};
    juce::Label mTempoLabel{"Tempo"};

    struct TrackMixerControls {
        std::string trackId;
        std::unique_ptr<juce::Slider> volumeSlider;
        std::unique_ptr<juce::Slider> panSlider;
        std::unique_ptr<juce::TextButton> muteButton;
        std::unique_ptr<juce::TextButton> soloButton;
        std::unique_ptr<juce::TextButton> armButton;
        std::unique_ptr<InsertSlotListComponent> insertList;
        std::unique_ptr<juce::ComboBox> inputCombo; // Audio tracks only; null for MIDI tracks.
    };
    std::vector<TrackMixerControls> mTrackMixerControls;
    juce::Slider mMasterVolumeSlider;
    juce::Label mMasterVolumeLabel{"Master (dB)"};
    juce::TextButton mMasterMuteButton{"M"};
    juce::TextButton mMasterDimButton{"Dim"};
    juce::ComboBox mMasterOutputCombo;
    MetalStatusBar mStatusBar;
    JobQueue mJobQueue;
    JobQueue& getJobQueue() { return mJobQueue; }
    std::unique_ptr<JobTrayPanel> mJobTrayPanel;

    juce::TextButton mMixerToggleButton{"Mixer"};
    // Task 6: mMixerVisible no longer means "bottom strip shown" -- it now means
    // "the Mixer panel is the docked right column". Mutually exclusive with
    // mLoopBrowserVisible; both false = no right column (arrange full width).
    // Loops is the design default, so it starts docked and Mixer starts hidden.
    bool mMixerVisible{false};
    std::unique_ptr<MixerPanel> mMixerPanel;

    void rebuildMixerControls();
    bool tracksListChanged();

    // --- M2.5 left column: stacked track-header tiles ---
    // The left column is now a scroll viewport (mHeaderViewport) over a content
    // component (mHeaderStack) that holds one TrackHeaderComponent per track.
    // The tiles replace the old painted in-arrange headers (rule G1: each tile
    // owns its own hit-testing). syncTrackHeaders() rebuilds/updates them.
    std::vector<std::unique_ptr<TrackHeaderComponent>> mTrackHeaders;
    juce::Component mHeaderStack;          // scrolled content: the stack of tiles
    NonScrollingViewport mHeaderViewport;  // clips the stack to the column band
    void syncTrackHeaders();
    void layoutTrackHeaders();  // geometry-only pass: reposition tile bounds to current
                                 // rowHeights, no setTrack() value refresh, no console push.
                                 // Safe to call every mouseDrag frame during a row resize.
    bool trackHeadersListChanged() const;  // true when track count/order changed
    void wireTrackHeaderCallbacks(TrackHeaderComponent& tile, const std::string& trackId);
    void wireTrackHeaderBasicCallbacks(TrackHeaderComponent& tile, const std::string& trackId);
    void wireTrackHeaderVolumeCallbacks(TrackHeaderComponent& tile, const std::string& trackId);
    void wireTrackHeaderMovementCallbacks(TrackHeaderComponent& tile, const std::string& trackId);
    void createVolumePanSliders(TrackMixerControls& ctrl, const Track& track);
    void createMuteSoloArmButtons(TrackMixerControls& ctrl, const Track& track);
    void createInsertList(TrackMixerControls& ctrl, const Track& track);
    void createInputCombo(TrackMixerControls& ctrl, const Track& track);
    int activeInputChannelCount() const;
    void handleMixerButtonClicked(juce::Button* button);
    void layoutSidebar(juce::Rectangle<int> r);

    // Arrange-view horizontal band, derived from Layout metrics so every
    // paint/layout site shares one origin instead of scattered literals.
    float arrangeLeftX() const;      // left edge of the beat area (x for beat 0)
    float arrangeRightX() const;     // right edge of the beat area
    bool rightColumnShown() const;   // is the right dock/band present today

    void layoutCenter(juce::Rectangle<int> r);
    void layoutTrackHeaderWidgets();
    // Task 6: position the selected track's pan/insert/input routing controls
    // inside the docked Mixer panel (reparents them in; hides the rest). The
    // per-track volume/mute/solo/arm are owned by the left-column tile now.
    void layoutMixerPanelPerTrack();
    void handleMixerSliderChanged(juce::Slider* slider);
    void handleMixerComboChanged(juce::ComboBox* comboBox);
    void handleInsertComboChanged(const TrackMixerControls& ctrl, int sel);
    void handleInputComboChanged(const TrackMixerControls& ctrl, int sel);
    void handleLatencyCalibrationCheck();
    void processCalibrationFinished();
    void syncMixerUiToState();
    void drawRuler(juce::Graphics& g);
    void drawGridLines(juce::Graphics& g);
    void importFile(const juce::File& file, double startBeat);

    juce::ComboBox mWaveShapeCombo;
    juce::Slider mAttackSlider;
    juce::Slider mDecaySlider;
    juce::Slider mSustainSlider;
    juce::Slider mReleaseSlider;
    juce::Label mWaveShapeLabel{"Wave"};
    juce::Label mAttackLabel{"Attack"};
    juce::Label mDecayLabel{"Decay"};
    juce::Label mSustainLabel{"Sustain"};
    juce::Label mReleaseLabel{"Release"};

    juce::ComboBox mInstrumentPickerCombo;
    juce::Label mInstrumentPickerLabel{"Instrument"};
    juce::ComboBox mPresetPickerCombo;
    juce::Label mPresetPickerLabel{"Preset"};

    std::unique_ptr<PianoRollEditor> mPianoRollEditor;
    std::unique_ptr<ScoreView> mScoreView;
    juce::MidiKeyboardState mKeyboardState;
    std::unique_ptr<KeyboardComponent> mKeyboardComponent;
    std::string mActiveTrackId;
    std::string mLastActiveTrackId;
    std::string mActiveRegionId;
    Region mClipboardRegion;
    bool mClipboardHasData{false};
    
    void updateParamsPanel(bool forceRepopulate = false);
    juce::Slider* mActiveDraggingSlider{nullptr};
    double mSliderStartValue{0.0};

    void toggleRecording();
    void stopRecordingAndCommit();
    void handleRecordNoteOn(int pitch, float velocity, int sourceDeviceIndex = -1);
    void handleRecordNoteOff(int pitch, int sourceDeviceIndex = -1);
    void showAudioSettings();
    bool handleUndoRedoShortcuts(int keyCode, const juce::KeyPress& key);
    bool handleTransportShortcuts(int keyCode, const juce::KeyPress& key);
    bool handleFileShortcuts(int keyCode, const juce::KeyPress& key);
    bool handleEditingShortcuts(int keyCode, const juce::KeyPress& key);
    bool handleClipboardShortcuts(int keyCode, const juce::KeyPress& key);
    bool handleZoomShortcuts(int keyCode, const juce::KeyPress& key);
    bool handleNudgeShortcuts(int keyCode, const juce::KeyPress& key);
    bool handleTrackMuteSoloShortcuts(int keyCode, const juce::KeyPress& key);
    bool handleSplitDeleteShortcuts(int keyCode, const juce::KeyPress& key);
    void updateWindowTitle();
    void loadRecentFiles();
    void updateRecentFiles(const std::string& path);
    juce::File getRecentFilesFile();
    void createNewProjectWithTemplate();
    void showTemplatePickerDialog(std::function<void(const std::string&)> onTemplateChosen);
    void performAutosave();
    void checkForCrashRecovery();
    void showCopyableErrorAlert(const juce::String& title, const juce::String& message);

    juce::ComboBox mDrummerStyleCombo;
    juce::Slider mDrummerIntensitySlider;
    juce::Slider mDrummerComplexitySlider;
    juce::TextButton mDrummerFillButton{"Fill"};
    juce::TextButton mDrummerGenerateButton{"Generate Pattern"};
    juce::Label mDrummerStyleLabel{"Style"};
    juce::Label mDrummerIntensityLabel{"Intensity"};
    juce::Label mDrummerComplexityLabel{"Complexity"};
    juce::Label mDrummerMeterWarningLabel{"(4/4 Only)"};

    static constexpr int kAutosaveIntervalSeconds = 30;
    std::chrono::steady_clock::time_point mLastAutosaveTime{};

    void askToSaveChanges(std::function<void(bool)> continuation);
    void setupLinearSlider(juce::Slider& s, juce::Label& l, double min, double max, double defVal, juce::Colour color);
    void initLcdCallbacks();
    void handleLcdSigClick();
    void handleLcdBpmClick();
    void updateMetronomeButtonsState();
    bool mWasCalibrating{false};

    // --- Mouse Drag / Editing State ---
    bool mIsDraggingRegion{false};
    bool mIsTrimmingLeft{false};
    bool mIsTrimmingRight{false};
    bool mIsScrubbingRuler{false};
    std::string mDragRegionId;
    std::string mDragStartTrackId;
    double mDragStartBeat{0.0};
    double mDragStartLength{0.0};
    double mDragOffsetBeats{0.0};
    Region mDragStartRegionState;

    // --- Drag Preview ---
    bool mShowDragPreview{false};
    double mPreviewStartBeat{0.0};
    double mPreviewLengthBeats{0.0};
    std::string mPreviewTrackId;
    RegionType mPreviewType{RegionType::Midi};

    // --- Widgets for H3 ---
    juce::TextButton mScissorsButton{"Scissors"};
    bool mScissorsMode{false};
    juce::ComboBox mSnapCombo;

    // --- Automation Widgets & Drag State ---
    juce::TextButton mAutomationButton{"Automation"};
    juce::ComboBox mAutomationParamCombo;
    bool mAutomationMode{false};

    // --- Loop Browser ---
    juce::TextButton mLoopBrowserButton{"Loops"};
    bool mLoopBrowserVisible{true}; // Task 6: Loops is the default docked column
    std::unique_ptr<LoopBrowserPanel> mLoopBrowserPanel;

    bool mIsDraggingAutomationPoint{false};
    std::string mDragTrackId;
    std::string mDragParamId;
    std::string mDragPointId;
    double mDragPointStartBeat{0.0};
    float mDragPointStartValue{0.0f};

    // --- Region Editing Depth Handles (Phase 5) ---
    // Gain line, fade in/out corner handles, and loop/repeat handle on audio
    // regions. All share mDragRegionId/mDragStartTrackId/mDragStartRegionState
    // with the move/trim gestures above: mutate live during drag, restore and
    // dispatch exactly one Command on mouse-up (CONVENTIONS.md #2 gesture rule).
    bool mIsDraggingRegionGain{false};
    bool mIsDraggingFadeIn{false};
    bool mIsDraggingFadeOut{false};
    bool mIsDraggingLoopHandle{false};
    float mDragRegionRowY{0.0f};

    // --- Cycle Region Ruler Drag State (Milestone F7) ---
    bool mIsSettingCycleRegion{false};
    bool mIsDraggingCycleStart{false};
    bool mIsDraggingCycleEnd{false};
    bool mIsDraggingCycleMove{false};
    double mCycleDragStartBeat{0.0};
    double mCycleDragEndBeat{4.0};
    double mCycleDragOffsetBeats{0.0};

    // --- Vertical Track Scrolling & Resizable Row Heights (Phase 6 Polish) ---
    // Scroll offset is ephemeral view state, not project state: it is never
    // serialized and never goes through a Command, matching the existing
    // precedent set by TimelineTransform::scrollX for horizontal scrolling.
    float mVerticalScrollY{0.0f};
    bool mIsResizingTrackHeight{false};
    std::string mResizeTrackId;
    float mResizeStartHeight{0.0f};
    float mResizeStartMouseY{0.0f};

    // --- UX1 scrollbar drag and finish visibility states ---
    bool mIsDraggingScrollbar{false};
    float mScrollbarDragStartY{0.0f};
    float mScrollbarDragStartScrollY{0.0f};
    bool mShowFinishButtonInToolbar{false};

    float yPosForTrackIndex(int index) const;
    int trackIndexForMouseY(float mouseY) const;
    int trackIndexForResizeHandle(juce::Point<float> pos) const;
    float totalTracksContentHeight() const;
    float maxVerticalScroll() const;
    void clampVerticalScroll();
    bool startTrackResizeDrag(juce::Point<float> pos);
    void handleDragResizingTrackHeight(juce::Point<float> pos);
    void handleMouseUpResizingTrackHeight();

    double snapBeat(double beat) const;
    Track* getTrackAtPosition(juce::Point<float> pos);
    bool hitTestAndSelectRegion(juce::Point<float> pos, const juce::MouseEvent& event);
    bool checkRegionHit(Track& track, juce::Point<float> pos, const juce::MouseEvent& event);
    void startRegionDragOrTrim(Track& track, Region& r, double clickBeat, float clickOffsetPixels);
    bool startRegionEditHandleDrag(Track& track, Region& r, juce::Point<float> pos, float rx, float rw);
    float rowTopYForMouseY(float mouseY) const;
    void handleDragScrubbingRuler(juce::Point<float> pos);
    void handleDragMovingRegion(juce::Point<float> pos, bool isCtrlDown);
    void handleDragTrimmingLeft(juce::Point<float> pos);
    void handleDragTrimmingRight(juce::Point<float> pos);
    void handleDragFadeIn(juce::Point<float> pos);
    void handleDragFadeOut(juce::Point<float> pos);
    void handleDragRegionGain(juce::Point<float> pos);
    void handleDragLoopHandle(juce::Point<float> pos);
    void handleMouseUpDraggingRegion(juce::Point<float> pos, bool isCtrlDown);
    void handleMouseUpTrimmingLeft(juce::Point<float> pos);
    void handleMouseUpTrimmingRight(juce::Point<float> pos);
    void handleMouseUpFadeIn();
    void handleMouseUpFadeOut();
    void handleMouseUpRegionGain();
    void handleMouseUpLoopHandle();
    void restoreRegionToStartState();
    void drawDragPreview(juce::Graphics& g, const Track& track, float yPos, float timelineStartX, float maxWidth);
    void drawAudioRegionEditHandles(juce::Graphics& g, const Region& r, float rx, float rw, float yPos, float rowHeight);
    void drawFadeWedges(juce::Graphics& g, const Region& r, float rx, float rw, float rectY, float rectBottom);
    void drawGainLine(juce::Graphics& g, const Region& r, float rx, float rw, float rectY, float rectBottom);
    void drawLoopHandle(juce::Graphics& g, const Region& r, float rx, float rw, float rectY, float rectBottom);
    std::map<std::string, std::vector<float>> collectGeometries();



    juce::MidiMessageCollector mMidiCollector;
    // Reused every audio callback so the audio thread never allocates a fresh
    // MidiBuffer's backing store when MIDI arrives (defect R1). Sized once in
    // audioDeviceAboutToStart, clear()'d (which keeps capacity) each block.
    juce::MidiBuffer mCallbackMidiBuffer;
    int mBaseOctave{4};
    bool mMusicalTypingActive{false};
    std::map<int, int> mActiveKeys;
    std::string mCurrentProjectPath;
    juce::StringArray mRecentFiles;
    TimelineTransform mTimelineTransform;
    int mShadowWriteTickCount{0};
    std::string mLastWrittenShadowState;
    std::string mLastWrittenPlayheadState;
    std::string mActiveHeaderConsoleDragTrackId;
    float mActiveHeaderConsoleDragStartValue{0.0f};
    bool mActiveHeaderConsoleDragExisted{false};
    bool mIsDraggingHeaderConsoleFader{false};

    struct StalenessCacheEntry {
        uint64_t undoVersion{0};
        state::StalenessResult result;
    };
    std::unordered_map<std::string, StalenessCacheEntry> mStalenessCache;

    struct WaveformCacheKey {
        std::string regionId;
        int width{0};
        int height{0};
        bool automationMode{false};
        double projectBpm{0.0};
        double clipStartBeat{0.0};
        bool loopEnabled{false};
        double loopLengthBeats{0.0};
        double loopOriginalBpm{0.0};

        bool operator<(const WaveformCacheKey& o) const {
            if (regionId != o.regionId) return regionId < o.regionId;
            if (width != o.width) return width < o.width;
            if (height != o.height) return height < o.height;
            if (automationMode != o.automationMode) return automationMode < o.automationMode;
            if (projectBpm != o.projectBpm) return projectBpm < o.projectBpm;
            if (clipStartBeat != o.clipStartBeat) return clipStartBeat < o.clipStartBeat;
            if (loopEnabled != o.loopEnabled) return loopEnabled < o.loopEnabled;
            if (loopLengthBeats != o.loopLengthBeats) return loopLengthBeats < o.loopLengthBeats;
            return loopOriginalBpm < o.loopOriginalBpm;
        }
    };
    std::map<WaveformCacheKey, juce::Image> mWaveformCache;
    std::map<std::string, bool> mTrackPluginFailedCache;

    std::unique_ptr<juce::MidiDeviceListConnection> mMidiDeviceListConnection;
    juce::Array<juce::MidiDeviceInfo> mActiveMidiDevices;
    juce::CriticalSection mMidiDeviceLock;
    bool mForceMixerRebuild{false};
    std::atomic<int> mMidiFlashTicks{0};
    std::string mLastScanStatus{"idle"};
    juce::String mFlashMessage;
    int mFlashMessageTicks{0};
    uint64_t mLastReconcileUndoVer{0};

    struct PresetCacheEntry {
        std::string name;
        int waveShape{0};
        float attack{0.0f};
        float decay{0.0f};
        float sustain{0.0f};
        float release{0.0f};
        std::string sfzPath;
    };
    std::vector<PresetCacheEntry> mPresetCache;
    void cachePresets();
    std::string getInstrumentNameForTrack(const Track& track) const;
    void showInstrumentPickerMenu(const std::string& trackId, juce::Component* targetComponent);
    void showInsertPickerMenu(const std::string& trackId, juce::Component* targetComponent);

    std::unique_ptr<juce::TooltipWindow> mTooltipWindow;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainComponent)
};

} // namespace MusiqueBox
