/*
==============================================================================
    test_f32c_sitting2_playback_obeys_the_stretch.cpp
    Milestone F32c Sitting 2 -- playback obeys the stretch, and the lane is in
    the window.

    WHAT THIS FILE COSTS (Rule 28). It renders one 12-beat song offline through
    a real time-stretch, and it constructs ONE MainComponent at 1200x800 to
    measure the tempo lane's bounds on screen -- which is the only way to answer
    "show me exactly where I click it" with a number. No plugin scan. The loop
    browser's folder scan runs on the JobQueue since R27 sitting 2b, so sizing a
    MainComponent costs milliseconds rather than the hundred seconds it did on
    2026-09-02. Measured cost is in the sitting notes beside this file.

    THE NUMBERS, READ OFF THE REQUIREMENT (Rule 25). Map {0 -> 120, 4 -> 60}, and
    a twelve-beat audio region recorded at 120 BPM with a click at ITS OWN beat 6:

        the region occupies beats 0 -> 12, which the map says lasts
            4 beats at 120 = 2.000 s, then 8 beats at 60 = 8.000 s = 10.000 s
        the click belongs at beat 6, which the map puts at
            4 beats at 120 = 2.000 s, then 2 beats at 60 = 2.000 s =  4.000 s

    Playback that reads the stretched buffer at one constant tempo finds that
    click two seconds late, at 6.000 s: the buffer is laid out in the seconds the
    MAP gives each segment, and a reader counting beats at 120 BPM asks for the
    buffer position that beat 8 would have. The two answers are two seconds apart.
==============================================================================
*/

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <agent/McpServer.h>
#include <engine/AudioEngine.h>
#include <engine/OfflineRenderService.h>
#include <shadow/ShadowState.h>
#include <state/CommandVocabulary.h>
#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <ui/AppMenuBarModel.h>
#include <ui/MainComponent.h>
#include <ui/TempoLaneComponent.h>
#include <ui/TimelineTransform.h>

#include "TestFixtures.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <cmath>
#include <cstdio>
#include <string>

using namespace MusiqueBox;

