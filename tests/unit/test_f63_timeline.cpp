/** F63 domain and GUI fixtures; large engines and MainComponent stay on the heap.
 * One temporary six-second WAV and four six-second renders supplement pure tests.
 * Expected landmarks are manually calculated from bars and seconds.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <state/CommandVocabulary.h>
#include <state/SectionCommands.h>
#include <state/CapturedTakeClock.h>
#include <engine/RegionStretchPlan.h>
#include <ui/TranspositionLaneComponent.h>
#include <ui/MainComponent.h>
#include <agent/McpServer.h>
#include <shadow/ShadowStateBuffer.h>
#include "TestFixtures.h"
#include "DeleteAtExit.h"
#include <limits>
#include <iostream>
using namespace MusiqueBox;

TEST_CASE("F63 twelve bars last thirty-two seconds then meter changes", "[f63]") {
    TempoMap tempo;
    tempo.events = {{"a", 0, 120}, {"b", 32, 60}};
    TimeSignatureMap meter;
    meter.events = {{"a", 0, 4, 4}, {"b", 48, 3, 4}};
    REQUIRE(tempo.beatsToSeconds(32) == Catch::Approx(16));
    REQUIRE(tempo.beatsToSeconds(48) == Catch::Approx(32));
    REQUIRE(tempo.beatsToSeconds(54) == Catch::Approx(38));
    REQUIRE(meter.beatForBar(13) == 48);
    REQUIRE(meter.beatForBar(14) == 51);
    REQUIRE(meter.barAtBeat(54).bar == 15);
    REQUIRE(tempo.advanceSeconds(-4, 2) == Catch::Approx(0));
    REQUIRE(tempo.samplesToBeats(1536000, 48000) == Catch::Approx(48));
    TempoTable table; table.tempo = tempo; table.build();
    REQUIRE(table.beatsToSecondsSpan(-.02, 0, 120) == Catch::Approx(.01));
    REQUIRE(table.beatsToSecondsSpan(-4, 1, 120) == Catch::Approx(2.5));
    tempo.events = {{"a", 0, 60, TempoCurveType::LinearRamp}, {"b", 4, 120}};
    REQUIRE(tempo.beatsToSeconds(4) == Catch::Approx(2.772588722239781));
    meter.events = {{"late", 8, 3, 4}};
    REQUIRE(meter.valueAtBeat(0).numerator == 4);
    REQUIRE(meter.valueAtBeat(8).numerator == 3);
}

TEST_CASE("F63 event persistence migration and section boundary ownership", "[f63]") {
    ProjectState project;
    project.sections = {{"a", "A", 0, 8}, {"b", "B", 8, 8}, {"c", "C", 16, 8}};
    project.transpositionMap.events = {{"zero", 0, 0}, {"up", 8, 2}, {"back", 16, 0}};
    Track fixed; fixed.id = "fixed"; fixed.followProjectTranspose = false;
    project.tracks.push_back(fixed);
    ProjectState loaded;
    REQUIRE(deserializeProject(serializeProject(project, 0, false), loaded));
    REQUIRE(loaded.transpositionMap.events.size() == 3);
    REQUIRE_FALSE(loaded.tracks[0].followProjectTranspose);
    ReorderSectionCommand move("b", "a", CrossingPolicy::KeepWithStart);
    REQUIRE(move.execute(loaded));
    REQUIRE(loaded.transpositionMap.valueAtBeat(0) == 2);
    REQUIRE(loaded.transpositionMap.valueAtBeat(8) == 0);
    REQUIRE(loaded.transpositionMap.valueAtBeat(16) == 0);
    REQUIRE(move.undo(loaded));
    REQUIRE(loaded.transpositionMap.valueAtBeat(8) == 2);
    auto legacy = juce::JSON::parse(juce::String(serializeProject(project, 0, false)));
    auto* meta = legacy.getProperty("project_metadata", {}).getDynamicObject();
    REQUIRE(meta);
    meta->removeProperty("transposition_map"); meta->setProperty("project_transpose", -3);
    REQUIRE(deserializeProject(juce::JSON::toString(legacy).toStdString(), loaded));
    REQUIRE(loaded.transpositionMap.events.size() == 1);
    REQUIRE(loaded.transpositionMap.valueAtBeat(0) == -3);
}

namespace {
double f63Frequency(const juce::AudioBuffer<float>& audio, int start, int end) {
    double first = 0, last = 0;
    int count = 0;
    for (int i = start + 1; i < end; ++i) {
        const double a = audio.getSample(0, i - 1), b = audio.getSample(0, i);
        if (a <= 0 && b > 0) {
            last = i - 1 - a / (b - a);
            if (count++ == 0) first = last;
        }
    }
    REQUIRE(count > 50);
    return 44100.0 * (count - 1) / (last - first);
}
}

TEST_CASE("F63 prepared audio changes at beat eight and fixed pitch stays exact", "[f63]") {
    juce::ScopedJuceInitialiser_GUI gui;
    const auto root = TestTempDirs::deleteAtExit(juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getChildFile("tocco-f63-" + juce::Uuid().toString()));
    REQUIRE(root.createDirectory());
    juce::AudioBuffer<float> tone(1, 264600);
    for (int i = 0; i < tone.getNumSamples(); ++i)
        tone.setSample(0, i, static_cast<float>(0.2 * std::sin(2 * juce::MathConstants<double>::pi * 440 * i / 44100)));
    const auto wav = root.getChildFile("tone.wav");
    juce::WavAudioFormat format;
    std::unique_ptr<juce::AudioFormatWriter> writer(format.createWriterFor(wav.createOutputStream().release(), 44100, 1, 24, {}, 0));
    REQUIRE(writer); REQUIRE(writer->writeFromAudioSampleBuffer(tone, 0, tone.getNumSamples())); writer.reset();
    ProjectState song;
    song.projectFilePath = root.getChildFile("song.tocco").getFullPathName().toStdString();
    song.sandboxProjectRoot = root.getFullPathName().toStdString();
    Track track; track.id = "tone"; track.type = TrackType::Audio;
    Region region; region.id = "region"; region.type = RegionType::Audio; region.lengthBeats = 12;
    region.fileReference = wav.getFullPathName().toStdString();
    track.regions.push_back(region); song.tracks.push_back(track);
    song.transpositionMap.events = {{"change", 8, 2}};
    OfflineRenderParams params; params.endBeat = 12; params.includeMasterChain = false;
    const auto shifted = OfflineRenderService::renderToBuffer(song, params);
    INFO(shifted.errorMessage); REQUIRE(shifted.success); REQUIRE(shifted.numSamples == 264600);
    REQUIRE(f63Frequency(shifted.buffer, 44100, 88200) == Catch::Approx(440).margin(0.5));
    REQUIRE(f63Frequency(shifted.buffer, 198450, 242550) == Catch::Approx(493.883301).margin(0.5));
    song.tracks[0].regions[0].loopEnabled = true;
    song.tracks[0].regions[0].loopLengthBeats = 4;
    const auto repeated = OfflineRenderService::renderToBuffer(song, params);
    INFO(repeated.errorMessage); REQUIRE(repeated.success);
    REQUIRE(f63Frequency(repeated.buffer, 198450, 242550) == Catch::Approx(493.883301).margin(0.5));
    song.tracks[0].regions[0].loopEnabled = false;
    song.tracks[0].followProjectTranspose = false;
    const auto fixed = OfflineRenderService::renderToBuffer(song, params);
    REQUIRE(fixed.success);
    song.transpositionMap.events.clear();
    const auto original = OfflineRenderService::renderToBuffer(song, params);
    REQUIRE(original.success);
    REQUIRE(fixed.numSamples == original.numSamples);
    for (int c = 0; c < fixed.buffer.getNumChannels(); ++c)
        REQUIRE(std::memcmp(fixed.buffer.getReadPointer(c), original.buffer.getReadPointer(c), fixed.numSamples * sizeof(float)) == 0);
}

TEST_CASE("F63 lane and agent tools share Undo and absolute event semantics", "[f63]") {
    juce::ScopedJuceInitialiser_GUI gui;
    ProjectState song; Track track; track.id = "track"; song.tracks.push_back(track);
    UndoStack undo; TimelineTransform transform;
    TranspositionLaneComponent lane(song, undo, transform);
    lane.setBounds(280, 100, 800, 24);
    REQUIRE(lane.applyEvent(8, 2));
    REQUIRE(song.transpositionMap.valueAtBeat(8) == 2);
    REQUIRE(undo.undo(song)); REQUIRE(song.transpositionMap.events.empty());
    auto engine = TestFixtures::makeEngine(); ShadowStateBuffer shadow;
    McpServer server(song, *engine, undo, shadow, true);
    server.processLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"set_transposition_event","arguments":{"start_beat":8,"semitones":2}}})");
    REQUIRE(song.transpositionMap.valueAtBeat(8) == 2);
    server.processLine(R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"set_transposition_event","arguments":{"start_beat":9,"semitones":2.5}}})");
    server.processLine(R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"set_transposition_event","arguments":{"start_beat":"10","semitones":2}}})");
    REQUIRE(song.transpositionMap.events.size() == 1);
    REQUIRE(lane.setTrackFollow("track", false));
    REQUIRE_FALSE(song.tracks[0].followProjectTranspose);
    REQUIRE(undo.undo(song)); REQUIRE(song.tracks[0].followProjectTranspose);
    const auto image = lane.createComponentSnapshot(lane.getLocalBounds());
    REQUIRE(image.isValid()); REQUIRE(image.getWidth() == 800); REQUIRE(image.getHeight() == 24);
}

TEST_CASE("F63 score expands loops and follows song offsets without changing source", "[f63]") {
    ProjectState song; Track track; track.id = "track";
    Region region; region.id = "region"; region.type = RegionType::Midi;
    region.lengthBeats = 12; region.loopEnabled = true; region.loopLengthBeats = 4;
    MidiNote note; note.id = "note"; note.pitch = 69; note.lengthBeats = 1;
    region.midiNotes.push_back(note); track.regions.push_back(region); song.tracks.push_back(track);
    song.transpositionMap.events = {{"up", 8, 2}};
    std::string error;
    const auto xml = ScoreNotation::generate(song, "track", error);
    INFO(error); REQUIRE_FALSE(xml.empty());
    const auto document = juce::XmlDocument::parse(xml);
    REQUIRE(document); const auto* part = document->getChildByName("part"); REQUIRE(part);
    std::vector<std::string> pitches, ids;
    for (const auto* measure : part->getChildIterator())
        for (const auto* item : measure->getChildIterator())
            if (const auto* pitch = item->getChildByName("pitch")) {
                pitches.push_back(pitch->getChildByName("step")->getAllSubText().toStdString());
                ids.push_back(item->getStringAttribute("id").toStdString());
            }
    REQUIRE((pitches == std::vector<std::string>{"A", "A", "B"}));
    REQUIRE(ids[0] != ids[1]); REQUIRE(ids[1] != ids[2]);
    REQUIRE(song.tracks[0].regions[0].midiNotes[0].pitch == 69);
}

TEST_CASE("F63 MIDI timeline carries the thirty-two-second landmark and meter", "[f63]") {
    ProjectState song;
    song.tempoMap.events = {{"a", 0, 120}, {"b", 32, 60}};
    song.timeSignatureMap.events = {{"meter", 48, 3, 4}};
    auto events = midiTimeline(song);
    double seconds = 0, tick = 0, secondsPerQuarter = 0.5;
    for (const auto* event : events) {
        const auto& message = event->message;
        if (message.getTimeStamp() > 48 * 960) break;
        seconds += (message.getTimeStamp() - tick) / 960 * secondsPerQuarter;
        tick = message.getTimeStamp();
        if (message.isTempoMetaEvent()) secondsPerQuarter = message.getTempoSecondsPerQuarterNote();
    }
    seconds += (48 * 960 - tick) / 960 * secondsPerQuarter;
    REQUIRE(seconds == Catch::Approx(32).margin(1.0 / 48000));
    REQUIRE(events.getEventPointer(events.getNumEvents() - 1)->message.isTimeSignatureMetaEvent());
}

TEST_CASE("F63 rejects nonfinite edits and preserves Undo", "[f63]") {
    ProjectState project;
    AddTempoEventCommand invalid(std::numeric_limits<double>::quiet_NaN(), 120);
    REQUIRE_FALSE(invalid.execute(project));
    SetTranspositionEventCommand add(8, 2);
    REQUIRE(add.execute(project));
    REQUIRE(project.transpositionMap.valueAtBeat(7.999) == 0);
    REQUIRE(project.transpositionMap.valueAtBeat(8) == 2);
    REQUIRE(project.transpositionMap.valueAtBeat(0) == 0);
    REQUIRE(add.undo(project));
    REQUIRE(project.transpositionMap.events.empty());
    REQUIRE_FALSE(SetTranspositionEventCommand(8, 25).execute(project));
    REQUIRE(AddTempoEventCommand(0, 120).execute(project));
    REQUIRE_FALSE(AddTempoEventCommand(0, 60).execute(project));
    REQUIRE(project.tempoMap.events.size() == 1);
}

TEST_CASE("F63 pitch expansion refuses map and later loop edits without losing Undo", "[f63]") {
    ProjectState song; Track track; track.id = "track"; track.type = TrackType::Midi;
    Region region; region.id = "region"; region.type = RegionType::Midi; region.lengthBeats = 16;
    region.loopEnabled = true; region.loopLengthBeats = 0.000001;
    MidiNote note; note.id = "note"; note.lengthBeats = 1; region.midiNotes.push_back(note);
    track.regions.push_back(region); song.tracks.push_back(track);
    SetTranspositionEventCommand excessive(8, 2);
    REQUIRE_FALSE(excessive.execute(song)); REQUIRE(song.transpositionMap.events.empty());
    song.tracks[0].regions[0].loopLengthBeats = 4;
    UndoStack undo;
    REQUIRE(undo.executeCommand(std::make_unique<SetTranspositionEventCommand>(8, 2), song));
    REQUIRE_FALSE(undo.executeCommand(std::make_unique<SetRegionLoopCommand>("region", true, 0.000001), song));
    REQUIRE(song.tracks[0].regions[0].loopLengthBeats == 4);
    REQUIRE(song.transpositionMap.events.size() == 1);
    REQUIRE(undo.undo(song)); REQUIRE(song.transpositionMap.events.empty());
    REQUIRE(undo.redo(song)); REQUIRE(song.transpositionMap.valueAtBeat(8) == 2);
    auto invalid = song; invalid.tracks[0].regions[0].loopLengthBeats = 0.000001;
    std::string error; REQUIRE_FALSE(canonicalizeArrangementState(invalid, error));
    REQUIRE(error.find("1000000") != std::string::npos);
}

TEST_CASE("F63 frozen output bypasses offsets and frozen edits refuse", "[f63]") {
    ProjectState song; Track track; track.id = "frozen"; track.isFrozen = true;
    song.tracks.push_back(track); song.transpositionMap.events = {{"up", 8, 2}};
    AudioEngine::EngineAudioRegion region; region.trackId = "frozen"; region.lengthBeats = 12;
    compileAudioTransposition(song, region);
    REQUIRE(region.projectTransposeApplied); REQUIRE(region.transposeSemitones == 0); REQUIRE(region.pitchChanges.empty());
    SetTranspositionEventCommand event(8, 3);
    REQUIRE_FALSE(event.execute(song)); REQUIRE(event.getErrorMessage().find("Unfreeze") != std::string::npos);
    REQUIRE_FALSE(SetProjectTransposeCommand(3).execute(song));
    REQUIRE(song.transpositionMap.valueAtBeat(8) == 2);
}

TEST_CASE("F63 malformed maps and huge MIDI positions refuse without mutation", "[f63]") {
    ProjectState song; song.transpositionMap.events = {{"up", 8, 2}};
    auto json = juce::JSON::parse(juce::String(serializeProject(song, 0, false)));
    json["project_metadata"]["transposition_map"].getDynamicObject()->setProperty("version", "1");
    ProjectState loaded; loaded.projectTranspose = -2;
    REQUIRE_FALSE(deserializeProject(juce::JSON::toString(json).toStdString(), loaded));
    REQUIRE(loaded.projectTranspose == -2);
    REQUIRE_THROWS(midiTick(1e15));
    song.tempoMap.events = {{"a", 0, 120}, {"b", 0, 60}};
    auto duplicateJson = juce::JSON::parse(juce::String(serializeProject(song, 0, false)));
    REQUIRE_FALSE(deserializeProject(juce::JSON::toString(duplicateJson).toStdString(), loaded));
    REQUIRE(loaded.projectTranspose == -2);
    duplicateJson["project_metadata"].getDynamicObject()->removeProperty("transposition_map");
    REQUIRE(deserializeProject(juce::JSON::toString(duplicateJson).toStdString(), loaded));
    REQUIRE(loaded.tempoMap.events.size() == 1);
    REQUIRE(loaded.tempoMap.events.front().id == "b");
    REQUIRE(loaded.tempoMap.getBpmAtBeat(0, loaded.bpm) == 60);
}

TEST_CASE("F63 transposition lane is visible and aligned at both window sizes", "[f63][gui]") {
    juce::ScopedJuceInitialiser_GUI gui;
    for (const auto size : {juce::Point<int>{1280, 720}, juce::Point<int>{1920, 1080}}) {
        ProjectState song; song.transpositionMap.events = {{"initial", 0, 0}, {"up", 8, 2}, {"down", 16, -3}};
        UndoStack undo; auto engine = TestFixtures::makeEngine();
        auto ui = TestFixtures::makeMainComponent(song, *engine, undo);
        ui->getDeviceManager().removeAudioCallback(ui.get()); ui->setVisible(true); ui->setSize(size.x, size.y);
        ui->toggleTempoLane();
        TranspositionLaneComponent* lane = nullptr;
        for (auto* child : ui->getChildren()) if (auto* found = dynamic_cast<TranspositionLaneComponent*>(child)) lane = found;
        REQUIRE(lane); REQUIRE(lane->isVisible()); REQUIRE(lane->getHeight() == 24);
        REQUIRE(ui->getLocalBounds().contains(lane->getBounds()));
        REQUIRE(ui->arrangeRowsTopY() >= lane->getBottom());
        const auto root = juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp/f63-ui-" + juce::Uuid().toString());
        REQUIRE(root.createDirectory()); auto output = root.getChildFile("timeline.png").createOutputStream(); REQUIRE(output);
        REQUIRE(juce::PNGImageFormat().writeImageToStream(ui->createComponentSnapshot(ui->getLocalBounds()), *output));
        std::cout << "F63 GUI inspection: " << root.getFullPathName() << "\n";
    }
}

TEST_CASE("F63 sustained notes change at beat eight while drums stay original", "[f63]") {
    ProjectState project;
    Track pitched; pitched.id = "tone";
    Track drums; drums.id = "drums"; drums.type = TrackType::Drummer;
    project.tracks = {pitched, drums};
    project.transpositionMap.events = {{"change", 8, 2}};
    std::vector<EngineMidiNote> notes;
    compileNoteTransposition(project, {69, 0, 12, 0.8f, "tone", 17}, notes);
    REQUIRE(notes.size() == 2);
    REQUIRE(notes[0].pitch == 69);
    REQUIRE(notes[0].endBeat == 8);
    REQUIRE(notes[1].startBeat == 8);
    REQUIRE(notes[1].pitch == 71);
    REQUIRE(notes[1].pitchOffsetCents == 17);
    notes.clear();
    compileNoteTransposition(project, {36, 0, 12, 0.8f, "drums"}, notes);
    REQUIRE(notes.size() == 1);
    REQUIRE(notes[0].pitch == 36);
    project.tracks[0].followProjectTranspose = false;
    notes.clear();
    compileNoteTransposition(project, {69, 0, 12, 0.8f, "tone"}, notes);
    REQUIRE(notes.size() == 1);
    REQUIRE(notes[0].pitch == 69);
}

/** One-second callback fixture: 100 blocks, one impulse, bounded writer drain time. */
static void captureF63Second(ProjectState& song, AudioEngine& engine) {
    REQUIRE(ToggleRecordingCommand(engine).execute(song));
    juce::AudioBuffer<float> input(1, 480), output(2, 480); juce::MidiBuffer midi;
    for (int at = 0; at < 48000; at += 480) {
        input.clear(); if (at == 9600) input.setSample(0, 0, 1);
        engine.processBlock(input, output, midi);
        if ((at / 480) % 4 == 3) juce::Thread::sleep(2);
    }
    REQUIRE(engine.getDropoutCount() == 0);
    std::vector<AudioEngine::RecordedAudioFile> files;
    engine.stopAudioRecording(files); engine.setPlaying(false);
    REQUIRE(files.size() == 1);
    REQUIRE(CommitRecordingCommand({}, files, &engine).execute(song));
}

