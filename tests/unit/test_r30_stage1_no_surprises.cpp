/**
 * R30 stage 1 -- deliberate capture and range gestures (A30-01, A30-02).
 * =============================================================================
 * Two surprises, both at the moments a person is least ready for one:
 *
 *  A30-01  Pressing Record with nothing armed quietly ARMED the selected audio
 *          track and opened the microphone. Now nothing records until someone
 *          arms a track, and every route (button, R, menu, agent) refuses the
 *          same way before any file or folder exists.
 *
 *  A30-02  Sowily, three times: "You can't tap anywhere without that loop
 *          interfering." Any drag over a quarter beat on the ruler made a cycle
 *          bracket and switched looping on; a click toggled it; the lower half
 *          did the same for punch. Now the ruler seeks, and only seeks, unless
 *          Playback > Edit Cycle/Punch Range is ticked.
 *
 * Musical requirement the proofs are derived from (independent of production
 * arithmetic): one second of sound at 48 kHz is 48,000 samples; a take fed one
 * second must hold that many, to within the one 512-sample block in which the
 * second ends.
 * =============================================================================
 */
#include <catch2/catch_test_macros.hpp>

#include <engine/AudioEngine.h>
#include <state/CommandVocabulary.h>
#include <state/RecordReadiness.h>
#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <ui/AppMenuBarModel.h>
#include <ui/MainComponent.h>
#include <ui/RulerGesture.h>

#include "TestFixtures.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <cmath>

using namespace MusiqueBox;

namespace {

constexpr double kRate = 48000.0;
constexpr int kBlock = 512;
constexpr int kPlaybackMenu = 4;

juce::MouseEvent mouseAt(juce::Component* comp, float x, float y,
                         juce::ModifierKeys mods = {}) {
    auto source = juce::Desktop::getInstance().getMainMouseSource();
    return juce::MouseEvent(source, { x, y }, mods, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                            comp, comp, juce::Time::getCurrentTime(), { x, y },
                            juce::Time::getCurrentTime(), 1, false);
}

/** A window over a SAVED song in its own temp folder, with one audio track
    ("Vocals") that is NOT armed. Nothing is played through a real device. */
struct SavedSongWindow {
    ProjectState project;
    std::unique_ptr<AudioEngine> engine = TestFixtures::makeEngine();
    UndoStack undo{50};
    std::unique_ptr<MainComponent> ui;
    juce::File folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
                            .getChildFile("ToccoR30s1_" + juce::Uuid().toString());

    SavedSongWindow() {
        REQUIRE(folder.createDirectory());
        project.projectFilePath = folder.getChildFile("song.tocco").getFullPathName().toStdString();
        ui = TestFixtures::makeMainComponent(project, *engine, undo);
        ui->getDeviceManager().removeAudioCallback(ui.get());
        ui->setSize(1280, 720);
        engine->prepareToPlay(kRate, kBlock);
        REQUIRE(undo.executeCommand(std::make_unique<AddTrackCommand>("trk_vox", "Vocals", TrackType::Audio), project));
        syncEngineTracks(project, *engine);
    }
    ~SavedSongWindow() {
        if (engine->isRecording()) {
            engine->setRecording(false);
            std::vector<AudioEngine::RecordedAudioFile> files;
            engine->stopAudioRecording(files);
        }
        folder.deleteRecursively();
    }

    juce::File recordedDir() const { return folder.getChildFile("recorded_audio"); }
    int filesRecorded() const {
        return recordedDir().isDirectory()
            ? recordedDir().getNumberOfChildFiles(juce::File::findFiles) : 0;
    }
    const Track& vox() { return *findTrack(project, "trk_vox"); }

    /** Click the empty part of the track's lane: this makes it the SELECTED
        track, which is exactly the state in which Record used to arm it. */
    void selectTrackByClickingItsLane() {
        const float y = ui->arrangeRowsTopY() + 19.0f;
        ui->mouseDown(mouseAt(ui.get(), 900.0f, y));
        ui->mouseUp(mouseAt(ui.get(), 900.0f, y));
    }

