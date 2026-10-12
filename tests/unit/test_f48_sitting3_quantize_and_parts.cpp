/* ---------------------------------------------------------------------------
   F48 stage 3 -- slowing one part leaves the rest alone; quantize toward a grid.

   WHAT THIS FILE PROVES (part A, Sowily's ruling of 2026-09-13).
   *"If you just adjust one part of the song specifically, then that is your
   intent: that one section ... If that makes the song 3 minutes 10 seconds,
   that's fine."* So:
   1. Slowing the part between beats 1 and 2 to half speed makes that part last
      two beats, and every later click sounds exactly one beat later than it
      did -- the region grows from 4 beats to 5. Rendered and measured.
   2. The option he did not exclude ("I'm not excluding somebody would"): with
      the region's end pinned, the same edit keeps the region at 4 beats and the
      last part is squeezed to fit. Rendered and measured.
   3. A dragged anchor leaves the anchor after it alone; only when the next one
      is the region's unpinned end does the end move with it.
   4. Reset gives the region back the length its recording lasts; undo gives
      back the edited length. Every refusal is by name and changes nothing.
   5. The editor's gestures: drag across the waveform to select a part, press
      Slower -- one undo step; drag the region's end handle -- one command.

   PART B (spec §3.1, §3.2, §3.4). The spec's own independent proof: onsets at
   beats 0/1.1/2/3, target 0/1/2/3, strength 50% give 0/1.05/2/3 -- in 4/4 and
   across a 120 -> 90 BPM change, heard at seconds worked out by hand. 0% moves
   nothing, 100% lands on the grid. A held 440 Hz tone stays within 10 cents at
   0.5x-2x. Original / Edited / Proposed are heard at the same place; Accept is
   one undo step; Reset and Accept set earlier edits aside and Restore brings
   them back. Refusals by name.

   PART C (spec §3.3). A groove taken from a MIDI drummer who plays off-beats a
   tenth of a beat late pushes a take's off-beats the same tenth, leaves its
   on-beats, and never changes the drummer.

   Every expected number is worked out from the fixture's sentence -- clicks on
   beats 0, 1, 2, 3 of a 120 BPM take, half a second per beat -- never by
   calling the production converter (Rule 25).

   COST (Rule 28). No AudioEngine on the stack except TestFixtures::makeEngine
   in the editor cases. Writes 2-second mono WAVs to the temp folder and deletes
   them; about fifteen offline renders of at most 2.5 s, and two transient
   detections of 2 s on the shared JobQueue. Measured addition: see
   docs/superpowers/specs/notes/2026-09-13-f48-stage3-notes.md.
   --------------------------------------------------------------------------- */

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <engine/AudioEngine.h>
#include <shadow/ShadowState.h>
#include <state/TimingCommands.h>
#include <ui/TimingEditorComponent.h>
#include <ui/MetalLookAndFeel.h>
#include "TestFixtures.h"
#include "TestAudioMeasurements.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

using namespace MusiqueBox;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::WithinAbs;

namespace {

constexpr double kSR = 48000.0;
constexpr double kBpm = 120.0;
constexpr double kTakeSeconds = 2.0;                        // four beats at 120 BPM
const std::vector<double> kOnBeats = {0.00, 0.50, 1.00, 1.50}; // beats 0, 1, 2, 3
constexpr double kOnsetTolerance = 0.005;                   // the spec's +-5 ms

/** 30 ms decaying 1 kHz clicks, silence between (the stage-1 fixture's shape). */
juce::AudioBuffer<float> makeClickTake(const std::vector<double>& clicks) {
    juce::AudioBuffer<float> buf(1, static_cast<int>(kTakeSeconds * kSR));
    buf.clear();
    for (double at : clicks) {
        const int start = static_cast<int>(std::llround(at * kSR));
        for (int i = 0; i < static_cast<int>(0.030 * kSR) && start + i < buf.getNumSamples(); ++i) {
            const double t = i / kSR;
            buf.setSample(0, start + i, static_cast<float>(0.8 * std::exp(-t * 120.0)
                                                            * std::sin(2.0 * juce::MathConstants<double>::pi * 1000.0 * t)));
        }
    }
    return buf;
}

bool writeWav(const juce::File& file, const juce::AudioBuffer<float>& buf) {
    file.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::FileOutputStream> out(file.createOutputStream());
    if (out == nullptr) return false;
    std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(out.release(), kSR, 1, 24, {}, 0));
    return writer != nullptr && writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
}

/** Where each click STARTS: the first sample above a third of the render's peak after
    at least 0.2 s below it (the stage-1 measure; clicks here are 0.25 s apart or more). */
std::vector<double> clickOnsets(const juce::AudioBuffer<float>& buf) {
    std::vector<double> onsets;
    const float peak = buf.getMagnitude(0, 0, buf.getNumSamples());
    if (peak <= 1.0e-6f) return onsets;
    const int quietNeeded = static_cast<int>(0.2 * kSR);
    int quiet = quietNeeded;
    for (int i = 0; i < buf.getNumSamples(); ++i) {
        if (std::abs(buf.getSample(0, i)) > peak / 3.0f) {
            if (quiet >= quietNeeded) onsets.push_back(i / kSR);
            quiet = 0;
        } else {
            ++quiet;
        }
    }
    return onsets;
}

juce::File caseFolder(const juce::String& name) {
    auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("ToccoTest_F48s3").getChildFile(name);
    dir.createDirectory();
    return dir;
}

/** One track, one 4-beat region over the take, as it exists once OPENED (with "Take 1"). */
ProjectState openedProjectOverTake(const juce::File& wav) {
    ProjectState fresh;
    fresh.bpm = kBpm;
    Track track;
    track.id = "trk_1";
    track.name = "Suno song";
    track.type = TrackType::Audio;
    Region region;
    region.id = "rgn_1";
    region.type = RegionType::Audio;
    region.name = "Take";
    region.lengthBeats = 4.0;
    region.loopOriginalBpm = kBpm;
    region.fileReference = wav.getFullPathName().toStdString();
    track.regions.push_back(region);
    fresh.tracks.push_back(track);
    ProjectState opened;
    REQUIRE(deserializeProject(serializeProject(fresh, 0.0, false), opened));
    opened.projectFilePath = wav.getParentDirectory().getChildFile("f48s3.tocco").getFullPathName().toStdString();
    return opened;
}

