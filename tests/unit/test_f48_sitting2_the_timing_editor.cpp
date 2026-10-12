/* ---------------------------------------------------------------------------
   F48 stage 2 -- the Timing editor a person can see, and the transients in it.

   WHAT THIS FILE PROVES.
   1. The detector finds the spec fixture's four clicks where the fixture puts
      them (0.00, 0.55, 1.00, 1.50 s, +-5 ms) -- expected values from the
      fixture's own sentence, never from the detector's arithmetic (Rule 25).
   2. Silence, a held sine, steady noise and clipped noise produce no confident
      transient after their first moment, at ANY sensitivity (spec 2 negative
      tests). A quiet hit is found only when sensitivity allows, and is then
      called uncertain, not clear.
   3. The gesture a person makes: grab the late transient in the real editor
      component, drop it on beat 1, and exactly one undoable anchor exists there.
      While dragging, the preview moves and the project does not; Escape puts it
      back and commits nothing; a refused position says why in the command's own
      words and changes nothing.
   4. Keyboard selection, fine nudge, pin and remove each run one command.
   5. Detecting again never touches anchors; a missing recording and a cancelled
      detection leave the take unchanged.
   6. The editor opens from the File menu and from a double-click on an audio
      region, and every control has visible bounds at 800x600 and 1280x720.

   COST (Rule 28). No AudioEngine or MainComponent on the stack (TestFixtures).
   Writes 2-second mono WAVs to the temp folder and deletes them. Runs about a
   dozen detection/waveform jobs of 2 s of audio on the shared JobQueue, each
   waited on with a 30 s wall-clock deadline. Two cases build a sized
   MainComponent (the loop browser's cheap scan, ~0.3 s each). Measured addition
   to the suite: see docs/superpowers/specs/notes/2026-09-12-f48-stage2-notes.md.
   --------------------------------------------------------------------------- */

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <engine/AudioEngine.h>
#include <engine/TimingAnalysisJobs.h>
#include <engine/TransientDetector.h>
#include <shadow/ShadowState.h>
#include <state/TimingCommands.h>
#include <ui/AppMenuBarModel.h>
#include <ui/MainComponent.h>
#include <ui/MetalLookAndFeel.h>
#include <ui/TimingEditorComponent.h>
#include "TestFixtures.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>
#include <memory>
#include <random>

using namespace MusiqueBox;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::WithinAbs;

