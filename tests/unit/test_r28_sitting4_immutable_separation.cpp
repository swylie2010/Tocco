#include <catch2/catch_test_macros.hpp>
#include <agent/ServiceRegistry.h>
#include <engine/StemSeparator.h>
#include <state/CommandVocabulary.h>
#include <shadow/ShadowState.h>

#include <juce_audio_formats/juce_audio_formats.h>
#include <atomic>
#include <cmath>
#include <map>

using namespace MusiqueBox;

namespace {

struct TempSong {
    TempSong() {
        root = juce::File::getSpecialLocation(juce::File::tempDirectory)
            .getChildFile("ToccoTest_R28s4_" + juce::Uuid().toString());
        REQUIRE(root.createDirectory());
    }
    ~TempSong() { root.deleteRecursively(); }
    juce::File root;
};

void registerSeparator() {
    auto& registry = ServiceRegistry::getInstance();
    registry.clearForTesting();
    const auto manifest = juce::File::getCurrentWorkingDirectory()
        .getChildFile("assets").getChildFile("services").getChildFile("stem_separator.json");
    REQUIRE(registry.registerServiceFromJson(juce::JSON::parse(manifest), manifest));
}

juce::File writeFixture(const juce::File& root, const std::string& name, double frequency) {
    const auto file = root.getChildFile(name);
    juce::AudioBuffer<float> audio(1, 8000);
    for (int i = 0; i < audio.getNumSamples(); ++i)
        audio.setSample(0, i, 0.25f * std::sin(
            juce::MathConstants<double>::twoPi * frequency * i / 8000.0));
    juce::WavAudioFormat wav;
    auto stream = file.createOutputStream();
    REQUIRE(stream != nullptr);
    auto writer = std::unique_ptr<juce::AudioFormatWriter>(
        wav.createWriterFor(stream.release(), 8000.0, 1, 16, {}, 0));
    REQUIRE(writer != nullptr);
    REQUIRE(writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples()));
    return file;
}

std::map<std::string, juce::MemoryBlock> snapshot(const StemSeparationResult& result) {
    std::map<std::string, juce::MemoryBlock> bytes;
    for (const auto& [name, file] : result.stemFiles) {
        juce::MemoryBlock data;
        REQUIRE(file.loadFileAsData(data));
        bytes[name] = data;
    }
    return bytes;
}

void requireDecodable(const StemSeparationResult& result) {
    REQUIRE(result.stemFiles.size() == 4);
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    for (const auto& [name, file] : result.stemFiles) {
        INFO(name);
        auto reader = std::unique_ptr<juce::AudioFormatReader>(formats.createReaderFor(file));
        REQUIRE(reader != nullptr);
        REQUIRE(reader->numChannels > 0);
        REQUIRE(reader->sampleRate > 0.0);
        REQUIRE(reader->lengthInSamples > 0);
    }
}

int publishedGenerationCount(const juce::File& root) {
    int count = 0;
    for (const auto& child : root.findChildFiles(juce::File::findDirectories, false))
        if (!child.getFileName().startsWithChar('.')) ++count;
    return count;
}

} // namespace

TEST_CASE("R28 separation generations remain immutable through consecutive splits and undo redo", "[r28][sitting4]") {
    registerSeparator();
    TempSong song;
    const auto sourceA = writeFixture(song.root, "source-a.wav", 110.0);
    const auto sourceB = writeFixture(song.root, "source-b.wav", 880.0);
    const auto outputRoot = song.root.getChildFile("audio").getChildFile("stems");

    const auto first = StemSeparator::separateAudioFile(sourceA, outputRoot, 8000.0);
    REQUIRE(first.success);
    const auto firstBytes = snapshot(first);
    const auto second = StemSeparator::separateAudioFile(sourceB, outputRoot, 8000.0);
    REQUIRE(second.success);
    const auto secondBytes = snapshot(second);
    REQUIRE(first.stemFiles.at("vocals").getParentDirectory()
        != second.stemFiles.at("vocals").getParentDirectory());
    requireDecodable(first);
    requireDecodable(second);

    ProjectState project;
    project.projectFilePath = song.root.getChildFile("song.tocco").getFullPathName().toStdString();
    project.sandboxProjectRoot = song.root.getFullPathName().toStdString();
    SeparateStemsCommand addFirst(first);
    SeparateStemsCommand addSecond(second);
    REQUIRE(addFirst.execute(project));
    REQUIRE(addSecond.execute(project));
    REQUIRE(project.tracks.size() == 8);
    REQUIRE(addSecond.undo(project));
    REQUIRE(project.tracks.size() == 4);
    REQUIRE(addSecond.execute(project));
    REQUIRE(project.tracks.size() == 8);
    for (const auto& track : project.tracks)
        REQUIRE_FALSE(juce::File::isAbsolutePath(track.regions.front().fileReference));

    REQUIRE(snapshot(first) == firstBytes);
    REQUIRE(snapshot(second) == secondBytes);
    requireDecodable(first);
    requireDecodable(second);
}

TEST_CASE("R28 writer failure and mid-write cancellation publish nothing", "[r28][sitting4]") {
    registerSeparator();
    TempSong song;
    const auto source = writeFixture(song.root, "source.wav", 220.0);
    const auto outputRoot = song.root.getChildFile("audio").getChildFile("stems");
    const auto baseline = StemSeparator::separateAudioFile(source, outputRoot, 8000.0);
    REQUIRE(baseline.success);
    const auto baselineBytes = snapshot(baseline);
    REQUIRE(publishedGenerationCount(outputRoot) == 1);

    StemSeparationWriteHooks failThird;
    failThird.allowWrite = [](const std::string&, size_t index) { return index != 2; };
    const auto failed = StemSeparator::separateAudioFile(source, outputRoot, 8000.0, {}, failThird);
    REQUIRE_FALSE(failed.success);
    REQUIRE(failed.stemFiles.empty());
    REQUIRE(publishedGenerationCount(outputRoot) == 1);
    REQUIRE(snapshot(baseline) == baselineBytes);

    std::atomic<bool> cancelled{false};
    StemSeparationWriteHooks cancelAfterSecond;
    cancelAfterSecond.afterWrite = [&cancelled](const std::string&, size_t index) {
        if (index == 1) cancelled = true;
    };
    const auto cancelledResult = StemSeparator::separateAudioFile(
        source, outputRoot, 8000.0, [&cancelled] { return cancelled.load(); }, cancelAfterSecond);
    REQUIRE_FALSE(cancelledResult.success);
    REQUIRE(cancelledResult.stemFiles.empty());
    REQUIRE(publishedGenerationCount(outputRoot) == 1);
    REQUIRE(snapshot(baseline) == baselineBytes);
}

TEST_CASE("R28 incomplete completion cannot partially mutate a song", "[r28][sitting4]") {
    registerSeparator();
    TempSong song;
    const auto source = writeFixture(song.root, "source.wav", 330.0);
    const auto outputRoot = song.root.getChildFile("audio").getChildFile("stems");
    auto incomplete = StemSeparator::separateAudioFile(source, outputRoot, 8000.0);
    REQUIRE(incomplete.success);
    incomplete.stemFiles.erase("other");

    ProjectState project;
    project.projectFilePath = song.root.getChildFile("song.tocco").getFullPathName().toStdString();
    project.sandboxProjectRoot = song.root.getFullPathName().toStdString();
    const auto before = serializeProject(project, 0.0, false);
    SeparateStemsCommand command(incomplete);
    REQUIRE_FALSE(command.execute(project));
    REQUIRE(serializeProject(project, 0.0, false) == before);
}
