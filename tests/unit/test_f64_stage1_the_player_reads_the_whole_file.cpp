// F64 stage 1 -- the sample player reads the whole instrument file.
//
// COST (Rule 28): the [sfz-text] cases construct nothing and touch no disk. The
// [sfz-play] cases each render one short song (<= 6 s of audio) through
// OfflineRenderService from a SHIPPED instrument, which loads one .sfz; no
// MainComponent, nothing written. Measured addition is reported in the stage notes.
//
// WHY THIS FILE EXISTS
// --------------------
// Before F64 the reader kept six settings (key, lokey, hikey, pitch_keycenter,
// lovel, hivel) and ignored the <global> section entirely. The shipped FreePats
// instruments write much more than that, and a person can hear the difference:
//   * tune=  -- harp, timpani, ukulele, piano-small and accordion notes carry
//               tuning corrections of up to 38 cents that were never applied;
//   * loops   -- a held recorder, ocarina or string note stopped dead when its
//               recording ran out, because loop_start/loop_end were ignored;
//   * stereo  -- nine instruments are recorded in stereo and played left only;
//   * trigger=release -- the accordion's 17 key-release recordings never played;
//   * seq_/lorand -- timpani, drums, hang and recorder alternate takes of the
//               same note; the first take always played.
// Each play case below is derived from what a musician hears (Rule 25), and each
// reads its premise from the shipped file's TEXT, never from the parser under test.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "engine/AudioEngine.h"
#include "engine/OfflineRenderService.h"
#include "common/SfzDocument.h"
#include "engine/SfzRegionSettings.h"
#include "state/StateModels.h"

using namespace MusiqueBox;

namespace {

constexpr int kRate = 44100;

juce::File shippedSfz(const char* folder, const char* name) {
    return juce::File::getCurrentWorkingDirectory().getChildFile("assets/sounds")
        .getChildFile(folder).getChildFile(name);
}

/** One track playing `notes` (pitch, startBeat, lengthBeats) at 120 bpm: 1 beat = 0.5 s. */
ProjectState songOf(const juce::File& sfz, std::vector<std::tuple<int, double, double>> notes) {
    ProjectState song; song.bpm = 120;
    Track t; t.id = "trk"; t.name = "Instrument"; t.synthWaveShape = 4;
    t.sfzPath = sfz.getFullPathName().toStdString();
    t.volumeDb = -12.0f;   // well under the ceiling so nothing measured here is clipped
    Region r; r.id = "rgn"; r.startBeat = 0; r.lengthBeats = 16;
    int n = 0;
    for (const auto& [pitch, at, len] : notes)
        r.midiNotes.push_back({"n" + std::to_string(n++), pitch, at, len, 1.0f});
    t.regions.push_back(r); song.tracks.push_back(t);
    return song;
}

juce::AudioBuffer<float> render(const ProjectState& song, double endBeat) {
    OfflineRenderParams params; params.startBeat = 0; params.endBeat = endBeat; params.sampleRate = kRate;
    auto result = OfflineRenderService::renderToBuffer(song, params);
    REQUIRE(result.success);
    REQUIRE(result.buffer.getNumChannels() >= 2);
    return result.buffer;
}

double rms(const juce::AudioBuffer<float>& b, int ch, double fromSec, double toSec) {
    const int a = static_cast<int>(fromSec * kRate);
    const int z = std::min(b.getNumSamples(), static_cast<int>(toSec * kRate));
    return z > a ? b.getRMSLevel(ch, a, z - a) : 0.0;
}

/** Fundamental in Hz, searched only within a semitone of `expectedHz`, by
 *  normalised autocorrelation with a parabolic peak. Independent of the
 *  production pitch analyser so a fault there cannot hide one here. */
double measuredHz(const juce::AudioBuffer<float>& b, double fromSec, double toSec, double expectedHz) {
    const float* x = b.getReadPointer(0);
    const int a = static_cast<int>(fromSec * kRate), n = static_cast<int>((toSec - fromSec) * kRate);
    const double period = kRate / expectedHz;
    const int lo = static_cast<int>(period / 1.06), hi = static_cast<int>(period * 1.06) + 1;
    auto corr = [&](int lag) {
        double s = 0, e1 = 0, e2 = 0;
        for (int i = 0; i < n - lag; ++i) { s += x[a + i] * x[a + i + lag]; e1 += x[a + i] * x[a + i]; e2 += x[a + i + lag] * x[a + i + lag]; }
        return s / std::sqrt(e1 * e2 + 1e-12);
    };
    int best = lo;
    for (int lag = lo; lag <= hi; ++lag) if (corr(lag) > corr(best)) best = lag;
    const double l = corr(best - 1), c = corr(best), r = corr(best + 1);
    const double shift = 0.5 * (l - r) / (l - 2 * c + r);
    return kRate / (best + (std::isfinite(shift) ? shift : 0.0));
}

double centsBetween(double hz, double refHz) { return 1200.0 * std::log2(hz / refHz); }

/** A region block's value for `name`, read as a person reads the file: the
 *  text after "name=" up to the next space, in the block that follows <region>. */
struct TextRegion { int key{-1}; double tune{0}; };
std::vector<TextRegion> regionsByEye(const juce::File& sfz) {
    std::vector<TextRegion> out;
    juce::StringArray lines; sfz.readLines(lines);
    for (const auto& line : lines) {
        if (line.contains("<region>")) out.push_back({});
        if (out.empty()) continue;
        if (line.contains("pitch_keycenter=")) out.back().key = line.fromFirstOccurrenceOf("pitch_keycenter=", false, false).getIntValue();
        if (line.contains("tune=")) out.back().tune = line.fromFirstOccurrenceOf("tune=", false, false).getDoubleValue();
    }
    return out;
}

} // namespace

