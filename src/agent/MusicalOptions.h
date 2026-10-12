/**
 * MusicalOptions — the one shared route from "a selected passage + a request"
 * to musical options, used by BOTH the GUI's Explore panel and the MCP tools
 * (F54 stage 1 + 3). Neither surface holds musical logic of its own.
 *
 * It gathers the selected notes from the live song (never changing it),
 * refuses stale revisions, runs theory/MusicalOperations, keeps the full result
 * in a small per-song store so the 8 KiB reply can page detail, and turns one
 * chosen option into an ordinary F50 proposal (Original / Option / Keep / Reject).
 *
 * Threading: message thread only, like CollaborationWorkspace.
 */
#pragma once
#include <juce_core/juce_core.h>
#include <state/StateModels.h>
#include <map>
#include <string>

namespace MusiqueBox {

struct MusicalOptionsResult {
    juce::var data;
    std::string error;
    explicit operator bool() const { return error.empty(); }
};

class MusicalOptionStore {
public:
    static MusicalOptionStore& instance();

    /** Runs an operation on the selected passage. The song is read, never written. */
    MusicalOptionsResult request(const ProjectState& live, const juce::var& request);
    /** One page (16 edits) of one option's edits; refuses a moved song or selection. */
    MusicalOptionsResult detail(const ProjectState& live, const juce::var& args) const;
    /** Turns one option into an F50 proposal through CollaborationWorkspace::submit. */
    MusicalOptionsResult submit(ProjectState& live, const juce::var& args);

    /** Song switch / New / Open: forget this song's results. */
    void clearForProject(const std::string& projectId);
    size_t countFor(const std::string& projectId) const;
    void clearForTests() { mResults.clear(); mNextId = 1; }

private:
    struct Stored {
        std::string projectId, sourceRevision, selectionRevision, intention, operation;
        double startBeat{0.0}, endBeat{0.0};
        juce::var full;   // the complete result, every edit of every option
    };
    const Stored* findFresh(const ProjectState& live, const std::string& id, std::string& error) const;
    void remember(const std::string& id, Stored stored);
    std::map<std::string, Stored> mResults;
    int mNextId{1};
};

/** Keeps a reply inside 8 KiB by dropping edit lists first, then trimming sentences. */
juce::var fitMusicalEnvelope(const juce::var& full, size_t limitBytes = 8192);

} // namespace MusiqueBox