TEST_CASE("F63 admitted tempo edges capture serialize and reopen through the same domain", "[f63]") {
    for (const double bpm : {10.0, 1000.0}) {
        INFO("Admitted tempo " << bpm);
        const auto root = TestTempDirs::deleteAtExit(juce::File::getSpecialLocation(juce::File::tempDirectory)
            .getChildFile("tocco-f63-tempo-edge-" + juce::Uuid().toString()));
        REQUIRE(root.createDirectory());
        ProjectState song; song.projectFilePath = root.getChildFile("song.tocco").getFullPathName().toStdString();
        Track track; track.id = "capture"; track.type = TrackType::Audio; track.isArmed = true; track.inputChannel = 0;
        song.tracks.push_back(track); REQUIRE(AddTempoEventCommand(0, bpm).execute(song));
        auto engine = TestFixtures::makeEngine(); engine->prepareToPlay(48000, 480);
        engine->setTempoMap(song.tempoMap); engine->setDeviceLatency(0, 0);
        REQUIRE(syncEngineTracks(song, *engine)); captureF63Second(song, *engine);
        REQUIRE(song.tracks[0].regions.size() == 1);
        UndoStack undo; REQUIRE(SaveProjectCommand(song.projectFilePath, &undo).execute(song));
        ProjectState reopened; REQUIRE(LoadProjectCommand(song.projectFilePath).execute(reopened));
        const auto& clock = reopened.tracks[0].regions[0].takes[0].capturedTempoMap;
        REQUIRE(clock.events.size() == 2); REQUIRE(clock.events.front().bpm == bpm);
        REQUIRE(clock.beatsToSeconds(clock.events.back().startBeat) == Catch::Approx(1));
        REQUIRE(nativeSourceFrameAtBeat(reopened, reopened.tracks[0].regions[0], bpm / 300, 48000, 120) == Catch::Approx(9600));
    }
}

