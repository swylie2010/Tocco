/**
 * HeardSheet.cpp -- see HeardSheet.h.
 */
#include <state/HeardSheet.h>

#include <common/ToccoAudioFormats.h>
#include <engine/DeliveryReading.h>
#include <state/PathUtils.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <set>
#include <sstream>

namespace MusiqueBox {
namespace {

const HeardPoint* findPoint(const ProjectState& song, const std::string& id) {
    for (const auto& p : song.heardSheet) if (p.id == id) return &p;
    return nullptr;
}

/** True once the person has a stake in the point: they wrote it, or changed what the AI wrote. */
bool personsPoint(const HeardPoint& p) { return p.writtenBy == "person" || !p.aiWrote.empty(); }

/** The recording's length in seconds, or -1 when its file cannot be read. Reads a file header. */
double recordingSeconds(const ProjectState& song, const Region& region) {
    std::string ref = region.fileReference;
    for (const auto& take : region.takes) if (take.takeId == region.activeTakeId) ref = take.fileReference;
    const auto file = resolveAssetPath(ref, song);
    juce::AudioFormatManager formats; registerToccoFormats(formats);
    std::unique_ptr<juce::AudioFormatReader> reader(file.existsAsFile() ? formats.createReaderFor(file) : nullptr);
    if (!reader || reader->sampleRate <= 0) return -1.0;
    return static_cast<double>(reader->lengthInSamples) / reader->sampleRate;
}

/** One line of the sheet: when, where, what kind, who, and the words; the AI's original if the person changed it. */
std::string pointLine(const ProjectState& song, const HeardPoint& p) {
    std::string where = "region " + p.regionId;
    for (const auto& track : song.tracks)
        for (const auto& region : track.regions)
            if (region.id == p.regionId) where = "\"" + track.name + "\" (region " + p.regionId + ")";
    std::ostringstream out;
    out << "- " << p.id << " at " << delivery::clock(p.atSeconds) << " in " << where << ", " << p.kind << ", ";
    if (p.writtenBy == "person") out << "written by the person: \"" << p.text << "\"";
    else if (!p.aiWrote.empty()) out << "changed by the person: \"" << p.text << "\" (the AI had written: \"" << p.aiWrote << "\")";
    else out << "written by an AI, not yet changed by the person: \"" << p.text << "\"";
    return out.str() + "\n";
}

} // namespace

const std::vector<std::string>& heardKinds() {
    static const std::vector<std::string> kinds{"about", "mood", "turn", "other"};
    return kinds;
}

std::string heardTextProblem(const std::string& text) {
    if (text.find_first_not_of(" \t\r\n") == std::string::npos) return "A point needs some words.";
    if (text.size() > kMaxHeardPointChars)
        return "A point holds at most " + std::to_string(kMaxHeardPointChars) + " characters; this one has " + std::to_string(text.size()) + ".";
    for (unsigned char c : text)
        if (c < 0x20 && c != '\n' && c != '\t' && c != '\r') return "The words contain a control character; send plain text.";
    return "";
}

std::string heardMomentProblem(const ProjectState& song, const std::string& regionId, double at) {
    for (const auto& track : song.tracks)
        for (const auto& region : track.regions) {
            if (region.id != regionId) continue;
            if (region.type != RegionType::Audio) return "Region " + regionId + " is not a recording; a point is tied to a moment in a recording.";
            if (!std::isfinite(at) || at < 0) return "The moment must be 0 seconds or later.";
            const double length = recordingSeconds(song, region);
            if (length < 0) return "The audio of region " + regionId + " cannot be read, so the moment cannot be checked.";
            if (at > length) return "Region " + regionId + " is " + delivery::clock(length) + " long; " + delivery::clock(at) + " is past its end.";
            return "";
        }
    return "There is no region " + regionId + ".";
}

bool parseHeardMoment(const std::string& typed, double& seconds) {
    const juce::String t = juce::String(typed).trim();
    if (t.isEmpty() || !t.containsOnly("0123456789:.")) return false;
    const int colon = t.indexOfChar(':');
    if (colon != t.lastIndexOfChar(':')) return false;                      // one colon at most
    const auto secondsPart = colon < 0 ? t : t.substring(colon + 1);
    if (secondsPart.isEmpty() || secondsPart.indexOfChar('.') != secondsPart.lastIndexOfChar('.')) return false;
    if (colon >= 0 && (colon == 0 || secondsPart.getDoubleValue() >= 60.0)) return false;   // "1:75" is not a time
    seconds = (colon < 0 ? 0.0 : t.substring(0, colon).getIntValue() * 60.0) + secondsPart.getDoubleValue();
    return std::isfinite(seconds);
}

std::string heardSheetText(const ProjectState& song) {
    if (song.heardSheet.empty())
        return "The What I Heard sheet is empty. Nothing on it is measured: it is what someone heard, each point tied to a "
               "moment in a recording. Add points with add_heard_points; the person sees and corrects them in File > What I Heard.\n";
    auto points = song.heardSheet;
    std::stable_sort(points.begin(), points.end(), [](const HeardPoint& a, const HeardPoint& b) {
        return a.regionId != b.regionId ? a.regionId < b.regionId : a.atSeconds < b.atSeconds; });
    std::ostringstream out;
    out << "What I Heard: " << points.size() << " point(s). Nothing here is measured; it is what someone heard. "
        << "The person's word stands over the AI's: a point the person wrote or changed is theirs, and an AI cannot change it.\n";
    for (const auto& p : points) out << pointLine(song, p);
    const auto corrections = std::count_if(points.begin(), points.end(), [](const HeardPoint& p) { return personsPoint(p); });
    if (corrections > 0)   // Hearing H5c: what the person taught can join the catalogue, on their word
        out << corrections << " of these are the person's (corrections). If one teaches a general musical idea, "
            << "propose_idea_from_correction can offer it to the catalogue; it waits there for their word.\n";
    return out.str();
}

std::string EditHeardSheetCommand::addProblem(const ProjectState& song, const NewHeardPoint& add) const {
    const auto& kinds = heardKinds();
    if (std::find(kinds.begin(), kinds.end(), add.kind) == kinds.end())
        return "A point's kind is about, mood, turn or other, not \"" + add.kind + "\".";
    if (!std::isfinite(add.atSeconds) || add.atSeconds < 0) return "A point's moment must be 0 seconds or later.";
    for (const auto& track : song.tracks)
        for (const auto& region : track.regions)
            if (region.id == add.regionId)
                return region.type == RegionType::Audio ? heardTextProblem(add.text)
                                                        : "Region " + add.regionId + " is not a recording.";
    return "There is no region " + add.regionId + ".";
}

std::string EditHeardSheetCommand::changeProblem(const ProjectState& song, const HeardChange& change) const {
    const auto* point = findPoint(song, change.pointId);
    if (!point) return "There is no point " + change.pointId + " on the sheet.";
    if (mDoor == SheetDoor::Ai && personsPoint(*point))
        return "Point " + change.pointId + " is the person's (" + (point->writtenBy == "person" ? "they wrote it" : "they changed it")
               + "), so an AI cannot change or remove it. Ask the person, or add a point of your own.";
    return change.text.empty() ? "" : heardTextProblem(change.text);
}

std::string EditHeardSheetCommand::problem(const ProjectState& song) const {
    if (mAdds.empty() && mChanges.empty()) return "Nothing to add or change.";
    if (mAdds.size() + mChanges.size() > kMaxHeardPointsPerEdit)
        return "At most " + std::to_string(kMaxHeardPointsPerEdit) + " points can be added or changed at once.";
    if (song.heardSheet.size() + mAdds.size() > kMaxHeardPoints)
        return "The sheet holds at most " + std::to_string(kMaxHeardPoints) + " points.";
    std::set<std::string> seen;
    for (const auto& c : mChanges) if (!seen.insert(c.pointId).second) return "Point " + c.pointId + " is changed twice in one edit.";
    for (const auto& a : mAdds) if (auto p = addProblem(song, a); !p.empty()) return p;
    for (const auto& c : mChanges) if (auto p = changeProblem(song, c); !p.empty()) return p;
    return "";
}

void EditHeardSheetCommand::apply(ProjectState& song) {
    int changed = 0, removed = 0;
    std::string addedIds;
    for (const auto& c : mChanges) {
        auto it = std::find_if(song.heardSheet.begin(), song.heardSheet.end(), [&](const HeardPoint& p) { return p.id == c.pointId; });
        if (c.text.empty()) { song.heardSheet.erase(it); ++removed; continue; }
        if (it->text == c.text) continue;
        if (mDoor == SheetDoor::Person && it->writtenBy == "ai" && it->aiWrote.empty()) it->aiWrote = it->text;  // keep what the AI said
        it->text = c.text; ++changed;
    }
    for (const auto& a : mAdds) {
        HeardPoint p{"heard_" + std::to_string(song.nextHeardPointId++), a.regionId, a.atSeconds, a.kind, a.text,
                     mDoor == SheetDoor::Ai ? "ai" : "person", ""};
        addedIds += (addedIds.empty() ? "" : ", ") + p.id;
        song.heardSheet.push_back(std::move(p));
    }
    mResult = "What I Heard: added " + (addedIds.empty() ? std::string("none") : addedIds) + "; " + std::to_string(changed)
              + " changed, " + std::to_string(removed) + " removed. Undo puts the sheet back as it was.";
}

bool EditHeardSheetCommand::execute(ProjectState& song) {
    if (const auto why = problem(song); !why.empty()) { mErrorMsg = why; return false; }   // all or nothing
    mBefore = song.heardSheet;
    apply(song);
    return true;
}

bool EditHeardSheetCommand::undo(ProjectState& song) {
    song.heardSheet = mBefore;
    return true;
}

} // namespace MusiqueBox
