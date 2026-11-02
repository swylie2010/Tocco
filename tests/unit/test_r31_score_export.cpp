/** R31 costs: private temp files, nine Python child processes, two bounded job
    workers; no MainComponent, audio, network or devices. Python fixtures cost a few seconds; discovered Edge adds one bounded cold launch (up to 60 seconds).
    Destination preservation is specified in bytes independently of the service. */
#include <catch2/catch_test_macros.hpp>
#include <engine/ScoreExport.h>
#include <engine/JobQueue.h>
#include <juce_events/juce_events.h>
#include "MessageDispatchProof.h"
#include <future>
#include <map>
#if JUCE_WINDOWS
#include <windows.h>
#endif

using namespace MusiqueBox;
namespace {
struct Fixture {
    juce::File root{juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("r31-" + juce::Uuid().toString())};
    Fixture() { REQUIRE(root.createDirectory()); }
    ~Fixture() { root.deleteRecursively(); }
    ScoreExportRequest request(const char* mode, const char* name = "prior.pdf") {
        ScoreExportRequest r; r.destination = root.getChildFile(name); r.html = "<html>Immutable score</html>";
        r.renderer = {"python", juce::File::getCurrentWorkingDirectory().getChildFile("tests/fixtures/score_renderer.py").getFullPathName(), mode};
        return r;
    }
};
}
TEST_CASE("R31: every failed PDF export preserves previous destination bytes", "[r31][score-export]") {
    Fixture f;
    for (const auto* mode : {"nonzero", "empty", "malformed", "hang", "missing", "start", "cancel", "write"}) {
        INFO(mode); auto r = f.request(mode); REQUIRE(r.destination.replaceWithText("previous destination bytes"));
        if (std::string(mode) == "missing") r.renderer.clear();
        if (std::string(mode) == "start") r.renderer = {f.root.getChildFile("missing.exe").getFullPathName()};
        if (std::string(mode) == "write") REQUIRE(r.destination.setReadOnly(true));
        std::string error, result;
        REQUIRE_FALSE(exportScorePdf(r, [mode] { return std::string(mode) == "cancel"; }, error, result, std::string(mode) == "hang" ? 150 : 2500));
        const std::map<std::string, std::string> reasons{{"nonzero", "renderer_failed:"}, {"empty", "empty_output:"},
            {"malformed", "malformed_output:"}, {"hang", "timeout:"}, {"missing", "missing_renderer:"}, {"start", "start_failure:"}, {"cancel", "cancelled:"}, {"write", "failed_write:"}};
        REQUIRE(error.find(reasons.at(mode)) == 0); REQUIRE(result.empty());
        REQUIRE(r.destination.loadFileAsString() == "previous destination bytes");
        REQUIRE(r.destination.setReadOnly(false));
        REQUIRE(f.root.findChildFiles(juce::File::findDirectories, false).isEmpty());
    }
}
TEST_CASE("R31: two simultaneous exports use independent staging and atomically replace PDFs", "[r31][score-export]") {
    Fixture f;
    auto run = [&f](const char* name) {
        auto r = f.request("success", name);
        std::string error, result; const bool ok = exportScorePdf(r, [] { return false; }, error, result, 2500);
        return std::make_pair(ok, error);
    };
    REQUIRE(f.root.getChildFile("one.pdf").replaceWithText("prior bytes"));
    REQUIRE(f.root.getChildFile("two.pdf").replaceWithText("prior bytes"));
    auto first = std::async(std::launch::async, run, "one.pdf");
    auto second = std::async(std::launch::async, run, "two.pdf");
    REQUIRE(first.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    REQUIRE(second.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    const auto a = first.get(), b = second.get(); INFO(a.second); INFO(b.second); REQUIRE(a.first); REQUIRE(b.first);
    REQUIRE(f.root.getChildFile("one.pdf").loadFileAsString().startsWith("%PDF-1.4"));
    REQUIRE(f.root.getChildFile("two.pdf").loadFileAsString().startsWith("%PDF-1.4"));
    REQUIRE(f.root.findChildFiles(juce::File::findDirectories, false).isEmpty());
}
TEST_CASE("R31: message dispatch stays available while a score renderer hangs and is cancelled", "[r31][score-export]") {
    Fixture f; JobQueue queue; auto r = f.request("hang"); std::atomic<bool> entered{false}, dispatched{false};
    const auto marker = f.root.getChildFile("child.pid"); r.renderer.add("--pid-file=" + marker.getFullPathName());
    const auto id = queue.enqueue("score_export", "Hung fixture", 1,
        [r, &entered](auto cancelled, auto, auto& error, auto& result) {
            entered = true; return exportScorePdf(r, cancelled, error, result);
        });
    juce::MessageManager::callAsync([&dispatched] { dispatched = true; });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    // F73: wait for the pid to be IN the file, not only for the file. The renderer creates the
    // file and then writes its pid; under load the test read it in between, got 0, and failed
    // OpenProcess (the R31 "pid-file race" in the backlog since 2026-10-06; it failed in two
    // consecutive Release suites once F73's added case moved it in its shard).
    const auto pidWritten = [&marker] { return marker.existsAsFile() && marker.loadFileAsString().getIntValue() > 0; };
    while ((!entered || !dispatched || !pidWritten()) && std::chrono::steady_clock::now() < deadline)
        pumpProofMessages(10);
    REQUIRE(entered); REQUIRE(dispatched); REQUIRE(pidWritten());
#if JUCE_WINDOWS
    const auto child = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(marker.loadFileAsString().getIntValue()));
    REQUIRE(child != nullptr);
#endif
    REQUIRE(queue.cancelJob(id)); queue.shutdown();
#if JUCE_WINDOWS
    const auto stopped = WaitForSingleObject(child, 1000); CloseHandle(child);
    REQUIRE(stopped == WAIT_OBJECT_0);
#endif
    Job job; REQUIRE(queue.getJob(id, job)); REQUIRE(job.status == JobStatus::Cancelled);
    REQUIRE_FALSE(r.destination.existsAsFile());
}
TEST_CASE("R31: discovered supported renderer produces a real PDF", "[r31][score-export]") {
    Fixture f; auto request = f.request("success"); request.renderer = scorePdfRenderer();
    if (request.renderer.isEmpty()) { SKIP("Edge unavailable; installation guidance remains the supported refusal"); }
    std::string error, result;
    const bool ok = exportScorePdf(request, [] { return false; }, error, result);
    INFO(error);
    REQUIRE(ok);
    REQUIRE(result == request.destination.getFullPathName().toStdString());
    REQUIRE(request.destination.getSize() > 100);
}

TEST_CASE("R31: launcher exits before its owned child finishes the PDF", "[r31][score-export]") {
    Fixture f; auto request = f.request("proxy");
    std::string error, result;
    const bool ok = exportScorePdf(request, [] { return false; }, error, result, 2500);
    INFO(error); REQUIRE(ok);
    REQUIRE(result == request.destination.getFullPathName().toStdString());
    REQUIRE(request.destination.getSize() > 100);
    REQUIRE(f.root.findChildFiles(juce::File::findDirectories, false).isEmpty());
}
