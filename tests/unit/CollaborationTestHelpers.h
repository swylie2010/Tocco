/** Await F56's asynchronous source/preview verification after the immutable
 * checkpoint. Explicit approval is supplied by the test's scripted user. */
#pragma once
#include <agent/CollaborationProposals.h>
#include <chrono>
#include <thread>
inline MusiqueBox::ProposalResult finishVerifiedKeep(MusiqueBox::CollaborationWorkspace& workspace,
    const std::string& id, MusiqueBox::ProjectState& song, MusiqueBox::UndoStack& history, MusiqueBox::JobQueue& queue) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(40);
    while (std::chrono::steady_clock::now() < deadline) {
        auto result = workspace.requestAcceptance(id, song, history, queue, true);
        if (!result || result.data.getProperty("status", "").toString() == "accepted") return result;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return {{}, "Timed out awaiting comparison content verification."};
}
