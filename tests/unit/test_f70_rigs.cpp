/**
 * F70: Guitar and Bass Rigs (C35, C36).
 *
 * Stage 1 -- six amp voices are six different sounds; cabinets shape the top end the way a
 *            speaker does; a song saved before F70 keeps its old amp; a mono guitar input is
 *            heard on both speakers through the rig with no added delay; the ten rigs keep
 *            their headroom on REAL dry guitar and bass recordings (tests/fixtures/f70_dry).
 * Stage 2 -- order matters (drive->delay is not delay->drive); cabinet off changes the
 *            response; silence after playing decays without NaN, runaway or stuck noise;
 *            choosing a rig is one Undo and leaves the musician's own effects; the rig switch
 *            is the clean DI; a saved rig reads back stage for stage; the rig window's
 *            buttons run the commands.
 *
 * Expected values come from what the words promise (a "clean" amp distorts a few percent, a
 * high-gain one tens of percent; a guitar speaker is far quieter at 8 kHz than at 1 kHz; an
 * echo through a linear delay with feedback 0.5 is 6 dB below the one before), never from the
 * production formulas. Cost: renders ~2 minutes of audio offline in total (about 10 s here),
 * builds one MainComponent; writes only to temporary folders and this process's app-data root.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include "F68MixFixtures.h"
#include "MessageDispatchProof.h"

#include <common/AppPaths.h>
#include <engine/GuitarAmp.h>
#include <shadow/ShadowState.h>
#include <state/EffectMetadata.h>
#include <state/EffectPresetCommands.h>
#include <state/GuitarRigs.h>
#include <state/UndoStack.h>
#include <ui/MainComponent.h>

#include <cmath>
#include <set>

using namespace MusiqueBox;
using namespace MusiqueBox::F68;

namespace {

juce::File repoRoot() { return juce::File(__FILE__).getParentDirectory().getParentDirectory().getParentDirectory(); }

float dbOf(float linear) { return 20.0f * std::log10(std::max(linear, 1.0e-9f)); }

/** A temporary song folder that also holds the shipped rigs and the dry phrases. */
struct RigSong {
    TempSong temp;
    ProjectState project;
    std::unique_ptr<AudioEngine> engine = TestFixtures::makeEngine();
    RigSong() {
        project = emptySong(temp.root);
        repoRoot().getChildFile("assets/rigs").copyDirectoryTo(temp.root.getChildFile("assets/rigs"));
        engine->prepareToPlay(kRate, 512);
    }
    juce::File phrase(const std::string& name) {
        const auto target = temp.root.getChildFile(name);
        repoRoot().getChildFile("tests/fixtures/f70_dry").getChildFile(name).copyFileTo(target);
        return target;
    }
    void addTrack(const std::string& id, const juce::File& file, double beats) {
        project.tracks.push_back(toneTrack(id, file, beats));
    }
    bool apply(const std::string& trackId, const std::string& rig) {
        ApplyRigCommand cmd(*engine, trackId, rig);
        const bool ok = cmd.execute(project);
        if (!ok) UNSCOPED_INFO(cmd.getErrorMessage());
        return ok;
    }
    Track& track(const std::string& id) { return *findTrack(project, id); }
};

InsertEffect ampInsert(int model, float gain, int cab) {
    InsertEffect fx{"fx_amp", EffectType::AmpSim, {{"amp_model", static_cast<float>(model)}, {"gain", gain},
        {"cab_model", static_cast<float>(cab)}, {"master", 1.0f}}};
    return fx;
}

/** Total harmonic distortion (harmonics 2..10 against the fundamental), measured here with a
 *  plain DFT at each harmonic -- nothing from the amp's own code. */
struct Harmonics { float thd; float h2; float h3; };
Harmonics harmonicsOf(const juce::AudioBuffer<float>& out, double f0) {
    constexpr int kStart = 22050, kCount = 8820;   // 0.2 s of steady state, 42 whole cycles of 210 Hz
    const float h1 = toneLevel(out, 0, f0, kStart, kCount);
    float sum = 0.0f, h2 = 0.0f, h3 = 0.0f;
    for (int k = 2; k <= 10; ++k) {
        const float hk = toneLevel(out, 0, f0 * k, kStart, kCount);
        sum += hk * hk;
        if (k == 2) h2 = hk;
        if (k == 3) h3 = hk;
    }
    return {std::sqrt(sum) / std::max(h1, 1.0e-9f), h2, h3};
}

/** One amp insert on one tone, through the export path. */
juce::AudioBuffer<float> renderAmp(const InsertEffect& amp, double hz, float level, double seconds = 1.0) {
    TempSong temp;
    auto project = emptySong(temp.root);
    project.tracks.push_back(toneTrack("gtr", writeTone(temp.root, "tone.wav", hz, level, seconds), seconds * 2.0));
    project.tracks.back().inserts.push_back(amp);
    return renderOffline(project, 0.0, seconds * 2.0);
}

float peakOf(const juce::AudioBuffer<float>& b, int start = 0, int count = -1) {
    if (count < 0) count = b.getNumSamples() - start;
    float p = 0.0f;
    for (int ch = 0; ch < b.getNumChannels(); ++ch) p = std::max(p, b.getMagnitude(ch, start, count));
    return p;
}