    /** x of a beat, measured from the window itself rather than restating its
        zoom arithmetic: two probes give the pixels-per-beat line. */
    float xForBeat(double beat) const {
        const double b0 = ui->getBeatForX(400.0f), b1 = ui->getBeatForX(500.0f);
        return 400.0f + static_cast<float>((beat - b0) * (100.0 / (b1 - b0)));
    }
    float rulerTopY() const { return ui->getTopBarHeight() + 5.0f; }
    float rulerLowY() const { return ui->getTopBarHeight() + 24.0f; }

    void drag(float x0, float x1, float y, juce::ModifierKeys mods = {}) {
        ui->mouseDown(mouseAt(ui.get(), x0, y, mods));
        ui->mouseDrag(mouseAt(ui.get(), (x0 + x1) * 0.5f, y, mods));
        ui->mouseDrag(mouseAt(ui.get(), x1, y, mods));
        ui->mouseUp(mouseAt(ui.get(), x1, y, mods));
    }
};

/** Feeds `blocks` blocks of a 440 Hz tone at 0.5 into the engine as input.
    `realTime` waits one block's duration between blocks, as a sound card does.
    Without it the test outruns the disk writer's queue and the writer (rightly)
    refuses the excess -- measured 2026-09-18: 32,256 of 48,128 samples kept. */
void feedTone(AudioEngine& engine, int blocks, bool realTime = false) {
    juce::AudioBuffer<float> in(1, kBlock), out(2, kBlock);
    juce::MidiBuffer midi;
    int64_t n = 0;
    for (int b = 0; b < blocks; ++b) {
        float* p = in.getWritePointer(0);
        for (int i = 0; i < kBlock; ++i, ++n)
            p[i] = 0.5f * std::sin(2.0 * juce::MathConstants<double>::pi * 440.0 * static_cast<double>(n) / kRate);
        out.clear();
        midi.clear();
        engine.processBlock(in, out, midi);
        if (realTime) juce::Thread::sleep(static_cast<int>(1000.0 * kBlock / kRate));
    }
}

struct RangeSnapshot {
    double loopStart, loopEnd, punchIn, punchOut;
    bool loopActive, punchEnabled;
    bool operator==(const RangeSnapshot&) const = default;
};
RangeSnapshot rangesOf(const ProjectState& p) {
    return { p.loopStart, p.loopEnd, p.punchInBeat, p.punchOutBeat, p.loopActive, p.punchEnabled };
}

} // namespace

// ---------------------------------------------------------------------------
// A30-01: Record starts only on deliberately armed inputs
// ---------------------------------------------------------------------------

TEST_CASE("R30 s1: a selected but unarmed track is never recorded - button, R, menu or agent",
          "[r30][r30s1][record]") {
    SavedSongWindow w;
    w.selectTrackByClickingItsLane();
    REQUIRE_FALSE(w.vox().isArmed);

    SECTION("the Record button") {
        w.ui->buttonClicked(&w.ui->getRecordButton());
    }
    SECTION("the R key") {
        REQUIRE(w.ui->keyPressed(juce::KeyPress('r')));
    }
    SECTION("Playback > Record") {
        w.ui->invokeMenuActionForTest(kPlaybackMenu, AppMenuBarModel::kPlaybackRecord);
    }
    SECTION("the agent's toggle_record command") {
        REQUIRE_FALSE(w.undo.executeDirect(std::make_unique<ToggleRecordingCommand>(*w.engine), w.project));
        CHECK(w.undo.getLastErrorMsg().find("No track is armed") != std::string::npos);
    }

    CHECK_FALSE(w.engine->isRecording());
    CHECK_FALSE(w.vox().isArmed);             // the old code armed it right here
    CHECK(w.filesRecorded() == 0);            // no take, no probe file
    CHECK_FALSE(w.recordedDir().exists());    // refused before the folder is made
}

