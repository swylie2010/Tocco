/**
 * Hearing H5b -- Tocco names the musical ideas it can see in a vocal's notes, each at its moment.
 *
 * WHY (Sowily, 2026-11-08): an AI "can't understand the context of an existing idea". The catalogue (H5a) holds
 * the ideas; this finds where one is already sung in THIS vocal, so an AI can tie its choices to a moment. These
 * tests plant each shape at a known time and check it is found there and nowhere else -- the plan's proof is "a
 * synthetic line with a planted sigh and an octave leap reports both, and nothing else". All notes and audio are
 * made here; none of Sowily's audio is used. The window's controls are worked in code and measured in five skins.
 */
#include <catch2/catch_test_macros.hpp>
#include <engine/JobQueue.h>
#include <state/IdeaSpotting.h>
#include <state/MusicalIdeas.h>
#include <state/PitchTakeJobs.h>
#include <state/StateModels.h>
#include <ui/Finish.h>
#include <ui/IdeasHeardWindow.h>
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

/** A sung note: MIDI pitch, start and length in seconds. */
struct Sung { int midi; double from, length; };

std::vector<PitchNoteEvent> line(const std::vector<Sung>& sung) {
    std::vector<PitchNoteEvent> out;
    for (const auto& s : sung) {
        PitchNoteEvent n; n.startSec = s.from; n.durationSec = s.length; n.targetPitch = s.midi;
        out.push_back(n);
    }
    return out;
}

/** The plan's proof line. Phrase 1 climbs C4 D4 E4, leaps an octave to E5 (held 0.8 s), then falls a third to C5.
 *  Phrase 2 (after a breath) goes G4 A4, down to F4, and ends falling a half step to E4: the sigh. */
const std::vector<Sung> kPlanted{
    {60, 0.5, 0.4}, {62, 0.9, 0.4}, {64, 1.3, 0.4}, {76, 1.7, 0.8}, {72, 2.5, 0.5},
    {67, 4.0, 0.4}, {69, 4.4, 0.4}, {65, 4.8, 0.4}, {64, 5.2, 0.8}};

/** A clock for a take that starts at the song's beat 0, at a steady 120 BPM, 4 beats a bar. */
DeliveryClock steady120() {
    DeliveryClock c;
    c.beatAt = [](double s) { return s * 2; };
    c.secondAt = [](double b) { return b / 2; };
    return c;
}

/** Starts and ends a case with no catalogue file of its own (the runner's own data folder, test_runner.cpp). */
struct CleanCatalogue {
    CleanCatalogue() { musicalIdeasFile().deleteFile(); }
    ~CleanCatalogue() { musicalIdeasFile().deleteFile(); }
};
} // namespace

TEST_CASE("H5b: a line with a planted sigh and an octave leap reports both, and nothing else", "[hearing][h5b]") {
    const auto spotted = spotIdeas(line(kPlanted));
    REQUIRE(spotted.size() == 2);
    CHECK(spotted[0].ideaId == "leap_on_key_word");
    CHECK(std::abs(spotted[0].sec - 1.7) < 1e-9);
    CHECK(spotted[0].what == "leaps up an octave, E4 to E5, and holds it 0.8 s");
    CHECK(spotted[1].ideaId == "sigh");
    CHECK(std::abs(spotted[1].sec - 4.8) < 1e-9);
    CHECK(spotted[1].what == "falls a half step, F4 to E4, to end the phrase");
}

TEST_CASE("H5b: a falling lament line is named once, and its last step is not also called a sigh", "[hearing][h5b]") {
    const auto spotted = spotIdeas(line({{67, 0, 0.4}, {65, 0.4, 0.4}, {64, 0.8, 0.4}, {62, 1.2, 0.4}, {60, 1.6, 0.8}}));
    REQUIRE(spotted.size() == 1);
    CHECK(spotted[0].ideaId == "lament_bass");
    CHECK(spotted[0].what == "steps down 5 notes, G4 to C4 (a fifth in all), in the voice rather than the bass");
    // Three falling steps that fall only a minor third in all are not the lament's line; the end is still a sigh.
    const auto small = spotIdeas(line({{64, 0, 0.4}, {63, 0.4, 0.4}, {62, 0.8, 0.4}, {61, 1.2, 0.8}}));
    REQUIRE(small.size() == 1);
    CHECK(small[0].ideaId == "sigh");
}

