/**
 * RigEditorPanel.cpp -- F70: see RigEditorPanel.h. Every control here only calls back;
 * MainComponent turns each press into the command the agent's tool also runs.
 */
#include <ui/RigEditorPanel.h>

#include <engine/GuitarAmp.h>
#include <state/EffectMetadata.h>

#include <cmath>

namespace MusiqueBox {

namespace {
constexpr float kTextSize = 15.0f;     // never smaller: this window is read at arm's length with a guitar on
constexpr int kStageWidth = 150;

juce::String stageHeading(const std::string& stage) {
    if (stage == "gate") return "NOISE GATE";
    if (stage == "drive") return "DRIVE PEDAL";
    if (stage == "comp") return "COMPRESSOR";
    if (stage == "amp") return "AMP + CABINET";
    if (stage == "mod") return "MODULATION";
    if (stage == "delay") return "DELAY";
    if (stage == "reverb") return "REVERB";
    return juce::String(stage).toUpperCase();
}

/** What is in the box, in words: the amp and cabinet by name, other effects by type. */
juce::String stageDetail(const InsertEffect& fx) {
    if (fx.type != EffectType::AmpSim) return juce::String(effectTypeName(fx.type));
    float model = 0.0f, cab = -1.0f;
    readInsertParameter(fx, "amp_model", model);
    readInsertParameter(fx, "cab_model", cab);
    const int m = static_cast<int>(std::lround(model));
    const int c = cab < 0.0f ? static_cast<int>(rig::voiceSpec(static_cast<rig::AmpModel>(m)).defaultCab) : static_cast<int>(std::lround(cab));
    return juce::String(rig::ampModelName(m)) + "\n" + rig::cabModelName(c);
}
} // namespace

/** One stage: heading, what it is, On, < >, Edit... */
class RigEditorPanel::StageBox : public juce::Component {
public:
    StageBox(RigEditorPanel& owner, const InsertEffect& fx, int slot, bool first, bool last)
        : mId(fx.id), mSlot(slot) {
        mHeading.setText(stageHeading(fx.rigStage), juce::dontSendNotification);
        mHeading.setFont(juce::Font(kTextSize, juce::Font::bold));
        mDetail.setText(stageDetail(fx), juce::dontSendNotification);
        mDetail.setFont(juce::Font(kTextSize));
        mDetail.setJustificationType(juce::Justification::topLeft);
        mOn.setToggleState(!fx.isBypassed, juce::dontSendNotification);
        mOn.setTooltip("Switch this stage on or off. The rest of the rig keeps playing.");
        mOn.onClick = [this, &owner] { if (owner.onStageOn) owner.onStageOn(mId, mOn.getToggleState()); };
        mLeft.setEnabled(!first);
        mRight.setEnabled(!last);
        mLeft.setTooltip("Move earlier: the sound reaches this stage sooner.");
        mRight.setTooltip("Move later: the sound reaches this stage after the next one.");
        mLeft.onClick = [this, &owner] { if (owner.onMoveStage) owner.onMoveStage(mId, mSlot - 1); };
        mRight.onClick = [this, &owner] { if (owner.onMoveStage) owner.onMoveStage(mId, mSlot + 1); };
        mEdit.onClick = [this, &owner] { if (owner.onEditStage) owner.onEditStage(mId); };
        for (auto* c : std::initializer_list<juce::Component*>{&mHeading, &mDetail, &mOn, &mLeft, &mRight, &mEdit}) addAndMakeVisible(c);
    }

    void resized() override {
        auto r = getLocalBounds().reduced(8);
        mHeading.setBounds(r.removeFromTop(22));
        mDetail.setBounds(r.removeFromTop(66));
        mOn.setBounds(r.removeFromTop(28));
        r.removeFromTop(6);
        auto row = r.removeFromTop(30);
        mLeft.setBounds(row.removeFromLeft(row.getWidth() / 2).reduced(2, 0));
        mRight.setBounds(row.reduced(2, 0));
        r.removeFromTop(6);
        mEdit.setBounds(r.removeFromTop(30));
    }

    void paint(juce::Graphics& g) override {
        g.setColour(findColour(juce::ResizableWindow::backgroundColourId).brighter(mOn.getToggleState() ? 0.12f : 0.03f));
        g.fillRoundedRectangle(getLocalBounds().toFloat().reduced(2.0f), 6.0f);
        g.setColour(findColour(juce::Label::textColourId).withAlpha(mOn.getToggleState() ? 0.6f : 0.25f));
        g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(2.0f), 6.0f, 1.5f);
    }

    juce::Label mHeading, mDetail;
    juce::ToggleButton mOn{"On"};
    juce::TextButton mLeft{"<"}, mRight{">"}, mEdit{"Edit..."};
    std::string mId;
    int mSlot;
};

RigEditorPanel::RigEditorPanel() {
    mRigLabel.setFont(juce::Font(kTextSize, juce::Font::bold));
    mRigMenu.setTooltip("Choose a guitar or bass rig. Effects you added yourself stay where they are.");
    mRigMenu.onChange = [this] {
        const int id = mRigMenu.getSelectedId();
        if (id > 0 && static_cast<size_t>(id) <= mMenuKeys.size() && onChooseRig) onChooseRig(mMenuKeys[static_cast<size_t>(id - 1)]);
    };
    mRigOn.setTooltip("Off = hear the clean direct (DI) sound, to compare. Every stage keeps its own setting.");
    mRigOn.onClick = [this] { if (onRigOn) onRigOn(mRigOn.getToggleState()); };
    mSave.setTooltip("Keep this rig, as it is now, in your own rig list for every song.");
    mSave.onClick = [this] { if (onSave) onSave(); };
    for (auto* label : {&mDescription, &mMonitoring, &mEmpty}) {
        label->setFont(juce::Font(kTextSize));
        label->setJustificationType(juce::Justification::topLeft);
        addAndMakeVisible(*label);
    }
    mEmpty.setText("No rig: you hear the guitar or bass exactly as it comes in (clean DI). Choose a rig above.", juce::dontSendNotification);
    for (auto* c : std::initializer_list<juce::Component*>{&mRigLabel, &mRigMenu, &mRigOn, &mSave}) addAndMakeVisible(c);
    setSize(preferredWidth(), kPreferredHeight);
}