TEST_CASE("R30 s1: the GUI's refusal says what to do", "[r30][r30s1][record]") {
    SavedSongWindow w;
    w.ui->buttonClicked(&w.ui->getRecordButton());
    const auto flash = w.ui->getFlashMessage();
    INFO(flash);
    CHECK(flash.contains("No track is armed"));
    CHECK(flash.contains("record arm"));
    CHECK(flash.contains("then press Record"));
}

TEST_CASE("R30 s1: an unsaved, unarmed song is told about arming, not asked to save",
          "[r30][r30s1][record]") {
    SavedSongWindow w;
    w.project.projectFilePath.clear();
    w.ui->buttonClicked(&w.ui->getRecordButton());
    CHECK_FALSE(w.ui->isFileChooserOpenForTest());   // no Save dialog for a refused take
    CHECK(w.ui->getFlashMessage().contains("No track is armed"));
}

TEST_CASE("R30 s1: an explicitly armed track keeps exactly one second of sound",
          "[r30][r30s1][record]") {
    SavedSongWindow w;
    REQUIRE(w.undo.executeCommand(std::make_unique<ArmTrackCommand>("trk_vox", true), w.project));
    syncEngineTracks(w.project, *w.engine);

    REQUIRE(w.undo.executeDirect(std::make_unique<ToggleRecordingCommand>(*w.engine), w.project));
    REQUIRE(w.engine->isRecording());

    // One second of tone, delivered as whole blocks: the second ends inside block 94.
    const int blocks = static_cast<int>(std::ceil(kRate / kBlock));
    w.engine->resetDropoutCount();
    feedTone(*w.engine, blocks, true);
    REQUIRE(w.engine->getDropoutCount() == 0);   // the writer accepted every block
    const int64_t captured = w.engine->getCapturedSamplesThisTake();
    INFO("captured " << captured << " samples");
    CHECK(captured >= static_cast<int64_t>(kRate));
    CHECK(captured < static_cast<int64_t>(kRate) + kBlock);

    // The indicator reads the same count, and names what it is recording.
    const auto line = w.ui->recordingIndicatorText();
    INFO(line);
    CHECK(line.contains("REC 0:01"));
    CHECK(line.contains("Vocals (default input)"));

    // Decoded evidence, not the counter: the file on disk holds the same frames.
    w.engine->setRecording(false);
    std::vector<AudioEngine::RecordedAudioFile> files;
    w.engine->stopAudioRecording(files);
    REQUIRE(files.size() == 1);
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(
        formats.createReaderFor(juce::File(juce::String(files[0].filePath))));
    REQUIRE(reader != nullptr);
    CHECK(reader->sampleRate == kRate);
    CHECK(reader->lengthInSamples == captured);
}

TEST_CASE("R30 s1: during the count-in the clock waits instead of running over nothing",
          "[r30][r30s1][record]") {
    SavedSongWindow w;
    REQUIRE(w.undo.executeCommand(std::make_unique<ArmTrackCommand>("trk_vox", true), w.project));
    syncEngineTracks(w.project, *w.engine);
    w.project.countInEnabled = true;
    w.project.countInBars = 1;
    w.engine->syncProjectGlobalState(w.project);
    w.engine->setPlayheadBeats(8.0);    // record from bar 3: one bar of click first

    REQUIRE(w.undo.executeDirect(std::make_unique<ToggleRecordingCommand>(*w.engine), w.project));
    feedTone(*w.engine, 40);            // ~0.43 s, well inside a 2 s count-in at 120 BPM
    CHECK(w.engine->getCapturedSamplesThisTake() == 0);
    CHECK(w.ui->recordingIndicatorText().contains("waiting for the recording point"));

    feedTone(*w.engine, 200);           // past the count-in: sound is being kept now
    CHECK(w.engine->getCapturedSamplesThisTake() > 0);
    CHECK(w.ui->recordingIndicatorText().contains("REC 0:"));
}

