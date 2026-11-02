/**
 * F51 stage 1 — the main window at the sizes the spec names, in every Finish.
 * =============================================================================
 * Two things live here:
 *
 *  1. A check that runs in the suite: at 1024x768, 1280x720 and 1920x1080
 *     (logical pixels), every control Tocco publishes (the same list agents and
 *     Check My Controls press) that is showing must be
 *       - fully inside the window and inside every panel that contains it,
 *       - at least 24x24 pixels (WCAG 2.2 minimum target size), and
 *       - the thing a click at its centre actually lands on (not covered).
 *     A control scrolled out of its scroll area is not "showing" and is skipped.
 *
 *  2. A capture run that does NOT run in the suite (tag [.f51capture]): paints
 *     the real window into PNGs at those sizes, at 100/150/200% scale, in the
 *     Finishes. It writes into docs/, so a person runs it on purpose.
 *
 * WHY a painted snapshot rather than a screen grab: this computer's screen is
 * smaller than 1920x1080, and changing Windows' display scale would change
 * Sowily's desktop. The snapshot runs the app's own paint code at the given
 * scale. What it does NOT include: the Windows title bar and Windows' own font
 * rasterisation at that DPI.
 * =============================================================================
 */
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <engine/AudioEngine.h>
#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <ui/Finish.h>
#include <ui/LcdDisplay.h>
#include <ui/MainComponent.h>
#include <ui/MetalLookAndFeel.h>

#include "TestFixtures.h"
#include "MessageDispatchProof.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <sstream>
#include <typeinfo>
#include <string>
#include <vector>

using namespace MusiqueBox;

namespace {

constexpr int kMinTarget = 24;

struct WindowSize { int width; int height; };
const WindowSize kSizes[] = {{1024, 768}, {1280, 720}, {1920, 1080}};

/** A small song so the window paints tracks, regions and a section, as in use. */
void addSong(ProjectState& project, MainComponent& ui)
{
    for (int i = 0; i < 3; ++i) ui.buttonClicked(&ui.getAddTrackButton());
    for (size_t i = 0; i < project.tracks.size(); ++i) {
        Region r;
        r.id = "rgn_" + std::to_string(i);
        r.name = "Part " + std::to_string(i + 1);
        r.type = RegionType::Midi;
        r.startBeat = 4.0 * static_cast<double>(i);
        r.lengthBeats = 8.0;
        project.tracks[i].regions.push_back(r);
    }
    project.sections = {ArrangementSection{"sec_verse", "Verse", 0.0, 8.0}};
}

/** The part of `c` a person can see, in the window's coordinates: its bounds cut
    by every parent that contains it (a scroll area shows only its view). */
juce::Rectangle<int> visiblePart(MainComponent& ui, juce::Component& c, juce::Rectangle<int>& whole)
{
    whole = ui.getLocalArea(&c, c.getLocalBounds());
    auto seen = whole.getIntersection(ui.getLocalBounds());
    for (auto* p = c.getParentComponent(); p != nullptr && p != &ui; p = p->getParentComponent())
        seen = seen.getIntersection(ui.getLocalArea(p, p->getLocalBounds()));
    return seen;
}

/** Every problem found at one size, one line each. Empty = all published controls usable. */
std::vector<std::string> controlProblems(MainComponent& ui, int& checked, int& scrolledAway)
{
    std::vector<std::string> problems;
    for (const auto& [key, control] : ui.publishedControlsForTest()) {
        // The list holds only controls whose whole parent chain is visible; the window
        // is not on the desktop here, so isShowing() would say false for everything.
        if (!control) continue;
        juce::Rectangle<int> whole;
        const auto seen = visiblePart(ui, *control, whole);
        if (seen.isEmpty()) { ++scrolledAway; continue; }
        ++checked;
        std::ostringstream where;
        where << key << " at " << whole.toString().toStdString() << ": ";
        if (seen != whole) problems.push_back(where.str() + "cut off, only " + seen.toString().toStdString() + " is visible");
        if (whole.getWidth() < kMinTarget || whole.getHeight() < kMinTarget)
            problems.push_back(where.str() + "smaller than " + std::to_string(kMinTarget) + "x" + std::to_string(kMinTarget));
        auto* hit = ui.getComponentAt(seen.getCentre());
        if (hit != control && !control->isParentOf(hit))
            problems.push_back(where.str() + "a click at its centre lands on "
                + (hit ? hit->getName().toStdString() + " (" + typeid(*hit).name() + ")" : std::string("nothing")));
    }
    return problems;
}

} // namespace

