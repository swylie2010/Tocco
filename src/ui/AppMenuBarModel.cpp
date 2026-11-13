/**
 * AppMenuBarModel.cpp — builds the seven top-level popups and routes their
 * item IDs back to the callback MainComponent wired for that action. See the
 * header for why this class holds std::functions instead of a MainComponent&.
 */
#include <ui/AppMenuBarModel.h>

namespace MusiqueBox {

// MenuItemId lives on the class (AppMenuBarModel.h) so tests can reference it
// too. IDs only need to be unique within the PopupMenu they're added to, but
// keeping them globally unique lets menuItemSelected() switch on the ID alone
// without also checking topLevelMenuIndex — one flat, readable dispatch table.
namespace {
// Reads an optional state-query callback, defaulting to false when the
// caller didn't wire one — so a partially-configured model (e.g. a test)
// never dereferences an empty std::function.
bool queryState(const std::function<bool()>& query) {
    return query ? query() : false;
}

void addMenuItem(juce::PopupMenu& m, int id, const juce::String& text, const juce::String& shortcut, bool isEnabled = true, bool isTicked = false) {
    juce::PopupMenu::Item item (text);
    item.itemID = id;
    item.isEnabled = isEnabled;
    item.isTicked = isTicked;
    item.shortcutKeyDescription = shortcut;
    m.addItem (item);
}
}

AppMenuBarModel::AppMenuBarModel(Callbacks callbacks) : mCallbacks(std::move(callbacks)) {}

juce::StringArray AppMenuBarModel::getMenuBarNames() {
    return { "File", "Edit", "View", "Track", "Playback", "Options", "Help" };
}

juce::PopupMenu AppMenuBarModel::getMenuForIndex(int topLevelMenuIndex, const juce::String&) {
    switch (topLevelMenuIndex) {
        case 0: return buildFileMenu();
        case 1: return buildEditMenu();
        case 2: return buildViewMenu();
        case 3: return buildTrackMenu();
        case 4: return buildPlaybackMenu();
        case 5: return buildOptionsMenu();
        case 6: return buildHelpMenu();
        default: return {};
    }
}

juce::PopupMenu AppMenuBarModel::buildFileMenu() const {
    juce::PopupMenu m;
    addMenuItem(m, kFileNew, "New Project", "Ctrl+N");
    addMenuItem(m, kFileNewFromTemplate, "New from Template...", "Ctrl+Shift+N");
    addMenuItem(m, kFileOpen, "Open Project...", "Ctrl+O");
    addMenuItem(m, kFileOpenWithoutPlugins, "Open Without Plugins...", "");
    addMenuItem(m, kFileSave, "Save Project", "Ctrl+S");
    addMenuItem(m, kFileSaveAs, "Save Project As...", "Ctrl+Shift+S");
    // F49 s1. Beside Save because it IS a kind of save: this state of the song, by name.
    m.addItem(kFileSaveNamedVersion, "Save Named Version...");
    m.addItem(kFileShowVersions, "Versions...");
    m.addSeparator();
    addMenuItem(m, kFileImport, "Import Audio/MIDI File...", "Ctrl+I");
    m.addItem(kFileImportStemsFolder, "Import a Stems Folder...");   // R39: every file of one export, lined up at the start
    m.addItem(kFileImportMovie, "Import Movie...");
    m.addItem(kViewMovie, "Movie Window...");
    addMenuItem(m, kFileAnalyzeSong, "Import Song...", "Ctrl+Shift+I");
    addMenuItem(m, kFileAdoptAnalysis, "Use This Tempo & Key", "");
    addMenuItem(m, kFileSeparateStems, "Separate Into Stems...", "Ctrl+Shift+D");
    addMenuItem(m, kFileExport, "Export Audio...", "Ctrl+E");
    m.addItem(kFileExportStems, "Export Stems...");
    addMenuItem(m, kFileExportForOstinati, "Export for Ostinati...", "Ctrl+Shift+O");
    addMenuItem(m, kFileExportMidi, "Export MIDI File...", "Ctrl+Shift+M");
    addMenuItem(m, kFileExportMusicXml, "Export MusicXML...", "Ctrl+Shift+X");
    m.addItem(kFilePrint, "Print Score...");
    m.addItem(kFileSetKey, "Set Project Key...");
    m.addItem(kFileTransposeProject, "Transpose Project...");
    m.addItem(kFileCheckProjectAudio, "Check Project Audio...");
    // R22 s2 rule 4: the repair path for a file that moved. It sits beside
    // "Check Project Audio..." because that is the item that tells you one is
    // missing, and being told without being able to fix it is the worst of the
    // two states.
    m.addItem(kFileRelinkMissingAudio, "Relink Missing Audio...");
    m.addSeparator();
    // R20 s3: each of these executed a finished, correctly routed command that
    // no human could reach -- the functions had no callers at all.
    m.addItem(kFileFinishSong, "Finish Song...");
    m.addItem(kFileExportMovie, "Finish Song: Soundtrack / Movie...");
    m.addItem(kFileArchiveProject, "Archive Project...");
    m.addItem(kFileSongNotes, "Song Notes...");
    m.addItem(kFileSongFeel, "Song Feel...");   // R39
    m.addItem(kFileWhatIHeard, "What I Heard...");
    m.addItem(kFileMusicalIdeas, "Musical Ideas...");   // Hearing H5a: the ideas an AI draws on; the person's word on each   // Hearing H3: an AI's reading of the song, the person corrects it
    m.addSeparator();
    m.addItem(kFileProposeArrangement, "Propose Arrangement");
    m.addItem(kFileGenerateVariation, "Generate Variation");
    m.addItem(kFileCompareVariation, "Compare Variation (Original / New)");
    m.addItem(kFileKeepVariation, "Keep This Variation");
    m.addItem(kFileDiscardVariation, "Discard Variation");

    juce::StringArray recent = mCallbacks.getRecentFiles ? mCallbacks.getRecentFiles() : juce::StringArray();
    if (!recent.isEmpty()) {
        juce::PopupMenu recentMenu;
        for (int i = 0; i < recent.size(); ++i) {
            recentMenu.addItem(1000 + i, recent[i]);
        }
        m.addSubMenu("Open Recent", recentMenu);
    }
    return m;
}

juce::PopupMenu AppMenuBarModel::buildEditMenu() const {
    juce::PopupMenu m;
    addMenuItem(m, kEditUndo, "Undo", "Ctrl+Z", queryState(mCallbacks.canUndo));
    addMenuItem(m, kEditRedo, "Redo", "Ctrl+Y", queryState(mCallbacks.canRedo));
    m.addSeparator();
    addMenuItem(m, kEditCut, "Cut", "Ctrl+X");
    addMenuItem(m, kEditCopy, "Copy", "Ctrl+C");
    addMenuItem(m, kEditPaste, "Paste", "Ctrl+V");
    // Sowily, 2026-09-13, on the File menu having grown by stacking: "Anything with the
    // term Edit in it, to me, would go under the Edit heading." The ids keep their old
    // kFile* names on purpose -- menu ids are the contract tests drive, and must not move.
    m.addSeparator();
    m.addItem(kFilePitchEditor, "Pitch Editor...");
    m.addItem(kFileTimingEditor, "Timing Editor...");
    return m;
}

juce::PopupMenu AppMenuBarModel::buildViewMenu() const {
    juce::PopupMenu m;
    m.addItem(kLearnPractice, "Learn / Practice...");
    m.addItem(kViewRemote, "Remote & Companion...");
    m.addItem(kViewToggleLoops, "Loops Panel", true, queryState(mCallbacks.loopsVisible));
    m.addItem(kViewToggleMixer, "Mixer Panel", true, queryState(mCallbacks.mixerVisible));
    m.addItem(kViewToggleListen, "Perception / Listen Panel", true, queryState(mCallbacks.listenVisible));
    m.addItem(kViewToggleAutomation, "Automation Mode", true, queryState(mCallbacks.automationActive));
    m.addItem(kViewToggleScore, "Score View", true, queryState(mCallbacks.scoreVisible));
    m.addItem(kViewToggleTempoLane, "Tempo Lane", true, queryState(mCallbacks.tempoLaneVisible));
    return m;
}

juce::PopupMenu AppMenuBarModel::buildTrackMenu() const {
    juce::PopupMenu m;
    m.addItem(kTrackAddMidi, "Add MIDI Track");
    m.addItem(kTrackAddAudio, "Add Audio Track");
    m.addItem(kTrackAddGuitarBass, "Add Guitar or Bass Track");   // F70
    m.addItem(kTrackAddDrummer, "Add Drummer Track");
    m.addItem(kTrackAddBus, "Add Bus Track");
    m.addItem(kTrackAddSection, "Add Section");   // R36
    return m;
}

juce::PopupMenu AppMenuBarModel::buildPlaybackMenu() const {
    juce::PopupMenu m;
    addMenuItem(m, kPlaybackPlay, "Play", "Space");
    addMenuItem(m, kPlaybackStop, "Stop", "Space");
    addMenuItem(m, kPlaybackRecord, "Record", "R");
    m.addSeparator();
    // F57 s1. K and Shift+K are notes while Musical Typing is on, so there they
    // play a note and these stay one click away here.
    addMenuItem(m, kPlaybackMetronome, "Metronome", "K", true, queryState(mCallbacks.metronomeOn));
    addMenuItem(m, kPlaybackCountIn, "Count-in", "Shift+K", true, queryState(mCallbacks.countInOn));
    addMenuItem(m, kPlaybackRecordSetup, "Recording Setup && Tuner...", "Ctrl+U");
    m.addSeparator();
    m.addItem(kPlaybackTogglePunch, "Toggle Punch In/Out", true, queryState(mCallbacks.punchActive));
    m.addItem(kPlaybackEditPunchRange, "Edit Punch Range", true, queryState(mCallbacks.editingPunchRange));
    m.addSeparator();
    // R30 s1: playing the cycle, editing it and removing it are three choices.
    // The ruler no longer makes any of them for you.
    addMenuItem(m, kPlaybackToggleCycle, "Cycle (loop playback)", "C", true, queryState(mCallbacks.cycleActive));
    m.addItem(kPlaybackEditCycleRange, "Edit Cycle Range", true, queryState(mCallbacks.editingCycleRange));
    m.addItem(kPlaybackClearCycle, "Clear Cycle", queryState(mCallbacks.cycleRangeExists), false);
    return m;
}

juce::PopupMenu AppMenuBarModel::buildOptionsMenu() const {
    juce::PopupMenu m;
    // R32: first in Options, so a person looking for "how do I use this with an AI" finds it.
    m.addItem(kOptionsConnectAi, "Connect an AI...");
    m.addSeparator();
    m.addItem(kOptionsFinish, "Change Finish...");
    m.addItem(kOptionsAudioSettings, "Audio Settings...");
    m.addItem(kOptionsDriverTrim, "Driver Trim...");
    m.addItem(kOptionsScanPlugins, "Plugin Manager & Scan...");
    m.addSeparator();
    m.addItem(kOptionsCheckAudioSafety, "Check audio safety");
    m.addItem(kOptionsMemoryAndResources, "Memory and Resources...");
    m.addItem(kOptionsStylePacks, "Style Packs...");
    m.addItem(kOptionsGeneratedAudioCleanup, "Generated audio cleanup", true, queryState(mCallbacks.generatedAudioCleanupEnabled));
    m.addSeparator();
    m.addItem(kOptionsShowFinishButton, "Show Finish button in toolbar", true, queryState(mCallbacks.finishButtonVisible));
    m.addSeparator();
    m.addItem(kOptionsRunControlHarness, "Check My Controls...");
    m.addItem(kOptionsShowControlHarnessReport, "Control Report...");
    return m;
}

juce::PopupMenu AppMenuBarModel::buildHelpMenu() const {
    juce::PopupMenu m;
    addMenuItem(m, kHelpShow, "Tocco Help", "F1");
    m.addItem(kHelpLicenceReport, "Licence Report...");
    m.addItem(kHelpVerifyLoopPack, "Verify Loop Pack...");
    m.addItem(kHelpMusicalOperations, "Musical Operations...");
    m.addItem(kHelpInstallSpeechReader, "Install Speech Reader...");
    m.addItem(kHelpAbout, "About Tocco...");
    return m;
}

void AppMenuBarModel::menuItemSelected(int menuItemID, int /*topLevelMenuIndex*/) {
    if (menuItemID >= 1000 && menuItemID < 1050) {
        juce::StringArray recent = mCallbacks.getRecentFiles ? mCallbacks.getRecentFiles() : juce::StringArray();
        int idx = menuItemID - 1000;
        if (idx >= 0 && idx < recent.size()) {
            if (mCallbacks.openRecentFile) {
                mCallbacks.openRecentFile(recent[idx].toStdString());
            }
        }
        return;
    }
    // A thin ID -> callback dispatch; every branch just forwards to whatever
    // MainComponent wired in (rule S3 — no logic lives here).
    auto invoke = [](const std::function<void()>& fn) { if (fn) fn(); };
    switch (menuItemID) {
        case kFileNew:               invoke(mCallbacks.newProject); break;
        case kFileNewFromTemplate:   invoke(mCallbacks.newFromTemplate); break;
        case kFileOpen:               invoke(mCallbacks.openProject); break;
        case kFileOpenWithoutPlugins: invoke(mCallbacks.openWithoutPlugins); break;
        case kFileSave:               invoke(mCallbacks.saveProject); break;
        case kFileSaveAs:             invoke(mCallbacks.saveProjectAs); break;
        case kFileImport:             invoke(mCallbacks.importFile); break;
        case kFileImportMovie: invoke(mCallbacks.importMovie); break;
        case kViewMovie: invoke(mCallbacks.showMovie); break;
        case kLearnPractice: invoke(mCallbacks.showLessons); break;
        case kViewRemote: invoke(mCallbacks.showRemote); break;
        case kFileExportMovie: invoke(mCallbacks.exportMovie); break;
        case kFileAnalyzeSong:        invoke(mCallbacks.analyzeSong); break;
        case kFileAdoptAnalysis:     invoke(mCallbacks.adoptAnalysis); break;
        case kFileSeparateStems:     invoke(mCallbacks.separateStems); break;
        case kFileExport:             invoke(mCallbacks.exportFile); break;
        case kFileExportForOstinati: invoke(mCallbacks.exportForOstinati); break;
        case kFileExportMidi:         invoke(mCallbacks.exportMidiFile); break;
        case kFileExportMusicXml:     invoke(mCallbacks.exportMusicXml); break;
        case kFilePrint:              invoke(mCallbacks.printScore); break;
        case kFileSetKey:             invoke(mCallbacks.setProjectKey); break;
        case kFileTransposeProject:   invoke(mCallbacks.transposeProject); break;
        case kFileCheckProjectAudio:  invoke(mCallbacks.checkProjectAudio); break;
        case kFileRelinkMissingAudio: invoke(mCallbacks.relinkMissingAudio); break;
        case kFileExportStems:        invoke(mCallbacks.exportStems); break;
        case kFileFinishSong:         invoke(mCallbacks.finishSong); break;
        case kFileArchiveProject:     invoke(mCallbacks.archiveProject); break;
        case kFileSongNotes:          invoke(mCallbacks.songNotes); break;
        case kFileSongFeel:           invoke(mCallbacks.songFeel); break;
        case kFileImportStemsFolder:  invoke(mCallbacks.importStemsFolder); break;
        case kFileWhatIHeard:         invoke(mCallbacks.whatIHeard); break;
        case kFileMusicalIdeas:       invoke(mCallbacks.musicalIdeas); break;
        case kFileProposeArrangement: invoke(mCallbacks.proposeArrangement); break;
        case kFileGenerateVariation:  invoke(mCallbacks.generateVariation); break;
        case kFileCompareVariation:   invoke(mCallbacks.compareVariation); break;
        case kFileKeepVariation:      invoke(mCallbacks.keepVariation); break;
        case kFileDiscardVariation:   invoke(mCallbacks.discardVariation); break;
        case kFilePitchEditor:        invoke(mCallbacks.openPitchEditor); break;
        case kFileTimingEditor:       invoke(mCallbacks.openTimingEditor); break;
        case kFileSaveNamedVersion:   invoke(mCallbacks.saveNamedVersion); break;
        case kFileShowVersions:       invoke(mCallbacks.showVersions); break;
        case kEditUndo:              invoke(mCallbacks.undo); break;
        case kEditRedo:               invoke(mCallbacks.redo); break;
        case kEditCut:                invoke(mCallbacks.cut); break;
        case kEditCopy:               invoke(mCallbacks.copy); break;
        case kEditPaste:              invoke(mCallbacks.paste); break;
        case kViewToggleLoops:        invoke(mCallbacks.toggleLoops); break;
        case kViewToggleMixer:        invoke(mCallbacks.toggleMixer); break;
        case kViewToggleListen:       invoke(mCallbacks.toggleListen); break;
        case kViewToggleAutomation:   invoke(mCallbacks.toggleAutomation); break;
        case kViewToggleScore:        invoke(mCallbacks.toggleScore); break;
        case kViewToggleTempoLane:    invoke(mCallbacks.toggleTempoLane); break;
        case kTrackAddMidi:           invoke(mCallbacks.addMidiTrack); break;
        case kTrackAddAudio:          invoke(mCallbacks.addAudioTrack); break;
        case kTrackAddDrummer:        invoke(mCallbacks.addDrummerTrack); break;
        case kTrackAddBus:            invoke(mCallbacks.addBusTrack); break;
        case kTrackAddSection:        invoke(mCallbacks.addSection); break;
        case kTrackAddGuitarBass:     invoke(mCallbacks.addGuitarBassTrack); break;   // F70
        case kPlaybackPlay:           invoke(mCallbacks.play); break;
        case kPlaybackStop:           invoke(mCallbacks.stop); break;
        case kPlaybackRecord:         invoke(mCallbacks.record); break;
        case kPlaybackTogglePunch:   invoke(mCallbacks.togglePunch); break;
        case kPlaybackToggleCycle:     invoke(mCallbacks.toggleCycle); break;
        case kPlaybackEditCycleRange:  invoke(mCallbacks.editCycleRange); break;
        case kPlaybackClearCycle:      invoke(mCallbacks.clearCycle); break;
        case kPlaybackEditPunchRange:  invoke(mCallbacks.editPunchRange); break;
        case kPlaybackMetronome:       invoke(mCallbacks.toggleMetronome); break;
        case kPlaybackCountIn:         invoke(mCallbacks.toggleCountIn); break;
        case kPlaybackRecordSetup:     invoke(mCallbacks.showRecordSetup); break;
        case kOptionsFinish:          invoke(mCallbacks.showFinishMenu); break;
        case kOptionsAudioSettings:   invoke(mCallbacks.showAudioSettings); break;
        case kOptionsDriverTrim:      invoke(mCallbacks.adjustDriverTrim); break;
        case kOptionsScanPlugins:     invoke(mCallbacks.scanPlugins); break;
        case kOptionsShowFinishButton: invoke(mCallbacks.toggleFinishButton); break;
        case kOptionsCheckAudioSafety: invoke(mCallbacks.checkAudioSafety); break;
        case kOptionsMemoryAndResources: invoke(mCallbacks.showMemoryAndResources); break;
        case kOptionsConnectAi: invoke(mCallbacks.showConnectAi); break;
        case kOptionsStylePacks:      invoke(mCallbacks.showStylePacks); break;
        case kOptionsGeneratedAudioCleanup: invoke(mCallbacks.toggleGeneratedAudioCleanup); break;
        case kOptionsRunControlHarness: invoke(mCallbacks.runControlHarness); break;
        case kOptionsShowControlHarnessReport: invoke(mCallbacks.showControlHarnessReport); break;
        case kHelpShow:               invoke(mCallbacks.showHelp); break;
        case kHelpLicenceReport:      invoke(mCallbacks.showLicenceReport); break;
        case kHelpVerifyLoopPack:     invoke(mCallbacks.verifyLoopPack); break;
        case kHelpMusicalOperations:  invoke(mCallbacks.showMusicalOperations); break;
        case kHelpInstallSpeechReader: invoke(mCallbacks.installSpeechReader); break;
        case kHelpAbout:              invoke(mCallbacks.showAbout); break;
        default: break; // 0 = dismissed with no selection.
    }
}

bool AppMenuBarModel::hasCallbackFor(int menuItemId) const {
    switch (menuItemId) {
        case kFileImportMovie: return static_cast<bool>(mCallbacks.importMovie);
        case kViewMovie: return static_cast<bool>(mCallbacks.showMovie);
        case kLearnPractice: return static_cast<bool>(mCallbacks.showLessons);
        case kViewRemote: return static_cast<bool>(mCallbacks.showRemote);
        case kFileExportMovie: return static_cast<bool>(mCallbacks.exportMovie);
        case kFileExportStems:        return static_cast<bool>(mCallbacks.exportStems);
        case kFileFinishSong:         return static_cast<bool>(mCallbacks.finishSong);
        case kFileArchiveProject:     return static_cast<bool>(mCallbacks.archiveProject);
        case kFileSongNotes:          return static_cast<bool>(mCallbacks.songNotes);
        case kFileSongFeel:           return static_cast<bool>(mCallbacks.songFeel);
        case kFileImportStemsFolder:  return static_cast<bool>(mCallbacks.importStemsFolder);
        case kFileWhatIHeard:         return static_cast<bool>(mCallbacks.whatIHeard);
        case kFileMusicalIdeas:       return static_cast<bool>(mCallbacks.musicalIdeas);
        case kFileProposeArrangement: return static_cast<bool>(mCallbacks.proposeArrangement);
        case kFileGenerateVariation:  return static_cast<bool>(mCallbacks.generateVariation);
        case kFileCompareVariation:   return static_cast<bool>(mCallbacks.compareVariation);
        case kFileKeepVariation:      return static_cast<bool>(mCallbacks.keepVariation);
        case kFileDiscardVariation:   return static_cast<bool>(mCallbacks.discardVariation);
        case kFilePitchEditor:        return static_cast<bool>(mCallbacks.openPitchEditor);
        case kFileTimingEditor:       return static_cast<bool>(mCallbacks.openTimingEditor);
        case kFileSaveNamedVersion:   return static_cast<bool>(mCallbacks.saveNamedVersion);
        case kFileShowVersions:       return static_cast<bool>(mCallbacks.showVersions);
        case kFileRelinkMissingAudio: return static_cast<bool>(mCallbacks.relinkMissingAudio);
        case kOptionsRunControlHarness: return static_cast<bool>(mCallbacks.runControlHarness);
        case kOptionsShowControlHarnessReport: return static_cast<bool>(mCallbacks.showControlHarnessReport);
        case kOptionsDriverTrim:      return static_cast<bool>(mCallbacks.adjustDriverTrim);
        case kOptionsMemoryAndResources: return static_cast<bool>(mCallbacks.showMemoryAndResources);
        case kOptionsConnectAi: return static_cast<bool>(mCallbacks.showConnectAi);
        case kTrackAddSection: return static_cast<bool>(mCallbacks.addSection);
        case kOptionsStylePacks:      return static_cast<bool>(mCallbacks.showStylePacks);
        case kPlaybackToggleCycle:    return static_cast<bool>(mCallbacks.toggleCycle);
        case kPlaybackEditCycleRange: return static_cast<bool>(mCallbacks.editCycleRange);
        case kPlaybackClearCycle:     return static_cast<bool>(mCallbacks.clearCycle);
        case kPlaybackEditPunchRange: return static_cast<bool>(mCallbacks.editPunchRange);
        case kPlaybackMetronome:      return static_cast<bool>(mCallbacks.toggleMetronome);
        case kPlaybackCountIn:        return static_cast<bool>(mCallbacks.toggleCountIn);
        case kPlaybackRecordSetup:    return static_cast<bool>(mCallbacks.showRecordSetup);
        default:                      return false;
    }
}

} // namespace MusiqueBox