TEST_CASE("F63 persisted track opt-out rejects nonboolean values atomically", "[f63]") {
    ProjectState song; Track track; track.id = "fixed"; track.followProjectTranspose = false;
    song.tracks.push_back(track);
    ProjectState loaded; REQUIRE(deserializeProject(serializeProject(song, 0, false), loaded));
    REQUIRE_FALSE(loaded.tracks[0].followProjectTranspose);
    for (const auto& value : {juce::var("false"), juce::var(0), juce::var()}) {
        auto json = juce::JSON::parse(juce::String(serializeProject(song, 0, false)));
        json["tracks"].getArray()->getReference(0).getDynamicObject()->setProperty("follow_project_transpose", value);
        ProjectState unchanged; unchanged.projectTranspose = -2;
        REQUIRE_FALSE(deserializeProject(juce::JSON::toString(json).toStdString(), unchanged));
        REQUIRE(unchanged.projectTranspose == -2); REQUIRE(unchanged.tracks.empty());
    }
    auto legacy = juce::JSON::parse(juce::String(serializeProject(song, 0, false)));
    legacy["tracks"].getArray()->getReference(0).getDynamicObject()->removeProperty("follow_project_transpose");
    REQUIRE(deserializeProject(juce::JSON::toString(legacy).toStdString(), loaded));
    REQUIRE(loaded.tracks[0].followProjectTranspose);
}

