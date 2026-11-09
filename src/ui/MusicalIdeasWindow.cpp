/**
 * MusicalIdeasWindow.cpp -- see MusicalIdeasWindow.h.
 */
#include <ui/MusicalIdeasWindow.h>

#include <state/MusicalIdeas.h>
#include <ui/Finish.h>
#include <ui/MetalLookAndFeel.h>

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>

namespace MusiqueBox {
namespace {

constexpr float kBodyText = 16.0f;   // never below the app's body text (Sowily's vision constraints)

/** The fields of an idea a person edits, in the order they appear. */
struct FieldSpec { const char* label; std::string MusicalIdea::* member; int height; };
const std::vector<FieldSpec>& fieldSpecs() {
    static const std::vector<FieldSpec> specs{
        {"Name", &MusicalIdea::name, 30}, {"What it is", &MusicalIdea::what, 52}, {"In notes", &MusicalIdea::notes, 52},
        {"What it has meant", &MusicalIdea::meant, 52}, {"Set against", &MusicalIdea::setAgainst, 52},
        {"Where it shows up (songs by name and year only)", &MusicalIdea::examples, 52}, {"Source", &MusicalIdea::source, 30}};
    return specs;
}

/** True for an AI's proposal from the person's correction that they have not yet given their word on (H5c). */
bool waiting(const MusicalIdea& idea) { return !idea.fromCorrection.empty() && idea.status == "unchecked"; }

std::string statusWord(const MusicalIdea& idea) {
    if (waiting(idea)) return "waiting for your word";
    return idea.status == "checked" ? "checked" : idea.status == "wrong" ? "WRONG" : "unchecked";
}

/** At most `limit` characters of `text`, cut at a space, so a long correction fits the window's message line. */
std::string shortened(const std::string& text, size_t limit) {
    if (text.size() <= limit) return text;
    const auto cut = text.rfind(' ', limit);
    return text.substr(0, cut == std::string::npos ? limit : cut) + "...";
}

class MusicalIdeasPanel : public juce::Component, private juce::ListBoxModel {
public:
    MusicalIdeasPanel() {
        mSearch.setTextToShowWhenEmpty("Look up by meaning, e.g. release after holding back", juce::Colours::grey);
        mSearch.onTextChange = [this] { refreshList(); };
        mList.setModel(this);
        mList.setRowHeight(30);
        for (const auto& spec : fieldSpecs()) addField(spec);
        mStatus.addItem("Unchecked", 1); mStatus.addItem("Checked: I agree", 2); mStatus.addItem("Wrong: leave it out", 3);
        for (auto* l : {&mStatusLabel, &mAddedBy, &mSay}) setUpLabel(*l);
        mStatusLabel.setText("Your word on it", juce::dontSendNotification);
        mNew.onClick = [this] { if (canLeave()) startNew(); };
        mSave.onClick = [this] { save(); };
        mClose.onClick = [this] { if (auto* w = findParentComponentOfClass<juce::DialogWindow>()) w->exitModalState(0); };
        for (auto* c : std::initializer_list<juce::Component*>{&mSearch, &mList, &mStatusLabel, &mStatus, &mAddedBy, &mSay, &mNew, &mSave, &mClose})
            addAndMakeVisible(c);
        refreshList();
        if (!mShown.empty()) {   // the first idea, shown as it opens: nothing has been typed, so nothing to guard
            mLoading = true; mList.selectRow(0); mLoading = false;
            show(mShown.front());
        }
        sayWaiting();
        applyFinish();
        setSize(1000, 700);
    }
    ~MusicalIdeasPanel() override { mList.setModel(nullptr); }

    void paint(juce::Graphics& g) override { g.fillAll(readingSurface(mFinish)); }
    void lookAndFeelChanged() override { applyFinish(); }
    void parentHierarchyChanged() override { applyFinish(); }

