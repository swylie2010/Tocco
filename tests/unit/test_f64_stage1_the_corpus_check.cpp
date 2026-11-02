// F64 stage 1, item 3 -- the corpus check: every shipped patch, played by the real
// player, measured the same way.
//
// HOW IT FITS
// -----------
// A "patch" is one assets/presets/*.json file: a sound source (an .sfz recording
// set or the built-in synth) plus the effects and level trim it brings. Each one is
// put on a fresh track through SetTrackInstrumentCommand -- the SAME door the
// instrument menu and the agent use -- and played through OfflineRenderService, so
// the numbers are what a musician hears at the default track (0 dB) and master.
//
// The probe (one song per patch, 120 bpm):
//   * the lowest, middle and highest key the patch plays (kept inside the 88 piano
//     keys, A0..C8 -- several files stretch their end samples to key 0 or 127),
//     each at four velocities (0.2, 0.45, 0.7, 1.0);
//   * every note is held long enough for the patch's own attack to finish and is
//     followed by enough silence for its own release, so a slow pad is judged on
//     its design, not on a one-second poke;
//   * then a loud four-note chord in the middle of the range, held two seconds;
//   * then eight seconds in which nothing is asked to play.
//
// What is checked (spec F64 stage 2, "Automate each patch..."), and why each rule
// has the shape it has -- the first version of this file reported ~500 "defects",
// most of them the RULER's (2026-10-13 notes, section 9):
//   * finite, audible output;
//   * TUNING within +-5 cents, read as the frequency of the note's fundamental
//     (lowest partial). A period/autocorrelation reading was tried first and read
//     every piano 15-22 cents sharp: piano strings' upper partials are stretched,
//     and a period estimate averages them in. The fundamental is what is tuned.
//     Tuning is read on the patch's SOURCE with its effects off, because a chorus
//     or vibrato wobbles pitch on purpose, and only on SUITABLE notes, decided before
//     reading (unsuitableForTuning): not staccato/pizzicato/tremolo, not struck bars,
//     not a key stretched past the end recording;
//   * BALANCE: no side more than 15 dB below the other on any note (a dead side,
//     the stage-1 "piano played left only" bug), and the patch's average lean
//     within 6 dB. Single notes of an orchestral recording lean naturally (a
//     marimba's top bars sit at one end; violins sit left) -- that is not a fault;
//   * RELEASE: after the key is let go and the patch's release has run, the bare
//     instrument (its effects off -- a reverb tail is the effect's design) must have
//     fallen at least 10 dB;
//   * STUCK: eight seconds after the last note, nothing above -70 dBFS -- or, for
//     a long reverb, still falling;
//   * no hard CLIPPING on the loud chord;
//   * VELOCITY: louder playing never 2.5 dB quieter, never a 12 dB leap.
// Non-pitched patches (a drum kit, chiptune percussion) get the energy checks
// only -- a pitch reading for a snare would be a fabricated number.
//
// TWO WAYS TO RUN IT
//   * [.f64-corpus] (hidden): the whole shelf. Writes the technical corpus report
//     tools/f64_content/corpus_report.json, which the loudness trims are taken
//     from (tools/f64_content/apply_corpus_trims.py). Run:
//         build/Release/unit_tests.exe "[.f64-corpus]"
//   * [f64][corpus] (in the suite): one patch per family through the same probe
//     and the same checks, so a player change that breaks a family fails here.
//
// COST (Rule 28): the in-suite case renders 13 patches, ~60-90 s of audio each,
// offline. Measured cost is in the F64 notes. The hidden case is never in the suite.

#include <catch2/catch_test_macros.hpp>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>
#include <juce_dsp/juce_dsp.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "common/SfzDocument.h"
#include "engine/AudioEngine.h"
#include "engine/OfflineRenderService.h"
#include "engine/SfzRegionSettings.h"
#include "state/CommandVocabulary.h"
#include "state/PathUtils.h"
#include "state/StateModels.h"

using namespace MusiqueBox;

