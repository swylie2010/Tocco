/*
==============================================================================
    test_r22_sitting1_a_project_owns_its_audio.cpp

    Milestone R22 Sitting 1 -- "A project owns its audio."

    Every expected value below comes from the REQUIREMENT (Rule 25), not from
    what the importer happens to emit:

      * rule 2 says a stored reference is RELATIVE, so the test asserts the
        reference begins "audio/" -- not that it equals whatever ingestAsset
        returned;
      * the samples are compared against the FIXTURE, so a copy that lands in
        the right place with the wrong contents still fails;
      * the whole project directory is MOVED before anything is read, because
        "the song still plays after you move the folder" is the promise, and a
        test that never moves the folder cannot see it broken. F35's own
        portability assertion compared two absolute strings held in memory on
        one machine (R22 s1 rule 6) and could never have failed.
==============================================================================
*/

#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <state/PathUtils.h>
#include <engine/AudioEngine.h>
#include <engine/OfflineRenderService.h>
#include <shadow/ShadowState.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>

#include "TestFixtures.h"

using namespace MusiqueBox;

namespace {

// A tone whose sample values are reproducible, so "the same audio" can be
// checked sample-for-sample rather than by file size.
void writeToneFile(const juce::File& target, int numSamples = 22050, float freq = 440.0f) {
    target.getParentDirectory().createDirectory();
    if (target.existsAsFile()) target.deleteFile();
    auto stream = std::make_unique<juce::FileOutputStream>(target);
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wav.createWriterFor(stream.release(), 44100.0, 1, 16, {}, 0));
    REQUIRE(writer != nullptr);
    juce::AudioBuffer<float> buf(1, numSamples);
    for (int s = 0; s < numSamples; ++s) {
        buf.setSample(0, s, 0.4f * std::sin(2.0f * juce::MathConstants<float>::pi * freq * static_cast<float>(s) / 44100.0f));
    }
    writer->writeFromAudioSampleBuffer(buf, 0, numSamples);
}

bool readSamples(const juce::File& f, juce::AudioBuffer<float>& out) {
    if (!f.existsAsFile()) return false;
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(f));
    if (!reader) return false;
    out.setSize(static_cast<int>(reader->numChannels), static_cast<int>(reader->lengthInSamples));
    reader->read(&out, 0, static_cast<int>(reader->lengthInSamples), 0, true, true);
    return true;
}

bool sameSamples(const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b) {
    if (a.getNumChannels() != b.getNumChannels()) return false;
    if (a.getNumSamples() != b.getNumSamples()) return false;
    for (int c = 0; c < a.getNumChannels(); ++c) {
        for (int s = 0; s < a.getNumSamples(); ++s) {
            if (a.getSample(c, s) != b.getSample(c, s)) return false;
        }
    }
    return true;
}

// Rule 2, stated once: no stored reference anywhere in a project is absolute.
std::vector<std::string> absoluteStoredRefs(const ProjectState& p) {
    std::vector<std::string> bad;
    auto check = [&bad](const std::string& ref) {
        if (!ref.empty() && juce::File::isAbsolutePath(juce::String(ref))) bad.push_back(ref);
    };
    check(p.referenceTrackPath);
    for (const auto& t : p.tracks) {
        check(t.sfzPath);
        check(t.frozenFileReference);
        for (const auto& r : t.regions) {
            check(r.fileReference);
            for (const auto& tk : r.takes) check(tk.fileReference);
        }
    }
    return bad;
}

struct MovableProject {
    juce::File root;
    juce::File outside;
    ProjectState project;

    explicit MovableProject(const juce::String& name) {
        juce::File base = juce::File::getSpecialLocation(juce::File::tempDirectory)
                              .getChildFile("ToccoTest_R22_" + name);
        if (base.exists()) base.deleteRecursively();
        root = base.getChildFile("SongFolder");
        outside = base.getChildFile("Downloads");
        root.createDirectory();
        outside.createDirectory();
        project.projectFilePath = root.getChildFile("song.tocco").getFullPathName().toStdString();
    }

