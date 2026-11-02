#include "InsertSlotListComponent.h"

namespace MusiqueBox {

std::string insertDisplayName(const InsertEffect& fx) {
    if (!fx.pluginUnavailableReason.empty()) return fx.pluginName
        + (fx.pluginUnavailableReason.find("disabled for recovery") != std::string::npos ? " (Disabled for recovery)" : " (Missing plugin)");
    // The duck is checked first: it is a Compressor, and before this it read
    // "Compressor" -- character for character what a compressor the user placed
    // himself reads. The one surface that could confirm a duck exists could not
    // tell it apart from anything else, and Sowily's answer to whether ducking
    // worked was "I have no idea".
    if (fx.isDuckCompressor) return "Compressor (Duck)";
    // F64: an effect that came with an instrument patch says so, so a switch that
    // replaces it is never a surprise.
    if (!fx.ownerPatch.empty()) {
        InsertEffect plain = fx; plain.ownerPatch.clear();
        return insertDisplayName(plain) + " (" + fx.ownerPatch + ")";
    }
    if (!fx.unknownTypeName.empty()) return fx.unknownTypeName + " (Unsupported)";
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
    if (!fx.pluginUnavailableReason.empty()) return juce::String(fx.pluginUnavailableReason);
    if (!fx.ownerPatch.empty())
        return "Came with the instrument " + juce::String(fx.ownerPatch) + ". Choosing another instrument "
               "for this track replaces it. Effects you add yourself are kept.";
    if (fx.isDuckCompressor) {
        juce::String source = fx.sidechainTrackId.empty() ? "the duck source"
                                                          : juce::String(fx.sidechainTrackId);
        return "Created by the ducking control. It turns this track down while " + source
             + " is playing. To remove it, set this track's ducking chip to 'Remove Ducking'.";
    }
    if (!fx.presetName.empty()) {
        return "Preset: " + juce::String(fx.presetName);
    }
    return {};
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

        row->nameBtn.setButtonText(insertDisplayName(fx));
        row->nameBtn.setTooltip(insertSlotTooltip(fx));
        auto it = fx.parameters.find("bypassed");
        bool isBypassed = fx.isBypassed || (it != fx.parameters.end() && it->second > 0.5f);
        row->bypassBtn.setToggleState(isBypassed, juce::dontSendNotification);
        row->bypassBtn.setColour(juce::TextButton::buttonOnColourId, juce::Colours::orange.withAlpha(0.6f));
        row->upBtn.setEnabled(i > 0);
        row->downBtn.setEnabled(i + 1 < mInserts.size());
        row->upBtn.setTooltip("Move earlier in chain");
        row->downBtn.setTooltip("Move later in chain");

        int slotIdx = static_cast<int>(i);
        row->nameBtn.onClick = [this, slotIdx] { if (onSlotClicked) onSlotClicked(slotIdx); };
        row->upBtn.onClick = [this, slotIdx] { if (onMoveClicked && slotIdx > 0) onMoveClicked(slotIdx, slotIdx - 1); };
        row->downBtn.onClick = [this, slotIdx] { if (onMoveClicked) onMoveClicked(slotIdx, slotIdx + 1); };
        row->bypassBtn.onClick = [this, slotIdx, rowPtr = row.get()] {
            if (onBypassToggled) onBypassToggled(slotIdx, !rowPtr->bypassBtn.getToggleState());
        };
        row->removeBtn.onClick = [this, slotIdx] { if (onRemoveClicked) onRemoveClicked(slotIdx); };

        addAndMakeVisible(row->nameBtn);
        addAndMakeVisible(row->upBtn);
        addAndMakeVisible(row->downBtn);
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

        auto removeB = rowBounds.removeFromRight(18);
        auto bypassB = rowBounds.removeFromRight(20);
        auto downB = rowBounds.removeFromRight(16);
        auto upB = rowBounds.removeFromRight(16);
        rowBounds.removeFromRight(2);

        mRows[i]->nameBtn.setBounds(rowBounds);
        mRows[i]->upBtn.setBounds(upB);
        mRows[i]->downBtn.setBounds(downB);
        mRows[i]->bypassBtn.setBounds(bypassB);
        mRows[i]->removeBtn.setBounds(removeB);
    }

    if (mAddButton.isVisible()) {
        auto addBounds = area.removeFromTop(rowH);
        mAddButton.setBounds(addBounds);
    }
}

} // namespace MusiqueBox