TEST_CASE("R30 s1: Stop twice, and a refused start, leave nothing half-open",
          "[r30][r30s1][record]") {
    SavedSongWindow w;
    REQUIRE(w.undo.executeCommand(std::make_unique<ArmTrackCommand>("trk_vox", true), w.project));
    syncEngineTracks(w.project, *w.engine);
    w.ui->buttonClicked(&w.ui->getRecordButton());
    REQUIRE(w.engine->isRecording());
    feedTone(*w.engine, 20);
    w.ui->buttonClicked(&w.ui->getStopButton());
    w.ui->buttonClicked(&w.ui->getStopButton());
    CHECK_FALSE(w.engine->isRecording());
    // Exactly one take, committed once: one region on the track.
    CHECK(w.vox().regions.size() == 1);
    CHECK(w.ui->recordingIndicatorText().isEmpty());
}

TEST_CASE("R30 s1: keys typed into a text box are never shortcuts", "[r30][r30s1][record]") {
    SavedSongWindow w;
    juce::TextEditor box;
    CHECK(MainComponent::keystrokesBelongToText(&box, w.ui.get()));
    CHECK_FALSE(MainComponent::keystrokesBelongToText(nullptr, w.ui.get()));
    CHECK_FALSE(MainComponent::keystrokesBelongToText(w.ui.get(), w.ui.get()));
    juce::TextButton notText;
    CHECK_FALSE(MainComponent::keystrokesBelongToText(&notText, w.ui.get()));
}

TEST_CASE("R30 s1: a Bus track carrying an armed flag is not something to record into",
          "[r30][r30s1][record]") {
    ProjectState p;
    Track bus; bus.id = "bus"; bus.name = "FX Bus"; bus.type = TrackType::Bus; bus.isArmed = true;
    p.tracks.push_back(bus);
    CHECK_FALSE(recordRefusalReason(p).empty());
    Track keys; keys.id = "keys"; keys.name = "Keys"; keys.type = TrackType::Midi; keys.isArmed = true;
    p.tracks.push_back(keys);
    CHECK(recordRefusalReason(p).empty());
    CHECK(describeRecordTargets(armedRecordTargets(p)) == "Keys (MIDI)");
}

// ---------------------------------------------------------------------------
// A30-02: the ruler seeks unless a range is being edited on purpose
// ---------------------------------------------------------------------------

TEST_CASE("R30 s1: with editing off, every ruler press only seeks", "[r30][r30s1][ruler]") {
    CHECK(classifyRulerPress(RangeEditMode::None, 100.0f, { true, 90.0f, 200.0f }, 6.0f) == RulerPress::Seek);
    CHECK(classifyRulerPress(RangeEditMode::None, 90.0f, { true, 90.0f, 200.0f }, 6.0f) == RulerPress::Seek);
    CHECK(classifyRulerPress(RangeEditMode::None, 500.0f, { false, 0.0f, 0.0f }, 6.0f) == RulerPress::Seek);
    CHECK(classifyRulerPress(RangeEditMode::Cycle, 92.0f, { true, 90.0f, 200.0f }, 6.0f) == RulerPress::DragStart);
    CHECK(classifyRulerPress(RangeEditMode::Cycle, 199.0f, { true, 90.0f, 200.0f }, 6.0f) == RulerPress::DragEnd);
    CHECK(classifyRulerPress(RangeEditMode::Cycle, 150.0f, { true, 90.0f, 200.0f }, 6.0f) == RulerPress::MoveRange);
    CHECK(classifyRulerPress(RangeEditMode::Punch, 400.0f, { true, 90.0f, 200.0f }, 6.0f) == RulerPress::CreateRange);
    CHECK(classifyRulerPress(RangeEditMode::Cycle, 400.0f, { false, 0.0f, 0.0f }, 6.0f) == RulerPress::CreateRange);
}

