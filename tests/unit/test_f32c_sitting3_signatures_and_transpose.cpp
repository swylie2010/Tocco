/*
==============================================================================
    test_f32c_sitting3_signatures_and_transpose.cpp
    Milestone F32c Sitting 3 -- time signature and transpose get controls, and
    the bar numbers on screen come from the same map the metronome accents from.

    WHAT THIS FILE COSTS (Rule 28). It renders two short MIDI passages offline
    and runs YIN pitch detection over them, constructs ONE MainComponent at
    1200x800 to measure the time-signature strip's bounds, and saves and loads
    one project file in the temp directory. No plugin scan, no loop folder.
    Measured cost is in the sitting notes beside this file.

    THE NUMBERS, READ OFF THE REQUIREMENT (Rule 25).

    BARS. 4/4 from the start, 3/4 from bar 3. Bar 3 begins at beat 8, so:

        bar 1 = beats  0 -> 4     4/4
        bar 2 = beats  4 -> 8     4/4
        bar 3 = beats  8 -> 11    3/4
        bar 4 = beats 11 -> 14    3/4
        bar 5 begins at beat 14   (8 beats of 4/4 plus 6 beats of 3/4)

    TRANSPOSE. Three semitones is a frequency ratio of 2^(3/12) = 1.189207. A4 at
    440 Hz becomes 523.25 Hz, which is C5. The assertion is on the SOUND, because
    `project.projectTranspose == 3` is what the F32 test asserted while no control
    in the program could set it.
==============================================================================
*/

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <agent/McpServer.h>
#include <engine/AudioEngine.h>
#include <engine/OfflineRenderService.h>
#include <engine/PitchAnalyzer.h>
#include <shadow/ShadowState.h>
#include <state/CommandVocabulary.h>
#include <state/StateModels.h>
#include <state/TempoMap.h>
#include <state/UndoStack.h>
#include <ui/AppMenuBarModel.h>
#include <ui/MainComponent.h>
#include <ui/TimeSignatureStripComponent.h>
#include <ui/TimelineTransform.h>

#include "TestFixtures.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace MusiqueBox;

namespace {

constexpr int kSampleRate = 44100;

/** 4/4 to start, 3/4 from beat 8 -- which is bar 3. */
TimeSignatureMap fourFourThenThreeFour() {
    TimeSignatureMap map;
    map.events.push_back(TimeSignatureEvent{"tse_1", 8.0, 3, 4});
    map.sortEvents();
    return map;
}

/** A song of one held MIDI note, so a pitch detector has something steady to
    measure. Four beats at 120 BPM is two seconds of it. */
ProjectState oneHeldNote(int pitch) {
    ProjectState project;
    project.bpm = 120.0;

    Track track;
    track.id = "trk_1";
    track.name = "Tone";
    track.type = TrackType::Midi;

    Region region;
    region.id = "rgn_1";
    region.type = RegionType::Midi;
    region.startBeat = 0.0;
    region.lengthBeats = 4.0;

    MidiNote note;
    note.id = "note_1";
    note.pitch = pitch;
    note.startBeat = 0.0;
    note.lengthBeats = 4.0;
    note.velocity = 1.0f;
    region.midiNotes.push_back(note);

    track.regions.push_back(region);
    project.tracks.push_back(track);
    return project;
}

/** Four seconds of a steady 440 Hz tone -- an A4 played by something that is not
    Tocco, so transposing it is a job for the stretcher rather than the synth. */
std::string writeA440(const juce::File& dir) {
    juce::File wav = dir.getChildFile("f32c_s3_a440.wav");
    const int numSamples = 4 * kSampleRate;
    juce::WavAudioFormat wavFormat;
    std::unique_ptr<juce::AudioFormatWriter> writer(wavFormat.createWriterFor(
        new juce::FileOutputStream(wav), kSampleRate, 1, 16, {}, 0));
    REQUIRE(writer != nullptr);
    juce::AudioBuffer<float> buf(1, numSamples);
    for (int i = 0; i < numSamples; ++i) {
        buf.setSample(0, i, 0.8f * std::sin(2.0f * juce::MathConstants<float>::pi * 440.0f
                                            * static_cast<float>(i) / kSampleRate));
    }
    writer->writeFromAudioSampleBuffer(buf, 0, numSamples);
    writer.reset();
    return wav.getFullPathName().toStdString();
}

/** Four beats of that tone as an audio region, stamped with the song's tempo so
    the engine puts it through the stretcher -- which is where the project's
    transpose is applied to audio. */
ProjectState oneAudioRegion(const std::string& wavPath) {
    ProjectState project;
    project.bpm = 120.0;
    project.projectFilePath = juce::File(juce::String(wavPath)).getParentDirectory()
                                  .getChildFile("f32c_s3.tocco").getFullPathName().toStdString();

    Track track;
    track.id = "trk_1";
    track.name = "Tone";
    track.type = TrackType::Audio;

    Region region;
    region.id = "rgn_1";
    region.type = RegionType::Audio;
    region.startBeat = 0.0;
    region.lengthBeats = 4.0;
    region.fileReference = wavPath;
    region.loopOriginalBpm = 120.0;
    region.loopBpmPolicy = "applied";

    Take take;
    take.takeId = "take_1";
    take.fileReference = wavPath;
    region.takes.push_back(take);
    region.activeTakeId = "take_1";

    track.regions.push_back(region);
    project.tracks.push_back(track);
    return project;
}

/** The median voiced fundamental of a render, in Hz. The median rather than the
    mean because the attack and the release of a note are not the note. */
double measuredFundamental(const OfflineRenderResult& res) {
    juce::AudioBuffer<float> mono(1, static_cast<int>(res.numSamples));
    mono.copyFrom(0, 0, res.buffer, 0, 0, static_cast<int>(res.numSamples));

    auto profile = PitchAnalyzer::analyzeBuffer(mono, kSampleRate, "rgn_1", "take_1");
    std::vector<double> voiced;
    for (const auto& f : profile.frames) {
        if (f.f0Hz > 0.0f && f.confidence >= 0.65f) voiced.push_back(static_cast<double>(f.f0Hz));
    }
    if (voiced.empty()) return -1.0;
    std::sort(voiced.begin(), voiced.end());
    return voiced[voiced.size() / 2];
}

} // namespace