    // Saving and re-opening somewhere else is the whole promise; doing it by
    // hand in every section is how F35 ended up never doing it at all.
    ProjectState saveMoveAndLoad(const juce::String& movedName,
                                 std::vector<AssetWarning>* outWarnings = nullptr) {
        std::string json = serializeProject(project, 0.0, false);
        juce::File projFile(juce::String(project.projectFilePath));
        projFile.replaceWithText(juce::String(json));

        juce::File moved = root.getParentDirectory().getChildFile(movedName);
        if (moved.exists()) moved.deleteRecursively();
        REQUIRE(root.copyDirectoryTo(moved));
        REQUIRE(root.deleteRecursively());

        ProjectState reloaded;
        LoadProjectCommand load(moved.getChildFile(projFile.getFileName()).getFullPathName().toStdString());
        REQUIRE(load.execute(reloaded));
        if (outWarnings) *outWarnings = load.getAssetWarnings();
        return reloaded;
    }
};

} // namespace

TEST_CASE("R22 s1 - an imported file comes into the project and survives the move", "[r22][r22s1]") {
    MovableProject mp("Import");
    juce::File fixture = mp.outside.getChildFile("vocal_take_3.wav");
    writeToneFile(fixture);
    juce::AudioBuffer<float> fixtureSamples;
    REQUIRE(readSamples(fixture, fixtureSamples));

    Track track;
    track.id = "trk_1";
    track.name = "Vocals";
    track.type = TrackType::Audio;
    mp.project.tracks.push_back(track);

    ImportAudioFileCommand cmd("trk_1", fixture.getFullPathName().toStdString(), 0.0, "rgn_1");
    REQUIRE(cmd.execute(mp.project));

    // Expected form from rule 2: relative, and under the project's audio folder.
    const std::string storedRef = mp.project.tracks[0].regions[0].fileReference;
    REQUIRE(storedRef.rfind("audio/", 0) == 0);
    REQUIRE_FALSE(juce::File::isAbsolutePath(juce::String(storedRef)));
    REQUIRE(absoluteStoredRefs(mp.project).empty());

    ProjectState reloaded = mp.saveMoveAndLoad("SongFolder_Moved");
    REQUIRE(reloaded.tracks.size() == 1);
    REQUIRE(reloaded.tracks[0].regions.size() == 1);
    REQUIRE(reloaded.tracks[0].regions[0].fileReference == storedRef);

    juce::File resolved = resolveAssetPath(reloaded.tracks[0].regions[0].fileReference, reloaded);
    REQUIRE(resolved.existsAsFile());
    REQUIRE(resolved.getFileName() == juce::String("vocal_take_3.wav"));

    juce::AudioBuffer<float> movedSamples;
    REQUIRE(readSamples(resolved, movedSamples));
    REQUIRE(sameSamples(fixtureSamples, movedSamples));

    // Sowily's half, mechanised: the file he imported from is gone, and the song
    // still finds its audio.
    REQUIRE(fixture.deleteFile());
    REQUIRE(resolveAssetPath(reloaded.tracks[0].regions[0].fileReference, reloaded).existsAsFile());
}

TEST_CASE("R22 s1 - a take's reference survives the move", "[r22][r22s1]") {
    MovableProject mp("Take");
    juce::File fixture = mp.outside.getChildFile("ai_take.wav");
    writeToneFile(fixture, 22050, 330.0f);
    juce::AudioBuffer<float> fixtureSamples;
    REQUIRE(readSamples(fixture, fixtureSamples));

    Track track;
    track.id = "trk_1";
    track.name = "Lead";
    track.type = TrackType::Audio;
    Region region;
    region.id = "rgn_1";
    region.name = "Verse";
    region.type = RegionType::Audio;
    region.lengthBeats = 4.0;
    track.regions.push_back(region);
    mp.project.tracks.push_back(track);

    RegenerateVocalTakeCommand regen("rgn_1", fixture.getFullPathName().toStdString(),
                                     0.0, 0.0, "fable-tenor-v2", "v1", "{}", 0.0, 4.0);
    REQUIRE(regen.execute(mp.project));
    REQUIRE(absoluteStoredRefs(mp.project).empty());

    const auto& takes = mp.project.tracks[0].regions[0].takes;
    REQUIRE(takes.size() >= 1);
    const std::string takeRef = takes.back().fileReference;
    REQUIRE(takeRef.rfind("audio/", 0) == 0);

    ProjectState reloaded = mp.saveMoveAndLoad("TakeFolder_Moved");
    const auto& reloadedTakes = reloaded.tracks[0].regions[0].takes;
    REQUIRE(reloadedTakes.back().fileReference == takeRef);
    juce::File resolved = resolveAssetPath(reloadedTakes.back().fileReference, reloaded);
    REQUIRE(resolved.existsAsFile());
    juce::AudioBuffer<float> movedSamples;
    REQUIRE(readSamples(resolved, movedSamples));
    REQUIRE(sameSamples(fixtureSamples, movedSamples));
}

