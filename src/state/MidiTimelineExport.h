/** Standard MIDI represents tempo ramps as bounded constant segments, one per 16th note.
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
    // N10: one event per tick made 11,524 tempo events from a 12-beat ramp. A 16th note is fine
    // enough to hear as a smooth ramp, and each piece still keeps the true elapsed time.
    constexpr double kPiecesPerBeat = 4.0;
    const double count = std::ceil((end - start) * kPiecesPerBeat);
    if (count + result.getNumEvents() > 250000)
        throw std::runtime_error("MIDI tempo ramps exceed the 250000-event export limit.");
    for (size_t piece = 0; piece < static_cast<size_t>(count); ++piece) {
        const double beat = start + piece / kPiecesPerBeat;
        const double next = std::min(end, start + (piece + 1) / kPiecesPerBeat);
        addMidiTempo(result, beat, song.tempoMap.beatsToSecondsSpan(beat, next, song.bpm) * 1000000 / (next - beat));
    }
}

/** Semitones above C for a key name ("C", "F#", "Bb"); -1 when it is not one. */
inline int midiKeyPitchClass(const std::string& root) {
    static const char* sharps[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    static const char* flats[] = {"C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B"};
    for (int i = 0; i < 12; ++i)
        if (root == sharps[i] || root == flats[i]) return i;
    return -1;
}

/** 1 = major, 0 = minor, -1 = a mode a MIDI key signature cannot say (dorian, blues...). */
inline int midiKeyMode(const std::string& scale) {
    if (scale == "major" || scale == "ionian") return 1;
    if (scale == "minor" || scale == "natural_minor" || scale == "aeolian"
        || scale == "harmonic_minor" || scale == "melodic_minor") return 0;
    return -1;
}

/**
 * F72: the song's key as a MIDI key signature: sharps (+) or flats (-), -7..7. Returns false
 * when the key has no such signature, so the file says nothing rather than something wrong.
 * Spelling follows the circle of fifths: F# major is 6 sharps, Gb major would be written 6 sharps too.
 */
inline bool midiKeySignature(const ProjectState& song, int& sharpsOrFlats, bool& isMinor) {
    const int pc = midiKeyPitchClass(song.keyRoot), mode = midiKeyMode(song.keyScale);
    if (pc < 0 || mode < 0) return false;
    isMinor = mode == 0;
    const int majorPc = isMinor ? (pc + 3) % 12 : pc;          // a minor key shares its relative major's signature
    static const int fifths[] = {0, -5, 2, -3, 4, -1, 6, 1, -4, 3, -2, 5}; // C, Db, D, Eb, E, F, F#, G, Ab, A, Bb, B
    sharpsOrFlats = fifths[majorPc];
    return true;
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
    // F72: the key and the named sections travel too, as a key signature and markers (meta type 6),
    // which other programs show as the song's key and its Verse/Chorus labels.
    int sharpsOrFlats = 0; bool isMinor = false;
    if (midiKeySignature(song, sharpsOrFlats, isMinor))
        result.addEvent(juce::MidiMessage::keySignatureMetaEvent(sharpsOrFlats, isMinor), 0);
    for (const auto& section : song.sections)
        if (!section.name.empty()) result.addEvent(juce::MidiMessage::textMetaEvent(6, section.name), midiTick(section.startBeat));
    return result;
}

/**
 * F72: what a MIDI file of this song leaves out, one sentence each, so an export never lets the
 * person believe the file IS the song. Tuning between keys is counted separately (roundedNotes).
 */
inline std::vector<std::string> midiExportLosses(const ProjectState& song) {
    std::vector<std::string> lost;
    int audio = 0;
    for (const auto& track : song.tracks)
        if (track.type != TrackType::Midi && track.type != TrackType::Drummer) ++audio;
    if (audio > 0) lost.push_back(std::to_string(audio) + " audio or bus track(s) are not in the MIDI file: MIDI holds notes, not recordings.");
    lost.push_back("Sounds, effects, mixer levels and automation are not in the MIDI file; the program that opens it chooses its own instruments.");
    if (midiKeyMode(song.keyScale) < 0 || midiKeyPitchClass(song.keyRoot) < 0)
        lost.push_back("The key (" + song.keyRoot + " " + song.keyScale + ") has no MIDI key signature, so none was written.");
    return lost;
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
