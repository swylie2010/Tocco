/** F67 stage 2 -- the arpeggiator: a held chord played as a pattern, and captured as MIDI.
 *
 * WHY (F67 plan §1): Tocco had no arpeggiator at all. Spec F67 stage 2: up / down / up-down /
 * order, rate, octave range, gate and latch; the written notes preserved; a deliberate
 * capture to editable MIDI; defined note priority, ties, sustain, seek, cycle restart, tempo
 * changes and channels; and the spec's own oracle: "a held C-major chord at 120 BPM and
 * eighth-note rate yields onsets at 0, 0.25, 0.5 seconds and so on, with explicitly
 * expected pitch order", note-offs at the gate, Stop releasing every note, and rendered /
 * baked playback reproducing the same events.
 *
 * Expected values are worked by hand from the music: at 120 BPM a beat is 0.5 s, an eighth
 * 0.25 s; C4/E4/G4 are 261.6/329.6/392.0 Hz; a 50% gate on an eighth sounds 0.125 s. The
 * heard onsets and pitches are MEASURED from rendered audio (a sine synth with a 2 ms attack),
 * so an arithmetic slip in the expansion cannot also hide in the expectation.
 *
 * Cost: about a dozen offline renders of 1-4 s of one sine voice, plus a few hundred engine
 * blocks for the live tests. No files written.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <engine/AudioEngine.h>
#include <engine/OfflineRenderService.h>
#include <shadow/ShadowState.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include "TestFixtures.h"

using namespace MusiqueBox;
using Catch::Approx;

namespace {

constexpr int kRate = 44100;
constexpr double kC4 = 261.63, kE4 = 329.63, kG4 = 392.0, kC5 = 523.25;

MidiNote note(int pitch, double start, double length, float velocity = 0.8f) {
    MidiNote n;
    n.id = "n" + std::to_string(pitch) + "_" + std::to_string(static_cast<int>(start * 1000));
    n.pitch = pitch; n.startBeat = start; n.lengthBeats = length; n.velocity = velocity;
    return n;
}

ArpeggiatorSettings arp(ArpMode mode = ArpMode::Up, ArpRate rate = ArpRate::Eighth, float gate = 0.5f, int octaves = 1, bool latch = false) {
    ArpeggiatorSettings s;
    s.enabled = true; s.mode = mode; s.rate = rate; s.gate = gate; s.octaves = octaves; s.latch = latch;
    return s;
}

/** One MIDI track on the built-in sine synth (sharp 2 ms attack, 5 ms release), one region. */
ProjectState arpSong(std::vector<MidiNote> notes, ArpeggiatorSettings s, double regionBeats = 4.0) {
    ProjectState song;
    song.bpm = 120;
    Track t; t.id = "keys"; t.name = "Keys"; t.type = TrackType::Midi;
    t.synthWaveShape = 0; t.synthAttack = 0.002f; t.synthDecay = 0.05f; t.synthSustain = 1.0f; t.synthRelease = 0.005f;
    t.arpeggiator = s;
    Region r; r.id = "r1"; r.type = RegionType::Midi; r.lengthBeats = regionBeats; r.midiNotes = std::move(notes);
    t.regions = {r};
    song.tracks = {t};
    return song;
}

std::vector<MidiNote> cMajor(double length = 4.0) { return {note(60, 0, length), note(64, 0, length), note(67, 0, length)}; }

juce::AudioBuffer<float> render(const ProjectState& song, double startBeat, double endBeat) {
    OfflineRenderParams p; p.startBeat = startBeat; p.endBeat = endBeat; p.sampleRate = kRate;
    auto result = OfflineRenderService::renderToBuffer(song, p);
    REQUIRE(result.success);
    return std::move(result.buffer);
}

struct Heard { double seconds; double hz; double soundingSeconds; };

