#pragma once
/** Searchable offline help. Native text editors expose text, focus and selection
 * to accessibility clients instead of painting an inaccessible page of labels.
 * Only local view state changes; no command or audio operation runs here.
 */
#include <state/HelpTopics.h>
#include <juce_gui_basics/juce_gui_basics.h>

namespace MusiqueBox {
/** Read-only TextEditor skips its normal Escape callback. Help must close from
 * either field, so handle that key before TextEditor's editing-only branch.
 */
class HelpTextEditor : public juce::TextEditor {
public:
    bool keyPressed(const juce::KeyPress& key) override {
        if (!key.isKeyCode(juce::KeyPress::escapeKey)) return TextEditor::keyPressed(key);
        if (onEscapeKey) onEscapeKey();
        return true;
    }
};

class HelpContentComponent : public juce::Component {
public:
    /** Construct keyboard-accessible search and read-only, scrollable results. */
    HelpContentComponent() {
        mSearch.setTitle("Search Tocco Help");
        mSearch.setTextToShowWhenEmpty("Search help: sound, save, import...", juce::Colours::grey);
        mSearch.setExplicitFocusOrder(1);
        mSearch.onTextChange = [this] { mResults.setText(helpText(mSearch.getText()), false); };
        mSearch.onEscapeKey = mResults.onEscapeKey = [this] {
            if (auto* window = findParentComponentOfClass<juce::DocumentWindow>()) window->closeButtonPressed();
        };
        mResults.setTitle("Help topics and recovery steps");
        mResults.setMultiLine(true, true);
        mResults.setReadOnly(true);
        mResults.setScrollbarsShown(true);
        mResults.setFont(juce::Font(15.0f));
        mResults.setExplicitFocusOrder(2);
        mResults.setText(helpText({}), false);
        addAndMakeVisible(mSearch);
        addAndMakeVisible(mResults);
        setSize(600, 530);
    }
    /** Keep both controls reachable when the Help window changes size. */
    void resized() override {
        auto area = getLocalBounds().reduced(16);
        mSearch.setBounds(area.removeFromTop(32));
        area.removeFromTop(12);
        mResults.setBounds(area);
    }
    /** Retain the established dark window background. */
    void paint(juce::Graphics& g) override { g.fillAll(juce::Colour(0xff12131c)); }
    /** Initial focus is an actual searchable control, not the desktop window. */
    void focusSearch() { mSearch.grabKeyboardFocus(); }
private:
    HelpTextEditor mSearch, mResults;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(HelpContentComponent)
};
} // namespace MusiqueBox
