#include "LoopPreviewProof.h"
/** F52 shelf choices: favorites survive a folder collision, and recent means a
 * successful audition, not a selected row. Cost: tiny temp WAV/JSON I/O and one
 * heap AudioEngine/browser per GUI case; no MainComponent or hardware recording.
 * Preview prepares 0.1 seconds of test audio. No test should add five seconds.
 */
#include <catch2/catch_test_macros.hpp>
#include <state/LoopShelfChoices.h>
#include <state/LoopLibrary.h>
#include <shadow/ShadowState.h>
#include <ui/LoopBrowserPanel.h>
#include "TestFixtures.h"
#include <cmath>
#include <cstdlib>
using namespace MusiqueBox;

namespace {
/** Preserve even another case's isolated settings; never reset real user data. */
struct ChoicesFixture {
    juce::File settings = LoopShelfChoices::settingsFile();
    bool existed = settings.existsAsFile();
    juce::String saved = settings.loadFileAsString();
    juce::File root = juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getChildFile("ToccoF52Choices_" + juce::Uuid().toString());
    ChoicesFixture() { REQUIRE(root.createDirectory()); settings.deleteFile(); }
    ~ChoicesFixture() {
        if (existed) settings.replaceWithText(saved); else settings.deleteFile();
        root.deleteRecursively();
    }
    juce::File wav(const juce::String& name) {
        const auto file = root.getChildFile(name);
        REQUIRE(file.getParentDirectory().createDirectory());
        juce::WavAudioFormat format;
        auto stream = file.createOutputStream();
        REQUIRE(stream != nullptr);
        std::unique_ptr<juce::AudioFormatWriter> writer(format.createWriterFor(stream.release(), 44100, 1, 16, {}, 0));
        REQUIRE(writer != nullptr);
        juce::AudioBuffer<float> audio(1, 4410);
        for (int i = 0; i < 4410; ++i) audio.setSample(0, i, 0.15f * std::sin(i * 0.06f));
        REQUIRE(writer->writeFromAudioSampleBuffer(audio, 0, 4410));
        return file;
    }
};
}

TEST_CASE("F52 s2: favorites survive collisions, removal and re-registration without editing the song",
          "[f52][f52_stage2][shelf_choices]") {
    ChoicesFixture f;
    TestFixtures::ScopedSavedLoopsFolder folders;
    const auto a = f.wav("A/shared.wav"), b = f.wav("B/shared.wav");
    const auto key = LoopShelfChoices::keyForFile(a);
    ProjectState song;
    const auto before = serializeProject(song, 0.0, false);
    CHECK_FALSE(f.settings.exists());
    CHECK(LoopShelfChoices::read().favorites.isEmpty());
    CHECK_FALSE(f.settings.exists());
    SetLoopFavoriteCommand favorite(key, true);
    REQUIRE(favorite.execute(song));
    CHECK(LoopShelfChoices::read().favorites.contains(key));
    CHECK_FALSE(LoopShelfChoices::read().favorites.contains(LoopShelfChoices::keyForFile(b)));
    juce::String error;
    REQUIRE(LoopFolderRegistry::addUserFolder(a.getParentDirectory(), error));
    REQUIRE(LoopFolderRegistry::addUserFolder(b.getParentDirectory(), error));
    REQUIRE(LoopFolderRegistry::removeUserFolder(a.getParentDirectory()));
    REQUIRE(LoopFolderRegistry::addUserFolder(a.getParentDirectory(), error));
    CHECK(LoopShelfChoices::read().favorites.contains(LoopShelfChoices::keyForFile(a)));
    CHECK(a.existsAsFile()); CHECK(b.existsAsFile());
    REQUIRE(favorite.undo(song));
    CHECK_FALSE(LoopShelfChoices::read().favorites.contains(key));
    CHECK(serializeProject(song, 0.0, false) == before);
}

