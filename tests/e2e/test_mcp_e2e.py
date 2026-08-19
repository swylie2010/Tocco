"""
End-to-end integration test spawning the headless MusiqueBox executable
and communicating via JSON-RPC 2.0 over standard streams.
"""
import subprocess
import json
import os
import sys
import threading
import queue
import time

# Import from shared E2E harness
sys.path.append(os.path.dirname(__file__))
from harness import StreamQueue, send_json_rpc, parse_or_fail, terminate_and_wait

def verify_initialization(process):
    # Initialize
    init_req = {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {}}
    res = send_json_rpc(process, init_req)
    assert res["id"] == 1 and "result" in res
    assert res["result"]["protocolVersion"] == "2024-11-05"
    
    # Tools list
    list_req = {"jsonrpc": "2.0", "id": 2, "method": "tools/list", "params": {}}
    res = send_json_rpc(process, list_req)
    assert res["id"] == 2
    names = [t["name"] for t in res["result"]["tools"]]
    assert "get_shadow_state" in names and "dispatch_command" in names

def get_shadow_state(process, req_id):
    req = {"jsonrpc": "2.0", "id": req_id, "method": "tools/call", "params": {"name": "get_shadow_state", "arguments": {}}}
    res = send_json_rpc(process, req)
    assert res["id"] == req_id
    return parse_or_fail(res["result"]["content"][0]["text"], "get_shadow_state")

def test_track_addition(process):
    req = {
        "jsonrpc": "2.0", "id": 3, "method": "tools/call",
        "params": {
            "name": "dispatch_command",
            "arguments": {
                "command_name": "add_track",
                "arguments": {"id": "trk_synth", "name": "PolySynth", "type": "midi"}
            }
        }
    }
    assert send_json_rpc(process, req)["result"]["success"] is True
    state = get_shadow_state(process, 4)
    tracks = state["tracks"]
    assert len(tracks) == 1 and tracks[0]["id"] == "trk_synth"

def create_dummy_wav(path):
    import wave, struct
    with wave.open(path, "wb") as w:
        w.setnchannels(2)
        w.setsampwidth(2)
        w.setframerate(44100)
        w.writeframes(struct.pack("<h", 0) * 88200) # 1 sec silence

def test_audio_import(process):
    wav_path = os.path.abspath("tests/temp/test_e2e_import.wav")
    wav_loop_path = os.path.abspath("tests/temp/test_e2e_120bpm.wav")
    create_dummy_wav(wav_path)
    create_dummy_wav(wav_loop_path)
    try:
        # Add audio track
        add_req = {"jsonrpc": "2.0", "id": 5, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "add_track", "arguments": {"id": "trk_vocal", "name": "Vocal", "type": "audio"}}}}
        assert send_json_rpc(process, add_req)["result"]["success"] is True
        
        # Import audio
        imp_req = {"jsonrpc": "2.0", "id": 6, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "import_audio_file", "arguments": {"track_id": "trk_vocal", "file_path": wav_path, "start_beat": 4.0, "region_id": "rgn_v1"}}}}
        assert send_json_rpc(process, imp_req)["result"]["success"] is True
        
        # Verify region
        state = get_shadow_state(process, 7)
        tracks = state["tracks"]
        v_track = [t for t in tracks if t["id"] == "trk_vocal"][0]
        assert len(v_track["regions"]) == 1
        reg = v_track["regions"][0]
        assert reg["id"] == "rgn_v1" and reg["start_beat"] == 4.0 and reg["length_beats"] == 2.0
        assert reg["loop_original_bpm"] == 120.0
        
        # Import loop audio (auto BPM from filename)
        imp_loop_req = {"jsonrpc": "2.0", "id": 8, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "import_audio_file", "arguments": {"track_id": "trk_vocal", "file_path": wav_loop_path, "start_beat": 8.0, "region_id": "rgn_loop"}}}}
        assert send_json_rpc(process, imp_loop_req)["result"]["success"] is True
        
        # Verify loop region original BPM
        state2 = get_shadow_state(process, 9)
        v_track2 = [t for t in state2["tracks"] if t["id"] == "trk_vocal"][0]
        assert len(v_track2["regions"]) == 2
        r_loop = [r for r in v_track2["regions"] if r["id"] == "rgn_loop"][0]
        assert r_loop["loop_original_bpm"] == 120.0
        
        # Set loop BPM manually via set_region_loop_bpm tool
        set_bpm_req = {"jsonrpc": "2.0", "id": 10, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "set_region_loop_bpm", "arguments": {"track_id": "trk_vocal", "region_id": "rgn_loop", "loop_original_bpm": 130.0}}}}
        assert send_json_rpc(process, set_bpm_req)["result"]["success"] is True
        
        # Verify loop original BPM updated
        state3 = get_shadow_state(process, 11)
        v_track3 = [t for t in state3["tracks"] if t["id"] == "trk_vocal"][0]
        r_loop3 = [r for r in v_track3["regions"] if r["id"] == "rgn_loop"][0]
        assert r_loop3["loop_original_bpm"] == 130.0
        
    finally:
        if os.path.exists(wav_path):
            os.remove(wav_path)
        if os.path.exists(wav_loop_path):
            os.remove(wav_loop_path)

def create_dummy_midi(path):
    header = b"MThd\x00\x00\x00\x06\x00\x00\x00\x01\x03\xc0"
    track_data = b"\x00\x90\x40\x60\x87\x40\x80\x40\x00\x00\xff\x2f\x00"
    track = b"MTrk" + len(track_data).to_bytes(4, "big") + track_data
    with open(path, "wb") as f:
        f.write(header + track)

def test_midi_import(process):
    mid_path = os.path.abspath("tests/temp/test_e2e_import.mid")
    create_dummy_midi(mid_path)
    try:
        # Import midi
        imp_req = {"jsonrpc": "2.0", "id": 8, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "import_midi_file", "arguments": {"track_id": "trk_synth", "file_path": mid_path, "start_beat": 2.0, "region_id": "rgn_m1", "tempo_policy": "keep"}}}}
        assert send_json_rpc(process, imp_req)["result"]["success"] is True
        
        # Verify region
        state = get_shadow_state(process, 9)
        tracks = state["tracks"]
        synth_track = [t for t in tracks if t["id"] == "trk_synth"][0]
        assert len(synth_track["regions"]) == 1
        reg = synth_track["regions"][0]
        assert reg["id"] == "rgn_m1" and reg["start_beat"] == 2.0 and reg["length_beats"] == 1.0
        assert len(reg["midi_notes"]) == 1
        assert reg["midi_notes"][0]["pitch"] == 64
    finally:
        if os.path.exists(mid_path):
            os.remove(mid_path)

