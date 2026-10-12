#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <engine/AudioEngine.h>
#include <state/CommandVocabulary.h>
#include <shadow/ShadowState.h>
#include <cmath>

#include "TestFixtures.h"

TEST_CASE("Routing and Busses - Submix Busses, Aux Sends, VCA Groups", "[routing][bus][vca]") {
    auto engineOwner = MusiqueBox::TestFixtures::makeEngine();
    MusiqueBox::AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);

    juce::AudioBuffer<float> inputBuffer(2, 512);
    juce::AudioBuffer<float> outputBuffer(2, 512);
    juce::MidiBuffer midiBuffer;

    float inputAmp = 0.5f; // approx -6 dBFS
    inputBuffer.clear();
    for (int s = 0; s < 512; ++s) {
        inputBuffer.setSample(0, s, inputAmp);
        inputBuffer.setSample(1, s, inputAmp);
    }

    MusiqueBox::ProjectState project;
    
    SECTION("Submix Bus Track Routing & Insert Processing") {
        // Add Audio Track 1 and Bus Track 1
        MusiqueBox::AddTrackCommand addAudioCmd("", "Vocals", MusiqueBox::TrackType::Audio);
        addAudioCmd.execute(project);
        std::string vocalTrackId = addAudioCmd.getCreatedId();

        MusiqueBox::AddBusTrackCommand addBusCmd(engine, "Drum Bus");
        addBusCmd.execute(project);
        std::string busTrackId = addBusCmd.getCreatedTrackId();

        // Route Vocals output to Drum Bus
        MusiqueBox::SetTrackOutputCommand routeCmd(engine, vocalTrackId, busTrackId);
        routeCmd.execute(project);

        auto* vocalTrack = MusiqueBox::findTrack(project, vocalTrackId);
        REQUIRE(vocalTrack != nullptr);
        REQUIRE(vocalTrack->outputTrackId == busTrackId);

        vocalTrack->isArmed = true;
        vocalTrack->inputChannel = 0;

        MusiqueBox::syncEngineTracks(project, engine);
        engine.processBlock(inputBuffer, outputBuffer, midiBuffer);

        float masterPeak = engine.getMasterOutputPeak();
        float masterDb = juce::Decibels::gainToDecibels(masterPeak);
        // Unity routing: the -6 dBFS input arrives at the master at -6 dBFS. This read
        // 0 dB until 2026-09-28 only because the engine's master started at a hidden +6 dB.
        REQUIRE_THAT(masterDb, Catch::Matchers::WithinAbs(-6.02, 0.5));

        // Test undoing output routing returns track to Master output
        routeCmd.undo(project);
        REQUIRE(vocalTrack->outputTrackId.empty());
    }

    SECTION("Aux Sends to Bus Track") {
        MusiqueBox::AddTrackCommand addAudioCmd("", "Guitar", MusiqueBox::TrackType::Audio);
        addAudioCmd.execute(project);
        std::string gtrTrackId = addAudioCmd.getCreatedId();

        MusiqueBox::AddBusTrackCommand addBusCmd(engine, "Reverb Aux");
        addBusCmd.execute(project);
        std::string reverbBusId = addBusCmd.getCreatedTrackId();

        // Set Aux Send from Guitar to Reverb Aux at -6 dB
        MusiqueBox::SetAuxSendCommand sendCmd(engine, gtrTrackId, reverbBusId, -6.0f);
        sendCmd.execute(project);

        auto* gtrTrack = MusiqueBox::findTrack(project, gtrTrackId);
        REQUIRE(gtrTrack != nullptr);
        REQUIRE(gtrTrack->sends.size() == 1);
        REQUIRE(gtrTrack->sends[0].targetTrackId == reverbBusId);
        REQUIRE_THAT(gtrTrack->sends[0].sendLevelDb, Catch::Matchers::WithinAbs(-6.0f, 0.01f));

        // Undo send command
        sendCmd.undo(project);
        REQUIRE(gtrTrack->sends.empty());
    }

    SECTION("Muted Source Track Send Contributes Silence (Pre and Post Fader)") {
        MusiqueBox::AddTrackCommand addAudioCmd("", "Source", MusiqueBox::TrackType::Audio);
        addAudioCmd.execute(project);
        std::string srcId = addAudioCmd.getCreatedId();

        MusiqueBox::AddBusTrackCommand addBusCmd(engine, "Fx Bus");
        addBusCmd.execute(project);
        std::string busId = addBusCmd.getCreatedTrackId();

        auto* srcTrack = MusiqueBox::findTrack(project, srcId);
        REQUIRE(srcTrack != nullptr);
        srcTrack->isArmed = true;
        srcTrack->inputChannel = 0;
        srcTrack->isMuted = true;

        // Test post-fader send while muted
        MusiqueBox::SetAuxSendCommand sendCmdPost(engine, srcId, busId, 0.0f, false);
        sendCmdPost.execute(project);

        MusiqueBox::syncEngineTracks(project, engine);
        engine.processBlock(inputBuffer, outputBuffer, midiBuffer);

        int busMeterIdx = engine.getOrCreateMeterIndex(busId);
        REQUIRE(busMeterIdx >= 0);

        float maxBusSample = 0.0f;
        const auto& busBuf = engine.getBusBuffer(busMeterIdx);
        for (int ch = 0; ch < busBuf.getNumChannels(); ++ch) {
            for (int s = 0; s < busBuf.getNumSamples(); ++s) {
                maxBusSample = std::max(maxBusSample, std::abs(busBuf.getSample(ch, s)));
            }
        }
        REQUIRE(maxBusSample == 0.0f);

        // Test pre-fader send while muted
        MusiqueBox::SetAuxSendCommand sendCmdPre(engine, srcId, busId, 0.0f, true);
        sendCmdPre.execute(project);

        MusiqueBox::syncEngineTracks(project, engine);
        engine.processBlock(inputBuffer, outputBuffer, midiBuffer);

        maxBusSample = 0.0f;
        const auto& busBufPre = engine.getBusBuffer(busMeterIdx);
        for (int ch = 0; ch < busBufPre.getNumChannels(); ++ch) {
            for (int s = 0; s < busBufPre.getNumSamples(); ++s) {
                maxBusSample = std::max(maxBusSample, std::abs(busBufPre.getSample(ch, s)));
            }
        }
        REQUIRE(maxBusSample == 0.0f);
    }

    SECTION("VCA Group Volume Offsets") {
        MusiqueBox::AddTrackCommand addAudioCmd("", "Bass", MusiqueBox::TrackType::Audio);
        addAudioCmd.execute(project);
        std::string bassTrackId = addAudioCmd.getCreatedId();

        // Assign Bass track to VCA Group 0
        MusiqueBox::SetTrackVcaGroupCommand vcaCmd(engine, bassTrackId, 0);
        vcaCmd.execute(project);

        auto* bassTrack = MusiqueBox::findTrack(project, bassTrackId);
        REQUIRE(bassTrack != nullptr);
        REQUIRE(bassTrack->vcaGroup == 0);

        // Add VCA Group 0 with -6 dB volume offset
        MusiqueBox::VcaGroup vca0;
        vca0.id = 0;
        vca0.name = "Rhythm Group";
        vca0.volumeDb = -6.0f;
        project.vcaGroups.push_back(vca0);

        bassTrack->isArmed = true;
        bassTrack->inputChannel = 0;

        MusiqueBox::syncEngineTracks(project, engine);
        engine.syncProjectGlobalState(project);
        outputBuffer.clear();
        engine.processBlock(inputBuffer, outputBuffer, midiBuffer);

        float actualPeak = outputBuffer.getMagnitude(0, 512);
        float masterDb = juce::Decibels::gainToDecibels(actualPeak);
        REQUIRE_THAT(masterDb, Catch::Matchers::WithinAbs(-12.02, 0.5));

        // Undo VCA assignment
        vcaCmd.undo(project);
        REQUIRE(bassTrack->vcaGroup == -1);
    }

    SECTION("Rule 25 Proof - Bus Track & Send Serialization Round-Trip") {
        MusiqueBox::AddTrackCommand addTrackA("", "Track A", MusiqueBox::TrackType::Audio);
        addTrackA.execute(project);
        std::string trkAId = addTrackA.getCreatedId();

        MusiqueBox::AddTrackCommand addTrackB("", "Track B", MusiqueBox::TrackType::Audio);
        addTrackB.execute(project);
        std::string trkBId = addTrackB.getCreatedId();

        MusiqueBox::AddBusTrackCommand addBusCmd(engine, "Reverb Bus");
        addBusCmd.execute(project);
        std::string busId = addBusCmd.getCreatedTrackId();

        // Send Track A to Reverb Bus at -6 dB
        MusiqueBox::SetAuxSendCommand sendCmd(engine, trkAId, busId, -6.0f);
        sendCmd.execute(project);

        // Set Track B output to Reverb Bus
        MusiqueBox::SetTrackOutputCommand outCmd(engine, trkBId, busId);
        outCmd.execute(project);

        // Add built-in Reverb insert effect to the bus track
        MusiqueBox::InsertEffect reverbFx{"fx_rev1", MusiqueBox::EffectType::Reverb, {}};
        reverbFx.parameters["room_size"] = 0.8f;
        reverbFx.parameters["damping"] = 0.5f;
        reverbFx.parameters["wet_level"] = 1.0f;
        reverbFx.parameters["dry_level"] = 0.0f;
        MusiqueBox::AddInsertEffectCommand addFxCmd(engine, busId, reverbFx);
        addFxCmd.execute(project);

        // Serialize project state to JSON string
        std::string json = MusiqueBox::serializeProject(project, 0.0, false);

        // Deserialize into fresh ProjectState
        MusiqueBox::ProjectState loadedProject;
        bool loadedOk = MusiqueBox::deserializeProject(json, loadedProject);
        REQUIRE(loadedOk);

        // Assert bus track type preserved (not corrupted to drummer/audio)
        auto* loadedBus = MusiqueBox::findTrack(loadedProject, busId);
        REQUIRE(loadedBus != nullptr);
        REQUIRE(loadedBus->type == MusiqueBox::TrackType::Bus);
        REQUIRE(loadedBus->name == "Reverb Bus");
        REQUIRE(loadedBus->inserts.size() == 1);
        REQUIRE(loadedBus->inserts[0].type == MusiqueBox::EffectType::Reverb);

        // Assert sends and output routing intact
        auto* loadedTrkA = MusiqueBox::findTrack(loadedProject, trkAId);
        REQUIRE(loadedTrkA != nullptr);
        REQUIRE(loadedTrkA->sends.size() == 1);
        REQUIRE(loadedTrkA->sends[0].targetTrackId == busId);
        REQUIRE_THAT(loadedTrkA->sends[0].sendLevelDb, Catch::Matchers::WithinAbs(-6.0f, 0.01f));

        auto* loadedTrkB = MusiqueBox::findTrack(loadedProject, trkBId);
        REQUIRE(loadedTrkB != nullptr);
        REQUIRE(loadedTrkB->outputTrackId == busId);

        // Audio test arithmetic: Muting the bus track renders output quieter than unmuted
        loadedTrkA->isArmed = true;
        loadedTrkA->inputChannel = 0;
        MusiqueBox::syncEngineTracks(loadedProject, engine);

        // Render unmuted bus
        loadedBus->isMuted = false;
        MusiqueBox::syncEngineTracks(loadedProject, engine);
        engine.processBlock(inputBuffer, outputBuffer, midiBuffer);
        float unmutedPeak = engine.getMasterOutputPeak();

        // Mute bus track
        loadedBus->isMuted = true;
        MusiqueBox::syncEngineTracks(loadedProject, engine);
        engine.processBlock(inputBuffer, outputBuffer, midiBuffer);
        float mutedPeak = engine.getMasterOutputPeak();

        // The requirement's arithmetic: send signal via bus carries effect output, muting bus removes it
        REQUIRE(unmutedPeak > 0.0f);
        REQUIRE(mutedPeak < unmutedPeak);
    }

    SECTION("A23-16: AddBusTrackCommand ID minting guard") {
        MusiqueBox::AddBusTrackCommand busCmd(engine, "Drum Bus");
        REQUIRE(busCmd.execute(project));
        std::string busId = busCmd.getCreatedTrackId();
        REQUIRE(!busId.empty());

        // Undo and redo — ID must stay identical and nextTrackId must not increment again on redo
        int trackIdCounterAfterFirstExec = project.nextTrackId;
        REQUIRE(busCmd.undo(project));
        REQUIRE(busCmd.execute(project));
        REQUIRE(busCmd.getCreatedTrackId() == busId);
        REQUIRE(project.nextTrackId == trackIdCounterAfterFirstExec);
    }

    SECTION("A23-25: Serialization of loopBpmPolicy and vcaGroups") {
        MusiqueBox::AddTrackCommand addTrackA("", "Audio 1", MusiqueBox::TrackType::Audio);
        addTrackA.execute(project);
        std::string trkAId = addTrackA.getCreatedId();

        auto* trkA = MusiqueBox::findTrack(project, trkAId);
        REQUIRE(trkA != nullptr);
        MusiqueBox::Region reg;
        reg.id = "reg_1";
        reg.type = MusiqueBox::RegionType::Audio;
        reg.name = "Loop Beat";
        reg.startBeat = 0.0;
        reg.lengthBeats = 4.0;
        reg.loopOriginalBpm = 120.0;
        reg.loopBpmPolicy = "ignore";
        trkA->regions.push_back(reg);

        MusiqueBox::VcaGroup vca1;
        vca1.id = 1;
        vca1.name = "Group A";
        vca1.volumeDb = -3.5f;
        vca1.isMuted = true;
        vca1.isSoloed = false;
        project.vcaGroups.push_back(vca1);

        std::string json = MusiqueBox::serializeProject(project, 0.0, false);
        MusiqueBox::ProjectState loadedProject;
        REQUIRE(MusiqueBox::deserializeProject(json, loadedProject));

        auto* loadedTrkA = MusiqueBox::findTrack(loadedProject, trkAId);
        REQUIRE(loadedTrkA != nullptr);
        REQUIRE(loadedTrkA->regions.size() == 1);
        REQUIRE(loadedTrkA->regions[0].loopBpmPolicy == "ignore");

        REQUIRE(loadedProject.vcaGroups.size() == 1);
        REQUIRE(loadedProject.vcaGroups[0].id == 1);
        REQUIRE(loadedProject.vcaGroups[0].name == "Group A");
        REQUIRE_THAT(loadedProject.vcaGroups[0].volumeDb, Catch::Matchers::WithinAbs(-3.5f, 0.01f));
        REQUIRE(loadedProject.vcaGroups[0].isMuted == true);
    }
}
