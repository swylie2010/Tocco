/**
 * Hearing H5a -- the catalogue of musical ideas: the ingredients an AI draws on actively, with the person's word on
 * each.
 *
 * WHY (Sowily, 2026-11-08): *"We mine them for your gold. And we do this with this external tool that any AI could
 * use."* These tests pin what makes the catalogue trustworthy: the built-in ideas are complete and all unchecked; a
 * lookup by meaning finds the right ingredients; the person's edit is exactly what the next AI reads; an idea the
 * person marks wrong is never offered to an AI; an AI's addition stays unchecked; and a damaged file is never
 * overwritten. The window's controls are worked in code and its text is measured in all five skins.
 *
 * Every case runs in the test runner's own data folder (test_runner.cpp), and removes the catalogue file it made.
 */
#include <catch2/catch_test_macros.hpp>
#include <agent/HearingCheck.h>
#include <state/MusicalIdeas.h>
#include <ui/AppMenuBarModel.h>
#include <ui/Finish.h>
#include <ui/MetalLookAndFeel.h>
#include <ui/MusicalIdeasWindow.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <set>

using namespace MusiqueBox;

namespace {
bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

std::vector<std::string> ids(const std::vector<MusicalIdea>& ideas) {
    std::vector<std::string> out;
    for (const auto& i : ideas) out.push_back(i.id);
    return out;
}
bool contains(const std::vector<std::string>& list, const std::string& id) { return std::find(list.begin(), list.end(), id) != list.end(); }

/** Starts and ends each case with no catalogue file of its own. */
struct CleanCatalogue {
    CleanCatalogue() { musicalIdeasFile().deleteFile(); }
    ~CleanCatalogue() { musicalIdeasFile().deleteFile(); }
};

std::vector<MusicalIdea> load() { std::string error; auto all = loadMusicalIdeas(error); REQUIRE(error.empty()); return all; }
} // namespace

TEST_CASE("H5a: the 30 built-in ideas are complete, distinct and all unchecked", "[hearing][h5a]") {
    CleanCatalogue clean;
    const auto& starter = starterMusicalIdeas();
    REQUIRE(starter.size() == 30);
    std::set<std::string> seen;
    for (const auto& i : starter) {
        INFO(i.id);
        CHECK(seen.insert(i.id).second);
        CHECK(musicalIdeaProblem(i).empty());
        CHECK(i.status == "unchecked");
        CHECK(i.addedBy == "Claude (starter)");
        CHECK_FALSE(i.meant.empty());
        CHECK_FALSE(i.examples.empty());
    }
    CHECK(load().size() == 30);                                                  // no file yet: just the built-ins
}

TEST_CASE("H5a: a lookup by meaning finds the ingredients for it, best first", "[hearing][h5a]") {
    CleanCatalogue clean;
    const auto all = load();
    const auto joy = ids(findMusicalIdeas(all, "a lift into a joyful chorus", 5));
    std::string found;
    for (const auto& id : joy) found += id + " ";
    INFO(found);
    CHECK(contains(joy, "flat_seven_lift"));                                     // "lift" and "joy" both
    const auto grief = ids(findMusicalIdeas(all, "grief and mourning", 3));
    CHECK(contains(grief, "sigh"));
    CHECK(contains(grief, "lament_bass"));
    CHECK(findMusicalIdeas(all, "", 100).size() == 30);                          // no words: everything
    // Sowily's own words for what the first real song lacked find ideas written in other words.
    const auto lively = ids(findMusicalIdeas(all, "energetic exciting happy", 8));
    CHECK(contains(lively, "double_time"));                                      // "excitement", "a rush"
    CHECK(contains(lively, "the_push"));                                         // "energy"
    CHECK(contains(lively, "flat_seven_lift"));                                  // "defiant joy"
    CHECK(contains(ids(findMusicalIdeas(all, "sad", 5)), "sigh"));                // "grief"
    CHECK_FALSE(contains(ids(findMusicalIdeas(all, "sad", 30)), "dorian_cool"));  // "minor WITHOUT sadness" is not sad
    CHECK(findMusicalIdeas(all, "zzzz qqqq", 10).empty());
    const auto text = musicalIdeasLookupText(findMusicalIdeas(all, "grief", 3), "grief", all.size());
    CHECK(has(text, "These are ingredients, not recipes: tie any you use to a moment in this vocal"));
    CHECK(has(text, "unchecked: from an AI's memory, may be wrong"));
    CHECK(has(musicalIdeasLookupText({}, "zzzz", 30), "Nothing matched. Call find_musical_ideas with no query"));
}