def test_region_editing(process):
    req = {"jsonrpc": "2.0", "id": 10, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "move_region", "arguments": {"region_id": "rgn_m1", "track_id": "trk_vocal", "start_beat": 5.0}}}}
    assert send_json_rpc(process, req)["result"]["success"] is False
    req = {"jsonrpc": "2.0", "id": 11, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "split_region", "arguments": {"region_id": "rgn_m1", "at_beat": 2.5, "new_region_id": "rgn_m2"}}}}
    assert send_json_rpc(process, req)["result"]["success"] is True
    state = get_shadow_state(process, 12)
    regions = [t for t in state["tracks"] if t["id"] == "trk_synth"][0]["regions"]
    assert len(regions) == 2
    r1 = [r for r in regions if r["id"] == "rgn_m1"][0]
    r2 = [r for r in regions if r["id"] == "rgn_m2"][0]
    assert r1["length_beats"] == 0.5
    assert r2["start_beat"] == 2.5 and r2["length_beats"] == 0.5
    req = {"jsonrpc": "2.0", "id": 13, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "delete_region", "arguments": {"region_id": "rgn_m2"}}}}
    assert send_json_rpc(process, req)["result"]["success"] is True
    state = get_shadow_state(process, 14)
    regions = [t for t in state["tracks"] if t["id"] == "trk_synth"][0]["regions"]
    assert len(regions) == 1 and regions[0]["id"] == "rgn_m1"

def test_midi_notes_editing(process):
    # Add another MIDI note via MCP
    add_req = {
        "jsonrpc": "2.0", "id": 20, "method": "tools/call",
        "params": {
            "name": "dispatch_command",
            "arguments": {
                "command_name": "add_midi_note",
                "arguments": {
                    "region_id": "rgn_m1",
                    "note_id": "n_e2e_1",
                    "pitch": 60,
                    "start_beat": 0.0,
                    "length_beats": 1.0,
                    "velocity": 0.8
                }
            }
        }
    }
    assert send_json_rpc(process, add_req)["result"]["success"] is True
    
    # Verify the note is present in the shadow state
    state = get_shadow_state(process, 21)
    notes = [r for r in [t for t in state["tracks"] if t["id"] == "trk_synth"][0]["regions"] if r["id"] == "rgn_m1"][0]["midi_notes"]
    assert len(notes) == 2
    added_note = [n for n in notes if n["id"] == "n_e2e_1"][0]
    assert added_note["pitch"] == 60
    
    # Update the note
    upd_req = {
        "jsonrpc": "2.0", "id": 22, "method": "tools/call",
        "params": {
            "name": "dispatch_command",
            "arguments": {
                "command_name": "update_midi_note",
                "arguments": {
                    "note_id": "n_e2e_1",
                    "pitch": 62,
                    "start_beat": 0.5,
                    "length_beats": 1.5,
                    "velocity": 0.95
                }
            }
        }
    }
    assert send_json_rpc(process, upd_req)["result"]["success"] is True
    
    # Verify note was updated
    state = get_shadow_state(process, 23)
    notes = [r for r in [t for t in state["tracks"] if t["id"] == "trk_synth"][0]["regions"] if r["id"] == "rgn_m1"][0]["midi_notes"]
    updated_note = [n for n in notes if n["id"] == "n_e2e_1"][0]
    assert updated_note["pitch"] == 62
    assert updated_note["start_beat"] == 0.5
    assert updated_note["length_beats"] == 1.5
    assert abs(updated_note["velocity"] - 0.95) < 1e-4
    
    # Delete notes
    del_req = {
        "jsonrpc": "2.0", "id": 24, "method": "tools/call",
        "params": {
            "name": "dispatch_command",
            "arguments": {
                "command_name": "delete_midi_notes",
                "arguments": {
                    "region_id": "rgn_m1",
                    "note_ids": ["n_e2e_1"]
                }
            }
        }
    }
    assert send_json_rpc(process, del_req)["result"]["success"] is True
    
    # Verify note is deleted
    state = get_shadow_state(process, 25)
    notes = [r for r in [t for t in state["tracks"] if t["id"] == "trk_synth"][0]["regions"] if r["id"] == "rgn_m1"][0]["midi_notes"]
    assert len(notes) == 1
    assert notes[0]["id"] != "n_e2e_1"

def test_project_export(process):
    out_wav = os.path.abspath("tests/temp/test_e2e_export.wav")
    if os.path.exists(out_wav):
        os.remove(out_wav)
    try:
        req = {"jsonrpc": "2.0", "id": 15, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "render_to_file", "arguments": {"file_path": out_wav, "start_beat": 0.0, "end_beat": 4.0, "sample_rate": 44100, "bit_depth": 16}}}}
        assert send_json_rpc(process, req)["result"]["success"] is True
        assert os.path.exists(out_wav)
        assert os.path.getsize(out_wav) > 1000
    finally:
        if os.path.exists(out_wav):
            os.remove(out_wav)

def test_recording_and_arming(process):
    # 1. Arm MIDI track
    arm_req = {
        "jsonrpc": "2.0", "id": 30, "method": "tools/call",
        "params": {
            "name": "dispatch_command",
            "arguments": {
                "command_name": "arm_track",
                "arguments": {"track_id": "trk_synth", "arm": True}
            }
        }
    }
    assert send_json_rpc(process, arm_req)["result"]["success"] is True
    
    # Verify armed in shadow state
    state = get_shadow_state(process, 31)
    tracks = state["tracks"]
    synth_track = [t for t in tracks if t["id"] == "trk_synth"][0]
    assert synth_track["is_armed"] is True
    
    # 2. Add and arm an Audio track for disk recording testing
    add_audio_req = {
        "jsonrpc": "2.0", "id": 32, "method": "tools/call",
        "params": {
            "name": "dispatch_command",
            "arguments": {
                "command_name": "add_track",
                "arguments": {"id": "trk_audio_rec", "name": "Recorded Vocals", "type": "audio"}
            }
        }
    }
    assert send_json_rpc(process, add_audio_req)["result"]["success"] is True
    
    arm_audio_req = {
        "jsonrpc": "2.0", "id": 33, "method": "tools/call",
        "params": {
            "name": "dispatch_command",
            "arguments": {
                "command_name": "arm_track",
                "arguments": {"track_id": "trk_audio_rec", "arm": True}
            }
        }
    }
    assert send_json_rpc(process, arm_audio_req)["result"]["success"] is True
    
    # Toggle recording ON
    rec_on_req = {
        "jsonrpc": "2.0", "id": 34, "method": "tools/call",
        "params": {
            "name": "dispatch_command",
            "arguments": {
                "command_name": "toggle_record",
                "arguments": {}
            }
        }
    }
    assert send_json_rpc(process, rec_on_req)["result"]["success"] is True
    
    # Verify playing/recording is active
    state = get_shadow_state(process, 35)
    meta = state["project_metadata"]
    assert meta["is_playing"] is True
    assert meta["is_recording"] is True
    assert "manual_latency_offset_ms" in meta
    assert "reported_input_latency_samples" in meta
    assert "reported_output_latency_samples" in meta
    
    # Toggle recording OFF (should write audio files and create region)
    rec_off_req = {
        "jsonrpc": "2.0", "id": 36, "method": "tools/call",
        "params": {
            "name": "dispatch_command",
            "arguments": {
                "command_name": "toggle_record",
                "arguments": {}
            }
        }
    }
    assert send_json_rpc(process, rec_off_req)["result"]["success"] is True
    
    # Verify that the Audio track now contains a recorded region referencing a WAV file
    state = get_shadow_state(process, 37)
    tracks = state["tracks"]
    rec_track = [t for t in tracks if t["id"] == "trk_audio_rec"][0]
    assert len(rec_track["regions"]) == 1
    region = rec_track["regions"][0]
    assert region["type"] == "audio"
    assert "recorded_audio" in region["file_reference"]
    assert region["file_reference"].endswith(".wav")
    assert os.path.exists(region["file_reference"])
    
    # Cleanup: remove the created wav file
    if os.path.exists(region["file_reference"]):
        os.remove(region["file_reference"])