TEST_CASE("F32c s3: bar 5 begins at beat 14 when the song turns to 3/4 at bar 3",
          "[f32c][f32c_sitting3][timesig]") {
    TimeSignatureMap map = fourFourThenThreeFour();

    // Read off the page, not out of the code (see the header).
    REQUIRE(map.beatForBar(1) == Catch::Approx(0.0));
    REQUIRE(map.beatForBar(2) == Catch::Approx(4.0));
    REQUIRE(map.beatForBar(3) == Catch::Approx(8.0));
    REQUIRE(map.beatForBar(4) == Catch::Approx(11.0));
    REQUIRE(map.beatForBar(5) == Catch::Approx(14.0));

    // And back the other way, which is the direction the ruler and the LCD ask in.
    REQUIRE(map.barAtBeat(0.0).bar == 1);
    REQUIRE(map.barAtBeat(7.999).bar == 2);
    REQUIRE(map.barAtBeat(8.0).bar == 3);
    REQUIRE(map.barAtBeat(11.0).bar == 4);
    REQUIRE(map.barAtBeat(14.0).bar == 5);
    REQUIRE(map.barAtBeat(14.0).beatInBar == Catch::Approx(0.0));
    REQUIRE(map.barAtBeat(14.0).numerator == 3);

    // The answer a bar counter that only knows one signature gives -- 4/4 all the
    // way -- is bar 4 at beat 14, and that is what the ruler drew until now.
    REQUIRE(static_cast<int>(14.0 / 4.0) + 1 == 4);

    // An empty map is a song in its own signature throughout, not a broken song.
    TimeSignatureMap empty;
    REQUIRE(empty.barAtBeat(14.0, 4, 4).bar == 4);
    REQUIRE(empty.beatForBar(5, 4, 4) == Catch::Approx(16.0));

    // 6/8 is two bars of three eighth-notes, which is three quarter-note beats a
    // bar, not six. A copy of this arithmetic that forgot the denominator would
    // pass every 4/4 test in the project.
    TimeSignatureMap sixEight;
    sixEight.events.push_back(TimeSignatureEvent{"tse_1", 0.0, 6, 8});
    REQUIRE(beatsPerBarFor(6, 8) == Catch::Approx(3.0));
    REQUIRE(sixEight.beatForBar(3) == Catch::Approx(6.0));
}

