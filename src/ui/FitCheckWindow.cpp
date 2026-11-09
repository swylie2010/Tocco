/**
 * FitCheckWindow.cpp -- see FitCheckWindow.h. Built like the Musical Ideas Heard window: the skin's reading
 * surface and ink, 16 px text that wraps and is never squeezed, and a status line that says what is happening.
 */
#include <ui/FitCheckWindow.h>

#include <ui/Finish.h>
#include <ui/MetalLookAndFeel.h>

#include <juce_gui_basics/juce_gui_basics.h>

namespace MusiqueBox {
namespace {

constexpr float kBodyText = 16.0f;   // never below the app's body text (Sowily's vision constraints)

class FitCheckPanel : public juce::Component, private juce::Timer {
public:
    explicit FitCheckPanel(FitCheckWindowSetup setup) : mSetup(std::move(setup)) {
        for (auto* label : {&mIntro, &mStatus, &mAgainst}) {
            label->setFont(juce::Font(kBodyText));
            label->setJustificationType(juce::Justification::topLeft);
            label->setMinimumHorizontalScale(1.0f);   // wrap, never squeeze the letters
        }
        mIntro.setText("Tocco measures this part against a recording: room where the voice is busy, busier where it "
                       "pushes, a change at each turn on What I Heard, and no half-step clash. Measured, never graded; "
                       "it changes nothing in the song.", juce::dontSendNotification);
        mAgainst.setText("Against", juce::dontSendNotification);
        int id = 1;
        for (const auto& [region, shown] : mSetup.recordings) mRecording.addItem(shown, id++);
        mRecording.setSelectedId(1, juce::dontSendNotification);
        mReading.setMultiLine(true, true);
        mReading.setReadOnly(true);
        mReading.setFont(juce::Font(kBodyText));
        mCheck.onClick = [this] { checkOrStop(); };
        mClose.onClick = [this] { closeWindow(); };
        for (auto* c : std::initializer_list<juce::Component*>{&mIntro, &mAgainst, &mRecording, &mReading, &mStatus, &mCheck, &mClose})
            addAndMakeVisible(c);
        if (mSetup.recordings.empty()) say("This song has no recording to check the part against. Record or import a vocal first.");
        applyFinish();
        setSize(760, 520);
    }
    ~FitCheckPanel() override {   // closed mid-check: stop the job too
        stopTimer();
        if (!mJobId.empty()) JobQueue::getSharedJobQueue().cancelJob(mJobId);
    }

    void paint(juce::Graphics& g) override { g.fillAll(readingSurface(mFinish)); }
    void lookAndFeelChanged() override { applyFinish(); }
    void parentHierarchyChanged() override { applyFinish(); }

    void resized() override {
        auto area = getLocalBounds().reduced(16);
        mIntro.setBounds(area.removeFromTop(66));
        auto row = area.removeFromTop(36).withTrimmedTop(4);
        mAgainst.setBounds(row.removeFromLeft(80));
        mRecording.setBounds(row.removeFromLeft(420));
        auto buttons = area.removeFromBottom(36);
        mStatus.setBounds(area.removeFromBottom(56).withTrimmedTop(8));
        mReading.setBounds(area.withTrimmedTop(8));
        mClose.setBounds(buttons.removeFromRight(110));
        mCheck.setBounds(buttons.removeFromLeft(150));
    }

private:
    void applyFinish() {
        mFinish = MetalLookAndFeel::activeFinish(*this);
        for (auto* label : {&mIntro, &mStatus, &mAgainst}) label->setColour(juce::Label::textColourId, mFinish.ink);
        mReading.setColour(juce::TextEditor::backgroundColourId, readingSurface(mFinish));
        mReading.setColour(juce::TextEditor::textColourId, mFinish.ink);
        mReading.setColour(juce::TextEditor::outlineColourId, mFinish.ink);
        mReading.applyColourToAllText(mFinish.ink);
        repaint();
    }

    void checkOrStop() {
        if (!mJobId.empty()) { JobQueue::getSharedJobQueue().cancelJob(mJobId); return; }
        const int chosen = mRecording.getSelectedId() - 1;
        if (chosen < 0 || chosen >= static_cast<int>(mSetup.recordings.size())) { say("Choose a recording to check against."); return; }
        std::string error;
        juce::Component::SafePointer<FitCheckPanel> safe(this);
        mJobId = mSetup.startCheck(mSetup.recordings[static_cast<size_t>(chosen)].first,
                                   [safe](const Job& job) { if (safe) safe->checkEnded(job); }, error);
        if (mJobId.empty()) { say(error); return; }
        mCheck.setButtonText("Stop");
        say("Reading the recording and checking the part...");
        startTimer(250);
    }

    void timerCallback() override {
        Job job;
        if (!mJobId.empty() && JobQueue::getSharedJobQueue().getJob(mJobId, job))
            say("Checking: " + std::to_string(juce::roundToInt(job.progress * 100)) + "%. Press Stop to stop.");
    }

    void checkEnded(const Job& job) {
        stopTimer(); mJobId.clear(); mCheck.setButtonText("Check");
        if (job.status != JobStatus::Done) { say(job.error.empty() ? "The check was stopped." : job.error); return; }
        mReading.setText(job.resultRef, false);
        mReading.applyColourToAllText(mFinish.ink);
        say("Done. A check that does not hold is a question to answer, not a mistake: change the part, or keep it on purpose.");
    }

    void closeWindow() {
        if (!mJobId.empty()) JobQueue::getSharedJobQueue().cancelJob(mJobId);
        if (auto* window = findParentComponentOfClass<juce::DialogWindow>()) window->exitModalState(0);
    }

    void say(const std::string& text) { mStatus.setText(text, juce::dontSendNotification); }

    FitCheckWindowSetup mSetup;
    juce::Label mIntro, mStatus, mAgainst;
    juce::ComboBox mRecording;
    juce::TextEditor mReading;
    juce::TextButton mCheck{"Check"}, mClose{"Close"};
    Finish mFinish = MetalLookAndFeel::activeFinish(*this);
    std::string mJobId;
};

} // namespace

std::unique_ptr<juce::Component> makeFitCheckPanel(FitCheckWindowSetup setup) {
    return std::make_unique<FitCheckPanel>(std::move(setup));
}

void showFitCheckWindow(FitCheckWindowSetup setup) {
    juce::DialogWindow::LaunchOptions options;
    options.dialogTitle = "Check Fit: " + juce::String(setup.title);
    auto panel = std::make_unique<FitCheckPanel>(std::move(setup));
    options.dialogBackgroundColour = readingSurface(MetalLookAndFeel::activeFinish(*panel));   // not JUCE's light grey
    options.content.setOwned(panel.release());
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = true;
    options.componentToCentreAround = juce::TopLevelWindow::getActiveTopLevelWindow();
    options.launchAsync();
}

} // namespace MusiqueBox