def test_insert_effects(process):
    # Add an EQ insert effect to trk_synth
    add_req = {
        "jsonrpc": "2.0", "id": 40, "method": "tools/call",
        "params": {
            "name": "dispatch_command",
            "arguments": {
                "command_name": "add_insert_effect",
                "arguments": {
                    "track_id": "trk_synth",
                    "effect_id": "fx_eq1",
                    "effect_type": "EQ",
                    "parameters": {"hp_freq": 100.0, "peak_gain": 4.0}
                }
            }
        }
    }
    assert send_json_rpc(process, add_req)["result"]["success"] is True
    
    # Verify in shadow state
    state = get_shadow_state(process, 41)
    track = [t for t in state["tracks"] if t["id"] == "trk_synth"][0]
    assert len(track["inserts"]) == 1
    fx = track["inserts"][0]
    assert fx["id"] == "fx_eq1" and fx["type"] == "eq"
    assert fx["parameters"]["hp_freq"] == 100.0
    
    # Set insert parameter
    param_req = {
        "jsonrpc": "2.0", "id": 42, "method": "tools/call",
        "params": {
            "name": "dispatch_command",
            "arguments": {
                "command_name": "set_insert_effect_parameter",
                "arguments": {
                    "track_id": "trk_synth",
                    "effect_id": "fx_eq1",
                    "parameter_name": "hp_freq",
                    "parameter_value": 150.0
                }
            }
        }
    }
    assert send_json_rpc(process, param_req)["result"]["success"] is True
    
    # Verify parameter change
    state = get_shadow_state(process, 43)
    track = [t for t in state["tracks"] if t["id"] == "trk_synth"][0]
    assert track["inserts"][0]["parameters"]["hp_freq"] == 150.0
    
    # Remove insert effect
    rem_req = {
        "jsonrpc": "2.0", "id": 44, "method": "tools/call",
        "params": {
            "name": "dispatch_command",
            "arguments": {
                "command_name": "remove_insert_effect",
                "arguments": {
                    "track_id": "trk_synth",
                    "effect_id": "fx_eq1"
                }
            }
        }
    }
    assert send_json_rpc(process, rem_req)["result"]["success"] is True
    
    # Verify removal
    state = get_shadow_state(process, 45)
    track = [t for t in state["tracks"] if t["id"] == "trk_synth"][0]
    assert len(track["inserts"]) == 0

def test_solo_command(process):
    req = {
        "jsonrpc": "2.0", "id": 50, "method": "tools/call",
        "params": {
            "name": "dispatch_command",
            "arguments": {
                "command_name": "toggle_solo",
                "arguments": {
                    "track_id": "trk_synth"
                }
            }
        }
    }
    assert send_json_rpc(process, req)["result"]["success"] is True
    state = get_shadow_state(process, 51)
    track = [t for t in state["tracks"] if t["id"] == "trk_synth"][0]
    assert track["is_soloed"] is True
    assert send_json_rpc(process, req)["result"]["success"] is True
    state = get_shadow_state(process, 52)
    track = [t for t in state["tracks"] if t["id"] == "trk_synth"][0]
    assert track["is_soloed"] is False

def test_track_instrument_editing(process):
    req = {
        "jsonrpc": "2.0", "id": 55, "method": "tools/call",
        "params": {
            "name": "dispatch_command",
            "arguments": {
                "command_name": "set_track_instrument",
                "arguments": {
                    "track_id": "trk_synth",
                    "attack": 0.35,
                    "decay": 0.25,
                    "sustain": 0.65,
                    "release": 0.55,
                    "wave_shape": 1
                }
            }
        }
    }
    assert send_json_rpc(process, req)["result"]["success"] is True
    state = get_shadow_state(process, 56)
    track = [t for t in state["tracks"] if t["id"] == "trk_synth"][0]
    assert abs(track["synth_attack"] - 0.35) < 0.001
    assert abs(track["synth_decay"] - 0.25) < 0.001
    assert abs(track["synth_sustain"] - 0.65) < 0.001
    assert abs(track["synth_release"] - 0.55) < 0.001
    assert track["synth_wave_shape"] == 1

    # 2. Test raw VST3 instrument selection via MCP
    req_vst = {
        "jsonrpc": "2.0", "id": 200, "method": "tools/call",
        "params": {
            "name": "dispatch_command",
            "arguments": {
                "command_name": "set_track_instrument",
                "arguments": {
                    "track_id": "trk_synth",
                    "plugin_name": "Mock Synth",
                    "plugin_path": "Mock Synth_mock_identifier"
                }
            }
        }
    }
    assert send_json_rpc(process, req_vst)["result"]["success"] is True
    state = get_shadow_state(process, 201)
    track = [t for t in state["tracks"] if t["id"] == "trk_synth"][0]
    assert len(track["inserts"]) == 1
    assert track["inserts"][0]["plugin_name"] == "Mock Synth"
    assert track["inserts"][0]["is_instrument"] is True

    # 3. Test synth preset loading via MCP
    req_preset = {
        "jsonrpc": "2.0", "id": 202, "method": "tools/call",
        "params": {
            "name": "dispatch_command",
            "arguments": {
                "command_name": "set_track_instrument",
                "arguments": {
                    "track_id": "trk_synth",
                    "preset": "sine_bass"
                }
            }
        }
    }
    assert send_json_rpc(process, req_preset)["result"]["success"] is True
    state = get_shadow_state(process, 203)
    track = [t for t in state["tracks"] if t["id"] == "trk_synth"][0]
    assert len(track["inserts"]) == 0
    assert abs(track["synth_attack"] - 0.05) < 0.001
    assert track["synth_wave_shape"] == 0

    req_fail = {
        "jsonrpc": "2.0", "id": 57, "method": "tools/call",
        "params": {
            "name": "dispatch_command",
            "arguments": {
                "command_name": "set_track_instrument",
                "arguments": {
                    "track_id": "trk_vocal",
                    "attack": 0.35,
                    "decay": 0.25,
                    "sustain": 0.65,
                    "release": 0.55,
                    "wave_shape": 1
                }
            }
        }
    }
    assert send_json_rpc(process, req_fail)["result"]["success"] is False