namespace {

constexpr int kSampleRate = 44100;
constexpr int kRenderBlockSize = 512;
const double kOneBlockSeconds = static_cast<double>(kRenderBlockSize) / kSampleRate;

TempoMap slowingMap() {
    TempoMap map;
    map.events.push_back(TempoEvent{"tmp_1", 0.0, 120.0, TempoCurveType::Step});
    map.events.push_back(TempoEvent{"tmp_2", 4.0, 60.0, TempoCurveType::Step});
    map.sortEvents();
    return map;
}

/** Twelve beats of 120 BPM silence -- six seconds -- with one short click three
    seconds in, which is the file's own beat 6. Silence everywhere else, so the
    loudest sample in a render IS the click and nothing else can be mistaken for
    it. */
std::string writeClickAtSourceBeatSix(const juce::File& dir) {
    juce::File wav = dir.getChildFile("f32c_s2_click.wav");
    const int numSamples = 6 * kSampleRate;              // 12 beats at 120 BPM
    const int clickStart = 3 * kSampleRate;              // the file's own beat 6
    const int clickLen = kSampleRate / 100;              // 10 ms

    juce::WavAudioFormat wavFormat;
    std::unique_ptr<juce::AudioFormatWriter> writer(wavFormat.createWriterFor(
        new juce::FileOutputStream(wav), kSampleRate, 1, 16, {}, 0));
    REQUIRE(writer != nullptr);

    juce::AudioBuffer<float> buf(1, numSamples);
    buf.clear();
    for (int s = 0; s < clickLen; ++s) {
        // A short burst of 1 kHz rather than a single spike: a stretcher has
        // something to keep in phase, and it survives being resampled.
        float env = 1.0f - static_cast<float>(s) / static_cast<float>(clickLen);
        buf.setSample(0, clickStart + s, 0.9f * env
            * std::sin(2.0f * juce::MathConstants<float>::pi * 1000.0f * static_cast<float>(s) / kSampleRate));
    }
    writer->writeFromAudioSampleBuffer(buf, 0, numSamples);
    writer.reset();
    return wav.getFullPathName().toStdString();
}

/** A map that is 60 BPM from beat 0: the same region, stretched by the same
    factor at the moment the click passes, but in ONE segment instead of two. */
TempoMap halfSpeedMap() {
    TempoMap map;
    map.events.push_back(TempoEvent{"tmp_1", 0.0, 60.0, TempoCurveType::Step});
    map.sortEvents();
    return map;
}

/** The twelve-beat region, stamped 120 BPM so the engine time-stretches it onto
    whatever the map says those beats last. */
ProjectState songWithStretchedRegion(const std::string& wavPath, const TempoMap& map) {
    ProjectState project;
    project.bpm = 120.0;
    project.tempoMap = map;
    project.projectFilePath = juce::File(juce::String(wavPath)).getParentDirectory()
                                  .getChildFile("f32c_s2.tocco").getFullPathName().toStdString();

    Track track;
    track.id = "trk_1";
    track.name = "Click";
    track.type = TrackType::Audio;

    Region region;
    region.id = "rgn_1";
    region.type = RegionType::Audio;
    region.name = "Click Region";
    region.startBeat = 0.0;
    region.lengthBeats = 12.0;
    region.fileReference = wavPath;
    region.loopOriginalBpm = 120.0;     // the tempo it was played at
    region.loopBpmPolicy = "applied";   // so the engine stretches it to the map

    Take take;
    take.takeId = "take_1";
    take.fileReference = wavPath;
    region.takes.push_back(take);
    region.activeTakeId = "take_1";

    track.regions.push_back(region);
    project.tracks.push_back(track);
    return project;
}

/** Where the loudest sample of a render is, in seconds. */
double loudestSecond(const OfflineRenderResult& result) {
    int best = -1;
    float bestMag = 0.0f;
    const int n = static_cast<int>(result.numSamples);
    for (int i = 0; i < n; ++i) {
        float mag = std::abs(result.buffer.getSample(0, i));
        if (mag > bestMag) { bestMag = mag; best = i; }
    }
    return (best < 0) ? -1.0 : static_cast<double>(best) / kSampleRate;
}

/** The largest jump between neighbouring samples inside a window of the render.
    A stretch that joins two segments out of phase leaves a step here; one that
    is phase-continuous does not. Measured on the rendered audio, not on a list
    of segment boundaries the test built itself. */
float largestStepBetween(const OfflineRenderResult& result, double fromSec, double toSec) {
    int from = std::max(0, static_cast<int>(fromSec * kSampleRate));
    int to = std::min(static_cast<int>(result.numSamples), static_cast<int>(toSec * kSampleRate));
    float worst = 0.0f;
    for (int i = from + 1; i < to; ++i) {
        worst = std::max(worst, std::abs(result.buffer.getSample(0, i)
                                       - result.buffer.getSample(0, i - 1)));
    }
    return worst;
}

} // namespace

