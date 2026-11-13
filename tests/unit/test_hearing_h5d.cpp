/**
 * Hearing H5d -- measured checks of a part against the vocal and the What I Heard sheet.
 *
 * WHY: the first real song's backing was "not at all related to the vocals": the same steady part under a voice that
 * pushed, rested and turned. These tests build that part and one written for the voice, against the same sung line,
 * and check that every question fails for the first and holds for the second -- so an AI can fail a check, see why,
 * and fix it. Then a real file goes through the job, and the window is worked in code and measured in five skins.
 * All audio is synthetic; none of Sowily's audio is used.
 */
#include <catch2/catch_test_macros.hpp>
#include <engine/JobQueue.h>
#include <state/FitChecks.h>
#include <state/PitchTakeJobs.h>
#include <state/StateModels.h>
#include <ui/FitCheckWindow.h>
#include <ui/Finish.h>
#include <ui/MetalLookAndFeel.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <chrono>
#include <cmath>
#include <map>
#include <thread>

using namespace MusiqueBox;

namespace {
bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

/** The sung line, on beats (4 a bar): a phrase at its usual level (beats 0-4), a rest (4-8), then a phrase that
 *  pushes +6 dB (8-12); the sheet calls beat 8 a turn. */
FitInput sungLine() {
    FitInput in;
    in.sung = {{0, 4, 60}, {8, 12, 64}};
    in.phrases = {{0, 4, 0}, {8, 12, 6}};
    in.turns = {{"heard_2", "It opens up", 8, 4.0}};
    in.partName = "\"Keys\" (region m1)"; in.vocalName = "\"Vocal\" (region r1)";
    return in;
}

void play(FitInput& in, double from, double to, double every, int pitch, float velocity) {
    for (double b = from; b < to - 1e-9; b += every) in.part.push_back({b, b + every, pitch, velocity});
}

/** The first song's kind of part: two notes a beat everywhere, the same weight, a half step off the first phrase. */
FitInput steadyPart() {
    auto in = sungLine();
    play(in, 0, 16, 0.5, 61, 0.7f);
    return in;
}

/** A part written for the voice: sparse under the first phrase, filling the rest, harder where the voice pushes. */
FitInput writtenForTheVoice() {
    auto in = sungLine();
    play(in, 0, 4, 2.0, 48, 0.6f);      // under the first phrase: two notes, low and quiet (an octave under C4)
    play(in, 4, 8, 0.5, 55, 0.6f);      // the rest: it answers, two a beat
    play(in, 8, 16, 0.5, 52, 0.9f);     // from the turn: harder, under the pushed phrase (an octave under E4)
    return in;
}
} // namespace

TEST_CASE("H5d: a steady part like the first song's fails every check, and says why", "[hearing][h5d]") {
    const auto checks = fitChecks(steadyPart());
    REQUIRE(checks.size() == 5);   // R39 added a fifth: does a drum part walk the way the song does
    for (size_t i = 0; i < 4; ++i) { INFO(checks[i].question << ": " << checks[i].measured); CHECK(checks[i].verdict == FitVerdict::DoesNotHold); }
    CHECK(checks[4].verdict == FitVerdict::NotMeasured);   // a keys part is not drums, so its walk is not read
    const auto text = fitCheckText(steadyPart());
    INFO(text);
    CHECK(has(text, "How the part \"Keys\" (region m1) fits the vocal \"Vocal\" (region r1), from bar 1 beat 1 to bar 4 beat 1 where both play."));
    CHECK(has(text, "Measured, never graded"));
    CHECK(has(text, "1. Room where the voice is busy (does the part play less while the voice sings than in its rests?): "
                    "DOES NOT HOLD. The part starts 2 notes a beat while the voice sings (8 beats) and 2 a beat in its rests (4 beats)."));
    CHECK(has(text, "2. Busier where the voice pushes"));
    CHECK(has(text, "The phrase at bar 3 beat 1 (+6 dB): 2 notes a beat around C#4 at velocity 0.7, against 2 notes a beat around "
                    "C#4 at velocity 0.7 elsewhere: not busier."));
    CHECK(has(text, "heard_2 (bar 3 beat 1, \"It opens up\"): the bar before, 2 notes a beat around C#4 at velocity 0.7; the bar "
                    "after, 2 notes a beat around C#4 at velocity 0.7: nothing changes."));
    CHECK(has(text, "4. No clash with the sung note"));
    CHECK(has(text, "bar 1 beat 1, C#4 against the sung C4"));
    CHECK(has(text, "0% of its time is on notes the voice sings (C, E); off them: C# (12 beats)."));
}

