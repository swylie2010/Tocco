/**
 * Hearing H2 -- Tocco reads the words of a recorded vocal, and says plainly what it could not read.
 *
 * WHY: the speech reader (whisper.cpp) can invent words over silence or held notes (Sowily's
 * research, plan 6a). These tests pin the guards: the reading warns first, marks doubtful words,
 * lists the stretches it never read, refuses a model download that does not match its SHA-256,
 * and refuses -- naming the menu -- when no model is installed.
 *
 * Every case runs in the test runner's own data folder (test_runner.cpp), never the person's, so
 * "installed" means installed there. Run the hidden cases on their own, one per run.
 *
 * The live case (hidden, "[.h2-live]") runs the real helper on a real clip and is the
 * invented-words proof. It needs two files from outside the repo (no audio ships in the repo):
 *   TOCCO_TEST_SPEECH_MODEL = path to ggml-tiny.en.bin (or another catalogue model)
 *   TOCCO_TEST_SPEECH_CLIP  = a 16 kHz wav: speech to 3.4 s, silence to 7.4 s, a held tone to 11.4 s, speech
 */
#include <catch2/catch_test_macros.hpp>
#include <agent/DialogControl.h>
#include <common/AppPaths.h>
#include <engine/JobQueue.h>
#include <state/StateModels.h>
#include <state/WordsReading.h>
#include <state/RecordingWordsCommand.h>
#include <state/UndoStack.h>
#include <ui/RecordingWordsWindow.h>
#include <ui/Finish.h>
#include <ui/MetalLookAndFeel.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_cryptography/juce_cryptography.h>
#include <juce_events/juce_events.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <thread>

using namespace MusiqueBox;

namespace {
bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

/** A helper answer: two voiced parts, 0.1-2.7 s and 11.6-14.0 s, of a 14.7 s take. */
const char* kAnswer = R"({"success": true, "seconds": 14.7,
  "voiced": [{"start": 0.1, "end": 2.7}, {"start": 11.6, "end": 14.0}],
  "words": [{"text": "The", "start": 0.13, "end": 0.27, "p": 0.85},
            {"text": "quick", "start": 0.33, "end": 0.69, "p": 0.31},
            {"text": "fox,", "start": 0.7, "end": 2.6, "p": 0.9},
            {"text": "please", "start": 11.62, "end": 11.82, "p": 0.96},
            {"text": "stay.", "start": 11.9, "end": 12.4, "p": 0.99}]})";

/** A song with one audio region `r1` whose take points at `file`. */
ProjectState songWith(const juce::File& file) {
    ProjectState song;
    song.projectFilePath = file.getSiblingFile("song.tocco").getFullPathName().toStdString();
    Track track; track.id = "t1"; track.name = "Vocal"; track.type = TrackType::Audio;
    Region region; region.id = "r1"; region.type = RegionType::Audio; region.lengthBeats = 8;
    region.fileReference = file.getFileName().toStdString();
    Take take; take.takeId = "take_1"; take.fileReference = region.fileReference; take.source = TakeSource::Recorded;
    region.takes.push_back(take); region.activeTakeId = "take_1";
    track.regions.push_back(region); song.tracks.push_back(track);
    return song;
}

/** Waits for a job to end; returns it. */
Job waitFor(const std::string& id) {
    Job job;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(10);
    while (std::chrono::steady_clock::now() < deadline) {
        if (JobQueue::getSharedJobQueue().getJob(id, job) && job.status != JobStatus::Queued && job.status != JobStatus::Running) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return job;
}
} // namespace

