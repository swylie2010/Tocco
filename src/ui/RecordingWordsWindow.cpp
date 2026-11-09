/**
 * RecordingWordsWindow.cpp -- see RecordingWordsWindow.h.
 */
#include <ui/RecordingWordsWindow.h>

#include <state/WordsReading.h>
#include <ui/Finish.h>
#include <ui/MetalLookAndFeel.h>

#include <juce_gui_basics/juce_gui_basics.h>

namespace MusiqueBox {
namespace {

/** Text sizes: never below the app's body text (Sowily's vision constraints). */
constexpr float kBodyText = 16.0f;

class RecordingWordsPanel : public juce::Component, private juce::Timer {
public:
    explicit RecordingWordsPanel(RecordingWordsWindowSetup setup) : mSetup(std::move(setup)) {
        mSourceLabel.setFont(juce::Font(kBodyText));
        mSourceLabel.setJustificationType(juce::Justification::topLeft);
        mStatusLabel.setFont(juce::Font(kBodyText));
        mStatusLabel.setJustificationType(juce::Justification::topLeft);
        mSourceLabel.setMinimumHorizontalScale(1.0f);   // wrap, never squeeze the letters
        mStatusLabel.setMinimumHorizontalScale(1.0f);
        mEditor.setMultiLine(true, true);
        mEditor.setReturnKeyStartsNewLine(true);
        mEditor.setFont(juce::Font(kBodyText));
        mEditor.setText(mSetup.words, false);
        mEditor.setTextToShowWhenEmpty("Type the words here, or press Read the Words.", juce::Colours::grey);
        mRead.onClick = [this] { readOrStop(); };
        mPutIn.onClick = [this] { putIn(); };
        mClose.onClick = [this] { closeWindow(); };
        for (auto* c : std::initializer_list<juce::Component*>{&mSourceLabel, &mEditor, &mStatusLabel, &mRead, &mPutIn, &mClose})
            addAndMakeVisible(c);
        showSource();
        applyFinish();
        setSize(620, 420);
    }
    ~RecordingWordsPanel() override {   // closed by its X or Escape mid-reading: stop the reader too
        stopTimer();
        if (!mJobId.empty()) JobQueue::getSharedJobQueue().cancelJob(mJobId);
    }

    /** The skin's reading surface, with the skin's ink for every word on it: the pairing R35 measured in all five
     *  skins. One copy of the Finish feeds both, so a skin change can never leave old ink on a new ground. */
    void paint(juce::Graphics& g) override { g.fillAll(readingSurface(mFinish)); }
    void lookAndFeelChanged() override { applyFinish(); }
    void parentHierarchyChanged() override { applyFinish(); }

    void resized() override {
        auto area = getLocalBounds().reduced(16);
        mSourceLabel.setBounds(area.removeFromTop(48));
        auto buttons = area.removeFromBottom(36);
        mStatusLabel.setBounds(area.removeFromBottom(64).withTrimmedTop(8));   // room for two lines of 16 px text
        mEditor.setBounds(area);
        mClose.setBounds(buttons.removeFromRight(110));
        mPutIn.setBounds(buttons.removeFromRight(120).withTrimmedRight(10));
        mRead.setBounds(buttons.removeFromLeft(200));
    }

private:
    void applyFinish() {
        mFinish = MetalLookAndFeel::activeFinish(*this);
        for (auto* label : {&mSourceLabel, &mStatusLabel}) label->setColour(juce::Label::textColourId, mFinish.ink);
        mEditor.setColour(juce::TextEditor::backgroundColourId, readingSurface(mFinish));
        mEditor.setColour(juce::TextEditor::textColourId, mFinish.ink);
        mEditor.setColour(juce::TextEditor::outlineColourId, mFinish.ink);
        mEditor.setColour(juce::TextEditor::focusedOutlineColourId, mFinish.ink);
        mEditor.applyColourToAllText(mFinish.ink);
        repaint();
    }