TEST_CASE("H5d: a part written for the voice holds every check", "[hearing][h5d]") {
    const auto checks = fitChecks(writtenForTheVoice());
    REQUIRE(checks.size() == 5);
    for (size_t i = 0; i < 4; ++i) { INFO(checks[i].question << ": " << checks[i].measured); CHECK(checks[i].verdict == FitVerdict::Holds); }
    const auto text = fitCheckText(writtenForTheVoice());
    INFO(text);
    CHECK(has(text, "while the voice sings (8 beats) and 2 a beat in its rests"));
    CHECK(has(text, ": busier."));
    CHECK(has(text, ": it changes."));
    CHECK(has(text, "No part note sounds a half step from the sung note."));
}

TEST_CASE("H5d: what cannot be measured is said, never guessed", "[hearing][h5d]") {
    auto in = writtenForTheVoice();
    in.phrases = {{0, 4, 0}, {8, 12, 1}};                        // nothing pushes
    in.turns.clear();                                             // the sheet names no turn
    const auto checks = fitChecks(in);
    CHECK(checks[1].verdict == FitVerdict::NotMeasured);
    CHECK(has(checks[1].measured, "No phrase pushes (+3 dB or more) where both play."));
    CHECK(checks[2].verdict == FitVerdict::NotMeasured);
    CHECK(has(checks[2].measured, "The sheet names no turn on this recording with a bar of the part on each side."));
    auto noRest = writtenForTheVoice();
    noRest.phrases = {{0, 12, 0}};
    CHECK(fitChecks(noRest)[0].verdict == FitVerdict::NotMeasured);
    auto apart = sungLine();
    play(apart, 20, 24, 1, 48, 0.6f);                             // the part starts after the voice has stopped
    CHECK(has(fitCheckText(apart), "The part and the voice never play at the same time."));
    for (const auto& c : fitChecks(apart)) CHECK(c.verdict == FitVerdict::NotMeasured);
    auto late = writtenForTheVoice();
    late.turns = {{"heard_9", "Right at the end", 11.5, 5.75}};   // no full bar of the part after it
    CHECK(fitChecks(late)[2].verdict == FitVerdict::NotMeasured);
}

namespace {
/** Sine "phrases" (from s, to s, amplitude) at 220 Hz (A3), written as a wav: synthetic, never real audio. */
juce::File writePhrases(const juce::File& file, const std::vector<std::array<double, 3>>& phrases, double seconds) {
    const double rate = 16000;
    juce::AudioBuffer<float> audio(1, static_cast<int>(seconds * rate));
    audio.clear();
    for (const auto& [from, to, gain] : phrases)
        for (int i = static_cast<int>(from * rate); i < static_cast<int>(to * rate); ++i)
            audio.setSample(0, i, static_cast<float>(gain * std::sin(2 * juce::MathConstants<double>::pi * 220 * i / rate)));
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> w(wav.createWriterFor(new juce::FileOutputStream(file), rate, 1, 16, {}, 0));
    if (w) w->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples());
    return file;
}

std::string runJob(const ProjectState& song, const std::string& vocal, const std::string& part) {
    std::string error;
    const auto id = enqueueFitCheck(song, vocal, part, nullptr, error);
    INFO(error);
    REQUIRE_FALSE(id.empty());
    Job job;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
    while (std::chrono::steady_clock::now() < deadline) {
        if (JobQueue::getSharedJobQueue().getJob(id, job) && job.status != JobStatus::Queued && job.status != JobStatus::Running) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    INFO(job.error);
    REQUIRE(job.status == JobStatus::Done);
    return job.resultRef;
}
} // namespace