TEST_CASE("F63 digital capture crosses tempo meter and pitch changes after count-in", "[f63]") {
    const auto root = TestTempDirs::deleteAtExit(juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getChildFile("tocco-f63-capture-" + juce::Uuid().toString()));
    REQUIRE(root.createDirectory());
    ProjectState song; song.projectFilePath = root.getChildFile("song.tocco").getFullPathName().toStdString();
    Track track; track.id = "capture"; track.type = TrackType::Audio; track.isArmed = true; track.inputChannel = 0;
    song.tracks.push_back(track); song.countInEnabled = true; song.countInBars = 1;
    song.tempoMap.events = {{"initial", 0, 120}, {"slow", 1, 60}};
    song.timeSignatureMap.events = {{"meter", 2, 3, 4}};
    song.transpositionMap.events = {{"up", 2, 2}};
    auto engine = TestFixtures::makeEngine(); engine->prepareToPlay(48000, 480);
    engine->setTempoMap(song.tempoMap); engine->setDeviceLatency(0, 0);
    REQUIRE(syncEngineTracks(song, *engine));
    REQUIRE(ToggleRecordingCommand(*engine).execute(song));
    REQUIRE(engine->getPlayheadBeats() == Catch::Approx(-4));
    juce::AudioBuffer<float> input(1, 480), output(2, 480); juce::MidiBuffer midi;
    for (int at = 0; at < 288000; at += 480) {
        input.clear(); if (at == 168000) input.setSample(0, 0, 1);
        engine->processBlock(input, output, midi);
        if ((at / 480) % 4 == 3) juce::Thread::sleep(2);
    }
    REQUIRE(engine->getDropoutCount() == 0);
    std::vector<AudioEngine::RecordedAudioFile> files; engine->stopAudioRecording(files); engine->setPlaying(false);
    REQUIRE(files.size() == 1); REQUIRE(files[0].startBeat == Catch::Approx(0));
    REQUIRE(CommitRecordingCommand({}, files, engine.get()).execute(song));
    REQUIRE(song.tracks[0].regions.size() == 1);
    REQUIRE(song.tracks[0].regions[0].lengthBeats == Catch::Approx(4.5).margin(.02));
    juce::WavAudioFormat format;
    std::unique_ptr<juce::AudioFormatReader> reader(format.createReaderFor(new juce::FileInputStream(juce::File(files[0].filePath)), true));
    REQUIRE(reader); juce::AudioBuffer<float> captured(1, static_cast<int>(reader->lengthInSamples));
    REQUIRE(reader->read(&captured, 0, captured.getNumSamples(), 0, true, false));
    int peak = 0;
    for (int i = 1; i < captured.getNumSamples(); ++i)
        if (std::abs(captured.getSample(0, i)) > std::abs(captured.getSample(0, peak))) peak = i;
    INFO("Captured impulse frame " << peak << "; file length " << captured.getNumSamples());
    REQUIRE(captured.getSample(0, 72000) == Catch::Approx(1).margin(.0001));
    ProjectState reopened; REQUIRE(deserializeProject(serializeProject(song, 0, false), reopened));
    REQUIRE(reopened.tracks[0].regions[0].activeTakeId == song.tracks[0].regions[0].activeTakeId);
    REQUIRE(reopened.transpositionMap.valueAtBeat(2) == 2);
    REQUIRE(reopened.tracks[0].regions[0].takes[0].capturedTempoMap.events.size() == 3);
    StretchRegionCommand stretch(reopened.tracks[0].regions[0].id, 0, 9);
    REQUIRE_FALSE(stretch.execute(reopened));
    REQUIRE(stretch.getErrorMessage().find("timing anchors") != std::string::npos);
    REQUIRE(reopened.tracks[0].regions[0].lengthBeats == Catch::Approx(4.5));
    REQUIRE(nativeSourceFrameAtBeat(reopened, reopened.tracks[0].regions[0], 2, 48000, 120) == Catch::Approx(72000));
    auto originalListen = reopened.tracks[0].regions[0].takes[0];
    originalListen.timingMap.anchors = {{"first", 0, 0, true}, {"last", 4, 4.5, false}};
    originalListen.timingListen = TimingListen::Original;
    REQUIRE(timingPlaybackFor(reopened.tracks[0].regions[0], originalListen, reopened).lengthBeats == Catch::Approx(4.5));
    auto malformed = juce::JSON::parse(juce::String(serializeProject(reopened, 0, false)));
    (*malformed["tracks"].getArray())[0]["regions"].getArray()->getReference(0)["takes"]
        .getArray()->getReference(0).getDynamicObject()->setProperty("captured_tempo_map", "true");
    ProjectState refused; refused.projectTranspose = -2;
    REQUIRE_FALSE(deserializeProject(juce::JSON::toString(malformed).toStdString(), refused));
    REQUIRE(refused.projectTranspose == -2);
    // The file loader supplies the location; it is deliberately not serialized.
    reopened.projectFilePath = song.projectFilePath;
    reopened.sandboxProjectRoot = root.getFullPathName().toStdString();
    reopened.tracks[0].followProjectTranspose = false;
    OfflineRenderParams params; params.endBeat = 4.5; params.sampleRate = 48000; params.includeMasterChain = false;
    const auto rendered = OfflineRenderService::renderToBuffer(reopened, params);
    INFO(rendered.errorMessage); REQUIRE(rendered.success); REQUIRE(rendered.numSamples == 192000);
    int renderedPeak = 0;
    for (int i = 1; i < rendered.numSamples; ++i)
        if (std::abs(rendered.buffer.getSample(0, i)) > std::abs(rendered.buffer.getSample(0, renderedPeak))) renderedPeak = i;
    INFO("Rendered capture impulse frame " << renderedPeak);
    REQUIRE(std::abs(rendered.buffer.getSample(0, renderedPeak)) > .1f);
    REQUIRE(renderedPeak == 72000);
    TrimRegionCommand trim(reopened.tracks[0].regions[0].id, 2, 4.5);
    REQUIRE(trim.execute(reopened));
    REQUIRE(nativeSourceFrameAtBeat(reopened, reopened.tracks[0].regions[0], 2, 48000, 120) == Catch::Approx(72000));
    const auto trimmed = OfflineRenderService::renderToBuffer(reopened, params);
    INFO(trimmed.errorMessage); REQUIRE(trimmed.success);
    REQUIRE(std::abs(trimmed.buffer.getSample(0, 72000)) > .1f);
    REQUIRE(trim.undo(reopened));
    // Moving the take preserves its input window, fitting all four source seconds.
    reopened.tracks[0].regions[0].startBeat = 8;
    reopened.tempoMap.events = {{"constant", 0, 120, TempoCurveType::Step}};
    const auto& clock = reopened.tracks[0].regions[0].takes[0].capturedTempoMap;
    const auto plan = planCapturedStretch(reopened.tempoMap, 120, 8, 4.5, clock, 0, 48000, 192000);
    int inputs = 0, outputs = 0;
    for (const auto& segment : plan.segments) { inputs += segment.first; outputs += segment.second; }
    REQUIRE(inputs == 192000); REQUIRE(outputs == 108000);
    REQUIRE(nativeSourceFrameAtBeat(reopened, reopened.tracks[0].regions[0], 10, 48000, 120) == Catch::Approx(72000));
    AudioEngine::EngineAudioRegion repeating;
    repeating.regionId = "capture"; repeating.trackId = "capture"; repeating.lengthBeats = 9;
    repeating.loopEnabled = true; repeating.loopLengthBeats = 4.5; repeating.capturedTempoMap = clock;
    std::vector<AudioEngine::EngineAudioRegion> cycles{repeating}; std::string why;
    REQUIRE(compileAudioTranspositionRegions(reopened, cycles, why)); REQUIRE(cycles.size() == 2);
    REQUIRE(cycles[1].startBeat == 4.5); REQUIRE_FALSE(cycles[1].loopEnabled);
    reopened.tracks[0].regions[0].loopEnabled = true;
    reopened.tracks[0].regions[0].loopLengthBeats = .0001;
    REQUIRE_FALSE(capturedCycleExpansionError(reopened).empty());
}

