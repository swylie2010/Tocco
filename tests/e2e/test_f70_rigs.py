"""F70 public agent route: Guitar and Bass Rigs (C35, C36) through the real app over MCP.

Isolated temporary project root and app-data folder, no personal audio, no device. Uses the
CC0 dry phrase tests/fixtures/f70_dry/guitar_riff_picked.wav (real direct guitar). Verifies:
  1. list_rigs offers 'none' + six guitar + four bass rigs.
  2. add_guitar_bass_track makes a monitored audio track already wearing a rig, one Undo.
  3. The rig switch (set_rig_on false) exports exactly the DI; on, it exports something else.
  4. move_rig_stage reorders, and Undo puts it back; set_rig_stage switches one stage.
  5. apply_rig replaces the rig (one Undo restores the old one) and a different rig sounds different.
  6. save_rig writes the musician's own rig, which list_rigs then offers and apply_rig uses.
  7. A rig on a MIDI track is refused with a reason.
Run only through run.ps1.
"""
import json
import shutil
import struct
import uuid
import wave
from pathlib import Path

from test_f56_continuity import Client

RATE = 44100
PHRASE = Path("tests/fixtures/f70_dry/guitar_riff_picked.wav")


def payload(result):
    """A read-only tool's JSON, ignoring the health sentence the server appends after it."""
    text = result["content"][0]["text"]
    try:
        value, _ = json.JSONDecoder().raw_decode(text)
    except json.JSONDecodeError as error:
        raise AssertionError("not JSON: " + text[:300]) from error
    return value


def render(client, root, name, end_beat=8):
    """Exports [0, end_beat) as 24-bit stereo; returns the left channel as floats."""
    path = root / (name + ".wav")
    queued = client.command("render_to_file", {"file_path": str(path), "start_beat": 0, "end_beat": end_beat,
                                               "sample_rate": RATE, "bit_depth": 24})
    client.job(queued["created_id"])
    with wave.open(str(path), "rb") as source:
        assert source.getnchannels() == 2, source.getnchannels()
        raw = source.readframes(source.getnframes())
    left = []
    for i in range(0, len(raw), 6):
        left.append(int.from_bytes(raw[i:i + 3], "little", signed=True) / 8388608.0)
    return left


def max_diff(a, b):
    return max(abs(x - y) for x, y in zip(a, b))


def stages(client, track):
    return [s["stage"] for s in payload(client.call("get_rig", {"track_id": track}))["stages"]]


def refused(client, name, args):
    result = client.call("dispatch_command", {"command_name": name, "arguments": args})
    assert not result["success"], result
    return json.dumps(result)


def main():
    root = Path("tests/temp").resolve() / ("f70-" + uuid.uuid4().hex)
    root.mkdir(parents=True)
    shutil.copyfile(PHRASE, root / "riff.wav")
    client = Client(root)
    report = {"root": str(root)}
    try:
        client.command("new_project", {"unsaved": "discard"})
        rigs = payload(client.call("list_rigs", {}))
        assert rigs[0]["key"] == "none", rigs[0]
        assert sum(r.get("family") == "guitar" for r in rigs) == 6, rigs
        assert sum(r.get("family") == "bass" for r in rigs) == 4, rigs

        created = client.command("add_guitar_bass_track", {"name": "Gtr", "rig": "guitar_edge_blues"})
        gtr = created["created_id"]
        rig = payload(client.call("get_rig", {"track_id": gtr}))
        assert rig["rig_name"] == "Edge Blues" and rig["rig_on"], rig
        assert [s["stage"] for s in rig["stages"]] == ["amp", "reverb"], rig
        assert rig["stages"][0]["amp"] == "Guitar - Edge of Breakup", rig["stages"][0]
        assert "rig's own stages add no buffering delay" in rig["monitoring"], rig["monitoring"]
        client.command("import_audio_file", {"track_id": gtr, "region_id": "reg_1", "file_path": str(root / "riff.wav"),
                                             "start_beat": 0, "loop_original_bpm": 120, "loop_bpm_policy": "ignore"})

        # 3. The compare switch: off = exactly the DI.
        rig_on = render(client, root, "edge_on")
        client.command("set_rig_on", {"track_id": gtr, "on": False})
        rig_off = render(client, root, "edge_off")
        client.command("apply_rig", {"track_id": gtr, "rig": "none"})
        dry = render(client, root, "dry")
        client.command("undo")
        assert payload(client.call("get_rig", {"track_id": gtr}))["rig_name"] == "Edge Blues"
        report["off_vs_dry"] = max_diff(rig_off, dry)
        report["on_vs_dry"] = max_diff(rig_on, dry)
        assert report["off_vs_dry"] < 1e-5, report
        assert report["on_vs_dry"] > 0.05, report
        client.command("set_rig_on", {"track_id": gtr, "on": True})

        # 4. Order and one stage.
        client.command("move_rig_stage", {"track_id": gtr, "stage": "reverb", "to_slot_index": 0})
        assert stages(client, gtr) == ["reverb", "amp"]
        client.command("undo")
        assert stages(client, gtr) == ["amp", "reverb"]
        client.command("set_rig_stage", {"track_id": gtr, "stage": "reverb", "enabled": False})
        assert [s["enabled"] for s in payload(client.call("get_rig", {"track_id": gtr}))["stages"]] == [True, False]
        assert payload(client.call("get_rig", {"track_id": gtr}))["edited"] is True

        # 5. Another rig, another sound; one Undo returns the first.
        client.command("apply_rig", {"track_id": gtr, "rig": "Tight High-Gain Rhythm"})
        assert stages(client, gtr) == ["gate", "amp", "reverb"]
        heavy = render(client, root, "high_gain")
        report["high_gain_vs_edge"] = max_diff(heavy, rig_on)
        assert report["high_gain_vs_edge"] > 0.05, report
        client.command("undo")
        assert payload(client.call("get_rig", {"track_id": gtr}))["rig_name"] == "Edge Blues"

        # 6. Your own rig.
        saved = client.call("dispatch_command", {"command_name": "save_rig", "arguments": {"track_id": gtr, "name": "E2E Rig"}})
        assert saved["success"], saved
        assert any(r.get("key") == "user:e2e_rig" and r.get("yours") for r in payload(client.call("list_rigs", {}))), "saved rig not listed"
        second = client.command("add_guitar_bass_track", {"name": "Gtr 2", "rig": "user:e2e_rig"})["created_id"]
        assert stages(client, second) == ["amp", "reverb"]
        assert payload(client.call("get_rig", {"track_id": second}))["stages"][1]["enabled"] is False

        # 7. Refusal with a reason.
        client.command("add_track", {"id": "keys", "type": "midi", "name": "Keys"})
        report["midi_refusal"] = refused(client, "apply_rig", {"track_id": "keys", "rig": "guitar_edge_blues"})
        assert "audio track" in report["midi_refusal"], report["midi_refusal"]

        report.update(status="passed", calls=len(client.calls))
        (root / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
        print("F70_RIGS_PASS", root / "report.json", "calls", len(client.calls))
    except Exception as error:
        report.update(status="failed", error=repr(error), calls=len(client.calls))
        (root / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
        print("F70_RIGS_FAIL", root / "report.json", repr(error), flush=True)
        raise
    finally:
        client.close()


if __name__ == "__main__":
    main()