def test_drummer_engine(process):
    # 1. Add Drummer track
    add_req = {"jsonrpc": "2.0", "id": 500, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "add_track", "arguments": {"id": "trk_drum", "name": "Drummer Track", "type": "drummer"}}}}
    assert send_json_rpc(process, add_req)["result"]["success"] is True
    
    # 2. Set drummer parameters
    set_req = {"jsonrpc": "2.0", "id": 501, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "set_drummer_params", "arguments": {"track_id": "trk_drum", "style": "Electronic", "intensity": 0.75, "complexity": 0.6}}}}
    res = send_json_rpc(process, set_req)
    assert res["result"].get("success") is True, f"Failed to set drummer params! Response: {res}"
    
    # 3. Generate drummer pattern
    gen_req = {"jsonrpc": "2.0", "id": 502, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "generate_drum_pattern", "arguments": {"track_id": "trk_drum", "region_id": "r_drum_1", "start_beat": 0.0, "length_beats": 4.0}}}}
    res = send_json_rpc(process, gen_req)
    assert res["result"]["success"] is True
    
    # 4. Verify in shadow state
    state = get_shadow_state(process, 503)
    track = [t for t in state["tracks"] if t["id"] == "trk_drum"][0]
    assert track["drummer_style"] == "Electronic"
    assert abs(track["drummer_intensity"] - 0.75) < 0.001
    assert abs(track["drummer_complexity"] - 0.6) < 0.001
    assert len(track["regions"]) == 1
    assert len(track["regions"][0]["midi_notes"]) > 0

def test_structured_errors(process):
    # Try split_region with non-existent region
    req = {
        "jsonrpc": "2.0", "id": 60, "method": "tools/call",
        "params": {
            "name": "dispatch_command",
            "arguments": {
                "command_name": "split_region",
                "arguments": {"region_id": "rgn_nonexistent", "at_beat": 2.5}
            }
        }
    }
    res = send_json_rpc(process, req)
    assert res["result"]["success"] is False
    assert res["result"]["isError"] is True
    assert len(res["result"]["content"]) == 1
    assert "Error:" in res["result"]["content"][0]["text"]
    assert "rgn_nonexistent" in res["result"]["content"][0]["text"]

    # Try import_midi_file without tempo_policy on non-pristine project
    mid_path = os.path.abspath("tests/temp/test_e2e_error.mid")
    create_dummy_midi(mid_path)
    try:
        req = {
            "jsonrpc": "2.0", "id": 61, "method": "tools/call",
            "params": {
                "name": "dispatch_command",
                "arguments": {
                    "command_name": "import_midi_file",
                    "arguments": {
                        "track_id": "trk_synth",
                        "file_path": mid_path,
                        "start_beat": 0.0,
                        "region_id": "rgn_err"
                    }
                }
            }
        }
        res = send_json_rpc(process, req)
        assert res["result"]["success"] is False
        assert "tempo policy" in res["result"]["content"][0]["text"].lower()
    finally:
        if os.path.exists(mid_path):
            os.remove(mid_path)

def create_dummy_multitrack_midi(path):
    # Format 1, 2 tracks, division = 96 PPQ (\x00\x60)
    header = b"MThd\x00\x00\x00\x06\x00\x01\x00\x02\x00\x60"
    
    # Track 1 notes: note on pitch 60 at t=0, note off at t=96
    track1_data = b"\x00\x90\x3c\x60\x60\x80\x3c\x00\x00\xff\x2f\x00"
    track1 = b"MTrk" + len(track1_data).to_bytes(4, "big") + track1_data
    
    # Track 2 notes: note on pitch 64 at t=0, note off at t=96
    track2_data = b"\x00\x90\x40\x60\x60\x80\x40\x00\x00\xff\x2f\x00"
    track2 = b"MTrk" + len(track2_data).to_bytes(4, "big") + track2_data
    
    with open(path, "wb") as f:
        f.write(header + track1 + track2)

def test_multitrack_midi_import(process):
    mid_path = os.path.abspath("tests/temp/test_e2e_multitrack.mid")
    create_dummy_multitrack_midi(mid_path)
    try:
        # Import multitrack midi
        req = {
            "jsonrpc": "2.0", "id": 70, "method": "tools/call",
            "params": {
                "name": "dispatch_command",
                "arguments": {
                    "command_name": "import_midi_file",
                    "arguments": {
                        "track_id": "trk_synth",
                        "file_path": mid_path,
                        "start_beat": 0.0,
                        "region_id": "rgn_multi1",
                        "tempo_policy": "keep"
                    }
                }
            }
        }
        res = send_json_rpc(process, req)
        assert res["result"]["success"] is True
        
        # Verify two tracks exist and have regions
        state = get_shadow_state(process, 71)
        tracks = state["tracks"]
        assert len(tracks) >= 2
        # First track (trk_synth) should have rgn_multi1
        synth_track = [t for t in tracks if t["id"] == "trk_synth"][0]
        assert any(r["id"] == "rgn_multi1" for r in synth_track["regions"])
        
        # There should be another track created with the second region
        other_tracks = [t for t in tracks if t["id"] != "trk_synth"]
        assert len(other_tracks) >= 1
        # Check if the created track has regions
        midi_created_track = [t for t in other_tracks if any("test_e2e_multitrack" in r["name"] for r in t["regions"])]
        assert len(midi_created_track) == 1
        created_track_id = midi_created_track[0]["id"]
        
        # Verify undo works and cleans up both the new track and the region on trk_synth
        undo_req = {
            "jsonrpc": "2.0", "id": 72, "method": "tools/call",
            "params": {
                "name": "dispatch_command",
                "arguments": {
                    "command_name": "undo",
                    "arguments": {}
                }
            }
        }
        undo_res = send_json_rpc(process, undo_req)
        assert undo_res["result"]["success"] is True
        
        # Verify both the new track and the region are deleted
        state2 = get_shadow_state(process, 73)
        tracks2 = state2["tracks"]
        synth_track2 = [t for t in tracks2 if t["id"] == "trk_synth"][0]
        assert not any(r["id"] == "rgn_multi1" for r in synth_track2["regions"])
        assert not any(t["id"] == created_track_id for t in tracks2)
        
    finally:
        if os.path.exists(mid_path):
            os.remove(mid_path)