Region& theRegion(ProjectState& p) { return p.tracks[0].regions[0]; }
const TimingMap& theMap(ProjectState& p) { return theRegion(p).takes.at(0).timingMap; }

juce::AudioBuffer<float> renderBeats(ProjectState& project, double beats) {
    RenderRangeToBufferCommand cmd(0.0, beats, static_cast<int>(kSR), "trk_1");
    REQUIRE(cmd.execute(project));
    return cmd.getBuffer();
}

void checkOnsets(const std::vector<double>& got, const std::vector<double>& expected) {
    REQUIRE(got.size() == expected.size());
    for (size_t i = 0; i < expected.size(); ++i) {
        INFO("click " << i << ": expected at " << expected[i] << " s");
        CHECK_THAT(got[i], WithinAbs(expected[i], kOnsetTolerance));
    }
}

/** The spec's quantize fixture: onsets at beats 0, 1.1, 2 and 3 of a 120 BPM take. */
const std::vector<double> kLateSecond = {0.00, 0.55, 1.00, 1.50};

/** Anchor the fixture's three later onsets where they sound -- the "hand-annotated onsets". */
void annotateOnsets(ProjectState& project, UndoStack& stack, const std::vector<double>& seconds) {
    std::string added;
    REQUIRE(stack.executeCommand(std::make_unique<AddTimingAnchorsInPlaceCommand>("rgn_1", "", seconds), project, &added));
    REQUIRE(added == std::to_string(seconds.size()));
}

double proposedOffset(ProjectState& p, size_t i) { return theRegion(p).takes.at(0).proposedTimingMap.anchors.at(i).targetOffsetBeats; }

/** A held tone with one loud click at `markerSeconds` -- the click shows WHERE the edit put
    that moment, because a pitch-preserving check alone would pass on an edit that never played. */
juce::AudioBuffer<float> makeSineTakeWithMarker(double hz, double markerSeconds) {
    juce::AudioBuffer<float> buf = makeClickTake({markerSeconds});
    // The click peaks near 0.8 and the tone at 0.2: the onset measure's threshold (a third of
    // the peak) sits well above the tone and well below the click.
    for (int i = 0; i < buf.getNumSamples(); ++i)
        buf.addSample(0, i, static_cast<float>(0.2 * std::sin(2.0 * juce::MathConstants<double>::pi * hz * i / kSR)));
    return buf;
}

template <typename Done>
void pumpEditorUntil(TimingEditorComponent& editor, Done done, const char* what) {
    const double deadline = juce::Time::getMillisecondCounterHiRes() + 30000.0; // Rule 23: never resets
    while (juce::Time::getMillisecondCounterHiRes() < deadline) {
        editor.collectFinishedJobs();
        if (done()) return;
        juce::Thread::sleep(5);
    }
    FAIL("The Timing editor did not finish " << what << " within 30 s; its status: " << editor.statusText());
}

juce::MouseEvent mouseAt(TimingEditorComponent& editor, juce::Point<float> at, juce::Point<float> downAt) {
    const auto source = juce::Desktop::getInstance().getMainMouseSource();
    const auto now = juce::Time::getCurrentTime();
    return {source, at, juce::ModifierKeys::leftButtonModifier, 1.0f, 0, 0, 0, 0, &editor, &editor, now, downAt, now, 1, at != downAt};
}

} // namespace

TEST_CASE("F48 s3: slowing ONE part to half speed makes it last twice as long and moves the rest later, unsqueezed", "[f48][sitting3]") {
    const auto wav = caseFolder("suno").getChildFile("take.wav");
    REQUIRE(writeWav(wav, makeClickTake(kOnBeats)));
    ProjectState project = openedProjectOverTake(wav);
    UndoStack stack;

    // The control: unedited, the clicks read back on beats 0-3 (0.5 s per beat).
    checkOnsets(clickOnsets(renderBeats(project, 4.0)), kOnBeats);

    // The part from beat 1 to beat 2 -- the click at 0.50 s up to the click at 1.00 s -- at half speed.
    REQUIRE(stack.executeCommand(std::make_unique<SetTimingPartSpeedCommand>("rgn_1", "", 1.0, 2.0, 0.5), project));
    // That part now lasts 2 beats, so the click that ended it sounds on beat 3 (1.5 s) and the last
    // click, which kept its speed, one beat after it: beat 4 (2.0 s). The song is one beat longer.
    CHECK_THAT(theRegion(project).lengthBeats, WithinAbs(5.0, 1e-9));
    checkOnsets(clickOnsets(renderBeats(project, 5.0)), {0.00, 0.50, 1.50, 2.00});

    // Undo gives back the 4-beat region; reset (after redo) gives back the recording's own length.
    REQUIRE(stack.undo(project));
    CHECK_THAT(theRegion(project).lengthBeats, WithinAbs(4.0, 1e-9));
    REQUIRE(stack.redo(project));
    REQUIRE(stack.executeCommand(std::make_unique<ResetTimingCommand>("rgn_1", ""), project));
    CHECK_FALSE(theMap(project).isActive());
    CHECK_THAT(theRegion(project).lengthBeats, WithinAbs(4.0, 1e-9)); // 2 s of recording at 120 BPM
    wav.deleteFile();
}

