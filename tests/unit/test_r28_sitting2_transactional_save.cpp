/* R28 sitting 2: a save is one transaction, including its media and history. */

#include <catch2/catch_test_macros.hpp>
#include <engine/AudioEngine.h>
#include <shadow/ShadowState.h>
#include <state/CommandVocabulary.h>
#include <state/PathUtils.h>
#include <state/ProjectFilePolicy.h>
#include <state/ProjectPersistence.h>
#include <state/UndoStack.h>
#include <ui/MainComponent.h>
#include "TestFixtures.h"
#include "DeleteAtExit.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_cryptography/juce_cryptography.h>
#include <cmath>

using namespace MusiqueBox;

namespace {

juce::File freshDir(const juce::String& name)
{
    auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                   .getChildFile("ToccoTest_R28s2_" + name + "_" + juce::Uuid().toString());
    REQUIRE(dir.createDirectory());
    return TestTempDirs::deleteAtExit(dir);   // 2026-10-18: these were never deleted
}

void writeTone(const juce::File& target, double frequency)
{
    target.getParentDirectory().createDirectory();
    REQUIRE(target.getParentDirectory().isDirectory());
    auto stream = std::make_unique<juce::FileOutputStream>(target);
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wav.createWriterFor(stream.release(), 44100.0, 1, 16, {}, 0));
    REQUIRE(writer != nullptr);
    juce::AudioBuffer<float> samples(1, 22050);
    for (int i = 0; i < samples.getNumSamples(); ++i)
        samples.setSample(0, i, 0.4f * std::sin(juce::MathConstants<double>::twoPi
                                               * frequency * static_cast<double>(i) / 44100.0));
    REQUIRE(writer->writeFromAudioSampleBuffer(samples, 0, samples.getNumSamples()));
}

double decodedFrequency(const juce::File& file)
{
    juce::WavAudioFormat wav;
    auto input = file.createInputStream();
    std::unique_ptr<juce::AudioFormatReader> reader(wav.createReaderFor(input.release(), true));
    REQUIRE(reader != nullptr);
    const int sampleCount = static_cast<int>(std::min<juce::int64>(reader->lengthInSamples, 22050));
    juce::AudioBuffer<float> samples(1, sampleCount);
    REQUIRE(reader->read(&samples, 0, sampleCount, 0, true, false));
    int positiveCrossings = 0;
    for (int i = 1; i < sampleCount; ++i)
        if (samples.getSample(0, i - 1) <= 0.0f && samples.getSample(0, i) > 0.0f)
            ++positiveCrossings;
    return positiveCrossings * reader->sampleRate / static_cast<double>(sampleCount);
}

std::string fileHash(const juce::File& file)
{
    return juce::SHA256(file).toHexString().toStdString();
}

ProjectState audioProject(const juce::File& projectFile, const std::string& ref = "audio/shared.wav")
{
    ProjectState project;
    project.projectFilePath = projectFile.getFullPathName().toStdString();
    Track track;
    track.id = "trk_audio";
    track.name = "Audio";
    track.type = TrackType::Audio;
    Region region;
    region.id = "rgn_audio";
    region.type = RegionType::Audio;
    region.name = "Tone";
    region.lengthBeats = 4.0;
    region.fileReference = ref;
    track.regions.push_back(region);
    project.tracks.push_back(track);
    return project;
}

juce::var boundSidecar(const ProjectState& project)
{
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("schema_version", 2);
    root->setProperty("max_depth", 100);
    root->setProperty("project_id", juce::String(project.projectId));
    root->setProperty("project_content_hash", juce::String(projectContentHash(project)));
    root->setProperty("undo_history", juce::Array<juce::var>{});
    root->setProperty("redo_history", juce::Array<juce::var>{});
    return juce::var(root.get());
}

} // namespace

