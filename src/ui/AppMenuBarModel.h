/**
 * AppMenuBarModel.h — the always-visible top menu bar's juce::MenuBarModel.
 *
 * M2.5 Task 7 retires the standalone File button + its popup in favour of a
 * thin File/Edit/View/Track/Playback/Options/Help strip that never hides
 * (no auto-hide, no Alt-to-reveal — Sowily explicitly retired that behavior).
 *
 * This class owns NO application logic (skin/UI rule S3): every menu item
 * invokes a std::function callback that MainComponent supplies, each one a
 * thin lambda wrapping an EXISTING MainComponent method (or, for actions that
 * only exist inline inside MainComponent::buttonClicked today, the exact
 * button-click path a toolbar button already drives — see MainComponent's
 * initMenuBar() for which). Keeping the callbacks as plain std::functions
 * (rather than a MainComponent& reference + friendship) means this class can
 * be constructed and driven in isolation by a test with no MainComponent at
 * all, and a callback left unset is simply a no-op rather than a crash.
 */
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>

namespace MusiqueBox {

class AppMenuBarModel : public juce::MenuBarModel {
public:
    /** Stable PopupMenu item-ID -> action mapping. Public (rather than an
        implementation-detail enum hidden in the .cpp) so a headless test can
        drive a specific action via menuItemSelected() directly -- JUCE's
        PopupMenu is an async, native popup with no way to fabricate a click
        on a specific row, so this is the only headless entry point. */
    enum MenuItemId : int {
        kFileNew = 1, kFileNewFromTemplate, kFileOpen, kFileSave, kFileSaveAs, kFileImport, kFileAnalyzeSong, kFileAdoptAnalysis, kFileSeparateStems, kFileExport, kFileExportForOstinati, kFileExportMidi, kFileExportMusicXml, kFilePrint, kFileSetKey, kFileCheckProjectAudio,
        kEditUndo, kEditRedo, kEditCut, kEditCopy, kEditPaste,
        kViewToggleLoops, kViewToggleMixer, kViewToggleListen, kViewToggleAutomation, kViewToggleScore,
        kTrackAddMidi, kTrackAddAudio, kTrackAddDrummer, kTrackAddBus,
        kPlaybackPlay, kPlaybackStop, kPlaybackRecord, kPlaybackTogglePunch,
        kOptionsFinish, kOptionsAudioSettings, kOptionsScanPlugins, kOptionsShowFinishButton, kOptionsCheckAudioSafety, kOptionsGeneratedAudioCleanup,
        kHelpShow, kHelpLicenceReport, kHelpAbout,

        // R20 s3. Appended rather than slotted into the File group above so
        // that no existing id changes value: these numbers are the contract a
        // headless test drives menuItemSelected() with.
        kFileExportStems, kFileFinishSong, kFileArchiveProject,
        kFileProposeArrangement, kFileGenerateVariation, kFileKeepVariation,
        kFilePitchEditor,

        // R22 s2: the repair path for an audio file that moved.
        kFileRelinkMissingAudio,

        // F31c s2. Appended, not slotted in beside kHelpLicenceReport, so that no
        // existing id changes value: these numbers are the contract a headless
        // test drives menuItemSelected() with.
        kHelpVerifyLoopPack,

        // F32c s2. Appended for the same reason: the tempo lane's show/hide.
        kViewToggleTempoLane,

        // F32c s3. The whole song up or down, which the engine has been able to
        // do since F32 and which no control could reach.
        kFileTransposeProject,

        // F43c: appended so every previously published menu id stays stable.
        kFileCompareVariation, kFileDiscardVariation,

        // F44: self-check and its readable result. Appended to preserve IDs.
        kOptionsRunControlHarness, kOptionsShowControlHarnessReport,

        // F48 s2: the Timing editor. Appended to preserve IDs.
        kFileTimingEditor,

        // F49 s1: named versions that outlive Undo. Appended to preserve IDs.
        kFileSaveNamedVersion, kFileShowVersions,

        // F51 s1 (2026-09-17): driver trim left the sidebar. Appended to preserve IDs.
        kOptionsDriverTrim,

        // R30 s1 (2026-09-18): the ruler only seeks now; ranges are edited on
        // purpose from here. Appended to preserve IDs.
        kPlaybackToggleCycle, kPlaybackEditCycleRange, kPlaybackClearCycle, kPlaybackEditPunchRange,

