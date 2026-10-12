#include <catch2/catch_test_macros.hpp>
#include <engine/MockPluginSupport.h>
#include <engine/OfflineRenderService.h>
#include <shadow/ShadowState.h>
#include <state/CommandVocabulary.h>

#include "TestFixtures.h"
#include <cmath>

using namespace MusiqueBox;

namespace {

struct TempFreezeSong {
    TempFreezeSong() {
        root = juce::File::getSpecialLocation(juce::File::tempDirectory)
            .getChildFile("ToccoTest_R28s5_" + juce::Uuid().toString());
        REQUIRE(root.createDirectory());
    }
    ~TempFreezeSong() { root.deleteRecursively(); }
    juce::File root;
};

juce::File writeAudio(const juce::File& root, const std::string& name,
                      int samples, bool impulses = false) {
    const auto file = root.getChildFile(name);
    juce::AudioBuffer<float> audio(1, samples);
    audio.clear();
    if (impulses) {
        audio.setSample(0, 0, 0.5f);
        audio.setSample(0, samples - 1, -0.5f);
    } else {
        for (int i = 0; i < samples; ++i)
            audio.setSample(0, i, 0.15f * std::sin(
                juce::MathConstants<double>::twoPi * 220.0 * i / 44100.0));
    }
    juce::WavAudioFormat wav;
    auto stream = file.createOutputStream();
    auto writer = std::unique_ptr<juce::AudioFormatWriter>(
        wav.createWriterFor(stream.release(), 44100.0, 1, 32, {}, 0));
    REQUIRE(writer != nullptr);
    REQUIRE(writer->writeFromAudioSampleBuffer(audio, 0, samples));
    return file;
}

ProjectState makeProject(const juce::File& root, const juce::File& audio, int samples) {
    ProjectState project;
    project.bpm = 120.0;
    project.projectFilePath = root.getChildFile("song.tocco").getFullPathName().toStdString();
    project.sandboxProjectRoot = root.getFullPathName().toStdString();
    Track track;
    track.id = "music";
    track.name = "Music";
    track.type = TrackType::Audio;
    Region region;
    region.id = "audio";
    region.type = RegionType::Audio;
    region.fileReference = audio.getFullPathName().toStdString();
    region.lengthBeats = (static_cast<double>(samples) / 44100.0) * 2.0;
    track.regions.push_back(region);
    project.tracks.push_back(track);
    return project;
}

InsertEffect latentPlugin(const std::string& id) {
    InsertEffect effect;
    effect.id = id;
    effect.type = EffectType::VstPlugin;
    effect.pluginName = "Mock MultiBus EQ";
    effect.pluginPath = "Mock MultiBus EQ_mock_identifier";
    return effect;
}

std::pair<int, int> nonzeroExtent(const juce::AudioBuffer<float>& buffer) {
    int first = -1;
    int last = -1;
    for (int i = 0; i < buffer.getNumSamples(); ++i) {
        if (std::abs(buffer.getSample(0, i)) > 0.01f) {
            if (first < 0) first = i;
            last = i;
        }
    }
    return {first, last};
}

} // namespace