TEST_CASE("R22 s1 - a frozen track's reference is relative and survives the move", "[r22][r22s1]") {
    MovableProject mp("Freeze");
    juce::File fixture = mp.outside.getChildFile("guitar.wav");
    writeToneFile(fixture, 88200, 220.0f);

    Track track;
    track.id = "trk_1";
    track.name = "Guitar";
    track.type = TrackType::Audio;
    mp.project.tracks.push_back(track);
    ImportAudioFileCommand imp("trk_1", fixture.getFullPathName().toStdString(), 0.0, "rgn_1");
    REQUIRE(imp.execute(mp.project));

    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    FreezeTrackCommand freeze(engine, "trk_1");
    REQUIRE(freeze.execute(mp.project));

    const std::string frozenRef = mp.project.tracks[0].frozenFileReference;
    // Rule 2's expected form, not the renderer's output path.
    REQUIRE_FALSE(frozenRef.empty());
    REQUIRE_FALSE(juce::File::isAbsolutePath(juce::String(frozenRef)));
    REQUIRE(absoluteStoredRefs(mp.project).empty());

    ProjectState reloaded = mp.saveMoveAndLoad("FreezeFolder_Moved");
    REQUIRE(reloaded.tracks[0].isFrozen);
    REQUIRE(reloaded.tracks[0].frozenFileReference == frozenRef);
    REQUIRE(resolveAssetPath(reloaded.tracks[0].frozenFileReference, reloaded).existsAsFile());
}

TEST_CASE("R22 s1 - an SFZ reference and the reference track survive the move", "[r22][r22s1]") {
    MovableProject mp("Sfz");

    juce::File sfzSource = mp.outside.getChildFile("piano.sfz");
    sfzSource.replaceWithText("<region> sample=none.wav");
    writeToneFile(mp.outside.getChildFile("none.wav"), 22050, 440.0f);
    juce::File refSource = mp.outside.getChildFile("reference_mix.wav");
    writeToneFile(refSource, 22050, 660.0f);

    Track track;
    track.id = "trk_1";
    track.name = "Keys";
    track.type = TrackType::Midi;
    mp.project.tracks.push_back(track);

    std::string err;
    std::string sfzRef = ingestAsset(mp.project, sfzSource, err);
    REQUIRE(err.empty());
    REQUIRE(sfzRef.rfind("audio/", 0) == 0);
    REQUIRE(resolveAssetPath(sfzRef, mp.project).getSiblingFile("none.wav").existsAsFile());
    mp.project.tracks[0].sfzPath = sfzRef;

    // F33c s3 rule 1 removed the engine-less constructor: a reference track that
    // is copied into the project and never loaded is the defect that sitting
    // fixes, so the command cannot be built without an engine to load it into.
    // The assertions below are unchanged -- this test is about where the file
    // lands, not about what the engine does with it.
    auto engineOwner = TestFixtures::makeEngine();
    ImportReferenceTrackCommand refCmd(*engineOwner, refSource.getFullPathName().toStdString());
    REQUIRE(refCmd.execute(mp.project));
    REQUIRE(mp.project.referenceTrackPath.rfind("audio/", 0) == 0);
    REQUIRE(absoluteStoredRefs(mp.project).empty());

    ProjectState reloaded = mp.saveMoveAndLoad("SfzFolder_Moved");
    REQUIRE(reloaded.tracks[0].sfzPath.rfind("audio/sfz/", 0) == 0);
    REQUIRE(resolveAssetPath(reloaded.tracks[0].sfzPath, reloaded).existsAsFile());
    REQUIRE(resolveAssetPath(reloaded.tracks[0].sfzPath, reloaded)
                .getSiblingFile("none.wav").existsAsFile());
    REQUIRE(resolveAssetPath(reloaded.referenceTrackPath, reloaded).existsAsFile());
    REQUIRE(absoluteStoredRefs(reloaded).empty());
}

