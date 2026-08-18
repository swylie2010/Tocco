#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <state/StateModels.h>
#include <functional>
#include <vector>
#include <memory>

namespace MusiqueBox {

class InsertSlotListComponent : public juce::Component {
public:
    InsertSlotListComponent();

    void setInserts(const std::vector<InsertEffect>& inserts);

    std::function<void(int slotIndex, bool bypass)> onBypassToggled;
    std::function<void(int slotIndex)> onRemoveClicked;
    std::function<void(juce::Component* target)> onAddClicked;
    std::function<void(int slotIndex)> onSlotClicked;

    void resized() override;
    int getOptimalHeight() const;

private:
    struct SlotRow {
        juce::TextButton nameBtn;
        juce::TextButton bypassBtn{"B"};
        juce::TextButton removeBtn{"x"};
    };

    std::vector<InsertEffect> mInserts;
    std::vector<std::unique_ptr<SlotRow>> mRows;
    juce::TextButton mAddButton{"+ Add Effect..."};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(InsertSlotListComponent)
};

} // namespace MusiqueBox