    void resized() override {
        auto area = getLocalBounds().reduced(16);
        auto buttons = area.removeFromBottom(36);
        mSay.setBounds(area.removeFromBottom(52).withTrimmedTop(6));
        auto left = area.removeFromLeft(400);   // wide enough for the longest built-in name and its status
        mSearch.setBounds(left.removeFromTop(32));
        mList.setBounds(left.withTrimmedTop(8));
        auto right = area.withTrimmedLeft(16);
        for (size_t i = 0; i < mFields.size(); ++i) {
            mFieldLabels[i]->setBounds(right.removeFromTop(22));
            mFields[i]->setBounds(right.removeFromTop(fieldSpecs()[i].height).withTrimmedBottom(4));
        }
        auto statusRow = right.removeFromTop(34).withTrimmedTop(4);
        mStatusLabel.setBounds(statusRow.removeFromLeft(130));
        mStatus.setBounds(statusRow.removeFromLeft(220));
        mAddedBy.setBounds(statusRow.withTrimmedLeft(12));
        mNew.setBounds(buttons.removeFromLeft(130));
        mClose.setBounds(buttons.removeFromRight(110));
        mSave.setBounds(buttons.removeFromRight(120).withTrimmedRight(10));
    }

private:
    void setUpLabel(juce::Label& l) {
        l.setFont(juce::Font(kBodyText));
        l.setMinimumHorizontalScale(1.0f);                           // wrap, never squeeze the letters
        l.setJustificationType(juce::Justification::topLeft);
    }

    void addField(const FieldSpec& spec) {
        auto label = std::make_unique<juce::Label>();
        label->setText(spec.label, juce::dontSendNotification);
        setUpLabel(*label);
        auto editor = std::make_unique<juce::TextEditor>();
        editor->setMultiLine(spec.height > 30, true);
        editor->setReturnKeyStartsNewLine(spec.height > 30);
        editor->setFont(juce::Font(kBodyText));
        addAndMakeVisible(*label); addAndMakeVisible(*editor);
        mFieldLabels.push_back(std::move(label)); mFields.push_back(std::move(editor));
    }

    // ---- the list ----
    int getNumRows() override { return static_cast<int>(mShown.size()); }
    void paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool selected) override {
        if (row < 0 || row >= getNumRows()) return;
        const auto& idea = mShown[static_cast<size_t>(row)];
        if (selected) { g.setColour(mFinish.ink); g.fillRect(0, 0, width, height); }
        g.setColour(selected ? readingSurface(mFinish) : mFinish.ink);
        g.setFont(juce::Font(kBodyText));
        g.drawText(idea.name + "  (" + statusWord(idea) + ")", 6, 0, width - 12, height, juce::Justification::centredLeft, true);
    }
    void selectedRowsChanged(int row) override {
        if (mLoading || row < 0 || row >= getNumRows()) return;
        if (!canLeave()) { reselectCurrent(); return; }
        show(mShown[static_cast<size_t>(row)]);
    }

    /** Fills the list from the file, fresh, filtered by the search words (the same ranking an AI's lookup uses). */
    void refreshList() {
        std::string error;
        const auto all = loadMusicalIdeas(error);
        mShown = findMusicalIdeas(all, mSearch.getText().toStdString(), kMaxMusicalIdeas, true);
        std::stable_partition(mShown.begin(), mShown.end(), waiting);   // H5c: proposals waiting for the person come first
        mLoading = true; mList.updateContent(); mList.repaint(); mLoading = false;
        if (!error.empty()) say(error + " Your saved ideas cannot be shown until it is fixed; nothing will overwrite it.");
        else if (mShown.empty()) say("No idea matches those words. Clear the search to see them all.");
    }

    /** Puts one idea into the fields for reading and editing. */
    void show(const MusicalIdea& idea) {
        mLoading = true;
        mCurrent = idea;
        for (size_t i = 0; i < mFields.size(); ++i) mFields[i]->setText(idea.*(fieldSpecs()[i].member), false);
        mStatus.setSelectedId(idea.status == "checked" ? 2 : idea.status == "wrong" ? 3 : 1, juce::dontSendNotification);
        mAddedBy.setText(idea.id.empty() ? "New idea, by you" : "Added by " + idea.addedBy, juce::dontSendNotification);
        mLoading = false; mLeaveArmed = false;
        applyFinish();
        if (waiting(idea))
            say("An AI proposed this from your correction. " + shortened(idea.fromCorrection, 200)
                + " Choose Checked: I agree or Wrong: leave it out, then Save.");
        else if (!idea.fromCorrection.empty()) say("From your correction. " + shortened(idea.fromCorrection, 220));
    }

    /** Says how many proposals from the person's corrections wait for their word, if any. */
    void sayWaiting() {
        const auto count = std::count_if(mShown.begin(), mShown.end(), waiting);
        if (count == 0) return;
        say(std::to_string(count) + (count == 1 ? " idea an AI proposed from your corrections waits" : " ideas an AI proposed "
            "from your corrections wait") + " for your word, at the top of the list. Read each, choose Checked: I agree "
            "or Wrong: leave it out, then Save.");
    }