TEST_CASE("R28 s2 - GUI Save As preserves colliding audio by content", "[r28][r28s2]")
{
    const auto root = freshDir("collision");
    const auto sourceRoot = root.getChildFile("A");
    const auto destinationRoot = root.getChildFile("B");
    const auto sourceAudio = sourceRoot.getChildFile("audio/shared.wav");
    const auto existingDestinationAudio = destinationRoot.getChildFile("audio/shared.wav");
    writeTone(sourceAudio, 440.0);
    writeTone(existingDestinationAudio, 660.0);
    const auto destinationHashBefore = fileHash(existingDestinationAudio);

    ProjectState project = audioProject(sourceRoot.getChildFile("source.tocco"));
    const auto originalPath = project.projectFilePath;
    UndoStack history;
    history.setHasUnsavedChanges(true);
    auto engineOwner = TestFixtures::makeEngine();
    auto component = TestFixtures::makeMainComponent(project, *engineOwner, history);

    bool observedUncommittedSource = false;
    SaveProjectOptions options;
    options.copyFile = [&](const juce::File& source, const juce::File& target, std::string& error) {
        observedUncommittedSource = project.projectFilePath == originalPath
            && project.tracks[0].regions[0].fileReference == "audio/shared.wav"
            && history.hasUnsavedChanges();
        if (source.copyFileTo(target)) return true;
        error = "Could not copy " + source.getFileName().toStdString();
        return false;
    };

    const auto destination = destinationRoot.getChildFile("target.tocco");
    REQUIRE(component->saveProjectTo(destination, &options));
    REQUIRE(observedUncommittedSource);
    REQUIRE(project.projectFilePath == destination.getFullPathName().toStdString());
    REQUIRE_FALSE(history.hasUnsavedChanges());
    REQUIRE(fileHash(existingDestinationAudio) == destinationHashBefore);

    ProjectState reopened;
    REQUIRE(LoadProjectCommand(destination.getFullPathName().toStdString()).execute(reopened));
    const auto copied = resolveAssetPath(reopened.tracks[0].regions[0].fileReference, reopened);
    REQUIRE(copied.existsAsFile());
    REQUIRE(copied != existingDestinationAudio);
    REQUIRE(std::abs(decodedFrequency(copied) - 440.0) < 2.0);
    REQUIRE(std::abs(decodedFrequency(existingDestinationAudio) - 660.0) < 2.0);
}

TEST_CASE("R28 s2 - an injected media copy failure commits nothing", "[r28][r28s2]")
{
    const auto root = freshDir("copy_failure");
    const auto sourceRoot = root.getChildFile("A");
    const auto sourceAudio = sourceRoot.getChildFile("audio/fail.wav");
    writeTone(sourceAudio, 440.0);
    ProjectState project = audioProject(sourceRoot.getChildFile("source.tocco"), "audio/fail.wav");
    const auto stateBefore = serializeProject(project, 0.0, false);
    const auto sourceHashBefore = fileHash(sourceAudio);
    UndoStack history;
    history.setHasUnsavedChanges(true);
    auto engineOwner = TestFixtures::makeEngine();
    auto component = TestFixtures::makeMainComponent(project, *engineOwner, history);

    const auto destination = root.getChildFile("B/target.tocco");
    const auto jobs = juce::File(getProjectJobQueueFile(destination.getFullPathName().toStdString()));
    const auto undo = juce::File(getProjectUndoHistoryFile(destination.getFullPathName().toStdString()));
    const auto marker = destination.getSiblingFile(destination.getFileName() + ".commit.json");
    SaveProjectOptions options;
    options.copyFile = [](const juce::File& source, const juce::File&, std::string& error) {
        error = "Injected copy failure for " + source.getFileName().toStdString();
        return false;
    };

    REQUIRE_FALSE(component->saveProjectTo(destination, &options));
    REQUIRE(serializeProject(project, 0.0, false) == stateBefore);
    REQUIRE(history.hasUnsavedChanges());
    REQUIRE(fileHash(sourceAudio) == sourceHashBefore);
    REQUIRE_FALSE(destination.exists());
    REQUIRE_FALSE(jobs.exists());
    REQUIRE_FALSE(undo.exists());
    REQUIRE_FALSE(marker.exists());
    REQUIRE(component->getStatusText().contains("fail.wav"));
}

