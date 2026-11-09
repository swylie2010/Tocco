/** F58: nondestructive take windows shared by selection, comp and audition.
 * Message/worker threads only. MIDI slices chase controller state at the head
 * and release sustain at the tail; recordings and full take payloads stay intact.
 */
#pragma once
#include <state/StateModels.h>
#include <common/ToccoAudioFormats.h>   // R37 N35: mp3 without its lead-in
#include <state/PathUtils.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_cryptography/juce_cryptography.h>
#include <algorithm>
#include <cmath>
#include <map>

namespace MusiqueBox {

/** Give a copied live note a stable identity without changing its source payload. */
inline std::string scopedTakeNoteId(const std::string& region, const std::string& source,
                                    const std::string& note) {
    juce::MemoryOutputStream bytes;
    for (const auto* part : {&region, &source, &note}) {
        bytes.writeInt64(static_cast<juce::int64>(part->size()));
        bytes.write(part->data(), part->size());
    }
    return "tn_" + juce::SHA256(bytes.getData(), bytes.getDataSize()).toHexString()
        .substring(0, 56).toStdString();
}

/** Find a stable take identity without guessing at another performance. */
inline const Take* takeById(const Region& region, const std::string& id) {
    for (const auto& take : region.takes) if (take.takeId == id) return &take;
    return nullptr;
}

/** Retain an existing admitted window before making its first alternate take. */
inline void retainOriginalTake(Region& region, const std::string& label = "Take 1") {
    if (!region.takes.empty()) return;
    Take original;
    original.takeId = region.id + "_take_1";
    original.label = label;
    original.source = region.isGenerated ? TakeSource::Generated : TakeSource::Recorded;
    original.fileReference = region.fileReference;
    original.sourceOffsetBeat = region.type == RegionType::Audio ? region.clipStartBeat : 0;
    original.capturedLengthBeats = region.lengthBeats;
    original.sourceBpm = region.loopOriginalBpm;
    original.midiNotes = region.midiNotes;
    original.controllerEvents = region.controllerEvents;
    region.takes.push_back(std::move(original));
    region.activeTakeId = region.takes.back().takeId;
    // Legacy MIDI payloads are already local to their current trimmed window.
    if (region.type == RegionType::Midi) region.clipStartBeat = 0;
}

/** Give legacy/implicit sources the region's clock before another take changes it. */
inline void preserveTakeClocks(Region& region) {
    for (auto& take : region.takes) if (take.sourceBpm == 0) take.sourceBpm = region.loopOriginalBpm;
}

/** Reject malformed metadata before either selecting or assembling its window. */
inline std::string takeMetadataRefusal(const Take& take) {
    if (!std::isfinite(take.sourceOffsetBeat) || take.sourceOffsetBeat < 0
        || !std::isfinite(take.sourceBpm) || take.sourceBpm < 0
        || !std::isfinite(take.capturedLengthBeats) || take.capturedLengthBeats < 0)
        return "Take '" + take.label + "' has invalid source-window metadata.";
    return {};
}

/** Admit a known captured extent without stretching a partial pass into a full one. */
inline std::string takeWindowRefusal(const Region& region, const Take& take, double start) {
    const auto invalid = takeMetadataRefusal(take);
    if (!invalid.empty()) return invalid;
    if (take.capturedLengthBeats == 0) return {};
    const bool comp = region.id.find("_comp_") != std::string::npos;
    if (start < 0 || start >= take.capturedLengthBeats
        || (comp && start + region.lengthBeats > take.capturedLengthBeats + 1e-8))
        return "Take '" + take.label + "' is a partial pass outside this source window.";
    return {};
}

/** Comp boundaries stay fixed; a root choice exposes the actual captured pass. */
inline void applyTakeExtent(Region& region, const Take& take, double start) {
    if (take.capturedLengthBeats > 0 && region.id.find("_comp_") == std::string::npos)
        region.lengthBeats = take.capturedLengthBeats - start;
}

/** File admission used by both live surfaces; model-only commands may be offline. */
inline std::string takeSourceRefusal(const ProjectState& project, const Region& region, const Take& take) {
    if (region.type != RegionType::Audio) return {};
    try {
        const auto file = resolveAssetPath(take.fileReference, project);
        juce::AudioFormatManager formats;
        MusiqueBox::registerToccoFormats(formats);
        std::unique_ptr<juce::AudioFormatReader> reader(file.existsAsFile() ? formats.createReaderFor(file) : nullptr);
        if (reader && reader->lengthInSamples > 0) return {};
    } catch (const std::exception& e) {
        return "Take '" + take.label + "' (" + take.takeId + "): " + e.what();
    }
    return "Take '" + take.label + "' (" + take.takeId + "): missing or unreadable source '" + take.fileReference + "'.";
}

/** Clip crossing notes, rather than dropping them or letting them cross a seam. */
inline std::vector<MidiNote> takeNotesInWindow(const Take& take, double start, double length) {
    std::vector<MidiNote> result;
    for (auto note : take.midiNotes) {
        const double head = std::max(start, note.startBeat);
        const double tail = std::min(start + length, note.startBeat + note.lengthBeats);
        if (tail <= head) continue;
        note.startBeat = head - start;
        note.lengthBeats = tail - head;
        result.push_back(std::move(note));
    }
    return result;
}

/** Chase the selected source's CC/pitch state, then bound sustain to this span. */
inline std::vector<MidiControllerEvent> takeControllersInWindow(const Take& take, double start, double length) {
    std::map<std::pair<int, int>, MidiControllerEvent> chase;
    chase[{0, 64}] = {"f58_sustain_head", 0, 0, 64, 0};
    chase[{1, 0}] = {"f58_pitch_head", 0, 1, 0, 0};
    chase[{0, 1}] = {"f58_mod_head", 0, 0, 1, 0};
    std::vector<MidiControllerEvent> result;
    auto events = take.controllerEvents;
    std::stable_sort(events.begin(), events.end(), [](const auto& a, const auto& b) { return a.beat < b.beat; });
    for (auto event : events) {
        if (event.beat < start) chase[{event.type, event.num}] = event;
        else if (event.beat < start + length) {
            if (event.beat == start) chase.erase({event.type, event.num});
            event.beat -= start; result.push_back(event);
        }
    }
    for (auto& [key, event] : chase) { event.beat = 0; result.insert(result.begin(), event); }
    result.push_back({"f58_sustain_release", length, 0, 64, 0});
    return result;
}

/** F65: hand edits made to a MIDI region belong to the take they were made on.
    Region notes are a WINDOW onto the active take; note edits change the window
    only. Until F65, choosing another take and coming back silently replaced those
    edits with the take's untouched notes. Call this before the active take changes:
    it writes the window back into the take (notes outside the window are kept) and
    labels a changed take "(edited)". Comps are assembled, not edited -- left alone. */
inline void keepEditsInActiveTake(Region& region) {
    if (region.type != RegionType::Midi || region.id.find("_comp_") != std::string::npos) return;
    Take* take = nullptr;
    for (auto& t : region.takes) if (t.takeId == region.activeTakeId) take = &t;
    if (take == nullptr) return;
    const double start = region.clipStartBeat, end = start + region.lengthBeats;
    const auto shown = takeNotesInWindow(*take, start, region.lengthBeats);
    const auto same = [](const MidiNote& a, const MidiNote& b) {
        return a.id == b.id && a.pitch == b.pitch && std::abs(a.startBeat - b.startBeat) < 1e-9
            && std::abs(a.lengthBeats - b.lengthBeats) < 1e-9 && a.velocity == b.velocity; };
    if (std::equal(shown.begin(), shown.end(), region.midiNotes.begin(), region.midiNotes.end(), same)) return;
    std::vector<MidiNote> kept;
    for (const auto& n : take->midiNotes)
        if (n.startBeat + n.lengthBeats <= start || n.startBeat >= end) kept.push_back(n);
    for (auto n : region.midiNotes) { n.startBeat += start; kept.push_back(n); }
    take->midiNotes = std::move(kept);
    if (take->label.find("(edited)") == std::string::npos) take->label += " (edited)";
}

/** Apply a window into a take; the take payload itself is never trimmed. */
inline void applyTakeWindow(Region& region, const Take& take, double relativeStart) {
    region.activeTakeId = take.takeId;
    if (region.type == RegionType::Audio) {
        region.fileReference = take.fileReference;
        region.clipStartBeat = take.sourceOffsetBeat + relativeStart;
        if (take.sourceBpm > 0) region.loopOriginalBpm = take.sourceBpm;
    } else {
        region.midiNotes = takeNotesInWindow(take, relativeStart, region.lengthBeats);
        if (region.id.find("_comp_") != std::string::npos)
            for (auto& note : region.midiNotes)
                note.id = scopedTakeNoteId(region.id, take.takeId, note.id);
        region.controllerEvents = takeControllersInWindow(take, relativeStart, region.lengthBeats);
    }
}
} // namespace MusiqueBox