TEST_CASE("F51 s1 every showing control is inside the window, at least 24x24 and not covered, at three window sizes",
          "[f51][f51s1][gui][layout]")
{
    for (const auto size : kSizes) {
        DYNAMIC_SECTION(size.width << "x" << size.height) {
            ProjectState project; auto engineOwner = TestFixtures::makeEngine(); UndoStack undo(10);
            auto uiOwner = TestFixtures::makeMainComponent(project, *engineOwner, undo);
            auto& ui = *uiOwner;
            ui.getDeviceManager().removeAudioCallback(&ui);
            // A component starts invisible until a window shows it; hit-testing skips
            // invisible components, so without this every click "lands on nothing".
            ui.setVisible(true);
            ui.setSize(size.width, size.height);
            addSong(project, ui);
            ui.resized();

            int checked = 0, scrolledAway = 0;
            const auto problems = controlProblems(ui, checked, scrolledAway);
            std::string listed;
            for (const auto& p : problems) listed += "\n  " + p;
            INFO(checked << " controls checked, " << scrolledAway << " scrolled out of view" << listed);
            CHECK(checked >= 20);
            CHECK(problems.empty());
        }
    }
}

/** F74 minimum-window regression. Cost: one fixture, no files/audio rendering.
 * A selected dock must remain reachable at the app's declared 800x600 minimum.
 */
TEST_CASE("F74 minimum window keeps selected Loops and Mixer reachable", "[f74][gui][layout]") {
    ProjectState project; auto engine = TestFixtures::makeEngine(); UndoStack undo(10);
    auto owner = TestFixtures::makeMainComponent(project, *engine, undo);
    auto& ui = *owner;
    ui.getDeviceManager().removeAudioCallback(&ui);
    ui.setVisible(true);
    ui.setSize(800, 600);
    addSong(project, ui);
    if (!ui.isLoopBrowserVisible()) ui.buttonClicked(&ui.getLoopBrowserButton());
    ui.resized();
    REQUIRE(ui.getLoopBrowserPanel() != nullptr);
    CHECK(ui.getLoopBrowserPanel()->isVisible());
    CHECK(ui.getLocalBounds().contains(ui.getLoopBrowserPanel()->getBounds()));
    ui.buttonClicked(&ui.getMixerToggleButtonForTest());
    REQUIRE(ui.getMixerPanelForTest() != nullptr);
    CHECK(ui.getMixerPanelForTest()->isVisible());
    CHECK(ui.getLocalBounds().contains(ui.getMixerPanelForTest()->getBounds()));
    // At this width the remaining toolbar actions live in the real drawer.
    ui.getOverflowButtonForTest().triggerClick();
    pumpProofMessages(30);
    int checked = 0, scrolledAway = 0;
    const auto problems = controlProblems(ui, checked, scrolledAway);
    std::string details;
    for (const auto& problem : problems) details += problem + "\n";
    INFO(details);
    CHECK(checked >= 20);
    CHECK(problems.empty());
}

/** One failed import per section; no recording or disk writes. The production
 * dialog must release its modal state on dismissal and on owner destruction. */