TEST_CASE("F48 s3: with the region's end PINNED, the same edit keeps the length and squeezes the rest to fit", "[f48][sitting3]") {
    const auto wav = caseFolder("fit").getChildFile("take.wav");
    REQUIRE(writeWav(wav, makeClickTake(kOnBeats)));
    ProjectState project = openedProjectOverTake(wav);
    UndoStack stack;
    // Anchor the click at 1.00 s where it already sounds (beat 2): changes no sound, makes the map.
    REQUIRE(stack.executeCommand(std::make_unique<AddTimingAnchorCommand>("rgn_1", "", 1.00, 2.0), project));
    CHECK_THAT(theRegion(project).lengthBeats, WithinAbs(4.0, 1e-9));
    REQUIRE(stack.executeCommand(std::make_unique<SetTimingAnchorPinnedCommand>("rgn_1", "", theMap(project).anchors.back().id, true), project));

    REQUIRE(stack.executeCommand(std::make_unique<SetTimingPartSpeedCommand>("rgn_1", "", 1.0, 2.0, 0.5), project));
    CHECK_THAT(theRegion(project).lengthBeats, WithinAbs(4.0, 1e-9));
    // The part still lasts 2 beats (click at 1.00 s on beat 3), but the region still ends on beat 4,
    // so the last second of recording is squeezed into one beat: the 1.50 s click lands halfway, beat 3.5.
    checkOnsets(clickOnsets(renderBeats(project, 4.0)), {0.00, 0.50, 1.50, 1.75});
    wav.deleteFile();
}

TEST_CASE("F48 s3: a moved anchor leaves the next anchor alone; only an unpinned region end moves with it", "[f48][sitting3]") {
    const auto wav = caseFolder("move").getChildFile("take.wav");
    REQUIRE(writeWav(wav, makeClickTake(kOnBeats)));
    ProjectState project = openedProjectOverTake(wav);
    UndoStack stack;

    // The last click, dragged half a beat later: nothing after it but the end, so the end follows.
    std::string last;
    REQUIRE(stack.executeCommand(std::make_unique<AddTimingAnchorCommand>("rgn_1", "", 1.50, 3.0), project, &last));
    REQUIRE(stack.executeCommand(std::make_unique<MoveTimingAnchorCommand>("rgn_1", "", last, 3.5), project));
    CHECK_THAT(theRegion(project).lengthBeats, WithinAbs(4.5, 1e-9));
    CHECK_THAT(theMap(project).anchors.back().targetOffsetBeats, WithinAbs(4.5, 1e-9));

    // A click with an anchor after it: moving it re-spreads only up to that anchor.
    std::string middle;
    REQUIRE(stack.executeCommand(std::make_unique<AddTimingAnchorCommand>("rgn_1", "", 1.00, 2.0), project, &middle));
    REQUIRE(stack.executeCommand(std::make_unique<MoveTimingAnchorCommand>("rgn_1", "", middle, 2.25), project));
    CHECK_THAT(theMap(project).anchors[2].targetOffsetBeats, WithinAbs(3.5, 1e-9)); // the 1.50 s anchor stayed
    CHECK_THAT(theRegion(project).lengthBeats, WithinAbs(4.5, 1e-9));

    // The end itself can be dragged: the last part stretches, the region is as long as the end says.
    REQUIRE(stack.executeCommand(std::make_unique<MoveTimingAnchorCommand>("rgn_1", "", theMap(project).anchors.back().id, 4.0), project));
    CHECK_THAT(theRegion(project).lengthBeats, WithinAbs(4.0, 1e-9));

    // Saved and reopened, the region keeps the edited length and its edits still hold.
    ProjectState reopened;
    REQUIRE(deserializeProject(serializeProject(project, 0.0, false), reopened));
    const Region& r = reopened.tracks[0].regions[0];
    CHECK_THAT(r.lengthBeats, WithinAbs(4.0, 1e-9));
    CHECK(validateTimingMap(r.takes[0].timingMap, timingFrameForTake(r, r.takes[0], reopened), reopened.tempoMap, reopened.bpm).ok);
    wav.deleteFile();
}

TEST_CASE("F48 s3: every impossible part edit is refused by name and changes nothing", "[f48][sitting3]") {
    const auto wav = caseFolder("refusals").getChildFile("take.wav");
    REQUIRE(writeWav(wav, makeClickTake(kOnBeats)));
    ProjectState project = openedProjectOverTake(wav);
    UndoStack stack;
    std::string pinnedId;
    REQUIRE(stack.executeCommand(std::make_unique<AddTimingAnchorCommand>("rgn_1", "", 1.00, 2.0, true), project, &pinnedId));
    const std::string settled = serializeProject(project, 0.0, false);

    auto refusedWith = [&](std::unique_ptr<Command> cmd, const std::string& phrase) {
        INFO("expected refusal containing: " << phrase);
        CHECK_FALSE(stack.executeCommand(std::move(cmd), project));
        CHECK_THAT(stack.getLastErrorMsg(), ContainsSubstring(phrase));
        CHECK(serializeProject(project, 0.0, false) == settled);
    };
    const std::string start = theMap(project).anchors.front().id;
    refusedWith(std::make_unique<MoveTimingAnchorCommand>("rgn_1", "", start, 0.5), "region's start");
    refusedWith(std::make_unique<SetTimingAnchorPinnedCommand>("rgn_1", "", start, false), "always pinned");
    refusedWith(std::make_unique<SetTimingPartSpeedCommand>("rgn_1", "", 1.0, 3.0, 0.9), "is pinned");
    refusedWith(std::make_unique<SetTimingPartSpeedCommand>("rgn_1", "", 0.0, 1.0, 3.0), "0.5x to 2x at a time");
    refusedWith(std::make_unique<SetTimingPartSpeedCommand>("rgn_1", "", 3.0, 6.0, 0.9), "not inside this region");
    // Two slowings of 0.6x compound past half the recording's speed: refused by the map's own rule.
    REQUIRE(stack.executeCommand(std::make_unique<SetTimingPartSpeedCommand>("rgn_1", "", 2.0, 3.0, 0.6), project));
    const std::string once = serializeProject(project, 0.0, false);
    CHECK_FALSE(stack.executeCommand(std::make_unique<SetTimingPartSpeedCommand>("rgn_1", "", 2.0, 2.0 + 1.0 / 0.6, 0.6), project));
    CHECK_THAT(stack.getLastErrorMsg(), ContainsSubstring("the supported range is 0.5x to 2x"));
    CHECK(serializeProject(project, 0.0, false) == once);

    // A second take with its own edits is anchored to the current length: a length change is refused.
    ProjectState twoTakes = openedProjectOverTake(wav);
    Take second = theRegion(twoTakes).takes.at(0);
    second.takeId = "rgn_1_take_2";
    second.label = "Take 2";
    theRegion(twoTakes).takes.push_back(second);
    UndoStack stack2;
    REQUIRE(stack2.executeCommand(std::make_unique<AddTimingAnchorCommand>("rgn_1", "rgn_1_take_2", 1.00, 2.0), twoTakes));
    CHECK_FALSE(stack2.executeCommand(std::make_unique<SetTimingPartSpeedCommand>("rgn_1", "", 1.0, 2.0, 0.5), twoTakes));
    CHECK_THAT(stack2.getLastErrorMsg(), ContainsSubstring("Reset that take's timing first"));
    CHECK_THAT(theRegion(twoTakes).lengthBeats, WithinAbs(4.0, 1e-9));
    wav.deleteFile();
}