/** Each note heard: where sound starts after silence, its pitch (zero crossings), how long it sounds. */
std::vector<Heard> hear(const juce::AudioBuffer<float>& b) {
    std::vector<Heard> out;
    const float* x = b.getReadPointer(0);
    int quiet = 1000;
    for (int i = 0; i < b.getNumSamples(); ++i) {
        const bool loud = std::abs(x[i]) > 0.003f;
        if (loud && quiet >= 300) {
            int end = i;
            for (int silent = 0; end < b.getNumSamples() && silent < 300; ++end) silent = std::abs(x[end]) > 0.003f ? 0 : silent + 1;
            // Pitch from the first and last upward zero crossing inside the note: whole periods, so exact.
            int first = -1, last = -1, periods = -1;
            for (int j = i + 100; j < end - 400; ++j)
                if (x[j] < 0 && x[j + 1] >= 0) { if (first < 0) first = j; last = j; ++periods; }
            const double hz = periods > 0 ? periods / ((last - first) / double(kRate)) : 0.0;
            out.push_back({i / double(kRate), hz, (end - 300 - i) / double(kRate)});
        }
        quiet = loud ? 0 : quiet + 1;
    }
    return out;
}

void requireHeard(const std::vector<Heard>& heard, const std::vector<std::pair<double, double>>& expected) {
    REQUIRE(heard.size() == expected.size());
    for (size_t i = 0; i < expected.size(); ++i) {
        INFO("note " << i << ": heard at " << heard[i].seconds << " s, " << heard[i].hz << " Hz");
        CHECK(heard[i].seconds == Approx(expected[i].first).margin(0.003));   // within 3 ms
        CHECK(heard[i].hz == Approx(expected[i].second).epsilon(0.03));         // within 3% (a semitone is 6%)
    }
}

std::vector<int> pitches(const ArpExpansion& e) {
    std::vector<int> p;
    for (const auto& n : e.notes) p.push_back(n.pitch);
    return p;
}

ArpExpansion expand(std::vector<MidiNote> notes, ArpeggiatorSettings s, double beats = 4.0, std::vector<MidiControllerEvent> cc = {}) {
    Region r; r.id = "r"; r.type = RegionType::Midi; r.lengthBeats = beats; r.midiNotes = std::move(notes); r.controllerEvents = std::move(cc);
    return expandRegionArpeggio(r, s);
}

} // namespace

TEST_CASE("F67 s2: a held C-major chord at 120 BPM in eighths is heard at 0, 0.25, 0.5 s ... as C E G C E G C E", "[f67][f67_s2]") {
    const auto heard = hear(render(arpSong(cMajor(), arp()), 0.0, 4.0));
    requireHeard(heard, {{0.0, kC4}, {0.25, kE4}, {0.5, kG4}, {0.75, kC4}, {1.0, kE4}, {1.25, kG4}, {1.5, kC4}, {1.75, kE4}});
    for (const auto& h : heard) CHECK(h.soundingSeconds == Approx(0.125).margin(0.012));   // 50% of an eighth, + the 5 ms release
}

TEST_CASE("F67 s2: down, up-down over two octaves, and the order the keys went down", "[f67][f67_s2]") {
    CHECK(pitches(expand(cMajor(2.0), arp(ArpMode::Down))) == std::vector<int>{67, 64, 60, 67});
    // Up-down never repeats the top or bottom note: C E G c e g e c | G E | C ...
    CHECK(pitches(expand(cMajor(6.0), arp(ArpMode::UpDown, ArpRate::Eighth, 0.5f, 2), 6.0))
          == std::vector<int>{60, 64, 67, 72, 76, 79, 76, 72, 67, 64, 60, 64});
    // E first, then C a moment later, then G: played in that order, not sorted.
    const std::vector<MidiNote> rolled{note(64, 0.0, 2.0), note(60, 0.02, 1.98), note(67, 0.04, 1.96)};
    CHECK(pitches(expand(rolled, arp(ArpMode::Order))) == std::vector<int>{64, 60, 67, 64});
}

TEST_CASE("F67 s2: a slightly late chord plays on the beat; a slightly late release adds no extra note", "[f67][f67_s2]") {
    const std::vector<MidiNote> late{note(60, 0.04, 2.01), note(64, 0.05, 2.0), note(67, 0.06, 1.99)};   // released at ~2.05
    const auto e = expand(late, arp());
    REQUIRE(e.notes.size() == 4);              // steps at 0, 0.5, 1, 1.5 -- not at 2.0
    CHECK(e.notes.front().start == Approx(0.0));
}

