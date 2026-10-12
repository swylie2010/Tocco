#include "LoopPreviewProof.h"
/**
 * F51 — the first real loops Sowily dropped in (2026-09-17).
 * =============================================================================
 * Two things went wrong the first time he used his own loop folder:
 *
 *  1. The preview kept playing after he dragged the loop onto a track. Muting the
 *     track did nothing (the preview is not a track) and the transport's Stop did
 *     nothing (only Play, Space-to-play and Record stopped a preview).
 *
 *  2. The guitar ("..._85_guitar_loop...") plays at 85 BPM against a 120 BPM song.
 *     Tocco DID read the 85 and asked; the question said stretching "changes speed
 *     and pitch", which is false (the stretcher keeps pitch), and offered "Play at
 *     native speed" without saying that means drifting out of time. The piano, whose
 *     120 already matched the song, was asked the same question for no reason.
 * =============================================================================
 */
#include <catch2/catch_test_macros.hpp>

#include <engine/AudioEngine.h>
#include <state/CommandVocabulary.h>
#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <ui/LoopBrowserPanel.h>
#include <ui/MainComponent.h>

#include "TestFixtures.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_gui_basics/juce_gui_basics.h>

using namespace MusiqueBox;

namespace {

/** One second of stereo silence named `name` in a fresh temp folder. */
juce::File writeLoop(const juce::File& folder, const juce::String& name)
{
    auto file = folder.getChildFile(name);
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::FileOutputStream> out(file.createOutputStream());
    REQUIRE(out != nullptr);
    std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(out.release(), 44100, 2, 16, {}, 0));
    REQUIRE(writer != nullptr);
    juce::AudioBuffer<float> buffer(2, 44100);
    buffer.clear();
    writer->writeFromAudioSampleBuffer(buffer, 0, buffer.getNumSamples());
    return file;
}

struct PreviewingWindow {
    ProjectState project;
    std::unique_ptr<AudioEngine> engine = TestFixtures::makeEngine();
    UndoStack undo{10};
    std::unique_ptr<MainComponent> ui;
    juce::File folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
                            .getChildFile("ToccoF51PreviewStops_" + juce::Uuid().toString());
    TestFixtures::ScopedSavedLoopsFolder restoreLoopsFolder;
    juce::File loop;

    PreviewingWindow() {
        ui = TestFixtures::makeMainComponent(project, *engine, undo);
        ui->getDeviceManager().removeAudioCallback(ui.get());
        engine->previews().prepare(48000.0, 512);   // R30 s2: a preview needs an open output; a headless test opens a "speaker" (48 kHz, 512) so the sound has somewhere to go.
        ui->setSize(1280, 720);
        REQUIRE(folder.createDirectory());
        loop = writeLoop(folder, "quiet_loop.wav");   // no number in the name: no tempo question
        auto* browser = ui->getLoopBrowserPanel();
        REQUIRE(browser != nullptr);
        browser->setLoopsFolder(folder);
        browser->previewLoop(loop);
        requireLoopPreview(*browser);
    }
    ~PreviewingWindow() {
        if (auto* browser = ui->getLoopBrowserPanel()) browser->stopPreview();
        folder.deleteRecursively();
    }
};

} // namespace

TEST_CASE("F51 loops: the transport Stop button stops a loop preview", "[f51][loops][preview]")
{
    PreviewingWindow w;
    w.ui->buttonClicked(&w.ui->getStopButton());
    CHECK_FALSE(w.ui->getLoopBrowserPanel()->isPreviewActive());
}

TEST_CASE("F51 loops: Space that stops the song also stops a loop preview", "[f51][loops][preview]")
{
    // Space while stopped already stopped the preview (it starts the song). This pins
    // the other half: Space while PLAYING stops the song and must stop the preview too.
    PreviewingWindow w;
    w.ui->buttonClicked(&w.ui->getPlayButton());
    w.ui->getLoopBrowserPanel()->previewLoop(w.loop);
    requireLoopPreview(*w.ui->getLoopBrowserPanel());
    REQUIRE(w.engine->isPlaying());
    w.ui->keyPressed(juce::KeyPress(juce::KeyPress::spaceKey));
    CHECK_FALSE(w.engine->isPlaying());
    CHECK_FALSE(w.ui->getLoopBrowserPanel()->isPreviewActive());
}

TEST_CASE("F51 loops: dropping a loop onto the song stops its preview", "[f51][loops][preview]")
{
    PreviewingWindow w;
    const auto tracksBefore = w.project.tracks.size();
    juce::DragAndDropTarget::SourceDetails drop(
        juce::var("loop_file:" + w.loop.getFullPathName()), w.ui->getLoopBrowserPanel(), {600, 300});
    w.ui->itemDropped(drop);
    CHECK(w.project.tracks.size() == tracksBefore + 1);   // the drop itself still lands
    CHECK_FALSE(w.ui->getLoopBrowserPanel()->isPreviewActive());
}

TEST_CASE("F51 loops: a loop already at the song's tempo is placed without a question", "[f51][loops][tempo]")
{
    double detected = 0.0;
    std::string question;
    const auto decision = ImportAudioFileCommand::getBpmDecision(
        120.0, "862574__josefpres__piano-loops-212-octave-down-short-loop-120-bpm", 0.0, "", detected, question);
    CHECK(detected == 120.0);
    CHECK(decision == LoopBpmDecision::applied);
    CHECK(question.empty());
}

TEST_CASE("F51 loops: a loop at another tempo still asks, and never claims the pitch changes", "[f51][loops][tempo]")
{
    double detected = 0.0;
    std::string question;
    const auto decision = ImportAudioFileCommand::getBpmDecision(
        120.0, "861016__formaudioworks__fa_free_85_guitar_loop_echoes_dbm", 0.0, "", detected, question);
    CHECK(detected == 85.0);
    CHECK(decision == LoopBpmDecision::question_pending);
    INFO(question);
    CHECK(question.find("and pitch") == std::string::npos);
    CHECK(question.find("not its pitch") != std::string::npos);
}

TEST_CASE("F51 loops: the tempo choice tells a person what each answer does to their song", "[f51][loops][tempo]")
{
    const auto choice = loopTempoChoiceForPerson(85.0, 120.0);
    INFO(choice.message);
    CHECK(choice.title == "Match this loop to your song?");
    CHECK(choice.message.find("85 BPM") != std::string::npos);
    CHECK(choice.message.find("120 BPM") != std::string::npos);
    CHECK(choice.message.find("pitch does not change") != std::string::npos);
    CHECK(choice.message.find("out of time") != std::string::npos);
    CHECK(choice.matchButton == "Match my song");
    CHECK(choice.keepButton == "Keep as recorded");
}
