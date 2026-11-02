#include "LoopPreviewProof.h"
/*
==============================================================================
    F52 stage 2 -- a local loop folder has an understandable lifecycle.

    These tests assert the product boundary: removing a folder means removing it
    from the browser, never deleting the person's source files or project-owned
    copies. Missing and cancelled scans must say so on the visible panel.
    Cost: heap-backed AudioEngine/browser fixtures and tiny temporary WAV/JSON
    files; no MainComponent, device recording, or audio rendering. The discovery
    case only enumerates files and reads the manifest.
==============================================================================
*/

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <engine/AudioEngine.h>
#include <engine/JobQueue.h>
#include <state/StateModels.h>
#include <state/LoopFolderRegistry.h>
#include <state/LoopPreparation.h>
#include <state/LoopLibrary.h>
#include <ui/LoopBrowserPanel.h>
#include <ui/MainComponent.h>

#include "TestFixtures.h"
#include "MessageDispatchProof.h"

#include <juce_audio_formats/juce_audio_formats.h>

using namespace MusiqueBox;

namespace {

juce::File freshFolder(const juce::String& label) {
    auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
                      .getChildFile("ToccoF52_" + label + "_" + juce::Uuid().toString());
    REQUIRE(folder.createDirectory());
    return folder;
}

juce::File writeLoop(const juce::File& folder,
                     const juce::String& name = "my 100 BPM loop.wav") {
    const auto file = folder.getChildFile(name);
    juce::WavAudioFormat format;
    std::unique_ptr<juce::FileOutputStream> stream(file.createOutputStream());
    REQUIRE(stream != nullptr);
    std::unique_ptr<juce::AudioFormatWriter> writer(
        format.createWriterFor(stream.release(), 44100.0, 1, 16, {}, 0));
    REQUIRE(writer != nullptr);
    juce::AudioBuffer<float> audio(1, 4410);
    audio.clear();
    REQUIRE(writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples()));
    return file;
}

// A later job on the same single-worker lane proves prior callbacks were posted,
// without dispatching them. This makes cancellation-before-delivery reproducible.
void finishBackgroundJobsWithoutDispatch() {
    auto& queue = JobQueue::getSharedJobQueue();
    const auto id = queue.enqueue("test_barrier", "Browser callback barrier", 0,
        [](auto, auto, std::string&, std::string&) { return true; },
        {}, "", nullptr, {}, JobLane::Background);
    Job barrier;
    const double deadline = juce::Time::getMillisecondCounterHiRes() + 5000.0;
    bool found = false;
    while (juce::Time::getMillisecondCounterHiRes() < deadline) {
        found = queue.getJob(id, barrier);
        if (found && barrier.status == JobStatus::Done) break;
        juce::Thread::sleep(1);
    }
    INFO("Background callback barrier must finish within five seconds before UI delivery");
    REQUIRE(found);
    REQUIRE(barrier.status == JobStatus::Done);
}

struct BrowserFixture {
    TestFixtures::ScopedSavedLoopsFolder savedFolder;
    ProjectState project;
    std::unique_ptr<AudioEngine> engine = TestFixtures::makeEngine();
    LoopBrowserPanel panel{project, *engine};
};

void checkUnknownAsset(const LoopAsset& asset, const juce::File& file) {
    CHECK(asset.available);
    CHECK(asset.absolutePath == file.getFullPathName().toStdString());
    CHECK(asset.bpm == 0.0);
    CHECK(asset.key.empty());
    CHECK(asset.provenance == ProvenanceCategory::Unknown);
}

bool entryAvailable(const LoopLibrary& library, const std::string& filename) {
    const auto* entry = library.findByFilename(filename);
    REQUIRE(entry != nullptr);
    return entry->available;
}

} // namespace