TEST_CASE("H5d: check_part_fit's job reads a real vocal, places it on the song's beats, and checks the part", "[hearing][h5d]") {
    juce::ScopedJuceInitialiser_GUI gui;
    const auto dir = juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp").getNonexistentChildFile("tocco_h5d", "");
    REQUIRE(dir.createDirectory());
    // At 120 BPM: two quiet phrases (beats 1-3 and 5-7), then a loud one (beats 8-14) that pushes against them.
    writePhrases(dir.getChildFile("vocal.wav"), {{0.5, 1.5, 0.1}, {2.5, 3.5, 0.1}, {4.0, 7.0, 0.4}}, 8);
    ProjectState song;
    song.projectFilePath = dir.getChildFile("song.tocco").getFullPathName().toStdString();
    song.bpm = 120;
    Track vocal; vocal.id = "t1"; vocal.name = "Vocal"; vocal.type = TrackType::Audio;
    Region r; r.id = "r1"; r.type = RegionType::Audio; r.lengthBeats = 16; r.fileReference = "vocal.wav";
    Take take; take.takeId = "take_1"; take.fileReference = "vocal.wav"; take.source = TakeSource::Recorded;
    r.takes.push_back(take); r.activeTakeId = "take_1";
    vocal.regions.push_back(r);
    Track keys; keys.id = "t2"; keys.name = "Keys"; keys.type = TrackType::Midi;
    Region m; m.id = "m1"; m.type = RegionType::Midi; m.lengthBeats = 16;
    auto note = [&m](double at, float velocity) { MidiNote n; n.id = "n" + std::to_string(m.midiNotes.size()); n.pitch = 45;
                                                  n.startBeat = at; n.lengthBeats = 0.5; n.velocity = velocity; m.midiNotes.push_back(n); };
    note(1.5, 0.6f); note(5.5, 0.6f);                                             // one note under each quiet phrase
    for (double b : {3.0, 3.5, 4.0, 4.5, 7.0, 7.5}) note(b, 0.6f);                // answering in the rests
    for (double b = 8; b < 14; b += 1) note(b, 0.9f);                              // harder from the turn
    keys.regions.push_back(m);
    song.tracks = {vocal, keys};
    HeardPoint turn; turn.id = "heard_1"; turn.regionId = "r1"; turn.atSeconds = 4.0; turn.kind = "turn";
    turn.text = "It opens up"; turn.writtenBy = "person";
    song.heardSheet.push_back(turn);

    const auto text = runJob(song, "r1", "m1");
    INFO(text);
    for (const auto* line : {"1. Room where the voice is busy", "2. Busier where the voice pushes", "3. A change at each turn",
                             "4. No clash with the sung note"}) {
        const auto at = text.find(line);
        REQUIRE(at != std::string::npos);
        CHECK(text.compare(text.find("?): ", at) + 4, 6, "holds.") == 0);
    }
    CHECK(has(text, "heard_1 (bar 3 beat 1, \"It opens up\")"));                   // 4.0 s at 120 BPM is beat 8
    CHECK(has(text, "Source: take take_1, sha256 "));

    std::string refusal;
    CHECK(enqueueFitCheck(song, "r1", "r1", nullptr, refusal).empty());
    CHECK(has(refusal, "is not a part with notes"));
    CHECK(enqueueFitCheck(song, "m1", "m1", nullptr, refusal).empty());
    CHECK(has(refusal, "Select an audio region"));
    song.tracks[0].regions[0].loopEnabled = true;
    CHECK(enqueueFitCheck(song, "r1", "m1", nullptr, refusal).empty());
    CHECK(has(refusal, "The fit was not checked."));
    song.tracks[0].regions[0].loopEnabled = false;
    song.tracks[1].regions[0].midiNotes.clear();
    CHECK(enqueueFitCheck(song, "r1", "m1", nullptr, refusal).empty());
    CHECK(has(refusal, "has no notes to check"));
    dir.deleteRecursively();
}

namespace {
template <typename T> std::vector<T*> childrenOf(juce::Component& c) {
    std::vector<T*> out;
    for (auto* child : c.getChildren()) if (auto* t = dynamic_cast<T*>(child)) out.push_back(t);
    return out;
}
juce::TextButton* button(juce::Component& panel, const juce::String& text) {
    for (auto* b : childrenOf<juce::TextButton>(panel)) if (b->getButtonText() == text) return b;
    return nullptr;
}
std::string labels(juce::Component& panel) {
    std::string all;
    for (auto* l : childrenOf<juce::Label>(panel)) all += l->getText().toStdString() + "\n";
    return all;
}
double luminance(juce::Colour c) {
    const auto ch = [](juce::uint8 v) { const double s = v / 255.0; return s <= 0.03928 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4); };
    return 0.2126 * ch(c.getRed()) + 0.7152 * ch(c.getGreen()) + 0.0722 * ch(c.getBlue());
}
double contrastIn(const juce::Image& shot, juce::Rectangle<int> area, juce::Colour ink) {
    std::map<juce::uint32, int> counts;
    for (int y = area.getY(); y < area.getBottom(); ++y)
        for (int x = area.getX(); x < area.getRight(); ++x) ++counts[shot.getPixelAt(x, y).getARGB()];
    const auto ground = juce::Colour(std::max_element(counts.begin(), counts.end(),
        [](const auto& a, const auto& b) { return a.second < b.second; })->first);
    const double a = luminance(ink), b = luminance(ground);
    return (std::max(a, b) + 0.05) / (std::min(a, b) + 0.05);
}