TEST_CASE("F32c s3: the bar labels the GUI writes come from the map",
          "[f32c][f32c_sitting3][timesig][gui]") {
    // gatherSvsOptions is the one bar-numbering path with a return value a test
    // can read; the ruler and the LCD call the same barAtBeat above. A region
    // that starts at beat 14 is in BAR 5 of this song and bar 4 of a 4/4 one.
    ProjectState project;
    project.bpm = 120.0;
    project.timeSignatureMap = fourFourThenThreeFour();

    Track track;
    track.id = "trk_1";
    track.name = "Part";
    track.type = TrackType::Midi;

    Region region;
    region.id = "rgn_1";
    region.name = "Chorus";
    region.type = RegionType::Midi;
    region.startBeat = 14.0;
    region.lengthBeats = 3.0;
    track.regions.push_back(region);
    project.tracks.push_back(track);

    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack undoStack;
    auto mainOwner = TestFixtures::makeMainComponent(project, engine, undoStack);
    REQUIRE(mainOwner != nullptr);

    std::vector<std::pair<std::string, std::string>> midiOptions;
    std::vector<std::string> audioTrackIds;
    juce::StringArray audioItems;
    mainOwner->gatherSvsOptions(midiOptions, audioTrackIds, audioItems);

    REQUIRE(midiOptions.size() == 1);
    std::printf("[F32c s3] region at beat 14 labelled: %s\n", midiOptions[0].first.c_str());
    REQUIRE(midiOptions[0].first.find("Bar 5") != std::string::npos);
    REQUIRE(midiOptions[0].first.find("Bar 4") == std::string::npos);
}

TEST_CASE("F32c s3: transposing the project by three semitones is heard, not just stored",
          "[f32c][f32c_sitting3][transpose][render]") {
    OfflineRenderParams params;
    params.startBeat = 0.0;
    params.endBeat = 4.0;
    params.sampleRate = kSampleRate;

    ProjectState plain = oneHeldNote(69);       // A4, 440 Hz
    ProjectState shifted = oneHeldNote(69);
    shifted.projectTranspose = 3;

    OfflineRenderResult plainRes = OfflineRenderService::renderToBuffer(plain, params);
    OfflineRenderResult shiftedRes = OfflineRenderService::renderToBuffer(shifted, params);
    REQUIRE(plainRes.success);
    REQUIRE(shiftedRes.success);

    const double f0Plain = measuredFundamental(plainRes);
    const double f0Shifted = measuredFundamental(shiftedRes);
    std::printf("[F32c s3] A4 rendered at %.2f Hz; transposed +3 it renders at %.2f Hz "
                "(ratio %.4f, and 2^(3/12) = 1.1892)\n",
                f0Plain, f0Shifted, f0Shifted / f0Plain);

    REQUIRE(f0Plain > 0.0);
    REQUIRE(f0Shifted > 0.0);

    // The note really is A4 to start with, or the ratio below would be a ratio
    // between two things nobody identified.
    REQUIRE(f0Plain == Catch::Approx(440.0).epsilon(0.02));

    // 1.189207 is 2^(3/12), computed from the requirement -- three semitones --
    // and not from anything the engine does. 2% is a semitone's twelfth part or
    // so, far tighter than the semitone the assertion is about.
    REQUIRE(f0Shifted / f0Plain == Catch::Approx(std::pow(2.0, 3.0 / 12.0)).epsilon(0.02));

    // AND THE AUDIO, which is a different code path: MIDI is transposed as it is
    // scheduled, a recording is transposed by the stretcher. F32c section 3 asks
    // for both, because a project transpose that moved only half the song would
    // be worse than one that moved none of it.
    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                             .getChildFile("ToccoTest_F32c_Sitting3_Audio");
    if (tempDir.exists()) tempDir.deleteRecursively();
    tempDir.createDirectory();
    const std::string wavPath = writeA440(tempDir);

    ProjectState audioPlain = oneAudioRegion(wavPath);
    ProjectState audioShifted = oneAudioRegion(wavPath);
    audioShifted.projectTranspose = 3;

    OfflineRenderResult apRes = OfflineRenderService::renderToBuffer(audioPlain, params);
    OfflineRenderResult asRes = OfflineRenderService::renderToBuffer(audioShifted, params);
    REQUIRE(apRes.success);
    REQUIRE(asRes.success);

    const double a0 = measuredFundamental(apRes);
    const double a3 = measuredFundamental(asRes);
    std::printf("[F32c s3] an A440 RECORDING renders at %.2f Hz; transposed +3 it renders at "
                "%.2f Hz (ratio %.4f)\n", a0, a3, a3 / a0);

    REQUIRE(a0 == Catch::Approx(440.0).epsilon(0.02));
    REQUIRE(a3 / a0 == Catch::Approx(std::pow(2.0, 3.0 / 12.0)).epsilon(0.03));

    tempDir.deleteRecursively();
}