namespace {

constexpr double kSR = 48000.0;
constexpr double kBpm = 120.0;
constexpr double kTakeSeconds = 2.0;
const std::vector<double> kClicks = {0.00, 0.55, 1.00, 1.50};
constexpr double kOnsetTolerance = 0.005; // the spec's +-5 ms

/** The stage-1 fixture: 30 ms decaying 1 kHz clicks, silence between. */
juce::AudioBuffer<float> makeClickTake(const std::vector<double>& clicks, float level = 0.8f) {
    juce::AudioBuffer<float> buf(1, static_cast<int>(kTakeSeconds * kSR));
    buf.clear();
    for (double at : clicks) {
        const int start = static_cast<int>(std::llround(at * kSR));
        for (int i = 0; i < static_cast<int>(0.030 * kSR) && start + i < buf.getNumSamples(); ++i) {
            const double t = i / kSR;
            buf.setSample(0, start + i, static_cast<float>(level * std::exp(-t * 120.0) * std::sin(2.0 * juce::MathConstants<double>::pi * 1000.0 * t)));
        }
    }
    return buf;
}

juce::AudioBuffer<float> makeNoise(float amplitude, float clipGain = 1.0f) {
    juce::AudioBuffer<float> buf(1, static_cast<int>(kTakeSeconds * kSR));
    std::mt19937 rng(48);
    std::uniform_real_distribution<float> dist(-1.0f, 1.0f);
    for (int i = 0; i < buf.getNumSamples(); ++i)
        buf.setSample(0, i, juce::jlimit(-1.0f, 1.0f, amplitude * dist(rng) * clipGain));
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

juce::File caseFolder(const juce::String& name) {
    auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("ToccoTest_F48s2").getChildFile(name);
    dir.createDirectory();
    return dir;
}

/** One track, one region over the whole take -- as it exists once OPENED (with its
    "Take 1"), because an undo returns to a load and nothing else (stage 1 notes §3). */
ProjectState openedProjectOverTake(const juce::File& wav) {
    ProjectState fresh;
    fresh.bpm = kBpm;
    Track track;
    track.id = "trk_1";
    track.name = "Guitar";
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
    opened.projectFilePath = wav.getParentDirectory().getChildFile("f48s2.tocco").getFullPathName().toStdString();
    return opened;
}

const TimingMap& theMap(ProjectState& p) { return p.tracks[0].regions[0].takes.at(0).timingMap; }

/** Collect jobs until `done` says so, against a deadline that never resets (Rule 23). */
template <typename Done>
void pumpEditorUntil(TimingEditorComponent& editor, Done done, const char* what) {
    const double deadline = juce::Time::getMillisecondCounterHiRes() + 30000.0;
    while (juce::Time::getMillisecondCounterHiRes() < deadline) {
        editor.collectFinishedJobs();
        if (done()) return;
        juce::Thread::sleep(5);
    }
    FAIL("The Timing editor did not finish " << what << " within 30 s; its status: " << editor.statusText());
}

void openAndDetect(TimingEditorComponent& editor, const std::string& regionId, double sensitivityPercent = 50.0) {
    editor.setBounds(0, 0, 1000, 600);
    editor.setRegion(regionId);
    pumpEditorUntil(editor, [&] { return editor.hasWaveform(); }, "loading the waveform");
    editor.sensitivitySlider().setValue(sensitivityPercent, juce::dontSendNotification);
    const auto before = editor.transientJobId();
    REQUIRE(editor.detectTransients());
    REQUIRE(editor.transientJobId() != before);
    pumpEditorUntil(editor, [&] { return !editor.isDetecting(); }, "detecting transients");
    REQUIRE(editor.transients().verdict != TransientVerdict::NotRun);
    REQUIRE_THAT(editor.statusText().toStdString(), ContainsSubstring(transientSummary(editor.transients())));
}

juce::MouseEvent mouseAt(TimingEditorComponent& editor, juce::Point<float> at, juce::Point<float> downAt,
                         juce::ModifierKeys mods = juce::ModifierKeys::leftButtonModifier) {
    const auto source = juce::Desktop::getInstance().getMainMouseSource();
    const auto now = juce::Time::getCurrentTime();
    return {source, at, mods, 1.0f, 0, 0, 0, 0, &editor, &editor, now, downAt, now, 1, at != downAt};
}

/** Where on screen a moment of the take is drawn right now (unedited: 0.5 s per beat). */
juce::Point<float> bodyPoint(TimingEditorComponent& editor, double offsetBeats) {
    return {editor.xForOffset(offsetBeats), static_cast<float>(editor.waveformBounds().getCentreY() + 40)};
}
juce::Point<float> handlePoint(TimingEditorComponent& editor, double offsetBeats) {
    return {editor.xForOffset(offsetBeats), static_cast<float>(editor.waveformBounds().getY() + 8)};
}

} // namespace

TEST_CASE("F48 s2: the detector finds the spec fixture's four clicks where the fixture puts them", "[f48][sitting2]") {
    const auto take = makeClickTake(kClicks);
    const TransientAnalysis found = detectTransients(take, kSR, 0.0, kTakeSeconds, 0.5);
    REQUIRE(found.transients.size() == kClicks.size());
    for (size_t i = 0; i < kClicks.size(); ++i) {
        INFO("click " << i << " written at " << kClicks[i] << " s");
        CHECK_THAT(found.transients[i].sourceSeconds, WithinAbs(kClicks[i], kOnsetTolerance));
        CHECK(found.transients[i].clear);
    }
    CHECK(found.verdict == TransientVerdict::Found);
    CHECK_THAT(transientSummary(found), ContainsSubstring("4 transients") && ContainsSubstring("not beats"));

    // Only the part the region shows is listened to: a window from 0.40 to 1.20 s holds two clicks.
    const TransientAnalysis windowed = detectTransients(take, kSR, 0.40, 1.20, 0.5);
    REQUIRE(windowed.transients.size() == 2);
    CHECK_THAT(windowed.transients[0].sourceSeconds, WithinAbs(0.55, kOnsetTolerance));
    CHECK_THAT(windowed.transients[1].sourceSeconds, WithinAbs(1.00, kOnsetTolerance));

    // The agent reads the same result as JSON; it comes back identical, and garbage is refused.
    TransientAnalysis roundTrip;
    REQUIRE(transientAnalysisFromJson(transientAnalysisToJson(found), roundTrip));
    CHECK(roundTrip.verdict == found.verdict);
    REQUIRE(roundTrip.transients.size() == found.transients.size());
    // MEASURED, not assumed: JUCE writes a double into JSON with fewer digits than it holds, so
    // 0.5500208333... comes back equal only to about 1e-10 -- a millionth of a sample.
    CHECK_THAT(roundTrip.transients[1].sourceSeconds, WithinAbs(found.transients[1].sourceSeconds, 1e-9));
    TransientAnalysis untouched;
    CHECK_FALSE(transientAnalysisFromJson("{\"verdict\":\"found\",\"transients\":[{\"source_seconds\":\"x\"}]}", untouched));
    CHECK_FALSE(transientAnalysisFromJson("not json", untouched));
}

TEST_CASE("F48 s2: silence, a held sine and steady or clipped noise give no confident transient at any sensitivity", "[f48][sitting2]") {
    juce::AudioBuffer<float> silence(1, static_cast<int>(kTakeSeconds * kSR));
    silence.clear();
    juce::AudioBuffer<float> sine(1, silence.getNumSamples());
    for (int i = 0; i < sine.getNumSamples(); ++i)
        sine.setSample(0, i, static_cast<float>(0.5 * std::sin(2.0 * juce::MathConstants<double>::pi * 440.0 * i / kSR)));
    const auto noise = makeNoise(0.3f);
    const auto clipped = makeNoise(0.9f, 4.0f); // mostly pinned at full scale
    for (double sensitivity : {0.0, 0.5, 1.0}) {
        INFO("sensitivity " << sensitivity);
        const auto quiet = detectTransients(silence, kSR, 0.0, kTakeSeconds, sensitivity);
        CHECK(quiet.verdict == TransientVerdict::Silent);
        CHECK(quiet.transients.empty());
        CHECK_THAT(transientSummary(quiet), ContainsSubstring("silent"));
        // A sound that starts IS a rise at its first moment; after that, nothing -- a
        // steady sound has no hits, however sensitive the setting and whatever the tempo.
        const std::vector<const juce::AudioBuffer<float>*> steadySounds{&sine, &noise, &clipped};
        for (const auto* steady : steadySounds) {
            const auto result = detectTransients(*steady, kSR, 0.0, kTakeSeconds, sensitivity);
            for (const auto& t : result.transients) CHECK(t.sourceSeconds < 0.050);
            CHECK(result.transients.size() <= 1);
        }
    }
    // Cancelled before it starts: nothing is claimed.
    const auto cancelled = detectTransients(makeClickTake(kClicks), kSR, 0.0, kTakeSeconds, 0.5, [] { return true; });
    CHECK(cancelled.verdict == TransientVerdict::NotRun);
    CHECK(cancelled.transients.empty());
}

TEST_CASE("F48 s2: a quiet hit over a noise bed is found only when sensitivity allows, and is called uncertain", "[f48][sitting2]") {
    // The bed is steady noise; at 1.00 s a 40 ms burst raises the energy 7.6x -- a
    // rise of 8.8 dB, between the default's 7.5 dB and the 10 dB it takes to be clear.
    auto take = makeNoise(0.1f);
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> dist(-1.0f, 1.0f);
    const float burstAmp = 0.1f * std::sqrt(6.59f);
    for (int i = static_cast<int>(1.00 * kSR); i < static_cast<int>(1.04 * kSR); ++i)
        take.setSample(0, i, take.getSample(0, i) + burstAmp * dist(rng));
    const auto strict = detectTransients(take, kSR, 0.0, kTakeSeconds, 0.0); // needs 12 dB
    for (const auto& t : strict.transients) CHECK(t.sourceSeconds < 0.050);
    const auto sensitive = detectTransients(take, kSR, 0.0, kTakeSeconds, 1.0); // needs 3 dB
    const DetectedTransient* hit = nullptr;
    for (const auto& t : sensitive.transients) if (std::abs(t.sourceSeconds - 1.0) < 0.010) hit = &t;
    REQUIRE(hit != nullptr);
    INFO("measured rise " << hit->riseDb << " dB");
    CHECK(hit->riseDb > 6.0);
    CHECK(hit->riseDb < kTransientClearRiseDb);
    CHECK_FALSE(hit->clear);
}

TEST_CASE("F48 s2: dropping the late transient on beat 1 makes one undoable anchor there; Escape and refusals change nothing", "[f48][sitting2]") {
    juce::ScopedJuceInitialiser_GUI gui;
    const auto wav = caseFolder("gesture").getChildFile("take.wav");
    REQUIRE(writeWav(wav, makeClickTake(kClicks)));
    ProjectState project = openedProjectOverTake(wav);
    UndoStack stack;
    auto engineOwner = TestFixtures::makeEngine();
    TimingEditorComponent editor(project, *engineOwner, stack, nullptr);
    openAndDetect(editor, "rgn_1");
    REQUIRE(editor.transients().transients.size() == 4);
    const std::string untouched = serializeProject(project, 0.0, false);

    // Grab the second click (0.55 s = beat 1.1 unedited) and drop it a few pixels past beat 1.
    const auto down = bodyPoint(editor, 1.1);
    const auto drop = bodyPoint(editor, 1.0).translated(4.0f, 0.0f);
    editor.mouseDown(mouseAt(editor, down, down));
    CHECK(editor.selectedTransientIndex() == 1);
    editor.mouseDrag(mouseAt(editor, drop, down));
    CHECK(editor.isDragging());
    CHECK(serializeProject(project, 0.0, false) == untouched);          // a preview is not an edit
    CHECK_THAT(editor.readoutText().toStdString(), ContainsSubstring("project beat 1.000") && ContainsSubstring("bar 1, beat 2.00"));
    const auto versionBefore = stack.getVersion();
    editor.mouseUp(mouseAt(editor, drop, down, {}));
    CHECK(stack.getVersion() == versionBefore + 1);                      // exactly one command

    const TimingMap& map = theMap(project);
    REQUIRE(map.anchors.size() == 3);
    CHECK_THAT(map.anchors[1].sourceSeconds, WithinAbs(0.55, kOnsetTolerance));
    CHECK(map.anchors[1].targetOffsetBeats == 1.0);                      // snapped to the sixteenth grid
    CHECK(editor.selectedAnchorId() == map.anchors[1].id);
    const std::string anchored = serializeProject(project, 0.0, false);

    // Move that anchor by its handle toward beat 1.5, then press Escape mid-drag.
    const auto handle = handlePoint(editor, 1.0);
    const auto away = handlePoint(editor, 1.5);
    editor.mouseDown(mouseAt(editor, handle, handle));
    editor.mouseDrag(mouseAt(editor, away, handle));
    CHECK(editor.shownMap().anchors[1].targetOffsetBeats == 1.5);         // the preview moved
    CHECK(theMap(project).anchors[1].targetOffsetBeats == 1.0);          // the project did not
    CHECK(editor.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)));
    CHECK_FALSE(editor.isDragging());
    CHECK(editor.shownMap().anchors[1].targetOffsetBeats == 1.0);
    editor.mouseUp(mouseAt(editor, away, handle, {}));
    CHECK(serializeProject(project, 0.0, false) == anchored);
    CHECK(stack.getVersion() == versionBefore + 1);

    // An impossible position (0.55 s of recording squeezed into a quarter beat) is shown as
    // refused while dragging, and on release refused by the command in its own words.
    const auto tooEarly = handlePoint(editor, 0.25);
    editor.mouseDown(mouseAt(editor, handle, handle));
    editor.mouseDrag(mouseAt(editor, tooEarly, handle));
    CHECK_THAT(editor.readoutText().toStdString(), ContainsSubstring("Would be refused") && ContainsSubstring("0.5x to 2x"));
    editor.mouseUp(mouseAt(editor, tooEarly, handle, {}));
    CHECK_THAT(editor.statusText().toStdString(), ContainsSubstring("the supported range is 0.5x to 2x"));
    CHECK(serializeProject(project, 0.0, false) == anchored);

    // Undo gives back the untouched take, and the open editor shows it.
    REQUIRE(stack.undo(project));
    editor.refreshFromProject();
    CHECK(serializeProject(project, 0.0, false) == untouched);
    CHECK_FALSE(editor.shownMap().isActive());
    wav.deleteFile();
}

