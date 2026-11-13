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

/** Mean distance of every note but `skipPitch` from its nearest sixteenth. */
double meanSixteenthOffset(const std::vector<MidiNote>& notes, int skipPitch) {
    double total = 0.0;
    int count = 0;
    for (const auto& note : notes) {
        if (note.pitch == skipPitch) continue;
        total += note.startBeat - std::round(note.startBeat * 4.0) / 4.0;
        ++count;
    }
    REQUIRE(count > 0);
    return total / count;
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
    drummer_cmd::applyStyle(track, characterId);   // F65: a style brings its kit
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
    // F65: the eight files are drum charts now. "Eight kits" was eight labels over one
    // pitched hum; the three real kits are DrumKits.h, and each file must name one.
    const auto dir = juce::File::getCurrentWorkingDirectory().getChildFile("assets").getChildFile("drummers");
    const auto files = dir.findChildFiles(juce::File::findFiles, false, "*.json");
    REQUIRE(files.size() >= 8);   // R38 added half_time; the rule is below: every file a complete, distinct style

    std::set<std::string> ids;
    for (const auto& file : files) {
        DrummerCharacter character;
        INFO(file.getFileName());
        REQUIRE(DrummerCharacterRegistry::parseCharacter(juce::JSON::parse(file), character).empty());
        ids.insert(character.id);
        REQUIRE(findDrumKit(character.kit) != nullptr);
        REQUIRE_FALSE(character.description.empty());
        REQUIRE_FALSE(character.groove.empty());
        REQUIRE(character.velocityVar > 0.0f);
    }
    REQUIRE(ids.size() == static_cast<size_t>(files.size()));
}

TEST_CASE("F39c Sitting 3 - declared feel controls change generated performance", "[f39c][sitting3][drummer]") {
    // F65: the same four promises, stated on the styles that replaced Marcus and Chloe:
    // the heavy style plays more, the looser style varies its velocity more, and
    // push/pull and swing land the off-beats exactly where the style says.
    auto& registry = DrummerCharacterRegistry::getInstance();
    const auto heavy = *registry.findCharacter("heavy_rock");
    const auto sparse = *registry.findCharacter("sparse");
    DrummerRecipe r; r.intensity = .7f; r.complexity = .5f; r.fills = 0.0f;
    int heavyId = 1, sparseId = 1;
    const auto heavyNotes = DrummerPatternEngine::generate(heavy, r, 32.0, 4, heavyId).notes;
    const auto sparseNotes = DrummerPatternEngine::generate(sparse, r, 32.0, 4, sparseId).notes;
    REQUIRE(heavyNotes.size() > sparseNotes.size());
    // 2026-10-16: looseness is measured on ONE chart. Across two styles the spread is
    // mostly their written accents (sparse 0.079 vs heavy 0.081 with sparse's looseness
    // twice heavy's), which says nothing about the control.
    REQUIRE(sparse.velocityVar > heavy.velocityVar);
    auto loose = heavy; loose.velocityVar = sparse.velocityVar;
    int looseId = 1;
    REQUIRE(velocityStdDev(DrummerPatternEngine::generate(loose, r, 32.0, 4, looseId).notes) > velocityStdDev(heavyNotes));

    auto late = heavy; late.pushPull = 0.03f; late.swingAmount = 0.0f;
    auto swung = heavy; swung.pushPull = 0.0f; swung.swingAmount = 0.6f; swung.swingGrid = 8;
    DrummerRecipe busy = r; busy.complexity = 1.0f;
    int lateId = 1, swungId = 1;
    // The kick holds the grid; push/pull moves the rest of the kit (DrummerPatternEngine::emit).
    const int kick = findDrumKit(heavy.kit)->keyFor(DrumPiece::Kick);
    const auto lateNotes = DrummerPatternEngine::generate(late, busy, 8.0, 4, lateId).notes;
    REQUIRE(meanSixteenthOffset(lateNotes, kick) == Catch::Approx(0.03).margin(.003));
    for (const auto& n : lateNotes) if (n.pitch == kick) CHECK(n.startBeat * 4.0 == Catch::Approx(std::round(n.startBeat * 4.0)).margin(1e-6));
    REQUIRE(meanHalfBeatOffset(DrummerPatternEngine::generate(swung, busy, 8.0, 4, swungId).notes) == Catch::Approx(0.6 / 6.0).margin(.003));
}

TEST_CASE("F39c Sitting 3 - character override, follow track, and persistence reach one path", "[f39c][sitting3][drummer]") {
    ProjectState project;
    Track bass; bass.id = "bass"; bass.type = TrackType::Midi;
    Region bassRegion; bassRegion.id = "bass_r"; bassRegion.lengthBeats = 16.0;
    // F65 s2: four or more hits, or the follower says "too few to follow" instead of guessing.
    bassRegion.midiNotes = {{"b1", 48, 1.25, .5, .8f}, {"b2", 48, 2.5, .5, .8f},
                            {"b3", 48, 5.25, .5, .8f}, {"b4", 48, 6.5, .5, .8f}};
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
