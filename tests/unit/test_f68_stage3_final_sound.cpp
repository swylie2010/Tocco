/**
 * F68 stage 3 -- Freeze and final sound agree.
 *
 * The promise under test: what you hear while you work, what a frozen track plays,
 * and what an export contains are the same mix. Expected results are stated as
 * "the same signal" (a difference no larger than float rounding), not recomputed.
 * Song: a 0.5-peak 440 Hz tone, 8 beats, through a built-in reverb, a -6 dB fader,
 * a pan, a fade drawn as automation, and a post-fader send to a bus. 120 bpm.
 *
 * Cost: renders audio (several 6 s renders), freezes to files and saves songs in a
 * private temp folder; one case constructs a MainComponent and waits (bounded, 20 s
 * at most) for a real freeze job to fail -- it takes well under a second. Under 3 s.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include "F68MixFixtures.h"

#include <engine/FreezeCompare.h>
#include <state/ProjectPersistence.h>
#include <state/UndoStack.h>
#include <ui/MainComponent.h>

#include "MessageDispatchProof.h"

using namespace MusiqueBox;
using namespace MusiqueBox::F68;
using Catch::Approx;

namespace {

ProjectState mixedSong(const TempSong& song) {
    auto project = emptySong(song.root);
    auto track = toneTrack("a", writeTone(song.root, "a.wav", 440.0, 0.5f, 4.0), 8.0);
    track.volumeDb = -6.0f;
    track.pan = 0.3f;
    track.automationLanes.push_back({"volume", {{"v1", 0.0, -6.0f, "linear"}, {"v2", 4.0, -6.0f, "linear"}, {"v3", 8.0, -18.0f, "linear"}}});
    InsertEffect reverb;
    reverb.id = "fx_1";
    reverb.type = EffectType::Reverb;
    reverb.parameters = {{"room_size", 0.8f}, {"damping", 0.4f}, {"wet_level", 0.4f}, {"dry_level", 0.6f}, {"width", 1.0f}};
    track.inserts.push_back(reverb);
    track.sends.push_back({"bus", -6.0f, false, false});
    project.tracks.push_back(track);
    project.tracks.push_back(busTrack("bus"));
    return project;
}

float largestDifference(const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b) {
    return freeze_compare::largestDifference(a, b);
}

std::string fileHash(const juce::File& f) {
    juce::MemoryBlock block;
    f.loadFileAsData(block);
    return juce::SHA256(block.getData(), block.getSize()).toHexString().toStdString();
}

} // namespace

TEST_CASE("F68 s3: what plays live is what the export contains", "[f68][f68s3][rule25]") {
    TempSong song;
    const auto project = mixedSong(song);
    const auto exported = renderOffline(project, 0.0, 12.0);   // 6 s: the region and its reverb tail
    REQUIRE(exported.getNumSamples() == 6 * kRate);
    auto engine = liveEngine(project);
    const auto live = renderLive(*engine, 0.0, 6 * kRate);
    CHECK(exported.getMagnitude(0, exported.getNumSamples()) > 0.05f);
    CHECK(largestDifference(live, exported) < 1.0e-5f);
}

TEST_CASE("F68 s3: a frozen track sounds the same as it did live, tail included", "[f68][f68s3][rule25][plant]") {
    TempSong song;
    auto project = mixedSong(song);
    const auto before = renderOffline(project, 0.0, 12.0);
    REQUIRE(before.getNumSamples() > 0);
    auto engine = TestFixtures::makeEngine();
    engine->prepareToPlay(kRate, 512);
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<FreezeTrackCommand>(*engine, "a"), project));
    REQUIRE(project.tracks[0].isFrozen);
    const auto after = renderOffline(project, 0.0, 12.0);
    // The fader, pan, fade and send are applied once -- live -- on top of the frozen
    // audio; the reverb ran once, inside the freeze. Beat 8-12 is the tail.
    CHECK(largestDifference(before, after) < 1.0e-4f);
    CHECK(peakIn(after, 0, 4 * kRate + 2000, kRate) > 1.0e-3f);   // the tail is really there
}

TEST_CASE("F68 s3: the comparison says a fresh freeze matches", "[f68][f68s3]") {
    TempSong song;
    auto project = mixedSong(song);
    auto engine = TestFixtures::makeEngine();
    engine->prepareToPlay(kRate, 512);
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<FreezeTrackCommand>(*engine, "a"), project));
    const auto comparison = compareFreeze(project, "a", 0.0, 16.0);
    REQUIRE(comparison.ok);
    CHECK(comparison.largestDifferenceDb < -80.0f);
    CHECK(freezeComparisonSentence(comparison, "a").find("No audible difference") != std::string::npos);
}

TEST_CASE("F68 s3: a frozen track whose audio is missing plays live and says so", "[f68][f68s3]") {
    TempSong song;
    auto project = mixedSong(song);
    const auto live = renderOffline(project, 0.0, 12.0);
    auto engine = TestFixtures::makeEngine();
    engine->prepareToPlay(kRate, 512);
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<FreezeTrackCommand>(*engine, "a"), project));
    REQUIRE(resolveAssetPath(project.tracks[0].frozenFileReference, project).deleteFile());
    OfflineRenderParams params;
    params.startBeat = 0.0;
    params.endBeat = 12.0;
    const auto result = OfflineRenderService::renderToBuffer(project, params);
    REQUIRE(result.success);
    CHECK(largestDifference(live, result.buffer) < 1.0e-4f);   // not silence: the instrument path
    bool named = false;
    for (const auto& w : result.instrumentWarnings) named = named || w.find("Frozen audio not found") != std::string::npos;
    CHECK(named);
}

TEST_CASE("F68 s3: a cancelled freeze leaves no file and no change", "[f68][f68s3]") {
    TempSong song;
    auto project = mixedSong(song);
    const auto result = OfflineRenderService::renderFreezeGeneration(project, "a", [] { return true; });
    CHECK_FALSE(result.success);
    CHECK_FALSE(project.tracks[0].isFrozen);
    const auto frozenDir = song.root.getChildFile("frozen_audio");
    CHECK(frozenDir.findChildFiles(juce::File::findFiles, false, "*.wav").isEmpty());
}

TEST_CASE("F68 s3: a failed save leaves the saved song untouched and the open one frozen", "[f68][f68s3]") {
    TempSong song;
    auto project = mixedSong(song);
    const auto file = song.root.getChildFile("song.tocco");
    UndoStack stack;
    REQUIRE(saveProjectTransaction(project, file, &stack, nullptr).success);
    const auto savedBytes = fileHash(file);
    auto engine = TestFixtures::makeEngine();
    engine->prepareToPlay(kRate, 512);
    REQUIRE(stack.executeCommand(std::make_unique<FreezeTrackCommand>(*engine, "a"), project));
    SaveProjectOptions failing;
    failing.copyFile = [](const juce::File&, const juce::File&, std::string& why) { why = "disk full (test)"; return false; };
    const auto attempt = saveProjectTransaction(project, song.root.getChildFile("elsewhere").getChildFile("song.tocco"), &stack, nullptr, &failing);
    CHECK_FALSE(attempt.success);
    CHECK(fileHash(file) == savedBytes);
    CHECK(project.tracks[0].isFrozen);
}

TEST_CASE("F68 s3: the reference never changes its file or the export", "[f68][f68s3]") {
    TempSong song;
    auto project = mixedSong(song);
    const auto refSource = writeTone(song.root, "reference.wav", 1000.0, 0.25f, 4.0);
    const auto sourceHash = fileHash(refSource);
    auto engine = liveEngine(project);
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<ImportReferenceTrackCommand>(*engine, refSource.getFullPathName().toStdString()), project));
    const auto copy = resolveAssetPath(project.referenceTrackPath, project);
    const auto copyHash = fileHash(copy);
    const auto exportOff = renderOffline(project, 0.0, 8.0);
    REQUIRE(stack.executeCommand(std::make_unique<SetReferenceTrackActiveCommand>(*engine, true), project));
    REQUIRE(stack.executeCommand(std::make_unique<MatchReferenceLoudnessCommand>(*engine, 0.0, 8.0), project));
    const auto exportOn = renderOffline(project, 0.0, 8.0);
    CHECK(fileHash(refSource) == sourceHash);
    CHECK(fileHash(copy) == copyHash);
    CHECK(largestDifference(exportOff, exportOn) == 0.0f);   // no reference, no normalisation in the mix
    REQUIRE(copy.deleteFile());                                // a deleted reference
    REQUIRE_FALSE(copy.existsAsFile());
    CHECK(largestDifference(exportOff, renderOffline(project, 0.0, 8.0)) == 0.0f);
}

TEST_CASE("F68 s3: a failed freeze says so on the button that started it, with the reason", "[f68][f68s3][gui]") {
    // The song's folder is a FILE, so the freeze cannot make its frozen_audio folder:
    // a real failure on the real job route, not a simulated one.
    TempSong song;
    auto project = mixedSong(song);
    const auto notAFolder = song.root.getChildFile("not_a_folder");
    REQUIRE(notAFolder.replaceWithText("x"));
    project.projectFilePath.clear();
    project.sandboxProjectRoot = notAFolder.getFullPathName().toStdString();
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack(20);
    auto window = TestFixtures::makeMainComponent(project, engine, stack, {.detachAudioCallback = true, .width = 1280, .height = 720});
    auto* header = window->trackHeaderTileForTest(0);
    REQUIRE(header != nullptr);
    REQUIRE(header->freezeChipForTest().onClick);
    {   // Test mode freezes synchronously; the app uses the job route, so take that one
        // (as R30 s4 does), and put the flag back however this block is left.
        struct RestoreHeadless { bool was = gIsHeadlessTesting; ~RestoreHeadless() { gIsHeadlessTesting = was; } } restore;
        gIsHeadlessTesting = false;
        header->freezeChipForTest().onClick();   // what a click on the chip runs
    }
    CHECK(header->freezeJobForTest() == TrackHeaderComponent::FreezeJob::Running);   // said at once, before any result
    const double deadline = juce::Time::getMillisecondCounterHiRes() + 20000.0;   // bounded (Rule 23)
    while (header->freezeJobForTest() != TrackHeaderComponent::FreezeJob::Failed
           && juce::Time::getMillisecondCounterHiRes() < deadline)
        pumpProofMessages(20);
    REQUIRE(header->freezeJobForTest() == TrackHeaderComponent::FreezeJob::Failed);
    CHECK(header->freezeChipForTest().getButtonText() == "FREEZE FAILED");
    CHECK(header->freezeChipForTest().getTooltip().contains("Could not create project freeze media directory"));
    CHECK_FALSE(project.tracks[0].isFrozen);
}
