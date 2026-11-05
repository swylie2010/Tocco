"""F76: an agent discovers "Turn the tune" from the catalogue alone, runs it, and keeps one turn.

Native client, no model, no hardware. The melody and the expected result are written
here by hand: C4 D4 E4 F4 G4 (60 62 64 65 67) turned upside down around its first note
is 60 58 56 55 53. Nothing in this file names the operation's inputs except what the
catalogue returned, so a registration that never reached MCP fails here by name.
Artifacts stay under tests/temp/f76-* for inspection.
"""
import json
import sys
import uuid
from pathlib import Path

from test_f56_continuity import Client, midi

MELODY = [60, 62, 64, 65, 67]
UPSIDE_DOWN = [60, 58, 56, 55, 53]


def build_song(client, path):
    client.command("new_project", {"unsaved": "discard"})
    client.command("add_track", {"id": "f76_tune", "name": "Tune", "type": "midi"})
    client.command("create_midi_region", {"track_id": "f76_tune", "region_id": "f76_tune_region", "start_beat": 0, "length_beats": 12})
    for i, pitch in enumerate(MELODY):
        client.command("add_midi_note", {"region_id": "f76_tune_region", "pitch": pitch,
            "start_beat": i * 2, "length_beats": 1.8, "velocity": 0.7})
    client.command("set_selection", {"track_ids": ["f76_tune"], "region_ids": ["f76_tune_region"]})
    client.command("save_project", {"path": str(path)})


def discover(client):
    """The agent's only knowledge of the operation is what Tocco publishes."""
    catalogue = client.call("list_musical_operations")
    entry = next((op for op in catalogue["operations"] if op["name"] == "propose_melody_turns"), None)
    assert entry is not None, "propose_melody_turns is not in the published catalogue"
    assert any(field["name"] == "axis" for field in entry["hard_constraints"]), entry
    return catalogue["catalogue_version"]


def run():
    root = Path("tests/temp").resolve() / ("f76-" + uuid.uuid4().hex)
    root.mkdir(parents=True)
    path = root / "song.tocco"
    client = Client(root)
    try:
        build_song(client, path)
        version = discover(client)
        context = client.call("get_selected_musical_context")
        options = client.call("request_musical_options", {"operation": "propose_melody_turns",
            "source_revision": context["source_revision"], "selection_revision": context["selection_revision"],
            "intention": "an answer phrase for this tune", "hard_constraints": {"axis": "first_note"}})
        labels = {c["candidate_id"]: c["label"] for c in options["candidates"]}
        assert len(labels) == 3, labels
        upside = next(cid for cid, label in labels.items() if label.startswith("Upside down"))
        assert all(c["checks"]["rhythm_kept"] for c in options["candidates"]), options["candidates"]
        proposed = client.call("submit_musical_option", {"result_id": options["result_id"],
            "candidate_id": upside, "author": "scripted F76 fixture"})
        before = [n["pitch"] for n in midi(client.state(), "f76_tune")]
        assert before == MELODY, before          # submitting changes nothing
        # The agent route, like the window, keeps nothing that was not first heard against the original.
        client.job(client.call("render_musical_proposal", {"proposal_id": proposed["proposal_id"]})["preview_job_id"])
        client.keep(proposed["proposal_id"])
        after = [n["pitch"] for n in sorted(midi(client.state(), "f76_tune"), key=lambda n: n["start_beat"])]
        assert after == UPSIDE_DOWN, after
        report = {"catalogue_version": version, "options": labels, "kept": upside, "pitches_after": after,
                  "root": str(root), "model": "none"}
    finally:
        client.close()
    (root / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    try:
        run()
    except (AssertionError, KeyError, StopIteration) as failure:
        print("F76 E2E FAILED: " + repr(failure)[:2000])
        sys.exit(1)
