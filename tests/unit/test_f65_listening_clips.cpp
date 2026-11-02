// F65 -- listening clips of the drummer, for Sowily's ears.
//
// HIDDEN ([.f65-drummer-clips]); never part of the suite. Writes WAVs outside the repo.
// Run: build/Release/unit_tests.exe "[.f65-drummer-clips]"
//
// WHAT: (1) all eight styles, eight bars each at a new drummer's settings, on their own
// kits; (2) one style with ONE direction changed at a time, so each change can be heard
// against the plain version; (3) the drummer following a bass line, and the same bars
// not following; (4) a short song (intro, verse, chorus, ending) made by "Drums for
// every section". Rendered through the production commands and the offline renderer,
// NOT normalised: heard at the level Tocco plays them. A kit that does not load stops
// the run -- a clip of silence must never be passed off as a drummer.

#include <catch2/catch_test_macros.hpp>
#include <juce_audio_formats/juce_audio_formats.h>
#include <engine/OfflineRenderService.h>
#include <state/CommandVocabulary.h>

using namespace MusiqueBox;

namespace {

constexpr int kRate = 44100;

juce::File outDir() {
    auto dir = juce::File::getSpecialLocation(juce::File::userHomeDirectory).getChildFile("OneDrive/Desktop/Tocco F65 - the drummer");
    REQUIRE(dir.createDirectory());
    return dir;
}

void writeWav(const juce::AudioBuffer<float>& audio, const juce::File& file) {
    file.deleteFile();
    std::unique_ptr<juce::FileOutputStream> out(file.createOutputStream());
    REQUIRE(out != nullptr);
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(out.release(), kRate, 2, 16, {}, 0));
    REQUIRE(writer != nullptr);
    writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples());
}

ProjectState song(double bpm = 100) {
    ProjectState s;
    s.bpm = bpm;
    s.projectFilePath = juce::File::getCurrentWorkingDirectory().getChildFile("song.tocco").getFullPathName().toStdString();
    return s;
}

Track drummer(const std::string& style) {
    Track t; t.id = "drums"; t.name = "Drums"; t.type = TrackType::Drummer;
    drummer_cmd::applyStyle(t, style);
    return t;
}

void render(const ProjectState& s, double beats, const std::string& name) {
    OfflineRenderParams params; params.endBeat = beats; params.sampleRate = kRate;
    const auto out = OfflineRenderService::renderToBuffer(s, params);
    INFO(name);
    REQUIRE(out.success);
    REQUIRE(out.instrumentWarnings.empty());
    REQUIRE(out.buffer.getMagnitude(0, out.buffer.getNumSamples()) > 0.01f);
    // A style name may hold a character Windows refuses in a file name ("Pop/rock drive").
    const auto legal = juce::File::createLegalFileName(juce::String(name).replaceCharacter('/', '-'));
    writeWav(out.buffer, outDir().getChildFile(legal + ".wav"));
}

/** One drummer region of `beats`, generated through the production command. */
void drumsFor(ProjectState& s, double beats) {
    GenerateDrummerPatternCommand gen(nullptr, "drums", "", 0.0, beats);
    INFO(gen.getErrorMessage());
    REQUIRE(gen.execute(s));
}

void variant(const std::string& name, const std::function<void(Track&)>& change) {
    auto s = song();
    auto t = drummer("pop_rock");
    change(t);
    s.tracks = {t};
    drumsFor(s, 16.0);
    render(s, 16.0, name);
}

/** A bass line on the shelf's bass: the and-of-2 and the and-of-4 pushed, root notes. */
Track bassLine() {
    Track b; b.id = "bass"; b.name = "Bass"; b.type = TrackType::Midi; b.synthWaveShape = 4;
    b.sfzPath = "assets/sounds/bass/" + juce::File::getCurrentWorkingDirectory().getChildFile("assets/sounds/bass")
                    .findChildFiles(juce::File::findFiles, false, "*.sfz")[0].getFileName().toStdString();
    Region r; r.id = "b"; r.type = RegionType::Midi; r.lengthBeats = 16;
    const int roots[4] = {40, 43, 45, 38};
    for (int bar = 0; bar < 4; ++bar)
        for (double at : {0.0, 1.5, 2.0, 3.5})
            r.midiNotes.push_back({"b" + std::to_string(r.midiNotes.size()), roots[bar], bar * 4 + at, 0.45, at == 2.0 ? 0.6f : 0.95f});
    b.regions = {r};
    return b;
}

} // namespace

TEST_CASE("F65 listening clips: the drummer", "[.f65-drummer-clips]") {
    int n = 1;
    for (const auto& style : DrummerPatternEngine::getAvailableStyles()) {
        auto s = song(style.id == "hip_hop" ? 88 : style.id == "electronic_dance" ? 124 : 100);
        s.tracks = {drummer(style.id)};
        drumsFor(s, 32.0);
        char prefix[8]; std::snprintf(prefix, sizeof prefix, "%02d ", n++);
        render(s, 32.0, std::string(prefix) + "Style - " + style.displayName);
    }

    variant("10 Pop-rock - as it comes", [](Track&) {});
    variant("11 Pop-rock - soft", [](Track& t) { t.drummerIntensity = 0.1f; });
    variant("12 Pop-rock - loud", [](Track& t) { t.drummerIntensity = 1.0f; });
    variant("13 Pop-rock - simple", [](Track& t) { t.drummerComplexity = 0.0f; });
    variant("14 Pop-rock - busy", [](Track& t) { t.drummerComplexity = 1.0f; });
    variant("15 Pop-rock - full swing", [](Track& t) { t.drummerSwing = 1.0f; });
    variant("16 Pop-rock - no hi-hat", [](Track& t) { t.drummerGroups = kAllDrumGroups & ~(1u << static_cast<int>(DrumGroup::HiHat)); });
    variant("17 Pop-rock - lots of fills", [](Track& t) { t.drummerFills = 1.0f; });

    for (bool follow : {false, true}) {
        auto s = song();
        s.tracks = {bassLine(), drummer("pop_rock")};
        s.tracks[1].drummerFills = 0.0f;
        if (follow) s.tracks[1].drummerFollowTrackId = "bass";
        drumsFor(s, 16.0);
        render(s, 16.0, follow ? "21 Bass and drums - drummer follows the bass" : "20 Bass and drums - drummer plays its own pattern");
    }

    auto whole = song();
    whole.sections = {{"s1", "Intro", 0, 8}, {"s2", "Verse", 8, 16}, {"s3", "Chorus", 24, 16}, {"s4", "Verse 2", 40, 16},
                      {"s5", "Chorus 2", 56, 16}, {"s6", "Ending", 72, 8}};
    whole.tracks = {drummer("pop_rock")};
    DrummerForSectionsCommand sections(nullptr, "drums");
    REQUIRE(sections.execute(whole));
    INFO(sections.getResultMessage());
    REQUIRE(sections.problems().empty());
    render(whole, 80.0, "30 A whole song - intro, verse, chorus, verse, chorus, ending");
}