TEST_CASE("F48 s3: in the editor, drag across a part and press Slower -- one undo step; the end handle drags", "[f48][sitting3]") {
    juce::ScopedJuceInitialiser_GUI gui;
    const auto wav = caseFolder("editor").getChildFile("take.wav");
    REQUIRE(writeWav(wav, makeClickTake(kOnBeats)));
    ProjectState project = openedProjectOverTake(wav);
    UndoStack stack;
    auto engineOwner = TestFixtures::makeEngine();
    TimingEditorComponent editor(project, *engineOwner, stack, nullptr);
    editor.setBounds(0, 0, 1000, 600);
    editor.setRegion("rgn_1");
    CHECK(editor.slowerButton().isVisible());
    CHECK_FALSE(editor.slowerButton().isEnabled()); // nothing selected yet, so nothing to slow

    // Drag across the body of the waveform from beat 1 to beat 2. Selecting changes nothing.
    const float y = static_cast<float>(editor.waveformBounds().getCentreY() + 40);
    const juce::Point<float> from{editor.xForOffset(1.0), y}, to{editor.xForOffset(2.0), y};
    const auto version = stack.getVersion();
    editor.mouseDown(mouseAt(editor, from, from));
    editor.mouseDrag(mouseAt(editor, to, from));
    editor.mouseUp(mouseAt(editor, to, from));
    REQUIRE(editor.hasSelectedPart());
    CHECK_THAT(editor.selectedPart().first, WithinAbs(1.0, 0.02));
    CHECK_THAT(editor.selectedPart().second, WithinAbs(2.0, 0.02));
    CHECK(stack.getVersion() == version);
    CHECK_THAT(editor.readoutText().toStdString(), ContainsSubstring("Selected part") && ContainsSubstring("100%"));
    CHECK(editor.slowerButton().isEnabled());

    // Slower: the part plays 5% slower, so it lasts 1/0.95 of a beat and the region grows by the difference.
    const double part = editor.selectedPart().second - editor.selectedPart().first;
    editor.slowerButton().onClick();
    CHECK(stack.getVersion() == version + 1);
    CHECK_THAT(theRegion(project).lengthBeats, WithinAbs(4.0 + part / 0.95 - part, 1e-6));
    CHECK_THAT(editor.selectedPart().second - editor.selectedPart().first, WithinAbs(part / 0.95, 1e-6));
    CHECK_THAT(editor.readoutText().toStdString(), ContainsSubstring("95%"));
    // "+" is Faster, from the keyboard.
    CHECK(editor.keyPressed(juce::KeyPress('+', {}, '+')));
    CHECK(stack.getVersion() == version + 2);

    // The region's end handle drags, as one command on release.
    REQUIRE(stack.undo(project));
    REQUIRE(stack.undo(project));
    REQUIRE(stack.executeCommand(std::make_unique<AddTimingAnchorCommand>("rgn_1", "", 1.00, 2.0), project));
    editor.refreshFromProject();
    const float top = static_cast<float>(editor.waveformBounds().getY() + 8);
    const juce::Point<float> endHandle{editor.xForOffset(4.0) - 1.0f, top}, earlier{editor.xForOffset(3.5), top};
    const auto beforeDrag = stack.getVersion();
    editor.mouseDown(mouseAt(editor, endHandle, endHandle));
    editor.mouseDrag(mouseAt(editor, earlier, endHandle));
    CHECK(stack.getVersion() == beforeDrag); // a preview is not an edit
    editor.mouseUp(mouseAt(editor, earlier, endHandle));
    CHECK(stack.getVersion() == beforeDrag + 1);
    CHECK_THAT(theRegion(project).lengthBeats, WithinAbs(3.5, 1e-9));
    wav.deleteFile();
}

// ===========================================================================
// Part B -- quantize toward a grid (spec §3.1, §3.2, §3.4)
// ===========================================================================