TEST_CASE("F48 s2: keyboard selection, fine nudge, pin and remove each run one command", "[f48][sitting2]") {
    juce::ScopedJuceInitialiser_GUI gui;
    const auto wav = caseFolder("keys").getChildFile("take.wav");
    REQUIRE(writeWav(wav, makeClickTake(kClicks)));
    ProjectState project = openedProjectOverTake(wav);
    UndoStack stack;
    auto engineOwner = TestFixtures::makeEngine();
    TimingEditorComponent editor(project, *engineOwner, stack, nullptr);
    openAndDetect(editor, "rgn_1");

    // "." selects transients in order; Enter anchors the selected one where it sounds now.
    CHECK(editor.keyPressed(juce::KeyPress('.', {}, '.')));
    CHECK(editor.keyPressed(juce::KeyPress('.', {}, '.')));
    CHECK(editor.selectedTransientIndex() == 1);
    CHECK(editor.keyPressed(juce::KeyPress(juce::KeyPress::returnKey)));
    REQUIRE(theMap(project).anchors.size() == 3);
    const std::string id = theMap(project).anchors[1].id;
    CHECK(editor.selectedAnchorId() == id);
    CHECK_THAT(theMap(project).anchors[1].targetOffsetBeats, WithinAbs(1.1, 0.011)); // 0.55 s where it sounded

    // Tab walks the anchors: edge, the new one, the other edge, and round again.
    CHECK(editor.keyPressed(juce::KeyPress(juce::KeyPress::tabKey)));
    CHECK(editor.selectedAnchorId() == theMap(project).anchors[2].id);
    CHECK(editor.keyPressed(juce::KeyPress(juce::KeyPress::tabKey, juce::ModifierKeys::shiftModifier, 0)));
    CHECK(editor.selectedAnchorId() == id);

    const double before = theMap(project).anchors[1].targetOffsetBeats;
    const auto version = stack.getVersion();
    CHECK(editor.keyPressed(juce::KeyPress(juce::KeyPress::rightKey)));
    CHECK_THAT(theMap(project).anchors[1].targetOffsetBeats, WithinAbs(before + 0.01, 1e-9));
    CHECK(editor.keyPressed(juce::KeyPress(juce::KeyPress::leftKey, juce::ModifierKeys::shiftModifier, 0)));
    CHECK_THAT(theMap(project).anchors[1].targetOffsetBeats, WithinAbs(before + 0.01 - 0.25, 1e-9));
    CHECK(editor.keyPressed(juce::KeyPress('p', {}, 'p')));
    CHECK(theMap(project).anchors[1].pinned);
    CHECK_THAT(editor.readoutText().toStdString(), ContainsSubstring("pinned"));
    CHECK(stack.getVersion() == version + 3);
    CHECK(editor.keyPressed(juce::KeyPress(juce::KeyPress::deleteKey)));
    CHECK(theMap(project).anchors.size() == 2);
    CHECK(stack.getVersion() == version + 4);

    // The region's start is selectable, never movable: the nudge is refused by name.
    // (Since stage 3 the END may move -- Sowily, 2026-09-13 -- so this names the start.)
    CHECK(editor.keyPressed(juce::KeyPress(juce::KeyPress::tabKey)));
    CHECK(editor.keyPressed(juce::KeyPress(juce::KeyPress::rightKey)));
    CHECK_THAT(editor.statusText().toStdString(), ContainsSubstring("region's start"));
    CHECK(stack.getVersion() == version + 4);
    wav.deleteFile();
}

