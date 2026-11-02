/*
 * test_r27_sitting2_the_browser_returns.cpp
 * =============================================================================
 * R27 sitting 2 -- the loop browser's verdict stops needing a pitch track.
 *
 * Showing the loop browser used to open, decode and run a YIN pitch analysis over
 * every file in the loops folder -- 129 of them -- before the panel could paint.
 * The panel draws exactly one thing from all that: a "does not match" chip. It
 * never shows a pitch, a key or a loudness. So it now asks AssetInspector for a
 * BROWSER VERDICT, which runs every rule and skips only the passes no rule reads.
 * Measured over the shipped 128-file folder in Release: ~100,000 ms -> 362 ms.
 *
 * The saving comes from not measuring things, so the risk this file exists to
 * close is that a VERDICT quietly changed. Both cases here are about that:
 *
 *   1. PARITY. A sample of files is inspected BOTH ways -- Depth::Full and
 *      Depth::BrowserVerdict -- and the valid/not-valid answer and its exact
 *      reason must match. The sample deliberately includes drum-named files,
 *      because the pure-tone drum rule is the only one whose verdict can still
 *      need a pitch reading, and it is where a divergence would appear first.
 *
 *   2. AN UNMEASURED THING IS NOT A READING. A skipped pitch pass leaves
 *      tonalCentre at "Unpitched" -- the same value a measured pass produces for
 *      a silent file. The flags must separate "we listened and heard nothing"
 *      from "nobody listened", or the second gets printed as the first.
 *
 * The timing case that measured the 362 ms is NOT here; see the note below.
 *
 * Cost (Rule 28): opens a bounded sample of loop files and inspects each twice,
 * once at full depth. That full-depth half is the expensive path this milestone
 * exists to stop paying 129 times; it is paid here for at most eight files, on
 * purpose, because it is the reference the cheap path is compared against.
 * Measured at 2.3 s in the Release suite, reported in the sitting notes.
 * =============================================================================
 */

#include <catch2/catch_test_macros.hpp>

#include <engine/AssetInspector.h>
#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <ui/MainComponent.h>
#include <ui/LoopBrowserPanel.h>
#include <juce_core/juce_core.h>

#include "TestFixtures.h"
#include "MessageDispatchProof.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace MusiqueBox;

namespace {

/** The loops folder as the repository ships it, resolved from the working
    directory the suite runs in rather than from any saved setting, so the test
    measures the same corpus on every machine. */
juce::File repoLoopsFolder()
{
    return juce::File::getCurrentWorkingDirectory().getChildFile("assets").getChildFile("loops");
}

bool isDrumNamed(const juce::File& file)
{
    const juce::String name = file.getFileName().toLowerCase();
    return name.contains("drum") || name.contains("percussion");
}

/** Up to `perGroup` drum-named files and `perGroup` others. Both groups matter:
    the drum-named ones are the only files whose verdict can still need a pitch
    reading, and the others are the ones that must never pay for one. */
std::vector<juce::File> paritySample(int perGroup)
{
    juce::Array<juce::File> all;
    repoLoopsFolder().findChildFiles(all, juce::File::findFiles, false, "*.wav");

    std::vector<juce::File> drums, others;
    for (const auto& file : all) {
        auto& bucket = isDrumNamed(file) ? drums : others;
        if (static_cast<int>(bucket.size()) < perGroup) bucket.push_back(file);
    }
    drums.insert(drums.end(), others.begin(), others.end());
    return drums;
}

} // namespace

/* R27 sitting 2b restored this case and the two below it. It was held back by
 * sitting 2 because the Release suite died with 0xC0000005 in three runs that
 * contained it. Sitting 2b re-measured that: with the same cases in the tree the
 * suite ran 606 of 606 twice over, so the fault was intermittent and the
 * three-run attribution was reading a race as a rule. What the crash dump DID
 * name -- read by tools/read_hang_dump.py against the linker map this milestone
 * turned on -- was a memmove on a WORKER thread, which is the shape of the
 * SafePointer-copied-off-the-message-thread fault that the panel's job now
 * avoids by design. See the sitting 2b notes.
 */

/* R27 sitting 2b. The budget asserted here is RULE 28's -- 100 ms of synchronous
   work on the message thread -- and not the 500 ms the spec named for "a panel a
   person will wait for". Rule 28 is the stricter of the two and is the debt this
   sitting exists to close, so passing it also passes the spec's number. Debug is
   given four times as long because every measurement in it is, and the point of
   the case is that the work is not being done here at all. */
#if defined(NDEBUG)
constexpr double kVisibilityBudgetMs = 100.0;
constexpr const char* kBuildName = "Release";
#else
constexpr double kVisibilityBudgetMs = 400.0;
constexpr const char* kBuildName = "Debug";
#endif

