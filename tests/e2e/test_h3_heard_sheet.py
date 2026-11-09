"""Hearing H3 -- an AI writes on the What I Heard sheet through a real Tocco, and reads it back.

WHY: the sheet is the touchpoint between an AI's reading of a song and the person's correction. The unit
cases [h3] prove the rules on the command and press the window's buttons; this proves the AI's own door the
way an AI reaches it: a real, windowed Tocco in a throwaway data folder, over MCP.

What it walks: add two points at moments of a generated recording; a moment past the recording's end is
refused with nothing added; read_heard_sheet shows both as the AI's; change_heard_point changes one of its
own; the sound check counts the sheet; undo takes the change back.

Run through run.ps1:  python tests/e2e/test_h3_heard_sheet.py [--exe build/Release/Tocco.exe]
"""
import argparse
from pathlib import Path
import shutil
import sys
import time

from harness import terminate_and_wait
from test_h2_install_question import FAILURES, Bridge, check, start_tocco, write_tone

REPO = Path(__file__).resolve().parents[2]


def set_up(bridge, root):
    """A song with one 2-second generated recording, vox_take (no real audio, plan rule 5)."""
    write_tone(root / "tone.wav")
    for name, arguments in (("new_project", {"unsaved": "discard"}),
                            ("add_track", {"id": "vox", "type": "audio", "name": "Vocal"}),
                            ("save_project", {"path": str(root / "H3 sheet.tocco")}),
                            ("import_audio_file", {"track_id": "vox", "file_path": str(root / "tone.wav"),
                                                   "start_beat": 0, "region_id": "vox_take"})):
        reply = bridge.command(name, arguments)
        check('"success": true' in reply, f"set-up: {name}: {reply[:120]}")


def walk(bridge):
    """The AI's path on the sheet, every step read back."""
    late = bridge.command("add_heard_points", {"points": [{"region_id": "vox_take", "at_seconds": 0.5, "kind": "mood", "text": "Calm."},
                                                          {"region_id": "vox_take", "at_seconds": 9.0, "kind": "turn", "text": "Too late."}]})
    check("past its end" in late and "Nothing was added" in late, f"a moment past the recording is refused, nothing added: {late[:200]}")
    added = bridge.command("add_heard_points", {"points": [{"region_id": "vox_take", "at_seconds": 0.5, "kind": "mood", "text": "Calm."},
                                                           {"region_id": "vox_take", "at_seconds": 1.5, "kind": "turn", "text": "It lifts."}]})
    check("added heard_1, heard_2" in added, f"two points go in, named: {added[:200]}")
    sheet = bridge.command("read_heard_sheet", {})
    check("heard_2 at 0:01.5 in \\\"Vocal\\\" (region vox_take), turn, written by an AI, not yet changed by the person" in sheet,
          f"the sheet reads back who wrote what, and when: {sheet[:300]}")
    changed = bridge.command("change_heard_point", {"point_id": "heard_2", "text": "It lifts, then settles."})
    check("1 changed" in changed, f"an AI can change its own point: {changed[:160]}")
    heard = bridge.command("what_can_you_hear", {})
    check("The sheet holds 2 point(s)." in heard, "the sound check counts the sheet")
    bridge.tool("undo", {})
    sheet = bridge.command("read_heard_sheet", {})
    check("It lifts.\\\"" in sheet and "settles" not in sheet, "undo takes the change back")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", default="build/Release/Tocco.exe")
    exe = Path(parser.parse_args().exe).resolve(strict=True)
    root = REPO / "tests" / "temp" / f"h3_heard_sheet_{int(time.time())}"
    root.mkdir(parents=True, exist_ok=False)
    print("H3: the What I Heard sheet, through a real windowed Tocco", flush=True)
    app = bridge = None
    try:
        app, ipc = start_tocco(exe, root)
        bridge = Bridge(ipc, root)
        set_up(bridge, root)
        walk(bridge)
    finally:
        if bridge is not None:
            terminate_and_wait(bridge.proc, name="H3 bridge")
        if app is not None:
            terminate_and_wait(app, name="H3 Tocco")
        if not FAILURES:
            shutil.rmtree(root, ignore_errors=True)   # kept on failure: its stderr.txt is the evidence
    print("ALL PASSED" if not FAILURES else f"{len(FAILURES)} FAILED", flush=True)
    return 1 if FAILURES else 0


if __name__ == "__main__":
    sys.exit(main())
