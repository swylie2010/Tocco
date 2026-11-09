"""Hearing H5b -- an AI asks a real Tocco which musical ideas are sung in a recording, and where.

WHY: Sowily, 2026-11-08: an AI "can't understand the context of an existing idea". The catalogue (H5a) holds the
ideas; spot_musical_ideas finds where one is already sung in THIS vocal. The unit cases [h5b] prove the shapes
and work the window; this proves the AI's door the way an AI reaches it: a real, windowed Tocco in a throwaway
data folder, over MCP, reading a generated recording (no real audio, plan rule 5).

What it walks: the plan's proof line (a planted octave leap, then a planted sigh) is imported as a recording;
spot_musical_ideas returns a job whose text names both, at their times, and nothing else; the sound check
points at the tool; an unknown region is refused.

Run through run.ps1:  python tests/e2e/test_h5b_spot_ideas.py [--exe build/Release/Tocco.exe]
"""
import argparse
import math
from pathlib import Path
import re
import shutil
import struct
import sys
import time
import wave

from harness import parse_or_fail, terminate_and_wait
from test_h2_install_question import FAILURES, Bridge, check, start_tocco

REPO = Path(__file__).resolve().parents[2]

# (MIDI pitch, start s, length s): C4 D4 E4, an octave leap to E5 held 0.8 s, C5; a breath; G4 A4 F4, then E4.
PLANTED = [(60, 0.5, 0.4), (62, 0.9, 0.4), (64, 1.3, 0.4), (76, 1.7, 0.8), (72, 2.5, 0.5),
           (67, 4.0, 0.4), (69, 4.4, 0.4), (65, 4.8, 0.4), (64, 5.2, 0.8)]


def write_line(path):
    """The proof line as sine tones, each cut 20 ms short so the change of note is heard. Made here."""
    rate = 16000
    samples = [0] * (7 * rate)
    for midi, start, length in PLANTED:
        hz = 440.0 * 2 ** ((midi - 69) / 12)
        for i in range(int(start * rate), int((start + length - 0.02) * rate)):
            samples[i] = int(9000 * math.sin(2 * math.pi * hz * i / rate))
    with wave.open(str(path), "wb") as out:
        out.setnchannels(1); out.setsampwidth(2); out.setframerate(rate)
        out.writeframes(b"".join(struct.pack("<h", s) for s in samples))


def set_up(bridge, root):
    write_line(root / "line.wav")
    for name, arguments in (("new_project", {"unsaved": "discard"}),
                            ("add_track", {"id": "vox", "type": "audio", "name": "Vocal"}),
                            ("save_project", {"path": str(root / "H5b ideas.tocco")}),
                            ("import_audio_file", {"track_id": "vox", "file_path": str(root / "line.wav"),
                                                   "start_beat": 0, "region_id": "vox_take"})):
        reply = bridge.command(name, arguments)
        check('"success": true' in reply, f"set-up: {name}: {reply[:120]}")


def job_text(bridge, reply):
    """Waits for the job a tool started and returns its result text, or "" if it never finished."""
    found = re.search(r'"created_id": "(job_\d+)"', reply)
    check(found is not None, f"the tool returns a job: {reply[:200]}")
    if found is None:
        return ""
    deadline = time.monotonic() + 60
    while time.monotonic() < deadline:
        raw = parse_or_fail(bridge.tool("get_job", {"job_id": found.group(1)}), "get_job reply")
        job = parse_or_fail(raw["result"]["content"][0]["text"], "H5b job")
        if job["status"].lower() not in ("queued", "running"):
            check(job["status"].lower() == "done", f"the listening finished: {job}")
            return job.get("result_ref", "")
        time.sleep(0.1)
    check(False, "the listening finished within a minute")
    return ""


def walk(bridge):
    heard = bridge.tool("what_can_you_hear", {})
    check("spot_musical_ideas region_id=vox_take" in heard, f"the sound check points at the tool: {heard[:200]}")
    text = job_text(bridge, bridge.tool("spot_musical_ideas", {"region_id": "vox_take"}))
    check("[leap_on_key_word]: leaps up an octave, E4 to E5" in text, f"the planted leap is named: {text[:600]}")
    check("[sigh]: falls a half step, F4 to E4, to end the phrase." in text, "the planted sigh is named")
    named = re.findall(r"^\d+:\d\d\.\d.*?\[(\w+)\]", text, re.MULTILINE)
    check(sorted(named) == ["leap_on_key_word", "sigh"], f"and nothing else: {named}")
    check("not meanings" in text and "Source: take " in text, "it says these are shapes, and which take it read")
    refused = bridge.tool("spot_musical_ideas", {"region_id": "nope"})
    check('"isError": true' in refused or "Select an audio region" in refused, f"an unknown region is refused: {refused[:200]}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", default="build/Release/Tocco.exe")
    exe = Path(parser.parse_args().exe).resolve(strict=True)
    root = REPO / "tests" / "temp" / f"h5b_spot_ideas_{int(time.time())}"
    root.mkdir(parents=True, exist_ok=False)
    print("H5b: musical ideas heard in a recording, through a real windowed Tocco", flush=True)
    app = bridge = None
    try:
        app, ipc = start_tocco(exe, root)
        bridge = Bridge(ipc, root)
        set_up(bridge, root)
        walk(bridge)
    finally:
        if bridge is not None:
            terminate_and_wait(bridge.proc, name="H5b bridge")
        if app is not None:
            terminate_and_wait(app, name="H5b Tocco")
        if not FAILURES:
            shutil.rmtree(root, ignore_errors=True)   # kept on failure: its stderr.txt is the evidence
    print("ALL PASSED" if not FAILURES else f"{len(FAILURES)} FAILED", flush=True)
    return 1 if FAILURES else 0


if __name__ == "__main__":
    sys.exit(main())
