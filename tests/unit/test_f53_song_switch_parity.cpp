/**
 * F53 song-switch parity: an agent replacing the song leaves the old one the way
 * the window does.
 *
 * Found during Q9 (notes §9 item 3): the agent's new_project / load_project /
 * new_from_template skipped the window's song-switch steps. Each tool did a
 * different subset -- new_from_template stopped the audition, the others did
 * not; none cancelled the old song's jobs; new_project never told the engine
 * the old tracks were gone, so the old audio stayed decoded in memory.
 */
#include <catch2/catch_test_macros.hpp>
#include <agent/McpServer.h>
#include <agent/SongSwitch.h>
#include <engine/AudioEngine.h>
#include <engine/JobQueue.h>
#include <engine/PreviewSources.h>
#include <engine/ResourceReport.h>
#include <state/CommandVocabulary.h>
#include <state/StateModels.h>
#include <ui/MainComponent.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>
#include <chrono>
#include <cmath>
#include <memory>
#include <string>
#include <thread>

#include "TestFixtures.h"

using namespace MusiqueBox;

namespace {

constexpr double kSR = 48000.0;

struct TempFolder {
    juce::File dir;
    TempFolder() {
        dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                  .getChildFile("tocco_f53_switch_" + juce::Uuid().toString());
        dir.createDirectory();
    }
    ~TempFolder() { dir.deleteRecursively(); }
};

juce::File writeTone(const juce::File& file, double seconds) {
    const int n = static_cast<int>(kSR * seconds);
    juce::AudioBuffer<float> buf(2, n);
    for (int i = 0; i < n; ++i) {
        const float v = 0.3f * std::sin(2.0f * 3.14159265f * 220.0f * static_cast<float>(i) / static_cast<float>(kSR));
        buf.setSample(0, i, v);
        buf.setSample(1, i, v);
    }
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> w(wav.createWriterFor(new juce::FileOutputStream(file), kSR, 2, 16, {}, 0));
    REQUIRE(w != nullptr);
    REQUIRE(w->writeFromAudioSampleBuffer(buf, 0, n));
    return file;
}

/** A song with one audio region over `file`, played by `engine`. */
void songWithAudio(ProjectState& song, AudioEngine& engine, const juce::File& file, const std::string& projectId) {
    song.projectId = projectId;
    song.bpm = 120.0;
    Track track;
    track.id = "trk_old";
    track.name = "Old";
    track.type = TrackType::Audio;
    Region region;
    region.id = "rgn_old";
    region.type = RegionType::Audio;
    region.startBeat = 0.0;
    region.lengthBeats = 2.0;
    region.fileReference = file.getFullPathName().toStdString();
    Take take;
    take.takeId = "take_old";
    take.fileReference = region.fileReference;
    region.takes.push_back(take);
    region.activeTakeId = take.takeId;
    track.regions.push_back(region);
    song.tracks.push_back(track);
    engine.syncProjectGlobalState(song);
    REQUIRE(syncEngineTracks(song, engine));
}

void callTool(McpServer& server, const std::string& name, const std::string& argsJson = "{}") {
    server.processLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":")" + name
                       + R"(","arguments":)" + argsJson + "}}");
}

void startAudition(AudioEngine& engine) {
    engine.previews().prepare(kSR, 512);   // R30 s2: a headless test opens a "speaker"
    auto audio = std::make_shared<juce::AudioBuffer<float>>(2, 4800);
    audio->clear();
    REQUIRE(engine.previews().claim(PreviewKind::Loop, "old song's loop",
                                    std::make_shared<SharedBufferSource>(audio, true)).valid());
    REQUIRE(engine.previews().state().kind == PreviewKind::Loop);
}

/** A job of the song `projectId`, in the current session, that runs until cancelled (10 s cap). */
std::string startOldSongJob(const std::string& projectId) {
    ProjectJobContext context;
    context.projectId = projectId;
    context.sessionGeneration = currentSongSession();
    return JobQueue::getSharedJobQueue().enqueue("test_old_song", "Old song's work", 1,
        [](std::function<bool()> cancelled, std::function<void(float)>, std::string&, std::string&) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (!cancelled() && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            return true;
        }, nullptr, "", nullptr, context);
}

JobStatus statusWithin(const std::string& jobId, JobStatus wanted, int ms) {
    Job job;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    do {
        REQUIRE(JobQueue::getSharedJobQueue().getJob(jobId, job));
        if (job.status == wanted) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    } while (std::chrono::steady_clock::now() < deadline);
    return job.status;
}

} // namespace

