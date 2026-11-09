/**
 * HeardSheetWindow.cpp -- see HeardSheetWindow.h.
 */
#include <ui/HeardSheetWindow.h>

#include <engine/DeliveryReading.h>
#include <ui/Finish.h>
#include <ui/MetalLookAndFeel.h>

#include <juce_gui_basics/juce_gui_basics.h>

namespace MusiqueBox {
namespace {

constexpr float kBodyText = 16.0f;   // never below the app's body text (Sowily's vision constraints)
constexpr int kRowHeight = 128;   // two lines of who-wrote-it, then the words

/** Paints a label, editor, toggle or combo box in the skin's ink on its reading surface. */
void inkAll(const Finish& f, std::initializer_list<juce::Component*> parts) {
    for (auto* c : parts) {
        c->setColour(juce::Label::textColourId, f.ink);
        c->setColour(juce::TextEditor::backgroundColourId, readingSurface(f));
        c->setColour(juce::TextEditor::textColourId, f.ink);
        c->setColour(juce::TextEditor::outlineColourId, f.ink);
        c->setColour(juce::TextEditor::focusedOutlineColourId, f.ink);
        c->setColour(juce::ToggleButton::textColourId, f.ink);
        c->setColour(juce::ToggleButton::tickColourId, f.ink);
        c->setColour(juce::ComboBox::textColourId, f.ink);
        c->setColour(juce::ComboBox::backgroundColourId, readingSurface(f));
        c->setColour(juce::ComboBox::outlineColourId, f.ink);
        if (auto* e = dynamic_cast<juce::TextEditor*>(c)) e->applyColourToAllText(f.ink);
    }
}

/** Who wrote a point, in the person's words ("you" is the person reading the window). */
std::string whoLine(const HeardPoint& p) {
    if (p.writtenBy == "person") return "written by you";
    if (!p.aiWrote.empty()) return "changed by you; the AI had written: \"" + p.aiWrote + "\"";
    return "written by an AI";
}

/** One point: when, where, what kind and who, then its words to edit, and Remove. */
class PointRow : public juce::Component {
public:
    PointRow(const HeardPoint& p, const std::string& recording) : mId(p.id), mOriginal(p.text) {
        mWhen.setText(delivery::clock(p.atSeconds) + " in " + recording + " - " + p.kind + " - " + whoLine(p), juce::dontSendNotification);
        mWhen.setFont(juce::Font(kBodyText));
        mWhen.setMinimumHorizontalScale(1.0f);   // wrap, never squeeze the letters
        mWhen.setJustificationType(juce::Justification::topLeft);
        mText.setMultiLine(true, true);
        mText.setReturnKeyStartsNewLine(true);
        mText.setFont(juce::Font(kBodyText));
        mText.setText(p.text, false);
        mRemove.setButtonText("Remove");
        for (auto* c : std::initializer_list<juce::Component*>{&mWhen, &mText, &mRemove}) addAndMakeVisible(c);
    }
    void resized() override {
        auto area = getLocalBounds().reduced(0, 4);
        mWhen.setBounds(area.removeFromTop(46));
        mRemove.setBounds(area.removeFromRight(110).withTrimmedLeft(10).removeFromTop(30));
        mText.setBounds(area);
    }
    void ink(const Finish& f) { inkAll(f, {&mWhen, &mText, &mRemove}); }
    /** The person's change to this point, if they made one. */
    bool change(HeardChange& out) const {
        if (mRemove.getToggleState()) { out = {mId, ""}; return true; }
        const auto now = mText.getText().toStdString();
        if (now == mOriginal) return false;
        out = {mId, now};
        return true;
    }
    juce::TextEditor& text() { return mText; }
    juce::ToggleButton& remove() { return mRemove; }
private:
    std::string mId, mOriginal;
    juce::Label mWhen;
    juce::TextEditor mText;
    juce::ToggleButton mRemove;
};

class HeardSheetPanel : public juce::Component {
public:
    explicit HeardSheetPanel(HeardSheetWindowSetup setup) : mSetup(std::move(setup)) {
        mIntro.setText("What was heard in this song, point by point, each at a moment of a recording. Nothing here is "
                       "measured. Change any words, remove a point, or add your own; a point you change is yours, and an "
                       "AI cannot change it back.", juce::dontSendNotification);
        mAddLabel.setText("Add a point: recording, moment (like 1:23.4), kind, words", juce::dontSendNotification);
        for (auto* l : {&mIntro, &mAddLabel, &mStatus}) {
            l->setFont(juce::Font(kBodyText)); l->setJustificationType(juce::Justification::topLeft);
            l->setMinimumHorizontalScale(1.0f);   // wrap, never squeeze the letters
        }
        for (auto* e : {&mAddAt, &mAddText}) e->setFont(juce::Font(kBodyText));
        mAddAt.setTextToShowWhenEmpty("1:23.4", juce::Colours::grey);
        mAddText.setTextToShowWhenEmpty("What you heard there", juce::Colours::grey);
        int id = 1;
        for (const auto& kind : heardKinds()) mAddKind.addItem(kind, id++);
        mAddKind.setSelectedId(1);
        mSave.onClick = [this] { save(); };
        mClose.onClick = [this] { if (auto* w = findParentComponentOfClass<juce::DialogWindow>()) w->exitModalState(0); };
        mList.setViewedComponent(&mRows, false);
        for (auto* c : std::initializer_list<juce::Component*>{&mIntro, &mList, &mAddLabel, &mAddRecording, &mAddAt,
                                                               &mAddKind, &mAddText, &mStatus, &mSave, &mClose})
            addAndMakeVisible(c);
        reload();
        setSize(760, 620);
    }

