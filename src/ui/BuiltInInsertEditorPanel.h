#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <state/StateModels.h>
#include <state/EffectMetadata.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <engine/AudioEngine.h>
#include <ui/MasterEqCurveComponent.h>

namespace MusiqueBox {

/**
 * BuiltInInsertEditorPanel -- parameter editor for any built-in insert effect (F69).
 * Includes a header bar with Bypass toggle, Preset selector, Reset button,
 * live Gain Reduction readout (for dynamics effects), interactive 5-band EQ curve
 * (for EffectType::EQ), and Tempo Sync controls (for Delay).
 */
class BuiltInInsertEditorPanel : public juce::Component, private juce::Timer {
public:
    BuiltInInsertEditorPanel(AudioEngine& engine, UndoStack& undoStack, std::string trackId, std::string insertId,
                             EffectType type, const std::map<std::string, float>& currentParams,
                             ProjectState& project, std::function<void()> onParamsChanged)
        : mEngine(engine), mUndoStack(undoStack), mProject(project), mTrackId(std::move(trackId)),
          mInsertId(std::move(insertId)), mType(type), mOnParamsChanged(std::move(onParamsChanged)) {
        buildHeaderBar();
        if (mType == EffectType::EQ) buildEqCurveControl();
        buildParameterSliders(currentParams);
        if (mType == EffectType::Compressor) buildSidechainControl();
        if (mType == EffectType::Delay) buildDelaySyncControls();
        refreshFromProject();
        if (hasGainReductionMeter(mType)) startTimerHz(15);
        const int colCount = static_cast<int>(mSliders.size() + mChoices.size()) + (mSidechainCombo ? 1 : 0) + (mSyncSubdivCombo ? 1 : 0);
        setSize(std::max(460, std::min(1080, colCount * 88)), mEqCurve ? 290 : 200);
    }

    ~BuiltInInsertEditorPanel() override { stopTimer(); }

    MasterEqCurveComponent* eqCurve() { return mEqCurve.get(); }
    /** F70 test seam: the menu for choice parameter `id` (amp_model, cab_model), or nullptr. */
    juce::ComboBox* choiceCombo(const std::string& id) {
        for (auto& c : mChoices) if (c.id == id) return c.combo.get();
        return nullptr;
    }
    const MasterEqCurveComponent* eqCurve() const { return mEqCurve.get(); }

    static bool hasGainReductionMeter(EffectType type) {
        return type == EffectType::Compressor || type == EffectType::Limiter
            || type == EffectType::Gate || type == EffectType::DeEsser;
    }

    void resized() override {
        auto area = getLocalBounds().reduced(10);
        auto topBar = area.removeFromTop(26);
        mBypassButton.setBounds(topBar.removeFromLeft(74));
        topBar.removeFromLeft(6);
        mResetButton.setBounds(topBar.removeFromLeft(64));
        topBar.removeFromLeft(8);
        mPresetLabel.setBounds(topBar.removeFromLeft(46));
        mPresetCombo.setBounds(topBar.removeFromLeft(180));
        if (mGrReadoutLabel.isVisible()) {
            topBar.removeFromLeft(8);
            mGrReadoutLabel.setBounds(topBar);
        }
        area.removeFromTop(8);
        if (mEqCurve) {
            mEqCurve->setBounds(area.removeFromTop(82));
            area.removeFromTop(6);
        }
        layoutMainColumns(area);
    }

private:
    void timerCallback() override {
        const float grDb = mEngine.getInsertGainReductionDb(mTrackId, mInsertId);
        mGrReadoutLabel.setText("GR: -" + juce::String(grDb, 1) + " dB", juce::dontSendNotification);
    }

    const InsertEffect* findCurrentEffect() const {
        const auto* chain = isMasterDestination(mTrackId) ? &mProject.masterInserts : nullptr;
        if (!chain) {
            for (const auto& tr : mProject.tracks) if (tr.id == mTrackId) { chain = &tr.inserts; break; }
        }
        if (!chain) return nullptr;
        for (const auto& fx : *chain) if (fx.id == mInsertId) return &fx;
        return nullptr;
    }