TEST_CASE("F32c s3: a loaded project cannot mint an id one of its events already has",
          "[f32c][f32c_sitting3][ids]") {
    // The failure being defended against: two events with one id means every
    // later Edit and Delete silently retargets the wrong one, and nothing says so.
    // This goes through the same serialiser a save and an open go through.
    ProjectState project;
    project.bpm = 120.0;
    UndoStack stack;

    for (int i = 0; i < 3; ++i) {
        REQUIRE(stack.executeCommand(
            std::make_unique<AddTempoEventCommand>(4.0 * (i + 1), 100.0 + i), project));
    }
    REQUIRE(project.tempoMap.events.size() == 3);
    const std::string saved = serializeProject(project, 0.0, false);

    SECTION("an ordinary save and load keeps counting where it left off") {
        ProjectState loaded;
        std::string err;
        REQUIRE(deserializeProject(saved, loaded, &err));
        REQUIRE(loaded.tempoMap.events.size() == 3);

        UndoStack afterLoad;
        REQUIRE(afterLoad.executeCommand(std::make_unique<AddTempoEventCommand>(20.0, 88.0), loaded));

        std::vector<std::string> ids;
        for (const auto& ev : loaded.tempoMap.events) ids.push_back(ev.id);
        std::sort(ids.begin(), ids.end());
        REQUIRE(std::adjacent_find(ids.begin(), ids.end()) == ids.end());
    }

    SECTION("a file whose counter is behind its own events is repaired on load") {
        // What a project written before R22 sitting 3 looks like, and what a
        // hand-edited or merged file can look like today: three events called
        // te_1..te_3, and a counter saying the next one to mint is te_1.
        juce::String text(saved);
        REQUIRE(text.contains("next_tempo_event_id"));
        juce::String broken = text.replace("\"next_tempo_event_id\": 4", "\"next_tempo_event_id\": 1")
                                  .replace("\"next_tempo_event_id\":4", "\"next_tempo_event_id\":1");
        REQUIRE(broken != text);

        ProjectState loaded;
        std::string err;
        REQUIRE(deserializeProject(broken.toStdString(), loaded, &err));
        REQUIRE(loaded.tempoMap.events.size() == 3);

        UndoStack afterLoad;
        REQUIRE(afterLoad.executeCommand(std::make_unique<AddTempoEventCommand>(20.0, 88.0), loaded));
        REQUIRE(loaded.tempoMap.events.size() == 4);

        std::vector<std::string> ids;
        for (const auto& ev : loaded.tempoMap.events) ids.push_back(ev.id);
        std::sort(ids.begin(), ids.end());
        std::printf("[F32c s3] after loading a file whose counter said 1, the ids are:");
        for (const auto& id : ids) std::printf(" %s", id.c_str());
        std::printf("\n");
        REQUIRE(std::adjacent_find(ids.begin(), ids.end()) == ids.end());

        // And the repair is a raise, not a reset: the three loaded events keep the
        // ids they had, so nothing that referred to them by id is broken by it.
        REQUIRE(std::find(ids.begin(), ids.end(), std::string("te_1")) != ids.end());
        REQUIRE(std::find(ids.begin(), ids.end(), std::string("te_3")) != ids.end());
    }
}

