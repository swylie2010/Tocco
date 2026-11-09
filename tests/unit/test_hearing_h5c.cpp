/**
 * Hearing H5c -- the person's corrections become musical ideas, on their word.
 *
 * WHY: the plan's H5c: "From a What I Heard correction, an AI proposes an entry; Sowily accepts or rejects it." These
 * tests walk it the way it happens: an AI writes what it heard, the person changes it, an AI proposes the idea that
 * correction teaches, and the person accepts or rejects it in File > Musical Ideas. They pin what keeps it honest:
 * only the person's point is a correction; Tocco, not the AI, writes where the idea came from; one idea per
 * correction; and nothing is checked until the person says so. All audio is a silent file made here.
 *
 * Every case runs in the test runner's own data folder (test_runner.cpp), and removes the catalogue file it made.
 */
#include <catch2/catch_test_macros.hpp>
#include <state/HeardSheet.h>
#include <state/IdeaFromCorrection.h>
#include <state/MusicalIdeas.h>
#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <ui/MusicalIdeasWindow.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>

using namespace MusiqueBox;

namespace {
bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

struct CleanCatalogue {
    CleanCatalogue() { musicalIdeasFile().deleteFile(); }
    ~CleanCatalogue() { musicalIdeasFile().deleteFile(); }
};

/** A song "H5c Song" with one 3-second silent recording r1 on track "Vocal", made here. */
ProjectState songWithRecording() {
    const auto dir = juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp");
    dir.createDirectory();
    const auto wav = dir.getChildFile("h5c_vocal.wav");
    wav.deleteFile();
    {
        juce::WavAudioFormat format;
        std::unique_ptr<juce::AudioFormatWriter> writer(format.createWriterFor(new juce::FileOutputStream(wav), 16000, 1, 16, {}, 0));
        juce::AudioBuffer<float> silence(1, 48000);
        silence.clear();
        if (writer) writer->writeFromAudioSampleBuffer(silence, 0, silence.getNumSamples());
    }
    ProjectState song;
    song.projectFilePath = dir.getChildFile("H5c Song.tocco").getFullPathName().toStdString();
    Track vocal; vocal.id = "t1"; vocal.name = "Vocal"; vocal.type = TrackType::Audio;
    Region r; r.id = "r1"; r.type = RegionType::Audio; r.lengthBeats = 8; r.fileReference = wav.getFileName().toStdString();
    vocal.regions.push_back(r);
    song.tracks = {vocal};
    return song;
}

/** The sheet as it stands after a real exchange: heard_1 the AI's (unchanged), heard_2 the AI's changed by the person,
 *  heard_3 written by the person. */
ProjectState songWithCorrections(UndoStack& stack) {
    auto song = songWithRecording();
    REQUIRE(stack.executeCommand(std::make_unique<EditHeardSheetCommand>(SheetDoor::Ai, std::vector<NewHeardPoint>{
        {"r1", 0.5, "mood", "Calm, settled."}, {"r1", 1.2, "mood", "Sad here: the line sinks."}}, std::vector<HeardChange>{}), song));
    REQUIRE(stack.executeCommand(std::make_unique<EditHeardSheetCommand>(SheetDoor::Person, std::vector<NewHeardPoint>{
        {"r1", 2.0, "turn", "The held note on 'stay' is the whole song."}},
        std::vector<HeardChange>{{"heard_2", "Not sad. Defiant: the line drops low and hard, like setting your feet."}}), song));
    return song;
}

MusicalIdea proposal() {
    return {"", "The low defiant drop", "The melody drops low and lands hard instead of sinking softly.",
            "A fall of a fourth or more onto a strong beat, sung louder, not softer.", "Defiance, standing your ground.",
            "A soft falling sigh, which reads as sadness.", ""};
}
} // namespace

TEST_CASE("H5c: only the person's point is a correction, and Tocco writes where the idea came from", "[hearing][h5c]") {
    UndoStack stack;
    const auto song = songWithCorrections(stack);
    std::string error;
    CHECK(correctionLine(song, "heard_1", error).empty());                          // the AI's own point, unchanged
    CHECK(has(error, "is an AI's, not yet changed by the person, so it is not a correction"));
    CHECK(correctionLine(song, "heard_9", error).empty());
    CHECK(has(error, "There is no point heard_9"));

    const auto changed = correctionLine(song, "heard_2", error);
    INFO(changed);
    CHECK(error.empty());
    CHECK(has(changed, "On the What I Heard sheet of \"H5c Song\", heard_2 at 0:01.2 in \"Vocal\", the person changed it to: "
                       "\"Not sad. Defiant: the line drops low and hard, like setting your feet.\" (the AI had written: "
                       "\"Sad here: the line sinks.\"). Proposed by an AI, "));
    CHECK(has(correctionLine(song, "heard_3", error), "the person wrote: \"The held note on 'stay' is the whole song.\""));

    const auto sheet = heardSheetText(song);
    INFO(sheet);
    CHECK(has(sheet, "2 of these are the person's (corrections)."));
    CHECK(has(sheet, "propose_idea_from_correction"));
}