TEST_CASE("H5b: a five-note figure sung three times close together is named once; twice, spread out, or four notes is not", "[hearing][h5b]") {
    auto figure = [](int times, double apart, size_t notes) {
        const std::vector<int> shape{60, 64, 67, 64, 65};
        std::vector<Sung> out;
        for (int k = 0; k < times; ++k)
            for (size_t i = 0; i < notes; ++i) out.push_back({shape[i], k * apart + static_cast<double>(i) * 0.4, 0.4});
        return out;
    };
    const auto spotted = spotIdeas(line(figure(3, 2.0, 5)));
    REQUIRE(spotted.size() == 1);
    CHECK(spotted[0].ideaId == "the_riff");
    CHECK(spotted[0].what == "a 5-note figure sung 3 times, at 0:00.0, 0:02.0, 0:04.0");
    CHECK(spotIdeas(line(figure(2, 2.0, 5))).empty());
    // First real run (2026-11-08): figures "found" at 0:30, 2:13 and 3:23 were chance, not a hook.
    CHECK(spotIdeas(line(figure(3, 30.0, 5))).empty());
    CHECK(spotIdeas(line(figure(3, 1.6, 4))).empty());                      // four notes recur by chance in a song
    std::vector<Sung> same;                                                 // the same note again is not a figure
    for (int i = 0; i < 15; ++i) same.push_back({60, i * 0.4, 0.3});
    CHECK(spotIdeas(line(same)).empty());
}

TEST_CASE("H5b: notes far below the voice, and leaps no singer sings in one phrase, are misreads", "[hearing][h5b]") {
    // First real run: a breath read two octaves down made "leaps" of 27 half steps. Eleven notes around E4-G4,
    // then a stray A#2 and a held E4 after it: without the stray rule that would read as a leap up of 18 half steps.
    std::vector<Sung> sung;
    for (int i = 0; i < 11; ++i) sung.push_back({std::vector<int>{64, 65, 67}[static_cast<size_t>(i % 3)], i * 0.4, 0.4});
    sung.push_back({46, 4.4, 0.2});
    sung.push_back({64, 4.6, 0.8});
    for (const auto& s : spotIdeas(line(sung))) { INFO(s.what); CHECK(s.ideaId != "leap_on_key_word"); }
    // Too few notes to say where the voice sits, but a jump of an octave and a sixth inside a phrase is still refused.
    CHECK(spotIdeas(line({{48, 0, 0.4}, {69, 0.4, 0.6}, {65, 1.0, 0.4}})).empty());
}

TEST_CASE("H5b: notes too quiet to be singing are set aside, and the reading says how many", "[hearing][h5b]") {
    std::vector<PitchFrame> frames; std::vector<float> levels;
    for (int k = 0; k < 300; ++k) {   // 3 s on a 10 ms grid: sung at -20 dB for 2 s, then bleed at -50 dB
        PitchFrame f; f.timeSec = k * 0.01; frames.push_back(f);
        levels.push_back(k < 200 ? -20.0f : -50.0f);
    }
    const auto notes = line({{60, 0, 0.5}, {62, 0.5, 0.5}, {64, 1.0, 0.5}, {62, 2.2, 0.5}});
    size_t setAside = 0;
    const auto kept = audibleNotes(notes, frames, levels, setAside);
    CHECK(kept.size() == 3);
    CHECK(setAside == 1);
    CHECK(audibleNotes(notes, frames, {}, setAside).size() == 4);           // no levels: every note kept
    CHECK(setAside == 0);
    CHECK(has(spottedIdeasText({}, starterMusicalIdeas(), DeliveryClock{}, 4, 1),
              "(4 notes read; 1 set aside as too quiet to be singing: breath, or sound bleeding into the recording)"));
}

TEST_CASE("H5b: the reader's split notes and blips do not hide a shape or invent one", "[hearing][h5b]") {
    // The last note split in two by the reader, and a 50 ms blip between the sigh's notes: still one sigh.
    const auto split = spotIdeas(line({{65, 0, 0.4}, {50, 0.4, 0.05}, {64, 0.45, 0.3}, {64, 0.77, 0.3}}));
    REQUIRE(split.size() == 1);
    CHECK(split[0].ideaId == "sigh");
    // A leap onto a passing note (0.2 s) is not the leap on the key word.
    CHECK(spotIdeas(line({{60, 0, 0.4}, {72, 0.4, 0.2}, {67, 0.6, 0.4}})).empty());
    // A scoop into the high note (the reader heard the slide as a short B4 of its own): still the octave leap,
    // E4 to E5, named once. These are the notes the reader gave for the proof line's leap (run 2026-11-08).
    const auto scoop = spotIdeas(line({{64, 1.221, 0.36}, {71, 1.581, 0.209}, {76, 1.79, 0.581}, {76, 2.372, 0.093}, {72, 2.476, 0.5}}));
    REQUIRE(scoop.size() == 1);
    CHECK(scoop[0].what == "leaps up an octave, E4 to E5, and holds it 0.7 s");
    // A long note between is a note of the tune, not a scoop: E4, A4 (held), E5 leaps only from A4, a fifth.
    const auto stepped = spotIdeas(line({{64, 0, 0.4}, {69, 0.4, 0.4}, {76, 0.8, 0.6}, {72, 1.4, 0.5}}));
    REQUIRE(stepped.size() == 1);
    CHECK(stepped[0].what == "leaps up a fifth, A4 to E5, and holds it 0.6 s");
    // A breath between two notes: a falling step across it is not a sigh (the phrase ended before it).
    CHECK(spotIdeas(line({{65, 0, 0.4}, {64, 1.0, 0.4}})).empty());
    CHECK(spotIdeas({}).empty());
}