TEST_CASE("H2: the words reading warns first, marks doubtful words, and lists what it never read", "[hearing][h2]") {
    const auto text = wordsText(kAnswer, "take_1", "tiny.en");
    INFO(text);
    // The warning comes before any word, so an AI reads it before it reads the words.
    const auto warning = text.find("it can invent a word that was never sung");
    REQUIRE(warning != std::string::npos);
    CHECK(warning < text.find("The quick"));
    CHECK(has(text, "read by the speech reader (tiny.en), not by a person"));
    CHECK(has(text, "0:00.1 to 0:02.7: The quick (?) fox,\n"));
    CHECK(has(text, "0:11.6 to 0:14.0: please stay.\n"));
    CHECK(has(text, "Not read (no voice detected there): 0:02.7 to 0:11.6.\n"));   // the trailing 0.7 s is too short to list
    CHECK(has(text, "Nothing here changes the song;"));
    CHECK(has(text, "set_recording_words puts them in (undoable)"));   // the next step is named, never taken
}

TEST_CASE("H2: a failed or empty reading says so, and never shows words", "[hearing][h2]") {
    CHECK(wordsText(R"({"success": false, "error": "The audio file cannot be read."})", "take_1", "tiny.en")
          == "The words of take take_1 could not be read: The audio file cannot be read.");
    const auto silent = wordsText(R"({"success": true, "seconds": 5, "voiced": [], "words": []})", "take_1", "tiny.en");
    CHECK(has(silent, "No words were heard."));
    CHECK(has(silent, "Not read (no voice detected there): 0:00.0 to 0:05.0."));
}

TEST_CASE("H2: a speech model is used only if its size and SHA-256 are exactly the catalogue's", "[hearing][h2]") {
    juce::ScopedJuceInitialiser_GUI gui;
    const auto dir = juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp").getNonexistentChildFile("tocco_h2", "");
    REQUIRE(dir.createDirectory());
    const auto file = dir.getChildFile("model.bin");
    REQUIRE(file.replaceWithText("not a model"));
    SpeechModel model{"test.en", "11 bytes", 11, "", ""};
    model.sha256 = juce::SHA256(file).toHexString().toStdString();
    CHECK(speechModelProblem(file, model).empty());
    SpeechModel wrongSize = model; wrongSize.bytes = 12;
    CHECK(has(speechModelProblem(file, wrongSize), "is 11 bytes"));
    SpeechModel wrongHash = model; wrongHash.sha256 = std::string(64, '0');
    CHECK(has(speechModelProblem(file, wrongHash), "SHA-256 does not match"));
    CHECK(has(speechModelProblem(dir.getChildFile("gone.bin"), model), "missing"));
    // Every catalogue entry is pinned: a hash of 64 hex characters and a real size.
    for (const auto& m : speechModels()) { CHECK(m.sha256.size() == 64); CHECK(m.bytes > 50'000'000); }
    std::string error;
    CHECK(enqueueSpeechModelInstall("huge.en", nullptr, error).empty());
    CHECK(has(error, "no speech model called huge.en"));
    dir.deleteRecursively();
}

TEST_CASE("H2: with no speech model installed, reading words refuses and names how to install one", "[hearing][h2]") {
    juce::ScopedJuceInitialiser_GUI gui;
    REQUIRE(installedSpeechModel() == nullptr);
    const auto dir = juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp").getNonexistentChildFile("tocco_h2", "");
    REQUIRE(dir.createDirectory());
    const auto file = dir.getChildFile("line.wav");
    REQUIRE(file.replaceWithText("RIFF"));
    std::string error;
    CHECK(enqueueWordsReading(songWith(file), "r1", "", nullptr, error).empty());
    CHECK(has(error, "No speech reader is installed"));
    CHECK(has(error, "Help > Install Speech Reader"));
    CHECK(has(error, "ask_to_install_speech_reader"));
    CHECK(enqueueWordsReading(songWith(file), "nope", "", nullptr, error).empty());
    CHECK(has(error, "There is no region nope."));
    dir.deleteRecursively();
}

