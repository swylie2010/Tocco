/**
 * Unit tests for MusiqueBox ShadowState serialization and buffer transport,
 * verifying that save-mutate-load cycles restore state exactly.
 */
#include <catch2/catch_test_macros.hpp>
#include <shadow/ShadowState.h>
#include <shadow/ShadowStateBuffer.h>

using namespace MusiqueBox;

TEST_CASE("ShadowState serialization and deserialization roundtrip", "[shadow]") {
    ProjectState original;
    original.bpm = 128.0;
    original.timeSignatureNumerator = 3;
    original.timeSignatureDenominator = 4;
    
    // Add track with regions and notes
    Track track1;
    track1.id = "trk_1";
    track1.name = "Synthesizer";
    track1.type = TrackType::Midi;
    track1.volumeDb = -4.5f;
    track1.pan = -0.2f;
    track1.isMuted = true;
    track1.isSoloed = false;
    
    Region region1;
    region1.id = "rgn_1";
    region1.type = RegionType::Midi;
    region1.name = "Intro Lead";
    region1.startBeat = 0.0;
    region1.lengthBeats = 8.0;
    
    MidiNote note1{"note_1", 60, 0.0, 1.0, 0.9f};
    MidiNote note2{"note_2", 64, 1.0, 1.0, 0.85f};
    region1.midiNotes.push_back(note1);
    region1.midiNotes.push_back(note2);
    
    track1.regions.push_back(region1);
    original.tracks.push_back(track1);
    
    // 1. Serialize
    std::string jsonStr = serializeProject(original, 4.0, true);
    REQUIRE_FALSE(jsonStr.empty());
    
    // Check key strings exist in output JSON
    REQUIRE(jsonStr.find("128") != std::string::npos);
    REQUIRE(jsonStr.find("Synthesizer") != std::string::npos);
    REQUIRE(jsonStr.find("Intro Lead") != std::string::npos);
    REQUIRE(jsonStr.find("note_1") != std::string::npos);
    
    // 2. Deserialize
    ProjectState loaded;
    bool success = deserializeProject(jsonStr, loaded);
    REQUIRE(success);
    
    // 3. Verify exact matches
    REQUIRE(loaded.bpm == 128.0);
    REQUIRE(loaded.timeSignatureNumerator == 3);
    REQUIRE(loaded.timeSignatureDenominator == 4);
    REQUIRE(loaded.tracks.size() == 1);
    
    const auto& t = loaded.tracks[0];
    REQUIRE(t.id == "trk_1");
    REQUIRE(t.name == "Synthesizer");
    REQUIRE(t.type == TrackType::Midi);
    REQUIRE(t.volumeDb == -4.5f);
    REQUIRE(t.pan == -0.2f);
    REQUIRE(t.isMuted == true);
    REQUIRE(t.isSoloed == false);
    
    REQUIRE(t.regions.size() == 1);
    const auto& r = t.regions[0];
    REQUIRE(r.id == "rgn_1");
    REQUIRE(r.type == RegionType::Midi);
    REQUIRE(r.name == "Intro Lead");
    
    REQUIRE(r.midiNotes.size() == 2);
    REQUIRE(r.midiNotes[0].id == "note_1");
    REQUIRE(r.midiNotes[0].pitch == 60);
    REQUIRE(r.midiNotes[1].id == "note_2");
    REQUIRE(r.midiNotes[1].pitch == 64);
}

TEST_CASE("ShadowStateBuffer thread-safe transfer", "[shadow]") {
    ShadowStateBuffer buffer;
    
    // Read initial empty state
    auto initial = buffer.readState();
    REQUIRE(*initial == "{}");
    
    // Write new state
    std::string mockJson = "{\"status\":\"ok\"}";
    buffer.updateState(mockJson);
    
    auto updated = buffer.readState();
    REQUIRE(*updated == "{\"status\":\"ok\"}");
}

TEST_CASE("Save -> Mutate -> Load restores state exactly", "[shadow]") {
    ProjectState state;
    state.bpm = 120.0;
    
    Track t{"t1", "Melody", TrackType::Midi, 0.0f, 0.0f, false, false, {}};
    state.tracks.push_back(t);
    
    // 1. Save (serialize)
    std::string savedSnapshot = serializeProject(state, 0.0, false);
    
    // 2. Mutate state
    state.bpm = 145.0;
    state.tracks[0].name = "Mutated Melody";
    state.tracks.push_back(Track{"t2", "Drums", TrackType::Audio, -6.0f, 0.0f, false, false, {}});
    
    // 3. Load (deserialize) back and verify it matches the pre-mutation state
    ProjectState loadedState;
    REQUIRE(deserializeProject(savedSnapshot, loadedState));
    
    REQUIRE(loadedState.bpm == 120.0);
    REQUIRE(loadedState.tracks.size() == 1);
    REQUIRE(loadedState.tracks[0].name == "Melody");
}

