#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <common/RealTimeTripwire.h>
#include <engine/AudioEngine.h>
#include <engine/AudioMeasurements.h>
#include <engine/OfflineRenderService.h>
#include <shadow/ShadowState.h>
#include <state/CommandVocabulary.h>
#include <state/DrummerCharacterRegistry.h>
#include <state/DrummerPatternEngine.h>
#include <ui/TrackHeaderComponent.h>
#include "RtViolationCapture.h"

#include <cmath>
#include <set>

using namespace MusiqueBox;

namespace {

float velocityStdDev(const std::vector<MidiNote>& notes) {
    double mean = 0.0;
    for (const auto& note : notes) mean += note.velocity;
    mean /= static_cast<double>(notes.size());
    double variance = 0.0;
    for (const auto& note : notes) variance += (note.velocity - mean) * (note.velocity - mean);
    return static_cast<float>(std::sqrt(variance / static_cast<double>(notes.size())));
}

double meanHalfBeatOffset(const std::vector<MidiNote>& notes) {
    double total = 0.0;
    int count = 0;
    for (const auto& note : notes) {
        const double nearestHalf = std::round(note.startBeat - 0.5) + 0.5;
        const double offset = note.startBeat - nearestHalf;
        if (std::abs(offset) < 0.12) { total += offset; ++count; }
    }
    REQUIRE(count > 0);
    return total / count;
}

ProjectState drummerProject(const std::string& characterId) {
    ProjectState project;
    project.bpm = 120.0;
    Track track;
    track.id = "drums";
    track.name = characterId;
    track.type = TrackType::Drummer;
    track.drummerStyle = characterId;
    Region region;
    region.id = "pattern";
    region.startBeat = 0.0;
    region.lengthBeats = 4.0;
    region.midiNotes = DrummerPatternEngine::generate(characterId, .7f, .6f, 4.0, project.nextNoteId);
    track.regions.push_back(std::move(region));
    project.tracks.push_back(std::move(track));
    return project;
}

void fillTone(juce::AudioBuffer<float>& buffer) {
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        for (int i = 0; i < buffer.getNumSamples(); ++i)
            buffer.setSample(ch, i, .25f * std::sin(2.0 * juce::MathConstants<double>::pi * 440.0 * i / 48000.0));
}

} // namespace

TEST_CASE("F39c Sitting 3 - the eight shipped drummer characters are complete data", "[f39c][sitting3][drummer]") {
    const auto dir = juce::File::getCurrentWorkingDirectory().getChildFile("assets").getChildFile("drummers");
    const auto files = dir.findChildFiles(juce::File::findFiles, false, "*.json");
    REQUIRE(files.size() == 8);

    auto& registry = DrummerCharacterRegistry::getInstance();
    registry.loadCharactersFromDirectory(dir);
    std::set<std::string> ids;
    std::set<std::string> kits;
    for (const auto& file : files) {
        const auto json = juce::JSON::parse(file);
        REQUIRE(json.isObject());
        const auto id = json["id"].toString().toStdString();
        REQUIRE(registry.hasCharacter(id));
        const auto character = registry.getCharacter(id);
        ids.insert(character.id);
        kits.insert(character.kit);
        REQUIRE_FALSE(character.genre.empty());
        REQUIRE(character.ghostNoteProb >= 0.0f);
        REQUIRE(character.accentBoost > 0.0f);
        REQUIRE(character.velocityVar > 0.0f);
    }
    REQUIRE(ids.size() == 8);
    REQUIRE(kits.size() == 8);
}

TEST_CASE("F39c Sitting 3 - declared feel controls change generated performance", "[f39c][sitting3][drummer]") {
    auto& registry = DrummerCharacterRegistry::getInstance();
    const auto marcus = registry.getCharacter("marcus_metal");
    const auto chloe = registry.getCharacter("chloe_indie");
    int marcusId = 1, chloeId = 1;
    const auto marcusNotes = DrummerPatternEngine::generate(marcus, .7f, .5f, 32.0, marcusId);
    const auto chloeNotes = DrummerPatternEngine::generate(chloe, .7f, .5f, 32.0, chloeId);

    REQUIRE(marcusNotes.size() > chloeNotes.size());
    REQUIRE(velocityStdDev(chloeNotes) > velocityStdDev(marcusNotes));
    REQUIRE(meanHalfBeatOffset(marcusNotes) == Catch::Approx(marcus.pushPull).margin(.003));
    REQUIRE(meanHalfBeatOffset(chloeNotes) == Catch::Approx(chloe.pushPull + chloe.swingAmount / 6.0f).margin(.003));

    auto noGhosts = chloe;
    auto allGhosts = chloe;
    noGhosts.ghostNoteProb = 0.0f;
    allGhosts.ghostNoteProb = 1.0f;
    int noGhostId = 1, allGhostId = 1;
    const auto without = DrummerPatternEngine::generate(noGhosts, .7f, .5f, 8.0, noGhostId);
    const auto with = DrummerPatternEngine::generate(allGhosts, .7f, .5f, 8.0, allGhostId);
    REQUIRE(with.size() == without.size() + 8);
}

