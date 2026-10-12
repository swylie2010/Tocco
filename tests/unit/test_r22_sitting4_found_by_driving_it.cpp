/*
==============================================================================
    test_r22_sitting4_found_by_driving_it.cpp

    Milestone R22, corrections sitting — three defects found by driving the LIVE
    app over MCP with Sowily watching, not by writing a test first.

      1. "Save Project As" into a different folder left the audio behind. R22
         made references relative to the project folder, so writing the project
         file somewhere else re-pointed every one of them at a folder that does
         not hold the audio. The song opened with "1 audio file could not be
         found" and Sowily had to relink his own song. Before R22 references were
         absolute and this happened to work, so it is a regression R22 owes.

      2. Nothing told an agent where the song lives. With every reference now
         relative, an agent cannot turn "audio/vocal.wav" into a file without the
         project folder, and no surface reported it.

      3. An agent can build a song with a track that has nothing on it and never
         notice, because `add_track` always succeeds and the command that FILLS
         the track is the one that fails. Sowily: "He'll make an 8 bar 4 track
         song, but one track will simply not be there." The repair is structural
         rather than a request in a tool description — see projectHealthLine.
==============================================================================
*/

#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <state/PathUtils.h>
#include <shadow/ShadowState.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>

using namespace MusiqueBox;

namespace {

void writeTone(const juce::File& target, float freq = 440.0f) {
    target.getParentDirectory().createDirectory();
    if (target.existsAsFile()) target.deleteFile();
    auto stream = std::make_unique<juce::FileOutputStream>(target);
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wav.createWriterFor(stream.release(), 44100.0, 1, 16, {}, 0));
    REQUIRE(writer != nullptr);
    juce::AudioBuffer<float> buf(1, 22050);
    for (int s = 0; s < 22050; ++s) {
        buf.setSample(0, s, 0.4f * std::sin(2.0f * juce::MathConstants<float>::pi * freq * static_cast<float>(s) / 44100.0f));
    }
    writer->writeFromAudioSampleBuffer(buf, 0, 22050);
}

juce::File freshDir(const juce::String& name) {
    juce::File d = juce::File::getSpecialLocation(juce::File::tempDirectory)
                       .getChildFile("ToccoTest_R22s4_" + name);
    if (d.exists()) d.deleteRecursively();
    d.createDirectory();
    return d;
}

} // namespace

TEST_CASE("R22 s4 - Save As into another folder takes the audio with it", "[r22][r22s4]") {
    juce::File base = freshDir("SaveAs");
    juce::File folderA = base.getChildFile("SongA");
    juce::File folderB = base.getChildFile("SongB");
    folderA.createDirectory();
    folderB.createDirectory();

    juce::File source = base.getChildFile("incoming").getChildFile("bassline.wav");
    writeTone(source);

    ProjectState project;
    project.projectFilePath = folderA.getChildFile("Song.tocco").getFullPathName().toStdString();
    Track t;
    t.id = "trk_1";
    t.name = "Bassline";
    t.type = TrackType::Audio;
    project.tracks.push_back(t);

    REQUIRE(ImportAudioFileCommand("trk_1", source.getFullPathName().toStdString(), 0.0, "rgn_1")
                .execute(project));
    REQUIRE(SaveProjectCommand(project.projectFilePath).execute(project));

    // Now "Save As" into a DIFFERENT folder, which is what broke.
    SaveProjectCommand saveAs(folderB.getChildFile("Song.tocco").getFullPathName().toStdString());
    REQUIRE(saveAs.execute(project));
    REQUIRE_FALSE(saveAs.getCarriedRefs().empty());

    // The expected value comes from the requirement -- "a project is a folder you
    // can copy" -- not from what the saver emits: folder B must hold the audio,
    // and opening B must produce NO missing-file warning at all.
    ProjectState reopened;
    LoadProjectCommand load(folderB.getChildFile("Song.tocco").getFullPathName().toStdString());
    REQUIRE(load.execute(reopened));

    INFO("load said: " << load.getResultMessage());
    REQUIRE(load.getAssetWarnings().empty());
    REQUIRE(reopened.tracks.size() == 1);
    REQUIRE(reopened.tracks[0].regions.size() == 1);
    juce::File landed = resolveAssetPath(reopened.tracks[0].regions[0].fileReference, reopened);
    REQUIRE(landed.existsAsFile());
    REQUIRE(landed.isAChildOf(folderB));

    // ...and folder B stands on its own: delete everything else and it still resolves.
    REQUIRE(folderA.deleteRecursively());
    REQUIRE(base.getChildFile("incoming").deleteRecursively());
    REQUIRE(resolveAssetPath(reopened.tracks[0].regions[0].fileReference, reopened).existsAsFile());
}