    void paint(juce::Graphics& g) override { g.fillAll(readingSurface(mFinish)); }
    void lookAndFeelChanged() override { applyFinish(); }
    void parentHierarchyChanged() override { applyFinish(); }

    void resized() override {
        auto area = getLocalBounds().reduced(16);
        mIntro.setBounds(area.removeFromTop(66));
        auto buttons = area.removeFromBottom(36);
        mStatus.setBounds(area.removeFromBottom(56).withTrimmedTop(6));
        auto add = area.removeFromBottom(100);
        mAddLabel.setBounds(add.removeFromTop(26));
        auto addLine = add.removeFromTop(32);
        mAddRecording.setBounds(addLine.removeFromLeft(240));
        mAddAt.setBounds(addLine.removeFromLeft(110).withTrimmedLeft(8));
        mAddKind.setBounds(addLine.removeFromLeft(130).withTrimmedLeft(8));
        mAddText.setBounds(add.withTrimmedTop(6));
        mList.setBounds(area.withTrimmedBottom(8));
        layoutRows();
        mClose.setBounds(buttons.removeFromRight(110));
        mSave.setBounds(buttons.removeFromRight(120).withTrimmedRight(10));
    }

    PointRow* row(size_t i) { return i < mRowList.size() ? mRowList[i].get() : nullptr; }
    juce::TextEditor& addAt() { return mAddAt; }
    juce::TextEditor& addText() { return mAddText; }
    juce::ComboBox& addKind() { return mAddKind; }

private:
    /** Rebuilds the rows from the sheet as it is now, so what the person sees is what is saved. */
    void reload() {
        auto [points, recordings] = mSetup.current();
        mRecordings = recordings;
        mRowList.clear(); mRows.removeAllChildren();
        for (const auto& p : points) {
            std::string name = "region " + p.regionId;
            for (const auto& r : recordings) if (r.regionId == p.regionId) name = r.name;
            mRowList.push_back(std::make_unique<PointRow>(p, name));
            mRows.addAndMakeVisible(*mRowList.back());
        }
        mAddRecording.clear();
        for (size_t i = 0; i < recordings.size(); ++i) mAddRecording.addItem(recordings[i].name, static_cast<int>(i) + 1);
        mAddRecording.setSelectedId(recordings.empty() ? 0 : 1);
        if (points.empty()) say("The sheet is empty. An AI can write on it, or you can add a point below.");
        applyFinish();
        resized();
    }

