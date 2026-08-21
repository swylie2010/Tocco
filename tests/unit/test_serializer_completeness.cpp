#include <catch2/catch_test_macros.hpp>
#include "shadow/ShadowState.h"
#include "state/StateModels.h"
#include <juce_core/juce_core.h>

using namespace MusiqueBox;

TEST_CASE("Serializer completeness unit tests", "[serializer]") {
    SECTION("ProjectState, Track, Region, and Take round-trip with non-default values") {
        ProjectState original;
        original.bpm = 142.5;
        original.timeSignatureNumerator = 7;
        original.timeSignatureDenominator = 8;
        original.masterVolumeDb = -3.5f;
        original.masterMuted = true;
        original.masterDimmed = true;
        original.masterOutputPair = 2;
        original.metronomeEnabled = true;
        original.countInEnabled = true;
        original.keyRoot = "F#";
        original.keyScale = "minor";
        original.projectTuning = "24_edo";
        original.defaultVoiceId = "fable-tenor-v2";
        original.loopStart = 8.0;
        original.loopEnd = 16.0;
        original.loopActive = true;
        original.punchInBeat = 12.0;
        original.punchOutBeat = 14.0;
        original.punchEnabled = true;
        original.nextTrackId = 42;
        original.nextRegionId = 101;
        original.nextTakeId = 55;
        original.nextNoteId = 200;
        original.nextControllerId = 300;
        original.nextAutomationPointId = 400;
        original.nextInsertId = 500;

        Track track1;
        track1.id = "trk_1";
        track1.name = "Lead Audio Track";
        track1.type = TrackType::Audio;
        track1.volumeDb = -6.0f;
        track1.pan = -0.5f;
        track1.isMuted = true;
        track1.isSoloed = false;
        track1.isArmed = true;
        track1.synthAttack = 0.012f;
        track1.synthDecay = 0.25f;
        track1.synthSustain = 0.4f;
        track1.synthRelease = 0.3f;
        track1.synthWaveShape = 2;
        track1.drummerStyle = "Jazz";
        track1.drummerIntensity = 0.8f;
        track1.drummerComplexity = 0.7f;
        track1.inputChannel = 2;
        track1.inputDeviceId = "in_dev_1";
        track1.rowHeight = 72.0f;
        track1.colorHex = "#FF5500";
        track1.sfzPath = "path/to/instrument.sfz";
        track1.isTimebaseMusical = false;
        track1.voiceId = "tenor_solo";
        track1.automationMode = TrackAutomationMode::Latch;
        track1.outputTrackId = "bus_1";
        track1.vcaGroup = 3;

        AuxSend send1;
        send1.targetTrackId = "bus_reverb";
        send1.sendLevelDb = -12.0f;
        send1.isPreFader = true;
        send1.isBypassed = false;
        track1.sends.push_back(send1);

        AutomationLane lane1;
        lane1.parameterId = "volume";
        AutomationPoint pt1;
        pt1.id = "ap_1";
        pt1.beat = 2.0;
        pt1.value = 0.75f;
        lane1.points.push_back(pt1);
        track1.automationLanes.push_back(lane1);

        Region region1;
        region1.id = "rgn_1";
        region1.type = RegionType::Audio;
        region1.name = "Vocal Lead Take";
        region1.startBeat = 4.0;
        region1.lengthBeats = 8.0;
        region1.clipStartBeat = 1.0;
        region1.loopOriginalBpm = 142.5;
        region1.gain = 1.2f;
        region1.fadeInBeats = 0.5;
        region1.fadeOutBeats = 0.5;
        region1.loopEnabled = true;
        region1.loopLengthBeats = 4.0;
        region1.fileReference = "recorded_audio/vocal_lead.wav";
        region1.isGenerated = true;
        region1.voiceId = "tenor_solo";
        region1.modelVersion = "2.1";
        region1.singingRequestPayload = "{\"test\":true}";
        region1.sourceMidiTrackId = "trk_midi_1";
        region1.sourceMidiRegionId = "rgn_midi_1";
        region1.activeTakeId = "take_101";

        Take take1;
        take1.takeId = "take_101";
        take1.label = "Pass 1 Tuned";
        take1.source = TakeSource::Edited;
        take1.createdAtMs = 1700000000000LL;
        take1.fileReference = "recorded_audio/tuned_vocal_lead.wav";
        take1.pitchProfileJson = "{\"notes\":[{\"pitch\":60,\"cents\":12.5}]}";
        region1.takes.push_back(take1);

        track1.regions.push_back(region1);
        original.tracks.push_back(track1);

        VcaGroup vca1;
        vca1.id = 3;
        vca1.name = "Vocals VCA";
        vca1.volumeDb = -1.5f;
        vca1.isMuted = false;
        vca1.isSoloed = true;
        original.vcaGroups.push_back(vca1);

        std::string jsonStr = serializeProject(original, 4.0, false, false);
        ProjectState loaded;
        bool parseOk = deserializeProject(jsonStr, loaded);

        REQUIRE(parseOk);
        REQUIRE(loaded.bpm == original.bpm);
        REQUIRE(loaded.timeSignatureNumerator == original.timeSignatureNumerator);
        REQUIRE(loaded.timeSignatureDenominator == original.timeSignatureDenominator);
        REQUIRE(loaded.masterVolumeDb == original.masterVolumeDb);
        REQUIRE(loaded.masterMuted == original.masterMuted);
        REQUIRE(loaded.masterDimmed == original.masterDimmed);
        REQUIRE(loaded.masterOutputPair == original.masterOutputPair);
        REQUIRE(loaded.metronomeEnabled == original.metronomeEnabled);
        REQUIRE(loaded.countInEnabled == original.countInEnabled);
        REQUIRE(loaded.keyRoot == original.keyRoot);
        REQUIRE(loaded.keyScale == original.keyScale);
        REQUIRE(loaded.projectTuning == original.projectTuning);
        REQUIRE(loaded.defaultVoiceId == original.defaultVoiceId);
        REQUIRE(loaded.loopStart == original.loopStart);
        REQUIRE(loaded.loopEnd == original.loopEnd);
        REQUIRE(loaded.loopActive == original.loopActive);
        REQUIRE(loaded.punchInBeat == original.punchInBeat);
        REQUIRE(loaded.punchOutBeat == original.punchOutBeat);
        REQUIRE(loaded.punchEnabled == original.punchEnabled);
        REQUIRE(loaded.nextTrackId == original.nextTrackId);
        REQUIRE(loaded.nextRegionId == original.nextRegionId);
        REQUIRE(loaded.nextTakeId == original.nextTakeId);

        REQUIRE(loaded.tracks.size() == 1);
        const auto& tLoaded = loaded.tracks[0];
        REQUIRE(tLoaded.id == track1.id);
        REQUIRE(tLoaded.name == track1.name);
        REQUIRE(tLoaded.type == track1.type);
        REQUIRE(tLoaded.volumeDb == track1.volumeDb);
        REQUIRE(tLoaded.pan == track1.pan);
        REQUIRE(tLoaded.isMuted == track1.isMuted);
        REQUIRE(tLoaded.isArmed == track1.isArmed);
        REQUIRE(tLoaded.rowHeight == track1.rowHeight);
        REQUIRE(tLoaded.colorHex == track1.colorHex);
        REQUIRE(tLoaded.voiceId == track1.voiceId);
        REQUIRE(tLoaded.automationMode == track1.automationMode);
        REQUIRE(tLoaded.outputTrackId == track1.outputTrackId);
        REQUIRE(tLoaded.vcaGroup == track1.vcaGroup);

        REQUIRE(tLoaded.sends.size() == 1);
        REQUIRE(tLoaded.sends[0].targetTrackId == send1.targetTrackId);
        REQUIRE(tLoaded.sends[0].sendLevelDb == send1.sendLevelDb);

        REQUIRE(tLoaded.automationLanes.size() == 1);
        REQUIRE(tLoaded.automationLanes[0].parameterId == lane1.parameterId);
        REQUIRE(tLoaded.automationLanes[0].points.size() == 1);
        REQUIRE(tLoaded.automationLanes[0].points[0].value == pt1.value);

        REQUIRE(tLoaded.regions.size() == 1);
        const auto& rLoaded = tLoaded.regions[0];
        REQUIRE(rLoaded.id == region1.id);
        REQUIRE(rLoaded.name == region1.name);
        REQUIRE(rLoaded.fileReference == region1.fileReference);
        REQUIRE(rLoaded.activeTakeId == region1.activeTakeId);

        REQUIRE(rLoaded.takes.size() == 1);
        const auto& tkLoaded = rLoaded.takes[0];
        REQUIRE(tkLoaded.takeId == take1.takeId);
        REQUIRE(tkLoaded.label == take1.label);
        REQUIRE(tkLoaded.fileReference == take1.fileReference);
        REQUIRE(tkLoaded.pitchProfileJson == take1.pitchProfileJson);

        REQUIRE(loaded.vcaGroups.size() == 1);
        REQUIRE(loaded.vcaGroups[0].id == vca1.id);
        REQUIRE(loaded.vcaGroups[0].name == vca1.name);
        REQUIRE(loaded.vcaGroups[0].volumeDb == vca1.volumeDb);
    }
}
