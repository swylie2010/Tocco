/**
 * CollaborationProposals.cpp validates a small, invited command list against
 * an isolated ProjectState copy. Only an explicit Keep command reaches Undo.
 */
#include <agent/CollaborationProposals.h>
#include <agent/FocusedMusicalContext.h>
#include <agent/CollaborationPreview.h>
#include <agent/CollaborationHistory.h>
#include <agent/CollaborationFingerprint.h>
#include <packs/StylePackStore.h>
#include <state/CommandVocabulary.h>
#include <state/VersionCommands.h>
#include <theory/TuningMath.h>
#include <theory/MusicTheory.h>
#include <algorithm>
#include <cmath>
#include <set>

namespace MusiqueBox {
namespace {
std::string str(const juce::var& v, const char* key) {
    return v.getProperty(key, "").toString().toStdString();
}
double num(const juce::var& v, const char* key, double fallback = 0.0) {
    return static_cast<double>(v.getProperty(key, fallback));
}
juce::var object() { return juce::var(new juce::DynamicObject()); }
void put(juce::var& v, const char* key, const juce::var& value) {
    v.getDynamicObject()->setProperty(key, value);
}
bool finiteRange(double lo, double hi) {
    return std::isfinite(lo) && std::isfinite(hi) && lo >= 0.0 && hi > lo;
}
bool isSelectedTrack(const ProjectState& project, const std::string& id) {
    if (std::find(project.selection.selectedTrackIds.begin(),
                  project.selection.selectedTrackIds.end(), id)
        != project.selection.selectedTrackIds.end()) return true;
    for (const auto& track : project.tracks) if (track.id == id)
        for (const auto& region : track.regions)
            if (std::find(project.selection.selectedRegionIds.begin(),
                          project.selection.selectedRegionIds.end(), region.id)
                != project.selection.selectedRegionIds.end()) return true;
    return false;
}
/**
 * F54: an edit may say which declared tuning step a note now sounds. The label is
 * accepted only if the tuning is declared on the (candidate) song and the note's
 * pitch + cents really is that step -- so a label can never disagree with the sound.
 */
bool applyTuningIdentity(const juce::var& args, ProjectState& candidate, const std::string& id, std::string& error) {
    auto* fields = args.getDynamicObject();
    if (!fields || !fields->hasProperty("tuning_system_id")) return true;
    auto found = findNote(candidate, id);
    double degree = 0.0;
    if (!found.note || !readWholeField(fields->getProperty("tuning_degree"), degree)
        || std::abs(degree) > TuningLimits::kMaxDegreeMagnitude) {
        error = "Note edit '" + id + "' names a tuning step that is not a whole number within 512."; return false;
    }
    found.note->tuningSystemId = str(args, "tuning_system_id");
    found.note->tuningDegree = static_cast<int>(degree);
    if (noteSoundsItsTuningStep(candidate, *found.note)) return true;
    error = "Note edit '" + id + "' says tuning step " + std::to_string(found.note->tuningDegree) + " of '"
          + found.note->tuningSystemId + "', but that tuning is not declared or the pitch does not sound that step.";
    return false;
}
bool insideSelection(const ProjectState& candidate, const Track& track, const Region& region) {
    if (!isSelectedTrack(candidate, track.id)) return false;
    const auto& picked = candidate.selection.selectedRegionIds;
    return picked.empty() || std::find(picked.begin(), picked.end(), region.id) != picked.end();
}
bool validateDeleteOperation(const juce::var& args, ProjectState& candidate,
                             double lo, double hi, std::string& error) {
    const auto id = str(args, "note_id");
    auto found = findNote(candidate, id);
    if (!found.note) { error = "Missing note '" + id + "'."; return false; }
    if (!insideSelection(candidate, *found.track, *found.region)) {
        error = "Note '" + id + "' is outside the selected tracks or regions."; return false;
    }
    const double at = found.region->startBeat + found.note->startBeat;
    if (at < lo || at + found.note->lengthBeats > hi) {
        error = "Removing note '" + id + "' would change material outside the selected beat range."; return false;
    }
    DeleteMidiNotesCommand command(found.region->id, std::vector<std::string>{id});
    if (command.execute(candidate)) return true;
    error = command.getErrorMessage(); return false;
}
bool readAddedNote(const juce::var& args, MidiNote& note, std::string& error) {
    auto* fields = args.getDynamicObject();
    for (const char* key : {"pitch", "start_beat", "length_beats", "velocity"})
        if (!fields || !fields->hasProperty(key)) { error = std::string("Added note is missing '") + key + "'."; return false; }
    const double pitch = num(args, "pitch");
    note.startBeat = num(args, "start_beat"); note.lengthBeats = num(args, "length_beats");
    const double velocity = num(args, "velocity"), cents = num(args, "pitch_offset_cents", 0.0);
    if (!std::isfinite(pitch) || !std::isfinite(note.startBeat) || !std::isfinite(note.lengthBeats)
        || !std::isfinite(velocity) || !std::isfinite(cents) || pitch != std::floor(pitch) || pitch < 0 || pitch > 127
        || note.lengthBeats <= 0 || note.startBeat < 0 || velocity < 0 || velocity > 1 || std::abs(cents) > 100.0) {
        error = "Added note has an invalid pitch, beat, length, velocity or cents value."; return false;
    }
    note.pitch = static_cast<int>(pitch); note.velocity = static_cast<float>(velocity); note.pitchOffsetCents = cents;
    return true;
}
bool validateAddOperation(const juce::var& args, ProjectState& candidate,
                          double lo, double hi, std::string& error) {
    const auto regionId = str(args, "region_id");
    auto [track, region] = findRegion(candidate, regionId);
    if (!region || region->type != RegionType::Midi || !insideSelection(candidate, *track, *region)) {
        error = "Added note needs a selected MIDI region; '" + regionId + "' is not one."; return false;
    }
    MidiNote note;
    if (!readAddedNote(args, note, error)) return false;
    const double at = region->startBeat + note.startBeat;
    if (at < lo || at + note.lengthBeats > hi || note.startBeat + note.lengthBeats > region->lengthBeats) {
        error = "Added note would sit outside the selected beat range or its region."; return false;
    }
    AddMidiNoteCommand command(regionId, note);
    if (!command.execute(candidate)) { error = command.getErrorMessage(); return false; }
    return applyTuningIdentity(args, candidate, command.getCreatedId(), error);
}
bool validateTuningDeclaration(const juce::var& args, ProjectState& candidate, std::string& error) {
    TuningSystem system;
    if (!tuningSystemFromVar(args, system, error)) return false;
    if (const auto* existing = findTuningSystem(candidate, system.id)) {
        if (sameTuning(*existing, system)) return true;
        error = "Tuning '" + system.id + "' is already declared differently in this song."; return false;
    }
    if (candidate.tuningSystems.size() >= static_cast<size_t>(TuningLimits::kMaxSystemsPerSong)) {
        error = "This song already declares 16 tunings."; return false;
    }
    candidate.tuningSystems.push_back(system);
    return true;
}
/**
 * F55: one style-pack result per region. Removes the region's notes that start inside the
 * stated range and writes the new ones. Refuses -- before touching anything -- a range outside
 * the proposal or the region, a note that runs past the range (it belongs to the song outside),
 * more than 512 notes, and any new note that would sit outside the range or the region.
 */
bool validateReplaceOperation(const juce::var& args, ProjectState& candidate,
                              double lo, double hi, std::string& error) {
    const auto regionId = str(args, "region_id");
    auto [track, region] = findRegion(candidate, regionId);
    if (!region || region->type != RegionType::Midi || !insideSelection(candidate, *track, *region)) {
        error = "Replacement needs a selected MIDI region; '" + regionId + "' is not one."; return false;
    }
    const double from = num(args, "range_start_beat", -1.0), to = num(args, "range_end_beat", -1.0);
    if (!finiteRange(from, to) || from < lo - 1e-9 || to > hi + 1e-9
        || from < region->startBeat - 1e-9 || to > region->startBeat + region->lengthBeats + 1e-9) {
        error = "Replacement range must sit inside the proposal's range and region '" + regionId + "'."; return false;
    }
    const auto* notes = args.getProperty("notes", {}).getArray();
    if (!notes || notes->size() > 512) { error = "Replacement needs a list of at most 512 notes."; return false; }
    std::vector<std::string> doomed;
    for (const auto& n : region->midiNotes) {
        const double at = region->startBeat + n.startBeat;
        if (at < from - 1e-9 || at >= to - 1e-9) continue;
        if (at + n.lengthBeats > to + 1e-9) {
            error = "A note at " + juce::String(at, 3).toStdString() + " runs past the replaced range; it belongs to the song outside it.";
            return false;
        }
        doomed.push_back(n.id);
    }
    std::vector<MidiNote> fresh;
    for (const auto& n : *notes) {
        MidiNote note;
        if (!readAddedNote(n, note, error)) return false;
        const double at = region->startBeat + note.startBeat;
        if (at < from - 1e-9 || at >= to - 1e-9 || at + note.lengthBeats > to + 1e-9
            || note.startBeat + note.lengthBeats > region->lengthBeats + 1e-9) {
            error = "A replacement note would sit outside its range or region."; return false;
        }
        fresh.push_back(note);
    }
    if (!doomed.empty()) {
        DeleteMidiNotesCommand remove(regionId, doomed);
        if (!remove.execute(candidate)) { error = remove.getErrorMessage(); return false; }
    }
    for (const auto& note : fresh) {
        AddMidiNoteCommand add(regionId, note);
        if (!add.execute(candidate)) { error = add.getErrorMessage(); return false; }
    }
    return true;
}
/** The one key an edit is known by, for duplicate refusal and the decision record. */
std::string operationTarget(const std::string& command, const juce::var& args) {
    if (command == "update_midi_note" || command == "delete_midi_note") return str(args, "note_id");
    if (command == "add_midi_note")
        return str(args, "region_id") + "@" + juce::String(num(args, "start_beat"), 6).toStdString()
             + "#" + juce::String(num(args, "pitch")).toStdString();
    if (command == "define_tuning_system") return str(args, "id");
    if (command == "replace_region_notes") return "replace:" + str(args, "region_id");
    return str(args, "track_id");
}
bool validateNoteOperation(const juce::var& args, ProjectState& candidate,
                           double lo, double hi, std::string& error) {
    const auto id = str(args, "note_id");
    auto found = findNote(candidate, id);
    if (!found.note) { error = "Missing note '" + id + "'."; return false; }
    if (!isSelectedTrack(candidate, found.track->id)) {
        error = "Note '" + id + "' is on an unselected track."; return false;
    }
    if (!candidate.selection.selectedRegionIds.empty() &&
        std::find(candidate.selection.selectedRegionIds.begin(),
                  candidate.selection.selectedRegionIds.end(), found.region->id)
            == candidate.selection.selectedRegionIds.end()) {
        error = "Note '" + id + "' is in an unselected region."; return false;
    }
    auto* fields = args.getDynamicObject();
    for (const char* key : {"pitch", "start_beat", "length_beats", "velocity"})
        if (!fields || !fields->hasProperty(key)) {
            error = "Note edit '" + id + "' is missing '" + key + "'."; return false;
        }
    const double pitch = num(args, "pitch"), start = num(args, "start_beat");
    const double length = num(args, "length_beats"), velocity = num(args, "velocity");
    const double cents = fields->hasProperty("pitch_offset_cents")
        ? num(args, "pitch_offset_cents") : found.note->pitchOffsetCents;
    if (!std::isfinite(pitch) || !std::isfinite(start) || !std::isfinite(length)
        || !std::isfinite(velocity) || !std::isfinite(cents) || pitch != std::floor(pitch)
        || pitch < 0 || pitch > 127 || length <= 0 || velocity < 0 || velocity > 1) {
        error = "Note edit '" + id + "' has an invalid pitch, beat, length, velocity or cents value.";
        return false;
    }
    const double base = found.region->startBeat;
    if (base + found.note->startBeat < lo || base + found.note->startBeat + found.note->lengthBeats > hi
        || base + start < lo || base + start + length > hi
        || start < 0 || start + length > found.region->lengthBeats) {
        error = "Note edit '" + id + "' changes material outside the selected beat range.";
        return false;
    }
    UpdateMidiNoteCommand command(id, static_cast<int>(pitch), start, length,
                                  static_cast<float>(velocity), cents);
    if (!command.execute(candidate)) { error = command.getErrorMessage(); return false; }
    return applyTuningIdentity(args, candidate, id, error);
}
bool validateGainOperation(const juce::var& args, ProjectState& candidate,
                           bool expanded, std::string& error) {
    const auto id = str(args, "track_id");
    if (!isSelectedTrack(candidate, id)) {
        error = "Gain edit targets unselected track '" + id + "'."; return false;
    }
    if (!expanded) {
        error = "Track volume affects the whole track outside the selected range; show expanded scope first.";
        return false;
    }
    auto* fields = args.getDynamicObject();
    if (!fields || !fields->hasProperty("volume_db")) {
        error = "Gain edit is missing 'volume_db'."; return false;
    }
    const double db = num(args, "volume_db");
    if (!std::isfinite(db) || db < -100.0 || db > 12.0) {
        error = "Gain edit has invalid volume_db outside -100..12 dB."; return false;
    }
    SetVolumeCommand command(id, static_cast<float>(db));
    if (command.execute(candidate)) return true;
    error = command.getErrorMessage(); return false;
}
struct ConstNote { const Track* track{nullptr}; const Region* region{nullptr}; const MidiNote* note{nullptr}; };
ConstNote findLiveNote(const ProjectState& song, const std::string& id) {
    for (const auto& t : song.tracks) for (const auto& r : t.regions)
        for (const auto& n : r.midiNotes) if (n.id == id) return {&t, &r, &n};
    return {};
}
std::string soundName(int pitch, double cents) {
    std::string text = midiNoteToName(pitch);
    if (std::abs(cents) >= 0.05) text += (cents > 0 ? " +" : " ") + juce::String(cents, 1).toStdString() + "c";
    return text;
}
std::string beatWord(double beat) {
    return "beat " + juce::String(beat, 3).trimCharactersAtEnd("0").trimCharactersAtEnd(".").toStdString();
}
std::string describeUpdate(const juce::var& args, const ProjectState& live) {
    const auto found = findLiveNote(live, str(args, "note_id"));
    if (!found.note) return "change note " + str(args, "note_id") + " (no longer in the song)";
    const auto& n = *found.note;
    const double base = found.region->startBeat;
    const int pitch = static_cast<int>(num(args, "pitch", n.pitch));
    const double cents = num(args, "pitch_offset_cents", n.pitchOffsetCents), start = num(args, "start_beat", n.startBeat);
    std::string text = soundName(n.pitch, n.pitchOffsetCents) + " at " + beatWord(base + n.startBeat) + " -> "
                     + soundName(pitch, cents) + " at " + beatWord(base + start);
    if (std::abs(num(args, "length_beats", n.lengthBeats) - n.lengthBeats) > 1e-9)
        text += ", length " + juce::String(num(args, "length_beats"), 3).toStdString();
    // F75 session-B finding: a loudness-only change read as "C4 -> C4", as if nothing changed.
    if (std::abs(num(args, "velocity", n.velocity) - n.velocity) > 1e-6)
        text += ", velocity " + juce::String(n.velocity, 2).toStdString() + " -> " + juce::String(num(args, "velocity"), 2).toStdString();
    if (args.getDynamicObject() && args.getDynamicObject()->hasProperty("tuning_system_id"))
        text += " (step " + juce::String(num(args, "tuning_degree")).toStdString() + " of " + str(args, "tuning_system_id") + ")";
    return text;
}
/** F55: "Keys: replace 32 notes from beat 0 to beat 32 with 64 notes (E3 to A4), first at beats 0, 0.5, 1". */
std::string describeReplace(const juce::var& args, const ProjectState& live) {
    auto [track, region] = findRegion(const_cast<ProjectState&>(live), str(args, "region_id"));
    const double from = num(args, "range_start_beat"), to = num(args, "range_end_beat");
    int before = 0;
    if (region) for (const auto& n : region->midiNotes) {
        const double at = region->startBeat + n.startBeat;
        if (at >= from - 1e-9 && at < to - 1e-9) ++before;
    }
    const auto* notes = args.getProperty("notes", {}).getArray();
    int lo = 127, hi = 0;
    std::set<double> onsets;
    if (notes) for (const auto& n : *notes) {
        lo = std::min(lo, static_cast<int>(num(n, "pitch"))); hi = std::max(hi, static_cast<int>(num(n, "pitch")));
        onsets.insert(std::round(num(n, "start_beat") * 1000.0) / 1000.0);
    }
    std::string first;
    int shown = 0;
    for (double t : onsets) { if (shown++ == 4) { first += ", ..."; break; } first += (first.empty() ? "" : ", ") + juce::String(t + (region ? region->startBeat : 0.0), 3).trimCharactersAtEnd("0").trimCharactersAtEnd(".").toStdString(); }
    const int count = notes ? notes->size() : 0;
    return (track ? track->name : str(args, "region_id")) + ": replace " + std::to_string(before) + " notes from " + beatWord(from)
         + " to " + beatWord(to) + " with " + std::to_string(count) + " notes"
         + (count > 0 ? " (" + midiNoteToName(lo) + " to " + midiNoteToName(hi) + "), playing at beats " + first : std::string());
}
std::string describeOne(const std::string& command, const juce::var& args, const ProjectState& live) {
    if (command == "update_midi_note") return describeUpdate(args, live);
    if (command == "replace_region_notes") return describeReplace(args, live);
    if (command == "delete_midi_note") {
        const auto found = findLiveNote(live, str(args, "note_id"));
        return found.note ? "remove " + soundName(found.note->pitch, found.note->pitchOffsetCents) + " at "
            + beatWord(found.region->startBeat + found.note->startBeat) : "remove note " + str(args, "note_id");
    }
    if (command == "add_midi_note") {
        auto [track, region] = findRegion(const_cast<ProjectState&>(live), str(args, "region_id"));
        const double base = region ? region->startBeat : 0.0;
        return "add " + soundName(static_cast<int>(num(args, "pitch")), num(args, "pitch_offset_cents"))
             + " at " + beatWord(base + num(args, "start_beat"));
    }
    if (command == "define_tuning_system") {
        const auto* ratio = args.getProperty("period_ratio", {}).getArray();
        return "declare tuning '" + str(args, "id") + "': " + juce::String(num(args, "degree_count")).toStdString()
             + " steps per " + (ratio && ratio->size() == 2 ? ratio->getReference(0).toString() + ":" + ratio->getReference(1).toString() : juce::String("?")).toStdString()
             + " from " + juce::String(num(args, "reference_frequency_hz"), 3).toStdString() + " Hz";
    }
    return "track " + str(args, "track_id") + " volume -> " + juce::String(num(args, "volume_db"), 1).toStdString() + " dB (whole track)";
}
/** Notes inside the selected scope and range that no edit touches: "what stayed fixed". */
int untouchedNotes(const CollaborationProposal& proposal, const ProjectState& live, const std::set<std::string>& touched) {
    int count = 0;
    for (const auto& t : live.tracks) for (const auto& r : t.regions) {
        if (!isSelectedTrack(live, t.id)) continue;
        for (const auto& n : r.midiNotes) {
            const double at = r.startBeat + n.startBeat;
            if (at >= proposal.startBeat && at < proposal.endBeat && !touched.count(n.id)) ++count;
        }
    }
    return count;
}
} // namespace

std::vector<std::string> describeProposalChanges(const CollaborationProposal& proposal, const ProjectState& live) {
    std::vector<std::string> lines;
    std::set<std::string> touched;
    if (auto* ops = proposal.operations.getArray())
        for (const auto& op : *ops) {
            const auto command = str(op, "command_name");
            const auto args = op.getProperty("arguments", {});
            touched.insert(str(args, "note_id"));
            if (command == "replace_region_notes") {
                auto [track, region] = findRegion(const_cast<ProjectState&>(live), str(args, "region_id"));
                const double from = num(args, "range_start_beat"), to = num(args, "range_end_beat");
                if (region) for (const auto& n : region->midiNotes) {
                    const double at = region->startBeat + n.startBeat;
                    if (at >= from - 1e-9 && at < to - 1e-9) touched.insert(n.id);
                }
            }
            if (lines.size() < 40) lines.push_back(describeOne(command, args, live));
        }
    lines.push_back("Unchanged inside " + beatWord(proposal.startBeat) + " to " + beatWord(proposal.endBeat)
        + " on the selected tracks: " + std::to_string(untouchedNotes(proposal, live, touched)) + " notes.");
    return lines;
}

namespace {
juce::var describe(const CollaborationProposal& proposal, const ProjectState& live) {
    auto data = object();
    put(data, "proposal_id", juce::String(proposal.id));
    put(data, "intention_id", juce::String(proposal.intentionId));
    put(data, "project_id", juce::String(proposal.projectId));
    put(data, "author", juce::String(proposal.author));
    put(data, "service_id", juce::String(proposal.serviceId));
    put(data, "source_revision", juce::String(proposal.sourceRevision));
    put(data, "current_revision", juce::String(focusedSongRevision(live)));
    put(data, "selection_revision", juce::String(proposal.selectionRevision));
    put(data, "concern", juce::String(proposal.concern));
    put(data, "explanation", juce::String(proposal.explanation));
    put(data, "expected_effect", juce::String(proposal.expectedEffect));
    put(data, "range_start_beat", proposal.startBeat);
    put(data, "range_end_beat", proposal.endBeat);
    put(data, "expanded_scope", proposal.expandedScope ? "selected_tracks_whole_song" : "selected_range");
    put(data, "estimated_cost", proposal.estimatedCost);
    put(data, "estimated_seconds", proposal.estimatedSeconds);
    put(data, "operations", juce::JSON::parse(juce::JSON::toString(proposal.operations, true)));
    if (!proposal.generatorJson.empty()) put(data, "generator", juce::JSON::parse(juce::String(proposal.generatorJson)));
    juce::Array<juce::var> changes;
    for (const auto& line : describeProposalChanges(proposal, live)) changes.add(juce::String(line));
    put(data, "changes", changes);
    put(data, "verification_job_id", juce::String(proposal.verificationJobId));
    put(data, "preview_job_id", juce::String(proposal.previewJobId));
    put(data, "checkpoint_job_id", juce::String(proposal.checkpointJobId));
    put(data, "checkpoint_version_id", juce::String(proposal.checkpointVersionId));
    if (proposal.status == "accepted" && !proposal.previewEvidenceJson.empty()) {
        auto evidence = juce::JSON::parse(juce::String(proposal.previewEvidenceJson));
        put(data, "rendered_evidence", evidence);
    }
    const bool stale = proposal.sourceRevision != focusedSongRevision(live)
        || proposal.selectionRevision != focusedSelectionRevision(live);
    put(data, "status", stale && proposal.status == "prepared" ? "stale" : juce::String(proposal.status));
    return data;
}
/** Dispose only the preview owned by this terminal decision. */
bool discardPreview(const CollaborationProposal& p, JobQueue& queue, std::string& error) {
    if (!p.verificationJobId.empty()) queue.cancelJob(p.verificationJobId);
    Job job;
    if (p.previewJobId.empty() || !queue.getJob(p.previewJobId, job)) return true;
    if (job.status == JobStatus::Queued || job.status == JobStatus::Running) queue.cancelJob(job.jobId);
    else if (job.status == JobStatus::Done && !removeOwnedCollaborationPreview(job.resultRef, error)) return false;
    return true;
}
bool recordProposal(ProjectState& live, const CollaborationProposal& p, std::string& error) {
    auto data = describe(p, live);
    put(data, "id", juce::String(p.id)); put(data, "status", juce::String(p.status));
    put(data, "decision_reason", juce::String(p.decisionReason));
    put(data, "created_at", juce::String(p.createdAt));
    put(data, "updated_at", juce::Time::getCurrentTime().toISO8601(true));
    auto evidence = juce::JSON::parse(juce::String(p.previewEvidenceJson));
    if (auto* o = evidence.getDynamicObject()) for (const auto* key : {"owned_folder", "original_preview_ref", "candidate_preview_ref"}) o->removeProperty(key);
    put(data, "preview_evidence", evidence);
    for (const auto* key : {"preview_job_id", "verification_job_id", "checkpoint_job_id", "changes", "rendered_evidence"}) data.getDynamicObject()->removeProperty(key);
    CollaborationHistoryCommand command("record", data);
    if (command.execute(live)) return true;
    error = command.getErrorMessage(); return false;
}
CollaborationDecision decisionFrom(const CollaborationProposal& proposal) {
    CollaborationDecision d;
    d.proposalId = proposal.id; d.author = proposal.author; d.serviceId = proposal.serviceId;
    d.sourceRevision = proposal.sourceRevision; d.concern = proposal.concern;
    d.explanation = proposal.explanation; d.expectedEffect = proposal.expectedEffect;
    d.checkpointVersionId = proposal.checkpointVersionId;
    d.generatorJson = proposal.generatorJson;
    d.startBeat = proposal.startBeat; d.endBeat = proposal.endBeat;
    if (auto* list = proposal.operations.getArray()) for (const auto& op : *list) {
        const auto command = str(op, "command_name");
        const auto args = op.getProperty("arguments", {});
        if (d.affectedIds.size() < 32) d.affectedIds.push_back(operationTarget(command, args));
    }
    if (!proposal.previewEvidenceJson.empty()) {
        const auto evidence = juce::JSON::parse(juce::String(proposal.previewEvidenceJson));
        d.originalMeasurementsJson = juce::JSON::toString(
            evidence.getProperty("original_measurements", {}), true).toStdString();
        d.candidateMeasurementsJson = juce::JSON::toString(
            evidence.getProperty("candidate_measurements", {}), true).toStdString();
    }
    return d;
}
} // namespace

bool applyScopedProposalOperations(const juce::var& operations, ProjectState& candidate,
    double startBeat, double endBeat, bool allowExpandedScope, std::string& error) {
    auto* list = operations.getArray();
    if (!finiteRange(startBeat, endBeat) || !list || list->isEmpty() || list->size() > 32) {
        error = "Proposal needs a finite beat range and 1..32 operations."; return false;
    }
    std::set<std::string> targets;
    for (const auto& entry : *list) {
        const auto command = str(entry, "command_name");
        const auto args = entry.getProperty("arguments", {});
        const auto target = command + ":" + operationTarget(command, args);
        if (!targets.insert(target).second) {
            error = "Duplicate operation target '" + target + "' needs a new proposal."; return false;
        }
        if (command == "update_midi_note") {
            if (!validateNoteOperation(args, candidate, startBeat, endBeat, error)) return false;
        } else if (command == "set_volume") {
            if (!validateGainOperation(args, candidate, allowExpandedScope, error)) return false;
        } else if (command == "delete_midi_note") {
            if (!validateDeleteOperation(args, candidate, startBeat, endBeat, error)) return false;
        } else if (command == "add_midi_note") {
            if (!validateAddOperation(args, candidate, startBeat, endBeat, error)) return false;
        } else if (command == "define_tuning_system") {
            if (!validateTuningDeclaration(args, candidate, error)) return false;
        } else if (command == "replace_region_notes") {
            if (!validateReplaceOperation(args, candidate, startBeat, endBeat, error)) return false;
        } else {
            error = "Unsupported proposal operation '" + command + "'."; return false;
        }
    }
    return true;
}

AcceptCollaborationProposalCommand::AcceptCollaborationProposalCommand(const CollaborationProposal& p)
    : mProposal(p) {}

bool AcceptCollaborationProposalCommand::execute(ProjectState& project) {
    if (project.projectId != mProposal.projectId || focusedSongRevision(project) != mProposal.sourceRevision
        || focusedSelectionRevision(project) != mProposal.selectionRevision) {
        mError = "Proposal '" + mProposal.id + "' is stale; the song or selection changed.";
        return false;
    }
    ProjectState candidate = project;
    if (!applyScopedProposalOperations(mProposal.operations, candidate, mProposal.startBeat,
                                       mProposal.endBeat, mProposal.expandedScope, mError)) return false;
    if (!validateIntentionScope(project, candidate, mProposal.intentionId, mProposal.startBeat,
        mProposal.endBeat, mProposal.expandedScope, mError)) return false;
    if (candidate.collaborationDecisions.size() >= 64) candidate.collaborationDecisions.erase(candidate.collaborationDecisions.begin());
    candidate.collaborationDecisions.push_back(decisionFrom(mProposal));
    auto accepted = mProposal; accepted.status = "accepted";
    if (!recordProposal(candidate, accepted, mError)) return false;
    mBefore = project;
    project = std::move(candidate);
    return true;
}

bool AcceptCollaborationProposalCommand::undo(ProjectState& project) {
    auto restored = mBefore;
    preserveCollaborationHistory(project, restored);
    project = std::move(restored);
    return true;
}

CollaborationWorkspace& CollaborationWorkspace::instance() {
    static CollaborationWorkspace workspace;
    return workspace;
}

size_t CollaborationWorkspace::pendingCountFor(const std::string& projectId) const {
    return static_cast<size_t>(std::count_if(mPending.begin(), mPending.end(), [&](const auto& row) {
        return row.second.projectId == projectId && (row.second.status == "prepared" || row.second.status == "unavailable");
    }));
}

size_t CollaborationWorkspace::terminalCount() const {
    return static_cast<size_t>(std::count_if(mPending.begin(), mPending.end(), [](const auto& row) {
        return row.second.status != "prepared";
    }));
}

void CollaborationWorkspace::finishProposal(CollaborationProposal& proposal) {
    // The durable decision is in ProjectState.  A terminal workspace row keeps only
    // attribution/provenance and checkpoint ids; it must not retain a whole song copy,
    // an operation tree, or decoded preview evidence indefinitely.
    proposal.candidate = ProjectState{};
    proposal.operations = juce::var();
    proposal.previewEvidenceJson.clear();
}

void CollaborationWorkspace::pruneTerminalHistory() {
    constexpr size_t kMaxTerminalHistory = 64;
    while (terminalCount() > kMaxTerminalHistory) {
        const auto oldest = std::find_if(mPending.begin(), mPending.end(), [](const auto& row) {
            return row.second.status != "prepared";
        });
        if (oldest == mPending.end()) break;
        mPending.erase(oldest);
    }
}

void CollaborationWorkspace::clearForProject(const std::string& projectId, JobQueue& queue) {
    for (auto it = mPending.begin(); it != mPending.end();) {
        if (it->second.projectId != projectId) { ++it; continue; }
        if (!it->second.previewJobId.empty()) queue.cancelJob(it->second.previewJobId);
        if (!it->second.verificationJobId.empty()) queue.cancelJob(it->second.verificationJobId);
        it = mPending.erase(it);
    }
}

void CollaborationWorkspace::clear(JobQueue& queue) {
    for (auto& [id, proposal] : mPending) {
        if (!proposal.previewJobId.empty()) queue.cancelJob(proposal.previewJobId);
        if (!proposal.verificationJobId.empty()) queue.cancelJob(proposal.verificationJobId);
    }
    mPending.clear();
}

ProposalResult CollaborationWorkspace::submit(ProjectState& live, const juce::var& data) {
    restoreFor(live);
    if (live.projectId.empty()) return {{}, "Save this song first so a proposal has a stable project ID."};
    if (pendingCountFor(live.projectId) >= 16)
        return {{}, "Pending proposal limit is 16 for this song; reject an option first."};
    CollaborationProposal proposal;
    proposal.id = "proposal_" + juce::Uuid().toString().toStdString();
    proposal.createdAt = juce::Time::getCurrentTime().toISO8601(true).toStdString();
    proposal.intentionId = str(data, "intention_id");
    if (proposal.intentionId.empty()) proposal.intentionId = str(collaborationHistory(live), "active_intention");
    proposal.projectId = live.projectId;
    proposal.author = str(data, "author"); proposal.serviceId = str(data, "service_id");
    proposal.sourceRevision = str(data, "source_revision");
    proposal.selectionRevision = str(data, "selection_revision");
    proposal.concern = str(data, "concern"); proposal.explanation = str(data, "explanation");
    proposal.expectedEffect = str(data, "expected_effect");
    proposal.startBeat = num(data, "range_start_beat", -1.0);
    proposal.endBeat = num(data, "range_end_beat", -1.0);
    proposal.estimatedCost = num(data, "estimated_cost", 0.0);
    proposal.estimatedSeconds = num(data, "estimated_seconds", 0.0);
    if (data.getProperty("generator", {}).isObject()) {
        proposal.generatorJson = juce::JSON::toString(data.getProperty("generator", {}), true).toStdString();
        if (proposal.generatorJson.size() > 4096) return {{}, "The generator record is larger than 4 KiB."};
    }
    proposal.expandedScope = static_cast<bool>(data.getProperty("allow_expanded_scope", false));
    proposal.operations = juce::JSON::parse(juce::JSON::toString(data.getProperty("operations", {}), true));
    if (proposal.author.empty() || proposal.concern.empty() || proposal.explanation.empty()
        || proposal.author.size() > 128 || proposal.serviceId.size() > 128
        || proposal.concern.size() > 512 || proposal.explanation.size() > 512
        || proposal.expectedEffect.size() > 256
        || proposal.sourceRevision != focusedSongRevision(live)
        || proposal.selectionRevision != focusedSelectionRevision(live)
        || !std::isfinite(proposal.estimatedCost) || proposal.estimatedCost < 0
        || !std::isfinite(proposal.estimatedSeconds) || proposal.estimatedSeconds < 0)
        return {{}, "Proposal text is missing or too long, estimates are invalid, or its base is stale."};
    proposal.candidate = live;
    std::string error;
    if (!applyScopedProposalOperations(proposal.operations, proposal.candidate, proposal.startBeat,
                                       proposal.endBeat, proposal.expandedScope, error)) return {{}, error};
    if (!validateIntentionScope(live, proposal.candidate, proposal.intentionId, proposal.startBeat,
        proposal.endBeat, proposal.expandedScope, error)) return {{}, error};
    if (!recordProposal(live, proposal, error)) return {{}, error};
    const auto id = proposal.id;
    mPending[id] = std::move(proposal);
    return {describe(mPending.at(id), live), {}};
}

const CollaborationProposal* CollaborationWorkspace::find(const std::string& id) const {
    const auto found = mPending.find(id);
    return found == mPending.end() ? nullptr : &found->second;
}

std::vector<std::string> CollaborationWorkspace::listIdsFor(const ProjectState& live) const {
    std::vector<std::string> ids;
    for (const auto& [id, proposal] : mPending)
        if (proposal.projectId == live.projectId && (proposal.status == "prepared" || proposal.status == "unavailable")) ids.push_back(id);
    return ids;
}

ProposalResult CollaborationWorkspace::inspect(const std::string& id, const ProjectState& live) const {
    const auto* proposal = find(id);
    if (!proposal || proposal->projectId != live.projectId) return {{}, "Proposal '" + id + "' not found for this song."};
    return {describe(*proposal, live), {}};
}

ProposalResult CollaborationWorkspace::validatePreview(const std::string& id, const ProjectState& live) const {
    auto found = mPending.find(id);
    if (found == mPending.end() || found->second.projectId != live.projectId)
        return {{}, "Proposal '" + id + "' not found for this song."};
    const auto& proposal = found->second;
    if (proposal.status != "prepared" || proposal.sourceRevision != focusedSongRevision(live)
        || proposal.selectionRevision != focusedSelectionRevision(live))
        return {{}, "Proposal is stale, rejected or already accepted; request a fresh option."};
    std::string error;
    if (!validateIntentionScope(live, proposal.candidate, proposal.intentionId, proposal.startBeat,
        proposal.endBeat, proposal.expandedScope, error)) return {{}, error};
    return {describe(proposal, live), {}};
}

ProposalResult CollaborationWorkspace::preparePreview(const std::string& id,
    const ProjectState& live, JobQueue& queue) {
    const auto allowed = validatePreview(id, live);
    if (!allowed) return allowed;
    auto& proposal = mPending.at(id);
    if (proposal.previewJobId.empty())
        proposal.previewJobId = enqueueCollaborationPreview(live, proposal, queue);
    if (proposal.previewJobId.empty()) return {{}, "Preview job could not be queued."};
    return {describe(proposal, live), {}};
}

ProposalResult CollaborationWorkspace::accept(const std::string& id, ProjectState& live, UndoStack& history) {
    auto found = mPending.find(id);
    if (found == mPending.end() || found->second.projectId != live.projectId)
        return {{}, "Proposal '" + id + "' not found for this song."};
    if (found->second.status != "prepared") return {{}, "Proposal '" + id + "' is " + found->second.status + "."};
    if (!history.executeCommand(std::make_unique<AcceptCollaborationProposalCommand>(found->second), live))
        return {{}, history.getLastErrorMsg()};
    found->second.status = "accepted";

    auto result = describe(found->second, live);
    finishProposal(found->second);
    pruneTerminalHistory();
    return {result, {}};
}

namespace {
/** Checkpoint and fingerprint helpers run only after explicit Keep. */
bool comparisonEvidence(CollaborationProposal& p, JobQueue& queue, std::string& error) {
    Job preview;
    if (p.previewJobId.empty() || !queue.getJob(p.previewJobId, preview) || preview.status != JobStatus::Done) {
        error = "Render and compare original/candidate before keeping this option."; return false;
    }
    const auto evidence = juce::JSON::parse(juce::String(preview.resultRef));
    if (!static_cast<bool>(evidence.getProperty("ok", false)) || str(evidence, "source_revision") != p.sourceRevision) {
        error = "Preview evidence is missing or belongs to a different revision."; return false;
    }
    p.previewEvidenceJson = preview.resultRef; return true;
}
bool checkpointReady(CollaborationProposal& p, ProjectState& live, JobQueue& queue, std::string& error) {
    if (p.checkpointJobId.empty()) {
        const auto note = "Before collaboration option " + p.id + " by " + p.author
            + "; affected beats " + std::to_string(p.startBeat) + ".." + std::to_string(p.endBeat) + ". " + p.explanation;
        SaveNamedVersionCommand command("Before " + p.id, note, {}, &queue);
        if (!command.execute(live)) error = command.getErrorMessage();
        else p.checkpointJobId = command.getCreatedId();
        return false;
    }
    Job job;
    if (!queue.getJob(p.checkpointJobId, job)) { error = "The before-accept checkpoint job is missing."; return false; }
    if (job.status == JobStatus::Queued || job.status == JobStatus::Running) return false;
    if (job.status != JobStatus::Done) { error = "Before-accept checkpoint did not finish: " + job.error; return false; }
    p.checkpointVersionId = str(juce::JSON::parse(juce::String(job.resultRef)), "id");
    if (p.checkpointVersionId.empty()) { error = "Checkpoint gave no immutable version ID."; return false; }
    return true;
}
bool verifyPack(const juce::String& folder, const std::string& hash, std::string& error) {
    if (folder.isEmpty()) return true;
    PackFiles files;
    if (!readPackSource(juce::File(folder), files, error)) return false;
    const auto checked = parseStylePack(files);
    if (checked.ok() && checked.pack.contentSha256 == hash) return true;
    error = "Comparison is stale: the style pack changed; request a fresh option."; return false;
}
bool enqueueVerification(CollaborationProposal& p, const ProjectState& source, JobQueue& queue, std::string& error) {
    const auto generator = juce::JSON::parse(juce::String(p.generatorJson));
    const auto packId = str(generator, "pack_id"); juce::String folder;
    if (!packId.empty()) {
        const auto* pack = StylePackStore::instance().find(packId);
        if (!pack) { error = "Comparison unavailable: style pack '" + packId + "' was removed."; return false; }
        folder = pack->folder;
    }
    const auto hash = str(generator, "pack_sha256");
    const auto evidence = juce::JSON::parse(juce::String(p.previewEvidenceJson));
    ProjectJobContext context; context.projectId = source.projectId; context.affectedIds = {p.id};
    p.verificationJobId = queue.enqueue("collaboration_verify", "Verify comparison " + p.id, 10,
        [source, candidate = p.candidate, evidence, folder, hash](std::function<bool()> cancelled, std::function<void(float)>, std::string& why, std::string& output) {
            if (cancelled()) { why = "Comparison verification cancelled."; return false; }
            if (!validateCollaborationEvidence(source, evidence, why, &candidate) || !verifyPack(folder, hash, why)) return false;
            if (cancelled()) { why = "Comparison verification cancelled."; return false; }
            output = "verified"; return true;
        }, nullptr, "", nullptr, context);
    if (p.verificationJobId.empty()) error = "Comparison verification could not be queued.";
    return false;
}
bool verificationReady(CollaborationProposal& p, const ProjectState& live, JobQueue& queue, std::string& error) {
    if (p.verificationJobId.empty()) return enqueueVerification(p, live, queue, error);
    Job job;
    if (!queue.getJob(p.verificationJobId, job)) { error = "Comparison verification job is missing."; return false; }
    if (job.status == JobStatus::Queued || job.status == JobStatus::Running) return false;
    if (job.status == JobStatus::Done) {
        // A delayed Keep must hash again instead of reusing an old successful check.
        const auto age = juce::Time::currentTimeMillis() - job.finishedAtMs;
        if (age >= 0 && age <= 1000) return true;
        p.verificationJobId.clear(); return enqueueVerification(p, live, queue, error);
    }
    std::string cleanupError; discardPreview(p, queue, cleanupError);
    p.previewJobId.clear(); p.verificationJobId.clear(); p.checkpointJobId.clear();
    error = job.error + (cleanupError.empty() ? "" : " Cleanup: " + cleanupError); return false;
}
}
ProposalResult CollaborationWorkspace::requestAcceptance(const std::string& id,
    ProjectState& live, UndoStack& history, JobQueue& queue, bool approved) {
    auto found = mPending.find(id);
    if (found == mPending.end() || found->second.projectId != live.projectId)
        return {{}, "Proposal '" + id + "' not found for this song."};
    auto& p = found->second;
    if (!approved || p.status != "prepared" || p.sourceRevision != focusedSongRevision(live)
        || p.selectionRevision != focusedSelectionRevision(live))
        return {{}, "Keep needs explicit approval and a fresh prepared proposal."};
    std::string error;
    if (!validateIntentionScope(live, p.candidate, p.intentionId, p.startBeat,
        p.endBeat, p.expandedScope, error)) return {{}, error};
    if (!comparisonEvidence(p, queue, error)) return {{}, error};
    if (!checkpointReady(p, live, queue, error)) {
        auto pending = describe(p, live); put(pending, "checkpoint_status", "saving_before_accept");
        return {pending, error};
    }
    if (!verificationReady(p, live, queue, error)) return {describe(p, live), error};
    if (!freshCollaborationObservation(live, juce::JSON::parse(juce::String(p.previewEvidenceJson)), error))
        return {describe(p, live), error};
    return accept(id, live, history);
}

ProposalResult CollaborationWorkspace::reject(const std::string& id, ProjectState& live,
    JobQueue& queue, const std::string& reason) {
    auto found = mPending.find(id);
    if (found == mPending.end() || found->second.projectId != live.projectId)
        return {{}, "Proposal '" + id + "' not found for this song."};
    if (found->second.status != "prepared" && found->second.status != "unavailable") return {{}, "Proposal '" + id + "' is already " + found->second.status + "."};
    if (reason.size() > 512) return {{}, "Decision reason exceeds 512 bytes."};
    auto rejected = found->second; rejected.status = "rejected"; rejected.decisionReason = reason;
    Job compared;
    if (queue.getJob(rejected.previewJobId, compared) && compared.status == JobStatus::Done) rejected.previewEvidenceJson = compared.resultRef;
    std::string recordError;
    if (!recordProposal(live, rejected, recordError)) return {{}, recordError};
    found->second = std::move(rejected);
    std::string cleanupError;
    discardPreview(found->second, queue, cleanupError);
    auto result = describe(found->second, live);
    finishProposal(found->second);
    pruneTerminalHistory();
    return {result, cleanupError.empty() ? "" : "Rejected, but " + cleanupError};
}
ProposalResult CollaborationWorkspace::defer(const std::string& id, ProjectState& live, const std::string& reason, JobQueue& queue) {
    auto it = mPending.find(id);
    if (it == mPending.end() || it->second.projectId != live.projectId) return {{}, "Proposal not found for this song."};
    auto& p = it->second;
    if (p.status != "prepared" && p.status != "unavailable") return {{}, "Only a pending option can be deferred."};
    if (reason.size() > 512) return {{}, "Decision reason exceeds 512 bytes."};
    auto deferred = p; deferred.status = "deferred"; deferred.decisionReason = reason; std::string error;
    Job compared;
    if (queue.getJob(deferred.previewJobId, compared) && compared.status == JobStatus::Done) deferred.previewEvidenceJson = compared.resultRef;
    if (!recordProposal(live, deferred, error)) return {{}, error};
    p = std::move(deferred);
    std::string cleanupError; discardPreview(p, queue, cleanupError);
    auto result = describe(p, live); finishProposal(p); pruneTerminalHistory();
    return {result, cleanupError.empty() ? "" : "Deferred, but " + cleanupError};
}
void CollaborationWorkspace::restoreFor(const ProjectState& live) {
    auto root = collaborationHistory(live); auto rows = root.getProperty("candidates", {});
    if (!rows.isArray()) return;
    for (const auto& row : *rows.getArray()) {
        const auto id = str(row, "id");
        if (mPending.count(id) || str(row, "status") != "prepared") continue;
        CollaborationProposal p; p.id = id; p.projectId = live.projectId; p.status = "unavailable";
        p.author = str(row, "author"); p.concern = str(row, "concern"); p.intentionId = str(row, "intention_id");
        p.explanation = "Reopened option: preview and approval expired. Request a fresh option using the saved intention.";
        p.expectedEffect = str(row, "expected_effect"); p.sourceRevision = str(row, "source_revision");
        p.selectionRevision = str(row, "selection_revision"); p.createdAt = str(row, "created_at");
        p.startBeat = num(row, "range_start_beat"); p.endBeat = num(row, "range_end_beat");
        p.operations = row.getProperty("operations", {});
        p.generatorJson = juce::JSON::toString(row.getProperty("generator", {}), true).toStdString();
        mPending[id] = std::move(p);
    }
}
} // namespace MusiqueBox