        // F53 s1 (2026-09-27): what Tocco holds in memory. Appended to preserve IDs.
        kOptionsMemoryAndResources,

        // F54 (2026-10-03): the musical operations catalogue, readable. Appended to preserve IDs.
        kHelpMusicalOperations,

        // F55 (2026-10-03): install, check and remove style packs. Appended to preserve IDs.
        kOptionsStylePacks,

        // F57 s1 (2026-10-05): the click, the count-in and the recording setup +
        // tuner, each reachable from the menu and the keyboard. Appended to preserve IDs.
        kPlaybackMetronome, kPlaybackCountIn, kPlaybackRecordSetup,

        // F70 (2026-10-21): a track for a plugged-in guitar or bass, rig on. Appended to preserve IDs.
        kTrackAddGuitarBass,
        kFileOpenWithoutPlugins,
        // F72 (2026-10-23): the musician's own notes about the song. Appended to preserve IDs.
        kFileSongNotes,
        kFileImportMovie, kViewMovie, kFileExportMovie, kLearnPractice, kViewRemote,
        // R32 (2026-11-04): register Tocco with the AI apps on this PC. Appended to preserve IDs.
        kOptionsConnectAi,
        kTrackAddSection,
        // Hearing H2 (2026-11-07): install a speech reader, by the person's choice. Appended to preserve IDs.
        kHelpInstallSpeechReader,
        // Hearing H3 (2026-11-08): the What I Heard sheet. Appended to preserve IDs.
        kFileWhatIHeard,
        // Hearing H5a (2026-11-08): the catalogue of musical ideas. Appended to preserve IDs.
        kFileMusicalIdeas,
        // R39 (2026-11-12): how the song walks, in the person's word. Appended to preserve IDs.
        kFileSongFeel,
        // R39 (2026-11-12): a whole exported folder of stems, on one clock. Appended to preserve IDs.
        kFileImportStemsFolder,
    };

    /** One callback per menu action, filled in by MainComponent. The state
        queries at the bottom are optional (used only to tick/enable items);
        an unset one is read as "false" rather than crashing. */
    struct Callbacks {
        // --- File ---
        std::function<void()> newProject;
        std::function<void()> newFromTemplate;
        std::function<void()> openProject;
        std::function<void()> openWithoutPlugins;
        std::function<void()> saveProject;
        std::function<void()> saveProjectAs;
        std::function<void()> importFile;
        std::function<void()> importStemsFolder;   // R39
        std::function<void()> importMovie, showMovie, exportMovie, showLessons, showRemote;
        std::function<void()> analyzeSong;
        std::function<void()> adoptAnalysis;
        std::function<void()> separateStems;
        std::function<void()> exportFile;
        std::function<void()> exportForOstinati;
        std::function<void()> exportMidiFile;
        std::function<void()> exportMusicXml;
        std::function<void()> printScore;
        std::function<void()> setProjectKey;
        std::function<void()> transposeProject;
        std::function<void()> checkProjectAudio;
        // R22 s2 rule 4.
        std::function<void()> relinkMissingAudio;
        // R20 s3: six finished capabilities that had no place to click, plus
        // the pitch editor (s4).
        std::function<void()> exportStems;
        std::function<void()> finishSong;
        std::function<void()> archiveProject;
        std::function<void()> songNotes; // F72
        std::function<void()> songFeel;  // R39
        std::function<void()> proposeArrangement;
        std::function<void()> generateVariation;
        std::function<void()> keepVariation;
        std::function<void()> compareVariation;
        std::function<void()> discardVariation;
        std::function<void()> openPitchEditor;
        // F48 s2: move notes of a recording onto the beat.
        std::function<void()> openTimingEditor;
        // F49 s1: keep this version of the song by name; see and restore the kept ones.
        std::function<void()> saveNamedVersion;
        std::function<void()> showVersions;
        std::function<juce::StringArray()> getRecentFiles;
        std::function<void(std::string)> openRecentFile;

        // --- Edit ---
        std::function<void()> undo;
        std::function<void()> redo;
        std::function<void()> cut;
        std::function<void()> copy;
        std::function<void()> paste;

        // --- View (mutually-exclusive Loops/Mixer dock + Automation mode) ---
        std::function<void()> toggleLoops;
        std::function<void()> toggleMixer;
        std::function<void()> toggleListen;
        std::function<void()> toggleAutomation;
        std::function<void()> toggleScore;
        // F32c s2: the tempo lane is a band under the ruler, not a docked column,
        // so it toggles on its own rather than through the Loops/Mixer pair.
        std::function<void()> toggleTempoLane;