TEST_CASE("F52 s2: loose local loops are discoverable without invented annotations",
          "[f52][f52_stage2][library]") {
    const auto folder = freshFolder("loose");
    const auto loop = writeLoop(folder);
    auto library = LoopLibrary::scanUserFolder(folder);
    REQUIRE(library.entries().size() == 1);
    CHECK(library.problem().empty());
    const auto asset = library.entries().front();
    checkUnknownAsset(asset, loop);
    REQUIRE(folder.getChildFile("loops_index.json").replaceWithText(
        R"({"loops":[{"filename":"my 100 BPM loop.wav","bpm":93,"key":"Dm"},
                       {"filename":"disconnected.wav","bpm":100}]})"));
    library = LoopLibrary::scanUserFolder(folder);
    REQUIRE(library.entries().size() == 2);
    REQUIRE(library.findByAssetId(asset.assetId) != nullptr);
    CHECK(library.findByAssetId(asset.assetId)->bpm == 93.0);
    CHECK_FALSE(entryAvailable(library, "disconnected.wav"));
    const auto discovery = LoopLibrary::scanUserFolder(folder, false);
    CHECK(discovery.entries().size() == 2);
    REQUIRE(discovery.findByAssetId(asset.assetId) != nullptr);
    CHECK(discovery.findByAssetId(asset.assetId)->bpm == 93.0);
    CHECK_FALSE(entryAvailable(discovery, "disconnected.wav"));
    REQUIRE(folder.deleteRecursively());
    CHECK(LoopLibrary::scanUserFolder(folder).problem().find("does not exist") != std::string::npos);
}

#if JUCE_WINDOWS
TEST_CASE("F52 s2: a directory snapshot preserves Windows names and indexed file availability",
          "[f52][f52_stage2][library]") {
    const auto folder = freshFolder("snapshot");
    writeLoop(folder);
    const auto nested = folder.getChildFile("nested");
    REQUIRE(nested.createDirectory());
    writeLoop(nested);
    REQUIRE(folder.getChildFile("readme.txt").replaceWithText("Not an audio file."));
    REQUIRE(folder.getChildFile("loops_index.json").replaceWithText(
        R"({"loops":[{"filename":"MY 100 BPM LOOP.WAV"},
                       {"filename":"nested/my 100 BPM loop.wav"},
                       {"filename":"readme.txt"},{"filename":"missing.wav"}]})"));
    const auto library = LoopLibrary::scanUserFolder(folder, false);
    REQUIRE(library.entries().size() == 4);
    CHECK(entryAvailable(library, "MY 100 BPM LOOP.WAV"));
    CHECK(entryAvailable(library, "nested/my 100 BPM loop.wav"));
    CHECK(entryAvailable(library, "readme.txt"));
    CHECK_FALSE(entryAvailable(library, "missing.wav"));
    REQUIRE(folder.deleteRecursively());
}
#endif

TEST_CASE("F52 s2: removing a user library never deletes its source files",
          "[f52][f52_stage2][library]") {
    BrowserFixture f;
    const auto folder = freshFolder("remove");
    const auto loop = writeLoop(folder);

    f.panel.setLoopsFolder(folder);
    REQUIRE(f.panel.getLoopsFolder() == folder);
    REQUIRE(f.panel.getRemoveFolderButton().isEnabled());

    f.panel.buttonClicked(&f.panel.getRemoveFolderButton());

    CHECK(loop.existsAsFile());
    CHECK(f.panel.getLoopsFolder() != folder);
    CHECK_FALSE(f.panel.getRemoveFolderButton().isEnabled());
    folder.deleteRecursively();
}

TEST_CASE("F52 s2: a disconnected user library is visibly missing",
          "[f52][f52_stage2][library]") {
    BrowserFixture f;
    const auto folder = freshFolder("missing");
    writeLoop(folder);
    f.panel.setLoopsFolder(folder);
    REQUIRE(folder.deleteRecursively());

    f.panel.buttonClicked(&f.panel.getRescanButton());

    INFO(f.panel.getScanStatusLabel().getText().toStdString());
    CHECK(f.panel.getScanStatusLabel().getText().containsIgnoreCase("missing folder"));
    // F52 s2: true multi-folder aggregation means losing ONE registered folder
    // no longer empties the whole browser -- the starter shelf stays usable.
    // What must still hold is that nothing from the vanished folder survives.
    for (const auto& shown : f.panel.getFilteredFiles())
        CHECK(shown.getParentDirectory() != folder);
    f.panel.setVisible(false);
    f.panel.setVisible(true);
    CHECK(f.panel.getLoopsFolder() == folder);
    CHECK(f.panel.getScanStatusLabel().getText().containsIgnoreCase("missing folder"));
    CHECK(f.panel.getScanStatusLabel().getText().contains("Finding available loops"));
    finishBackgroundJobsWithoutDispatch();
    pumpProofMessages(100);
    CHECK(f.panel.getScanStatusLabel().getText().containsIgnoreCase("missing folder"));
}