double positiveCrossingFrequency(const juce::AudioBuffer<float>& buffer) {
    const int from = 8820;  // 0.2 s: after the note attack
    const int to = std::min(buffer.getNumSamples(), 26460); // 0.6 s
    if (to <= from + 1) return 0.0;
    int crossings = 0;
    for (int i = from + 1; i < to; ++i)
        if (buffer.getSample(0, i - 1) <= 0.0f && buffer.getSample(0, i) > 0.0f)
            ++crossings;
    return static_cast<double>(crossings) * 44100.0 / (to - from);
}

TEST_CASE("F51 - an imported SFZ keeps its decoded sound across Save As", "[f51][sfz_ownership]") {
    MovableProject mp("F51_ImportedSfz");
    const auto sample = mp.outside.getChildFile("samples").getChildFile("tone with spaces.wav");
    writeToneFile(sample, 44100, 440.0f);
    const auto index = mp.outside.getChildFile("keys.sfz");
    REQUIRE(index.replaceWithText("<region> sample=samples/tone with spaces.wav key=60"));

    std::string error;
    const auto ref = ingestAsset(mp.project, index, error);
    INFO(error);
    REQUIRE_FALSE(ref.empty());
    Track track;
    track.id = "keys";
    track.name = "Keys";
    track.type = TrackType::Midi;
    track.sfzPath = ref;
    Region region;
    region.id = "part";
    region.type = RegionType::Midi;
    region.lengthBeats = 4.0;
    region.midiNotes.push_back({"note", 60, 0.0, 2.0, 0.8f});
    track.regions.push_back(region);
    mp.project.tracks.push_back(track);

    OfflineRenderParams params;
    params.startBeat = 0.0;
    params.endBeat = 4.0;
    params.sampleRate = 44100;
    const auto before = OfflineRenderService::renderToBuffer(mp.project, params);
    INFO(before.errorMessage);
    REQUIRE(before.success);
    REQUIRE(before.peakMagnitude > 0.01f);
    REQUIRE(positiveCrossingFrequency(before.buffer) > 400.0);
    REQUIRE(positiveCrossingFrequency(before.buffer) < 480.0);

    const auto destination = mp.root.getParentDirectory().getChildFile("SaveAs")
        .getChildFile("keys.tocco");
    SaveProjectCommand save(destination.getFullPathName().toStdString());
    INFO(save.getErrorMessage());
    REQUIRE(save.execute(mp.project));
    REQUIRE(mp.root.deleteRecursively());

    ProjectState reopened;
    LoadProjectCommand load(destination.getFullPathName().toStdString());
    INFO(load.getErrorMessage());
    REQUIRE(load.execute(reopened));
    const auto carriedIndex = resolveAssetPath(reopened.tracks[0].sfzPath, reopened);
    REQUIRE(carriedIndex.existsAsFile());
    const auto carriedSample = carriedIndex.getParentDirectory()
        .getChildFile("samples/tone with spaces.wav");
    REQUIRE(carriedSample.existsAsFile());
    REQUIRE(carriedSample.hasIdenticalContentTo(sample));

    const auto after = OfflineRenderService::renderToBuffer(reopened, params);
    INFO(after.errorMessage);
    REQUIRE(after.success);
    REQUIRE(after.peakMagnitude > 0.01f);
    REQUIRE(positiveCrossingFrequency(after.buffer) > 400.0);
    REQUIRE(positiveCrossingFrequency(after.buffer) < 480.0);
    REQUIRE(after.buffer.getNumSamples() == before.buffer.getNumSamples());
    REQUIRE(sameSamples(before.buffer, after.buffer));
}

