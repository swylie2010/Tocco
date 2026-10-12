/*
==============================================================================
    test_f47_sitting2_the_sound_you_heard.cpp

    F47 stage 2, spec section 2 -- "Audition and insert the sound the user heard."

    WHAT THIS FILE COSTS (Rule 28). It writes three short WAV files into the temp
    directory, imports them through `ImportAudioFileCommand`, and renders two short
    spans offline (about 2 s and 16 beats of audio). It constructs NO MainComponent
    and NO AudioEngine on the stack; `OfflineRenderService::renderToBuffer` heaps
    its own. No plugin scan, no loop-folder scan of the shipped 128 files. Measured
    addition to the Release suite is reported in the sitting notes; it is under 5 s,
    so no further justification is owed.

    THE DEFECT THESE CASES WERE WRITTEN AGAINST
    -------------------------------------------
    The browser previewed a loop using the key and tempo the PACK annotates
    (`LoopBrowserPanel.cpp`, reading `loops_index.json`). Insertion used the key and
    tempo it could read out of the FILENAME (`ImportAudioFileCommand::execute` ->
    `detectKeyFromFilename` / `detectBpmFromFilename`). Those two answers agreed for
    every loop shipped up to F47 only because those filenames are machine-generated
    and spell the annotation out: "Pop_Bass_110BPM_Bm.wav".

    Externally sourced content is named after its creator and its source. For such a
    file the browser transposes the preview and the insert transposes nothing, and
    the tempo half is worse: a four-bar loop lands occupying a number of beats that
    is not four bars.

    THE NUMBERS, READ OFF THE REQUIREMENT (Rule 25)
    -----------------------------------------------
    KEY. The pack says the harp phrase is in A. The song is in C. A musician moving
    an A up into C moves it three semitones, so the sound that comes out must be
    440 Hz * 2^(3/12) = 523.25 Hz. Neither number is computed by anything in `src/`;
    they come from the interval and from the fixture's own generator.

    TEMPO. A four-bar loop is sixteen beats in 4/4, whatever tempo it was played at.
    The pack says the drum take was played at 100 BPM; sixteen beats at 100 BPM is
    9.6 seconds of audio. Inserted at beat 8 -- which is where this song changes to
    90 BPM -- it must still occupy sixteen beats, ending at beat 24. 14.4 is what
    you get by believing the song's tempo instead of the pack's, and 14.4 beats is
    three bars and two beats: an obviously broken bar line, on screen, forever.
==============================================================================
*/

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <engine/OfflineRenderService.h>
#include <engine/PitchAnalyzer.h>
#include <state/CommandVocabulary.h>
#include <state/LoopLibrary.h>
#include <state/LoopPreparation.h>
#include <state/StateModels.h>
#include <state/TempoMap.h>
#include <state/UndoStack.h>

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace MusiqueBox;

namespace {

constexpr int kSampleRate = 44100;

/** A clean slate under the temp directory, named so a failed run is findable. */
juce::File freshDir(const char* leaf) {
    juce::File dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getChildFile(juce::String("tocco_f47_s2_") + leaf);
    dir.deleteRecursively();
    dir.createDirectory();
    return dir;
}

/** Writes `buf` to `file` as 16-bit mono WAV. Returns false rather than throwing,
    so a disk problem reads as a failed premise instead of a failed requirement. */
bool writeWav(const juce::File& file, const juce::AudioBuffer<float>& buf) {
    juce::WavAudioFormat fmt;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        fmt.createWriterFor(new juce::FileOutputStream(file), kSampleRate, 1, 16, {}, 0));
    if (writer == nullptr) return false;
    return writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
}

/** `seconds` of a steady sine at `freqHz` -- something a pitch detector can read. */
juce::AudioBuffer<float> steadyTone(double freqHz, double seconds) {
    const int n = static_cast<int>(seconds * kSampleRate);
    juce::AudioBuffer<float> buf(1, n);
    for (int i = 0; i < n; ++i) {
        buf.setSample(0, i, 0.8f * std::sin(2.0f * juce::MathConstants<float>::pi
                                            * static_cast<float>(freqHz)
                                            * static_cast<float>(i) / kSampleRate));
    }
    return buf;
}

