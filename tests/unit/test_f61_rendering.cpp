/** F61 independent timeline and failure oracles. No audio device is opened.
 * Renders short generated stereo buffers (at most 3.5 seconds per source),
 * writes private 2- and 3.5-second WAVs and constructs one timing editor with a
 * heap engine. Streaming completion has a 20-second wall-clock bound.
 * Expectations name seconds/samples directly, never reuse the production tempo
 * conversion for the expected positions. Render cost must be measured in notes.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <engine/TimingRenderer.h>
#include <engine/MediaAdmission.h>
#include <engine/AudioEngine.h>
#include <engine/DiskRender.h>
#include <engine/AllocationFaults.h>
#include <engine/OfflineRenderService.h>
#include <state/CommandVocabulary.h>
#include <state/TimingCommands.h>
#include <ui/TimingEditorComponent.h>
#include "TestFixtures.h"
#include <thread>
#include <cmath>

using namespace MusiqueBox;
using Catch::Matchers::ContainsSubstring;

namespace {
constexpr double rate = 48000;
/** A brief decaying pitched impulse, robust to a phase-vocoder's short window. */
void impulse(juce::AudioBuffer<float>& source, int at) {
    for (int n = 0; n < 1440; ++n) {
        const float value = static_cast<float>(.8 * std::exp(-120.0*n/rate)
            * std::sin(2*juce::MathConstants<double>::pi*1000*n/rate));
        source.setSample(0,at+n,value); source.setSample(1,at+n,value*.5f);
    }
}
/** Independent onset detector, fixed threshold and a 100 ms refractory window. */
std::vector<int> onsets(const juce::AudioBuffer<float>& buffer) {
    std::vector<int> result; int quiet = 4800;
    for (int i = 0; i < buffer.getNumSamples(); ++i) {
        if (std::abs(buffer.getSample(0,i)) > .15f) {
            if (quiet >= 4800) result.push_back(i);
            quiet = 0;
        } else ++quiet;
    }
    return result;
}

/** Read actual editor text and the production agent report, not a private getter. */
void checkPlaybackSurfaces(ProjectState& project, AudioEngine& engine, const std::string& id,
    const std::string& status, const std::string& preview, const std::string& words) {
    UndoStack undo; TimingEditorComponent editor(project,engine,undo,[] {}); editor.setRegion(id);
    const auto report = describeTiming(project,&engine,id,""); REQUIRE(report.ok);
    CHECK(report.json["playback_status"].toString().toStdString() == status);
    CHECK(report.json["playback_preview"].toString().toStdString() == preview);
    const auto message = report.json["playback_message"].toString();
    CHECK_THAT(message.toStdString(), ContainsSubstring(words));
    CHECK(editor.statusText().contains(message));
    CHECK_FALSE(editor.statusText().contains("exactly as recorded"));
}
}

