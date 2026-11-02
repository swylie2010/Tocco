/*
 * test_f31c_sitting2_placeholders.cpp
 * =============================================================================
 * F31c sitting 2 -- the pack says what it is, and the browser draws it.
 *
 * WHAT SOWILY DECIDED, AND WHY THESE ASSERTIONS EXIST. The spec offered three
 * sources for real loop content. The repository has none of them, so he chose the
 * honest state: every one of the 128 synthesised loops is labelled a placeholder,
 * the browser draws that label where he can see it, and a switch hides them when
 * he wants to see only the real part of the library.
 *
 * WHERE THE EXPECTED VALUES COME FROM. The requirement, in the spec's own words:
 * "A flag that is written and never read is not a label." So the assertion is not
 * that `isPlaceholder` is true -- it was true-shaped and unread for a whole round.
 * It is that the row RENDERS the label: two rows are painted into an image, one
 * marked and one not, and the marked one has to carry the chip.
 *
 * RULE 27. Six red fixtures and one green one under tests/fixtures/loop_pack/,
 * every one a real folder with a real index and a real provenance record, read by
 * the real gate through its real command line, one assertion per fixture, each
 * refusal asserted BY NAME.
 * =============================================================================
 */

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdio>
#include <string>

#include <juce_core/juce_core.h>
#include <juce_graphics/juce_graphics.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <engine/AudioEngine.h>
#include <engine/LoopPackVerifier.h>
#include <state/CommandVocabulary.h>
#include <state/StateModels.h>
#include <ui/LoopBrowserPanel.h>
#include <ui/MetalLookAndFeel.h>

#include "TestFixtures.h"

using namespace MusiqueBox;

namespace {

juce::File repoRoot()
{
    juce::File dir = juce::File::getCurrentWorkingDirectory();
    for (int hop = 0; hop < 5 && dir.exists(); ++hop) {
        if (dir.getChildFile("assets").getChildFile("loops").isDirectory())
            return dir;
        dir = dir.getParentDirectory();
    }
    return juce::File::getCurrentWorkingDirectory();
}

struct ShellResult {
    int exitCode = -1;
    std::string output;
    bool says(const std::string& fragment) const { return output.find(fragment) != std::string::npos; }
};

ShellResult run(const std::string& command)
{
    ShellResult result;
    const std::string redirected = command + " 2>&1";
#if defined(_WIN32)
    FILE* pipe = _popen(redirected.c_str(), "r");
#else
    FILE* pipe = popen(redirected.c_str(), "r");
#endif
    if (pipe == nullptr)
        return result;
    std::array<char, 1024> buffer{};
    while (std::fgets(buffer.data(), static_cast<int>(buffer.size()), pipe) != nullptr)
        result.output += buffer.data();
#if defined(_WIN32)
    result.exitCode = _pclose(pipe);
#else
    result.exitCode = pclose(pipe);
#endif
    return result;
}

ShellResult checkPack(const juce::String& fixture)
{
    return run(("python tools/check_assets.py --check-pack tests/fixtures/loop_pack/" + fixture)
                   .toStdString());
}

/** Builds a two-loop folder: one marked a placeholder, one not. */
juce::File makeTwoLoopFolder(const juce::File& parent, bool firstIsPlaceholder)
{
    const juce::File corpus = repoRoot().getChildFile("tests/fixtures/loop_corpus");
    parent.createDirectory();
    corpus.getChildFile("synth_stack_0110hz.wav")
        .copyFileTo(parent.getChildFile("Pop_Piano_100BPM_Am.wav"));
    corpus.getChildFile("recorded_piano_C3.wav")
        .copyFileTo(parent.getChildFile("Pop_Guitar_100BPM_Am.wav"));

    juce::String json;
    json << "{ \"loops\": ["
         << "{ \"filename\": \"Pop_Piano_100BPM_Am.wav\", \"name\": \"Pop Piano\", "
         << "\"bpm\": 100.0, \"key\": \"Am\", \"genre\": \"Pop\", \"tags\": [\"piano\"], "
         << "\"placeholder\": " << (firstIsPlaceholder ? "true" : "false") << " },"
         << "{ \"filename\": \"Pop_Guitar_100BPM_Am.wav\", \"name\": \"Pop Guitar\", "
         << "\"bpm\": 100.0, \"key\": \"Am\", \"genre\": \"Pop\", \"tags\": [\"guitar\"], "
         << "\"placeholder\": false }"
         << "] }";
    parent.getChildFile("loops_index.json").replaceWithText(json);
    return parent;
}

/** Paints one row and counts the pixels the placeholder chip is made of. */
int countLabelPixels(LoopBrowserPanel& panel, int row, int width, int height)
{
    juce::Image image(juce::Image::ARGB, width, height, true);
    {
        juce::Graphics g(image);
        panel.paintListBoxItem(row, g, width, height, false);
    }
    const juce::Colour wanted = LoopBrowserPanel::placeholderLabelColour();
    int count = 0;
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            if (image.getPixelAt(x, y) == wanted)
                ++count;
    return count;
}

} // namespace