TEST_CASE("H5b: the reading names each idea as the catalogue has it, with bar and beat, and leaves out ideas marked wrong", "[hearing][h5b]") {
    auto catalogue = starterMusicalIdeas();
    const auto spotted = spotIdeas(line(kPlanted));
    const auto text = spottedIdeasText(spotted, catalogue, steady120(), 9);
    INFO(text);
    CHECK(has(text, "(9 notes read)"));
    CHECK(has(text, "not meanings"));
    CHECK(has(text, "0:01.7 (bar 1 beat 4): The leap on the key word [leap_on_key_word]: leaps up an octave, E4 to E5"));
    CHECK(has(text, "0:04.8 (bar 3 beat 2): The sigh (pianto) [sigh]: falls a half step, F4 to E4, to end the phrase."));
    CHECK(has(text, "Tocco listens for 4 shapes only:"));

    for (auto& i : catalogue) if (i.id == "leap_on_key_word") i.status = "wrong";
    DeliveryClock looped; looped.whyUnknown = "This take is looped.";
    const auto without = spottedIdeasText(spotted, catalogue, looped, 9);
    INFO(without);
    CHECK_FALSE(has(without, "E4 to E5"));
    CHECK(has(without, "Left out: The leap on the key word, because the person marked that idea wrong."));
    CHECK(has(without, "0:04.8: The sigh (pianto)"));                        // no bar and beat when the clock is unknown
    CHECK(has(without, "Bars and beats: not given. This take is looped."));
    CHECK(has(spottedIdeasText({}, catalogue, looped, 0), "None of the shapes Tocco listens for was found."));
}

TEST_CASE("H5b: an idea Tocco listens for says so in the catalogue; the others do not", "[hearing][h5b]") {
    for (const auto& i : starterMusicalIdeas()) {
        INFO(i.id);
        const bool listened = !spottingRuleFor(i.id).empty();
        CHECK(has(musicalIdeaText(i), "Tocco listens for this in a vocal (spot_musical_ideas)") == listened);
    }
    for (const auto& r : spottingRules()) {   // every rule points at a real catalogue entry
        INFO(r.ideaId);
        CHECK(std::any_of(starterMusicalIdeas().begin(), starterMusicalIdeas().end(), [&](const auto& i) { return i.id == r.ideaId; }));
    }
}