TEST_CASE("F74 import errors release focus and cannot outlive their song window", "[f74][gui][accessibility]") {
    ProjectState project; auto engine = TestFixtures::makeEngine(); UndoStack undo(10);
    auto owner = TestFixtures::makeMainComponent(project, *engine, undo);
    owner->getDeviceManager().removeAudioCallback(owner.get());
    owner->setTopLeftPosition(-4000, -4000);
    owner->addToDesktop(juce::ComponentPeer::windowIsTemporary);
    owner->setVisible(true);
    owner->setSize(800, 600);
    const auto missing = juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getChildFile(juce::Uuid().toString() + ".wav");
    REQUIRE_FALSE(missing.exists());
    owner->filesDropped({missing.getFullPathName()}, 300, 200);
    CHECK(project.tracks.empty());

    SECTION("Dismissal restores useful focus") {
        pumpProofMessages(50);
        auto* alert = dynamic_cast<juce::AlertWindow*>(juce::Component::getCurrentlyModalComponent());
        REQUIRE(alert != nullptr);
        REQUIRE(alert->getName() == "Import Failed");
        alert->triggerButtonClick("OK");
        pumpProofMessages(50);
        CHECK(juce::Component::getCurrentlyModalComponent() == nullptr);
        CHECK(owner->hasKeyboardFocus(true));
    }
    SECTION("Escape restores useful focus") {
        pumpProofMessages(50);
        auto* alert = dynamic_cast<juce::AlertWindow*>(juce::Component::getCurrentlyModalComponent());
        REQUIRE(alert != nullptr);
        REQUIRE(static_cast<juce::Component*>(alert)->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)));
        pumpProofMessages(50);
        CHECK(juce::Component::getCurrentlyModalComponent() == nullptr);
        CHECK(owner->hasKeyboardFocus(true));
    }
    SECTION("Window close restores useful focus") {
        pumpProofMessages(50);
        auto* alert = dynamic_cast<juce::AlertWindow*>(juce::Component::getCurrentlyModalComponent());
        REQUIRE(alert != nullptr);
        static_cast<juce::Component*>(alert)->userTriedToCloseWindow();
        pumpProofMessages(50);
        CHECK(juce::Component::getCurrentlyModalComponent() == nullptr);
        CHECK(owner->hasKeyboardFocus(true));
    }
    SECTION("A queued alert dies with its owner") {
        owner.reset();
        pumpProofMessages(50);
        CHECK(juce::Component::getCurrentlyModalComponent() == nullptr);
    }
    SECTION("A visible alert dies with its owner") {
        pumpProofMessages(50);
        REQUIRE(juce::Component::getCurrentlyModalComponent() != nullptr);
        owner.reset();
        pumpProofMessages(50);
        CHECK(juce::Component::getCurrentlyModalComponent() == nullptr);
    }
}

TEST_CASE("R30 s5 capture every Finish at every supported size and painted scale", "[.f51capture][.r30s5capture]")
{
    const auto folder = juce::File::getCurrentWorkingDirectory()
        .getChildFile("docs/superpowers/milestones/f51-captures/2026-09-20-r30-stage5-painted-matrix");
    REQUIRE(folder.createDirectory());

    const auto capture = [&](WindowSize size, float scale, FinishId finish) {
        ProjectState project; auto engineOwner = TestFixtures::makeEngine(); UndoStack undo(10);
        auto uiOwner = TestFixtures::makeMainComponent(project, *engineOwner, undo);
        auto& ui = *uiOwner;
        ui.getDeviceManager().removeAudioCallback(&ui);
        ui.setSize(size.width, size.height);
        addSong(project, ui);
        ui.setFinishForTest(finish);
        ui.resized();
        const auto image = ui.createComponentSnapshot(ui.getLocalBounds(), true, scale);
        const auto name = juce::String(size.width) + "x" + juce::String(size.height) + "-at-"
            + juce::String(juce::roundToInt(scale * 100.0f)) + "pct-"
            + juce::String(finishFor(finish).name).removeCharacters(" ").toLowerCase() + ".png";
        const auto png = folder.getChildFile(name);
        png.deleteFile();
        juce::FileOutputStream out(png);
        REQUIRE(out.openedOk());
        REQUIRE(juce::PNGImageFormat().writeImageToStream(image, out));
        // The PNG's pixel size is the logical size times the scale.
        CHECK(image.getWidth() == juce::roundToInt(size.width * scale));
    };

    for (const auto size : kSizes)
        for (int f = 0; f < 5; ++f) capture(size, 1.0f, static_cast<FinishId>(f));
    for (const auto scale : {1.5f, 2.0f})
        for (int f = 0; f < 5; ++f) capture({1280, 720}, scale, static_cast<FinishId>(f));
}

