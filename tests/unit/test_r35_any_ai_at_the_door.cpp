/*
 * test_r35_any_ai_at_the_door.cpp -- Sowily, 2026-11-06: people with "local free models" must be
 * able to connect, and "the coloring of the text in the AI settings was not highly readable."
 *
 * Part one: an app Tocco has never heard of can be added by choosing its settings file. These
 * are OTHER programs' files, so most tests are about what Tocco must refuse to touch.
 * Part two: the Connect an AI window measured in every Finish, by painting it, because white
 * text on JUCE's default light grey dialog (about 1.5:1) passed every check that never rendered.
 * Every test works in a throwaway folder; the real PC's settings are never touched.
 */
#include <catch2/catch_test_macros.hpp>
#include <agent/AiConnections.h>
#include <ui/ConnectAiWindow.h>
#include <ui/MetalLookAndFeel.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <algorithm>
#include <cmath>
#include <map>

using namespace MusiqueBox;

namespace {

/** A throwaway home, removed again at the end. */
struct Home {
    juce::File root;
    AiHome home;
    juce::File connector;

    Home() {
        root = juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("tocco_r35_ai", "");
        home.userProfile = root.getChildFile("Sowily's PC");
        home.appData = home.userProfile.getChildFile("AppData/Roaming");
        home.appData.createDirectory();
        connector = home.userProfile.getChildFile("AppData/Local/Programs/Tocco/tocco-mcp.exe");
    }
    ~Home() { root.deleteRecursively(); }

