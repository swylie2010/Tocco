"""F59 carryover: actual agent lock/stretch and section timeline-event routes.
Hand oracle: reorder C [8,12) before B [4,8) moves C events by -4 and B by +4.
Uses an isolated saved fixture to introduce an analysis marker (no marker tool).
"""
import json
import uuid
from pathlib import Path
from test_f56_continuity import Client


def run():
    root = Path("tests/temp").resolve() / ("f60-arrange-" + uuid.uuid4().hex)
    root.mkdir(parents=True)
    client = Client(root)
    try:
        client.command("new_project", {"unsaved": "discard"})
        client.command("add_track", {"id": "keys", "name": "Keys", "type": "midi"})
        client.command("create_midi_region", {"track_id": "keys", "region_id": "r", "start_beat": 8, "length_beats": 4})
        client.command("add_midi_note", {"region_id": "r", "pitch": 64, "start_beat": 1, "length_beats": 1, "velocity": .6})
        client.command("set_track_edit_lock", {"track_id": "keys", "locked": True})
        refused = client.call("dispatch_command", {"command_name": "stretch_region", "arguments": {
            "region_id": "r", "start_beat": 8, "end_beat": 16}})
        assert not refused["success"] and "locked" in json.dumps(refused).lower(), refused
        client.command("set_track_edit_lock", {"track_id": "keys", "locked": False})
        client.command("stretch_region", {"region_id": "r", "start_beat": 8, "end_beat": 16})
        stretched = client.state()["tracks"][0]["regions"][0]
        assert stretched["length_beats"] == 8, stretched
        assert stretched["midi_notes"][0]["start_beat"] == 2, stretched
        assert stretched["midi_notes"][0]["length_beats"] == 2, stretched
        client.command("undo")
        sections = {}
        for name, start in (("A", 0), ("B", 4), ("C", 8)):
            sections[name] = client.command("add_section", {"name": name, "start_beat": start, "length_beats": 4})["created_id"]
        client.command("add_tempo_event", {"start_beat": 9, "bpm": 90})
        client.command("add_time_signature_event", {"start_beat": 8, "numerator": 3, "denominator": 4})
        fixture = root / "fixture.tocco"
        client.command("save_project", {"path": str(fixture)})
        saved = json.loads(fixture.read_text(encoding="utf-8-sig"))
        analysis = saved["project_metadata"].setdefault("song_analysis", {})
        analysis["has_analysis"] = True
        analysis["section_markers"] = [{"id": "mark-c", "name": "C cue", "beat": 10, "time_sec": 5}]
        fixture.write_text(json.dumps(saved), encoding="utf-8")
        client.command("load_project", {"unsaved": "discard", "path": str(fixture)})
        client.command("reorder_section", {"section_id": sections["C"], "before_section_id": sections["B"]})
        moved = root / "moved.tocco"
        client.command("save_project", {"path": str(moved)})
        actual = json.loads(moved.read_text(encoding="utf-8-sig"))
        metadata = actual["project_metadata"]
        assert any(e["start_beat"] == 5 and e["bpm"] == 90 for e in metadata["tempo_events"]), metadata
        assert any(e["start_beat"] == 4 and e["numerator"] == 3 for e in metadata["time_signature_events"]), metadata
        assert metadata["song_analysis"]["section_markers"][0]["beat"] == 6, metadata
        assert actual["tracks"][0]["regions"][0]["start_beat"] == 4
        (root / "evidence.json").write_text(json.dumps({"calls": client.calls, "result": actual}, indent=2), encoding="utf-8")
        print("F59 agent carryover passed:", root)
    finally:
        client.close()


if __name__ == "__main__":
    run()
