"""F66 public agent route proof. Isolated profile, no personal audio/device.
Two-bar 220 Hz diagnostic source: 100->120 BPM is eight beats/four seconds;
song +12 semitones must produce 440 Hz. Owned loop creation survives source loss.
Run only through run.ps1; retained files are the decoded evidence.
"""
import argparse
from array import array
import json
import math
from pathlib import Path
import struct
import uuid
import wave

from test_f52_sound_shelf import ShelfSession
from test_mcp_e2e import get_shadow_state
from harness import send_json_rpc


def source_file(folder):
    folder.mkdir()
    path = folder / "diagnostic.wav"
    pcm = array("h", (round(6000 * math.sin(2 * math.pi * 220 * i / 44100)) for i in range(211680)))
    with wave.open(str(path), "wb") as output:
        output.setparams((1, 2, 44100, 0, "NONE", "not compressed"))
        output.writeframes(pcm.tobytes())
    (folder / "loops_index.json").write_text(json.dumps({"loops": [
        {"filename": path.name, "bpm": 100, "key": "A", "duration_beats": 8}]}))
    return path


def decoded(path):
    with wave.open(str(path), "rb") as file:
        assert file.getsampwidth() == 2
        rate, frames = file.getframerate(), file.getnframes()
        samples = array("h", file.readframes(frames))[::file.getnchannels()]
    start, end = rate // 2, rate + rate // 2
    hz = sum(samples[i - 1] <= 0 < samples[i] for i in range(start + 1, end))
    return {"rate": rate, "frames": frames, "seconds": frames / rate, "frequency_hz": hz}


def multipart_midi(session, root):
    """One selected voice must refuse several parts; ordinary import names each."""
    folder = root / "Multipart diagnostic"
    folder.mkdir()
    source = folder / "three-parts.mid"
    payload = b"MThd" + struct.pack(">IHHH", 6, 1, 3, 96)
    for pitch in (57, 60, 64):
        track = bytes([0, 0x90, pitch, 96, 0x81, 0x40, 0x80, pitch, 0, 0, 0xff, 0x2f, 0])
        payload += b"MTrk" + struct.pack(">I", len(track)) + track
    source.write_bytes(payload)
    (folder / "loops_index.json").write_text(json.dumps({"loops": [
        {"filename": source.name, "name": "Multipart diagnostic", "bpm": 120}]}))
    c, j = session.command, session.job
    c("add_track", id="voice", name="Original voice", type="midi")
    c("set_selection", track_id="voice")
    j(c("library_folder", action="register", path=str(folder)))
    catalog = session.tool("list_loops", query="Multipart diagnostic", limit=100)
    assert len(catalog["loops"]) == 1, catalog
    refused = j(c("audition_loop", asset_id=catalog["loops"][0]["asset_id"], play=False), expected="failed")
    assert "one MIDI part" in refused["error"], refused
    before = get_shadow_state(session.process, 6604)
    assert len(before["tracks"]) == 2 and not before["tracks"][1]["regions"], before["tracks"]
    c("import_midi_file", track_id="voice", file_path=str(source), start_beat=0,
      region_id="midi-phrase", tempo_policy="keep")
    after = get_shadow_state(session.process, 6605)
    names = [track["name"] for track in after["tracks"]]
    assert names == ["F66 proof", "Original voice", "Original voice 2", "Original voice 3"], names
    return {"preview_refusal": refused["error"], "imported_track_names": names}


def path_policies(session):
    """Published paths must declare policy and refuse traversal before dispatch."""
    response = send_json_rpc(session.process, {"jsonrpc": "2.0", "id": 6606,
                             "method": "tools/list"}, timeout=60)
    schemas = {tool["name"]: tool["inputSchema"] for tool in response["result"]["tools"]}
    routes = [("library_folder", "path", {"action": "register"}),
              ("create_loop", "destination", {"region_id": "phrase", "author": "F66 test"}),
              ("library_pack", "target", {"action": "inspect"})]
    refusals = []
    for command, argument, base in routes:
        assert schemas[command]["properties"][argument]["x_tocco_path_policy"] == "opaque_path"
        for value in ("../F66-policy-refusal", "//F66-policy-refusal/share"):
            refused = session.tool("dispatch_command", command_name=command,
                                   arguments=dict(base, **{argument: value}))
            assert refused.get("success") is False, refused
            assert f"Refused: '{argument}'" in str(refused), refused
            refusals.append({"command": command, "argument": argument, "value": value})
    return refusals


