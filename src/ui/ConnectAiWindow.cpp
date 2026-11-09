/*
 * ConnectAiWindow.cpp -- see ConnectAiWindow.h.
 *
 * HOW THE PIECES FIT
 *   ConnectAiPanel   the window's contents: one row per AI app (tick box + status), the
 *                    buttons, the "not listed?" way in, and a read-only box of result sentences
 *   rebuildRows()    re-reads the list of apps and every app's state (present? connected?),
 *                    because Connect, Disconnect and adding an app can each change the rows
 *   runInBackground  Connect / Disconnect happen on a worker thread; the panel shows
 *                    "Working..." and disables its buttons until the results come back,
 *                    so a second press can never start a second run.
 *   applyFinish()    takes one background and one text colour from the active Finish.
 *
 * WHY THE PANEL PAINTS ITS OWN BACKGROUND (R35, 2026-11-06; N30, 2026-11-07)
 *   Sowily: "the coloring of the text in the AI settings was not highly readable." Tocco's widgets
 *   default to white text, and this was the one dialog that left JUCE's default light grey behind
 *   it: 1.5:1, when 4.5:1 is the minimum. So text and background now come from the same Finish
 *   as a pair, stored together, and can never drift apart. N30: Sowily then said the plain
 *   background "does not match the app's appearance", so the window is the Finish's metal and
 *   only the text sits on plates of that reading surface.
 */
#include <ui/ConnectAiWindow.h>
#include <ui/MetalLookAndFeel.h>

#include <thread>

namespace MusiqueBox {
namespace {

constexpr int kRowHeight = 34;
constexpr int kWindowWidth = 860;
constexpr int kTickColumn = 290;
constexpr int kToolsColumn = 170;
constexpr float kTickSize = 20.0f;
constexpr float kTextSize = 17.0f;   // never smaller than the rest of Tocco's text
constexpr int kPlateMargin = 6;      // N30: how far a reading plate reaches past its text

/** The connector installed beside Tocco: the program each AI app will start. */
juce::File connectorBesideTocco() {
    return juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("tocco-mcp.exe");
}

/** One plain status phrase for an app's row. */
juce::String statusFor(const AiApp& app, const AiHome& home, const juce::File& connector) {
    if (!aiAppPresent(app, home)) return "Not on this PC";
    switch (aiLinkState(app, connector)) {
        case AiLinkState::Connected: return "Connected";
        case AiLinkState::ConnectedElsewhere: return "Set up for an older Tocco; Connect updates it";
        case AiLinkState::Unreadable: return "Its settings could not be read; Tocco leaves them alone";
        default: return "On this PC, not connected yet";
    }
}

// readingSurface(): see ui/Finish.h (shared with the Words window, H2).

/** A tick box whose words stay at full strength when the row is unavailable. JUCE fades them to
    half, which on a stranger's PC would be most of this list. The status beside it says why. */
class ReadableTick : public juce::ToggleButton {
public:
    using juce::ToggleButton::ToggleButton;