TEST_CASE("F52 s2: a missing indexed loop stays visible beside loose local files",
          "[f52][f52_stage2][library]") {
    BrowserFixture f;
    const auto folder = freshFolder("missing_item");
    const auto loop = writeLoop(folder);
    REQUIRE(folder.getChildFile("loops_index.json").replaceWithText(
        R"({"loops":[{"filename":"disconnected.wav","name":"Missing phrase"}]})"));
    f.panel.setLoopsFolder(folder);
    CHECK(f.panel.getFilteredFiles().contains(loop));
    CHECK(f.panel.getFilteredFiles().contains(folder.getChildFile("disconnected.wav")));
    juce::SparseSet<int> selected;
    selected.addRange({f.panel.getFilteredFiles().indexOf(folder.getChildFile("disconnected.wav")),
                       f.panel.getFilteredFiles().indexOf(folder.getChildFile("disconnected.wav")) + 1});
    CHECK(f.panel.getDragSourceDescription(selected).isVoid());
    CHECK(f.panel.getScanStatusLabel().getText().contains("Missing file"));
    REQUIRE(folder.deleteRecursively());
}

TEST_CASE("F52 s2: a person can cancel a library scan and sees the result",
          "[f52][f52_stage2][library]") {
    const auto starter = freshFolder("cancel_starter");
    TestFixtures::ScopedStarterLoopsFolderOverride starterOverride(starter.getFullPathName().toStdString());
    BrowserFixture f;
    const auto folder = freshFolder("cancel");
    writeLoop(folder);
    f.panel.setLoopsFolder(folder);
    finishBackgroundJobsWithoutDispatch();
    f.panel.buttonClicked(&f.panel.getCancelScanButton());
    pumpProofMessages(100); // queued verdicts must not overwrite the person's cancellation
    CHECK(f.panel.getScanStatusLabel().getText().containsIgnoreCase("cancelled"));
    CHECK_FALSE(f.panel.getCancelScanButton().isVisible());
    folder.deleteRecursively();
    starter.deleteRecursively();
}

TEST_CASE("F52 s2: edited unknown metadata is shared by preview and insertion",
          "[f52][f52_stage2][metadata]") {
    BrowserFixture f;
    const auto folder = freshFolder("metadata");
    const auto loop = writeLoop(folder);
    juce::String error;

    f.panel.setLoopsFolder(folder);
    REQUIRE(f.panel.setUserMetadata(loop, 93.0, "Dm", error));
    INFO(error.toStdString());

    const auto annotation = lookupPackAnnotation(loop);
    CHECK(annotation.bpm == Catch::Approx(93.0));
    CHECK(annotation.key == "Dm");
    const auto prepared = prepareLoopFile(loop, f.project, 0.0);
    CHECK(prepared.sourceBpm == Catch::Approx(93.0));
    CHECK(prepared.key == "Dm");

    REQUIRE_FALSE(f.panel.setUserMetadata(loop, 12.0, "C", error));
    CHECK(error.contains("20 and 400"));
    CHECK(lookupPackAnnotation(loop).bpm == Catch::Approx(93.0));
    folder.deleteRecursively();
}