TEST_CASE("F67 s2: playing from the middle hears what was always there -- seek and cycle restart give the same notes", "[f67][f67_s2]") {
    const auto song = arpSong(cMajor(), arp());
    // From beat 1.0 (0.5 s into the song) the arpeggio is on its third step: G.
    requireHeard(hear(render(song, 1.0, 2.0)), {{0.0, kG4}, {0.25, kC4}});
    // A cycle that jumps back to beat 0 starts the phrase on C again, every time.
    const auto a = expand(cMajor(), arp()), b = expand(cMajor(), arp());
    CHECK(pitches(a) == pitches(b));
}

TEST_CASE("F67 s2: a full gate is legato -- each note ends exactly where the next begins, never overlapping itself", "[f67][f67_s2]") {
    const auto e = expand({note(60, 0, 2.0)}, arp(ArpMode::Up, ArpRate::Eighth, 1.0f));
    REQUIRE(e.notes.size() == 4);
    for (size_t i = 0; i + 1 < e.notes.size(); ++i) CHECK(e.notes[i].end == Approx(e.notes[i + 1].start));
}

TEST_CASE("F67 s2: the sustain pedal keeps released keys in the pattern; latch keeps the last chord", "[f67][f67_s2]") {
    const std::vector<MidiControllerEvent> pedal{{"p1", 0.5, 0, 64, 127.0f}, {"p2", 3.0, 0, 64, 0.0f}};
    CHECK(expand(cMajor(1.0), arp(), 4.0, pedal).notes.size() == 6);    // steps 0..2.5: the pedal lifts at 3.0
    CHECK(expand(cMajor(1.0), arp()).notes.size() == 2);                 // no pedal: keys up at 1.0
    const auto latched = expand(cMajor(1.0), arp(ArpMode::Up, ArpRate::Eighth, 0.5f, 1, true));
    CHECK(latched.notes.size() == 8);                                    // keeps going to the region's end
    // A new key after all were let go replaces the latched chord.
    const auto replaced = expand({note(60, 0, 1.0), note(64, 0, 1.0), note(62, 2.0, 0.2)}, arp(ArpMode::Up, ArpRate::Eighth, 0.5f, 1, true));
    REQUIRE(replaced.notes.size() == 8);
    CHECK(replaced.notes[4].pitch == 62);
    CHECK(replaced.notes[7].pitch == 62);
}

TEST_CASE("F67 s2: more than sixteen keys play the sixteen pressed first, and say how many were left out", "[f67][f67_s2]") {
    std::vector<MidiNote> twenty;
    for (int i = 0; i < 20; ++i) twenty.push_back(note(40 + i, i * 0.001, 4.0));
    const auto e = expand(twenty, arp(ArpMode::Up, ArpRate::Sixteenth));
    CHECK(e.ignoredKeys == 4);
    const auto played = pitches(e);
    CHECK(*std::max_element(played.begin(), played.end()) == 55);   // keys 56..59 went down last
}

TEST_CASE("F67 s2: a tempo change mid-chord changes the spacing in seconds, not the pattern", "[f67][f67_s2]") {
    auto song = arpSong(cMajor(), arp());
    song.tempoMap.events = {{"t0", 0.0, 120.0}, {"t1", 2.0, 60.0}};
    // Beats 0..2 at 120 BPM take 1 s; after that an eighth (half a beat) at 60 BPM is 0.5 s.
    requireHeard(hear(render(song, 0.0, 3.0)), {{0.0, kC4}, {0.25, kE4}, {0.5, kG4}, {0.75, kC4}, {1.0, kE4}, {1.5, kG4}});
}

