/**
 * DrummerControls.h
 * F65: the drummer controls that sit under Style / Soft-Loud / Simple-Busy in the
 * mixer sidebar: what the chosen style plays, swing, fills, which parts of the kit
 * play, and the takes -- flip between them, ask for another, keep one.
 *
 * Named choices, not number boxes ("Medium swing", "Some fills"), because the
 * person directing the drummer is a musician, not a programmer.
 *
 * This component decides nothing. It shows a Track's direction and the takes of
 * the region being worked on, and reports what was clicked through callbacks;
 * MainComponent turns each into the same Command the agent tools use
 * (DrummerCommands.h). Thread use: message thread.
 */
#pragma once
#include <array>
#include <functional>
#include <memory>
#include <juce_gui_basics/juce_gui_basics.h>
#include <state/CommandVocabulary.h>   // brings DrummerCommands.h after the helpers it needs

namespace MusiqueBox {

class DrummerControls : public juce::Component {
public:
    DrummerControls();

    /** Show this track's direction, the parts it could follow, and the takes of `target`
        (nullptr = no region to work on). */
    void show(const ProjectState& song, const Track& track, const Region* target);

    /** The height the layout should give this block at the current width. */
    int preferredHeight() const;

    std::function<void(const DrummerDirectionChange&)> onChange;   ///< swing, fills or a kit part changed
    std::function<void()> onAnotherTake;
    std::function<void()> onKeepTake;
    std::function<void(const std::string& takeId)> onSelectTake;
    std::function<void()> onEverySection;   ///< "Drums for every section"

    void resized() override;

    // Test doors: the same objects a click reaches.
    juce::ComboBox& swingComboForTest() { return mSwing; }
    juce::ComboBox& fillsComboForTest() { return mFills; }
    juce::ToggleButton& partToggleForTest(DrumGroup g) { return *mParts[static_cast<size_t>(g)]; }
    juce::TextButton& anotherTakeButtonForTest() { return mAnother; }
    juce::TextButton& keepButtonForTest() { return mKeep; }
    juce::TextButton& everySectionButtonForTest() { return mEverySection; }
    juce::TextButton& previousTakeButtonForTest() { return mPrevious; }
    juce::TextButton& nextTakeButtonForTest() { return mNext; }
    juce::String takeTextForTest() const { return mTakeLabel.getText(); }
    juce::String descriptionForTest() const { return mDescription.getText(); }
    juce::ComboBox& followComboForTest() { return mFollow; }
    juce::String followTextForTest() const { return mFollowStatus.getText(); }

private:
    void buildChoices();
    void showParts(const Track& track, const DrumKit* kit);
    void showTakes(const Region* target);
    void showFollow(const ProjectState& song, const Track& track, const Region* target);
    void reportFollow();
    void reportSwing();
    void reportFills();
    void reportPart(DrumGroup group);
    void stepTake(int direction);

    juce::Label mDescription;
    juce::Label mSwingLabel{{}, "Swing"}, mFillsLabel{{}, "Fills"}, mPartsLabel{{}, "Kit parts"}, mFollowLabel{{}, "Follow"};
    juce::ComboBox mSwing, mFills, mFollow;
    juce::Label mFollowStatus;
    std::vector<std::string> mFollowIds;   // combo item i+1 -> track id ("" = nobody)
    std::array<std::unique_ptr<juce::ToggleButton>, kDrumGroupCount> mParts;
    juce::TextButton mPrevious{juce::String::fromUTF8("\xe2\x97\x80")}, mNext{juce::String::fromUTF8("\xe2\x96\xb6")};
    juce::Label mTakeLabel;
    juce::TextButton mAnother{"Another take"}, mKeep{"Keep this take"};
    juce::TextButton mEverySection{"Drums for every section"};

    unsigned mGroups{kAllDrumGroups};
    std::vector<std::string> mTakeIds;
    int mTakeIndex{-1};
};

} // namespace MusiqueBox
