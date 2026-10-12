/*
 * F34c sitting 2 -- the run-up, the stop, the four sentences, and MIDI that
 * agrees with the audio beside it.
 *
 * Every expected number in this file is computed from what the SINGER was
 * promised, in bars and beats, and never from the expression the production
 * code evaluates (Rule 25). Two bars of count-in in 4/4 is eight beats because
 * a bar of 4/4 has four beats -- not because `calculateBeatsPerMeasure` says
 * so. A note struck 0.05 of a beat early and held for a beat has 0.95 of a beat
 * left inside the punch, by subtraction.
 *
 * Rule 28: the engine comes from the fixture, never off the stack.
 */

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <engine/AudioEngine.h>
#include <ui/MainComponent.h>

#include "TestFixtures.h"

using namespace MusiqueBox;
using Catch::Approx;

namespace {

/** A saved project with one armed audio track and somewhere to record to.

    `punchRefusalReason` refuses a punch on a project with no armed track, so
    every case that presses record needs one; and `ToggleRecordingCommand`
    refuses to record at all until the project has been saved. */
struct PunchFixture {
    ProjectState project;
    juce::File tempDir;

    explicit PunchFixture(const juce::String& name, TrackType type = TrackType::Audio) {
        tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                      .getChildFile("ToccoTest_F34c_s2_" + name);
        if (tempDir.exists()) tempDir.deleteRecursively();
        tempDir.createDirectory();
        tempDir.getChildFile("recorded_audio").createDirectory();

        project.projectFilePath =
            tempDir.getChildFile("punch.tocco").getFullPathName().toStdString();
        project.bpm = 120.0;
        // F58 makes the mode explicit; these punch-replacement contracts keep Replace.
        project.midiOverdub = false;
        project.timeSignatureNumerator = 4;
        project.timeSignatureDenominator = 4;

        Track track;
        track.id = "trk_punch";
        track.name = "Lead Vocal";
        track.type = type;
        track.isArmed = true;
        project.tracks.push_back(track);
    }

    ~PunchFixture() { tempDir.deleteRecursively(); }

    /** Give the song an end, so the "outside project bounds" check has an edge
        to measure against. A project with no regions has no end. */
    void addRegionOfLength(double lengthBeats, RegionType type = RegionType::Audio) {
        Region region;
        region.id = "rgn_bed";
        region.type = type;
        region.name = "Bed";
        region.startBeat = 0.0;
        region.lengthBeats = lengthBeats;
        project.tracks[0].regions.push_back(region);
    }
};

} // namespace

TEST_CASE("F34c s2: a punch rolls in from its pre-roll instead of starting cold",
          "[f34c][punch][sitting2]") {
    PunchFixture fx("preroll");
    fx.addRegionOfLength(16.0);
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;
    REQUIRE(syncEngineTracks(fx.project, engine));
    engine.prepareToPlay(44100.0, 512);

    REQUIRE(stack.executeCommand(std::make_unique<SetPunchBoundsCommand>(engine, 4.0, 8.0), fx.project));
    REQUIRE(stack.executeCommand(std::make_unique<SetPrePostRollCommand>(engine, 2.0, 1.0), fx.project));
    REQUIRE(stack.executeCommand(std::make_unique<TogglePunchCommand>(engine, true), fx.project));

    // The rolls reached the ENGINE, not just the project. Before this sitting
    // `SetPrePostRollCommand` held no engine at all, so the audio thread read a
    // copy nobody had ever written to.
    REQUIRE(engine.getPreRollBeats() == Approx(2.0));
    REQUIRE(engine.getPostRollBeats() == Approx(1.0));

    // Park the transport somewhere unrelated: a punch decides where it starts.
    engine.setPlayheadBeats(11.0);
    REQUIRE(stack.executeCommand(std::make_unique<ToggleRecordingCommand>(engine), fx.project));

    // Promised: playback begins two beats before the punch. 4.0 - 2.0 = 2.0.
    REQUIRE(engine.getPlayheadBeats() == Approx(2.0));
    REQUIRE(engine.isRecording());
    REQUIRE(engine.isPlaying());
}

