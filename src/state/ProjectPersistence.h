/** Transactional project persistence shared by GUI and command entry points. */
#pragma once

#include <state/StateModels.h>
#include <juce_core/juce_core.h>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace MusiqueBox {

class UndoStack;
class JobQueue;

struct SaveProjectOptions {
    /** Optional deterministic test seam. Production leaves this empty. */
    std::function<bool(const juce::File&, const juce::File&, std::string&)> copyFile;
};

struct SaveProjectResult {
    bool success{false};
    std::string error;
    ProjectState savedProject;
    std::string projectId;
    std::string contentHash;
    std::vector<std::string> carriedRefs;
    bool jobHistorySaved{false};
    bool undoHistorySaved{false};
};

std::string projectContentHash(const ProjectState& project);

/** A missing marker is accepted for legacy projects. If one is present it must
    describe the exact project identity and revision that was loaded. */
bool validateProjectCommit(const juce::File& projectFile,
                           const std::string& expectedProjectId,
                           const std::string& expectedContentHash,
                           std::string& error);

SaveProjectResult saveProjectTransaction(const ProjectState& sourceProject,
                                         const juce::File& destination,
                                         const UndoStack* undoStack,
                                         const JobQueue* jobQueue,
                                         const SaveProjectOptions* options = nullptr);

} // namespace MusiqueBox