TEST_CASE("H2 live: no words are invented over silence or a held tone", "[.h2-live]") {
    juce::ScopedJuceInitialiser_GUI gui;
    const auto modelPath = juce::SystemStats::getEnvironmentVariable("TOCCO_TEST_SPEECH_MODEL", "");
    const auto clipPath = juce::SystemStats::getEnvironmentVariable("TOCCO_TEST_SPEECH_CLIP", "");
    REQUIRE(modelPath.isNotEmpty());
    REQUIRE(clipPath.isNotEmpty());
    const juce::File model(modelPath);
    const SpeechModel* entry = nullptr;
    for (const auto& m : speechModels()) if (model.getSize() == m.bytes) entry = &m;
    REQUIRE(entry);
    REQUIRE(speechModelProblem(model, *entry).empty());
    REQUIRE(speechModelFile(*entry).getParentDirectory().createDirectory());
    REQUIRE(model.copyFileTo(speechModelFile(*entry)));
    const auto dir = juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp").getNonexistentChildFile("tocco_h2", "");
    REQUIRE(dir.createDirectory());
    const auto clip = dir.getChildFile("clip.wav");
    REQUIRE(juce::File(clipPath).copyFileTo(clip));

    std::string error;
    const auto id = enqueueWordsReading(songWith(clip), "r1", "", nullptr, error);
    INFO(error);
    REQUIRE_FALSE(id.empty());
    const auto job = waitFor(id);
    INFO(job.error);
    REQUIRE(job.status == JobStatus::Done);
    const auto& text = job.resultRef;
    INFO(text);
    CHECK(has(text, "jumps over the lazy dog"));
    CHECK(has(text, "yellow umbrella"));
    // The silence and the tone (3.4 to 11.4 s) are listed as not read, and no line of words starts in them.
    CHECK(has(text, "Not read (no voice detected there): 0:02."));
    for (const auto* t : {"0:03.", "0:04.", "0:05.", "0:06.", "0:07.", "0:08.", "0:09.", "0:10."})
        CHECK_FALSE(has(text, std::string("\n") + t));
    dir.deleteRecursively();
    speechModelDirectory().deleteRecursively();
}