    void showSource() {
        mSourceLabel.setText(mSetup.source.empty() ? juce::String("No words are in the song for this recording yet.")
                                                   : "Now in the song. " + juce::String(mSetup.source),
                             juce::dontSendNotification);
    }

    /** Starts the speech reader, or stops the one running. The window keeps saying what is happening. */
    void readOrStop() {
        if (!mJobId.empty()) { JobQueue::getSharedJobQueue().cancelJob(mJobId); return; }
        std::string error;
        juce::Component::SafePointer<RecordingWordsPanel> safe(this);
        mJobId = mSetup.startReading([safe](const Job& job) { if (safe) safe->readingEnded(job); }, error);
        if (mJobId.empty()) { say(error); return; }
        mRead.setButtonText("Stop Reading");
        say("Reading the words...");
        startTimer(250);
    }

    void timerCallback() override {
        Job job;
        if (!mJobId.empty() && JobQueue::getSharedJobQueue().getJob(mJobId, job))
            say("Reading the words: " + std::to_string(juce::roundToInt(job.progress * 100)) + "%. Press Stop Reading to stop.");
    }

    /** A finished reading fills the editor with what was heard; the person corrects it before putting it in. */
    void readingEnded(const Job& job) {
        stopTimer(); mJobId.clear(); mRead.setButtonText("Read the Words");
        if (job.status != JobStatus::Done) { say(job.error.empty() ? "The reading was stopped." : job.error); return; }
        const auto words = wordsOfReading(job.resultRef);
        if (words.empty()) { say("The speech reader heard no words in this recording."); return; }
        mEditor.setText(words, false);
        mFromReading = true;
        say("Read by a machine: it can mishear and can invent words. Correct every word marked (?), then press Put In.");
    }

    void putIn() {
        const auto words = mEditor.getText().toStdString();
        if (mFromReading && words.find("(?)") != std::string::npos) {
            say("Some words are still marked (?). Correct them and remove the marks, then press Put In.");
            return;
        }
        const auto source = recordingWordsSource(mFromReading ? WordsDoor::PersonFromSpeechReader : WordsDoor::PersonInWindow,
                                                 mSetup.takeId);
        const auto refusal = mSetup.putIn(words, source);
        if (!refusal.empty()) { say(refusal); return; }
        mSetup.words = words; mSetup.source = words.empty() ? "" : source;
        showSource();
        say(words.empty() ? "The words were taken out. Close this window; Edit > Undo puts them back."
                            : "Put in. Close this window; Edit > Undo takes them out.");
    }

    void closeWindow() {
        if (!mJobId.empty()) JobQueue::getSharedJobQueue().cancelJob(mJobId);
        if (auto* window = findParentComponentOfClass<juce::DialogWindow>()) window->exitModalState(0);
    }

    void say(const std::string& text) { mStatusLabel.setText(text, juce::dontSendNotification); }

    RecordingWordsWindowSetup mSetup;
    juce::Label mSourceLabel, mStatusLabel;
    juce::TextEditor mEditor;
    juce::TextButton mRead{"Read the Words"}, mPutIn{"Put In"}, mClose{"Close"};
    Finish mFinish = MetalLookAndFeel::activeFinish(*this);
    std::string mJobId;
    bool mFromReading{false};
};

} // namespace

std::unique_ptr<juce::Component> makeRecordingWordsPanel(RecordingWordsWindowSetup setup) {
    return std::make_unique<RecordingWordsPanel>(std::move(setup));
}

void showRecordingWordsWindow(RecordingWordsWindowSetup setup) {
    juce::DialogWindow::LaunchOptions options;
    options.dialogTitle = "Words: " + juce::String(setup.title);
    auto panel = std::make_unique<RecordingWordsPanel>(std::move(setup));
    // JUCE's default is light grey, which would hide a dark skin's ink: the skin's own surface instead.
    options.dialogBackgroundColour = readingSurface(MetalLookAndFeel::activeFinish(*panel));
    options.content.setOwned(panel.release());
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = true;
    options.componentToCentreAround = juce::TopLevelWindow::getActiveTopLevelWindow();
    options.launchAsync();
}

} // namespace MusiqueBox