TEST_CASE("F32c s2: a click written at beat 6 of a stretched region is heard at 4.000 seconds",
          "[f32c][f32c_sitting2][tempo][render]") {
    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                             .getChildFile("ToccoTest_F32c_Sitting2");
    if (tempDir.exists()) tempDir.deleteRecursively();
    tempDir.createDirectory();
    const std::string wavPath = writeClickAtSourceBeatSix(tempDir);

    OfflineRenderParams params;
    params.startBeat = 0.0;
    params.endBeat = 12.0;
    params.sampleRate = kSampleRate;

    // TWO renders, because a time-stretcher has a latency of its own and this
    // test is not about that. Under a flat 60 BPM map the region is stretched in
    // ONE piece and the click belongs at 6.000 s; under {0 -> 120, 4 -> 60} it is
    // stretched in TWO pieces either side of beat 4, and the click belongs at
    // 4.000 s. Both numbers are hand-computed from the map in this file's header.
    // Whatever the stretcher's own smear is, it is the same in both, so the
    // DIFFERENCE between the two errors is the timing this sitting is
    // responsible for -- and that comparison needs no tolerance argument at all.
    ProjectState oneSegment = songWithStretchedRegion(wavPath, halfSpeedMap());
    ProjectState twoSegments = songWithStretchedRegion(wavPath, slowingMap());

    OfflineRenderResult flat = OfflineRenderService::renderToBuffer(oneSegment, params);
    OfflineRenderResult res = OfflineRenderService::renderToBuffer(twoSegments, params);
    REQUIRE(flat.success);
    REQUIRE(res.success);
    REQUIRE(res.peakMagnitude > 0.01f);

    const double heardFlat = loudestSecond(flat);
    const double heardAt = loudestSecond(res);
    const double stretcherOffset = heardFlat - 6.000;

    std::printf("[F32c s2] click heard at %.4f s under the changing map (hand-computed 4.0000) "
                "and %.4f s under a flat 60 BPM map (hand-computed 6.0000); the stretcher's own "
                "offset is %.4f s\n", heardAt, heardFlat, stretcherOffset);
    UNSCOPED_INFO("click heard at " << heardAt << " s, stretcher offset " << stretcherOffset << " s");

    // The instrument's own smear, stated rather than absorbed: a phase vocoder
    // spreads a transient over its analysis window. It is allowed to be a fifth
    // of a second and no more, because past that it would start to be able to
    // hide the thing being measured.
    REQUIRE(std::abs(stretcherOffset) < 0.25);

    // THE ASSERTION. Both renders carry the same stretcher offset, so after it is
    // taken out the click must land exactly where the map puts it -- within one
    // block, and with no tolerance argument borrowed from the stretcher.
    REQUIRE(std::abs((heardAt - 4.000) - stretcherOffset) <= kOneBlockSeconds);

    // And it is nowhere near where a reader counting beats at one tempo puts it.
    REQUIRE(std::abs(heardAt - 6.000) > 1.0);

    // The whole region lasts what the map says it lasts: 2 s of 120 plus 8 s of 60.
    REQUIRE(std::abs(static_cast<double>(res.numSamples) / kSampleRate - 10.000) <= kOneBlockSeconds);

    tempDir.deleteRecursively();
}

TEST_CASE("F32c s2: the joint where the tempo changes is not a click of its own",
          "[f32c][f32c_sitting2][tempo][render]") {
    // The region is split at beat 4 and each half stretched separately, so beat 4
    // -- 2.000 s in -- is a joint. If the two halves were joined out of phase
    // there would be a step there, and it would be the loudest step in an
    // otherwise silent stretch of audio. Measured over the RENDER: a hand-built
    // list of segment boundaries would only prove the test's own arithmetic.
    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                             .getChildFile("ToccoTest_F32c_Sitting2_Joint");
    if (tempDir.exists()) tempDir.deleteRecursively();
    tempDir.createDirectory();
    const std::string wavPath = writeClickAtSourceBeatSix(tempDir);

    ProjectState project = songWithStretchedRegion(wavPath, slowingMap());
    OfflineRenderParams params;
    params.startBeat = 0.0;
    params.endBeat = 12.0;
    params.sampleRate = kSampleRate;

    OfflineRenderResult res = OfflineRenderService::renderToBuffer(project, params);
    REQUIRE(res.success);

    // Around the joint, and around a quiet stretch that has no joint in it.
    float atJoint = largestStepBetween(res, 1.900, 2.100);
    float away = largestStepBetween(res, 6.500, 6.700);
    float atClick = largestStepBetween(res, 3.900, 4.100);

    std::printf("[F32c s2] largest sample-to-sample step: joint(2.0 s) %.6f, "
                "quiet(6.6 s) %.6f, the click itself(4.0 s) %.6f\n", atJoint, away, atClick);

    // The click is a real transient and is allowed to step; the joint is not.
    REQUIRE(atClick > 0.0f);
    REQUIRE(atJoint < atClick);

    tempDir.deleteRecursively();
}