def test_automation_point_editing(process):
    # 1. Add automation point
    add_req = {
        "jsonrpc": "2.0", "id": 150, "method": "tools/call",
        "params": {
            "name": "add_automation_point",
            "arguments": {
                "track_id": "trk_synth",
                "parameter_id": "volume",
                "beat": 4.0,
                "value": 0.8
            }
        }
    }
    res = send_json_rpc(process, add_req)
    assert res["result"]["success"] is True
    pt_id = res["result"]["created_id"]
    assert pt_id == "ap_1"

    # Verify point in state
    state = get_shadow_state(process, 151)
    track = [t for t in state["tracks"] if t["id"] == "trk_synth"][0]
    assert len(track["automation_lanes"]) == 1
    lane = track["automation_lanes"][0]
    assert lane["parameter_id"] == "volume"
    assert len(lane["points"]) == 1
    assert lane["points"][0]["id"] == "ap_1"
    assert lane["points"][0]["beat"] == 4.0
    assert abs(lane["points"][0]["value"] - 0.8) < 1e-5

    # 2. Move automation point
    move_req = {
        "jsonrpc": "2.0", "id": 152, "method": "tools/call",
        "params": {
            "name": "move_automation_point",
            "arguments": {
                "track_id": "trk_synth",
                "parameter_id": "volume",
                "point_id": "ap_1",
                "beat": 2.0,
                "value": 0.5
            }
        }
    }
    res = send_json_rpc(process, move_req)
    assert res["result"]["success"] is True

    # Verify point moved
    state = get_shadow_state(process, 153)
    track = [t for t in state["tracks"] if t["id"] == "trk_synth"][0]
    lane = track["automation_lanes"][0]
    assert lane["points"][0]["beat"] == 2.0
    assert lane["points"][0]["value"] == 0.5

    # 3. Delete automation point
    del_req = {
        "jsonrpc": "2.0", "id": 154, "method": "tools/call",
        "params": {
            "name": "delete_automation_point",
            "arguments": {
                "track_id": "trk_synth",
                "parameter_id": "volume",
                "point_id": "ap_1"
            }
        }
    }
    res = send_json_rpc(process, del_req)
    assert res["result"]["success"] is True

    # Verify point deleted
    state = get_shadow_state(process, 155)
    track = [t for t in state["tracks"] if t["id"] == "trk_synth"][0]
    lane = track["automation_lanes"][0]
    assert len(lane["points"]) == 0

def test_mcp_resources(process):
    # 1. resources/list
    list_req = {"jsonrpc": "2.0", "id": 80, "method": "resources/list", "params": {}}
    res = send_json_rpc(process, list_req)
    assert res["id"] == 80
    uris = [r["uri"] for r in res["result"]["resources"]]
    assert "tocco://project/shadow_state" in uris
    assert "tocco://docs/command_reference" in uris
    assert "tocco://docs/how_to_compose" in uris
    
    # 2. resources/read docs/command_reference
    read_req = {
        "jsonrpc": "2.0", "id": 81, "method": "resources/read",
        "params": {"uri": "tocco://docs/command_reference"}
    }
    res = send_json_rpc(process, read_req)
    assert res["id"] == 81
    assert "contents" in res["result"]
    text = res["result"]["contents"][0]["text"]
    assert "Tocco Command Reference" in text
    assert "play" in text
    assert "add_track" in text

    # 3. resources/read docs/how_to_compose
    read_guide_req = {
        "jsonrpc": "2.0", "id": 82, "method": "resources/read",
        "params": {"uri": "tocco://docs/how_to_compose"}
    }
    res_guide = send_json_rpc(process, read_guide_req)
    assert res_guide["id"] == 82
    assert "contents" in res_guide["result"]
    guide_text = res_guide["result"]["contents"][0]["text"]
    assert "Tocco Composition Guide" in guide_text
    assert "Region-First Rule" in guide_text
    assert "Batch Notes Rule" in guide_text

def test_editing_depth_midi(process):
    add_track_req = {"jsonrpc": "2.0", "id": 150, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "add_track", "arguments": {"id": "trk_edit", "name": "EditTrack", "type": "midi"}}}}
    assert send_json_rpc(process, add_track_req)["result"]["success"] is True
    mid_path = os.path.abspath("tests/temp/test_e2e_edit.mid")
    create_dummy_midi(mid_path)
    try:
        imp_req = {"jsonrpc": "2.0", "id": 151, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "import_midi_file", "arguments": {"track_id": "trk_edit", "file_path": mid_path, "start_beat": 0.0, "region_id": "rgn_edit", "tempo_policy": "keep"}}}}
        assert send_json_rpc(process, imp_req)["result"]["success"] is True
        add_note_req = {"jsonrpc": "2.0", "id": 152, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "add_midi_note", "arguments": {"region_id": "rgn_edit", "note_id": "n_sloppy", "pitch": 60, "start_beat": 0.9, "length_beats": 1.0, "velocity": 0.8}}}}
        assert send_json_rpc(process, add_note_req)["result"]["success"] is True
        q_req = {"jsonrpc": "2.0", "id": 153, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "quantize_midi_region", "arguments": {"region_id": "rgn_edit", "grid_beats": 1.0}}}}
        assert send_json_rpc(process, q_req)["result"]["success"] is True
        t_req = {"jsonrpc": "2.0", "id": 154, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "transpose_midi_region", "arguments": {"region_id": "rgn_edit", "semitones": 5}}}}
        assert send_json_rpc(process, t_req)["result"]["success"] is True
        state = get_shadow_state(process, 155)
        reg = [t for t in state["tracks"] if t["id"] == "trk_edit"][0]["regions"][0]
        n_sloppy = [n for n in reg["midi_notes"] if n["id"] == "n_sloppy"][0]
        assert n_sloppy["start_beat"] == 1.0 and n_sloppy["pitch"] == 65
    finally:
        if os.path.exists(mid_path):
            os.remove(mid_path)

def test_editing_depth_audio(process):
    add_track_req = {"jsonrpc": "2.0", "id": 160, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "add_track", "arguments": {"id": "trk_aud_edit", "name": "EditAudioTrack", "type": "audio"}}}}
    assert send_json_rpc(process, add_track_req)["result"]["success"] is True
    wav_path = os.path.abspath("tests/temp/test_e2e_edit.wav")
    create_dummy_wav(wav_path)
    try:
        imp_req = {"jsonrpc": "2.0", "id": 161, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "import_audio_file", "arguments": {"track_id": "trk_aud_edit", "file_path": wav_path, "start_beat": 0.0, "region_id": "rgn_aud_edit"}}}}
        assert send_json_rpc(process, imp_req)["result"]["success"] is True
        gain_req = {"jsonrpc": "2.0", "id": 162, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "set_audio_region_gain", "arguments": {"region_id": "rgn_aud_edit", "gain": 0.5}}}}
        assert send_json_rpc(process, gain_req)["result"]["success"] is True
        fade_req = {"jsonrpc": "2.0", "id": 163, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "set_audio_region_fades", "arguments": {"region_id": "rgn_aud_edit", "fade_in_beats": 1.0, "fade_out_beats": 1.5}}}}
        assert send_json_rpc(process, fade_req)["result"]["success"] is True
        loop_req = {"jsonrpc": "2.0", "id": 164, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "set_region_loop", "arguments": {"region_id": "rgn_aud_edit", "loop_enabled": True, "loop_length_beats": 2.0}}}}
        assert send_json_rpc(process, loop_req)["result"]["success"] is True
        state = get_shadow_state(process, 165)
        reg = [t for t in state["tracks"] if t["id"] == "trk_aud_edit"][0]["regions"][0]
        assert reg["gain"] == 0.5 and reg["fade_in_beats"] == 1.0 and reg["fade_out_beats"] == 1.5
        assert reg["loop_enabled"] is True and reg["loop_length_beats"] == 2.0
    finally:
        if os.path.exists(wav_path):
            os.remove(wav_path)