TEST_CASE("F48 s3: onsets at beats 0/1.1/2/3 quantized 50% toward 0/1/2/3 land at 0/1.05/2/3, heard there", "[f48][sitting3]") {
    const auto wav = caseFolder("quantize44").getChildFile("take.wav");
    REQUIRE(writeWav(wav, makeClickTake(kLateSecond)));
    ProjectState project = openedProjectOverTake(wav);
    UndoStack stack;
    annotateOnsets(project, stack, {0.55, 1.00, 1.50});
    const std::string annotated = serializeProject(project, 0.0, false);

    // 0%: no anchor changes.
    REQUIRE(stack.executeCommand(std::make_unique<ProposeTimingQuantizeCommand>("rgn_1", "", std::vector<std::string>{}, TimingGrid{1.0, 0.0}, 0.0), project));
    CHECK_THAT(proposedOffset(project, 1), WithinAbs(1.1, 1e-9));
    // 50%: halfway in beats, 1.1 -> 1.05; the onsets already on beats 2 and 3 stay.
    REQUIRE(stack.executeCommand(std::make_unique<ProposeTimingQuantizeCommand>("rgn_1", "", std::vector<std::string>{}, TimingGrid{1.0, 0.0}, 0.5), project));
    CHECK_THAT(proposedOffset(project, 1), WithinAbs(1.05, 1e-9));
    CHECK_THAT(proposedOffset(project, 2), WithinAbs(2.0, 1e-9));
    CHECK_THAT(proposedOffset(project, 3), WithinAbs(3.0, 1e-9));
    // The proposal is what plays, and nothing is kept yet. Beat 1.05 at 120 BPM is 0.525 s.
    CHECK(theRegion(project).takes[0].timingListen == TimingListen::Proposed);
    CHECK_THAT(theMap(project).anchors[1].targetOffsetBeats, WithinAbs(1.1, 1e-9));
    checkOnsets(clickOnsets(renderBeats(project, 4.0)), {0.00, 0.525, 1.00, 1.50});
    // 100%: all the way.
    REQUIRE(stack.executeCommand(std::make_unique<ProposeTimingQuantizeCommand>("rgn_1", "", std::vector<std::string>{}, TimingGrid{1.0, 0.0}, 1.0), project));
    CHECK_THAT(proposedOffset(project, 1), WithinAbs(1.0, 1e-9));
    checkOnsets(clickOnsets(renderBeats(project, 4.0)), {0.00, 0.50, 1.00, 1.50});
    // Discard: back to exactly the annotated take.
    REQUIRE(stack.executeCommand(std::make_unique<DiscardTimingProposalCommand>("rgn_1", ""), project));
    CHECK(serializeProject(project, 0.0, false) == annotated);
    wav.deleteFile();
}

TEST_CASE("F48 s3: the same 50% quantize across a 120 -> 90 BPM change lands where the song's beats sound", "[f48][sitting3]") {
    const auto wav = caseFolder("quantize_tempo").getChildFile("take.wav");
    REQUIRE(writeWav(wav, makeClickTake(kLateSecond)));
    ProjectState project = openedProjectOverTake(wav);
    // 120 BPM up to beat 2, then 90: beat 2 sounds at 1.0 s and beat 3 two thirds of a second later.
    project.tempoMap.events = {{"te_1", 0.0, 120.0, TempoCurveType::Step}, {"te_2", 2.0, 90.0, TempoCurveType::Step}};
    UndoStack stack;
    annotateOnsets(project, stack, {0.55, 1.00, 1.50});
    REQUIRE(stack.executeCommand(std::make_unique<ProposeTimingQuantizeCommand>("rgn_1", "", std::vector<std::string>{}, TimingGrid{1.0, 0.0}, 0.5), project));
    CHECK_THAT(proposedOffset(project, 1), WithinAbs(1.05, 1e-9));
    // Expected seconds from the fixture: beat 1.05 at 120 = 0.525; beat 2 = 1.0; beat 3 = 1.0 + 60/90.
    checkOnsets(clickOnsets(renderBeats(project, 4.0)), {0.00, 0.525, 1.00, 1.0 + 60.0 / 90.0});
    wav.deleteFile();
}

TEST_CASE("F48 s3: a held 440 Hz tone stays within 10 cents at supported timing ratios", "[f48][sitting3]") {
    const auto wav = caseFolder("pitch").getChildFile("take.wav");
    REQUIRE(writeWav(wav, makeSineTakeWithMarker(440.0, 1.0)));
    // The anchor at 1.0 s of recording (beat 2) moved to beat X makes the first part play at
    // X * 0.5 s of song per 1.0 s of recording: 0.5x, 0.8x, 1.25x and 2x of its length.
    for (double beat : {1.0, 1.6, 2.5, 4.0}) {
        ProjectState project = openedProjectOverTake(wav);
        UndoStack stack;
        std::string id;
        REQUIRE(stack.executeCommand(std::make_unique<AddTimingAnchorCommand>("rgn_1", "", 1.00, 2.0), project, &id));
        REQUIRE(stack.executeCommand(std::make_unique<MoveTimingAnchorCommand>("rgn_1", "", id, beat), project));
        const auto song = renderBeats(project, beat + 1.0);
        // The edit was HEARD: the click written at 1.0 s sounds at beat X, which is X * 0.5 s.
        // Found as the first sample above a FIXED 0.47. Measured 2026-09-13 as 0.7 when every region
        // played at a hidden 1.5x: the 0.2 tone rendered at 0.30 and a SPED-UP timing render's first
        // cycle overshot to 0.51 (stage-3 notes, found not repaired). Playback is unity since
        // 2026-09-28, so every level -- tone 0.20, overshoot 0.34 -- and the threshold scale by 1/1.5.
        // A relative "third of the peak" threshold counted that overshoot as the click.
        int firstLoud = -1;
        for (int i = 0; i < song.getNumSamples() && firstLoud < 0; ++i) if (std::abs(song.getSample(0, i)) > 0.47f) firstLoud = i;
        INFO("anchor moved to beat " << beat << "; first sample above 0.47 at " << firstLoud / kSR << " s");
        REQUIRE(firstLoud >= 0);
        CHECK_THAT(firstLoud / kSR, WithinAbs(beat * 0.5, kOnsetTolerance));
        // The middle 80% of the stretched part, away from both seams.
        const int from = static_cast<int>(0.1 * beat * 0.5 * kSR), to = static_cast<int>(0.9 * beat * 0.5 * kSR);
        juce::AudioBuffer<float> middle(1, to - from);
        middle.copyFrom(0, 0, song, 0, from, to - from);
        const float cents = TestMeasure::centsBetween(TestMeasure::meanFrequencyAbout(middle, kSR, 440.0f), 440.0f);
        INFO("anchor moved to beat " << beat << " (length ratio " << beat * 0.5 << "): " << cents << " cents");
        CHECK(std::abs(cents) <= 10.0f);
    }
    wav.deleteFile();
}