TEST_CASE("H5a: every word of a feeling group finds what its group finds, even with an ending that is cut off", "[hearing][h5a]") {
    // Found 2026-11-09 on a real vocal: "melancholy" found nothing, though it is in the sad group, because the ending
    // "ly" was cut off ("melancho") before the group was looked up. Same for any group word with a cut-off ending.
    const auto all = load();
    for (const auto& [word, group] : std::vector<std::pair<std::string, std::string>>{
             {"melancholy", "sad"}, {"loss", "sad"}, {"aching", "longing"}, {"rising", "build"}, {"letting", "release"}}) {
        INFO(word << " should find what " << group << " finds");
        const auto found = ids(findMusicalIdeas(all, word, 30));
        CHECK_FALSE(found.empty());
        CHECK(found == ids(findMusicalIdeas(all, group, 30)));
    }
}

TEST_CASE("H5a: the person's edit is what the next AI reads, and an idea marked wrong is never offered", "[hearing][h5a]") {
    CleanCatalogue clean;
    auto sigh = load().front();
    REQUIRE(sigh.id == "sigh");
    sigh.meant = "Grief, longing, and in pop a tender ache.";
    sigh.status = "checked";
    REQUIRE(saveMusicalIdea(sigh).empty());
    const auto after = load();
    REQUIRE(after.size() == 30);                                                 // replaced, not duplicated
    CHECK(after.front().meant == "Grief, longing, and in pop a tender ache.");
    CHECK(has(musicalIdeaText(after.front()), "checked by the person"));
    auto riff = *std::find_if(after.begin(), after.end(), [](const MusicalIdea& i) { return i.id == "the_riff"; });
    riff.status = "wrong";
    REQUIRE(saveMusicalIdea(riff).empty());
    CHECK_FALSE(contains(ids(findMusicalIdeas(load(), "obsession momentum riff", 10)), "the_riff"));
    CHECK(contains(ids(findMusicalIdeas(load(), "obsession momentum riff", 10, true)), "the_riff"));   // the person still sees it
}

TEST_CASE("H5a: added ideas get new ids, an AI's stays unchecked, and bad entries are refused", "[hearing][h5a]") {
    CleanCatalogue clean;
    MusicalIdea mine{"", "The gospel modulation", "A step up through a pivot chord.", "V7 of the new key, then up a whole step.",
                     "Rising spirit.", "", "", "", "an AI", "unchecked"};
    REQUIRE(saveMusicalIdea(mine).empty());
    CHECK(mine.id == "mine_1");
    MusicalIdea second = mine; second.id = ""; second.name = "Another";
    REQUIRE(saveMusicalIdea(second).empty());
    CHECK(second.id == "mine_2");
    CHECK(load().size() == 32);
    MusicalIdea bad = mine; bad.id = "";
    bad.notes = ""; CHECK(has(saveMusicalIdea(bad), "needs its notes"));
    bad.notes = std::string(kMaxIdeaFieldChars + 1, 'a'); CHECK(has(saveMusicalIdea(bad), "at most 1500"));
    bad.notes = "ok"; bad.status = "maybe"; CHECK(has(saveMusicalIdea(bad), "unchecked, checked or wrong"));
    bad.status = "unchecked"; bad.what = std::string("x\x01y"); CHECK(has(saveMusicalIdea(bad), "control character"));
    CHECK(load().size() == 32);
}

TEST_CASE("H5a: a damaged catalogue file is never overwritten", "[hearing][h5a]") {
    CleanCatalogue clean;
    REQUIRE(musicalIdeasFile().getParentDirectory().createDirectory());
    REQUIRE(musicalIdeasFile().replaceWithText("{ this is not json"));
    std::string error;
    CHECK(loadMusicalIdeas(error).size() == 30);                                 // the built-ins still work
    CHECK(has(error, "cannot be read"));
    auto sigh = starterMusicalIdeas().front();
    CHECK(has(saveMusicalIdea(sigh), "Nothing was saved."));
    CHECK(musicalIdeasFile().loadFileAsString() == "{ this is not json");      // untouched
}

