/* F77 independent seconds oracle: one second of audio remains one second after
   a tempo edit, pause and device prepare; seeks and cycles have explicit positions. */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <engine/AudioEngine.h>
#include <ui/AppMenuBarModel.h>
#include <state/MovieJobs.h>
#include <ui/MoviePanel.h>
#include <limits>
#include <agent/SongSwitch.h>
using namespace MusiqueBox;
TEST_CASE("F77 movie clock advances in seconds across tempo and device changes", "[f77][transport]") {
    auto engine = std::make_unique<AudioEngine>();
    engine->prepareToPlay(48000, 480); engine->setBpm(120); engine->setPlayheadBeats(0);
    juce::AudioBuffer<float> input(2,480), output(2,480); input.clear();
    juce::MidiBuffer midi;
    auto block = [&] { output.clear(); engine->processBlock(input, output, midi); };
    engine->setPlaying(true);
    for (int i=0;i<100;++i) block();
    REQUIRE(engine->getTransportSeconds() == Catch::Approx(1).margin(0.000001));
    engine->setBpm(60);
    for (int i=0;i<100;++i) block();
    REQUIRE(engine->getTransportSeconds() == Catch::Approx(2).margin(0.000001));
    engine->setPlaying(false); block();
    REQUIRE(engine->getTransportSeconds() == Catch::Approx(2).margin(0.000001));
    engine->prepareToPlay(48000,480);
    REQUIRE(engine->getTransportSeconds() == Catch::Approx(2).margin(0.000001));
    engine->setPlayheadBeats(5);
    REQUIRE(engine->getTransportSeconds() == Catch::Approx(5));
    engine->setCycleRegion(1,2); engine->setCycleEnabled(true); engine->setPlaying(true); block();
    REQUIRE(engine->getTransportSeconds() == Catch::Approx(1.01).margin(0.000001));
    engine->setPlaying(false);
}
TEST_CASE("F77 movie menu dispatches import window and export", "[f77][gui]") {
    int imported=0, shown=0, exported=0;
    AppMenuBarModel::Callbacks callbacks;
    callbacks.importMovie=[&]{++imported;}; callbacks.showMovie=[&]{++shown;}; callbacks.exportMovie=[&]{++exported;};
    AppMenuBarModel menu(callbacks);
    menu.menuItemSelected(AppMenuBarModel::kFileImportMovie,0);
    menu.menuItemSelected(AppMenuBarModel::kViewMovie,0);
    menu.menuItemSelected(AppMenuBarModel::kFileExportMovie,0);
    REQUIRE(imported == 1); REQUIRE(shown == 1); REQUIRE(exported == 1);
}

TEST_CASE("F77 optional reference audio commits atomically and undoes with movie", "[f77][state]") {
    ProjectState song;
    MovieImportResult prepared;
    prepared.movie.path = "audio/original.mp4"; prepared.movie.identity = std::string(64, 'a');
    prepared.movie.durationSeconds = 2; prepared.movie.frameRate = 25;
    prepared.movie.width = 320; prepared.movie.height = 180;
    prepared.referenceAudio = "audio/reference.wav";
    ImportMovieCommand command(prepared);
    REQUIRE(command.execute(song));
    REQUIRE(song.tracks.size() == 1);
    REQUIRE(song.tracks[0].regions[0].loopBpmPolicy == "ignore");
    REQUIRE(song.tracks[0].regions[0].lengthBeats == Catch::Approx(4));
    const auto id = song.tracks[0].id;
    REQUIRE(command.undo(song)); REQUIRE(song.tracks.empty()); REQUIRE(song.movie.path.empty());
    REQUIRE(command.execute(song)); REQUIRE(song.tracks[0].id == id);
    ProjectState full;
    full.tracks.resize(AudioEngine::kMaxTracks);
    ImportMovieCommand refused(prepared);
    REQUIRE_FALSE(refused.execute(full)); REQUIRE(full.movie.path.empty());
}