TEST_CASE("F52 s2: recents are bounded, unique and newest first; corrupt choices remain intact",
          "[f52][f52_stage2][shelf_choices]") {
    ChoicesFixture f;
    juce::String error;
    for (int i = 0; i < 40; ++i)
        REQUIRE(LoopShelfChoices::remember("starter:phrase" + juce::String(i), error));
    REQUIRE(LoopShelfChoices::remember("starter:phrase20", error));
    const auto snapshot = LoopShelfChoices::read();
    REQUIRE(snapshot.recent.size() == 32);
    CHECK(snapshot.recent[0] == "starter:phrase20");
    CHECK(snapshot.recent[1] == "starter:phrase39");
    CHECK_FALSE(snapshot.recent.contains("starter:phrase7"));
    REQUIRE(f.settings.replaceWithText("{broken"));
    ProjectState song;
    SetLoopFavoriteCommand command("starter:phrase20", true);
    CHECK_FALSE(command.execute(song));
    CHECK(command.getErrorMessage().find("Cannot read loop favorites/recent choices") != std::string::npos);
    CHECK(f.settings.loadFileAsString() == "{broken");
}

TEST_CASE("F52 s2: keyboard selection, Favorite and Recent operate on the visible source file",
          "[f52][f52_stage2][shelf_choices][integration]") {
    ChoicesFixture f;
    const auto first = f.wav("first.wav"), second = f.wav("second.wav");
    TestFixtures::ScopedStarterLoopsFolderOverride starter(f.root.getFullPathName().toStdString());
    TestFixtures::ScopedSavedLoopsFolder folders;
    ProjectState song;
    auto engine = TestFixtures::makeEngine();
    engine->previews().prepare(44100.0, 512);
    LoopBrowserPanel panel(song, *engine);
    panel.setBounds(0, 0, 280, 650);
    panel.setLoopsFolder(f.root);
    auto& list = panel.getLoopListBox();
    const int firstRow = panel.getFilteredFiles().indexOf(first);
    REQUIRE(firstRow >= 0);
    list.selectRow(firstRow); // same selectedRowsChanged callback as keyboard navigation
    CHECK(panel.getFavoriteButton().isEnabled());
    CHECK(LoopShelfChoices::read().recent.isEmpty());
    panel.getFavoriteButton().setToggleState(true, juce::dontSendNotification);
    panel.getFavoriteButton().onClick();
    panel.getShelfViewCombo().setSelectedId(2, juce::sendNotificationSync);
    REQUIRE(panel.getFilteredFiles().size() == 1);
    CHECK(panel.getFilteredFiles()[0] == first);
    CHECK(panel.getTooltipForRow(0).contains(first.getFullPathName()));
    CHECK(panel.getNameForRow(0) == "first, favorite");
    CHECK(panel.getFavoriteButton().getBounds().getWidth() >= 44);
    {
        ProjectState anotherSong;
        LoopBrowserPanel reopened(anotherSong, *engine);
        reopened.setLoopsFolder(f.root);
        reopened.getShelfViewCombo().setSelectedId(2, juce::sendNotificationSync);
        REQUIRE(reopened.getFilteredFiles().size() == 1);
        CHECK(reopened.getFilteredFiles()[0] == first);
        SetLoopFavoriteCommand fromAgent(LoopShelfChoices::keyForFile(second), true);
        REQUIRE(fromAgent.execute(anotherSong));
        LoopShelfChoices::changes().dispatchPendingMessages();
        CHECK(reopened.getFilteredFiles().size() == 2);
        CHECK(panel.getFilteredFiles().size() == 2);
        REQUIRE(fromAgent.undo(anotherSong));
        LoopShelfChoices::changes().dispatchPendingMessages();
    }
    panel.returnKeyPressed(0);
    requireLoopPreview(panel);
    CHECK(LoopShelfChoices::read().recent.size() == 1);
    panel.previewLoop(second);
    requireLoopPreview(panel);
    panel.stopPreview();
    panel.getShelfViewCombo().setSelectedId(3, juce::sendNotificationSync);
    REQUIRE(panel.getFilteredFiles().size() == 2);
    CHECK(panel.getFilteredFiles()[0] == second);
    CHECK(panel.getFilteredFiles()[1] == first);
    if (const auto* capture = std::getenv("TOCCO_F52_SHELF_CAPTURE")) {
        juce::File destination{juce::String(capture)};
        REQUIRE(destination.getParentDirectory().createDirectory());
        auto stream = destination.createOutputStream();
        REQUIRE(stream != nullptr);
        REQUIRE(stream->setPosition(0));
        REQUIRE(stream->truncate().wasOk()); // A repeated capture must replace the old PNG.
        juce::PNGImageFormat png;
        REQUIRE(png.writeImageToStream(panel.createComponentSnapshot(panel.getLocalBounds()), *stream));
    }
    panel.previewLoop(f.root.getChildFile("missing.wav"));
    CHECK_FALSE(panel.isPreviewActive());
    CHECK(LoopShelfChoices::read().recent.size() == 2);
    list.selectRow(1);
    panel.getFavoriteButton().setToggleState(false, juce::dontSendNotification);
    panel.getFavoriteButton().onClick();
    panel.getShelfViewCombo().setSelectedId(2, juce::sendNotificationSync);
    CHECK(panel.getFilteredFiles().isEmpty());
}

