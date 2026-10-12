/*
==============================================================================
    test_r22_sitting2_a_warning_not_a_funeral.cpp

    Milestone R22 Sitting 2 -- "A missing file is a warning, not a funeral."

    The expected values come from the requirement (Rule 25):

      * THREE regions survive a load in which one file is missing -- three,
        because the requirement is that a missing file costs one region's audio
        and nothing else. Before this milestone the answer was zero: the parse
        aborted and Sowily lost the arrangement, the tempo map and the mixes;
      * ONE warning, naming the file, because "an asset is missing" is not
        something a person can act on;
      * the two intact regions RENDER non-silent audio through the real offline
        renderer, so a load that "succeeds" while quietly emptying the song
        still fails this test.
==============================================================================
*/

#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <state/PathUtils.h>
#include <state/UndoStack.h>
#include <engine/OfflineRenderService.h>
#include <shadow/ShadowState.h>
#include <ui/AppMenuBarModel.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>

using namespace MusiqueBox;

namespace {

void writeToneFile(const juce::File& target, float freq) {
    target.getParentDirectory().createDirectory();
    if (target.existsAsFile()) target.deleteFile();
    auto stream = std::make_unique<juce::FileOutputStream>(target);
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wav.createWriterFor(stream.release(), 44100.0, 1, 16, {}, 0));
    REQUIRE(writer != nullptr);
    const int numSamples = 44100 * 2;   // 2 s = 4 beats at 120 BPM
    juce::AudioBuffer<float> buf(1, numSamples);
    for (int s = 0; s < numSamples; ++s) {
        buf.setSample(0, s, 0.5f * std::sin(2.0f * juce::MathConstants<float>::pi * freq * static_cast<float>(s) / 44100.0f));
    }
    writer->writeFromAudioSampleBuffer(buf, 0, numSamples);
}

float renderPeakForTrack(const ProjectState& project, const std::string& trackId) {
    OfflineRenderParams params;
    params.startBeat = 0.0;
    params.endBeat = 4.0;
    params.sampleRate = 44100;
    params.targetTrackOrBusId = trackId;
    OfflineRenderResult res = OfflineRenderService::renderToBuffer(project, params);
    if (!res.success) return -1.0f;
    return res.peakMagnitude;
}

/** A saved three-track song whose audio lives in <project>/audio/. */
struct ThreeRegionSong {
    juce::File base, root, elsewhere;
    juce::File projFile;

    explicit ThreeRegionSong(const juce::String& name) {
        base = juce::File::getSpecialLocation(juce::File::tempDirectory)
                   .getChildFile("ToccoTest_R22s2_" + name);
        if (base.exists()) base.deleteRecursively();
        root = base.getChildFile("SongFolder");
        elsewhere = base.getChildFile("Elsewhere");
        root.createDirectory();
        elsewhere.createDirectory();
        projFile = root.getChildFile("song.tocco");

        ProjectState project;
        project.bpm = 120.0;
        project.projectFilePath = projFile.getFullPathName().toStdString();

        const char* names[3] = { "one.wav", "two.wav", "three.wav" };
        const float freqs[3] = { 220.0f, 440.0f, 660.0f };
        for (int i = 0; i < 3; ++i) {
            juce::File wav = root.getChildFile("audio").getChildFile(names[i]);
            writeToneFile(wav, freqs[i]);

            Track t;
            t.id = "trk_" + std::to_string(i + 1);
            t.name = std::string("Track ") + std::to_string(i + 1);
            t.type = TrackType::Audio;
            t.isTimebaseMusical = false;

            Region r;
            r.id = "rgn_" + std::to_string(i + 1);
            r.name = names[i];
            r.type = RegionType::Audio;
            r.startBeat = 0.0;
            r.lengthBeats = 4.0;
            r.fileReference = std::string("audio/") + names[i];
            t.regions.push_back(r);
            project.tracks.push_back(t);
        }
        projFile.replaceWithText(juce::String(serializeProject(project, 0.0, false)));
    }

    juce::File audioFile(const char* name) const { return root.getChildFile("audio").getChildFile(name); }

