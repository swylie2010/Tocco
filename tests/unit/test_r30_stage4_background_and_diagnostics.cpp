#include <catch2/catch_test_macros.hpp>
#include <common/AppLogger.h>
#include <common/AppPaths.h>
#include <engine/JobQueue.h>
#include <engine/AudioEngine.h>
#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <ui/MainComponent.h>
#include <juce_core/juce_core.h>

#include "TestFixtures.h"

#include <atomic>
#include <chrono>
#include <thread>

using namespace MusiqueBox;
using namespace std::chrono_literals;

namespace {
bool waitUntil(const std::function<bool()>& condition, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!condition() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(5ms);
    return condition();
}

void makeOversizeLog(const juce::File& file) {
    file.deleteFile();
    juce::FileOutputStream out(file);
    REQUIRE(out.openedOk());
    REQUIRE(out.setPosition(8LL * 1024LL * 1024LL));
    REQUIRE(out.writeByte(0));
}
}

TEST_CASE("R30 s4: a library crawl cannot monopolize explicit work", "[r30s4]") {
    JobQueue queue;
    std::atomic<bool> releaseScan{false};
    std::atomic<bool> scanStarted{false};
    std::atomic<bool> explicitStarted{false};
    auto scan = queue.enqueue("loop_verify", "Slow corpus", 10,
        [&](auto cancelled, auto, std::string& error, std::string&) {
            scanStarted.store(true);
            while (!releaseScan.load() && !cancelled()) std::this_thread::sleep_for(5ms);
            if (cancelled()) { error = "cancelled"; return false; }
            return true;
        }, nullptr, "", nullptr, {}, JobLane::Background, "library:generation-1");
    REQUIRE_FALSE(scan.empty());
    REQUIRE(waitUntil([&] { return scanStarted.load(); }, 1s));

    const auto dispatched = std::chrono::steady_clock::now();
    auto explicitJob = queue.enqueue("version_save", "Save version", 1,
        [&](auto, auto, std::string&, std::string&) { explicitStarted.store(true); return true; });
    REQUIRE_FALSE(explicitJob.empty());
    REQUIRE(waitUntil([&] { return explicitStarted.load(); }, 2s));
    REQUIRE(std::chrono::steady_clock::now() - dispatched < 2s);
    releaseScan.store(true);
}

TEST_CASE("R30 s4: identical in-flight library generations deduplicate", "[r30s4]") {
    JobQueue queue;
    std::atomic<bool> release{false};
    std::atomic<int> executions{0};
    auto work = [&](auto cancelled, auto, std::string& error, std::string&) {
        ++executions;
        while (!release.load() && !cancelled()) std::this_thread::sleep_for(5ms);
        if (cancelled()) { error = "cancelled"; return false; }
        return true;
    };
    const auto first = queue.enqueue("loop_verify", "Corpus", 2, work, nullptr, "", nullptr, {},
                                     JobLane::Background, "library:generation-same");
    const auto duplicate = queue.enqueue("loop_verify", "Corpus again", 2, work, nullptr, "", nullptr, {},
                                         JobLane::Background, "library:generation-same");
    REQUIRE(first == duplicate);
    REQUIRE(waitUntil([&] { return executions.load() == 1; }, 1s));
    release.store(true);
}

TEST_CASE("R30 s4: diagnostics rotate at eight MiB and stay readable while open", "[r30s4]") {
    const auto root = configureIsolatedTestDataRoot("r30s4-log-" + juce::Uuid().toString().toStdString());
    const auto logs = root.getChildFile("logs");
    REQUIRE(logs.createDirectory());
    const auto active = logs.getChildFile("tocco_app.log");
    closeGlobalAppLog();

    for (int i = 0; i < 6; ++i) {
        closeGlobalAppLog();
        makeOversizeLog(active);
        writeGlobalAppLog("R30", "rotation " + std::to_string(i));
    }

    juce::Array<juce::File> files;
    logs.findChildFiles(files, juce::File::findFiles, false, "tocco_app.log*");
    REQUIRE(files.size() <= 4);
    REQUIRE(logs.getChildFile("tocco_app.log.1").existsAsFile());
    juce::FileInputStream reader(active);
    REQUIRE(reader.openedOk());
    REQUIRE(reader.readEntireStreamAsString().contains("rotation 5"));
    closeGlobalAppLog();
    root.deleteRecursively();
}

TEST_CASE("R30 s4: freeze refusal reaches the initiating status with the track and engine reason", "[r30s4]") {
    const auto root = juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getChildFile("Tocco_R30_S4_Freeze_" + juce::Uuid().toString());
    REQUIRE(root.createDirectory());
    ProjectState project;
    project.projectId = "r30s4-freeze";
    project.projectFilePath = root.getChildFile("song.tocco").getFullPathName().toStdString();
    project.sandboxProjectRoot = root.getFullPathName().toStdString();
    Track track;
    track.id = "ducked";
    track.name = "Lead Vocal";
    track.type = TrackType::Audio;
    InsertEffect insert;
    insert.id = "compressor";
    insert.sidechainTrackId = "drum-bus";
    track.inserts.push_back(insert);
    project.tracks.push_back(track);
    UndoStack undo;
    auto engine = TestFixtures::makeEngine();
    auto main = TestFixtures::makeMainComponent(project, *engine, undo);
    const auto before = serializeProject(project, 0.0, false);

    const bool priorHeadless = gIsHeadlessTesting;
    gIsHeadlessTesting = false;
    main->triggerFreezeTrackCommand("ducked");
    gIsHeadlessTesting = priorHeadless;
    REQUIRE(waitUntil([&] { return main->getStatusText().contains("Freeze failed"); }, 2s));
    REQUIRE(main->getStatusText().contains("Lead Vocal"));
    REQUIRE(main->getStatusText().contains("drum-bus"));
    REQUIRE(serializeProject(project, 0.0, false) == before);
    juce::Array<juce::File> frozenFiles;
    root.getChildFile("frozen_audio").findChildFiles(frozenFiles, juce::File::findFiles, false, "*.wav");
    REQUIRE(frozenFiles.isEmpty());
    main.reset();
    root.deleteRecursively();
}