    void paintButton(juce::Graphics& g, bool over, bool down) override {
        const float top = (static_cast<float>(getHeight()) - kTickSize) * 0.5f;
        getLookAndFeel().drawTickBox(g, *this, 4.0f, top, kTickSize, kTickSize, getToggleState(), isEnabled(), over, down);
        g.setColour(findColour(juce::ToggleButton::textColourId));
        g.setFont(juce::Font(juce::FontOptions(kTextSize)));
        g.drawFittedText(getButtonText(), getLocalBounds().withTrimmedLeft(32), juce::Justification::centredLeft, 1, 1.0f);
    }
};

/** A button sized and coloured for reading. The metal buttons use small text, and on Gunmetal
    their light ink on mid-grey metal falls under 4.5:1; here the face is the reading surface. */
class ReadableButton : public juce::TextButton {
public:
    void paintButton(juce::Graphics& g, bool over, bool down) override {
        const auto ink = findColour(juce::TextButton::textColourOffId);
        const auto box = getLocalBounds().toFloat().reduced(1.0f);
        const float press = down ? 0.16f : (over ? 0.08f : 0.0f);  // feedback by tint, words unchanged
        g.setColour(findColour(juce::TextButton::buttonColourId).overlaidWith(ink.withAlpha(press)));
        g.fillRoundedRectangle(box, 5.0f);
        g.setColour(ink.withAlpha(isEnabled() ? 1.0f : 0.35f));    // busy shows in the edge, not the words
        g.drawRoundedRectangle(box, 5.0f, 1.0f);
        g.setColour(ink);
        g.setFont(juce::Font(juce::FontOptions(kTextSize)));
        g.drawFittedText(getButtonText(), getLocalBounds().reduced(4, 0), juce::Justification::centred, 1, 1.0f);
    }
};

class ConnectAiPanel : public juce::Component {
public:
    ConnectAiPanel(const AiHome& home, const juce::File& connector) : mHome(home), mConnector(connector) {
        addWrappedLabel(mIntro, "Tick the AI apps that should be able to use Tocco, then press Connect. "
                                "Each app will start Tocco's connector by itself; there is nothing else to set up.");
        addWrappedLabel(mChatGpt, "ChatGPT: tick Codex above and use ChatGPT's Codex mode. Ordinary ChatGPT chats can only "
                                  "reach tools on the internet, not programs on this PC.");
        addWrappedLabel(mToolsNote, "Tools: Doorway costs almost nothing until Tocco is used, and reaches every tool. "
                                    "Tools: Smaller lists 50 tools. Tools: All lists everything, about 42,000 tokens in every chat in that app. "
                                    "Click to change it, then press Connect.");
        addWrappedLabel(mNotListed, "AI app not listed? Apps that run free local models work too, if they support MCP (the "
                                    "common way AI apps use tools). A model running by itself needs an app like that around "
                                    "it. Choose that app's MCP settings file, or copy what it asks for:");
        mRowsView.setViewedComponent(&mRows, false);
        mRowsView.setScrollBarsShown(true, false);
        addAndMakeVisible(mRowsView);
        addButtons();
        mResults.setMultiLine(true);
        mResults.setReadOnly(true);
        mResults.setFont(juce::Font(juce::FontOptions(kTextSize)));
        addAndMakeVisible(mResults);
        rebuildRows();
        applyFinish();
        setSize(kWindowWidth, preferredHeight());
    }

    /** N30, Sowily: "it does not match the app's appearance." The window is the Finish's own metal,
        like every other Tocco panel; the words sit on plates of the reading surface, so their
        contrast is what R35 measured. mFinish, never the live Finish: see applyFinish(). */
    void paint(juce::Graphics& g) override {
        MetalLookAndFeel::drawMetalPanel(g, getLocalBounds().toFloat(), mFinish, true, 0.0f);
        g.setColour(readingSurface(mFinish));
        for (auto* part : textAreas())
            g.fillRoundedRectangle(part->getBounds().expanded(kPlateMargin).toFloat(), 6.0f);
    }

    /** Runs when the panel gets a look at all, including the first time, so tests and real use agree. */
    void lookAndFeelChanged() override { applyFinish(); }

    /** Tocco's Finish can change while this window sits open behind it: catch up on return. */
    void broughtToFront() override { applyFinish(); }

