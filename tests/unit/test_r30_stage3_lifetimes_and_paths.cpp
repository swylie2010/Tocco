#include <catch2/catch_test_macros.hpp>
#include <agent/CollaborationProposals.h>
#include <agent/FocusedMusicalContext.h>
#include <state/ProjectVersions.h>
#include <state/VersionReview.h>
#include <state/UndoStack.h>

using namespace MusiqueBox;

namespace {
struct WorkspaceGuard {
    WorkspaceGuard() { CollaborationWorkspace::instance().clearForTests(); }
    ~WorkspaceGuard() { CollaborationWorkspace::instance().clearForTests(); }
};

ProjectState proposalSong(const std::string& id, int pitch = 60) {
    ProjectState song; song.projectId = id;
    Track track; track.id = "track"; track.name = "Track";
    Region region; region.id = "region"; region.startBeat = 0.0; region.lengthBeats = 8.0;
    region.midiNotes.push_back({"note", pitch, 1.0, 1.0});
    track.regions.push_back(region); song.tracks.push_back(track);
    song.selection.selectedTrackIds = {"track"}; song.selection.selectedRegionIds = {"region"};
    return song;
}

juce::var offerFor(const ProjectState& song, int pitch = 61) {
    juce::var args(new juce::DynamicObject());
    args.getDynamicObject()->setProperty("note_id", "note");
    args.getDynamicObject()->setProperty("pitch", pitch);
    args.getDynamicObject()->setProperty("start_beat", 1.0);
    args.getDynamicObject()->setProperty("length_beats", 1.0);
    args.getDynamicObject()->setProperty("velocity", 0.8);
    juce::var op(new juce::DynamicObject());
    op.getDynamicObject()->setProperty("command_name", "update_midi_note");
    op.getDynamicObject()->setProperty("arguments", args);
    juce::Array<juce::var> ops; ops.add(op);
    juce::var data(new juce::DynamicObject());
    data.getDynamicObject()->setProperty("author", "R30 fixture");
    data.getDynamicObject()->setProperty("source_revision", juce::String(focusedSongRevision(song)));
    data.getDynamicObject()->setProperty("selection_revision", juce::String(focusedSelectionRevision(song)));
    data.getDynamicObject()->setProperty("concern", "Try another note");
    data.getDynamicObject()->setProperty("explanation", "A bounded proposal lifetime fixture");
    data.getDynamicObject()->setProperty("expected_effect", "Different pitch");
    data.getDynamicObject()->setProperty("range_start_beat", 0.0);
    data.getDynamicObject()->setProperty("range_end_beat", 8.0);
    data.getDynamicObject()->setProperty("operations", ops);
    return data;
}

std::string idOf(const ProposalResult& result) {
    return result.data.getProperty("proposal_id", "").toString().toStdString();
}

struct TempTree {
    juce::File root{juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getChildFile("Tocco_R30_S3_" + juce::Uuid().toString())};
    TempTree() { REQUIRE(root.createDirectory()); }
    ~TempTree() { root.deleteRecursively(); }
};

juce::File songWithStoreLengthAtLeast(juce::File root, int requested, bool unicode) {
    auto folder = root;
    int n = 0;
    while (folder.getChildFile("song.tocco.versions").getFullPathName().length() < requested) {
        const auto piece = unicode && n == 0 ? juce::String::fromUTF8("Música space")
                                             : juce::String("segment_") + juce::String(n++).paddedLeft('0', 3);
        folder = folder.getChildFile(piece);
    }
    REQUIRE(folder.createDirectory());
    return folder.getChildFile("song.tocco");
}
}