TEST_CASE("F52 s2: a GUI drop after a tempo change uses that section and the annotated source tempo",
          "[f52][f52_stage2][integration]") {
    TestFixtures::ScopedSavedLoopsFolder savedFolder;
    const auto folder = freshFolder("tempo_map_drop");
    const auto loop = writeLoop(folder, "session phrase.wav");
    REQUIRE(folder.getChildFile("loops_index.json").replaceWithText(
        R"({"loops":[{"filename":"session phrase.wav","bpm":100,"key":""}]})"));
    REQUIRE(detectBpmFromFilename(loop.getFileNameWithoutExtension().toStdString()) == 0.0);

    ProjectState project;
    project.bpm = 120.0;
    project.tempoMap.events.push_back({"slower", 0.0, 90.0});
    project.tempoMap.sortEvents();
    auto engine = TestFixtures::makeEngine();
    UndoStack undo{10};
    auto ui = TestFixtures::makeMainComponent(project, *engine, undo);
    ui->getDeviceManager().removeAudioCallback(ui.get());
    engine->previews().prepare(48000.0, 512);
    ui->setSize(1280, 720);
    auto* browser = ui->getLoopBrowserPanel();
    REQUIRE(browser != nullptr);
    browser->setLoopsFolder(folder);
    browser->previewLoop(loop);
    requireLoopPreview(*browser);

    juce::DragAndDropTarget::SourceDetails drop(
        juce::var("loop_file:" + loop.getFullPathName()), browser, {600, 300});
    ui->itemDropped(drop);

    REQUIRE(project.tracks.size() == 1);
    REQUIRE(project.tracks.front().regions.size() == 1);
    const auto& region = project.tracks.front().regions.front();
    INFO("drop beat " << region.startBeat << ", source BPM " << region.loopOriginalBpm);
    CHECK(project.tempoMap.getBpmAtBeat(region.startBeat, project.bpm) == Catch::Approx(90.0));
    CHECK(region.loopOriginalBpm == Catch::Approx(100.0));
    CHECK(project.tracks.front().isTimebaseMusical);
    CHECK_FALSE(browser->isPreviewActive());

    // The drop owns exactly this file, so disconnecting the library cannot make
    // the song depend on the user's source folder. R22 proves the later Save As
    // move/reopen transaction; this pins that the actual GUI drop uses that path.
    REQUIRE_FALSE(juce::File::isAbsolutePath(region.fileReference));
    const auto owned = resolveAssetPath(region.fileReference, project);
    REQUIRE(owned.existsAsFile());
    REQUIRE(owned.hasIdenticalContentTo(loop));
    REQUIRE(folder.deleteRecursively());
    CHECK(owned.existsAsFile());

    ui->buttonClicked(&ui->getUndoButtonForTest());
    CHECK(project.tracks.empty());
}

// ---------------------------------------------------------------------------
// F52 stage 2, sitting 4 -- true multi-folder aggregation. Cost: the same tiny
// heap fixtures as above, plus LoopFolderRegistry's own small JSON file under
// %APPDATA%/Tocco -- always restored by ScopedSavedLoopsFolder, never left
// touching Sowily's real setting.
// ---------------------------------------------------------------------------

TEST_CASE("F52 s2: scanAggregate merges the starter shelf with every registered My folder",
          "[f52][f52_stage2][library][multi_folder]") {
    const auto starter = freshFolder("agg_starter");
    writeLoop(starter, "starter loop.wav");
    const auto folderA = freshFolder("agg_mine_a");
    writeLoop(folderA, "mine a loop.wav");
    const auto folderB = freshFolder("agg_mine_b");
    writeLoop(folderB, "mine b loop.wav");

    const auto library = LoopLibrary::scanAggregate(starter, {folderA, folderB}, false);

    REQUIRE(library.entries().size() == 3);
    const auto* starterEntry = library.findByFilename("starter loop.wav");
    REQUIRE(starterEntry != nullptr);
    CHECK_FALSE(starterEntry->isUserFolder);
    CHECK(starterEntry->sourceFolder == starter.getFullPathName().toStdString());
    const auto* mineEntry = library.findByFilename("mine a loop.wav");
    REQUIRE(mineEntry != nullptr);
    CHECK(mineEntry->isUserFolder);
    CHECK(mineEntry->sourceFolder == folderA.getFullPathName().toStdString());

    starter.deleteRecursively();
    folderA.deleteRecursively();
    folderB.deleteRecursively();
}

TEST_CASE("F52 s2: two folders' identically named loops get distinct ids, never a collision",
          "[f52][f52_stage2][library][multi_folder]") {
    const auto starter = freshFolder("collide_starter");
    const auto mine = freshFolder("collide_mine");
    writeLoop(starter, "kick.wav");
    writeLoop(mine, "kick.wav");

    const auto library = LoopLibrary::scanAggregate(starter, {mine}, false);

    REQUIRE(library.entries().size() == 2);
    CHECK(library.entries()[0].assetId != library.entries()[1].assetId);
    // Neither entry is shadowed behind the other's id: each looks itself up.
    for (const auto& e : library.entries())
        CHECK(library.findByAssetId(e.assetId) == &e);

    starter.deleteRecursively();
    mine.deleteRecursively();
}