TEST_CASE("H5b: spot_musical_ideas' job reads a real sung-like file and finds the planted sigh and leap", "[hearing][h5b]") {
    juce::ScopedJuceInitialiser_GUI gui;
    CleanCatalogue clean;
    const auto dir = juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp").getNonexistentChildFile("tocco_h5b", "");
    REQUIRE(dir.createDirectory());
    // The proof line as sine tones; each note is cut 20 ms short so the reader hears the change of note.
    const double rate = 16000;
    juce::AudioBuffer<float> audio(1, static_cast<int>(7 * rate));
    audio.clear();
    for (const auto& s : kPlanted) {
        const double hz = 440.0 * std::pow(2.0, (s.midi - 69) / 12.0);
        for (int i = static_cast<int>(s.from * rate); i < static_cast<int>((s.from + s.length - 0.02) * rate); ++i)
            audio.setSample(0, i, static_cast<float>(0.3 * std::sin(2 * juce::MathConstants<double>::pi * hz * i / rate)));
    }
    const auto file = dir.getChildFile("line.wav");
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> w(wav.createWriterFor(new juce::FileOutputStream(file), rate, 1, 16, {}, 0));
        REQUIRE(w);
        w->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples());
    }
    ProjectState song;
    song.projectFilePath = dir.getChildFile("song.tocco").getFullPathName().toStdString();
    song.bpm = 120;
    Track track; track.id = "t1"; track.name = "Vocal"; track.type = TrackType::Audio;
    Region region; region.id = "r1"; region.type = RegionType::Audio; region.lengthBeats = 14; region.startBeat = 0;
    region.fileReference = "line.wav";
    Take take; take.takeId = "take_1"; take.fileReference = "line.wav"; take.source = TakeSource::Recorded;
    region.takes.push_back(take); region.activeTakeId = "take_1";
    track.regions.push_back(region); song.tracks.push_back(track);

    std::string error;
    const auto id = enqueueIdeaSpotting(song, "r1", "", nullptr, error);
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
    const auto& text = job.resultRef;
    INFO(text);
    CHECK(has(text, "[leap_on_key_word]: leaps up an octave, E4 to E5"));
    CHECK(has(text, "[sigh]: falls a half step, F4 to E4, to end the phrase."));
    CHECK_FALSE(has(text, "[lament_bass]"));
    CHECK_FALSE(has(text, "[the_riff]"));
    CHECK(has(text, "(bar 1 beat 4)"));                                     // 1.7 s at 120 BPM from beat 0
    CHECK(has(text, "Source: take take_1, sha256 "));
    CHECK_FALSE(error.size());
    CHECK(song.tracks[0].regions[0].lyrics.empty());                        // nothing in the song changed
    std::string refusal;
    CHECK(enqueueIdeaSpotting(song, "nope", "", nullptr, refusal).empty());
    CHECK(has(refusal, "Select an audio region"));
    dir.deleteRecursively();
}