TEST_CASE("F39c Sitting 3 - character override, follow track, and persistence reach one path", "[f39c][sitting3][drummer]") {
    ProjectState project;
    Track bass; bass.id = "bass"; bass.type = TrackType::Midi;
    Region bassRegion; bassRegion.id = "bass_r"; bassRegion.lengthBeats = 16.0;
    bassRegion.midiNotes = {{"b1", 48, 1.25, .5, .8f}, {"b2", 48, 2.5, .5, .8f}};
    bass.regions.push_back(bassRegion);
    Track drums; drums.id = "drums"; drums.type = TrackType::Drummer; drums.drummerStyle = "jack_rock";
    project.tracks = {bass, drums};

    GenerateDrummerPatternCommand command("drums", "elvin_jazz", 16.0, "bass");
    REQUIRE(command.execute(project));
    const auto* result = findTrack(project, "drums");
    REQUIRE(result != nullptr);
    REQUIRE_FALSE(result->regions.empty());
    bool aligned = false;
    for (const auto& note : result->regions.front().midiNotes)
        if ((note.pitch == 36 || note.pitch == 38)
            && (std::abs(note.startBeat - 1.25) < .001 || std::abs(note.startBeat - 2.5) < .001)) aligned = true;
    REQUIRE(aligned);
    REQUIRE(result->regions.front().midiNotes.size()
            != DrummerPatternEngine::generate("jack_rock", .5f, .5f, 16.0, project.nextNoteId).size());

    findTrack(project, "drums")->drummerFollowTrackId = "bass";
    ProjectState restored;
    REQUIRE(deserializeProject(serializeProject(project, 0.0, false), restored));
    REQUIRE(findTrack(restored, "drums")->drummerFollowTrackId == "bass");
}

TEST_CASE("F39c Sitting 3 - Mateo uses Latin instruments and kit choice reaches audio", "[f39c][sitting3][drummer]") {
    int noteId = 1;
    const auto mateo = DrummerPatternEngine::generate("mateo_latin", .7f, .7f, 4.0, noteId);
    REQUIRE(std::any_of(mateo.begin(), mateo.end(), [](const MidiNote& n) { return n.pitch >= 67; }));

    OfflineRenderParams params; params.startBeat = 0.0; params.endBeat = 4.0; params.sampleRate = 44100;
    const auto rock = OfflineRenderService::renderToBuffer(drummerProject("jack_rock"), params);
    const auto electronic = OfflineRenderService::renderToBuffer(drummerProject("synthia_electronic"), params);
    REQUIRE(rock.success);
    REQUIRE(electronic.success);
    const auto rockMeasurement = AudioMeasurementCalculator::compute(rock.buffer, rock.sampleRate, 120.0);
    const auto electronicMeasurement = AudioMeasurementCalculator::compute(electronic.buffer, electronic.sampleRate, 120.0);
    REQUIRE_FALSE(rockMeasurement.silent);
    REQUIRE_FALSE(electronicMeasurement.silent);
    REQUIRE(std::abs(rockMeasurement.spectralCentroid - electronicMeasurement.spectralCentroid) > 20.0f);
}

TEST_CASE("F39c Sitting 3 - drummer audition is reachable and does not edit the track", "[f39c][sitting3][ui]") {
    Track source; source.id = "drums"; source.type = TrackType::Drummer; source.drummerStyle = "chloe_indie";
    TrackHeaderComponent header;
    header.setTrack(source);
    int heard = 0;
    header.onAuditionDrummer = [&](const MidiNote&) { ++heard; };
    header.auditionButtonForTest().onClick();
    header.serviceAuditionTimerForTest();
    REQUIRE(source.regions.empty());
    REQUIRE(heard > 0);

    const auto uiSource = juce::File::getCurrentWorkingDirectory().getChildFile("src").getChildFile("ui")
                              .getChildFile("TrackHeaderComponent.cpp").loadFileAsString();
    REQUIRE(uiSource.contains("Audition Drummer"));
    REQUIRE(uiSource.contains("GenerateDrummerPatternCommand"));
    REQUIRE(uiSource.contains("8.0"));
}

TEST_CASE("F39c Sitting 3 - all eight new effects allocate nothing while processing", "[f39c][sitting3][rt]") {
    constexpr double sampleRate = 48000.0;
    juce::AudioBuffer<float> buffer(2, 512);
    AmpSimulator amp; amp.prepare(sampleRate);
    Pedalboard pedals; pedals.prepare(sampleRate);
    SimpleNoiseGate gate; gate.prepare(sampleRate);
    SimpleDeEsser deEsser; deEsser.prepare(sampleRate);
    SimpleSaturation saturation; saturation.prepare(sampleRate);
    SimpleStereoWidth width; width.prepare(sampleRate);
    SimplePitchShift pitch; pitch.prepare(sampleRate);
    SimpleModulationDelay modulationDelay; modulationDelay.prepare(sampleRate);
    PedalboardParams pedalParams; pedalParams.overdriveEnable = 1.0f; pedalParams.flangerEnable = 1.0f;

    fillTone(buffer);
    juce::dsp::AudioBlock<float> block(buffer);
    juce::dsp::ProcessContextReplacing<float> context(block);
    ToccoTest::RtCapture capture;
    {
        ScopedRealTimeTripwire armed;
        amp.process(context, 5, 0, 0, 0, 0, 1, 1);
        pedals.process(context, pedalParams);
        gate.process(context, -40, 50);
        deEsser.process(context, 6500, -20, 75);
        saturation.process(context, 5, 2, 1);
        width.process(context, 125);
        pitch.process(context, 7, 0);
        modulationDelay.process(context, 20, 1, 3, .2f, .5f);
    }
    INFO(capture.describe());
    REQUIRE(capture.count() == 0);
}