TEST_CASE("R28 freeze keeps fader pan automation and sends outside the frozen signal", "[r28][sitting5]") {
    TempFreezeSong song;
    const auto audio = writeAudio(song.root, "tone.wav", 44100);
    for (const float volume : {-6.0f, -18.0f}) {
        for (const float pan : {-0.5f, 0.0f, 0.5f}) {
            auto project = makeProject(song.root, audio, 44100);
            auto& track = project.tracks.front();
            track.volumeDb = volume;
            track.pan = pan;
            AutomationLane volumeLane;
            volumeLane.parameterId = "volume";
            volumeLane.points = {{"vol-a", 0.0, volume}, {"vol-b", 2.0, volume - 3.0f}};
            track.automationLanes.push_back(volumeLane);
            track.sends.push_back({"aux", -18.0f, false, false});
            Track bus;
            bus.id = "aux";
            bus.name = "Aux";
            bus.type = TrackType::Bus;
            project.tracks.push_back(bus);

            OfflineRenderParams params;
            params.startBeat = 0.0;
            params.endBeat = 2.0;
            params.sampleRate = 44100;
            const auto dry = OfflineRenderService::renderToBuffer(project, params);
            REQUIRE(dry.success);

            auto engine = TestFixtures::makeEngine();
            engine->prepareToPlay(44100.0, 512);
            FreezeTrackCommand freeze(*engine, "music");
            REQUIRE(freeze.execute(project));
            REQUIRE(project.tracks.front().volumeDb == volume);
            REQUIRE(project.tracks.front().pan == pan);
            REQUIRE(project.tracks.front().automationLanes.size() == 1);
            REQUIRE(project.tracks.front().sends.size() == 1);
            const auto frozen = OfflineRenderService::renderToBuffer(project, params);
            REQUIRE(frozen.success);
            REQUIRE(frozen.buffer.getNumSamples() == dry.buffer.getNumSamples());
            for (int channel = 0; channel < 2; ++channel)
                for (int sample = 0; sample < dry.buffer.getNumSamples(); ++sample)
                    REQUIRE(std::abs(dry.buffer.getSample(channel, sample)
                                   - frozen.buffer.getSample(channel, sample)) <= 1.0e-4f);
        }
    }
}

TEST_CASE("R28 offline renderer removes exact non-block plugin latency", "[r28][sitting5]") {
    if (!MockPlugins::enabled()) {
        SUCCEED("Mock plugins are available only in test binaries");
        return;
    }
    TempFreezeSong song;
    constexpr int samples = 4096;
    const auto audio = writeAudio(song.root, "impulses.wav", samples, true);
    for (const int delay : {0, 127, 512, 777}) {
        CAPTURE(delay);
        MockPlugins::setMockPluginLatency("Mock MultiBus EQ", delay);
        auto project = makeProject(song.root, audio, samples);
        project.tracks.front().inserts.push_back(latentPlugin("track-delay"));
        OfflineRenderParams params;
        params.startBeat = 0.0;
        params.endBeat = (static_cast<double>(samples) / 44100.0) * 2.0;
        params.sampleRate = 44100;
        params.targetTrackOrBusId = "music";
        params.includeMasterChain = false;
        params.renderTargetPreFader = true;
        const auto rendered = OfflineRenderService::renderToBuffer(project, params);
        REQUIRE(rendered.success);
        REQUIRE(rendered.latencySamples == delay);
        REQUIRE(rendered.buffer.getNumSamples() == samples);
        const auto [first, last] = nonzeroExtent(rendered.buffer);
        REQUIRE(first >= 0);
        REQUIRE(std::abs(first - 0) <= 1);
        REQUIRE(std::abs(last - (samples - 1)) <= 1);
    }

    MockPlugins::setMockPluginLatency("Mock MultiBus EQ", 127);
    auto masterProject = makeProject(song.root, audio, samples);
    masterProject.masterInserts.push_back(latentPlugin("master-delay"));
    OfflineRenderParams masterParams;
    masterParams.startBeat = 0.0;
    masterParams.endBeat = (static_cast<double>(samples) / 44100.0) * 2.0;
    masterParams.sampleRate = 44100;
    masterParams.includeMasterChain = true;
    const auto masterRendered = OfflineRenderService::renderToBuffer(masterProject, masterParams);
    REQUIRE(masterRendered.success);
    REQUIRE(masterRendered.latencySamples == 127);
    const auto [masterFirst, masterLast] = nonzeroExtent(masterRendered.buffer);
    REQUIRE(std::abs(masterFirst - 0) <= 1);
    REQUIRE(std::abs(masterLast - (samples - 1)) <= 1);
}