    void buildHeaderBar() {
        mBypassButton.setButtonText("Bypass");
        mBypassButton.setClickingTogglesState(true);
        mBypassButton.onClick = [this] {
            const float v = mBypassButton.getToggleState() ? 1.0f : 0.0f;
            mUndoStack.executeCommand(std::make_unique<SetInsertEffectParameterCommand>(
                mEngine, mTrackId, mInsertId, "bypassed", v), mProject);
            refreshFromProject();
            if (mOnParamsChanged) mOnParamsChanged();
        };
        addAndMakeVisible(mBypassButton);

        mResetButton.setButtonText("Reset");
        mResetButton.onClick = [this] {
            mUndoStack.executeCommand(std::make_unique<ResetInsertEffectCommand>(
                mEngine, mTrackId, mInsertId), mProject);
            refreshFromProject();
            if (mOnParamsChanged) mOnParamsChanged();
        };
        addAndMakeVisible(mResetButton);

        setupPresetSelector();
        mGrReadoutLabel.setFont(juce::Font(12.0f, juce::Font::bold));
        mGrReadoutLabel.setJustificationType(juce::Justification::centredRight);
        mGrReadoutLabel.setText("GR: 0.0 dB", juce::dontSendNotification);
        addAndMakeVisible(mGrReadoutLabel);
        mGrReadoutLabel.setVisible(hasGainReductionMeter(mType));
    }

    void setupPresetSelector() {
        mPresetLabel.setText("Preset:", juce::dontSendNotification);
        mPresetLabel.setFont(juce::Font(12.0f));
        addAndMakeVisible(mPresetLabel);

        mPresetCombo.addItem("(Custom / Default)", 1);
        mPresets = getAvailableEffectPresets(mProject.projectFilePath, effectTypeName(mType));
        for (size_t i = 0; i < mPresets.size(); ++i) {
            mPresetCombo.addItem(mPresets[i].name, static_cast<int>(i + 2));
        }
        mPresetCombo.onChange = [this] {
            const int sel = mPresetCombo.getSelectedId();
            if (sel <= 1 || static_cast<size_t>(sel - 2) >= mPresets.size()) return;
            mUndoStack.executeCommand(std::make_unique<ApplyEffectPresetCommand>(
                mEngine, mTrackId, mInsertId, mPresets[static_cast<size_t>(sel - 2)].name), mProject);
            refreshFromProject();
            if (mOnParamsChanged) mOnParamsChanged();
        };
        addAndMakeVisible(mPresetCombo);
    }

    void buildEqCurveControl() {
        mEqCurve = std::make_unique<MasterEqCurveComponent>();
        mEqCurve->onBandDragged = [this](const std::string&, const std::vector<std::pair<std::string, float>>& changed) {
            for (const auto& [paramId, val] : changed) {
                mUndoStack.executeCommand(std::make_unique<SetInsertEffectParameterCommand>(
                    mEngine, mTrackId, mInsertId, paramId, val), mProject);
            }
            refreshFromProject();
            if (mOnParamsChanged) mOnParamsChanged();
        };
        addAndMakeVisible(*mEqCurve);
    }

    void buildParameterSliders(const std::map<std::string, float>& currentParams) {
        for (const auto& meta : getEffectParamMetadata(mType)) {
            if (mType == EffectType::Delay && (meta.id == "sync" || meta.id == "sync_beats")) continue;
            if (!meta.choices.empty()) { buildChoiceControl(meta); continue; }
            auto slider = std::make_unique<juce::Slider>(juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow);
            slider->setRange(meta.minValue, meta.maxValue);
            slider->setSkewFactor(meta.skewFactor);
            const auto it = currentParams.find(meta.id);
            slider->setValue(it != currentParams.end() ? it->second : meta.defaultValue, juce::dontSendNotification);
            std::string paramId = meta.id;
            slider->onDragEnd = [this, sliderPtr = slider.get(), paramId] {
                const float newVal = static_cast<float>(sliderPtr->getValue());
                mUndoStack.executeCommand(std::make_unique<SetInsertEffectParameterCommand>(
                    mEngine, mTrackId, mInsertId, paramId, newVal), mProject);
                refreshFromProject();
                if (mOnParamsChanged) mOnParamsChanged();
            };
            auto label = std::make_unique<juce::Label>("", meta.name + (meta.unit.empty() ? "" : " (" + meta.unit + ")"));
            label->setFont(juce::Font(11.5f));
            label->setJustificationType(juce::Justification::centred);
            addAndMakeVisible(*label);
            addAndMakeVisible(*slider);
            mParamIds.push_back(paramId);
            mSliders.push_back(std::move(slider));
            mLabels.push_back(std::move(label));
        }
    }