FitCheckWindowSetup windowSetup(std::string& checkedAgainst, std::function<void(const Job&)>& finish) {
    FitCheckWindowSetup setup;
    setup.title = "\"Keys\", region m1";
    setup.recordings = {{"r1", "\"Vocal\", region r1"}, {"r2", "\"Choir\", region r2"}};
    setup.startCheck = [&checkedAgainst, &finish](const std::string& vocal, std::function<void(const Job&)> done, std::string&) {
        checkedAgainst = vocal; finish = std::move(done); return std::string("job_test"); };
    return setup;
}
} // namespace

TEST_CASE("H5d: the Check Fit window checks against the chosen recording and shows the same words", "[hearing][h5d][gui]") {
    juce::ScopedJuceInitialiser_GUI gui;
    std::string against; std::function<void(const Job&)> finish;
    auto panel = makeFitCheckPanel(windowSetup(against, finish));
    CHECK(has(labels(*panel), "it changes nothing in the song"));
    auto* choose = childrenOf<juce::ComboBox>(*panel).at(0);
    CHECK(choose->getNumItems() == 2);
    choose->setSelectedId(2);                                                    // the person picks "Choir"
    auto* check = button(*panel, "Check");
    REQUIRE(check);
    check->onClick();
    CHECK(against == "r2");
    CHECK(check->getButtonText() == "Stop");
    CHECK(has(labels(*panel), "checking the part"));
    Job done; done.status = JobStatus::Done; done.resultRef = fitCheckText(steadyPart());
    REQUIRE(finish);
    finish(done);
    auto* reading = childrenOf<juce::TextEditor>(*panel).at(0);
    CHECK(reading->isReadOnly());
    CHECK(reading->getText().toStdString() == fitCheckText(steadyPart()));
    CHECK(check->getButtonText() == "Check");
    CHECK(has(labels(*panel), "not a mistake"));

    panel->setSize(760, 520);   // a picture for a person to look at (tests/temp, never committed)
    const auto shot = juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp/h5d_fit_check_window.png");
    shot.deleteFile();
    juce::FileOutputStream out(shot);
    REQUIRE(out.openedOk());
    REQUIRE(juce::PNGImageFormat().writeImageToStream(panel->createComponentSnapshot(panel->getLocalBounds()), out));
}

TEST_CASE("H5d: with no recording in the song the window says so, and a refusal is shown", "[hearing][h5d][gui]") {
    juce::ScopedJuceInitialiser_GUI gui;
    FitCheckWindowSetup none; none.title = "\"Keys\", region m1";
    none.startCheck = [](const std::string&, std::function<void(const Job&)>, std::string& e) { e = "unused"; return std::string(); };
    auto empty = makeFitCheckPanel(none);
    CHECK(has(labels(*empty), "This song has no recording to check the part against."));
    button(*empty, "Check")->onClick();
    CHECK(has(labels(*empty), "Choose a recording to check against."));

    FitCheckWindowSetup refused = none;
    refused.recordings = {{"r1", "\"Vocal\", region r1"}};
    refused.startCheck = [](const std::string&, std::function<void(const Job&)>, std::string& e) {
        e = "The fit was not checked. This take is looped."; return std::string(); };
    auto panel = makeFitCheckPanel(refused);
    button(*panel, "Check")->onClick();
    CHECK(has(labels(*panel), "The fit was not checked. This take is looped."));
    CHECK(button(*panel, "Check"));
}

TEST_CASE("H5d: the Check Fit window reads at 4.5:1 or better in all five skins", "[hearing][h5d][gui]") {
    juce::ScopedJuceInitialiser_GUI gui;
    std::string against; std::function<void(const Job&)> finish;
    for (int f = 0; f < 5; ++f) {
        MetalLookAndFeel laf;
        laf.setFinish(static_cast<FinishId>(f));
        auto panel = makeFitCheckPanel(windowSetup(against, finish));
        panel->setLookAndFeel(&laf);
        panel->setSize(760, 520);
        button(*panel, "Check")->onClick();
        Job done; done.status = JobStatus::Done; done.resultRef = fitCheckText(writtenForTheVoice());
        finish(done);
        const auto& skin = finishFor(static_cast<FinishId>(f));
        INFO(skin.name);
        const auto shot = panel->createComponentSnapshot(panel->getLocalBounds());
        for (auto* label : childrenOf<juce::Label>(*panel)) {
            CHECK(label->findColour(juce::Label::textColourId) == skin.ink);
            CHECK(label->getFont().getHeight() >= 16.0f);
            CHECK(contrastIn(shot, label->getBounds(), skin.ink) >= 4.5);
        }
        CHECK(contrastIn(shot, childrenOf<juce::TextEditor>(*panel).at(0)->getBounds().reduced(4), skin.ink) >= 4.5);
        panel->setLookAndFeel(nullptr);
    }
}