TEST_CASE("R30 s3: only genuinely pending proposals in this song consume the sixteen slots", "[r30s3]") {
    WorkspaceGuard guard; JobQueue queue; auto& workspace = CollaborationWorkspace::instance();
    auto songA = proposalSong("song-A"); auto songB = proposalSong("song-B");

    for (int cycle = 0; cycle < 40; ++cycle) {
        const auto offered = workspace.submit(songA, offerFor(songA));
        REQUIRE(offered);
        REQUIRE(workspace.reject(idOf(offered), songA, queue));
    }
    CHECK(workspace.pendingCountFor("song-A") == 0);

    std::vector<std::string> pending;
    for (int i = 0; i < 16; ++i) {
        const auto offered = workspace.submit(songA, offerFor(songA));
        REQUIRE(offered); pending.push_back(idOf(offered));
    }
    const auto seventeenth = workspace.submit(songA, offerFor(songA));
    CHECK_FALSE(seventeenth);
    CHECK(seventeenth.error.find("16 for this song") != std::string::npos);

    // A full A cannot block B; rejecting one A permits exactly one replacement.
    REQUIRE(workspace.submit(songB, offerFor(songB)));
    REQUIRE(workspace.reject(pending.front(), songA, queue));
    REQUIRE(workspace.submit(songA, offerFor(songA)));
    CHECK(workspace.pendingCountFor("song-A") == 16);

    // Terminal rows retain attribution but release the heavyweight candidate/tree.
    const auto* rejected = workspace.find(pending.front());
    REQUIRE(rejected);
    CHECK(rejected->candidate.projectId.empty());
    CHECK(rejected->operations.isVoid());
    CHECK(workspace.terminalCount() <= 64);

    workspace.clearForProject("song-B", queue);
    CHECK(workspace.pendingCountFor("song-B") == 0);
    CHECK(workspace.pendingCountFor("song-A") == 16);
    queue.shutdown();
}

TEST_CASE("R30 s3: repeated accepted proposals release candidates and remain undoable", "[r30s3]") {
    WorkspaceGuard guard; auto& workspace = CollaborationWorkspace::instance();
    auto song = proposalSong("accepted-song"); UndoStack history;
    for (int cycle = 0; cycle < 12; ++cycle) {
        const int target = (cycle % 2 == 0) ? 61 : 60;
        const auto offered = workspace.submit(song, offerFor(song, target));
        REQUIRE(offered);
        const auto id = idOf(offered);
        REQUIRE(workspace.accept(id, song, history));
        const auto* terminal = workspace.find(id);
        REQUIRE(terminal);
        CHECK(terminal->candidate.projectId.empty());
        CHECK(terminal->operations.isVoid());
    }
    CHECK(song.collaborationDecisions.size() == 12);
    REQUIRE(history.undo(song));
    CHECK(song.collaborationDecisions.size() == 11);
}

TEST_CASE("R30 s3: compact staging supports long Unicode version stores without residue", "[r30s3]") {
    TempTree tree;
    for (const int requested : {140, 150, 220}) {
        CAPTURE(requested);
        ProjectState song = proposalSong("long-path-" + std::to_string(requested));
        const auto file = songWithStoreLengthAtLeast(tree.root.getChildFile(juce::String(requested)), requested,
                                                      requested == 150);
        song.projectFilePath = file.getFullPathName().toStdString();
        const auto store = versionStoreFolder(song);
        REQUIRE(store.getFullPathName().length() >= requested);
        const auto plan = planVersion(song, "Long path version", "spaces and Unicode survive");
        REQUIRE(plan.ok);
        const auto written = writeVersion(plan, {}, {});
        INFO(written.error);
        REQUIRE(written.ok);
        CHECK(written.version.id == "v0001");
        const auto listed = listVersions(store);
        REQUIRE(listed.ok);
        REQUIRE(listed.versions.size() == 1);
        CHECK(listed.versions.front().label == "Long path version");
        const auto restored = prepareRestore(song, "v0001", {});
        INFO(restored.error);
        REQUIRE(restored.ok);
        CHECK(restored.restored.projectId == song.projectId);
        AuditionRequest audition; audition.side = "v0001"; audition.startBeat = 0.0; audition.endBeat = 2.0;
        const auto heard = renderVersionAudition(song, audition, {}, {});
        INFO(heard.error);
        REQUIRE(heard.ok);
        CHECK(juce::File(juce::String(heard.filePath)).existsAsFile());
        const auto archivedStore = store.getSiblingFile("copy.tocco.versions");
        int copied = 0; std::string copyError;
        REQUIRE(copyVersionStore(store, archivedStore, copied, copyError));
        CHECK(copied == 1);
        CHECK(listVersions(archivedStore).versions.size() == 1);
        CHECK(store.getParentDirectory().findChildFiles(
            juce::File::findDirectories, false, ".tv-*").isEmpty());
    }
}

