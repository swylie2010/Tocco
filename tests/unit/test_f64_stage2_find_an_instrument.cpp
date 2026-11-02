/** F64 stage 2 -- find an instrument by family, name or tag.
 *
 * WHY: ~115 patches in twelve families. The search is ONE function
 * (searchInstrumentRows) shared by the Find Instrument window and the agent's
 * list_instrument_presets, so the two can never disagree about what "pizz" finds.
 * The window must change nothing until "Use on track" is pressed.
 *
 * Cost: in-memory rows, one catalogue read of assets/presets (no audio), one panel.
 */
#include <catch2/catch_test_macros.hpp>
#include <engine/InstrumentAudition.h>
#include <ui/InstrumentFinderPanel.h>
#include <juce_core/juce_core.h>

using namespace MusiqueBox;

namespace {

juce::var row(const char* name, const char* family, std::initializer_list<const char*> tags,
              const char* preset = "p", bool available = true) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("name", name); o->setProperty("family", family); o->setProperty("preset", preset);
    o->setProperty("available", available); o->setProperty("preview_ready", available);
    juce::Array<juce::var> t; for (auto* tag : tags) t.add(juce::String(tag));
    o->setProperty("tags", t);
    return juce::var(o.get());
}

juce::Array<juce::var> sampleRows() {
    return {row("Grand Piano", "piano", {"acoustic", "piano"}, "piano_grand"),
            row("Felt Piano", "piano", {"soft", "intimate"}, "piano_felt"),
            row("Cellos Pizzicato", "bowed_strings", {"strings", "pizzicato"}, "str_cellos_pizz"),
            row("Drum Kit", "", {}, "drum_kit"),
            row("Broken Harp", "plucked_strings", {"harp"}, "harp", false)};
}

/** Typing, as a person does: the editor's change message is posted, and this test
 *  process runs no message loop, so the change handler is called after the text is set. */
void type(InstrumentFinderPanel& panel, const char* text) {
    panel.searchBox().setText(text, false);
    panel.searchBox().onTextChange();
}

juce::StringArray names(const juce::Array<juce::var>& rows) {
    juce::StringArray out; for (const auto& r : rows) out.add(r["name"].toString());
    return out;
}

} // namespace

TEST_CASE("F64 find: every word must match, in any case, across name, family and tags",
          "[f64][f64_find]") {
    const auto rows = sampleRows();
    CHECK(names(searchInstrumentRows(rows, "", "")).size() == 5);                 // nothing typed: all
    CHECK(names(searchInstrumentRows(rows, "PIANO", "")) == juce::StringArray{"Grand Piano", "Felt Piano"});
    CHECK(names(searchInstrumentRows(rows, "soft piano", "")) == juce::StringArray{"Felt Piano"});   // a tag + the family
    CHECK(names(searchInstrumentRows(rows, "pizz", "")) == juce::StringArray{"Cellos Pizzicato"});   // part of a word
    CHECK(names(searchInstrumentRows(rows, "bowed", "")) == juce::StringArray{"Cellos Pizzicato"});  // family in plain words
    CHECK(searchInstrumentRows(rows, "piano tuba", "").isEmpty());                // ALL words, not any
}

TEST_CASE("F64 find: a family narrows the list; 'other' is the sounds with no family",
          "[f64][f64_find]") {
    const auto rows = sampleRows();
    CHECK(names(searchInstrumentRows(rows, "", "piano")) == juce::StringArray{"Grand Piano", "Felt Piano"});
    CHECK(names(searchInstrumentRows(rows, "felt", "piano")) == juce::StringArray{"Felt Piano"});
    CHECK(names(searchInstrumentRows(rows, "", "other")) == juce::StringArray{"Drum Kit"});
    CHECK(familyLabel("bowed_strings") == "Bowed strings");
    CHECK(familyLabel("") == "Other sounds");
    CHECK(shelfFamilies().size() == 12);
}

TEST_CASE("F64 find: the agent's catalogue answers the same search over the real shelf",
          "[f64][f64_find]") {
    // The real assets/presets: every pizzicato patch the shelf has, found by four letters.
    const auto page = instrumentAuditionCatalog(0, 100, "pizz", "");
    INFO(juce::JSON::toString(page, true));
    REQUIRE(page["items"].isArray());
    CHECK(int(page["total"]) >= 4);
    juce::StringArray found;
    for (const auto& r : *page["items"].getArray()) found.add(r["name"].toString());
    // The four pizzicato string patches; a tag may bring in more (an upright bass is plucked).
    for (const char* name : {"Cellos Pizzicato", "Violas Pizzicato", "Violins Pizzicato", "Solo Violin Pizzicato"})
        CHECK(found.contains(name));
    const auto none = instrumentAuditionCatalog(0, 100, "no such instrument xyz", "");
    CHECK_FALSE(none.hasProperty("error"));            // nothing found is an answer, not a failure
    CHECK(int(none["total"]) == 0);
    const auto brass = instrumentAuditionCatalog(0, 100, "", "brass");
    for (const auto& r : *brass["items"].getArray()) CHECK(r["family"].toString() == "brass");
    CHECK(int(brass["total"]) >= 8);
}

TEST_CASE("F64 find window: typing narrows the list; nothing changes until Use on track",
          "[f64][f64_find][gui]") {
    std::vector<std::string> previewed, used;
    InstrumentFinderPanel panel(sampleRows(), "Keys", {[&](const std::string& k) { previewed.push_back(k); },
                                                       [&](const std::string& k) { used.push_back(k); }});
    panel.setSize(640, 560);
    CHECK(panel.shownCount() == 5);
    CHECK_FALSE(panel.useButton().isEnabled());        // nothing chosen yet
    type(panel, "soft piano");
    REQUIRE(panel.shownCount() == 1);
    CHECK(panel.shownName(0) == "Felt Piano");
    CHECK(panel.statusText() == "1 instrument matches.");
    panel.selectShownRow(0);
    // triggerClick() only POSTS a click and this process has no dispatch loop, so the
    // handlers are called -- after checking the button is one a person could press.
    REQUIRE(panel.previewButton().isEnabled());
    panel.previewButton().onClick();
    CHECK(previewed == std::vector<std::string>{"piano_felt"});
    CHECK(used.empty());                               // a preview is not a choice
    REQUIRE(panel.useButton().isEnabled());
    panel.useButton().onClick();
    CHECK(used == std::vector<std::string>{"piano_felt"});
}

TEST_CASE("F64 find window: an instrument whose files are missing cannot be used, and says why",
          "[f64][f64_find][gui]") {
    std::vector<std::string> used;
    InstrumentFinderPanel panel(sampleRows(), "Keys", {{}, [&](const std::string& k) { used.push_back(k); }});
    panel.setSize(640, 560);
    type(panel, "harp");
    REQUIRE(panel.shownCount() == 1);
    panel.selectShownRow(0);
    CHECK_FALSE(panel.useButton().isEnabled());
    CHECK_FALSE(panel.previewButton().isEnabled());
    type(panel, "nothing like this");
    CHECK(panel.shownCount() == 0);
    CHECK(panel.statusText().startsWith("Nothing matches"));
}
