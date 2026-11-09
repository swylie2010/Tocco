/**
 * IdeaFromCorrection.cpp -- see IdeaFromCorrection.h.
 */
#include <state/IdeaFromCorrection.h>

#include <engine/DeliveryReading.h>   // delivery::clock, the sheet's own way of writing a moment
#include <state/StateModels.h>

#include <juce_core/juce_core.h>

namespace MusiqueBox {
namespace {

const HeardPoint* pointCalled(const ProjectState& song, const std::string& id) {
    for (const auto& p : song.heardSheet) if (p.id == id) return &p;
    return nullptr;
}

/** "\"Vocal\"", or "region r1" when the recording's track is gone. */
std::string recordingName(const ProjectState& song, const std::string& regionId) {
    for (const auto& track : song.tracks)
        for (const auto& region : track.regions) if (region.id == regionId) return "\"" + track.name + "\"";
    return "region " + regionId;
}

std::string songName(const ProjectState& song) {
    if (song.projectFilePath.empty()) return "an unsaved song";
    return "\"" + juce::File(song.projectFilePath).getFileNameWithoutExtension().toStdString() + "\"";
}

/** The part of the line that names the correction, without the date: two proposals from the same correction share it. */
std::string correctionKey(const ProjectState& song, const HeardPoint& p) {
    std::string out = "On the What I Heard sheet of " + songName(song) + ", " + p.id + " at " + delivery::clock(p.atSeconds)
                    + " in " + recordingName(song, p.regionId) + ", the person ";
    if (p.writtenBy == "person") return out + "wrote: \"" + p.text + "\"";
    return out + "changed it to: \"" + p.text + "\" (the AI had written: \"" + p.aiWrote + "\")";
}

std::string today() { return juce::Time::getCurrentTime().formatted("%Y-%m-%d").toStdString(); }

} // namespace

std::string correctionLine(const ProjectState& song, const std::string& pointId, std::string& error) {
    error.clear();
    const auto* p = pointCalled(song, pointId);
    if (!p) { error = "There is no point " + pointId + " on this song's What I Heard sheet."; return {}; }
    if (p->writtenBy != "person" && p->aiWrote.empty()) {
        error = "Point " + pointId + " is an AI's, not yet changed by the person, so it is not a correction. Only what "
                "the person wrote or changed can become an idea; ask them what they hear there.";
        return {};
    }
    return correctionKey(song, *p) + ". Proposed by an AI, " + today() + ".";
}

std::string proposeIdeaFromCorrection(const ProjectState& song, const std::string& pointId, MusicalIdea& idea) {
    std::string error;
    const auto line = correctionLine(song, pointId, error);
    if (line.empty()) return error;
    const auto key = correctionKey(song, *pointCalled(song, pointId));
    std::string loadError;
    for (const auto& existing : loadMusicalIdeas(loadError))
        if (existing.fromCorrection.compare(0, key.size(), key) == 0)
            return "An idea was already proposed from this correction: " + existing.id + " (\"" + existing.name
                   + "\"). Change that one only if the person asks.";
    if (!loadError.empty()) return loadError;
    idea.id.clear();
    idea.addedBy = "an AI";
    idea.status = "unchecked";        // waiting for the person's word; only they check it
    idea.fromCorrection = line;
    return saveMusicalIdea(idea);
}

} // namespace MusiqueBox