TEST_CASE("F34c s2: a pre-roll longer than the punch is early does not roll past beat 0",
          "[f34c][punch][sitting2]") {
    PunchFixture fx("preroll_clamp");
    fx.addRegionOfLength(16.0);
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;
    REQUIRE(syncEngineTracks(fx.project, engine));
    engine.prepareToPlay(44100.0, 512);

    stack.executeCommand(std::make_unique<SetPunchBoundsCommand>(engine, 1.0, 5.0), fx.project);
    stack.executeCommand(std::make_unique<SetPrePostRollCommand>(engine, 4.0, 1.0), fx.project);
    stack.executeCommand(std::make_unique<TogglePunchCommand>(engine, true), fx.project);

    REQUIRE(stack.executeCommand(std::make_unique<ToggleRecordingCommand>(engine), fx.project));

    // 1.0 - 4.0 is -3.0, and there is no bar minus one. The top of the song is
    // as far back as a run-up can go.
    REQUIRE(engine.getPlayheadBeats() == Approx(0.0));
}

TEST_CASE("F34c s2: a count-in and a pre-roll stack, click first",
          "[f34c][punch][sitting2]") {
    PunchFixture fx("countin_plus_preroll");
    fx.addRegionOfLength(16.0);
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;
    REQUIRE(syncEngineTracks(fx.project, engine));
    engine.prepareToPlay(44100.0, 512);

    stack.executeCommand(std::make_unique<SetPunchBoundsCommand>(engine, 8.0, 12.0), fx.project);
    stack.executeCommand(std::make_unique<SetPrePostRollCommand>(engine, 2.0, 1.0), fx.project);
    stack.executeCommand(std::make_unique<TogglePunchCommand>(engine, true), fx.project);
    REQUIRE(stack.executeCommand(std::make_unique<SetCountInBarsCommand>(engine, 2), fx.project));

    REQUIRE(stack.executeCommand(std::make_unique<ToggleRecordingCommand>(engine), fx.project));

    // Promised: two bars of click, THEN two beats of run-up, THEN the punch.
    // Punch-in 8.0, minus 2.0 of run-up, minus two bars of 4/4 (8.0 beats) = -2.0.
    REQUIRE(engine.getPlayheadBeats() == Approx(-2.0));
    REQUIRE(engine.getRecordingStartBeat() == Approx(8.0));
    REQUIRE(engine.getCountInEndBeat() == Approx(6.0));
}

TEST_CASE("F51: count-in at a later bar clicks and MIDI waits for the shared start beat",
          "[f51][recording][countin]") {
    PunchFixture fx("later_countin");
    fx.project.tracks[0].type = TrackType::Midi;
    fx.project.tracks[0].isArmed = true;

    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;
    REQUIRE(syncEngineTracks(fx.project, engine));
    engine.prepareToPlay(44100.0, 512);
    engine.setPlayheadBeats(8.0);
    REQUIRE(stack.executeCommand(std::make_unique<SetCountInBarsCommand>(engine, 1), fx.project));
    REQUIRE(stack.executeCommand(std::make_unique<ToggleRecordingCommand>(engine), fx.project));

    REQUIRE(engine.getPlayheadBeats() == Approx(4.0));
    REQUIRE(engine.getRecordingStartBeat() == Approx(8.0));
    REQUIRE(engine.getCountInEndBeat() == Approx(8.0));

    juce::AudioBuffer<float> input(1, 512);
    juce::AudioBuffer<float> output(2, 512);
    juce::MidiBuffer noMidi;
    input.clear();
    output.clear();
    engine.processBlock(input, output, noMidi);
    REQUIRE(output.getMagnitude(0, output.getNumSamples()) > 0.0f);

    // A key touched during the count-in is a rehearsal touch, not recorded data.
    engine.setPlayheadBeats(5.0);
    engine.recordIncomingMidiMessage(juce::MidiMessage::noteOn(1, 60, 0.8f));
    engine.setPlayheadBeats(5.5);
    engine.recordIncomingMidiMessage(juce::MidiMessage::noteOff(1, 60));
    output.clear();
    engine.processBlock(input, output, noMidi);

    // The first note at the promised boundary is retained at that exact beat.
    engine.setPlayheadBeats(8.0);
    engine.recordIncomingMidiMessage(juce::MidiMessage::noteOn(1, 64, 0.8f));
    engine.setPlayheadBeats(8.5);
    engine.recordIncomingMidiMessage(juce::MidiMessage::noteOff(1, 64));
    output.clear();
    engine.processBlock(input, output, noMidi);

    std::vector<RecordedMidiNote> notes;
    engine.stopMidiRecording(notes);
    REQUIRE(notes.size() == 1);
    REQUIRE(notes[0].pitch == 64);
    REQUIRE(notes[0].startBeat == Approx(8.0));
    REQUIRE(notes[0].lengthBeats == Approx(0.5));
}

