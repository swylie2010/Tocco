#pragma once

/**
 * PluginManagerDialog -- where the user decides which plugins Tocco knows about.
 *
 * HOW THE PIECES FIT
 *
 * The dialog is presentation only. Every decision it offers is stored by
 * AudioEngine (plugin_folders.txt and excluded_plugins.txt in the app data
 * directory) and reached through a command in CommandVocabulary, so the same
 * four actions are available to an AI agent over MCP without going through any
 * of this code. This class turns those into rows and buttons; it owns no rules.
 *
 * WHAT IT SHOWS, IN THREE BANDS
 *   1. Folders you added   -- extra places to search, each with Remove.
 *   2. Plugins found       -- what a scan turned up, each with Remove.
 *   3. Plugins you removed -- what Remove did, each with Restore.
 *
 * Band 3 exists because Remove has to be visibly undoable. Without it a user
 * who removed the wrong plugin has no way back and no evidence of what they
 * did -- the plugin would simply be gone with no record.
 *
 * WHY REMOVED IS NOT THE SAME AS QUARANTINED
 * Quarantine is Tocco's decision after a plugin crashed the scanner; removal
 * is the user's decision that they don't want it. Both keep a plugin out of a
 * scan, so if they looked alike the user could not tell which had happened.
 * They are labelled and coloured differently and live in different bands.
 *
 * MODAL LOOPS ARE OFF in this build, so the Add Folder browser must be the
 * async FileChooser and the dialog has to outlive the callback -- hence the
 * mFileChooser member rather than a local.
 */

#include <juce_gui_basics/juce_gui_basics.h>
#include <engine/AudioEngine.h>
#include <state/CommandVocabulary.h>

#include <functional>
#include <memory>
#include <vector>

namespace MusiqueBox {

/**
 * One line: some text, and one button that acts on it.
 *
 * Text is 14pt on the dialog's near-black background. Sowily has astigmatism
 * and reads these lists at a glance, so rows do not shrink to fit more of
 * them -- the list scrolls instead.
 */
class PluginManagerRow : public juce::Component {
public:
    PluginManagerRow(const juce::String& text,
                     const juce::String& actionText,
                     juce::Colour textColour,
                     std::function<void()> onAction)
    {
        mLabel.setText(text, juce::dontSendNotification);
        mLabel.setFont(juce::Font(14.0f));
        // 14px #FFFFFF on #222222 is about 15.9:1; the muted variants passed
        // to this constructor are all above 9:1. Comfortably past WCAG AA.
        mLabel.setColour(juce::Label::textColourId, textColour);
        mLabel.setTooltip(text); // a long path is elided in the row, not lost
        addAndMakeVisible(mLabel);

        mActionButton.setButtonText(actionText);
        mActionButton.onClick = std::move(onAction);
        addAndMakeVisible(mActionButton);
    }

    void resized() override {
        auto r = getLocalBounds().reduced(2);
        mActionButton.setBounds(r.removeFromRight(84));
        r.removeFromRight(8);
        mLabel.setBounds(r);
    }

private:
    juce::Label mLabel;
    juce::TextButton mActionButton;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PluginManagerRow)
};

/** A heading between bands, so the three lists cannot be read as one. */
class PluginManagerHeading : public juce::Component {
public:
    explicit PluginManagerHeading(const juce::String& text) {
        mLabel.setText(text, juce::dontSendNotification);
        mLabel.setFont(juce::Font(13.0f, juce::Font::bold));
        mLabel.setColour(juce::Label::textColourId, juce::Colour(0xffbfc7d5));
        addAndMakeVisible(mLabel);
    }
    void resized() override { mLabel.setBounds(getLocalBounds()); }
private:
    juce::Label mLabel;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PluginManagerHeading)
};

class PluginManagerDialog : public juce::Component, private juce::Timer {
public:
    static constexpr int kRowHeight = 26;

    PluginManagerDialog(AudioEngine& engine, UndoStack& undoStack, ProjectState& project)
        : mEngine(engine), mUndoStack(undoStack), mProject(project)
    {
        buildHeader();
        buildButtons();
        addAndMakeVisible(mListViewport);
        mListViewport.setViewedComponent(&mListContent, false);
        mListViewport.setScrollBarsShown(true, false);
        refreshList();
        setSize(680, 480);
        startTimerHz(4);
    }

    /** Rebuild all three bands from the engine's current state. Side effects:
        destroys and recreates every row component. Called after any action, so
        the list a user reads is never a stale copy of what they changed. */
    void refreshList() {
        mRows.clear();
        mListContent.removeAllChildren();
        int y = 0;
        y = addFolderBand(y);
        y = addFoundBand(y);
        y = addQuarantinedBand(y);
        y = addRemovedBand(y);
        mListContent.setSize(juce::jmax(1, mListViewport.getWidth() - 12), juce::jmax(1, y));
        mStatusLabel.setText(summaryLine(), juce::dontSendNotification);
    }