namespace {
juce::TextButton* buttonCalled(juce::Component& panel, const juce::String& text) {
    for (auto* child : panel.getChildren())
        if (auto* b = dynamic_cast<juce::TextButton*>(child); b && b->getButtonText() == text) return b;
    return nullptr;
}
juce::TextEditor* editorOf(juce::Component& panel) {
    for (auto* child : panel.getChildren()) if (auto* e = dynamic_cast<juce::TextEditor*>(child)) return e;
    return nullptr;
}
std::string labelsOf(juce::Component& panel) {
    std::string all;
    for (auto* child : panel.getChildren()) if (auto* l = dynamic_cast<juce::Label*>(child)) all += l->getText().toStdString() + "\n";
    return all;
}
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

TEST_CASE("H5b: the Musical Ideas Heard window listens, shows the reading, and opens the catalogue", "[hearing][h5b]") {
    juce::ScopedJuceInitialiser_GUI gui;
    std::function<void(const Job&)> finish;
    bool catalogueOpened = false;
    IdeasHeardWindowSetup setup;
    setup.title = "\"Vocal\", region r1";
    setup.startListening = [&finish](std::function<void(const Job&)> done, std::string&) { finish = std::move(done); return std::string("job_test"); };
    setup.openCatalogue = [&catalogueOpened] { catalogueOpened = true; };
    auto panel = makeIdeasHeardPanel(setup);
    REQUIRE(panel);
    CHECK(has(labelsOf(*panel), "It changes nothing in the song."));
    auto* listen = buttonCalled(*panel, "Listen");
    REQUIRE(listen); REQUIRE(editorOf(*panel)); REQUIRE(buttonCalled(*panel, "Close"));
    CHECK(editorOf(*panel)->isReadOnly());

    listen->onClick();
    CHECK(listen->getButtonText() == "Stop");                                // it says it is working, and how to stop
    CHECK(has(labelsOf(*panel), "Listening to the notes"));
    const auto reading = spottedIdeasText(spotIdeas(line(kPlanted)), starterMusicalIdeas(), steady120(), 9);
    Job done; done.status = JobStatus::Done; done.resultRef = reading;
    REQUIRE(finish);
    finish(done);
    CHECK(editorOf(*panel)->getText().toStdString() == reading);
    CHECK(listen->getButtonText() == "Listen");
    CHECK(has(labelsOf(*panel), "Done."));
    buttonCalled(*panel, "Musical Ideas...")->onClick();
    CHECK(catalogueOpened);

    panel->setSize(680, 460);   // a picture for a person to look at (tests/temp, never committed)
    const auto shot = juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp/h5b_ideas_heard_window.png");
    shot.deleteFile();
    juce::FileOutputStream out(shot);
    REQUIRE(out.openedOk());
    REQUIRE(juce::PNGImageFormat().writeImageToStream(panel->createComponentSnapshot(panel->getLocalBounds()), out));
}

TEST_CASE("H5b: a refusal is shown in the window and nothing is left listening", "[hearing][h5b]") {
    juce::ScopedJuceInitialiser_GUI gui;
    IdeasHeardWindowSetup setup;
    setup.title = "\"Vocal\", region r1";
    setup.startListening = [](std::function<void(const Job&)>, std::string& error) { error = "Pitch analysis source take is missing."; return std::string(); };
    auto panel = makeIdeasHeardPanel(setup);
    buttonCalled(*panel, "Listen")->onClick();
    CHECK(has(labelsOf(*panel), "Pitch analysis source take is missing."));
    CHECK(buttonCalled(*panel, "Listen"));
    buttonCalled(*panel, "Musical Ideas...")->onClick();                     // no catalogue opener: nothing happens
}

TEST_CASE("H5b: the Musical Ideas Heard window reads at 4.5:1 or better in all five skins", "[hearing][h5b]") {
    juce::ScopedJuceInitialiser_GUI gui;
    IdeasHeardWindowSetup setup;
    setup.title = "\"Vocal\", region r1";
    std::function<void(const Job&)> finish;
    setup.startListening = [&finish](std::function<void(const Job&)> done, std::string&) { finish = std::move(done); return std::string("job_test"); };
    for (int f = 0; f < 5; ++f) {
        MetalLookAndFeel laf;
        laf.setFinish(static_cast<FinishId>(f));
        auto panel = makeIdeasHeardPanel(setup);
        panel->setLookAndFeel(&laf);
        panel->setSize(680, 460);
        buttonCalled(*panel, "Listen")->onClick();
        Job done; done.status = JobStatus::Done;
        done.resultRef = spottedIdeasText(spotIdeas(line(kPlanted)), starterMusicalIdeas(), steady120(), 9);
        finish(done);
        const auto& skin = finishFor(static_cast<FinishId>(f));
        INFO(skin.name);
        const auto shot = panel->createComponentSnapshot(panel->getLocalBounds());
        for (auto* child : panel->getChildren())
            if (auto* label = dynamic_cast<juce::Label*>(child)) {
                CHECK(label->findColour(juce::Label::textColourId) == skin.ink);
                CHECK(label->getFont().getHeight() >= 16.0f);
                CHECK(contrastIn(shot, label->getBounds(), skin.ink) >= 4.5);
            }
        CHECK(contrastIn(shot, editorOf(*panel)->getBounds().reduced(4), skin.ink) >= 4.5);
        panel->setLookAndFeel(nullptr);
    }
}


// A real vocal, read locally: hidden (never part of the suite) and needs TOCCO_REAL_VOCAL set to a wav path on this
// computer. The audio is never copied, committed or made a fixture (plan rule 5); only the reading is written, to
// tocco_h5b_real_reading.txt in the system's temp folder, outside the repository. First used on Sowily's own stem, 2026-11-08.
TEST_CASE("H5b local: the musical ideas heard in a real vocal named by TOCCO_REAL_VOCAL", "[.][h5b_real]") {
    juce::ScopedJuceInitialiser_GUI gui;
    const auto path = juce::SystemStats::getEnvironmentVariable("TOCCO_REAL_VOCAL", "");
    if (path.isEmpty() || !juce::File(path).existsAsFile()) SKIP("TOCCO_REAL_VOCAL names no file");
    const juce::File file(path);
    ProjectState song;
    song.projectFilePath = file.getParentDirectory().getChildFile("reading.tocco").getFullPathName().toStdString();
    song.bpm = 120;
    Track track; track.id = "t1"; track.name = "Vocal"; track.type = TrackType::Audio;
    Region region; region.id = "r1"; region.type = RegionType::Audio; region.lengthBeats = 4000;
    region.fileReference = file.getFileName().toStdString();
    Take take; take.takeId = "take_1"; take.fileReference = region.fileReference; take.source = TakeSource::Recorded;
    region.takes.push_back(take); region.activeTakeId = "take_1";
    track.regions.push_back(region); song.tracks.push_back(track);
    std::string error;
    const auto id = enqueueIdeaSpotting(song, "r1", "", nullptr, error);
    INFO(error);
    REQUIRE_FALSE(id.empty());
    Job job;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(8);
    while (std::chrono::steady_clock::now() < deadline) {
        if (JobQueue::getSharedJobQueue().getJob(id, job) && job.status != JobStatus::Queued && job.status != JobStatus::Running) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    INFO(job.error);
    REQUIRE(job.status == JobStatus::Done);
    REQUIRE(juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_h5b_real_reading.txt").replaceWithText(job.resultRef));
}