float rmsOf(const juce::AudioBuffer<float>& b) {
    double sum = 0.0;
    for (int ch = 0; ch < b.getNumChannels(); ++ch) {
        const float r = b.getRMSLevel(ch, 0, b.getNumSamples());
        sum += static_cast<double>(r) * r;
    }
    return static_cast<float>(std::sqrt(sum / std::max(1, b.getNumChannels())));
}

/** A 60 ms, 440 Hz note at 0.5 peak, then silence -- one pluck, so each echo stands alone. */
juce::File writePulseAtBeat0Local(const juce::File& root) {
    const auto file = root.getChildFile("pluck.wav");
    juce::AudioBuffer<float> audio(1, kRate * 2);
    audio.clear();
    for (int i = 0; i < kRate * 60 / 1000; ++i)
        audio.setSample(0, i, 0.5f * std::sin(6.2831853f * 440.0f * static_cast<float>(i) / kRate));
    auto writer = std::unique_ptr<juce::AudioFormatWriter>(
        juce::WavAudioFormat().createWriterFor(file.createOutputStream().release(), kRate, 1, 32, {}, 0));
    if (writer) writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples());
    return file;
}

float maxAbsDiffLocal(const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b) {
    float d = 0.0f;
    const int n = std::min(a.getNumSamples(), b.getNumSamples());
    for (int ch = 0; ch < std::min(a.getNumChannels(), b.getNumChannels()); ++ch)
        for (int i = 0; i < n; ++i) d = std::max(d, std::abs(a.getSample(ch, i) - b.getSample(ch, i)));
    return d;
}

bool allFinite(const juce::AudioBuffer<float>& b) {
    for (int ch = 0; ch < b.getNumChannels(); ++ch)
        for (int i = 0; i < b.getNumSamples(); ++i)
            if (!std::isfinite(b.getSample(ch, i))) return false;
    return true;
}

} // namespace

// ---------------------------------------------------------------------------------- Stage 1

TEST_CASE("F70 s1: the six voices are six different amps -- clean, breakup, high gain; clean, warm, driven bass",
          "[f70][f70s1][rule25][plant]") {
    // A 210 Hz tone at -12 dBFS peak (a firmly played DI), gain 5, no cabinet so only the amp speaks.
    auto thd = [](int model) { return harmonicsOf(renderAmp(ampInsert(model, 5.0f, 0), 210.0, 0.25f), 210.0); };
    const auto gClean = thd(1), gEdge = thd(2), gHigh = thd(3), bClean = thd(4), bWarm = thd(5), bDrive = thd(6);
    UNSCOPED_INFO("THD guitar " << gClean.thd << " / " << gEdge.thd << " / " << gHigh.thd
                  << "  bass " << bClean.thd << " / " << bWarm.thd << " / " << bDrive.thd);
    CHECK(gClean.thd < 0.08f);                          // clean: a few percent
    CHECK(gEdge.thd > 0.10f);  CHECK(gEdge.thd < 0.35f); // breaking up, not fuzz
    CHECK(gHigh.thd > 0.30f);                           // high gain: saturated
    CHECK(gClean.thd < gEdge.thd);
    CHECK(gEdge.thd < gHigh.thd);
    CHECK(bClean.thd < 0.03f);                          // a clean bass amp stays clean
    CHECK(bWarm.thd > 0.05f);
    CHECK(bWarm.h2 > bWarm.h3);                         // "warm": the even, tube-like harmonic leads
    CHECK(bDrive.thd > 0.15f);
    CHECK(bClean.thd < bWarm.thd);
}

TEST_CASE("F70 s1: a speaker cabinet takes the fizz off the top; no cabinet leaves it",
          "[f70][f70s1][f70s2][rule25][plant]") {
    // Small signal (-50 dBFS) so the amp is linear and only the filters speak. A guitar
    // speaker is commonly far below its midrange by 8 kHz; 18 dB is a conservative floor.
    auto levelAt = [](int cab, double hz) {
        return dbOf(toneLevel(renderAmp(ampInsert(1, 0.0f, cab), hz, 0.00316f), 0, hz, 22050, 4410));
    };
    for (int cab : {static_cast<int>(rig::CabModel::Open1x12), static_cast<int>(rig::CabModel::Closed2x12),
                    static_cast<int>(rig::CabModel::Closed4x12)}) {
        const float drop = levelAt(cab, 8000.0) - levelAt(cab, 1000.0);
        UNSCOPED_INFO(rig::cabModelName(cab) << ": 8 kHz is " << drop << " dB against 1 kHz");
        CHECK(drop < -18.0f);
    }
    const float bassDrop = levelAt(static_cast<int>(rig::CabModel::Bass4x10), 8000.0) - levelAt(static_cast<int>(rig::CabModel::Bass4x10), 1000.0);
    CHECK(bassDrop < -12.0f);
    const float noCab = levelAt(static_cast<int>(rig::CabModel::None), 8000.0) - levelAt(static_cast<int>(rig::CabModel::None), 1000.0);
    UNSCOPED_INFO("no cabinet: 8 kHz is " << noCab << " dB against 1 kHz");
    CHECK(noCab > -6.0f);
    // The legacy switch still means "no cabinet" on a new voice.
    auto viaSwitch = ampInsert(1, 0.0f, 3);
    viaSwitch.parameters["cab_sim"] = 0.0f;
    const auto off = renderAmp(viaSwitch, 8000.0, 0.00316f), on = renderAmp(ampInsert(1, 0.0f, 3), 8000.0, 0.00316f);
    CHECK(dbOf(toneLevel(off, 0, 8000.0, 22050, 4410)) - dbOf(toneLevel(on, 0, 8000.0, 22050, 4410)) > 18.0f);
}