TEST_CASE("F48 s2: detecting again keeps every anchor; a missing recording and a cancelled detection leave the take unchanged", "[f48][sitting2]") {
    juce::ScopedJuceInitialiser_GUI gui;
    const auto wav = caseFolder("reanalyse").getChildFile("take.wav");
    REQUIRE(writeWav(wav, makeClickTake(kClicks)));
    ProjectState project = openedProjectOverTake(wav);
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<AddTimingAnchorCommand>("rgn_1", "", 0.55, 1.0, true), project));
    const std::string edited = serializeProject(project, 0.0, false);
    auto engineOwner = TestFixtures::makeEngine();
    TimingEditorComponent editor(project, *engineOwner, stack, nullptr);
    openAndDetect(editor, "rgn_1", 50.0);
    const size_t atDefault = editor.transients().transients.size();
    openAndDetect(editor, "rgn_1", 100.0);
    CHECK(editor.transients().transients.size() >= atDefault);
    CHECK(serializeProject(project, 0.0, false) == edited);
    CHECK(editor.shownMap().anchors.size() == 3);

    // Cancelled from the job tray: however far it got, nothing about the take moved.
    REQUIRE(editor.detectTransients());
    JobQueue::getSharedJobQueue().cancelJob(editor.transientJobId());
    pumpEditorUntil(editor, [&] { return !editor.isDetecting(); }, "a cancelled detection");
    CHECK(serializeProject(project, 0.0, false) == edited);

    // The recording disappears: detection says so, in words, and the take is untouched.
    wav.deleteFile();
    REQUIRE(editor.detectTransients());
    pumpEditorUntil(editor, [&] { return editor.statusText().contains("missing from disk"); }, "reporting the missing recording");
    CHECK_THAT(editor.statusText().toStdString(), ContainsSubstring("The take is unchanged"));
    CHECK(serializeProject(project, 0.0, false) == edited);
    Job record;
    REQUIRE(JobQueue::getSharedJobQueue().getJob(editor.transientJobId(), record));
    CHECK(record.status == JobStatus::Failed);
}

