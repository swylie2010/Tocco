#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <state/StateModels.h>
#include <functional>
#include <vector>
#include <memory>

namespace MusiqueBox {

/** What one insert slot calls itself in the mixer.

    A FREE FUNCTION ON PURPOSE (F33c s2 follow-up). This is the only place in
    Tocco that tells the user a duck exists, so it needs a test -- and a test
    that builds the component to read one string has to build JUCE's GUI stack
    inside the shared test process. The first version of that test did, without
    a ScopedJuceInitialiser_GUI, and its shard ran all forty cases and then hung
    for 1200 s at teardown (Rule 28). The naming is not GUI work; it is a fact
    about an InsertEffect. So it lives out here, where it costs nothing to
    check. */
std::string insertDisplayName(const InsertEffect& fx);

/** What the slot says when you hover it. Empty for everything except the
    compressor the ducking switch created, which is the one insert a user did
    not put there himself and therefore the one that owes an explanation. */
juce::String insertSlotTooltip(const InsertEffect& fx);

class InsertSlotListComponent : public juce::Component {
public:
    InsertSlotListComponent();

    void setInserts(const std::vector<InsertEffect>& inserts);

    std::function<void(int slotIndex, bool bypass)> onBypassToggled;
    std::function<void(int slotIndex)> onRemoveClicked;
    std::function<void(int slotIndex, int targetSlotIndex)> onMoveClicked;
    std::function<void(juce::Component* target)> onAddClicked;
    std::function<void(int slotIndex)> onSlotClicked;

    void resized() override;
    int getOptimalHeight() const;

private:
    struct SlotRow {
        juce::TextButton nameBtn;
        juce::TextButton upBtn{"^"};
        juce::TextButton downBtn{"v"};
        juce::TextButton bypassBtn{"B"};
        juce::TextButton removeBtn{"x"};
    };

    std::vector<InsertEffect> mInserts;
    std::vector<std::unique_ptr<SlotRow>> mRows;
    juce::TextButton mAddButton{"+ Add Effect..."};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(InsertSlotListComponent)
};

} // namespace MusiqueBox