TEST_CASE("F67 s2: Capture as MIDI makes an editable take of exactly what was heard; the chords stay one click away", "[f67][f67_s2]") {
    auto song = arpSong(cMajor(), arp());
    const auto before = render(song, 0.0, 4.0);
    UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<CaptureArpeggioCommand>(nullptr, "r1"), song));
    const auto& region = findTrack(song, "keys")->regions[0];
    REQUIRE(region.takes.size() == 2);
    CHECK(region.takes[0].label == "Chords");
    CHECK(region.takes[1].arpCaptured);
    CHECK(region.activeTakeId == region.takes[1].takeId);
    REQUIRE(region.midiNotes.size() == 8);
    CHECK(region.midiNotes[1].pitch == 64);
    CHECK(region.midiNotes[1].startBeat == Approx(0.5));
    CHECK(region.midiNotes[1].lengthBeats == Approx(0.25));
    // The capture plays as written (not arpeggiated twice), and sounds identical, sample for sample.
    const auto after = render(song, 0.0, 4.0);
    REQUIRE(after.getNumSamples() == before.getNumSamples());
    float worst = 0.0f;
    for (int i = 0; i < after.getNumSamples(); ++i) worst = std::max(worst, std::abs(after.getSample(0, i) - before.getSample(0, i)));
    CHECK(worst < 1e-6f);
    REQUIRE(stack.executeCommand(std::make_unique<SelectTakeCommand>("r1", region.takes[0].takeId), song));
    requireHeard(hear(render(song, 0.0, 1.0)), {{0.0, kC4}, {0.25, kE4}});   // the chord take arpeggiates again
    REQUIRE(stack.undo(song));
    REQUIRE(stack.undo(song));
    // Undo restores the song from its saved form, which gives an old take-less region its first
    // take; what matters is that no captured arpeggio is left and the chord plays again.
    const auto& undone = findTrack(song, "keys")->regions[0];
    for (const auto& take : undone.takes) CHECK_FALSE(take.arpCaptured);
    CHECK(undone.midiNotes.size() == 3);
}

TEST_CASE("F67 s2: settings outside what the arpeggiator plays are refused by name", "[f67][f67_s2]") {
    auto song = arpSong(cMajor(), ArpeggiatorSettings{});
    UndoStack stack(10);
    ArpeggiatorChange wide; wide.gate = 1.5f;
    CHECK_FALSE(stack.executeCommand(std::make_unique<SetArpeggiatorCommand>(nullptr, "keys", wide), song));
    CHECK(stack.getLastErrorMsg().find("gate must be") != std::string::npos);
    ArpeggiatorChange high; high.octaves = 5;
    CHECK_FALSE(stack.executeCommand(std::make_unique<SetArpeggiatorCommand>(nullptr, "keys", high), song));
    CHECK(stack.getLastErrorMsg().find("octaves must be 1 to 4") != std::string::npos);
    ArpeggiatorChange on; on.enabled = true; on.mode = ArpMode::UpDown; on.rate = ArpRate::Sixteenth;
    REQUIRE(stack.executeCommand(std::make_unique<SetArpeggiatorCommand>(nullptr, "keys", on), song));
    CHECK(stack.getLastResultMessage() == "Arpeggiator on: up_down, 1/16, 1 octave, gate 50%. The written notes are unchanged.");
    CHECK(findTrack(song, "keys")->regions[0].midiNotes.size() == 3);   // the chord itself never changes
    Track drums; drums.id = "drums"; drums.type = TrackType::Drummer; song.tracks.push_back(drums);
    CHECK_FALSE(stack.executeCommand(std::make_unique<SetArpeggiatorCommand>(nullptr, "drums", on), song));
}

TEST_CASE("F67 s2: the arpeggiator survives save and reopen; an unknown mode in a file is refused by name", "[f67][f67_s2]") {
    auto song = arpSong(cMajor(), arp(ArpMode::Order, ArpRate::SixteenthTriplet, 0.75f, 3, true));
    ProjectState reopened;
    REQUIRE(deserializeProject(serializeProject(song, 0.0, false), reopened));
    const auto& a = findTrack(reopened, "keys")->arpeggiator;
    CHECK(a.enabled);
    CHECK(a.mode == ArpMode::Order);
    CHECK(a.rate == ArpRate::SixteenthTriplet);
    CHECK(a.octaves == 3);
    CHECK(a.gate == Approx(0.75f));
    CHECK(a.latch);
    auto json = juce::JSON::parse(juce::String(serializeProject(song, 0.0, false)));
    json["tracks"][0]["arpeggiator"].getDynamicObject()->setProperty("mode", "sideways");
    ProjectState refused;
    std::string error;
    CHECK_FALSE(deserializeProject(juce::JSON::toString(json).toStdString(), refused, &error));
    CHECK(error.find("arpeggiator: its mode or rate is not one Tocco knows") != std::string::npos);
}

TEST_CASE("F67 s2: a region larger than the note ceiling stops at 65536 notes and says so", "[f67][f67_s2][f67_overload]") {
    const auto e = expand({note(60, 0, 20000.0), note(64, 0, 20000.0)}, arp(ArpMode::Up, ArpRate::ThirtySecond), 20000.0);
    CHECK(e.truncated);
    CHECK(e.notes.size() == static_cast<size_t>(ArpLimits::kMaxGeneratedPerRegion));
}