TEST_CASE("R22 s4 - the health line speaks only when something is wrong", "[r22][r22s4]") {
    juce::File base = freshDir("Health");
    juce::File wav = base.getChildFile("audio").getChildFile("loop.wav");
    writeTone(wav);

    ProjectState project;
    project.projectFilePath = base.getChildFile("Song.tocco").getFullPathName().toStdString();

    Track full;
    full.id = "trk_full";
    full.name = "Bass";
    full.type = TrackType::Audio;
    project.tracks.push_back(full);
    REQUIRE(ImportAudioFileCommand("trk_full", wav.getFullPathName().toStdString(), 0.0, "rgn_1")
                .execute(project));

    // A healthy project says NOTHING. A guard that talks when all is well is one
    // people learn to skip.
    REQUIRE(projectHealthLine(project).empty());

    // The exact shape Sowily reported: a track that was created and never filled.
    Track empty;
    empty.id = "trk_empty";
    empty.name = "Vocals";
    empty.type = TrackType::Audio;
    project.tracks.push_back(empty);

    const std::string withEmpty = projectHealthLine(project);
    INFO("health line: " << withEmpty);
    REQUIRE_FALSE(withEmpty.empty());
    REQUIRE(withEmpty.find("2 tracks") != std::string::npos);
    REQUIRE(withEmpty.find("1 with nothing on it") != std::string::npos);

    // A BUS is supposed to hold no regions. Counting it would be crying wolf on
    // the one empty track that is correct.
    project.tracks.pop_back();
    Track bus;
    bus.id = "trk_bus";
    bus.name = "Reverb Bus";
    bus.type = TrackType::Bus;
    project.tracks.push_back(bus);
    REQUIRE(projectHealthLine(project).empty());

    // And a missing file is named too, in the same one line.
    project.tracks.pop_back();
    REQUIRE(resolveAssetPath(project.tracks[0].regions[0].fileReference, project).deleteFile());
    const std::string withMissing = projectHealthLine(project);
    INFO("health line: " << withMissing);
    REQUIRE(withMissing.find("1 audio file cannot be found") != std::string::npos);
}

TEST_CASE("R22 s4 - the empty-track case the agent actually produced", "[r22][r22s4]") {
    // Replaying the live sequence exactly: add a track, fail to fill it, add a
    // second track and fill that one. Before this sitting nothing in any result
    // said the first track was a shell.
    juce::File base = freshDir("EmptyTrack");
    juce::File wav = base.getChildFile("audio").getChildFile("loop.wav");
    writeTone(wav);

    ProjectState project;
    project.projectFilePath = base.getChildFile("Song.tocco").getFullPathName().toStdString();

    REQUIRE(AddTrackCommand("trk_bass", "Bass", TrackType::Audio).execute(project));

    // The fill step is refused, exactly as the live path policy refused it.
    ImportAudioFileCommand refused("trk_bass",
                                   juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("definitely_not_here").getChildFile("bassline.wav").getFullPathName().toStdString(),
                                   0.0, "rgn_x");
    REQUIRE_FALSE(refused.execute(project));

    REQUIRE(AddTrackCommand("trk_demo", "Bassline", TrackType::Audio).execute(project));
    REQUIRE(ImportAudioFileCommand("trk_demo", wav.getFullPathName().toStdString(), 0.0, "rgn_1")
                .execute(project));

    // Two tracks, one of them a shell -- and now the program says so, in a
    // sentence any surface can hand straight to whoever is driving.
    REQUIRE(project.tracks.size() == 2);
    REQUIRE(project.tracks[0].regions.empty());
    const std::string health = projectHealthLine(project);
    INFO("health line: " << health);
    REQUIRE(health.find("2 tracks") != std::string::npos);
    REQUIRE(health.find("nothing on it") != std::string::npos);
}


TEST_CASE("R22 s4 - a track type nobody recognises is refused, not turned into a drummer",
          "[r22][r22s4]") {
    // Sowily's 8bar_demo.json holds five tracks named "Indie Drive Drums",
    // "Bass Synthesizer", "Lead Vocal", "Shadow Harmony" and "Rhythm Guitar" --
    // and every one of them is type "drummer". The MCP add_track handler read
    //     (typeStr == "audio") ? Audio : ((typeStr == "midi") ? Midi : Drummer)
    // so ANY other string -- "Audio", "synth", "vocal", "" -- became a drummer
    // track wearing the right name. The song looks right in the track list and
    // the vocal never sings. This is the rule that catch-all broke, stated as a
    // test rather than as a comment.
    //
    // The MCP handler is a lambda inside initializeRegistry and cannot be called
    // from here, so this asserts the rule at the source: the dispatch must not
    // contain a fall-through that sends an unmatched type to any track kind.
    juce::File src = juce::File::getCurrentWorkingDirectory().getChildFile("src");
    if (!src.isDirectory()) {
        src = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                  .getParentDirectory().getParentDirectory().getParentDirectory().getChildFile("src");
    }
    REQUIRE(src.isDirectory());
    const juce::String mcp = src.getChildFile("agent").getChildFile("McpServer.cpp").loadFileAsString();
    REQUIRE(mcp.length() > 1000);

    // The exact shape that caused it must be gone...
    REQUIRE(mcp.indexOf("? TrackType::Midi : TrackType::Drummer") < 0);
    // ...and the refusal must be there, naming what it will accept.
    REQUIRE(mcp.contains("is not a track type"));

    // And the four kinds still map to four different kinds, so the repair did not
    // simply delete the feature.
    ProjectState project;
    REQUIRE(AddTrackCommand("t_a", "A", TrackType::Audio).execute(project));
    REQUIRE(AddTrackCommand("t_m", "M", TrackType::Midi).execute(project));
    REQUIRE(AddTrackCommand("t_d", "D", TrackType::Drummer).execute(project));
    REQUIRE(project.tracks[0].type == TrackType::Audio);
    REQUIRE(project.tracks[1].type == TrackType::Midi);
    REQUIRE(project.tracks[2].type == TrackType::Drummer);
}
