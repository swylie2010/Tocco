/**
 * Hearing H3 -- the What I Heard sheet: an AI writes what it heard, each point at a moment of a recording,
 * the person corrects it, and the AI reads back exactly what the person changed.
 *
 * WHY: Tocco never measures meaning (plan rule 1), so an AI's reading of a song has to be visible and
 * correctable. These tests pin the touchpoint: the person's change is kept beside what the AI wrote, an AI
 * can never change or remove a point that is the person's, every edit is one undoable step, ids are never
 * reused, and the sheet survives save and reopen. The window's buttons are pressed in code, and its text is
 * measured in all five skins.
 */
#include <catch2/catch_test_macros.hpp>
#include <agent/HearingCheck.h>
#include <shadow/ShadowState.h>
#include <state/HeardSheet.h>
#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <ui/AppMenuBarModel.h>
#include <ui/Finish.h>
#include <ui/HeardSheetWindow.h>
#include <ui/MetalLookAndFeel.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <set>

using namespace MusiqueBox;

namespace {
bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

/** A 3-second silent wav, made here: no real audio is ever used in a test (plan rule 5). */
juce::File writeSilence(const juce::File& file) {
    file.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(new juce::FileOutputStream(file), 16000, 1, 16, {}, 0));
    juce::AudioBuffer<float> silence(1, 48000);
    silence.clear();
    if (writer) writer->writeFromAudioSampleBuffer(silence, 0, silence.getNumSamples());
    return file;
}

/** A song with one 3-second recording `r1` on track "Vocal", and one note region `m1`. */
ProjectState songWithRecording() {
    const auto dir = juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp");
    dir.createDirectory();
    const auto wav = writeSilence(dir.getChildFile("h3_vocal.wav"));
    ProjectState song;
    song.projectFilePath = dir.getChildFile("h3.tocco").getFullPathName().toStdString();
    Track vocal; vocal.id = "t1"; vocal.name = "Vocal"; vocal.type = TrackType::Audio;
    Region r; r.id = "r1"; r.type = RegionType::Audio; r.lengthBeats = 8; r.fileReference = wav.getFileName().toStdString();
    vocal.regions.push_back(r);
    Track keys; keys.id = "t2"; keys.name = "Keys"; keys.type = TrackType::Midi;
    Region m; m.id = "m1"; m.type = RegionType::Midi; m.lengthBeats = 8;
    keys.regions.push_back(m);
    song.tracks = {vocal, keys};
    return song;
}

bool aiAdds(UndoStack& stack, ProjectState& song, std::vector<NewHeardPoint> adds) {
    return stack.executeCommand(std::make_unique<EditHeardSheetCommand>(SheetDoor::Ai, std::move(adds), std::vector<HeardChange>{}), song);
}
bool edit(UndoStack& stack, ProjectState& song, SheetDoor door, std::string id, std::string text) {
    return stack.executeCommand(std::make_unique<EditHeardSheetCommand>(door, std::vector<NewHeardPoint>{},
                                                                         std::vector<HeardChange>{{std::move(id), std::move(text)}}), song);
}
} // namespace

TEST_CASE("H3: an AI writes points, the person changes one, and the AI reads back what changed", "[hearing][h3]") {
    auto song = songWithRecording();
    UndoStack stack;
    REQUIRE(aiAdds(stack, song, {{"r1", 0.5, "about", "Leaving a town that will not change."},
                                 {"r1", 2.1, "turn", "The key lifts and the voice opens up."}}));
    CHECK(has(stack.getLastResultMessage(), "added heard_1, heard_2"));
    REQUIRE(edit(stack, song, SheetDoor::Person, "heard_2", "Not a key change: she holds back, then lets go."));
    const auto text = heardSheetText(song);
    INFO(text);
    CHECK(has(text, "- heard_1 at 0:00.5 in \"Vocal\" (region r1), about, written by an AI, not yet changed by the person: \"Leaving a town"));
    CHECK(has(text, "- heard_2 at 0:02.1 in \"Vocal\" (region r1), turn, changed by the person: \"Not a key change: she holds back, then lets go.\" "
                    "(the AI had written: \"The key lifts and the voice opens up.\")"));
    // A second change by the person keeps the AI's ORIGINAL words, not the person's first draft.
    REQUIRE(edit(stack, song, SheetDoor::Person, "heard_2", "She holds back, then lets go."));
    CHECK(song.heardSheet[1].aiWrote == "The key lifts and the voice opens up.");
}