TEST_CASE("F34c s2: post-roll stops the take by itself once the punch is sung",
          "[f34c][punch][sitting2]") {
    PunchFixture fx("postroll");
    fx.addRegionOfLength(16.0);
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;
    REQUIRE(syncEngineTracks(fx.project, engine));
    engine.prepareToPlay(44100.0, 512);

    stack.executeCommand(std::make_unique<SetPunchBoundsCommand>(engine, 4.0, 6.0), fx.project);
    stack.executeCommand(std::make_unique<SetPrePostRollCommand>(engine, 2.0, 2.0), fx.project);
    stack.executeCommand(std::make_unique<TogglePunchCommand>(engine, true), fx.project);
    REQUIRE(stack.executeCommand(std::make_unique<ToggleRecordingCommand>(engine), fx.project));
    REQUIRE(engine.isRecording());

    juce::AudioBuffer<float> inputBuf(1, 512);
    juce::AudioBuffer<float> outputBuf(2, 512);
    juce::MidiBuffer noMidi;
    inputBuf.clear();

    // Promised: the transport stops at punch-out plus the post-roll -- beat
    // 6.0 + 2.0 = 8.0. It starts at 2.0 (pre-roll), so it has 6 beats to cover;
    // at 120 BPM that is 3 seconds. Room for five is given so the assertion is
    // about WHETHER it stops, not about arriving on a particular block.
    int blocks = static_cast<int>(5.0 * 44100.0 / 512.0);
    for (int b = 0; b < blocks && engine.isRecording(); ++b) {
        engine.processBlock(inputBuf, outputBuf, noMidi);
        if (b % 4 == 3) juce::Thread::sleep(1);
    }

    REQUIRE_FALSE(engine.isRecording());
    REQUIRE_FALSE(engine.isPlaying());
    // The one flag the GUI's timer pops to know it must commit the take. If
    // this is false the recording stopped and was never written down.
    REQUIRE(engine.popPunchPostRollComplete());
    REQUIRE(engine.getPlayheadBeats() >= Approx(8.0).margin(0.05));

    std::vector<AudioEngine::RecordedAudioFile> recFiles;
    engine.stopAudioRecording(recFiles);
}

TEST_CASE("F34c s2: an ordinary take is not stopped by a post-roll",
          "[f34c][punch][sitting2]") {
    PunchFixture fx("postroll_negative");
    fx.addRegionOfLength(16.0);
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;
    REQUIRE(syncEngineTracks(fx.project, engine));
    engine.prepareToPlay(44100.0, 512);

    // Bounds and rolls set, punch DELIBERATELY left off: the stop belongs to
    // the punch, and a plain take runs until someone stops it. Without this
    // case the post-roll could stop every recording in the program and the
    // case above would still be green.
    stack.executeCommand(std::make_unique<SetPunchBoundsCommand>(engine, 4.0, 6.0), fx.project);
    stack.executeCommand(std::make_unique<SetPrePostRollCommand>(engine, 2.0, 2.0), fx.project);
    engine.setPlayheadBeats(2.0);
    REQUIRE(stack.executeCommand(std::make_unique<ToggleRecordingCommand>(engine), fx.project));

    juce::AudioBuffer<float> inputBuf(1, 512);
    juce::AudioBuffer<float> outputBuf(2, 512);
    juce::MidiBuffer noMidi;
    inputBuf.clear();

    int blocks = static_cast<int>(5.0 * 44100.0 / 512.0);
    for (int b = 0; b < blocks; ++b) {
        engine.processBlock(inputBuf, outputBuf, noMidi);
        if (b % 4 == 3) juce::Thread::sleep(1);
    }

    REQUIRE(engine.isRecording());
    REQUIRE_FALSE(engine.popPunchPostRollComplete());

    std::vector<AudioEngine::RecordedAudioFile> recFiles;
    engine.stopAudioRecording(recFiles);
}