/** `beats` short bursts, one on each beat of a performance played at `bpm`.
    The last burst starts on the last beat, so the material really is `beats` long. */
juce::AudioBuffer<float> beatBursts(int beats, double bpm) {
    const double secondsPerBeat = 60.0 / bpm;
    const int n = static_cast<int>(std::ceil(beats * secondsPerBeat * kSampleRate));
    juce::AudioBuffer<float> buf(1, n);
    buf.clear();
    const int burstLen = kSampleRate / 40;   // 25 ms, short enough to locate
    for (int b = 0; b < beats; ++b) {
        const int start = static_cast<int>(b * secondsPerBeat * kSampleRate);
        for (int i = 0; i < burstLen && start + i < n; ++i) {
            const float env = 1.0f - static_cast<float>(i) / burstLen;
            buf.setSample(0, start + i,
                          0.9f * env * std::sin(2.0f * juce::MathConstants<float>::pi
                                                * 1000.0f * static_cast<float>(i) / kSampleRate));
        }
    }
    return buf;
}

/** Writes a one-entry `loops_index.json` -- a real pack manifest, read by the real
    reader. Rule 27: a fixture assembled in string literals inside the code under
    test would exercise a reimplementation of the format, not the format. */
void writePackIndex(const juce::File& folder, const juce::String& filename,
                    const juce::String& name, double bpm, const juce::String& key,
                    const juce::String& role, double durationBeats) {
    juce::String json;
    json << "{\n  \"loops\": [\n    {\n"
         << "      \"filename\": \"" << filename << "\",\n"
         << "      \"name\": \"" << name << "\",\n"
         << "      \"bpm\": " << juce::String(bpm, 1) << ",\n"
         << "      \"key\": " << (key.isEmpty() ? juce::String("null")
                                                : ("\"" + key + "\"")) << ",\n"
         << "      \"mode\": \"major\",\n"
         << "      \"genre\": \"Test\",\n"
         << "      \"instrument\": \"" << role << "\",\n"
         << "      \"duration_beats\": " << juce::String(durationBeats, 1) << ",\n"
         << "      \"tags\": [\"f47\"]\n"
         << "    }\n  ]\n}\n";
    folder.getChildFile("loops_index.json").replaceWithText(json);
}

/** A project with one empty audio track, storing its media beside `projectDir`. */
ProjectState songInCMajor(const juce::File& projectDir, double bpm) {
    ProjectState p;
    p.bpm = bpm;
    p.keyRoot = "C";
    p.keyScale = "major";
    p.projectFilePath = projectDir.getChildFile("f47s2.tocco").getFullPathName().toStdString();

    Track t;
    t.id = "trk_1";
    t.name = "Audio 1";
    t.type = TrackType::Audio;
    p.tracks.push_back(t);
    return p;
}

/** The median voiced fundamental of a render, in Hz, or -1 when nothing is voiced.
    Median rather than mean because the attack and release of a note are not the note. */
double measuredFundamental(const OfflineRenderResult& res) {
    juce::AudioBuffer<float> mono(1, static_cast<int>(res.numSamples));
    mono.copyFrom(0, 0, res.buffer, 0, 0, static_cast<int>(res.numSamples));

    auto profile = PitchAnalyzer::analyzeBuffer(mono, kSampleRate, "rgn_1", "take_1");
    std::vector<double> voiced;
    for (const auto& f : profile.frames)
        if (f.f0Hz > 0.0f && f.confidence >= 0.65f) voiced.push_back(static_cast<double>(f.f0Hz));
    if (voiced.empty()) return -1.0;
    std::sort(voiced.begin(), voiced.end());
    return voiced[voiced.size() / 2];
}

/** Where the sound starts and stops in a render, in seconds from its first sample.
    A plain energy threshold: these fixtures are silence with bursts in it, so
    anything cleverer would be measuring the cleverness. */
