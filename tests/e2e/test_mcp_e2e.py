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
import tempfile

# Import from shared E2E harness
sys.path.append(os.path.dirname(__file__))
from harness import StreamQueue, send_json_rpc, parse_or_fail, terminate_and_wait, drain_stderr

def verify_initialization(process):
    # Initialize
    # R32: with no version asked for, Tocco answers with the newest it supports; this
    # suite speaks 2024-11-05, so it asks for that, as a real client names its own.
    init_req = {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2024-11-05"}}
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
        # R37 N32 / R38 N41: a file whose tempo nobody knows is NOT stamped with the song's 120; it plays at its own speed.
        assert reg["loop_original_bpm"] == 0.0 and reg.get("loop_bpm_policy") == "ignore", reg
        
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
        reply = send_json_rpc(process, req)["result"]
        assert reply["success"] is True
        # F53 s4 (2026-09-29): render_to_file is a job, like File > Export. The reply comes
        # at once; the file exists when the job is done.
        job_id = reply["created_id"]
        deadline = time.time() + 30.0  # computed once; never extended (Rule 23)
        while time.time() < deadline:
            job_req = {"jsonrpc": "2.0", "id": 16, "method": "tools/call", "params": {"name": "get_job", "arguments": {"job_id": job_id}}}
            job = parse_or_fail(send_json_rpc(process, job_req)["result"]["content"][0]["text"], "get_job for render_to_file")
            if job["status"].lower() not in ("queued", "running"):
                break
            time.sleep(0.05)
        assert job["status"].lower() == "done", f"export job did not finish: {job}"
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
    
    # Save project to temp path so audio recording has valid directory context
    rec_proj_file = os.path.abspath("tests/temp/test_mcp_e2e_rec.tocco")
    save_proj_req = {
        "jsonrpc": "2.0", "id": 331, "method": "tools/call",
        "params": {
            "name": "dispatch_command",
            "arguments": {
                "command_name": "save_project",
                "arguments": {"path": rec_proj_file}
            }
        }
    }
    save_reply = send_json_rpc(process, save_proj_req)
    assert save_reply.get("result", {}).get("success") is True, f"save_project refused: {save_reply}"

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
    
    # Allow real-time audio thread to process blocks and record audio pass
    time.sleep(0.3)
    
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
    res_off = send_json_rpc(process, rec_off_req)
    # Drain the host log FIRST: if the stop failed, its reason is in that stream and
    # a bare AssertionError would throw it away along with the explanation.
    drain_stderr(process, prefix="HOST LOG: ")
    assert res_off["result"]["success"] is True, f"toggle_record OFF failed: {res_off}"
    
    # Verify that the Audio track now contains a recorded region referencing a WAV file
    state = get_shadow_state(process, 37)
    tracks = state["tracks"]
    rec_track = [t for t in tracks if t["id"] == "trk_audio_rec"][0]
    print(f"[DEBUG_E2E] rec_track: {rec_track}", file=sys.stderr)
    assert len(rec_track["regions"]) == 1
    region = rec_track["regions"][0]
    assert region["type"] == "audio"
    assert "recorded_audio" in region["file_reference"]
    assert region["file_reference"].endswith(".wav")
    # R28 stage 7: media references are deliberately stored PROJECT-RELATIVE so a song
    # survives being moved or copied to another folder (R28 stages 1-2, A29-01/08).
    # This assertion used to resolve the reference against the working directory, so it
    # failed on a correct value; resolve it the way the app does, against the project.
    resolved_reference = os.path.join(os.path.dirname(rec_proj_file), region["file_reference"])
    assert os.path.exists(resolved_reference), (
        f"recorded media missing: reference={region['file_reference']!r} "
        f"resolved={resolved_reference!r}")
    
    # Cleanup: remove the created wav file. This used the unresolved relative reference
    # too, so it never actually deleted anything and every run left another take behind.
    if os.path.exists(resolved_reference):
        try:
            os.remove(resolved_reference)
        except Exception:
            pass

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
    # F65: an older style name is stored as the style it resolves to.
    assert track["drummer_style"] == "electronic_dance"
    assert abs(track["drummer_intensity"] - 0.75) < 0.001
    assert abs(track["drummer_complexity"] - 0.6) < 0.001
    assert len(track["regions"]) == 1
    assert len(track["regions"][0]["midi_notes"]) > 0
    # F65: the pattern arrived as a take that records how it was made, on the kit's own keys.
    take = track["regions"][0]["takes"][-1]
    assert take["drummer_recipe"]["style_id"] == "electronic_dance"
    assert any(n["pitch"] == 39 for n in track["regions"][0]["midi_notes"])  # the Circuit Kit clap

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

def test_timing_anchor_door(process):
    """F48 s1: the agent's timing door, through the real binary. The happy path
    (add -> read back -> move -> reset) and one refusal by name (an edge anchor
    cannot be moved), each read back through list_timing_anchors."""
    def dispatch(req_id, name, arguments):
        req = {"jsonrpc": "2.0", "id": req_id, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": name, "arguments": arguments}}}
        return send_json_rpc(process, req)["result"]

    def timing(req_id):
        req = {"jsonrpc": "2.0", "id": req_id, "method": "tools/call", "params": {"name": "list_timing_anchors", "arguments": {"region_id": "rgn_timing"}}}
        res = send_json_rpc(process, req)
        assert "result" in res, f"list_timing_anchors returned no result: {res}"
        return res["result"]

    assert dispatch(9100, "add_track", {"id": "trk_timing", "name": "TimingTrack", "type": "audio"})["success"] is True
    wav_path = os.path.abspath("tests/temp/test_e2e_timing.wav")
    create_dummy_wav(wav_path)
    try:
        assert dispatch(9101, "import_audio_file", {"track_id": "trk_timing", "file_path": wav_path, "start_beat": 4.0, "region_id": "rgn_timing"})["success"] is True
        state = get_shadow_state(process, 9102)
        reg = [t for t in state["tracks"] if t["id"] == "trk_timing"][0]["regions"][0]
        start, length = reg["start_beat"], reg["length_beats"]
        assert timing(9103)["has_timing_edits"] is False

        # Half a second into a one-second file, placed a little early of the middle.
        added = dispatch(9104, "add_timing_anchor", {"region_id": "rgn_timing", "source_seconds": 0.5, "target_beat": start + length * 0.45})
        assert added["success"] is True, added
        anchor_id = added["created_id"]
        report = timing(9105)
        assert report["has_timing_edits"] is True
        ids = [a["id"] for a in report["anchors"]]
        assert len(ids) == 3 and ids[1] == anchor_id
        assert report["anchors"][0]["is_region_edge"] is True and report["anchors"][2]["is_region_edge"] is True

        assert dispatch(9106, "move_timing_anchor", {"region_id": "rgn_timing", "anchor_id": anchor_id, "target_beat": start + length * 0.5})["success"] is True
        assert abs(timing(9107)["anchors"][1]["target_beat"] - (start + length * 0.5)) < 1e-9

        refused = dispatch(9108, "move_timing_anchor", {"region_id": "rgn_timing", "anchor_id": ids[0], "target_beat": start + 0.1})
        assert refused["success"] is False
        # F48 s3: only the region's START is fixed now (the end follows the audio before it).
        assert "region's start" in refused["content"][0]["text"], refused

        assert dispatch(9109, "reset_timing", {"region_id": "rgn_timing"})["success"] is True
        assert timing(9110)["has_timing_edits"] is False
    finally:
        if os.path.exists(wav_path):
            os.remove(wav_path)

def create_click_wav(path, clicks):
    """One second of mono 44.1 kHz silence with a 30 ms decaying 1 kHz click at each time in `clicks`."""
    import wave, struct, math
    rate = 44100
    samples = [0.0] * rate
    for at in clicks:
        start = int(round(at * rate))
        for i in range(int(0.030 * rate)):
            t = i / rate
            if start + i < rate:
                samples[start + i] = 0.8 * math.exp(-t * 120.0) * math.sin(2 * math.pi * 1000.0 * t)
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(b"".join(struct.pack("<h", int(s * 32767)) for s in samples))

def test_detect_transients_door(process):
    """F48 s2: the Timing editor's Detect button, for an agent, through the real binary.
    A click track reports its clicks where the file puts them; a silent file says it is
    silent rather than inventing hits; and detection changes no timing edit."""
    def dispatch(req_id, name, arguments):
        req = {"jsonrpc": "2.0", "id": req_id, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": name, "arguments": arguments}}}
        return send_json_rpc(process, req)["result"]

    def detect(req_id, region_id):
        req = {"jsonrpc": "2.0", "id": req_id, "method": "tools/call", "params": {"name": "detect_transients", "arguments": {"region_id": region_id}}}
        res = send_json_rpc(process, req)
        assert "result" in res and "job_id" in res["result"], f"detect_transients queued nothing: {res}"
        job_id = res["result"]["job_id"]
        deadline = time.time() + 30.0  # computed once; never extended (Rule 23)
        while time.time() < deadline:
            job_req = {"jsonrpc": "2.0", "id": req_id + 1, "method": "tools/call", "params": {"name": "get_job", "arguments": {"job_id": job_id}}}
            job = parse_or_fail(send_json_rpc(process, job_req)["result"]["content"][0]["text"], "get_job for detect_transients")
            if job["status"] not in ("queued", "running", "Queued", "Running"):
                assert "result_ref" in job, f"detection job ended without a result: {job}"
                return parse_or_fail(job["result_ref"], "detect_transients result_ref")
            time.sleep(0.05)
        raise AssertionError(f"detect_transients job {job_id} did not finish within 30 s")

    clicks_path = os.path.abspath("tests/temp/test_e2e_timing_clicks.wav")
    silent_path = os.path.abspath("tests/temp/test_e2e_timing_silent.wav")
    create_click_wav(clicks_path, [0.25, 0.75])
    create_dummy_wav(silent_path)
    try:
        assert dispatch(9200, "add_track", {"id": "trk_transients", "name": "Transients", "type": "audio"})["success"] is True
        assert dispatch(9201, "import_audio_file", {"track_id": "trk_transients", "file_path": clicks_path, "start_beat": 0.0, "region_id": "rgn_clicks"})["success"] is True
        assert dispatch(9202, "import_audio_file", {"track_id": "trk_transients", "file_path": silent_path, "start_beat": 8.0, "region_id": "rgn_silent"})["success"] is True

        found = detect(9210, "rgn_clicks")
        assert found["verdict"] == "found", found
        times = [t["source_seconds"] for t in found["transients"]]
        assert len(times) == 2, found
        assert abs(times[0] - 0.25) < 0.005 and abs(times[1] - 0.75) < 0.005, times
        assert "not beats" in found["summary"], found

        silent = detect(9220, "rgn_silent")
        assert silent["verdict"] == "silent" and silent["transients"] == [], silent

        req = {"jsonrpc": "2.0", "id": 9230, "method": "tools/call", "params": {"name": "list_timing_anchors", "arguments": {"region_id": "rgn_clicks"}}}
        assert send_json_rpc(process, req)["result"]["has_timing_edits"] is False
    finally:
        for p in (clicks_path, silent_path):
            if os.path.exists(p):
                os.remove(p)

def test_timing_part_speed_and_quantize_doors(process):
    """F48 s3: slow one part down, then quantize, through the real binary. Slowing the part
    to half speed makes the region longer by exactly that part's length (the rest keeps its
    speed); a quantize is proposed, plays, and is kept by one accept; a made-up listen
    version is refused by name."""
    def dispatch(req_id, name, arguments):
        req = {"jsonrpc": "2.0", "id": req_id, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": name, "arguments": arguments}}}
        return send_json_rpc(process, req)["result"]

    def timing(req_id):
        req = {"jsonrpc": "2.0", "id": req_id, "method": "tools/call", "params": {"name": "list_timing_anchors", "arguments": {"region_id": "rgn_parts"}}}
        res = send_json_rpc(process, req)
        assert "result" in res, f"list_timing_anchors returned no result: {res}"
        return res["result"]

    def region_length(req_id):
        state = get_shadow_state(process, req_id)
        return [t for t in state["tracks"] if t["id"] == "trk_parts"][0]["regions"][0]["length_beats"]

    clicks_path = os.path.abspath("tests/temp/test_e2e_timing_parts.wav")
    create_click_wav(clicks_path, [0.25, 0.75])
    try:
        assert dispatch(9300, "add_track", {"id": "trk_parts", "name": "Parts", "type": "audio"})["success"] is True
        assert dispatch(9301, "import_audio_file", {"track_id": "trk_parts", "file_path": clicks_path, "start_beat": 0.0, "region_id": "rgn_parts"})["success"] is True
        before = region_length(9302)

        anchored = dispatch(9303, "anchor_timing_notes_in_place", {"region_id": "rgn_parts", "source_seconds": [0.25, 0.75]})
        assert anchored["success"] is True and anchored["created_id"] == "2", anchored
        anchors = timing(9304)["anchors"]
        assert len(anchors) == 4, anchors
        assert abs(region_length(9305) - before) < 1e-9  # anchoring in place changes nothing

        a, b = anchors[1]["target_beat"], anchors[2]["target_beat"]
        slowed = dispatch(9306, "set_timing_part_speed", {"region_id": "rgn_parts", "start_beat": a, "end_beat": b, "speed": 0.5})
        assert slowed["success"] is True, slowed
        assert abs(region_length(9307) - (before + (b - a))) < 1e-6, (before, a, b, region_length(9308))

        # A sixteenth grid. This checks the DOOR (propose, play, accept), not quantize arithmetic --
        # [f48][sitting3] proves that; a finer grid keeps a nearest-line tie from refusing the proposal.
        proposed = dispatch(9309, "propose_timing_quantize", {"region_id": "rgn_parts", "grid_beats": 0.25, "strength_percent": 100})
        assert proposed["success"] is True, proposed
        report = timing(9310)
        assert report["has_proposal"] is True and report["listen"] == "proposed", report
        assert "1/4-beat grid" in report["proposal_description"], report

        assert dispatch(9311, "accept_timing_proposal", {"region_id": "rgn_parts"})["success"] is True
        report = timing(9312)
        assert report["has_proposal"] is False and report["earlier_versions"] == 1, report

        refused = dispatch(9313, "set_timing_listen", {"region_id": "rgn_parts", "version": "louder"})
        assert refused["success"] is False, refused
    except BaseException:
        if os.path.exists(clicks_path):
            os.remove(clicks_path)
        raise
    # The shared song still references this timing source during version audition.
    # Its caller owns cleanup after the last consumer closes, not after this edit.
    return clicks_path

def test_named_versions_door(process):
    """F49 s1: named versions, for an agent, through the real binary. Keep a version, change
    the song, restore it (the song comes back, a safety version appears, and the restore is
    one Undo step), and two refusals by name: an id that is a path, and a delete without
    confirm. Runs LAST among the tests that save, because it points the app at its own file."""
    import shutil

    def dispatch(req_id, name, arguments):
        req = {"jsonrpc": "2.0", "id": req_id, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": name, "arguments": arguments}}}
        return send_json_rpc(process, req)["result"]

    def versions(req_id, restore_job_id=None):
        args = {"restore_job_id": restore_job_id} if restore_job_id else {}
        req = {"jsonrpc": "2.0", "id": req_id, "method": "tools/call", "params": {"name": "list_versions", "arguments": args}}
        res = send_json_rpc(process, req)
        assert "result" in res and "versions" in res["result"], f"list_versions returned no listing: {res}"
        return res["result"]

    def wait_job(req_id, job_id):
        deadline = time.time() + 30.0  # computed once; never extended (Rule 23)
        while time.time() < deadline:
            job_req = {"jsonrpc": "2.0", "id": req_id, "method": "tools/call", "params": {"name": "get_job", "arguments": {"job_id": job_id}}}
            job = parse_or_fail(send_json_rpc(process, job_req)["result"]["content"][0]["text"], "get_job for a version job")
            if job["status"].lower() not in ("queued", "running"):
                return job
            time.sleep(0.05)
        raise AssertionError(f"version job {job_id} did not finish within 30 s")

    def track_name(req_id):
        state = get_shadow_state(process, req_id)
        return [t for t in state["tracks"] if t["id"] == "trk_versions"][0]["name"]

    # The song this run saved earlier (test_recording_and_arming) is the one versioned. Saving
    # again here is avoided on purpose: after the whole sequence a save_project takes longer
    # than the harness's 10 s (measured 2026-09-14 with no version tool called; F49 s1 notes §6).
    first = versions(9399)
    assert first["song_saved"] is True, first
    store = first["store_folder"]
    assert store.endswith(".tocco.versions"), store
    shutil.rmtree(store, ignore_errors=True)
    leftovers = [store]
    try:
        assert dispatch(9400, "add_track", {"id": "trk_versions", "name": "Kept Name", "type": "midi"})["success"] is True

        saved = dispatch(9402, "save_named_version", {"label": "Kept Name version", "note": "from the e2e"})
        assert saved["success"] is True and saved.get("created_id"), saved
        job = wait_job(9403, saved["created_id"])
        assert job["status"].lower() == "done", job
        kept = parse_or_fail(job["result_ref"], "save_named_version result_ref")
        assert kept["id"] == "v0001" and kept["label"] == "Kept Name version", kept
        listing = versions(9404)
        assert [v["id"] for v in listing["versions"]] == ["v0001"], listing
        assert os.path.isdir(store)

        assert dispatch(9405, "rename_track", {"id": "trk_versions", "new_name": "Changed Later"})["success"] is True
        restore = dispatch(9406, "restore_version", {"version_id": "v0001"})
        assert restore["success"] is True and restore.get("created_id"), restore
        assert wait_job(9407, restore["created_id"])["status"].lower() == "done"
        asked = time.time()
        deadline = asked + 60.0  # the commit follows the job onto the message thread; computed once (Rule 23)
        state = "not_reached_the_song_yet"
        while time.time() < deadline and state == "not_reached_the_song_yet":
            report = versions(9408, restore["created_id"])
            state = report["restore"]["state"]
            time.sleep(0.05)
        print(f"[F49 s1] restore commit reached the song as '{state}' {time.time() - asked:.1f} s after the job finished", file=sys.stderr)
        assert state == "applied", report
        assert track_name(9409) == "Kept Name"
        origins = [v["origin"] for v in versions(9410)["versions"]]
        assert origins == ["named", "safety_before_restore"], origins

        assert dispatch(9411, "undo", {})["success"] is True
        assert track_name(9412) == "Changed Later"

        # F49 s2: compare and listen through the same doors, on the real binary. The song now
        # differs from v0001 by exactly the track rename, named by the track's stable id.
        compare = dispatch(9417, "compare_versions", {"from": "v0001", "to": "current"})
        assert compare["success"] is True and compare.get("created_id"), compare
        compared = wait_job(9418, compare["created_id"])
        assert compared["status"].lower() == "done", compared
        comparison = parse_or_fail(compared["result_ref"], "compare_versions result_ref")
        renames = [c for c in comparison["changes"] if c["area"] == "track" and c["id"] == "trk_versions"]
        assert len(renames) == 1 and "name: 'Kept Name' -> 'Changed Later'" in renames[0]["details"], comparison
        print(f"[F49 s2] compare_versions: {comparison['summary']}", file=sys.stderr)
        audition = dispatch(9419, "audition_version", {"side": "v0001"})
        assert audition["success"] is True and audition.get("created_id"), audition
        heard = wait_job(9420, audition["created_id"])
        # This run's song has regions (measured 2026-09-14: the job finished and wrote its file).
        assert heard["status"].lower() == "done", heard
        rendered = parse_or_fail(heard["result_ref"], "audition_version result_ref")
        assert os.path.isfile(rendered["file"]) and rendered["seconds"] > 0.0, rendered
        print(f"[F49 s2] audition_version: {rendered['sentence']}", file=sys.stderr)
        assert track_name(9421) == "Changed Later"   # neither door changed the song

        refused = dispatch(9413, "restore_version", {"version_id": "../test_e2e_versions"})
        assert refused["success"] is False and "not a version id" in refused["content"][0]["text"], refused
        refused = dispatch(9414, "delete_version", {"version_id": "v0002", "confirm": False})
        assert refused["success"] is False and "confirm=true" in refused["content"][0]["text"], refused
        assert dispatch(9415, "delete_version", {"version_id": "v0002", "confirm": True})["success"] is True
        assert [v["id"] for v in versions(9416)["versions"]] == ["v0001"]
    finally:
        for p in leftovers:
            shutil.rmtree(p, ignore_errors=True) if os.path.isdir(p) else (os.path.exists(p) and os.remove(p))

def wait_for_verified_keep(call, request_id, arguments):
    """F56 verifies source and preview bytes asynchronously after checkpointing."""
    deadline = time.monotonic() + 40
    while time.monotonic() < deadline:
        reply = call(request_id, "accept_musical_proposal", arguments)
        assert "error" not in reply, reply
        if reply["result"]["status"] == "accepted":
            return reply["result"]
        time.sleep(0.05)
    raise AssertionError("F56 comparison verification did not complete")


def test_f50_fixture_collaboration(process):
    """Deterministic fixture service over the real MCP binary. This proves protocol,
    rendered evidence and atomicity; it is not the human musical-quality exercise."""
    import shutil
    import wave

    def call(req_id, name, arguments):
        return send_json_rpc(process, {"jsonrpc": "2.0", "id": req_id,
            "method": "tools/call", "params": {"name": name, "arguments": arguments}})

    def dispatch(req_id, name, arguments):
        return call(req_id, "dispatch_command", {"command_name": name,
            "arguments": arguments})["result"]

    def wait_job(req_id, job_id):
        deadline = time.time() + 35.0
        while time.time() < deadline:
            res = call(req_id, "get_job", {"job_id": job_id})
            job = parse_or_fail(res["result"]["content"][0]["text"], "F50 job")
            if job["status"].lower() not in ("queued", "running"):
                return job
            time.sleep(0.05)
        raise AssertionError(f"F50 job {job_id} did not finish in 35 s")

    fixture_midi = os.path.abspath("tests/temp/f50_fixture_phrase.mid")
    create_dummy_midi(fixture_midi)  # one E4 note; the option moves it to C4
    store = None
    try:
        # Earlier cases intentionally delete source files. Start this comparison
        # with a complete song, keeping F56's missing-source refusal intact.
        assert dispatch(9498, "new_project", {"unsaved": "discard"})["success"] is True
        assert dispatch(9499, "save_project", {
            "path": os.path.abspath("tests/temp/test_mcp_e2e_rec.tocco")})["success"] is True
        assert dispatch(9500, "add_track", {"id": "trk_f50_fixture", "name": "Fixture melody",
            "type": "midi"})["success"] is True
        assert dispatch(9501, "import_midi_file", {"track_id": "trk_f50_fixture",
            "file_path": fixture_midi, "start_beat": 200.0,
            "region_id": "rgn_f50_fixture", "tempo_policy": "keep"})["success"] is True
        assert dispatch(9502, "set_selection", {"track_id": "trk_f50_fixture",
            "region_id": "rgn_f50_fixture"})["success"] is True
        context = call(9503, "get_selected_musical_context",
            {"concern": "Fixture phrase lacks a clear landing"})["result"]
        assert len(json.dumps(context).encode("utf-8")) <= 8192, context
        assert context["source_revision"] and context["selection_revision"], context
        state = get_shadow_state(process, 9504)
        region = next(r for t in state["tracks"] if t["id"] == "trk_f50_fixture"
                      for r in t["regions"] if r["id"] == "rgn_f50_fixture")
        note = region["midi_notes"][0]
        assert note["pitch"] == 64, note
        operation = {"command_name": "update_midi_note", "arguments": {
            "note_id": note["id"], "pitch": 60, "start_beat": note["start_beat"],
            "length_beats": note["length_beats"], "velocity": 0.8}}
        offer = {"author": "deterministic fixture service", "service_id": "fixture",
            "source_revision": context["source_revision"],
            "selection_revision": context["selection_revision"],
            "concern": "Fixture phrase lacks a clear landing",
            "explanation": "Move the fixture E4 to C4 to test an audible option.",
            "expected_effect": "Lower ending pitch", "range_start_beat": 200.0,
            "range_end_beat": 201.0, "operations": [operation]}
        prepared = call(9505, "submit_musical_proposal", offer)["result"]
        proposal_id = prepared["proposal_id"]
        assert get_shadow_state(process, 9506)["tracks"] == state["tracks"]
        assert call(9507, "accept_musical_proposal", {"proposal_id": proposal_id,
            "approved_by_user": True}).get("error")
        render = call(9508, "render_musical_proposal", {"proposal_id": proposal_id})["result"]
        preview = wait_job(9509, render["preview_job_id"])
        assert preview["status"].lower() == "done", preview
        evidence = parse_or_fail(preview["result_ref"], "F50 preview evidence")
        assert evidence["ok"] and evidence["source_revision"] == context["source_revision"]
        for ref in ("original_preview_ref", "candidate_preview_ref"):
            with wave.open(evidence[ref], "rb") as wav:
                assert wav.getnchannels() == 2 and wav.getframerate() == 44100
                assert wav.getnframes() > 0
        assert call(9510, "accept_musical_proposal", {"proposal_id": proposal_id,
            "approved_by_user": False}).get("error")
        checkpoint = call(9511, "accept_musical_proposal", {"proposal_id": proposal_id,
            "approved_by_user": True})["result"]
        assert checkpoint["checkpoint_job_id"] and checkpoint["status"] == "prepared", checkpoint
        assert wait_job(9512, checkpoint["checkpoint_job_id"])["status"].lower() == "done"
        accepted = wait_for_verified_keep(call, 9513, {"proposal_id": proposal_id,
            "approved_by_user": True})
        assert accepted["status"] == "accepted" and accepted["checkpoint_version_id"]
        after = get_shadow_state(process, 9514)
        kept = next(r for t in after["tracks"] if t["id"] == "trk_f50_fixture"
                    for r in t["regions"] if r["id"] == "rgn_f50_fixture")
        assert kept["midi_notes"][0]["pitch"] == 60
        assert dispatch(9515, "undo", {})["success"] is True
        undone = get_shadow_state(process, 9516)
        original = next(r for t in undone["tracks"] if t["id"] == "trk_f50_fixture"
                        for r in t["regions"] if r["id"] == "rgn_f50_fixture")
        assert original["midi_notes"][0]["pitch"] == 64
        assert dispatch(9517, "redo", {})["success"] is True
        listing = call(9518, "list_versions", {})["result"]
        store = listing["store_folder"]
        assert os.path.isdir(store) and accepted["checkpoint_version_id"] in [
            v["id"] for v in listing["versions"]]
        print("[F50 fixture] context, rendered WAVs, checkpoint, Keep/Undo/Redo passed; "
              "this is fixture output, not Sowily's musical choice", file=sys.stderr)
    finally:
        if os.path.exists(fixture_midi):
            os.remove(fixture_midi)
        if store and os.path.isdir(store):
            shutil.rmtree(store, ignore_errors=True)

def test_f54_musical_options(process):
    """F54 agent route over the real MCP binary, with NO model: discover the catalogue,
    request bounded voicing options, page detail, submit one as an F50 proposal, render
    Original/Option, keep it with approval, and undo. Records context bytes, request
    count and elapsed time for the notes. Not Sowily's musical verdict."""
    import shutil
    started = time.time()
    calls = {"n": 0}

    def call(req_id, name, arguments):
        calls["n"] += 1
        return send_json_rpc(process, {"jsonrpc": "2.0", "id": req_id,
            "method": "tools/call", "params": {"name": name, "arguments": arguments}})

    def dispatch(req_id, name, arguments):
        return call(req_id, "dispatch_command", {"command_name": name, "arguments": arguments})["result"]

    def wait_job(req_id, job_id):
        deadline = time.time() + 40.0
        while time.time() < deadline:
            job = parse_or_fail(call(req_id, "get_job", {"job_id": job_id})["result"]["content"][0]["text"], "F54 job")
            if job["status"].lower() not in ("queued", "running"):
                return job
            time.sleep(0.05)
        raise AssertionError(f"F54 job {job_id} did not finish in 40 s")

    listed = send_json_rpc(process, {"jsonrpc": "2.0", "id": 9600, "method": "tools/list", "params": {}})
    names = {t["name"] for t in listed["result"]["tools"]}
    for tool in ("list_musical_operations", "request_musical_options", "read_musical_option_detail", "submit_musical_option"):
        assert tool in names, tool
    catalogue = call(9601, "list_musical_operations", {})["result"]
    assert catalogue["catalogue_version"] == "f76.catalogue.1", catalogue  # F55 added apply_style_pack; F76 propose_melody_turns
    resource = send_json_rpc(process, {"jsonrpc": "2.0", "id": 9602, "method": "resources/read",
        "params": {"uri": "tocco://theory/operations"}})
    assert "propose_voicings" in resource["result"]["contents"][0]["text"]

    assert dispatch(9603, "add_track", {"id": "trk_f54", "name": "F54 keys", "type": "midi"})["success"] is True
    assert dispatch(9604, "create_midi_region", {"track_id": "trk_f54", "region_id": "rgn_f54",
        "start_beat": 300.0, "length_beats": 8.0})["success"] is True
    chords = [(0.0, [48, 55, 60, 64]), (4.0, [41, 48, 53, 57])]   # C then F, bass first
    req = 9605
    for start, pitches in chords:
        for pitch in pitches:
            req += 1
            assert dispatch(req, "add_midi_note", {"region_id": "rgn_f54", "pitch": pitch,
                "start_beat": start, "length_beats": 4.0, "velocity": 0.7})["success"] is True
    assert dispatch(9620, "set_selection", {"track_id": "trk_f54", "region_id": "rgn_f54"})["success"] is True
    context = call(9621, "get_selected_musical_context", {"concern": "a different voicing"})["result"]
    context_bytes = len(json.dumps(context).encode("utf-8"))
    before = get_shadow_state(process, 9622)

    limits = {"register_low": 40, "register_high": 76, "max_voice_movement": 7}
    request = {"operation": "propose_voicings", "source_revision": context["source_revision"],
        "selection_revision": context["selection_revision"], "intention": "a different voicing",
        "hard_constraints": limits, "seed": 3}
    bad = dict(request, hard_constraints=dict(limits, register_low="low"))
    assert "finite" in call(9623, "request_musical_options", bad)["error"]["message"]
    empty_grid = dict(request, operation="propose_rhythm_variants", hard_constraints={"pulse_grid": 0, "density": 0.5})
    assert "empty grid" in call(9624, "request_musical_options", empty_grid)["error"]["message"]
    options = call(9625, "request_musical_options", request)["result"]
    # R34: the budget is what the AI reads -- the content text. The same fields also ride at
    # result.<field> for scripts (R33 #4), which MCP clients do not pass to the model.
    reply_bytes = len("".join(b["text"] for b in options["content"]).encode("utf-8"))
    assert reply_bytes <= 8192, reply_bytes
    assert len(options["candidates"]) >= 2 and options["novelty"].startswith("not assessed"), options
    assert get_shadow_state(process, 9626)["tracks"] == before["tracks"]
    page = call(9627, "read_musical_option_detail", {"result_id": options["result_id"], "candidate_id": "A"})["result"]
    assert page["edits_total"] == len(page["edits"]) and page["edits_total"] > 0, page
    prepared = call(9628, "submit_musical_option", {"result_id": options["result_id"], "candidate_id": "A",
        "author": "F54 e2e (no model)"})["result"]
    proposal_id = prepared["proposal_id"]
    assert prepared["changes"] and prepared["changes"][-1].startswith("Unchanged inside"), prepared
    render = call(9629, "render_musical_proposal", {"proposal_id": proposal_id})["result"]
    assert wait_job(9630, render["preview_job_id"])["status"].lower() == "done"
    checkpoint = call(9631, "accept_musical_proposal", {"proposal_id": proposal_id, "approved_by_user": True})["result"]
    assert wait_job(9632, checkpoint["checkpoint_job_id"])["status"].lower() == "done"
    accepted = wait_for_verified_keep(call, 9633, {"proposal_id": proposal_id, "approved_by_user": True})
    assert accepted["status"] == "accepted", accepted
    assert get_shadow_state(process, 9634)["tracks"] != before["tracks"]
    assert dispatch(9635, "undo", {})["success"] is True
    undone = get_shadow_state(process, 9636)
    def region_of(state):
        return next(r for t in state["tracks"] if t["id"] == "trk_f54" for r in t["regions"] if r["id"] == "rgn_f54")
    was, now = region_of(before), region_of(undone)
    differing = sorted(k for k in set(was) | set(now) if was.get(k) != now.get(k))
    print(f"[F54 undo] region fields differing after Undo: {differing}", file=sys.stderr)
    # Undo restores the notes exactly. Tocco's Undo reloads a saved snapshot, and loading gives a
    # take-less region its "Take 1" record (pre-F54 behaviour); that bookkeeping field is reported above.
    assert [(n["pitch"], n["start_beat"], n["length_beats"]) for n in now["midi_notes"]] ==            [(n["pitch"], n["start_beat"], n["length_beats"]) for n in was["midi_notes"]]
    assert set(differing) <= {"takes", "active_take_id"}, differing
    store = call(9637, "list_versions", {})["result"]["store_folder"]
    if store and os.path.isdir(store):
        shutil.rmtree(store, ignore_errors=True)
    print(f"[F54 native loop] model=none provider=none context_bytes={context_bytes} "
          f"options_reply_bytes={reply_bytes} requests={calls['n']} elapsed_s={time.time() - started:.2f} "
          f"corrections=0 choice=Keep option A then Undo (scripted, not a human choice)", file=sys.stderr)

def test_f55_style_packs(process):
    """F55 agent route over the real MCP binary, with NO model: list and read packs, refuse a
    broken pack by name, install a copy, apply it to a 2-bar chords-and-melody passage, page the
    replacement, submit, render, keep with approval, undo, and remove the copy. Records context
    bytes, request count and elapsed time for the notes. Not Sowily's musical verdict."""
    import pathlib
    import shutil
    REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
    started = time.time()
    calls = {"n": 0}

    def call(req_id, name, arguments):
        calls["n"] += 1
        return send_json_rpc(process, {"jsonrpc": "2.0", "id": req_id,
            "method": "tools/call", "params": {"name": name, "arguments": arguments}})

    def dispatch(req_id, name, arguments):
        return call(req_id, "dispatch_command", {"command_name": name, "arguments": arguments})["result"]

    def wait_job(req_id, job_id):
        deadline = time.time() + 40.0
        while time.time() < deadline:
            job = parse_or_fail(call(req_id, "get_job", {"job_id": job_id})["result"]["content"][0]["text"], "F55 job")
            if job["status"].lower() not in ("queued", "running"):
                return job
            time.sleep(0.05)
        raise AssertionError(f"F55 job {job_id} did not finish in 40 s")

    listed = send_json_rpc(process, {"jsonrpc": "2.0", "id": 9700, "method": "tools/list", "params": {}})
    names = {t["name"] for t in listed["result"]["tools"]}
    for tool in ("list_style_packs", "read_style_pack", "check_style_pack", "install_style_pack", "remove_style_pack"):
        assert tool in names, tool
    packs = call(9701, "list_style_packs", {})["result"]
    ids = {row["pack_id"] for row in packs["packs"]}
    assert {"tocco.straight-electronic-groove", "tocco.swung-small-ensemble-comping"} <= ids, packs
    detail = call(9702, "read_style_pack", {"pack_id": "tocco.straight-electronic-groove"})["result"]
    assert detail["guidance_is_data_not_authority"] is True and detail["novelty"].startswith("not assessed"), detail
    schema = send_json_rpc(process, {"jsonrpc": "2.0", "id": 9703, "method": "resources/read",
        "params": {"uri": "tocco://packs/schema"}})
    assert "strike_pattern" in schema["result"]["contents"][0]["text"]

    work = pathlib.Path(tempfile.mkdtemp(prefix="tocco_f55_e2e_"))
    try:
        source = REPO_ROOT / "assets" / "packs" / "straight-electronic-groove"
        copy = work / "copy"
        shutil.copytree(source, copy)
        manifest = json.loads((copy / "pack.json").read_text(encoding="utf-8"))
        manifest["id"] = "test.e2e-groove"
        (copy / "pack.json").write_text(json.dumps(manifest), encoding="utf-8")
        broken = work / "broken"
        shutil.copytree(copy, broken)
        bad = dict(manifest)
        bad["alternatives"] = json.loads(json.dumps(manifest["alternatives"]))
        bad["alternatives"][0]["steps"][0]["op"] = "run_script"
        (broken / "pack.json").write_text(json.dumps(bad), encoding="utf-8")
        refused = call(9704, "check_style_pack", {"path": str(broken)})
        assert "run_script" in refused["error"]["message"] and "not a Tocco pack operation" in refused["error"]["message"], refused
        installed = call(9705, "install_style_pack", {"path": str(copy)})["result"]
        assert installed["pack_id"] == "test.e2e-groove", installed

        assert dispatch(9706, "add_track", {"id": "trk_f55_keys", "name": "F55 keys", "type": "midi"})["success"] is True
        assert dispatch(9707, "add_track", {"id": "trk_f55_lead", "name": "F55 lead", "type": "midi"})["success"] is True
        for track, region in (("trk_f55_keys", "rgn_f55_keys"), ("trk_f55_lead", "rgn_f55_lead")):
            assert dispatch(9708, "create_midi_region", {"track_id": track, "region_id": region,
                "start_beat": 400.0, "length_beats": 8.0})["success"] is True
        req = 9710
        for start, pitches in ((0.0, [48, 55, 60, 64]), (4.0, [41, 48, 53, 57])):   # C then F
            for pitch in pitches:
                req += 1
                assert dispatch(req, "add_midi_note", {"region_id": "rgn_f55_keys", "pitch": pitch,
                    "start_beat": start, "length_beats": 4.0, "velocity": 0.7})["success"] is True
        for start, pitch in ((0.0, 76), (4.0, 77)):   # a two-note melody above the chords
            req += 1
            assert dispatch(req, "add_midi_note", {"region_id": "rgn_f55_lead", "pitch": pitch,
                "start_beat": start, "length_beats": 4.0, "velocity": 0.8})["success"] is True
        assert dispatch(9730, "set_selection", {"track_ids": ["trk_f55_keys", "trk_f55_lead"],
            "region_ids": ["rgn_f55_keys", "rgn_f55_lead"]})["success"] is True
        context = call(9731, "get_selected_musical_context", {"concern": "make the chords drive"})["result"]
        context_bytes = len(json.dumps(context).encode("utf-8"))
        before = get_shadow_state(process, 9732)
        request = {"operation": "apply_style_pack", "source_revision": context["source_revision"],
            "selection_revision": context["selection_revision"], "intention": "make the chords drive",
            "track_roles": {"trk_f55_keys": "harmony", "trk_f55_lead": "melody"},
            "hard_constraints": {"pack_id": "test.e2e-groove", "parameters": {"pulse": "quarters"}}, "seed": 11}
        missing = dict(request, hard_constraints={"pack_id": "no.such-pack"})
        assert "No style pack 'no.such-pack'" in call(9733, "request_musical_options", missing)["error"]["message"]
        wrong = dict(request, hard_constraints={"pack_id": "test.e2e-groove", "parameters": {"pulse": "constantly"}})
        assert "has no choice 'constantly'" in call(9734, "request_musical_options", wrong)["error"]["message"]
        options = call(9735, "request_musical_options", request)["result"]
        reply_bytes = len("".join(b["text"] for b in options["content"]).encode("utf-8"))  # R34: what the AI reads
        assert reply_bytes <= 8192, reply_bytes
        assert [c["candidate_id"] for c in options["candidates"]] == ["A", "B"], options
        assert options["style_pack"]["pack_id"] == "test.e2e-groove"
        assert get_shadow_state(process, 9736)["tracks"] == before["tracks"]
        page = call(9737, "read_musical_option_detail", {"result_id": options["result_id"], "candidate_id": "A"})["result"]
        assert page["edits"][0]["command_name"] == "replace_region_notes", page
        assert page["edits"][0]["arguments"]["notes_total"] == 32, page   # 2 bars x 4 beats x 4-note chords
        prepared = call(9738, "submit_musical_option", {"result_id": options["result_id"], "candidate_id": "A",
            "author": "F55 e2e (no model)"})["result"]
        assert prepared["generator"]["pack_id"] == "test.e2e-groove", prepared
        assert any("replace 8 notes" in line for line in prepared["changes"]), prepared["changes"]
        render = call(9739, "render_musical_proposal", {"proposal_id": prepared["proposal_id"]})["result"]
        assert wait_job(9740, render["preview_job_id"])["status"].lower() == "done"
        checkpoint = call(9741, "accept_musical_proposal", {"proposal_id": prepared["proposal_id"], "approved_by_user": True})["result"]
        assert wait_job(9742, checkpoint["checkpoint_job_id"])["status"].lower() == "done"
        accepted = wait_for_verified_keep(call, 9743, {"proposal_id": prepared["proposal_id"], "approved_by_user": True})
        assert accepted["status"] == "accepted", accepted
        kept = get_shadow_state(process, 9744)
        def notes_of(state, track):
            return [(n["pitch"], n["start_beat"]) for t in state["tracks"] if t["id"] == track
                    for r in t["regions"] for n in r["midi_notes"]]
        assert len(notes_of(kept, "trk_f55_keys")) == 32
        assert notes_of(kept, "trk_f55_lead") == notes_of(before, "trk_f55_lead")
        assert dispatch(9745, "undo", {})["success"] is True
        assert sorted(notes_of(get_shadow_state(process, 9746), "trk_f55_keys")) == sorted(notes_of(before, "trk_f55_keys"))
        removed = call(9747, "remove_style_pack", {"pack_id": "test.e2e-groove"})["result"]
        assert "Notes you kept from it stay in your songs" in removed["explanation"], removed
        store = call(9748, "list_versions", {})["result"]["store_folder"]
        if store and os.path.isdir(store):
            shutil.rmtree(store, ignore_errors=True)
        print(f"[F55 native loop] model=none provider=none context_bytes={context_bytes} "
              f"options_reply_bytes={reply_bytes} requests={calls['n']} elapsed_s={time.time() - started:.2f} "
              f"corrections=0 choice=Keep option A then Undo (scripted, not a human choice)", file=sys.stderr)
    finally:
        shutil.rmtree(work, ignore_errors=True)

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

    # R33 #8 (0.1.1 stress test): a height outside [40, 200] is REFUSED with a sentence, no
    # longer clamped -- a value the AI did not ask for is never stored. The row keeps 90.
    clamp_req = {"jsonrpc": "2.0", "id": 180, "method": "tools/call", "params": {"name": "dispatch_command", "arguments": {"command_name": "set_track_row_height", "arguments": {"track_id": "trk_polish", "height": 9999.0}}}}
    assert send_json_rpc(process, clamp_req)["result"]["success"] is False
    state = get_shadow_state(process, 181)
    track = [t for t in state["tracks"] if t["id"] == "trk_polish"][0]
    assert track["row_height"] == 90.0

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
    assert res["result"]["_meta"]["io.modelcontextprotocol/serverInfo"]["name"] == "Tocco"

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
    # F53 s4: the compact memory/dropout verdict, from the real app. Healthy or not, it
    # always says something, so an agent never has to guess what an empty field means.
    health = res["result"]["resource_health"]
    assert isinstance(health["needsAttention"], bool)
    assert isinstance(health["reasons"], list)
    assert health["line"], "resource_health.line is empty"
    assert health["needsAttention"] == (len(health["reasons"]) > 0)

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

def test_local_library_discovery(process):
    """A personal file needs no manifest, and a missing folder is never substituted."""
    with tempfile.TemporaryDirectory(prefix="tocco_f52_library_") as folder:
        path = os.path.join(folder, "Personal phrase.wav")
        create_dummy_wav(path)

        def listing(directory, request_id):
            return send_json_rpc(process, {
                "jsonrpc": "2.0", "id": request_id, "method": "tools/call",
                "params": {"name": "list_loops", "arguments": {"folder": directory}}
            })["result"]

        result = listing(folder, 970)
        assert result["folder_found"] and result["total"] == 1, result
        row = result["loops"][0]
        assert row["file"] == "Personal phrase.wav" and row["available"], row
        assert os.path.samefile(row["absolute_path"], path), row
        assert row["bpm"] == 0 and row["key"] == "", row
        missing = listing(os.path.join(folder, "disconnected"), 971)
        assert not missing["folder_found"] and missing["loops"] == [], missing
        assert "Missing folder" in missing["problem"], missing


def test_loop_library_aggregate(process):
    """With no explicit `folder`, list_loops reads the SAME aggregate the
    browser shows -- the starter shelf plus every registered My folder,
    through one shared function (LoopFolderRegistry, LoopLibrary::scanAggregate;
    F52 s2). This makes no persisted change, so it asserts the response SHAPE
    rather than an exact count that depends on whatever is really registered
    on this machine."""
    result = send_json_rpc(process, {
        "jsonrpc": "2.0", "id": 972, "method": "tools/call",
        "params": {"name": "list_loops", "arguments": {}}
    })["result"]
    assert result["folder_found"] is True, result
    assert isinstance(result.get("user_folder_count"), int) and result["user_folder_count"] >= 0, result
    assert isinstance(result.get("folder_problems"), list), result
    for issue in result["folder_problems"]:
        assert issue.get("folder") and issue.get("problem"), issue
    assert isinstance(result["loops"], list), result
    for row in result["loops"]:
        assert "is_user_folder" in row and "source_folder" in row, row


def test_loop_favorites(process):
    """Favorite mutations and filtered paging share the shelf without dirtying the song."""
    def call(name, args):
        return send_json_rpc(process, {"jsonrpc": "2.0", "id": 974, "method": "tools/call",
            "params": {"name": name, "arguments": args}})

    before = get_shadow_state(process, 973)
    rows = call("list_loops", {"limit": 2})["result"]["loops"]
    assert len(rows) == 2, rows
    for row in rows:
        assert call("set_loop_favorite", {"asset_id": row["asset_id"], "favorite": True})["result"]["favorite"]
    favorites = call("list_loops", {"view": "favorites", "limit": 1})["result"]
    assert favorites["total"] == 2 and favorites["next_offset"] == 1, favorites
    assert favorites["loops"][0]["favorite"], favorites
    second = call("list_loops", {"view": "favorites", "offset": 1, "limit": 1})["result"]
    assert second["next_offset"] is None, second
    assert second["loops"][0]["asset_id"] != favorites["loops"][0]["asset_id"], second
    recent = call("list_loops", {"view": "recent"})["result"]
    assert recent["total"] == 0, "Favoriting and queries must not invent auditions"
    for args, reason in (({"asset_id": rows[0]["asset_id"], "favorite": "true"}, "boolean favorite"),
                         ({"asset_id": "does_not_exist", "favorite": True}, "Unknown registered loop asset_id")):
        refused = call("set_loop_favorite", args)
        assert reason in refused.get("error", {}).get("message", ""), refused
    refused = call("list_loops", {"view": "typo"})
    assert "view must be all, favorites, or recent" in refused.get("error", {}).get("message", ""), refused
    for row in rows:
        call("set_loop_favorite", {"asset_id": row["asset_id"], "favorite": False})
    assert call("list_loops", {"view": "favorites"})["result"]["total"] == 0
    after = get_shadow_state(process, 975)
    for field in ("tracks", "bpm", "project_file_path", "state_version"):
        assert after.get(field) == before.get(field), field


def start_e2e_process(exe_path):
    """Each independent scenario owns a fresh process and its stream readers."""
    process = subprocess.Popen(
        [exe_path, "--headless", "--project-root", os.path.abspath(".")],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        text=True, encoding="utf-8"
    )
    process.stdout_queue = StreamQueue(process.stdout)
    process.stderr_queue = StreamQueue(process.stderr)
    return process


def run_e2e_test():
    os.makedirs(os.path.abspath("tests/temp"), exist_ok=True)
    exe_path = os.environ.get("TOCCO_TEST_EXE", os.path.join("build", "Debug", "Tocco_testing.exe"))
    if not os.path.isfile(exe_path):
        # F76: a clean checkout that followed developer/BUILDING.md has a Release build only.
        # Name the missing binary instead of failing inside subprocess with WinError 2.
        raise AssertionError(f"Tocco_testing.exe not found at {os.path.abspath(exe_path)}. Build it, "
                             "or set TOCCO_TEST_EXE to its absolute path (e.g. build\\Release\\Tocco_testing.exe).")
    process = start_e2e_process(exe_path)
    timing_parts_source = None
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
        test_local_library_discovery(process)
        test_loop_library_aggregate(process)
        test_loop_favorites(process)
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
        test_timing_anchor_door(process)
        test_detect_transients_door(process)
        timing_parts_source = test_timing_part_speed_and_quantize_doors(process)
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
        assert os.path.isfile(timing_parts_source), "Version audition still needs the timing source"
        test_named_versions_door(process)
        # The prior scenario owns deliberately missing assets and a large Undo
        # history. Neither is input to the independent collaboration fixtures.
        terminate_and_wait(process, name="Tocco (completed version scenario)")
        process = start_e2e_process(exe_path)
        verify_initialization(process)
        test_f50_fixture_collaboration(process)
        test_f54_musical_options(process)
        test_f55_style_packs(process)
        print("All e2e assertion checks passed successfully!", file=sys.stderr)
    finally:
        terminate_and_wait(process, name="Tocco (mcp_e2e test)")
        if timing_parts_source and os.path.isfile(timing_parts_source):
            os.remove(timing_parts_source)

if __name__ == "__main__":
    import traceback
    try:
        run_e2e_test()
        sys.exit(0)
    except Exception as e:
        print(f"E2E Test Failure: {e}", file=sys.stderr)
        traceback.print_exc()
        sys.exit(1)