TEST_CASE("R28 s2 - a substituted sidecar cannot replace current history", "[r28][r28s2]")
{
    const auto root = freshDir("sidecar_identity");
    ProjectState a;
    a.bpm = 91.0;
    ProjectState b;
    b.bpm = 137.0;
    UndoStack historyA;
    UndoStack historyB;
    REQUIRE(historyA.executeCommand(std::make_unique<AddTrackCommand>("a", "A", TrackType::Midi), a));
    REQUIRE(historyB.executeCommand(std::make_unique<AddTrackCommand>("b", "B", TrackType::Midi), b));
    const auto fileA = root.getChildFile("A.tocco");
    const auto fileB = root.getChildFile("B.tocco");
    const auto savedA = saveProjectTransaction(a, fileA, &historyA, nullptr);
    const auto savedB = saveProjectTransaction(b, fileB, &historyB, nullptr);
    REQUIRE(savedA.success);
    REQUIRE(savedB.success);

    const auto sidecarA = juce::File(getProjectUndoHistoryFile(fileA.getFullPathName().toStdString()));
    const auto sidecarB = juce::File(getProjectUndoHistoryFile(fileB.getFullPathName().toStdString()));
    REQUIRE(sidecarB.deleteFile());
    REQUIRE(sidecarA.copyFileTo(sidecarB));

    ProjectState reopenedB;
    REQUIRE(LoadProjectCommand(fileB.getFullPathName().toStdString()).execute(reopenedB));
    UndoStack current;
    REQUIRE(current.executeCommand(std::make_unique<AddTrackCommand>("keep", "Keep", TrackType::Midi), reopenedB));
    const auto sizeBefore = current.getUndoSize();
    std::string error;
    REQUIRE_FALSE(current.loadFromFile(sidecarB.getFullPathName().toStdString(), reopenedB, error,
                                       reopenedB.projectId, projectContentHash(reopenedB)));
    REQUIRE(error.find("different song") != std::string::npos);
    REQUIRE(current.getUndoSize() == sizeBefore);
}

TEST_CASE("R28 s2 - malformed oversized and over-depth history is fail-closed", "[r28][r28s2]")
{
    const auto root = freshDir("history_limits");
    ProjectState project;
    project.projectId = "song-id";
    const auto sidecar = root.getChildFile("history.undo.json");

    auto history = std::make_unique<UndoStack>(2);
    REQUIRE(history->executeCommand(std::make_unique<AddTrackCommand>("keep", "Keep", TrackType::Midi), project));
    const auto expectedSize = history->getUndoSize();

    SECTION("malformed snapshot") {
        auto data = boundSidecar(project);
        auto* object = data.getDynamicObject();
        juce::DynamicObject::Ptr broken = new juce::DynamicObject();
        broken->setProperty("name", "broken");
        juce::Array<juce::var> entries;
        entries.add(juce::var(broken.get()));
        object->setProperty("undo_history", entries);
        REQUIRE(sidecar.replaceWithText(juce::JSON::toString(data)));
        std::string error;
        REQUIRE_FALSE(history->loadFromFile(sidecar.getFullPathName().toStdString(), project, error,
                                            project.projectId, projectContentHash(project)));
        REQUIRE(history->getUndoSize() == expectedSize);
    }

    SECTION("configured depth") {
        auto data = boundSidecar(project);
        auto* object = data.getDynamicObject();
        juce::Array<juce::var> entries;
        for (int i = 0; i < 3; ++i) {
            juce::DynamicObject::Ptr entry = new juce::DynamicObject();
            entry->setProperty("name", "snapshot");
            entry->setProperty("json_before", juce::String(serializeProject(project, 0.0, false)));
            entry->setProperty("json_after", juce::String(serializeProject(project, 0.0, false)));
            entries.add(juce::var(entry.get()));
        }
        object->setProperty("undo_history", entries);
        REQUIRE(sidecar.replaceWithText(juce::JSON::toString(data)));
        std::string error;
        REQUIRE_FALSE(history->loadFromFile(sidecar.getFullPathName().toStdString(), project, error,
                                            project.projectId, projectContentHash(project)));
        REQUIRE(error.find("depth") != std::string::npos);
        REQUIRE(history->getUndoSize() == expectedSize);
    }

    SECTION("64 MiB cap") {
        juce::FileOutputStream output(sidecar);
        REQUIRE(output.openedOk());
        REQUIRE(output.setPosition(64ll * 1024ll * 1024ll));
        const char finalByte = 'x';
        REQUIRE(output.write(&finalByte, 1));
        output.flush();
        std::string error;
        REQUIRE_FALSE(history->loadFromFile(sidecar.getFullPathName().toStdString(), project, error,
                                            project.projectId, projectContentHash(project)));
        REQUIRE(error.find("64 MiB") != std::string::npos);
        REQUIRE(history->getUndoSize() == expectedSize);
    }
}