TEST_CASE("R27 s2: showing the loop browser returns inside the budget a person will wait",
          "[r27][r27_sitting2][loops]")
{
    // Making the panel visible RESOLVES a loops folder and then persists it --
    // LoopBrowserPanel::visibilityChanged calls setLoopsFolder, which writes the
    // user's saved setting. So even a test that never calls setLoopsFolder itself
    // changes it, and must put it back.
    TestFixtures::ScopedSavedLoopsFolder restoreLoopsFolder;

    ProjectState project;
    UndoStack undoStack(10);
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;

    auto mainCompOwner = TestFixtures::makeMainComponent(project, engine, undoStack);
    MainComponent& mainComp = *mainCompOwner;

    LoopBrowserPanel* browser = mainComp.getLoopBrowserPanel();
    REQUIRE(browser != nullptr);

    // Sizing the window is what shows the loop browser: MainComponent::resized
    // gives the panel its bounds and calls setVisible(true), and visibilityChanged
    // does the rest, resolving the folder itself. This is the real path, not a
    // shortcut to the scan -- and setLoopsFolder is deliberately NOT called,
    // because it writes the user's saved loop folder into their app data, and a
    // test must not change a person's settings in order to measure something.
    const double before = juce::Time::getMillisecondCounterHiRes();
    mainComp.setSize(1280, 720);
    const double elapsedMs = juce::Time::getMillisecondCounterHiRes() - before;

    // Pre-named so a correct-but-empty result reads as a broken test rather than
    // a fast one: a folder with nothing in it returns instantly and proves nothing.
    const juce::File resolved = browser->getLoopsFolder();
    INFO("loops folder the panel resolved: " << resolved.getFullPathName());
    REQUIRE(resolved.isDirectory());
    juce::Array<juce::File> present;
    resolved.findChildFiles(present, juce::File::findFiles, false, "*.wav");
    REQUIRE(present.size() >= 100);

    UNSCOPED_INFO("showing the loop browser over " << present.size() << " files took "
                  << elapsedMs << " ms in " << kBuildName << "; budget is "
                  << kVisibilityBudgetMs << " ms");
    std::printf("[R27 s2] loop browser shown over %d file(s) in %.1f ms (%s budget %.0f ms)\n",
                present.size(), elapsedMs, kBuildName, kVisibilityBudgetMs);

    CHECK(elapsedMs < kVisibilityBudgetMs);
    // F74: opening returns before discovery; it must still publish actual rows.
    const double discoveryDeadline = juce::Time::getMillisecondCounterHiRes() + 5000.0;
    while (browser->getFilteredFiles().isEmpty()
           && juce::Time::getMillisecondCounterHiRes() < discoveryDeadline)
        pumpProofMessages(20);
    REQUIRE_FALSE(browser->getFilteredFiles().isEmpty());
    CHECK(browser->getLoopListBox().isVisible());
    CHECK_FALSE(browser->getLoopListBox().getBounds().isEmpty());
}

TEST_CASE("R27 s2: the browser's cheap inspection reaches the same verdict as the full one",
          "[r27][r27_sitting2][loops]")
{
    const std::vector<juce::File> sample = paritySample(4);
    INFO("sample size: " << sample.size());
    REQUIRE(sample.size() >= 4);

    int drumsChecked = 0;
    for (const auto& file : sample) {
        if (isDrumNamed(file)) ++drumsChecked;

        const AssetInspection full =
            AssetInspector::inspect(file, {}, AssetInspector::Depth::Full);
        const AssetInspection cheap =
            AssetInspector::inspect(file, {}, AssetInspector::Depth::BrowserVerdict);

        INFO(file.getFileName().toStdString()
             << " full=" << (full.valid ? "valid" : "not valid") << " '" << full.contradictionReason
             << "' cheap=" << (cheap.valid ? "valid" : "not valid") << " '"
             << cheap.contradictionReason << "'");
        CHECK(cheap.opened == full.opened);
        CHECK(cheap.valid == full.valid);
        CHECK(cheap.contradictionReason == full.contradictionReason);
    }

    // The rule that can still need a pitch reading has to be in the sample, or
    // the parity above only covers the easy half.
    CHECK(drumsChecked > 0);
}

TEST_CASE("R27 s2: a measurement nobody asked for is reported as unmeasured, never as a reading",
          "[r27][r27_sitting2][loops]")
{
    // The trap this closes: a skipped pitch pass leaves tonalCentre at
    // "Unpitched" and spectralFlatness at 0.0f, which are the same values a
    // measured pass produces for a silent file. Without the flags, a caller
    // cannot tell "we listened and heard no pitch" from "nobody listened", and
    // the second would be printed as the first.
    const std::vector<juce::File> sample = paritySample(1);
    REQUIRE(!sample.empty());

    juce::File nonDrum;
    for (const auto& file : sample)
        if (!isDrumNamed(file)) nonDrum = file;
    REQUIRE(nonDrum.existsAsFile());

    const AssetInspection cheap =
        AssetInspector::inspect(nonDrum, {}, AssetInspector::Depth::BrowserVerdict);
    REQUIRE(cheap.opened);
    CHECK_FALSE(cheap.measurements.pitchMeasured);
    CHECK_FALSE(cheap.measurements.spectralMeasured);
    CHECK_FALSE(cheap.measurements.loudnessMeasured);
    CHECK(cheap.measurements.loudnessUnmeasuredReason
          == "Loudness was not asked for by this measurement pass.");

    const AssetInspection full =
        AssetInspector::inspect(nonDrum, {}, AssetInspector::Depth::Full);
    REQUIRE(full.opened);
    CHECK(full.measurements.pitchMeasured);
    CHECK(full.measurements.spectralMeasured);
}