TEST_CASE("F51 - a missing SFZ sample prevents an incomplete Save As", "[f51][sfz_ownership]") {
    MovableProject mp("F51_MissingSfzSample");
    const auto sample = mp.outside.getChildFile("lost.wav");
    writeToneFile(sample);
    const auto index = mp.outside.getChildFile("keys.sfz");
    REQUIRE(index.replaceWithText("<region> sample=lost.wav key=60"));
    std::string error;
    const auto ref = ingestAsset(mp.project, index, error);
    INFO(error);
    REQUIRE_FALSE(ref.empty());
    Track track;
    track.id = "keys";
    track.type = TrackType::Midi;
    track.sfzPath = ref;
    mp.project.tracks.push_back(track);
    REQUIRE(resolveAssetPath(ref, mp.project).getSiblingFile("lost.wav").deleteFile());

    const auto destination = mp.root.getParentDirectory().getChildFile("SaveAs")
        .getChildFile("keys.tocco");
    SaveProjectCommand save(destination.getFullPathName().toStdString());
    REQUIRE_FALSE(save.execute(mp.project));
    REQUIRE(save.getErrorMessage().find("lost.wav") != std::string::npos);
    REQUIRE_FALSE(destination.existsAsFile());
    REQUIRE(mp.project.tracks[0].sfzPath == ref);
}

TEST_CASE("F51 - an incomplete local shipped-index alias cannot shadow its pack",
          "[f51][sfz_ownership]") {
    const auto root = juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getChildFile("ToccoTest_F51_SfzShadow");
    root.deleteRecursively();
    REQUIRE(root.createDirectory());
    const std::string ref = "assets/sounds/acoustic_piano/PianoFB small 20200401.sfz";
    const auto installed = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
        .getParentDirectory().getChildFile(ref);
    REQUIRE(installed.existsAsFile());
    const auto local = root.getChildFile(ref);
    REQUIRE(local.getParentDirectory().createDirectory());
    REQUIRE(installed.copyFileTo(local));
    ProjectState project;
    project.projectFilePath = root.getChildFile("song.tocco").getFullPathName().toStdString();
    REQUIRE(resolveAssetPath(ref, project) == installed);

    writeToneFile(local.getSiblingFile("custom.wav"));
    REQUIRE(local.replaceWithText("<region> sample=custom.wav key=60"));
    REQUIRE(resolveAssetPath(ref, project) == local);
    REQUIRE(root.deleteRecursively());
}

TEST_CASE("R22 s1 - ingest never overwrites a different file that shares a name", "[r22][r22s1]") {
    MovableProject mp("Collision");
    juce::File a = mp.outside.getChildFile("A").getChildFile("vocal.wav");
    juce::File b = mp.outside.getChildFile("B").getChildFile("vocal.wav");
    writeToneFile(a, 22050, 440.0f);
    writeToneFile(b, 22050, 880.0f);   // deliberately DIFFERENT audio, same name

    std::string err;
    std::string refA = ingestAsset(mp.project, a, err);
    REQUIRE(err.empty());
    std::string refB = ingestAsset(mp.project, b, err);
    REQUIRE(err.empty());
    REQUIRE(refA != refB);

    juce::AudioBuffer<float> fromA, fromB, srcA, srcB;
    REQUIRE(readSamples(resolveAssetPath(refA, mp.project), fromA));
    REQUIRE(readSamples(resolveAssetPath(refB, mp.project), fromB));
    REQUIRE(readSamples(a, srcA));
    REQUIRE(readSamples(b, srcB));
    REQUIRE(sameSamples(srcA, fromA));
    REQUIRE(sameSamples(srcB, fromB));

    // The same file twice is one copy, not two: ingest is idempotent.
    std::string refAAgain = ingestAsset(mp.project, a, err);
    REQUIRE(refAAgain == refA);
}
