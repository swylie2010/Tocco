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
        kFileNew = 1, kFileNewFromTemplate, kFileOpen, kFileSave, kFileSaveAs, kFileImport, kFileExport, kFileExportMidi, kFileExportMusicXml, kFilePrint, kFileSetKey,
        kEditUndo, kEditRedo, kEditCut, kEditCopy, kEditPaste,
        kViewToggleLoops, kViewToggleMixer, kViewToggleAutomation, kViewToggleScore,
        kTrackAddMidi, kTrackAddAudio, kTrackAddDrummer, kTrackAddBus,
        kPlaybackPlay, kPlaybackStop, kPlaybackRecord,
        kOptionsFinish, kOptionsAudioSettings, kOptionsScanPlugins, kOptionsShowFinishButton,
        kHelpShow, kHelpAbout,
    };

    /** One callback per menu action, filled in by MainComponent. The state
        queries at the bottom are optional (used only to tick/enable items);
        an unset one is read as "false" rather than crashing. */
    struct Callbacks {
        // --- File ---
        std::function<void()> newProject;
        std::function<void()> newFromTemplate;
        std::function<void()> openProject;
        std::function<void()> saveProject;
        std::function<void()> saveProjectAs;
        std::function<void()> importFile;
        std::function<void()> exportFile;
        std::function<void()> exportMidiFile;
        std::function<void()> exportMusicXml;
        std::function<void()> printScore;
        std::function<void()> setProjectKey;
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
        std::function<void()> toggleAutomation;
        std::function<void()> toggleScore;

        // --- Track ---
        std::function<void()> addMidiTrack;
        std::function<void()> addAudioTrack;
        std::function<void()> addDrummerTrack;
        std::function<void()> addBusTrack;

        // --- Playback ---
        std::function<void()> play;
        std::function<void()> stop;
        std::function<void()> record;

        // --- Options ---
        std::function<void()> showFinishMenu;
        std::function<void()> showAudioSettings;
        std::function<void()> scanPlugins;
        std::function<void()> toggleFinishButton;
        std::function<bool()> finishButtonVisible;

        // --- Help (kept light per S3) ---
        std::function<void()> showHelp;
        std::function<void()> showAbout;

        // --- Read-only state, for ticks/enablement only ---
        std::function<bool()> loopsVisible;
        std::function<bool()> mixerVisible;
        std::function<bool()> automationActive;
        std::function<bool()> scoreVisible;
        std::function<bool()> canUndo;
        std::function<bool()> canRedo;
    };

    explicit AppMenuBarModel(Callbacks callbacks);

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

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AppMenuBarModel)
};

} // namespace MusiqueBox