    void resized() override {
        auto b = getLocalBounds().reduced(12);
        mTitleLabel.setBounds(b.removeFromTop(26));
        mPolicyLabel.setBounds(b.removeFromTop(46));
        b.removeFromTop(6);

        auto row = b.removeFromTop(30);
        mScanButton.setBounds(row.removeFromLeft(150));
        row.removeFromLeft(8);
        mAddFolderButton.setBounds(row.removeFromLeft(140));
        row.removeFromLeft(8);
        mClearQuarantineButton.setBounds(row.removeFromLeft(170));

        b.removeFromTop(8);
        mStatusLabel.setBounds(b.removeFromBottom(22));
        b.removeFromBottom(6);
        mListViewport.setBounds(b);
        mListContent.setSize(juce::jmax(1, mListViewport.getWidth() - 12), mListContent.getHeight());
    }

    // --- Test accessors: let a headless test read what the dialog offers
    //     without driving JUCE's paint/mouse machinery.
    int rowCountForTest() const { return static_cast<int>(mRows.size()); }
    juce::String statusLineForTest() const { return mStatusLabel.getText(); }
    juce::TextButton& addFolderButtonForTest() { return mAddFolderButton; }

private:
    /** Refresh asynchronous scan status on the message thread. */
    void timerCallback() override {
        mEngine.pollPluginScan();
        const bool scanning = mEngine.getPluginScanStatus() == "scanning";
        mScanButton.setButtonText(scanning ? "Cancel Scan" : "Scan All Plugins");
        if (mWasScanning && !scanning) refreshList();
        mWasScanning = scanning;
    }
    bool mWasScanning = false;
    void buildHeader() {
        mTitleLabel.setText("Tocco Plugin Manager", juce::dontSendNotification);
        mTitleLabel.setFont(juce::Font(17.0f, juce::Font::bold));
        mTitleLabel.setColour(juce::Label::textColourId, juce::Colours::white);
        addAndMakeVisible(mTitleLabel);

        mPolicyLabel.setText(AudioEngine::getPluginHostingPolicyStatement(), juce::dontSendNotification);
        mPolicyLabel.setFont(juce::Font(12.0f));
        mPolicyLabel.setColour(juce::Label::textColourId, juce::Colour(0xffd5d9e0));
        addAndMakeVisible(mPolicyLabel);

        mStatusLabel.setFont(juce::Font(12.0f));
        mStatusLabel.setColour(juce::Label::textColourId, juce::Colour(0xffd5d9e0));
        addAndMakeVisible(mStatusLabel);
    }

    void buildButtons() {
        mScanButton.setButtonText("Scan All Plugins");
        mScanButton.setTooltip("Search the standard plugin folders, plus any folder you added below.");
        mScanButton.onClick = [this] {
            if (mEngine.getPluginScanStatus() == "scanning")
                mUndoStack.executeDirect(std::make_unique<CancelPluginScanCommand>(mEngine), mProject);
            else mUndoStack.executeDirect(std::make_unique<ScanPluginsCommand>(mEngine), mProject);
            refreshList();
        };
        addAndMakeVisible(mScanButton);

        mAddFolderButton.setButtonText("Add Folder...");
        mAddFolderButton.setTooltip("Point Tocco at another folder to search for plugins.");
        mAddFolderButton.onClick = [this] { chooseFolder(); };
        addAndMakeVisible(mAddFolderButton);

        mClearQuarantineButton.setButtonText("Clear All Quarantine");
        mClearQuarantineButton.setTooltip("Let plugins that previously crashed the scanner be tried again.");
        mClearQuarantineButton.onClick = [this] {
            mUndoStack.executeDirect(std::make_unique<ClearPluginQuarantineCommand>(mEngine, ""), mProject);
            refreshList();
        };
        addAndMakeVisible(mClearQuarantineButton);
    }

    /** Ask for a folder, then store it. Async because this build runs with
        modal loops disabled -- a blocking browse would simply not open. */
    void chooseFolder() {
        mFileChooser = std::make_unique<juce::FileChooser>(
            "Choose a folder to search for plugins...",
            juce::File::getSpecialLocation(juce::File::userHomeDirectory));
        mFileChooser->launchAsync(juce::FileBrowserComponent::canSelectDirectories,
            [this](const juce::FileChooser& fc) {
                juce::File dir = fc.getResult();
                if (dir.getFullPathName().isEmpty()) return; // user cancelled
                applyFolderChoice(dir.getFullPathName().toStdString());
            });
    }

    /** Run the add, and say what happened either way. A refused folder must
        explain itself -- a silent no-op reads as the button being broken. */
    void applyFolderChoice(const std::string& path) {
        AddPluginFolderCommand command(mEngine, path);
        bool ok = command.execute(mProject);
        refreshList();
        mStatusLabel.setText(juce::String(command.getResultMessage()), juce::dontSendNotification);
        mStatusLabel.setColour(juce::Label::textColourId,
                               ok ? juce::Colour(0xff8fd39a) : juce::Colour(0xffffb86b));
    }

