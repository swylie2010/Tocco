/**
 * InstrumentFinderPanel -- F64 stage 2: find an instrument by typing.
 *
 * WHY: the shelf grew to ~115 patches in twelve families. The track's instrument
 * menu groups them, but finding "a soft piano" or "something like a cello" meant
 * opening group after group. Here Sowily types any words ("soft piano", "brass",
 * "pizz") or picks a family, sees the matches, can Preview one (the same preview
 * the menu plays, at the disclosed common preview level) and then explicitly
 * chooses "Use on track". Nothing changes on the track until that button.
 *
 * HOW IT FITS: it holds no search logic of its own. The rows come from
 * instrumentAuditionCatalog (every page) and are filtered by
 * searchInstrumentRows -- the same function the agent's list_instrument_presets
 * uses with "query"/"family", so the window and the agent always agree. Preview
 * and Use are handed back to MainComponent, which runs the same commands as the
 * menu (one Undo, the status line naming what changed).
 */
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <string>

namespace MusiqueBox {

class InstrumentFinderPanel : public juce::Component, private juce::ListBoxModel {
public:
    struct Callbacks {
        std::function<void(const std::string& presetKey)> preview;   ///< play it; changes nothing
        std::function<void(const std::string& presetKey)> use;       ///< put it on the track (Undo-able)
    };
    /** rows: every catalogue row; trackName: shown so it is clear what "Use" changes. */
    InstrumentFinderPanel(juce::Array<juce::var> rows, const juce::String& trackName, Callbacks callbacks);
    void paint(juce::Graphics& g) override;
    void resized() override;

    // For tests and the control check: drive the window as a person would.
    juce::TextEditor& searchBox() { return mSearch; }
    juce::ComboBox& familyBox() { return mFamily; }
    juce::TextButton& previewButton() { return mPreview; }
    juce::TextButton& useButton() { return mUse; }
    int shownCount() const { return mShown.size(); }
    juce::String shownName(int row) const;
    void selectShownRow(int row);
    juce::String statusText() const { return mStatus.getText(); }

private:
    void refilter();
    void actOnSelected(bool use);
    int getNumRows() override { return mShown.size(); }
    void paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool selected) override;
    void listBoxItemDoubleClicked(int row, const juce::MouseEvent&) override;
    void returnKeyPressed(int row) override;
    void selectedRowsChanged(int row) override;

    juce::Array<juce::var> mAll, mShown;
    Callbacks mCallbacks;
    juce::Label mPrompt, mStatus;
    juce::TextEditor mSearch;
    juce::ComboBox mFamily;
    juce::ListBox mList{"Instruments", this};
    juce::TextButton mPreview{"Preview"}, mUse;
};

} // namespace MusiqueBox
