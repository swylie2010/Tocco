/* F53 s4 -- the compact resource/underrun status (spec: "Expose a compact
   resource/underrun status in existing diagnostics, with details on demand rather
   than a permanent technical dashboard").

   What is proved here:
   - the dropout watch counts only RECENT dropouts (one at startup does not keep the
     light amber all day) and survives a device that restarts its count;
   - a healthy song adds NOTHING to the status bar, and says so plainly to an agent;
   - each attention reason is named, most urgent first, and points at the details;
   - an unknown measurement is never called fine and never raises an alarm;
   - the window and the agent read ONE verdict, so they cannot disagree. */
#include <catch2/catch_test_macros.hpp>
#include <engine/ResourceHealth.h>
#include <agent/McpServer.h>
#include <ui/MainComponent.h>
#include "TestFixtures.h"
#include <atomic>

using namespace MusiqueBox;

namespace {

ResourceReport calmReport() {
    ResourceReport r;
    r.process.privateBytes = 380 * kMiB;
    r.process.commitAvailable = 6 * kGiB;
    r.underruns = 0;
    return r;
}

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

/** Replies beside the project for the scope's life; cleared even when a REQUIRE
    fails part-way, so later tests never inherit it. */
struct ScopedIpcBesideProject {
    ScopedIpcBesideProject() { set("1"); }
    ~ScopedIpcBesideProject() { set(""); }
    static void set(const char* value) {
#ifdef _WIN32
        _putenv_s("TOCCO_IPC_IN_PROJECT", value);
#else
        if (*value) setenv("TOCCO_IPC_IN_PROJECT", value, 1); else unsetenv("TOCCO_IPC_IN_PROJECT");
#endif
    }
};

} // namespace

TEST_CASE("F53 s4: the dropout watch counts the last minute, not the whole session", "[f53][health]") {
    RecentRiseWatch watch(60000);
    watch.observe(3, 0);              // three dropouts before anyone was watching
    CHECK(watch.riseWithinWindow(0) == 0);
    watch.observe(5, 10000);          // two new ones ten seconds in
    CHECK(watch.riseWithinWindow(10000) == 2);
    CHECK(watch.riseWithinWindow(69999) == 2);
    CHECK(watch.riseWithinWindow(70000) == 0); // a minute later they are history
    watch.observe(1, 80000);          // the device was reopened and counts from zero
    CHECK(watch.riseWithinWindow(80000) == 0);
    watch.observe(2, 81000);
    CHECK(watch.riseWithinWindow(81000) == 1);
    watch.observe(-1, 82000);         // "not reported" changes nothing
    CHECK(watch.riseWithinWindow(82000) == 1);
}

TEST_CASE("F53 s4: a healthy song adds nothing to the status bar and says OK to the agent", "[f53][health]") {
    const auto h = judgeResourceHealth(calmReport(), 0, 0);
    CHECK_FALSE(h.needsAttention);
    CHECK(h.reasons.empty());
    CHECK(resourceHealthStatusClause(h).empty());
    INFO(h.line);
    CHECK(contains(h.line, "Memory and sound OK"));
    CHECK(contains(h.line, "380 MB"));
    CHECK(contains(h.line, "no dropouts in the last minute"));
}

TEST_CASE("F53 s4: an unknown measurement is neither called fine nor an alarm", "[f53][health]") {
    ResourceReport r;                 // Windows refused every query; the device cannot count dropouts
    r.underruns = -1;
    const auto h = judgeResourceHealth(r, 0, 0);
    CHECK_FALSE(h.needsAttention);
    INFO(h.line);
    CHECK(contains(h.line, "an unknown amount"));
    CHECK(contains(h.line, "does not report dropouts"));
    CHECK_FALSE(contains(h.line, "no dropouts"));
}

