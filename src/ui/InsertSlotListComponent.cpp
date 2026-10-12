#include "InsertSlotListComponent.h"

namespace MusiqueBox {

std::string insertDisplayName(const InsertEffect& fx) {
    // The duck is checked first: it is a Compressor, and before this it read
    // "Compressor" -- character for character what a compressor the user placed
    // himself reads. The one surface that could confirm a duck exists could not
    // tell it apart from anything else, and Sowily's answer to whether ducking
    // worked was "I have no idea".
    if (fx.isDuckCompressor) return "Compressor (Duck)";
    if (fx.type == EffectType::EQ) return "EQ";
    if (fx.type == EffectType::Compressor) return "Compressor";
    if (fx.type == EffectType::Reverb) return "Reverb";
    if (fx.type == EffectType::Delay) return "Delay";
    if (fx.type == EffectType::Chorus) return "Chorus";
    if (fx.type == EffectType::Limiter) return "Limiter";
    if (fx.type == EffectType::AmpSim) return "Amp Sim";
    if (fx.type == EffectType::Pedalboard) return "Pedalboard";
    if (fx.type == EffectType::Gate) return "Noise Gate";
    if (fx.type == EffectType::DeEsser) return "De-Esser";
    if (fx.type == EffectType::Saturation) return "Saturation";
    if (fx.type == EffectType::StereoWidth) return "Stereo Width";
    if (fx.type == EffectType::PitchShift) return "Pitch Shift";
    if (fx.type == EffectType::ModulationDelay) return "Modulation Delay";
    if (fx.type == EffectType::VstPlugin) return fx.pluginName.empty() ? "VST3 Effect" : fx.pluginName;
    return "Effect";
}

juce::String insertSlotTooltip(const InsertEffect& fx) {
    if (!fx.isDuckCompressor) return {};
    juce::String source = fx.sidechainTrackId.empty() ? "the duck source"
                                                      : juce::String(fx.sidechainTrackId);
    return "Created by the ducking control. It turns this track down while " + source
         + " is playing. To remove it, set this track's ducking chip to 'Remove Ducking'.";
}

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

        // One place decides what a slot is called, and it is testable without
        // building a component (see the header).
        row->nameBtn.setButtonText(insertDisplayName(fx));
        row->nameBtn.setTooltip(insertSlotTooltip(fx));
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
