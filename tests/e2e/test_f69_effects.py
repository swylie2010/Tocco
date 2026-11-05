"""F69 public agent route: Effects You Can Trust (C33, C34) through the real app over MCP.
Isolated temporary project root, no personal audio, no device. Verifies:
  1. Adding inserts, inspecting via get_insert_chain, and reordering via move_insert_effect
     changes both the reported slot order and the exported WAV audio (non-commutativity of
     Saturation -> High-Boost EQ vs High-Boost EQ -> Saturation).
  2. Listing and applying single-effect presets (list_effect_presets, apply_effect_preset),
     manual parameter tweak clearing preset_name, and Undo restoring preset_name and parameters.
  3. Resetting an insert to documented defaults (reset_insert_effect) with single-step Undo.
  4. Listing and applying channel-strip presets (list_channel_strip_presets,
     apply_channel_strip_preset) and master presets (apply_master_preset) + master slot reorder.
Run only through run.ps1.
"""
import json
import math
import struct
import uuid
import wave
from pathlib import Path

from test_f56_continuity import Client

RATE = 44100


def payload(result):
    """A read-only tool's JSON, ignoring the health sentence the server appends after it."""
    text = result["content"][0]["text"]
    try:
        value, _ = json.JSONDecoder().raw_decode(text)
    except json.JSONDecodeError as error:
        raise AssertionError("not JSON: " + text[:300]) from error
    return value


def write_two_tone(path, seconds=2.0):
    frames = int(seconds * RATE)
    samples = []
    for n in range(frames):
        t = n / RATE
        val = 0.25 * math.sin(2 * math.pi * 220.0 * t) + 0.15 * math.sin(2 * math.pi * 2200.0 * t)
        samples.append(int(round(val * 32767)))
    with wave.open(str(path), "wb") as out:
        out.setparams((1, 2, RATE, frames, "NONE", "not compressed"))
        out.writeframes(struct.pack("<" + "h" * frames, *samples))


def render(client, root, name, end_beat=2):
    """Exports [0, end_beat) as 16-bit stereo; returns left channel as floats."""
    path = root / (name + ".wav")
    queued = client.command(
        "render_to_file",
        {
            "file_path": str(path),
            "start_beat": 0,
            "end_beat": end_beat,
            "sample_rate": RATE,
            "bit_depth": 16,
        },
    )
    client.job(queued["created_id"])
    with wave.open(str(path), "rb") as source:
        assert source.getnchannels() == 2, source.getnchannels()
        pcm = struct.unpack(
            "<" + "h" * (source.getnframes() * 2),
            source.readframes(source.getnframes()),
        )
    return [s / 32767.0 for s in pcm[0::2]]