std::pair<double, double> soundSpanSeconds(const OfflineRenderResult& res) {
    const float* d = res.buffer.getReadPointer(0);
    const int n = static_cast<int>(res.numSamples);
    float peak = 0.0f;
    for (int i = 0; i < n; ++i) peak = std::max(peak, std::abs(d[i]));
    if (peak < 1e-4f) return {-1.0, -1.0};
    const float threshold = peak * 0.2f;

    int first = -1, last = -1;
    for (int i = 0; i < n; ++i) {
        if (std::abs(d[i]) >= threshold) {
            if (first < 0) first = i;
            last = i;
        }
    }
    if (first < 0) return {-1.0, -1.0};
    return {static_cast<double>(first) / kSampleRate, static_cast<double>(last) / kSampleRate};
}

}  // namespace

// ===========================================================================
// Clause 2.2 -- the pitch you audition is the pitch you get.
//
// Rule 25: every number below comes from the requirement. The pack says A, the
// song is in C, so the answer is three semitones and 523.25 Hz. Nothing here
// re-runs the production code's own arithmetic, so inverting that arithmetic
// cannot bring this assertion along with it.
// ===========================================================================
TEST_CASE("F47 s2: a loop whose filename does not spell out its key is still inserted "
          "at the pitch the browser previewed",
          "[f47][f47_sitting2][preparation]") {
    juce::File pack = freshDir("pack_key");
    juce::File projectDir = freshDir("project_key");

    // The filename says nothing. This is what externally sourced content looks
    // like; every loop shipped before F47 spelled its key out and hid this.
    const juce::String wavName = "Concert Harp Phrase 04.wav";
    REQUIRE(writeWav(pack.getChildFile(wavName), steadyTone(440.0, 2.0)));
    writePackIndex(pack, wavName, "Concert Harp Phrase 04", 120.0, "A", "Strings", 4.0);

    // The premise, asserted rather than assumed: the filename really does carry no
    // key. Without this the test could pass one day because someone renamed a file.
    REQUIRE(detectKeyFromFilename("Concert Harp Phrase 04").empty());

    ProjectState project = songInCMajor(projectDir, 120.0);

    // WHAT THE BROWSER WILL PLAY. Read from the library the browser reads, at the
    // beat the insert will use.
    const LoopLibrary lib = LoopLibrary::scan(pack);
    const LoopAsset* asset = lib.findByFilename(wavName.toStdString());
    REQUIRE(asset != nullptr);
    REQUIRE(asset->key == "A");
    const LoopPreparation preview = prepareLoopAsset(*asset, project, 0.0);

    // Three semitones, from the interval A -> C, not from any function in src/.
    REQUIRE(static_cast<int>(std::lround(preview.semitones)) == 3);

    // WHAT THE INSERT DOES. The plain path, with no key and no tempo supplied --
    // exactly what every production call site passes today.
    UndoStack stack;
    REQUIRE(stack.executeCommand(
        std::make_unique<ImportAudioFileCommand>(
            "trk_1", pack.getChildFile(wavName).getFullPathName().toStdString(), 0.0, "rgn_1"),
        project));

    Track* track = findTrack(project, "trk_1");
    REQUIRE(track != nullptr);
    REQUIRE(track->regions.size() == 1);

    std::printf("[F47 s2] preview would transpose %+d st; the insert stamped %+d st\n",
                static_cast<int>(std::lround(preview.semitones)),
                track->regions[0].transposeSemitones);

    // The agreement itself. This is the sentence section 2.2 forbids breaking.
    REQUIRE(track->regions[0].transposeSemitones
            == static_cast<int>(std::lround(preview.semitones)));

    // AND MEASURED, not read back from the tag it was just written into (the spec's
    // domain proof says so in as many words). Render what the song now contains and
    // ask a pitch detector what note it is.
    OfflineRenderParams params;
    params.startBeat = 0.0;
    params.endBeat = 4.0;
    params.sampleRate = kSampleRate;
    OfflineRenderResult res = OfflineRenderService::renderToBuffer(project, params);
    REQUIRE(res.success);

    const double f0 = measuredFundamental(res);
    std::printf("[F47 s2] an A440 harp fixture, inserted into a song in C, sounds at "
                "%.2f Hz (523.25 Hz is C5)\n", f0);
    REQUIRE(f0 > 0.0);
    REQUIRE(f0 == Catch::Approx(440.0 * std::pow(2.0, 3.0 / 12.0)).epsilon(0.03));

    pack.deleteRecursively();
    projectDir.deleteRecursively();
}