#if JUCE_WINDOWS
extern bool f77MakeMovieFixture(const juce::File&, int fps, int seconds);
extern void pumpProofMessages(int milliseconds);
TEST_CASE("F77 real movie panel stays within one source frame at 24 25 and 30 fps during stable playback", "[f77][f77-display][gui]") {
    for (const int fps : {24,25,30}) {
        INFO("Source frame rate: " << fps);
        auto folder = juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp/f77-display-" + juce::String(fps) + "fps-" + juce::Uuid().toString());
        REQUIRE(folder.createDirectory());
        const auto file = folder.getChildFile("numbered-" + juce::String(fps) + "fps.mp4");
        REQUIRE(f77MakeMovieFixture(file, fps, 12));
        MovieReference movie;
        REQUIRE(MovieService::probe(file.getFullPathName().toStdString(), movie).success);
        double started = 0;
        MoviePanel panel([&] { return started == 0 ? 0 : (juce::Time::getMillisecondCounterHiRes() - started) / 1000; }, [](double){});
        panel.setMovie(movie);
        const double deadline = juce::Time::getMillisecondCounterHiRes() + 10000;
        while (!panel.hasPicture() && juce::Time::getMillisecondCounterHiRes() < deadline) pumpProofMessages(10);
        REQUIRE(panel.hasPicture());
        started = juce::Time::getMillisecondCounterHiRes();
        pumpProofMessages(1000); // Startup is reported separately from stable playback.
        double minimum = std::numeric_limits<double>::max(), maximum = -minimum;
        juce::Array<juce::var> measurements;
        for (int sample = 0; sample < 240; ++sample) {
            pumpProofMessages(33);
            const double seconds = (juce::Time::getMillisecondCounterHiRes() - started) / 1000;
            const double lag = seconds - panel.presentedTimestampSeconds();
            minimum = std::min(minimum, lag); maximum = std::max(maximum, lag);
            measurements.add(lag);
        }
        juce::DynamicObject::Ptr report = new juce::DynamicObject();
        report->setProperty("min_lag_seconds", minimum); report->setProperty("max_lag_seconds", maximum);
        report->setProperty("skipped_frames", static_cast<juce::int64>(panel.droppedFrames()));
        report->setProperty("samples", measurements); report->setProperty("limit_seconds", 1.0/fps);
        report->setProperty("source_fps", fps);
        REQUIRE(folder.getChildFile("presentation.json").replaceWithText(juce::JSON::toString(juce::var(report.get()))));
        INFO("Presentation evidence: " << folder.getFullPathName().toStdString());
        CHECK(minimum >= -1.0 / fps);
        CHECK(maximum <= 1.0 / fps);
    }
}
#endif


TEST_CASE("F77 inherited snapshot proof drains after final reader adoption", "[f77][concurrency]") {
    struct State {
        int value;
        int* destroyed;
        ~State() { ++*destroyed; }
    };
    int destroyed = 0;
    {
        LockFreeSnapshotHandler<State> handler;
        REQUIRE(handler.publish(new State{0, &destroyed}));
        REQUIRE(handler.updateAndGet()->value == 0);
        for (int i = 1; i <= 127; ++i) REQUIRE(handler.publish(new State{i, &destroyed}));
        handler.reclaim();
        REQUIRE(handler.getRetireQueueSize() == 0);
        REQUIRE(handler.updateAndGet()->value == 127);
        REQUIRE(handler.getRetireQueueSize() == 127);
        handler.reclaim();
        REQUIRE(handler.getRetireQueueSize() == 0);
        REQUIRE(handler.getNumLeakedSnapshots() == 0);
        REQUIRE(destroyed == 127);
    }
    REQUIRE(destroyed == 128);
}