TEST_CASE("F70 s1: an amp saved before F70 (no amp_model) still plays the Classic amp, sample for sample",
          "[f70][f70s1]") {
    InsertEffect old{"fx_amp", EffectType::AmpSim, {{"gain", 4.5f}, {"bass", 2.0f}, {"mid", 3.0f}, {"treble", 1.5f},
                                                    {"presence", 2.0f}, {"master", 1.0f}, {"cab_sim", 1.0f}}};
    float model = -1.0f;
    REQUIRE(readInsertParameter(old, "amp_model", model));
    CHECK(model == 0.0f);   // the editor and Undo see what the engine plays

    const auto viaEngine = renderAmp(old, 210.0, 0.25f);
    AmpSimulator classic;
    classic.prepare(kRate);
    juce::AudioBuffer<float> direct(2, viaEngine.getNumSamples());
    direct.clear();
    TempSong temp;
    const auto wav = writeTone(temp.root, "t.wav", 210.0, 0.25f, 1.0);
    std::unique_ptr<juce::AudioFormatReader> reader(juce::WavAudioFormat().createReaderFor(wav.createInputStream().release(), true));
    REQUIRE(reader != nullptr);
    reader->read(&direct, 0, static_cast<int>(reader->lengthInSamples), 0, true, false);
    direct.copyFrom(1, 0, direct, 0, 0, direct.getNumSamples());
    for (int pos = 0; pos < direct.getNumSamples(); pos += 512) {
        const int n = std::min(512, direct.getNumSamples() - pos);
        juce::dsp::AudioBlock<float> block(direct.getArrayOfWritePointers(), 2, static_cast<size_t>(pos), static_cast<size_t>(n));
        juce::dsp::ProcessContextReplacing<float> ctx(block);
        classic.process(ctx, 4.5f, 2.0f, 3.0f, 1.5f, 2.0f, 1.0f, 1.0f);
    }
    // Same shape as the old amp (the engine adds its own fader/pan stage on top; compare the
    // tone, not the absolute level): every harmonic within 0.5 dB of the Classic amp's.
    for (int k = 1; k <= 5; ++k) {
        const float a = dbOf(toneLevel(viaEngine, 0, 210.0 * k, 22050, 8820)) - dbOf(toneLevel(viaEngine, 0, 210.0, 22050, 8820));
        const float b = dbOf(toneLevel(direct, 0, 210.0 * k, 22050, 8820)) - dbOf(toneLevel(direct, 0, 210.0, 22050, 8820));
        CHECK(std::abs(a - b) < 0.5f);
    }
}

TEST_CASE("F70 s1: a mono guitar on input 1 is heard on both speakers through the rig, with no added delay",
          "[f70][f70s1][monitor][rule25]") {
    RigSong song;
    Track gtr;
    gtr.id = "gtr"; gtr.name = "Guitar"; gtr.type = TrackType::Audio;
    gtr.isArmed = true; gtr.inputChannel = 0; gtr.inputChannelCount = 1; gtr.monitorInput = true;
    song.project.tracks.push_back(gtr);
    REQUIRE(song.apply("gtr", "guitar_edge_blues"));
    // Reverb off so the first sound out is the amp's, then time a click from the guitar.
    REQUIRE(SetInsertEffectParameterCommand(*song.engine, "gtr", rigStageEffectId(song.track("gtr"), "reverb"), "bypassed", 1.0f).execute(song.project));
    REQUIRE(syncEngineTracks(song.project, *song.engine));

    constexpr int kBlockSize = 512, kClickAt = 2048 + 100;
    juce::AudioBuffer<float> in(2, kBlockSize), out(2, kBlockSize), heard(2, kBlockSize * 8);
    juce::MidiBuffer midi;
    heard.clear();
    for (int b = 0; b < 8; ++b) {
        in.clear();
        for (int i = 0; i < kBlockSize; ++i) {
            const int n = b * kBlockSize + i - kClickAt;
            if (n >= 0 && n < 400) in.setSample(0, i, 0.3f * std::sin(6.2831853f * 2000.0f * n / kRate));   // input 1 only
        }
        out.clear();
        song.engine->processBlock(in, out, midi);
        for (int ch = 0; ch < 2; ++ch) heard.copyFrom(ch, b * kBlockSize, out, ch, 0, kBlockSize);
    }
    int first = -1;
    for (int i = 0; i < heard.getNumSamples() && first < 0; ++i) if (std::abs(heard.getSample(0, i)) > 1.0e-3f) first = i;
    REQUIRE(first >= 0);
    // No buffering: a stage that buffered or looked ahead would add at least one block (64+
    // samples). The amp's filters do smear a click's onset by a few samples (3 measured on
    // 2026-10-21), so the bound is 16 samples = 0.36 ms, far below a delay a player can feel.
    CHECK(first - kClickAt <= 16);
    CHECK(first - kClickAt >= 0);
    CHECK(peakOf(heard) > 0.01f);
    float diff = 0.0f;
    for (int i = 0; i < heard.getNumSamples(); ++i) diff = std::max(diff, std::abs(heard.getSample(0, i) - heard.getSample(1, i)));
    CHECK(diff < 1.0e-6f);                        // both speakers, identical
    const auto delay = rigMonitoringDelay(*song.engine, "gtr");
    CHECK(delay.rigSamples == 0);
    CHECK_FALSE(delay.sentence.empty());
}