    ProjectState load(std::vector<AssetWarning>& outWarnings, std::string& outMessage) const {
        ProjectState loaded;
        LoadProjectCommand cmd(projFile.getFullPathName().toStdString());
        REQUIRE(cmd.execute(loaded));
        outWarnings = cmd.getAssetWarnings();
        outMessage = cmd.getResultMessage();
        return loaded;
    }
};

} // namespace

TEST_CASE("R22 s2 - one missing file costs one region's audio and nothing else", "[r22][r22s2]") {
    ThreeRegionSong song("Missing");
    REQUIRE(song.audioFile("two.wav").deleteFile());

    std::vector<AssetWarning> warnings;
    std::string message;
    ProjectState loaded = song.load(warnings, message);

    // Expected count 3, from the requirement -- not from what the loader emits.
    REQUIRE(loaded.tracks.size() == 3);
    int audioRegions = 0;
    for (const auto& t : loaded.tracks) audioRegions += static_cast<int>(t.regions.size());
    REQUIRE(audioRegions == 3);

    REQUIRE(warnings.size() == 1);
    REQUIRE(message.find("two.wav") != std::string::npos);
    REQUIRE(assetWarningText(warnings[0]).find("two.wav") != std::string::npos);
    // Rule 2 of s2: it names where in the song, as well as which file.
    REQUIRE(assetWarningText(warnings[0]).find("Track 2") != std::string::npos);

    // The song still makes sound where it can, and is honestly silent where it cannot.
    REQUIRE(renderPeakForTrack(loaded, "trk_1") > 0.01f);
    REQUIRE(renderPeakForTrack(loaded, "trk_3") > 0.01f);
    REQUIRE(renderPeakForTrack(loaded, "trk_2") < 0.0001f);
}

TEST_CASE("R22 s2 - relinking a FOLDER repairs every file that moved with it", "[r22][r22s2]") {
    ThreeRegionSong song("RelinkFolder");
    // Two files leave together, the way a folder move actually happens.
    juce::File rescued = song.elsewhere.getChildFile("Rescued");
    rescued.createDirectory();
    REQUIRE(song.audioFile("two.wav").moveFileTo(rescued.getChildFile("two.wav")));
    REQUIRE(song.audioFile("three.wav").moveFileTo(rescued.getChildFile("three.wav")));

    std::vector<AssetWarning> warnings;
    std::string message;
    ProjectState loaded = song.load(warnings, message);
    REQUIRE(warnings.size() == 2);
    REQUIRE(collectUnresolvedAssets(loaded).size() == 2);

    UndoStack stack(50);
    REQUIRE(stack.executeCommand(std::make_unique<RelinkAssetCommand>(rescued.getFullPathName().toStdString()), loaded));

    // One folder, both files back -- the expected value is 0 unresolved, from
    // the requirement that pointing at the folder repairs everything in it.
    REQUIRE(collectUnresolvedAssets(loaded).empty());
    REQUIRE(renderPeakForTrack(loaded, "trk_1") > 0.01f);
    REQUIRE(renderPeakForTrack(loaded, "trk_2") > 0.01f);
    REQUIRE(renderPeakForTrack(loaded, "trk_3") > 0.01f);

    // What relink stored is relative, so a repair does not undo the milestone.
    for (const auto& t : loaded.tracks) {
        for (const auto& r : t.regions) {
            REQUIRE_FALSE(juce::File::isAbsolutePath(juce::String(r.fileReference)));
        }
    }
}