TEST_CASE("F63 captured ramps preserve their source clock and plan their interior", "[f63]") {
    ProjectState song; song.tempoMap.events = {{"ramp", 0, 120, TempoCurveType::LinearRamp}, {"end", 4, 60}};
    const double duration = song.tempoMap.beatsToSeconds(4);
    const auto clock = capturedTempoClock(song, 0, duration);
    REQUIRE(clock.beatsToSeconds(2) == Catch::Approx(song.tempoMap.beatsToSeconds(2)));
    const auto crop = capturedTempoClock(song, 1, song.tempoMap.beatsToSecondsSpan(1, 3));
    REQUIRE(crop.beatsToSeconds(1) == Catch::Approx(song.tempoMap.beatsToSecondsSpan(1, 2)));
    const int frames = int(std::round(duration * 48000));
    REQUIRE(planCapturedStretch(song.tempoMap, 120, 0, 4, clock, 0, 48000, frames).isNative(0));
    TempoMap constant; constant.events = {{"fit", 0, 240 / duration}};
    const auto moved = planCapturedStretch(constant, 120, 0, 4, clock, 0, 48000, frames);
    REQUIRE(moved.segments.size() > 2); REQUIRE_FALSE(moved.isNative(0));
    LoadGuard guard; auto malformed = serializeCaptureClock(clock);
    malformed.getArray()->getReference(1).getDynamicObject()->setProperty("start_beat", 0);
    deserializeCaptureClock(malformed, &guard); REQUIRE(guard.failed());
    for (const auto& value : {juce::var(0), juce::var(-10), juce::var("10"), juce::var(true)}) {
        LoadGuard invalid; auto badBpm = serializeCaptureClock(clock);
        badBpm.getArray()->getReference(0).getDynamicObject()->setProperty("bpm", value);
        deserializeCaptureClock(badBpm, &invalid); REQUIRE(invalid.failed());
    }
}

