#include "InsertSlotListComponent.h"

namespace MusiqueBox {

InsertSlotListComponent::InsertSlotListComponent() {
    mAddButton.onClick = [this] {
        if (onAddClicked) onAddClicked(&mAddButton);
    };
    addAndMakeVisible(mAddButton);
}

void InsertSlotListComponent::setInserts(const std::vector<InsertEffect>& inserts) {
    mInserts = inserts;
    mRows.clear();

    for (size_t i = 0; i < mInserts.size(); ++i) {
        const auto& fx = mInserts[i];
        auto row = std::make_unique<SlotRow>();

        std::string displayName;
        if (fx.type == EffectType::EQ) displayName = "EQ";
        else if (fx.type == EffectType::Compressor) displayName = "Compressor";
        else if (fx.type == EffectType::Reverb) displayName = "Reverb";
        else if (fx.type == EffectType::VstPlugin) displayName = fx.pluginName.empty() ? "VST3 Effect" : fx.pluginName;
        else displayName = "Effect";

        row->nameBtn.setButtonText(displayName);
        auto it = fx.parameters.find("bypassed");
        bool isBypassed = (it != fx.parameters.end() && it->second > 0.5f);
        row->bypassBtn.setToggleState(isBypassed, juce::dontSendNotification);
        row->bypassBtn.setColour(juce::TextButton::buttonOnColourId, juce::Colours::orange.withAlpha(0.6f));

        int slotIdx = static_cast<int>(i);
        row->nameBtn.onClick = [this, slotIdx] {
            if (onSlotClicked) onSlotClicked(slotIdx);
        };
        row->bypassBtn.onClick = [this, slotIdx, rowPtr = row.get()] {
            bool nextBypass = !rowPtr->bypassBtn.getToggleState();
            if (onBypassToggled) onBypassToggled(slotIdx, nextBypass);
        };
        row->removeBtn.onClick = [this, slotIdx] {
            if (onRemoveClicked) onRemoveClicked(slotIdx);
        };

        addAndMakeVisible(row->nameBtn);
        addAndMakeVisible(row->bypassBtn);
        addAndMakeVisible(row->removeBtn);
        mRows.push_back(std::move(row));
    }

    mAddButton.setVisible(mInserts.size() < 8);
    resized();
    repaint();
}

int InsertSlotListComponent::getOptimalHeight() const {
    int rowH = 22;
    int totalH = static_cast<int>(mRows.size()) * (rowH + 2);
    if (mAddButton.isVisible()) {
        totalH += rowH + 4;
    }
    return std::max(24, totalH);
}

void InsertSlotListComponent::resized() {
    auto area = getLocalBounds();
    int rowH = 20;

    for (size_t i = 0; i < mRows.size(); ++i) {
        auto rowBounds = area.removeFromTop(rowH);
        area.removeFromTop(2);

        auto removeB = rowBounds.removeFromRight(20);
        auto bypassB = rowBounds.removeFromRight(22);
        rowBounds.removeFromRight(2);

        mRows[i]->nameBtn.setBounds(rowBounds);
        mRows[i]->bypassBtn.setBounds(bypassB);
        mRows[i]->removeBtn.setBounds(removeB);
    }

    if (mAddButton.isVisible()) {
        auto addBounds = area.removeFromTop(rowH);
        mAddButton.setBounds(addBounds);
    }
}

} // namespace MusiqueBox