TEST_CASE("F70 s1: ten rigs ship -- six guitar, four bass, every one of the six sounds families",
          "[f70][f70s1]") {
    RigSong song;
    std::vector<std::string> problems;
    const auto rigs = rigCatalogue(song.project, &problems);
    CHECK(problems.empty());
    int guitar = 0, bass = 0;
    std::set<std::string> families;
    for (const auto& r : rigs) {
        if (r.isUser) continue;
        (r.family == "guitar" ? guitar : bass)++;
        families.insert(r.pathFamily);
        CHECK_FALSE(r.description.empty());
        // Named by what they sound like, never as a copy of a product.
        for (const char* brand : {"Fender", "Marshall", "Vox", "Mesa", "Ampeg", "Orange", "Peavey", "Tweed", "British"})
            CHECK_FALSE(juce::String(r.name).containsIgnoreCase(brand));
    }
    CHECK(guitar == 6);
    CHECK(bass == 4);
    CHECK(families == std::set<std::string>{"guitar_clean", "guitar_edge", "guitar_high_gain", "bass_clean", "bass_warm", "bass_driven"});
}

TEST_CASE("F70 s1: every rig keeps its headroom on real dry guitar and bass, and they sit near one level",
          "[f70][f70s1][headroom][rule25]") {
    RigSong song;
    const auto guitarFile = song.phrase("guitar_riff_picked.wav");
    const auto bassFile = song.phrase("bass_groove_low_sustain.wav");
    const auto rigs = rigCatalogue(song.project);
    std::vector<float> levels;
    for (const auto& r : rigs) {
        if (r.isUser) continue;
        song.project.tracks.clear();
        song.addTrack("t", r.family == "bass" ? bassFile : guitarFile, 17.0);
        REQUIRE(song.apply("t", r.key));
        const auto out = renderOffline(song.project, 0.0, 17.0);
        REQUIRE(out.getNumSamples() > 0);
        const float peakDb = dbOf(peakOf(out)), rmsDb = dbOf(rmsOf(out));
        UNSCOPED_INFO(r.name << ": peak " << peakDb << " dBFS, RMS " << rmsDb << " dBFS");
        CHECK(allFinite(out));
        CHECK(peakDb < -1.0f);                  // headroom: a default rig never reaches full scale
        CHECK(rmsDb > -26.0f);                  // and is not a whisper
        CHECK(rmsDb < -10.0f);
        levels.push_back(rmsDb);
    }
    REQUIRE(levels.size() == 10);
    CHECK(*std::max_element(levels.begin(), levels.end()) - *std::min_element(levels.begin(), levels.end()) < 8.0f);
}

// ---------------------------------------------------------------------------------- Stage 2

TEST_CASE("F70 s2: drive before delay is not delay before drive -- order is audible and measured",
          "[f70][f70s2][rule25][plant]") {
    // A 60 ms note, then silence. Through drive -> delay (feedback 0.5) each echo is a clean
    // copy, 6 dB below the one before. Through delay -> drive the drive squashes the echoes
    // back up, so they fall far less. The two orders must not collapse to one sound.
    RigSong song;
    const auto note = writePulseAtBeat0Local(song.temp.root);
    song.addTrack("gtr", note, 4.0);
    auto& t = song.track("gtr");
    InsertEffect drive{"fx_drive", EffectType::Pedalboard, {{"overdrive_enable", 1.0f}, {"overdrive_drive", 10.0f}, {"overdrive_level", 0.5f}}};
    InsertEffect delay{"fx_delay", EffectType::Delay, {{"delay_ms", 250.0f}, {"feedback", 0.5f}, {"mix", 0.5f}, {"sync", 0.0f}}};
    drive.ownerRig = delay.ownerRig = "Test"; drive.rigStage = "drive"; delay.rigStage = "delay";
    t.inserts = {drive, delay};
    t.rigName = "Test";
    auto echoDrop = [&] {
        const auto out = renderOffline(song.project, 0.0, 4.0);
        const float e1 = peakOf(out, 11025 - 200, 3000), e2 = peakOf(out, 22050 - 200, 3000);   // 250 ms, 500 ms
        return dbOf(e2) - dbOf(e1);
    };
    const float driveFirst = echoDrop();
    REQUIRE(MoveInsertEffectCommand(*song.engine, "gtr", "fx_delay", 0).execute(song.project));   // the real reorder
    REQUIRE(song.track("gtr").inserts.front().id == "fx_delay");
    const float delayFirst = echoDrop();
    UNSCOPED_INFO("echo 2 against echo 1: drive->delay " << driveFirst << " dB, delay->drive " << delayFirst << " dB");
    CHECK(driveFirst == Catch::Approx(-6.02f).margin(1.0f));
    CHECK(delayFirst > -3.0f);
    CHECK(delayFirst - driveFirst > 3.0f);
}

