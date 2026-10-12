#pragma once

#include <state/StateModels.h>
#include <string>
#include <vector>

namespace MusiqueBox {

/** One source of truth for every singing-voice door (F38c sitting 1). */
inline std::string resolveEffectiveVoice(const ProjectState& project,
                                         const std::string& targetTrackId,
                                         const std::string& sourceRegionId,
                                         const std::string& explicitVoice,
                                         const std::vector<std::string>& availableVoices) {
    if (!explicitVoice.empty()) return explicitVoice;
    for (const auto& track : project.tracks) {
        for (const auto& region : track.regions) {
            if (region.id != sourceRegionId) continue;
            if (!region.voiceId.empty()) return region.voiceId;
            if (!track.voiceId.empty()) return track.voiceId;
        }
    }
    for (const auto& track : project.tracks) {
        if (track.id == targetTrackId && !track.voiceId.empty()) return track.voiceId;
    }
    if (!project.defaultVoiceId.empty()) return project.defaultVoiceId;
    return availableVoices.empty() ? std::string{} : availableVoices.front();
}

} // namespace MusiqueBox
