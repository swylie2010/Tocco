#include "StalenessEvaluator.h"
#include "../agent/GuestServiceClient.h"
#include <juce_core/juce_core.h>
#include <cmath>
#include <sstream>

namespace state {

static bool areDoublesClose(double a, double b, double tol = 1e-4) {
    return std::abs(a - b) <= tol;
}

static std::string cleanLyric(const std::string& raw) {
    if (raw.empty()) return "";
    std::string s = raw;
    if (s.front() == '-') s.erase(s.begin());
    if (!s.empty() && s.back() == '-') s.pop_back();
    return s;
}

using namespace MusiqueBox;

StalenessResult evaluateStaleness(const ProjectState& project, const Region& generatedRegion) {
    StalenessResult result;

    if (!generatedRegion.isGenerated) {
        result.isStale = false;
        result.cause = StalenessResult::Cause::NeverGenerated;
        result.reason = "";
        return result;
    }

    if (generatedRegion.singingRequestPayload.empty()) {
        result.isStale = true;
        result.cause = StalenessResult::Cause::PayloadDiffers;
        result.reason = "Vocal region has no stored singing request payload.";
        std::cout << "[STALENESS DEBUG] " << result.reason << std::endl;
        return result;
    }

    juce::var storedJson = juce::JSON::parse(generatedRegion.singingRequestPayload);
    if (storedJson.isVoid() || !storedJson.isObject()) {
        result.isStale = true;
        result.cause = StalenessResult::Cause::PayloadDiffers;
        result.reason = "Stored singing request payload is unparseable JSON.";
        std::cout << "[STALENESS DEBUG] " << result.reason << std::endl;
        return result;
    }

    // Check if source MIDI track exists
    const Track* sourceTrack = nullptr;
    for (const auto& track : project.tracks) {
        if (track.id == generatedRegion.sourceMidiTrackId) {
            sourceTrack = &track;
            break;
        }
    }

    if (!sourceTrack) {
        result.isStale = true;
        result.cause = StalenessResult::Cause::SourceGone;
        result.reason = "The source MIDI track for this vocal take was deleted.";
        std::cout << "[STALENESS DEBUG] " << result.reason << std::endl;
        return result;
    }

    // Check if source MIDI region exists (if specified)
    if (!generatedRegion.sourceMidiRegionId.empty()) {
        bool regionFound = false;
        for (const auto& r : sourceTrack->regions) {
            if (r.id == generatedRegion.sourceMidiRegionId) {
                regionFound = true;
                break;
            }
        }
        if (!regionFound) {
            result.isStale = true;
            result.cause = StalenessResult::Cause::SourceGone;
            result.reason = "The source MIDI region for this vocal take was deleted.";
            std::cout << "[STALENESS DEBUG] " << result.reason << std::endl;
            return result;
        }
    }

    ProjectState projCopy = project;
    GuestServiceClient dummyClient(projCopy);
    juce::File dummyFile("");
    juce::var newPayloadVar = dummyClient.createSingingPayload(
        project,
        generatedRegion.sourceMidiTrackId,
        generatedRegion.sourceMidiRegionId,
        generatedRegion.startBeat,
        generatedRegion.lengthBeats,
        dummyFile,
        44100
    );

    if (newPayloadVar.isVoid() || !newPayloadVar.isObject()) {
        result.isStale = true;
        result.cause = StalenessResult::Cause::PayloadDiffers;
        result.reason = "Could not generate fresh singing request payload from current project state.";
        std::cout << "[STALENESS DEBUG] " << result.reason << std::endl;
        return result;
    }

    auto* storedObj = storedJson.getDynamicObject();
    auto* newObj = newPayloadVar.getDynamicObject();

    // Field comparison list & exclusions:
    // Excluded fields from top-level comparison:
    // 1. "filePath": The dummy audio file path / destination audio path varies per call or environment and is not musical content.
    // Excluded fields from notes array elements:
    // None - notes pitch, onset, duration, lyric, melisma are all musical content.

    // 1. Compare top-level musical properties: project_key, project_scale, bpm, beats, start_beat
    if (storedObj->hasProperty("project_key") && newObj->hasProperty("project_key") &&
        storedObj->getProperty("project_key").toString() != newObj->getProperty("project_key").toString()) {
        result.isStale = true;
        result.cause = StalenessResult::Cause::PayloadDiffers;
        result.reason = "Project key signature changed.";
        return result;
    }
    if (storedObj->hasProperty("project_scale") && newObj->hasProperty("project_scale") &&
        storedObj->getProperty("project_scale").toString() != newObj->getProperty("project_scale").toString()) {
        result.isStale = true;
        result.cause = StalenessResult::Cause::PayloadDiffers;
        result.reason = "Project scale changed.";
        return result;
    }
    // Note (Milestone F3b §2.4): A project tempo (BPM) change alone does NOT make a generated region stale.
    // The generated audio is time-stretched by default to match the new project tempo, while the underlying source melody remains unchanged.

    double storedBeats = (double)storedObj->getProperty("beats");
    double newBeats = (double)newObj->getProperty("beats");
    if (!areDoublesClose(storedBeats, newBeats)) {
        result.isStale = true;
        result.cause = StalenessResult::Cause::PayloadDiffers;
        result.reason = "Region beat length changed.";
        return result;
    }
    double storedStartBeat = (double)storedObj->getProperty("start_beat");
    double newStartBeat = (double)newObj->getProperty("start_beat");
    if (!areDoublesClose(storedStartBeat, newStartBeat)) {
        result.isStale = true;
        result.cause = StalenessResult::Cause::PayloadDiffers;
        result.reason = "Region start position changed.";
        return result;
    }

    // 2. Compare notes array
    juce::var storedNotesVar = storedObj->getProperty("notes");
    juce::var newNotesVar = newObj->getProperty("notes");
    if (!storedNotesVar.isArray() || !newNotesVar.isArray()) {
        result.isStale = true;
        result.cause = StalenessResult::Cause::PayloadDiffers;
        result.reason = "Notes payload structure changed.";
        return result;
    }

    auto* storedNotesArr = storedNotesVar.getArray();
    auto* newNotesArr = newNotesVar.getArray();

    if (storedNotesArr->size() != newNotesArr->size()) {
        result.isStale = true;
        result.cause = StalenessResult::Cause::PayloadDiffers;
        int diff = std::abs((int)storedNotesArr->size() - (int)newNotesArr->size());
        std::ostringstream ss;
        ss << diff << " note" << (diff == 1 ? "" : "s") << " added or removed.";
        result.reason = ss.str();
        return result;
    }

    int pitchChanges = 0;
    int lyricChanges = 0;
    int timingChanges = 0;

    for (int i = 0; i < storedNotesArr->size(); ++i) {
        auto* sn = (*storedNotesArr)[i].getDynamicObject();
        auto* nn = (*newNotesArr)[i].getDynamicObject();
        if (!sn || !nn) continue;

        int sPitch = (int)sn->getProperty("pitch");
        int nPitch = (int)nn->getProperty("pitch");
        if (sPitch != nPitch) {
            pitchChanges++;
        }

        juce::String sRawLyric = sn->getProperty("lyric").toString();
        juce::String nRawLyric = nn->getProperty("lyric").toString();
        if (cleanLyric(sRawLyric.toStdString()) != cleanLyric(nRawLyric.toStdString())) {
            lyricChanges++;
        }

        double sOnset = sn->hasProperty("start_beat") ? (double)sn->getProperty("start_beat") : (double)sn->getProperty("onset_beat");
        double nOnset = nn->hasProperty("start_beat") ? (double)nn->getProperty("start_beat") : (double)nn->getProperty("onset_beat");
        double sDur = sn->hasProperty("length_beats") ? (double)sn->getProperty("length_beats") : (double)sn->getProperty("duration_beats");
        double nDur = nn->hasProperty("length_beats") ? (double)nn->getProperty("length_beats") : (double)nn->getProperty("duration_beats");
        if (!areDoublesClose(sOnset, nOnset) || !areDoublesClose(sDur, nDur)) {
            timingChanges++;
        }
    }

    if (pitchChanges > 0 || lyricChanges > 0 || timingChanges > 0) {
        result.isStale = true;
        result.cause = StalenessResult::Cause::PayloadDiffers;
        std::ostringstream ss;
        bool first = true;
        if (pitchChanges > 0) {
            ss << pitchChanges << " note pitch" << (pitchChanges == 1 ? "" : "es") << " changed";
            first = false;
        }
        if (lyricChanges > 0) {
            if (!first) ss << ", ";
            ss << lyricChanges << " lyric" << (lyricChanges == 1 ? "" : "s") << " changed";
            first = false;
        }
        if (timingChanges > 0) {
            if (!first) ss << ", ";
            ss << timingChanges << " note timing" << (timingChanges == 1 ? "" : "s") << " changed";
        }
        ss << ".";
        result.reason = ss.str();
        return result;
    }

    result.isStale = false;
    result.cause = StalenessResult::Cause::Fresh;
    result.reason = "";
    return result;
}

} // namespace state