TEST_CASE("F52 s2: one missing folder in an aggregate does not hide the others",
          "[f52][f52_stage2][library][multi_folder]") {
    const auto starter = freshFolder("partial_starter");
    writeLoop(starter, "starter loop.wav");
    const auto vanished = freshFolder("partial_vanished");
    REQUIRE(vanished.deleteRecursively());

    const auto library = LoopLibrary::scanAggregate(starter, {vanished}, false);

    REQUIRE(library.entries().size() == 1);
    CHECK(library.entries().front().filename == "starter loop.wav");
    REQUIRE(library.folderProblems().size() == 1);
    CHECK(library.folderProblems().front().folder == vanished);
    CHECK(library.folderProblems().front().problem.find("does not exist") != std::string::npos);

    starter.deleteRecursively();
}

TEST_CASE("F52 s2: LoopFolderRegistry add/remove persist and never duplicate an entry",
          "[f52][f52_stage2][registry]") {
    TestFixtures::ScopedSavedLoopsFolder restoreLoopsFolder;
    const auto folderA = freshFolder("registry_a");
    const auto folderB = freshFolder("registry_b");
    juce::String error;

    REQUIRE(LoopFolderRegistry::addUserFolder(folderA, error));
    REQUIRE(LoopFolderRegistry::addUserFolder(folderB, error));
    REQUIRE(LoopFolderRegistry::addUserFolder(folderA, error));   // idempotent

    auto folders = LoopFolderRegistry::userFolders();
    REQUIRE(folders.size() == 2);
    CHECK(folders[0] == folderA);
    CHECK(folders[1] == folderB);

    CHECK(LoopFolderRegistry::removeUserFolder(folderA));
    folders = LoopFolderRegistry::userFolders();
    REQUIRE(folders.size() == 1);
    CHECK(folders.front() == folderB);

    CHECK(LoopFolderRegistry::removeUserFolder(folderA));   // already gone: still a success

    folderA.deleteRecursively();
    folderB.deleteRecursively();
}

TEST_CASE("F52 s2: a pre-F52 single saved folder migrates into My folders on first read, without writing anything",
          "[f52][f52_stage2][registry]") {
    TestFixtures::ScopedSavedLoopsFolder restoreLoopsFolder;
    const auto legacyFolder = freshFolder("legacy_single");

    // Written the way LoopBrowserPanel::setLoopsFolder wrote a chosen folder
    // before F52 s2 introduced the registry, with no registry file present.
    const auto legacyFile = AudioEngine::getAppDataDirectory().getChildFile("loop_folder.txt");
    legacyFile.getParentDirectory().createDirectory();
    legacyFile.replaceWithText(legacyFolder.getFullPathName());
    const auto registryFile = AudioEngine::getAppDataDirectory().getChildFile("loop_user_folders.json");
    registryFile.deleteFile();

    const auto folders = LoopFolderRegistry::userFolders();

    REQUIRE(folders.size() == 1);
    CHECK(folders.front() == legacyFolder);
    CHECK_FALSE(registryFile.existsAsFile());   // a read never writes

    legacyFolder.deleteRecursively();
}

TEST_CASE("F52 s2: the browser aggregates the starter shelf with two registered My folders, "
          "and removing the selected one leaves the rest usable",
          "[f52][f52_stage2][multi_folder][integration]") {
    const auto starter = freshFolder("panel_starter");
    const auto loopStarter = writeLoop(starter, "starter loop.wav");
    TestFixtures::ScopedStarterLoopsFolderOverride starterOverride(starter.getFullPathName().toStdString());

    BrowserFixture f;
    const auto folderA = freshFolder("panel_mine_a");
    const auto loopA = writeLoop(folderA, "mine a.wav");
    const auto folderB = freshFolder("panel_mine_b");
    const auto loopB = writeLoop(folderB, "mine b.wav");

    f.panel.setLoopsFolder(folderA);
    f.panel.setLoopsFolder(folderB);   // additive: A is not dropped

    CHECK(f.panel.getFilteredFiles().contains(loopStarter));
    CHECK(f.panel.getFilteredFiles().contains(loopA));
    CHECK(f.panel.getFilteredFiles().contains(loopB));

    // B was set last, so it is the selected folder Remove acts on.
    f.panel.buttonClicked(&f.panel.getRemoveFolderButton());
    CHECK(f.panel.getFilteredFiles().contains(loopStarter));
    CHECK(f.panel.getFilteredFiles().contains(loopA));
    CHECK_FALSE(f.panel.getFilteredFiles().contains(loopB));

    starter.deleteRecursively();
    folderA.deleteRecursively();
    folderB.deleteRecursively();
}