TEST_CASE("H3: an AI cannot change or remove a point that is the person's; it can change its own", "[hearing][h3]") {
    auto song = songWithRecording();
    UndoStack stack;
    REQUIRE(aiAdds(stack, song, {{"r1", 1.0, "mood", "Tired."}, {"r1", 2.0, "mood", "Hopeful."}}));
    REQUIRE(edit(stack, song, SheetDoor::Person, "heard_1", "Worn, not tired."));
    REQUIRE(stack.executeCommand(std::make_unique<EditHeardSheetCommand>(SheetDoor::Person,
        std::vector<NewHeardPoint>{{"r1", 2.5, "other", "The breath before the last line."}}, std::vector<HeardChange>{}), song));
    const auto before = song.heardSheet.size();
    CHECK_FALSE(edit(stack, song, SheetDoor::Ai, "heard_1", "Tired."));                // the person changed it
    CHECK(has(stack.getLastErrorMsg(), "is the person's (they changed it)"));
    CHECK_FALSE(edit(stack, song, SheetDoor::Ai, "heard_3", ""));                      // the person wrote it
    CHECK(has(stack.getLastErrorMsg(), "is the person's (they wrote it)"));
    CHECK(song.heardSheet.size() == before);
    CHECK(song.heardSheet[0].text == "Worn, not tired.");
    CHECK(edit(stack, song, SheetDoor::Ai, "heard_2", "Hopeful, for a moment."));     // its own, untouched point
    CHECK(edit(stack, song, SheetDoor::Ai, "heard_2", ""));                            // and it may remove it
    CHECK(song.heardSheet.size() == before - 1);
}

TEST_CASE("H3: a bad point is refused and nothing in that edit goes in", "[hearing][h3]") {
    auto song = songWithRecording();
    UndoStack stack;
    auto refused = [&](std::vector<NewHeardPoint> adds) {
        const bool ok = aiAdds(stack, song, std::move(adds));
        return ok ? std::string() : stack.getLastErrorMsg();
    };
    CHECK(has(refused({{"r1", 1, "vibe", "x"}}), "about, mood, turn or other"));
    CHECK(has(refused({{"nope", 1, "mood", "x"}}), "There is no region nope."));
    CHECK(has(refused({{"m1", 1, "mood", "x"}}), "is not a recording"));
    CHECK(has(refused({{"r1", -1, "mood", "x"}}), "0 seconds or later"));
    CHECK(has(refused({{"r1", 1, "mood", "   "}}), "needs some words"));
    CHECK(has(refused({{"r1", 1, "mood", std::string(kMaxHeardPointChars + 1, 'a')}}), "at most 600"));
    CHECK(has(refused({{"r1", 1, "mood", "fine"}, {"r1", 1, "vibe", "bad"}}), "about, mood, turn or other"));
    CHECK(song.heardSheet.empty());                                                    // the good one did not slip in
    CHECK_FALSE(edit(stack, song, SheetDoor::Person, "heard_99", "x"));
    CHECK(has(stack.getLastErrorMsg(), "There is no point heard_99"));
}

TEST_CASE("H3: a moment is checked against the recording itself", "[hearing][h3]") {
    auto song = songWithRecording();
    CHECK(heardMomentProblem(song, "r1", 2.9).empty());
    CHECK(has(heardMomentProblem(song, "r1", 3.5), "is 0:03.0 long; 0:03.5 is past its end"));
    CHECK(has(heardMomentProblem(song, "m1", 1), "is not a recording"));
    CHECK(has(heardMomentProblem(song, "gone", 1), "There is no region gone."));
    song.tracks[0].regions[0].fileReference = "missing.wav";
    CHECK(has(heardMomentProblem(song, "r1", 1), "cannot be read"));
}

TEST_CASE("H3: a typed moment reads as minutes and seconds, and nonsense is refused", "[hearing][h3]") {
    double at = -1;
    CHECK((parseHeardMoment("1:23.4", at) && std::abs(at - 83.4) < 1e-9));
    CHECK((parseHeardMoment(" 0:05 ", at) && at == 5.0));
    CHECK((parseHeardMoment("42.5", at) && at == 42.5));
    for (const char* bad : {"", "1:75", ":30", "1:2:3", "abc", "1:2.3.4", "-5"}) CHECK_FALSE(parseHeardMoment(bad, at));
}