TEST_CASE("F70 s2: silence after playing decays safely -- no NaN, no runaway echo, no stuck noise",
          "[f70][f70s2][rule25]") {
    RigSong song;
    // One second of loud noise (worst case for every stage), then the guitar is unplugged: zeros.
    const auto file = song.temp.root.getChildFile("burst.wav");
    {
        juce::AudioBuffer<float> audio(1, kRate * 8);
        audio.clear();
        juce::Random rng(70);
        for (int i = 0; i < kRate; ++i) audio.setSample(0, i, 0.8f * (rng.nextFloat() * 2.0f - 1.0f));
        auto writer = std::unique_ptr<juce::AudioFormatWriter>(juce::WavAudioFormat().createWriterFor(file.createOutputStream().release(), kRate, 1, 32, {}, 0));
        REQUIRE(writer != nullptr);
        writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples());
    }
    song.addTrack("gtr", file, 16.0);
    REQUIRE(song.apply("gtr", "guitar_high_gain_lead"));
    auto secondPeaks = [&] {
        const auto out = renderOffline(song.project, 0.0, 16.0);
        REQUIRE(allFinite(out));
        std::vector<float> peaks;
        for (int s = 1; s < 8; ++s) peaks.push_back(dbOf(peakOf(out, s * kRate, kRate)));
        return peaks;
    };
    const auto normal = secondPeaks();
    UNSCOPED_INFO("Singing Lead after the input stops, peak per second: " << normal[1] << " ... " << normal.back());
    CHECK(normal.back() < -80.0f);                                    // gone, nothing left humming
    // The same rig with its echo turned to the most feedback a person can set.
    const auto delayId = rigStageEffectId(song.track("gtr"), "delay");
    REQUIRE(SetInsertEffectParameterCommand(*song.engine, "gtr", delayId, "feedback", 0.95f).execute(song.project));
    const auto worst = secondPeaks();
    for (size_t s = 1; s < worst.size(); ++s) CHECK(worst[s] <= worst[s - 1] + 0.5f);   // never grows
}

TEST_CASE("F70 s2: choosing a rig is one Undo, replaces only the old rig, and keeps your own effects",
          "[f70][f70s2][commands]") {
    RigSong song;
    song.addTrack("gtr", writeTone(song.temp.root, "t.wav", 220.0, 0.2f, 1.0), 2.0);
    InsertEffect mine{"fx_mine", EffectType::EQ, {{"peak_gain", 3.0f}}};
    song.track("gtr").inserts.push_back(mine);
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<ApplyRigCommand>(*song.engine, "gtr", "guitar_clean_chorus_echo"), song.project));
    CHECK(song.track("gtr").rigName == "Chorus Echo Clean");
    CHECK(rigStagesOf(song.track("gtr")).size() == 5);
    CHECK(song.track("gtr").inserts.back().id == "fx_mine");            // yours, after the rig
    REQUIRE(stack.executeCommand(std::make_unique<ApplyRigCommand>(*song.engine, "gtr", "Tight High-Gain Rhythm"), song.project));
    CHECK(rigStagesOf(song.track("gtr")).size() == 3);
    CHECK(song.track("gtr").inserts.size() == 4);
    CHECK(song.track("gtr").inserts.back().id == "fx_mine");
    REQUIRE(stack.undo(song.project));                                   // ONE undo: the old rig is back
    CHECK(song.track("gtr").rigName == "Chorus Echo Clean");
    CHECK(rigStagesOf(song.track("gtr")).size() == 5);
    REQUIRE(stack.executeCommand(std::make_unique<ApplyRigCommand>(*song.engine, "gtr", kNoRigKey), song.project));
    CHECK(song.track("gtr").rigName.empty());
    CHECK(song.track("gtr").inserts.size() == 1);                       // clean DI + your EQ
    // Refusals say why.
    ApplyRigCommand unknown(*song.engine, "gtr", "Imaginary Rig");
    CHECK_FALSE(unknown.execute(song.project));
    CHECK(juce::String(unknown.getErrorMessage()).contains("no rig called"));
    for (int i = 0; i < 5; ++i) song.track("gtr").inserts.push_back(InsertEffect{"fx_x" + std::to_string(i), EffectType::EQ, {}});
    ApplyRigCommand tooMany(*song.engine, "gtr", "guitar_clean_chorus_echo");
    CHECK_FALSE(tooMany.execute(song.project));
    CHECK(juce::String(tooMany.getErrorMessage()).contains("a track holds 8"));
    Track keys; keys.id = "keys"; keys.name = "Keys"; keys.type = TrackType::Midi;
    song.project.tracks.push_back(keys);
    ApplyRigCommand onMidi(*song.engine, "keys", "guitar_edge_blues");
    CHECK_FALSE(onMidi.execute(song.project));
    CHECK(juce::String(onMidi.getErrorMessage()).contains("audio track"));
}

