#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <engine/AudioEngine.h>
#include <state/CommandVocabulary.h>
#include <cmath>

TEST_CASE("Routing and Busses - Submix Busses, Aux Sends, VCA Groups", "[routing][bus][vca]") {
    MusiqueBox::AudioEngine engine;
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
        engine.processBlock(inputBuffer, outputBuffer, midiBuffer);

        float masterPeak = engine.getMasterOutputPeak();
        float masterDb = juce::Decibels::gainToDecibels(masterPeak);
        // Bass -6dBFS input + VCA -6dB offset = -12.02dBFS master
        REQUIRE_THAT(masterDb, Catch::Matchers::WithinAbs(-12.02, 0.5));

        // Undo VCA assignment
        vcaCmd.undo(project);
        REQUIRE(bassTrack->vcaGroup == -1);
    }
}