TEST_CASE("F34c s2: an impossible punch is refused in a sentence",
          "[f34c][punch][sitting2]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;

    SECTION("nothing is armed") {
        PunchFixture fx("refuse_armed");
        fx.addRegionOfLength(16.0);
        fx.project.tracks[0].isArmed = false;
        fx.project.punchEnabled = true;
        fx.project.punchInBeat = 4.0;
        fx.project.punchOutBeat = 8.0;

        ToggleRecordingCommand cmd(engine);
        REQUIRE_FALSE(cmd.execute(fx.project));
        REQUIRE(cmd.getErrorMsg().find("Refusal: No track is armed for recording")
                != std::string::npos);
    }

    SECTION("the range has no length") {
        PunchFixture fx("refuse_zero");
        fx.addRegionOfLength(16.0);
        fx.project.punchEnabled = true;
        fx.project.punchInBeat = 4.0;
        fx.project.punchOutBeat = 4.0;

        ToggleRecordingCommand cmd(engine);
        REQUIRE_FALSE(cmd.execute(fx.project));
        REQUIRE(cmd.getErrorMsg().find("Refusal: Punch range has zero length")
                != std::string::npos);
    }

    SECTION("the range starts before the song does") {
        PunchFixture fx("refuse_negative");
        fx.addRegionOfLength(16.0);
        fx.project.punchEnabled = true;
        fx.project.punchInBeat = -2.0;
        fx.project.punchOutBeat = 4.0;

        ToggleRecordingCommand cmd(engine);
        REQUIRE_FALSE(cmd.execute(fx.project));
        REQUIRE(cmd.getErrorMsg().find("Refusal: Punch range is outside project bounds")
                != std::string::npos);
    }

    SECTION("the range ends past the last thing in the song") {
        PunchFixture fx("refuse_past_end");
        fx.addRegionOfLength(16.0);
        fx.project.punchEnabled = true;
        fx.project.punchInBeat = 12.0;
        fx.project.punchOutBeat = 40.0;

        ToggleRecordingCommand cmd(engine);
        REQUIRE_FALSE(cmd.execute(fx.project));
        REQUIRE(cmd.getErrorMsg().find("Refusal: Punch range is outside project bounds")
                != std::string::npos);
    }

    SECTION("the track it is aimed at is frozen") {
        PunchFixture fx("refuse_frozen");
        fx.addRegionOfLength(16.0);
        fx.project.tracks[0].isFrozen = true;
        fx.project.punchEnabled = true;
        fx.project.punchInBeat = 4.0;
        fx.project.punchOutBeat = 8.0;

        ToggleRecordingCommand cmd(engine);
        REQUIRE_FALSE(cmd.execute(fx.project));
        REQUIRE(cmd.getErrorMsg().find("Refusal: Cannot punch on frozen track")
                != std::string::npos);
    }

    SECTION("a punch that is possible is not refused") {
        // Rule 27 in spirit: a guard that has only ever been seen to say no is
        // not evidence either. This is the green fixture beside the five red.
        PunchFixture fx("refuse_none");
        fx.addRegionOfLength(16.0);
        fx.project.punchEnabled = true;
        fx.project.punchInBeat = 4.0;
        fx.project.punchOutBeat = 8.0;

        REQUIRE(punchRefusalReason(fx.project).empty());
    }

    SECTION("with punch off, an unarmed project is not a refusal") {
        // The four sentences are PUNCH sentences. A MIDI take with no armed
        // audio track is a legitimate recording and must not be blocked.
        PunchFixture fx("refuse_punch_off");
        fx.project.tracks[0].isArmed = false;
        fx.project.punchEnabled = false;

        REQUIRE(punchRefusalReason(fx.project).empty());
    }
}