def test_track_input_channel_selection(process):
    add_track_req = {"jsonrpc": "2.0", "id": 170, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "add_track", "arguments": {"id": "trk_input", "name": "InputTrack", "type": "audio"}}}}
    assert send_json_rpc(process, add_track_req)["result"]["success"] is True

    state = get_shadow_state(process, 171)
    track = [t for t in state["tracks"] if t["id"] == "trk_input"][0]
    assert track["input_channel"] == -1

    set_req = {"jsonrpc": "2.0", "id": 172, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "set_track_input_channel", "arguments": {"track_id": "trk_input", "channel": 2}}}}
    assert send_json_rpc(process, set_req)["result"]["success"] is True

    state = get_shadow_state(process, 173)
    track = [t for t in state["tracks"] if t["id"] == "trk_input"][0]
    assert track["input_channel"] == 2

    bad_req = {"jsonrpc": "2.0", "id": 174, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "set_track_input_channel", "arguments": {"track_id": "trk_input", "channel": -5}}}}
    assert send_json_rpc(process, bad_req)["result"]["success"] is False

def test_track_row_height_and_color(process):
    add_track_req = {"jsonrpc": "2.0", "id": 175, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "add_track", "arguments": {"id": "trk_polish", "name": "PolishTrack", "type": "midi"}}}}
    assert send_json_rpc(process, add_track_req)["result"]["success"] is True

    state = get_shadow_state(process, 176)
    track = [t for t in state["tracks"] if t["id"] == "trk_polish"][0]
    assert track["row_height"] == 76.0
    assert track["color_hex"] == ""

    height_req = {"jsonrpc": "2.0", "id": 177, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "set_track_row_height", "arguments": {"track_id": "trk_polish", "height": 90.0}}}}
    assert send_json_rpc(process, height_req)["result"]["success"] is True

    color_req = {"jsonrpc": "2.0", "id": 178, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "set_track_color", "arguments": {"track_id": "trk_polish", "color_hex": "#00e5ff"}}}}
    assert send_json_rpc(process, color_req)["result"]["success"] is True

    state = get_shadow_state(process, 179)
    track = [t for t in state["tracks"] if t["id"] == "trk_polish"][0]
    assert track["row_height"] == 90.0
    assert track["color_hex"] == "#00e5ff"

    # Height clamps to the documented [40, 200] range instead of rejecting.
    clamp_req = {"jsonrpc": "2.0", "id": 180, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "set_track_row_height", "arguments": {"track_id": "trk_polish", "height": 9999.0}}}}
    assert send_json_rpc(process, clamp_req)["result"]["success"] is True
    state = get_shadow_state(process, 181)
    track = [t for t in state["tracks"] if t["id"] == "trk_polish"][0]
    assert track["row_height"] == 200.0

    bad_req = {"jsonrpc": "2.0", "id": 182, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "set_track_row_height", "arguments": {"track_id": "missing", "height": 60.0}}}}
    assert send_json_rpc(process, bad_req)["result"]["success"] is False

def test_stateless_routing_and_metadata(process):
    # Call tools/list with _meta
    req = {
        "jsonrpc": "2.0", "id": 200, "method": "tools/list",
        "params": {
            "_meta": {
                "io.modelcontextprotocol/protocolVersion": "2024-11-05"
            }
        }
    }
    res = send_json_rpc(process, req)
    assert res["id"] == 200
    assert "result" in res
    assert "_meta" in res["result"]
    # Mirrors C++ constant MusiqueBox::kServerName in McpServer.h
    assert res["result"]["_meta"]["io.modelcontextprotocol/serverInfo"]["name"] == "ToccoPairStudio"

def test_delete_track_confirmation_flow(process):
    # Add track
    add_req = {"jsonrpc": "2.0", "id": 201, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "add_track", "arguments": {"id": "trk_delete", "name": "ToDelete", "type": "midi"}}}}
    assert send_json_rpc(process, add_req)["result"]["success"] is True
    
    # Destructive delete call -> input_required
    del_req = {"jsonrpc": "2.0", "id": 202, "method": "tools/call", "params": {"name": "delete_track", "arguments": {"id": "trk_delete"}}}
    res = send_json_rpc(process, del_req)
    assert res["result"].get("resultType") == "input_required"
    assert res["result"].get("requestState") == "confirm_delete_track_trk_delete"
    assert "inputSchema" in res["result"]
    
    # Cancel confirmation
    cancel_req = {"jsonrpc": "2.0", "id": 203, "method": "tools/call", "params": {"name": "delete_track", "arguments": {"id": "trk_delete", "confirm": False, "requestState": "confirm_delete_track_trk_delete"}}}
    res = send_json_rpc(process, cancel_req)
    assert res["result"]["success"] is False
    assert res["result"]["status"] == "cancelled"
    
    # Confirm deletion
    confirm_req = {"jsonrpc": "2.0", "id": 204, "method": "tools/call", "params": {"name": "delete_track", "arguments": {"id": "trk_delete", "confirm": True, "requestState": "confirm_delete_track_trk_delete"}}}
    res = send_json_rpc(process, confirm_req)
    assert res["result"]["success"] is True

def test_diagnostic_tools(process):
    # Engine status
    req = {"jsonrpc": "2.0", "id": 205, "method": "tools/call", "params": {"name": "get_engine_status", "arguments": {}}}
    res = send_json_rpc(process, req)
    assert "sampleRate" in res["result"]
    assert "bufferSize" in res["result"]
    assert "cpuLoad" in res["result"]
    
    # Undo history
    req = {"jsonrpc": "2.0", "id": 206, "method": "tools/call", "params": {"name": "get_undo_history", "arguments": {}}}
    res = send_json_rpc(process, req)
    assert "undo_history_size" in res["result"]
    assert "can_undo" in res["result"]
    
    # Add track + note
    add_req = {"jsonrpc": "2.0", "id": 207, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "add_track", "arguments": {"id": "trk_diag", "name": "DiagTrack", "type": "midi"}}}}
    assert send_json_rpc(process, add_req)["result"]["success"] is True
    
    mid_path = os.path.abspath("tests/temp/test_diag_import.mid")
    create_dummy_midi(mid_path)
    try:
        add_region_req = {"jsonrpc": "2.0", "id": 208, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "import_midi_file", "arguments": {"track_id": "trk_diag", "file_path": mid_path, "start_beat": 0.0, "region_id": "rgn_diag", "tempo_policy": "keep"}}}}
        assert send_json_rpc(process, add_region_req)["result"]["success"] is True
        
        # Get MIDI notes
        req = {"jsonrpc": "2.0", "id": 210, "method": "tools/call", "params": {"name": "get_midi_notes", "arguments": {"track_id": "trk_diag", "start_beat": 0.0, "limit": 10}}}
        res = send_json_rpc(process, req)
        assert res["result"]["count"] == 1
        assert res["result"]["notes"][0]["region_id"] == "rgn_diag"
        assert res["result"]["notes"][0]["pitch"] == 64
    finally:
        if os.path.exists(mid_path):
            os.remove(mid_path)
    
    # Analyze audio file
    wav_path = os.path.abspath("tests/temp/test_diag_analyze.wav")
    create_dummy_wav(wav_path)
    try:
        req = {"jsonrpc": "2.0", "id": 211, "method": "tools/call", "params": {"name": "analyze_audio_file", "arguments": {"file_path": wav_path}}}
        res = send_json_rpc(process, req)
        assert "duration_seconds" in res["result"]
        assert res["result"]["duration_seconds"] == 1.0
        assert "peak_amplitude" in res["result"]
        assert "rms_value" in res["result"]
    finally:
        if os.path.exists(wav_path):
            os.remove(wav_path)