// ===========================================================================
// Clause 2.4 / the domain proof -- inserted at a nonzero beat across a tempo
// change, a four-bar loop still occupies four bars.
// ===========================================================================
TEST_CASE("F47 s2: a four-bar loop inserted at beat 8, where the song changes tempo, "
          "still occupies four bars",
          "[f47][f47_sitting2][tempo]") {
    juce::File pack = freshDir("pack_tempo");
    juce::File projectDir = freshDir("project_tempo");

    // Sixteen beats played at 100 BPM: 9.6 seconds of audio. The filename says
    // neither 16 nor 100 -- the pack manifest is the only place either appears.
    const juce::String wavName = "Session Drums Take Two.wav";
    REQUIRE(writeWav(pack.getChildFile(wavName), beatBursts(16, 100.0)));
    writePackIndex(pack, wavName, "Session Drums Take Two", 100.0, "", "Drums", 16.0);

    // Premise: the filename really does hide the tempo.
    REQUIRE(detectBpmFromFilename("Session Drums Take Two") == Catch::Approx(0.0));

    // 120 BPM to start with, 90 BPM from beat 8 -- so the insert point IS the tempo
    // change, which is the case the project scalar and the tempo map disagree about.
    ProjectState project = songInCMajor(projectDir, 120.0);
    project.tempoMap.events.push_back(TempoEvent{"tmp_1", 8.0, 90.0});
    project.tempoMap.sortEvents();
    REQUIRE(project.tempoMap.getBpmAtBeat(8.0, project.bpm) == Catch::Approx(90.0));

    UndoStack stack;
    REQUIRE(stack.executeCommand(
        std::make_unique<ImportAudioFileCommand>(
            "trk_1", pack.getChildFile(wavName).getFullPathName().toStdString(), 8.0, "rgn_1"),
        project));

    Track* track = findTrack(project, "trk_1");
    REQUIRE(track != nullptr);
    REQUIRE(track->regions.size() == 1);
    const Region& region = track->regions[0];

    std::printf("[F47 s2] a 4-bar take annotated 100 BPM, dropped at beat 8 in a 90 BPM "
                "section, occupies %.2f beats (16 is four bars; 14.4 is what believing "
                "the song instead of the pack gives you)\n", region.lengthBeats);

    // Sixteen beats, because four bars of 4/4 is sixteen beats. Half a beat of
    // tolerance: the fixture's last burst has a length of its own.
    REQUIRE(region.startBeat == Catch::Approx(8.0));
    REQUIRE(region.lengthBeats == Catch::Approx(16.0).margin(0.5));

    // AND HEARD. Render the span the region claims and check the sound really fills
    // it -- a length field that nothing plays to is the defect this project calls
    // "written and never drawn".
    OfflineRenderParams params;
    params.startBeat = 8.0;
    params.endBeat = 24.0;
    params.sampleRate = kSampleRate;
    OfflineRenderResult res = OfflineRenderService::renderToBuffer(project, params);
    REQUIRE(res.success);

    const auto span = soundSpanSeconds(res);
    // Sixteen beats at 90 BPM is 10.667 seconds of song time.
    const double expectedSeconds = 16.0 * 60.0 / 90.0;
    std::printf("[F47 s2] the rendered sound runs %.3f s -> %.3f s of a %.3f s span\n",
                span.first, span.second, expectedSeconds);
    REQUIRE(span.first >= 0.0);
    REQUIRE(span.first == Catch::Approx(0.0).margin(0.1));
    // The last onset is one beat before the end, so the sound stops just short of
    // the span; a quarter of a beat of tolerance either side of that.
    REQUIRE(span.second == Catch::Approx(expectedSeconds - 60.0 / 90.0).margin(0.25));

    pack.deleteRecursively();
    projectDir.deleteRecursively();
}