TEST_CASE("F53 parity: the agent's new_project lets go of the old song's audio", "[f53][song_switch][mcp]") {
    TempFolder tmp;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(kSR, 512);
    ProjectState song;
    song.sandboxProjectRoot = tmp.dir.getFullPathName().toStdString();
    songWithAudio(song, engine, writeTone(tmp.dir.getChildFile("old.wav"), 1.0), "proj_old_audio");
    REQUIRE(engine.getMemoryCounters().regionsReferencingMedia == 1);
    REQUIRE(engine.getMemoryCounters().decodedFiles == 1);

    UndoStack stack;
    ShadowStateBuffer shadow;
    McpServer server(song, engine, stack, shadow, true);
    callTool(server, "new_project");

    REQUIRE(song.tracks.empty());
    // The engine agrees with the song: nothing of the old one plays or stays decoded.
    CHECK(engine.getMemoryCounters().regionsReferencingMedia == 0);
    CHECK(engine.getMemoryCounters().decodedFiles == 0);
}

TEST_CASE("F53 parity: every agent door that replaces the song stops the audition and starts a new session",
          "[f53][song_switch][mcp]") {
    TempFolder tmp;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(kSR, 512);
    ProjectState song;
    song.sandboxProjectRoot = tmp.dir.getFullPathName().toStdString();
    song.projectId = "proj_doors";
    UndoStack stack;
    ShadowStateBuffer shadow;
    McpServer server(song, engine, stack, shadow, true);
    const auto saved = tmp.dir.getChildFile("saved.tocco").getFullPathName().toStdString();
    callTool(server, "save_project", "{\"path\":" + juce::JSON::toString(juce::var(saved)).toStdString() + "}");
    REQUIRE(juce::File(saved).existsAsFile());

    SECTION("new_project") {
        startAudition(engine);
        const auto before = currentSongSession();
        callTool(server, "new_project");
        CHECK(engine.previews().state().kind == PreviewKind::None);
        CHECK(currentSongSession() == before + 1);
    }
    SECTION("load_project") {
        startAudition(engine);
        const auto before = currentSongSession();
        callTool(server, "load_project", "{\"path\":" + juce::JSON::toString(juce::var(saved)).toStdString() + "}");
        CHECK(engine.previews().state().kind == PreviewKind::None);
        CHECK(currentSongSession() == before + 1);
    }
    SECTION("a refused load leaves the song, its audition and its session alone") {
        startAudition(engine);
        const auto before = currentSongSession();
        callTool(server, "load_project", R"({"path":"no_such_song.tocco"})");
        CHECK(engine.previews().state().kind == PreviewKind::Loop);
        CHECK(currentSongSession() == before);
        engine.previews().stopAll();
    }
}

TEST_CASE("F53 parity: the agent opening another song cancels the old song's pending job", "[f53][song_switch][mcp]") {
    TempFolder tmp;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(kSR, 512);
    ProjectState song;
    song.sandboxProjectRoot = tmp.dir.getFullPathName().toStdString();
    song.projectId = "proj_old_jobs";
    UndoStack stack;
    ShadowStateBuffer shadow;
    McpServer server(song, engine, stack, shadow, true);
    const auto saved = tmp.dir.getChildFile("other.tocco").getFullPathName().toStdString();
    callTool(server, "save_project", "{\"path\":" + juce::JSON::toString(juce::var(saved)).toStdString() + "}");
    REQUIRE(juce::File(saved).existsAsFile());

    song.projectId = "proj_old_jobs";   // the song being left, whatever the save stamped
    const auto jobId = startOldSongJob(song.projectId);
    REQUIRE(statusWithin(jobId, JobStatus::Running, 2000) == JobStatus::Running);

    callTool(server, "new_project");

    CHECK(statusWithin(jobId, JobStatus::Cancelled, 2000) == JobStatus::Cancelled);
    Job job;
    REQUIRE(JobQueue::getSharedJobQueue().getJob(jobId, job));
    CHECK(job.error.find("song") != std::string::npos);
}

TEST_CASE("F53 parity: the window lets go of its view of a song the agent replaced", "[f53][song_switch][mcp][gui]") {
    TempFolder tmp;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    ProjectState song;
    song.sandboxProjectRoot = tmp.dir.getFullPathName().toStdString();
    song.projectId = "proj_window_view";
    UndoStack stack;
    ShadowStateBuffer shadow;
    auto window = TestFixtures::makeMainComponent(song, engine, stack);
    McpServer server(song, engine, stack, shadow, true);

    // The person was editing the old song's cycle range on the ruler.
    window->setRangeEditMode(RangeEditMode::Cycle);
    window->timerCallback();
    REQUIRE(window->getRangeEditMode() == RangeEditMode::Cycle);   // a tick alone changes nothing

    callTool(server, "new_project");
    window->timerCallback();

    // R30 s1: a new or reopened song never starts with the ruler editing a range --
    // now true whichever door replaced it.
    CHECK(window->getRangeEditMode() == RangeEditMode::None);
}