    void startNew() {
        mList.deselectAllRows();
        show({"", "", "", "", "", "", "", "", "the person", "checked"});
        say("A new idea of yours. Fill in at least the name, what it is and its notes, then Save.");
    }

    /** True when it is safe to show another idea; a second try discards unsaved changes, so one slip never loses work. */
    bool canLeave() {
        if (!edited() || mLeaveArmed) return true;
        mLeaveArmed = true;
        say("You have unsaved changes to \"" + mCurrent.name + "\". Save them, or click again to discard them.");
        return false;
    }

    /** What the fields hold now, as an idea. */
    MusicalIdea fromFields() const {
        MusicalIdea idea = mCurrent;
        for (size_t i = 0; i < mFields.size(); ++i) idea.*(fieldSpecs()[i].member) = mFields[i]->getText().toStdString();
        idea.status = mStatus.getSelectedId() == 2 ? "checked" : mStatus.getSelectedId() == 3 ? "wrong" : "unchecked";
        return idea;
    }

    /** Compared at the moment it matters, never from a change signal that arrives later. */
    bool edited() const {
        const auto now = fromFields();
        for (const auto& spec : fieldSpecs()) if (now.*(spec.member) != mCurrent.*(spec.member)) return true;
        return now.status != mCurrent.status;
    }

    void reselectCurrent() {
        mLoading = true;
        for (int i = 0; i < getNumRows(); ++i) if (mShown[static_cast<size_t>(i)].id == mCurrent.id) mList.selectRow(i);
        mLoading = false;
    }

    void save() {
        MusicalIdea idea = fromFields();
        if (const auto why = saveMusicalIdea(idea); !why.empty()) { say(why); return; }
        refreshList();
        show(idea);
        reselectCurrent();
        say("Saved. Any AI that looks this up now reads your version" + std::string(idea.status == "wrong" ? ", and it is left out of their lookups." : "."));
    }

    void applyFinish() {
        mFinish = MetalLookAndFeel::activeFinish(*this);
        std::vector<juce::Component*> parts{&mSearch, &mStatusLabel, &mAddedBy, &mSay, &mStatus};
        for (auto& l : mFieldLabels) parts.push_back(l.get());
        for (auto& e : mFields) parts.push_back(e.get());
        for (auto* c : parts) {
            c->setColour(juce::Label::textColourId, mFinish.ink);
            c->setColour(juce::TextEditor::backgroundColourId, readingSurface(mFinish));
            c->setColour(juce::TextEditor::textColourId, mFinish.ink);
            c->setColour(juce::TextEditor::outlineColourId, mFinish.ink);
            c->setColour(juce::ComboBox::textColourId, mFinish.ink);
            c->setColour(juce::ComboBox::backgroundColourId, readingSurface(mFinish));
            if (auto* e = dynamic_cast<juce::TextEditor*>(c)) e->applyColourToAllText(mFinish.ink);
        }
        mList.setColour(juce::ListBox::backgroundColourId, readingSurface(mFinish));
        mList.setColour(juce::ListBox::outlineColourId, mFinish.ink);
        mList.setOutlineThickness(1);
        repaint();
    }

    void say(const std::string& text) { mSay.setText(text, juce::dontSendNotification); }

    juce::TextEditor mSearch;
    juce::ListBox mList;
    std::vector<std::unique_ptr<juce::Label>> mFieldLabels;
    std::vector<std::unique_ptr<juce::TextEditor>> mFields;
    juce::Label mStatusLabel, mAddedBy, mSay;
    juce::ComboBox mStatus;
    juce::TextButton mNew{"New Idea"}, mSave{"Save"}, mClose{"Close"};
    std::vector<MusicalIdea> mShown;
    MusicalIdea mCurrent;
    bool mLoading{false}, mLeaveArmed{false};
    Finish mFinish = MetalLookAndFeel::activeFinish(*this);
};

} // namespace

std::unique_ptr<juce::Component> makeMusicalIdeasPanel() { return std::make_unique<MusicalIdeasPanel>(); }

void showMusicalIdeasWindow() {
    auto panel = std::make_unique<MusicalIdeasPanel>();
    juce::DialogWindow::LaunchOptions options;
    options.dialogTitle = "Musical Ideas";
    options.dialogBackgroundColour = readingSurface(MetalLookAndFeel::activeFinish(*panel));   // never JUCE's light grey
    options.content.setOwned(panel.release());
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = true;
    options.componentToCentreAround = juce::TopLevelWindow::getActiveTopLevelWindow();
    options.launchAsync();
}

} // namespace MusiqueBox