TEST_CASE("F77 movie clock keeps the remainder after an in-block cycle wrap", "[f77][transport]") {
    auto engine = std::make_unique<AudioEngine>();
    engine->prepareToPlay(48000, 480); engine->setBpm(120);
    engine->setCycleRegion(1, 2); engine->setCycleEnabled(true);
    juce::AudioBuffer<float> input(2,480), output(2,480); input.clear(); output.clear();
    juce::MidiBuffer midi;
    engine->setPlayheadBeats(1.99); engine->setPlaying(true);
    engine->processBlock(input, output, midi);
    // 5 ms to beat 2, then 5 ms after the 0.5-second cycle start.
    CHECK(engine->getTransportSeconds() == Catch::Approx(0.505).margin(1.0/48000));
    CHECK(engine->getPlayheadBeats() == Catch::Approx(1.01).margin(2.0/48000));
    engine->setPlaying(false); engine->setPlayheadBeats(1.995);
    engine->setBpm(60); engine->setPlaying(true); output.clear();
    engine->processBlock(input, output, midi);
    // Tempo edit preserves continuous seconds until wrap, which seeks to the
    // NEW cycle-start time of one second and retains the final 5 ms of audio.
    CHECK(engine->getTransportSeconds() == Catch::Approx(1.005).margin(1.0/48000));
    CHECK(engine->getPlayheadBeats() == Catch::Approx(1.005).margin(1.0/48000));
    engine->setPlaying(false);
    const double stopped = engine->getTransportSeconds();
    output.clear(); engine->processBlock(input, output, midi);
    CHECK(engine->getTransportSeconds() == stopped);
}
TEST_CASE("F77 leaving a song resets the movie transport before new or open", "[f77][transport]") {
    auto engine = std::make_unique<AudioEngine>();
    engine->prepareToPlay(48000,480); engine->setBpm(120); engine->setPlayheadBeats(12); engine->setPlaying(true);
    retireSongBeingLeft("f77-clock-fixture", *engine, "Fixture opens another song");
    CHECK_FALSE(engine->isPlaying());
    CHECK(engine->getPlayheadBeats() == 0);
    CHECK(engine->getTransportSeconds() == 0);
    engine->setPlayheadBeats(8); // Explicit saved-session restore follows the reset.
    CHECK(engine->getTransportSeconds() == Catch::Approx(4));
}

#if JUCE_WINDOWS
TEST_CASE("F77 shared delivery pads short and empty songs to the movie duration", "[f77][movie-export]") {
    const auto root = juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp/f77-padding-" + juce::Uuid().toString());
    REQUIRE(root.createDirectory());
    auto movieFile = root.getChildFile("reference.mp4");
    REQUIRE(f77MakeMovieFixture(movieFile,25,2));
    ProjectState song; song.sandboxProjectRoot = root.getFullPathName().toStdString();
    song.projectFilePath = root.getChildFile("song.tocco").getFullPathName().toStdString();
    REQUIRE(MovieService::probe(movieFile.getFullPathName().toStdString(), song.movie).success);
    song.movie.offsetSeconds = 0.125;
    juce::WavAudioFormat wav;
    auto empty = root.getChildFile("empty.wav");
    auto result = renderMovieDelivery(song,empty.getFullPathName().toStdString(),false,false);
    INFO(result.error); REQUIRE(result.success);
    std::unique_ptr<juce::AudioFormatReader> emptyReader(wav.createReaderFor(empty.createInputStream().release(),true));
    REQUIRE(emptyReader); REQUIRE(emptyReader->lengthInSamples == 96000);
    juce::AudioBuffer<float> audio(2,96000);
    REQUIRE(emptyReader->read(&audio,0,96000,0,true,true));
    REQUIRE(audio.getMagnitude(0,96000) == 0);
    auto source = root.getChildFile("quarter-second.wav");
    { auto stream = source.createOutputStream();
      std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(stream.release(),48000,2,24,{},0));
      REQUIRE(writer); juce::AudioBuffer<float> tone(2,12000);
      for (int channel=0;channel<2;++channel) for(int frame=0;frame<12000;++frame) tone.setSample(channel,frame,0.5f);
      REQUIRE(writer->writeFromAudioSampleBuffer(tone,0,12000)); }
    Track track; track.id="trk_1"; track.type=TrackType::Audio;
    Region region; region.id="rgn_1"; region.type=RegionType::Audio; region.lengthBeats=0.5;
    region.fileReference=source.getFullPathName().toStdString(); region.loopBpmPolicy="ignore";
    track.regions.push_back(region); song.tracks.push_back(track);
    auto shortOutput = root.getChildFile("short.wav");
    result = renderMovieDelivery(song,shortOutput.getFullPathName().toStdString(),false,false);
    INFO(result.error); REQUIRE(result.success);
    std::unique_ptr<juce::AudioFormatReader> shortReader(wav.createReaderFor(shortOutput.createInputStream().release(),true));
    REQUIRE(shortReader); REQUIRE(shortReader->lengthInSamples == 96000);
    REQUIRE(shortReader->read(&audio,0,96000,0,true,true));
    CHECK(audio.getMagnitude(1000,4000) > 0.01f);
    CHECK(audio.getMagnitude(12000,84000) == 0);
}
#endif