    void layoutRows() {
        const int width = juce::jmax(100, mList.getWidth() - mList.getScrollBarThickness() - 4);
        mRows.setSize(width, juce::jmax(1, static_cast<int>(mRowList.size()) * kRowHeight));
        for (size_t i = 0; i < mRowList.size(); ++i) mRowList[i]->setBounds(0, static_cast<int>(i) * kRowHeight, width, kRowHeight);
    }

    /** The point being added, if the person typed words for one. False with a message when it cannot be read. */
    bool readAdd(std::vector<NewHeardPoint>& adds) {
        const auto words = mAddText.getText().toStdString();
        if (juce::String(words).trim().isEmpty()) return true;              // nothing to add
        const int chosen = mAddRecording.getSelectedId() - 1;
        if (chosen < 0 || chosen >= static_cast<int>(mRecordings.size())) { say("There is no recording to tie the point to."); return false; }
        double at = 0;
        if (!parseHeardMoment(mAddAt.getText().toStdString(), at)) { say("Type the moment like 1:23.4 (minutes:seconds)."); return false; }
        adds.push_back({mRecordings[static_cast<size_t>(chosen)].regionId, at, mAddKind.getText().toStdString(), words});
        return true;
    }

    void save() {
        std::vector<NewHeardPoint> adds;
        std::vector<HeardChange> changes;
        if (!readAdd(adds)) return;
        for (const auto& r : mRowList) if (HeardChange c; r->change(c)) changes.push_back(c);
        if (adds.empty() && changes.empty()) { say("Nothing has changed yet."); return; }
        if (const auto refusal = mSetup.save(adds, changes); !refusal.empty()) { say(refusal); return; }
        mAddText.clear(); mAddAt.clear();
        reload();
        say("Saved. An AI reading the sheet now sees your changes. Close this window; Edit > Undo takes them back.");
    }

    void applyFinish() {
        mFinish = MetalLookAndFeel::activeFinish(*this);
        inkAll(mFinish, {&mIntro, &mAddLabel, &mStatus, &mAddAt, &mAddText, &mAddRecording, &mAddKind});
        for (auto& r : mRowList) r->ink(mFinish);
        repaint();
    }

    void say(const std::string& text) { mStatus.setText(text, juce::dontSendNotification); }

    HeardSheetWindowSetup mSetup;
    std::vector<HeardRecording> mRecordings;
    juce::Label mIntro, mAddLabel, mStatus;
    juce::Viewport mList;
    juce::Component mRows;
    std::vector<std::unique_ptr<PointRow>> mRowList;
    juce::ComboBox mAddRecording, mAddKind;
    juce::TextEditor mAddAt, mAddText;
    juce::TextButton mSave{"Save"}, mClose{"Close"};
    Finish mFinish = MetalLookAndFeel::activeFinish(*this);
};

} // namespace

std::unique_ptr<juce::Component> makeHeardSheetPanel(HeardSheetWindowSetup setup) {
    return std::make_unique<HeardSheetPanel>(std::move(setup));
}

void showHeardSheetWindow(HeardSheetWindowSetup setup) {
    auto panel = std::make_unique<HeardSheetPanel>(std::move(setup));
    juce::DialogWindow::LaunchOptions options;
    options.dialogTitle = "What I Heard";
    options.dialogBackgroundColour = readingSurface(MetalLookAndFeel::activeFinish(*panel));   // never JUCE's light grey
    options.content.setOwned(panel.release());
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = true;
    options.componentToCentreAround = juce::TopLevelWindow::getActiveTopLevelWindow();
    options.launchAsync();
}

} // namespace MusiqueBox