/** Native follow-up: the starter shelf must keep its category labels when it
 * uses cheap discovery. Cost: seven tiny fixture WAVs/JSON and one browser;
 * no MainComponent, native window, render or hardware. Detailed origin remains
 * Unknown without a valid PROVENANCE record, regardless of the display hint.
 */
TEST_CASE("F52 discovery category chips do not invent detailed provenance",
          "[f52][f52_stage2][shelf_choices][source-category]") {
    ChoicesFixture f;
    const auto loops = f.root.getChildFile("loops");
    for (const auto* name : {"sampled", "recorded", "synth", "invalid", "unspecified", "fixture", "declared_fixture"})
        f.wav("loops/" + juce::String(name) + ".wav");
    REQUIRE(loops.getChildFile("loops_index.json").replaceWithText(R"json({"loops":[
        {"filename":"sampled.wav","source_category":"SAMPLED"},
        {"filename":"recorded.wav","source_category":"RECORDING"},
        {"filename":"synth.wav","source_category":"SYNTH"},
        {"filename":"invalid.wav","source_category":"MADE UP"},
        {"filename":"unspecified.wav"},
        {"filename":"fixture.wav","source_category":"SAMPLED","placeholder":true},
        {"filename":"declared_fixture.wav","source_category":"FIXTURE"}
    ]})json"));
    TestFixtures::ScopedStarterLoopsFolderOverride starter(loops.getFullPathName().toStdString());
    TestFixtures::ScopedSavedLoopsFolder folders;
    ProjectState song;
    song.loopBrowserHidePlaceholders = false;
    auto engine = TestFixtures::makeEngine();
    LoopBrowserPanel panel(song, *engine);
    panel.setLoopsFolder(loops);
    const auto label = [&](const juce::String& name) {
        const int row = panel.getFilteredFiles().indexOf(loops.getChildFile(name + ".wav"));
        REQUIRE(row >= 0);
        return panel.getTooltipForRow(row);
    };
    CHECK(label("sampled").contains(" / SAMPLED\n"));
    CHECK(label("recorded").contains(" / RECORDING\n"));
    CHECK(label("synth").contains(" / SYNTH\n"));
    CHECK(label("invalid").contains(" / UNKNOWN\n"));
    CHECK(label("unspecified").contains(" / UNKNOWN\n"));
    CHECK(label("fixture").contains(" / FIXTURE\n"));
    CHECK(label("declared_fixture").contains(" / FIXTURE\n"));

    const auto detailed = LoopLibrary::scan(loops, true);
    REQUIRE(detailed.findByFilename("sampled.wav") != nullptr);
    CHECK(detailed.findByFilename("sampled.wav")->provenance == ProvenanceCategory::Unknown);
    CHECK(detailed.findByFilename("fixture.wav")->provenance == ProvenanceCategory::GeneratedFixture);
    REQUIRE(f.root.getChildFile("PROVENANCE.json").replaceWithText("{broken"));
    const auto malformed = LoopLibrary::scan(loops, true);
    CHECK(malformed.findByFilename("sampled.wav")->provenance == ProvenanceCategory::Unknown);
    REQUIRE(f.root.getChildFile("PROVENANCE.json").replaceWithText(
        R"json({"loops":{"sampled.wav":{"generator":"human","synthesised":false}}})json"));
    const auto authoritative = LoopLibrary::scan(loops, true);
    CHECK(authoritative.findByFilename("sampled.wav")->provenance == ProvenanceCategory::Recording);
    panel.getHidePlaceholdersButton().setToggleState(true, juce::sendNotificationSync);
    CHECK_FALSE(panel.getFilteredFiles().contains(loops.getChildFile("fixture.wav")));
    CHECK_FALSE(panel.getFilteredFiles().contains(loops.getChildFile("declared_fixture.wav")));
    CHECK(panel.getFilteredFiles().contains(loops.getChildFile("synth.wav")));
}