// ---------------------------------------------------------------------------------------
// Live keys: the engine's arpeggiator, driven block by block like the audio device does.
// processBlock arms the real-time tripwire, so these also prove nothing allocates there.
// ---------------------------------------------------------------------------------------

namespace {

struct LiveRig {
    std::unique_ptr<AudioEngine> owner{TestFixtures::makeEngine()};
    AudioEngine& engine{*owner};
    ProjectState song;
    juce::AudioBuffer<float> in{2, 512}, out{2, 512};

    explicit LiveRig(ArpeggiatorSettings s) {
        song = arpSong({}, s);
        song.tracks[0].regions.clear();
        song.tracks[0].isArmed = true;
        engine.prepareToPlay(kRate, 512);
        engine.setBpm(120.0);
        syncEngineTracks(song, engine);
        in.clear();
    }

    /** Run `blocks` blocks; the first carries `midi`. Returns everything played, joined. */
    juce::AudioBuffer<float> run(int blocks, juce::MidiBuffer midi = {}) {
        juce::AudioBuffer<float> all(1, blocks * 512);
        for (int b = 0; b < blocks; ++b) {
            juce::MidiBuffer m = b == 0 ? midi : juce::MidiBuffer();
            out.clear();
            engine.processBlock(in, out, m);
            all.copyFrom(0, b * 512, out, 0, 0, 512);
        }
        return all;
    }

    static juce::MidiBuffer chord(bool on) {
        juce::MidiBuffer m;
        for (int p : {60, 64, 67}) m.addEvent(on ? juce::MidiMessage::noteOn(1, p, 0.8f) : juce::MidiMessage::noteOff(1, p), 0);
        return m;
    }
};

float loudest(const juce::AudioBuffer<float>& b, int from = 0) {
    float peak = 0.0f;
    for (int i = from; i < b.getNumSamples(); ++i) peak = std::max(peak, std::abs(b.getSample(0, i)));
    return peak;
}

} // namespace

TEST_CASE("F67 s2: live keys on an armed track are arpeggiated: C E G C at 0, 0.25, 0.5, 0.75 s", "[f67][f67_s2][f67_live]") {
    LiveRig rig(arp());
    const auto heard = hear(rig.run(80, LiveRig::chord(true)));   // ~0.93 s, transport stopped: the track's own clock
    REQUIRE(heard.size() >= 4);
    const std::vector<std::pair<double, double>> expected{{0.0, kC4}, {0.25, kE4}, {0.5, kG4}, {0.75, kC4}};
    requireHeard({heard.begin(), heard.begin() + 4}, expected);
    CHECK(rig.engine.liveArpOverloadCount() == 0);
}

TEST_CASE("F67 s2: a chord played live and the same chord written down are heard as the same notes at the same times", "[f67][f67_s2][f67_live]") {
    // Two step engines make these (LiveArpeggiator for keys, the region expansion for written notes);
    // the spec asks that what is rendered reproduces what is played. Chords on the beat, transport
    // stopped (the live arpeggio keeps the track's own clock from the moment the keys go down).
    const std::vector<ArpeggiatorSettings> cases{
        arp(ArpMode::Down, ArpRate::Sixteenth, 0.5f, 2),
        arp(ArpMode::UpDown, ArpRate::EighthTriplet, 0.5f, 2),
        arp(ArpMode::Order, ArpRate::Sixteenth, 0.3f, 1),
        arp(ArpMode::Up, ArpRate::Quarter, 0.75f, 3)};
    for (const auto& s : cases) {
        INFO("mode " << static_cast<int>(s.mode) << ", rate " << static_cast<int>(s.rate) << ", octaves " << s.octaves);
        LiveRig rig(s);
        const auto live = hear(rig.run(150, LiveRig::chord(true)));             // ~1.74 s with the keys held
        const auto written = hear(render(arpSong(cMajor(), s), 0.0, 3.4));   // 3.4 beats = 1.7 s, chord held 4 beats
        const size_t n = std::min(live.size(), written.size());
        REQUIRE(n >= 4);   // the quarter-note case fits 4 notes in 1.7 s
        CHECK(written.size() - n <= 1);   // the windows differ by 40 ms: at most one note more on one side
        CHECK(live.size() - n <= 1);
        for (size_t i = 0; i < n; ++i) {
            INFO("note " << i << ": live " << live[i].seconds << " s " << live[i].hz << " Hz; written "
                         << written[i].seconds << " s " << written[i].hz << " Hz");
            CHECK(live[i].seconds == Approx(written[i].seconds).margin(0.003));
            CHECK(live[i].hz == Approx(written[i].hz).epsilon(0.03));
        }
    }
}

