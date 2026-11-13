/**
 * MainComponent provides the primary GUI window design for MusiqueBox,
 * hosting transport controls, track management buttons, fader sliders,
 * and binding directly to default audio hardware.
 */
#pragma once
#include <ui/ToccoMenuBar.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <state/StateModels.h>
#include <state/SectionEdits.h>
#include <agent/SongSwitch.h>
#include <state/StalenessEvaluator.h>
#include <state/SessionState.h>
#include <engine/AudioEngine.h>
#include <engine/ResourceHealth.h>
#include <state/TakeRecovery.h>
#include <state/UndoStack.h>
#include <ui/PianoRollEditor.h>
#include <ui/MoviePanel.h>
#include <ui/TimelineTransform.h>
#include <ui/LayoutMetrics.h>
#include <ui/LoopBrowserPanel.h>
#include <ui/MixerPanel.h>
#include <ui/TrackHeaderComponent.h>
#include <ui/Finish.h>
#include <ui/MetalLookAndFeel.h>
#include <ui/LcdDisplay.h>
#include <ui/MetalStatusBar.h>
#include <ui/RecordSetupPanel.h>
#include <ui/JobTrayPanel.h>
#include <ui/ListenPanel.h>
#include <ui/TempoLaneComponent.h>
#include <ui/TimeSignatureStripComponent.h>
#include <ui/TranspositionLaneComponent.h>
#include <ui/AppMenuBarModel.h>
#include <ui/KeyboardComponent.h>
#include <ui/ScoreView.h>
#include <ui/PitchEditorComponent.h>
#include <ui/TimingEditorComponent.h>
#include <ui/RulerGesture.h>
#include <ui/DrummerControls.h>
#include <ui/SoundControlsBlock.h>
#include <ui/RigEditorPanel.h>
#include <state/PatchControlGesture.h>
#include <agent/GuestServiceClient.h>
#include <memory>
#include <map>



namespace MusiqueBox {

struct ControlHarnessReport;
struct SaveProjectOptions;

enum class ControlPressStatus {
    passed,
    unreachable,
    disabled,
    noEffect,
    refused
};

struct ControlPressResult {
    ControlPressStatus status{ControlPressStatus::refused};
    std::string controlKey;
    std::string detail;
};

class HelpWindow : public juce::DocumentWindow {
public:
    HelpWindow(const juce::String& name, std::function<void()> onCloseCallback)
        : DocumentWindow(name, juce::Colour(0xff12131c), DocumentWindow::allButtons),
          mOnClose(onCloseCallback) {
        setUsingNativeTitleBar(true);
        setResizable(true, true);
        setResizeLimits(480, 320, 2000, 2000);
    }