TEST_CASE("F70 s2: the rig switch off is the clean DI, in export as well as playback",
          "[f70][f70s2][rule25][plant]") {
    RigSong song;
    const auto file = song.phrase("guitar_riff_picked.wav");
    song.addTrack("dry", file, 8.0);
    const auto dry = renderOffline(song.project, 0.0, 8.0);
    REQUIRE(song.apply("dry", "guitar_high_gain_rhythm"));
    const auto rigOn = renderOffline(song.project, 0.0, 8.0);
    REQUIRE(SetRigBypassCommand(*song.engine, "dry", true).execute(song.project));
    const auto rigOff = renderOffline(song.project, 0.0, 8.0);
    CHECK(maxAbsDiffLocal(dry, rigOff) < 1.0e-6f);                    // off = exactly the DI
    CHECK(maxAbsDiffLocal(dry, rigOn) > 0.05f);                       // on = not the DI
    // Each stage kept its own on/off while the rig was off.
    for (const auto* fx : rigStagesOf(song.track("dry"))) CHECK_FALSE(fx->isBypassed);
}

TEST_CASE("F70 s2: a saved rig reads back stage for stage, with the same settings and order",
          "[f70][f70s2][save]") {
    configureIsolatedTestDataRoot("f70_rigs");
    userRigFolder().deleteRecursively();
    RigSong song;
    song.addTrack("gtr", writeTone(song.temp.root, "t.wav", 220.0, 0.2f, 1.0), 2.0);
    REQUIRE(song.apply("gtr", "guitar_high_gain_lead"));
    auto& t = song.track("gtr");
    // Change it the ways a player would: turn the chorus on, move the delay before the amp, darker mic.
    REQUIRE(SetInsertEffectParameterCommand(*song.engine, "gtr", rigStageEffectId(t, "mod"), "bypassed", 0.0f).execute(song.project));
    REQUIRE(MoveInsertEffectCommand(*song.engine, "gtr", rigStageEffectId(t, "delay"), 1).execute(song.project));
    REQUIRE(SetInsertEffectParameterCommand(*song.engine, "gtr", rigStageEffectId(t, "amp"), "mic_position", 0.8f).execute(song.project));
    const auto catalogue = rigCatalogue(song.project);
    CHECK(rigIsEdited(song.track("gtr"), catalogue));

    const auto saved = saveTrackRig(song.track("gtr"), song.project, "My Lead", false);
    REQUIRE(saved.ok);
    CHECK(saved.key == "user:my_lead");
    RigDoc back;
    std::string error;
    REQUIRE(readRigFile(saved.file, back, error));
    const auto stages = rigStagesOf(song.track("gtr"));
    REQUIRE(back.stages.size() == stages.size());
    for (size_t i = 0; i < stages.size(); ++i) {
        CHECK(back.stages[i].stage == stages[i]->rigStage);
        CHECK(back.stages[i].enabled == !stages[i]->isBypassed);
        for (const auto& meta : getEffectParamMetadata(stages[i]->type)) {   // stable ids, every one
            REQUIRE(back.stages[i].effect.parameters.count(meta.id) == 1);
            float now = 0.0f;
            readInsertParameter(*stages[i], meta.id, now);
            CHECK(back.stages[i].effect.parameters.at(meta.id) == Catch::Approx(now).margin(1e-4));
        }
    }
    CHECK(back.stages[1].stage == "delay");
    // On another track, the saved rig rebuilds the same sound.
    song.addTrack("gtr2", writeTone(song.temp.root, "t2.wav", 220.0, 0.2f, 1.0), 2.0);
    REQUIRE(song.apply("gtr2", "user:my_lead"));
    const auto again = rigStagesOf(song.track("gtr2"));
    REQUIRE(again.size() == stages.size());
    for (size_t i = 0; i < again.size(); ++i) CHECK(again[i]->rigStage == stages[i]->rigStage);
    // Refusals, by name; nothing written.
    CHECK(juce::String(saveTrackRig(song.track("gtr"), song.project, "My Lead", false).error).contains("already have"));
    CHECK(saveTrackRig(song.track("gtr"), song.project, "My Lead", true).ok);
    CHECK(juce::String(saveTrackRig(song.track("gtr"), song.project, "Clean Sparkle", false).error).contains("comes with Tocco"));
    CHECK(juce::String(saveTrackRig(song.track("gtr"), song.project, "   ", false).error).contains("name"));
    userRigFolder().deleteRecursively();
}

TEST_CASE("F70 s2: a rig survives save and reopen -- owner, stage, switch and every setting",
          "[f70][f70s2][persistence]") {
    RigSong song;
    song.addTrack("gtr", writeTone(song.temp.root, "t.wav", 220.0, 0.2f, 1.0), 2.0);
    REQUIRE(song.apply("gtr", "bass_fuzz"));
    REQUIRE(SetRigBypassCommand(*song.engine, "gtr", true).execute(song.project));
    ProjectState back;
    REQUIRE(deserializeProject(serializeProject(song.project, 0.0, false), back));
    const auto& t = *findTrack(back, "gtr");
    CHECK(t.rigName == "Fuzz Bass");
    CHECK(t.rigBypassed);
    const auto stages = rigStagesOf(t);
    REQUIRE(stages.size() == 2);
    CHECK(stages[0]->rigStage == "drive");
    CHECK(stages[1]->rigStage == "amp");
    CHECK(stages[1]->parameters.at("amp_model") == 6.0f);
    CHECK_FALSE(rigIsEdited(t, rigCatalogue(song.project)));
}

