/*
 * ConnectAiWindow.cpp -- see ConnectAiWindow.h.
 *
 * HOW THE PIECES FIT
 *   ConnectAiPanel   the window's contents: one row per known AI app (tick box + status),
 *                    the buttons, and a read-only box of result sentences
 *   refreshRows()    re-reads every app's state (present? connected? connected elsewhere?)
 *   runInBackground  Connect / Disconnect happen on a worker thread; the panel shows
 *                    "Working..." and disables its buttons until the results come back,
 *                    so a second press can never start a second run.
 */
#include <ui/ConnectAiWindow.h>
#include <agent/AiConnections.h>

#include <juce_gui_basics/juce_gui_basics.h>
#include <memory>
#include <thread>

namespace MusiqueBox {
namespace {

constexpr int kRowHeight = 34;
constexpr float kTextSize = 17.0f;   // never smaller than the rest of Tocco's text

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
        case AiLinkState::Unreadable: return "Its settings could not be read; Tocco will leave them alone";
        default: return "On this PC, not connected yet";
    }
}

class ConnectAiPanel : public juce::Component {
public:
    ConnectAiPanel() : mHome(realAiHome()), mConnector(connectorBesideTocco()), mApps(knownAiApps(mHome)) {
        mIntro.setText("Tick the AI apps that should be able to use Tocco, then press Connect. "
                       "Each app will start Tocco's connector by itself; there is nothing else to set up.",
                       juce::dontSendNotification);
        mIntro.setFont(juce::Font(juce::FontOptions(kTextSize)));
        mIntro.setMinimumHorizontalScale(1.0f);   // wrap, never squash the letters
        addAndMakeVisible(mIntro);
        for (size_t i = 0; i < mApps.size(); ++i) addRow();
        mChatGpt.setText("ChatGPT: tick Codex above and use ChatGPT's Codex mode. Ordinary ChatGPT chats can only "
                         "reach tools on the internet, not programs on this PC.", juce::dontSendNotification);
        mChatGpt.setFont(juce::Font(juce::FontOptions(kTextSize)));
        mChatGpt.setMinimumHorizontalScale(1.0f);
        addAndMakeVisible(mChatGpt);
        addButtons();
        mResults.setMultiLine(true);
        mResults.setReadOnly(true);
        mResults.setFont(juce::Font(juce::FontOptions(kTextSize)));
        addAndMakeVisible(mResults);
        refreshRows();
        setSize(760, 260 + kRowHeight * static_cast<int>(mApps.size()) + 160);
    }

    void resized() override {
        auto area = getLocalBounds().reduced(16);
        mIntro.setBounds(area.removeFromTop(76));
        for (size_t i = 0; i < mTicks.size(); ++i) {
            auto row = area.removeFromTop(kRowHeight);
            mTicks[i]->setBounds(row.removeFromLeft(300));
            mStates[i]->setBounds(row);
        }
        mChatGpt.setBounds(area.removeFromTop(76));
        auto buttons = area.removeFromTop(40);
        for (auto* b : {&mConnect, &mDisconnect, &mCopy}) b->setBounds(buttons.removeFromLeft(220).reduced(4));
        area.removeFromTop(8);
        mResults.setBounds(area);
    }

private:
    void addRow() {
        const AiApp& app = mApps[mTicks.size()];
        auto tick = std::make_unique<juce::ToggleButton>(app.name);
        auto state = std::make_unique<juce::Label>();
        state->setFont(juce::Font(juce::FontOptions(kTextSize)));
        state->setMinimumHorizontalScale(1.0f);
        addAndMakeVisible(*tick);
        addAndMakeVisible(*state);
        mTicks.push_back(std::move(tick));
        mStates.push_back(std::move(state));
    }

    void addButtons() {
        mConnect.setButtonText("Connect");
        mDisconnect.setButtonText("Disconnect");
        mCopy.setButtonText("Copy text for another app");
        mConnect.onClick = [this] { runInBackground(false); };
        mDisconnect.onClick = [this] { runInBackground(true); };
        mCopy.onClick = [this] { copySnippet(); };
        for (auto* b : {&mConnect, &mDisconnect, &mCopy}) addAndMakeVisible(*b);
    }

    /** Re-read every app's state and tick the ones that are here but not yet connected. */
    void refreshRows() {
        for (size_t i = 0; i < mApps.size(); ++i) {
            const bool present = aiAppPresent(mApps[i], mHome);
            const AiLinkState link = aiLinkState(mApps[i], mConnector);
            mStates[i]->setText(statusFor(mApps[i], mHome, mConnector), juce::dontSendNotification);
            mTicks[i]->setEnabled(present);
            mTicks[i]->setToggleState(present && link != AiLinkState::Connected && link != AiLinkState::Unreadable,
                                      juce::dontSendNotification);
        }
    }

    void setBusy(bool busy) {
        for (auto* b : {&mConnect, &mDisconnect, &mCopy}) b->setEnabled(!busy);
        if (busy) mResults.setText("Working... (Claude Code can take a few seconds to answer.)");
    }

    /** Connect or disconnect every ticked app on a worker thread; report back on the window thread. */
    void runInBackground(bool disconnect) {
        if (!mConnector.existsAsFile()) {
            mResults.setText("Tocco's connector tocco-mcp.exe is missing from " + mConnector.getParentDirectory().getFullPathName()
                             + ". Reinstall Tocco, then try again.");
            return;
        }
        std::vector<AiApp> chosen;
        for (size_t i = 0; i < mApps.size(); ++i) if (mTicks[i]->getToggleState()) chosen.push_back(mApps[i]);
        if (chosen.empty()) { mResults.setText("Tick at least one app first."); return; }
        setBusy(true);
        juce::Component::SafePointer<ConnectAiPanel> self(this);
        // The worker owns copies of everything it uses and reports back only if the window
        // still exists, so closing the window never waits for it (Rule 23: nothing waits
        // forever). Each command it runs has its own 30 s limit (realAiHome).
        std::thread([self, chosen, disconnect, home = mHome, connector = mConnector] {
            juce::StringArray lines;
            for (const auto& app : chosen)
                lines.add((disconnect ? disconnectAiApp(app, connector, home) : connectAiApp(app, connector, home)).sentence);
            juce::MessageManager::callAsync([self, lines] {
                if (self == nullptr) return;
                self->setBusy(false);
                self->mResults.setText(lines.joinIntoString("\n"));
                self->refreshRows();
            });
        }).detach();
    }

    void copySnippet() {
        juce::SystemClipboard::copyTextToClipboard(aiConnectionSnippet(mConnector));
        mResults.setText("Copied. Paste it where your AI app lists its MCP servers (often a file called mcp.json), "
                         "then restart that app.");
    }

    AiHome mHome;
    juce::File mConnector;
    std::vector<AiApp> mApps;
    juce::Label mIntro, mChatGpt;
    std::vector<std::unique_ptr<juce::ToggleButton>> mTicks;
    std::vector<std::unique_ptr<juce::Label>> mStates;
    juce::TextButton mConnect, mDisconnect, mCopy;
    juce::TextEditor mResults;
};

} // namespace

void openConnectAiWindow() {
    juce::DialogWindow::LaunchOptions options;
    options.dialogTitle = "Connect an AI";
    options.content.setOwned(new ConnectAiPanel());
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = true;
    options.launchAsync();
}

} // namespace MusiqueBox