TEST_CASE("R30 s5 accessibility exposes names values and checked states for core controls",
          "[r30][r30s5][f51][accessibility]")
{
    ProjectState project; auto engineOwner = TestFixtures::makeEngine(); UndoStack undo(10);
    auto uiOwner = TestFixtures::makeMainComponent(project, *engineOwner, undo);
    auto& ui = *uiOwner;
    ui.getDeviceManager().removeAudioCallback(&ui);
    // JUCE creates native accessibility peers only for components attached to
    // a desktop window. Keep the proof window off-screen so the governed suite
    // exercises the Windows accessibility path without flashing over the user.
    ui.setTopLeftPosition(-4000, -4000);
    ui.addToDesktop(juce::ComponentPeer::windowIsTemporary);
    ui.setVisible(true);
    ui.setSize(1280, 720);
    addSong(project, ui);
    ui.resized();

    const auto controls = ui.publishedControlsForTest();
    const auto requireNamed = [&](const std::string& key, const juce::String& expected) {
        const auto found = controls.find(key);
        REQUIRE(found != controls.end());
        REQUIRE(found->second != nullptr);
        auto* handler = found->second->getAccessibilityHandler();
        REQUIRE(handler != nullptr);
        INFO(key << " exposed as '" << handler->getTitle() << "'");
        INFO("Blocking modal: " << (juce::Component::getCurrentlyModalComponent()
            ? juce::Component::getCurrentlyModalComponent()->getName().toStdString() : "none"));
        CHECK(handler->getTitle() == expected);
        CHECK_FALSE(handler->isIgnored());
        CHECK(handler->getCurrentState().isFocusable());
    };

    requireNamed("play_btn", "Play");
    requireNamed("stop_btn", "Stop");
    requireNamed("record_btn", "Record audio or MIDI");
    requireNamed("track.trk_1.mute", "MIDI Track 1 mute");
    requireNamed("track.trk_1.solo", "MIDI Track 1 solo");
    requireNamed("track.trk_1.gain", "MIDI Track 1 volume in decibels");

    auto* tempo = controls.at("tempo_slider")->getAccessibilityHandler();
    REQUIRE(tempo != nullptr);
    REQUIRE(tempo->getValueInterface() != nullptr);
    CHECK(tempo->getValueInterface()->getCurrentValue() == Catch::Approx(project.bpm));
    const auto tempoRange = tempo->getValueInterface()->getRange();
    REQUIRE(tempoRange.isValid());
    CHECK(tempoRange.getMinimumValue() == Catch::Approx(20.0));
    CHECK(tempoRange.getMaximumValue() == Catch::Approx(300.0));

    auto* metronome = controls.at("metronome_btn")->getAccessibilityHandler();
    REQUIRE(metronome != nullptr);
    CHECK(metronome->getCurrentState().isCheckable());
    CHECK_FALSE(metronome->getCurrentState().isChecked());
    ui.buttonClicked(&ui.getMetronomeButton());
    CHECK(metronome->getCurrentState().isChecked());
    ui.removeFromDesktop();
}

TEST_CASE("R30 s5 keyboard Escape clears transient modes and Finish Song opens its real picker",
          "[r30][r30s5][f51][gui]")
{
    ProjectState project; auto engineOwner = TestFixtures::makeEngine(); UndoStack undo(10);
    auto uiOwner = TestFixtures::makeMainComponent(project, *engineOwner, undo);
    auto& ui = *uiOwner;
    ui.getDeviceManager().removeAudioCallback(&ui);
    ui.setVisible(true);
    ui.setSize(1280, 720);

    ui.toggleAutomationMode(true);
    REQUIRE(ui.isAutomationModeActive());
    REQUIRE(ui.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)));
    CHECK_FALSE(ui.isAutomationModeActive());

    ui.setRangeEditMode(RangeEditMode::Cycle);
    REQUIRE(ui.getRangeEditMode() == RangeEditMode::Cycle);
    REQUIRE(ui.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)));
    CHECK(ui.getRangeEditMode() == RangeEditMode::None);

    REQUIRE_FALSE(ui.isFileChooserOpenForTest());
    ui.invokeMenuActionForTest(0, AppMenuBarModel::kFileFinishSong);
    CHECK(ui.isFileChooserOpenForTest());
}