TEST_CASE("F48 s3: Original / Edited / Proposed are heard at the same place; Accept is one undo step; nothing is lost", "[f48][sitting3]") {
    const auto wav = caseFolder("ab").getChildFile("take.wav");
    REQUIRE(writeWav(wav, makeClickTake(kLateSecond)));
    ProjectState project = openedProjectOverTake(wav);
    UndoStack stack;
    annotateOnsets(project, stack, {0.55, 1.00, 1.50});
    REQUIRE(stack.executeCommand(std::make_unique<ProposeTimingQuantizeCommand>("rgn_1", "", std::vector<std::string>{}, TimingGrid{1.0, 0.0}, 1.0), project));

    auto secondOnsetWhenListeningTo = [&](TimingListen which) {
        REQUIRE(stack.executeCommand(std::make_unique<SetTimingListenCommand>("rgn_1", "", which), project));
        const auto onsets = clickOnsets(renderBeats(project, 4.0));
        REQUIRE(onsets.size() == 4);
        return onsets[1];
    };
    CHECK_THAT(secondOnsetWhenListeningTo(TimingListen::Proposed), WithinAbs(0.50, kOnsetTolerance));
    CHECK_THAT(secondOnsetWhenListeningTo(TimingListen::Original), WithinAbs(0.55, kOnsetTolerance));
    CHECK_THAT(secondOnsetWhenListeningTo(TimingListen::Edited), WithinAbs(0.55, kOnsetTolerance));

    const auto before = stack.getVersion();
    REQUIRE(stack.executeCommand(std::make_unique<AcceptTimingProposalCommand>("rgn_1", ""), project));
    CHECK(stack.getVersion() == before + 1);
    const Take& kept = theRegion(project).takes[0];
    CHECK_FALSE(kept.proposedTimingMap.isActive());
    CHECK_THAT(kept.timingMap.anchors[1].targetOffsetBeats, WithinAbs(1.0, 1e-9));
    CHECK(kept.timingAlternatives.size() == 1); // the annotated, unquantized edits
    REQUIRE(stack.undo(project));
    CHECK(theRegion(project).takes[0].proposedTimingMap.isActive());
    REQUIRE(stack.redo(project));

    // Reset restores the unwarped take and keeps both earlier versions; Restore brings the quantize back.
    REQUIRE(stack.executeCommand(std::make_unique<ResetTimingCommand>("rgn_1", ""), project));
    CHECK_FALSE(theMap(project).isActive());
    CHECK(theRegion(project).takes[0].timingAlternatives.size() == 2);
    REQUIRE(stack.executeCommand(std::make_unique<RestoreTimingAlternativeCommand>("rgn_1", "", 1), project));
    CHECK_THAT(theMap(project).anchors[1].targetOffsetBeats, WithinAbs(1.0, 1e-9));
    CHECK(theRegion(project).takes[0].timingAlternatives.size() == 1); // nothing was in place to swap back

    // An ordinary edit while a proposal waits sets the proposal aside: it was worked out from anchors that moved.
    REQUIRE(stack.executeCommand(std::make_unique<ProposeTimingQuantizeCommand>("rgn_1", "", std::vector<std::string>{}, TimingGrid{0.5, 0.0}, 1.0), project));
    REQUIRE(stack.executeCommand(std::make_unique<MoveTimingAnchorCommand>("rgn_1", "", theMap(project).anchors[2].id, 2.1), project));
    CHECK_FALSE(theRegion(project).takes[0].proposedTimingMap.isActive());
    CHECK(theRegion(project).takes[0].timingListen == TimingListen::Edited);

    // All of it survives save and reopen.
    REQUIRE(stack.executeCommand(std::make_unique<ProposeTimingQuantizeCommand>("rgn_1", "", std::vector<std::string>{}, TimingGrid{1.0, 0.0}, 0.5), project));
    ProjectState reopened;
    REQUIRE(deserializeProject(serializeProject(project, 0.0, false), reopened));
    const Take& back = reopened.tracks[0].regions[0].takes[0];
    CHECK(back.timingListen == TimingListen::Proposed);
    CHECK(back.proposedTimingMap.anchors.size() == theRegion(project).takes[0].proposedTimingMap.anchors.size());
    CHECK(back.timingProposalDescription == theRegion(project).takes[0].timingProposalDescription);
    CHECK(back.timingAlternatives.size() == 1);
    wav.deleteFile();
}