namespace {

constexpr int kRate = 44100;
constexpr float kVelocities[] = {0.2f, 0.45f, 0.7f, 1.0f};
constexpr double kChordHoldSec = 2.0, kQuietAfterSec = 8.0;
constexpr int kLowestKey = 21, kHighestKey = 108;   // A0 .. C8, the piano's keys

// --------------------------------------------------------------------------
// Which patches, and what they promise.
// --------------------------------------------------------------------------

struct Patch {
    std::string stem, name, family, type;
    juce::var doc;
    int lowKey{36}, highKey{96};
    std::vector<int> mappedKeys;   // every key some region answers (sfz only)
    int lowestRoot{0}, highestRoot{127};   // the recordings' own pitches (sfz only)
    bool pitched{true};
};

/** Every key the .sfz answers with a sounding region (inside the piano's keys, sorted),
 *  and the lowest and highest pitch any recording was made at. */
void readSfzKeys(const juce::File& sfz, Patch& p) {
    const auto doc = parseSfzText(sfz.loadFileAsString().toStdString());
    std::set<int> keys, roots;
    for (const auto& region : doc.regions) {
        SfzRegionSettings s; std::set<std::string> unused; std::vector<std::string> warnings; std::string error;
        if (!readSfzRegionSettings(region.opcodes, doc.defaultPath, s, unused, warnings, error)) continue;
        if (s.releaseTrigger) continue;   // a key-release click is not a playable key
        for (int k = std::max(s.loKey, kLowestKey); k <= std::min(s.hiKey, kHighestKey); ++k) keys.insert(k);
        roots.insert(s.rootKey);
    }
    p.mappedKeys.assign(keys.begin(), keys.end());
    if (!roots.empty()) { p.lowestRoot = *roots.begin(); p.highestRoot = *roots.rbegin(); }
}

/** A drum kit or a percussion synth has no single pitch to measure. Decided by what
 *  the patch says it is (its family, or its name), never by how it sounds. */
bool isPitched(const Patch& p) {
    if (!p.family.empty()) return true;   // every shelf family is a pitched instrument
    const auto name = juce::String(p.name).toLowerCase();
    return !(name.contains("drum") || name.contains("perc"));
}

Patch readPatch(const juce::File& file) {
    Patch p;
    p.stem = file.getFileNameWithoutExtension().toStdString();
    p.doc = juce::JSON::parse(file);
    p.name = p.doc["name"].toString().toStdString();
    p.family = p.doc["family"].toString().toStdString();
    p.type = p.doc["type"].toString().toStdString();
    if (p.type == "sfz") {
        ProjectState none;
        readSfzKeys(resolveAssetPath(p.doc["sfz_path"].toString().toStdString(), none), p);
        if (!p.mappedKeys.empty()) { p.lowKey = p.mappedKeys.front(); p.highKey = p.mappedKeys.back(); }
    }
    p.pitched = isPitched(p);
    return p;
}

/** Every shipped patch Tocco plays itself. External-plugin presets (type "vst") are
 *  optional and need the plugin installed, so they are skipped by TYPE, never by name. */
std::vector<Patch> shippedPatches() {
    const auto dir = juce::File::getCurrentWorkingDirectory().getChildFile("assets/presets");
    auto files = dir.findChildFiles(juce::File::findFiles, false, "*.json");
    files.sort();
    std::vector<Patch> out;
    for (const auto& f : files) {
        auto p = readPatch(f);
        if (p.type != "vst") out.push_back(std::move(p));
    }
    return out;
}

// --------------------------------------------------------------------------
// The probe song.
// --------------------------------------------------------------------------

struct ProbeNote { int pitch; float velocity; double startSec, holdSec; };

struct Probe {
    std::vector<ProbeNote> notes;
    std::vector<int> chord;
    double chordSec{0}, endSec{0}, releaseSec{0.15};
};

/** A key some region really answers, at fraction f (0..1) of the mapped list. A drum
 *  map has gaps, so "the middle of the range" may be a key with no sound at all. */
int mappedAt(const Patch& p, double f) {
    if (p.mappedKeys.empty()) return p.lowKey + static_cast<int>(std::lround(f * (p.highKey - p.lowKey)));
    return p.mappedKeys[static_cast<size_t>(std::lround(f * (p.mappedKeys.size() - 1)))];
}

/** Up to four keys from the patch's own range, stacked like a big open chord; for a
 *  non-pitched kit, four different mapped sounds hit together. */
std::vector<int> chordFor(const Patch& p, int mid) {
    std::vector<int> keys;
    if (!p.pitched) for (double f : {0.2, 0.4, 0.6, 0.8}) keys.push_back(mappedAt(p, f));
    else for (int step : {0, 4, 7, 12}) keys.push_back(std::min(p.highKey, mid + step));
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
    return keys;
}

/** Hold each note past the patch's own attack+decay, leave room for its own release. */
Probe probeFor(const Patch& p, const Track& track) {
    Probe probe;
    probe.releaseSec = track.synthRelease;
    const double hold = std::clamp(track.synthAttack + track.synthDecay + 0.6, 1.0, 3.0);
    const double gap = std::clamp(track.synthRelease + 1.3, 1.5, 4.0);
    const int keys[] = {mappedAt(p, 0.0), mappedAt(p, 0.5), mappedAt(p, 1.0)};
    double at = 0.5;   // the first half second carries the track settling in, not a note
    for (int pitch : keys)
        for (float v : kVelocities) { probe.notes.push_back({pitch, v, at, hold}); at += hold + gap; }
    probe.chord = chordFor(p, keys[1]);
    probe.chordSec = at;
    probe.endSec = at + kChordHoldSec + kQuietAfterSec;
    return probe;
}

/** The patch on a fresh track, chosen through the instrument menu's own command. */
bool putOnTrack(const Patch& p, ProjectState& song, std::string& why) {
    song.bpm = 120;
    song.projectFilePath = juce::File::getCurrentWorkingDirectory().getChildFile("song.tocco")
                               .getFullPathName().toStdString();
    Track t; t.id = "probe"; t.name = "Probe"; t.type = TrackType::Midi;
    song.tracks = {t};
    SetTrackInstrumentCommand cmd(nullptr, "probe", p.stem);
    const bool ok = cmd.execute(song);
    why = ok ? "" : cmd.getErrorMessage();
    return ok;
}

void addNotes(const Probe& probe, Track& track) {
    Region r; r.id = "probe"; r.type = RegionType::Midi; r.startBeat = 0;
    r.lengthBeats = probe.endSec * 2.0;   // 120 bpm: 2 beats a second
    int n = 0;
    for (const auto& note : probe.notes)
        r.midiNotes.push_back({"n" + std::to_string(n++), note.pitch, note.startSec * 2.0, note.holdSec * 2.0, note.velocity});
    for (int key : probe.chord)
        r.midiNotes.push_back({"c" + std::to_string(n++), key, probe.chordSec * 2.0, kChordHoldSec * 2.0, 1.0f});
    track.regions = {r};
}

juce::AudioBuffer<float> renderSong(const ProjectState& song, double endSec, std::string& error) {
    OfflineRenderParams params; params.startBeat = 0; params.endBeat = endSec * 2.0; params.sampleRate = kRate;
    auto rendered = OfflineRenderService::renderToBuffer(song, params);
    error = rendered.success ? "" : rendered.errorMessage;
    return std::move(rendered.buffer);
}

// --------------------------------------------------------------------------
// Measuring. Independent of Tocco's own analysers, so a fault there cannot
// hide one here.
// --------------------------------------------------------------------------

int frameAt(double sec) { return static_cast<int>(sec * kRate); }

double rmsOf(const juce::AudioBuffer<float>& b, int ch, double from, double to) {
    const int a = std::max(0, frameAt(from)), z = std::min(b.getNumSamples(), frameAt(to));
    return z > a ? b.getRMSLevel(ch, a, z - a) : 0.0;
}

double rmsBoth(const juce::AudioBuffer<float>& b, double from, double to) {
    const double l = rmsOf(b, 0, from, to), r = rmsOf(b, 1, from, to);
    return std::sqrt(0.5 * (l * l + r * r));
}

double peakOf(const juce::AudioBuffer<float>& b, double from, double to) {
    const int a = std::max(0, frameAt(from)), z = std::min(b.getNumSamples(), frameAt(to));
    return z > a ? std::max(b.getMagnitude(0, a, z - a), b.getMagnitude(1, a, z - a)) : 0.0;
}

double dB(double x) { return 20.0 * std::log10(std::max(x, 1e-9)); }

/** Samples at (or past) full scale in a window: the output was chopped flat there. */
int clippedSamples(const juce::AudioBuffer<float>& b, double from, double to) {
    int count = 0;
    for (int ch = 0; ch < 2; ++ch)
        for (int i = std::max(0, frameAt(from)); i < std::min(b.getNumSamples(), frameAt(to)); ++i)
            count += std::abs(b.getSample(ch, i)) >= 0.999f;
    return count;
}

bool allFinite(const juce::AudioBuffer<float>& b) {
    for (int ch = 0; ch < b.getNumChannels(); ++ch)
        for (int i = 0; i < b.getNumSamples(); ++i)
            if (!std::isfinite(b.getSample(ch, i))) return false;
    return true;
}

/** Loudness the way a listener's ear weights it, roughly: the two sides summed,
 *  through the BS.1770 "K" pre-filter (a high shelf around 1.7 kHz and a low cut
 *  around 38 Hz), then the loudest 400 ms window (EBU "momentary"). Used to bring
 *  the shelf to one level, so a sub-bass is not trimmed down for energy no one hears. */
double momentaryLoudnessDb(const juce::AudioBuffer<float>& b, double from, double to) {
    const int a = std::max(0, frameAt(from)), z = std::min(b.getNumSamples(), frameAt(to));
    if (z - a < frameAt(0.4)) return -180.0;
    juce::IIRFilter shelf, lowCut;
    shelf.setCoefficients(juce::IIRCoefficients::makeHighShelf(kRate, 1681.97, 0.7072, juce::Decibels::decibelsToGain(4.0f)));
    lowCut.setCoefficients(juce::IIRCoefficients::makeHighPass(kRate, 38.14, 0.5003));
    std::vector<float> k(static_cast<size_t>(z - a));
    for (int i = a; i < z; ++i) k[static_cast<size_t>(i - a)] = 0.5f * (b.getSample(0, i) + b.getSample(1, i));
    shelf.processSamples(k.data(), static_cast<int>(k.size()));
    lowCut.processSamples(k.data(), static_cast<int>(k.size()));
    double best = 0.0;
    const size_t win = static_cast<size_t>(frameAt(0.4)), hop = static_cast<size_t>(frameAt(0.1));
    for (size_t s = 0; s + win <= k.size(); s += hop) {
        double e = 0; for (size_t i = s; i < s + win; ++i) e += static_cast<double>(k[i]) * k[i];
        best = std::max(best, e / static_cast<double>(win));
    }
    return 10.0 * std::log10(std::max(best, 1e-18));
}

struct PitchReading { bool found{false}; double cents{0}; std::string why; };

/** The frequency of the note's fundamental (its lowest partial), from a Hann-windowed,
 *  zero-padded spectrum of the two sides summed, refined by a parabola through the
 *  peak's log magnitude. Searched within +-60 cents of the expected pitch. "found"
 *  needs a real peak there, no weaker than 35 dB under the loudest partial -- a
 *  low bass or bell whose fundamental is missing is reported, not guessed. */
PitchReading readFundamental(const juce::AudioBuffer<float>& b, double from, double to, double expectedHz) {
    constexpr int order = 17, size = 1 << order;   // 131072 points: 0.34 Hz per bin
    const int a = frameAt(from), n = std::min({b.getNumSamples() - a, frameAt(to) - a, size});
    if (n < frameAt(0.1)) return {false, 0, "window too short"};
    std::vector<float> data(2 * size, 0.0f);
    for (int i = 0; i < n; ++i) {
        const double hann = 0.5 - 0.5 * std::cos(2.0 * juce::MathConstants<double>::pi * i / (n - 1));
        data[static_cast<size_t>(i)] = static_cast<float>(hann * (b.getSample(0, a + i) + b.getSample(1, a + i)));
    }
    juce::dsp::FFT(order).performFrequencyOnlyForwardTransform(data.data());
    const double binHz = static_cast<double>(kRate) / size;
    auto mag = [&](int bin) { return std::log(std::max(1e-12, static_cast<double>(data[static_cast<size_t>(bin)]))); };
    const int lo = static_cast<int>(expectedHz * std::pow(2.0, -0.6 / 12) / binHz);
    const int hi = static_cast<int>(expectedHz * std::pow(2.0, 0.6 / 12) / binHz) + 1;
    int best = lo;
    for (int i = lo; i <= hi; ++i) if (mag(i) > mag(best)) best = i;
    double loudest = -1e9;
    for (int i = 2; i < std::min(size / 2, static_cast<int>(8000.0 / binHz)); ++i) loudest = std::max(loudest, mag(i));
    if (best == lo || best == hi) return {false, 0, "no peak at the fundamental"};
    if ((mag(best) - loudest) * 20.0 / std::log(10.0) < -35.0) return {false, 0, "fundamental too weak to read"};
    const double l = mag(best - 1), m = mag(best), r = mag(best + 1);
    const double hz = (best + 0.5 * (l - r) / (l - 2 * m + r)) * binHz;
    return {true, 1200.0 * std::log2(hz / expectedHz), ""};
}

/** Why a note is NOT a suitable window for the +-5 cent rule (spec: "expected tuning
 *  ... on suitable sustained windows"), or "" when it is. Decided by what the patch
 *  and key ARE, before any reading -- never by whether the reading came out well:
 *    * a short articulation (staccato, spiccato, pizzicato) is mostly attack, and
 *      tremolo is moving by design;
 *    * a struck bar, plate or drum (tuned percussion) rings with inharmonic partials;
 *    * a key more than two semitones beyond the highest or lowest recording is the
 *      recording stretched -- its tuning is the recording's, read at its own key. */
std::string unsuitableForTuning(const Patch& p, int key) {
    const auto name = juce::String(p.name).toLowerCase();
    for (const char* shortNote : {"pizz", "stac", "spic", "trem"})
        if (name.contains(shortNote)) return "not a sustained window (short or moving articulation)";
    if (p.family == "tuned_percussion") return "not a sustained window (struck bar or drum: inharmonic)";
    if (key < p.lowestRoot - 2 || key > p.highestRoot + 2) return "not a recorded pitch (stretched past the end recording)";
    return {};
}

/** Where to read a pitch: the held body of a sustained note; the first ring of a
 *  struck or plucked one, which has mostly decayed after half a second. */
std::pair<double, double> pitchWindow(const Patch& p, const ProbeNote& n) {
    static const std::set<std::string> struck = {"piano", "electric_piano", "plucked_strings",
        "electric_guitar", "bass", "tuned_percussion"};
    const bool pluckedName = juce::String(p.name).containsIgnoreCase("pizz")
                          || juce::String(p.name).containsIgnoreCase("stac")
                          || juce::String(p.name).containsIgnoreCase("spic");
    if (struck.count(p.family) || pluckedName) return {0.05, 0.40};
    return {0.30, std::max(0.8, n.holdSec - 0.1)};
}

// --------------------------------------------------------------------------
// One patch, measured.
// --------------------------------------------------------------------------

struct NoteResult {
    ProbeNote note;
    double rmsDb{-180}, peakDb{-180}, sideDiffDb{0}, releaseDropDb{0};
    PitchReading pitch;
};

struct PatchResult {
    Patch patch;
    std::string refusal;                 // the command or the loader said no
    bool finite{true}, tunedDry{false};
    float trimDb{0};
    std::vector<NoteResult> notes;
    double chordLoudnessDb{-180}, chordPeakDb{-180}, quietLastDb{-180}, quietBeforeDb{-180};
    int chordClipped{0};
    std::vector<std::string> defects;    // sentences, each naming what failed
};

/** Level, peak and balance from the patch as heard; the release from the bare
 *  instrument (`dry`, effects off) -- a hall reverb ringing on after the key is let
 *  go is the effect's design, not a note that failed to stop. */
NoteResult measureNote(const juce::AudioBuffer<float>& audio, const juce::AudioBuffer<float>& dry,
                       const Probe& probe, const ProbeNote& n) {
    NoteResult out; out.note = n;
    const double off = n.startSec + n.holdSec;
    out.rmsDb = dB(rmsBoth(audio, n.startSec + 0.02, off - 0.05));
    out.peakDb = dB(peakOf(audio, n.startSec, off));
    out.sideDiffDb = dB(rmsOf(audio, 0, n.startSec, off)) - dB(rmsOf(audio, 1, n.startSec, off));
    const double tail = off + probe.releaseSec + 0.3;
    out.releaseDropDb = dB(rmsBoth(dry, n.startSec + 0.02, off - 0.05)) - dB(rmsBoth(dry, tail, tail + 0.6));
    return out;
}

void readPitches(PatchResult& r, const juce::AudioBuffer<float>& dry) {
    for (auto& n : r.notes) {
        if (const auto why = unsuitableForTuning(r.patch, n.note.pitch); !why.empty()) { n.pitch = {false, 0, why}; continue; }
        const auto [from, to] = pitchWindow(r.patch, n.note);
        const double hz = 440.0 * std::pow(2.0, (n.note.pitch - 69) / 12.0);
        n.pitch = readFundamental(dry, n.note.startSec + from, n.note.startSec + to, hz);
    }
}

/** Engine-level refusal check: the same loader the live engine uses must accept the
 *  file, or the render would play the fallback synth under the patch's name. */
std::string loaderRefusal(const Patch& p, AudioEngine& engine) {
    if (p.type != "sfz") return "";
    ProjectState none;
    const auto sfz = resolveAssetPath(p.doc["sfz_path"].toString().toStdString(), none);
    std::vector<SampledInstrumentSound> sounds; std::string why;
    return engine.validateAndParseSFZ(sfz.getFullPathName().toStdString(), sounds, why) ? "" : why;
}

/** The same song with the patch's own effects taken off: the bare source, for tuning. */
ProjectState withoutPatchEffects(ProjectState song) {
    auto& fx = song.tracks[0].inserts;
    fx.erase(std::remove_if(fx.begin(), fx.end(), [](const InsertEffect& e) { return !e.ownerPatch.empty(); }), fx.end());
    return song;
}

void measureChordAndEnd(PatchResult& r, const juce::AudioBuffer<float>& audio, const Probe& probe) {
    r.chordLoudnessDb = momentaryLoudnessDb(audio, probe.chordSec, probe.chordSec + kChordHoldSec);
    r.chordPeakDb = dB(peakOf(audio, probe.chordSec, probe.chordSec + kChordHoldSec + 1.0));
    r.chordClipped = clippedSamples(audio, probe.chordSec, probe.endSec);
    r.quietLastDb = dB(rmsBoth(audio, probe.endSec - 1.0, probe.endSec));
    r.quietBeforeDb = dB(rmsBoth(audio, probe.endSec - 2.0, probe.endSec - 1.0));
}

void judge(PatchResult& r);

PatchResult measurePatch(const Patch& p, AudioEngine& engine) {
    PatchResult r; r.patch = p;
    r.refusal = loaderRefusal(p, engine);
    ProjectState song; std::string why;
    if (r.refusal.empty() && !putOnTrack(p, song, why)) r.refusal = why;
    if (!r.refusal.empty()) { r.defects.push_back("refused: " + r.refusal); return r; }
    r.trimDb = song.tracks[0].patchTrimDb;
    const auto probe = probeFor(p, song.tracks[0]);
    addNotes(probe, song.tracks[0]);
    const auto audio = renderSong(song, probe.endSec, why);
    if (!why.empty()) { r.defects.push_back("render failed: " + why); return r; }
    r.finite = allFinite(audio);
    const auto drySong = withoutPatchEffects(song);
    r.tunedDry = drySong.tracks[0].inserts.size() != song.tracks[0].inserts.size();
    const auto dry = r.tunedDry ? renderSong(drySong, probe.chordSec, why) : audio;
    for (const auto& n : probe.notes) r.notes.push_back(measureNote(audio, dry, probe, n));
    measureChordAndEnd(r, audio, probe);
    if (p.pitched) readPitches(r, dry);
    judge(r);
    return r;
}

// --------------------------------------------------------------------------
// The rules. Each failure becomes a sentence in the report AND a failed check.
// --------------------------------------------------------------------------

constexpr double kAudibleDb = -60.0;       // quieter than this at 0 dB track = a dead note
constexpr double kTuningCents = 5.0;       // spec F64
constexpr double kDeadSideDb = 15.0;       // one side this far under the other = a dead side
constexpr double kLeanDb = 6.0;            // the whole patch leaning this far = a broken file
constexpr double kReleaseDropDb = 10.0;    // a let-go note must fall at least this far
constexpr double kStuckDb = -70.0;         // louder than this 7-8 s after the end ...
constexpr double kStillFallingDb = 3.0;    // ... is stuck unless still falling this fast per second
constexpr double kQuieterStepDb = -2.5;    // louder playing may never be this much quieter
constexpr double kJumpStepDb = 12.0;       // nor jump by 4x between neighbouring velocities

std::string noteLabel(const ProbeNote& n) {
    return "key " + std::to_string(n.pitch) + " vel " + juce::String(n.velocity, 2).toStdString();
}

std::string num(double x) { return juce::String(x, 1).toStdString(); }

void judgeNote(PatchResult& r, const NoteResult& n) {
    const auto at = noteLabel(n.note);
    if (n.rmsDb < kAudibleDb) { r.defects.push_back(at + ": silent (" + num(n.rmsDb) + " dBFS)"); return; }
    if (std::abs(n.sideDiffDb) > kDeadSideDb) r.defects.push_back(at + ": one side " + num(std::abs(n.sideDiffDb)) + " dB under the other");
    if (n.releaseDropDb < kReleaseDropDb) r.defects.push_back(at + ": only " + num(n.releaseDropDb) + " dB quieter after its release");
    if (n.pitch.found && std::abs(n.pitch.cents) > kTuningCents) r.defects.push_back(at + ": out of tune by " + num(n.pitch.cents) + " cents");
}

/** Louder velocities, same key: never notably quieter, never a 12 dB leap. */
void judgeVelocities(PatchResult& r) {
    const size_t perKey = std::size(kVelocities);
    for (size_t k = 0; k + perKey <= r.notes.size(); k += perKey)
        for (size_t i = k + 1; i < k + perKey; ++i) {
            const double step = r.notes[i].rmsDb - r.notes[i - 1].rmsDb;
            const auto at = noteLabel(r.notes[i].note);
            if (step < kQuieterStepDb) r.defects.push_back(at + ": " + num(-step) + " dB QUIETER than the softer note before it");
            if (step > kJumpStepDb) r.defects.push_back(at + ": jumps " + num(step) + " dB over the softer note before it");
        }
}

void judgeWhole(PatchResult& r) {
    double lean = 0; for (const auto& n : r.notes) lean += n.sideDiffDb;
    lean /= std::max<size_t>(1, r.notes.size());
    if (std::abs(lean) > kLeanDb) r.defects.push_back("leans " + num(lean) + " dB to one side on average");
    if (r.chordClipped > 0) r.defects.push_back("loud chord clips (" + std::to_string(r.chordClipped) + " samples at full scale)");
    const bool falling = r.quietBeforeDb - r.quietLastDb >= kStillFallingDb;
    if (r.quietLastDb > kStuckDb && !falling)
        r.defects.push_back("still sounding 7-8 s after the last note (" + num(r.quietLastDb) + " dBFS) and not fading: stuck");
}

void judge(PatchResult& r) {
    if (!r.finite) r.defects.push_back("output holds a non-finite sample");
    for (const auto& n : r.notes) judgeNote(r, n);
    judgeVelocities(r);
    judgeWhole(r);
}

// --------------------------------------------------------------------------
// The report.
// --------------------------------------------------------------------------

juce::var noteJson(const NoteResult& n) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("key", n.note.pitch); o->setProperty("velocity", n.note.velocity);
    o->setProperty("rms_db", n.rmsDb); o->setProperty("peak_db", n.peakDb);
    o->setProperty("sides_db", n.sideDiffDb); o->setProperty("release_drop_db", n.releaseDropDb);
    if (n.pitch.found) o->setProperty("cents", n.pitch.cents);
    else if (!n.pitch.why.empty()) o->setProperty("pitch", juce::String(n.pitch.why));
    return juce::var(o.get());
}