TEST_CASE("F53 s4: each reason for attention is named, most urgent first, with the way to the details",
          "[f53][health]") {
    auto r = calmReport();
    r.engine.mediaRefusals = 1;
    r.process.privateBytes = 3 * kGiB;
    r.process.commitAvailable = 512 * kMiB;
    const auto h = judgeResourceHealth(r, 2, 1);
    REQUIRE(h.needsAttention);
    REQUIRE(h.reasons.size() == 5);
    CHECK(h.reasons[0] == "the sound dropped out 2 times in the last minute");
    CHECK(h.reasons[1] == "the disk fell behind playback once in the last minute");
    CHECK(h.reasons[2] == "1 audio file is not playing");
    CHECK(contains(h.reasons[3], "over its 2"));
    CHECK(contains(h.reasons[4], "low on memory"));
    INFO(h.line);
    CHECK(h.line.rfind("The sound dropped out", 0) == 0);           // a sentence, capitalised
    CHECK(contains(h.line, "Details: Options > Memory and Resources."));
    CHECK(resourceHealthStatusClause(h) == h.line);
}

TEST_CASE("F53 s4: the window and the agent read the same memory/dropout verdict", "[f53][health][mcp]") {
    resetResourceHealthWatchesForTest();
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;
    auto window = TestFixtures::makeMainComponent(project, engine, stack);
    // A device we control: the real one in a test machine may not count dropouts.
    std::atomic<int> dropouts{0};
    engine.setUnderrunProbe([&dropouts]() { return dropouts.load(); });

    window->refreshResourceHealth();  // the watch starts here, at 0
    dropouts = 2;                     // two dropouts happen
    const auto& seenByWindow = window->refreshResourceHealth();
    REQUIRE(seenByWindow.needsAttention);
    CHECK(seenByWindow.reasons.front() == "the sound dropped out 2 times in the last minute");

    // The agent asks a moment later and is told the same thing.
    // The server picks its reply folder when it is BUILT: the project path and the
    // channel setting come first.
    juce::File projDir = juce::File::getCurrentWorkingDirectory().getChildFile("tocco_test_resource_health");
    projDir.createDirectory();
    project.projectFilePath = projDir.getChildFile("project.mbx").getFullPathName().toStdString();
    juce::File respFile = projDir.getChildFile("mcp_ipc").getChildFile("response.json");
    projDir.getChildFile("mcp_ipc").createDirectory();
    respFile.deleteFile();
    ScopedIpcBesideProject besideProject;
    ShadowStateBuffer shadow;
    McpServer server(project, engine, stack, shadow, true, true);
    server.processLine(R"({"jsonrpc":"2.0","id":"1","method":"tools/call","params":{"name":"get_engine_status","arguments":{}}})", true);
    REQUIRE(respFile.existsAsFile());
    const auto reply = juce::JSON::parse(respFile);
    const auto health = reply["result"]["resource_health"];
    INFO(juce::JSON::toString(reply["result"]["resource_health"]).toStdString());
    REQUIRE(health.isObject());
    CHECK(static_cast<bool>(health["needsAttention"]));
    REQUIRE(health["reasons"].size() >= 1);
    CHECK(health["reasons"][0].toString().toStdString() == "the sound dropped out 2 times in the last minute");
    CHECK(reply["result"]["resources"].isObject());   // the full report is still there, unchanged

    // And the agent is TOLD the field exists, in the tool list it reads.
    respFile.deleteFile();
    server.processLine(R"({"jsonrpc":"2.0","id":"2","method":"tools/list","params":{}})", true);
    REQUIRE(respFile.existsAsFile());
    const auto listed = juce::JSON::parse(respFile)["result"]["tools"];
    std::string described;
    for (int i = 0; i < listed.size(); ++i)
        if (listed[i]["name"].toString() == "get_engine_status") described = listed[i]["description"].toString().toStdString();
    INFO(described);
    CHECK(contains(described, "resource_health"));

    engine.setUnderrunProbe(nullptr);
    projDir.deleteRecursively();
    resetResourceHealthWatchesForTest();
}