TEST_CASE("R22 s2 - relinking a FILE repairs that one reference, and is undoable", "[r22][r22s2]") {
    ThreeRegionSong song("RelinkFile");
    juce::File moved = song.elsewhere.getChildFile("two.wav");
    REQUIRE(song.audioFile("two.wav").moveFileTo(moved));

    std::vector<AssetWarning> warnings;
    std::string message;
    ProjectState loaded = song.load(warnings, message);
    REQUIRE(warnings.size() == 1);

    const std::string brokenRef = loaded.tracks[1].regions[0].fileReference;

    RelinkAssetCommand relink(moved.getFullPathName().toStdString());
    REQUIRE(relink.execute(loaded));
    REQUIRE(collectUnresolvedAssets(loaded).empty());
    REQUIRE(relink.getResultMessage().find("Relinked 1") != std::string::npos);

    // Rule 5: undoable. Undo puts back the reference it changed -- and NOT the
    // file it copied in. Deleting that copy would make an undo destructive, and
    // the file is now the only one inside the project folder. So the reference
    // reverts and the audio stays; the project is exactly as it was, plus a file
    // in audio/ that nothing points at.
    REQUIRE(relink.undo(loaded));
    REQUIRE(loaded.tracks[1].regions[0].fileReference == brokenRef);
    REQUIRE(loaded.tracks[1].regions[0].takes[0].fileReference == brokenRef);
}

TEST_CASE("R22 s2 - relink refuses honestly when the chosen place holds nothing", "[r22][r22s2]") {
    ThreeRegionSong song("RelinkMiss");
    REQUIRE(song.audioFile("two.wav").moveFileTo(song.elsewhere.getChildFile("two.wav")));

    std::vector<AssetWarning> warnings;
    std::string message;
    ProjectState loaded = song.load(warnings, message);

    juce::File empty = song.elsewhere.getChildFile("NothingHere");
    empty.createDirectory();
    RelinkAssetCommand relink(empty.getFullPathName().toStdString());
    REQUIRE_FALSE(relink.execute(loaded));
    REQUIRE(relink.getErrorMessage().find("does not hold any") != std::string::npos);
    // A refusal changes nothing.
    REQUIRE(collectUnresolvedAssets(loaded).size() == 1);
}

TEST_CASE("R22 s2 - a project full of absolute paths migrates itself, once, out loud", "[r22][r22s2]") {
    // The shape a project saved by an older Tocco (or on another machine) has:
    // every reference an absolute path. Here the paths still resolve, which is
    // the only case a migration can repair.
    juce::File base = juce::File::getSpecialLocation(juce::File::tempDirectory)
                          .getChildFile("ToccoTest_R22s2_Legacy");
    if (base.exists()) base.deleteRecursively();
    juce::File root = base.getChildFile("SongFolder");
    juce::File downloads = base.getChildFile("Downloads");
    root.createDirectory();
    downloads.createDirectory();

    juce::File legacyWav = downloads.getChildFile("old_vocal.wav");
    writeToneFile(legacyWav, 330.0f);

    ProjectState project;
    project.bpm = 120.0;
    project.projectFilePath = root.getChildFile("legacy.tocco").getFullPathName().toStdString();
    Track t;
    t.id = "trk_1";
    t.name = "Vocals";
    t.type = TrackType::Audio;
    t.isTimebaseMusical = false;
    Region r;
    r.id = "rgn_1";
    r.name = "Verse";
    r.type = RegionType::Audio;
    r.lengthBeats = 4.0;
    r.fileReference = legacyWav.getFullPathName().toStdString();   // absolute, on purpose
    Take tk;
    tk.takeId = "take_1";
    tk.fileReference = legacyWav.getFullPathName().toStdString();
    r.takes.push_back(tk);
    r.activeTakeId = "take_1";
    t.regions.push_back(r);
    project.tracks.push_back(t);
    project.referenceTrackPath = legacyWav.getFullPathName().toStdString();

    juce::File projFile(juce::String(project.projectFilePath));
    projFile.replaceWithText(juce::String(serializeProject(project, 0.0, false)));

    ProjectState loaded;
    LoadProjectCommand load(projFile.getFullPathName().toStdString());
    REQUIRE(load.execute(loaded));

    // It says what it did, rather than doing it silently (s2 rule 3).
    REQUIRE_FALSE(load.getMigratedRefs().empty());
    REQUIRE(load.getResultMessage().find("audio folder") != std::string::npos);
    REQUIRE(load.getAssetWarnings().empty());

    // Every surviving reference is relative afterwards, and the song plays.
    REQUIRE_FALSE(juce::File::isAbsolutePath(juce::String(loaded.tracks[0].regions[0].fileReference)));
    REQUIRE_FALSE(juce::File::isAbsolutePath(juce::String(loaded.tracks[0].regions[0].takes[0].fileReference)));
    REQUIRE_FALSE(juce::File::isAbsolutePath(juce::String(loaded.referenceTrackPath)));
    REQUIRE(renderPeakForTrack(loaded, "trk_1") > 0.01f);

    // ...and the copy really is a copy: deleting the original changes nothing.
    REQUIRE(legacyWav.deleteFile());
    REQUIRE(collectUnresolvedAssets(loaded).empty());
}