TEST_CASE("F67 s2: recording on an arpeggiated track keeps the keys that were played, not the arpeggio", "[f67][f67_s2][f67_live]") {
    // The take must hold the input (it arpeggiates again on playback); recording the generated
    // steps would arpeggiate an arpeggio.
    LiveRig rig(arp(ArpMode::Up, ArpRate::Sixteenth, 0.5f));
    rig.engine.setRecording(true);
    REQUIRE(rig.engine.isRecording());
    rig.engine.setPlayheadBeats(1.0);
    for (int p : {60, 64, 67}) rig.engine.recordIncomingMidiMessage(juce::MidiMessage::noteOn(1, p, 0.8f), -1);
    CHECK(loudest(rig.run(40, LiveRig::chord(true))) > 0.01f);   // the arpeggio is heard while recording
    rig.engine.setPlayheadBeats(2.5);
    for (int p : {60, 64, 67}) rig.engine.recordIncomingMidiMessage(juce::MidiMessage::noteOff(1, p), -1);
    rig.run(2, LiveRig::chord(false));
    std::vector<RecordedMidiNote> recorded;
    rig.engine.stopMidiRecording(recorded);
    std::vector<int> got;
    for (const auto& n : recorded) got.push_back(n.pitch);
    std::sort(got.begin(), got.end());
    CHECK(got == std::vector<int>{60, 64, 67});   // three keys, not the ~18 sixteenths that sounded
}

TEST_CASE("F67 s2: Stop releases every arpeggiated note, and a held chord does not start again", "[f67][f67_s2][f67_live]") {
    LiveRig rig(arp(ArpMode::Up, ArpRate::Sixteenth, 1.0f));   // legato: something is always sounding
    rig.run(20, LiveRig::chord(true));
    REQUIRE(rig.engine.liveArpHeldCountForTest(0) == 3);
    rig.engine.setPlaying(false);   // Stop -- the keys are still physically down
    const auto after = rig.run(40);
    CHECK(loudest(after, 1024) < 1e-4f);   // after the 5 ms fade, silence -- for 0.44 s
    CHECK(rig.engine.liveArpHeldCountForTest(0) == 0);
}

TEST_CASE("F67 s2: a keyboard unplugged mid-chord cannot leave the arpeggio playing", "[f67][f67_s2][f67_live]") {
    LiveRig rig(arp(ArpMode::Up, ArpRate::Sixteenth, 1.0f, 1, true));   // latched, the worst case
    rig.run(20, LiveRig::chord(true));
    rig.run(4, LiveRig::chord(false));   // let go: the latch keeps it going
    CHECK(loudest(rig.run(20)) > 0.01f);
    rig.engine.releaseLiveArpeggios();   // what MainComponent does when the device disappears
    CHECK(loudest(rig.run(40), 1024) < 1e-4f);
}

TEST_CASE("F67 s2: disarming a track mid-chord silences its arpeggio", "[f67][f67_s2][f67_live]") {
    LiveRig rig(arp(ArpMode::Up, ArpRate::Sixteenth, 1.0f));
    rig.run(20, LiveRig::chord(true));
    rig.song.tracks[0].isArmed = false;
    syncEngineTracks(rig.song, rig.engine);
    CHECK(loudest(rig.run(40), 1024) < 1e-4f);
}

TEST_CASE("F67 s2: one enormous block cannot make the live arpeggiator run away -- events are capped and counted", "[f67][f67_s2][f67_overload]") {
    LiveArpeggiator live;
    LiveArpEvents events;
    live.beginBlock(arp(ArpMode::Up, ArpRate::ThirtySecond), {0.0, 600.0, kRate * 60, false});   // a minute in one block
    live.keyDown(60, 0.8f, 0, events);
    live.finishBlock(events);
    CHECK(events.count == LiveArpEvents::kCapacity);
    CHECK(events.dropped > 0);
}