TEST_CASE("F63 song offsets preserve a declared thirteen-step tritave identity", "[f63]") {
    ProjectState song;
    song.tuningSystems.push_back({"ed3_13", "13-ED3", 3, 1, 13, {}, 220});
    const double originalHz = 220 * std::pow(3.0, 2.0 / 13);
    Track track; track.id = "tritave"; Region region; region.id = "line"; region.lengthBeats = 12;
    MidiNote note; note.id = "degree2"; note.lengthBeats = 12; note.pitch = 60;
    note.pitchOffsetCents = 1200 * std::log2(originalHz / 261.6255653005986);
    note.tuningSystemId = "ed3_13"; note.tuningDegree = 2;
    region.midiNotes.push_back(note); track.regions.push_back(region); song.tracks.push_back(track);
    REQUIRE(SetTranspositionEventCommand(8, 2).execute(song));
    ProjectState loaded; REQUIRE(deserializeProject(serializeProject(song, 0, false), loaded));
    REQUIRE(loaded.tuningSystems[0].periodNumerator == 3);
    REQUIRE(loaded.tuningSystems[0].degreeCount == 13);
    const auto& retained = loaded.tracks[0].regions[0].midiNotes[0];
    REQUIRE(retained.tuningSystemId == "ed3_13"); REQUIRE(retained.tuningDegree == 2);
    REQUIRE(retained.pitch == note.pitch); REQUIRE(retained.pitchOffsetCents == Catch::Approx(note.pitchOffsetCents).margin(1e-10));
    std::vector<EngineMidiNote> output;
    compileNoteTransposition(loaded, {retained.pitch, 0, 12, .8f, "tritave", retained.pitchOffsetCents}, output);
    REQUIRE(output.size() == 2);
    const double shiftedHz = 440 * std::pow(2.0, (output[1].pitch - 69) / 12.0 + output[1].pitchOffsetCents / 1200);
    REQUIRE(shiftedHz == Catch::Approx(originalHz * std::pow(2.0, 2.0 / 12)).margin(0.000001));
}