    juce::File settings(const juce::String& relative, const juce::String& text) {
        const juce::File f = home.userProfile.getChildFile(relative);
        f.getParentDirectory().createDirectory();
        f.replaceWithText(text);
        return f;
    }
    AiApp find(const std::string& id) {
        for (const auto& a : knownAiApps(home)) if (a.id == id) return a;
        FAIL("no app " << id);
        return {};
    }
    AiApp findOther() {
        for (const auto& a : knownAiApps(home)) if (isOtherAiApp(a)) return a;
        FAIL("no added app");
        return {};
    }
    int otherCount() {
        int n = 0;
        for (const auto& a : knownAiApps(home)) n += isOtherAiApp(a) ? 1 : 0;
        return n;
    }
};

juce::var readJson(const juce::File& f) { return juce::JSON::parse(f.loadFileAsString()); }

double luminance(juce::Colour c) {
    const auto channel = [](juce::uint8 v) {
        const double s = v / 255.0;
        return s <= 0.03928 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * channel(c.getRed()) + 0.7152 * channel(c.getGreen()) + 0.0722 * channel(c.getBlue());
}
double ratio(juce::Colour a, juce::Colour b) {
    const double la = luminance(a), lb = luminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

/** The colour painted most often in an area: the background the text actually sits on. */
juce::Colour mostPainted(const juce::Image& img, juce::Rectangle<int> area) {
    std::map<juce::uint32, int> counts;
    for (int y = area.getY(); y < area.getBottom(); ++y)
        for (int x = area.getX(); x < area.getRight(); ++x) ++counts[img.getPixelAt(x, y).getARGB()];
    return juce::Colour(std::max_element(counts.begin(), counts.end(),
        [](const auto& a, const auto& b) { return a.second < b.second; })->first);
}

/** The strongest contrast any painted pixel reaches: catches text faded after its colour was chosen. */
double strongestPixel(const juce::Image& img, juce::Rectangle<int> area, juce::Colour background) {
    double best = 1.0;
    for (int y = area.getY(); y < area.getBottom(); ++y)
        for (int x = area.getX(); x < area.getRight(); ++x) best = std::max(best, ratio(img.getPixelAt(x, y), background));
    return best;
}

void collect(juce::Component& parent, std::vector<juce::Component*>& out) {
    for (auto* child : parent.getChildren()) {
        if (child->isVisible() && !child->getBounds().isEmpty()) out.push_back(child);
        collect(*child, out);
    }
}

} // namespace

TEST_CASE("R35 add: a chosen settings file becomes a row that connects and leaves its other settings alone",
          "[r35][r35_any_ai]") {
    Home h;
    const auto file = h.settings(".chatbox/mcp.json", R"({"theme":"dark","mcpServers":{"mine":{"command":"mine.exe"}}})");
    const auto added = addOtherAiApp(h.home, file);
    INFO(added.sentence);
    REQUIRE(added.ok);

    const AiApp app = h.findOther();
    CHECK(app.name == "chatbox (added by you)");
    CHECK(aiAppPresent(app, h.home));
    CHECK(aiLinkState(app, h.connector) == AiLinkState::NotConnected);
    CHECK(connectAiApp(app, h.connector, h.home).ok);
    const juce::var after = readJson(file);
    CHECK(after["theme"].toString() == "dark");
    CHECK(after["mcpServers"]["mine"]["command"].toString() == "mine.exe");
    CHECK(after["mcpServers"]["tocco"]["command"].toString() == h.connector.getFullPathName());
    CHECK(file.getSiblingFile("mcp.json.before-tocco").existsAsFile());
}

TEST_CASE("R35 add: a list called servers keeps that name, and an empty file starts the usual one",
          "[r35][r35_any_ai]") {
    Home h;
    const auto vs = h.settings("VS/mcp.json", R"({"servers":{}})");
    REQUIRE(addOtherAiApp(h.home, vs).ok);
    CHECK(h.findOther().kind == AiConfigKind::JsonVsCodeServers);
    REQUIRE(connectAiApp(h.findOther(), h.connector, h.home).ok);
    CHECK(readJson(vs)["servers"]["tocco"]["type"].toString() == "stdio");

    Home blank;
    const auto empty = blank.settings("New/mcp.json", "{}");
    REQUIRE(addOtherAiApp(blank.home, empty).ok);
    CHECK(blank.findOther().kind == AiConfigKind::JsonMcpServers);
}

TEST_CASE("R35 add: anything that is not plainly an MCP list is refused, named, and left byte for byte",
          "[r35][r35_any_ai]") {
    Home h;
    struct Case { const char* path; const char* text; };
    const Case cases[] = {
        {"A/notes.txt", "{}"},                                        // not a .json file
        {"B/bad.json", "{ this is not json"},                         // JSON with a typo
        {"C/commented.json", "// mine\n{\"mcpServers\":{}}"},         // comments would be lost
        {"D/list.json", "[1,2,3]"},                                   // not an object
        {"E/settings.json", R"({"theme":"dark","fontSize":14})"},     // some other settings file
        {"F/array.json", R"({"mcpServers":["not","a","list"]})"},     // the name, the wrong shape
    };
    for (const auto& c : cases) {
        const auto file = h.settings(c.path, c.text);
        const juce::String before = file.loadFileAsString();
        const auto result = addOtherAiApp(h.home, file);
        INFO(c.path << ": " << result.sentence);
        CHECK_FALSE(result.ok);
        CHECK_FALSE(result.sentence.empty());
        CHECK(file.loadFileAsString() == before);
        CHECK_FALSE(file.getSiblingFile(file.getFileName() + ".before-tocco").existsAsFile());
    }
    CHECK(h.otherCount() == 0);
    CHECK_FALSE(addOtherAiApp(h.home, h.home.userProfile.getChildFile("gone/mcp.json")).ok);
}

TEST_CASE("R35 connect: a settings file holding a [list] is refused for a listed app too, not a crash",
          "[r35][r35_any_ai]") {
    Home h;
    const auto whole = h.settings(".cursor/mcp.json", "[1,2,3]");
    const auto wholeBefore = whole.loadFileAsString();
    CHECK(aiLinkState(h.find("cursor"), h.connector) == AiLinkState::Unreadable);
    CHECK_FALSE(connectAiApp(h.find("cursor"), h.connector, h.home).ok);
    CHECK(whole.loadFileAsString() == wholeBefore);

    const auto inner = h.settings(".gemini/settings.json", R"({"mcpServers":["not","a","list"]})");
    const auto innerBefore = inner.loadFileAsString();
    CHECK_FALSE(connectAiApp(h.find("gemini"), h.connector, h.home).ok);
    CHECK(inner.loadFileAsString() == innerBefore);
}

TEST_CASE("R35 add: the same file is not listed twice, even when it is an app Tocco already knows",
          "[r35][r35_any_ai]") {
    Home h;
    const auto file = h.settings("Mine/mcp.json", "{}");
    REQUIRE(addOtherAiApp(h.home, file).ok);
    CHECK_FALSE(addOtherAiApp(h.home, file).ok);
    CHECK(h.otherCount() == 1);
    const auto cursor = h.settings(".cursor/mcp.json", "{}");
    CHECK_FALSE(addOtherAiApp(h.home, cursor).ok);
    CHECK(h.otherCount() == 1);
}

TEST_CASE("R35 remembered list: damaged or hand-edited rows are skipped, never trusted",
          "[r35][r35_any_ai]") {
    Home h;
    const auto list = h.home.appData.getChildFile("Tocco/other-ai-apps.json");
    list.getParentDirectory().createDirectory();
    const size_t builtIn = knownAiApps(h.home).size();

    list.replaceWithText("{ not json");
    CHECK(knownAiApps(h.home).size() == builtIn);
    const juce::String absolute = h.root.getChildFile("x/mcp.json").getFullPathName().replace("\\", "/");
    list.replaceWithText(juce::String(R"([{"name":"no path"},{"name":"relative","config":"mcp.json","list":"mcpServers"},
                             {"name":"odd","config":"PATH","list":"somethingElse"},7])").replace("PATH", absolute));
    CHECK(knownAiApps(h.home).size() == builtIn);

    // A damaged list must not stop a new app being added; it is replaced by a good one.
    list.replaceWithText("{ not json");
    REQUIRE(addOtherAiApp(h.home, h.settings("Mine/mcp.json", "{}")).ok);
    CHECK(h.otherCount() == 1);
}

TEST_CASE("R35 disconnect takes an added app off the list; another program's tocco entry keeps it on",
          "[r35][r35_any_ai]") {
    Home h;
    const auto file = h.settings("Mine/mcp.json", "{}");
    REQUIRE(addOtherAiApp(h.home, file).ok);
    REQUIRE(connectAiApp(h.findOther(), h.connector, h.home).ok);
    const auto gone = disconnectAiApp(h.findOther(), h.connector, h.home);
    INFO(gone.sentence);
    CHECK(gone.ok);
    CHECK(h.otherCount() == 0);
    CHECK_FALSE(readJson(file)["mcpServers"].hasProperty("tocco"));

    const juce::String another = h.root.getChildFile("other/thing.exe").getFullPathName().replace("\\", "/");
    const auto theirs = h.settings("Theirs/mcp.json", juce::String(R"({"mcpServers":{"tocco":{"command":"PATH"}}})").replace("PATH", another));
    REQUIRE(addOtherAiApp(h.home, theirs).ok);
    CHECK_FALSE(disconnectAiApp(h.findOther(), h.connector, h.home).ok);
    CHECK(h.otherCount() == 1);
    CHECK(readJson(theirs)["mcpServers"]["tocco"]["command"].toString() == another);
}

TEST_CASE("R35 uninstall reaches added apps, so none is left starting a program that is gone",
          "[r35][r35_any_ai]") {
    Home h;
    const auto file = h.settings("Mine/mcp.json", "{}");
    REQUIRE(addOtherAiApp(h.home, file).ok);
    REQUIRE(connectAiApp(h.findOther(), h.connector, h.home).ok);
    CHECK(disconnectAllAiApps(h.home, h.connector).size() == 1);
    CHECK_FALSE(readJson(file)["mcpServers"].hasProperty("tocco"));
}

TEST_CASE("R35 the local-model apps are listed and written in the shape each one reads",
          "[r35][r35_any_ai]") {
    Home h;
    h.settings(".lmstudio/mcp.json", "{}");
    h.settings(".qwen/settings.json", R"({"model":"mine"})");
    h.home.appData.getChildFile("anythingllm-desktop/storage/plugins").createDirectory();
    for (const char* id : {"lm-studio", "qwen-code", "anythingllm"}) {
        const AiApp app = h.find(id);
        INFO(id);
        CHECK(aiAppPresent(app, h.home));
        CHECK(connectAiApp(app, h.connector, h.home).ok);
        CHECK(readJson(app.config)["mcpServers"]["tocco"]["command"].toString() == h.connector.getFullPathName());
    }
    CHECK(readJson(h.find("qwen-code").config)["model"].toString() == "mine");
}

TEST_CASE("R35 Connect an AI window: all its text reads at 4.5:1 or better in every Finish",
          "[r35][r35_any_ai][gui][finish]") {
    juce::ScopedJuceInitialiser_GUI gui;
    for (int f = 0; f < 5; ++f) {
        const auto id = static_cast<FinishId>(f);
        DYNAMIC_SECTION(finishFor(id).name) {
            Home h;   // an empty PC: every row is the disabled "Not on this PC" a stranger sees first
            REQUIRE(addOtherAiApp(h.home, h.settings("Mine/mcp.json", "{}")).ok);
            MetalLookAndFeel lnf;
            lnf.setFinish(id);
            auto panel = makeConnectAiPanel(h.home, h.connector);
            panel->setLookAndFeel(&lnf);
            panel->setSize(860, 820);
            const auto snap = panel->createComponentSnapshot(panel->getLocalBounds(), true, 1.0f);

            // Set TOCCO_R35_SNAPSHOT_DIR to look at the painted window; nothing else writes here.
            const juce::String dir = juce::SystemStats::getEnvironmentVariable("TOCCO_R35_SNAPSHOT_DIR", {});
            if (dir.isNotEmpty()) {
                juce::File out = juce::File(dir).getChildFile(juce::String(finishFor(id).name).removeCharacters(" ") + ".png");
                out.deleteFile();
                juce::FileOutputStream stream(out);
                juce::PNGImageFormat().writeImageToStream(snap, stream);
            }

            // The window itself must not be the see-through default: the panel paints every pixel.
            CHECK(snap.getPixelAt(2, 2).isOpaque());
            int measured = 0;
            std::vector<juce::Component*> parts;
            collect(*panel, parts);
            for (auto* part : parts) {
                const auto area = panel->getLocalArea(part->getParentComponent(), part->getBounds())
                                       .getIntersection(panel->getLocalBounds());
                if (area.isEmpty()) continue;
                juce::Colour text;
                if (auto* label = dynamic_cast<juce::Label*>(part)) text = label->findColour(juce::Label::textColourId);
                else if (auto* tick = dynamic_cast<juce::ToggleButton*>(part)) text = tick->findColour(juce::ToggleButton::textColourId);
                else if (auto* box = dynamic_cast<juce::TextEditor*>(part)) text = box->findColour(juce::TextEditor::textColourId);
                else if (auto* button = dynamic_cast<juce::TextButton*>(part)) text = button->findColour(juce::TextButton::textColourOffId);
                else continue;
                const auto background = mostPainted(snap, area);
                INFO(finishFor(id).name << " text " << text.toDisplayString(false) << " on " << background.toDisplayString(false));
                CHECK(ratio(text, background) >= 4.5);
                // A disabled row must stay as readable as an enabled one: JUCE fades it to half.
                if (dynamic_cast<juce::ToggleButton*>(part) != nullptr) CHECK(strongestPixel(snap, area, background) >= 4.5);
                ++measured;
            }
            CHECK(measured >= 10);   // proof the loop really walked the window
            panel->setLookAndFeel(nullptr);
            panel.reset();
        }
    }
}
