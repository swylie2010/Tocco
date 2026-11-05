"""F70 stage 3: the second integrated checkpoint (C20-C36) through the real app over MCP.

A complete short arrangement (8 bars, 120 bpm, E) built only from shipped material and the
CC0 dry phrases, every part at its DEFAULT level:
  drummer (C24-C26), an instrument patch with a sound control turned (C20, C27-C29),
  a shipped loop with a channel strip (C21-C23, C33-C34), volume automation (C31),
  a guitar through a rig and a bass through a rig (C35-C36).
Checks: the default mix does not clip (F54's headroom kept), every part is heard (muting it
changes the mix), the song saved and reopened renders the same, and it writes the mix as a
listening clip. Isolated project root and app-data folder. Run only through run.ps1.
"""
import json
import shutil
import uuid
import wave
from pathlib import Path

from test_f56_continuity import Client

RATE = 44100
BEATS = 16
LOOP = Path("assets/loops/Starter_Honky_Keys_05_120BPM_Em.wav")
EVIDENCE = Path("docs/superpowers/specs/evidence/2026-10-21-f70-listening")


def payload(result):
    text = result["content"][0]["text"]
    try:
        value, _ = json.JSONDecoder().raw_decode(text)
    except json.JSONDecodeError as error:
        raise AssertionError("not JSON: " + text[:300]) from error
    return value


def render(client, root, name):
    """Exports the 8 bars as 24-bit stereo; returns (path, left+right floats interleaved)."""
    path = root / (name + ".wav")
    queued = client.command("render_to_file", {"file_path": str(path), "start_beat": 0, "end_beat": BEATS,
                                               "sample_rate": RATE, "bit_depth": 24})
    client.job(queued["created_id"])
    with wave.open(str(path), "rb") as source:
        raw = source.readframes(source.getnframes())
    return path, [int.from_bytes(raw[i:i + 3], "little", signed=True) / 8388608.0 for i in range(0, len(raw), 3)]


def max_diff(a, b):
    return max(abs(x - y) for x, y in zip(a, b))


def build_song(client, root):
    """Every part added through the same tools a person's clicks run."""
    client.command("new_project", {"unsaved": "discard"})
    client.command("add_track", {"id": "drums", "name": "Drummer", "type": "drummer"})
    client.command("generate_drummer_pattern", {"track_id": "drums", "start_beat": 0, "length_beats": BEATS})
    client.command("add_track", {"id": "pad", "name": "Pad", "type": "midi"})
    client.command("set_track_instrument", {"track_id": "pad", "preset": "soft_pad"})
    client.command("create_midi_region", {"track_id": "pad", "region_id": "pad_r", "start_beat": 0, "length_beats": BEATS})
    chords = [[52, 56, 59, 64], [57, 61, 64, 69], [50, 54, 57, 62], [52, 56, 59, 64]]   # E, A, D, E
    notes = [{"pitch": p, "start_beat": bar * 4, "length_beats": 4, "velocity": 0.6} for bar, ch in enumerate(chords) for p in ch]
    client.command("add_notes", {"region_id": "pad_r", "notes": notes})
    client.command("set_patch_control", {"track_id": "pad", "control_id": "space", "value": 0.7})
    for beat, value, id_ in [(0, -18, "pad_a"), (8, -6, "pad_b")]:           # the pad swells in
        client.command("add_automation_point", {"track_id": "pad", "parameter_id": "volume", "beat": beat, "value": value, "id": id_})
    client.command("add_track", {"id": "keys", "name": "Keys loop", "type": "audio"})
    shutil.copyfile(LOOP, root / LOOP.name)
    client.command("import_audio_file", {"track_id": "keys", "region_id": "keys_r", "file_path": str(root / LOOP.name),
                                         "start_beat": 0, "loop_original_bpm": 120, "loop_bpm_policy": "ignore"})
    client.command("apply_channel_strip_preset", {"track_id": "keys", "preset_name": "acoustic_guitar"})
    for name, rig, phrase in [("Guitar", "guitar_edge_boosted_rhythm", "guitar_riff_picked.wav"),
                              ("Bass", "bass_warm_round", "bass_groove_low_sustain.wav")]:
        track = client.command("add_guitar_bass_track", {"name": name, "rig": rig})["created_id"]
        shutil.copyfile(Path("tests/fixtures/f70_dry") / phrase, root / phrase)
        client.command("import_audio_file", {"track_id": track, "region_id": name.lower() + "_r", "file_path": str(root / phrase),
                                             "start_beat": 0, "loop_original_bpm": 120, "loop_bpm_policy": "ignore"})
    return [t["id"] for t in client.state()["tracks"]]


def main():
    root = Path("tests/temp").resolve() / ("f70-integrated-" + uuid.uuid4().hex)
    root.mkdir(parents=True)
    client = Client(root)
    report = {"root": str(root)}
    try:
        tracks = build_song(client, root)
        report["tracks"] = tracks
        assert len(tracks) == 5, tracks
        mix_path, mix = render(client, root, "mix")
        peak = max(abs(x) for x in mix)
        report["mix_peak_dbfs"] = round(20 * __import__("math").log10(max(peak, 1e-9)), 2)
        assert all(x == x for x in mix), "NaN in the mix"
        assert peak < 0.98, report                      # defaults together do not clip
        assert peak > 0.05, report                      # and are not silent
        report["mute_changes"] = {}
        for track in tracks:                            # every part is heard
            client.command("toggle_mute", {"track_id": track})
            _, without = render(client, root, "without_" + track)
            client.command("toggle_mute", {"track_id": track})
            report["mute_changes"][track] = round(max_diff(mix, without), 4)
            assert report["mute_changes"][track] > 0.01, report
        song = root / "F70 checkpoint.tocco"
        client.command("save_project", {"path": str(song)})
        client.command("new_project", {"unsaved": "discard"})
        client.command("load_project", {"unsaved": "discard", "path": str(song)})
        _, reopened = render(client, root, "reopened")
        report["reopened_diff"] = max_diff(mix, reopened)
        assert report["reopened_diff"] < 1e-3, report
        EVIDENCE.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(mix_path, EVIDENCE / "f70_integrated_arrangement.wav")
        report.update(status="passed", calls=len(client.calls))
        (root / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
        print("F70_INTEGRATED_PASS", json.dumps(report))
    except Exception as error:
        report.update(status="failed", error=repr(error), calls=len(client.calls))
        (root / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
        print("F70_INTEGRATED_FAIL", root / "report.json", repr(error), flush=True)
        raise
    finally:
        client.close()


if __name__ == "__main__":
    main()
