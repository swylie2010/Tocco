#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <state/StateModels.h>
#include <state/EffectMetadata.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <engine/AudioEngine.h>

namespace MusiqueBox {

class BuiltInInsertEditorPanel : public juce::Component {
public:
    BuiltInInsertEditorPanel(AudioEngine& engine, UndoStack& undoStack, std::string trackId, std::string insertId, EffectType type, const std::map<std::string, float>& currentParams, ProjectState& project, std::function<void()> onParamsChanged)
        : mEngine(engine), mUndoStack(undoStack), mTrackId(trackId), mInsertId(insertId), mType(type), mProject(project), mOnParamsChanged(onParamsChanged) {
        
        const auto& metadata = getEffectParamMetadata(type);
        for (const auto& meta : metadata) {
            auto slider = std::make_unique<juce::Slider>(juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow);
            slider->setRange(meta.minValue, meta.maxValue);
            slider->setSkewFactor(meta.skewFactor);
            
            float val = meta.defaultValue;
            auto it = currentParams.find(meta.id);
            if (it != currentParams.end()) {
                val = it->second;
            }
            slider->setValue(val, juce::dontSendNotification);

            std::string paramId = meta.id;
            slider->onDragEnd = [this, sliderPtr = slider.get(), paramId] {
                float newVal = static_cast<float>(sliderPtr->getValue());
                SetInsertEffectParameterCommand cmd(mEngine, mTrackId, mInsertId, paramId, newVal);
                mUndoStack.executeCommand(std::make_unique<SetInsertEffectParameterCommand>(cmd), mProject);
                if (mOnParamsChanged) mOnParamsChanged();
            };

            auto label = std::make_unique<juce::Label>("", meta.name + (meta.unit.empty() ? "" : " (" + meta.unit + ")"));
            label->setFont(juce::Font(12.0f));
            label->setJustificationType(juce::Justification::centred);

            addAndMakeVisible(*label);
            addAndMakeVisible(*slider);

            mSliders.push_back(std::move(slider));
            mLabels.push_back(std::move(label));
        }
        setSize(std::max(300, static_cast<int>(metadata.size()) * 90), 160);
    }

    void resized() override {
        auto area = getLocalBounds().reduced(10);
        int count = static_cast<int>(mSliders.size());
        if (count == 0) return;

        int sliderW = area.getWidth() / count;
        for (int i = 0; i < count; ++i) {
            auto col = area.removeFromLeft(sliderW);
            auto labelArea = col.removeFromTop(20);
            mLabels[i]->setBounds(labelArea);
            mSliders[i]->setBounds(col);
        }
    }

private:
    AudioEngine& mEngine;
    UndoStack& mUndoStack;
    ProjectState& mProject;
    std::string mTrackId;
    std::string mInsertId;
    EffectType mType;
    std::function<void()> mOnParamsChanged;

    std::vector<std::unique_ptr<juce::Slider>> mSliders;
    std::vector<std::unique_ptr<juce::Label>> mLabels;
};

} // namespace MusiqueBox
