/**
 * CollaborationPreview renders a proposal against its untouched source song
 * through OfflineRenderService. A queued job owns temporary WAV references;
 * no sample calculation runs on the audio or message thread.
 */
#pragma once
#include <agent/CollaborationProposals.h>
#include <engine/AudioMeasurements.h>
#include <engine/AuditionFile.h>
#include <engine/JobQueue.h>
#include <engine/OfflineRenderService.h>

namespace MusiqueBox {

struct CollaborationPreview {
    juce::int64 renderedAtMs = 0;
    bool usesPlugins = false;
    std::string originalFile, candidateFile, ownedFolder, sourceRevision, proposalId, sourceFingerprint;
    std::string candidateFingerprint;
    // RENDER-STAGE measurements: the floating-point buffers the renderer produced, BEFORE any protective gain
    // (exact, not sampled). These are the raw measures and are kept as they always were.
    AudioMeasurements original, candidate;
    double originalRenderPeak{0.0}, candidateRenderPeak{0.0};   // exact linear peaks of those buffers
    // PLAYBACK-FILE measurements (R30 s2, A30-05): the decoded 16-bit files a person is played, with hash, rate
    // and frame count. Distinct on purpose -- one describes the render, the other the file.
    AuditionFileMeasure originalFileInfo, candidateFileInfo;
    // The ONE gain both files were written with so that neither clips. 1.0 unless either render exceeded full
    // scale, in which case both are scaled alike and their difference in level is unchanged.
    double commonGain{1.0};
    double startBeat{0.0}, endBeat{0.0}, renderSeconds{0.0};
    int sampleRate{44100};
    std::string error;
    bool ok{false};
    juce::var toVar() const;
};

/** Render and measure aligned original/candidate audio on a worker or in a test. */
CollaborationPreview renderCollaborationPreview(const ProjectState& source,
    const CollaborationProposal& proposal, const juce::File& ownedFolder,
    std::function<bool()> cancelled = {}, std::function<void(float)> progress = {});

/** Enqueue the bounded render. The result_ref is the structured preview JSON. */
std::string enqueueCollaborationPreview(const ProjectState& source,
    const CollaborationProposal& proposal, JobQueue& queue);

/** Remove only a proposal's verified owned temporary preview folder. */
bool removeOwnedCollaborationPreview(const std::string& resultJson, std::string& error);
} // namespace MusiqueBox