TEST_CASE("F52 s1: legacy generated loops stay labelled while the sampled starter set is traceable",
          "[f31c][f31c_sitting2]")
{
    const juce::File index = repoRoot().getChildFile("assets/loops/loops_index.json");
    const juce::File provenance = repoRoot().getChildFile("assets/PROVENANCE.json");
    REQUIRE(index.existsAsFile());
    REQUIRE(provenance.existsAsFile());

    const juce::var indexJson = juce::JSON::parse(index);
    auto* rows = indexJson["loops"].getArray();
    REQUIRE(rows != nullptr);
    REQUIRE(rows->size() >= 128);

    // The blanket fields are gone: one licence stamped over a folder is how 128
    // generated files came to carry a provenance nobody had checked file by file.
    CHECK_FALSE(indexJson.hasProperty("license"));
    CHECK_FALSE(indexJson.hasProperty("placeholder"));

    // Held in a local: taking a DynamicObject* out of a temporary var leaves a
    // pointer into a document that has already been destroyed.
    const juce::var provenanceJson = juce::JSON::parse(provenance);
    CHECK_FALSE(provenanceJson.hasProperty("license"));
    CHECK_FALSE(provenanceJson.hasProperty("source"));

    auto* entries = provenanceJson["loops"].getDynamicObject();
    REQUIRE(entries != nullptr);

    int labelled = 0;
    int sampled = 0;
    for (const juce::var& row : *rows) {
        const juce::String name = row["filename"].toString();
        INFO(name);
        REQUIRE(name.isNotEmpty());
        const juce::var entry = entries->getProperty(juce::Identifier{name});
        if (static_cast<bool>(row["placeholder"])) {
            ++labelled;
            CHECK(entry["generator"].toString() != "human");
        } else {
            ++sampled;
            CHECK(entry["content_class"].toString() == "sample_based_arrangement");
            CHECK(entry["source_creator"].toString().isNotEmpty());
            CHECK(entry["source_files"].getArray() != nullptr);
            CHECK_FALSE(entry["source_files"].getArray()->isEmpty());
        }
    }
    CHECK(labelled >= 128);
    CHECK(sampled >= 48);
}

