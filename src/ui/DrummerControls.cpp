/**
 * DrummerControls.cpp -- see DrummerControls.h. Every handler here only REPORTS
 * a choice; MainComponent runs the command.
 */
#include <ui/DrummerControls.h>
#include <state/DrummerFollower.h>

namespace MusiqueBox {

namespace {
// The named swing choices and the amount each means (-1 = the style's own feel).
// Combo ids start at 1 (JUCE reserves 0 for "nothing selected").
constexpr std::array<float, 5> kSwingAmounts{-1.0f, 0.0f, 0.33f, 0.66f, 1.0f};
constexpr std::array<const char*, 5> kSwingNames{"The style's own", "Straight", "Light swing", "Medium swing", "Full swing"};
constexpr std::array<float, 3> kFillAmounts{0.0f, 0.5f, 1.0f};
constexpr std::array<const char*, 3> kFillNames{"No fills", "Some fills", "Lots of fills"};

/** The named choice nearest a stored amount, so a value set by the agent still shows. */
template <size_t N>
int nearestChoice(const std::array<float, N>& amounts, float value) {
    int best = 0;
    for (size_t i = 1; i < N; ++i)
        if (std::abs(amounts[i] - value) < std::abs(amounts[static_cast<size_t>(best)] - value)) best = static_cast<int>(i);
    return best + 1;
}

/** True when this kit has at least one piece in the family -- otherwise its switch means nothing. */
bool kitHasGroup(const DrumKit& kit, DrumGroup group) {
    for (const auto& info : drumPieceTable())
        if (info.group == group && kit.keyFor(info.piece) >= 0) return true;
    return false;
}
} // namespace

DrummerControls::DrummerControls() {
    mDescription.setFont(juce::Font(12.0f, juce::Font::italic));
    mDescription.setJustificationType(juce::Justification::topLeft);
    mDescription.setMinimumHorizontalScale(1.0f);
    // Never squeezed narrower to fit: a long take name is cut off with "...", not shrunk.
    mFollowStatus.setFont(juce::Font(12.0f));
    mFollowStatus.setJustificationType(juce::Justification::topLeft);
    mFollow.setTooltip("Play with another part: the kick takes its strong hits, the backbeat stays.");
    mFollow.onChange = [this] { reportFollow(); };
    for (auto* label : {&mSwingLabel, &mFillsLabel, &mPartsLabel, &mTakeLabel, &mFollowLabel}) {
        label->setFont(juce::Font(12.0f));
        label->setMinimumHorizontalScale(1.0f);
    }
    mTakeLabel.setJustificationType(juce::Justification::centred);
    buildChoices();
    mPrevious.onClick = [this] { stepTake(-1); };
    mNext.onClick = [this] { stepTake(+1); };
    mAnother.setTooltip("Play this region again with a new take to compare. The take you hear now is kept.");
    mKeep.setTooltip("Keep the take you are hearing and remove the others (Undo brings them back).");
    mAnother.onClick = [this] { if (onAnotherTake) onAnotherTake(); };
    mKeep.onClick = [this] { if (onKeepTake) onKeepTake(); };
    mEverySection.setTooltip("A drum part for each marked section of the song that has none -- verses softer, choruses louder. Parts you already have stay as they are.");
    mEverySection.onClick = [this] { if (onEverySection) onEverySection(); };
    for (auto* c : std::initializer_list<juce::Component*>{&mDescription, &mSwingLabel, &mFillsLabel, &mPartsLabel, &mSwing, &mFills,
                                                          &mPrevious, &mNext, &mTakeLabel, &mAnother, &mKeep,
                                                          &mFollowLabel, &mFollow, &mFollowStatus, &mEverySection})
        addAndMakeVisible(c);
}

void DrummerControls::buildChoices() {
    for (size_t i = 0; i < kSwingNames.size(); ++i) mSwing.addItem(kSwingNames[i], static_cast<int>(i) + 1);
    for (size_t i = 0; i < kFillNames.size(); ++i) mFills.addItem(kFillNames[i], static_cast<int>(i) + 1);
    mSwing.onChange = [this] { reportSwing(); };
    mFills.onChange = [this] { reportFills(); };
    for (int g = 0; g < kDrumGroupCount; ++g) {
        mParts[static_cast<size_t>(g)] = std::make_unique<juce::ToggleButton>(drumGroupLabel(static_cast<DrumGroup>(g)));
        mParts[static_cast<size_t>(g)]->onClick = [this, g] { reportPart(static_cast<DrumGroup>(g)); };
        addAndMakeVisible(*mParts[static_cast<size_t>(g)]);
    }
}

void DrummerControls::show(const ProjectState& song, const Track& track, const Region* target) {
    const auto* style = DrummerCharacterRegistry::getInstance().findCharacter(track.drummerStyle);
    const auto* kit = style ? findDrumKit(style->kit) : nullptr;
    mDescription.setText(style ? juce::String(style->description) : juce::String("No drummer style called '" + track.drummerStyle + "' is installed."),
                         juce::dontSendNotification);
    mSwing.setSelectedId(nearestChoice(kSwingAmounts, track.drummerSwing), juce::dontSendNotification);
    mFills.setSelectedId(nearestChoice(kFillAmounts, track.drummerFills), juce::dontSendNotification);
    showParts(track, kit);
    showTakes(target);
    showFollow(song, track, target);
    // Greyed with the reason, rather than a button that refuses when pressed.
    mEverySection.setEnabled(!song.sections.empty());
    mEverySection.setTooltip(song.sections.empty()
        ? "This song has no marked sections yet (verse, chorus...)."
        : "A drum part for each marked section of the song that has none -- verses softer, choruses louder. Parts you already have stay as they are.");
}

/** The follow list (every other part with notes or audio), and what the heard take did. */
void DrummerControls::showFollow(const ProjectState& song, const Track& track, const Region* target) {
    mFollow.clear(juce::dontSendNotification);
    mFollowIds = {""};
    mFollow.addItem("Nobody -- its own pattern", 1);
    for (const auto& t : song.tracks) {
        if (t.id == track.id || t.type == TrackType::Bus) continue;
        mFollowIds.push_back(t.id);
        mFollow.addItem(t.name, static_cast<int>(mFollowIds.size()));
        if (t.id == track.drummerFollowTrackId) mFollow.setSelectedId(static_cast<int>(mFollowIds.size()), juce::dontSendNotification);
    }
    if (track.drummerFollowTrackId.empty()) mFollow.setSelectedId(1, juce::dontSendNotification);
    const Take* heard = target ? takeById(*target, target->activeTakeId) : nullptr;
    juce::String status;
    if (heard != nullptr && !heard->drummerRecipe.followTrackId.empty()) {
        const auto& r = heard->drummerRecipe;
        const int bpb = std::max(1, song.timeSignatureNumerator);
        const auto bars = "bars " + juce::String(static_cast<int>(r.followStartBeat / bpb) + 1) + "-"
                        + juce::String(static_cast<int>(std::ceil(r.followEndBeat / bpb)));
        const auto sure = juce::String(static_cast<int>(std::lround(std::max(0.0, r.followConfidence) * 100))) + "% on the grid";
        juce::String name = "a deleted track";
        for (const auto& t : song.tracks) if (t.id == r.followTrackId) name = t.name;
        status = (r.followUsed ? "This take follows " : "Too unclear to follow ") + name + ", " + bars + " (" + sure + ").";
        if (followedPartChanged(song, *heard)) status += " That part has changed since: Another take follows the new version.";
    }
    if (heard != nullptr) {
        const auto older = olderMakerNote(*heard);
        if (!older.empty()) status += (status.isEmpty() ? "" : " ") + juce::String(older);
    }
    mFollowStatus.setText(status, juce::dontSendNotification);
}

void DrummerControls::reportFollow() {
    const int id = mFollow.getSelectedId();
    if (id < 1 || id > static_cast<int>(mFollowIds.size()) || !onChange) return;
    DrummerDirectionChange change;
    change.followTrackId = mFollowIds[static_cast<size_t>(id - 1)];
    onChange(change);
}

void DrummerControls::showParts(const Track& track, const DrumKit* kit) {
    mGroups = track.drummerGroups;
    for (int g = 0; g < kDrumGroupCount; ++g) {
        auto& toggle = *mParts[static_cast<size_t>(g)];
        const auto group = static_cast<DrumGroup>(g);
        const bool onKit = kit != nullptr && kitHasGroup(*kit, group);
        toggle.setToggleState(drumGroupEnabled(mGroups, group), juce::dontSendNotification);
        toggle.setEnabled(onKit);
        toggle.setTooltip(onKit ? juce::String("Untick to take every ") + drumGroupLabel(group) + " out of the part."
                                : juce::String("This kit has no ") + drumGroupLabel(group) + ".");
    }
}

void DrummerControls::showTakes(const Region* target) {
    mTakeIds.clear();
    mTakeIndex = -1;
    if (target != nullptr)
        for (const auto& t : target->takes) {
            if (t.takeId == target->activeTakeId) mTakeIndex = static_cast<int>(mTakeIds.size());
            mTakeIds.push_back(t.takeId);
        }
    const bool several = mTakeIds.size() > 1;
    mPrevious.setEnabled(several);
    mNext.setEnabled(several);
    mKeep.setEnabled(several);
    mAnother.setEnabled(target != nullptr);
    if (target == nullptr) { mTakeLabel.setText("Select a drummer region", juce::dontSendNotification); return; }
    if (mTakeIds.empty() || mTakeIndex < 0) { mTakeLabel.setText("One part, no other takes", juce::dontSendNotification); return; }
    const auto& take = target->takes[static_cast<size_t>(mTakeIndex)];
    mTakeLabel.setText("Take " + juce::String(mTakeIndex + 1) + " of " + juce::String(static_cast<int>(mTakeIds.size()))
                       + ": " + juce::String(take.label), juce::dontSendNotification);
}

void DrummerControls::reportSwing() {
    const int id = mSwing.getSelectedId();
    if (id < 1 || id > static_cast<int>(kSwingAmounts.size()) || !onChange) return;
    DrummerDirectionChange change;
    change.swing = kSwingAmounts[static_cast<size_t>(id - 1)];
    onChange(change);
}

void DrummerControls::reportFills() {
    const int id = mFills.getSelectedId();
    if (id < 1 || id > static_cast<int>(kFillAmounts.size()) || !onChange) return;
    DrummerDirectionChange change;
    change.fills = kFillAmounts[static_cast<size_t>(id - 1)];
    onChange(change);
}

void DrummerControls::reportPart(DrumGroup group) {
    const unsigned bit = 1u << static_cast<int>(group);
    const bool on = mParts[static_cast<size_t>(group)]->getToggleState();
    DrummerDirectionChange change;
    change.groups = on ? (mGroups | bit) : (mGroups & ~bit);
    if (onChange) onChange(change);
}

void DrummerControls::stepTake(int direction) {
    if (mTakeIds.size() < 2 || !onSelectTake) return;
    const int count = static_cast<int>(mTakeIds.size());
    const int next = ((mTakeIndex < 0 ? 0 : mTakeIndex) + direction + count) % count;
    onSelectTake(mTakeIds[static_cast<size_t>(next)]);
}

int DrummerControls::preferredHeight() const {
    // description (two lines) + swing + fills + parts label + 3 rows of parts + take row + buttons
    return 34 + 3 * 44 + 34 + 18 + 3 * 22 + 6 + 26 + 4 + 26 + 4 + 26;
}

void DrummerControls::resized() {
    auto area = getLocalBounds();
    mDescription.setBounds(area.removeFromTop(34));
    for (auto [label, combo] : {std::pair{&mSwingLabel, &mSwing}, std::pair{&mFillsLabel, &mFills}}) {
        label->setBounds(area.removeFromTop(18));
        combo->setBounds(area.removeFromTop(24));
        area.removeFromTop(2);
    }
    mFollowLabel.setBounds(area.removeFromTop(18));
    mFollow.setBounds(area.removeFromTop(24));
    area.removeFromTop(2);
    mFollowStatus.setBounds(area.removeFromTop(34));
    mPartsLabel.setBounds(area.removeFromTop(18));
    for (int row = 0; row < 3; ++row) {
        auto line = area.removeFromTop(22);
        mParts[static_cast<size_t>(row * 2)]->setBounds(line.removeFromLeft(line.getWidth() / 2));
        mParts[static_cast<size_t>(row * 2 + 1)]->setBounds(line);
    }
    area.removeFromTop(6);
    auto takes = area.removeFromTop(26);
    mPrevious.setBounds(takes.removeFromLeft(28));
    mNext.setBounds(takes.removeFromRight(28));
    mTakeLabel.setBounds(takes);
    area.removeFromTop(4);
    auto buttons = area.removeFromTop(26);
    mAnother.setBounds(buttons.removeFromLeft((buttons.getWidth() - 4) / 2));
    buttons.removeFromLeft(4);
    mKeep.setBounds(buttons);
    area.removeFromTop(4);
    mEverySection.setBounds(area.removeFromTop(26));
}

} // namespace MusiqueBox