    /** F70: a parameter that is a choice (which amp, which cabinet) is a menu of words, not a
        knob -- a person should never have to know that "Bass - Warm" is the number 5. */
    void buildChoiceControl(const ParamMeta& meta) {
        Choice c;
        c.id = meta.id;
        c.minValue = meta.minValue;
        c.label = std::make_unique<juce::Label>("", meta.name);
        c.label->setFont(juce::Font(11.5f));
        c.label->setJustificationType(juce::Justification::centred);
        c.combo = std::make_unique<juce::ComboBox>(meta.name);
        for (size_t k = 0; k < meta.choices.size(); ++k) c.combo->addItem(meta.choices[k], static_cast<int>(k) + 1);
        c.combo->onChange = [this, id = meta.id, minValue = meta.minValue, combo = c.combo.get()] {
            const float v = minValue + static_cast<float>(combo->getSelectedId() - 1);
            mUndoStack.executeCommand(std::make_unique<SetInsertEffectParameterCommand>(mEngine, mTrackId, mInsertId, id, v), mProject);
            refreshFromProject();
            if (mOnParamsChanged) mOnParamsChanged();
        };
        addAndMakeVisible(*c.label);
        addAndMakeVisible(*c.combo);
        mChoices.push_back(std::move(c));
    }

    void refreshChoices(const InsertEffect& fx) {
        for (auto& c : mChoices) {
            float v = 0.0f;
            readInsertParameter(fx, c.id, v);   // reports what the engine plays, even when absent
            c.combo->setSelectedId(static_cast<int>(std::lround(v - c.minValue)) + 1, juce::dontSendNotification);
        }
    }

    void buildSidechainControl() {
        mSidechainLabel = std::make_unique<juce::Label>("", "Sidechain");
        mSidechainLabel->setFont(juce::Font(11.5f));
        mSidechainLabel->setJustificationType(juce::Justification::centred);
        addAndMakeVisible(*mSidechainLabel);

        mSidechainCombo = std::make_unique<juce::ComboBox>();
        mSidechainCombo->addItem("None (Self)", 1);
        int idx = 2;
        std::vector<std::string> targetTrackIds;
        for (const auto& tr : mProject.tracks) {
            if (tr.id != mTrackId) {
                mSidechainCombo->addItem(tr.name.empty() ? tr.id : tr.name, idx++);
                targetTrackIds.push_back(tr.id);
            }
        }
        mSidechainCombo->onChange = [this, targetTrackIds] {
            const int sel = mSidechainCombo->getSelectedId();
            const std::string newSc = (sel <= 1) ? "" : targetTrackIds[static_cast<size_t>(sel - 2)];
            int insertIndex = findInsertSlotIndex();
            mUndoStack.executeCommand(std::make_unique<SetSidechainSourceCommand>(
                mEngine, mTrackId, insertIndex, newSc), mProject);
            if (mOnParamsChanged) mOnParamsChanged();
        };
        addAndMakeVisible(*mSidechainCombo);
    }

    int findInsertSlotIndex() const {
        const auto* chain = isMasterDestination(mTrackId) ? &mProject.masterInserts : nullptr;
        if (!chain) {
            for (const auto& tr : mProject.tracks) if (tr.id == mTrackId) { chain = &tr.inserts; break; }
        }
        if (!chain) return 0;
        for (size_t i = 0; i < chain->size(); ++i) if ((*chain)[i].id == mInsertId) return static_cast<int>(i);
        return 0;
    }

    void buildDelaySyncControls() {
        mSyncButton = std::make_unique<juce::ToggleButton>("Tempo Sync");
        mSyncButton->onClick = [this] {
            const float v = mSyncButton->getToggleState() ? 1.0f : 0.0f;
            mUndoStack.executeCommand(std::make_unique<SetInsertEffectParameterCommand>(
                mEngine, mTrackId, mInsertId, "sync", v), mProject);
            refreshFromProject();
            if (mOnParamsChanged) mOnParamsChanged();
        };
        addAndMakeVisible(*mSyncButton);

        mSyncSubdivCombo = std::make_unique<juce::ComboBox>();
        static constexpr const char* kNames[] = {"1/16", "1/8", "1/8D", "1/4", "1/4D", "1/2", "1/1"};
        for (int i = 0; i < 7; ++i) mSyncSubdivCombo->addItem(kNames[i], i + 1);
        mSyncSubdivCombo->onChange = [this] {
            static constexpr float kBeats[] = {0.25f, 0.5f, 0.75f, 1.0f, 1.5f, 2.0f, 4.0f};
            const int sel = std::clamp(mSyncSubdivCombo->getSelectedId() - 1, 0, 6);
            mUndoStack.executeCommand(std::make_unique<SetInsertEffectParameterCommand>(
                mEngine, mTrackId, mInsertId, "sync_beats", kBeats[sel]), mProject);
            refreshFromProject();
            if (mOnParamsChanged) mOnParamsChanged();
        };
        addAndMakeVisible(*mSyncSubdivCombo);
    }