TEST_CASE("F31c s2: the loop browser DRAWS the label, and does not draw it on a loop that is not one",
          "[f31c][f31c_sitting2][gui]")
{
    ProjectState project;
    project.loopBrowserHidePlaceholders = false;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    MetalLookAndFeel look;

    const juce::File temp = juce::File::createTempFile("f31c_browser");
    REQUIRE(temp.createDirectory().wasOk());

    LoopBrowserPanel panel(project, engine, nullptr);
    panel.setLookAndFeel(&look);
    panel.setSize(360, 400);
    // R27 s2b: setLoopsFolder writes the user's real saved loops folder into
    // app data. Without this guard the suite leaves Sowily's Loops column
    // pointing at a temp directory that no longer exists.
    TestFixtures::ScopedSavedLoopsFolder restoreLoopsFolder;
    // F52 s2: the browser now aggregates the starter shelf with every
    // registered My folder, so an exact two-row count needs a starter shelf
    // this test controls -- an empty one -- rather than the real installed
    // pack that ships beside the test binary.
    const juce::File emptyStarter = juce::File::createTempFile("f31c_empty_starter");
    REQUIRE(emptyStarter.createDirectory().wasOk());
    TestFixtures::ScopedStarterLoopsFolderOverride starterOverride(emptyStarter.getFullPathName().toStdString());
    panel.setLoopsFolder(makeTwoLoopFolder(temp, true));

    REQUIRE(panel.getFilteredFiles().size() == 2);

    // Row order follows the folder listing; find each by name rather than assuming.
    int placeholderRow = -1;
    int realRow = -1;
    for (int i = 0; i < panel.getFilteredFiles().size(); ++i) {
        const juce::String name = panel.getFilteredFiles()[i].getFileName();
        if (name == "Pop_Piano_100BPM_Am.wav") placeholderRow = i;
        if (name == "Pop_Guitar_100BPM_Am.wav") realRow = i;
    }
    REQUIRE(placeholderRow >= 0);
    REQUIRE(realRow >= 0);

    const int drawn = countLabelPixels(panel, placeholderRow, 360, 24);
    const int notDrawn = countLabelPixels(panel, realRow, 360, 24);
    INFO("placeholder row drew " << drawn << " chip pixels, the other row drew " << notDrawn);

    // At least half the chip, because the rest of it is the text drawn over the
    // fill. The expected value comes from the size the label is declared to be,
    // not from a run of the paint code.
    const auto size = LoopBrowserPanel::placeholderLabelSize();
    CHECK(drawn > (size.getWidth() * size.getHeight()) / 2);
    CHECK(notDrawn == 0);

    panel.setLookAndFeel(nullptr);
    temp.deleteRecursively();
    emptyStarter.deleteRecursively();
}

TEST_CASE("F52 s2: the normal starter view hides diagnostic placeholders by default",
          "[f31c][f31c_sitting2][gui]")
{
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    MetalLookAndFeel look;

    const juce::File temp = juce::File::createTempFile("f31c_hide");
    REQUIRE(temp.createDirectory().wasOk());

    LoopBrowserPanel panel(project, engine, nullptr);
    panel.setLookAndFeel(&look);
    panel.setSize(360, 400);
    // R27 s2b: setLoopsFolder writes the user's real saved loops folder into
    // app data. Without this guard the suite leaves Sowily's Loops column
    // pointing at a temp directory that no longer exists.
    TestFixtures::ScopedSavedLoopsFolder restoreLoopsFolder;
    // F52 s2: see the identical note in the sitting above -- an aggregate view
    // needs an empty starter shelf for an exact row count to mean anything.
    const juce::File emptyStarter = juce::File::createTempFile("f31c_empty_starter_hide");
    REQUIRE(emptyStarter.createDirectory().wasOk());
    TestFixtures::ScopedStarterLoopsFolderOverride starterOverride(emptyStarter.getFullPathName().toStdString());
    panel.setLoopsFolder(makeTwoLoopFolder(temp, true));

    CHECK(project.loopBrowserHidePlaceholders);
    CHECK(panel.getHidePlaceholdersButton().getToggleState());
    CHECK(panel.getFilteredFiles().size() == 1);

    // The summary says the number out loud: a chip on every row of an identical
    // list is easy to stop seeing.
    CHECK(panel.getPackSummaryLabel().isVisible());
    CHECK(panel.getPackSummaryLabel().getText().contains("placeholder"));

    panel.getHidePlaceholdersButton().setToggleState(false, juce::sendNotificationSync);
    CHECK_FALSE(project.loopBrowserHidePlaceholders);
    CHECK(panel.getFilteredFiles().size() == 2);

    panel.getHidePlaceholdersButton().setToggleState(true, juce::sendNotificationSync);
    CHECK(project.loopBrowserHidePlaceholders);
    CHECK(panel.getFilteredFiles().size() == 1);
    CHECK(panel.getFilteredFiles()[0].getFileName() == "Pop_Guitar_100BPM_Am.wav");

    panel.setLookAndFeel(nullptr);
    temp.deleteRecursively();
    emptyStarter.deleteRecursively();
}