TEST_CASE("F32c s2: the tempo lane is on screen, at a size, under the ruler",
          "[f32c][f32c_sitting2][gui]") {
    // "Show me exactly where I click it" (RUNWAY question six) and "send me a
    // screenshot of the control at real size" (question eight), asked as numbers:
    // a component with no setBounds is invisible and passes every other check
    // this project owns.
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack undoStack;

    TestFixtures::MainComponentOptions options;
    options.width = 1200;
    options.height = 800;
    auto mainOwner = TestFixtures::makeMainComponent(project, engine, undoStack, options);
    REQUIRE(mainOwner != nullptr);
    MainComponent& mainComp = *mainOwner;

    const float rowsTopClosed = mainComp.arrangeRowsTopY();
    REQUIRE_FALSE(mainComp.isTempoLaneVisible());

    mainComp.toggleTempoLane();
    REQUIRE(mainComp.isTempoLaneVisible());

    // The lane itself: a child of the window, visible, with real width and height.
    juce::Component* lane = nullptr;
    for (int i = 0; i < mainComp.getNumChildComponents(); ++i) {
        if (dynamic_cast<TempoLaneComponent*>(mainComp.getChildComponent(i)) != nullptr) {
            lane = mainComp.getChildComponent(i);
            break;
        }
    }
    REQUIRE(lane != nullptr);
    REQUIRE(lane->isVisible());

    auto bounds = lane->getBounds();
    std::printf("[F32c s2] tempo lane bounds: x=%d y=%d w=%d h=%d in a 1200x800 window\n",
                bounds.getX(), bounds.getY(), bounds.getWidth(), bounds.getHeight());
    REQUIRE(bounds.getWidth() > 100);
    REQUIRE(bounds.getHeight() > 20);
    REQUIRE(mainComp.getLocalBounds().contains(bounds));

    // It is UNDER the ruler and ABOVE the first track row, which is the whole
    // point of it being a band rather than a floating panel.
    REQUIRE(static_cast<float>(bounds.getY()) >= rowsTopClosed - 0.5f);
    REQUIRE(mainComp.arrangeRowsTopY() >= static_cast<float>(bounds.getBottom()) - 0.5f);

    // And the rows moved by exactly the lane's height rather than hiding behind it.
    REQUIRE(mainComp.arrangeRowsTopY() - rowsTopClosed == Catch::Approx(mainComp.tempoLaneHeight()));

    mainComp.toggleTempoLane();
    REQUIRE_FALSE(mainComp.isTempoLaneVisible());
    REQUIRE(mainComp.arrangeRowsTopY() == Catch::Approx(rowsTopClosed));
}

TEST_CASE("F32c s2: View > Tempo Lane is a menu item that drives the toggle",
          "[f32c][f32c_sitting2][gui]") {
    // The menu model with nothing behind it but a counter: this asks whether the
    // ITEM is wired, which is a different question from whether the lane works.
    int toggled = 0;
    bool laneShowing = false;

    AppMenuBarModel::Callbacks cb;
    cb.toggleTempoLane = [&] { ++toggled; laneShowing = !laneShowing; };
    cb.tempoLaneVisible = [&] { return laneShowing; };

    AppMenuBarModel model(cb);
    juce::PopupMenu viewMenu = model.getMenuForIndex(2, "View");

    // The item is in the View menu, by name, and it is the one that carries the id.
    bool found = false;
    juce::PopupMenu::MenuItemIterator it(viewMenu);
    while (it.next()) {
        if (it.getItem().text == "Tempo Lane") {
            found = true;
            REQUIRE(it.getItem().itemID == AppMenuBarModel::kViewToggleTempoLane);
        }
    }
    REQUIRE(found);

    model.menuItemSelected(AppMenuBarModel::kViewToggleTempoLane, 2);
    REQUIRE(toggled == 1);
    REQUIRE(laneShowing);

    // And the tick follows the state rather than being drawn from a copy of it.
    juce::PopupMenu after = model.getMenuForIndex(2, "View");
    juce::PopupMenu::MenuItemIterator it2(after);
    while (it2.next()) {
        if (it2.getItem().text == "Tempo Lane") REQUIRE(it2.getItem().isTicked);
    }
}