TEST_CASE("F61: trimmed nonuniform impulses land across a tempo boundary", "[f61]") {
    auto source = std::make_shared<juce::AudioBuffer<float>>(2,168000); source->clear();
    for (int at : {36000,60000,96000}) impulse(*source,at);
    TempoMap tempo; tempo.events = {{"first",0,120,TempoCurveType::Step},
                                   {"second",8,60,TempoCurveType::Step}};
    // Deliberately off the ordinary tempo-fit grid: bypassing this map must fail.
    TimingMap map{0,168000,rate,{{"start",.5,0,true},{"A",.75,.6,true},
        {"B",1.25,1.4,true},{"C",2,3.1,true},{"end",3,4,true}}};
    auto frame = timingFrameWithMap(timingFrameFor(6,4,1,120,false,tempo,120),map);
    REQUIRE(validateTimingMap(map,frame,tempo,120).ok);
    TimingRenderRequest request; request.source = source; request.fileRate = rate;
    request.segments = buildTimingSegments(map,frame,tempo,120,rate);
    auto result = renderTimingMap(request);
    REQUIRE(result.buffer); CHECK(result.buffer->getNumSamples() == 144000);
    const auto actual = onsets(*result.buffer);
    REQUIRE(actual.size() == 3);
    const int expected[]{14400,33600,100800};
    for (size_t i = 0; i < actual.size(); ++i) {
        INFO("onset " << i << " actual " << actual[i] << " expected " << expected[i]);
        CHECK(std::abs(actual[i]-expected[i]) <= 240); // declared 5 ms, inherited F48 tolerance
    }
    for (int i = 0; i < result.buffer->getNumSamples(); i += 127)
        CHECK(std::abs(result.buffer->getSample(1,i)-.5f*result.buffer->getSample(0,i)) < .01f);

    const auto file = juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getChildFile("f61-cycle-" + juce::Uuid().toString() + ".wav");
    struct Cleanup { juce::File file; ~Cleanup() { file.deleteFile(); } } cleanup{file};
    { juce::WavAudioFormat wav;
      std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(new juce::FileOutputStream(file),rate,2,24,{},0));
      REQUIRE(writer); REQUIRE(writer->writeFromAudioSampleBuffer(*source,0,168000)); }
    ProjectState project; project.bpm = 120; project.tempoMap = tempo;
    project.projectFilePath = file.withFileExtension(".tocco").getFullPathName().toStdString();
    Track track; track.id = "audio"; track.type = TrackType::Audio;
    Region region; region.id = "cycle"; region.type = RegionType::Audio;
    region.fileReference = file.getFullPathName().toStdString(); region.startBeat = 6;
    region.lengthBeats = 4; region.clipStartBeat = 1; region.loopOriginalBpm = 120;
    Take take; take.takeId = "performance"; take.fileReference = region.fileReference; take.timingMap = map;
    region.activeTakeId = take.takeId; region.takes.push_back(take); track.regions.push_back(region);
    project.tracks.push_back(track);
    auto engine = TestFixtures::makeEngine(); engine->prepareToPlay(rate,512);
    engine->syncProjectGlobalState(project); REQUIRE(syncEngineTracks(project,*engine));
    const auto deadline = std::chrono::steady_clock::now()+std::chrono::seconds(20);
    while (engine->getRegionTimingStatus("cycle") == StretchStatus::Pending
        && std::chrono::steady_clock::now() < deadline) {
        engine->installPreparedTimingRenders(); std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    INFO(engine->getRegionTimingMessage("cycle"));
    REQUIRE(engine->getRegionTimingStatus("cycle") == StretchStatus::Ready);
    juce::AudioBuffer<float> input(2,512), output(2,512), cycles(2,288256); input.clear(); cycles.clear();
    juce::MidiBuffer midi; engine->processBlock(input,output,midi); engine->reclaimSnapshots();
    engine->setCycleRegion(6,10); engine->setCycleEnabled(true); engine->setPlayheadBeats(6); engine->setPlaying(true);
    for (int at = 0; at < cycles.getNumSamples(); at += 512) {
        engine->processBlock(input,output,midi);
        for (int c = 0; c < 2; ++c) cycles.copyFrom(c,at,output,c,0,512);
    }
    const auto repeated = onsets(cycles); REQUIRE(repeated.size() == 6);
    for (size_t i = 0; i < repeated.size(); ++i)
        CHECK(std::abs(repeated[i] - (expected[i%3] + static_cast<int>(i/3)*144000)) <= 240);
}

TEST_CASE("F61: cancelled and invalid timing requests publish no buffer", "[f61]") {
    auto source = std::make_shared<juce::AudioBuffer<float>>(2,48000); source->clear();
    TimingRenderRequest request; request.source = source; request.fileRate = rate;
    request.segments = {{0,48000,0,48000}};
    auto cancelled = renderTimingMap(request, [] { return true; });
    CHECK(cancelled.cancelled); CHECK_FALSE(cancelled.buffer);
    bool stop = false;
    auto late = renderTimingMap(request, [&] { return stop; }, [&](float done) { if (done == 1) stop = true; });
    CHECK(late.cancelled); CHECK_FALSE(late.buffer);
    request.segments[0].inStart = -1;
    auto invalid = renderTimingMap(request);
    CHECK_FALSE(invalid.buffer); CHECK_THAT(invalid.error, ContainsSubstring("outside"));
}