    /** Run a command, refresh, and put its sentence on the status line. */
    void runAndReport(std::unique_ptr<DescriptiveCommand> command) {
        bool ok = command->execute(mProject);
        refreshList();
        mStatusLabel.setText(juce::String(command->getResultMessage()), juce::dontSendNotification);
        mStatusLabel.setColour(juce::Label::textColourId,
                               ok ? juce::Colour(0xff8fd39a) : juce::Colour(0xffffb86b));
    }

    PluginManagerRow& addRow(const juce::String& text, const juce::String& action,
                             juce::Colour colour, std::function<void()> onAction, int y) {
        auto row = std::make_unique<PluginManagerRow>(text, action, colour, std::move(onAction));
        row->setBounds(0, y, juce::jmax(1, mListContent.getWidth()), kRowHeight);
        mListContent.addAndMakeVisible(*row);
        mRows.push_back(std::move(row));
        return *mRows.back();
    }

    int addHeading(const juce::String& text, int y) {
        auto h = std::make_unique<PluginManagerHeading>(text);
        h->setBounds(0, y + 8, juce::jmax(1, mListContent.getWidth()), 20);
        mListContent.addAndMakeVisible(*h);
        mHeadings.push_back(std::move(h));
        return y + 30;
    }

    int addFolderBand(int y) {
        auto folders = mEngine.getPluginSearchFolders();
        y = addHeading("Folders you added (" + juce::String((int)folders.size()) + ")", y);
        if (folders.empty()) {
            y = addHeading("    None yet -- use Add Folder if a plugin lives somewhere unusual.", y);
            return y;
        }
        for (const auto& f : folders) {
            std::string path = f;
            addRow(juce::String(path), "Remove", juce::Colours::white, [this, path] {
                runAndReport(std::make_unique<RemovePluginFolderCommand>(mEngine, path));
            }, y);
            y += kRowHeight;
        }
        return y;
    }

    int addFoundBand(int y) {
        const auto& known = mEngine.getKnownPluginList();
        auto types = known.getTypes();
        y = addHeading("Plugins found (" + juce::String(types.size()) + ")", y);
        if (types.isEmpty()) {
            y = addHeading("    None yet -- press Scan All Plugins.", y);
            return y;
        }
        for (const auto& d : types) {
            std::string id = d.fileOrIdentifier.toStdString();
            bool quarantined = mEngine.isPluginQuarantined(id);
            juce::String text = (quarantined ? "[QUARANTINED -- it crashed the scanner]  " : "")
                              + d.name + "  (" + d.pluginFormatName + ")";
            addRow(text, "Remove",
                   quarantined ? juce::Colour(0xffffb86b) : juce::Colours::white,
                   [this, id] { runAndReport(std::make_unique<ExcludePluginCommand>(mEngine, id)); }, y);
            y += kRowHeight;
        }
        return y;
    }

    /** Failed first scans have no descriptor; retain their paths and an explicit retry. */
    int addQuarantinedBand(int y) {
        const auto paths = mEngine.getQuarantinedPluginsList();
        if (paths.empty()) return y;
        y = addHeading("Quarantined paths -- failed or timed out while loading", y);
        for (const auto& path : paths) {
            addRow(juce::String(path), "Retry", juce::Colour(0xffffb86b), [this, path] {
                runAndReport(std::make_unique<RescanPluginCommand>(mEngine, path));
            }, y);
            y += kRowHeight;
        }
        return y;
    }

    int addRemovedBand(int y) {
        auto excluded = mEngine.getExcludedPluginsList();
        if (excluded.empty()) return y;
        y = addHeading("Plugins you removed (" + juce::String((int)excluded.size())
                       + ") -- these stay out of every scan until restored", y);
        for (const auto& e : excluded) {
            std::string id = e;
            addRow(juce::String(id), "Restore", juce::Colour(0xffa9b2c3), [this, id] {
                runAndReport(std::make_unique<UnexcludePluginCommand>(mEngine, id));
            }, y);
            y += kRowHeight;
        }
        return y;
    }

    /** One honest sentence about what the three bands add up to. */
    juce::String summaryLine() const {
        int found = mEngine.getKnownPluginList().getNumTypes();
        int folders = static_cast<int>(mEngine.getPluginSearchFolders().size());
        int removed = static_cast<int>(mEngine.getExcludedPluginsList().size());
        return juce::String(found) + " plugin(s) available, "
             + juce::String(folders) + " added folder(s), "
             + juce::String(removed) + " removed.";
    }

    AudioEngine& mEngine;
    UndoStack& mUndoStack;
    ProjectState& mProject;

    juce::Label mTitleLabel;
    juce::Label mPolicyLabel;
    juce::Label mStatusLabel;
    juce::TextButton mScanButton;
    juce::TextButton mAddFolderButton;
    juce::TextButton mClearQuarantineButton;

    juce::Viewport mListViewport;
    juce::Component mListContent;
    std::vector<std::unique_ptr<PluginManagerRow>> mRows;
    std::vector<std::unique_ptr<PluginManagerHeading>> mHeadings;

    // Must outlive the async browse callback; a local would be destroyed the
    // moment chooseFolder() returned and the callback would never fire.
    std::unique_ptr<juce::FileChooser> mFileChooser;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PluginManagerDialog)
};

} // namespace MusiqueBox