RigEditorPanel::~RigEditorPanel() = default;

void RigEditorPanel::fillMenu(const Track& track, const std::vector<RigDoc>& catalogue) {
    mRigMenu.clear(juce::dontSendNotification);
    mMenuKeys.clear();
    mMenuKeys.push_back(kNoRigKey);
    mRigMenu.addItem("No rig - clean DI", 1);
    int selected = 1;
    const char* sections[][2] = {{"guitar", "Guitar"}, {"bass", "Bass"}};
    for (const auto& section : sections) {
        mRigMenu.addSectionHeading(section[1]);
        for (const auto& rig : catalogue) {
            if (rig.isUser || rig.family != section[0]) continue;
            mMenuKeys.push_back(rig.key);
            mRigMenu.addItem(rig.name, static_cast<int>(mMenuKeys.size()));
            if (rig.name == track.rigName) selected = static_cast<int>(mMenuKeys.size());
        }
    }
    mRigMenu.addSectionHeading("Your rigs");
    for (const auto& rig : catalogue) {
        if (!rig.isUser) continue;
        mMenuKeys.push_back(rig.key);
        mRigMenu.addItem(rig.name, static_cast<int>(mMenuKeys.size()));
        if (rig.name == track.rigName) selected = static_cast<int>(mMenuKeys.size());
    }
    if (!track.rigName.empty() && selected == 1) mRigMenu.setText(track.rigName, juce::dontSendNotification);
    else mRigMenu.setSelectedId(selected, juce::dontSendNotification);
}

void RigEditorPanel::rebuildStages(const Track& track) {
    for (auto& box : mStages) removeChildComponent(box.get());
    mStages.clear();
    const auto stages = rigStagesOf(track);
    for (size_t i = 0; i < stages.size(); ++i) {
        int slot = 0;
        while (slot < static_cast<int>(track.inserts.size()) && track.inserts[static_cast<size_t>(slot)].id != stages[i]->id) ++slot;
        mStages.push_back(std::make_unique<StageBox>(*this, *stages[i], slot, i == 0, i + 1 == stages.size()));
        addAndMakeVisible(*mStages.back());
    }
}

void RigEditorPanel::show(const Track& track, const std::vector<RigDoc>& catalogue, const std::string& monitoring) {
    mTrackId = track.id;
    fillMenu(track, catalogue);
    const auto* doc = track.rigName.empty() ? nullptr : findRig(catalogue, track.rigName);
    juce::String text = doc ? juce::String(doc->description) : juce::String();
    if (rigIsEdited(track, catalogue)) text += (text.isEmpty() ? "" : " ") + juce::String("(Changed since you chose it - Save as my rig to keep it.)");
    mDescription.setText(text, juce::dontSendNotification);
    mRigOn.setToggleState(!track.rigBypassed, juce::dontSendNotification);
    const bool hasRig = !rigStagesOf(track).empty();
    mRigOn.setEnabled(hasRig);
    mSave.setEnabled(hasRig);
    mEmpty.setVisible(!hasRig);
    mMonitoring.setText("Monitoring: " + juce::String(monitoring), juce::dontSendNotification);
    rebuildStages(track);
    setSize(preferredWidth(), kPreferredHeight);
    resized();
    repaint();
}

int RigEditorPanel::preferredWidth() const { return std::max(640, 24 + kStageWidth * static_cast<int>(mStages.size())); }

void RigEditorPanel::layoutStages(juce::Rectangle<int> area) {
    for (auto& box : mStages) box->setBounds(area.removeFromLeft(kStageWidth).reduced(3));
    mEmpty.setBounds(area.withWidth(getWidth() - 24));
}

void RigEditorPanel::resized() {
    auto r = getLocalBounds().reduced(12);
    auto top = r.removeFromTop(30);
    mRigLabel.setBounds(top.removeFromLeft(40));
    mRigMenu.setBounds(top.removeFromLeft(260));
    top.removeFromLeft(10);
    mRigOn.setBounds(top.removeFromLeft(100));
    mSave.setBounds(top.removeFromRight(170));
    r.removeFromTop(6);
    mDescription.setBounds(r.removeFromTop(44));
    mMonitoring.setBounds(r.removeFromBottom(40));
    layoutStages(r);
}

void RigEditorPanel::paint(juce::Graphics& g) { g.fillAll(findColour(juce::ResizableWindow::backgroundColourId)); }

juce::ToggleButton& RigEditorPanel::stageOnButton(int i) { return mStages.at(static_cast<size_t>(i))->mOn; }
juce::TextButton& RigEditorPanel::stageLeftButton(int i) { return mStages.at(static_cast<size_t>(i))->mLeft; }
juce::TextButton& RigEditorPanel::stageRightButton(int i) { return mStages.at(static_cast<size_t>(i))->mRight; }
juce::TextButton& RigEditorPanel::stageEditButton(int i) { return mStages.at(static_cast<size_t>(i))->mEdit; }
juce::String RigEditorPanel::stageTitle(int i) const { return mStages.at(static_cast<size_t>(i))->mHeading.getText(); }

} // namespace MusiqueBox
