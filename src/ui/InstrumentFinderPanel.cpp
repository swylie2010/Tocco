/**
 * InstrumentFinderPanel -- see the header for why it exists and how it fits.
 * Layout, top to bottom: what this changes, the search box and family choice,
 * the list of matches, then Preview / Use on track and a status sentence.
 */
#include "ui/InstrumentFinderPanel.h"

#include "engine/InstrumentAudition.h"
#include "ui/Finish.h"

namespace MusiqueBox {

namespace {
constexpr int kFamilyAll = 1;   // ComboBox ids: 1 = all, then one per family, then "other"
constexpr float kTextSize = 17.0f;   // Sowily reads with astigmatism: never smaller than the rest of Tocco
const juce::Colour kRowText{0xffE6E9ED}, kRowDetail{0xffB9C0C9}, kRowSelected{0xff2F5D50};
}

InstrumentFinderPanel::InstrumentFinderPanel(juce::Array<juce::var> rows, const juce::String& trackName,
                                             Callbacks callbacks)
    : mAll(std::move(rows)), mCallbacks(std::move(callbacks)) {
    mPrompt.setText("Type any words -- a name, a family or a sound (\"soft piano\", \"brass\", \"pizz\"). "
                    "Preview plays it; nothing changes on " + trackName + " until Use on track.",
                    juce::dontSendNotification);
    mPrompt.setFont(kTextSize);
    mSearch.setFont(kTextSize);
    mSearch.setTextToShowWhenEmpty("Search instruments", juce::Colours::grey);
    mSearch.onTextChange = [this] { refilter(); };
    mSearch.onReturnKey = [this] { if (mShown.size() > 0) selectShownRow(0); mList.grabKeyboardFocus(); };
    mFamily.addItem("All families", kFamilyAll);
    int id = kFamilyAll + 1;
    for (const auto& family : shelfFamilies()) mFamily.addItem(familyLabel(family), id++);
    mFamily.addItem(familyLabel(""), id);
    mFamily.setSelectedId(kFamilyAll, juce::dontSendNotification);
    mFamily.onChange = [this] { refilter(); };
    mList.setRowHeight(48);
    mUse.setButtonText("Use on track (" + trackName + ")");
    mPreview.onClick = [this] { actOnSelected(false); };
    mUse.onClick = [this] { actOnSelected(true); };
    mStatus.setFont(kTextSize);
    for (auto* c : std::initializer_list<juce::Component*>{&mPrompt, &mSearch, &mFamily, &mList, &mPreview, &mUse, &mStatus})
        addAndMakeVisible(c);
    refilter();
}

void InstrumentFinderPanel::paint(juce::Graphics& g) {
    g.fillAll(kArrangeBg);
}

void InstrumentFinderPanel::resized() {
    auto area = getLocalBounds().reduced(16);
    mPrompt.setBounds(area.removeFromTop(48));
    auto searchRow = area.removeFromTop(36);
    mFamily.setBounds(searchRow.removeFromRight(220));
    searchRow.removeFromRight(8);
    mSearch.setBounds(searchRow);
    area.removeFromTop(8);
    mStatus.setBounds(area.removeFromBottom(40));
    auto buttons = area.removeFromBottom(40);
    mUse.setBounds(buttons.removeFromRight(260));
    buttons.removeFromRight(8);
    mPreview.setBounds(buttons.removeFromRight(120));
    area.removeFromBottom(8);
    mList.setBounds(area);
}

juce::String InstrumentFinderPanel::shownName(int row) const {
    return juce::isPositiveAndBelow(row, mShown.size()) ? mShown[row]["name"].toString() : juce::String();
}

void InstrumentFinderPanel::selectShownRow(int row) {
    mList.selectRow(row);
}

/** The family the combo names, as searchInstrumentRows wants it ("" = all, "other" = none). */
static juce::String chosenFamily(const juce::ComboBox& box) {
    const int id = box.getSelectedId();
    if (id <= kFamilyAll) return {};
    const int index = id - kFamilyAll - 1;
    return index < shelfFamilies().size() ? shelfFamilies()[index] : juce::String("other");
}

void InstrumentFinderPanel::refilter() {
    mShown = searchInstrumentRows(mAll, mSearch.getText(), chosenFamily(mFamily));
    mList.updateContent();
    mList.deselectAllRows();
    mList.repaint();
    const int n = mShown.size();
    mStatus.setText(n == 0 ? "Nothing matches. Try fewer words, or \"All families\"."
                           : juce::String(n) + (n == 1 ? " instrument matches." : " instruments match."),
                    juce::dontSendNotification);
    mPreview.setEnabled(false); mUse.setEnabled(false);
}

void InstrumentFinderPanel::paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool selected) {
    if (!juce::isPositiveAndBelow(row, mShown.size())) return;
    const auto& item = mShown.getReference(row);
    if (selected) g.fillAll(kRowSelected);
    const bool usable = bool(item.getProperty("available", true));
    g.setColour(usable ? kRowText : kRowDetail);
    g.setFont(kTextSize);
    g.drawText(item["name"].toString(), 10, 2, width - 20, height / 2, juce::Justification::centredLeft);
    juce::StringArray detail{familyLabel(item["family"].toString())};
    if (const auto* tags = item["tags"].getArray()) for (const auto& t : *tags) detail.add(t.toString());
    if (!usable) detail.add(item["unavailable_reason"].toString());
    g.setColour(kRowDetail);
    g.setFont(kTextSize - 2.0f);
    g.drawText(detail.joinIntoString("  \xc2\xb7  "), 10, height / 2, width - 20, height / 2 - 2, juce::Justification::centredLeft);
}

void InstrumentFinderPanel::selectedRowsChanged(int row) {
    const bool picked = juce::isPositiveAndBelow(row, mShown.size());
    const bool usable = picked && bool(mShown[row].getProperty("available", true));
    mPreview.setEnabled(usable && bool(mShown[row].getProperty("preview_ready", true)));
    mUse.setEnabled(usable);
    if (picked && !usable) mStatus.setText(mShown[row]["unavailable_reason"].toString(), juce::dontSendNotification);
}

void InstrumentFinderPanel::listBoxItemDoubleClicked(int row, const juce::MouseEvent&) {
    selectShownRow(row);
    actOnSelected(false);   // double-click previews; using it is always the explicit button
}

void InstrumentFinderPanel::returnKeyPressed(int row) {
    selectShownRow(row);
    actOnSelected(false);
}

void InstrumentFinderPanel::actOnSelected(bool use) {
    const int row = mList.getSelectedRow();
    if (!juce::isPositiveAndBelow(row, mShown.size())) return;
    const auto key = mShown[row]["preset"].toString().toStdString();
    const auto name = mShown[row]["name"].toString();
    // Said first, so the click visibly did something even while a preview renders.
    mStatus.setText(use ? "Putting " + name + " on the track..." : "Preparing a preview of " + name + "...",
                    juce::dontSendNotification);
    if (use && mCallbacks.use) mCallbacks.use(key);
    if (!use && mCallbacks.preview) mCallbacks.preview(key);
}

} // namespace MusiqueBox