TEST_CASE("H5a: the sound check points an AI at the catalogue", "[hearing][h5a]") {
    CHECK(has(hearingCheck(ProjectState{}), "find_musical_ideas"));
}

TEST_CASE("H5a: File > Musical Ideas... is a menu item that opens the catalogue", "[hearing][h5a][gui]") {
    int called = 0;
    AppMenuBarModel::Callbacks cb;
    cb.musicalIdeas = [&] { ++called; };
    AppMenuBarModel model(cb);
    juce::PopupMenu fileMenu = model.getMenuForIndex(0, "File");
    bool found = false;
    for (juce::PopupMenu::MenuItemIterator it(fileMenu); it.next();)
        if (it.getItem().text == "Musical Ideas...") { found = true; CHECK(it.getItem().itemID == AppMenuBarModel::kFileMusicalIdeas); }
    REQUIRE(found);
    model.menuItemSelected(AppMenuBarModel::kFileMusicalIdeas, 0);
    CHECK(called == 1);
}

namespace {
template <typename T> std::vector<T*> childrenOf(juce::Component& c) {
    std::vector<T*> out;
    for (auto* child : c.getChildren()) if (auto* t = dynamic_cast<T*>(child)) out.push_back(t);
    return out;
}
juce::TextButton* button(juce::Component& panel, const juce::String& text) {
    for (auto* b : childrenOf<juce::TextButton>(panel)) if (b->getButtonText() == text) return b;
    return nullptr;
}
juce::TextEditor* searchBox(juce::Component& panel) {
    for (auto* e : childrenOf<juce::TextEditor>(panel)) if (e->getTextToShowWhenEmpty().startsWith("Look up")) return e;
    return nullptr;
}
/** The idea's fields in order: name, what, notes, meant, set against, examples, source. */
std::vector<juce::TextEditor*> fields(juce::Component& panel) {
    std::vector<juce::TextEditor*> out;
    for (auto* e : childrenOf<juce::TextEditor>(panel)) if (e != searchBox(panel)) out.push_back(e);
    return out;
}
std::string labels(juce::Component& panel) {
    std::string all;
    for (auto* l : childrenOf<juce::Label>(panel)) all += l->getText().toStdString() + "\n";
    return all;
}
/** Selects rows until the one showing `name`, as a person clicking down the list would; its row, or -1. */
int rowOf(juce::ListBox& list, juce::Component& panel, const std::string& name) {
    for (int r = 0; r < list.getListBoxModel()->getNumRows(); ++r) {
        list.selectRow(r);   // selecting shows the idea in the fields, as a click does
        if (fields(panel)[0]->getText().toStdString() == name) return r;
    }
    return -1;
}
} // namespace

TEST_CASE("H5a: in the window the person looks up, corrects and saves an idea, and an AI reads it at once", "[hearing][h5a][gui]") {
    CleanCatalogue clean;
    juce::ScopedJuceInitialiser_GUI gui;
    auto panel = makeMusicalIdeasPanel();
    panel->setSize(1000, 700);
    auto* list = childrenOf<juce::ListBox>(*panel).at(0);
    CHECK(list->getListBoxModel()->getNumRows() == 30);
    CHECK_FALSE(has(labels(*panel), "unsaved"));                                // opening is not an edit
    searchBox(*panel)->setText("grief", true);                                    // looks up as an AI does
    searchBox(*panel)->onTextChange();                                            // what JUCE's queued "text changed" message calls
    CHECK(list->getListBoxModel()->getNumRows() < 30);
    REQUIRE(rowOf(*list, *panel, "The sigh (pianto)") >= 0);
    fields(*panel)[3]->setText("Grief, longing; in pop, a tender ache.", true);   // "What it has meant"
    childrenOf<juce::ComboBox>(*panel).at(0)->setSelectedId(2);                   // Checked: I agree
    button(*panel, "Save")->onClick();
    CHECK(has(labels(*panel), "Saved. Any AI that looks this up now reads your version."));
    std::string error;
    const auto all = loadMusicalIdeas(error);
    CHECK(all.front().meant == "Grief, longing; in pop, a tender ache.");
    CHECK(all.front().status == "checked");
    CHECK(has(musicalIdeasLookupText(findMusicalIdeas(all, "grief", 3), "grief", all.size()), "checked by the person"));
}