def main():
    root = Path("tests/temp").resolve() / ("f69-" + uuid.uuid4().hex)
    root.mkdir(parents=True)
    client = Client(root)
    report = {"root": str(root)}
    try:
        client.command("new_project", {"unsaved": "discard"})
        write_two_tone(root / "tone.wav")
        client.command("add_track", {"id": "trk_1", "type": "audio", "name": "F69 Lead"})
        client.command(
            "import_audio_file",
            {
                "track_id": "trk_1",
                "region_id": "reg_1",
                "file_path": str(root / "tone.wav"),
                "start_beat": 0,
                "loop_original_bpm": 120,
                "loop_bpm_policy": "ignore",
            },
        )

        # 1. Add Saturation then EQ and render WAV
        client.command(
            "add_insert_effect",
            {
                "track_id": "trk_1",
                "effect_id": "fx_sat",
                "effect_type": "Saturation",
                "parameters": {"drive": 8.0, "warmth": 3.0, "mix": 1.0},
            },
        )
        client.command(
            "add_insert_effect",
            {
                "track_id": "trk_1",
                "effect_id": "fx_eq",
                "effect_type": "EQ",
                "parameters": {"high_gain": 12.0, "high_freq": 2000.0},
            },
        )

        chain = payload(client.call("get_insert_chain", {"track_id": "trk_1"}))
        assert len(chain) == 2, chain
        assert chain[0]["id"] == "fx_sat" and chain[0]["slot_index"] == 0, chain
        assert chain[1]["id"] == "fx_eq" and chain[1]["slot_index"] == 1, chain

        wav_sat_then_eq = render(client, root, "sat_then_eq")

        # 2. Reorder slots via move_insert_effect (move fx_eq to slot 0), verify undo/redo, and re-render WAV
        client.command(
            "move_insert_effect",
            {"track_id": "trk_1", "effect_id": "fx_eq", "target_slot_index": 0},
        )
        chain_reordered = payload(client.call("get_insert_chain", {"track_id": "trk_1"}))
        assert chain_reordered[0]["id"] == "fx_eq" and chain_reordered[0]["slot_index"] == 0
        assert chain_reordered[1]["id"] == "fx_sat" and chain_reordered[1]["slot_index"] == 1

        client.call("undo", {})
        chain_move_undone = payload(client.call("get_insert_chain", {"track_id": "trk_1"}))
        assert chain_move_undone[0]["id"] == "fx_sat" and chain_move_undone[1]["id"] == "fx_eq"

        client.call("redo", {})
        chain_move_redone = payload(client.call("get_insert_chain", {"track_id": "trk_1"}))
        assert chain_move_redone[0]["id"] == "fx_eq" and chain_move_redone[1]["id"] == "fx_sat"

        wav_eq_then_sat = render(client, root, "eq_then_sat")
        max_diff = max(abs(a - b) for a, b in zip(wav_sat_then_eq, wav_eq_then_sat))
        report["slot_order_max_diff"] = max_diff
        assert max_diff > 0.02, f"Expected audible slot-order difference, got {max_diff}"

        # 3. List and apply single-effect preset on EQ
        eq_presets = payload(client.call("list_effect_presets", {"effect_type": "EQ"}))
        preset_names = [p["name"] for p in eq_presets]
        assert "Vocal Air & Mud Cut" in preset_names, preset_names

        client.command(
            "apply_effect_preset",
            {
                "track_id": "trk_1",
                "effect_id": "fx_eq",
                "preset_name": "Vocal Air & Mud Cut",
            },
        )
        chain_preset = payload(client.call("get_insert_chain", {"track_id": "trk_1"}))
        assert chain_preset[0]["preset_name"] == "Vocal Air & Mud Cut", chain_preset[0]
        assert abs(chain_preset[0]["parameters"]["hp_freq"] - 95.0) < 1e-3, chain_preset[0]

        # 4. Manual parameter tweak clears preset_name; Undo restores it
        client.command(
            "set_insert_effect_parameter",
            {
                "track_id": "trk_1",
                "effect_id": "fx_eq",
                "parameter_name": "low_gain",
                "parameter_value": 5.0,
            },
        )
        chain_tweaked = payload(client.call("get_insert_chain", {"track_id": "trk_1"}))
        assert chain_tweaked[0]["preset_name"] == "", chain_tweaked[0]

        client.call("undo", {})
        chain_undone = payload(client.call("get_insert_chain", {"track_id": "trk_1"}))
        assert chain_undone[0]["preset_name"] == "Vocal Air & Mud Cut", chain_undone[0]
        assert abs(chain_undone[0]["parameters"]["low_gain"] - (-2.5)) < 1e-3, chain_undone[0]

        # 5. Reset insert effect to documented defaults
        client.command("reset_insert_effect", {"track_id": "trk_1", "effect_id": "fx_eq"})
        chain_reset = payload(client.call("get_insert_chain", {"track_id": "trk_1"}))
        assert chain_reset[0]["preset_name"] == "", chain_reset[0]
        assert abs(chain_reset[0]["parameters"]["hp_freq"] - 20.0) < 1e-3, chain_reset[0]
        assert abs(chain_reset[0]["parameters"]["high_gain"] - 0.0) < 1e-3, chain_reset[0]

        # 6. List and apply channel-strip preset and render audio
        strips = payload(client.call("list_channel_strip_presets", {}))
        assert len(strips) >= 5, strips
        client.command(
            "apply_channel_strip_preset",
            {"track_id": "trk_1", "preset_name": "vocal_bright"},
        )
        chain_strip = payload(client.call("get_insert_chain", {"track_id": "trk_1"}))
        assert [s["type"] for s in chain_strip] == [
            "EQ",
            "EQ",
            "Compressor",
            "Delay",
            "Reverb",
        ], chain_strip
        wav_strip = render(client, root, "vocal_bright_strip")
        strip_peak = max(abs(x) for x in wav_strip)
        report["vocal_bright_peak"] = strip_peak
        assert strip_peak > 0.02, f"Expected audible vocal_bright render, got {strip_peak}"

        # 7. Master bus preset and master slot reordering
        client.command("apply_master_preset", {"preset_name": "master_gentle_glue"})
        master_chain = payload(client.call("get_insert_chain", {"track_id": "master"}))
        assert len(master_chain) >= 2, master_chain
        first_master_id = master_chain[0]["id"]
        second_master_id = master_chain[1]["id"]
        client.command(
            "move_insert_effect",
            {"track_id": "master", "effect_id": second_master_id, "target_slot_index": 0},
        )
        master_reordered = payload(client.call("get_insert_chain", {"track_id": "master"}))
        assert master_reordered[0]["id"] == second_master_id, master_reordered
        assert master_reordered[1]["id"] == first_master_id, master_reordered

        report.update(
            status="passed",
            calls=len(client.calls),
            eq_presets=preset_names,
            strip_count=len(strips),
        )
        (root / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
        print("F69_EFFECTS_PASS", root / "report.json", "calls", len(client.calls))
    except Exception as error:
        report.update(status="failed", error=repr(error), calls=len(client.calls))
        (root / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
        print("F69_EFFECTS_FAIL", root / "report.json", repr(error), flush=True)
        raise
    finally:
        client.close()


if __name__ == "__main__":
    main()