TEST_CASE("F31c s2: hiding twice and undoing once restores what was there, not the opposite of the ask",
          "[f31c][f31c_sitting2]")
{
    ProjectState project;
    project.loopBrowserHidePlaceholders = true;

    SetLoopBrowserHidePlaceholdersCommand hideAgain(true);
    REQUIRE(hideAgain.execute(project));
    CHECK(project.loopBrowserHidePlaceholders);

    // The defect this pins: undoing by negating the argument would leave the
    // switch OFF, which is not where it was before the command ran.
    REQUIRE(hideAgain.undo(project));
    CHECK(project.loopBrowserHidePlaceholders);
}

TEST_CASE("F52 s1: Verify Loop Pack accepts placeholders and traceable sampled arrangements",
          "[f31c][f31c_sitting2]")
{
    ProjectState project;
    VerifyLoopPackCommand cmd;
    REQUIRE(cmd.execute(project));

    const LoopPackReport& report = cmd.getReport();
    INFO(report.summary());
    REQUIRE(report.ran);
    CHECK(report.total >= 128);
    CHECK(report.markedPlaceholder >= 128);
    CHECK(report.total - report.markedPlaceholder >= 48);
    CHECK(report.contradictions.empty());
    // Every file got a verdict. Asserting `unclassifiable == 0` on its own would
    // hold on the field's declared default whether or not anything counted.
    CHECK(report.played + report.synthesised + report.unclassifiable == report.total);
    CHECK(report.synthesised > 0);

    // The report says what it measured, so a person can dispute it.
    const std::string text = cmd.getReportString();
    CHECK(text.find("placeholder") != std::string::npos);
    CHECK(text.find("synthesised") != std::string::npos);

    const juce::var asVar = cmd.toVar();
    CHECK(static_cast<bool>(asVar["ran"]));
    CHECK(static_cast<int>(asVar["marked_placeholder"]) == report.markedPlaceholder);
}

TEST_CASE("F31c s2: the Licence Report reads the loop pack, not only the open song",
          "[f31c][f31c_sitting2]")
{
    ProjectState project;   // deliberately empty: no tracks, no takes
    AssetLicenceReportCommand cmd;
    REQUIRE(cmd.execute(project));

    const juce::var report = cmd.toVar();
    REQUIRE(report.hasProperty("title"));
    CHECK(report["title"].toString() == juce::String(kAssetLicenceReportTitle));

    // Before F31c s2 this walked the project's takes and stopped, so on an empty
    // project it produced a report with nothing in it and no way to tell that
    // from a clean bill of health.
    CHECK(static_cast<int>(report["total_assets"]) == 0);
    auto* byGenerator = report["loops_by_generator"].getDynamicObject();
    REQUIRE(byGenerator != nullptr);
    CHECK(byGenerator->getProperties().size() > 0);

    const std::string text = cmd.getReportString();
    CHECK(text.find(kAssetLicenceReportTitle) != std::string::npos);
    CHECK(text.find("The shipped loop pack") != std::string::npos);
}

TEST_CASE("F31c s2: a pack whose index, record and audio agree is accepted",
          "[f31c][f31c_sitting2][gates]")
{
    const ShellResult result = checkPack("green");
    INFO(result.output);
    CHECK(result.exitCode == 0);
    CHECK(result.says("ACCEPTED"));
}