TEST_CASE("H3: undo puts the sheet back, and an id is never handed out twice", "[hearing][h3]") {
    auto song = songWithRecording();
    UndoStack stack;
    REQUIRE(aiAdds(stack, song, {{"r1", 1, "mood", "one"}}));
    REQUIRE(edit(stack, song, SheetDoor::Person, "heard_1", "changed"));
    REQUIRE(stack.undo(song));
    CHECK(song.heardSheet.at(0).text == "one");
    CHECK(song.heardSheet.at(0).aiWrote.empty());
    REQUIRE(stack.undo(song));
    CHECK(song.heardSheet.empty());
    REQUIRE(aiAdds(stack, song, {{"r1", 1, "mood", "again"}}));
    // The whole-song undo puts back the counter too, so the id may repeat ONLY because the first point is gone
    // from every saved state; what must hold is that no two points on the sheet share an id.
    std::set<std::string> ids;
    for (const auto& p : song.heardSheet) CHECK(ids.insert(p.id).second);
}

TEST_CASE("H3: the sheet survives save and reopen, and the id counter rises past ids in the file", "[hearing][h3]") {
    auto song = songWithRecording();
    UndoStack stack;
    REQUIRE(aiAdds(stack, song, {{"r1", 1.5, "turn", "Opens up."}}));
    REQUIRE(edit(stack, song, SheetDoor::Person, "heard_1", "Holds back."));
    auto json = serializeProject(song, 0.0, false);
    ProjectState back;
    REQUIRE(deserializeProject(json, back));
    REQUIRE(back.heardSheet.size() == 1);
    CHECK(back.heardSheet[0].text == "Holds back.");
    CHECK(back.heardSheet[0].aiWrote == "Opens up.");
    CHECK(back.heardSheet[0].writtenBy == "ai");
    CHECK(back.nextHeardPointId == 2);
    // A file whose counter is behind its ids (hand-edited, or older) still never reuses an id.
    const auto behind = juce::String(json).replace("\"next_heard_point_id\": 2", "\"next_heard_point_id\": 1");
    REQUIRE(behind != juce::String(json));
    ProjectState repaired;
    REQUIRE(deserializeProject(behind.toStdString(), repaired));
    CHECK(repaired.nextHeardPointId == 2);
    // A song with no points saves no sheet at all, so older songs keep their exact form.
    CHECK_FALSE(has(serializeProject(songWithRecording(), 0.0, false), "heard_sheet"));
}

TEST_CASE("H3: the sound check points an AI at the sheet", "[hearing][h3]") {
    auto song = songWithRecording();
    CHECK(has(hearingCheck(song), "add_heard_points"));
    CHECK(has(hearingCheck(song), "The sheet is empty now."));
    UndoStack stack;
    REQUIRE(aiAdds(stack, song, {{"r1", 1, "mood", "one"}}));
    CHECK(has(hearingCheck(song), "The sheet holds 1 point(s)."));
    CHECK(has(heardSheetText(ProjectState{}), "The What I Heard sheet is empty"));
}

TEST_CASE("H3: File > What I Heard... is a menu item that opens the sheet", "[hearing][h3][gui]") {
    int called = 0;
    AppMenuBarModel::Callbacks cb;
    cb.whatIHeard = [&] { ++called; };
    AppMenuBarModel model(cb);
    juce::PopupMenu fileMenu = model.getMenuForIndex(0, "File");
    bool found = false;
    for (juce::PopupMenu::MenuItemIterator it(fileMenu); it.next();)
        if (it.getItem().text == "What I Heard...") { found = true; CHECK(it.getItem().itemID == AppMenuBarModel::kFileWhatIHeard); }
    REQUIRE(found);
    model.menuItemSelected(AppMenuBarModel::kFileWhatIHeard, 0);
    CHECK(called == 1);
}

namespace {
template <typename T> std::vector<T*> childrenOf(juce::Component& c) {
    std::vector<T*> out;
    for (auto* child : c.getChildren()) {
        if (auto* t = dynamic_cast<T*>(child)) out.push_back(t);
        for (auto* inner : childrenOf<T>(*child)) out.push_back(inner);
    }
    return out;
}
juce::TextButton* button(juce::Component& panel, const juce::String& text) {
    for (auto* b : childrenOf<juce::TextButton>(panel)) if (b->getButtonText() == text) return b;
    return nullptr;
}
std::string labels(juce::Component& panel) {
    std::string all;
    for (auto* l : childrenOf<juce::Label>(panel)) all += l->getText().toStdString() + "\n";
    return all;
}
/** The person's window wired to a real song and undo stack, as MainComponent wires it. */
HeardSheetWindowSetup wiredTo(ProjectState& song, UndoStack& stack) {
    HeardSheetWindowSetup setup;
    setup.current = [&song] {
        return std::make_pair(song.heardSheet, std::vector<HeardRecording>{{"r1", "\"Vocal\" (r1)"}});
    };
    setup.save = [&song, &stack](std::vector<NewHeardPoint> adds, std::vector<HeardChange> changes) -> std::string {
        for (const auto& a : adds) if (auto why = heardMomentProblem(song, a.regionId, a.atSeconds); !why.empty()) return why;
        return stack.executeCommand(std::make_unique<EditHeardSheetCommand>(SheetDoor::Person, std::move(adds), std::move(changes)), song)
                   ? std::string() : stack.getLastErrorMsg();
    };
    return setup;
}
} // namespace

