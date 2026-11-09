/**
 * IdeasHeardWindow.cpp -- see IdeasHeardWindow.h. Built like the Words window (RecordingWordsWindow.cpp): the
 * skin's reading surface and ink, 16 px text that wraps and is never squeezed, and a status line that always
 * says what is happening.
 */
#include <ui/IdeasHeardWindow.h>

#include <ui/Finish.h>
#include <ui/MetalLookAndFeel.h>

#include <juce_gui_basics/juce_gui_basics.h>

namespace MusiqueBox {
namespace {

constexpr float kBodyText = 16.0f;   // never below the app's body text (Sowily's vision constraints)

class IdeasHeardPanel : public juce::Component, private juce::Timer {
public:
    explicit IdeasHeardPanel(IdeasHeardWindowSetup setup) : mSetup(std::move(setup)) {
        for (auto* label : {&mIntro, &mStatus}) {
            label->setFont(juce::Font(kBodyText));
            label->setJustificationType(juce::Justification::topLeft);
            label->setMinimumHorizontalScale(1.0f);   // wrap, never squeeze the letters
        }
        mIntro.setText("Press Listen: Tocco reads this recording's notes and names the musical ideas it hears in them, "
                       "each at its time. It changes nothing in the song.", juce::dontSendNotification);
        mReading.setMultiLine(true, true);
        mReading.setReadOnly(true);
        mReading.setFont(juce::Font(kBodyText));
        mListen.onClick = [this] { listenOrStop(); };
        mCatalogue.onClick = [this] { if (mSetup.openCatalogue) mSetup.openCatalogue(); };
        mClose.onClick = [this] { closeWindow(); };
        for (auto* c : std::initializer_list<juce::Component*>{&mIntro, &mReading, &mStatus, &mListen, &mCatalogue, &mClose})
            addAndMakeVisible(c);
        applyFinish();
        setSize(680, 460);
    }
    ~IdeasHeardPanel() override {   // closed mid-listening: stop the job too
        stopTimer();
        if (!mJobId.empty()) JobQueue::getSharedJobQueue().cancelJob(mJobId);
    }

    void paint(juce::Graphics& g) override { g.fillAll(readingSurface(mFinish)); }
    void lookAndFeelChanged() override { applyFinish(); }
    void parentHierarchyChanged() override { applyFinish(); }

    void resized() override {
        auto area = getLocalBounds().reduced(16);
        mIntro.setBounds(area.removeFromTop(48));
        auto buttons = area.removeFromBottom(36);
        mStatus.setBounds(area.removeFromBottom(56).withTrimmedTop(8));
        mReading.setBounds(area);
        mClose.setBounds(buttons.removeFromRight(110));
        mCatalogue.setBounds(buttons.removeFromRight(170).withTrimmedRight(10));
        mListen.setBounds(buttons.removeFromLeft(150));
    }

private:
    void applyFinish() {
        mFinish = MetalLookAndFeel::activeFinish(*this);
        for (auto* label : {&mIntro, &mStatus}) label->setColour(juce::Label::textColourId, mFinish.ink);
        mReading.setColour(juce::TextEditor::backgroundColourId, readingSurface(mFinish));
        mReading.setColour(juce::TextEditor::textColourId, mFinish.ink);
        mReading.setColour(juce::TextEditor::outlineColourId, mFinish.ink);
        mReading.applyColourToAllText(mFinish.ink);
        repaint();
    }

    /** Starts listening, or stops the listening under way. */
    void listenOrStop() {
        if (!mJobId.empty()) { JobQueue::getSharedJobQueue().cancelJob(mJobId); return; }
        std::string error;
        juce::Component::SafePointer<IdeasHeardPanel> safe(this);
        mJobId = mSetup.startListening([safe](const Job& job) { if (safe) safe->listeningEnded(job); }, error);
        if (mJobId.empty()) { say(error); return; }
        mListen.setButtonText("Stop");
        say("Listening to the notes...");
        startTimer(250);
    }

    void timerCallback() override {
        Job job;
        if (!mJobId.empty() && JobQueue::getSharedJobQueue().getJob(mJobId, job))
            say("Listening to the notes: " + std::to_string(juce::roundToInt(job.progress * 100)) + "%. Press Stop to stop.");
    }

    void listeningEnded(const Job& job) {
        stopTimer(); mJobId.clear(); mListen.setButtonText("Listen");
        if (job.status != JobStatus::Done) { say(job.error.empty() ? "Listening was stopped." : job.error); return; }
        mReading.setText(job.resultRef, false);
        mReading.applyColourToAllText(mFinish.ink);
        say("Done. Musical Ideas... shows any idea named here in full; you can correct it or mark it wrong there.");
    }

    void closeWindow() {
        if (!mJobId.empty()) JobQueue::getSharedJobQueue().cancelJob(mJobId);
        if (auto* window = findParentComponentOfClass<juce::DialogWindow>()) window->exitModalState(0);
    }

    void say(const std::string& text) { mStatus.setText(text, juce::dontSendNotification); }

    IdeasHeardWindowSetup mSetup;
    juce::Label mIntro, mStatus;
    juce::TextEditor mReading;
    juce::TextButton mListen{"Listen"}, mCatalogue{"Musical Ideas..."}, mClose{"Close"};
    Finish mFinish = MetalLookAndFeel::activeFinish(*this);
    std::string mJobId;
};

} // namespace

std::unique_ptr<juce::Component> makeIdeasHeardPanel(IdeasHeardWindowSetup setup) {
    return std::make_unique<IdeasHeardPanel>(std::move(setup));
}

void showIdeasHeardWindow(IdeasHeardWindowSetup setup) {
    juce::DialogWindow::LaunchOptions options;
    options.dialogTitle = "Musical Ideas Heard: " + juce::String(setup.title);
    auto panel = std::make_unique<IdeasHeardPanel>(std::move(setup));
    options.dialogBackgroundColour = readingSurface(MetalLookAndFeel::activeFinish(*panel));   // not JUCE's light grey
    options.content.setOwned(panel.release());
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = true;
    options.componentToCentreAround = juce::TopLevelWindow::getActiveTopLevelWindow();
    options.launchAsync();
}

} // namespace MusiqueBox
