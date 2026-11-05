"""F59 relationship matrix through native agent doors, for audio AND MIDI.
Fixture: one 4-beat region starts at 4. Every edit is checked, then undone.
Audio uses a generated two-second impulse WAV; no device, model or user media.
"""
import json
import uuid
import wave
from pathlib import Path
from test_f56_continuity import Client


def regions(client, track):
    return next(t for t in client.state()["tracks"] if t["id"] == track)["regions"]


def exercise(client, track, identity, audio):
    before = regions(client, track)[0]
    client.command("move_region", {"region_id": identity, "track_id": track, "start_beat": 8})
    assert regions(client, track)[0]["start_beat"] == 8
    client.command("undo")
    assert regions(client, track)[0]["start_beat"] == 4
    client.command("duplicate_region", {"region_id": identity, "new_region_id": identity + "_copy", "start_beat": 12})
    copied = next(r for r in regions(client, track) if r["id"] == identity + "_copy")
    assert copied["start_beat"] == 12 and copied["length_beats"] == 4
    if audio:
        assert copied["file_reference"] == before["file_reference"]
    else:
        assert copied["midi_notes"][0]["id"] != before["midi_notes"][0]["id"]
        assert copied["midi_notes"][0]["start_beat"] == .25
    client.command("undo")
    assert len(regions(client, track)) == 1
    client.command("trim_region", {"region_id": identity, "start_beat": 5, "end_beat": 7})
    trimmed = regions(client, track)[0]
    assert trimmed["start_beat"] == 5 and trimmed["length_beats"] == 2
    if audio:
        assert trimmed["clip_start_beat"] == before["clip_start_beat"] + 1
    else:
        assert trimmed["midi_notes"][0]["start_beat"] == -.75
    client.command("undo")
    client.command("split_region", {"region_id": identity, "at_beat": 6, "new_region_id": identity + "_right"})
    pieces = sorted(regions(client, track), key=lambda r: r["start_beat"])
    assert [(r["start_beat"], r["length_beats"]) for r in pieces] == [(4, 2), (6, 2)]
    client.command("join_regions", {"track_id": track, "region_id_1": identity, "region_id_2": identity + "_right"})
    joined = regions(client, track)[0]
    assert joined["start_beat"] == 4 and joined["length_beats"] == 4
    if audio:
        assert joined["file_reference"] == before["file_reference"]
        assert joined["clip_start_beat"] == before["clip_start_beat"]
    else:
        assert joined["midi_notes"][0]["start_beat"] == .25
    client.command("undo"); client.command("undo")
    client.command("stretch_region", {"region_id": identity, "start_beat": 4, "end_beat": 12})
    stretched = regions(client, track)[0]
    assert stretched["length_beats"] == 8
    if not audio:
        assert stretched["midi_notes"][0]["start_beat"] == .5
        assert stretched["midi_notes"][0]["length_beats"] == 1
    client.command("undo")
    client.command("set_region_loop", {"region_id": identity, "loop_enabled": True, "loop_length_beats": 2})
    assert regions(client, track)[0]["loop_enabled"]
    client.command("undo")
    client.command("set_track_edit_lock", {"track_id": track, "locked": True})
    refusal = client.call("dispatch_command", {"command_name": "delete_region", "arguments": {"region_id": identity}})
    assert not refusal["success"] and "locked" in json.dumps(refusal).lower(), refusal
    assert len(regions(client, track)) == 1
    client.command("set_track_edit_lock", {"track_id": track, "locked": False})
    client.command("delete_region", {"region_id": identity})
    assert not regions(client, track)
    client.command("undo")
    assert len(regions(client, track)) == 1


def run():
    root = Path("tests/temp").resolve() / ("f60-matrix-" + uuid.uuid4().hex)
    root.mkdir(parents=True)
    with wave.open(str(root / "impulse.wav"), "wb") as writer:
        writer.setparams((1, 2, 48000, 0, "NONE", "not compressed"))
        writer.writeframes(b"\xff\x3f" + b"\0\0" * 95999)
    client = Client(root)
    try:
        client.command("new_project", {"unsaved": "discard"})
        for track, kind in (("audio", "audio"), ("keys", "midi")):
            client.command("add_track", {"id": track, "name": track, "type": kind})
        client.command("import_audio_file", {"track_id": "audio", "file_path": str(root / "impulse.wav"),
            "start_beat": 4, "region_id": "audio_region", "loop_bpm_policy": "ignore"})
        client.command("create_midi_region", {"track_id": "keys", "region_id": "midi_region", "start_beat": 4, "length_beats": 4})
        client.command("add_midi_note", {"region_id": "midi_region", "pitch": 60, "start_beat": .25, "length_beats": .5, "velocity": .6})
        exercise(client, "audio", "audio_region", True)
        exercise(client, "keys", "midi_region", False)
        (root / "evidence.json").write_text(json.dumps({"calls": client.calls, "state": client.state()}, indent=2), encoding="utf-8")
        print("F59 audio/MIDI relationship matrix passed:", root)
    finally:
        client.close()


if __name__ == "__main__":
    run()
