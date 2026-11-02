/**
 * RigEditorPanel -- F70: the Guitar/Bass Rig window's contents.
 * =============================================================
 * WHAT A PERSON SEES, top to bottom:
 *   - a Rig menu (No rig - clean DI / the six guitar rigs / the four bass rigs / your own),
 *     a "Rig on" switch to compare with the clean DI, and "Save as my rig...";
 *   - one sentence about the rig, and "(changed since you chose it)" when it is;
 *   - the stages left to right in the order the sound goes through them -- each with its own
 *     On switch, < and > to move it, and Edit... for its knobs (the ordinary effect editor);
 *   - how long a note takes from the strings to the speakers while monitoring.
 *
 * WHAT IT DOES NOT DO: change the song. Every press calls one of the callbacks below, and
 * MainComponent runs the same command the agent's tool runs (ApplyRigCommand,
 * SetRigBypassCommand, SetInsertEffectParameterCommand "bypassed", MoveInsertEffectCommand),
 * then calls show() again. So the window and the agent can never do different things.
 *
 * Thread use: message thread.
 */
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <state/GuitarRigs.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace MusiqueBox {

class RigEditorPanel : public juce::Component {
public:
    std::function<void(const std::string& rigKey)> onChooseRig;
    std::function<void(bool on)> onRigOn;
    std::function<void(const std::string& effectId, bool on)> onStageOn;
    std::function<void(const std::string& effectId, int toSlotIndex)> onMoveStage;
    std::function<void(const std::string& effectId)> onEditStage;
    std::function<void()> onSave;

    RigEditorPanel();
    ~RigEditorPanel() override;

    /** Shows `track`'s rig. `catalogue` fills the menu; `monitoring` is rigMonitoringDelay's sentence. */
    void show(const Track& track, const std::vector<RigDoc>& catalogue, const std::string& monitoring);

    void resized() override;
    void paint(juce::Graphics& g) override;
    int preferredWidth() const;
    static constexpr int kPreferredHeight = 330;

    // Test seams: the same controls a person presses.
    juce::ComboBox& rigMenu() { return mRigMenu; }
    juce::ToggleButton& rigOnButton() { return mRigOn; }
    juce::TextButton& saveButton() { return mSave; }
    int stageCount() const { return static_cast<int>(mStages.size()); }
    juce::ToggleButton& stageOnButton(int i);
    juce::TextButton& stageLeftButton(int i);
    juce::TextButton& stageRightButton(int i);
    juce::TextButton& stageEditButton(int i);
    juce::String stageTitle(int i) const;
    juce::String descriptionText() const { return mDescription.getText(); }
    juce::String monitoringText() const { return mMonitoring.getText(); }

private:
    class StageBox;
    void fillMenu(const Track& track, const std::vector<RigDoc>& catalogue);
    void rebuildStages(const Track& track);
    void layoutStages(juce::Rectangle<int> area);

    juce::Label mRigLabel{"", "Rig"};
    juce::ComboBox mRigMenu{"Rig"};
    juce::ToggleButton mRigOn{"Rig on"};
    juce::TextButton mSave{"Save as my rig..."};
    juce::Label mDescription, mMonitoring, mEmpty;
    std::vector<std::string> mMenuKeys;     // item id k+1 -> rig key
    std::vector<std::unique_ptr<StageBox>> mStages;
    std::string mTrackId;
};

} // namespace MusiqueBox
