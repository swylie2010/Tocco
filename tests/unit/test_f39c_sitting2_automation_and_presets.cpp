#include <catch2/catch_test_macros.hpp>
#include <state/CommandVocabulary.h>
#include <state/EffectMetadata.h>
#include <shadow/ShadowState.h>
#include <engine/OfflineRenderService.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>

using namespace MusiqueBox;

namespace {
constexpr int sr = 44100;

std::string writeFixture(const juce::File& dir) {
    const juce::File file = dir.getChildFile("automation_fixture.wav");
    juce::WavAudioFormat format;
    std::unique_ptr<juce::AudioFormatWriter> writer(format.createWriterFor(
        new juce::FileOutputStream(file), sr, 2, 24, {}, 0));
    REQUIRE(writer != nullptr);
    juce::AudioBuffer<float> b(2, sr * 2);
    for (int i = 0; i < b.getNumSamples(); ++i) {
        const float hi = 0.25f * std::sin(2.0 * juce::MathConstants<double>::pi * 7000.0 * i / sr);
        const float low = 0.12f * std::sin(2.0 * juce::MathConstants<double>::pi * 220.0 * i / sr);
        b.setSample(0, i, hi + low);
        b.setSample(1, i, hi * 0.45f - low);
    }
    writer->writeFromAudioSampleBuffer(b, 0, b.getNumSamples());
    return file.getFullPathName().toStdString();
}

ProjectState projectFor(const std::string& wav, EffectType type,
                        std::map<std::string, float> parameters,
                        const std::string& automatedId, float from, float to,
                        bool master) {
    ProjectState p;
    p.bpm = 120.0;
    p.projectFilePath = juce::File(wav).getSiblingFile("proof.tocco").getFullPathName().toStdString();
    Track t; t.id = "trk_1"; t.type = TrackType::Audio;
    Region r; r.id = "rgn_1"; r.type = RegionType::Audio; r.startBeat = 0; r.lengthBeats = 4; r.fileReference = wav;
    Take take; take.takeId = "take_1"; take.fileReference = wav; r.takes.push_back(take); r.activeTakeId = take.takeId;
    t.regions.push_back(r);
    InsertEffect fx; fx.id = "fx_1"; fx.type = type; fx.parameters = std::move(parameters);
    AutomationLane lane; lane.parameterId = "fx_1:" + automatedId;
    lane.points = {{"p0", 0.0, from, "linear"}, {"p1", 4.0, to, "linear"}};
    if (master) { p.masterInserts.push_back(fx); p.masterAutomationLanes.push_back(lane); }
    else { t.inserts.push_back(fx); t.automationLanes.push_back(lane); }
    p.tracks.push_back(t);
    return p;
}

juce::AudioBuffer<float> render(const ProjectState& p) {
    OfflineRenderParams params; params.startBeat = 0; params.endBeat = 4; params.sampleRate = sr;
    auto result = OfflineRenderService::renderToBuffer(p, params);
    REQUIRE(result.success);
    return result.buffer;
}

float rmsWindow(const juce::AudioBuffer<float>& b, double beat) {
    const int start = static_cast<int>(beat * 0.5 * sr);
    return b.getRMSLevel(0, start, sr / 4);
}

float meanDifference(const juce::AudioBuffer<float>& a, int aStart,
                     const juce::AudioBuffer<float>& b, int bStart, int count) {
    double total = 0.0;
    for (int i = 0; i < count; ++i) total += std::abs(a.getSample(0, aStart + i) - b.getSample(0, bStart + i));
    return static_cast<float>(total / count);
}
}

TEST_CASE("F39c s2: automation ids are derived from EffectMetadata", "[f39c][f39c_sitting2]") {
    for (EffectType type : {EffectType::EQ, EffectType::Compressor, EffectType::Reverb, EffectType::Delay,
                            EffectType::Chorus, EffectType::Limiter, EffectType::AmpSim, EffectType::Pedalboard,
                            EffectType::Gate, EffectType::DeEsser, EffectType::Saturation, EffectType::StereoWidth,
                            EffectType::PitchShift, EffectType::ModulationDelay}) {
        const auto ids = getAutomatableEffectParameterIds(type);
        const auto& metadata = getEffectParamMetadata(type);
        REQUIRE(ids.size() == metadata.size());
        for (size_t i = 0; i < ids.size(); ++i) REQUIRE(ids[i] == metadata[i].id);
    }
}

