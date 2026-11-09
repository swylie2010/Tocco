"""Hearing H5a -- an AI draws on the catalogue of musical ideas through a real Tocco.

WHY: Sowily, 2026-11-08: "we don't need to change your weights, we just need to draw from them, actively ... with
this external tool that any AI could use". The unit cases [h5a] prove the catalogue's rules and work its window;
this proves the AI's door the way an AI reaches it: a real, windowed Tocco in a throwaway data folder, over MCP.

What it walks: a lookup by meaning ("a lift into a joyful chorus") finds the flat-seven lift; an idea reads in full
with its source status; an AI's addition gets a new id and stays unchecked; the addition is written into the
throwaway data folder, and nowhere else.

Run through run.ps1:  python tests/e2e/test_h5a_musical_ideas.py [--exe build/Release/Tocco.exe]
"""
import argparse
from pathlib import Path
import shutil
import sys
import time

from harness import parse_or_fail, terminate_and_wait
from test_h2_install_question import FAILURES, Bridge, check, start_tocco

REPO = Path(__file__).resolve().parents[2]


def walk(bridge, profile):
    """The AI's path through the catalogue, every step read back."""
    found = bridge.tool("find_musical_ideas", {"query": "a lift into a joyful chorus"})
    check("flat_seven_lift" in found and "ingredients, not recipes" in found,
          f"a lookup by meaning finds the lift, and says how to use it: {found[:240]}")
    whole = bridge.tool("read_musical_idea", {"id": "lament_bass"})
    check("Rosand" in whole and "unchecked" in whole, f"an idea reads in full with its source status: {whole[:240]}")
    missing = bridge.tool("read_musical_idea", {"id": "nope"})
    check('"isError": true' in missing, "an unknown idea is refused plainly")
    added = bridge.tool("add_musical_idea", {"name": "The gospel lift", "what": "The choir steps up a key.",
                                              "notes": "V7 of the new key, then up a whole step.", "meant": "Rising spirit."})
    check("Added mine_1" in added and "unchecked" in added, f"an AI's idea gets a new id and stays unchecked: {added[:200]}")
    again = bridge.tool("read_musical_idea", {"id": "mine_1"})
    check("added by an AI" in again, "the catalogue says who added it")
    stored = profile / "musical-ideas.json"
    check(stored.is_file(), f"the addition is written in this Tocco's own data folder: {stored}")
    if stored.is_file():
        ideas = parse_or_fail(stored.read_text(encoding="utf-8"), "musical-ideas.json").get("ideas", [])
        check([i.get("id") for i in ideas] == ["mine_1"], f"only the addition is in the file: {[i.get('id') for i in ideas]}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", default="build/Release/Tocco.exe")
    exe = Path(parser.parse_args().exe).resolve(strict=True)
    root = REPO / "tests" / "temp" / f"h5a_musical_ideas_{int(time.time())}"
    root.mkdir(parents=True, exist_ok=False)
    print("H5a: the catalogue of musical ideas, through a real windowed Tocco", flush=True)
    app = bridge = None
    try:
        app, ipc = start_tocco(exe, root)
        bridge = Bridge(ipc, root)
        walk(bridge, root / "profile")
    finally:
        if bridge is not None:
            terminate_and_wait(bridge.proc, name="H5a bridge")
        if app is not None:
            terminate_and_wait(app, name="H5a Tocco")
        if not FAILURES:
            shutil.rmtree(root, ignore_errors=True)   # kept on failure: its stderr.txt is the evidence
    print("ALL PASSED" if not FAILURES else f"{len(FAILURES)} FAILED", flush=True)
    return 1 if FAILURES else 0


if __name__ == "__main__":
    sys.exit(main())