        // --- Track ---
        std::function<void()> addMidiTrack;
        std::function<void()> addAudioTrack;
        std::function<void()> addDrummerTrack;
        std::function<void()> addBusTrack;
        std::function<void()> addGuitarBassTrack;   // F70

        // --- Playback ---
        std::function<void()> play;
        std::function<void()> stop;
        std::function<void()> record;
        std::function<void()> togglePunch;
        // R30 s1
        std::function<void()> toggleCycle;
        std::function<void()> editCycleRange;
        std::function<void()> clearCycle;
        std::function<void()> editPunchRange;
        std::function<bool()> cycleActive;
        std::function<bool()> cycleRangeExists;
        std::function<bool()> editingCycleRange;
        std::function<bool()> editingPunchRange;

        // --- Options ---
        std::function<void()> showFinishMenu;
        std::function<void()> showAudioSettings;
        std::function<void()> adjustDriverTrim;
        std::function<void()> scanPlugins;
        std::function<void()> toggleFinishButton;
        std::function<bool()> finishButtonVisible;
        std::function<void()> checkAudioSafety;
        std::function<void()> showMemoryAndResources;
        std::function<void()> addSection;      // R36: Track > Add Section
        std::function<void()> showConnectAi;   // R32: Options > Connect an AI...
        std::function<void()> toggleGeneratedAudioCleanup;
        std::function<bool()> generatedAudioCleanupEnabled;
        std::function<void()> runControlHarness;
        std::function<void()> showControlHarnessReport;

        // --- Help (kept light per S3) ---
        std::function<void()> showHelp;
        std::function<void()> showLicenceReport;
        std::function<void()> verifyLoopPack;
        std::function<void()> showMusicalOperations;   // F54
        std::function<void()> installSpeechReader;     // Hearing H2
        std::function<void()> whatIHeard;              // Hearing H3
        std::function<void()> musicalIdeas;            // Hearing H5a
        std::function<void()> showStylePacks;          // F55
        std::function<void()> toggleMetronome;         // F57 s1
        std::function<void()> toggleCountIn;           // F57 s1
        std::function<void()> showRecordSetup;         // F57 s1
        std::function<void()> showAbout;

        // --- Read-only state, for ticks/enablement only ---
        std::function<bool()> loopsVisible;
        std::function<bool()> mixerVisible;
        std::function<bool()> listenVisible;
        std::function<bool()> automationActive;
        std::function<bool()> scoreVisible;
        std::function<bool()> tempoLaneVisible;
        std::function<bool()> punchActive;
        std::function<bool()> metronomeOn;   // F57 s1
        std::function<bool()> countInOn;     // F57 s1
        std::function<bool()> canUndo;
        std::function<bool()> canRedo;
    };

    explicit AppMenuBarModel(Callbacks callbacks);

    /** Whether a menu item has a callback wired to it at all.

        R20 s3: three of this milestone's doors write a file and so ask where to
        put it first. A headless test cannot answer JUCE's async FileChooser, and
        invoking them would open a real native dialog and stall the runner -- but
        the thing that was actually broken was that nothing assigned the callback,
        and this reports exactly that. It returns false if the assignment in
        MainComponent.cpp is deleted. */
    bool hasCallbackFor(int menuItemId) const;

    // --- juce::MenuBarModel ---
    juce::StringArray getMenuBarNames() override;
    juce::PopupMenu getMenuForIndex(int topLevelMenuIndex, const juce::String& menuName) override;
    void menuItemSelected(int menuItemID, int topLevelMenuIndex) override;

private:
    juce::PopupMenu buildFileMenu() const;
    juce::PopupMenu buildEditMenu() const;
    juce::PopupMenu buildViewMenu() const;
    juce::PopupMenu buildTrackMenu() const;
    juce::PopupMenu buildPlaybackMenu() const;
    juce::PopupMenu buildOptionsMenu() const;
    juce::PopupMenu buildHelpMenu() const;

    Callbacks mCallbacks;

    // F51 s2: a menu check's negative counterpart clears exactly one of these
    // callbacks in the separate test process, then requires that check to fail
    // by its own name. See ControlWorkflows.cpp.
    friend struct ControlWorkflowAccess;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AppMenuBarModel)
};

} // namespace MusiqueBox