TEST_CASE("F39c s2: every new effect reads its fx_N parameter lane on tracks and master", "[f39c][f39c_sitting2][automation]") {
    const juce::File dir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_f39c_s2");
    dir.createDirectory();
    const std::string wav = writeFixture(dir);
    struct Row { EffectType type; const char* id; float from, to; std::map<std::string,float> params; };
    const std::vector<Row> rows = {
        {EffectType::AmpSim,"gain",1.0f,9.0f,{{"gain",1.0f},{"master",1.0f},{"cab_sim",1.0f}}},
        {EffectType::Pedalboard,"overdrive_drive",1.0f,9.0f,{{"overdrive_enable",1.0f},{"overdrive_drive",1.0f},{"overdrive_level",1.0f}}},
        {EffectType::Gate,"threshold",-20.0f,0.0f,{{"threshold",-20.0f},{"release",10.0f}}},
        {EffectType::DeEsser,"threshold",-10.0f,-40.0f,{{"freq",7000.0f},{"threshold",-10.0f},{"amount",100.0f}}},
        {EffectType::Saturation,"drive",1.0f,10.0f,{{"drive",1.0f},{"mix",1.0f}}},
        {EffectType::StereoWidth,"width",0.0f,200.0f,{{"width",0.0f}}},
        {EffectType::PitchShift,"semitones",0.0f,12.0f,{{"semitones",0.0f},{"cents",0.0f}}},
        {EffectType::ModulationDelay,"mix",0.0f,1.0f,{{"delay_ms",30.0f},{"rate",1.0f},{"depth",4.0f},{"feedback",0.2f},{"mix",0.0f}}}
    };
    for (const auto& row : rows) {
        INFO("parameter " << row.id);
        auto track = render(projectFor(wav, row.type, row.params, row.id, row.from, row.to, false));
        auto master = render(projectFor(wav, row.type, row.params, row.id, row.from, row.to, true));
        const int beat1 = sr / 2, beat3 = 3 * sr / 2, window = sr / 4;
        REQUIRE(meanDifference(track, beat1, track, beat3, window) > 0.001f);
        REQUIRE(meanDifference(master, beat1, master, beat3, window) > 0.001f);
        REQUIRE(meanDifference(track, beat1, master, beat1, window) < 0.025f);
    }

    // At 100% amount the declared reduction floor is 15% (-16.48 dB). A
    // -10 -> -40 dB threshold sweep must therefore make the later 7 kHz window
    // at least 6 dB quieter; this expectation is arithmetic on 1-.85, not read
    // back from the render.
    auto deesser = render(projectFor(wav, EffectType::DeEsser,
        {{"freq",7000.0f},{"threshold",-10.0f},{"amount",100.0f}}, "threshold", -10.0f, -40.0f, false));
    REQUIRE(20.0f * std::log10(rmsWindow(deesser, 3.0) / rmsWindow(deesser, 1.0)) < -6.0f);
}

TEST_CASE("F39c s2: shipped insert presets are exact channel-strip data", "[f39c][f39c_sitting2][presets]") {
    auto files = juce::File("assets/channel_strips").findChildFiles(juce::File::findFiles, false, "effect_*.json");
    REQUIRE(files.size() == 8);
    int ampCount = 0;
    for (const auto& file : files) {
        const juce::var json = juce::JSON::parse(file);
        auto* declared = json["inserts"].getArray();
        REQUIRE(declared != nullptr);
        InsertEffect fx;
        REQUIRE(loadSingleInsertPreset(file, fx));
        if (fx.type == EffectType::AmpSim) ++ampCount;
        auto* params = declared->getReference(0)["parameters"].getDynamicObject();
        REQUIRE(params != nullptr);
        REQUIRE(fx.parameters.size() == static_cast<size_t>(params->getProperties().size()));
        for (const auto& property : params->getProperties()) {
            REQUIRE(fx.parameters.at(property.name.toString().toStdString()) == static_cast<float>(property.value));
        }
    }
    REQUIRE(ampCount == 4);

    ProjectState p;
    AutomationLane lane; lane.parameterId = "fx_1:gain"; lane.points.push_back({"p", 1, 7, "linear"});
    p.masterAutomationLanes.push_back(lane);
    auto json = serializeProject(p, 0.0, false);
    ProjectState back;
    std::string error;
    REQUIRE(deserializeProject(json, back, &error));
    REQUIRE(back.masterAutomationLanes.size() == 1);
    REQUIRE(back.masterAutomationLanes[0].parameterId == lane.parameterId);
}