// ---------------------------------------------------------------------------
// The text reader, on its own.
// ---------------------------------------------------------------------------

TEST_CASE("F64 s1: settings under <global> reach every region", "[f64][stage1][sfz-text]") {
    const auto doc = parseSfzText(
        "<global> ampeg_release=0.4 loop_mode=loop_continuous\n"
        "<group> lokey=69 hikey=72 pitch_keycenter=72\n"
        "<region> sample=a.flac\n"
        "<group> lokey=73 hikey=75\n"
        "<region> sample=b.flac tune=-12\n");
    REQUIRE(doc.regions.size() == 2);
    CHECK(doc.regions[0].opcodes.at("ampeg_release") == "0.4");
    CHECK(doc.regions[1].opcodes.at("loop_mode") == "loop_continuous");
    // A new <group> forgets the previous group's settings, but not <global>'s.
    CHECK(doc.regions[1].opcodes.count("pitch_keycenter") == 0);
    CHECK(doc.regions[1].opcodes.at("tune") == "-12");
}

TEST_CASE("F64 s1: a region's own setting wins over its group's", "[f64][stage1][sfz-text]") {
    const auto doc = parseSfzText("<group> volume=-8 <region> sample=a.wav volume=-2 <region> sample=b.wav");
    REQUIRE(doc.regions.size() == 2);
    CHECK(doc.regions[0].opcodes.at("volume") == "-2");
    CHECK(doc.regions[1].opcodes.at("volume") == "-8");
}

TEST_CASE("F64 s1: comments, spaced sample names and default_path", "[f64][stage1][sfz-text]") {
    const auto doc = parseSfzText(
        "// a comment line\n<control> default_path=samples\\\n/* block\ncomment */\n"
        "<region> sample=Button Accordion HN B3.flac lokey=0 hikey=49 // trailing\n");
    REQUIRE(doc.regions.size() == 1);
    CHECK(doc.defaultPath == "samples/");
    CHECK(doc.regions[0].opcodes.at("sample") == "Button Accordion HN B3.flac");
    CHECK(doc.regions[0].lineNumber == 5);   // the block comment kept its two lines
}

TEST_CASE("F64 s1: a stray word is reported, not swallowed", "[f64][stage1][sfz-text]") {
    const auto doc = parseSfzText("<region> sample=a.wav lokey=10 oops\n");
    REQUIRE(doc.warnings.size() == 1);
    CHECK_THAT(doc.warnings[0], Catch::Matchers::ContainsSubstring("'oops'"));
}

TEST_CASE("F64 s1: key names follow the SFZ standard (c4 is middle C, 60)", "[f64][stage1][sfz-text]") {
    CHECK(parseSfzKey("c4") == 60);
    CHECK(parseSfzKey("C4") == 60);
    CHECK(parseSfzKey("a4") == 69);        // concert A, 440 Hz
    CHECK(parseSfzKey("f#3") == 54);
    CHECK(parseSfzKey("eb2") == 39);
    CHECK(parseSfzKey("c-1") == 0);
    CHECK(parseSfzKey("61") == 61);
    CHECK(parseSfzKey("-5") == 0);
    CHECK(parseSfzKey("abc") == -1);
    CHECK(parseSfzKey("") == -1);
}

