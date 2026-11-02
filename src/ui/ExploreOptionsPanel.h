/**
 * ExploreOptionsPanel — F54 stage 3: "Explore musical options" for the selected
 * passage. Sowily picks a kind of move (voicings, rhythm, tuning) and answers a
 * few plain-word choices ("Where the chords sit: Higher"); Tocco calculates
 * options. Each option lists the exact notes that change, what stays fixed and
 * calculated checks written as sentences. "Send to review" hands one option to
 * the existing Review Musical Options window (hear Original and Option, then
 * Keep or Reject).
 *
 * F55 adds a fourth kind, "Style pack": pick a pack (a musical style written as
 * data, a "flava pack"), say which track is the part to change, and answer the
 * pack's own named choices. The window shows the sounds the pack was written for
 * and what it will touch before anything is calculated.
 *
 * F76: the menu is the musical-operation registry (theory/OperationFamily.h). A
 * family that declares its questions is drawn from them; the first four keep the
 * hand-made controls below. Adding an operation never needs code in this panel.
 *
 * WHY CHOICES, NOT NUMBER BOXES (2026-10-03): on first use Sowily typed 0 and 1
 * into "Lowest note (MIDI number)" -- nothing told him it wanted note numbers.
 * Every control here is a named choice; the numbers they stand for are shown in
 * the results, never required. The only typed box is the tuning step list, and
 * it carries an example. Agents keep precise numbers through MCP.
 *
 * It holds no musical logic: every request goes through agent/MusicalOptions,
 * the same service the MCP tools use. It never changes the song itself.
 */
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <state/StateModels.h>
#include <array>
#include <functional>

namespace MusiqueBox {

struct MusicalOperationFamily;

class ExploreOptionsPanel : public juce::Component {
public:
    /** onSentToReview receives the new proposal id; the owner opens the Review window. */
    ExploreOptionsPanel(ProjectState& project, std::function<void(const std::string&)> onSentToReview);
    void paint(juce::Graphics& g) override;
    void resized() override;

    /** The request the visible choices describe; empty `error` when it can be sent. */
    juce::var buildRequest(std::string& error) const;
    void findOptions();
    void sendToReview();

    static constexpr int kStylePackFamily = 4;   // menu ids 1-4 are the F54/F55 families; 5+ are registry-drawn
    static int familyCount();
    static constexpr size_t kRows = 8;   // pack + part + up to six pack choices

    juce::ComboBox& familyCombo() { return mFamily; }
    juce::ComboBox& choice(size_t index) { return mChoices[index]; }
    juce::String choiceQuestion(size_t index) const { return mChoiceLabels[index].getText(); }
    juce::TextEditor& stepsEditor() { return mSteps; }
    juce::ComboBox& optionCombo() { return mOptions; }
    juce::TextButton& findButton() { return mFind; }
    juce::TextButton& sendButton() { return mSend; }
    juce::TextEditor& intentionEditor() { return mIntention; }
    juce::String purposeText() const { return mPurpose.getText(); }
    juce::String resultText() const { return mResults.getText(); }
    juce::String statusText() const { return mStatus.getText(); }
    juce::String lastResultId() const { return mResultId; }

private:
    void familyChanged();
    void packChanged();
    void showResult(const juce::var& result);
    void showStatus(const juce::String& sentence);
    void addVoicingChoices(juce::var& constraints) const;
    void addRhythmChoices(juce::var& constraints) const;
    bool addTuningChoices(juce::var& constraints, std::string& error) const;
    bool addPackChoices(juce::var& request, juce::var& constraints, std::string& error) const;
    void showRow(size_t row, const juce::String& question, const juce::StringArray& choices, int selectedIndex);
    void showDeclaredQuestions(const MusicalOperationFamily& family);
    void addDeclaredChoices(const MusicalOperationFamily& family, juce::var& constraints) const;

    ProjectState& mProject;
    std::function<void(const std::string&)> mOnSent;
    juce::ComboBox mFamily, mOptions;
    juce::Label mPurpose;
    juce::TextEditor mIntention, mSteps;
    std::array<juce::Label, kRows> mChoiceLabels;
    std::array<juce::ComboBox, kRows> mChoices;
    juce::TextButton mFind{"Find options"}, mSend{"Send to review"};
    juce::TextEditor mResults;
    juce::Label mStatus;
    juce::String mResultId;
    int mRowsUsed{0};
    std::vector<std::string> mPackIds, mPartTrackIds, mParameterIds;
    std::vector<std::vector<std::string>> mParameterChoiceIds;
};

} // namespace MusiqueBox
