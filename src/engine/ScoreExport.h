/** ScoreExport owns a bounded renderer process and private staging files. Workers
    receive immutable score data; they never retain a view or mutate a song. */
#pragma once
#include <juce_core/juce_core.h>
#include <functional>

namespace MusiqueBox {
struct ProjectState;
class JobQueue;
struct ScoreExportRequest {
    juce::File destination;
    juce::String html;
    juce::StringArray renderer; // executable and optional fixed arguments
};
/** Discover installed Edge; an empty result requires installation guidance. */
juce::StringArray scorePdfRenderer();
/** Render an immutable MusicXML snapshot on a job worker, using a private toolkit. */
juce::String scoreExportHtml(const std::string& xml, int scale);
/** Process adapter: the shared GUI/MCP route always uses 60000 ms; fixture callers may shorten it.
    Export without touching destination until validated success. No Undo: external file. */
bool exportScorePdf(const ScoreExportRequest&, const std::function<bool()>& cancelled,
                    std::string& error, std::string& result, int processDeadlineMs = 60000);
/** Shared GUI/MCP enqueue path, message thread only. Returns job ID or named error. */
std::string enqueueScoreExport(const ProjectState&, const std::string& trackId,
    const juce::File& destination, int scale, JobQueue&, std::string& error);
}