TEST_CASE("F64 s1: region settings become checked numbers", "[f64][stage1][sfz-text]") {
    const auto doc = parseSfzText(
        "<global> loop_mode=loop_continuous ampeg_release=0.13 amp_veltrack=40\n"
        "<group> trigger=release volume=-6 tune=-34 transpose=1\n"
        "<region> sample=rel\\x.flac lokey=c4 hikey=61 pitch_keycenter=60 loop_start=10 loop_end=99 seq_length=2 seq_position=2\n");
    REQUIRE(doc.regions.size() == 1);
    SfzRegionSettings s; std::set<std::string> notUsed; std::vector<std::string> warnings; std::string error;
    REQUIRE(readSfzRegionSettings(doc.regions[0].opcodes, "inst/", s, notUsed, warnings, error));
    CHECK(s.sample == "inst/rel/x.flac");
    CHECK(s.loKey == 60); CHECK(s.hiKey == 61); CHECK(s.rootKey == 60);
    CHECK(s.tuneCents == 66.0);                       // -34 cents + one semitone
    CHECK(std::abs(s.gain - 0.501187f) < 1e-4f);      // -6 dB is about half
    CHECK(s.loopMode == SfzLoopMode::LoopContinuous);
    CHECK(s.loopStart == 10); CHECK(s.loopEnd == 99);
    CHECK(s.releaseTrigger);
    CHECK(s.seqLength == 2); CHECK(s.seqPosition == 2);
    CHECK(s.ampegRelease == 0.13f);
    CHECK(notUsed.count("amp_veltrack") == 1);        // named, not silently dropped
    CHECK(notUsed.count("ampeg_release") == 1);       // recorded, but the track's envelope rules
    CHECK(warnings.empty());
}

TEST_CASE("F64 s1: a loop asked for without loop points plays once and says so", "[f64][stage1][sfz-text]") {
    SfzRegionSettings s; std::set<std::string> notUsed; std::vector<std::string> warnings; std::string error;
    REQUIRE(readSfzRegionSettings({{"sample", "a.wav"}, {"loop_mode", "loop_continuous"}}, "", s, notUsed, warnings, error));
    CHECK(s.loopMode == SfzLoopMode::NoLoop);
    REQUIRE(warnings.size() == 1);
    CHECK_THAT(warnings[0], Catch::Matchers::ContainsSubstring("loop_start"));
}

// ---------------------------------------------------------------------------
// What a musician hears, from shipped instruments.
// ---------------------------------------------------------------------------

TEST_CASE("F64 s1: a harp note the file tunes up plays at concert pitch", "[f64][stage1][sfz-play]") {
    const auto sfz = shippedSfz("harp", "ConcertHarp-small-20200702.sfz");
    if (!sfz.existsAsFile()) { WARN("harp not installed; skipping"); return; }
    // Premise, read by eye from the file: a mid-range note with a correction a
    // musician would hear (10 cents or more). Pick the largest one.
    TextRegion pick;
    for (const auto& r : regionsByEye(sfz))
        if (r.key >= 48 && r.key <= 84 && std::abs(r.tune) > std::abs(pick.tune)) pick = r;
    REQUIRE(pick.key >= 48);
    REQUIRE(std::abs(pick.tune) >= 10.0);
    const auto audio = render(songOf(sfz, {{pick.key, 0.0, 2.0}}), 2.0);
    const double expected = 440.0 * std::pow(2.0, (pick.key - 69) / 12.0);   // equal temperament
    const double cents = centsBetween(measuredHz(audio, 0.10, 0.40, expected), expected);
    INFO("key " << pick.key << ", file's correction " << pick.tune << " cents, measured " << cents << " cents off");
    CHECK(std::abs(cents) <= 5.0);
}

TEST_CASE("F64 s1: a held recorder note keeps sounding after its recording ends", "[f64][stage1][sfz-play]") {
    const auto sfz = shippedSfz("recorder", "RecorderN1-20201205.sfz");
    if (!sfz.existsAsFile()) { WARN("recorder not installed; skipping"); return; }
    // Premise by eye: the file gives loop points, and the C5 recording lasts 2.2 s.
    juce::StringArray lines; sfz.readLines(lines);
    REQUIRE(lines.joinIntoString("\n").contains("loop_start="));
    // Held for 5 s (10 beats). The middle of the note and its last second should
    // be about as loud: a recorder does not fade while you keep blowing.
    const auto audio = render(songOf(sfz, {{72, 0.0, 10.0}}), 10.0);
    const double early = rms(audio, 0, 0.5, 1.5), late = rms(audio, 0, 3.5, 4.5);
    INFO("early " << early << ", late " << late);
    REQUIRE(early > 0.005);
    CHECK(late > 0.5 * early);
}