juce::String fileHash(const Patch& p) {
    const auto f = juce::File::getCurrentWorkingDirectory().getChildFile("assets/presets").getChildFile(p.stem + ".json");
    // The parsed content, not the bytes: a line-ending change (git does those) is not an edit.
    juce::String fingerprint = juce::JSON::toString(juce::JSON::parse(f), true);
    // And the instrument file it plays: the trims were measured from it, so a rebalanced
    // .sfz makes the report stale too (independent review finding 5). Its lines are
    // joined one way for the same line-ending reason. Samples are not hashed (1 GB);
    // their names and settings are in the .sfz text.
    if (p.type == "sfz") {
        juce::StringArray lines;
        ProjectState none;
        resolveAssetPath(p.doc["sfz_path"].toString().toStdString(), none).readLines(lines);
        fingerprint += lines.joinIntoString("\n");
    }
    return juce::String::toHexString(fingerprint.hashCode64());
}

juce::var patchJson(const PatchResult& r) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("file", juce::String(r.patch.stem) + ".json");
    o->setProperty("name", juce::String(r.patch.name));
    o->setProperty("family", juce::String(r.patch.family));
    o->setProperty("pitched", r.patch.pitched); o->setProperty("tuned_without_effects", r.tunedDry);
    o->setProperty("range_probed", juce::Array<juce::var>{r.patch.lowKey, r.patch.highKey});
    o->setProperty("trim_db_applied", r.trimDb);
    o->setProperty("chord_loudness_db", r.chordLoudnessDb); o->setProperty("chord_peak_db", r.chordPeakDb);
    o->setProperty("chord_clipped_samples", r.chordClipped); o->setProperty("quiet_last_second_db", r.quietLastDb);
    juce::Array<juce::var> notes, defects;
    for (const auto& n : r.notes) notes.add(noteJson(n));
    for (const auto& d : r.defects) defects.add(juce::String(d));
    o->setProperty("notes", notes); o->setProperty("defects", defects);
    o->setProperty("preset_hash", fileHash(r.patch));
    return juce::var(o.get());
}