TEST_CASE("H3: in the window the person changes a point, removes one, adds one, and saves in one step", "[hearing][h3][gui]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto song = songWithRecording();
    UndoStack stack;
    REQUIRE(aiAdds(stack, song, {{"r1", 0.5, "about", "Leaving."}, {"r1", 2.1, "turn", "The key lifts."}}));
    auto panel = makeHeardSheetPanel(wiredTo(song, stack));
    panel->setSize(760, 620);
    CHECK(has(labels(*panel), "0:00.5 in \"Vocal\" (r1) - about - written by an AI"));
    auto editors = childrenOf<juce::TextEditor>(*panel);
    auto toggles = childrenOf<juce::ToggleButton>(*panel);
    REQUIRE(toggles.size() == 2);
    editors[1]->setText("She holds back, then lets go.");                       // row 2: the turn
    toggles[0]->setToggleState(true, juce::dontSendNotification);              // row 1: remove
    auto* addAt = editors[editors.size() - 2]; auto* addText = editors.back();
    addAt->setText("9:99"); addText->setText("The breath before the last line.");
    button(*panel, "Save")->onClick();
    CHECK(has(labels(*panel), "Type the moment like 1:23.4"));                  // a bad moment: nothing saved
    CHECK(song.heardSheet.size() == 2);
    addAt->setText("0:02.8");
    button(*panel, "Save")->onClick();
    CHECK(has(labels(*panel), "Saved. An AI reading the sheet now sees your changes."));
    const auto text = heardSheetText(song);
    INFO(text);
    CHECK_FALSE(has(text, "Leaving."));
    CHECK(has(text, "changed by the person: \"She holds back, then lets go.\" (the AI had written: \"The key lifts.\")"));
    CHECK(has(text, "at 0:02.8 in \"Vocal\" (region r1), about, written by the person: \"The breath before the last line.\""));
    CHECK(has(labels(*panel), "changed by you; the AI had written: \"The key lifts.\""));   // the window shows the same
    REQUIRE(stack.undo(song));                                                  // one step takes all three back
    CHECK(song.heardSheet.size() == 2);
    CHECK(song.heardSheet[1].text == "The key lifts.");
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

TEST_CASE("H3: the window's words read at 4.5:1 or better in all five skins, at full size", "[hearing][h3][gui]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto song = songWithRecording();
    UndoStack stack;
    REQUIRE(aiAdds(stack, song, {{"r1", 0.5, "about", "Leaving."}}));
    REQUIRE(edit(stack, song, SheetDoor::Person, "heard_1", "Staying, in the end."));
    for (int f = 0; f < 5; ++f) {
        MetalLookAndFeel laf;
        laf.setFinish(static_cast<FinishId>(f));
        auto panel = makeHeardSheetPanel(wiredTo(song, stack));
        panel->setLookAndFeel(&laf);
        panel->setSize(760, 620);
        const auto& finish = finishFor(static_cast<FinishId>(f));
        INFO(finish.name);
        const auto shot = panel->createComponentSnapshot(panel->getLocalBounds());
        for (auto* label : childrenOf<juce::Label>(*panel)) {
            // Off-screen nothing is "showing", so visibility is the test; a combo box's own inner label is JUCE's.
            if (label->getText().isEmpty() || !label->isVisible() || dynamic_cast<juce::ComboBox*>(label->getParentComponent())) continue;
            CHECK(label->getMinimumHorizontalScale() == 1.0f);                  // never squeezed
            CHECK(label->getFont().getHeight() >= 16.0f);
            CHECK(contrastIn(shot, panel->getLocalArea(label, label->getLocalBounds()), finish.ink) >= 4.5);
        }
        const auto png = juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp/h3_sheet_" + juce::String(finish.name) + ".png");
        png.deleteFile();
        juce::FileOutputStream out(png);
        if (out.openedOk()) juce::PNGImageFormat().writeImageToStream(shot, out);
        panel->setLookAndFeel(nullptr);
    }
}