def exercise(exe, root):
    source = source_file(root / "source")
    nested = source.parent / "nested"
    nested.mkdir()
    source.rename(nested / source.name)
    source = nested / source.name
    index = root / "source/loops_index.json"
    data = json.loads(index.read_text())
    data["loops"][0]["filename"] = "nested/diagnostic.wav"
    index.write_text(json.dumps(data))
    session = ShelfSession(exe, root)
    try:
        c, j = session.command, session.job
        missing = j(c("library_folder", action="register", path=str(root / "missing")), expected="failed")
        assert "does not exist" in missing["error"], missing
        relative = session.tool("dispatch_command", command_name="library_folder",
                                arguments={"action": "register", "path": "relative-folder"})
        assert relative.get("success") is False and "absolute folder" in str(relative), relative
        registered = j(c("library_folder", action="register", path=str(index.parent)))
        assert json.loads(registered["result_ref"])["status"] == "registered", registered
        catalog = session.tool("list_loops", query="diagnostic", limit=100)
        matches = [row for row in catalog["loops"] if row["absolute_path"] == str(source)]
        assert len(matches) == 1, catalog
        c("add_track", id="audio", name="F66 proof", type="audio")
        c("save_project", path=str(root / "song.tocco"))
        c("set_tempo", bpm=120)
        c("set_project_key", key="A minor")
        c("set_project_transpose", semitones=12)
        c("import_audio_file", track_id="audio", file_path=str(source), start_beat=0, region_id="phrase")
        shadow = get_shadow_state(session.process, 6601)
        region = next(t for t in shadow["tracks"] if t["id"] == "audio")["regions"][0]
        assert abs(region["length_beats"] - 8) < 1e-8, region
        output = root / "inserted.wav"
        j(c("render_to_file", file_path=str(output), start_beat=0, end_beat=8))
        reading = decoded(output)
        assert abs(reading["seconds"] - 4) < 1 / reading["rate"], reading
        assert abs(reading["frequency_hz"] - 440) <= 2, reading
        destination = root / "My created loop"
        job = j(c("create_loop", region_id="phrase", destination=str(destination), author="F66 test"))
        assert json.loads(job["result_ref"])["status"] == "created", job
        assert (destination / "loop.wav").is_file()
        created_reading = decoded(destination / "loop.wav")
        assert abs(created_reading["seconds"] - 4) < 1 / created_reading["rate"], created_reading
        assert abs(created_reading["frequency_hz"] - 440) <= 2, created_reading
        metadata = json.loads((destination / "loops_index.json").read_text())["loops"][0]
        assert metadata["author"] == "F66 test" and metadata["fixed_pitch"] is True
        preview = j(c("audition_loop", asset_id=matches[0]["asset_id"], play=False))
        preparation = json.loads(preview["result_ref"])
        assert preparation["semitones"] == 12, preparation
        removed = j(c("library_folder", action="unregister", path=str(index.parent)))
        assert json.loads(removed["result_ref"])["status"] == "unregistered", removed
        assert source.is_file() and index.is_file()
        assert not session.tool("list_loops", query="diagnostic", limit=100)["loops"]
        source.rename(source.with_suffix(".disconnected"))
        catalog = session.tool("list_loops", query="My created loop", limit=100)
        matches = [row for row in catalog["loops"] if row["name"] == "My created loop"]
        assert matches, catalog
        preview = j(c("audition_loop", asset_id=matches[0]["asset_id"], play=False))
        assert json.loads(preview["result_ref"])["semitones"] == 0, preview
        duplicate = j(c("create_loop", region_id="phrase", destination=str(destination), author="F66 test"), expected="failed")
        assert "new loop folder" in duplicate["error"], duplicate
        reading["created_loop"] = created_reading
        reading["path_policy_refusals"] = path_policies(session)
        reading["multipart_midi"] = multipart_midi(session, root)
        (root / "readings.json").write_text(json.dumps(reading, indent=2))
        print("F66 PASS: public folder register/unregister, nested import/render/create/query/preview routes; four seconds/440 Hz, source loss/overwrite refusal, and multipart MIDI admission/names", flush=True)
    finally:
        session.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, required=True)
    args = parser.parse_args()
    root = Path("tests/temp") / ("f66-" + uuid.uuid4().hex)
    root.mkdir(parents=True)
    exercise(args.exe.resolve(), root.resolve())