TEST_CASE("R30 s5 the Snap icon never paints underneath its label",
          "[r30][r30s5][f51][gui][finish]")
{
    MetalLookAndFeel lnf;
    juce::ComboBox snap;
    snap.getProperties().set("isSnap", true);
    snap.addItem("Snap: Beat", 1);
    snap.setSelectedId(1);
    snap.setLookAndFeel(&lnf);

    for (const int width : {80, 100, 120}) {
        DYNAMIC_SECTION(width << " px") {
            snap.setSize(width, 28);
            auto* label = dynamic_cast<juce::Label*>(snap.getChildComponent(0));
            REQUIRE(label != nullptr);
            lnf.positionComboBoxText(snap, *label);
            INFO("label bounds " << label->getBounds().toString());
            CHECK(label->getBounds().getX() == (width >= 120 ? 21 : 1));
            CHECK(label->getText() == "Snap: Beat");
        }
    }
    snap.setLookAndFeel(nullptr);
}

TEST_CASE("F51 s1 the size check can fail: a panel laid over Play is reported as covering it",
          "[f51][f51s1][gui][layout]")
{
    ProjectState project; auto engineOwner = TestFixtures::makeEngine(); UndoStack undo(10);
    auto uiOwner = TestFixtures::makeMainComponent(project, *engineOwner, undo);
    auto& ui = *uiOwner;
    ui.getDeviceManager().removeAudioCallback(&ui);
    ui.setVisible(true);
    ui.setSize(1280, 720);

    juce::Component cover;
    cover.setName("cover");
    ui.addAndMakeVisible(cover);
    cover.setBounds(ui.getLocalArea(&ui.getPlayButton(), ui.getPlayButton().getLocalBounds()).expanded(4));

    int checked = 0, scrolledAway = 0;
    const auto problems = controlProblems(ui, checked, scrolledAway);
    ui.removeChildComponent(&cover);
    bool reported = false;
    for (const auto& p : problems)
        if (p.rfind("play_btn", 0) == 0 && p.find("lands on cover") != std::string::npos) reported = true;
    CHECK(reported);
}

namespace {
juce::File repoRootForSource()
{
    juce::File dir = juce::File::getCurrentWorkingDirectory();
    for (int hop = 0; hop < 5 && dir.exists(); ++hop) {
        if (dir.getChildFile("src").getChildFile("ui").getChildFile("MainComponent.cpp").existsAsFile()) return dir;
        dir = dir.getParentDirectory();
    }
    return juce::File::getCurrentWorkingDirectory();
}

/** Every string literal in `text` that holds a byte above 127 and is NOT the
    argument of juce::String::fromUTF8(...), as "line: literal start". */
std::vector<std::string> undecodedLiterals(const juce::String& text)
{
    std::vector<std::string> found;
    const auto lines = juce::StringArray::fromLines(text);
    for (int n = 0; n < lines.size(); ++n) {
        const std::string line = lines[n].toStdString();
        const auto trimmed = lines[n].trimStart();
        if (trimmed.startsWith("//") || trimmed.startsWith("*") || trimmed.startsWith("/*")) continue;
        for (size_t open = line.find('"'); open != std::string::npos; ) {
            if (open > 0 && line[open - 1] == '\'') { open = line.find('"', open + 1); continue; }  // '"' char
            size_t close = open + 1;
            bool wide = false;
            while (close < line.size() && line[close] != '"') {
                if (line[close] == '\\') ++close;
                else if (static_cast<unsigned char>(line[close]) > 127) wide = true;
                ++close;
            }
            if (close >= line.size()) break;
            const bool wrapped = open >= 9 && line.compare(open - 9, 9, "fromUTF8(") == 0;
            if (wide && !wrapped) found.push_back(std::to_string(n + 1) + ": " + line.substr(open, 40));
            open = line.find('"', close + 1);
        }
    }
    return found;
}
} // namespace