TEST_CASE("F48 s3: every impossible quantize is refused by name and changes nothing", "[f48][sitting3]") {
    const auto wav = caseFolder("quantize_refusals").getChildFile("take.wav");
    REQUIRE(writeWav(wav, makeClickTake(kLateSecond)));
    ProjectState project = openedProjectOverTake(wav);
    UndoStack stack;
    const std::vector<std::string> all;
    CHECK_FALSE(stack.executeCommand(std::make_unique<ProposeTimingQuantizeCommand>("rgn_1", "", all, TimingGrid{1.0, 0.0}, 1.0), project));
    CHECK_THAT(stack.getLastErrorMsg(), ContainsSubstring("no anchors to quantize"));
    // Beats 1.1 and 1.4 both have beat 1 as their nearest line: at 100% they would land on top of each other.
    annotateOnsets(project, stack, {0.55, 0.70});
    const std::string settled = serializeProject(project, 0.0, false);
    auto refusedWith = [&](std::unique_ptr<Command> cmd, const std::string& phrase) {
        INFO("expected refusal containing: " << phrase);
        CHECK_FALSE(stack.executeCommand(std::move(cmd), project));
        CHECK_THAT(stack.getLastErrorMsg(), ContainsSubstring(phrase));
        CHECK(serializeProject(project, 0.0, false) == settled);
    };
    refusedWith(std::make_unique<ProposeTimingQuantizeCommand>("rgn_1", "", all, TimingGrid{1.0, 0.0}, 1.0), "reversed or on top of each other");
    refusedWith(std::make_unique<ProposeTimingQuantizeCommand>("rgn_1", "", all, TimingGrid{1.0, 0.0}, 1.5), "Strength must be between");
    refusedWith(std::make_unique<ProposeTimingQuantizeCommand>("rgn_1", "", all, TimingGrid{0.0, 0.0}, 1.0), "step longer than zero");
    refusedWith(std::make_unique<ProposeTimingQuantizeCommand>("rgn_1", "", all, TimingGrid{1.0, 2.0}, 1.0), "Swing must be between");
    refusedWith(std::make_unique<SetTimingListenCommand>("rgn_1", "", TimingListen::Proposed), "no proposal");
    refusedWith(std::make_unique<AcceptTimingProposalCommand>("rgn_1", ""), "no proposal to accept");
    refusedWith(std::make_unique<RestoreTimingAlternativeCommand>("rgn_1", "", 0), "there is no number 0");
    const std::string first = theMap(project).anchors[1].id;
    REQUIRE(stack.executeCommand(std::make_unique<SetTimingAnchorPinnedCommand>("rgn_1", "", first, true), project));
    CHECK_FALSE(stack.executeCommand(std::make_unique<ProposeTimingQuantizeCommand>("rgn_1", "", std::vector<std::string>{first}, TimingGrid{1.0, 0.0}, 1.0), project));
    CHECK_THAT(stack.getLastErrorMsg(), ContainsSubstring("pinned"));
    wav.deleteFile();
}

TEST_CASE("F48 s3: swing moves every second line of a pair later, by up to a third of a step", "[f48][sitting3]") {
    // Straight eighths: lines at 0, 0.5, 1. Full swing puts the off-beat two thirds of the way through the pair.
    CHECK(timingGridLineNear(0.45, TimingGrid{0.5, 0.0}) == 0.5);
    CHECK_THAT(timingGridLineNear(0.62, TimingGrid{0.5, 1.0}), WithinAbs(2.0 / 3.0, 1e-12));
    CHECK_THAT(timingGridLineNear(0.62, TimingGrid{0.5, 0.5}), WithinAbs(0.5 + 0.5 / 6.0, 1e-12));
    CHECK(timingGridLineNear(0.95, TimingGrid{0.5, 1.0}) == 1.0);
}

// ===========================================================================
// Part C -- groove taken from another track (spec §3.3)
// ===========================================================================

TEST_CASE("F48 s3: a groove taken from a MIDI part moves a take's off-beats by the same push, and the reference is untouched", "[f48][sitting3]") {
    const auto wav = caseFolder("groove").getChildFile("take.wav");
    REQUIRE(writeWav(wav, makeClickTake(kOnBeats)));
    ProjectState project = openedProjectOverTake(wav);
    // A drummer who plays every eighth-note off-beat a tenth of a beat late.
    Track drums;
    drums.id = "trk_2";
    drums.name = "Drums";
    drums.type = TrackType::Midi;
    Region groove;
    groove.id = "rgn_2";
    groove.type = RegionType::Midi;
    groove.lengthBeats = 4.0;
    for (int i = 0; i < 8; ++i) {
        MidiNote n;
        n.id = "note_" + std::to_string(i);
        n.startBeat = i * 0.5 + (i % 2 == 1 ? 0.1 : 0.0);
        n.lengthBeats = 0.25;
        groove.midiNotes.push_back(n);
    }
    drums.regions.push_back(groove);
    project.tracks.push_back(drums);
    const std::string referenceBefore = serializeProject(project, 0.0, false);
    UndoStack stack;

    std::string grooveId;
    REQUIRE(stack.executeCommand(std::make_unique<CreateTimingGrooveCommand>("rgn_2", 0.0, 4.0, 0.5), project, &grooveId));
    REQUIRE(project.timingGrooves.size() == 1);
    const auto& shape = project.timingGrooves[0].shape;
    CHECK(project.timingGrooves[0].onsetCount == 8);
    REQUIRE(shape.offsets.size() == 8); // one bar of 4/4 in eighths
    CHECK_THAT(shape.offsets[0], WithinAbs(0.0, 1e-9));
    CHECK_THAT(shape.offsets[1], WithinAbs(0.1, 1e-9));

    // The take's notes on the off-beats 0.5 and 1.5, and on beat 1 (recording 0.25, 0.75 and 0.5 s).
    annotateOnsets(project, stack, {0.25, 0.50, 0.75});
    REQUIRE(stack.executeCommand(std::make_unique<ProposeTimingGrooveCommand>("rgn_1", "", std::vector<std::string>{}, grooveId, 1.0), project));
    CHECK_THAT(proposedOffset(project, 1), WithinAbs(0.6, 1e-9));  // off-beat, pushed late like the drummer
    CHECK_THAT(proposedOffset(project, 2), WithinAbs(1.0, 1e-9));  // on the beat, left there
    CHECK_THAT(proposedOffset(project, 3), WithinAbs(1.6, 1e-9));
    CHECK_THAT(theRegion(project).takes[0].timingProposalDescription, ContainsSubstring("groove from Drums"));
    // The reference track: exactly as it was.
    ProjectState referenceOnly;
    REQUIRE(deserializeProject(referenceBefore, referenceOnly));
    const auto& notesAfter = project.tracks[1].regions[0].midiNotes;
    REQUIRE(notesAfter.size() == referenceOnly.tracks[1].regions[0].midiNotes.size());
    for (size_t i = 0; i < notesAfter.size(); ++i) CHECK(notesAfter[i].startBeat == referenceOnly.tracks[1].regions[0].midiNotes[i].startBeat);

    // Too few onsets in the range is refused by name.
    CHECK_FALSE(stack.executeCommand(std::make_unique<CreateTimingGrooveCommand>("rgn_2", 0.4, 0.55, 0.5), project));
    CHECK_THAT(stack.getLastErrorMsg(), ContainsSubstring("at least two"));
    wav.deleteFile();
}

