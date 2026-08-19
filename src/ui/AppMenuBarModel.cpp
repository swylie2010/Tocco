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
    addMenuItem(m, kFileSave, "Save Project", "Ctrl+S");
    addMenuItem(m, kFileSaveAs, "Save Project As...", "Ctrl+Shift+S");
    m.addSeparator();
    addMenuItem(m, kFileImport, "Import Audio/MIDI File...", "Ctrl+I");
    addMenuItem(m, kFileExport, "Export WAV...", "Ctrl+E");
    addMenuItem(m, kFileExportMidi, "Export MIDI File...", "Ctrl+Shift+M");
    addMenuItem(m, kFileExportMusicXml, "Export MusicXML...", "Ctrl+Shift+X");
    m.addItem(kFilePrint, "Print Score...");
    m.addItem(kFileSetKey, "Set Project Key...");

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
    return m;
}

juce::PopupMenu AppMenuBarModel::buildViewMenu() const {
    juce::PopupMenu m;
    m.addItem(kViewToggleLoops, "Loops Panel", true, queryState(mCallbacks.loopsVisible));
    m.addItem(kViewToggleMixer, "Mixer Panel", true, queryState(mCallbacks.mixerVisible));
    m.addItem(kViewToggleAutomation, "Automation Mode", true, queryState(mCallbacks.automationActive));
    m.addItem(kViewToggleScore, "Score View", true, queryState(mCallbacks.scoreVisible));
    return m;
}

juce::PopupMenu AppMenuBarModel::buildTrackMenu() const {
    juce::PopupMenu m;
    m.addItem(kTrackAddMidi, "Add MIDI Track");
    m.addItem(kTrackAddAudio, "Add Audio Track");
    m.addItem(kTrackAddDrummer, "Add Drummer Track");
    m.addItem(kTrackAddBus, "Add Bus Track");
    return m;
}

juce::PopupMenu AppMenuBarModel::buildPlaybackMenu() const {
    juce::PopupMenu m;
    addMenuItem(m, kPlaybackPlay, "Play", "Space");
    addMenuItem(m, kPlaybackStop, "Stop", "Space");
    addMenuItem(m, kPlaybackRecord, "Record", "R");
    return m;
}

juce::PopupMenu AppMenuBarModel::buildOptionsMenu() const {
    juce::PopupMenu m;
    m.addItem(kOptionsFinish, "Change Finish...");
    m.addItem(kOptionsAudioSettings, "Audio Settings...");
    m.addItem(kOptionsScanPlugins, "Scan VST3 Plugins...");
    m.addSeparator();
    m.addItem(kOptionsShowFinishButton, "Show Finish button in toolbar", true, queryState(mCallbacks.finishButtonVisible));
    return m;
}

juce::PopupMenu AppMenuBarModel::buildHelpMenu() const {
    juce::PopupMenu m;
    addMenuItem(m, kHelpShow, "Tocco Help", "F1");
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
        case kFileSave:               invoke(mCallbacks.saveProject); break;
        case kFileSaveAs:             invoke(mCallbacks.saveProjectAs); break;
        case kFileImport:             invoke(mCallbacks.importFile); break;
        case kFileExport:             invoke(mCallbacks.exportFile); break;
        case kFileExportMidi:         invoke(mCallbacks.exportMidiFile); break;
        case kFileExportMusicXml:     invoke(mCallbacks.exportMusicXml); break;
        case kFilePrint:              invoke(mCallbacks.printScore); break;
        case kFileSetKey:             invoke(mCallbacks.setProjectKey); break;
        case kEditUndo:               invoke(mCallbacks.undo); break;
        case kEditRedo:               invoke(mCallbacks.redo); break;
        case kEditCut:                invoke(mCallbacks.cut); break;
        case kEditCopy:               invoke(mCallbacks.copy); break;
        case kEditPaste:              invoke(mCallbacks.paste); break;
        case kViewToggleLoops:        invoke(mCallbacks.toggleLoops); break;
        case kViewToggleMixer:        invoke(mCallbacks.toggleMixer); break;
        case kViewToggleAutomation:   invoke(mCallbacks.toggleAutomation); break;
        case kViewToggleScore:        invoke(mCallbacks.toggleScore); break;
        case kTrackAddMidi:           invoke(mCallbacks.addMidiTrack); break;
        case kTrackAddAudio:          invoke(mCallbacks.addAudioTrack); break;
        case kTrackAddDrummer:        invoke(mCallbacks.addDrummerTrack); break;
        case kTrackAddBus:            invoke(mCallbacks.addBusTrack); break;
        case kPlaybackPlay:           invoke(mCallbacks.play); break;
        case kPlaybackStop:           invoke(mCallbacks.stop); break;
        case kPlaybackRecord:         invoke(mCallbacks.record); break;
        case kOptionsFinish:          invoke(mCallbacks.showFinishMenu); break;
        case kOptionsAudioSettings:   invoke(mCallbacks.showAudioSettings); break;
        case kOptionsScanPlugins:     invoke(mCallbacks.scanPlugins); break;
        case kOptionsShowFinishButton: invoke(mCallbacks.toggleFinishButton); break;
        case kHelpShow:               invoke(mCallbacks.showHelp); break;
        case kHelpAbout:              invoke(mCallbacks.showAbout); break;
        default: break; // 0 = dismissed with no selection.
    }
}

} // namespace MusiqueBox