TEST_CASE("R28 s2 - history-only audio travels with Save As and survives undo", "[r28][r28s2]")
{
    const auto root = freshDir("history_audio");
    const auto sourceRoot = root.getChildFile("A");
    const auto sourceAudio = sourceRoot.getChildFile("audio/deleted.wav");
    writeTone(sourceAudio, 440.0);
    ProjectState project = audioProject(sourceRoot.getChildFile("source.tocco"), "audio/deleted.wav");
    UndoStack history;
    REQUIRE(history.executeCommand(std::make_unique<DeleteTrackCommand>("trk_audio"), project));
    REQUIRE(project.tracks.empty());

    const auto destination = root.getChildFile("B/target.tocco");
    const auto result = saveProjectTransaction(project, destination, &history, nullptr);
    REQUIRE(result.success);
    REQUIRE_FALSE(result.carriedRefs.empty());

    ProjectState reopened;
    REQUIRE(LoadProjectCommand(destination.getFullPathName().toStdString()).execute(reopened));
    UndoStack reopenedHistory;
    std::string error;
    REQUIRE(reopenedHistory.loadFromFile(getProjectUndoHistoryFile(destination.getFullPathName().toStdString()),
                                         reopened, error, reopened.projectId, projectContentHash(reopened)));
    REQUIRE(reopenedHistory.undo(reopened));
    REQUIRE(reopened.tracks.size() == 1);
    const auto restoredAudio = resolveAssetPath(reopened.tracks[0].regions[0].fileReference, reopened);
    REQUIRE(restoredAudio.existsAsFile());
    REQUIRE(restoredAudio.isAChildOf(destination.getParentDirectory()));
    REQUIRE(std::abs(decodedFrequency(restoredAudio) - 440.0) < 2.0);
}

TEST_CASE("R28 s2 - malformed templates leave song and history untouched", "[r28][r28s2]")
{
    const auto root = freshDir("template");
    const auto malformed = root.getChildFile("broken.json");
    REQUIRE(malformed.replaceWithText("{ this is not a project"));
    ProjectState project;
    project.bpm = 103.0;
    project.projectFilePath = root.getChildFile("current.tocco").getFullPathName().toStdString();
    UndoStack history;
    REQUIRE(history.executeCommand(std::make_unique<AddTrackCommand>("keep", "Keep", TrackType::Midi), project));
    const auto stateBefore = serializeProject(project, 0.0, false);
    const auto undoBefore = history.getUndoSize();
    auto engineOwner = TestFixtures::makeEngine();
    auto component = TestFixtures::makeMainComponent(project, *engineOwner, history);

    REQUIRE_FALSE(component->loadTemplateFile(malformed));
    REQUIRE(serializeProject(project, 0.0, false) == stateBefore);
    REQUIRE(history.getUndoSize() == undoBefore);
    REQUIRE(component->getStatusText().contains("broken.json"));
}

TEST_CASE("R28 s2 - every project picker shares one extension policy", "[r28][r28s2]")
{
    REQUIRE(projectFileWildcard() == "*.tocco;*.json;*.mbx");
    REQUIRE(isSupportedProjectFile(juce::File("song.tocco")));
    REQUIRE(isSupportedProjectFile(juce::File("song.JSON")));
    REQUIRE(isSupportedProjectFile(juce::File("song.mbx")));
    REQUIRE_FALSE(isSupportedProjectFile(juce::File("song.txt")));
    REQUIRE(withPreferredProjectExtension(juce::File("song")).getFileName() == "song.tocco");
    REQUIRE(withPreferredProjectExtension(juce::File("song.json")).getFileName() == "song.json");
}