TEST_CASE("F64 s1: a stereo piano recording keeps its two sides", "[f64][stage1][sfz-play]") {
    const auto sfz = shippedSfz("acoustic_piano", "PianoFB 20200401.sfz");
    if (!sfz.existsAsFile()) { WARN("piano not installed; skipping"); return; }
    const auto audio = render(songOf(sfz, {{60, 0.0, 2.0}}), 2.0);
    double diff = 0, left = 0;
    for (int i = 0; i < kRate; ++i) {
        const double l = audio.getSample(0, i), r = audio.getSample(1, i);
        diff += (l - r) * (l - r); left += l * l;
    }
    INFO("side difference energy " << diff << " of left energy " << left);
    REQUIRE(left > 0.0);
    CHECK(diff > 0.01 * left);   // identical sides mean only one channel was played
}

TEST_CASE("F64 s1: letting go of an accordion key plays its release recording", "[f64][stage1][sfz-play]") {
    const auto sfz = shippedSfz("accordion", "PRESET Button Accordion HN tuned.sfz");
    if (!sfz.existsAsFile()) { WARN("accordion not installed; skipping"); return; }
    // Premise, by eye: the file has key-release recordings, and the one for G5
    // (key 67) starts only 500 frames in. Release recordings are short clicks
    // (~0.1 s), and some start up to 0.2 s in, past their loud part -- C5's does.
    juce::StringArray lines; sfz.readLines(lines);
    const auto text = lines.joinIntoString("\n");
    REQUIRE(text.contains("trigger=release"));
    REQUIRE(text.contains("G5_rel.flac pitch_keycenter=67 lokey=67 hikey=68 tune=-29 offset=500"));
    // The track fades a let-go note in 5 ms (a musician's choice), so anything
    // heard 10-100 ms after letting go is the release recording or nothing.
    auto song = songOf(sfz, {{67, 0.0, 2.0}});
    song.tracks[0].synthRelease = 0.005f;
    const auto audio = render(song, 4.0);
    const double held = rms(audio, 0, 0.5, 0.9), after = rms(audio, 0, 1.01, 1.10);
    INFO("held " << held << ", 10-100 ms after release " << after);
    REQUIRE(held > 0.005);
    CHECK(after > 0.02 * held);
}

TEST_CASE("F64 s1: repeated timpani hits alternate the two takes in turn", "[f64][stage1][sfz-play]") {
    const auto sfz = shippedSfz("timpani", "Timpani 20240809.sfz");
    if (!sfz.existsAsFile()) { WARN("timpani not installed; skipping"); return; }
    juce::StringArray lines; sfz.readLines(lines);
    REQUIRE(lines.joinIntoString("\n").contains("seq_length=2"));
    // Three hits on the same drum, 1 s apart: take 1, take 2, take 1 again. They
    // start at 1 s, not 0 s, because the very first moment of a render also
    // carries the track settling to its volume, and that is not what is tested.
    const auto audio = render(songOf(sfz, {{37, 2.0, 0.5}, {37, 4.0, 0.5}, {37, 6.0, 0.5}}), 8.0);
    // Each hit is compared from where it actually starts. Measured 2026-10-11: the
    // engine places the hit at 3 s one sample later than the one at 1 s (a
    // beat-to-sample rounding that predates F64); shifted by that one sample the
    // two are identical, so aligning on the onset tests the take, not the clock.
    auto onset = [&](int second) {
        int i = second * kRate - 256;
        while (i < (second + 1) * kRate && std::abs(audio.getSample(0, i)) < 1e-5f) ++i;
        return i;
    };
    auto sameHit = [&](int a, int b) {
        const int oa = onset(a), ob = onset(b);
        double d = 0, e = 0;
        for (int i = 0; i < 4096; ++i) {
            const double x = audio.getSample(0, oa + i), y = audio.getSample(0, ob + i);
            d += (x - y) * (x - y); e += x * x;
        }
        UNSCOPED_INFO("hit " << a << " vs hit " << b << ": difference energy " << d << " of " << e);
        return d < 1e-6 * e;
    };
    REQUIRE(sameHit(1, 1));       // the comparison itself can say "same"
    CHECK_FALSE(sameHit(1, 2));   // the second hit is the other take
    CHECK(sameHit(1, 3));         // and the third comes back round to the first
}