TEST_CASE("R28 refreeze is immutable and sidechain-dependent freeze refuses by name", "[r28][sitting5]") {
    TempFreezeSong song;
    const auto audio = writeAudio(song.root, "tone.wav", 44100);
    auto project = makeProject(song.root, audio, 44100);
    auto engine = TestFixtures::makeEngine();
    engine->prepareToPlay(44100.0, 512);

    FreezeTrackCommand first(*engine, "music");
    REQUIRE(first.execute(project));
    const std::string firstRef = project.tracks.front().frozenFileReference;
    const juce::File firstFile = resolveAssetPath(firstRef, project);
    juce::MemoryBlock firstBytes;
    REQUIRE(firstFile.loadFileAsData(firstBytes));
    REQUIRE(first.undo(project));
    project.tracks.front().regions.front().gain = 0.5f;

    FreezeTrackCommand second(*engine, "music");
    REQUIRE(second.execute(project));
    const std::string secondRef = project.tracks.front().frozenFileReference;
    REQUIRE(secondRef != firstRef);
    REQUIRE(firstFile.existsAsFile());
    juce::MemoryBlock unchanged;
    REQUIRE(firstFile.loadFileAsData(unchanged));
    REQUIRE(unchanged == firstBytes);
    REQUIRE(second.undo(project));
    REQUIRE(second.execute(project));
    REQUIRE(project.tracks.front().frozenFileReference == secondRef);
    ProjectState reopened;
    REQUIRE(deserializeProject(serializeProject(project, 0.0, false), reopened));
    REQUIRE(reopened.tracks.front().frozenFileReference == secondRef);

    REQUIRE(second.undo(project));
    project.tracks.front().inserts.push_back(latentPlugin("ducked"));
    project.tracks.front().inserts.back().sidechainTrackId = "sidechain-source";
    const auto before = serializeProject(project, 0.0, false);
    FreezeTrackCommand refused(*engine, "music");
    REQUIRE_FALSE(refused.execute(project));
    REQUIRE(refused.getErrorMessage().find("sidechain-source") != std::string::npos);
    REQUIRE(serializeProject(project, 0.0, false) == before);
}

TEST_CASE("R28 freeze install failure leaves project and media uncommitted", "[r28][sitting5]") {
    TempFreezeSong song;
    const auto source = writeAudio(song.root, "tone.wav", 1024);
    auto project = makeProject(song.root, source, 1024);
    for (int i = 1; i <= AudioEngine::kMaxTracks; ++i) {
        Track extra;
        extra.id = "extra-" + std::to_string(i);
        extra.name = extra.id;
        project.tracks.push_back(extra);
    }
    const auto frozenRoot = song.root.getChildFile("frozen_audio");
    REQUIRE(frozenRoot.createDirectory());
    const auto completedFile = writeAudio(frozenRoot, "completed.wav", 1024);
    FreezeRenderResult completed;
    completed.success = true;
    completed.filePath = completedFile.getFullPathName().toStdString();
    const auto before = serializeProject(project, 0.0, false);
    auto engine = TestFixtures::makeEngine();
    engine->prepareToPlay(44100.0, 512);
    FreezeTrackCommand command(*engine, "music", completed);
    REQUIRE_FALSE(command.execute(project));
    REQUIRE(serializeProject(project, 0.0, false) == before);
    REQUIRE_FALSE(completedFile.existsAsFile());
    REQUIRE(command.getErrorMessage().find("audio engine rejected") != std::string::npos);
}

TEST_CASE("R28 freeze derives hostile track identities inside managed media", "[r28][sitting5]") {
    TempFreezeSong song;
    const auto source = writeAudio(song.root, "tone.wav", 1024);
    auto project = makeProject(song.root, source, 1024);
    project.tracks.front().id = "../outside";
    auto engine = TestFixtures::makeEngine();
    engine->prepareToPlay(44100.0, 512);

    FreezeTrackCommand command(*engine, "../outside");
    REQUIRE(command.execute(project));
    const auto frozen = resolveAssetPath(project.tracks.front().frozenFileReference, project);
    REQUIRE(frozen.existsAsFile());
    REQUIRE(frozen.isAChildOf(song.root.getChildFile("frozen_audio")));
}
