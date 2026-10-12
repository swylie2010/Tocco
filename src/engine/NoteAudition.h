/** F60 explicit audition-on-edit. Render the actual track instrument on a private
 * one-note snapshot. PreviewOwner owns output; an editor lifetime flag prevents
 * a late job delivery from playing after the editor closes or switches regions.
 */
#pragma once
#include <state/CommandVocabulary.h>
#include <engine/PreviewSources.h>

namespace MusiqueBox {
/** Build a short isolated instrument snapshot without recording or song mutation. */
inline std::shared_ptr<ProjectState> noteAuditionSnapshot(const ProjectState& song, const Track& track, const MidiNote& note) {
    auto copy = std::make_shared<ProjectState>();
    copy->bpm = 120; copy->sandboxProjectRoot = song.sandboxProjectRoot;
    copy->projectFilePath = song.projectFilePath; copy->tuningSystems = song.tuningSystems;
    Track chosen = track; chosen.regions.clear(); chosen.isArmed = false;
    chosen.isMuted = false; chosen.isSoloed = false; chosen.isFrozen = false;
    chosen.outputTrackId.clear(); chosen.sends.clear(); chosen.automationLanes.clear();
    Region r; r.id = "note_audition"; r.type = RegionType::Midi; r.lengthBeats = 2;
    MidiNote sounding = note; sounding.startBeat = 0; sounding.lengthBeats = 0.5;
    r.midiNotes = {sounding}; chosen.regions.push_back(r); copy->tracks = {std::move(chosen)};
    return copy;
}

/** Start one bounded job, returning its cancellation identity. Lifetime belongs
 * to the editor, not the worker; cancelled/superseded jobs never claim output. */
inline std::string auditionEditedNote(const ProjectState& song, const Track& track, const MidiNote& note,
    PreviewOwner& owner, std::shared_ptr<bool> alive, const std::string& label) {
    const int rate = owner.outputRate(); if (rate < 8000) return {};
    auto snapshot = noteAuditionSnapshot(song, track, note);
    auto result = std::make_shared<OfflineRenderResult>();
    auto delivery = owner.prepareDelivery(PreviewKind::Instrument, label);
    return JobQueue::getSharedJobQueue().enqueue("audition_note", "Hear edited note", 3,
        [snapshot, result, rate](auto cancelled, auto progress, auto& error, auto& out) {
            OfflineRenderParams p; p.sampleRate = rate; p.endBeat = 2;
            p.includeMasterChain = false; p.renderTargetPreFader = true;
            p.targetTrackOrBusId = snapshot->tracks.front().id;
            const auto deadline = juce::Time::getMillisecondCounterHiRes() + 10000;
            p.isCancelled = [cancelled, deadline] { return cancelled() || juce::Time::getMillisecondCounterHiRes() >= deadline; };
            p.onProgress = progress; *result = OfflineRenderService::renderToBuffer(*snapshot, p);
            error = result->errorMessage; out = "Edited-note preview"; return result->success;
        }, [alive, result, delivery](const Job& job) {
            if (job.status != JobStatus::Done) return;
            juce::MessageManager::callAsync([alive, result, delivery] {
                if (!*alive) return;
                auto pcm = std::make_shared<juce::AudioBuffer<float>>(std::move(result->buffer));
                std::string why; delivery(std::make_shared<SharedBufferSource>(pcm), why);
            });
        });
}
}
