#include <catch2/catch_test_macros.hpp>
#include "state/StalenessEvaluator.h"
#include "state/StateModels.h"
#include "agent/GuestServiceClient.h"
#include <juce_core/juce_core.h>

using namespace state;
using namespace MusiqueBox;

static Region createMockGeneratedRegion() {
    Region r;
    r.id = "reg_vocal_1";
    r.name = "Lead Vocal Take 1";
    r.type = RegionType::Audio;
    r.isGenerated = true;
    r.sourceMidiTrackId = "trk_melody";
    r.sourceMidiRegionId = "reg_melody_1";
    r.startBeat = 0.0;
    r.lengthBeats = 4.0;
    r.voiceId = "voice_alice";
    r.modelVersion = "1.0";

    // Create matching project & payload
    ProjectState proj;
    proj.bpm = 120.0;
    proj.keyRoot = "C";
    proj.keyScale = "major";

    Track trk;
    trk.id = "trk_melody";
    trk.name = "Melody Track";
    trk.type = TrackType::Midi;

    Region mreg;
    mreg.id = "reg_melody_1";
    mreg.type = RegionType::Midi;
    mreg.startBeat = 0.0;
    mreg.lengthBeats = 4.0;

    MidiNote n1;
    n1.id = "note_1";
    n1.pitch = 60; // C4
    n1.startBeat = 0.0;
    n1.lengthBeats = 1.0;
    n1.lyric = "Hello";
    mreg.midiNotes.push_back(n1);

    MidiNote n2;
    n2.id = "note_2";
    n2.pitch = 62; // D4
    n2.startBeat = 1.0;
    n2.lengthBeats = 1.0;
    n2.lyric = "world";
    mreg.midiNotes.push_back(n2);

    trk.regions.push_back(mreg);
    proj.tracks.push_back(trk);

    GuestServiceClient client(proj);
    juce::File dummyFile("");
    juce::var payloadVar = client.createSingingPayload(proj, "trk_melody", "reg_melody_1", 0.0, 4.0, dummyFile, 44100);
    r.singingRequestPayload = juce::JSON::toString(payloadVar).toStdString();

    return r;
}

static ProjectState createMockProject(const Region& vocalRegion) {
    ProjectState proj;
    proj.bpm = 120.0;
    proj.keyRoot = "C";
    proj.keyScale = "major";

    Track trk;
    trk.id = "trk_melody";
    trk.name = "Melody Track";
    trk.type = TrackType::Midi;

    Region mreg;
    mreg.id = "reg_melody_1";
    mreg.type = RegionType::Midi;
    mreg.startBeat = 0.0;
    mreg.lengthBeats = 4.0;

    MidiNote n1;
    n1.id = "note_1";
    n1.pitch = 60; // C4
    n1.startBeat = 0.0;
    n1.lengthBeats = 1.0;
    n1.lyric = "Hello";
    mreg.midiNotes.push_back(n1);

    MidiNote n2;
    n2.id = "note_2";
    n2.pitch = 62; // D4
    n2.startBeat = 1.0;
    n2.lengthBeats = 1.0;
    n2.lyric = "world";
    mreg.midiNotes.push_back(n2);

    trk.regions.push_back(mreg);
    proj.tracks.push_back(trk);

    Track vtrk;
    vtrk.id = "trk_vocal";
    vtrk.name = "Vocal Track";
    vtrk.type = TrackType::Audio;
    vtrk.regions.push_back(vocalRegion);
    proj.tracks.push_back(vtrk);

    return proj;
}