// ===========================================================================
// Clause 2.4 -- undo removes the insertion and nothing else.
// ===========================================================================
TEST_CASE("F47 s2: undoing an insertion removes the region and leaves the rest of the "
          "song where it was",
          "[f47][f47_sitting2][undo]") {
    juce::File pack = freshDir("pack_undo");
    juce::File projectDir = freshDir("project_undo");

    const juce::String wavName = "Ocarina Phrase 01.wav";
    REQUIRE(writeWav(pack.getChildFile(wavName), steadyTone(440.0, 2.0)));
    writePackIndex(pack, wavName, "Ocarina Phrase 01", 120.0, "A", "Wind", 4.0);

    ProjectState project = songInCMajor(projectDir, 120.0);

    // Something already in the song, so "removes only the insertion" has something
    // to be measured against.
    Region existing;
    existing.id = "rgn_pre";
    existing.type = RegionType::Audio;
    existing.name = "Already here";
    existing.startBeat = 0.0;
    existing.lengthBeats = 4.0;
    project.tracks[0].regions.push_back(existing);
    const bool timebaseBefore = project.tracks[0].isTimebaseMusical;

    UndoStack stack;
    REQUIRE(stack.executeCommand(
        std::make_unique<ImportAudioFileCommand>(
            "trk_1", pack.getChildFile(wavName).getFullPathName().toStdString(), 8.0, "rgn_new"),
        project));
    REQUIRE(project.tracks[0].regions.size() == 2);

    REQUIRE(stack.undo(project));

    REQUIRE(project.tracks[0].regions.size() == 1);
    REQUIRE(project.tracks[0].regions[0].id == "rgn_pre");
    REQUIRE(project.tracks[0].regions[0].startBeat == Catch::Approx(0.0));
    REQUIRE(project.tracks[0].regions[0].lengthBeats == Catch::Approx(4.0));
    // The timebase the import may have changed is part of "only the insertion".
    REQUIRE(project.tracks[0].isTimebaseMusical == timebaseBefore);
    REQUIRE(project.tracks.size() == 1);

    pack.deleteRecursively();
    projectDir.deleteRecursively();
}

// ===========================================================================
// Clause 2.2's other half -- the status sentence, which is what makes a
// difference between preview and insert survivable when one exists.
//
// Rule 27: each of these is a fixture the real function reads, and each refusal
// is asserted BY NAME. A status line that said "key C" for a loop nobody knows
// the key of would pass a test that only checked the line was non-empty.
// ===========================================================================
TEST_CASE("F47 s2: the status line says which of stretching and transposing is "
          "happening, and admits when it does not know",
          "[f47][f47_sitting2][status]") {
    ProjectState project;
    project.bpm = 120.0;
    project.keyRoot = "C";
    project.keyScale = "major";

    SECTION("a loop nobody has annotated admits both unknowns") {
        const LoopPreparation p = prepareLoop("Field Recording 3", {}, {}, project, 0.0);
        std::printf("[F47 s2] unannotated: %s\n", p.statusLine.c_str());
        REQUIRE_FALSE(p.keyKnown);
        REQUIRE(p.statusLine.find("key unknown") != std::string::npos);
        REQUIRE(p.statusLine.find("tempo unknown") != std::string::npos);
        // The forgery this refuses: silently choosing C and silently choosing 120.
        REQUIRE(p.semitones == Catch::Approx(0.0));
        REQUIRE(p.sourceBpm == Catch::Approx(0.0));
    }

    SECTION("an annotated loop names the move it is about to make") {
        const LoopPreparation p = prepareLoop("Concert Harp Phrase 04", {}, {"A", 100.0},
                                              project, 0.0);
        std::printf("[F47 s2] annotated: %s\n", p.statusLine.c_str());
        REQUIRE(p.keyKnown);
        REQUIRE(p.stretching);
        REQUIRE(p.statusLine.find("stretched 100 -> 120 BPM") != std::string::npos);
        REQUIRE(p.statusLine.find("transposed +3 st (A -> C)") != std::string::npos);
    }

    SECTION("a tempo the stretcher cannot reach is reported, not quietly clamped") {
        const LoopPreparation p = prepareLoop("Slow Drone", {}, {"", 20.0}, project, 0.0);
        std::printf("[F47 s2] out of range: %s\n", p.statusLine.c_str());
        REQUIRE(p.tempoOutOfRange);
        REQUIRE(p.ratio == Catch::Approx(4.0));
        REQUIRE(p.statusLine.find("tempo too far") != std::string::npos);
        REQUIRE(p.statusLine.find("NOT matched to the song") != std::string::npos);
    }

    SECTION("an explicit request outranks the pack, and the pack outranks the filename") {
        // Filename says Bm, pack says A, caller says F. The caller wins.
        const LoopPreparation caller = prepareLoop("Pop_Bass_110BPM_Bm", {"F", 0.0},
                                                   {"A", 100.0}, project, 0.0);
        REQUIRE(caller.key == "F");
        // With no caller value the pack wins over the filename.
        const LoopPreparation packWins = prepareLoop("Pop_Bass_110BPM_Bm", {}, {"A", 100.0},
                                                     project, 0.0);
        REQUIRE(packWins.key == "A");
        REQUIRE(packWins.sourceBpm == Catch::Approx(100.0));
        // With neither, the filename is the last resort -- unchanged behaviour for
        // the 128 loops shipped before F47.
        const LoopPreparation filenameOnly = prepareLoop("Pop_Bass_110BPM_Bm", {}, {},
                                                         project, 0.0);
        REQUIRE(filenameOnly.key == "Bm");
        REQUIRE(filenameOnly.sourceBpm == Catch::Approx(110.0));
    }
}