TEST_CASE("R22 s2 - an unsafe reference is refused for itself alone", "[r22][r22s2]") {
    ThreeRegionSong song("Traversal");
    ProjectState project;
    project.projectFilePath = song.projFile.getFullPathName().toStdString();
    Track t;
    t.id = "trk_1";
    t.type = TrackType::Audio;
    Region r;
    r.id = "rgn_1";
    r.type = RegionType::Audio;
    r.fileReference = "../../secrets.wav";
    t.regions.push_back(r);
    project.tracks.push_back(t);

    auto unresolved = collectUnresolvedAssets(project);
    REQUIRE(unresolved.size() == 1);
    REQUIRE(unresolved[0].reason.find("leaves the project folder") != std::string::npos);
    // Refused for that reference; the region itself is still there.
    REQUIRE(project.tracks[0].regions.size() == 1);
}

TEST_CASE("R22 s2 - Relink Missing Audio is a thing in the File menu", "[r22][r22s2]") {
    bool clicked = false;
    AppMenuBarModel::Callbacks cb;
    cb.relinkMissingAudio = [&clicked] { clicked = true; };
    AppMenuBarModel model(cb);

    juce::PopupMenu menu = model.getMenuForIndex(0, "File");
    bool found = false;
    juce::PopupMenu::MenuItemIterator it(menu, true);
    while (it.next()) {
        if (it.getItem().text == juce::String("Relink Missing Audio...")) found = true;
    }
    REQUIRE(found);

    // And clicking it arrives somewhere: false if the case label or the callback
    // assignment is deleted.
    model.menuItemSelected(AppMenuBarModel::kFileRelinkMissingAudio, 0);
    REQUIRE(clicked);
}

TEST_CASE("F53 s4 - the sync's path memo answers exactly what resolveAssetPath answers", "[f53][r22][pathmemo]") {
    // syncEngineTracks now asks the disk once per FILE, not once per region (105
    // lookups were ~10 ms of every sync on a 100-region song). The memo must give
    // the very same answer, for a found file, a repeated one, a missing one and none.
    ThreeRegionSong song("PathMemo");
    REQUIRE(song.audioFile("two.wav").deleteFile());
    std::vector<AssetWarning> warnings;
    std::string message;
    ProjectState loaded = song.load(warnings, message);

    const std::vector<std::string> refs = { "audio/one.wav", "audio/two.wav", "audio/three.wav",
                                            "audio/one.wav", "", "audio/three.wav", "audio/two.wav" };
    AssetPathMemo memo(loaded);
    for (const auto& ref : refs) {
        INFO("reference '" << ref << "'");
        CHECK(memo.fullPath(ref) == resolveAssetPath(ref, loaded).getFullPathName().toStdString());
    }
    // Two files never share an answer; a found file's answer names that file; a
    // missing one is empty, as resolveAssetPath's is.
    CHECK(memo.fullPath("audio/one.wav") != memo.fullPath("audio/three.wav"));
    CHECK(juce::String(memo.fullPath("audio/three.wav")).endsWith("three.wav"));
    CHECK(memo.fullPath("audio/two.wav").empty());

    // Through the real sync: the found tracks still sound, the missing one is silent.
    CHECK(renderPeakForTrack(loaded, "trk_1") > 0.01f);
    CHECK(renderPeakForTrack(loaded, "trk_3") > 0.01f);
    CHECK(renderPeakForTrack(loaded, "trk_2") < 0.0001f);
    song.base.deleteRecursively();
}