// HIDDEN (run by tag "[.f48-snapshot]" only): paints the editor, mid-edit, in every
// Finish into PNGs under %TEMP%/ToccoTest_F48s2/snapshots, so a person or a session
// can LOOK at what was drawn -- a passing bounds check has never rendered anything.
TEST_CASE("F48 s2 snapshot: the Timing editor painted in every finish", "[.f48-snapshot]") {
    juce::ScopedJuceInitialiser_GUI gui;
    const auto folder = caseFolder("snapshots");
    const auto wav = folder.getChildFile("take.wav");
    REQUIRE(writeWav(wav, makeClickTake(kClicks)));
    ProjectState project = openedProjectOverTake(wav);
    project.tracks[0].regions[0].name = "Late guitar take";
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<AddTimingAnchorCommand>("rgn_1", "", 1.00, 2.0, true), project));
    auto engineOwner = TestFixtures::makeEngine();
    for (int finish = 0; finish < 5; ++finish) {
        MetalLookAndFeel lnf;
        lnf.setFinish(static_cast<FinishId>(finish));
        TimingEditorComponent editor(project, *engineOwner, stack, nullptr);
        editor.setLookAndFeel(&lnf);
        openAndDetect(editor, "rgn_1");
        editor.setBounds(0, 0, 1180, 560);
        const auto down = bodyPoint(editor, 1.1);
        editor.mouseDown(mouseAt(editor, down, down)); // select the late click: its readout is on screen
        editor.mouseUp(mouseAt(editor, down, down, {}));
        const auto image = editor.createComponentSnapshot(editor.getLocalBounds());
        const auto png = folder.getChildFile("timing_editor_" + juce::String(finishFor(static_cast<FinishId>(finish)).name).removeCharacters(" ") + ".png");
        png.deleteFile();
        juce::FileOutputStream out(png);
        REQUIRE(juce::PNGImageFormat().writeImageToStream(image, out));
        editor.setLookAndFeel(nullptr);
    }
}