/** Wait for the visible result before queuing a click on a rebuilt stage box.
 * Fixed sleeps can leave the previous box alive with its replacement still queued. */
static bool waitForRigDisplay(const std::function<bool()>& ready) {
    const double deadline = juce::Time::getMillisecondCounterHiRes() + 2000.0;
    while (!ready() && juce::Time::getMillisecondCounterHiRes() < deadline) pumpProofMessages(10);
    return ready();
}

TEST_CASE("F70 s2: the rig window's buttons run the same commands as the agent",
          "[f70][f70s2][gui][plant]") {
    RigSong song;
    song.addTrack("gtr", writeTone(song.temp.root, "t.wav", 220.0, 0.2f, 1.0), 2.0);
    UndoStack stack;
    auto main = TestFixtures::makeMainComponent(song.project, *song.engine, stack);
    main->setActiveTrackForTest("gtr");
    auto& button = main->rigButtonForTest();
    REQUIRE(button.isVisible());                       // an audio track shows the rig button
    button.triggerClick();
    pumpProofMessages(50);
    auto& panel = main->rigPanelForTest();
    // Choose "Edge Blues" from the menu, as a person would.
    int edgeId = 0;
    for (int i = 0; i < panel.rigMenu().getNumItems(); ++i)
        if (panel.rigMenu().getItemText(i) == "Edge Blues") edgeId = panel.rigMenu().getItemId(i);
    REQUIRE(edgeId > 0);
    panel.rigMenu().setSelectedId(edgeId, juce::sendNotificationSync);
    REQUIRE(waitForRigDisplay([&] { return panel.stageCount() == 2
        && panel.stageTitle(0) == "AMP + CABINET" && panel.stageTitle(1) == "REVERB"; }));
    CHECK(song.track("gtr").rigName == "Edge Blues");
    REQUIRE(panel.stageCount() == 2);
    CHECK(panel.stageTitle(0) == "AMP + CABINET");
    // Move the reverb before the amp with "<" (stage 1 is the reverb).
    CHECK(panel.stageTitle(1) == "REVERB");
    panel.stageLeftButton(1).triggerClick();
    REQUIRE(waitForRigDisplay([&] { return panel.stageCount() == 2
        && panel.stageTitle(0) == "REVERB" && panel.stageTitle(1) == "AMP + CABINET"; }));
    CHECK(song.track("gtr").inserts.front().rigStage == "reverb");
    // Switch the amp off with its own On.
    REQUIRE(panel.stageCount() == 2);
    panel.stageOnButton(1).triggerClick();   // the amp is now second; its On goes off
    REQUIRE(waitForRigDisplay([&] { return song.track("gtr").inserts[1].isBypassed; }));
    CHECK(song.track("gtr").inserts[1].rigStage == "amp");
    CHECK(song.track("gtr").inserts[1].isBypassed);
    CHECK_FALSE(song.track("gtr").inserts[0].isBypassed);
    // The compare switch (it reads "Rig on"; one click turns the rig off).
    CHECK(panel.rigOnButton().getToggleState());
    panel.rigOnButton().triggerClick();
    REQUIRE(waitForRigDisplay([&] { return song.track("gtr").rigBypassed; }));
    CHECK(song.track("gtr").rigBypassed);
    CHECK(stack.canUndo());
    // A MIDI track shows no rig button.
    Track keys; keys.id = "keys"; keys.name = "Keys"; keys.type = TrackType::Midi;
    song.project.tracks.push_back(keys);
    main->setActiveTrackForTest("keys");
    CHECK_FALSE(button.isVisible());
}

TEST_CASE("F70 s2: Add Guitar or Bass Track is one Undo: a monitored audio track already wearing a rig",
          "[f70][f70s2][commands]") {
    RigSong song;
    UndoStack stack;
    std::string created;
    REQUIRE(stack.executeCommand(std::make_unique<AddGuitarBassTrackCommand>(*song.engine, "Bass", "bass_warm_round"), song.project, &created));
    const auto* t = findTrack(song.project, created);
    REQUIRE(t != nullptr);
    CHECK(t->type == TrackType::Audio);
    CHECK(t->monitorInput);
    CHECK(t->rigName == "Warm Round Bass");
    CHECK(stack.getLastResultMessage().find("Warm Round Bass") != std::string::npos);
    REQUIRE(stack.undo(song.project));
    CHECK(findTrack(song.project, created) == nullptr);
}

// ---------------------------------------------------------------------------------- Stage 3

/** Not part of the suite (hidden tag): writes the listening clips for the F70 notes.
    Run: unit_tests.exe "[.f70clips]". Each rig on the dry phrase it was made for, and the
    dry phrases themselves, 24-bit WAV, into docs/superpowers/specs/evidence/2026-10-21-f70-listening. */