// ===========================================================================
// Clause 2.1 / 2.5 -- the library reads the pack, gives every loop a stable id,
// and tells available content apart from a pack that is not installed.
// ===========================================================================
TEST_CASE("F47 s2: the loop library gives every loop a stable id and says which are "
          "actually on disk",
          "[f47][f47_sitting2][library]") {
    juce::File pack = freshDir("pack_library");

    const juce::String present = "Concert Harp Phrase 04.wav";
    REQUIRE(writeWav(pack.getChildFile(present), steadyTone(440.0, 0.5)));

    // Two entries, one of which names a file that is NOT there -- an optional pack
    // the user has not installed. Section 2.5 requires that to be visible, so the
    // row is listed and marked, never dropped.
    juce::String json;
    json << "{\n  \"loops\": [\n"
         << "    {\"filename\": \"" << present << "\", \"name\": \"Harp\", \"bpm\": 120.0,"
         << " \"key\": \"A\", \"instrument\": \"Strings\", \"placeholder\": false},\n"
         << "    {\"filename\": \"Orchestral Pack Cue 01.wav\", \"name\": \"Cue\","
         << " \"bpm\": 90.0, \"key\": null, \"instrument\": \"Strings\"}\n"
         << "  ]\n}\n";
    pack.getChildFile("loops_index.json").replaceWithText(json);

    const LoopLibrary lib = LoopLibrary::scan(pack);
    REQUIRE(lib.entries().size() == 2);

    const LoopAsset* here = lib.findByFilename(present.toStdString());
    const LoopAsset* missing = lib.findByFilename("Orchestral Pack Cue 01.wav");
    REQUIRE(here != nullptr);
    REQUIRE(missing != nullptr);

    REQUIRE(here->available);
    REQUIRE_FALSE(missing->available);
    REQUIRE(missing->absolutePath.empty());

    // The id is derived from the filename, so it survives a reindex in a different
    // order and a move to another machine. An agent that stored it last week can
    // still come back with it.
    REQUIRE(here->assetId == "loop_concert_harp_phrase_04");
    REQUIRE(lib.findByAssetId("loop_concert_harp_phrase_04") == here);
    REQUIRE(lib.findByAssetId("loop_concert_harp_phrase_05") == nullptr);

    // "null" in the manifest is the pack saying "unpitched or unknown". It must not
    // survive as the four-letter key of a loop.
    REQUIRE(missing->key.empty());

    // Nothing in this pack has a provenance record, and the honest answer to
    // "where did this come from" is then Unknown -- never a cheerful default.
    REQUIRE(here->provenance == ProvenanceCategory::Unknown);
    REQUIRE(std::string(provenanceCategoryLabel(here->provenance)) == "UNKNOWN");

    pack.deleteRecursively();
}
