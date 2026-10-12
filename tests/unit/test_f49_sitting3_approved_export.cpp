/*
==============================================================================
    F49 stage 3: a publish chooses one kept song, not the file currently at
    the old take path. One case writes two short WAVs and a named version in
    its own temporary directory; it costs about two offline renders and no GUI.
    The expected pitches (440 and 660 Hz) and seconds (2 + 1) come from the
    fixture and the spec, not from another production conversion function.
==============================================================================
*/

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <state/PublishService.h>
#include <state/ProjectVersions.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_cryptography/juce_cryptography.h>
#include <cmath>

using namespace MusiqueBox;

namespace {

struct ExportFolder {
    juce::File dir;
    ExportFolder() : dir(juce::File::getSpecialLocation(juce::File::tempDirectory)
                              .getChildFile("tocco_f49_approved_export")) {
        dir.deleteRecursively();
        dir.createDirectory();
    }
    ~ExportFolder() { dir.deleteRecursively(); }
};

void writeTake(const juce::File& file, double hz) {
    file.getParentDirectory().createDirectory();
    file.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(
        new juce::FileOutputStream(file), 44100, 1, 24, {}, 0));
    REQUIRE(writer != nullptr);
    juce::AudioBuffer<float> samples(1, 6 * 44100);
    for (int i = 0; i < samples.getNumSamples(); ++i)
        samples.setSample(0, i, 0.4f * std::sin(2.0 * juce::MathConstants<double>::pi * hz * i / 44100.0));
    REQUIRE(writer->writeFromAudioSampleBuffer(samples, 0, samples.getNumSamples()));
}

ProjectState recordedSong(const juce::File& dir) {
    ProjectState project;
    project.bpm = 120.0;
    project.tempoMap.events = {{"tempo_1", 0.0, 120.0, TempoCurveType::Step},
                               {"tempo_2", 4.0, 60.0, TempoCurveType::Step}};
    project.projectFilePath = dir.getChildFile("Approved.mbx").getFullPathName().toStdString();
    project.sandboxProjectRoot = dir.getFullPathName().toStdString();
    Track track;
    track.id = "trk_take";
    track.name = "Take";
    track.type = TrackType::Audio;
    Region region;
    region.id = "rgn_take";
    region.type = RegionType::Audio;
    region.startBeat = 0.0;
    region.lengthBeats = 8.0;
    region.fileReference = "audio/take.wav";
    track.regions.push_back(region);
    project.tracks.push_back(track);
    return project;
}

double sampleAt(const juce::File& file, int index) {
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    REQUIRE(reader != nullptr);
    juce::AudioBuffer<float> one(2, 1);
    REQUIRE(reader->read(&one, 0, 1, index, true, true));
    return one.getSample(0, 0);
}

} // namespace

TEST_CASE("F49 s3: publish the kept take and one fixed second of tail", "[f49][publish]") {
    ExportFolder folder;
    auto song = recordedSong(folder.dir);
    const auto take = folder.dir.getChildFile("audio/take.wav");
    writeTake(take, 440.0);
    const auto plan = planVersion(song, "Vocal I like", "");
    REQUIRE(plan.ok);
    const auto kept = writeVersion(plan, {}, {});
    REQUIRE(kept.ok);
    writeTake(take, 660.0);

    PublishParams params;
    params.destinationFolder = folder.dir.getFullPathName().toStdString();
    params.sourceVersionId = kept.version.id;
    params.tailMode = "fixed";
    params.tailSeconds = 1.0;
    const auto result = PublishService::publishSong(song, params);
    REQUIRE(result.success);
    REQUIRE(result.sourceRevision == kept.version.revision);
    REQUIRE(result.sourceVersionId == kept.version.id);
    // Four beats at 120 BPM + four at 60 BPM = six seconds; fixed tail = seven.
    REQUIRE(result.renderedSeconds == Catch::Approx(7.0).margin(0.001));
    REQUIRE(result.songCard.durationSeconds == Catch::Approx(7.0).margin(0.001));
    REQUIRE(juce::File(result.exportedAudioPath).existsAsFile());
    // At 1/880 s, 440 Hz is at a zero crossing and 660 Hz is at its trough.
    // This hears the VERSION'S take; a metadata-only export would play 660 Hz.
    REQUIRE(std::abs(sampleAt(juce::File(result.exportedAudioPath), 50)) < 0.03);
    REQUIRE_FALSE(take.hasIdenticalContentTo(juce::File(result.exportedAudioPath)));

#if JUCE_WINDOWS
    params.format = "mp3";
    params.tailMode = "none";
    const auto compressed = PublishService::publishSong(song, params);
    REQUIRE(compressed.success);
    REQUIRE(compressed.renderedSeconds == Catch::Approx(6.0).margin(0.001));
    REQUIRE(juce::File(compressed.exportedAudioPath).existsAsFile());
    REQUIRE(compressed.songCard.sourceRevision == kept.version.revision);
#endif

    params.format = "wav";
    params.tailMode = "auto";
    params.tailSeconds = 2.0;
    const auto automatic = PublishService::publishSong(song, params);
    REQUIRE(automatic.success);
    // No effect rings after beat 8, so auto stops at its 0.5 s silence hold,
    // before the explicitly bounded two-second maximum.
    REQUIRE(automatic.renderedSeconds == Catch::Approx(6.5).margin(0.001));
    REQUIRE(automatic.renderedSeconds < 8.0);

    // A later optional artifact must not replace the previously approved mix.
    const auto oldMaster = juce::File(result.exportedAudioPath);
    const auto oldHash = juce::SHA256(oldMaster).toHexString();
    auto muted = song;
    muted.tracks.front().isMuted = true;
    params.sourceVersionId.clear();
    params.format = "wav";
    params.exportStems = true;
    const auto refused = PublishService::publishSong(muted, params);
    REQUIRE_FALSE(refused.success);
    REQUIRE(refused.errorMessage.find("Stem export failed") != std::string::npos);
    REQUIRE(juce::SHA256(oldMaster).toHexString() == oldHash);
}