/** The one patch per family the in-suite case plays: the first file of each family
 *  in name order that is a recording (or, for the synth families, a synth), plus
 *  the drum kit for the non-pitched path. Chosen by rule, not by ear. */
std::vector<Patch> onePerFamily(const std::vector<Patch>& all) {
    std::map<std::string, Patch> pick;
    for (const auto& p : all) {
        const auto key = p.family.empty() ? (p.pitched ? "" : "nonpitched") : p.family;
        const bool fits = p.type == "sfz" || p.family.rfind("synth", 0) == 0;
        if (!key.empty() && fits && pick.count(key) == 0) pick[key] = p;
    }
    std::vector<Patch> out;
    for (auto& [family, p] : pick) out.push_back(p);
    return out;
}

juce::var reportOf(const juce::Array<juce::var>& rows) {
    juce::DynamicObject::Ptr report = new juce::DynamicObject();
    report->setProperty("schema", "tocco.f64.corpus_report/1");
    report->setProperty("generated_by", "tests/unit/test_f64_stage1_the_corpus_check.cpp [.f64-corpus]");
    report->setProperty("generated_at", juce::Time::getCurrentTime().toISO8601(true));
    report->setProperty("patches", rows);
    return juce::var(report.get());
}

} // namespace

TEST_CASE("F64 corpus check: the whole shelf, measured, written to the report", "[.f64-corpus]") {
    auto engine = std::make_unique<AudioEngine>();   // heaped: ~560 KB
    const auto patches = shippedPatches();
    REQUIRE(patches.size() >= 100);
    juce::Array<juce::var> rows;
    int withDefects = 0;
    for (const auto& p : patches) {
        const auto r = measurePatch(p, *engine);
        rows.add(patchJson(r));
        withDefects += !r.defects.empty();
        std::printf("[F64 corpus] %-28s loudness %6.1f  peak %6.1f  %zu defect(s)\n",
                    p.name.c_str(), r.chordLoudnessDb, r.chordPeakDb, r.defects.size());
        for (const auto& d : r.defects) std::printf("               - %s\n", d.c_str());
    }
    const auto out = juce::File::getCurrentWorkingDirectory().getChildFile("tools/f64_content/corpus_report.json");
    REQUIRE(out.replaceWithText(juce::JSON::toString(reportOf(rows), false) + "\n"));
    std::printf("[F64 corpus] %d patches, %d with defects -> %s\n", rows.size(), withDefects, out.getFullPathName().toRawUTF8());
}

