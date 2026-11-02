/** Compile song pitch changes into immutable playback data on the state thread.
 * Sustained MIDI is rearticulated at a change. Stored notes and tuning IDs stay
 * unchanged; semitones shift the mapped frequency, never the tuning degree.
 */
#pragma once
#include <engine/AudioEngine.h>

namespace MusiqueBox {
/** Locate ordinary and generated-layer tracks without allocating another ID. */
inline const Track* transpositionTrack(const ProjectState& project, const std::string& id) {
    for (const auto& track : project.tracks)
        if (id == track.id || (id.starts_with(track.id) && id.compare(track.id.size(), 8, "::take::") == 0)) return &track;
    return nullptr;
}

inline bool followsTransposition(const Track* track) {
    return track && track->followProjectTranspose && track->type != TrackType::Drummer;
}

/** Split only at actual pitch changes; note-off retains its note-on's pitch. */
inline void compileNoteTransposition(const ProjectState& project, const EngineMidiNote& note,
                                     std::vector<EngineMidiNote>& output) {
    const bool follows = !note.projectTransposeApplied && followsTransposition(transpositionTrack(project, note.trackId));
    double start = note.startBeat;
    auto emit = [&](double end) {
        auto part = note; part.startBeat = start; part.endBeat = end;
        const int offset = follows ? project.transpositionMap.valueAtBeat(start, project.projectTranspose) : 0;
        part.pitch = std::clamp(note.pitch + offset, 0, 127);
        part.projectTransposeApplied = true;
        output.push_back(std::move(part)); start = end;
    };
    const auto& events = project.transpositionMap.events;
    const auto first = std::upper_bound(events.begin(), events.end(), note.startBeat,
        [](double beat, const auto& event) { return beat < event.startBeat; });
    if (follows) for (auto current = first; current != events.end(); ++current) {
        const auto& event = *current;
        if (event.startBeat >= note.endBeat) break;
        if (event.startBeat > start && std::clamp(note.pitch + event.semitones, 0, 127)
            != std::clamp(note.pitch + project.transpositionMap.valueAtBeat(start, project.projectTranspose), 0, 127)) emit(event.startBeat);
    }
    emit(note.endBeat);
}

/** Engine audio retains its region identity and source window across changes. */
inline void compileAudioTransposition(const ProjectState& project, AudioEngine::EngineAudioRegion& region) {
    region.projectTransposeApplied = true;
    const auto* track = transpositionTrack(project, region.trackId);
    if (!followsTransposition(track) || track->isFrozen || region.fixedPitch) return;
    const int initial = project.transpositionMap.valueAtBeat(region.startBeat, project.projectTranspose);
    if (initial != 0) region.pitchChanges.emplace_back(0, initial);
    int previous = initial;
    for (const auto& event : project.transpositionMap.events) {
        if (event.startBeat <= region.startBeat || event.startBeat >= region.startBeat + region.lengthBeats) continue;
        if (event.semitones == previous) continue;
        region.pitchChanges.emplace_back(project.tempoMap.beatsToSecondsSpan(region.startBeat, event.startBeat, project.bpm),
                                          event.semitones);
        previous = event.semitones;
    }
}

/** Expand repeats on the state thread so later cycles get their own song time. */
inline void appendSongPitchCycles(const ProjectState& project, const AudioEngine::EngineAudioRegion& source,
                                  double cycle, size_t count, std::vector<AudioEngine::EngineAudioRegion>& output) {
    for (size_t i = 0; i < count; ++i) {
        auto part = source;
        if (i != 0) part.regionId += "::song_cycle::" + std::to_string(i);
        part.songLoopOwner = source.regionId;
        part.songLoopStartBeat = source.startBeat; part.songLoopLengthBeats = source.lengthBeats;
        part.startBeat = source.startBeat + i * cycle;
        part.lengthBeats = std::min(cycle, source.lengthBeats - i * cycle);
        part.loopEnabled = false; part.loopLengthBeats = cycle;
        if (part.loopOriginalBpm <= 0) {
            part.loopOriginalBpm = project.tempoMap.getBpmAtBeat(source.startBeat, project.bpm);
            part.loopBpmPolicy = "ignore";
        }
        compileAudioTransposition(project, part);
        output.push_back(std::move(part));
    }
}

/** Refuse excessive expansion before publishing any engine state. */
inline bool compileAudioTranspositionRegions(const ProjectState& project,
    std::vector<AudioEngine::EngineAudioRegion>& regions, std::string& error) {
    std::vector<AudioEngine::EngineAudioRegion> result;
    for (const auto& source : regions) {
        auto prepared = source; compileAudioTransposition(project, prepared);
        const bool interiorChange = std::any_of(prepared.pitchChanges.begin(), prepared.pitchChanges.end(),
            [](const auto& change) { return change.first > 0; });
        if (!source.loopEnabled || (!interiorChange && source.capturedTempoMap.events.empty())) {
            result.push_back(std::move(prepared)); continue;
        }
        const double cycle = source.loopLengthBeats > 0 ? source.loopLengthBeats : source.lengthBeats;
        const double count = std::ceil(source.lengthBeats / cycle);
        if (!std::isfinite(count) || count < 1 || count > 4096 || result.size() + count > 65536) {
            error = "Song transposition exceeds the 4096-cycle per region / 65536-passage playback limit."; return false;
        }
        appendSongPitchCycles(project, source, cycle, static_cast<size_t>(count), result);
    }
    regions = std::move(result);
    return true;
}
} // namespace MusiqueBox