    void refreshFromProject() {
        const InsertEffect* fx = findCurrentEffect();
        if (!fx) return;
        mBypassButton.setToggleState(fx->isBypassed, juce::dontSendNotification);
        if (mEqCurve) mEqCurve->setEqEffect(*fx);
        for (size_t i = 0; i < mSliders.size(); ++i) {
            float val = 0.0f;
            if (readInsertParameter(*fx, mParamIds[i], val)) {
                mSliders[i]->setValue(val, juce::dontSendNotification);
            }
        }
        int presetId = 1;
        for (size_t i = 0; i < mPresets.size(); ++i) {
            if (!fx->presetName.empty() && mPresets[i].name == fx->presetName) {
                presetId = static_cast<int>(i + 2);
                break;
            }
        }
        mPresetCombo.setSelectedId(presetId, juce::dontSendNotification);
        refreshSyncState(*fx);
        refreshChoices(*fx);
    }

    void refreshSyncState(const InsertEffect& fx) {
        if (!mSyncButton || !mSyncSubdivCombo) return;
        float syncVal = 0.0f, syncBeats = 1.0f;
        readInsertParameter(fx, "sync", syncVal);
        readInsertParameter(fx, "sync_beats", syncBeats);
        const bool synced = syncVal >= 0.5f;
        mSyncButton->setToggleState(synced, juce::dontSendNotification);
        static constexpr float kBeats[] = {0.25f, 0.5f, 0.75f, 1.0f, 1.5f, 2.0f, 4.0f};
        int bestIdx = 3;
        for (int i = 0; i < 7; ++i) if (std::abs(syncBeats - kBeats[i]) < 0.05f) bestIdx = i;
        mSyncSubdivCombo->setSelectedId(bestIdx + 1, juce::dontSendNotification);
    }

    void layoutMainColumns(juce::Rectangle<int> area) {
        const int extraCols = (mSidechainCombo ? 1 : 0) + (mSyncSubdivCombo ? 1 : 0);
        const int count = static_cast<int>(mSliders.size() + mChoices.size()) + extraCols;
        if (count == 0) return;
        const int colW = area.getWidth() / count;
        for (auto& c : mChoices) {   // the choices first: which amp before how much of it
            auto col = area.removeFromLeft(colW).reduced(2);
            c.label->setBounds(col.removeFromTop(20));
            c.combo->setBounds(col.getX(), col.getY() + (col.getHeight() - 24) / 2, col.getWidth(), 24);
        }
        for (size_t i = 0; i < mSliders.size(); ++i) {
            auto col = area.removeFromLeft(colW);
            mLabels[i]->setBounds(col.removeFromTop(20));
            mSliders[i]->setBounds(col);
        }
        if (mSidechainCombo && mSidechainLabel) {
            auto col = area.removeFromLeft(colW);
            mSidechainLabel->setBounds(col.removeFromTop(20));
            mSidechainCombo->setBounds(col.getX(), col.getY() + (col.getHeight() - 24) / 2, col.getWidth(), 24);
        }
        if (mSyncButton && mSyncSubdivCombo) {
            auto col = area.removeFromLeft(colW).reduced(2);
            mSyncButton->setBounds(col.removeFromTop(24));
            col.removeFromTop(6);
            mSyncSubdivCombo->setBounds(col.removeFromTop(24));
        }
    }

    AudioEngine& mEngine;
    UndoStack& mUndoStack;
    ProjectState& mProject;
    std::string mTrackId;
    std::string mInsertId;
    EffectType mType;
    std::function<void()> mOnParamsChanged;

    juce::TextButton mBypassButton;
    juce::TextButton mResetButton;
    juce::Label mPresetLabel;
    juce::ComboBox mPresetCombo;
    juce::Label mGrReadoutLabel;
    std::vector<EffectPresetInfo> mPresets;
    std::unique_ptr<MasterEqCurveComponent> mEqCurve;

    std::vector<std::string> mParamIds;
    std::vector<std::unique_ptr<juce::Slider>> mSliders;
    std::vector<std::unique_ptr<juce::Label>> mLabels;

    struct Choice {
        std::string id;
        float minValue{0.0f};
        std::unique_ptr<juce::Label> label;
        std::unique_ptr<juce::ComboBox> combo;
    };
    std::vector<Choice> mChoices;

    std::unique_ptr<juce::ComboBox> mSidechainCombo;
    std::unique_ptr<juce::Label> mSidechainLabel;
    std::unique_ptr<juce::ToggleButton> mSyncButton;
    std::unique_ptr<juce::ComboBox> mSyncSubdivCombo;
};

} // namespace MusiqueBox