TEST_CASE("F48 s2: the Timing editor opens from the File menu and from a double-click, with every control visible at 800x600 and 1280x720", "[f48][sitting2]") {
    const auto wav = caseFolder("bounds").getChildFile("take.wav");
    REQUIRE(writeWav(wav, makeClickTake(kClicks)));
    for (const auto size : {juce::Point<int>(800, 600), juce::Point<int>(1280, 720)}) {
        INFO("window " << size.x << "x" << size.y);
        ProjectState project = openedProjectOverTake(wav);
        UndoStack stack;
        auto engineOwner = TestFixtures::makeEngine();
        auto main = TestFixtures::makeMainComponent(project, *engineOwner, stack, {.width = size.x, .height = size.y});
        // A real double-click on the region, beat 2 of its four, in the first track's row.
        float x = -1.0f;
        for (float probe = 0.0f; probe < static_cast<float>(size.x) && x < 0.0f; probe += 1.0f)
            if (main->getBeatForX(probe) >= 2.0) x = probe;
        REQUIRE(x > 0.0f);
        const juce::Point<float> onRegion(x, main->arrangeRowsTopY() + 19.0f);
        const auto now = juce::Time::getCurrentTime();
        main->mouseDoubleClick(juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), onRegion,
                                                juce::ModifierKeys::leftButtonModifier, 1.0f, 0, 0, 0, 0, main.get(), main.get(),
                                                now, onRegion, now, 2, false));
        auto* editor = main->getTimingEditorForTest();
        REQUIRE(editor != nullptr);
        CHECK(editor->isVisible());
        CHECK(editor->regionId() == "rgn_1");
        const auto area = editor->getBounds();
        CHECK(main->getLocalBounds().contains(area));
        CHECK(editor->waveformBounds().getWidth() >= 600);
        CHECK(editor->waveformBounds().getHeight() >= 150);
        CHECK(editor->readoutBounds().getHeight() >= 3 * 22);
        std::vector<juce::Rectangle<int>> placed;
        for (auto* control : std::initializer_list<juce::Component*>{&editor->detectButton(), &editor->sensitivitySlider(),
                 &editor->pinButton(), &editor->removeButton(), &editor->resetButton(), &editor->closeButton()}) {
            const auto b = control->getBounds();
            CHECK(b.getWidth() >= 60);
            CHECK(b.getHeight() >= 24);
            CHECK(editor->getLocalBounds().contains(b));
            for (const auto& other : placed) CHECK_FALSE(b.intersects(other));
            placed.push_back(b);
        }
        // Escape closes it; the File menu opens it again on the selected audio region.
        CHECK(editor->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)));
        CHECK_FALSE(editor->isVisible());
        main->invokeMenuActionForTest(0, AppMenuBarModel::kFileTimingEditor);
        CHECK(editor->isVisible());
        CHECK(editor->regionId() == "rgn_1");
        CHECK(main->menuActionIsWiredForTest(AppMenuBarModel::kFileTimingEditor));
        main->invokeMenuActionForTest(0, AppMenuBarModel::kFileTimingEditor);
        CHECK_FALSE(editor->isVisible());
    }
    wav.deleteFile();
}