TEST_CASE("F34c s2: a note struck just before punch-in is trimmed, not thrown away",
          "[f34c][punch][sitting2]") {
    PunchFixture fx("midi_trim", TrackType::Midi);
    fx.addRegionOfLength(16.0, RegionType::Midi);
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;
    REQUIRE(syncEngineTracks(fx.project, engine));

    fx.project.punchEnabled = true;
    fx.project.punchInBeat = 4.0;
    fx.project.punchOutBeat = 8.0;

    // Sung a hair early -- 0.05 of a beat, about 25 ms at 120 BPM -- and held
    // for one beat. Under the old filter this note vanished whole.
    std::vector<RecordedMidiNote> recorded;
    recorded.push_back({ "trk_punch", 62, 3.95, 1.0, 0.8f, 0, 0.0 });

    REQUIRE(stack.executeCommand(
        std::make_unique<CommitRecordingCommand>(
            recorded, std::vector<AudioEngine::RecordedAudioFile>{}, &engine),
        fx.project));

    Track* track = findTrack(fx.project, "trk_punch");
    REQUIRE(track != nullptr);

    // Promised: it starts AT the punch and keeps what was left of it.
    // It ended at 3.95 + 1.0 = 4.95; from 4.0 that is 0.95 of a beat.
    bool found = false;
    for (const auto& region : track->regions) {
        for (const auto& note : region.midiNotes) {
            if (note.pitch != 62) continue;
            REQUIRE(region.startBeat + note.startBeat == Approx(4.0));
            REQUIRE(note.lengthBeats == Approx(0.95));
            found = true;
        }
    }
    REQUIRE(found);
}

TEST_CASE("F34c s2: a note held across punch-in is cut back to the seam, not left sounding",
          "[f34c][punch][sitting2]") {
    PunchFixture fx("midi_carve", TrackType::Midi);
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;

    // The take that is already there: one long note running 2.0 -> 6.0, i.e.
    // straight through where the punch is about to land.
    Region region;
    region.id = "rgn_old";
    region.type = RegionType::Midi;
    region.name = "Old Take";
    region.startBeat = 0.0;
    region.lengthBeats = 16.0;
    MidiNote held;
    held.id = "n_held";
    held.pitch = 60;
    held.startBeat = 2.0;
    held.lengthBeats = 4.0;
    held.velocity = 0.7f;
    region.midiNotes.push_back(held);
    fx.project.tracks[0].regions.push_back(region);
    fx.project.nextNoteId = 100;

    REQUIRE(syncEngineTracks(fx.project, engine));

    fx.project.punchEnabled = true;
    fx.project.punchInBeat = 4.0;
    fx.project.punchOutBeat = 8.0;

    std::vector<RecordedMidiNote> recorded;
    recorded.push_back({ "trk_punch", 67, 5.0, 1.0, 0.9f, 0, 0.0 });

    REQUIRE(stack.executeCommand(
        std::make_unique<CommitRecordingCommand>(
            recorded, std::vector<AudioEngine::RecordedAudioFile>{}, &engine),
        fx.project));

    Track* track = findTrack(fx.project, "trk_punch");
    REQUIRE(track != nullptr);

    // Promised: the old note still starts where it started and stops where the
    // punch begins. 2.0 -> 4.0 is two beats. It is neither deleted (it was
    // sung before the punch and Sowily keeps it) nor left whole (it would sound
    // underneath the new line, which is the defect this milestone exists for).
    int oldNotesFound = 0;
    for (const auto& r : track->regions) {
        for (const auto& note : r.midiNotes) {
            if (note.pitch != 60) continue;
            ++oldNotesFound;
            REQUIRE(r.startBeat + note.startBeat == Approx(2.0));
            REQUIRE(note.lengthBeats == Approx(2.0));
        }
    }
    REQUIRE(oldNotesFound == 1);

    // And the new line is in there beside it.
    bool newNoteFound = false;
    for (const auto& r : track->regions) {
        for (const auto& note : r.midiNotes) {
            if (note.pitch == 67) newNoteFound = true;
        }
    }
    REQUIRE(newNoteFound);
}

