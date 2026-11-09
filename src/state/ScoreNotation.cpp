/** F60: immutable MusicXML notation projection. Display uses 24 divisions per
 * quarter (including triplets); performed note times and IDs are never mutated.
 * Independent overlapping notes occupy independent voices. N11: the top part carries the
 * tempo (metronome + sound tempo) and section names (rehearsal marks); drums are unpitched. All allocation is on
 * message/worker threads, bounded to 4000 measures and 16000 displayed notes.
 */
#include <state/CommandVocabulary.h>
#include <juce_core/juce_core.h>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <unordered_set>

namespace MusiqueBox {
inline int getFifthsForKey(const std::string&, const std::string&);
inline void getPitchSpelling(int, int, std::string&, int&, int&);
inline std::string getNoteType(int);
inline void parseSyllable(const std::string&, std::string&, std::string&);

namespace ScoreNotation {
struct Note { MidiNote source; int start{}, end{}, voice{}; bool ownsSourceId{true}; };
struct Bar { int start{}, end{}, numerator{}, denominator{}; };

/** Existing identities stay reserved even when only one track is being shown. */
inline std::unordered_set<std::string> sourceIdsFor(const ProjectState& song) {
    std::unordered_set<std::string> ids;
    for (const auto& track : song.tracks) for (const auto& region : track.regions)
        for (const auto& note : region.midiNotes) ids.insert(note.id);
    return ids;
}

/** A continuation remains reversible to its source without stealing another note's ID. */
inline std::string continuationId(const Note& note, int start, const std::unordered_set<std::string>& sourceIds) {
    auto id = note.source.id + "__score_" + std::to_string(start);
    while (sourceIds.count(id)) id.push_back('_');
    return id;
}

/** Add escaped XML character data, never markup assembled from song text. */
inline void text(juce::XmlElement& parent, const char* tag, const juce::String& value) {
    parent.createNewChildElement(tag)->addTextElement(value);
}

/** Convert to the declared display resolution, with admission before narrowing. */
inline int tick(double beat) {
    if (!std::isfinite(beat) || std::abs(beat) > 1000000)
        throw std::runtime_error("Score contains an invalid or out-of-range beat.");
    return static_cast<int>(std::round(beat * 24));
}

/** Project each audible occurrence using the playback pitch boundary semantics. */
inline void appendOccurrence(std::vector<Note>& notes, const ProjectState& song, const Track& track,
    const Region& region, double offset) {
    for (const auto& n : region.midiNotes) {
        if (n.lyric.size() > 4096) throw std::runtime_error("A score lyric exceeds 4096 bytes.");
        const double head = std::max(0.0, offset + n.startBeat);
        const double tail = std::min(region.lengthBeats, offset + n.startBeat + n.lengthBeats);
        if (tail <= head) continue;
        std::vector<EngineMidiNote> performed;
        compileNoteTransposition(song, {n.pitch, region.startBeat + head, region.startBeat + tail,
            n.velocity, track.id, n.pitchOffsetCents}, performed);
        for (size_t i = 0; i < performed.size(); ++i) {
            auto displayed = n; displayed.pitch = performed[i].pitch;
            const int start = tick(performed[i].startBeat);
            notes.push_back({displayed, start, std::max(start + 1, tick(performed[i].endBeat)), 0, offset == 0 && i == 0});
        }
        if (notes.size() > 16000) throw std::runtime_error("Score exceeds 16000 visible notes per track.");
    }
}

/** Clip hidden MIDI, expand loops, then assign non-overlapping voices. */
inline std::vector<Note> notesFor(const ProjectState& song, const Track& track) {
    std::vector<Note> notes;
    for (const auto& region : track.regions) {
        const double length = region.loopEnabled && region.loopLengthBeats > 0 ? region.loopLengthBeats : region.lengthBeats;
        if (length == 0 && region.lengthBeats == 0) continue;
        if (length <= 0 || !std::isfinite(length) || region.lengthBeats / length > 16000)
            throw std::runtime_error("Score has an invalid or oversized loop.");
        for (double offset = 0; offset < region.lengthBeats; offset += length)
            appendOccurrence(notes, song, track, region, offset);
    }
    std::stable_sort(notes.begin(), notes.end(), [](const auto& a, const auto& b) { return a.start < b.start; });
    std::vector<int> ends;
    for (auto& n : notes) {
        auto available = std::find_if(ends.begin(), ends.end(), [&](int end) { return end <= n.start; });
        n.voice = static_cast<int>(available - ends.begin()) + 1;
        if (available == ends.end()) ends.push_back(n.end); else *available = n.end;
        if (ends.size() > 16) throw std::runtime_error("Score exceeds 16 overlapping voices on a track.");
    }
    return notes;
}

/** A signature event starts a bar, including a short bar at a mid-bar change. */
inline std::vector<Bar> barsFor(const ProjectState& song, int last) {
    std::vector<Bar> bars;
    int start = 0;
    while (start < std::max(last, 1)) {
        auto signature = song.timeSignatureMap.barAtBeat(start / 24.0,
            song.timeSignatureNumerator, song.timeSignatureDenominator);
        int end = start + tick(beatsPerBarFor(signature.numerator, signature.denominator));
        for (const auto& change : song.timeSignatureMap.events)
            if (tick(change.startBeat) > start) end = std::min(end, tick(change.startBeat));
        if (end <= start || bars.size() >= 4000)
            throw std::runtime_error("Score exceeds 4000 bars or has an invalid meter.");
        bars.push_back({start, end, signature.numerator, signature.denominator}); start = end;
    }
    return bars;
}

/** Split unusual values into supported ordinary/dotted/triplet durations. */
inline int durationPiece(int remaining) {
    for (int size : {96, 72, 64, 48, 36, 32, 24, 18, 16, 12, 9, 8, 6, 4, 3, 2, 1})
        if (remaining >= size) return size;
    return 1;
}

/** The integer duration is the musical authority; type/dot/ratio explain it. */
inline void rhythm(juce::XmlElement& node, int duration, int voice, const std::string& accidental = {}) {
    text(node, "voice", juce::String(voice));
    text(node, "type", getNoteType(duration));
    if (duration == 9 || duration == 18 || duration == 36 || duration == 72)
        node.createNewChildElement("dot");
    if (!accidental.empty()) text(node, "accidental", accidental);
    if (duration == 1 || duration == 2 || duration == 4 || duration == 8 || duration == 16 || duration == 32 || duration == 64) {
        auto* ratio = node.createNewChildElement("time-modification");
        text(*ratio, "actual-notes", "3"); text(*ratio, "normal-notes", "2");
    }
}

/** Tie fragments keep one source identity; later segments have unique display IDs. */
inline void ties(juce::XmlElement& node, bool stop, bool start, bool notation) {
    if (!stop && !start) return;
    auto* owner = notation ? node.createNewChildElement("notations") : &node;
    for (const auto& entry : {std::pair{stop, "stop"}, std::pair{start, "start"}})
        if (entry.first) owner->createNewChildElement(notation ? "tied" : "tie")->setAttribute("type", entry.second);
}

/** Explicit tuplet notation complements the duration ratio. Consecutive equal
 * triplet notes are bracketed in groups of three, including an incomplete group. */
inline void tuplet(juce::XmlElement& node, const Note& note, const std::vector<Note>& notes, int duration) {
    if (duration != 2 && duration != 4 && duration != 8 && duration != 16 && duration != 32 && duration != 64) return;
    int count = 0, previousEnd = -1; bool following = false;
    for (const auto& candidate : notes) {
        if (candidate.voice != note.voice) continue;
        if (&candidate == &note) break;
        if (candidate.end - candidate.start != duration) { count = 0; previousEnd = -1; continue; }
        if (candidate.start != previousEnd) count = 0;
        ++count; previousEnd = candidate.end;
    }
    if (previousEnd != note.start) count = 0;
    for (const auto& candidate : notes)
        following |= candidate.voice == note.voice && candidate.start == note.end && candidate.end - candidate.start == duration;
    const bool start = count % 3 == 0, stop = count % 3 == 2 || !following;
    if (!start && !stop) return;
    auto* notations = node.getChildByName("notations");
    if (!notations) notations = node.createNewChildElement("notations");
    if (start) notations->createNewChildElement("tuplet")->setAttribute("type", "start");
    if (stop) notations->createNewChildElement("tuplet")->setAttribute("type", "stop");
}

/** Spell conventional pitch and label cents separately instead of losing them. */
inline void pitch(juce::XmlElement& node, const MidiNote& note, int fifths) {
    auto* p = node.createNewChildElement("pitch");
    std::string step; int alter{}, octave{};
    getPitchSpelling(note.pitch, fifths, step, alter, octave);
    text(*p, "step", step);
    if (alter) text(*p, "alter", juce::String(alter));
    text(*p, "octave", juce::String(octave));
}

/** N11: where a General MIDI drum sits on a percussion staff; `cross` = an x notehead (cymbals).
 *  A number not listed returns no step, and is shown at its own spelled position instead. */
struct DrumSpot { const char* step; int octave; bool cross; };
inline DrumSpot drumSpot(int pitch) {
    switch (pitch) {
        case 35: case 36: return {"F", 4, false};                    // kick
        case 37: case 38: case 39: case 40: return {"C", 5, false};  // snare, side stick, clap
        case 41: case 43: return {"A", 4, false};                    // floor toms
        case 45: case 47: return {"D", 5, false};                    // mid toms
        case 48: case 50: return {"E", 5, false};                    // high toms
        case 44: return {"D", 4, true};                              // hi-hat pedal
        case 42: case 46: return {"G", 5, true};                     // hi-hat
        case 49: case 52: case 55: case 57: return {"A", 5, true};   // crashes
        case 51: case 53: case 59: return {"F", 5, true};            // rides
        default: return {nullptr, 0, false};
    }
}

/** N11: a drum is written as unpitched -- a place on the staff -- not as a sung pitch. */
inline void unpitched(juce::XmlElement& node, const MidiNote& note) {
    auto* u = node.createNewChildElement("unpitched");
    const auto spot = drumSpot(note.pitch);
    std::string step = spot.step ? spot.step : ""; int octave = spot.octave, alter{};
    if (!spot.step) getPitchSpelling(note.pitch, 0, step, alter, octave);
    text(*u, "display-step", step); text(*u, "display-octave", juce::String(octave));
}

/** N11: a drum part is a Drummer track, or a MIDI track listening on channel 10 (the drum channel). */
inline bool isDrumPart(const Track& track) {
    return track.type == TrackType::Drummer || (track.type == TrackType::Midi && track.midiChannel == 10);
}

/** N11: the tempo and section marks the score carries, in display ticks. */
struct TempoMark { int at; double bpm; const char* change; };
struct Marks { std::vector<TempoMark> tempi; std::vector<std::pair<int, juce::String>> sections; };

/** The base tempo, then each tempo event; a ramp says accel. or rit. toward the next one. */
inline std::vector<TempoMark> tempoMarks(const ProjectState& song) {
    auto events = song.tempoMap.events;
    std::stable_sort(events.begin(), events.end(), [](const auto& a, const auto& b) { return a.startBeat < b.startBeat; });
    std::vector<TempoMark> out;
    const bool baseValid = std::isfinite(song.bpm) && song.bpm > 0;
    if (baseValid && (events.empty() || events.front().startBeat > 0.0)) out.push_back({0, song.bpm, nullptr});
    for (size_t i = 0; i < events.size(); ++i) {
        const auto& e = events[i];
        if (!std::isfinite(e.bpm) || e.bpm <= 0 || !std::isfinite(e.startBeat) || e.startBeat < 0) continue;
        const char* change = nullptr;
        if (e.curveType == TempoCurveType::LinearRamp && i + 1 < events.size())
            change = events[i + 1].bpm > e.bpm ? "accel." : events[i + 1].bpm < e.bpm ? "rit." : nullptr;
        out.push_back({tick(e.startBeat), e.bpm, change});
    }
    return out;
}

/** Each arrangement section's start, with its name (or its number when it has none). */
inline std::vector<std::pair<int, juce::String>> sectionMarks(const ProjectState& song) {
    auto sections = song.sections;
    std::stable_sort(sections.begin(), sections.end(), [](const auto& a, const auto& b) { return a.startBeat < b.startBeat; });
    std::vector<std::pair<int, juce::String>> out;
    for (size_t i = 0; i < sections.size(); ++i) {
        if (!std::isfinite(sections[i].startBeat) || sections[i].startBeat < 0) continue;
        const juce::String name = juce::String(sections[i].name).trim();
        out.push_back({tick(sections[i].startBeat), name.isEmpty() ? "Section " + juce::String(int(i) + 1) : name.substring(0, 200)});
    }
    return out;
}

/** A direction at `at`: its kind, then an offset into the bar so the notes need not move. */
inline juce::XmlElement* direction(juce::XmlElement& measure) {
    auto* d = measure.createNewChildElement("direction"); d->setAttribute("placement", "above"); return d;
}
inline void offsetInBar(juce::XmlElement& d, const Bar& bar, int at) {
    if (at > bar.start) text(d, "offset", juce::String(at - bar.start));
}

/** A metronome mark (and accel./rit.), plus the sound tempo so playback in a score app agrees. */
inline void tempoMark(juce::XmlElement& measure, const Bar& bar, const TempoMark& mark) {
    auto* d = direction(measure);
    auto* metronome = d->createNewChildElement("direction-type")->createNewChildElement("metronome");
    text(*metronome, "beat-unit", "quarter");
    const bool whole = std::abs(mark.bpm - std::round(mark.bpm)) < 0.05;
    text(*metronome, "per-minute", whole ? juce::String(int(std::lround(mark.bpm))) : juce::String(mark.bpm, 1));
    if (mark.change) text(*d->createNewChildElement("direction-type"), "words", mark.change);
    offsetInBar(*d, bar, mark.at);
    d->createNewChildElement("sound")->setAttribute("tempo", mark.bpm);
}

/** The marks that fall inside this bar. Written on the top part only, as a printed score does. */
inline void marksIn(juce::XmlElement& measure, const Bar& bar, const Marks& marks) {
    for (const auto& section : marks.sections) if (section.first >= bar.start && section.first < bar.end) {
        auto* d = direction(measure);
        text(*d->createNewChildElement("direction-type"), "rehearsal", section.second);
        offsetInBar(*d, bar, section.first);
    }
    for (const auto& t : marks.tempi) if (t.at >= bar.start && t.at < bar.end) tempoMark(measure, bar, t);
}

/** MusicXML alter sets sound; explicit accidental sets visible spelling. Track
 * the preceding same staff position in this bar to show cancelling naturals. */
inline std::string accidentalFor(const Note& note, const std::vector<Note>& notes, int fifths, int barStart) {
    std::string step; int alter{}, octave{}; getPitchSpelling(note.source.pitch, fifths, step, alter, octave);
    const std::string order = fifths < 0 ? "BEADGCF" : "FCGDAEB";
    int prior = order.substr(0, std::min(7, std::abs(fifths))).find(step) != std::string::npos ? (fifths < 0 ? -1 : 1) : 0;
    for (const auto& other : notes) {
        if (&other == &note) break;
        if (other.start < barStart || other.start > note.start) continue;
        std::string previousStep; int previousAlter{}, previousOctave{};
        getPitchSpelling(other.source.pitch, fifths, previousStep, previousAlter, previousOctave);
        if (previousStep == step && previousOctave == octave) prior = previousAlter;
    }
    if (alter == prior) return {};
    return alter > 0 ? "sharp" : alter < 0 ? "flat" : "natural";
}

/** A fragment retains lyrics on its first onset and marks microtonal offsets. */
inline void noteFragment(juce::XmlElement& measure, const Note& n, int start, int duration, int fifths,
    const std::vector<Note>& notes, int barStart, const std::unordered_set<std::string>& sourceIds, bool drums) {
    auto* node = measure.createNewChildElement("note");
    const bool initial = start == n.start;
    node->setAttribute("id", initial && n.ownsSourceId ? n.source.id : continuationId(n, start, sourceIds));
    if (drums) unpitched(*node, n.source); else pitch(*node, n.source, fifths);
    text(*node, "duration", juce::String(duration));
    const bool stop = !initial, more = start + duration < n.end;
    ties(*node, stop, more, false);
    rhythm(*node, duration, n.voice, initial && !drums ? accidentalFor(n, notes, fifths, barStart) : "");
    if (drums && drumSpot(n.source.pitch).cross) text(*node, "notehead", "x");
    ties(*node, stop, more, true);
    if (initial && !more) tuplet(*node, n, notes, duration);
    if (initial && !n.source.lyric.empty()) {
        std::string syllabic, clean; parseSyllable(n.source.lyric, syllabic, clean);
        auto* lyric = node->createNewChildElement("lyric");
        text(*lyric, "syllabic", syllabic); text(*lyric, "text", clean);
    } else if (initial && n.source.isMelisma) node->createNewChildElement("lyric")->createNewChildElement("extend");
}

/** Microtonal offsets are text, explicitly outside conventional accidental encoding. */
inline void centsDirection(juce::XmlElement& measure, const Note& note) {
    if (std::abs(note.source.pitchOffsetCents) < 0.001) return;
    auto* direction = measure.createNewChildElement("direction");
    auto* type = direction->createNewChildElement("direction-type");
    text(*type, "words", juce::String(note.source.pitchOffsetCents, 1) + " cents");
    text(*direction, "voice", juce::String(note.voice));
}

/** Emit a complete rest span, keeping every voice aligned with the bar. */
inline void rests(juce::XmlElement& measure, int amount, int voice) {
    while (amount > 0) {
        const int duration = durationPiece(amount);
        auto* node = measure.createNewChildElement("note"); node->createNewChildElement("rest");
        text(*node, "duration", juce::String(duration)); rhythm(*node, duration, voice);
        amount -= duration;
    }
}

/** Write one voice in order; overlapping voices are rewound with MusicXML backup. */
inline void voice(juce::XmlElement& measure, const Bar& bar, const std::vector<Note>& notes, int v, int fifths,
    const std::unordered_set<std::string>& sourceIds, bool drums) {
    int cursor = bar.start;
    for (const auto& n : notes) {
        if (n.voice != v || n.end <= bar.start || n.start >= bar.end) continue;
        int head = std::max(n.start, bar.start), end = std::min(n.end, bar.end);
        rests(measure, head - cursor, v);
        if (head == n.start) centsDirection(measure, n);
        while (head < end) {
            const int duration = durationPiece(end - head);
            noteFragment(measure, n, head, duration, fifths, notes, bar.start, sourceIds, drums); head += duration;
        }
        cursor = end;
    }
    rests(measure, bar.end - cursor, v);
}

/** Repeat attributes only on change; first bar sets divisions, key and clef. */
inline void attributes(juce::XmlElement& measure, const Bar& bar, bool first,
    bool meterChanged, const ProjectState& song, bool bass, bool drums) {
    if (!first && !meterChanged) return;
    auto* attrs = measure.createNewChildElement("attributes");
    if (first) {
        text(*attrs, "divisions", "24");
        auto* key = attrs->createNewChildElement("key");
        text(*key, "fifths", juce::String(getFifthsForKey(song.keyRoot, song.keyScale)));
        text(*key, "mode", song.keyScale);
    }
    auto* time = attrs->createNewChildElement("time");
    text(*time, "beats", juce::String(bar.numerator)); text(*time, "beat-type", juce::String(bar.denominator));
    if (first) {
        auto* clef = attrs->createNewChildElement("clef");
        text(*clef, "sign", drums ? "percussion" : bass ? "F" : "G"); text(*clef, "line", drums ? "2" : bass ? "4" : "2");
    }
}

/** One track part retains all independent overlapping durations and every bar. */
inline void part(juce::XmlElement& score, const Track& track, const ProjectState& song, const std::vector<Bar>& bars,
    const std::unordered_set<std::string>& sourceIds, const Marks* marks) {
    const auto notes = notesFor(song, track);
    auto* out = score.createNewChildElement("part"); out->setAttribute("id", "P" + track.id);
    int voices = 1; double sum = 0;
    for (const auto& n : notes) { voices = std::max(voices, n.voice); sum += n.source.pitch; }
    const bool bass = !notes.empty() && sum / notes.size() < 57;
    const bool drums = isDrumPart(track);
    const int fifths = drums ? 0 : getFifthsForKey(song.keyRoot, song.keyScale);
    for (size_t i = 0; i < bars.size(); ++i) {
        auto* measure = out->createNewChildElement("measure"); measure->setAttribute("number", static_cast<int>(i + 1));
        const auto& bar = bars[i];
        const bool changed = i && (bar.numerator != bars[i - 1].numerator || bar.denominator != bars[i - 1].denominator);
        attributes(*measure, bar, i == 0, changed, song, bass, drums);
        if (marks) marksIn(*measure, bar, *marks);
        for (int v = 1; v <= voices; ++v) {
            if (v > 1) text(*measure->createNewChildElement("backup"), "duration", juce::String(bar.end - bar.start));
            voice(*measure, bar, notes, v, fifths, sourceIds, drums);
        }
    }
}

/** Export is a projection only. Refuse oversized input instead of silently truncating. */
inline void admitScore(const ProjectState& song, const std::vector<const Track*>& tracks, const std::vector<Bar>& bars) {
    int64_t ticks = 0; size_t count = 0;
    for (const auto* track : tracks) {
        if (track->name.size() > 4096) throw std::runtime_error("A score track name exceeds 4096 bytes.");
        const auto notes = notesFor(song, *track); int voices = 1;
        for (const auto& n : notes) voices = std::max(voices, n.voice);
        ticks += int64_t(voices) * bars.back().end; count += notes.size();
        if (ticks > 500000 || count > 16000)
            throw std::runtime_error("Score is too large for one export; choose a smaller set of tracks.");
    }
}

/** Build bounded notation without changing performance data; errors are explicit. */
inline void partName(juce::XmlElement& list, const Track& track) {
    auto* entry = list.createNewChildElement("score-part"); entry->setAttribute("id", "P" + track.id);
    text(*entry, "part-name", track.name);
    const juce::String name(track.name);
    if (name.isEmpty() || name.startsWith("MIDI Track") || name.startsWith("Audio Track")
        || name.startsWith("Drummer Track") || name.startsWith("Track"))
        entry->getChildByName("part-name")->setAttribute("print-object", "no");
    if (!isDrumPart(track)) return;
    const juce::String id = "P" + juce::String(track.id) + "-I1";   // N11: score apps play it as drums
    auto* instrument = entry->createNewChildElement("score-instrument"); instrument->setAttribute("id", id);
    text(*instrument, "instrument-name", "Drums");
    auto* midi = entry->createNewChildElement("midi-instrument"); midi->setAttribute("id", id);
    text(*midi, "midi-channel", "10");
}

/** Build bounded notation without changing performance data; errors are explicit. */
std::string generate(const ProjectState& song, const std::string& trackId, std::string& error) {
    try {
        error.clear(); std::vector<const Track*> tracks; int last = 0;
        for (const auto& t : song.tracks) if ((trackId.empty() || t.id == trackId)
            && (t.type == TrackType::Midi || t.type == TrackType::Drummer)) {
            tracks.push_back(&t); for (const auto& n : notesFor(song, t)) last = std::max(last, n.end);
        }
        if (tracks.empty()) throw std::runtime_error("No MIDI or Drummer tracks found to export.");
        if (tracks.size() > 64) throw std::runtime_error("Score exceeds 64 tracks.");
        const auto bars = barsFor(song, last);
        admitScore(song, tracks, bars);
        const auto sourceIds = sourceIdsFor(song);
        juce::XmlElement score("score-partwise"); score.setAttribute("version", "4.0");
        auto* work = score.createNewChildElement("work");
        text(*work, "work-title", song.projectFilePath.empty() ? "Tocco Score" : juce::File(song.projectFilePath).getFileNameWithoutExtension());
        auto* parts = score.createNewChildElement("part-list");
        for (const auto* track : tracks) partName(*parts, *track);
        const Marks marks{tempoMarks(song), sectionMarks(song)};
        for (size_t i = 0; i < tracks.size(); ++i) part(score, *tracks[i], song, bars, sourceIds, i == 0 ? &marks : nullptr);
        return score.toString().toStdString();
    } catch (const std::exception& failure) { error = failure.what(); return {}; }
}
}
}