TEST_CASE("F64 corpus check: the ruler reads a pure tone right, and reads a wrong one as wrong",
          "[f64][corpus]") {
    // The instrument is proven before it is trusted: a sine at 440 Hz reads ~0 cents,
    // the same sine 10 cents sharp reads ~+10, and a buffer with no tone finds nothing.
    juce::AudioBuffer<float> tone(2, kRate);
    for (const double sharp : {0.0, 10.0}) {
        const double hz = 440.0 * std::pow(2.0, sharp / 1200.0);
        for (int i = 0; i < kRate; ++i)
            for (int ch = 0; ch < 2; ++ch) tone.setSample(ch, i, 0.3f * static_cast<float>(std::sin(2 * juce::MathConstants<double>::pi * hz * i / kRate)));
        const auto read = readFundamental(tone, 0.1, 0.6, 440.0);
        REQUIRE(read.found);
        CHECK(std::abs(read.cents - sharp) < 0.5);
    }
    tone.clear();
    CHECK_FALSE(readFundamental(tone, 0.1, 0.6, 440.0).found);
}

namespace {

/** RECORDED DEFECTS, not exemptions (2026-10-13 corpus report): patches whose
 *  recordings measure more than 5 cents off on a SUITABLE note -- the fundamental of
 *  a sustained, recorded pitch, read with effects off. Mostly the lowest or highest
 *  recording of an instrument (a real piano's top C is stretch-tuned sharp: +14 to
 *  +34 cents here), plus a few middle notes (accordion -25 at key 65, nylon guitar
 *  +18 at key 59). NOT retuned: changing a recording's tuning by machine, without
 *  anyone listening, could put a correct note out -- "may miss, never damage". For
 *  Sowily's ear first (F64 notes section 9). A listed patch may fail ONLY on tuning;
 *  anything else it does wrong still fails. A fix that clears a name fails the
 *  report-currency case below until the name is removed here. */
const std::set<std::string>& knownRecordingTuning() {
    static const std::set<std::string> names = {
        "Bright Grand", "Bright Upright", "Button Accordion", "Chapel Organ", "Chorus Clean Guitar",
        "Clarinet", "Classical Guitar Room", "Concert Hall Piano", "Concert Harp", "Crunch Rhythm Guitar",
        "Distorted Guitar", "Electric Guitar Clean", "Felt Piano", "Finger Bass", "Fingerpicked Amp",
        "French Horn", "Grand Piano", "Harp in a Hall", "High-Gain Guitar", "Jazz Guitar", "Lead Guitar", "Musette Accordion",
        "Muted Trumpet", "Oboe", "Pipe Organ Soft", "Punchy Finger Bass", "Solo Violin",
        "Spanish Classical Guitar", "Sweep Pad", "Trumpet", "Tuba", "Upright Jazz Bass", "Upright Piano",
        "Viola Section", "Violin Section"};
    return names;
}

bool isTuningReading(const std::string& defect) { return defect.find(": out of tune by ") != std::string::npos; }

} // namespace

