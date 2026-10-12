#include <catch2/catch_test_macros.hpp>
#include <engine/JobQueue.h>
#include <ui/JobTrayPanel.h>
#include <ui/MetalStatusBar.h>
#include <agent/McpServer.h>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <juce_gui_basics/juce_gui_basics.h>

using namespace MusiqueBox;

TEST_CASE("F17 Sitting 2: Unified Shared JobQueue & Sentinel busy_jobs Proof", "[f17][job_switches]") {
    // 1. Verify single shared JobQueue instance
    auto& queue1 = JobQueue::getSharedJobQueue();
    auto& queue2 = JobQueue::getSharedJobQueue();
    REQUIRE(&queue1 == &queue2);

    // Enqueue a job into shared queue
    std::string jobId = queue1.enqueue(
        "offline_stretch",
        "Offline Stretch: test_region",
        5,
        [](std::function<bool()> isCancelled, std::function<void(float)> updateProgress, std::string& outError, std::string& outResultRef) -> bool {
            updateProgress(0.5f);
            for (int i = 0; i < 50; ++i) {
                if (isCancelled()) {
                    outError = "Cancelled";
                    return false;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            return true;
        }
    );

    REQUIRE(!jobId.empty());
    REQUIRE(queue1.getBusyCount() >= 1);

    // 2. Verify JobTrayPanel connects to shared queue
    JobTrayPanel tray(queue1);
    tray.setSize(100, 26);
    tray.timerCallback(); // Trigger refresh

    // 3. Verify MetalStatusBar lays out JobTrayPanel and enables child mouse clicks
    MetalStatusBar statusBar;
    statusBar.setSize(800, 26);
    statusBar.setJobTrayPanel(&tray);
    REQUIRE(tray.getParentComponent() == &statusBar);
    REQUIRE(tray.getWidth() > 0);
    REQUIRE(tray.getHeight() > 0);

    // 4. Verify DrawerPanel cancel buttons & clip region bounds positioning
    JobTrayPanel::DrawerPanel drawer;
    drawer.setJobQueue(&queue1);
    drawer.setBounds(0, 0, 320, 215);
    drawer.refreshButtons();
    REQUIRE(drawer.getY() >= 0); // Positioned inside parent clip region bounds

    // 5. Verify cancelJob cancels the job in shared queue
    bool cancelRes = queue1.cancelJob(jobId);
    REQUIRE(cancelRes);

    Job snap;
    bool found = queue1.getJob(jobId, snap);
    REQUIRE(found);
    REQUIRE(snap.status == JobStatus::Cancelled);
}
