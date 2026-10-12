/** Standard MIDI represents tempo ramps as bounded one-tick constant segments.
 * Each segment preserves the integrated elapsed time of the song tempo map.
 * This export projection never changes stored timing or source notes.
 */
#pragma once
#include <state/TranspositionPlayback.h>
#include <state/NoteEditSelection.h>
#include <stdexcept>

namespace MusiqueBox {
/** Bound tick values before conversion to the MIDI writer's integer domain. */
inline double midiTick(double beat) {
    const double tick = beat * 960;
    if (!std::isfinite(tick) || tick < 0 || tick > 268435455)
        throw std::runtime_error("MIDI timeline exceeds the supported 28-bit tick range.");
    return std::round(tick);
}
inline void addMidiTempo(juce::MidiMessageSequence& result, double beat, double microseconds) {
    if (!std::isfinite(microseconds) || microseconds < 1 || microseconds > 16777215)
        throw std::runtime_error("MIDI tempo is outside the Standard MIDI File range.");
    result.addEvent(juce::MidiMessage::tempoMetaEvent(static_cast<int>(std::round(microseconds))), midiTick(beat));
}

/** Sample a ramp with an integer loop counter, including large beat positions. */
inline void appendMidiRamp(juce::MidiMessageSequence& result, const ProjectState& song, double start, double end) {
    midiTick(end);
    const double count = std::ceil((end - start) * 960);
    if (count + result.getNumEvents() > 250000)
        throw std::runtime_error("MIDI tempo ramps exceed the 250000-event export limit.");
    for (size_t piece = 0; piece < static_cast<size_t>(count); ++piece) {
        const double beat = start + piece / 960.0;
        const double next = std::min(end, start + (piece + 1) / 960.0);
        addMidiTempo(result, beat, song.tempoMap.beatsToSecondsSpan(beat, next, song.bpm) * 1000000 / (next - beat));
    }
}

/** Event boundaries are quantized once to the file's 960-tick quarter note. */
inline juce::MidiMessageSequence midiTimeline(const ProjectState& song) {
    juce::MidiMessageSequence result;
    addMidiTempo(result, 0, 60000000.0 / song.tempoMap.getBpmAtBeat(0, song.bpm));
    result.addEvent(juce::MidiMessage::timeSignatureMetaEvent(song.timeSignatureNumerator, song.timeSignatureDenominator), 0);
    for (size_t i = 0; i < song.tempoMap.events.size(); ++i) {
        const auto& event = song.tempoMap.events[i];
        if (event.curveType != TempoCurveType::LinearRamp || i + 1 == song.tempoMap.events.size()) {
            addMidiTempo(result, event.startBeat, 60000000.0 / event.bpm); continue;
        }
        appendMidiRamp(result, song, event.startBeat, song.tempoMap.events[i + 1].startBeat);
    }
    for (const auto& event : song.timeSignatureMap.events)
        result.addEvent(juce::MidiMessage::timeSignatureMetaEvent(event.numerator, event.denominator), midiTick(event.startBeat));
    return result;
}

/** Export the same rearticulation and opt-out behavior as the live scheduler. */
inline void appendTransposedMidi(juce::MidiMessageSequence& sequence, const ProjectState& song,
    const Track& track, const MidiNote& source, double start, double end, int channel, juce::uint8 velocity) {
    std::vector<EngineMidiNote> notes;
    compileNoteTransposition(song, {source.pitch, start, end, source.velocity, track.id, source.pitchOffsetCents}, notes);
    for (const auto& note : notes) {
        sequence.addEvent(juce::MidiMessage::noteOn(channel, note.pitch, velocity), midiTick(note.startBeat));
        sequence.addEvent(juce::MidiMessage::noteOff(channel, note.pitch), midiTick(note.endBeat));
    }
}

/** Retain controller values; only their song position changes on repetition. */
inline void appendMidiController(juce::MidiMessageSequence& sequence, const MidiControllerEvent& event,
                                 int channel, double beat) {
    if (event.type == 0)
        sequence.addEvent(juce::MidiMessage::controllerEvent(channel, event.num, static_cast<int>(event.value)), midiTick(beat));
    else if (event.type == 1)
        sequence.addEvent(juce::MidiMessage::pitchWheel(channel,
            std::clamp(static_cast<int>(std::lround(8192 + event.value * 8192)), 0, 16383)), midiTick(beat));
}

/** One occurrence uses the same pitch splitter as playback, without source edits. */
inline void appendMidiOccurrence(juce::MidiMessageSequence& sequence, const ProjectState& song,
    const Track& track, const Region& region, double offset, int channel, int& roundedNotes) {
    for (const auto& note : region.midiNotes) {
        const double head = std::max(0.0, offset + note.startBeat);
        const double tail = std::min(region.lengthBeats, offset + note.startBeat + note.lengthBeats);
        if (tail <= head) continue;
        if (std::abs(note.pitchOffsetCents) >= 0.5 || !note.tuningSystemId.empty()) ++roundedNotes;
        appendTransposedMidi(sequence, song, track, note, region.startBeat + head, region.startBeat + tail,
            channel, static_cast<juce::uint8>(std::clamp(static_cast<int>(note.velocity * 127), 0, 127)));
        if (!note.lyric.empty()) sequence.addEvent(juce::MidiMessage::textMetaEvent(5, note.lyric), midiTick(region.startBeat + head));
    }
    for (const auto& event : visibleMidiControllers(region))
        if (offset + event.beat <= region.lengthBeats)
            appendMidiController(sequence, event, channel, region.startBeat + offset + event.beat);
}

/** Bound repetitions and conservative event expansion before allocating them. */
inline juce::MidiMessageSequence midiTrack(const ProjectState& song, const Track& track, int channel, int& roundedNotes,
                                          int remainingEvents = 1000000) {
    if (remainingEvents < 1) throw std::runtime_error("MIDI export exceeds 1000000 total events.");
    juce::MidiMessageSequence result;
    result.addEvent(juce::MidiMessage::textMetaEvent(3, track.name), 0);
    for (const auto& region : track.regions) {
        midiTick(region.startBeat); midiTick(region.startBeat + region.lengthBeats);
        if (region.lengthBeats == 0) continue;
        const double loop = region.loopEnabled && region.loopLengthBeats > 0 ? region.loopLengthBeats : region.lengthBeats;
        const double count = std::ceil(region.lengthBeats / loop);
        const double events = count * (region.midiNotes.size() * (song.transpositionMap.events.size() + 1.0) * 3
            + visibleMidiControllers(region).size());
        if (!std::isfinite(count) || count < 1 || count > 65536 || events + result.getNumEvents() > remainingEvents)
            throw std::runtime_error("MIDI export exceeds 65536 repetitions or 1000000 total events.");
        for (size_t i = 0; i < static_cast<size_t>(count); ++i)
            appendMidiOccurrence(result, song, track, region, i * loop, channel, roundedNotes);
    }
    return result;
}

/** Build before opening the destination, so an invalid song preserves old output. */
inline juce::MidiFile songMidiFile(const ProjectState& song, int& roundedNotes) {
    juce::MidiFile result; result.setTicksPerQuarterNote(960);
    const auto timeline = midiTimeline(song); result.addTrack(timeline);
    int remainingEvents = 1000000 - timeline.getNumEvents();
    int index = 0;
    for (const auto& track : song.tracks) {
        if (track.type != TrackType::Midi && track.type != TrackType::Drummer) continue;
        int channel = 1 + (index++ % 15); if (channel >= 10) ++channel;
        if (track.type == TrackType::Drummer) channel = 10;
        const auto events = midiTrack(song, track, channel, roundedNotes, remainingEvents);
        remainingEvents -= events.getNumEvents(); result.addTrack(events);
    }
    return result;
}
} // namespace MusiqueBox
