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

        if (mType == EffectType::Compressor) {
            mSidechainLabel = std::make_unique<juce::Label>("", "Sidechain");
            mSidechainLabel->setFont(juce::Font(12.0f));
            mSidechainLabel->setJustificationType(juce::Justification::centred);
            addAndMakeVisible(*mSidechainLabel);

            mSidechainCombo = std::make_unique<juce::ComboBox>();
            mSidechainCombo->addItem("None (Self)", 1);
            int idx = 2;
            std::vector<std::string> targetTrackIds;
            for (const auto& tr : mProject.tracks) {
                if (tr.id != mTrackId) {
                    mSidechainCombo->addItem(tr.name.empty() ? tr.id : tr.name, idx);
                    targetTrackIds.push_back(tr.id);
                    idx++;
                }
            }

            std::string currentSc;
            if (mTrackId == "master") {
                for (const auto& fx : mProject.masterInserts) {
                    if (fx.id == mInsertId) { currentSc = fx.sidechainTrackId; break; }
                }
            } else {
                for (const auto& tr : mProject.tracks) {
                    if (tr.id == mTrackId) {
                        for (const auto& fx : tr.inserts) {
                            if (fx.id == mInsertId) { currentSc = fx.sidechainTrackId; break; }
                        }
                    }
                }
            }

            int selectedId = 1;
            for (size_t i = 0; i < targetTrackIds.size(); ++i) {
                if (targetTrackIds[i] == currentSc) {
                    selectedId = static_cast<int>(i + 2);
                    break;
                }
            }
            mSidechainCombo->setSelectedId(selectedId, juce::dontSendNotification);

            mSidechainCombo->onChange = [this, targetTrackIds] {
                int sel = mSidechainCombo->getSelectedId();
                std::string newSc = (sel <= 1) ? "" : targetTrackIds[sel - 2];
                int insertIndex = 0;
                if (mTrackId == "master") {
                    for (size_t i = 0; i < mProject.masterInserts.size(); ++i) {
                        if (mProject.masterInserts[i].id == mInsertId) { insertIndex = static_cast<int>(i); break; }
                    }
                } else {
                    for (const auto& tr : mProject.tracks) {
                        if (tr.id == mTrackId) {
                            for (size_t i = 0; i < tr.inserts.size(); ++i) {
                                if (tr.inserts[i].id == mInsertId) { insertIndex = static_cast<int>(i); break; }
                            }
                        }
                    }
                }
                mUndoStack.executeCommand(std::make_unique<SetSidechainSourceCommand>(mEngine, mTrackId, insertIndex, newSc), mProject);
                if (mOnParamsChanged) mOnParamsChanged();
            };
            addAndMakeVisible(*mSidechainCombo);
        }

        int colCount = static_cast<int>(metadata.size()) + (mSidechainCombo ? 1 : 0);
        setSize(std::max(300, colCount * 90), 160);
    }

    void resized() override {
        auto area = getLocalBounds().reduced(10);
        int count = static_cast<int>(mSliders.size()) + (mSidechainCombo ? 1 : 0);
        if (count == 0) return;

        int sliderW = area.getWidth() / count;
        for (size_t i = 0; i < mSliders.size(); ++i) {
            auto col = area.removeFromLeft(sliderW);
            auto labelArea = col.removeFromTop(20);
            mLabels[i]->setBounds(labelArea);
            mSliders[i]->setBounds(col);
        }

        if (mSidechainCombo && mSidechainLabel) {
            auto col = area.removeFromLeft(sliderW);
            auto labelArea = col.removeFromTop(20);
            mSidechainLabel->setBounds(labelArea);
            int comboH = 24;
            int comboY = col.getY() + (col.getHeight() - comboH) / 2;
            mSidechainCombo->setBounds(col.getX(), comboY, col.getWidth(), comboH);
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

    std::unique_ptr<juce::ComboBox> mSidechainCombo;
    std::unique_ptr<juce::Label> mSidechainLabel;
};

} // namespace MusiqueBox