TEST_CASE("evaluateStaleness unit tests", "[staleness]") {
    SECTION("Non-generated region is never stale") {
        ProjectState proj;
        Region r;
        r.isGenerated = false;

        auto res = evaluateStaleness(proj, r);
        REQUIRE_FALSE(res.isStale);
        REQUIRE(res.cause == StalenessResult::Cause::NeverGenerated);
        REQUIRE(res.reason.empty());
    }

    SECTION("Unchanged project is fresh") {
        Region vocalReg = createMockGeneratedRegion();
        ProjectState proj = createMockProject(vocalReg);

        auto res = evaluateStaleness(proj, vocalReg);
        REQUIRE_FALSE(res.isStale);
        REQUIRE(res.cause == StalenessResult::Cause::Fresh);
        REQUIRE(res.reason.empty());
    }

    SECTION("Moving one note pitch makes region stale with honest reason") {
        Region vocalReg = createMockGeneratedRegion();
        ProjectState proj = createMockProject(vocalReg);

        // Mutate pitch of note 1
        proj.tracks[0].regions[0].midiNotes[0].pitch = 64; // E4

        auto res = evaluateStaleness(proj, vocalReg);
        REQUIRE(res.isStale);
        REQUIRE(res.cause == StalenessResult::Cause::PayloadDiffers);
        REQUIRE(res.reason == "1 note pitch changed.");
    }

    SECTION("Changing one lyric makes region stale with honest reason") {
        Region vocalReg = createMockGeneratedRegion();
        ProjectState proj = createMockProject(vocalReg);

        // Mutate lyric of note 2
        proj.tracks[0].regions[0].midiNotes[1].lyric = "friend";

        auto res = evaluateStaleness(proj, vocalReg);
        REQUIRE(res.isStale);
        REQUIRE(res.cause == StalenessResult::Cause::PayloadDiffers);
        REQUIRE(res.reason == "1 lyric changed.");
    }

    SECTION("Deleting source region makes region stale with SourceGone cause") {
        Region vocalReg = createMockGeneratedRegion();
        ProjectState proj = createMockProject(vocalReg);

        // Clear MIDI regions from source track
        proj.tracks[0].regions.clear();

        auto res = evaluateStaleness(proj, vocalReg);
        REQUIRE(res.isStale);
        REQUIRE(res.cause == StalenessResult::Cause::SourceGone);
        REQUIRE(res.reason == "The source MIDI region for this vocal take was deleted.");
    }

    SECTION("Deleting source track makes region stale with SourceGone cause") {
        Region vocalReg = createMockGeneratedRegion();
        ProjectState proj = createMockProject(vocalReg);

        // Remove track 0 (the source track)
        proj.tracks.erase(proj.tracks.begin());

        auto res = evaluateStaleness(proj, vocalReg);
        REQUIRE(res.isStale);
        REQUIRE(res.cause == StalenessResult::Cause::SourceGone);
        REQUIRE(res.reason == "The source MIDI track for this vocal take was deleted.");
    }

    SECTION("Unparseable stored payload is stale") {
        Region vocalReg = createMockGeneratedRegion();
        vocalReg.singingRequestPayload = "{invalid json!!!";
        ProjectState proj = createMockProject(vocalReg);

        auto res = evaluateStaleness(proj, vocalReg);
        REQUIRE(res.isStale);
        REQUIRE(res.cause == StalenessResult::Cause::PayloadDiffers);
        REQUIRE(res.reason == "Stored singing request payload is unparseable JSON.");
    }

    SECTION("Save/load round-trip with no edits remains fresh") {
        Region vocalReg = createMockGeneratedRegion();
        ProjectState proj = createMockProject(vocalReg);

        // Round-trip payload through juce::JSON parse and re-stringify
        juce::var parsed = juce::JSON::parse(vocalReg.singingRequestPayload);
        vocalReg.singingRequestPayload = juce::JSON::toString(parsed).toStdString();

        auto res = evaluateStaleness(proj, vocalReg);
        REQUIRE_FALSE(res.isStale);
        REQUIRE(res.cause == StalenessResult::Cause::Fresh);
        REQUIRE(res.reason.empty());
    }

    SECTION("Excluded fields (filePath) diff does not trigger staleness") {
        Region vocalReg = createMockGeneratedRegion();
        ProjectState proj = createMockProject(vocalReg);

        // Change stored payload's filePath property
        juce::var parsed = juce::JSON::parse(vocalReg.singingRequestPayload);
        parsed.getDynamicObject()->setProperty("filePath", juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("different").getChildFile("audio.wav").getFullPathName());
        vocalReg.singingRequestPayload = juce::JSON::toString(parsed).toStdString();

        auto res = evaluateStaleness(proj, vocalReg);
        REQUIRE_FALSE(res.isStale);
        REQUIRE(res.cause == StalenessResult::Cause::Fresh);
    }
}