TEST_CASE("F32c s3: the time-signature strip is on screen and creates events",
          "[f32c][f32c_sitting3][gui]") {
    ProjectState project;
    project.bpm = 120.0;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack undoStack;

    TestFixtures::MainComponentOptions options;
    options.width = 1200;
    options.height = 800;
    auto mainOwner = TestFixtures::makeMainComponent(project, engine, undoStack, options);
    REQUIRE(mainOwner != nullptr);
    MainComponent& mainComp = *mainOwner;

    mainComp.toggleTempoLane();

    TimeSignatureStripComponent* strip = nullptr;
    for (int i = 0; i < mainComp.getNumChildComponents(); ++i) {
        if (auto* s = dynamic_cast<TimeSignatureStripComponent*>(mainComp.getChildComponent(i))) {
            strip = s;
            break;
        }
    }
    REQUIRE(strip != nullptr);
    REQUIRE(strip->isVisible());

    auto bounds = strip->getBounds();
    std::printf("[F32c s3] time-signature strip bounds: x=%d y=%d w=%d h=%d\n",
                bounds.getX(), bounds.getY(), bounds.getWidth(), bounds.getHeight());
    REQUIRE(bounds.getWidth() > 100);
    REQUIRE(bounds.getHeight() >= 20);
    REQUIRE(mainComp.getLocalBounds().contains(bounds));

    // The strip's own action, the one behind the "Add Time Signature Change" row.
    REQUIRE(strip->applyTimeSignature(8.0, 3, 4));
    REQUIRE(project.timeSignatureMap.events.size() == 1);
    REQUIRE(project.timeSignatureMap.events[0].numerator == 3);
    REQUIRE(project.timeSignatureMap.barAtBeat(14.0).bar == 5);

    // And it refuses a signature nobody could play rather than writing it.
    REQUIRE_FALSE(strip->applyTimeSignature(12.0, 4, 7));
    REQUIRE_FALSE(strip->applyTimeSignature(12.0, 0, 4));
    REQUIRE(project.timeSignatureMap.events.size() == 1);

    REQUIRE(undoStack.undo(project));
    REQUIRE(project.timeSignatureMap.events.empty());
}

TEST_CASE("F32c s3: the agent can change the signature partway through, and transpose the song",
          "[f32c][f32c_sitting3][mcp]") {
    ProjectState project;
    project.bpm = 120.0;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;
    ShadowStateBuffer shadow;
    McpServer server(project, engine, stack, shadow, true);

    // set_time_signature with a beat makes an EVENT, which is what F32c s3.3 asks
    // for. It used to dispatch the scalar command whatever it was given.
    server.processLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"set_time_signature","arguments":{"numerator":3,"denominator":4,"start_beat":8.0}}})");
    REQUIRE(project.timeSignatureMap.events.size() == 1);
    REQUIRE(project.timeSignatureMap.events[0].startBeat == Catch::Approx(8.0));
    REQUIRE(project.timeSignatureMap.barAtBeat(14.0).bar == 5);

    // With no beat it is the signature the song begins in, and the two scalars
    // every surface that has not learned the map yet reads are set too.
    server.processLine(R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"set_time_signature","arguments":{"numerator":6,"denominator":8}}})");
    REQUIRE(project.timeSignatureNumerator == 6);
    REQUIRE(project.timeSignatureDenominator == 8);
    REQUIRE(project.timeSignatureMap.events.size() == 2);

    // Transpose, through the agent, reaching the engine.
    server.processLine(R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"set_project_transpose","arguments":{"semitones":3}}})");
    REQUIRE(project.projectTranspose == 3);

    // And out of range is refused rather than clamped: a song asked to move four
    // octaves is a mistake, and quietly moving it two is worse than saying no.
    server.processLine(R"({"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"set_project_transpose","arguments":{"semitones":48}}})");
    REQUIRE(project.projectTranspose == 3);
}

TEST_CASE("F32c s3: File > Transpose Project... is a menu item that drives the control",
          "[f32c][f32c_sitting3][gui]") {
    int called = 0;
    AppMenuBarModel::Callbacks cb;
    cb.transposeProject = [&] { ++called; };
    AppMenuBarModel model(cb);

    juce::PopupMenu fileMenu = model.getMenuForIndex(0, "File");
    bool found = false;
    juce::PopupMenu::MenuItemIterator it(fileMenu);
    while (it.next()) {
        if (it.getItem().text == "Transpose Project...") {
            found = true;
            REQUIRE(it.getItem().itemID == AppMenuBarModel::kFileTransposeProject);
        }
    }
    REQUIRE(found);

    model.menuItemSelected(AppMenuBarModel::kFileTransposeProject, 0);
    REQUIRE(called == 1);
}