TEST_CASE("H2: an AI can close the install question but cannot press install on it", "[hearing][h2]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto question = std::make_unique<juce::AlertWindow>("Install Speech Reader", "test", juce::MessageBoxIconType::QuestionIcon);
    question->addButton("tiny.en (78 MB)", 1);
    question->addButton("Not now", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    CHECK_FALSE(isPersonOnlyDialog(*question));
    markPersonOnlyDialog(*question);
    REQUIRE(isPersonOnlyDialog(*question));
    question->enterModalState(false);
    std::string id;
    const auto listed = listOpenDialogs();
    for (const auto& row : *listed["dialogs"].getArray())
        if (row["title"].toString() == "Install Speech Reader") {
            id = row["dialog_id"].toString().toStdString();
            CHECK(row["person_only"].toString().contains("Only the person can choose"));
        }
    REQUIRE_FALSE(id.empty());
    std::string message;
    CHECK_FALSE(answerOpenDialog(id, "tiny.en (78 MB)", message));
    CHECK(has(message, "Only the person can answer"));
    CHECK(question->isCurrentlyModal());                  // still waiting for the person
    question->exitModalState(0);
}

TEST_CASE("H2 download: tiny.en downloads, is checked by SHA-256, and is then the installed reader", "[.h2-download]") {
    juce::ScopedJuceInitialiser_GUI gui;
    REQUIRE(installedSpeechModel() == nullptr);
    std::string error;
    const auto id = enqueueSpeechModelInstall("tiny.en", nullptr, error);
    INFO(error);
    REQUIRE_FALSE(id.empty());
    const auto job = waitFor(id);
    INFO(job.error);
    REQUIRE(job.status == JobStatus::Done);
    CHECK(has(job.resultRef, "checked by SHA-256"));
    REQUIRE(installedSpeechModel() != nullptr);
    CHECK(installedSpeechModel()->name == "tiny.en");
    CHECK_FALSE(speechModelFile(*installedSpeechModel()).getSiblingFile("ggml-tiny.en.bin.part").exists());
    speechModelDirectory().deleteRecursively();   // 78 MB: never leave it behind
}

// ---- H2 part 2: corrected words go into the song as one undoable step, with their source -------------------------

TEST_CASE("H2 words in: a recording's words go in as one undoable step, with Tocco's source line", "[hearing][h2]") {
    auto song = songWith(juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp/h2_words.wav"));
    UndoStack stack;
    const auto source = recordingWordsSource(WordsDoor::PersonInWindow, "take_1");
    REQUIRE(stack.executeCommand(std::make_unique<SetRecordingWordsCommand>("r1", "hold on\r\nlet go", source), song));
    // Undo puts back a copy of the whole song, so look the region up again after each step (never keep a reference).
    auto region = [&song]() -> const Region& { return song.tracks[0].regions[0]; };
    CHECK(region().lyrics == "hold on\nlet go");                               // Windows line ends made plain
    CHECK(region().lyricsSource == source);
    CHECK(has(stack.getLastResultMessage(), "Source recorded: Typed or corrected by the person"));
    REQUIRE(stack.executeCommand(std::make_unique<SetRecordingWordsCommand>("r1", "", "ignored"), song));
    CHECK(region().lyrics.empty());
    CHECK(region().lyricsSource.empty());                                      // no words, no claim about them
    REQUIRE(stack.undo(song));
    CHECK(region().lyrics == "hold on\nlet go");
    CHECK(region().lyricsSource == source);
    REQUIRE(stack.undo(song));
    CHECK(region().lyrics.empty());
    CHECK(region().lyricsSource.empty());
}

TEST_CASE("H2 words in: refused for a missing region, a note region, a locked track and bad text", "[hearing][h2]") {
    auto song = songWith(juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp/h2_words.wav"));
    auto refusal = [&song](const std::string& region, const std::string& words) {
        SetRecordingWordsCommand cmd(region, words, "source");
        return cmd.execute(song) ? std::string() : cmd.getErrorMessage();
    };
    CHECK(has(refusal("nope", "hi"), "There is no region nope."));
    CHECK(has(refusal("r1", std::string("bad\x01text")), "control character"));
    CHECK(has(refusal("r1", std::string(kMaxRecordingWordsChars + 1, 'a')), "at most 20000"));
    song.tracks[0].regions[0].type = RegionType::Midi;
    CHECK(has(refusal("r1", "hi"), "is not a recording"));
    song.tracks[0].regions[0].type = RegionType::Audio;
    song.tracks[0].editLocked = true;
    CHECK(has(refusal("r1", "hi"), "is locked"));
    CHECK(song.tracks[0].regions[0].lyrics.empty());                         // nothing changed by any refusal
}

TEST_CASE("H2 words in: each door writes its own source line; a caller cannot write one", "[hearing][h2]") {
    const auto today = juce::Time::getCurrentTime().formatted("%Y-%m-%d").toStdString();
    CHECK(recordingWordsSource(WordsDoor::PersonInWindow, "take_1") == "Typed or corrected by the person in Tocco's Words window, " + today + ".");
    CHECK(has(recordingWordsSource(WordsDoor::PersonFromSpeechReader, "take_1"), "Read from take take_1 by the speech reader (none installed now), then corrected by the person"));
    CHECK(has(recordingWordsSource(WordsDoor::AiFromThePerson, "take_1"), "Given by the person to an AI, which put them in over MCP"));
    CHECK(has(recordingWordsSource(WordsDoor::AiFromSpeechReader, ""), "Read from the recording by the speech reader"));
    CHECK(has(recordingWordsSource(WordsDoor::AiFromSpeechReader, ""), "checked with the person by an AI"));
}

TEST_CASE("H2 words in: the Words window takes just the words from a reading, (?) marks kept", "[hearing][h2]") {
    CHECK(wordsOfReading(wordsText(kAnswer, "take_1", "tiny.en")) == "The quick (?) fox,\nplease stay.");
    CHECK(wordsOfReading(wordsText(R"({"success": true, "seconds": 5, "voiced": [], "words": []})", "take_1", "tiny.en")).empty());
}

namespace {
/** The panel's button with this text, or null. */
juce::TextButton* buttonCalled(juce::Component& panel, const juce::String& text) {
    for (auto* child : panel.getChildren())
        if (auto* b = dynamic_cast<juce::TextButton*>(child); b && b->getButtonText() == text) return b;
    return nullptr;
}
juce::TextEditor* editorOf(juce::Component& panel) {
    for (auto* child : panel.getChildren()) if (auto* e = dynamic_cast<juce::TextEditor*>(child)) return e;
    return nullptr;
}
/** Every label's text, joined, so a test can read what the window is telling the person. */
std::string labelsOf(juce::Component& panel) {
    std::string all;
    for (auto* child : panel.getChildren()) if (auto* l = dynamic_cast<juce::Label*>(child)) all += l->getText().toStdString() + "\n";
    return all;
}
} // namespace

TEST_CASE("H2 words in: the person's Words window reads, refuses (?) marks, and puts in with the reader's source", "[hearing][h2]") {
    juce::ScopedJuceInitialiser_GUI gui;
    std::function<void(const Job&)> finishReading;
    std::string putWords, putSource;
    RecordingWordsWindowSetup setup;
    setup.regionId = "r1"; setup.title = "\"Vocal\", region r1"; setup.takeId = "take_1";
    setup.startReading = [&finishReading](std::function<void(const Job&)> done, std::string&) { finishReading = std::move(done); return std::string("job_test"); };
    setup.putIn = [&putWords, &putSource](const std::string& w, const std::string& s) { putWords = w; putSource = s; return std::string(); };
    auto panel = makeRecordingWordsPanel(setup);
    REQUIRE(panel);
    CHECK(has(labelsOf(*panel), "No words are in the song for this recording yet."));
    auto* read = buttonCalled(*panel, "Read the Words");
    auto* putIn = buttonCalled(*panel, "Put In");
    REQUIRE(read); REQUIRE(putIn); REQUIRE(editorOf(*panel));
    REQUIRE(buttonCalled(*panel, "Close"));

    read->onClick();                                                         // the person presses Read the Words
    CHECK(read->getButtonText() == "Stop Reading");                          // it says it is working, and how to stop
    CHECK(has(labelsOf(*panel), "Reading the words"));
    Job done; done.status = JobStatus::Done; done.resultRef = wordsText(kAnswer, "take_1", "tiny.en");
    REQUIRE(finishReading);
    finishReading(done);
    CHECK(editorOf(*panel)->getText() == "The quick (?) fox,\nplease stay.");
    CHECK(has(labelsOf(*panel), "Correct every word marked (?)"));

    putIn->onClick();                                                        // marks still there: refused, nothing put in
    CHECK(putWords.empty());
    CHECK(has(labelsOf(*panel), "still marked (?)"));
    editorOf(*panel)->setText("The quick brown fox,\nplease stay.");
    putIn->onClick();
    CHECK(putWords == "The quick brown fox,\nplease stay.");
    CHECK(has(putSource, "Read from take take_1 by the speech reader"));
    CHECK(has(putSource, "then corrected by the person in Tocco's Words window"));
    CHECK(has(labelsOf(*panel), "Now in the song. Read from take take_1"));

    // A picture of the window for a person to look at (kept in tests/temp, never committed).
    panel->setSize(620, 420);
    const auto shot = juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp/h2_words_window.png");
    shot.deleteFile();
    juce::FileOutputStream out(shot);
    REQUIRE(out.openedOk());
    REQUIRE(juce::PNGImageFormat().writeImageToStream(panel->createComponentSnapshot(panel->getLocalBounds()), out));
}

TEST_CASE("H2 words in: typing words in the window (no reading) records the person as the source", "[hearing][h2]") {
    juce::ScopedJuceInitialiser_GUI gui;
    std::string putSource;
    RecordingWordsWindowSetup setup;
    setup.regionId = "r1"; setup.title = "\"Vocal\", region r1"; setup.takeId = "take_1";
    setup.words = "old words"; setup.source = "Given by the person to an AI, which put them in over MCP, 2026-11-08.";
    setup.startReading = [](std::function<void(const Job&)>, std::string& error) { error = "No speech reader is installed yet. Choose Help > Install Speech Reader, then press Read the Words again."; return std::string(); };
    setup.putIn = [&putSource](const std::string&, const std::string& s) { putSource = s; return std::string(); };
    auto panel = makeRecordingWordsPanel(setup);
    CHECK(editorOf(*panel)->getText() == "old words");
    CHECK(has(labelsOf(*panel), "Now in the song. Given by the person to an AI"));
    buttonCalled(*panel, "Read the Words")->onClick();
    CHECK(has(labelsOf(*panel), "Choose Help > Install Speech Reader"));      // the refusal is shown, in the person's words
    CHECK(buttonCalled(*panel, "Read the Words"));                           // and nothing is left "reading"
    editorOf(*panel)->setText("hold on");
    buttonCalled(*panel, "Put In")->onClick();
    CHECK(has(putSource, "Typed or corrected by the person in Tocco's Words window"));
}

namespace {
double luminance(juce::Colour c) {
    const auto channel = [](juce::uint8 v) { const double s = v / 255.0; return s <= 0.03928 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4); };
    return 0.2126 * channel(c.getRed()) + 0.7152 * channel(c.getGreen()) + 0.0722 * channel(c.getBlue());
}
/** WCAG contrast of `ink` against the colour most painted in `area` of `shot` (its background). */
double contrastIn(const juce::Image& shot, juce::Rectangle<int> area, juce::Colour ink) {
    std::map<juce::uint32, int> counts;
    for (int y = area.getY(); y < area.getBottom(); ++y)
        for (int x = area.getX(); x < area.getRight(); ++x) ++counts[shot.getPixelAt(x, y).getARGB()];
    const auto ground = juce::Colour(std::max_element(counts.begin(), counts.end(),
        [](const auto& a, const auto& b) { return a.second < b.second; })->first);
    const double a = luminance(ink), b = luminance(ground);
    return (std::max(a, b) + 0.05) / (std::min(a, b) + 0.05);
}
} // namespace

TEST_CASE("H2 words in: the Words window's text reads at 4.5:1 or better in all five skins", "[hearing][h2]") {
    juce::ScopedJuceInitialiser_GUI gui;
    RecordingWordsWindowSetup setup;
    setup.regionId = "r1"; setup.title = "\"Vocal\", region r1"; setup.takeId = "take_1"; setup.words = "hold on";
    setup.source = "Typed or corrected by the person in Tocco's Words window, 2026-11-08.";
    setup.startReading = [](std::function<void(const Job&)>, std::string& error) { error = "No speech reader is installed."; return std::string(); };
    setup.putIn = [](const std::string&, const std::string&) { return std::string(); };
    for (int f = 0; f < 5; ++f) {
        MetalLookAndFeel laf;
        laf.setFinish(static_cast<FinishId>(f));
        auto panel = makeRecordingWordsPanel(setup);
        panel->setLookAndFeel(&laf);
        panel->setSize(620, 420);
        buttonCalled(*panel, "Read the Words")->onClick();                    // puts a message in the status line
        const auto& finish = finishFor(static_cast<FinishId>(f));
        INFO(finish.name);
        const auto shot = panel->createComponentSnapshot(panel->getLocalBounds());
        for (auto* child : panel->getChildren())
            if (auto* label = dynamic_cast<juce::Label*>(child)) {
                CHECK(label->findColour(juce::Label::textColourId) == finish.ink);
                CHECK(contrastIn(shot, label->getBounds(), finish.ink) >= 4.5);
            }
        CHECK(contrastIn(shot, editorOf(*panel)->getBounds().reduced(4), finish.ink) >= 4.5);
        const auto png = juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp/h2_words_window_" + juce::String(finish.name) + ".png");
        png.deleteFile();
        juce::FileOutputStream out(png);
        if (out.openedOk()) juce::PNGImageFormat().writeImageToStream(shot, out);
        panel->setLookAndFeel(nullptr);
    }
}