    void resized() override {
        auto area = getLocalBounds().reduced(16);
        mIntro.setBounds(area.removeFromTop(52));
        mResults.setBounds(area.removeFromBottom(96));
        area.removeFromBottom(8);
        layoutButtons(area.removeFromBottom(40), {&mChooseFile, &mCopy, &mCopyLocation});
        mNotListed.setBounds(area.removeFromBottom(72));
        area.removeFromBottom(8);
        layoutButtons(area.removeFromBottom(40), {&mConnect, &mDisconnect});
        mChatGpt.setBounds(area.removeFromBottom(52));
        mToolsNote.setBounds(area.removeFromBottom(52));
        mRowsView.setBounds(area);
        layoutRows();
    }

private:
    void addWrappedLabel(juce::Label& label, const juce::String& text) {
        label.setText(text, juce::dontSendNotification);
        label.setFont(juce::Font(juce::FontOptions(kTextSize)));
        label.setJustificationType(juce::Justification::topLeft);
        label.setMinimumHorizontalScale(1.0f);   // wrap, never squash the letters
        addAndMakeVisible(label);
    }

    void addButtons() {
        mConnect.setButtonText("Connect");
        mDisconnect.setButtonText("Disconnect");
        mChooseFile.setButtonText("Choose its settings file...");
        mCopy.setButtonText("Copy the setup text");
        mCopyLocation.setButtonText("Copy Tocco's location");
        mConnect.onClick = [this] { runInBackground(false); };
        mDisconnect.onClick = [this] { runInBackground(true); };
        mChooseFile.onClick = [this] { chooseSettingsFile(); };
        mCopy.onClick = [this] { copySnippet(); };
        mCopyLocation.onClick = [this] { copyLocation(); };
        for (auto* b : allButtons()) addAndMakeVisible(*b);
    }

    /** Everything that holds reading text, each drawn on its own plate. */
    std::vector<juce::Component*> textAreas() {
        return {&mIntro, &mRowsView, &mToolsNote, &mChatGpt, &mNotListed, &mResults};
    }

    std::vector<juce::TextButton*> allButtons() {
        return {&mConnect, &mDisconnect, &mChooseFile, &mCopy, &mCopyLocation};
    }

    static void layoutButtons(juce::Rectangle<int> row, const std::vector<juce::TextButton*>& buttons) {
        for (auto* b : buttons) b->setBounds(row.removeFromLeft(240).reduced(4));
    }

    /** Sized to show every row, but never taller than the screen; past that the rows scroll. */
    int preferredHeight() const {
        const int wanted = 484 + kRowHeight * static_cast<int>(mApps.size());
        const auto* display = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay();
        return display == nullptr ? wanted : juce::jmin(wanted, display->userArea.getHeight() - 60);
    }

    void layoutRows() {
        const int rowsWidth = mRowsView.getMaximumVisibleWidth();
        mRows.setSize(rowsWidth, kRowHeight * static_cast<int>(mTicks.size()));
        for (size_t i = 0; i < mTicks.size(); ++i) {
            auto row = juce::Rectangle<int>(0, kRowHeight * static_cast<int>(i), rowsWidth, kRowHeight);
            mTicks[i]->setBounds(row.removeFromLeft(kTickColumn));
            mToolChoices[i]->setBounds(row.removeFromRight(kToolsColumn).reduced(2, 3));
            mStates[i]->setBounds(row);
        }
    }

    void addRow(const AiApp& app) {
        auto tick = std::make_unique<ReadableTick>(juce::String(app.name));
        auto state = std::make_unique<juce::Label>();
        state->setFont(juce::Font(juce::FontOptions(kTextSize)));
        state->setMinimumHorizontalScale(1.0f);
        auto choice = std::make_unique<ReadableButton>();
        choice->onClick = [this, row = mToolChoices.size()] { flipToolChoice(row); };
        mRows.addAndMakeVisible(*tick);
        mRows.addAndMakeVisible(*state);
        mRows.addAndMakeVisible(*choice);
        mTicks.push_back(std::move(tick));
        mStates.push_back(std::move(state));
        mToolChoices.push_back(std::move(choice));
    }

    void showToolChoice(size_t row) {
        const auto set = mToolSets[row];
        mToolChoices[row]->setButtonText(set == AiToolSet::Doorway ? "Tools: Doorway"
                                         : set == AiToolSet::Smaller ? "Tools: Smaller" : "Tools: All");
    }