TEST_CASE("F61: reverse precedes timing over exactly the selected window", "[f61]") {
    auto source = std::make_shared<juce::AudioBuffer<float>>(2,96000); source->clear();
    for (int i = 12000; i < 84000; ++i) {
        source->setSample(0,i,static_cast<float>(.2*std::sin(i*.017)));
        source->setSample(1,i,static_cast<float>(.1*std::cos(i*.023)));
    }
    auto independent = std::make_shared<juce::AudioBuffer<float>>(2,72000);
    for (int c = 0; c < 2; ++c) for (int i = 0; i < 72000; ++i)
        independent->setSample(c,i,source->getSample(c,83999-i));
    TimingRenderRequest request; request.source = source; request.fileRate = rate;
    request.segments = {{12000,24000,0,36000},{36000,48000,36000,36000}};
    request.reversed = true;
    auto transformed = renderTimingMap(request);
    request.source = independent; request.reversed = false;
    request.segments = {{0,24000,0,36000},{24000,48000,36000,36000}};
    auto expected = renderTimingMap(request);
    REQUIRE(transformed.buffer); REQUIRE(expected.buffer);
    for (int c = 0; c < 2; ++c) for (int i = 0; i < 72000; ++i)
        REQUIRE(transformed.buffer->getSample(c,i) == expected.buffer->getSample(c,i));
}

TEST_CASE("F61: resource admission refuses timing without publishing a derivative", "[f61]") {
    struct RestoreProbe { ~RestoreProbe() { setCommitProbeForTests({}); } } restore;
    auto source = std::make_shared<juce::AudioBuffer<float>>(2,48000); source->clear();
    TimingRenderRequest request; request.source = source; request.fileRate = rate;
    request.segments = {{0,48000,0,48000}};
    setCommitProbeForTests([] { return std::optional<uint64_t>(0); });
    auto refused = renderTimingMap(request);
    CHECK_FALSE(refused.buffer); CHECK_THAT(refused.error, ContainsSubstring("Not enough memory"));
}

TEST_CASE("F61: supported duration choices retain a sustained stereo pitch", "[f61]") {
    auto source = std::make_shared<juce::AudioBuffer<float>>(2,96000);
    for (int i = 0; i < 96000; ++i) {
        const float value = static_cast<float>(.2 * std::sin(2*juce::MathConstants<double>::pi*440*i/rate));
        source->setSample(0,i,value); source->setSample(1,i,value*.5f);
    }
    for (bool shorter : {false,true}) for (int frames : {72000,96000,120000}) {
        TimingRenderRequest request; request.source = source; request.fileRate = rate;
        request.shortWindow = shorter; request.segments = {{0,96000,0,frames}};
        auto result = renderTimingMap(request);
        REQUIRE(result.buffer); REQUIRE(result.buffer->getNumSamples() == frames);
        int crossings = 0; const int begin = frames/4, end = frames*3/4;
        for (int i = begin+1; i < end; ++i) {
            if (result.buffer->getSample(0,i-1) <= 0 && result.buffer->getSample(0,i) > 0) ++crossings;
            REQUIRE(std::isfinite(result.buffer->getSample(0,i)));
        }
        const double hz = crossings * rate / (end-begin);
        INFO("window " << shorter << " frames " << frames << " frequency " << hz);
        CHECK(std::abs(1200*std::log2(hz/440)) < 10);
        CHECK(result.buffer->getMagnitude(0,0,frames) < .5f);
        CHECK(std::abs(result.buffer->getRMSLevel(1,begin,end-begin)
            / result.buffer->getRMSLevel(0,begin,end-begin)-.5f) < .03f);
    }
}

