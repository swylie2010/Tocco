/**
 * StylePacksPanel — F55: Options > Style Packs. Lists the style packs Tocco can
 * use, says in plain words what the chosen one does (its choices, its options,
 * the sounds it was written for, who made it and under what licence), and
 * installs, checks or removes packs.
 *
 * Installing and checking go through StylePackStore, the same code the MCP tools
 * use; this window only asks for a folder or a .zip and shows the answer. A
 * refused pack shows every reason, so its author can fix them in one pass.
 */
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace MusiqueBox {

class StylePacksPanel : public juce::Component {
public:
    StylePacksPanel();
    void paint(juce::Graphics& g) override;
    void resized() override;

    /** The work behind each button, callable without a file dialog (tests, scripted checks). */
    void installFrom(const juce::File& source);
    void checkFrom(const juce::File& source);
    void removeSelected();
    void reload();

    juce::ComboBox& packCombo() { return mPacks; }
    juce::TextButton& installFolderButton() { return mInstallFolder; }
    juce::TextButton& installZipButton() { return mInstallZip; }
    juce::TextButton& checkButton() { return mCheck; }
    juce::TextButton& removeButton() { return mRemove; }
    juce::String detailsText() const { return mDetails.getText(); }
    juce::String statusText() const { return mStatus.getText(); }

private:
    void showDetails();
    void choose(bool folder, std::function<void(const juce::File&)> then);
    void say(const juce::String& sentence);

    juce::ComboBox mPacks;
    juce::TextEditor mDetails;
    juce::TextButton mInstallFolder{"Install from a folder..."}, mInstallZip{"Install from a .zip..."},
                     mCheck{"Check without installing..."}, mRemove{"Remove this pack"};
    juce::Label mStatus;
    std::vector<std::string> mIds;
    std::unique_ptr<juce::FileChooser> mChooser;
};

} // namespace MusiqueBox