    /** A change only counts once Connect writes it, so the row's tick goes on to say so. */
    void flipToolChoice(size_t row) {
        const auto set = mToolSets[row];
        mToolSets[row] = set == AiToolSet::Doorway ? AiToolSet::Smaller
                       : set == AiToolSet::Smaller ? AiToolSet::All : AiToolSet::Doorway;
        showToolChoice(row);
        mTicks[row]->setToggleState(true, juce::dontSendNotification);
    }

    /** Re-read the apps and tick the ones that are here but not yet connected. */
    void rebuildRows() {
        mApps = knownAiApps(mHome);
        mToolChoices.clear();
        mTicks.clear();
        mStates.clear();
        mToolSets.clear();
        for (const auto& app : mApps) addRow(app);
        for (size_t i = 0; i < mApps.size(); ++i) {
            const bool present = aiAppPresent(mApps[i], mHome);
            const AiLinkState link = aiLinkState(mApps[i], mConnector);
            mStates[i]->setText(statusFor(mApps[i], mHome, mConnector), juce::dontSendNotification);
            mTicks[i]->setEnabled(present);
            mToolChoices[i]->setEnabled(present);
            mToolSets.push_back(link == AiLinkState::Connected ? aiToolSetInUse(mApps[i]) : aiSuggestedToolSet(mApps[i]));
            showToolChoice(i);
            mTicks[i]->setToggleState(present && link != AiLinkState::Connected && link != AiLinkState::Unreadable,
                                      juce::dontSendNotification);
        }
        paintRowColours();
        layoutRows();
    }

    void paintRowColours() {
        for (auto& tick : mTicks) {
            tick->setColour(juce::ToggleButton::textColourId, mFinish.ink);
            tick->setColour(juce::ToggleButton::tickColourId, mFinish.ink);
            tick->setColour(juce::ToggleButton::tickDisabledColourId, mFinish.ink);
        }
        for (auto& state : mStates) state->setColour(juce::Label::textColourId, mFinish.ink);
        for (auto& choice : mToolChoices) paintButtonColours(*choice);
    }

    void paintButtonColours(juce::TextButton& button) {
        button.setColour(juce::TextButton::buttonColourId, readingSurface(mFinish));
        button.setColour(juce::TextButton::textColourOffId, mFinish.ink);
    }

    /** Take text and background from one Finish together; paint() reads this same copy, so a
        Finish changed behind this window can never leave old text on a new background. */
    void applyFinish() {
        mFinish = MetalLookAndFeel::activeFinish(*this);
        for (auto* label : {&mIntro, &mChatGpt, &mToolsNote, &mNotListed}) label->setColour(juce::Label::textColourId, mFinish.ink);
        paintRowColours();
        for (auto* b : allButtons()) paintButtonColours(*b);
        mResults.setColour(juce::TextEditor::backgroundColourId, readingSurface(mFinish));
        mResults.setColour(juce::TextEditor::textColourId, mFinish.ink);
        mResults.setColour(juce::TextEditor::outlineColourId, mFinish.ink);
        mResults.setColour(juce::TextEditor::focusedOutlineColourId, mFinish.ink);
        mResults.applyColourToAllText(mFinish.ink, true);
        repaint();
    }

    void setBusy(bool busy) {
        for (auto* b : allButtons()) b->setEnabled(!busy);
        if (busy) mResults.setText("Working... (Claude Code can take a few seconds to answer.)");
    }