TEST_CASE("F48 s3: in the editor, anchor the clear transients, Preview, hear the proposal, Accept -- one undo step each", "[f48][sitting3]") {
    juce::ScopedJuceInitialiser_GUI gui;
    const auto wav = caseFolder("editor_quantize").getChildFile("take.wav");
    REQUIRE(writeWav(wav, makeClickTake(kLateSecond)));
    ProjectState project = openedProjectOverTake(wav);
    UndoStack stack;
    auto engineOwner = TestFixtures::makeEngine();
    TimingEditorComponent editor(project, *engineOwner, stack, nullptr);
    editor.setBounds(0, 0, 800, 600);
    editor.setRegion("rgn_1");
    pumpEditorUntil(editor, [&] { return editor.hasWaveform(); }, "loading the waveform");
    REQUIRE(editor.detectTransients());
    pumpEditorUntil(editor, [&] { return !editor.isDetecting(); }, "detecting transients");
    // Every stage-3 control is on screen at the smallest supported size.
    for (juce::Component* c : {static_cast<juce::Component*>(&editor.anchorTransientsButton()), static_cast<juce::Component*>(&editor.previewButton()),
                               static_cast<juce::Component*>(&editor.acceptButton()), static_cast<juce::Component*>(&editor.restoreButton()),
                               static_cast<juce::Component*>(&editor.gridBox()), static_cast<juce::Component*>(&editor.swingSlider())}) {
        CHECK(c->getWidth() > 20);
        CHECK(editor.getLocalBounds().contains(c->getBounds()));
    }
    CHECK_FALSE(editor.previewButton().isEnabled()); // nothing anchored yet

    const auto v0 = stack.getVersion();
    editor.anchorTransientsButton().onClick();
    CHECK(stack.getVersion() == v0 + 1);
    REQUIRE(theMap(project).anchors.size() == 5); // three clear notes after the start, plus both edges
    editor.gridBox().setSelectedId(1, juce::dontSendNotification); // 1 beat
    editor.strengthSlider().setValue(100.0, juce::dontSendNotification);
    editor.previewButton().onClick();
    CHECK(stack.getVersion() == v0 + 2);
    CHECK(editor.shownProposal().isActive());
    CHECK(editor.shownListen() == TimingListen::Proposed);
    CHECK(editor.listenButton(TimingListen::Proposed).getButtonText() == "[ Proposed ]"); // said in words, not by colour
    CHECK(editor.listenButton(TimingListen::Edited).getButtonText() == "Edited");
    CHECK_THAT(editor.statusText().toStdString(), ContainsSubstring("Playing the PROPOSAL") && ContainsSubstring("1-beat grid"));
    editor.listenButton(TimingListen::Original).onClick();
    CHECK(editor.shownListen() == TimingListen::Original);
    editor.acceptButton().onClick();
    CHECK_FALSE(editor.shownProposal().isActive());
    CHECK_THAT(theMap(project).anchors[1].targetOffsetBeats, WithinAbs(1.0, 1e-9));
    CHECK(editor.restoreButton().isEnabled());
    wav.deleteFile();
}

// HIDDEN (run by tag "[.f48s3-snapshot]" only): paints the editor with a quantize waiting and a
// part selected, in every Finish at 1180x700 and in Steel at 800x600, into PNGs under
// %TEMP%/ToccoTest_F48s3/snapshots -- so what was drawn is LOOKED AT, not assumed.
TEST_CASE("F48 s3 snapshot: the Timing editor with a proposal and a selected part", "[.f48s3-snapshot]") {
    juce::ScopedJuceInitialiser_GUI gui;
    const auto folder = caseFolder("snapshots");
    const auto wav = folder.getChildFile("take.wav");
    REQUIRE(writeWav(wav, makeClickTake(kLateSecond)));
    ProjectState project = openedProjectOverTake(wav);
    project.tracks[0].regions[0].name = "Suno chorus";
    UndoStack stack;
    annotateOnsets(project, stack, {0.55, 1.00, 1.50});
    REQUIRE(stack.executeCommand(std::make_unique<ProposeTimingQuantizeCommand>("rgn_1", "", std::vector<std::string>{}, TimingGrid{1.0, 0.0}, 1.0), project));
    auto engineOwner = TestFixtures::makeEngine();
    auto paint = [&](int finish, int w, int h) {
        MetalLookAndFeel lnf;
        lnf.setFinish(static_cast<FinishId>(finish));
        TimingEditorComponent editor(project, *engineOwner, stack, nullptr);
        editor.setLookAndFeel(&lnf);
        editor.setBounds(0, 0, w, h);
        editor.setRegion("rgn_1");
        pumpEditorUntil(editor, [&] { return editor.hasWaveform(); }, "loading the waveform");
        REQUIRE(editor.detectTransients());
        pumpEditorUntil(editor, [&] { return !editor.isDetecting(); }, "detecting transients");
        const float y = static_cast<float>(editor.waveformBounds().getCentreY() + 40);
        const juce::Point<float> a{editor.xForOffset(2.2), y}, b{editor.xForOffset(3.3), y};
        editor.mouseDown(mouseAt(editor, a, a));
        editor.mouseDrag(mouseAt(editor, b, a));
        editor.mouseUp(mouseAt(editor, b, a));
        const auto image = editor.createComponentSnapshot(editor.getLocalBounds());
        const auto png = folder.getChildFile("timing_s3_" + juce::String(finishFor(static_cast<FinishId>(finish)).name).removeCharacters(" ")
                                             + "_" + juce::String(w) + ".png");
        png.deleteFile();
        juce::FileOutputStream out(png);
        REQUIRE(juce::PNGImageFormat().writeImageToStream(image, out));
        editor.setLookAndFeel(nullptr);
    };
    for (int finish = 0; finish < 5; ++finish) paint(finish, 1180, 700);
    paint(0, 800, 600);
}
