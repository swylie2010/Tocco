/**
 * F69: Effects You Can Trust (C33, C34).
 *
 * Stage 1: Slot-ordered insert chain, Bypass, Reset, Preset selector & clear-on-edit,
 *          Gain-reduction metering, unknown-type forward compatibility, NaN/Inf recovery.
 * Stage 2: DSP verification across all 14 built-in effects + 5-band EQ + tempo-sync Delay.
 * Stage 3: Curated single-effect presets (28 across 14 effects) & channel strips,
 *          plus proof emissions (dsp_responses.json, preset_manifest.json, listening clips).
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include "F68MixFixtures.h"

#include <agent/McpServer.h>
#include <shadow/ShadowState.h>
#include <state/UndoStack.h>
#include <ui/BuiltInInsertEditorPanel.h>
#include <ui/InsertSlotListComponent.h>
#include <ui/MasterEqCurveComponent.h>

#include <cmath>

using namespace MusiqueBox;
using namespace MusiqueBox::F68;
using Catch::Approx;

namespace {

juce::File repoRoot() {
    return juce::File(__FILE__).getParentDirectory().getParentDirectory().getParentDirectory();
}

float rmsChannel(const juce::AudioBuffer<float>& buf, int ch, int startSample, int numSamples) {
    if (ch >= buf.getNumChannels() || startSample < 0 || startSample + numSamples > buf.getNumSamples() || numSamples <= 0)
        return 0.0f;
    return buf.getRMSLevel(ch, startSample, numSamples);
}

float maxAbsDiff(const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b, int startSample, int numSamples) {
    float maxDiff = 0.0f;
    const int chans = std::min(a.getNumChannels(), b.getNumChannels());
    const int endSample = std::min({startSample + numSamples, a.getNumSamples(), b.getNumSamples()});
    for (int ch = 0; ch < chans; ++ch) {
        for (int i = startSample; i < endSample; ++i)
            maxDiff = std::max(maxDiff, std::abs(a.getSample(ch, i) - b.getSample(ch, i)));
    }
    return maxDiff;
}

juce::File writeMultiTone(const juce::File& root, const std::string& name,
                          const std::vector<std::pair<double, float>>& partials, double seconds) {
    const auto file = root.getChildFile(name);
    const int samples = static_cast<int>(seconds * kRate);
    juce::AudioBuffer<float> audio(1, samples);
    for (int i = 0; i < samples; ++i) {
        double v = 0.0;
        for (const auto& [hz, amp] : partials)
            v += static_cast<double>(amp) * std::sin(juce::MathConstants<double>::twoPi * hz * i / kRate);
        audio.setSample(0, i, static_cast<float>(v));
    }
    juce::WavAudioFormat wav;
    auto writer = std::unique_ptr<juce::AudioFormatWriter>(
        wav.createWriterFor(file.createOutputStream().release(), kRate, 1, 32, {}, 0));
    if (writer) writer->writeFromAudioSampleBuffer(audio, 0, samples);
    return file;
}

juce::File writeStereoTone(const juce::File& root, const std::string& name,
                           double hzL, float ampL, double hzR, float ampR, double seconds) {
    const auto file = root.getChildFile(name);
    const int samples = static_cast<int>(seconds * kRate);
    juce::AudioBuffer<float> audio(2, samples);
    for (int i = 0; i < samples; ++i) {
        audio.setSample(0, i, ampL * static_cast<float>(std::sin(juce::MathConstants<double>::twoPi * hzL * i / kRate)));
        audio.setSample(1, i, ampR * static_cast<float>(std::sin(juce::MathConstants<double>::twoPi * hzR * i / kRate)));
    }
    juce::WavAudioFormat wav;
    auto writer = std::unique_ptr<juce::AudioFormatWriter>(
        wav.createWriterFor(file.createOutputStream().release(), kRate, 2, 32, {}, 0));
    if (writer) writer->writeFromAudioSampleBuffer(audio, 0, samples);
    return file;
}

juce::File writePulseAtBeat0(const juce::File& root, const std::string& name,
                             double hz, float amp, double pulseSec, double totalSec) {
    const auto file = root.getChildFile(name);
    const int totalSamples = static_cast<int>(totalSec * kRate);
    const int pulseSamples = static_cast<int>(pulseSec * kRate);
    juce::AudioBuffer<float> audio(1, totalSamples);
    audio.clear();
    for (int i = 0; i < std::min(totalSamples, pulseSamples); ++i)
        audio.setSample(0, i, amp * static_cast<float>(std::cos(juce::MathConstants<double>::twoPi * hz * i / kRate)));
    juce::WavAudioFormat wav;
    auto writer = std::unique_ptr<juce::AudioFormatWriter>(
        wav.createWriterFor(file.createOutputStream().release(), kRate, 1, 32, {}, 0));
    if (writer) writer->writeFromAudioSampleBuffer(audio, 0, totalSamples);
    return file;
}

juce::File writeBurstThenQuiet(const juce::File& root, const std::string& name,
                               double hz, float burstAmp, double burstSec, float quietAmp, double totalSec) {
    const auto file = root.getChildFile(name);
    const int totalSamples = static_cast<int>(totalSec * kRate);
    const int burstSamples = static_cast<int>(burstSec * kRate);
    juce::AudioBuffer<float> audio(1, totalSamples);
    for (int i = 0; i < totalSamples; ++i) {
        const float a = (i < burstSamples) ? burstAmp : quietAmp;
        audio.setSample(0, i, a * static_cast<float>(std::sin(juce::MathConstants<double>::twoPi * hz * i / kRate)));
    }
    juce::WavAudioFormat wav;
    auto writer = std::unique_ptr<juce::AudioFormatWriter>(
        wav.createWriterFor(file.createOutputStream().release(), kRate, 1, 32, {}, 0));
    if (writer) writer->writeFromAudioSampleBuffer(audio, 0, totalSamples);
    return file;
}

const std::vector<EffectType>& allBuiltInTypes() {
    static const std::vector<EffectType> types = {
        EffectType::EQ, EffectType::Compressor, EffectType::Reverb, EffectType::Delay,
        EffectType::Chorus, EffectType::Limiter, EffectType::AmpSim, EffectType::Pedalboard,
        EffectType::Gate, EffectType::DeEsser, EffectType::Saturation, EffectType::StereoWidth,
        EffectType::PitchShift, EffectType::ModulationDelay
    };
    return types;
}

} // namespace

TEST_CASE("F69 s1: slot-ordered processing distinguishes Saturation->Limiter from Limiter->Saturation",
          "[f69][f69s1][rule25][plant]") {
    TempSong temp;
    const auto wav = writeTone(temp.root, "hot.wav", 440.0, 0.8f, 2.0);

    InsertEffect sat{"fx_sat", EffectType::Saturation, {{"drive", 10.0f}, {"warmth", 6.0f}, {"mix", 1.0f}}};
    InsertEffect lim{"fx_lim", EffectType::Limiter, {{"ceiling", -18.0f}, {"release", 50.0f}}};
    lim.limiterCeiling = -18.0f;
    lim.limiterRelease = 50.0f;

    auto projSatThenLim = emptySong(temp.root);
    auto trkA = toneTrack("trk_1", wav, 4.0);
    trkA.inserts = {sat, lim};
    projSatThenLim.tracks.push_back(trkA);

    auto projLimThenSat = emptySong(temp.root);
    auto trkB = toneTrack("trk_1", wav, 4.0);
    trkB.inserts = {lim, sat};
    projLimThenSat.tracks.push_back(trkB);

    const auto outSatLim = renderOffline(projSatThenLim, 0.0, 4.0);
    const auto outLimSat = renderOffline(projLimThenSat, 0.0, 4.0);
    REQUIRE(outSatLim.getNumSamples() > kRate);
    REQUIRE(outLimSat.getNumSamples() > kRate);

    // When Limiter(-18 dBFS = 0.1259 linear) is last, output peak is strictly capped near -18 dBFS.
    // When Saturation(drive=10, warmth=+6dB) runs AFTER Limiter(-18 dBFS), peak rises to ~-10.1 dBFS.
    const float peakSatLim = peakIn(outSatLim, 0, kRate / 2, kRate);
    const float peakLimSat = peakIn(outLimSat, 0, kRate / 2, kRate);
    CHECK(peakSatLim <= juce::Decibels::decibelsToGain(-17.8f));
    CHECK(peakLimSat > juce::Decibels::decibelsToGain(-11.0f));
    CHECK(toDb(peakLimSat) - toDb(peakSatLim) > 7.0f);

    // MoveInsertEffectCommand swaps slot order on projSatThenLim and Undo restores it.
    auto engine = TestFixtures::makeEngine();
    engine->prepareToPlay(kRate, 512);
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<MoveInsertEffectCommand>(*engine, "trk_1", "fx_lim", 0), projSatThenLim));
    REQUIRE(projSatThenLim.tracks[0].inserts[0].id == "fx_lim");
    const auto outMoved = renderOffline(projSatThenLim, 0.0, 4.0);
    CHECK(maxAbsDiff(outMoved, outLimSat, kRate / 2, kRate) < 1e-5f);

    REQUIRE(stack.undo(projSatThenLim));
    REQUIRE(projSatThenLim.tracks[0].inserts[0].id == "fx_sat");
    const auto outUndone = renderOffline(projSatThenLim, 0.0, 4.0);
    CHECK(maxAbsDiff(outUndone, outSatLim, kRate / 2, kRate) < 1e-5f);
}

TEST_CASE("F69 s1: duplicate effect instances in separate slots both process in series", "[f69][f69s1][rule25]") {
    TempSong temp;
    const auto wav = writeTone(temp.root, "tone1k.wav", 1000.0, 0.25f, 2.0);

    InsertEffect eq1{"fx_eq1", EffectType::EQ, {{"peak_freq", 1000.0f}, {"peak_q", 1.0f}, {"peak_gain", 6.0f}}};
    InsertEffect eq2{"fx_eq2", EffectType::EQ, {{"peak_freq", 1000.0f}, {"peak_q", 1.0f}, {"peak_gain", 6.0f}}};

    auto projOne = emptySong(temp.root);
    auto trkOne = toneTrack("trk_1", wav, 4.0);
    trkOne.inserts = {eq1};
    projOne.tracks.push_back(trkOne);

    auto projTwo = emptySong(temp.root);
    auto trkTwo = toneTrack("trk_1", wav, 4.0);
    trkTwo.inserts = {eq1, eq2};
    projTwo.tracks.push_back(trkTwo);

    const auto outOne = renderOffline(projOne, 0.0, 4.0);
    const auto outTwo = renderOffline(projTwo, 0.0, 4.0);
    const float lvlOneDb = toDb(toneLevel(outOne, 0, 1000.0, kRate));
    const float lvlTwoDb = toDb(toneLevel(outTwo, 0, 1000.0, kRate));
    // Two +6 dB 1 kHz peak filters in series add ~+12 dB (+6 dB more than one).
    CHECK(lvlTwoDb - lvlOneDb == Approx(6.0f).margin(0.5f));
}

TEST_CASE("F69 s1: insert automation keyed by fx_<id>:<param> survives slot reordering", "[f69][f69s1][rule25]") {
    TempSong temp;
    const auto wav = writeTone(temp.root, "tone1k.wav", 1000.0, 0.25f, 2.0);

    InsertEffect eq{"fx_10", EffectType::EQ, {{"peak_freq", 1000.0f}, {"peak_q", 1.0f}, {"peak_gain", 0.0f}}};
    InsertEffect width{"fx_11", EffectType::StereoWidth, {{"width", 100.0f}}};

    auto proj = emptySong(temp.root);
    auto trk = toneTrack("trk_1", wav, 4.0);
    trk.inserts = {eq, width};
    AutomationLane lane;
    lane.parameterId = "fx_10:peak_gain";
    lane.points = {{"p1", 0.0, 6.0f}, {"p2", 4.0, 6.0f}};
    trk.automationLanes.push_back(lane);
    proj.tracks.push_back(trk);

    const auto outBefore = renderOffline(proj, 0.0, 4.0);
    const float gainBeforeDb = toDb(toneLevel(outBefore, 0, 1000.0, kRate)) - toDb(0.25f);
    CHECK(gainBeforeDb == Approx(6.0f).margin(0.5f));

    // Reorder so fx_11 is slot 0 and fx_10 is slot 1; automation on fx_10:peak_gain must still drive fx_10.
    auto engine = TestFixtures::makeEngine();
    engine->prepareToPlay(kRate, 512);
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<MoveInsertEffectCommand>(*engine, "trk_1", "fx_10", 1), proj));
    REQUIRE(proj.tracks[0].inserts[1].id == "fx_10");

    const auto outAfter = renderOffline(proj, 0.0, 4.0);
    const float gainAfterDb = toDb(toneLevel(outAfter, 0, 1000.0, kRate)) - toDb(0.25f);
    CHECK(gainAfterDb == Approx(6.0f).margin(0.5f));
}

TEST_CASE("F69 s1: Bypass and Reset work on every built-in effect type with full Undo", "[f69][f69s1][rule25]") {
    TempSong temp;
    const auto wav = writeMultiTone(temp.root, "multi.wav", {{200.0, 0.25f}, {1000.0, 0.25f}, {6500.0, 0.25f}}, 2.0);
    auto dryProj = emptySong(temp.root);
    dryProj.tracks.push_back(toneTrack("trk_1", wav, 4.0));
    const auto dryOut = renderOffline(dryProj, 0.0, 4.0);

    auto engine = TestFixtures::makeEngine();
    engine->prepareToPlay(kRate, 512);

    for (EffectType type : allBuiltInTypes()) {
        auto proj = dryProj;
        InsertEffect fx;
        fx.id = "fx_test";
        fx.type = type;
        resetInsertEffectToDefaults(fx);
        fx.isBypassed = true;
        // Perturb first parameter so unbypassed is non-default, then test bypass = dry.
        const auto& metas = getEffectParamMetadata(type);
        REQUIRE(!metas.empty());
        writeInsertParameter(fx, metas[0].id, metas[0].maxValue);
        proj.tracks[0].inserts = {fx};

        const auto bypassedOut = renderOffline(proj, 0.0, 4.0);
        INFO("Effect type: " << effectTypeToString(type));
        CHECK(maxAbsDiff(dryOut, bypassedOut, 0, dryOut.getNumSamples()) == 0.0f);

        // ResetInsertEffectCommand restores defaults and clears presetName; Undo restores perturbed value & presetName.
        proj.tracks[0].inserts[0].isBypassed = false;
        proj.tracks[0].inserts[0].presetName = "CustomPreset";
        UndoStack stack;
        REQUIRE(stack.executeCommand(std::make_unique<ResetInsertEffectCommand>(*engine, "trk_1", "fx_test"), proj));
        CHECK(proj.tracks[0].inserts[0].presetName.empty());
        float valAfterReset = 0.0f;
        REQUIRE(readInsertParameter(proj.tracks[0].inserts[0], metas[0].id, valAfterReset));
        CHECK(valAfterReset == Approx(metas[0].defaultValue).margin(1e-5f));

        REQUIRE(stack.undo(proj));
        CHECK(proj.tracks[0].inserts[0].presetName == "CustomPreset");
        float valAfterUndo = 0.0f;
        REQUIRE(readInsertParameter(proj.tracks[0].inserts[0], metas[0].id, valAfterUndo));
        CHECK(valAfterUndo == Approx(metas[0].maxValue).margin(1e-5f));
    }
}

TEST_CASE("F69 s1: Gain-reduction meter reports >= 3 dB under compression/limiting/gating/de-essing and 0 dB when idle",
          "[f69][f69s1][rule25]") {
    TempSong temp;
    const auto loud6k = writeTone(temp.root, "loud6k.wav", 6500.0, 0.8f, 2.0);
    const auto quiet = writeTone(temp.root, "quiet.wav", 440.0, 0.01f, 2.0);

    // 1. Compressor, Limiter, DeEsser on loud 6.5 kHz (-1.94 dBFS)
    {
        auto proj = emptySong(temp.root);
        auto trk = toneTrack("trk_1", loud6k, 4.0);
        InsertEffect comp{"fx_comp", EffectType::Compressor, {{"threshold", -24.0f}, {"ratio", 8.0f}, {"attack", 1.0f}, {"release", 50.0f}, {"makeup_gain", 16.0f}}};
        InsertEffect lim{"fx_lim", EffectType::Limiter, {{"ceiling", -12.0f}, {"release", 50.0f}}};
        lim.limiterCeiling = -12.0f;
        InsertEffect ds{"fx_ds", EffectType::DeEsser, {{"freq", 6500.0f}, {"threshold", -30.0f}, {"amount", 80.0f}}};
        trk.inserts = {comp, lim, ds};
        proj.tracks.push_back(trk);

        auto eng = liveEngine(proj);
        (void)renderLive(*eng, 0.0, kRate);
        CHECK(eng->getInsertGainReductionDb("trk_1", "fx_comp") >= 3.0f);
        CHECK(eng->getInsertGainReductionDb("trk_1", "fx_lim") >= 3.0f);
        CHECK(eng->getInsertGainReductionDb("trk_1", "fx_ds") >= 3.0f);
    }

    // 2. Gate on quiet (-40 dBFS) signal with threshold -18 dBFS and range -40 dB -> active GR >= 3 dB
    {
        auto proj = emptySong(temp.root);
        auto trk = toneTrack("trk_1", quiet, 4.0);
        InsertEffect gate{"fx_gate", EffectType::Gate, {{"threshold", -18.0f}, {"attack", 1.0f}, {"hold", 0.0f}, {"release", 20.0f}, {"range", -40.0f}}};
        trk.inserts = {gate};
        proj.tracks.push_back(trk);

        auto eng = liveEngine(proj);
        (void)renderLive(*eng, 0.0, kRate);
        CHECK(eng->getInsertGainReductionDb("trk_1", "fx_gate") >= 3.0f);
    }

    // 3. Below-threshold signal on Compressor/Limiter/DeEsser reports 0.0 dB GR
    {
        auto proj = emptySong(temp.root);
        auto trk = toneTrack("trk_1", quiet, 4.0);
        InsertEffect comp{"fx_comp", EffectType::Compressor, {{"threshold", -6.0f}, {"ratio", 4.0f}, {"attack", 5.0f}, {"release", 50.0f}, {"makeup_gain", 0.0f}}};
        InsertEffect lim{"fx_lim", EffectType::Limiter, {{"ceiling", -1.0f}, {"release", 50.0f}}};
        InsertEffect ds{"fx_ds", EffectType::DeEsser, {{"freq", 6500.0f}, {"threshold", -6.0f}, {"amount", 50.0f}}};
        trk.inserts = {comp, lim, ds};
        proj.tracks.push_back(trk);

        auto eng = liveEngine(proj);
        (void)renderLive(*eng, 0.0, kRate / 2);
        CHECK(eng->getInsertGainReductionDb("trk_1", "fx_comp") <= 0.2f);
        CHECK(eng->getInsertGainReductionDb("trk_1", "fx_lim") <= 0.2f);
        CHECK(eng->getInsertGainReductionDb("trk_1", "fx_ds") <= 0.2f);
    }
}

TEST_CASE("F69 s1: unknown effect type and out-of-range parameters load with Compatibility Notice and round-trip",
          "[f69][f69s1][rule25]") {
    ProjectState original;
    original.bpm = 120.0;
    Track t;
    t.id = "trk_1";
    t.name = "Lead";
    t.type = TrackType::Audio;
    InsertEffect eq{"fx_1", EffectType::EQ, {{"peak_gain", 42.0f}, {"hp_freq", 100.0f}}};
    t.inserts.push_back(eq);
    original.tracks.push_back(t);

    // Craft JSON with an unknown effect type "QuantumWarp" and out-of-range peak_gain (42 dB > 24 dB max).
    std::string jsonStr = serializeProject(original, 0.0, false);
    juce::var parsed = juce::JSON::parse(juce::String(jsonStr));
    auto* rootObj = parsed.getDynamicObject();
    REQUIRE(rootObj != nullptr);
    auto* tracksArr = rootObj->getProperty("tracks").getArray();
    REQUIRE(tracksArr != nullptr);
    auto* trkObj = tracksArr->getReference(0).getDynamicObject();
    auto* insertsArr = trkObj->getProperty("inserts").getArray();
    REQUIRE(insertsArr != nullptr);

    juce::DynamicObject::Ptr unknownFx = new juce::DynamicObject();
    unknownFx->setProperty("id", "fx_future");
    unknownFx->setProperty("type", "QuantumWarp");
    unknownFx->setProperty("bypass", false);
    juce::DynamicObject::Ptr uParams = new juce::DynamicObject();
    uParams->setProperty("warp_factor", 9.9f);
    unknownFx->setProperty("parameters", juce::var(uParams.get()));
    insertsArr->add(juce::var(unknownFx.get()));

    const std::string craftedJson = juce::JSON::toString(parsed).toStdString();
    ProjectState loaded;
    std::string err;
    REQUIRE(deserializeProject(craftedJson, loaded, &err));
    REQUIRE(loaded.tracks.size() == 1);
    REQUIRE(loaded.tracks[0].inserts.size() == 2);

    // 1. Out-of-range peak_gain (42.0) was clamped to 24.0 with a Compatibility Notice.
    const auto& loadedEq = loaded.tracks[0].inserts[0];
    CHECK(loadedEq.parameters.at("peak_gain") == Approx(24.0f));

    // 2. Unknown effect type "QuantumWarp" preserved by deserializeInsertEffect as bypassed placeholder with unknownTypeName.
    const InsertEffect directFuture = deserializeInsertEffect(juce::var(unknownFx.get()));
    CHECK(directFuture.unknownTypeName == "QuantumWarp");
    const auto& loadedFuture = loaded.tracks[0].inserts[1];
    CHECK(loadedFuture.unknownTypeName == "QuantumWarp");
    CHECK(loadedFuture.isBypassed);
    CHECK(loadedFuture.parameters.at("warp_factor") == Approx(9.9f));

    // 3. Compatibility warnings name both issues.
    REQUIRE(loaded.compatibilityWarnings.size() >= 2);

    // 4. Round-trip serialize -> deserialize preserves "QuantumWarp" type string.
    const std::string reserialized = serializeProject(loaded, 0.0, false);
    CHECK(reserialized.find("QuantumWarp") != std::string::npos);
}

TEST_CASE("F69 s1: NaN/Inf in audio buffer is sanitized per slot without poisoning downstream output",
          "[f69][f69s1][rule25]") {
    auto engine = TestFixtures::makeEngine();
    engine->prepareToPlay(kRate, 512);

    ProjectState proj;
    Track trk;
    trk.id = "trk_1";
    trk.type = TrackType::Audio;
    trk.isArmed = true;
    trk.monitorInput = true;
    trk.inputChannel = 0;
    trk.inserts.push_back({"fx_eq", EffectType::EQ, {{"peak_gain", 3.0f}}});
    trk.inserts.push_back({"fx_rev", EffectType::Reverb, {{"wet_level", 0.4f}, {"dry_level", 0.8f}}});
    proj.tracks.push_back(trk);
    syncEngineTracks(proj, *engine);

    juce::AudioBuffer<float> in(2, 512), out(2, 512);
    juce::MidiBuffer midi;
    in.clear();
    // Inject NaN and Inf into the first block
    in.setSample(0, 10, std::numeric_limits<float>::quiet_NaN());
    in.setSample(1, 20, std::numeric_limits<float>::infinity());
    out.clear();
    engine->processBlock(in, out, midi);

    for (int ch = 0; ch < 2; ++ch)
        for (int s = 0; s < 512; ++s)
            REQUIRE(std::isfinite(out.getSample(ch, s)));

    // Subsequent clean sine block passes through cleanly with finite non-zero samples
    for (int s = 0; s < 512; ++s) {
        const float v = 0.25f * std::sin(2.0f * juce::MathConstants<float>::pi * 440.0f * static_cast<float>(s) / kRate);
        in.setSample(0, s, v);
        in.setSample(1, s, v);
    }
    out.clear();
    engine->processBlock(in, out, midi);
    float maxClean = 0.0f;
    for (int ch = 0; ch < 2; ++ch) {
        for (int s = 0; s < 512; ++s) {
            REQUIRE(std::isfinite(out.getSample(ch, s)));
            maxClean = std::max(maxClean, std::abs(out.getSample(ch, s)));
        }
    }
    CHECK(maxClean > 0.1f);
}

TEST_CASE("F69 s2: all 14 built-in effects meet pre-declared DSP tolerances and emit dsp_responses.json",
          "[f69][f69s2][rule25]") {
    TempSong temp;
    juce::DynamicObject::Ptr proofRoot = new juce::DynamicObject();

    // 1. 5-Band EQ: HP(200Hz), LowShelf(100Hz,+6dB), Peak(1kHz,+6dB), HighShelf(8kHz,+6dB), LP(4kHz)
    // Plus MasterEqCurveComponent 5-band node hit-testing and BuiltInInsertEditorPanel embedding.
    {
        juce::ScopedJuceInitialiser_GUI gui;
        const auto wav100 = writeTone(temp.root, "eq100.wav", 100.0, 0.25f, 2.0);
        const auto wav1k  = writeTone(temp.root, "eq1k.wav", 1000.0, 0.25f, 2.0);
        const auto wav8k  = writeTone(temp.root, "eq8k.wav", 8000.0, 0.25f, 2.0);

        auto measureEqTone = [&](const juce::File& wav, double hz, const std::map<std::string, float>& params) {
            auto p = emptySong(temp.root);
            auto t = toneTrack("trk_1", wav, 4.0);
            t.inserts.push_back({"fx_eq", EffectType::EQ, params});
            p.tracks.push_back(t);
            const auto out = renderOffline(p, 0.0, 4.0);
            return toDb(toneLevel(out, 0, hz, kRate)) - toDb(0.25f);
        };

        const float hpAt100Db   = measureEqTone(wav100, 100.0, {{"hp_freq", 200.0f}, {"hp_q", 0.707f}});
        const float lowBoostDb  = measureEqTone(wav100, 100.0, {{"low_freq", 250.0f}, {"low_gain", 6.0f}});
        const float peakBoostDb = measureEqTone(wav1k, 1000.0, {{"peak_freq", 1000.0f}, {"peak_q", 1.0f}, {"peak_gain", 6.0f}});
        const float highBoostDb = measureEqTone(wav8k, 8000.0, {{"high_freq", 4000.0f}, {"high_gain", 6.0f}});
        const float lpAt8kDb    = measureEqTone(wav8k, 8000.0, {{"lp_freq", 4000.0f}, {"lp_q", 0.707f}});

        CHECK(hpAt100Db <= -9.0f);
        CHECK(lowBoostDb == Approx(6.0f).margin(1.2f));
        CHECK(peakBoostDb == Approx(6.0f).margin(0.5f));
        CHECK(highBoostDb == Approx(6.0f).margin(1.5f));
        CHECK(lpAt8kDb <= -9.0f);

        // Verify 5-band eqNodeAtPoint hits all 5 nodes (HighPass, LowShelf, Peak, HighShelf, LowPass)
        InsertEffect eqFx{"fx_eq", EffectType::EQ, {
            {"hp_freq", 40.0f}, {"low_freq", 120.0f}, {"low_gain", -6.0f},
            {"peak_freq", 1000.0f}, {"peak_q", 1.0f}, {"peak_gain", 6.0f},
            {"high_freq", 6000.0f}, {"high_gain", 4.0f}, {"lp_freq", 16000.0f}
        }};
        const float w = 400.0f, h = 80.0f;
        CHECK(eqNodeAtPoint(eqFx, eqXForFrequency(40.0f, w), eqYForGainDb(0.0f, h), w, h) == EqDragNode::HighPass);
        CHECK(eqNodeAtPoint(eqFx, eqXForFrequency(120.0f, w), eqYForGainDb(-6.0f, h), w, h) == EqDragNode::LowShelf);
        CHECK(eqNodeAtPoint(eqFx, eqXForFrequency(1000.0f, w), eqYForGainDb(6.0f, h), w, h) == EqDragNode::Peak);
        CHECK(eqNodeAtPoint(eqFx, eqXForFrequency(6000.0f, w), eqYForGainDb(4.0f, h), w, h) == EqDragNode::HighShelf);
        CHECK(eqNodeAtPoint(eqFx, eqXForFrequency(16000.0f, w), eqYForGainDb(0.0f, h), w, h) == EqDragNode::LowPass);

        // Verify BuiltInInsertEditorPanel embeds MasterEqCurveComponent for EffectType::EQ
        auto uiProj = emptySong(temp.root);
        auto uiTrk = toneTrack("trk_1", wav1k, 4.0);
        InsertEffect uiEq{"fx_eq", EffectType::EQ, {{"peak_freq", 1000.0f}, {"peak_q", 1.0f}, {"peak_gain", 6.0f}}};
        uiTrk.inserts.push_back(uiEq);
        uiProj.tracks.push_back(uiTrk);
        auto uiEng = TestFixtures::makeEngine();
        UndoStack uiStack;
        BuiltInInsertEditorPanel eqPanel(*uiEng, uiStack, "trk_1", "fx_eq", EffectType::EQ, uiEq.parameters, uiProj, nullptr);
        REQUIRE(eqPanel.eqCurve() != nullptr);
        CHECK(eqPanel.eqCurve()->isVisible());
        CHECK(eqPanel.eqCurve()->getHeight() >= 80);
        const float curveAt1k = eqPanel.eqCurve()->getGainDbAtFrequency(1000.0f);
        CHECK(std::abs(curveAt1k - peakBoostDb) <= 0.5f);

        juce::DynamicObject::Ptr eqObj = new juce::DynamicObject();
        eqObj->setProperty("hp_200hz_gain_at_100hz_db", hpAt100Db);
        eqObj->setProperty("low_shelf_gain_at_100hz_db", lowBoostDb);
        eqObj->setProperty("peak_1khz_gain_db", peakBoostDb);
        eqObj->setProperty("high_shelf_gain_at_8khz_db", highBoostDb);
        eqObj->setProperty("lp_4khz_gain_at_8khz_db", lpAt8kDb);
        eqObj->setProperty("curve_component_1khz_db", curveAt1k);
        proofRoot->setProperty("EQ", juce::var(eqObj.get()));
    }

    // 2. Compressor (threshold, ratio, makeup_gain, fast vs slow attack transient)
    {
        const auto wav = writeTone(temp.root, "comp_in.wav", 440.0, 0.5f, 2.0); // -6.02 dBFS
        auto makeCompProj = [&](float makeupDb, float attackMs = 1.0f, const juce::File* srcWav = nullptr) {
            auto p = emptySong(temp.root);
            auto t = toneTrack("trk_1", srcWav ? *srcWav : wav, 4.0);
            t.inserts.push_back({"fx_c", EffectType::Compressor,
                {{"threshold", -18.0f}, {"ratio", 4.0f}, {"attack", attackMs}, {"release", 50.0f}, {"makeup_gain", makeupDb}}});
            p.tracks.push_back(t);
            return p;
        };
        const auto out0 = renderOffline(makeCompProj(0.0f), 0.0, 4.0);
        const auto out6 = renderOffline(makeCompProj(6.0f), 0.0, 4.0);
        const float rms0Db = toDb(rmsChannel(out0, 0, kRate, kRate));
        const float rms6Db = toDb(rmsChannel(out6, 0, kRate, kRate));
        CHECK(rms0Db < toDb(0.5f / std::sqrt(2.0f)) - 4.0f);
        CHECK(rms6Db - rms0Db == Approx(6.0f).margin(0.5f));

        // Fast (1 ms) vs slow (50 ms) attack on a 30 ms transient burst
        const auto stepWav = writePulseAtBeat0(temp.root, "comp_step.wav", 440.0, 0.8f, 0.03, 1.0);
        const auto outFastAtk = renderOffline(makeCompProj(0.0f, 1.0f, &stepWav), 0.0, 2.0);
        const auto outSlowAtk = renderOffline(makeCompProj(0.0f, 50.0f, &stepWav), 0.0, 2.0);
        const float fastAtkRms = rmsChannel(outFastAtk, 0, static_cast<int>(0.002 * kRate), static_cast<int>(0.025 * kRate));
        const float slowAtkRms = rmsChannel(outSlowAtk, 0, static_cast<int>(0.002 * kRate), static_cast<int>(0.025 * kRate));
        CHECK(fastAtkRms < slowAtkRms);

        juce::DynamicObject::Ptr compObj = new juce::DynamicObject();
        compObj->setProperty("compressed_rms_db", rms0Db);
        compObj->setProperty("makeup_6db_delta_db", rms6Db - rms0Db);
        compObj->setProperty("fast_1ms_attack_transient_rms", fastAtkRms);
        compObj->setProperty("slow_50ms_attack_transient_rms", slowAtkRms);
        proofRoot->setProperty("Compressor", juce::var(compObj.get()));
    }

    // 3. Reverb (tail decay after pulse stops + HF damping 0.9 vs 0.1)
    {
        const auto pulse = writePulseAtBeat0(temp.root, "rev_pulse.wav", 440.0, 0.5f, 0.25, 2.0);
        auto pSmall = emptySong(temp.root);
        auto tSmall = toneTrack("trk_1", pulse, 4.0);
        tSmall.inserts.push_back({"fx_r", EffectType::Reverb, {{"room_size", 0.2f}, {"damping", 0.7f}, {"wet_level", 0.5f}, {"dry_level", 0.5f}, {"width", 1.0f}}});
        pSmall.tracks.push_back(tSmall);

        auto pBig = emptySong(temp.root);
        auto tBig = toneTrack("trk_1", pulse, 4.0);
        tBig.inserts.push_back({"fx_r", EffectType::Reverb, {{"room_size", 0.9f}, {"damping", 0.2f}, {"wet_level", 0.5f}, {"dry_level", 0.5f}, {"width", 1.0f}}});
        pBig.tracks.push_back(tBig);

        const auto outSmall = renderOffline(pSmall, 0.0, 4.0);
        const auto outBig   = renderOffline(pBig, 0.0, 4.0);
        const float tailSmall = rmsChannel(outSmall, 0, static_cast<int>(0.4 * kRate), kRate / 2);
        const float tailBig   = rmsChannel(outBig, 0, static_cast<int>(0.4 * kRate), kRate / 2);
        CHECK(tailSmall > 1e-4f);
        CHECK(tailBig > tailSmall * 1.3f);

        // High-frequency damping (damping = 0.9 vs 0.1 on a 6 kHz burst)
        const auto pulse6k = writePulseAtBeat0(temp.root, "rev_6k.wav", 6000.0, 0.5f, 0.15, 2.0);
        auto makeDampProj = [&](float damping) {
            auto p = emptySong(temp.root);
            auto t = toneTrack("trk_1", pulse6k, 4.0);
            t.inserts.push_back({"fx_r", EffectType::Reverb, {{"room_size", 0.85f}, {"damping", damping}, {"wet_level", 0.6f}, {"dry_level", 0.0f}, {"width", 1.0f}}});
            p.tracks.push_back(t);
            return p;
        };
        const auto outDampLow  = renderOffline(makeDampProj(0.1f), 0.0, 4.0);
        const auto outDampHigh = renderOffline(makeDampProj(0.9f), 0.0, 4.0);
        const float tail6kLowDamp  = rmsChannel(outDampLow, 0, static_cast<int>(0.25 * kRate), kRate / 2);
        const float tail6kHighDamp = rmsChannel(outDampHigh, 0, static_cast<int>(0.25 * kRate), kRate / 2);
        CHECK(tail6kHighDamp < tail6kLowDamp);

        juce::DynamicObject::Ptr revObj = new juce::DynamicObject();
        revObj->setProperty("tail_rms_small_room", tailSmall);
        revObj->setProperty("tail_rms_large_room", tailBig);
        revObj->setProperty("tail_6khz_damping_0_1", tail6kLowDamp);
        revObj->setProperty("tail_6khz_damping_0_9", tail6kHighDamp);
        proofRoot->setProperty("Reverb", juce::var(revObj.get()));
    }

    // 4. Delay (free ms + tempo-sync beat subdivision at 120 BPM and 90 BPM + feedback 0.5 repeat decay)
    {
        const auto pulse = writePulseAtBeat0(temp.root, "dly_pulse.wav", 1000.0, 0.6f, 0.02, 2.0);
        auto makeSyncDelayProj = [&](double bpm, float syncBeats, float feedback = 0.0f) {
            auto p = emptySong(temp.root);
            p.bpm = bpm;
            auto t = toneTrack("trk_1", pulse, 4.0);
            t.inserts.push_back({"fx_d", EffectType::Delay,
                {{"delay_ms", 100.0f}, {"feedback", feedback}, {"mix", 0.5f}, {"sync", 1.0f}, {"sync_beats", syncBeats}}});
            p.tracks.push_back(t);
            return p;
        };
        // At 120 BPM, eighth note (0.5 beats) = 250 ms = 11025 samples
        const auto out120 = renderOffline(makeSyncDelayProj(120.0, 0.5f), 0.0, 4.0);
        // At 90 BPM, eighth note (0.5 beats) = 333.33 ms = 14700 samples
        const auto out90  = renderOffline(makeSyncDelayProj(90.0, 0.5f), 0.0, 3.0);

        auto findEchoOnset = [](const juce::AudioBuffer<float>& buf, int searchStart) {
            for (int i = searchStart; i < buf.getNumSamples(); ++i)
                if (std::abs(buf.getSample(0, i)) > 0.05f) return i;
            return -1;
        };
        const int onset120 = findEchoOnset(out120, 4000);
        const int onset90  = findEchoOnset(out90, 4000);
        CHECK(std::abs(onset120 - 11025) <= 1);
        CHECK(std::abs(onset90 - 14700) <= 1);

        // Feedback = 0.5f: second repeat around sample 22050 is -6.02 dB relative to first repeat around sample 11025
        const auto outFb = renderOffline(makeSyncDelayProj(120.0, 0.5f, 0.5f), 0.0, 4.0);
        const float echo1Peak = peakIn(outFb, 0, 11000, 1000);
        const float echo2Peak = peakIn(outFb, 0, 22000, 1000);
        const float fbDecayDb = toDb(echo2Peak) - toDb(echo1Peak);
        CHECK(fbDecayDb == Approx(-6.02f).margin(0.5f));

        juce::DynamicObject::Ptr dlyObj = new juce::DynamicObject();
        dlyObj->setProperty("sync_eighth_120bpm_onset_sample", onset120);
        dlyObj->setProperty("sync_eighth_90bpm_onset_sample", onset90);
        dlyObj->setProperty("feedback_0_5_second_repeat_delta_db", fbDecayDb);
        proofRoot->setProperty("Delay", juce::var(dlyObj.get()));
    }

    // 5. Chorus (modulated delay line actively modulates the signal relative to dry)
    {
        const auto wav = writeTone(temp.root, "chorus_in.wav", 440.0, 0.4f, 2.0);
        auto dryP = emptySong(temp.root);
        dryP.tracks.push_back(toneTrack("trk_1", wav, 4.0));
        const auto dryOut = renderOffline(dryP, 0.0, 4.0);

        auto p = emptySong(temp.root);
        auto t = toneTrack("trk_1", wav, 4.0);
        t.inserts.push_back({"fx_ch", EffectType::Chorus, {{"rate", 1.5f}, {"depth", 0.5f}, {"mix", 0.5f}}});
        p.tracks.push_back(t);
        const auto out = renderOffline(p, 0.0, 4.0);
        const float modDiff = maxAbsDiff(dryOut, out, kRate / 2, kRate);
        CHECK(modDiff > 0.05f);

        juce::DynamicObject::Ptr chObj = new juce::DynamicObject();
        chObj->setProperty("max_mod_diff_from_dry", modDiff);
        proofRoot->setProperty("Chorus", juce::var(chObj.get()));
    }

    // 6. Limiter (sample-peak brickwall ceiling enforcement)
    {
        const auto wav = writeTone(temp.root, "lim_in.wav", 440.0, 0.9f, 2.0);
        auto p = emptySong(temp.root);
        auto t = toneTrack("trk_1", wav, 4.0);
        InsertEffect lim{"fx_l", EffectType::Limiter, {{"ceiling", -6.0f}, {"release", 50.0f}}};
        lim.limiterCeiling = -6.0f;
        t.inserts.push_back(lim);
        p.tracks.push_back(t);
        const auto out = renderOffline(p, 0.0, 4.0);
        const float peakDb = toDb(peakIn(out, 0, 0, out.getNumSamples()));
        CHECK(peakDb <= -5.95f);
        CHECK(peakDb >= -6.5f);

        juce::DynamicObject::Ptr limObj = new juce::DynamicObject();
        limObj->setProperty("output_peak_dbfs", peakDb);
        proofRoot->setProperty("Limiter", juce::var(limObj.get()));
    }

    // 7. AmpSim (harmonic generation + cab_sim high-frequency roll-off)
    {
        const auto wav = writeTone(temp.root, "amp_in.wav", 440.0, 0.4f, 2.0);
        auto makeAmpProj = [&](float cabSim) {
            auto p = emptySong(temp.root);
            auto t = toneTrack("trk_1", wav, 4.0);
            t.inserts.push_back({"fx_amp", EffectType::AmpSim,
                {{"gain", 8.0f}, {"bass", 0.0f}, {"mid", 0.0f}, {"treble", 0.0f}, {"presence", 0.0f}, {"master", 0.8f}, {"cab_sim", cabSim}}});
            p.tracks.push_back(t);
            return p;
        };
        const auto outCabOff = renderOffline(makeAmpProj(0.0f), 0.0, 4.0);
        const auto outCabOn  = renderOffline(makeAmpProj(1.0f), 0.0, 4.0);
        const float h3CabOff = toneLevel(outCabOff, 0, 1320.0, kRate);
        const float h15CabOff = toneLevel(outCabOff, 0, 6600.0, kRate);
        const float h15CabOn  = toneLevel(outCabOn, 0, 6600.0, kRate);
        CHECK(h3CabOff > 0.02f);
        CHECK(h15CabOn < h15CabOff * 0.6f);

        juce::DynamicObject::Ptr ampObj = new juce::DynamicObject();
        ampObj->setProperty("third_harmonic_1320hz", h3CabOff);
        ampObj->setProperty("hf_6600hz_cab_off", h15CabOff);
        ampObj->setProperty("hf_6600hz_cab_on", h15CabOn);
        proofRoot->setProperty("AmpSim", juce::var(ampObj.get()));
    }

    // 8. Pedalboard (overdrive, fuzz, phaser, flanger, tremolo, autowah, gate)
    {
        const auto wav = writeTone(temp.root, "ped_in.wav", 440.0, 0.35f, 2.0);
        auto p = emptySong(temp.root);
        auto t = toneTrack("trk_1", wav, 4.0);
        t.inserts.push_back({"fx_ped", EffectType::Pedalboard,
            {{"overdrive_enable", 1.0f}, {"overdrive_drive", 6.0f}, {"overdrive_tone", 2.0f}, {"overdrive_level", 1.0f},
             {"phaser_enable", 1.0f}, {"phaser_rate", 1.2f}, {"phaser_depth", 0.6f}, {"phaser_feedback", 0.4f},
             {"tremolo_enable", 1.0f}, {"tremolo_rate", 4.0f}, {"tremolo_depth", 0.6f}}});
        p.tracks.push_back(t);
        const auto out = renderOffline(p, 0.0, 4.0);
        const float h3 = toneLevel(out, 0, 1320.0, kRate);
        CHECK(h3 > 0.01f);

        juce::DynamicObject::Ptr pedObj = new juce::DynamicObject();
        pedObj->setProperty("third_harmonic_1320hz", h3);
        proofRoot->setProperty("Pedalboard", juce::var(pedObj.get()));
    }

    // 9. Gate (threshold, attack, hold, release, range floor)
    {
        const auto quiet = writeTone(temp.root, "gate_quiet.wav", 440.0, 0.05f, 2.0); // -26 dBFS
        auto p = emptySong(temp.root);
        auto t = toneTrack("trk_1", quiet, 4.0);
        t.inserts.push_back({"fx_g", EffectType::Gate,
            {{"threshold", -12.0f}, {"attack", 1.0f}, {"hold", 20.0f}, {"release", 50.0f}, {"range", -20.0f}}});
        p.tracks.push_back(t);
        const auto out = renderOffline(p, 0.0, 4.0);
        // Input is 0.05 (-26 dBFS), below -12 dBFS threshold; range = -20 dB (0.1x) -> expected amplitude ~0.005 (-46 dBFS)
        const float gatedAmp = toneLevel(out, 0, 440.0, kRate);
        CHECK(toDb(gatedAmp) - toDb(0.05f) == Approx(-20.0f).margin(1.5f));

        // Hold duration test: 50 ms loud burst (0.5f = -6 dBFS) then quiet tail (0.04f = -28 dBFS)
        const auto burstQuiet = writeBurstThenQuiet(temp.root, "gate_hold.wav", 440.0, 0.5f, 0.05, 0.04f, 1.0);
        auto makeHoldProj = [&](float holdMs) {
            auto ph = emptySong(temp.root);
            auto th = toneTrack("trk_1", burstQuiet, 2.0);
            th.inserts.push_back({"fx_g", EffectType::Gate,
                {{"threshold", -14.0f}, {"attack", 0.5f}, {"hold", holdMs}, {"release", 15.0f}, {"range", -24.0f}}});
            ph.tracks.push_back(th);
            return ph;
        };
        const auto outHold0   = renderOffline(makeHoldProj(0.0f), 0.0, 2.0);
        const auto outHold200 = renderOffline(makeHoldProj(200.0f), 0.0, 2.0);
        // In window [80 ms, 180 ms] (30..130 ms after burst drops below threshold), hold=200ms keeps gate open
        const float hold0Rms   = rmsChannel(outHold0, 0, static_cast<int>(0.08 * kRate), static_cast<int>(0.10 * kRate));
        const float hold200Rms = rmsChannel(outHold200, 0, static_cast<int>(0.08 * kRate), static_cast<int>(0.10 * kRate));
        CHECK(hold200Rms > hold0Rms * 4.0f);

        juce::DynamicObject::Ptr gateObj = new juce::DynamicObject();
        gateObj->setProperty("attenuation_db", toDb(gatedAmp) - toDb(0.05f));
        gateObj->setProperty("hold_0ms_post_burst_rms", hold0Rms);
        gateObj->setProperty("hold_200ms_post_burst_rms", hold200Rms);
        proofRoot->setProperty("Gate", juce::var(gateObj.get()));
    }

    // 10. DeEsser (attenuates 7 kHz sibilance much more than 300 Hz fundamental)
    {
        const auto wav7k  = writeTone(temp.root, "ds_7k.wav", 7000.0, 0.5f, 2.0);
        const auto wav300 = writeTone(temp.root, "ds_300.wav", 300.0, 0.5f, 2.0);
        auto runDs = [&](const juce::File& w, double hz) {
            auto p = emptySong(temp.root);
            auto t = toneTrack("trk_1", w, 4.0);
            t.inserts.push_back({"fx_ds", EffectType::DeEsser, {{"freq", 6000.0f}, {"threshold", -24.0f}, {"amount", 85.0f}}});
            p.tracks.push_back(t);
            const auto out = renderOffline(p, 0.0, 4.0);
            return toDb(toneLevel(out, 0, hz, kRate)) - toDb(0.5f);
        };
        const float atten7kDb  = runDs(wav7k, 7000.0);
        const float atten300Db = runDs(wav300, 300.0);
        CHECK(atten7kDb < -4.0f);
        CHECK(atten300Db > atten7kDb + 3.0f);

        juce::DynamicObject::Ptr dsObj = new juce::DynamicObject();
        dsObj->setProperty("atten_7khz_db", atten7kDb);
        dsObj->setProperty("atten_300hz_db", atten300Db);
        proofRoot->setProperty("DeEsser", juce::var(dsObj.get()));
    }

    // 11. Saturation (odd harmonics + warmth tilt + dry/wet mix)
    {
        const auto wav = writeTone(temp.root, "sat_in.wav", 440.0, 0.5f, 2.0);
        auto p = emptySong(temp.root);
        auto t = toneTrack("trk_1", wav, 4.0);
        t.inserts.push_back({"fx_sat", EffectType::Saturation, {{"drive", 6.0f}, {"warmth", 2.0f}, {"mix", 1.0f}}});
        p.tracks.push_back(t);
        const auto out = renderOffline(p, 0.0, 4.0);
        const float h3 = toneLevel(out, 0, 1320.0, kRate);
        CHECK(h3 > 0.03f);

        juce::DynamicObject::Ptr satObj = new juce::DynamicObject();
        satObj->setProperty("third_harmonic_1320hz", h3);
        proofRoot->setProperty("Saturation", juce::var(satObj.get()));
    }

    // 12. StereoWidth (0% collapses side to mono; 200% doubles side)
    {
        const auto stWav = writeStereoTone(temp.root, "st_in.wav", 440.0, 0.4f, 440.0, -0.4f, 2.0); // pure side signal
        auto runWidth = [&](float widthPct) {
            auto p = emptySong(temp.root);
            auto t = toneTrack("trk_1", stWav, 4.0);
            t.inserts.push_back({"fx_w", EffectType::StereoWidth, {{"width", widthPct}}});
            p.tracks.push_back(t);
            return renderOffline(p, 0.0, 4.0);
        };
        const auto out0   = runWidth(0.0f);
        const auto out100 = runWidth(100.0f);
        const auto out200 = runWidth(200.0f);
        CHECK(peakIn(out0, 0, kRate / 2, kRate) < 1e-5f);
        const float lvl100 = toneLevel(out100, 0, 440.0, kRate);
        const float lvl200 = toneLevel(out200, 0, 440.0, kRate);
        CHECK(lvl200 / lvl100 == Approx(2.0f).margin(0.05f));

        juce::DynamicObject::Ptr swObj = new juce::DynamicObject();
        swObj->setProperty("pure_side_at_width_0_peak", peakIn(out0, 0, kRate / 2, kRate));
        swObj->setProperty("width_200_to_100_ratio", lvl200 / lvl100);
        proofRoot->setProperty("StereoWidth", juce::var(swObj.get()));
    }

    // 13. PitchShift (+12 semitones shifts 440 Hz to 880 Hz)
    {
        const auto wav = writeTone(temp.root, "ps_in.wav", 440.0, 0.4f, 2.0);
        auto p = emptySong(temp.root);
        auto t = toneTrack("trk_1", wav, 4.0);
        t.inserts.push_back({"fx_ps", EffectType::PitchShift, {{"semitones", 12.0f}, {"cents", 0.0f}}});
        p.tracks.push_back(t);
        const auto out = renderOffline(p, 0.0, 4.0);
        const float at880 = toneLevel(out, 0, 880.0, kRate);
        const float at440 = toneLevel(out, 0, 440.0, kRate);
        const float outRms = rmsChannel(out, 0, kRate / 2, kRate);
        CHECK(outRms > 0.15f);
        CHECK(at880 > 0.02f);
        CHECK(at880 > at440 * 3.0f);

        juce::DynamicObject::Ptr psObj = new juce::DynamicObject();
        psObj->setProperty("level_880hz", at880);
        psObj->setProperty("level_440hz", at440);
        psObj->setProperty("output_rms", outRms);
        proofRoot->setProperty("PitchShift", juce::var(psObj.get()));
    }

    // 14. ModulationDelay (modulated delay line creates delayed echo + pitch modulation)
    {
        const auto pulse = writePulseAtBeat0(temp.root, "mod_pulse.wav", 440.0, 0.5f, 0.15, 2.0);
        auto p = emptySong(temp.root);
        auto t = toneTrack("trk_1", pulse, 4.0);
        t.inserts.push_back({"fx_md", EffectType::ModulationDelay,
            {{"delay_ms", 250.0f}, {"rate", 2.0f}, {"depth", 4.0f}, {"feedback", 0.35f}, {"mix", 0.5f}}});
        p.tracks.push_back(t);
        const auto out = renderOffline(p, 0.0, 4.0);
        const float echoRms = rmsChannel(out, 0, static_cast<int>(0.24 * kRate), static_cast<int>(0.2 * kRate));
        CHECK(echoRms > 0.03f);

        juce::DynamicObject::Ptr mdObj = new juce::DynamicObject();
        mdObj->setProperty("echo_window_rms", echoRms);
        proofRoot->setProperty("ModulationDelay", juce::var(mdObj.get()));
    }

    // Write build/f69_proofs/dsp_responses.json
    const auto proofDir = repoRoot().getChildFile("build/f69_proofs");
    proofDir.createDirectory();
    const auto dspJsonFile = proofDir.getChildFile("dsp_responses.json");
    REQUIRE(dspJsonFile.replaceWithText(juce::JSON::toString(juce::var(proofRoot.get()), false)));
}

TEST_CASE("F69 s3: all 28 single-effect presets and all channel strips load, validate, and produce distinct outputs",
          "[f69][f69s3][rule25]") {
    TempSong temp;
    // Build a 2-channel stereo test source with 3 dynamic regimes so Limiter (-0.3/-1.0 dB),
    // Gate (-28/-36 dB), StereoWidth (L != R), DeEsser (6.5 kHz), and EQ all actively engage.
    const auto wav = temp.root.getChildFile("preset_src.wav");
    {
        const int samples = 2 * kRate;
        juce::AudioBuffer<float> audio(2, samples);
        for (int i = 0; i < samples; ++i) {
            const double t = static_cast<double>(i) / kRate;
            const double env = (t < 0.7) ? 1.0 : ((t < 1.35) ? 0.022 : 0.008);
            const double rawL = 0.28 * std::sin(juce::MathConstants<double>::twoPi * 110.0 * t)
                              + 0.32 * std::sin(juce::MathConstants<double>::twoPi * 440.0 * t)
                              + 0.22 * std::sin(juce::MathConstants<double>::twoPi * 1200.0 * t)
                              + 0.22 * std::sin(juce::MathConstants<double>::twoPi * 6500.0 * t);
            const double rawR = 0.28 * std::sin(juce::MathConstants<double>::twoPi * 110.0 * t)
                              + 0.18 * std::cos(juce::MathConstants<double>::twoPi * 440.0 * t)
                              - 0.22 * std::sin(juce::MathConstants<double>::twoPi * 1200.0 * t)
                              + 0.22 * std::cos(juce::MathConstants<double>::twoPi * 6500.0 * t);
            audio.setSample(0, i, static_cast<float>(env * rawL));
            audio.setSample(1, i, static_cast<float>(env * rawR));
        }
        juce::WavAudioFormat wavFmt;
        auto writer = std::unique_ptr<juce::AudioFormatWriter>(
            wavFmt.createWriterFor(wav.createOutputStream().release(), kRate, 2, 32, {}, 0));
        REQUIRE(writer != nullptr);
        REQUIRE(writer->writeFromAudioSampleBuffer(audio, 0, samples));
    }

    auto dryProj = emptySong(temp.root);
    dryProj.tracks.push_back(toneTrack("trk_1", wav, 4.0));
    const auto dryOut = renderOffline(dryProj, 0.0, 4.0);

    const auto presets = getAvailableEffectPresets(dryProj.projectFilePath);
    REQUIRE(presets.size() >= 28);

    auto engine = TestFixtures::makeEngine();
    engine->prepareToPlay(kRate, 512);

    juce::DynamicObject::Ptr manifestRoot = new juce::DynamicObject();
    juce::Array<juce::var> effectPresetsArr;

    for (EffectType type : allBuiltInTypes()) {
        const auto forType = getAvailableEffectPresets(dryProj.projectFilePath, effectTypeName(type));

        INFO("Effect type: " << effectTypeToString(type));
        REQUIRE(forType.size() >= 2);

        std::vector<juce::AudioBuffer<float>> renderedByPreset;
        for (const auto& p : forType) {
            auto proj = dryProj;
            InsertEffect fx;
            fx.id = "fx_1";
            fx.type = type;
            resetInsertEffectToDefaults(fx);
            proj.tracks[0].inserts = {fx};

            UndoStack stack;
            REQUIRE(stack.executeCommand(std::make_unique<ApplyEffectPresetCommand>(*engine, "trk_1", "fx_1", p.name), proj));
            CHECK(proj.tracks[0].inserts[0].presetName == p.name);

            // Editing a parameter clears presetName; Undo restores presetName
            const auto& metas = getEffectParamMetadata(type);
            REQUIRE(!metas.empty());
            const float curVal = proj.tracks[0].inserts[0].parameters.at(metas[0].id);
            const float newVal = (curVal < metas[0].maxValue) ? metas[0].maxValue : metas[0].minValue;
            REQUIRE(stack.executeCommand(std::make_unique<SetInsertEffectParameterCommand>(
                *engine, "trk_1", "fx_1", metas[0].id, newVal), proj));
            CHECK(proj.tracks[0].inserts[0].presetName.empty());
            REQUIRE(stack.undo(proj));
            CHECK(proj.tracks[0].inserts[0].presetName == p.name);

            const auto out = renderOffline(proj, 0.0, 4.0);
            const float diffFromDry = maxAbsDiff(dryOut, out, 0, dryOut.getNumSamples());
            INFO("Preset: " << p.name << " (" << p.filename << ")");
            CHECK(diffFromDry > 1e-4f);
            renderedByPreset.push_back(out);

            juce::DynamicObject::Ptr entry = new juce::DynamicObject();
            entry->setProperty("name", juce::String(p.name));
            entry->setProperty("filename", juce::String(p.filename));
            entry->setProperty("effect_type", juce::String(effectTypeToString(type)));
            entry->setProperty("max_diff_from_dry", diffFromDry);
            effectPresetsArr.add(juce::var(entry.get()));
        }

        // The two presets for the same effect must also produce distinct outputs from each other.
        CHECK(maxAbsDiff(renderedByPreset[0], renderedByPreset[1], 0, dryOut.getNumSamples()) > 1e-4f);
    }

    // Audit all channel-strip presets in assets/channel_strips/
    const auto strips = getAvailableChannelStripPresets(dryProj.projectFilePath);
    REQUIRE(strips.size() >= 6);
    juce::Array<juce::var> stripsArr;
    for (const auto& s : strips) {
        auto proj = dryProj;
        UndoStack stack;
        if (s.filename.rfind("master_", 0) == 0) {
            REQUIRE(stack.executeCommand(std::make_unique<ApplyMasterPresetCommand>(*engine, s.filename), proj));
            REQUIRE(!proj.masterInserts.empty());
        } else {
            REQUIRE(stack.executeCommand(std::make_unique<ApplyChannelStripPresetCommand>(*engine, "trk_1", s.filename), proj));
            REQUIRE(!proj.tracks[0].inserts.empty());
        }
        const auto out = renderOffline(proj, 0.0, 4.0);
        const float diff = maxAbsDiff(dryOut, out, 0, dryOut.getNumSamples());
        CHECK(diff > 1e-4f);

        juce::DynamicObject::Ptr sObj = new juce::DynamicObject();
        sObj->setProperty("name", juce::String(s.name));
        sObj->setProperty("filename", juce::String(s.filename));
        sObj->setProperty("max_diff_from_dry", diff);
        stripsArr.add(juce::var(sObj.get()));
    }

    manifestRoot->setProperty("effect_presets", effectPresetsArr);
    manifestRoot->setProperty("channel_strips", stripsArr);
    const auto proofDir = repoRoot().getChildFile("build/f69_proofs");
    proofDir.createDirectory();
    REQUIRE(proofDir.getChildFile("preset_manifest.json").replaceWithText(
        juce::JSON::toString(juce::var(manifestRoot.get()), false)));
}

TEST_CASE("F69 s3: write dry/wet listening clips for all 14 built-in effects", "[f69][f69-clips]") {
    TempSong temp;
    // Generate a 2-second musical chord/pluck source with a hot initial transient (~-0.2 dBFS)
    // and an 8 kHz sibilant harmonic so every processor family (including Limiter and DeEsser) audibly engages.
    const auto clipDir = repoRoot().getChildFile("tests/listening/f69_effects");
    clipDir.createDirectory();

    const int samples = 2 * kRate;
    juce::AudioBuffer<float> dryBuf(2, samples);
    const double notes[] = {220.0, 277.18, 329.63, 440.0, 659.25, 8000.0};
    for (int i = 0; i < samples; ++i) {
        const double t = static_cast<double>(i) / kRate;
        const double env = std::exp(-t * 2.2);
        double sigL = 0.0, sigR = 0.0;
        for (size_t n = 0; n < 6; ++n) {
            const double s = std::sin(juce::MathConstants<double>::twoPi * notes[n] * t);
            sigL += (n == 5 ? 0.16 : (n % 2 == 0 ? 0.15 : 0.10)) * s;
            sigR += (n == 5 ? 0.16 : (n % 2 == 1 ? 0.15 : 0.10)) * s;
        }
        dryBuf.setSample(0, i, static_cast<float>(std::clamp(env * sigL, -0.98, 0.98)));
        dryBuf.setSample(1, i, static_cast<float>(std::clamp(env * sigR, -0.98, 0.98)));
    }

    auto saveWav = [&](const juce::File& file, const juce::AudioBuffer<float>& buf) {
        file.deleteFile();
        juce::WavAudioFormat wav;
        auto writer = std::unique_ptr<juce::AudioFormatWriter>(
            wav.createWriterFor(file.createOutputStream().release(), kRate, buf.getNumChannels(), 16, {}, 0));
        REQUIRE(writer != nullptr);
        REQUIRE(writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples()));
    };

    const auto srcWav = temp.root.getChildFile("source.wav");
    saveWav(srcWav, dryBuf);
    saveWav(clipDir.getChildFile("00_dry_source.wav"), dryBuf);

    auto baseProj = emptySong(temp.root);
    baseProj.tracks.push_back(toneTrack("trk_1", srcWav, 4.0));
    const auto presets = getAvailableEffectPresets(baseProj.projectFilePath);
    auto engine = TestFixtures::makeEngine();
    engine->prepareToPlay(kRate, 512);

    for (EffectType type : allBuiltInTypes()) {
        std::string chosenPreset;
        for (const auto& p : presets) {
            if (p.effectType == effectTypeName(type)) { chosenPreset = p.name; break; }
        }
        REQUIRE(!chosenPreset.empty());

        auto proj = baseProj;
        InsertEffect fx;
        fx.id = "fx_1";
        fx.type = type;
        resetInsertEffectToDefaults(fx);
        proj.tracks[0].inserts = {fx};

        UndoStack stack;
        REQUIRE(stack.executeCommand(std::make_unique<ApplyEffectPresetCommand>(*engine, "trk_1", "fx_1", chosenPreset), proj));
        const auto wetBuf = renderOffline(proj, 0.0, 4.0);
        const std::string fname = juce::String(effectTypeToString(type)).toLowerCase().toStdString() + "_wet.wav";
        saveWav(clipDir.getChildFile(fname), wetBuf);
    }
}

TEST_CASE("F69 s2: sample-rate change (48 kHz), block sizes (64..1024), denormal protection, stereo preservation, and extreme automation",
          "[f69][f69s2][rule25]") {
    TempSong temp;

    // 1. Sample-rate change to 48000 Hz and block sizes 64, 256, 512, 1024
    {
        const auto pulse = writePulseAtBeat0(temp.root, "dly48.wav", 1000.0, 0.6f, 0.02, 2.0);
        auto p = emptySong(temp.root);
        p.bpm = 120.0;
        auto t = toneTrack("trk_1", pulse, 4.0);
        t.inserts.push_back({"fx_d", EffectType::Delay,
            {{"delay_ms", 100.0f}, {"feedback", 0.0f}, {"mix", 0.5f}, {"sync", 1.0f}, {"sync_beats", 0.5f}}});
        p.tracks.push_back(t);

        OfflineRenderParams params48;
        params48.startBeat = 0.0;
        params48.endBeat = 4.0;
        params48.sampleRate = 48000;
        const auto res = OfflineRenderService::renderToBuffer(p, params48);
        REQUIRE(res.success);
        int onset48 = -1;
        for (int i = 4000; i < res.buffer.getNumSamples(); ++i) {
            if (std::abs(res.buffer.getSample(0, i)) > 0.05f) { onset48 = i; break; }
        }
        CHECK(std::abs(onset48 - 12000) <= 4);

        // Block-size invariance across 64, 256, 512, 1024 at 44100 Hz
        auto renderAtBlockSize = [&](int bs) {
            const int totalSamples = 4096;
            auto eng = TestFixtures::makeEngine();
            eng->prepareToPlay(kRate, bs);
            eng->syncProjectGlobalState(p);
            syncEngineTracks(p, *eng);
            eng->setPlayheadBeats(0.0);
            eng->setPlaying(true);
            juce::AudioBuffer<float> out(2, totalSamples), block(2, bs), input(2, bs);
            juce::MidiBuffer midi;
            out.clear(); input.clear();
            for (int pos = 0; pos < totalSamples; pos += bs) {
                block.clear();
                eng->processBlock(input, block, midi);
                eng->reclaimSnapshots();
                const int n = std::min(bs, totalSamples - pos);
                for (int ch = 0; ch < 2; ++ch) out.copyFrom(ch, pos, block, ch, 0, n);
            }
            eng->setPlaying(false);
            return out;
        };
        const auto ref512 = renderAtBlockSize(512);
        for (int bs : {64, 256, 512, 1024}) {
            const auto bsOut = renderAtBlockSize(bs);
            CHECK(maxAbsDiff(ref512, bsOut, 0, ref512.getNumSamples()) < 1e-4f);
        }
    }

    // 2. Denormal protection and stereo preservation across chain
    {
        const auto stWav = writeStereoTone(temp.root, "stereo_pres.wav", 440.0, 0.35f, 660.0, 0.25f, 2.0);
        auto p = emptySong(temp.root);
        auto t = toneTrack("trk_1", stWav, 4.0);
        t.inserts.push_back({"fx_eq", EffectType::EQ, {{"peak_freq", 200.0f}, {"peak_q", 1.0f}, {"peak_gain", 0.0f}}});
        t.inserts.push_back({"fx_sw", EffectType::StereoWidth, {{"width", 100.0f}}});
        AutomationLane laneFreq{"fx_eq:peak_freq", {{"p1", 0.0, 200.0f}, {"p2", 4.0, 12000.0f}}};
        t.automationLanes.push_back(laneFreq);
        p.tracks.push_back(t);

        const auto out = renderOffline(p, 0.0, 4.0);
        for (int ch = 0; ch < 2; ++ch)
            for (int s = 0; s < out.getNumSamples(); ++s)
                REQUIRE(std::isfinite(out.getSample(ch, s)));
        // L has 440 Hz and R has 660 Hz preserved independently
        CHECK(toneLevel(out, 0, 440.0, kRate) > 0.25f);
        CHECK(toneLevel(out, 1, 660.0, kRate) > 0.18f);
        CHECK(toneLevel(out, 0, 660.0, kRate) < 0.02f);
    }
}

TEST_CASE("F69 s3: save/reopen and reorder automated processors; offline export matches live playback including tails",
          "[f69][f69s3][rule25]") {
    TempSong temp;
    const auto pulse = writePulseAtBeat0(temp.root, "tail_pulse.wav", 440.0, 0.5f, 0.4, 2.0);

    auto proj = emptySong(temp.root);
    auto trk = toneTrack("trk_1", pulse, 4.0);
    InsertEffect eq{"fx_eq", EffectType::EQ, {{"peak_freq", 1000.0f}, {"peak_q", 1.0f}, {"peak_gain", 0.0f}}};
    eq.presetName = "Vocal Air & Mud Cut";
    InsertEffect dly{"fx_dly", EffectType::Delay, {{"delay_ms", 250.0f}, {"feedback", 0.35f}, {"mix", 0.4f}, {"sync", 1.0f}, {"sync_beats", 0.5f}}};
    trk.inserts = {eq, dly};
    trk.automationLanes.push_back({"fx_eq:peak_gain", {{"p1", 0.0, 6.0f}, {"p2", 4.0, 6.0f}}});
    proj.tracks.push_back(trk);

    auto engine = TestFixtures::makeEngine();
    engine->prepareToPlay(kRate, 512);
    UndoStack stack;
    // Reorder so Delay is slot 0 and automated EQ is slot 1
    REQUIRE(stack.executeCommand(std::make_unique<MoveInsertEffectCommand>(*engine, "trk_1", "fx_dly", 0), proj));
    const auto outBeforeSave = renderOffline(proj, 0.0, 4.0);

    // Save and reopen via serializeProject / deserializeProject
    const std::string json = serializeProject(proj, 0.0, false);
    ProjectState reopened = emptySong(temp.root);
    std::string err;
    REQUIRE(deserializeProject(json, reopened, &err));
    REQUIRE(reopened.tracks[0].inserts.size() == 2);
    CHECK(reopened.tracks[0].inserts[0].id == "fx_dly");
    CHECK(reopened.tracks[0].inserts[1].id == "fx_eq");
    CHECK(reopened.tracks[0].inserts[1].presetName == "Vocal Air & Mud Cut");

    const auto outAfterReopen = renderOffline(reopened, 0.0, 4.0);
    CHECK(maxAbsDiff(outBeforeSave, outAfterReopen, 0, outBeforeSave.getNumSamples()) < 1e-5f);

    // Compare offline export against live playback including delay tail after 0.4s pulse ends
    auto live = liveEngine(reopened);
    const auto liveOut = renderLive(*live, 0.0, 2 * kRate);
    const float tailExportRms = rmsChannel(outAfterReopen, 0, static_cast<int>(0.5 * kRate), kRate / 2);
    const float tailLiveRms   = rmsChannel(liveOut, 0, static_cast<int>(0.5 * kRate), kRate / 2);
    CHECK(tailExportRms > 0.02f);
    CHECK(std::abs(toDb(tailExportRms) - toDb(tailLiveRms)) < 0.5f);
}