TEST_CASE("H5a: the window never loses an unsaved change on one slip, and refuses an incomplete new idea", "[hearing][h5a][gui]") {
    CleanCatalogue clean;
    juce::ScopedJuceInitialiser_GUI gui;
    auto panel = makeMusicalIdeasPanel();
    panel->setSize(1000, 700);
    auto* list = childrenOf<juce::ListBox>(*panel).at(0);
    list->selectRow(0);
    fields(*panel)[1]->setText("Changed but not saved.", true);
    list->selectRow(1);                                                           // one slip: kept, and warned
    CHECK(has(labels(*panel), "You have unsaved changes to \"The sigh (pianto)\". Save them, or click again"));
    CHECK(fields(*panel)[1]->getText() == "Changed but not saved.");
    list->selectRow(1);                                                           // the second click discards
    CHECK(fields(*panel)[0]->getText() == "The lament bass (descending tetrachord)");
    button(*panel, "New Idea")->onClick();
    fields(*panel)[0]->setText("My idea", true);
    button(*panel, "Save")->onClick();
    CHECK(has(labels(*panel), "An idea needs a description (what it is)."));
    CHECK(load().size() == 30);
    fields(*panel)[1]->setText("A held breath, then everyone at once.", true);
    fields(*panel)[2]->setText("A full bar of silence before the last chorus.", true);
    button(*panel, "Save")->onClick();
    const auto all = load();
    REQUIRE(all.size() == 31);
    CHECK(all.back().addedBy == "the person");
    CHECK(all.back().status == "checked");                                        // the person's own idea is their word
}

namespace {
double luminance(juce::Colour c) {
    const auto ch = [](juce::uint8 v) { const double s = v / 255.0; return s <= 0.03928 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4); };
    return 0.2126 * ch(c.getRed()) + 0.7152 * ch(c.getGreen()) + 0.0722 * ch(c.getBlue());
}
double contrastIn(const juce::Image& shot, juce::Rectangle<int> area, juce::Colour ink) {
    std::map<juce::uint32, int> counts;
    for (int y = area.getY(); y < area.getBottom(); ++y)
        for (int x = area.getX(); x < area.getRight(); ++x) ++counts[shot.getPixelAt(x, y).getARGB()];
    const auto ground = juce::Colour(std::max_element(counts.begin(), counts.end(),
        [](const auto& a, const auto& b) { return a.second < b.second; })->first);
    const double a = luminance(ink), b = luminance(ground);
    return (std::max(a, b) + 0.05) / (std::min(a, b) + 0.05);
}
} // namespace

TEST_CASE("H5a: the window's words read at 4.5:1 or better in all five skins, at full size", "[hearing][h5a][gui]") {
    CleanCatalogue clean;
    juce::ScopedJuceInitialiser_GUI gui;
    for (int f = 0; f < 5; ++f) {
        MetalLookAndFeel laf;
        laf.setFinish(static_cast<FinishId>(f));
        auto panel = makeMusicalIdeasPanel();
        panel->setLookAndFeel(&laf);
        panel->setSize(1000, 700);
        const auto& finish = finishFor(static_cast<FinishId>(f));
        INFO(finish.name);
        const auto shot = panel->createComponentSnapshot(panel->getLocalBounds());
        for (auto* label : childrenOf<juce::Label>(*panel)) {
            if (label->getText().isEmpty()) continue;
            CHECK(label->getMinimumHorizontalScale() == 1.0f);
            CHECK(label->getFont().getHeight() >= 16.0f);
            CHECK(contrastIn(shot, label->getBounds(), finish.ink) >= 4.5);
        }
        for (auto* e : fields(*panel)) CHECK(contrastIn(shot, e->getBounds().reduced(3), finish.ink) >= 4.5);
        const auto png = juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp/h5a_ideas_" + juce::String(finish.name) + ".png");
        png.deleteFile();
        juce::FileOutputStream out(png);
        if (out.openedOk()) juce::PNGImageFormat().writeImageToStream(shot, out);
        panel->setLookAndFeel(nullptr);
    }
}