TEST_CASE("H5c: a proposal is saved as an AI's, unchecked and waiting, once per correction", "[hearing][h5c]") {
    CleanCatalogue clean;
    UndoStack stack;
    const auto song = songWithCorrections(stack);
    auto idea = proposal();
    idea.status = "checked"; idea.addedBy = "the person";                           // an AI cannot claim either
    idea.fromCorrection = "made up by the AI";                                      // ...or write its own provenance
    REQUIRE(proposeIdeaFromCorrection(song, "heard_2", idea).empty());
    CHECK(idea.id == "mine_1");

    std::string error;
    const auto all = loadMusicalIdeas(error);
    REQUIRE(error.empty());
    const auto saved = std::find_if(all.begin(), all.end(), [](const MusicalIdea& i) { return i.id == "mine_1"; });
    REQUIRE(saved != all.end());
    CHECK(saved->status == "unchecked");
    CHECK(saved->addedBy == "an AI");
    CHECK(has(saved->fromCorrection, "heard_2 at 0:01.2 in \"Vocal\", the person changed it to: \"Not sad. Defiant"));
    CHECK_FALSE(has(saved->fromCorrection, "made up"));
    const auto text = musicalIdeaText(*saved);
    CHECK(has(text, "proposed from the person's correction, waiting for their word"));
    CHECK(has(text, "From the person's correction: On the What I Heard sheet"));
    CHECK(has(musicalIdeasLookupText(findMusicalIdeas(all, "defiant", 5), "defiant", all.size()), "mine_1"));

    auto again = proposal(); again.name = "Another name for the same thing";
    CHECK(has(proposeIdeaFromCorrection(song, "heard_2", again), "An idea was already proposed from this correction: mine_1"));
    auto aiPoint = proposal();
    CHECK(has(proposeIdeaFromCorrection(song, "heard_1", aiPoint), "not a correction"));
    auto incomplete = proposal(); incomplete.notes.clear();
    CHECK_FALSE(proposeIdeaFromCorrection(song, "heard_3", incomplete).empty());    // the catalogue's own rules still hold
    CHECK(loadMusicalIdeas(error).size() == 31);                                    // only the one proposal went in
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
/** The idea's name field: the first editor that is not the search box. */
std::string shownName(juce::Component& panel) {
    for (auto* e : childrenOf<juce::TextEditor>(panel))
        if (!e->getTextToShowWhenEmpty().startsWith("Look up")) return e->getText().toStdString();
    return {};
}
const MusicalIdea* called(const std::vector<MusicalIdea>& all, const std::string& id) {
    for (const auto& i : all) if (i.id == id) return &i;
    return nullptr;
}
} // namespace

TEST_CASE("H5c: the person sees proposals first, accepts one and rejects another, and an AI reads their word", "[hearing][h5c][gui]") {
    CleanCatalogue clean;
    juce::ScopedJuceInitialiser_GUI gui;
    UndoStack stack;
    const auto song = songWithCorrections(stack);
    auto defiant = proposal();
    REQUIRE(proposeIdeaFromCorrection(song, "heard_2", defiant).empty());          // mine_1
    MusicalIdea held{"", "The held note is the song", "One long note carries what the song is about.",
                     "A note held two bars or more on the key word.", "Everything resting on one word."};
    REQUIRE(proposeIdeaFromCorrection(song, "heard_3", held).empty());              // mine_2

    {   // accept the first
        auto panel = makeMusicalIdeasPanel();
        panel->setSize(1000, 700);
        auto* list = childrenOf<juce::ListBox>(*panel).at(0);
        CHECK(list->getListBoxModel()->getNumRows() == 32);
        CHECK(shownName(*panel) == "The low defiant drop");                         // waiting proposals come first
        CHECK(has(labels(*panel), "2 ideas an AI proposed from your corrections wait for your word, at the top of the list."));
        childrenOf<juce::ComboBox>(*panel).at(0)->setSelectedId(2);                 // Checked: I agree
        button(*panel, "Save")->onClick();
        CHECK(has(labels(*panel), "Saved."));
    }
    std::string error;
    auto all = loadMusicalIdeas(error);
    REQUIRE(called(all, "mine_1"));
    CHECK(called(all, "mine_1")->status == "checked");
    CHECK(has(called(all, "mine_1")->fromCorrection, "heard_2"));                   // where it came from is kept
    CHECK(has(musicalIdeaText(*called(all, "mine_1")), "checked by the person"));

    {   // reject the second: now the only one waiting, so it is first
        auto panel = makeMusicalIdeasPanel();
        panel->setSize(1000, 700);
        CHECK(shownName(*panel) == "The held note is the song");
        CHECK(has(labels(*panel), "1 idea an AI proposed from your corrections waits for your word"));
        childrenOf<juce::ComboBox>(*panel).at(0)->setSelectedId(3);                 // Wrong: leave it out
        button(*panel, "Save")->onClick();
    }
    all = loadMusicalIdeas(error);
    CHECK(called(all, "mine_2")->status == "wrong");
    const auto offered = findMusicalIdeas(all, "held note key word", 40);           // what an AI's lookup offers
    CHECK_FALSE(called(offered, "mine_2"));                                          // rejected: never offered
    {   // nothing waits now; the window says nothing about proposals
        auto panel = makeMusicalIdeasPanel();
        CHECK_FALSE(has(labels(*panel), "wait for your word"));
        CHECK_FALSE(has(labels(*panel), "waits for your word"));
    }
}