TEST_CASE("R30 s3: an unsupported long media destination refuses before creating a store", "[r30s3]") {
    TempTree tree;
    ProjectState song = proposalSong("long-media-song");
    const auto file = songWithStoreLengthAtLeast(tree.root, 220, false);
    song.projectFilePath = file.getFullPathName().toStdString();
    const auto audio = file.getParentDirectory().getChildFile("source.wav");
    REQUIRE(audio.replaceWithText("fixture bytes"));
    Track track; track.id = "audio"; track.type = TrackType::Audio;
    Region region; region.id = "audio-region"; region.type = RegionType::Audio;
    region.startBeat = 0.0; region.lengthBeats = 1.0;
    region.fileReference = audio.getFullPathName().toStdString();
    track.regions.push_back(region); song.tracks.push_back(track);

    const auto plan = planVersion(song, "Would exceed the path limit", "");
    REQUIRE(plan.ok);
    const auto written = writeVersion(plan, {}, {});
    CHECK_FALSE(written.ok);
    CHECK(written.error.find("path limit") != std::string::npos);
    CHECK(written.error.find("nothing was changed") != std::string::npos);
    CHECK_FALSE(versionStoreFolder(song).exists());

    // The same destination preflight protects Archive/Save As before it stages.
    ProjectState shortSong = proposalSong("short-media-song");
    shortSong.projectFilePath = tree.root.getChildFile("short.tocco").getFullPathName().toStdString();
    Track shortTrack = track;
    shortTrack.regions.front().fileReference = audio.getFullPathName().toStdString();
    shortSong.sandboxProjectRoot = tree.root.getFullPathName().toStdString();
    shortSong.tracks.push_back(shortTrack);
    const auto shortVersion = writeVersion(planVersion(shortSong, "Has media", ""), {}, {});
    REQUIRE(shortVersion.ok);
    int copied = 0; std::string copyError;
    CHECK_FALSE(copyVersionStore(versionStoreFolder(shortSong), versionStoreFolder(song), copied, copyError));
    CHECK(copyError.find("path limit") != std::string::npos);
    CHECK(copied == 0);
    CHECK_FALSE(versionStoreFolder(song).exists());
}

TEST_CASE("R30 s3: a late counter write failure rolls back the new visible version", "[r30s3]") {
    TempTree tree; ProjectState song = proposalSong("counter-failure-song");
    song.projectFilePath = tree.root.getChildFile("song.tocco").getFullPathName().toStdString();
    auto first = writeVersion(planVersion(song, "First", ""), {}, {});
    REQUIRE(first.ok);
    const auto store = versionStoreFolder(song);
    const auto beforeProject = store.getChildFile("v0001/project.json").loadFileAsString();
    const auto beforeManifest = store.getChildFile("v0001/version.json").loadFileAsString();

    // At a long-enough store writeTextAtomically selects the compact .tmp name.
    // A directory at that exact name injects an access/write failure after the
    // staged version has been moved, exercising publication rollback.
    auto longSong = song;
    longSong.projectFilePath = songWithStoreLengthAtLeast(tree.root.getChildFile("late"), 220, false)
        .getFullPathName().toStdString();
    auto longFirst = writeVersion(planVersion(longSong, "First", ""), {}, {});
    REQUIRE(longFirst.ok);
    const auto longStore = versionStoreFolder(longSong);
    const auto oldProject = longStore.getChildFile("v0001/project.json").loadFileAsString();
    const auto oldManifest = longStore.getChildFile("v0001/version.json").loadFileAsString();
    const auto blocker = longStore.getChildFile("versions.json.tmp");
    REQUIRE(blocker.createDirectory());
    const auto failed = writeVersion(planVersion(longSong, "Second", ""), {}, {});
    CHECK_FALSE(failed.ok);
    CHECK_FALSE(longStore.getChildFile("v0002").exists());
    CHECK(longStore.getChildFile("v0001/project.json").loadFileAsString() == oldProject);
    CHECK(longStore.getChildFile("v0001/version.json").loadFileAsString() == oldManifest);
    CHECK(store.getChildFile("v0001/project.json").loadFileAsString() == beforeProject);
    CHECK(store.getChildFile("v0001/version.json").loadFileAsString() == beforeManifest);
}