def test_theory_resource(process):
    req = {"jsonrpc": "2.0", "id": 212, "method": "resources/read", "params": {"uri": "tocco://theory/scales"}}
    res = send_json_rpc(process, req)
    assert "contents" in res["result"]
    text = res["result"]["contents"][0]["text"]
    scales_data = parse_or_fail(text, "read_resource composition_guide")
    assert "scales" in scales_data
    major_scale = [s for s in scales_data["scales"] if s["key"] == "major"][0]
    assert major_scale["intervals"] == [0, 2, 4, 5, 7, 9, 11]

def test_project_key_signature(process):
    state = get_shadow_state(process, 215)
    meta = state["project_metadata"]
    assert meta["key_root"] == "C"
    assert meta["key_scale"] == "major"

    req = {
        "jsonrpc": "2.0", "id": 216, "method": "tools/call",
        "params": {
            "name": "set_project_key",
            "arguments": {
                "key": "F# minor"
            }
        }
    }
    res = send_json_rpc(process, req)
    assert res["result"]["success"] is True

    state2 = get_shadow_state(process, 217)
    meta2 = state2["project_metadata"]
    assert meta2["key_root"] == "F#"
    assert meta2["key_scale"] == "minor"

    req_bad = {
        "jsonrpc": "2.0", "id": 218, "method": "tools/call",
        "params": {
            "name": "set_project_key",
            "arguments": {
                "key": "Z major"
            }
        }
    }
    res_bad = send_json_rpc(process, req_bad)
    assert res_bad["result"]["success"] is False
    assert "Invalid key signature" in res_bad["result"]["content"][0]["text"]

def test_musicxml_export(process):
    out_xml = os.path.abspath("tests/temp/test_e2e_export.musicxml")
    if os.path.exists(out_xml):
        os.remove(out_xml)
    try:
        req = {
            "jsonrpc": "2.0", "id": 219, "method": "tools/call",
            "params": {
                "name": "export_musicxml",
                "arguments": {
                    "file_path": out_xml
                }
            }
        }
        res = send_json_rpc(process, req)
        assert res["result"]["success"] is True
        assert os.path.exists(out_xml)
        assert os.path.getsize(out_xml) > 100
        
        req_escape = {
            "jsonrpc": "2.0", "id": 220, "method": "tools/call",
            "params": {
                "name": "export_musicxml",
                "arguments": {
                    "file_path": "../outside_sandbox.musicxml"
                }
            }
        }
        res_escape = send_json_rpc(process, req_escape)
        assert res_escape["result"]["success"] is False
        assert "Security Violation" in res_escape["result"]["content"][0]["text"]
    finally:
        if os.path.exists(out_xml):
            os.remove(out_xml)

def test_compose_surface(process):
    # 1. Add track
    req = {
        "jsonrpc": "2.0", "id": 221, "method": "tools/call",
        "params": {
            "name": "add_track",
            "arguments": {
                "id": "trk_compose",
                "name": "Compose Track",
                "type": "midi"
            }
        }
    }
    res = send_json_rpc(process, req)
    assert res["result"]["success"] is True

    # 2. Create MIDI region
    req_reg = {
        "jsonrpc": "2.0", "id": 222, "method": "tools/call",
        "params": {
            "name": "create_midi_region",
            "arguments": {
                "track_id": "trk_compose",
                "start_beat": 0.0,
                "length_beats": 4.0,
                "region_id": "rgn_compose"
            }
        }
    }
    res_reg = send_json_rpc(process, req_reg)
    assert res_reg["result"]["success"] is True

    # 3. Add notes batch
    req_notes = {
        "jsonrpc": "2.0", "id": 223, "method": "tools/call",
        "params": {
            "name": "add_notes",
            "arguments": {
                "region_id": "rgn_compose",
                "notes": [
                    {"pitch": 60, "start_beat": 0.0, "length_beats": 1.0, "velocity": 0.8},
                    {"pitch": 62, "start_beat": 1.0, "length_beats": 1.0, "velocity": 0.8},
                    {"pitch": 64, "start_beat": 2.0, "length_beats": 2.0, "velocity": 0.9}
                ]
            }
        }
    }
    res_notes = send_json_rpc(process, req_notes)
    assert res_notes["result"]["success"] is True

    # 4. Verify in shadow state
    state = get_shadow_state(process, 224)
    tracks = state["tracks"]
    c_track = [t for t in tracks if t["id"] == "trk_compose"][0]
    assert len(c_track["regions"]) == 1
    reg = c_track["regions"][0]
    assert reg["id"] == "rgn_compose"
    assert len(reg["midi_notes"]) == 3
    pitches = [n["pitch"] for n in reg["midi_notes"]]
    assert pitches == [60, 62, 64]

    # 5. Verify teaching error on bad region ID
    req_bad = {
        "jsonrpc": "2.0", "id": 225, "method": "tools/call",
        "params": {
            "name": "add_notes",
            "arguments": {
                "region_id": "rgn_nonexistent",
                "notes": [
                    {"pitch": 60, "start_beat": 0.0, "length_beats": 1.0}
                ]
            }
        }
    }
    res_bad = send_json_rpc(process, req_bad)
    assert res_bad["result"]["success"] is False
    err_text = res_bad["result"]["content"][0]["text"]
    assert "Use the 'create_midi_region' tool to create one first." in err_text

