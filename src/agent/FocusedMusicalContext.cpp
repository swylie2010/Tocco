/**
 * FocusedMusicalContext.cpp implements a bounded, revision-bound read of a
 * selected song span for a connected intelligence. It sends no audio bytes,
 * private file paths, or unrelated note arrays to the caller.
 */
#include <agent/FocusedMusicalContext.h>
#include <shadow/ShadowState.h>
#include <juce_cryptography/juce_cryptography.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

namespace MusiqueBox {
namespace {
constexpr size_t kEnvelopeBytes = 8192;
constexpr int kPageSize = 32;

juce::var object() { return juce::var(new juce::DynamicObject()); }
void put(juce::var& v, const char* key, const juce::var& value) {
    v.getDynamicObject()->setProperty(key, value);
}
std::string stringAt(const juce::var& v, const char* key) {
    return v.getProperty(key, "").toString().toStdString();
}
double numberAt(const juce::var& v, const char* key, double fallback) {
    return v.getProperty(key, fallback);
}
bool overlaps(double start, double length, double lo, double hi) {
    return start < hi && start + length > lo;
}
std::string songRevision(const ProjectState& project) {
    ProjectState song = project;
    song.selection.clear();
    song.collaborationHistoryJson.clear(); // Conversation edits do not stale the music.
    song.collaborationDecisions.clear();
    const auto json = serializeProject(song, 0.0, false);
    return juce::SHA256(json.data(), json.size()).toHexString().toStdString();
}
std::string selectedIdentity(const ProjectState& project) {
    juce::var ids = object();
    juce::Array<juce::var> tracks, regions, notes;
    for (const auto& id : project.selection.selectedTrackIds) tracks.add(juce::String(id));
    for (const auto& id : project.selection.selectedRegionIds) regions.add(juce::String(id));
    for (const auto& id : project.selection.selectedNoteIds) notes.add(juce::String(id));
    put(ids, "tracks", tracks); put(ids, "regions", regions); put(ids, "notes", notes);
    const auto json = juce::JSON::toString(ids, true).toStdString();
    return juce::SHA256(json.data(), json.size()).toHexString().toStdString();
}
std::set<std::string> selectedTracks(const ProjectState& project) {
    std::set<std::string> ids(project.selection.selectedTrackIds.begin(),
                              project.selection.selectedTrackIds.end());
    for (const auto& track : project.tracks)
        for (const auto& region : track.regions)
            if (std::find(project.selection.selectedRegionIds.begin(),
                          project.selection.selectedRegionIds.end(), region.id)
                != project.selection.selectedRegionIds.end()) ids.insert(track.id);
    return ids;
}
bool chosenRegion(const ProjectState& project, const Track& track, const Region& region,
                  const std::set<std::string>& tracks, double lo, double hi) {
    const auto& picked = project.selection.selectedRegionIds;
    if (!picked.empty() && std::find(picked.begin(), picked.end(), region.id) == picked.end()) return false;
    return tracks.count(track.id) != 0 && overlaps(region.startBeat, region.lengthBeats, lo, hi);
}
std::pair<double, double> selectedRange(const ProjectState& project, const juce::var& args) {
    if (project.selection.selectedRegionIds.empty())
        return {numberAt(args, "start_beat", -1.0), numberAt(args, "end_beat", -1.0)};
    double lo = std::numeric_limits<double>::infinity(), hi = -1.0;
    for (const auto& track : project.tracks)
        for (const auto& region : track.regions)
            if (std::find(project.selection.selectedRegionIds.begin(),
                          project.selection.selectedRegionIds.end(), region.id)
                != project.selection.selectedRegionIds.end()) {
                lo = std::min(lo, region.startBeat);
                hi = std::max(hi, region.startBeat + region.lengthBeats);
            }
    return {lo, hi};
}
juce::var tempoContext(const ProjectState& project, double lo, double hi) {
    juce::var context = object();
    auto active = project.tempoMap.getBpmAtBeat(lo, project.bpm);
    put(context, "at_start_bpm", active);
    juce::Array<juce::var> changes;
    int total = 0;
    for (const auto& e : project.tempoMap.events) if (e.startBeat > lo && e.startBeat < hi) {
        ++total; if (changes.size() >= 16) continue;
        auto row = object(); put(row, "id", juce::String(e.id));
        put(row, "beat", e.startBeat); put(row, "bpm", e.bpm);
        put(row, "curve", juce::String(tempoCurveTypeToString(e.curveType)));
        changes.add(row);
    }
    put(context, "changes", changes); put(context, "total_changes", total);
    put(context, "units", "quarter_note_beats,bpm");
    return context;
}
juce::var signatureContext(const ProjectState& project, double lo, double hi) {
    juce::var context = object();
    auto active = project.timeSignatureMap.valueAtBeat(lo, project.timeSignatureNumerator,
                                                       project.timeSignatureDenominator);
    put(context, "at_start", juce::String(std::to_string(active.numerator) + "/" +
                                           std::to_string(active.denominator)));
    juce::Array<juce::var> changes;
    int total = 0;
    for (const auto& e : project.timeSignatureMap.events) if (e.startBeat > lo && e.startBeat < hi) {
        ++total; if (changes.size() >= 16) continue;
        auto row = object(); put(row, "id", juce::String(e.id));
        put(row, "beat", e.startBeat);
        put(row, "signature", juce::String(std::to_string(e.numerator) + "/" +
                                            std::to_string(e.denominator)));
        changes.add(row);
    }
    put(context, "changes", changes); put(context, "total_changes", total);
    return context;
}
juce::var regionSummary(const Region& region, double lo, double hi) {
    auto row = object();
    put(row, "id", juce::String(region.id));
    put(row, "name", juce::String(region.name).substring(0, 80));
    put(row, "start_beat", region.startBeat); put(row, "length_beats", region.lengthBeats);
    put(row, "type", region.type == RegionType::Midi ? "midi" : "audio");
    int inRange = 0; juce::Array<juce::var> lyricRows;
    for (const auto& note : region.midiNotes)
        if (overlaps(region.startBeat + note.startBeat, note.lengthBeats, lo, hi)) {
            ++inRange;
            if (!note.lyric.empty() && lyricRows.size() < 8) {
                auto syllable = object(); put(syllable, "note_id", juce::String(note.id));
                put(syllable, "text", juce::String(note.lyric).substring(0, 80));
                lyricRows.add(syllable);
            }
        }
    put(row, "note_count_total", static_cast<int>(region.midiNotes.size()));
    put(row, "note_count_in_range", inRange); put(row, "selected_lyrics", lyricRows);
    put(row, "take_count", static_cast<int>(region.takes.size()));
    put(row, "active_take_id", juce::String(region.activeTakeId));
    for (const auto& take : region.takes) if (take.takeId == region.activeTakeId) {
        put(row, "active_take_label", juce::String(take.label).substring(0, 80));
        put(row, "active_take_source", take.source == TakeSource::Recorded ? "recorded" :
            take.source == TakeSource::Generated ? "generated" : "edited");
        break;
    }
    if (!region.lyrics.empty()) put(row, "lyrics", juce::String(region.lyrics).substring(0, 240));
    return row;
}
juce::var trackSummary(const Track& track, const ProjectState& project,
                       const std::set<std::string>& chosen, double lo, double hi,
                       juce::Array<juce::var>& refs, bool& truncated) {
    auto row = object();
    put(row, "id", juce::String(track.id));
    put(row, "name", juce::String(track.name).substring(0, 80));
    put(row, "role", track.type == TrackType::Midi ? "midi" :
         track.type == TrackType::Audio ? "audio" :
         track.type == TrackType::Drummer ? "drummer" : "bus");
    put(row, "volume_db", track.volumeDb); put(row, "pan", track.pan);
    put(row, "insert_count", static_cast<int>(track.inserts.size()));
    juce::Array<juce::var> processing;
    for (const auto& effect : track.inserts) {
        if (processing.size() >= 8) break;
        auto insert = object(); put(insert, "id", juce::String(effect.id));
        put(insert, "type", juce::String(effectTypeToString(effect.type)));
        put(insert, "bypassed", effect.isBypassed);
        processing.add(insert);
    }
    put(row, "active_processing", processing);
    juce::Array<juce::var> regions;
    for (const auto& region : track.regions) if (chosenRegion(project, track, region, chosen, lo, hi)) {
        if (refs.size() < 24) {
            auto ref = object(); put(ref, "region_id", juce::String(region.id));
            put(ref, "detail", "notes"); put(ref, "range_start_beat", lo);
            put(ref, "range_end_beat", hi); refs.add(ref);
        } else truncated = true;
        if (regions.size() < 8) regions.add(regionSummary(region, lo, hi)); else truncated = true;
    }
    put(row, "regions", regions); return row;
}
juce::var namedSection(const ProjectState& project, double lo, double hi) {
    juce::Array<juce::var> sections;
    int total = 0;
    for (const auto& s : project.sections) if (overlaps(s.startBeat, s.lengthBeats, lo, hi)) {
        ++total; if (sections.size() >= 8) continue;
        auto row = object(); put(row, "id", juce::String(s.id));
        put(row, "human_name", juce::String(s.name).substring(0, 80));
        put(row, "start_beat", s.startBeat);
        put(row, "length_beats", s.lengthBeats); sections.add(row);
    }
    auto context = object(); put(context, "spans", sections); put(context, "total", total);
    return context;
}
juce::var harmony(const ProjectState& project, double lo, double hi) {
    juce::Array<juce::var> chords;
    int total = 0;
    for (const auto& c : project.songAnalysis.detectedChords) if (c.beat >= lo && c.beat < hi) {
        ++total; if (chords.size() >= 12) continue;
        auto row = object(); put(row, "beat", c.beat); put(row, "label", juce::String(c.chord));
        put(row, "source", "audio_analysis");
        if (c.confidenceMeasured) put(row, "confidence", c.confidence);
        else put(row, "confidence", juce::var());
        chords.add(row);
    }
    auto context = object(); put(context, "detected_chords", chords);
    put(context, "total", total); put(context, "method", "analysis_chord_template");
    return context;
}
juce::var recentEdits(const UndoStack& history) {
    juce::Array<juce::var> edits;
    const auto total = history.getUndoSize();
    for (size_t i = total > 5 ? total - 5 : 0; i < total; ++i) {
        auto row = object(); put(row, "command", juce::String(history.getCommandNameAt(i)));
        put(row, "version", static_cast<juce::int64>(history.getCommandVersionAt(i))); edits.add(row);
    }
    return edits;
}
bool fits(const juce::var& data) {
    return juce::JSON::toString(data, true).getNumBytesAsUTF8() <= kEnvelopeBytes;
}
int arrayCount(const juce::var& holder, const char* key) {
    const auto value = holder.getProperty(key, {});
    const auto* arr = value.getArray();
    return arr ? arr->size() : 0;
}
bool dropLast(juce::var& holder, const char* key) {
    auto value = holder.getProperty(key, {});
    auto* arr = value.getArray();
    if (!arr || arr->isEmpty()) return false;
    arr->remove(arr->size() - 1);
    put(holder, key, value);
    return true;
}
bool dropNested(juce::var& data, const char* parent, const char* key) {
    auto nested = data.getProperty(parent, {});
    if (!dropLast(nested, key)) return false;
    put(data, parent, nested);
    return true;
}
/** F75: older comparisons may go, but the newest question and answer always stay in the handoff. */
bool dropOlderComparison(juce::var& data) {
    const auto rows = data.getProperty("conversation", {}).getProperty("recent_comparisons", {});
    return rows.isArray() && rows.getArray()->size() > 1 && dropNested(data, "conversation", "recent_comparisons");
}
bool trimEnvelope(juce::var& data) {
    int refs = 0, tracks = 0, chords = 0, sections = 0, tempo = 0, signatures = 0;
    while (!fits(data)) {
        if (dropLast(data, "follow_up_references")) ++refs;
        else if (dropNested(data, "conversation", "recent_decisions")) put(data, "conversation_details_omitted", true);
        else if (dropOlderComparison(data)) put(data, "conversation_details_omitted", true);
        else if (dropLast(data, "tracks")) ++tracks;
        else if (dropNested(data, "harmony", "detected_chords")) ++chords;
        else if (dropNested(data, "sections", "spans")) ++sections;
        else if (dropNested(data, "tempo", "changes")) ++tempo;
        else if (dropNested(data, "time_signature", "changes")) ++signatures;
        else return false;
        auto omitted = object(); put(omitted, "detail_references", refs);
        put(omitted, "track_summaries", tracks); put(omitted, "detected_chords", chords);
        put(omitted, "section_spans", sections); put(omitted, "tempo_changes", tempo);
        put(omitted, "signature_changes", signatures); put(data, "omitted", omitted);
        put(data, "truncated", true);
    }
    return true;
}
juce::var noteDetail(const MidiNote& note) {
    auto row = object(); put(row, "id", juce::String(note.id)); put(row, "pitch_midi", note.pitch);
    put(row, "start_beat", note.startBeat); put(row, "length_beats", note.lengthBeats);
    put(row, "velocity_0_1", note.velocity); put(row, "lyric", juce::String(note.lyric));
    return row;
}
} // namespace

std::string focusedSongRevision(const ProjectState& project) { return songRevision(project); }
std::string focusedSelectionRevision(const ProjectState& project) { return selectedIdentity(project); }

FocusedContextResult makeFocusedMusicalContext(const ProjectState& project,
    const UndoStack& history, const juce::var& arguments) {
    const auto tracks = selectedTracks(project);
    const auto [lo, hi] = selectedRange(project, arguments);
    if (tracks.empty() || !std::isfinite(lo) || !std::isfinite(hi) || lo < 0 || hi <= lo)
        return {{}, "Select regions, or select tracks and supply a finite start_beat/end_beat range."};
    auto data = object(); bool truncated = false;
    put(data, "project_id", juce::String(project.projectId));
    put(data, "source_revision", juce::String(songRevision(project)));
    put(data, "selection_revision", juce::String(selectedIdentity(project)));
    put(data, "range_start_beat", lo); put(data, "range_end_beat", hi);
    put(data, "timebase", "quarter_note_beats");
    put(data, "concern", juce::String(stringAt(arguments, "concern")).substring(0, 300));
    put(data, "sections", namedSection(project, lo, hi));
    put(data, "tempo", tempoContext(project, lo, hi));
    put(data, "time_signature", signatureContext(project, lo, hi));
    put(data, "harmony", harmony(project, lo, hi));
    put(data, "recent_local_edits", recentEdits(history));
    put(data, "conversation", collaborationHandoff(project));
    auto missing = object(); put(missing, "measured_audio_summary", "not_measured_for_this_range");
    put(missing, "musical_quality", "requires_human_or_connected_intelligence");
    put(data, "missing", missing);
    juce::Array<juce::var> rows, refs;
    for (const auto& track : project.tracks) if (tracks.count(track.id)) {
        auto row = trackSummary(track, project, tracks, lo, hi, refs, truncated);
        if (rows.size() < 12) rows.add(row); else truncated = true;
    }
    put(data, "tracks", rows);
    for (auto& ref : refs) {
        put(ref, "source_revision", data.getProperty("source_revision", ""));
        put(ref, "selection_revision", data.getProperty("selection_revision", ""));
    }
    put(data, "follow_up_references", refs);
    put(data, "total_selected_tracks", static_cast<int>(tracks.size()));
    put(data, "truncated", truncated || arrayCount(data.getProperty("tempo", {}), "changes")
        < static_cast<int>(data.getProperty("tempo", {}).getProperty("total_changes", 0))
        || arrayCount(data.getProperty("time_signature", {}), "changes")
        < static_cast<int>(data.getProperty("time_signature", {}).getProperty("total_changes", 0)));
    if (!trimEnvelope(data)) return {{}, "Selection cannot fit even in the minimal 8 KiB context."};
    return {data, {}};
}

FocusedContextResult expandFocusedMusicalContext(const ProjectState& project,
    const juce::var& arguments) {
    if (stringAt(arguments, "source_revision") != songRevision(project) ||
        stringAt(arguments, "selection_revision") != selectedIdentity(project))
        return {{}, "Context reference is stale: the song or selection changed. Request fresh context."};
    const auto id = stringAt(arguments, "region_id");
    const double lo = numberAt(arguments, "range_start_beat", -1.0);
    const double hi = numberAt(arguments, "range_end_beat", -1.0);
    if (!std::isfinite(lo) || !std::isfinite(hi) || lo < 0.0 || hi <= lo)
        return {{}, "Context reference needs its finite selected range."};
    const int offset = static_cast<int>(numberAt(arguments, "offset", 0));
    if (offset < 0 || offset % kPageSize != 0) return {{}, "offset must be a nonnegative multiple of 32."};
    for (const auto& track : project.tracks) for (const auto& region : track.regions) if (region.id == id) {
        if (!overlaps(region.startBeat, region.lengthBeats, lo, hi))
            return {{}, "Region is outside the referenced selected range."};
        if (std::find(project.selection.selectedRegionIds.begin(),
                      project.selection.selectedRegionIds.end(), id) == project.selection.selectedRegionIds.end()
            && std::find(project.selection.selectedTrackIds.begin(),
                         project.selection.selectedTrackIds.end(), track.id) == project.selection.selectedTrackIds.end())
            return {{}, "Region is outside the current selection."};
        auto data = object(); juce::Array<juce::var> notes;
        std::vector<const MidiNote*> selected;
        for (const auto& note : region.midiNotes)
            if (overlaps(region.startBeat + note.startBeat, note.lengthBeats, lo, hi))
                selected.push_back(&note);
        const int count = static_cast<int>(selected.size());
        for (int i = offset; i < std::min(offset + kPageSize, count); ++i)
            notes.add(noteDetail(*selected[static_cast<size_t>(i)]));
        put(data, "region_id", juce::String(id)); put(data, "offset", offset);
        put(data, "total", count); put(data, "notes", notes);
        put(data, "next_offset", offset + kPageSize < count ? offset + kPageSize : -1);
        put(data, "timebase", "quarter_note_beats");
        return {data, {}};
    }
    return {{}, "Selected region no longer exists."};
}
} // namespace MusiqueBox
