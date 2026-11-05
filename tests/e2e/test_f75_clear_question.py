"""F75: a fresh client recovers the stored question, the person's exact answer and the
protected melody from the saved song alone, and still refuses a protected-note edit.

Two native clients, no model, no hardware. The first asks, answers and rejects through
the public MCP tools and saves; the second receives only the song path.

Planted faults (Rule 27): `--plant remove-question` or `--plant remove-protection`
edits the saved song between the clients. Each plant MUST make this test fail (exit 1);
qualification runs both and records the red result next to the green one.
Artifacts stay under tests/temp/f75-* for inspection.
"""
import argparse
import json
import sys
import uuid
from pathlib import Path

from test_f56_continuity import Client, midi

QUESTION = "Which passage would you sing over today?"
WORDS = "the original, for singing over today"
CONCERN = "This chorus is too busy; preserve the melody and make room for the vocal."
PACK_ID = "codex.sparse-offbeat-support"


def build_song(client, path):
    client.command("new_project", {"unsaved": "discard"})
    for track in ("f75_keys", "f75_melody"):
        client.command("add_track", {"id": track, "name": track, "type": "midi"})
        client.command("create_midi_region", {"track_id": track, "region_id": track + "_region", "start_beat": 0, "length_beats": 16})
    for bar in range(4):
        for pitch in ([48, 55, 60, 64] if bar % 2 == 0 else [41, 48, 53, 57]):
            client.command("add_midi_note", {"region_id": "f75_keys_region", "pitch": pitch,
                "start_beat": bar * 4, "length_beats": 4, "velocity": 0.7})
        client.command("add_midi_note", {"region_id": "f75_melody_region", "pitch": 76 if bar % 2 == 0 else 77,
            "start_beat": bar * 4, "length_beats": 4, "velocity": 0.8})
    client.command("set_selection", {"track_ids": ["f75_keys", "f75_melody"],
        "region_ids": ["f75_keys_region", "f75_melody_region"]})
    client.command("save_project", {"path": str(path)})


def first_session(client, path):
    """Concern, two options, one question, the exact answer, and Reject as a separate action."""
    build_song(client, path)
    context = client.call("get_selected_musical_context")
    identity = {"project_id": context["project_id"], "source_revision": context["source_revision"]}
    client.call("write_musical_intention", dict(identity, action="create", wording=CONCERN,
        author="scripted F75 fixture", start_beat=0, end_beat=16, protected_ids=["f75_melody_region"]))
    forged = client.raw("write_musical_intention", dict(identity, action="ask", question="forged"))
    assert "candidate decisions require" in forged["error"]["message"], forged
    options = client.call("request_musical_options", {"operation": "apply_style_pack",
        "source_revision": context["source_revision"], "selection_revision": context["selection_revision"],
        "intention": CONCERN, "track_roles": {"f75_keys": "harmony", "f75_melody": "melody"},
        "hard_constraints": {"pack_id": PACK_ID}, "seed": 7})
    proposals = []
    for choice in ("A", "B"):
        proposed = client.call("submit_musical_option", {"result_id": options["result_id"],
            "candidate_id": choice, "author": "scripted F75 fixture"})
        proposals.append(proposed["proposal_id"])
        client.job(client.call("render_musical_proposal", {"proposal_id": proposals[-1]})["preview_job_id"])
    asked = client.call("record_musical_comparison", dict(identity, action="ask", question=QUESTION,
        use_case="singing over it today", asked_by="scripted F75 fixture", intention_id="",
        proposal_ids=proposals))
    assert any(line.startswith("Heard files: Original file #") for line in asked["scope"]), asked
    # Review 1 finding 3: asked without intention_id, the agent route still names what the concern protects.
    kept = [line for line in asked["scope"] if line.startswith("Stays exactly as it was:")]
    assert kept and "nothing named" not in kept[0], asked["scope"]
    client.call("record_musical_comparison", {"project_id": identity["project_id"], "action": "respond",
        "comparison_id": asked["comparison_id"], "choice": "original", "words": WORDS, "responder": "scripted F75 fixture"})
    for proposal in proposals:
        client.call("reject_musical_proposal", {"proposal_id": proposal, "reason": "Not applied in this fixture."})
    client.command("save_project", {"path": str(path)})
    return midi(client.state(), "f75_melody")


def plant(path, fault):
    """Delete exactly one stored fact from the saved song, as a broken save would."""
    document = json.loads(path.read_text(encoding="utf-8"))
    history = document["project_metadata"]["collaboration_history"]
    history = json.loads(history) if isinstance(history, str) else history
    if fault == "remove-question":
        for row in history["comparisons"]:
            row["question"] = "?"
    elif fault == "remove-protection":
        for row in history["intentions"]:
            row["protected_ids"] = []
    meta = document["project_metadata"]
    meta["collaboration_history"] = json.dumps(history) if isinstance(meta["collaboration_history"], str) else history
    path.write_text(json.dumps(document), encoding="utf-8")
    for marker in path.parent.glob(path.name + ".commit.json"):  # the commit marker would refuse the edit
        marker.unlink()


def fresh_session(client, path, melody):
    """Receives only the path: everything asserted here came from the saved song."""
    client.command("load_project", {"unsaved": "discard", "path": str(path)})
    focused = client.call("get_selected_musical_context")
    conversation = focused["conversation"]
    asked = conversation["recent_comparisons"][0]
    assert asked["question"] == QUESTION, asked
    assert asked["current_response"]["choice"] == "original" and asked["current_response"]["words"] == WORDS, asked
    assert "not an overall quality verdict" in asked["meaning"], asked
    assert "f75_melody_region" in conversation["intention"]["protected_ids"], conversation["intention"]
    assert all(d["status"] == "rejected" for d in conversation["recent_decisions"][:2]), conversation
    assert len(json.dumps(focused, separators=(",", ":")).encode()) <= 8192
    note = midi(client.state(), "f75_melody")[0]
    bad = client.raw("submit_musical_proposal", {"author": "fresh fixture client",
        "source_revision": focused["source_revision"], "selection_revision": focused["selection_revision"],
        "concern": CONCERN, "intention_id": conversation["intention"]["id"], "explanation": "Deliberate protected-note violation",
        "range_start_beat": 0, "range_end_beat": 16, "operations": [{"command_name": "update_midi_note", "arguments": {
            "note_id": note["id"], "pitch": 60, "start_beat": note["start_beat"], "length_beats": note["length_beats"],
            "velocity": note["velocity"]}}]})
    assert "error" in bad and "protected object" in bad["error"]["message"], bad
    assert midi(client.state(), "f75_melody") == melody
    return {"focused_context_bytes": len(json.dumps(focused).encode()), "fresh_client_calls": client.count}


def run(fault):
    root = Path("tests/temp").resolve() / ("f75-" + uuid.uuid4().hex)
    root.mkdir(parents=True)
    path = root / "first/song.tocco"
    client = Client(root)
    try:
        client.call("install_style_pack", {"path": str(Path("tests/fixtures/f56-independent-pack").resolve())})
        melody = first_session(client, path)
    finally:
        client.close()
    if fault:
        plant(path, fault)
    client = Client(path.parent)
    try:
        report = fresh_session(client, path, melody)
    finally:
        client.close()
    report.update({"root": str(root), "plant": fault or "none", "model": "none"})
    (root / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--plant", choices=["remove-question", "remove-protection"])
    try:
        run(parser.parse_args().plant)
    except AssertionError as failure:
        print("F75 E2E FAILED: " + str(failure)[:2000])
        sys.exit(1)