TEST_CASE("R30 s1: twenty drifting taps on the ruler never make, move or switch on a range",
          "[r30][r30s1][ruler]") {
    SavedSongWindow w;
    SECTION("a fresh song") {}
    SECTION("a loaded song that already has cycle and punch ranges") {
        w.project.loopStart = 8.0;  w.project.loopEnd = 16.0; w.project.loopActive = true;
        w.project.punchInBeat = 4.0; w.project.punchOutBeat = 6.0; w.project.punchEnabled = false;
        w.engine->syncProjectGlobalState(w.project);
    }
    const auto before = rangesOf(w.project);
    const auto undoDepth = w.undo.getUndoSize();   // seeks are not edits; only edits add Undo steps

    // Motor drift: 3 to 60 pixels (up to several beats), both halves of the
    // strip, with and without Shift/Alt -- all of which used to pick a range.
    const juce::ModifierKeys mods[] = { {}, juce::ModifierKeys::shiftModifier, juce::ModifierKeys::altModifier };
    for (int i = 0; i < 20; ++i) {
        const float x0 = w.xForBeat(1.0 + i);
        const float drift = 3.0f + static_cast<float>((i * 7) % 58);
        const float y = (i % 2 == 0) ? w.rulerTopY() : w.rulerLowY();
        w.drag(x0, x0 + drift, y, mods[i % 3]);
        INFO("gesture " << i);
        REQUIRE(rangesOf(w.project) == before);
    }
    CHECK(w.undo.getUndoSize() == undoDepth);                // nothing entered Undo
    CHECK(w.engine->isCycleEnabled() == before.loopActive);  // the engine agrees
    CHECK(w.ui->getRangeEditMode() == RangeEditMode::None);
    CHECK(w.engine->getPlayheadBeats() > 0.0);               // the taps DID seek
}

TEST_CASE("R30 s1: Edit Cycle Range - drag sets it, it does not start looping, one Undo reverses it",
          "[r30][r30s1][ruler]") {
    SavedSongWindow w;
    w.project.loopStart = 0.0; w.project.loopEnd = 4.0; w.project.loopActive = false;
    w.ui->invokeMenuActionForTest(kPlaybackMenu, AppMenuBarModel::kPlaybackEditCycleRange);
    REQUIRE(w.ui->getRangeEditMode() == RangeEditMode::Cycle);

    w.drag(w.xForBeat(8.0), w.xForBeat(16.0), w.rulerLowY());   // either half of the strip
    CHECK(w.project.loopStart == 8.0);
    CHECK(w.project.loopEnd == 16.0);
    CHECK_FALSE(w.project.loopActive);           // editing is not playing
    CHECK_FALSE(w.engine->isCycleEnabled());

    REQUIRE(w.undo.undo(w.project));
    CHECK(w.project.loopStart == 0.0);
    CHECK(w.project.loopEnd == 4.0);

    // A click with no drag inside the range is a seek, not a toggle.
    const float mid = w.xForBeat(2.0);
    w.drag(mid, mid, w.rulerTopY());
    CHECK_FALSE(w.project.loopActive);
    CHECK(w.project.loopStart == 0.0);
}

TEST_CASE("R30 s1: Escape mid-drag puts the range back; Escape again leaves editing",
          "[r30][r30s1][ruler]") {
    SavedSongWindow w;
    w.project.loopStart = 0.0; w.project.loopEnd = 4.0;
    w.ui->setRangeEditMode(RangeEditMode::Cycle);
    const auto versionBefore = w.undo.getUndoSize();

    const float x0 = w.xForBeat(8.0), x1 = w.xForBeat(20.0);
    w.ui->mouseDown(mouseAt(w.ui.get(), x0, w.rulerTopY()));
    w.ui->mouseDrag(mouseAt(w.ui.get(), x1, w.rulerTopY()));
    REQUIRE(w.project.loopEnd == 20.0);          // the preview moved under the hand
    REQUIRE(w.ui->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)));
    CHECK(w.project.loopStart == 0.0);
    CHECK(w.project.loopEnd == 4.0);
    w.ui->mouseUp(mouseAt(w.ui.get(), x1, w.rulerTopY()));
    CHECK(w.project.loopEnd == 4.0);             // release after Escape commits nothing
    CHECK(w.undo.getUndoSize() == versionBefore);
    CHECK(w.ui->getRangeEditMode() == RangeEditMode::Cycle);

    REQUIRE(w.ui->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)));
    CHECK(w.ui->getRangeEditMode() == RangeEditMode::None);
}