// ---------------------------------------------------------------------------
// Hidden: listening clips for Sowily (F64 stage 3 input, never part of the suite).
// Renders each imported orchestral instrument playing a short phrase in its own
// range, at the track's normal 0 dB and NOT normalised, so the clips are heard at
// the level Tocco really plays them. Writes WAVs outside the repository.
// Run: build/Release/unit_tests.exe "[.f64-listening-clips]"
// ---------------------------------------------------------------------------

namespace {

/** Middle of the keys the file's own regions are centred on, and its menu category. */
std::pair<int, juce::String> centreAndCategory(const juce::File& sfz) {
    const auto doc = parseSfzText(sfz.loadFileAsString().toStdString());
    std::vector<int> roots;
    for (const auto& region : doc.regions) {
        SfzRegionSettings s; std::set<std::string> notUsed; std::vector<std::string> warnings; std::string error;
        if (readSfzRegionSettings(region.opcodes, doc.defaultPath, s, notUsed, warnings, error)) roots.push_back(s.rootKey);
    }
    std::sort(roots.begin(), roots.end());
    juce::StringArray lines; sfz.readLines(lines);
    juce::String category;
    for (const auto& l : lines) if (l.startsWith("//+ Category:")) category = l.substring(13).trim();
    return {roots.empty() ? 60 : roots[roots.size() / 2], category};
}

juce::String menuName(const juce::File& sfz) {
    juce::StringArray lines; sfz.readLines(lines);
    for (const auto& l : lines) if (l.startsWith("//+ Name:")) return l.substring(9).trim();
    return sfz.getFileNameWithoutExtension();
}

/** Up and down an arpeggio, then a held chord -- or, for one-voice instruments
 *  (winds and brass), a held single note, because a flute cannot play a chord. */
std::vector<std::tuple<int, double, double>> phrase(int root, bool oneVoice) {
    std::vector<std::tuple<int, double, double>> notes;
    const int steps[] = {0, 4, 7, 12, 7, 4};
    for (int i = 0; i < 6; ++i) notes.push_back({root + steps[i], i * 1.0, 0.9});
    notes.push_back({root, 6.0, 4.0});
    if (!oneVoice) { notes.push_back({root + 4, 6.0, 4.0}); notes.push_back({root + 7, 6.0, 4.0}); }
    return notes;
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

/** Render one clip per .sfz into outDir, numbering on from n; returns the last number.
 *  Shared by both clip cases so every batch Sowily judges is played the same way.
 *  oneVoiceFolders: staging folders (the pack folder's parent) heard as single notes. */
int renderClips(const juce::Array<juce::File>& sfzFiles, const juce::File& outDir, int n,
                const std::set<juce::String>& oneVoiceFolders) {
    // Heaped: an AudioEngine is ~560 KB, too big for a test's stack.
    auto engine = std::make_unique<AudioEngine>();
    for (const auto& sfz : sfzFiles) {
        // A file the player refuses would render the track's fallback synth under the
        // instrument's name -- a fake clip. 2026-10-12 it did exactly that for both FSBS
        // guitars (600 MB budget). So the real loader must accept it first, or we stop.
        std::vector<SampledInstrumentSound> sounds; std::string why;
        const bool loads = engine->validateAndParseSFZ(sfz.getFullPathName().toStdString(), sounds, why);
        INFO(sfz.getFileName().toStdString() << " refused by the player: " << why);
        REQUIRE(loads);
        const auto [root, category] = centreAndCategory(sfz);
        const auto stagingFolder = sfz.getParentDirectory().getParentDirectory().getFileName();
        const bool oneVoice = category == "Wind" || category == "Brass" || oneVoiceFolders.count(stagingFolder) > 0;
        auto song = songOf(sfz, phrase(root, oneVoice));
        song.tracks[0].volumeDb = 0.0f;   // the level a musician gets by default
        const auto audio = render(song, 12.0);
        const auto name = juce::String(++n).paddedLeft('0', 2) + " " + menuName(sfz) + ".wav";
        writeWav(audio, outDir.getChildFile(name));
        std::printf("[F64 clips] %s (centre key %d)\n", name.toRawUTF8(), root);
    }
    return n;
}

} // namespace

TEST_CASE("F64 listening clips: each imported orchestral instrument plays a short phrase",
          "[.f64-listening-clips]") {
    const auto outDir = juce::File::getSpecialLocation(juce::File::userHomeDirectory)
        .getChildFile("OneDrive/Desktop/Tocco F64 - new orchestra sounds");
    REQUIRE(outDir.createDirectory());
    const char* folders[] = {"violin_section", "viola_section", "cello_section", "contrabass", "solo_violin",
                             "trumpet", "french_horn", "trombone", "tuba", "flute", "piccolo", "oboe",
                             "clarinet", "bassoon", "marimba", "glockenspiel", "pipe_organ"};
    int n = 0;
    for (const char* folder : folders) {
        auto dir = juce::File::getCurrentWorkingDirectory().getChildFile("assets/sounds").getChildFile(folder);
        auto files = dir.findChildFiles(juce::File::findFiles, false, "*.sfz");
        files.sort();
        n = renderClips(files, outDir, n, {});
    }
    std::printf("[F64 clips] %d clips in %s\n", n, outDir.getFullPathName().toRawUTF8());
}

// Batch 2 (FreePats, fetched 2026-10-12) is played from its STAGING folder, before
// anything is installed, so Sowily hears it first (F47 precedent). Same phrase, same
// 0 dB track as the orchestra clips above.
// Run: build/Release/unit_tests.exe "[.f64-batch2-clips]"
TEST_CASE("F64 listening clips: FreePats second batch, from staging", "[.f64-batch2-clips]") {
    const auto outDir = juce::File::getSpecialLocation(juce::File::userHomeDirectory)
        .getChildFile("OneDrive/Desktop/Tocco F64 - batch 2 sounds");
    REQUIRE(outDir.createDirectory());
    const auto stage = juce::File::getCurrentWorkingDirectory().getChildFile("tools/f64_content/staging_batch2");
    auto files = stage.findChildFiles(juce::File::findFiles, true, "*.sfz");
    files.sort();
    REQUIRE(files.size() == 8);   // fetch_freepats_batch2.py stages exactly eight packs
    // A sax and a square-wave lead are heard one note at a time, like the winds above.
    const int n = renderClips(files, outDir, 0, {"tenor_sax", "synth_square"});
    std::printf("[F64 clips] %d clips in %s\n", n, outDir.getFullPathName().toRawUTF8());
}

// ---------------------------------------------------------------------------
// F64 (2026-10-13): recordings are decoded several at once. The result must be
// sample-for-sample what reading each file on its own gives -- a threading
// mistake (two workers on one buffer, a buffer filled twice or not at all)
// would show here as a difference, not as a subtly wrong sound later.
// ---------------------------------------------------------------------------
TEST_CASE("F64 s1: decoding recordings side by side gives exactly the files' samples", "[f64][stage1][sfz-play]") {
    const auto sfz = shippedSfz("electric_guitar_distorted", "EGuitarFSBS-dist1 bridge 20220911 (2 takes).sfz");
    if (!sfz.existsAsFile()) { WARN("distorted guitar not installed; skipping"); return; }
    auto engine = std::make_unique<AudioEngine>();
    std::vector<SampledInstrumentSound> sounds; std::string why;
    REQUIRE(engine->validateAndParseSFZ(sfz.getFullPathName().toStdString(), sounds, why));
    REQUIRE(sounds.size() >= 40);   // enough files that several workers each take many
    const auto doc = parseSfzText(sfz.loadFileAsString().toStdString());
    REQUIRE(doc.regions.size() == sounds.size());
    juce::AudioFormatManager formats; formats.registerBasicFormats();
    for (size_t i = 0; i < sounds.size(); i += 7) {   // every 7th: spread across workers
        SfzRegionSettings s; std::set<std::string> unused; std::vector<std::string> warnings; std::string error;
        REQUIRE(readSfzRegionSettings(doc.regions[i].opcodes, doc.defaultPath, s, unused, warnings, error));
        std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(sfz.getParentDirectory().getChildFile(s.sample)));
        REQUIRE(reader != nullptr);
        juce::AudioBuffer<float> direct(sounds[i].buffer->getNumChannels(), static_cast<int>(reader->lengthInSamples));
        reader->read(&direct, 0, direct.getNumSamples(), 0, true, direct.getNumChannels() > 1);
        INFO(s.sample);
        REQUIRE(direct.getNumSamples() == sounds[i].buffer->getNumSamples());
        for (int ch = 0; ch < direct.getNumChannels(); ++ch)
            CHECK(std::memcmp(direct.getReadPointer(ch), sounds[i].buffer->getReadPointer(ch),
                              sizeof(float) * static_cast<size_t>(direct.getNumSamples())) == 0);
    }
}