TEST_CASE("ShadowState geometry serialization", "[shadow][geometry]") {
    ProjectState state;
    state.bpm = 120.0;
    
    Track t{"t1", "Melody", TrackType::Midi, 0.0f, 0.0f, false, false, {}};
    Region r{"r1", RegionType::Midi, "Intro", 0.0, 4.0, "", {}};
    t.regions.push_back(r);
    state.tracks.push_back(t);
    
    std::map<std::string, std::vector<float>> geometries;
    geometries["t1"] = { 10.0f, 20.0f, 100.0f, 40.0f };
    geometries["r1"] = { 50.0f, 24.0f, 80.0f, 32.0f };
    geometries["play_btn"] = { 0.0f, 0.0f, 50.0f, 50.0f };
    
    std::string jsonStr = serializeProject(state, 0.0, false, false, 0.0, 0, 0, "t1", "r1", geometries);
    
    REQUIRE_FALSE(jsonStr.empty());
    
    REQUIRE(jsonStr.find("geometry") != std::string::npos);
    REQUIRE(jsonStr.find("screen_bbox") != std::string::npos);
    REQUIRE(jsonStr.find("controls_geometry") != std::string::npos);
    REQUIRE(jsonStr.find("play_btn") != std::string::npos);
    REQUIRE(jsonStr.find("active_track_id") != std::string::npos);
    REQUIRE(jsonStr.find("active_region_id") != std::string::npos);
}

TEST_CASE("ShadowState track synth parameters roundtrip", "[shadow]") {
    ProjectState state;
    Track t;
    t.id = "t_synth";
    t.name = "Synth Track";
    t.type = TrackType::Midi;
    t.synthAttack = 0.2f;
    t.synthDecay = 0.15f;
    t.synthSustain = 0.7f;
    t.synthRelease = 0.45f;
    t.synthWaveShape = 2;
    state.tracks.push_back(t);
    
    std::string jsonStr = serializeProject(state, 0.0, false);
    REQUIRE(jsonStr.find("synth_attack") != std::string::npos);
    REQUIRE(jsonStr.find("synth_decay") != std::string::npos);
    REQUIRE(jsonStr.find("synth_sustain") != std::string::npos);
    REQUIRE(jsonStr.find("synth_release") != std::string::npos);
    REQUIRE(jsonStr.find("synth_wave_shape") != std::string::npos);
    
    ProjectState loaded;
    REQUIRE(deserializeProject(jsonStr, loaded));
    REQUIRE(loaded.tracks.size() == 1);
    
    const auto& lt = loaded.tracks[0];
    REQUIRE(lt.synthAttack == 0.2f);
    REQUIRE(lt.synthDecay == 0.15f);
    REQUIRE(lt.synthSustain == 0.7f);
    REQUIRE(lt.synthRelease == 0.45f);
    REQUIRE(lt.synthWaveShape == 2);
}

TEST_CASE("ShadowState loop properties serialization roundtrip", "[shadow][loop]") {
    ProjectState state;
    Track t;
    t.id = "t_audio";
    t.name = "Audio Track";
    t.type = TrackType::Audio;
    
    Region r;
    r.id = "r_loop";
    r.type = RegionType::Audio;
    r.name = "Drum Loop";
    r.startBeat = 1.0;
    r.lengthBeats = 4.0;
    r.fileReference = "drum_loop_120bpm.wav";
    r.clipStartBeat = 0.5;
    r.loopOriginalBpm = 120.0;
    t.regions.push_back(r);
    state.tracks.push_back(t);
    
    std::string jsonStr = serializeProject(state, 0.0, false);
    REQUIRE(jsonStr.find("clip_start_beat") != std::string::npos);
    REQUIRE(jsonStr.find("loop_original_bpm") != std::string::npos);
    
    ProjectState loaded;
    REQUIRE(deserializeProject(jsonStr, loaded));
    REQUIRE(loaded.tracks.size() == 1);
    REQUIRE(loaded.tracks[0].regions.size() == 1);
    
    const auto& lr = loaded.tracks[0].regions[0];
    REQUIRE(lr.id == "r_loop");
    REQUIRE(lr.clipStartBeat == 0.5);
    REQUIRE(lr.loopOriginalBpm == 120.0);
}

TEST_CASE("ShadowState SVS provenance serialization roundtrip", "[shadow][svs]") {
    ProjectState state;
    Track t;
    t.id = "t_vocal";
    t.name = "Vocal Track";
    t.type = TrackType::Audio;
    
    Region r;
    r.id = "r_vocal";
    r.type = RegionType::Audio;
    r.name = "Vocal Take 1";
    r.startBeat = 0.0;
    r.lengthBeats = 8.0;
    r.fileReference = "vocal_take_1.wav";
    r.isGenerated = true;
    r.voiceId = "tocco_singer_female";
    r.modelVersion = "tocco_svs_v1.0";
    r.singingRequestPayload = "{\"lyrics\": \"hello world\"}";
    r.sourceMidiTrackId = "t_midi";
    r.sourceMidiRegionId = "r_midi";
    t.regions.push_back(r);
    state.tracks.push_back(t);
    
    std::string jsonStr = serializeProject(state, 0.0, false);
    REQUIRE(jsonStr.find("is_generated") != std::string::npos);
    REQUIRE(jsonStr.find("voice_id") != std::string::npos);
    REQUIRE(jsonStr.find("model_version") != std::string::npos);
    
    ProjectState loaded;
    REQUIRE(deserializeProject(jsonStr, loaded));
    REQUIRE(loaded.tracks.size() == 1);
    REQUIRE(loaded.tracks[0].regions.size() == 1);
    
    const auto& lr = loaded.tracks[0].regions[0];
    REQUIRE(lr.id == "r_vocal");
    REQUIRE(lr.isGenerated == true);
    REQUIRE(lr.voiceId == "tocco_singer_female");
    REQUIRE(lr.modelVersion == "tocco_svs_v1.0");
    REQUIRE(lr.singingRequestPayload == "{\"lyrics\": \"hello world\"}");
    REQUIRE(lr.sourceMidiTrackId == "t_midi");
    REQUIRE(lr.sourceMidiRegionId == "r_midi");
}