TEST_CASE("R30 s1: Edit Punch Range sets the punch window without switching punch on",
          "[r30][r30s1][ruler]") {
    SavedSongWindow w;
    w.ui->invokeMenuActionForTest(kPlaybackMenu, AppMenuBarModel::kPlaybackEditPunchRange);
    REQUIRE(w.ui->getRangeEditMode() == RangeEditMode::Punch);
    const double loopStart = w.project.loopStart, loopEnd = w.project.loopEnd;
    w.drag(w.xForBeat(12.0), w.xForBeat(14.0), w.rulerTopY());   // top half: still punch
    CHECK(w.project.punchInBeat == 12.0);
    CHECK(w.project.punchOutBeat == 14.0);
    CHECK_FALSE(w.project.punchEnabled);
    CHECK(w.project.loopStart == loopStart);   // the cycle was not touched
    CHECK(w.project.loopEnd == loopEnd);
}

TEST_CASE("R30 s1: the editing mode is never saved into a song", "[r30][r30s1][ruler]") {
    SavedSongWindow w;
    w.ui->setRangeEditMode(RangeEditMode::Cycle);
    w.undo.setHasUnsavedChanges(false);   // nothing to save, so New goes straight through
    w.ui->invokeMenuActionForTest(0, AppMenuBarModel::kFileNew);
    REQUIRE(w.project.tracks.empty());    // New really ran
    CHECK(w.ui->getRangeEditMode() == RangeEditMode::None);
}

TEST_CASE("R30 s1: Clear Cycle removes the bracket, C then explains, Undo brings it back",
          "[r30][r30s1][cycle]") {
    SavedSongWindow w;
    w.project.loopStart = 4.0; w.project.loopEnd = 12.0; w.project.loopActive = true;
    w.engine->syncProjectGlobalState(w.project);

    w.ui->invokeMenuActionForTest(kPlaybackMenu, AppMenuBarModel::kPlaybackClearCycle);
    CHECK(w.project.loopEnd <= w.project.loopStart);   // no bracket to draw
    CHECK_FALSE(w.project.loopActive);
    CHECK_FALSE(w.engine->isCycleEnabled());

    REQUIRE(w.ui->keyPressed(juce::KeyPress('c')));
    CHECK_FALSE(w.project.loopActive);
    CHECK(w.ui->getFlashMessage().contains("no cycle range"));

    REQUIRE(w.undo.undo(w.project));
    CHECK(w.project.loopStart == 4.0);
    CHECK(w.project.loopEnd == 12.0);
    CHECK(w.project.loopActive);
}

TEST_CASE("R30 s1: turning cycle off keeps its range for later", "[r30][r30s1][cycle]") {
    ProjectState p;
    p.loopStart = 4.0; p.loopEnd = 12.0; p.loopActive = true;
    UndoStack undo(10);
    REQUIRE(undo.executeCommand(std::make_unique<SetCycleEnabledCommand>(false), p));
    CHECK(p.loopStart == 4.0);
    CHECK(p.loopEnd == 12.0);
    REQUIRE(undo.executeCommand(std::make_unique<SetCycleEnabledCommand>(true), p));
    CHECK(p.loopActive);
}

TEST_CASE("R30 s1: every new Playback item reaches its action", "[r30][r30s1][menu]") {
    SavedSongWindow w;
    for (int id : { AppMenuBarModel::kPlaybackToggleCycle, AppMenuBarModel::kPlaybackEditCycleRange,
                    AppMenuBarModel::kPlaybackClearCycle, AppMenuBarModel::kPlaybackEditPunchRange }) {
        INFO("menu id " << id);
        CHECK(w.ui->menuActionIsWiredForTest(id));
    }
}