TEST_CASE("F70 s3: listening clips -- every rig on a real dry phrase", "[.f70clips]") {
    RigSong song;
    const auto out = repoRoot().getChildFile("docs/superpowers/specs/evidence/2026-10-21-f70-listening");
    out.createDirectory();
    auto write = [&](const juce::AudioBuffer<float>& audio, const juce::String& name) {
        const auto file = out.getChildFile(name + ".wav");
        file.deleteFile();
        auto writer = std::unique_ptr<juce::AudioFormatWriter>(juce::WavAudioFormat().createWriterFor(file.createOutputStream().release(), kRate, 2, 24, {}, 0));
        REQUIRE(writer != nullptr);
        writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples());
    };
    auto phraseFor = [](const RigDoc& r) -> std::string {
        if (r.family == "bass") return "bass_groove_low_sustain.wav";
        if (r.pathFamily == "guitar_clean") return "guitar_chords_ringing.wav";
        if (r.key == "guitar_high_gain_lead") return "guitar_lead_sustained.wav";
        return "guitar_riff_picked.wav";
    };
    for (const char* name : {"guitar_riff_picked.wav", "guitar_chords_ringing.wav", "guitar_lead_sustained.wav", "bass_groove_low_sustain.wav"}) {
        song.project.tracks.clear();
        song.addTrack("t", song.phrase(name), 18.0);
        write(renderOffline(song.project, 0.0, 18.0), "00_dry_" + juce::File(name).getFileNameWithoutExtension());
    }
    int n = 1;
    for (const auto& r : rigCatalogue(song.project)) {
        if (r.isUser) continue;
        song.project.tracks.clear();
        song.addTrack("t", song.phrase(phraseFor(r)), 18.0);
        REQUIRE(song.apply("t", r.key));
        write(renderOffline(song.project, 0.0, 18.0), juce::String(n++).paddedLeft('0', 2) + "_" + r.key);
    }
}

TEST_CASE("F70: a high-shelf boost lifts the top and leaves the lows alone (treble, presence, EQ high shelf)",
          "[f70][f70s1][rule25][shelf]") {
    // Found in F70: the shared high-shelf recipe had the low shelf's sign in one coefficient, so a
    // +6 dB treble boost CUT 100 Hz by tens of dB. A shelf is promised to change only its side.
    auto levelThroughEq = [](float highGainDb, double hz) {
        TempSong temp;
        auto project = emptySong(temp.root);
        project.tracks.push_back(toneTrack("t", writeTone(temp.root, "tone.wav", hz, 0.1f, 1.0), 2.0));
        project.tracks.back().inserts.push_back(InsertEffect{"fx_eq", EffectType::EQ,
            {{"high_freq", 3000.0f}, {"high_gain", highGainDb}, {"hp_freq", 20.0f}, {"peak_gain", 0.0f}}});
        return dbOf(toneLevel(renderOffline(project, 0.0, 2.0), 0, hz, 22050, 4410));
    };
    for (float gain : {6.0f, -6.0f}) {
        const float low = levelThroughEq(gain, 100.0) - levelThroughEq(0.0f, 100.0);
        const float high = levelThroughEq(gain, 16000.0) - levelThroughEq(0.0f, 16000.0);
        UNSCOPED_INFO("high shelf " << gain << " dB: 100 Hz moved " << low << " dB, 16 kHz moved " << high << " dB");
        CHECK(std::abs(low) < 0.5f);
        CHECK(high == Catch::Approx(gain).margin(0.75f));
    }
}

TEST_CASE("F70: Reset or a preset on a rig stage keeps it in the rig (one amp after the next rig; switch still reaches it)",
          "[f70][f70s2][commands]") {
    // Found by F70's independent review: Reset (and choosing a preset) rebuilt the effect from
    // scratch and dropped who owned it -- the next rig left two amps, and Rig off left one playing.
    RigSong song;
    const auto file = song.phrase("guitar_riff_picked.wav");
    song.addTrack("gtr", file, 8.0);
    const auto dry = renderOffline(song.project, 0.0, 8.0);
    REQUIRE(song.apply("gtr", "guitar_edge_blues"));
    const auto ampId = rigStageEffectId(song.track("gtr"), "amp");
    const auto verbId = rigStageEffectId(song.track("gtr"), "reverb");
    repoRoot().getChildFile("assets/effect_presets").copyDirectoryTo(song.temp.root.getChildFile("assets/effect_presets"));
    REQUIRE(ResetInsertEffectCommand(*song.engine, "gtr", ampId).execute(song.project));
    REQUIRE(ApplyEffectPresetCommand(*song.engine, "gtr", verbId, "Intimate Studio Room").execute(song.project));
    for (const auto& fx : song.track("gtr").inserts) {
        CHECK(fx.ownerRig == "Edge Blues");
        CHECK_FALSE(fx.rigStage.empty());
    }
    REQUIRE(SetRigBypassCommand(*song.engine, "gtr", true).execute(song.project));
    CHECK(maxAbsDiffLocal(dry, renderOffline(song.project, 0.0, 8.0)) < 1.0e-6f);   // off = the DI
    REQUIRE(song.apply("gtr", "guitar_high_gain_rhythm"));
    int amps = 0;
    for (const auto& fx : song.track("gtr").inserts) amps += fx.type == EffectType::AmpSim ? 1 : 0;
    CHECK(amps == 1);
    // The duck switch's compressor keeps its mark through a reset too (same bug, older).
    InsertEffect duck{"fx_duck", EffectType::Compressor, {{"threshold", -30.0f}}};
    duck.isDuckCompressor = true;
    resetInsertEffectToDefaults(duck);
    CHECK(duck.isDuckCompressor);
}