// A literal like "No voices — guest not started" handed straight to juce::String
// is read as ASCII, so the dash painted as "â☐☐" (F51 s1 captures, 2026-09-16).
// Any non-ASCII text in the UI must go through juce::String::fromUTF8(...).
TEST_CASE("F51 s1 no UI string literal with non-ASCII text skips UTF-8 decoding", "[f51][f51s1][source]")
{
    // The rule can fail: a bare literal is caught, a wrapped one is not.
    CHECK(undecodedLiterals(juce::String::fromUTF8("x.setText(\"a \xe2\x80\x94 b\");")).size() == 1);
    CHECK(undecodedLiterals(juce::String::fromUTF8("x.setText(juce::String::fromUTF8(\"a \xe2\x80\x94 b\"));")).empty());

    const auto ui = repoRootForSource().getChildFile("src").getChildFile("ui");
    REQUIRE(ui.isDirectory());
    std::string listed;
    int files = 0;
    for (const auto& entry : juce::RangedDirectoryIterator(ui, true, "*.cpp;*.h;*.inc")) {
        ++files;
        for (const auto& hit : undecodedLiterals(entry.getFile().loadFileAsString()))
            listed += "\n  " + entry.getFile().getFileName().toStdString() + ":" + hit;
    }
    INFO(files << " files read" << listed);
    CHECK(files > 20);
    CHECK(listed.empty());
}

// The ruler went dark in every light Finish as soon as a song had a track
// (2026-09-16 s1 notes §2.2). Cause: a cached metal panel is pasted with
// drawImageAt, and JUCE pastes an image at the opacity of the LAST colour set.
// The arrange paint left that at 18% (a pixel watch on 2026-09-17 caught the
// ruler image drawn with fill 2E6D757E), so the metal was pasted almost
// invisibly over the dark well. An empty song hid it because the
// "No tracks" hint sets an opaque colour just before the ruler is drawn.
namespace {
/** Median brightness (0-255) along row y from x 700 to 1100; the median ignores tick marks and numbers. */
int medianRowBrightness(const juce::Image& img, int y)
{
    std::vector<int> v;
    for (int x = 700; x < 1100; ++x) {
        const auto c = img.getPixelAt(x, y);
        v.push_back((c.getRed() * 3 + c.getGreen() * 6 + c.getBlue()) / 10);
    }
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}
} // namespace

TEST_CASE("F51 s1 a cached metal panel paints at full strength whatever colour was set before it",
          "[f51][f51s1][gui][finish]")
{
    MetalLookAndFeel lnf;
    const auto paintAfter = [&](juce::Colour previous) {
        juce::Image img(juce::Image::ARGB, 64, 30, true);
        {
            // Scoped: the Graphics must finish (and flush) before a pixel is read back.
            juce::Graphics g(img);
            g.fillAll(juce::Colour(0xff17191c));
            g.setColour(previous);
            lnf.paintCachedPanel(g, {0, 0, 64, 30}, false, 0.0f);
        }
        return img.getPixelAt(32, 15);
    };
    const auto afterOpaque = paintAfter(juce::Colours::white);
    const auto afterFaint = paintAfter(juce::Colours::white.withAlpha(0.04f));
    INFO("after an opaque colour " << afterOpaque.toString() << ", after a 4% colour " << afterFaint.toString());
    CHECK(afterFaint == afterOpaque);
}

TEST_CASE("F51 s1 the ruler stays light metal in Steel once the song has a track",
          "[f51][f51s1][gui][finish]")
{
    ProjectState project; auto engineOwner = TestFixtures::makeEngine(); UndoStack undo(10);
    auto uiOwner = TestFixtures::makeMainComponent(project, *engineOwner, undo);
    auto& ui = *uiOwner;
    ui.getDeviceManager().removeAudioCallback(&ui);
    ui.setSize(1280, 720);
    ui.setFinishForTest(FinishId::Steel);
    ui.resized();
    const int rulerRow = static_cast<int>(ui.getTopBarHeight()) + 25;
    const auto rulerBrightness = [&] {
        return medianRowBrightness(ui.createComponentSnapshot(ui.getLocalBounds(), true, 1.0f), rulerRow);
    };
    const int empty = rulerBrightness();
    ui.buttonClicked(&ui.getAddTrackButton());
    ui.resized();
    const int withTrack = rulerBrightness();
    INFO("ruler brightness: empty song " << empty << ", one track " << withTrack
         << " (the arrange well #17191C is about 24)");
    // Steel's metal is a light grey; 2026-09-16 measured 189 empty and 31 with a track.
    CHECK(empty > 150);
    CHECK(std::abs(withTrack - empty) <= 4);
}