TEST_CASE("F64 corpus check: one patch per family passes every check", "[f64][corpus]") {
    auto engine = std::make_unique<AudioEngine>();
    const auto picks = onePerFamily(shippedPatches());
    REQUIRE(picks.size() >= 13);   // the twelve shelf families, plus the drum kit
    for (const auto& p : picks) {
        const auto r = measurePatch(p, *engine);
        INFO(p.name << " (" << p.stem << ".json)");
        for (const auto& d : r.defects) UNSCOPED_INFO(d);
        const bool recordedTuning = knownRecordingTuning().count(p.name) > 0;
        for (const auto& d : r.defects) CHECK((recordedTuning && isTuningReading(d)));
        CHECK(r.notes.size() == 12);
    }
}

TEST_CASE("F64 corpus check: the recorded tuning defects are exactly the ones the report finds",
          "[f64][corpus]") {
    // Keeps the list above honest both ways: no new out-of-tune patch slips in
    // unlisted, and a patch that is fixed must leave the list.
    const juce::var report = juce::JSON::parse(juce::File::getCurrentWorkingDirectory().getChildFile("tools/f64_content/corpus_report.json"));
    REQUIRE(report["patches"].isArray());
    std::set<std::string> found;
    for (const auto& row : *report["patches"].getArray())
        if (const auto* defects = row["defects"].getArray())
            for (const auto& d : *defects)
                if (isTuningReading(d.toString().toStdString())) found.insert(row["name"].toString().toStdString());
    CHECK(found == knownRecordingTuning());
}

TEST_CASE("F64 corpus check: the report on disk was made from the presets as they are now",
          "[f64][corpus]") {
    // The loudness trims are copied out of this report. A preset edited, added or
    // removed after the last full run makes the report stale -- rerun [.f64-corpus].
    const auto file = juce::File::getCurrentWorkingDirectory().getChildFile("tools/f64_content/corpus_report.json");
    REQUIRE(file.existsAsFile());
    const juce::var report = juce::JSON::parse(file);
    const auto* rows = report["patches"].getArray();
    REQUIRE(rows != nullptr);
    std::map<std::string, juce::String> hashes;
    for (const auto& row : *rows) hashes[row["file"].toString().toStdString()] = row["preset_hash"].toString();
    for (const auto& p : shippedPatches()) {
        INFO(p.stem << ".json is not in the corpus report as it is now -- rerun \"[.f64-corpus]\"");
        CHECK(hashes[p.stem + ".json"] == fileHash(p));
    }
    CHECK(hashes.size() == shippedPatches().size());
}