TEST_CASE("F61: reversed derivatives agree through disk streaming and disk refusal", "[f61]") {
    // Two-second file, forced shipping streaming/disk paths; <2 MB, bounded 20 s.
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getChildFile("f61-stream-" + juce::Uuid().toString());
    REQUIRE(folder.createDirectory());
    struct Cleanup { juce::File dir; ~Cleanup() { DiskRender::setRootForTesting({});
        DiskRender::setFreeSpaceForTesting(-1); dir.deleteRecursively(); } } cleanup{folder};
    DiskRender::setRootForTesting(folder.getChildFile("derivatives"));
    const auto file = folder.getChildFile("source.wav");
    juce::AudioBuffer<float> original(2,96000);
    for (int i = 0; i < 96000; ++i) {
        original.setSample(0,i,static_cast<float>(.2*std::sin(i*.017)));
        original.setSample(1,i,static_cast<float>(.1*std::cos(i*.023)));
    }
    { juce::WavAudioFormat wav;
      std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(new juce::FileOutputStream(file),rate,2,24,{},0));
      REQUIRE(writer); REQUIRE(writer->writeFromAudioSampleBuffer(original,0,96000)); }
    for (bool diskFull : {false,true}) {
        DiskRender::setFreeSpaceForTesting(diskFull ? 0 : -1);
        auto engine = TestFixtures::makeEngine(); engine->prepareToPlay(rate,512); engine->setBpm(120);
        engine->setStreamingThresholdBytes(0); engine->setDiskRenderThresholdBytes(0);
        engine->setPrepareStretchesInBackground(true); engine->setMediaReadAheadThreadEnabledForTesting(false);
        AudioEngine::EngineAudioRegion region; region.regionId = diskFull ? "memory" : "disk";
        region.filePath = file.getFullPathName().toStdString(); region.lengthBeats = 1;
        region.clipStartBeat = .5; region.loopOriginalBpm = 120; region.reversed = true;
        engine->updateAudioRegions({region});
        const auto deadline = std::chrono::steady_clock::now()+std::chrono::seconds(20);
        while (engine->getRegionStretchStatus(region.regionId) != StretchStatus::Ready
            && std::chrono::steady_clock::now() < deadline) {
            engine->installPreparedTimingRenders(); std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        INFO("reverse derivative did not finish within 20 seconds; inspect engine preparation status");
        REQUIRE(engine->getRegionStretchStatus(region.regionId) == StretchStatus::Ready);
        engine->updateAudioRegions({region});
        juce::AudioBuffer<float> input(2,512), publication(2,512); input.clear();
        juce::MidiBuffer midi;
        engine->processBlock(input,publication,midi); engine->reclaimSnapshots();
        juce::AudioBuffer<float> out(2,512); out.clear();
        engine->renderTrackRegionsForTesting(out,"",0,512);
        engine->serviceMediaStreamsForTesting(); out.clear();
        engine->renderTrackRegionsForTesting(out,"",0,512);
        for (int c = 0; c < 2; ++c) for (int i = 0; i < 512; ++i)
            CHECK(std::abs(out.getSample(c,i)-original.getSample(c,35999-i)) < .00001f);
        CHECK(engine->getMemoryCounters().diskStretchRegions == (diskFull ? 0 : 1));
        engine->updateAudioRegions({});
    }
    auto engine = TestFixtures::makeEngine(); engine->prepareToPlay(rate,512); engine->setBpm(120);
    engine->setPrepareStretchesInBackground(true);
    AudioEngine::EngineAudioRegion fault; fault.regionId = "refused";
    fault.filePath = file.getFullPathName().toStdString(); fault.lengthBeats = 1;
    fault.clipStartBeat = .75; fault.loopOriginalBpm = 120;
    engine->updateAudioRegions({fault}); // decode before spending the injected worker allocation
    ProjectState project; Track track; track.id = "audio"; track.type = TrackType::Audio;
    Region shown; shown.id = fault.regionId; shown.type = RegionType::Audio;
    shown.fileReference = fault.filePath; shown.lengthBeats = fault.lengthBeats;
    shown.clipStartBeat = fault.clipStartBeat; shown.loopOriginalBpm = 120; shown.reversed = true;
    track.regions.push_back(shown); project.tracks.push_back(track);
    {
        ScopedAllocationFaults refuse(1); fault.reversed = true;
        engine->updateAudioRegions({fault});
        REQUIRE(engine->getRegionStretchStatus(fault.regionId) == StretchStatus::Pending);
        checkPlaybackSurfaces(project,*engine,fault.regionId,"preparing","forward","forward preview");
        const auto deadline = std::chrono::steady_clock::now()+std::chrono::seconds(20);
        while (engine->getRegionStretchStatus(fault.regionId) == StretchStatus::Pending
            && std::chrono::steady_clock::now() < deadline) {
            engine->installPreparedTimingRenders(); std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        REQUIRE(engine->getRegionStretchStatus(fault.regionId) == StretchStatus::Failed);
    }
    CHECK_FALSE(engine->getRegionPreparedBuffer(fault.regionId));
    CHECK_THAT(engine->getRegionStretchStatusMessage(fault.regionId), ContainsSubstring("forward preview"));
    checkPlaybackSurfaces(project,*engine,fault.regionId,"refused","forward","ran out of memory");
}

TEST_CASE("F61: live surfaces distinguish retained timing audio from a forward reverse preview", "[f61][playback-status]") {
    const auto file = juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getChildFile("f61-status-" + juce::Uuid().toString() + ".wav");
    struct Cleanup { juce::File file; ~Cleanup() { file.deleteFile(); } } cleanup{file};
    juce::AudioBuffer<float> source(2,96000); source.clear(); impulse(source,24000); impulse(source,72000);
    { juce::WavAudioFormat wav;
      std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(new juce::FileOutputStream(file),rate,2,24,{},0));
      REQUIRE(writer); REQUIRE(writer->writeFromAudioSampleBuffer(source,0,96000)); }
    ProjectState project; Track track; track.id = "audio"; track.type = TrackType::Audio;
    Region shown; shown.id = "status"; shown.type = RegionType::Audio;
    shown.fileReference = file.getFullPathName().toStdString(); shown.lengthBeats = 4; shown.loopOriginalBpm = 120;
    track.regions.push_back(shown); project.tracks.push_back(track);
    auto engine = TestFixtures::makeEngine(); engine->prepareToPlay(rate,512); engine->setBpm(120);
    engine->setPrepareStretchesInBackground(true);
    AudioEngine::EngineAudioRegion region; region.regionId = shown.id; region.filePath = shown.fileReference;
    region.lengthBeats = 4; region.loopOriginalBpm = 120;
    region.timingMap = {0,96000,rate,{{"start",0,0,true},{"note",1,1.8,true},{"end",2,4,true}}};
    const auto finish = [&] {
        const auto until = std::chrono::steady_clock::now()+std::chrono::seconds(20);
        while (engine->getRegionTimingStatus(shown.id) == StretchStatus::Pending && std::chrono::steady_clock::now() < until) {
            engine->installPreparedTimingRenders(); std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        REQUIRE(engine->getRegionTimingStatus(shown.id) == StretchStatus::Ready);
    };
    engine->updateAudioRegions({region}); finish();
    const auto previous = engine->getRegionPreparedBuffer(shown.id); REQUIRE(previous);
    region.reversed = true; project.tracks[0].regions[0].reversed = true;
    engine->updateAudioRegions({region});
    REQUIRE(engine->getRegionTimingStatus(shown.id) == StretchStatus::Pending);
    REQUIRE(engine->getRegionPreparedBuffer(shown.id) == previous);
    checkPlaybackSurfaces(project,*engine,shown.id,"preparing","previous_version","previous rendered version");
    finish();
    checkPlaybackSurfaces(project,*engine,shown.id,"playing","none","reversed edited version");
    region.timingMap.anchors[1].targetOffsetBeats = -1; // actual invalid-map refusal, no forged engine status
    engine->updateAudioRegions({region});
    REQUIRE(engine->getRegionTimingStatus(shown.id) == StretchStatus::Failed);
    const auto message = engine->getRegionTimingMessage(shown.id); REQUIRE_FALSE(message.empty());
    checkPlaybackSurfaces(project,*engine,shown.id,"refused","forward",message);
}

TEST_CASE("F61: missing reverse source refuses export and GUI shares the command", "[f61]") {
    ProjectState project; Track track; track.id = "track"; track.type = TrackType::Audio;
    Region region; region.id = "region"; region.type = RegionType::Audio;
    region.fileReference = "missing-f61-source.wav"; region.lengthBeats = 2;
    track.regions.push_back(region); project.tracks.push_back(track);
    auto engine = TestFixtures::makeEngine(); UndoStack undo;
    TimingEditorComponent editor(project,*engine,undo,[] {}); editor.setSize(800,480); editor.setRegion("region");
    REQUIRE(editor.reverseButton().isEnabled()); editor.reverseButton().onClick();
    CHECK(project.tracks[0].regions[0].reversed);
    editor.timingWindowBox().setSelectedId(2,juce::sendNotificationSync);
    CHECK(project.tracks[0].regions[0].timingShortWindow);
    CHECK_FALSE(editor.reverseButton().getBounds().intersects(editor.timingWindowBox().getBounds()));
    OfflineRenderParams params; params.startBeat = 0; params.endBeat = 2;
    auto result = OfflineRenderService::renderToBuffer(project,params);
    CHECK_FALSE(result.success); CHECK_THAT(result.errorMessage, ContainsSubstring("Export refused"));
    REQUIRE(undo.undo(project)); CHECK_FALSE(project.tracks[0].regions[0].timingShortWindow);
    REQUIRE(undo.undo(project)); CHECK_FALSE(project.tracks[0].regions[0].reversed);
}

TEST_CASE("F61: late analysis cannot cross a source reversal or song change", "[f61][late-analysis]") {
    const auto file = juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getChildFile("f61-analysis-" + juce::Uuid().toString() + ".wav");
    juce::AudioBuffer<float> audio(2,96000); audio.clear();
    for (int at : {12000,36000,60000,84000}) impulse(audio,at);
    { juce::WavAudioFormat wav;
      std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(new juce::FileOutputStream(file),rate,2,24,{},0));
      REQUIRE(writer); REQUIRE(writer->writeFromAudioSampleBuffer(audio,0,audio.getNumSamples())); }
    struct Cleanup { juce::File file; ~Cleanup() { file.deleteFile(); } } cleanup{file};
    for (int change : {0,1,2}) {
        ProjectState project; project.projectId = "f61-original-song";
        project.projectFilePath = file.withFileExtension("tocco").getFullPathName().toStdString();
        Track track; track.id = "track"; track.type = TrackType::Audio;
        Region region; region.id = "reference"; region.type = RegionType::Audio;
        region.fileReference = file.getFullPathName().toStdString(); region.lengthBeats = 4; region.loopOriginalBpm = 120;
        track.regions.push_back(region); project.tracks.push_back(track);
        auto engine = TestFixtures::makeEngine(); UndoStack undo;
        TimingEditorComponent editor(project,*engine,undo,[] {}); editor.setRegion("reference");
        REQUIRE(editor.detectTransients()); REQUIRE(editor.takeGrooveFrom("reference"));
        // Finish the worker without pumping the editor. The result is deliberately
        // collected only after the source/song change, so this is not a race.
        const auto deadline = std::chrono::steady_clock::now()+std::chrono::seconds(20);
        bool busy = true;
        while (busy && std::chrono::steady_clock::now() < deadline) {
            busy = false;
            for (const auto& job : JobQueue::getSharedJobQueue().listJobs())
                if ((job.kind == "timing_transients" || job.kind == "timing_waveform")
                    && (job.status == JobStatus::Queued || job.status == JobStatus::Running)) busy = true;
            if (busy) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        REQUIRE_FALSE(busy);
        if (change == 1) project.tracks[0].regions[0].reversed = true;
        if (change == 2) project.projectId = "f61-different-song";
        editor.collectFinishedJobs();
        INFO("late result scenario " << change);
        if (change == 0) {
            CHECK_FALSE(editor.transients().transients.empty()); CHECK(project.timingGrooves.size() == 1);
        } else {
            CHECK(editor.transients().transients.empty()); CHECK(project.timingGrooves.empty());
            CHECK_THAT(editor.statusText().toStdString(), ContainsSubstring("changed"));
        }
    }
}



TEST_CASE("F61: quiet attack protection keeps an audible background bed", "[f61]") {
    for (bool shorter : {false,true}) {
        auto source = std::make_shared<juce::AudioBuffer<float>>(2,96000);
        for (int i = 0; i < 96000; ++i) {
            const float bed = static_cast<float>(.005 * std::sin(2*juce::MathConstants<double>::pi*440*i/rate));
            source->setSample(0,i,bed); source->setSample(1,i,bed*.5f);
        }
        // A real held bed precedes an attack: an anchor is no reason to mute it.
        impulse(*source,48000);
        TimingRenderRequest request; request.source = source; request.fileRate = rate;
        request.shortWindow = shorter; request.segments = {{0,48000,0,72000},{48000,48000,72000,24000}};
        const auto result = renderTimingMap(request); REQUIRE(result.buffer);
        CHECK(result.buffer->getRMSLevel(0,67200,960) > .0015f);
        CHECK(result.buffer->getRMSLevel(1,67200,960) > .00075f);
    }
}

TEST_CASE("F61: quiet attack protection cannot erase an earlier compressed note", "[f61]") {
    for (bool shorter : {false,true}) {
        auto source = std::make_shared<juce::AudioBuffer<float>>(2,96000); source->clear();
        impulse(*source,31200); impulse(*source,38400); // .65 and .80 seconds
        TimingRenderRequest request; request.source = source; request.fileRate = rate;
        request.shortWindow = shorter; request.segments = {{0,38400,0,19200},{38400,57600,19200,57600}};
        const auto result = renderTimingMap(request); REQUIRE(result.buffer);
        // First note belongs at .325 seconds: its energy must survive even
        // though it lies in the output window before the .4-second anchor.
        CHECK(result.buffer->getMagnitude(0,14640,1920) > .1f);
        CHECK(result.buffer->getMagnitude(1,14640,1920) > .05f);
    }
}