namespace {
double relativeLuminance(juce::Colour c)
{
    const auto channel = [](juce::uint8 v) {
        const double s = v / 255.0;
        return s <= 0.03928 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * channel(c.getRed()) + 0.7152 * channel(c.getGreen()) + 0.0722 * channel(c.getBlue());
}

/** WCAG contrast of the colour the text is DRAWN in against the colour most painted
    in its area (its background). WCAG compares colours, not pixels: anti-aliased thin
    glyphs never reach their full colour (the slider numbers' best pixel is 3.7-4.2:1
    while their colour pair passes), so a best-pixel ratio would under-report. */
double textContrast(const juce::Image& img, juce::Rectangle<int> area, juce::Colour textColour)
{
    std::map<juce::uint32, int> counts;
    for (int y = area.getY(); y < area.getBottom(); ++y)
        for (int x = area.getX(); x < area.getRight(); ++x) ++counts[img.getPixelAt(x, y).getARGB()];
    const auto background = juce::Colour(std::max_element(counts.begin(), counts.end(),
        [](const auto& a, const auto& b) { return a.second < b.second; })->first);
    const double lb = relativeLuminance(background);
    const double lt = relativeLuminance(textColour);
    return (std::max(lt, lb) + 0.05) / (std::min(lt, lb) + 0.05);
}
} // namespace

// Text in a Finish's ink lands on every band of that Finish's metal as panels grow
// and shrink, so the ink must read on ALL four gradient stops, not just the
// average. Steel's ink measured 4.24:1 on its darkest band (2026-09-17), which is
// where the Voice Selection caption and the old slider numbers sat.
TEST_CASE("F51 s1 every Finish's ink reads at 4.5:1 or better on each of its metal stops",
          "[f51][f51s1][finish]")
{
    for (int f = 0; f < 5; ++f) {
        const auto& finish = finishFor(static_cast<FinishId>(f));
        const juce::Colour stops[] = {finish.a, finish.b, finish.c, finish.d};
        for (int s = 0; s < 4; ++s) {
            const double li = relativeLuminance(finish.ink), ls = relativeLuminance(stops[s]);
            const double ratio = (std::max(li, ls) + 0.05) / (std::min(li, ls) + 0.05);
            INFO(finish.name << " ink " << finish.ink.toDisplayString(false) << " on stop " << "abcd"[s]
                 << " " << stops[s].toDisplayString(false) << ": " << ratio << ":1");
            CHECK(ratio >= 4.5);
        }
    }
}
// Repairing the ruler also repaired the left column's metal, which had been
// pasted at 18% too. White sidebar text that was readable on the accidental dark
// measured 1.4-1.7:1 on the real light metal (2026-09-17 captures).
TEST_CASE("F51 s1 the Voice Selection caption reads at 4.5:1 or better in every Finish",
          "[f51][f51s1][gui][finish]")
{
    for (int f = 0; f < 5; ++f) {
        const auto finish = static_cast<FinishId>(f);
        DYNAMIC_SECTION(finishFor(finish).name) {
            ProjectState project; auto engineOwner = TestFixtures::makeEngine(); UndoStack undo(10);
            auto uiOwner = TestFixtures::makeMainComponent(project, *engineOwner, undo);
            auto& ui = *uiOwner;
            ui.getDeviceManager().removeAudioCallback(&ui);
            ui.setSize(1280, 720);
            ui.setFinishForTest(finish);
            ui.buttonClicked(&ui.getAddTrackButton());
            ui.resized();
            const auto snap = ui.createComponentSnapshot(ui.getLocalBounds(), true, 1.0f);

            juce::Label* caption = nullptr;
            for (auto* child : ui.getChildren())
                if (auto* label = dynamic_cast<juce::Label*>(child))
                    if (label->isVisible() && label->getText() == "Voice Selection") caption = label;
            REQUIRE(caption != nullptr);
            const double ratio = textContrast(snap, ui.getLocalArea(caption, caption->getLocalBounds()),
                                              caption->findColour(juce::Label::textColourId));
            INFO("Voice Selection contrast " << ratio << ":1");
            CHECK(ratio >= 4.5);
        }
    }
}

// Sowily, 2026-09-17, on the tempo and driver-trim bars in the left column: "too
// much real estate for too little benefit ... a placeholder until something better
// looking came along." Tempo is now dragged on the LCD's BPM digits; driver trim is
// under Options; the column gives the space back to the track tiles.
namespace {
struct Window {
    ProjectState project;
    std::unique_ptr<AudioEngine> engine = TestFixtures::makeEngine();
    UndoStack undo{10};
    std::unique_ptr<MainComponent> ui;
    explicit Window(int width = 1280, int height = 720) {
        project.bpm = 120.0;
        ui = TestFixtures::makeMainComponent(project, *engine, undo);
        ui->getDeviceManager().removeAudioCallback(ui.get());
        ui->setVisible(true);
        ui->setSize(width, height);
        ui->resized();
    }
};
} // namespace

TEST_CASE("F51 s1 the tempo control sits exactly on the LCD's BPM digits at every window size",
          "[f51][f51s1][gui][layout]")
{
    for (const auto size : kSizes) {
        DYNAMIC_SECTION(size.width << "x" << size.height) {
            Window w(size.width, size.height);
            auto& tempo = w.ui->getTempoSlider();
            auto* lcd = dynamic_cast<LcdDisplay*>(tempo.getParentComponent());
            REQUIRE(lcd != nullptr);
            CHECK(tempo.getBounds() == lcd->bpmArea().getSmallestIntegerContainer());
            CHECK(tempo.isVisible());
            // Nothing of the old bars is left showing in the window itself.
            for (auto* child : w.ui->getChildren()) {
                CHECK(child != &w.ui->getManualLatencySlider());
                if (auto* label = dynamic_cast<juce::Label*>(child))
                    CHECK_FALSE((label->isVisible() && label->getText().endsWith("Beats")));
            }
        }
    }
}

TEST_CASE("F51 s1 dragging the BPM digits changes tempo as one Undo step; a still click changes nothing",
          "[f51][f51s1][gui]")
{
    Window w;
    auto& tempo = w.ui->getTempoSlider();
    const auto centre = tempo.getLocalBounds().getCentre().toFloat();
    const auto source = juce::Desktop::getInstance().getMainMouseSource();
    const auto now = juce::Time::getCurrentTime();
    const auto gesture = [&](juce::Point<float> to) {
        tempo.mouseDown({source, centre, juce::ModifierKeys::leftButtonModifier, 1.0f, 0, 0, 0, 0, &tempo, &tempo, now, centre, now, 1, false});
        tempo.mouseDrag({source, to, juce::ModifierKeys::leftButtonModifier, 1.0f, 0, 0, 0, 0, &tempo, &tempo, now, centre, now, 1, to != centre});
        tempo.mouseUp({source, to, juce::ModifierKeys::noModifiers, 1.0f, 0, 0, 0, 0, &tempo, &tempo, now, centre, now, 1, to != centre});
    };

    const bool couldUndoBefore = w.undo.canUndo();
    gesture(centre);                                  // a click, no movement
    CHECK(w.project.bpm == Catch::Approx(120.0));
    CHECK(w.undo.canUndo() == couldUndoBefore);

    gesture(centre.translated(0.0f, -20.0f));         // 20 px up = +10 BPM at half a BPM per pixel
    CHECK(w.project.bpm == Catch::Approx(130.0).margin(0.05));
    REQUIRE(w.undo.canUndo());
    w.undo.undo(w.project);
    CHECK(w.project.bpm == Catch::Approx(120.0).margin(0.05));
}