    /** Connect or disconnect every ticked app on a worker thread; report back on the window thread. */
    void runInBackground(bool disconnect) {
        if (!mConnector.existsAsFile()) {
            mResults.setText("Tocco's connector tocco-mcp.exe is missing from " + mConnector.getParentDirectory().getFullPathName()
                             + ". Reinstall Tocco, then try again.");
            return;
        }
        std::vector<std::pair<AiApp, AiToolSet>> chosen;
        for (size_t i = 0; i < mApps.size(); ++i)
            if (mTicks[i]->getToggleState()) chosen.emplace_back(mApps[i], mToolSets[i]);
        if (chosen.empty()) { mResults.setText("Tick at least one app first."); return; }
        setBusy(true);
        juce::Component::SafePointer<ConnectAiPanel> self(this);
        // The worker owns copies of everything it uses and reports back only if the window
        // still exists, so closing the window never waits for it (Rule 23: nothing waits
        // forever). Each command it runs has its own 30 s limit (realAiHome).
        std::thread([self, chosen, disconnect, home = mHome, connector = mConnector] {
            juce::StringArray lines;
            for (const auto& [app, tools] : chosen)
                lines.add((disconnect ? disconnectAiApp(app, connector, home) : connectAiApp(app, connector, home, tools)).sentence);
            juce::MessageManager::callAsync([self, lines] {
                if (self == nullptr) return;
                self->setBusy(false);
                self->mResults.setText(lines.joinIntoString("\n"));
                self->rebuildRows();
            });
        }).detach();
    }

    /** Ask Windows for the app's settings file. The window stays usable while the chooser is up. */
    void chooseSettingsFile() {
        mChooser = std::make_unique<juce::FileChooser>("Pick the JSON file where your AI app lists its MCP servers (often named mcp.json)", mHome.userProfile, "*.json");
        juce::Component::SafePointer<ConnectAiPanel> self(this);
        mChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                              [self](const juce::FileChooser& chooser) {
            const juce::File picked = chooser.getResult();
            if (self == nullptr || picked == juce::File()) return;  // cancelling is not an error
            self->mResults.setText(addOtherAiApp(self->mHome, picked).sentence);
            self->rebuildRows();
        });
    }

    void copySnippet() {
        juce::SystemClipboard::copyTextToClipboard(aiConnectionSnippet(mConnector, AiToolSet::Doorway));
        mResults.setText("Copied. Paste it where your AI app lists its MCP servers (often a file called mcp.json), "
                         "then restart that app. It uses the doorway list, which costs almost nothing until Tocco is used.");
    }

    void copyLocation() {
        juce::SystemClipboard::copyTextToClipboard(mConnector.getFullPathName());
        mResults.setText("Copied. If your AI app has a form for adding an MCP server, paste this as its command or "
                         "program, with the arguments --tools doorway so Tocco costs almost nothing until it is used.");
    }

    AiHome mHome;
    juce::File mConnector;
    std::vector<AiApp> mApps;
    Finish mFinish{ finishFor(FinishId::Steel) };
    juce::Label mIntro, mChatGpt, mToolsNote, mNotListed;
    juce::Viewport mRowsView;
    juce::Component mRows;
    std::vector<std::unique_ptr<juce::ToggleButton>> mTicks;
    std::vector<std::unique_ptr<juce::Label>> mStates;
    std::vector<std::unique_ptr<ReadableButton>> mToolChoices;
    std::vector<AiToolSet> mToolSets;   // one per row, what Connect will write
    ReadableButton mConnect, mDisconnect, mChooseFile, mCopy, mCopyLocation;
    juce::TextEditor mResults;
    std::unique_ptr<juce::FileChooser> mChooser;
};

} // namespace

std::unique_ptr<juce::Component> makeConnectAiPanel(const AiHome& home, const juce::File& connector) {
    return std::make_unique<ConnectAiPanel>(home, connector);
}

void openConnectAiWindow() {
    auto panel = makeConnectAiPanel(realAiHome(), connectorBesideTocco());
    juce::DialogWindow::LaunchOptions options;
    options.dialogTitle = "Connect an AI";
    options.dialogBackgroundColour = MetalLookAndFeel::activeFinish(*panel).b;  // only seen for a moment on resize
    options.content.setOwned(panel.release());
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = true;
    options.launchAsync();
}

} // namespace MusiqueBox