TEST_CASE("F52 s1: a traceable sample-based arrangement passes the real gate",
          "[f52][f52_sitting1][gates]")
{
    const ShellResult result = checkPack("green_sample_based");
    INFO(result.output);
    CHECK(result.exitCode == 0);
    CHECK(result.says("ACCEPTED"));
}

TEST_CASE("F52 s1: the complete shipped starter shelf passes its package gate",
          "[f52][f52_sitting1][gates]")
{
    const ShellResult result = run("python tools/check_f52_starter_pack.py");
    INFO(result.output);
    CHECK(result.exitCode == 0);
    CHECK(result.says("48 decoded, hash-pinned loops"));
    // F64: the rule, not the census. "12" was the count on the day this was written;
    // the shelf now ships ~86. Every sfz preset on disk must be audited AND loadable,
    // so the gate's count must equal the number of sfz presets there are.
    int sfzPresets = 0;
    for (const auto& f : juce::File::getCurrentWorkingDirectory().getChildFile("assets/presets")
                             .findChildFiles(juce::File::findFiles, false, "*.json"))
        if (juce::JSON::parse(f)["type"].toString() == "sfz") ++sfzPresets;
    REQUIRE(sfzPresets >= 12);
    CHECK(result.says(std::to_string(sfzPresets) + " loadable SFZ presets audited"));
}

TEST_CASE("F52 s1: a sample-based claim without source hashes is refused",
          "[f52][f52_sitting1][gates]")
{
    const ShellResult result = checkPack("forge_sample_based_without_lineage");
    INFO(result.output);
    CHECK(result.exitCode != 0);
    CHECK(result.says("has no source_files lineage"));
}

TEST_CASE("F31c s2: a generated loop presented as real is refused, naming what made it",
          "[f31c][f31c_sitting2][gates]")
{
    const ShellResult result = checkPack("forge_real_but_generated");
    INFO(result.output);
    CHECK(result.exitCode != 0);
    CHECK(result.says("presents it as real audio, but its provenance says a 'tool' made it"));
}

TEST_CASE("F31c s2: a placeholder credited to a person is refused",
          "[f31c][f31c_sitting2][gates]")
{
    const ShellResult result = checkPack("forge_placeholder_credits_person");
    INFO(result.output);
    CHECK(result.exitCode != 0);
    CHECK(result.says("labelled a placeholder, but its provenance credits a person"));
}

TEST_CASE("F31c s2: 'a person made it' with nobody named is refused",
          "[f31c][f31c_sitting2][gates]")
{
    const ShellResult result = checkPack("forge_human_unnamed");
    INFO(result.output);
    CHECK(result.exitCode != 0);
    CHECK(result.says("generator is 'human' but no field names the person"));
}

TEST_CASE("F31c s2: a file that credits a person AND claims a tool is refused",
          "[f31c][f31c_sitting2][gates]")
{
    const ShellResult result = checkPack("forge_human_and_tool");
    INFO(result.output);
    CHECK(result.exitCode != 0);
    CHECK(result.says("credits a person AND claims a tool made it"));
}

TEST_CASE("F31c s2: somebody else's licence with nowhere to check it is refused",
          "[f31c][f31c_sitting2][gates]")
{
    const ShellResult result = checkPack("forge_licence_without_upstream");
    INFO(result.output);
    CHECK(result.exitCode != 0);
    CHECK(result.says("which is not somewhere the claim can be checked"));
}

TEST_CASE("F31c s2: a loop presented as real that measures as a sine is refused",
          "[f31c][f31c_sitting2][gates]")
{
    const ShellResult result = checkPack("forge_real_but_measures_synthesised");
    INFO(result.output);
    CHECK(result.exitCode != 0);
    CHECK(result.says("presents it as real audio, but it measures as synthesised"));
}