    // Help owns a desktop peer, so its keys never bubble to MainComponent.
    // Reuse the deferred close route used by the native title-bar button.
    bool keyPressed(const juce::KeyPress& key) override {
        if (!key.isKeyCode(juce::KeyPress::escapeKey))
            return juce::DocumentWindow::keyPressed(key);
        closeButtonPressed();
        return true;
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
    void promptServiceBudgetDialog();
    void confirmDoubleTake(const std::string& regionId, const std::string& trackId = "", bool stackPart = false);
    void gatherSvsOptions(std::vector<std::pair<std::string, std::string>>& midiOptions, std::vector<std::string>& audioTrackIds, juce::StringArray& audioItems);
    void regenerateVocalTake(const std::string& regionId, bool fromCurrentNotes);
    bool executeCommandWithGUIFeedback(std::unique_ptr<Command> cmd, std::string* outCreatedId = nullptr);

    void updateMidiDevices();
    void createNewProject();
    void openProject(bool disablePlugins = false);
    void openProjectFile(const std::string& path);
    void relinkMissingProject(const std::string& missingPath);
    void offerSessionRestore();
    /** F59 s1: true while a mouse gesture in the arrange area is between press
        and release (move, trim, fade, gain, loop handle, automation point,
        rubber band, section drag). */
    bool arrangeGestureLive() const;
    /** F59 s1: puts a half-finished gesture back exactly as it started and ends
        it, so release commits nothing. Escape, Save and agent edits call it.
        Returns true when there was a gesture to cancel. */
    bool cancelArrangeGesture();
    /** Commit native editor notifications on the message thread before another edit. */
    void flushPluginEditorChanges();
    void commitPluginEditorChange(const std::string& trackId, const std::string& pluginId, bool programChanged);
    bool saveSessionState();
    void triggerAnalyzeSongCommand();
    bool saveProject();
    bool saveProjectAs();
    bool saveProjectTo(const juce::File& destination, const SaveProjectOptions* options = nullptr);
    bool loadProjectFromFile(const juce::File& file, bool disablePlugins = false);
    /** What Export Audio does once its settings dialog and file picker close:
        queues the render as a background job. Returns the job id. */
    std::string startExportAudioTo(const juce::File& file, double startBeat, double endBeat,
                                   int sampleRate, int bitDepth, const std::string& format, int bitrateKbps);
    /** What Export Stems does once its settings dialog and folder picker close. Returns the job id. */
    std::string startExportStemsTo(const juce::File& folder, double startBeat, double endBeat,
                                   int sampleRate, int bitDepth, const std::string& format, int bitrateKbps);
    bool loadTemplateFile(const juce::File& file);
    double getBeatForX(float x) const;

     /** Paints in another Finish without saving the choice (captures and checks). */
     void setFinishForTest(FinishId id) { applyFinish(id, false); }
     /** The controls agents and Check My Controls press, by key (visible ones only). */
     std::map<std::string, juce::Component*> publishedControlsForTest() { return collectPublishedControlComponents(); }
     /** R30 s1: which range the ruler may edit (None = the ruler only seeks). */
     RangeEditMode getRangeEditMode() const { return mRangeEditMode; }
     /** Enter/leave range editing. Choosing the mode already on leaves it (a
         menu tick). Leaving mid-drag cancels the drag. Side effect: repaint + status. */
     void setRangeEditMode(RangeEditMode mode);
     /** Removes the cycle bracket (one Undo step). */
     void clearCycleRange();
     /** R30 s1: the persistent recording line -- what is armed and how long
         sound has actually been kept -- or "" when not recording. */
     juce::String recordingIndicatorText() const;
    /** R30 s2: the status-bar sentence while a preview (not the song) is playing; empty when nothing is. */
    juce::String previewIndicatorText() const;
     /** True when keystrokes belong to a text box, so letter shortcuts (R!) must
         not fire. `focused` is the focused component, or nullptr. */
     static bool keystrokesBelongToText(const juce::Component* focused, const juce::Component* self);
     juce::String getFlashMessage() const { return mFlashMessage; }
     juce::String getStatusText() const { return mStatusBar.getStatusText(); }
     /** F53 s4: the compact memory/dropout verdict, rebuilt from the engine now
         (also what the status bar uses; the timer rebuilds it once a second). */
     const ResourceHealth& refreshResourceHealth();
     int getFlashMessageTicks() const { return mFlashMessageTicks; }
     juce::TextButton& getPlayButton() { return mPlayButton; }
     juce::TextButton& getStopButton() { return mStopButton; }
     juce::TextButton& getAddTrackButton() { return mAddTrackButton; }
     juce::TextButton& getAddAudioTrackButton() { return mAddAudioTrackButton; }
     juce::TextButton& getRecordButton() { return mRecordButton; }
     juce::TextButton& getPunchButton() { return mPunchButton; }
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
     std::map<std::string, std::vector<float>> collectGeometries();
    std::string shadowStateKey(const std::map<std::string, std::vector<float>>& geometries) const;  // F73
     ControlPressResult pressControlByName(const std::string& controlKey,
                                           const std::function<bool()>& expectedEffect,
                                           bool explicitlyRequested = false);
     ControlPressResult dragControlByName(const std::string& controlKey,
                                          juce::Point<float> fromFraction,
                                          juce::Point<float> toFraction,
                                          const std::function<bool()>& expectedEffect,
                                          bool explicitlyRequested = false);
     ControlPressResult dragSliderToValueByName(const std::string& controlKey,
                                                double targetValue,
                                                const std::function<bool()>& expectedEffect,
                                                bool explicitlyRequested = false);
     ControlPressResult sendKeyToControlByName(const std::string& controlKey,
                                               const juce::KeyPress& key,
                                               const std::function<bool()>& expectedEffect,
                                               bool explicitlyRequested = false);
     ControlPressResult selectMenuItemByCommand(int commandId,
                                                const juce::String& label,
                                                const std::function<bool()>& expectedEffect,
                                                bool explicitlyRequested = false);
     ControlHarnessReport runControlHarness(bool explicitlyRequested = false);
     ControlHarnessReport exerciseControl(const std::string& controlKey,
                                          bool explicitlyRequested = false);
     void showControlHarnessReport();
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

    void auditionVoice(const std::string& voiceId);
    void showTuneTakeDialog(const std::string& regionId);
    void showRecordingWords(const std::string& regionId);   // Hearing H2 part 2: the person's Words window
    void showIdeasHeard(const std::string& regionId);       // Hearing H5b: the ideas Tocco hears in a recording
    void showFitCheck(const std::string& regionId);         // Hearing H5d: a part checked against a recording
    void showWhatIHeardWindow();                            // Hearing H3: File > What I Heard...
    void checkProjectAudio();
    // R22 s2 rule 4: point at the file, or at the folder it moved to.
    void relinkMissingAudio();
    // R20 s3: one named method per door, replacing a single string-dispatched
    // function that nothing called.
    void triggerPublishSongCommand();
    void triggerImportMovieDialog();
    void queueMovieImport(const juce::File& file);
    void showMovieWindow();
    void showLessonWindow();
    void showRemoteWindow();
    void triggerMovieExportDialog();
    void queueMovieExport(const juce::File& destination, bool mixOriginal, bool movieOutput);
    void triggerArchiveProjectCommand();
    /** F72: File > Song Notes... (SongNotesPanel; same SetSongNotesCommand as set_song_notes). */
    void showSongNotesWindow();
    /** F72: the Song Notes window's Export as Text...: a folder chooser, then NOTES.txt there. */
    void exportSongNotesText(const std::string& text);
    /** F72: after Finish Song, the files it wrote and what the song relies on, with "Show in folder". */
    void showFinishedSongWindow(const std::string& audioPath, const std::vector<std::string>& files,
                                const std::vector<std::string>& reliesOn);
    /** F72: queue Archive as a job, as Finish Song is; the song is copied, never edited. */
    std::string startArchiveTo(const juce::File& parent, const std::string& name);
    // F49 s1: named versions that outlive Undo (File > Save Named Version... / Versions...).
    void showSaveNamedVersionDialog();
    void showVersionsWindow();
    void showCollaborationWindow();
    /** F54: Explore musical options for the selected passage (shared service with MCP). */
    void showExploreWindow();
    /** F54: the musical operations catalogue as plain sentences (Help menu). */
    void showMusicalOperationsWindow();
    void showStylePacksWindow();   // F55
    /** F57 s1: opens (or raises) Recording Setup & Tuner. Never arms or records. */
    void showRecordSetupWindow();
    /** The open Recording Setup panel, or null. For tests. */
    RecordSetupPanel* getRecordSetupPanelForTest() { return dynamic_cast<RecordSetupPanel*>(mRecordSetupPanel.getComponent()); }
    /** F57 s1: the metronome / count-in switch every door uses (button, K, menu). */
    void toggleMetronome();
    void toggleCountIn();
    void promptCollaborationContext();
    void startSaveNamedVersion(const std::string& label, const std::string& note);
    void startRestoreVersion(const std::string& versionId);
    void showRenameVersionDialog(const std::string& versionId, const std::string& label, const std::string& note);
    void confirmDeleteVersion(const std::string& versionId, const std::string& label);
    // F49 s2: compare, listen, and a restore that shows what it will change before it does.
    void startCompareVersion(const std::string& versionId);
    void startListenToVersionSide(const std::string& side);
    void reviewRestoreVersion(const std::string& versionId);
    void confirmReviewedRestore(const std::string& versionId, const std::string& review, const std::string& songHashWhenReviewed);
    /** The open Versions window's panel, or null. For tests and for refreshing after a job. */
    juce::Component* getVersionsPanelComponent() { return mVersionsPanel.getComponent(); }
    void triggerAcceptVariationCommand();
    void triggerSeparateStemsCommand();
    void triggerFreezeTrackCommand(const std::string& trackId);
    /** R38 N41: after an import whose tempo is not known, measure it in a job and offer to use it. */
    void offerMeasuredTempo(const std::string& regionId);
    void answerMeasuredTempo(const std::string& regionId, const juce::var& reading);
    void triggerProposeArrangementCommand();
    void triggerGenerateVariationCommand();
    bool setVariationAuditionSource(bool hearVariation);
    void discardVariation();
    LoopBrowserPanel* getLoopBrowserPanel() { return mLoopBrowserPanel.get(); }

    // --- Task 6 right-column test accessors ---
    // The docked Mixer panel that swaps with the Loops browser, and whether it
    // is the visible right column right now. arrangeRightXForTest exposes the
    // private arrange right edge so a headless test can assert the 280 dock.
    MixerPanel* getMixerPanelForTest() { return mMixerPanel.get(); }
    SoundControlsBlock& soundControlsForTest() { return mSoundControls; }   // F67
    juce::TextButton& soundControlsButtonForTest() { return mSoundControlsButton; }   // F67
    juce::TextButton& rigButtonForTest() { return mRigButton; }                       // F70
    RigEditorPanel& rigPanelForTest() { return *mRigPanel; }                           // F70
    bool rigWindowShowingForTest() const { return mRigWindow != nullptr && mRigWindow->isVisible(); }
    /** F70: what the rig window's Save asks for, answered without a dialog (tests and the agent's twin). */
    void saveRigFromWindow(const std::string& name, bool overwrite);
    void setActiveTrackForTest(const std::string& id) { mActiveTrackId = id; updateParamsPanel(); }   // F67
    bool mixerPanelVisibleForTest() const { return mMixerPanel && mMixerPanel->isVisible(); }
    juce::TextButton& getMixerToggleButtonForTest() { return mMixerToggleButton; }
    juce::ComboBox& getInstrumentPickerComboForTest() { return mInstrumentPickerCombo; }
    juce::Slider& getMasterVolumeSliderForTest() { return mMasterVolumeSlider; }
    float arrangeRightXForTest() const { return arrangeRightX(); }
    KeyboardComponent* getKeyboardComponentForTest() { return mKeyboardComponent.get(); }
    ListenPanel* getListenPanel() { return mListenPanel.get(); }
    void toggleListenPanel();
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

    // Test accessor: which track the app currently considers selected.
    const std::string& activeTrackIdForTest() const { return mActiveTrackId; }

    // Test accessor: track `trackIndex`'s insert (effects) list. Same swap as
    // panSliderForTest above, but this is the widget whose ADD button carries a
    // destination track id baked in at construction -- so if the panel shows the
    // wrong track's list, the next effect added lands on the wrong track.
    InsertSlotListComponent* insertListForTest(int trackIndex) const {
        return (trackIndex >= 0 && trackIndex < static_cast<int>(mTrackMixerControls.size()))
                   ? mTrackMixerControls[static_cast<size_t>(trackIndex)].insertList.get()
                   : nullptr;
    }

    // Test accessor: a y coordinate inside track `trackIndex`'s row in the
    // ARRANGE area, so a headless test can select a track the way a user
    // actually does -- by clicking the lane -- rather than only through the
    // track tile. The two paths were not equivalent (see the arrange-area
    // selection test in test_layout_geometry.cpp).
    float trackRowCentreYForTest(int trackIndex) const {
        if (trackIndex < 0 || trackIndex >= static_cast<int>(mProject.tracks.size())) return 0.0f;
        return yPosForTrackIndex(trackIndex)
             + mProject.tracks[static_cast<size_t>(trackIndex)].rowHeight * 0.5f;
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

    /** True once a menu action has launched a folder/file picker. R20 s3: the
        doors that write a file ask where to put it first, and JUCE's async
        FileChooser cannot be answered in a headless test -- but whether the
        door opened the picker at all is exactly what a person experiences, and
        it is false if the menu callback was never assigned. */
    bool isFileChooserOpenForTest() const { return mFileChooser != nullptr; }

    bool menuActionIsWiredForTest(int menuItemId) const {
        return mMenuBarModel && mMenuBarModel->hasCallbackFor(menuItemId);
    }

    PitchEditorComponent* getPitchEditorForTest() { return mPitchEditor.get(); }
    TimingEditorComponent* getTimingEditorForTest() { return mTimingEditor.get(); }
    /** F48 s2: the double-click on an audio region, for a test to drive exactly. */
    bool openTimingEditorForRegion(const std::string& regionId);
    ScoreView* getScoreViewForTest() { return mScoreView.get(); }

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
    /// R23 sitting 1: lets the proof read the text the master loudness readout
    /// is actually showing, rather than the text it was meant to show.
    juce::Label& getMasterLoudnessLabelForTest() { return mMasterLoudnessLabel; }

    /// R23 sitting 1: writes the measured master loudness onto
    /// mMasterLoudnessLabel, or "not measured" when there is no measurement.
    /// Public for the same reason MixerPanel::updateMasterMeter is — it is a
    /// "refresh this readout from the engine" operation, called by the GUI
    /// timer and by the proof that the readout actually updates.
    void updateMasterLoudnessReadout();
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
    // F51 s2: "Check My Controls" presses this window's real controls in a
    // separate test process. It reads the private layout (section lane, take
    // lanes, menu callbacks) the way a pointer would find it, and its negative
    // counterparts must be able to cut one production callback. One friend keeps
    // those reach-ins in one reviewed file (ControlWorkflows.cpp) instead of
    // fifty new public getters.
    friend struct ControlWorkflowAccess;
    std::map<std::string, juce::Component*> collectPublishedControlComponents();
    static void dispatchHarnessClick(juce::Component& target);
    static void dispatchHarnessDrag(juce::Component& target,
                                    juce::Point<float> fromFraction,
                                    juce::Point<float> toFraction);
    ControlPressResult resolveHarnessControl(const std::string& controlKey,
                                             juce::Component*& target,
                                             bool explicitlyRequested);
    bool menuContainsCommandWithLabel(int commandId, const juce::String& label) const;
    ControlHarnessReport exerciseMasterGain(bool explicitlyRequested);
    ControlHarnessReport exerciseTrackMute(const std::string& key, bool explicitlyRequested);
    ControlHarnessReport exerciseTrackGain(const std::string& key, bool explicitlyRequested);
    ControlHarnessReport exerciseTempo(bool explicitlyRequested);
    ControlHarnessReport exerciseTrackSolo(const std::string& key, bool explicitlyRequested);
    ControlHarnessReport exerciseMasterInsertChain();
    ControlHarnessReport exercisePunch(bool explicitlyRequested);
    ControlHarnessReport exerciseSimpleControl(const std::string& key, bool explicitlyRequested);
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
    /** R39: ask the person how the song walks (Normal / Half-time / Not sure), then run `then` (may be empty). */
    void askSongFeel(const juce::String& why, std::function<void()> then);
    /** R39: File > Song Feel..., the same question, starting from what Tocco goes by now. */
    void showSongFeelQuestion();
    void triggerAddBusTrackCommand();
    void triggerImportFileDialog();
    /** R39: File > Import a Stems Folder... Asks for a folder, then confirmStemsFolderImport. */
    void triggerImportStemsFolderDialog();
    /** R39: shows what the folder holds and what importing would do (nothing changes yet); Import does it, as one Undo step. */
    void confirmStemsFolderImport(const juce::File& folder);
    void triggerLoadReferenceSongDialog();
    void triggerExportCommand();
    juce::File exportDialogStartFolder() const;
    void triggerExportForOstinatiCommand();
    void showPublishRangeDialog(const juce::File& destination);
    void triggerExportStemsCommand();
    void triggerExportMidiCommand();
    void triggerExportMusicXmlCommand();
    void drawTrack(juce::Graphics& g, int index, const Track& track);
    juce::Colour trackBaseColor(const Track& track) const;
    void showTrackColorPicker(const std::string& trackId);
    void promptRenameTrack(const std::string& trackId);
    void promptTransposeProject();
    void showRegionContextMenu(Region& r, Track& track, juce::Point<float> pos);
    void handleRegionMenuResult(int result, const std::string& rId, const std::string& trackId, const std::vector<std::string>& moveTargetTrackIds = {});
    void handleRegionMenuResultExtended(int result, const std::string& rId, const std::string& trackId, Region* region, const std::vector<std::string>& moveTargetTrackIds = {});
    void askToRenameRegion(const std::string& rId);
    /** F58: message-thread dialogs dispatch shared commands, guarded by song session. */
    void askToRenameTake(const std::string& regionId);
    void askToSpliceTake(const std::string& regionId);
    void spliceTakeFromDialog(juce::AlertWindow& dialog, const std::string& regionId,
                             const std::vector<std::string>& takeIds);
    void auditionActiveTake(const std::string& regionId);
    void auditionTake(const std::string& regionId, const std::string& takeId);
    void askToAddRegionAsTake(const std::string& regionId);
    void showDistributeLyricsDialog(const std::string& rId);
    void showEmptySpaceContextMenu(Track& track, double clickBeat);
    int getTrackIndex(const std::string& trackId) const;
    void drawPlayhead(juce::Graphics& g);
    void drawVerticalScrollbar(juce::Graphics& g);
    
    bool isSupportedFile(const juce::File& file);
    void showPianoRoll(bool show);
    void toggleScoreView();
    void togglePitchEditor();
    void toggleTimingEditor();
    void closeTimingEditor();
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
    void showLicenceReportWindow();
    void showLoopPackVerificationWindow();
    void showAboutWindow();
    std::unique_ptr<HelpWindow> mHelpWindow;
    std::unique_ptr<HelpWindow> mMovieWindow;
    std::unique_ptr<HelpWindow> mLessonWindow;
    std::unique_ptr<HelpWindow> mRemoteWindow;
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
    
    juce::TextButton mMenuButton{juce::String::fromUTF8("☰")};
    juce::TextButton mPanelsButton{juce::String::fromUTF8("Panels ▾")};
    juce::TextButton mOverflowButton{juce::String::fromUTF8("⋯")};

    // Task 7: the always-visible menu bar. mMenuBarModel is declared FIRST so
    // it outlives mMenuBar (members destroy in reverse declaration order) --
    // MenuBarComponent holds a raw, non-owning pointer to its model and must
    // never outlive it.
    std::unique_ptr<AppMenuBarModel> mMenuBarModel;
    ToccoMenuBar mMenuBar;  // 2026-11-05: menus no longer flash shut when they open over the bar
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
    juce::TextButton mPunchButton{"Punch"};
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
    juce::Label mManualLatencyLabel{"Driver Trim (ms)"};
    juce::TextButton mToggleControlsButton{"Hide Controls"};
    bool mBottomControlsVisible{true};
    std::unique_ptr<juce::FileChooser> mFileChooser;
    std::unique_ptr<juce::AlertWindow> mImportErrorAlert;

    juce::Slider mVolumeSlider;
    juce::Slider mTempoSlider;

    juce::Label mPlayheadLabel;
    juce::Label mArmedTrackLabel;
    juce::Label mVolumeLabel{"Vol (dB)"};
    juce::Label mTempoLabel{"Tempo"};

    struct TrackMixerControls {
        std::string trackId;
        std::unique_ptr<juce::Slider> panSlider;
        std::unique_ptr<InsertSlotListComponent> insertList;
        std::unique_ptr<juce::ComboBox> inputCombo; // Audio tracks only; null for MIDI tracks.
    };
    std::vector<TrackMixerControls> mTrackMixerControls;
    juce::Slider mMasterVolumeSlider;
    juce::Label mMasterVolumeLabel{"Master (dB)"};
    juce::TextButton mMasterMuteButton{"M"};
    juce::TextButton mMasterDimButton{"Dim"};
    juce::TextButton mMasterMonoButton{"Mono"};
    juce::TextButton mMasterResetClipButton{"Reset Clip"};
    juce::Label mMasterLoudnessLabel{"masterLoudness", "not measured"};
    juce::TextButton mReferenceLoadButton{"Load Reference Song..."};
    juce::TextButton mReferenceActiveButton{"Ref A/B"};
    juce::TextButton mReferenceMatchButton{"Match LUFS"};
    juce::ComboBox mMasterOutputCombo;
    // F33c s1 rule 3: the master's own insert chain, in the mixer, using the
    // same slot list a track uses. Owned here because every other master widget
    // is; MixerPanel only positions it.
    std::unique_ptr<InsertSlotListComponent> mMasterInsertList;
    juce::TextButton mMasterPresetButton{"Master Preset"};
    MetalStatusBar mStatusBar;
    JobQueue& getJobQueue() { return JobQueue::getSharedJobQueue(); }
    std::unique_ptr<JobTrayPanel> mJobTrayPanel;

    juce::TextButton mMixerToggleButton{"Mixer"};
    // Task 6: mMixerVisible no longer means "bottom strip shown" -- it now means
    // "the Mixer panel is the docked right column". Mutually exclusive with
    // mLoopBrowserVisible; both false = no right column (arrange full width).
    // Loops is the design default, so it starts docked and Mixer starts hidden.
    bool mMixerVisible{false};
    std::unique_ptr<MixerPanel> mMixerPanel;

    bool mListenPanelVisible{false};
    std::unique_ptr<ListenPanel> mListenPanel;

    /** F32c s2: the tempo lane, a band directly under the ruler, sharing the
        arrangement's TimelineTransform so a tempo node sits over the bar it
        belongs to. Hidden by default; View > Tempo Lane shows it. */
    bool mTempoLaneVisible{false};
    std::unique_ptr<TempoLaneComponent> mTempoLane;
    bool mVariationAuditionActive{false};
    /** F32c s3: the time-signature strip rides on top of the tempo lane, on the
        same transform, and shows and hides with it -- they are one band. */
    std::unique_ptr<TimeSignatureStripComponent> mTimeSigStrip;
    std::unique_ptr<TranspositionLaneComponent> mTranspositionLane;

public:
    void toggleTempoLane();
    bool isTempoLaneVisible() const { return mTempoLaneVisible; }

    /** How many pixels the tempo lane takes out of the arrange area: its height
        when it is on screen, zero when it is not. */
    float tempoLaneHeight() const { return mTempoLaneVisible ? (kTimeSigStripHeight + 96.0f) : 0.0f; }
    static constexpr float kSectionLaneHeight = 28.0f;

    /** The signature strip's own height, inside the band above. */
    static constexpr float kTimeSigStripHeight = 22.0f;

    /** The y the TRACK ROWS start at -- under the ruler, and under the tempo lane
        when the lane is showing. Every piece of row arithmetic reads this, so the
        rows and the left column's tiles move together and stay aligned. */
    float arrangeRowsTopY() const { return getTopBarHeight() + 30.0f + kSectionLaneHeight + tempoLaneHeight(); }

private:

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
    void createInsertList(TrackMixerControls& ctrl, const Track& track);
    // F33c s1 rule 1: one wiring, for a track's chain or the master's. The only
    // difference between the two is the destination id it closes over.
    void wireInsertList(InsertSlotListComponent& list, const std::string& destinationId);
    void createMasterInsertList();
    std::vector<std::pair<std::string, std::string>> findMasterPresets() const;
    void showMasterPresetMenu(juce::Component* targetComponent);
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
    void drawRangeEditBanner(juce::Graphics& g, int topBarHeight);
    void drawSectionLane(juce::Graphics& g);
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
    std::unique_ptr<PitchEditorComponent> mPitchEditor;
    std::unique_ptr<TimingEditorComponent> mTimingEditor;
    juce::MidiKeyboardState mKeyboardState;
    std::unique_ptr<KeyboardComponent> mKeyboardComponent;
    std::string mActiveTrackId;
    std::string mLastActiveTrackId;
    std::string mActiveRegionId;
    
    void updateParamsPanel(bool forceRepopulate = false);

    // Selection funnel: assign the active track HERE, never by writing
    // mActiveTrackId directly, so the docked Mixer panel always follows it.
    void setActiveTrack(const std::string& trackId);
    void refreshMixerPanelForActiveTrack();
    juce::Slider* mActiveDraggingSlider{nullptr};
    double mSliderStartValue{0.0};

    void toggleRecording();
    void stopRecordingAndCommit();
    /** F57 s3: if the open song has takes that were still recording when Tocco
        closed, ask: Add to song / Not now / Leave them out. Never arms or records. */
    void offerInterruptedTakes();
    void answerInterruptedTakes(int choice, const std::vector<InterruptedTake>& takes);
    /** The song path offerInterruptedTakes last looked at, so it asks once per song. */
    std::string mInterruptedTakesCheckedFor;   // "" = an unsaved song, which cannot have any
    /** Flash a sentence in the status bar for a few seconds. Side effect: status bar. */
    void showFlash(const juce::String& text, MetalStatusBar::Severity severity);
    void handleRecordNoteOn(int pitch, float velocity, int sourceDeviceIndex = -1, double pitchOffsetCents = 0.0, int channel = 1);
    void handleRecordNoteOff(int pitch, int sourceDeviceIndex = -1, int channel = 1);
    void showAudioSettings();
    bool handleUndoRedoShortcuts(int keyCode, const juce::KeyPress& key);
    bool handleTransportShortcuts(int keyCode, const juce::KeyPress& key);
    /** F57 s1: Ctrl+U Recording Setup & Tuner, K metronome, Shift+K count-in. */
    bool handleRecordingAidShortcuts(int keyCode, const juce::KeyPress& key);
    RecordSetupPanel::Callbacks makeRecordSetupCallbacks();
    /** F57 s1: tells the engine which input/output device is open (or none). */
    void publishDeviceNames(juce::AudioIODevice* device);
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
    void writeRecentFiles();
    SessionState captureSessionState() const;
    void applySessionState(const SessionState& state);
    void createNewProjectWithTemplate();
    void showTemplatePickerDialog(std::function<void(const std::string&)> onTemplateChosen);
    void performAutosave();
    void checkForCrashRecovery();
    void showCopyableErrorAlert(const juce::String& title, const juce::String& message);
    void showImportError(const juce::String& message);
    void openImportError(const juce::String& message);

    juce::ComboBox mDrummerStyleCombo;
    juce::Slider mDrummerIntensitySlider;
    juce::Slider mDrummerComplexitySlider;
    juce::TextButton mDrummerFillButton{"Fill"};
    juce::TextButton mDrummerGenerateButton{"Generate Pattern"};
    juce::Label mDrummerStyleLabel{"Style"};
    juce::Label mDrummerIntensityLabel{"Intensity"};
    juce::Label mDrummerComplexityLabel{"Complexity"};
    juce::Label mDrummerMeterWarningLabel{"(4/4 Only)"};
    DrummerControls mDrummerControls;   // F65: swing, fills, kit parts, takes
    void setupDrummerControls();
    // F67: patch controls + arpeggiator (MainComponentSoundControls.cpp)
    SoundControlsBlock mSoundControls;      // lives in its own window (opened from the sidebar)
    juce::TextButton mSoundControlsButton{"Sound controls & arpeggiator"};
    std::unique_ptr<juce::DialogWindow> mSoundControlsWindow;   // declared after the block: closes first
    void openSoundControlsWindow();
    PatchControlGesture mControlGesture;
    double mLastGesturePreviewMs{0.0};
    void setupSoundControls();
    void showSoundControls(const Track* track);
    // F70: the Guitar/Bass Rig window (MainComponentRig.cpp)
    // On the heap: MainComponent's own size is a budgeted stack cost (R27), and the panel is
    // only needed once an audio track is selected.
    std::unique_ptr<RigEditorPanel> mRigPanel = std::make_unique<RigEditorPanel>();
    juce::TextButton mRigButton{"Guitar/Bass rig"};
    std::unique_ptr<juce::DialogWindow> mRigWindow;   // declared after the panel: closes first
    void setupRigWindow();
    void showRig(const Track* track);
    void refreshRigLater();
    std::string mLastRigSignature;   // what the rig window last showed
    void openRigWindow();
    void askRigName();
    void addGuitarBassTrack();
    void grabControl(const std::string& controlId);
    void previewControlGesture(std::optional<float> x, std::optional<float> y);
    void letGoOfControl(float x, float y);
    bool cancelControlGesture();
    void tickControlGesture();
    /** F65: the drummer region a change applies to -- the selected one on this track, else
        its only region, else none (a change then sets the direction for the next take). */
    const Region* drummerTargetRegion(const Track& track) const;
    void directDrummer(const DrummerDirectionChange& change, std::string trackId = {});
    void generateDrummerTake(bool isFill);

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
    void flashWarning(const std::string& message);
    bool pointerOnRegionEdge(juce::Point<float> pos) const;
    bool mPointerWasOnRegionEdge{false}; // F59: the edge hint shows once per visit, not on every move
    void showEdgeDragHint(double newLengthBeats);
    void toggleTrackEditLock(const std::string& trackId);
    static juce::String aiMenuLabel(const char* label, const std::string& capability);
    void handleSectionMenuResult(int result, const std::string& sectionId, const std::string& previousId,
                                 const std::string& afterNextId);
    /** F59 s2: "2 tracks, 6 regions" for a section edit, shown in its menu item. */
    std::string sectionEditScope(const std::string& sectionId, SectionEditKind kind, const std::string& beforeId) const;
    /** F59 s2: runs a section edit, asking once (split / keep whole / cancel) only when a region crosses an edge. */
    void runSectionEdit(const std::string& sectionId, SectionEditKind kind, const std::string& beforeId,
                        std::function<std::unique_ptr<Command>(CrossingPolicy)> make);
    /** F59 s1: undoes a live gesture's preview inside `song` (the live song, or a
        copy about to be saved). Reads only the gesture's start state. */
    void revertLiveGestureIn(ProjectState& song) const;
    void revertDraggedRegionIn(ProjectState& song) const;
    void endArrangeGestureFlags();
    /** F59 s3: scrolls during a drag held near an edge, then replays the drag there. */
    void tickDragAutoscroll();
    void replayDragAt(juce::Point<float> pos);
    bool mAutoscrollArmed{false};          // a drag point is remembered; cleared when the gesture ends
    juce::Point<float> mLastDragPos;
    bool mLastDragCtrl{false};
    bool mIsDraggingRegion{false};
    bool mIsTrimmingLeft{false};
    bool mIsTrimmingRight{false};
    // F59 s1: the edge gesture began with Alt held, so release stretches (same
    // material, new length) instead of trimming (same speed, new material).
    bool mEdgeDragStretches{false};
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

    // F45: named arrangement spans and visible multi-region gestures.
    bool mIsCreatingSection{false};
    bool mIsMovingSection{false};
    void addSectionAtPlayhead();
    bool mIsResizingSectionStart{false};
    bool mIsResizingSectionEnd{false};
    std::string mActiveSectionId;
    double mSectionGestureStartBeat{0.0};
    double mSectionGestureOriginalStart{0.0};
    double mSectionGestureOriginalLength{0.0};
    double mSectionPreviewStart{0.0};
    double mSectionPreviewLength{0.0};
    bool mIsRubberBandSelecting{false};
    juce::Point<float> mRubberBandStart;
    juce::Point<float> mRubberBandCurrent;
    SelectionState mSelectionBeforeRubberBand;
    bool mIsDraggingSelection{false};
    std::map<std::string, double> mSelectionDragStarts;

    // --- Ruler range editing (R30 s1, replaces the F7/F16 drag flags) ---
    // Which range the ruler may edit. None = every ruler press only seeks.
    // Never saved: a reopened song always starts in None.
    RangeEditMode mRangeEditMode{RangeEditMode::None};

    /** One ruler drag on the cycle or punch range, from press to release.
        The live preview writes the project's range fields so the bracket moves
        under the hand; release puts the ORIGINAL back and commits the new range
        as one undoable command, so Undo and Escape both land on `origStart/End`. */
    struct RulerRangeDrag {
        RulerPress press{RulerPress::Seek};
        bool punch{false};          // false = cycle range
        double origStart{0.0};
        double origEnd{0.0};
        double anchorBeat{0.0};     // CreateRange: where the drag began (snapped)
        double grabOffset{0.0};     // MoveRange: press beat minus range start
    };
    RulerRangeDrag mRangeDrag;

    void beginRulerRangeDrag(float x, double beat);
    void previewRulerRangeDrag(double beat);
    void finishRulerRangeDrag();
    void cancelRulerRangeDrag();
    void writeRulerRange(bool punch, double start, double end);
    void publishRangeToEngine(bool punch);

    // --- Track Reorder Drag State (Milestone F21) ---
    bool mIsDraggingTrackHeader{false};
    std::string mDragTrackSourceId;
    int mDragTrackTargetIndex{-1};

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
    void startRegionDragOrTrim(Track& track, Region& r, double clickBeat, float clickOffsetPixels, bool stretch = false);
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
    bool handleSectionMouseDown(const juce::MouseEvent& event);
    void handleSectionMouseDrag(juce::Point<float> pos);
    void handleSectionMouseUp();
    void showSectionContextMenu(const std::string& sectionId, juce::Point<float> pos);
    void selectRegionsInSection(const std::string& sectionId);
    std::vector<std::string> regionIdsForAction() const;
    bool moveSelectedRegions(double deltaBeats);
    void updateRubberBandSelection();
    void drawRubberBandSelection(juce::Graphics& g);
    void restoreRegionToStartState();
    void drawDragPreview(juce::Graphics& g, const Track& track, float yPos, float timelineStartX, float maxWidth);
    void drawAudioRegionEditHandles(juce::Graphics& g, const Region& r, float rx, float rw, float yPos, float rowHeight);
    void drawFadeWedges(juce::Graphics& g, const Region& r, float rx, float rw, float rectY, float rectBottom);
    void drawGainLine(juce::Graphics& g, const Region& r, float rx, float rw, float rectY, float rectBottom);
    void drawLoopHandle(juce::Graphics& g, const Region& r, float rx, float rw, float rectY, float rectBottom);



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
    // F73: turns the song into `.live/shadow_state.json` off this thread (made on first use).
    std::unique_ptr<class ShadowStateWriter> mShadowWriter;
    std::string mLastShadowKey;          // F73: what the shadow file held when last serialised
    juce::int64 mLastShadowFullMs{0};    // F73: when it was last serialised regardless
    std::string mLastWrittenPlayheadState;
    std::string mActiveHeaderConsoleDragTrackId;
    float mActiveHeaderConsoleDragStartValue{0.0f};
    bool mActiveHeaderConsoleDragExisted{false};
    bool mIsDraggingHeaderConsoleFader{false};
    std::string mActiveHeaderConsoleDragParam{"volume"};   // F68: "volume" or "pan"

    // F68 s2: automation lanes on track rows and the master row (MainComponentAutomation.cpp)
    static constexpr int kMasterLaneComboId = 9000;
    static constexpr float kMasterLaneHeight = 56.0f;
    struct AutomationRow { std::string targetId; std::vector<AutomationLane>* lanes{nullptr}; float y{0.0f}; float h{0.0f}; };
    struct PointHit { std::string targetId; AutomationPoint point; };
    struct AutomationClipboard { std::string parameterId; std::vector<AutomationPoint> points; };
    bool masterLaneSelected() const;
    std::vector<AutomationRow> automationRows();
    AutomationLane* rowLane(const AutomationRow& row, const std::string& parameterId) const;
    PointHit hitAutomationPoint(juce::Point<float> pos);
    const AutomationRow* automationRowAt(const std::vector<AutomationRow>& rows, juce::Point<float> pos) const;
    bool handleAutomationMouseDown(const juce::MouseEvent& event);
    void selectAutomationPoint(const std::string& targetId, const std::string& pointId, bool toggle);
    void showAutomationCurveMenu(const std::string& targetId);
    void handleAutomationDoubleClick(juce::Point<float> pos);
    void handleAutomationPointDrag(juce::Point<float> pos);
    void finishAutomationPointDrag(juce::Point<float> pos);
    bool automationPointUnderMouse(juce::Point<float> pos);
    std::string activeAutomationTarget() const;
    bool handleAutomationShortcuts(int keyCode, const juce::KeyPress& key);
    bool selectWholeAutomationLane(const std::string& param);
    bool copyAutomationSelection(const std::string& param);
    bool pasteAutomationClipboard(const std::string& param);
    juce::Path automationCurvePath(const AutomationLane* lane, float yPos, float fallback, const std::string& param) const;
    void paintAutomationLane(juce::Graphics& g, const std::vector<AutomationLane>& lanes, float yPos,
                             float staticVolume, float staticPan, const std::string& targetId);
    void paintMasterLaneRow(juce::Graphics& g);
    void runFreezeComparison(const std::string& trackId, bool playLive);
    void setHeaderFreezeJob(const std::string& trackId, TrackHeaderComponent::FreezeJob state, const juce::String& why = {});
    std::vector<std::string> mSelectedAutomationPoints;
    std::string mSelectedAutomationTarget;
    AutomationClipboard mAutomationClipboard;
    bool mMasterLaneWasSelected{false};

    // F68 s2: fader/pan drags -- a recording gesture or a plain move (MainComponentMixGestures.cpp)
    void beginStripDrag(const std::string& id, const std::string& parameterId, float value);
    void moveStripControl(const std::string& id, const std::string& parameterId, float value);
    void endStripDrag(const std::string& id, const std::string& parameterId, float value);
    bool gestureOwns(const std::string& id, const std::string& parameterId) const;
    void sampleGesture(double beat, float value);
    void tickStripGesture(double beat);
    void finishStripGesture();
    void showAutomatedStripValues(double beat);
    void noteLaneOverridesStatic(const Track& track, const std::string& parameterId);

    struct ActiveGestureState {
        bool active{false};
        std::string trackId;
        std::string parameterId;
        TrackAutomationMode mode{TrackAutomationMode::Touch};
        bool isGrabbed{false};
        bool latchHolding{false};
        double lastSampledBeat{-1.0};
        float lastSampledValue{0.0f};
        std::vector<AutomationPoint> rawPoints;
    };
    ActiveGestureState mActiveGesture;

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
    /** F53 s4: the compact memory/dropout verdict the status bar shows when it needs
        attention. Rebuilt at most once a second: building it asks Windows and locks
        the engine's counters, and the status bar is refreshed many times a second. */
    ResourceHealth mResourceHealth;
    juce::int64 mResourceHealthCheckedMs{0};
    /** How the flashed message is painted. A refusal used to be shown in the
        Ok colour, which says the opposite of what it means (F33c s3). */
    MetalStatusBar::Severity mFlashMessageSeverity{MetalStatusBar::Severity::Ok};
    uint64_t mLastReconcileUndoVer{0};
    uint64_t mWindowTracksVersion{0};   // R32: last UndoStack tracks version the headers were built for

    struct PresetCacheEntry {
        std::string name, presetKey, unavailableReason;
        bool available{false}, previewReady{false};
        int waveShape{0};
        float attack{0.0f};
        float decay{0.0f};
        float sustain{0.0f};
        float release{0.0f};
        std::string sfzPath;
        std::string category{"Uncategorized"};
        bool bringsEffects{false};   // F64: the preset file lists its own "inserts"
    };
    std::vector<PresetCacheEntry> mPresetCache;
    void cachePresets();
    void previewInstrument(const std::string& preset, bool bypass);
    std::string getInstrumentNameForTrack(const Track& track) const;
    void showInstrumentPickerMenu(const std::string& trackId, juce::Component* targetComponent);
    void useInstrumentPreset(const std::string& trackId, const std::string& presetKey);   // F64: one door
    void showInstrumentFinder(const std::string& trackId);                               // F64
    void promptSaveTrackPatch(const std::string& trackId);                               // F64
    void showInsertPickerMenu(const std::string& trackId, juce::Component* targetComponent);

    std::unique_ptr<juce::TooltipWindow> mTooltipWindow;

    // JobQueue copies completion lambdas on its worker thread. A standard weak
    // token is safe to copy there; the raw component pointer is touched only on
    // the message thread after this token proves the component is still alive.
    std::shared_ptr<int> mAliveToken = std::make_shared<int>(0);
    // F49 s1: the Versions window's panel while it is open (a VersionsPanel; held as a
    // Component so this header does not pull the version store into every file).
    juce::Component::SafePointer<juce::Component> mVersionsPanel;
    juce::Component::SafePointer<juce::Component> mCollaborationPanel;
    juce::Component::SafePointer<juce::Component> mExplorePanel;   // F54
    juce::Component::SafePointer<juce::Component> mInstrumentFinder;   // F64
    juce::Component::SafePointer<juce::Component> mStylePacksPanel;   // F55
    juce::Component::SafePointer<juce::Component> mRecordSetupPanel;  // F57 s1
    /** Says a sentence both in the status bar and in the Versions window, if it is open. */
    void sayAboutVersions(const std::string& sentence, bool ok);
    /** The song session (SongSwitch) this window last set its view up for. When the
        agent replaces the song, the timer sees the session move and resets the view. */
    uint64_t mSeenSongSession{currentSongSession()};
    void resetViewForReplacedSong();
    void ensureProjectJobIdentity();
    ProjectJobContext makeProjectJobContext(std::vector<std::string> affectedIds);
    void invalidateCurrentProjectJobs(const std::string& reason);
    bool claimProjectJobCompletion(const Job& job, const ProjectJobContext& context,
                                   const char* operationName);

    // R19 Sitting 3: Periodic cleanup
    uint32_t mLastSweepTimeMs{juce::Time::getMillisecondCounter()};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainComponent)
};

} // namespace MusiqueBox