TEST_CASE("F34c s2: undoing a punched MIDI take puts the held note back whole",
          "[f34c][punch][sitting2]") {
    PunchFixture fx("midi_carve_undo", TrackType::Midi);
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;

    Region region;
    region.id = "rgn_old";
    region.type = RegionType::Midi;
    region.name = "Old Take";
    region.startBeat = 0.0;
    region.lengthBeats = 16.0;
    MidiNote held;
    held.id = "n_held";
    held.pitch = 60;
    held.startBeat = 2.0;
    held.lengthBeats = 4.0;
    held.velocity = 0.7f;
    region.midiNotes.push_back(held);
    fx.project.tracks[0].regions.push_back(region);
    fx.project.nextNoteId = 100;

    REQUIRE(syncEngineTracks(fx.project, engine));

    fx.project.punchEnabled = true;
    fx.project.punchInBeat = 4.0;
    fx.project.punchOutBeat = 8.0;

    std::vector<RecordedMidiNote> recorded;
    recorded.push_back({ "trk_punch", 67, 5.0, 1.0, 0.9f, 0, 0.0 });

    // The command is driven DIRECTLY, not through the UndoStack, and the
    // reason is worth writing down: `UndoStack::executeCommand` takes the
    // command by `unique_ptr` and lets it die at the end of the call, keeping
    // only a JSON snapshot. A pointer held across that call dangles, and this
    // case crashed the whole binary with 0xC0000005 the first time it was
    // written that way. `Command::undo` can only be exercised by a caller that
    // still owns its command.
    CommitRecordingCommand command(
        recorded, std::vector<AudioEngine::RecordedAudioFile>{}, &engine);
    REQUIRE(command.execute(fx.project));
    REQUIRE(command.undo(fx.project));

    // Cutting a note is destructive, so the undo has to be exact: the original
    // note, its original id, its original four beats, and no leftover stub.
    Track* track = findTrack(fx.project, "trk_punch");
    REQUIRE(track != nullptr);
    REQUIRE(track->regions.size() == 1);
    REQUIRE(track->regions[0].midiNotes.size() == 1);
    const MidiNote& restored = track->regions[0].midiNotes[0];
    REQUIRE(restored.id == "n_held");
    REQUIRE(restored.startBeat == Approx(2.0));
    REQUIRE(restored.lengthBeats == Approx(4.0));
}

// ---------------------------------------------------------------------------
// F34c s2b — count-in is an ordinary optional switch.
//
// The first UI exposed length and enablement through one click cycle. That made
// turning off a one-bar count-in require three clicks which first lengthened the
// rewind. A normal click now means on/off and retains the chosen bar count.
// ---------------------------------------------------------------------------

TEST_CASE("F34c s2b: clicking Count-In directly toggles the optional count-in",
          "[f34c][punch][sitting2][countin]") {
    PunchFixture fx("countin_walk");
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;
    auto component = TestFixtures::makeMainComponent(fx.project, engine, stack);
    REQUIRE(component != nullptr);

    auto& button = component->getCountInButtonForTest();

    fx.project.countInBars = 2;
    engine.setCountInBars(2);
    const bool expectedEnabled[] = { true, false, true, false };
    for (int clickNumber = 0; clickNumber < 4; ++clickNumber) {
        component->buttonClicked(&button);

        INFO("after click " << clickNumber + 1);
        REQUIRE(fx.project.countInEnabled == expectedEnabled[clickNumber]);
        REQUIRE(fx.project.countInBars == 2);
        REQUIRE(engine.getCountInBars() == 2);
        REQUIRE(button.getProperties()["iconBadge"].toString()
                == juce::String(expectedEnabled[clickNumber] ? "2" : ""));
        REQUIRE(component->getFlashMessage().contains(
            expectedEnabled[clickNumber] ? "Count-in ON" : "Count-in OFF"));
    }
}