TEST_CASE("F52 s2: metadata can be saved for any registered folder, not only the selected one",
          "[f52][f52_stage2][metadata][multi_folder]") {
    BrowserFixture f;
    const auto folderA = freshFolder("meta_a");
    const auto loopA = writeLoop(folderA, "phrase.wav");
    const auto folderB = freshFolder("meta_b");
    const auto loopB = writeLoop(folderB, "phrase.wav");

    f.panel.setLoopsFolder(folderA);
    f.panel.setLoopsFolder(folderB);   // B is now selected; A remains registered

    juce::String error;
    REQUIRE(f.panel.setUserMetadata(loopA, 100.0, "G", error));
    INFO(error.toStdString());
    CHECK(lookupPackAnnotation(loopA).bpm == Catch::Approx(100.0));
    REQUIRE(f.panel.setUserMetadata(loopB, 120.0, "D", error));
    CHECK(f.panel.getMetadataForFile(loopA).bpm == Catch::Approx(100.0));
    CHECK(f.panel.getMetadataForFile(loopA).key == "G");
    CHECK(f.panel.getMetadataForFile(loopB).bpm == Catch::Approx(120.0));
    CHECK(f.panel.getMetadataForFile(loopB).key == "D");
    // Finish a visibility discovery without dispatching its GUI callback. A
    // newer explicit edit must supersede that queued, now-stale snapshot.
    f.panel.setVisible(false);
    f.panel.setVisible(true);
    finishBackgroundJobsWithoutDispatch();
    // Refresh must replace the indexed metadata, not retain the first snapshot.
    REQUIRE(f.panel.setUserMetadata(loopA, 80.0, "C", error));
    pumpProofMessages(100);
    CHECK(f.panel.getMetadataForFile(loopA).bpm == Catch::Approx(80.0));
    CHECK(f.panel.getMetadataForFile(loopB).bpm == Catch::Approx(120.0));

    folderA.deleteRecursively();
    folderB.deleteRecursively();
}

TEST_CASE("F52 s2: identically named loops keep the metadata from their own folder",
          "[f52][f52_stage2][metadata][multi_folder]") {
    const auto starter = freshFolder("same_name_starter");
    TestFixtures::ScopedStarterLoopsFolderOverride starterOverride(starter.getFullPathName().toStdString());
    BrowserFixture f;
    const auto folderA = freshFolder("same_name_a");
    const auto loopA = writeLoop(folderA, "shared.wav");
    const auto folderB = freshFolder("same_name_b");
    const auto loopB = writeLoop(folderB, "shared.wav");
    REQUIRE(folderA.getChildFile("loops_index.json").replaceWithText(
        R"({"loops":[{"filename":"shared.wav","bpm":90,"key":"C"}]})"));
    REQUIRE(folderB.getChildFile("loops_index.json").replaceWithText(
        R"({"loops":[{"filename":"shared.wav","bpm":120,"key":"G"}]})"));

    f.panel.setLoopsFolder(folderA);
    f.panel.setLoopsFolder(folderB);

    CHECK(f.panel.getMetadataForFile(loopA).bpm == Catch::Approx(90.0));
    CHECK(f.panel.getMetadataForFile(loopA).key == "C");
    CHECK(f.panel.getMetadataForFile(loopB).bpm == Catch::Approx(120.0));
    CHECK(f.panel.getMetadataForFile(loopB).key == "G");

    starter.deleteRecursively();
    folderA.deleteRecursively();
    folderB.deleteRecursively();
}