def test_stale_badge_e2e(process):
    # Set up source MIDI region, audio take region, and payload link
    req_add_midi_trk = {
        "jsonrpc": "2.0", "id": 700, "method": "tools/call",
        "params": {
            "name": "dispatch_command",
            "arguments": {
                "command_name": "add_track",
                "arguments": {"id": "trk_stale_src", "type": "midi", "name": "Src Vox"}
            }
        }
    }
    send_json_rpc(process, req_add_midi_trk)

    req_add_midi_rgn = {
        "jsonrpc": "2.0", "id": 701, "method": "tools/call",
        "params": {
            "name": "dispatch_command",
            "arguments": {
                "command_name": "create_midi_region",
                "arguments": {"track_id": "trk_stale_src", "start_beat": 0.0, "length_beats": 4.0, "region_id": "rgn_stale_src"}
            }
        }
    }
    send_json_rpc(process, req_add_midi_rgn)

    req_add_note = {
        "jsonrpc": "2.0", "id": 702, "method": "tools/call",
        "params": {
            "name": "dispatch_command",
            "arguments": {
                "command_name": "add_midi_note",
                "arguments": {"region_id": "rgn_stale_src", "pitch": 60, "start_beat": 0.0, "length_beats": 1.0, "velocity": 0.8, "lyric": "-La", "id": "nt_stale_1"}
            }
        }
    }
    send_json_rpc(process, req_add_note)

    req_add_aud_trk = {
        "jsonrpc": "2.0", "id": 703, "method": "tools/call",
        "params": {
            "name": "dispatch_command",
            "arguments": {
                "command_name": "add_track",
                "arguments": {"id": "trk_stale_gen", "type": "audio", "name": "Gen Aud"}
            }
        }
    }
    send_json_rpc(process, req_add_aud_trk)

    # Import audio file to create generated audio region
    wav_path = os.path.abspath("tests/temp/test_audio.wav")
    create_dummy_wav(wav_path)
    req_imp = {
        "jsonrpc": "2.0", "id": 704, "method": "tools/call",
        "params": {
            "name": "dispatch_command",
            "arguments": {
                "command_name": "import_audio_file",
                "arguments": {"track_id": "trk_stale_gen", "file_path": wav_path, "start_beat": 0.0, "region_id": "rgn_stale_gen"}
            }
        }
    }
    send_json_rpc(process, req_imp)

    # Attach singing_request_payload generated from current project state
    payload = {
        "filePath": "",
        "sample_rate": 44100,
        "project_key": "F#",
        "project_scale": "minor",
        "bpm": 120.0,
        "beats": 2.0,
        "start_beat": 0.0,
        "tempo_map": [{"beat": 0.0, "bpm": 120.0}],
        "notes": [
            {
                "pitch": 60,
                "start_beat": 0.0,
                "length_beats": 1.0,
                "velocity": 0.8,
                "pitch_offset_cents": 0.0,
                "lyric": "-La",
                "is_melisma": False,
                "syllabic": "single"
            }
        ]
    }
    req_att = {
        "jsonrpc": "2.0", "id": 705, "method": "tools/call",
        "params": {
            "name": "dispatch_command",
            "arguments": {
                "command_name": "set_region_singing_payload",
                "arguments": {"region_id": "rgn_stale_gen", "payload_json": json.dumps(payload), "source_midi_track_id": "trk_stale_src", "source_midi_region_id": "rgn_stale_src"}
            }
        }
    }
    send_json_rpc(process, req_att)

    # Check initial shadow state - should be fresh (is_stale: False)
    shadow1 = get_shadow_state(process, 706)
    tracks1 = shadow1["tracks"]
    gen_trk1 = [t for t in tracks1 if t["id"] == "trk_stale_gen"][0]
    aud_rgns1 = [r for r in gen_trk1["regions"] if r["id"] == "rgn_stale_gen"]
    assert len(aud_rgns1) == 1
    print("IS STALE 1:", aud_rgns1[0].get("is_stale"), file=sys.stderr)
    print("STALE REASON 1:", aud_rgns1[0].get("stale_reason"), file=sys.stderr)
    assert aud_rgns1[0]["is_stale"] is False
    assert aud_rgns1[0]["stale_reason"] == ""

    # Delete source region
    req_del_rgn = {
        "jsonrpc": "2.0", "id": 707, "method": "tools/call",
        "params": {
            "name": "dispatch_command",
            "arguments": {
                "command_name": "delete_region",
                "arguments": {"region_id": "rgn_stale_src"}
            }
        }
    }
    send_json_rpc(process, req_del_rgn)

    # Check shadow state again - should now be stale (is_stale: True)
    shadow2 = get_shadow_state(process, 708)
    tracks2 = shadow2["tracks"]
    gen_trk2 = [t for t in tracks2 if t["id"] == "trk_stale_gen"][0]
    aud_rgns2 = [r for r in gen_trk2["regions"] if r["id"] == "rgn_stale_gen"]
    assert len(aud_rgns2) == 1
    print("IS STALE 2:", aud_rgns2[0].get("is_stale"), file=sys.stderr)
    print("STALE REASON 2:", aud_rgns2[0].get("stale_reason"), file=sys.stderr)
    assert aud_rgns2[0]["is_stale"] is True
    assert "deleted" in aud_rgns2[0]["stale_reason"]

def run_e2e_test():
    os.makedirs(os.path.abspath("tests/temp"), exist_ok=True)
    exe_path = os.path.join("build", "Debug", "Tocco_testing.exe")
    process = subprocess.Popen(
        [exe_path, "--headless", "--project-root", os.path.abspath(".")],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        text=True, encoding="utf-8"
    )
    process.stdout_queue = StreamQueue(process.stdout)
    process.stderr_queue = StreamQueue(process.stderr)
    try:
        found_tocco = False
        found_headless = False
        start_time = time.time()
        while time.time() - start_time < 10.0:
            line = process.stderr_queue.readline(timeout=1.0)
            if not line:
                continue
            line_str = line.strip()
            if "Tocco" in line_str or "tocco" in line_str.lower():
                found_tocco = True
            if "HEADLESS" in line_str or "headless" in line_str.lower():
                found_headless = True
            if found_tocco and found_headless:
                break
        assert found_tocco and found_headless, "Expected Tocco and HEADLESS in startup stderr"
        verify_initialization(process)
        test_track_addition(process)
        test_audio_import(process)
        test_midi_import(process)
        test_midi_notes_editing(process)
        test_region_editing(process)
        test_project_export(process)
        test_recording_and_arming(process)
        test_insert_effects(process)
        test_solo_command(process)
        test_track_instrument_editing(process)
        test_drummer_engine(process)
        test_automation_point_editing(process)
        test_structured_errors(process)
        test_multitrack_midi_import(process)
        test_mcp_resources(process)
        test_editing_depth_midi(process)
        test_editing_depth_audio(process)
        test_track_input_channel_selection(process)
        test_track_row_height_and_color(process)
        test_stateless_routing_and_metadata(process)
        test_delete_track_confirmation_flow(process)
        test_diagnostic_tools(process)
        test_theory_resource(process)
        test_project_key_signature(process)
        test_musicxml_export(process)
        test_compose_surface(process)
        test_stale_badge_e2e(process)
        print("All e2e assertion checks passed successfully!", file=sys.stderr)
    finally:
        terminate_and_wait(process, name="Tocco (mcp_e2e test)")

if __name__ == "__main__":
    import traceback
    try:
        run_e2e_test()
        sys.exit(0)
    except Exception as e:
        print(f"E2E Test Failure: {e}", file=sys.stderr)
        traceback.print_exc()
        sys.exit(1)