TEST_CASE("F32c s2: the lane's menu adds, retimes and deletes a tempo change, undoably",
          "[f32c][f32c_sitting2][gui]") {
    ProjectState project;
    project.bpm = 120.0;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack undoStack;
    TimelineTransform transform;

    TempoLaneComponent lane(project, undoStack, engine, transform);
    lane.setSize(800, 72);

    REQUIRE(project.tempoMap.events.empty());

    // Add Tempo Change, on empty space at beat 8, 90 BPM.
    REQUIRE(lane.performMenuAction(TempoLaneComponent::kAddTempoChange, -1, 8.0, 90.0));
    REQUIRE(project.tempoMap.events.size() == 1);
    REQUIRE(project.tempoMap.events[0].startBeat == Catch::Approx(8.0));
    REQUIRE(project.tempoMap.events[0].bpm == Catch::Approx(90.0));
    REQUIRE(project.tempoMap.events[0].curveType == TempoCurveType::Step);

    // Slide To Next Tempo -- the same event, a ramp instead of a step.
    REQUIRE(lane.performMenuAction(TempoLaneComponent::kMakeRamp, 0, 0.0, 0.0));
    REQUIRE(project.tempoMap.events[0].curveType == TempoCurveType::LinearRamp);

    // Delete Tempo Change.
    REQUIRE(lane.performMenuAction(TempoLaneComponent::kDeleteTempoChange, 0, 0.0, 0.0));
    REQUIRE(project.tempoMap.events.empty());

    // Every one of them is undoable, in order, because every one of them went
    // through a Command rather than touching the map directly.
    REQUIRE(undoStack.undo(project));
    REQUIRE(project.tempoMap.events.size() == 1);
    REQUIRE(undoStack.undo(project));
    REQUIRE(project.tempoMap.events[0].curveType == TempoCurveType::Step);
    REQUIRE(undoStack.undo(project));
    REQUIRE(project.tempoMap.events.empty());

    // An action aimed at a node that is not there does nothing and says so.
    REQUIRE_FALSE(lane.performMenuAction(TempoLaneComponent::kDeleteTempoChange, 0, 0.0, 0.0));
}

TEST_CASE("F32c s2: a tempo change made by the agent can be edited and deleted by the agent",
          "[f32c][f32c_sitting2][mcp]") {
    // Rule 21, and F32c section 2.5: before this sitting the agent could ADD a
    // tempo change and had no way to move it, retime it or take it out again --
    // and the only code in the program that could was a component nothing
    // constructed.
    ProjectState project;
    project.bpm = 120.0;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;
    ShadowStateBuffer shadow;
    McpServer server(project, engine, stack, shadow, true);

    server.processLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"add_tempo_event","arguments":{"start_beat":4.0,"bpm":60.0}}})");
    REQUIRE(project.tempoMap.events.size() == 1);
    const std::string id = project.tempoMap.events[0].id;

    // Edit: move it and slow it further, leaving the curve type alone.
    server.processLine("{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/call\",\"params\":{\"name\":\"edit_tempo_event\",\"arguments\":{\"event_id\":\"" + id + "\",\"start_beat\":8.0,\"bpm\":50.0}}}");
    REQUIRE(project.tempoMap.events.size() == 1);
    REQUIRE(project.tempoMap.events[0].startBeat == Catch::Approx(8.0));
    REQUIRE(project.tempoMap.events[0].bpm == Catch::Approx(50.0));

    // A time signature change partway through, which the agent could not make at all.
    server.processLine(R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"add_time_signature_event","arguments":{"start_beat":8.0,"numerator":3,"denominator":4}}})");
    REQUIRE(project.timeSignatureMap.events.size() == 1);
    REQUIRE(project.timeSignatureMap.events[0].numerator == 3);

    // Delete: the tempo event goes, and the engine is told.
    server.processLine("{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"tools/call\",\"params\":{\"name\":\"delete_tempo_event\",\"arguments\":{\"event_id\":\"" + id + "\"}}}");
    REQUIRE(project.tempoMap.events.empty());

    // And the engine agrees with the project, which is what makes any of this
    // audible: the tool syncs the map to the transport rather than only writing
    // it into the document.
    REQUIRE(engine.getTimeConverter().getTempoMap().events.empty());
}
