/* F77 state proofs. Cost: in-memory state/Undo and tiny temporary save/archive/relink fixtures; no GUI or audio device. */
#include <catch2/catch_test_macros.hpp>
#include <state/MovieCommands.h>
#include <state/UndoStack.h>
#include <state/ProjectPersistence.h>
#include <state/PublishService.h>
#include <state/PathUtils.h>
#include <state/CommandVocabulary.h>
#include <shadow/ShadowState.h>
using namespace MusiqueBox;
namespace {
MovieReference reference() {
    MovieReference m; m.path = "audio/scene.mp4"; m.identity = std::string(64, 'a');
    m.durationSeconds = 12; m.frameRate = 25; m.width = 320; m.height = 180; m.hasAudio = true;
    return m;
}
}
TEST_CASE("F77 movie offset persists and one undo restores the exact seconds", "[f77]") {
    ProjectState p; UndoStack undo;
    REQUIRE(undo.executeCommand(std::make_unique<SetMovieCommand>(reference()), p));
    REQUIRE(undo.executeCommand(std::make_unique<SetMovieOffsetCommand>(1.25), p));
    REQUIRE(p.movie.offsetSeconds == 1.25);
    ProjectState loaded; std::string error;
    REQUIRE(deserializeProject(serializeProject(p, 0, false), loaded, &error));
    REQUIRE(loaded.movie.offsetSeconds == 1.25);
    REQUIRE(loaded.movie.identity == std::string(64, 'a'));
    REQUIRE(undo.undo(p)); REQUIRE(p.movie.offsetSeconds == 0.0);
    REQUIRE(undo.redo(p)); REQUIRE(p.movie.offsetSeconds == 1.25);
    REQUIRE(undo.executeCommand(std::make_unique<ClearMovieCommand>(), p));
    REQUIRE(p.movie.path.empty()); REQUIRE(undo.undo(p)); REQUIRE(p.movie.path == "audio/scene.mp4");
}
TEST_CASE("F77 malformed metadata refuses without changing the song", "[f77]") {
    ProjectState p; p.movie = reference(); auto invalid = reference(); invalid.durationSeconds = -1;
    SetMovieCommand command(invalid); REQUIRE_FALSE(command.execute(p)); REQUIRE(p.movie.durationSeconds == 12);
    auto json = serializeMovie(reference()); json.getDynamicObject()->setProperty("schema", 2);
    MovieReference out; std::string error; REQUIRE_FALSE(deserializeMovie(json, out, error));
    REQUIRE_FALSE(error.empty());
    REQUIRE(deserializeMovie({}, out, error)); REQUIRE(out.path.empty());
}
TEST_CASE("F77 movie participates in owned media save as", "[f77]") {
    auto root = juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp/f77-state-" + juce::Uuid().toString());
    REQUIRE(root.getChildFile("source/audio").createDirectory().wasOk());
    auto media = root.getChildFile("source/audio/scene.mp4"); REQUIRE(media.replaceWithText("original fixture identity bytes"));
    ProjectState p; p.movie = reference(); p.movie.offsetSeconds = -0.5;
    p.movie.identity = juce::SHA256(media).toHexString().toStdString();
    p.projectFilePath = root.getChildFile("source/song.tocco").getFullPathName().toStdString();
    p.sandboxProjectRoot = root.getFullPathName().toStdString();
    auto saved = saveProjectTransaction(p, root.getChildFile("copy/song.tocco"), nullptr, nullptr);
    INFO(saved.error); REQUIRE(saved.success);
    REQUIRE(resolveAssetPath(saved.savedProject.movie.path, saved.savedProject).hasIdenticalContentTo(media));
    REQUIRE(saved.savedProject.movie.offsetSeconds == -0.5);
    REQUIRE(saved.savedProject.movie.identity == p.movie.identity);
    ArchiveParams params; params.destinationFolder = root.getFullPathName().toStdString(); params.archiveName = "archive";
    auto archive = PublishService::archiveProject(p, params);
    INFO(archive.errorMessage); REQUIRE(archive.success);
    ProjectState reopened; std::string error;
    REQUIRE(deserializeProject(juce::File(archive.projectFilePath).loadFileAsString().toStdString(), reopened, &error));
    reopened.projectFilePath = archive.projectFilePath;
    REQUIRE(reopened.movie.identity == p.movie.identity); REQUIRE(reopened.movie.offsetSeconds == -0.5);
    REQUIRE(resolveAssetPath(reopened.movie.path, reopened).hasIdenticalContentTo(media));
}
TEST_CASE("F77 relink refuses a same-name different movie and preserves offset", "[f77]") {
    auto root = juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp/f77-relink-" + juce::Uuid().toString());
    REQUIRE(root.getChildFile("source").createDirectory().wasOk());
    REQUIRE(root.getChildFile("replacement").createDirectory().wasOk());
    auto replacement = root.getChildFile("replacement/scene.mp4");
    REQUIRE(replacement.replaceWithText("wrong movie"));
    ProjectState p; p.movie = reference(); p.movie.offsetSeconds = 2.5;
    p.projectFilePath = root.getChildFile("source/song.tocco").getFullPathName().toStdString();
    p.sandboxProjectRoot = root.getFullPathName().toStdString();
    RelinkAssetCommand wrong(replacement.getFullPathName().toStdString());
    REQUIRE_FALSE(wrong.execute(p)); REQUIRE(p.movie.path == "audio/scene.mp4");
    p.movie.identity = juce::SHA256(replacement).toHexString().toStdString();
    RelinkAssetCommand matching(replacement.getFullPathName().toStdString());
    REQUIRE(matching.execute(p)); REQUIRE(p.movie.offsetSeconds == 2.5);
    REQUIRE(resolveAssetPath(p.movie.path, p).existsAsFile());
    REQUIRE(matching.undo(p)); REQUIRE(p.movie.path == "audio/scene.mp4");
}
