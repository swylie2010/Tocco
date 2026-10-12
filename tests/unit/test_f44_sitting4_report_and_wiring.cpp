#include <catch2/catch_test_macros.hpp>

#include <agent/McpServer.h>
#include <engine/AudioEngine.h>
#include <shadow/ShadowStateBuffer.h>
#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <ui/AppMenuBarModel.h>
#include <ui/ControlHarness.h>
#include <ui/ControlHarnessCatalogue.generated.h>

#include "TestFixtures.h"

using namespace MusiqueBox;

TEST_CASE("F44 s4 report counts come from the catalogue and failures are first", "[f44][report]")
{
    std::vector<ControlHarnessReportEntry> entries{
        {"Master gain", "Dragged to -6 dB", "Peak: -12 dBFS", "Peak: -18 dBFS",
         "Peak change: -6 dB (+/- 0.25)", true, true, {}},
        {"Tempo", "Dragged to 90 BPM", "120 BPM", "120 BPM", "90 BPM",
         false, false, "control dragged, but had no effect"}
    };
    const auto report = ControlHarness::makeReport(entries);

    REQUIRE(report.catalogueKnown == GeneratedControlCatalogue::manifestCaseCount);
    REQUIRE(report.audibleExercised == 1);
    REQUIRE(report.nonAudioExercised == 1);
    REQUIRE(report.failed == 1);
    REQUIRE(report.blindSpots == GeneratedControlCatalogue::honestLimits.size());
    const auto text = report.plainText();
    REQUIRE(text.find("FAIL Tempo") < text.find("PASS Master gain"));
    REQUIRE(text.find("Honest limits") != std::string::npos);
    REQUIRE(text.find("Modal-dialog flows remain Sowily's") != std::string::npos);
    REQUIRE(juce::String(text).contains("Honest limits"));

    const auto structuredValue = report.structuredData();
    auto* structured = structuredValue.getDynamicObject();
    REQUIRE(structured != nullptr);
    REQUIRE(structured->getProperty("summary").toString().toStdString() == report.summaryLine());
    REQUIRE(static_cast<int>(structured->getProperty("catalogue_known")) ==
            static_cast<int>(GeneratedControlCatalogue::manifestCaseCount));
}

TEST_CASE("F44 s4 GUI menu and report commands share the report source", "[f44][report][gui]")
{
    auto expected = ControlHarness::makeReport({
        {"Play", "Clicked play", "Stopped", "Playing", "Playing", false, true, {}}
    });
    ControlHarness::storeReport(expected);
    ShowHarnessReportCommand show;
    REQUIRE(show.execute().summaryLine() == expected.summaryLine());

    int runs = 0;
    int shows = 0;
    AppMenuBarModel::Callbacks callbacks;
    callbacks.runControlHarness = [&] { ++runs; };
    callbacks.showControlHarnessReport = [&] { ++shows; };
    AppMenuBarModel menu(std::move(callbacks));
    const auto options = menu.getMenuForIndex(5, "Options");
    bool sawRun = false;
    bool sawReport = false;
    for (juce::PopupMenu::MenuItemIterator item(options, true); item.next();) {
        sawRun |= item.getItem().text == "Check My Controls...";
        sawReport |= item.getItem().text == "Control Report...";
    }
    REQUIRE(sawRun);
    REQUIRE(sawReport);
    menu.menuItemSelected(AppMenuBarModel::kOptionsRunControlHarness, 5);
    menu.menuItemSelected(AppMenuBarModel::kOptionsShowControlHarnessReport, 5);
    REQUIRE(runs == 1);
    REQUIRE(shows == 1);
}

TEST_CASE("F44 s4 MCP publishes all three control-report tools", "[f44][report][mcp]")
{
    ProjectState project;
    auto engine = TestFixtures::makeEngine();
    UndoStack stack;
    ShadowStateBuffer shadow;
    McpServer server(project, *engine, stack, shadow, true);
    REQUIRE_FALSE(server.getToolDescription("run_control_harness").empty());
    REQUIRE_FALSE(server.getToolDescription("exercise_control").empty());
    REQUIRE_FALSE(server.getToolDescription("get_control_report").empty());
    const auto data = McpServer::currentControlReportData();
    auto* object = data.getDynamicObject();
    REQUIRE(object != nullptr);
    REQUIRE(object->getProperty("summary").toString().toStdString() ==
            ControlHarness::lastReport().summaryLine());
}
