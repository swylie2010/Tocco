/**
 * CollaborationPreview.cpp produces two actual decoded WAV candidates using
 * the same range, rate and no-tail policy. Measurements describe sound levels;
 * they do not decide whether an option is musically better.
 */
#include <agent/CollaborationPreview.h>
#include <agent/FocusedMusicalContext.h>
#include <agent/CollaborationFingerprint.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <chrono>
#include <cmath>

namespace MusiqueBox {
namespace {
juce::File previewRoot() {
    return juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getChildFile("ToccoCollaborationPreviews");
}
bool owned(const juce::File& folder) {
    return folder.isAChildOf(previewRoot()) && folder != previewRoot();
}
OfflineRenderParams commonParams(const CollaborationProposal& proposal,
    std::function<bool()> cancelled, std::function<void(float)> progress) {
    OfflineRenderParams params;
    params.startBeat = proposal.startBeat; params.endBeat = proposal.endBeat;
    params.sampleRate = 44100; params.includeMasterChain = true;
    params.isCancelled = std::move(cancelled); params.onProgress = std::move(progress);
    return params;
}
// maxSamplesToProcess 0 = every sample. The old 262144 made the level pass skip samples on any range over
// about six seconds, so the reported peak could miss the real one (R30 s2, A30-05).
AudioMeasurements measure(const OfflineRenderResult& render,
                          const CollaborationProposal& proposal) {
    return AudioMeasurementCalculator::compute(render.buffer, render.sampleRate,
        proposal.endBeat - proposal.startBeat, "equal_temperament", nullptr, 0,
        MeasurementStages::Level | MeasurementStages::Loudness);
}
/** Writes one side (16-bit, scaled by the common `gain`), reads it back, and requires the file to match the render. */
bool writeAndVerify(const juce::File& file, OfflineRenderResult& render, double gain, AuditionFileMeasure& info,
                    std::string& error) {
    if (!writeAuditionFile(file, render.buffer, render.sampleRate, 16, gain, info, error)) return false;
    const bool matches = info.sampleRate == render.sampleRate && info.frames == render.numSamples
                      && info.channels == 2;
    if (!matches) error = "Preview WAV failed independent decode: its rate, length or channels differ from the render.";
    return matches;
}
void failAndClean(CollaborationPreview& preview, const juce::File& folder,
                  const std::string& error) {
    preview.error = error;
    if (owned(folder)) folder.deleteRecursively();
}
} // namespace

juce::var CollaborationPreview::toVar() const {
    juce::DynamicObject::Ptr data = new juce::DynamicObject();
    data->setProperty("proposal_id", juce::String(proposalId));
    data->setProperty("source_revision", juce::String(sourceRevision));
    data->setProperty("source_fingerprint", juce::String(sourceFingerprint));
    data->setProperty("candidate_fingerprint", juce::String(candidateFingerprint));
    data->setProperty("rendered_at_ms", renderedAtMs);
    data->setProperty("uses_plugins", usesPlugins);
    data->setProperty("plugin_dependencies", usesPlugins ? "non-reproducible: external dependencies may be unknown" : "no external plugins");
    data->setProperty("comparison_policy", usesPlugins
        ? "Observation-based: listen to these pinned renders; plugin DSP may vary between renders. Unknown external dependencies are not proven identical. Prepare fresh sound before Keep; approval expires after 120 seconds."
        : "Source and rendered-file fingerprints are verified before Keep.");
    data->setProperty("original_preview_ref", juce::String(originalFile));
    data->setProperty("candidate_preview_ref", juce::String(candidateFile));
    data->setProperty("owned_folder", juce::String(ownedFolder));
    data->setProperty("range_start_beat", startBeat);
    data->setProperty("range_end_beat", endBeat);
    data->setProperty("sample_rate_hz", sampleRate);
    data->setProperty("tail_treatment", "none");
    data->setProperty("loudness_matching", "none");
    data->setProperty("level_policy", "Nothing is normalised. If either render exceeds full scale, both files are "
        "written with one common gain so neither clips and their relative level is unchanged. original_measurements "
        "and candidate_measurements are the raw render-stage figures, before that gain; original_file and "
        "candidate_file describe the files as written.");
    data->setProperty("original_render_peak_linear", originalRenderPeak);
    data->setProperty("candidate_render_peak_linear", candidateRenderPeak);
    data->setProperty("original_file", originalFileInfo.toVar());
    data->setProperty("candidate_file", candidateFileInfo.toVar());
    data->setProperty("common_audition_gain", commonGain);
    data->setProperty("common_audition_gain_db", commonGain > 0.0 ? 20.0 * std::log10(commonGain) : -180.0);
    data->setProperty("source_overload", originalRenderPeak > 1.0 || candidateRenderPeak > 1.0);
    data->setProperty("render_seconds", renderSeconds);
    data->setProperty("original_measurements", original.toVar());
    data->setProperty("candidate_measurements", candidate.toVar());
    data->setProperty("measurements_mean_better", false);
    data->setProperty("error", juce::String(error));
    data->setProperty("ok", ok);
    return juce::var(data.get());
}

CollaborationPreview renderCollaborationPreview(const ProjectState& source,
    const CollaborationProposal& proposal, const juce::File& folder,
    std::function<bool()> cancelled, std::function<void(float)> progress) {
    CollaborationPreview out;
    out.proposalId = proposal.id; out.sourceRevision = proposal.sourceRevision;
    out.startBeat = proposal.startBeat; out.endBeat = proposal.endBeat;
    out.ownedFolder = folder.getFullPathName().toStdString();
    if (!owned(folder) || focusedSongRevision(source) != proposal.sourceRevision) {
        out.error = "Preview folder is not owned or proposal source is stale."; return out;
    }
    FingerprintMemo memo;   // N19: one read of each recording for this whole preview
    out.sourceFingerprint = collaborationSourceFingerprint(source, out.error, &memo);
    if (out.sourceFingerprint.empty()) return out;
    out.candidateFingerprint = collaborationSourceFingerprint(proposal.candidate, out.error, &memo);
    if (out.candidateFingerprint.empty()) return out;
    auto began = std::chrono::steady_clock::now();
    auto deadline = [cancelled, began] {
        return (cancelled && cancelled())
            || std::chrono::steady_clock::now() - began > std::chrono::seconds(120);
    };
    if (!folder.createDirectory()) { out.error = "Cannot create owned preview folder."; return out; }
    try {
        auto originalParams = commonParams(proposal, deadline,
            [progress](float p) { if (progress) progress(p * 0.45f); });
        auto original = OfflineRenderService::renderToBuffer(source, originalParams);
        if (!original.success) { failAndClean(out, folder, original.errorMessage); return out; }
        auto candidateParams = commonParams(proposal, deadline,
            [progress](float p) { if (progress) progress(0.45f + p * 0.45f); });
        auto candidate = OfflineRenderService::renderToBuffer(proposal.candidate, candidateParams);
        if (!candidate.success) { failAndClean(out, folder, candidate.errorMessage); return out; }
        if (deadline() || original.sampleRate != candidate.sampleRate
            || original.numSamples != candidate.numSamples) {
            failAndClean(out, folder, "Preview cancelled or original/candidate are not range-aligned.");
            return out;
        }
        if (collaborationSourceFingerprint(source, out.error, &memo) != out.sourceFingerprint
            || collaborationSourceFingerprint(proposal.candidate, out.error, &memo) != out.candidateFingerprint) {
            failAndClean(out, folder, "Comparison source changed while rendering."); return out;
        }
        out.sampleRate = original.sampleRate;
        // Raw render-stage figures FIRST: writing scales the buffers in place when a side is over full scale.
        out.original = measure(original, proposal); out.candidate = measure(candidate, proposal);
        out.originalRenderPeak = auditionBufferPeak(original.buffer);
        out.candidateRenderPeak = auditionBufferPeak(candidate.buffer);
        out.commonGain = commonAuditionGain(out.originalRenderPeak, out.candidateRenderPeak);
        const auto first = folder.getChildFile("original.wav");
        const auto second = folder.getChildFile("candidate.wav");
        std::string error;
        if (!writeAndVerify(first, original, out.commonGain, out.originalFileInfo, error)
            || !writeAndVerify(second, candidate, out.commonGain, out.candidateFileInfo, error)) {
            failAndClean(out, folder, error.empty() ? "Preview WAV failed independent decode." : error);
            return out;
        }
        // A rejection can arrive while the integer WAV writers are finishing.  The
        // queue already marks that job cancelled; this last ownership check makes
        // sure the just-finished files do not outlive the rejected proposal.
        if (deadline()) {
            failAndClean(out, folder, "Preview cancelled after rendering.");
            return out;
        }
        out.originalFile = first.getFullPathName().toStdString();
        out.candidateFile = second.getFullPathName().toStdString();
        out.renderSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
        out.renderedAtMs = juce::Time::getCurrentTime().toMilliseconds();
        out.usesPlugins = collaborationUsesPlugins(source) || collaborationUsesPlugins(proposal.candidate);
        out.ok = true; if (progress) progress(1.0f);
        return out;
    } catch (const std::exception& e) {
        failAndClean(out, folder, std::string("Preview failed: ") + e.what()); return out;
    } catch (...) {
        failAndClean(out, folder, "Preview failed with an unknown rendering error."); return out;
    }
}

std::string enqueueCollaborationPreview(const ProjectState& source,
    const CollaborationProposal& proposal, JobQueue& queue) {
    const auto folder = previewRoot().getChildFile(juce::Uuid().toString());
    ProjectJobContext context;
    context.projectId = proposal.projectId; context.affectedIds = {proposal.id};
    context.outputGeneration = folder.getFileName().toStdString();
    context.sourceRevision = std::stoull(proposal.sourceRevision.substr(0, 16), nullptr, 16);
    auto work = [source, proposal, folder](std::function<bool()> cancelled,
        std::function<void(float)> progress, std::string& error, std::string& resultRef) {
        const auto preview = renderCollaborationPreview(source, proposal, folder,
                                                         cancelled, std::move(progress));
        if (!preview.ok) { error = preview.error; return false; }
        // Close the final race: Reject may arrive after render's last internal
        // check but before JobQueue publishes resultRef.
        if (cancelled && cancelled()) {
            std::string cleanupError;
            removeOwnedCollaborationPreview(
                juce::JSON::toString(preview.toVar(), true).toStdString(), cleanupError);
            error = cleanupError.empty() ? "Preview cancelled after rendering." : cleanupError;
            return false;
        }
        resultRef = juce::JSON::toString(preview.toVar(), true).toStdString();
        return true;
    };
    const int estimate = static_cast<int>(std::clamp(proposal.estimatedSeconds, 1.0, 120.0));
    return queue.enqueue("collaboration_preview", "Compare " + proposal.id,
                         estimate, work, nullptr, "", nullptr, context);
}

bool removeOwnedCollaborationPreview(const std::string& resultJson, std::string& error) {
    const auto data = juce::JSON::parse(juce::String(resultJson));
    const auto folder = juce::File(data.getProperty("owned_folder", "").toString());
    const auto first = juce::File(data.getProperty("original_preview_ref", "").toString());
    const auto second = juce::File(data.getProperty("candidate_preview_ref", "").toString());
    if (!owned(folder) || first.getParentDirectory() != folder || second.getParentDirectory() != folder) {
        error = "Preview cleanup refused: output is outside the owned temporary folder.";
        return false;
    }
    if (folder.deleteRecursively()) return true;
    error = "Could not remove owned preview folder: " + folder.getFullPathName().toStdString();
    return false;
}
} // namespace MusiqueBox
