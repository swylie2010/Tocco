"""Hearing H5c -- an AI proposes a musical idea from the person's correction, through a real Tocco.

WHY: the plan's H5c: "From a What I Heard correction, an AI proposes an entry; Sowily accepts or rejects it." The
unit cases [h5c] prove the rules and work the window where the person accepts or rejects; this proves the AI's
door the way an AI reaches it: a real, windowed Tocco in a throwaway data folder, over MCP.

The person's change is made only in Tocco's window, which a script cannot press. So the test writes what that
change leaves in a saved song (the person's words, with the AI's original kept beside them, exactly as Tocco saves
them) and opens the song. The recording is a generated tone (plan rule 5).

What it walks: an AI writes two points and saves; one is changed as the person would; the song is opened again;
read_heard_sheet shows the correction and points at the tool; proposing from the AI's unchanged point is refused;
proposing from the correction goes in, unchecked and waiting, with Tocco's own line saying where it came from;
a second proposal from the same correction is refused.

Run through run.ps1:  python tests/e2e/test_h5c_idea_from_correction.py [--exe build/Release/Tocco.exe]
"""
import argparse
import json
from pathlib import Path
import shutil
import sys
import time

from harness import parse_or_fail, terminate_and_wait
from test_h2_install_question import FAILURES, Bridge, check, start_tocco, write_tone

REPO = Path(__file__).resolve().parents[2]
PERSON = "Not sad. Defiant: the line drops low and hard."
IDEA = {"name": "The low defiant drop", "what": "The melody drops low and lands hard instead of sinking softly.",
        "notes": "A fall of a fourth or more onto a strong beat, sung louder.", "meant": "Defiance."}


def find_sheet(node):
    """The saved heard_sheet list, wherever it sits in the song file."""
    if isinstance(node, dict):
        if isinstance(node.get("heard_sheet"), list):
            return node["heard_sheet"]
        children = node.values()
    elif isinstance(node, list):
        children = node
    else:
        return None
    for child in children:
        found = find_sheet(child)
        if found is not None:
            return found
    return None


def set_up(bridge, root):
    """A song whose sheet holds one AI point and one the person changed, opened in Tocco."""
    write_tone(root / "tone.wav")
    song = root / "H5c Song.tocco"
    for name, arguments in (("new_project", {"unsaved": "discard"}),
                            ("add_track", {"id": "vox", "type": "audio", "name": "Vocal"}),
                            ("save_project", {"path": str(song)}),
                            ("import_audio_file", {"track_id": "vox", "file_path": str(root / "tone.wav"),
                                                   "start_beat": 0, "region_id": "vox_take"}),
                            ("add_heard_points", {"points": [
                                {"region_id": "vox_take", "at_seconds": 0.5, "kind": "mood", "text": "Calm."},
                                {"region_id": "vox_take", "at_seconds": 1.2, "kind": "mood", "text": "Sad here."}]}),
                            ("save_project", {"path": str(song)})):
        reply = bridge.command(name, arguments)
        check('"success": true' in reply, f"set-up: {name}: {reply[:120]}")
    saved = parse_or_fail(song.read_text(encoding="utf-8"), "saved song")
    sheet = find_sheet(saved) or []
    check(len(sheet) == 2, f"the saved song holds both points: {len(sheet)}")
    for point in sheet:
        if point.get("id") == "heard_2":   # what the person's change in the window leaves in the file
            point["ai_wrote"], point["text"] = point["text"], PERSON
    song.write_text(json.dumps(saved), encoding="utf-8")
    reply = bridge.command("load_project", {"unsaved": "discard", "path": str(song)})
    check('"success": true' in reply, f"the song opens again: {reply[:160]}")


def walk(bridge, profile):
    sheet = bridge.command("read_heard_sheet", {})
    check("changed by the person" in sheet and "propose_idea_from_correction" in sheet,
          f"the sheet shows the correction and points at the tool: {sheet[:400]}")
    refused = bridge.tool("propose_idea_from_correction", dict(IDEA, point_id="heard_1"))
    check("not a correction" in refused, f"the AI's own point is not a correction: {refused[:240]}")
    proposed = bridge.tool("propose_idea_from_correction", dict(IDEA, point_id="heard_2"))
    check("Proposed mine_1" in proposed, f"the correction becomes a proposal: {proposed[:240]}")
    whole = bridge.tool("read_musical_idea", {"id": "mine_1"})
    check("waiting for their word" in whole and "the person changed it to" in whole and "Sad here." in whole,
          f"it waits, and Tocco says which correction it came from: {whole[:500]}")
    again = bridge.tool("propose_idea_from_correction", dict(IDEA, point_id="heard_2", name="Same thing again"))
    check("already proposed from this correction" in again, f"one idea per correction: {again[:240]}")
    stored = profile / "musical-ideas.json"
    ideas = parse_or_fail(stored.read_text(encoding="utf-8"), "musical-ideas.json").get("ideas", []) if stored.is_file() else []
    check([(i.get("id"), i.get("status")) for i in ideas] == [("mine_1", "unchecked")],
          f"only the proposal is stored, unchecked, in this Tocco's own data folder: {ideas}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", default="build/Release/Tocco.exe")
    exe = Path(parser.parse_args().exe).resolve(strict=True)
    root = REPO / "tests" / "temp" / f"h5c_idea_from_correction_{int(time.time())}"
    root.mkdir(parents=True, exist_ok=False)
    print("H5c: an idea proposed from the person's correction, through a real windowed Tocco", flush=True)
    app = bridge = None
    try:
        app, ipc = start_tocco(exe, root)
        bridge = Bridge(ipc, root)
        set_up(bridge, root)
        walk(bridge, root / "profile")
    finally:
        if bridge is not None:
            terminate_and_wait(bridge.proc, name="H5c bridge")
        if app is not None:
            terminate_and_wait(app, name="H5c Tocco")
        if not FAILURES:
            shutil.rmtree(root, ignore_errors=True)   # kept on failure: its stderr.txt is the evidence
    print("ALL PASSED" if not FAILURES else f"{len(FAILURES)} FAILED", flush=True)
    return 1 if FAILURES else 0


if __name__ == "__main__":
    sys.exit(main())
