#include <catch2/catch_test_macros.hpp>
#include <ui/ControlHarness.h>

using namespace MusiqueBox;

TEST_CASE("F51 control report distinguishes executed evidence from pending and unsupported claims",
          "[f51][control_report]")
{
    const auto report = ControlHarness::makeReport({
        {"Fader", "Dragged by six decibels", "-12 dBFS", "-18 dBFS", "-6 dB",
         true, true, {}},
        {"Save As dialog", "Needs an isolated native dialog route", "Unchanged", "Unchanged",
         "Reopen saved decoded audio", false, false, "Dialog route pending",
         ControlEvidenceDisposition::PendingManual},
        {"Unavailable device", "No device installed", "Unavailable", "Unavailable",
         "Report unavailability", false, false, "Hardware absent",
         ControlEvidenceDisposition::Unsupported}
    });

    REQUIRE(report.catalogueKnown > report.exercised());
    REQUIRE(report.exercised() == 1);
    REQUIRE(report.audibleExercised == 1);
    REQUIRE(report.nonAudioExercised == 0);
    REQUIRE(report.failed == 0);
    REQUIRE(report.pendingManual == 1);
    REQUIRE(report.unsupported == 1);
    REQUIRE_FALSE(report.passed());
    REQUIRE(report.plainText().find("PENDING Save As dialog") != std::string::npos);
    REQUIRE(report.plainText().find("UNSUPPORTED Unavailable device") != std::string::npos);
    const auto structured = report.structuredData();
    auto* data = structured.getDynamicObject();
    REQUIRE(data != nullptr);
    REQUIRE(static_cast<int>(data->getProperty("exercised")) == 1);
    REQUIRE(static_cast<int>(data->getProperty("pending_manual")) == 1);
    REQUIRE(static_cast<int>(data->getProperty("unsupported")) == 1);
}
