"""Hearing H5d -- an AI checks its part against a vocal through a real Tocco, fails, fixes it, and passes.

WHY: the plan's H5 step 4: "Tocco measures the AI's part against the vocal ... so the AI can fail a check, see why,
and fix it." The unit cases [h5d] prove each question and work the window; this walks the loop the way an AI would:
a real, windowed Tocco in a throwaway data folder, over MCP, with a generated vocal (no real audio, plan rule 5).

What it walks: a vocal of two quiet phrases and one that pushes, with a turn on the sheet where it pushes; a steady
part (the same two notes a beat everywhere, a half step off the voice) fails all four checks; a part written for the
voice (room in the phrases, answers in the rests, harder from the turn, on the voice's notes) holds all four; the
sound check points at the tool; a refusal for a part that is not a MIDI region.

Run through run.ps1:  python tests/e2e/test_h5d_fit_check.py [--exe build/Release/Tocco.exe]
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
PHRASES = [(0.5, 1.5, 0.1), (2.5, 3.5, 0.1), (4.0, 7.0, 0.4)]   # seconds, gain: quiet, quiet, then a push


def write_vocal(path):
    """Three sung-like phrases at 220 Hz (A3), made here. At 120 BPM: beats 1-3, 5-7 and 8-14."""
    rate = 16000
    samples = [0] * (8 * rate)
    for start, end, gain in PHRASES:
        for i in range(int(start * rate), int(end * rate)):
            samples[i] = int(32000 * gain * math.sin(2 * math.pi * 220 * i / rate))
    with wave.open(str(path), "wb") as out:
        out.setnchannels(1); out.setsampwidth(2); out.setframerate(rate)
        out.writeframes(b"".join(struct.pack("<h", s) for s in samples))


def steady_notes():
    return [{"pitch": 58, "start_beat": b / 2, "length_beats": 0.5, "velocity": 0.7} for b in range(2, 28)]


def written_notes():
    def n(beat, velocity):
        return {"pitch": 45, "start_beat": beat, "length_beats": 0.5, "velocity": velocity}
    return ([n(1.5, 0.6), n(5.5, 0.6)] + [n(b, 0.6) for b in (3.0, 3.5, 4.0, 4.5, 7.0, 7.5)]
            + [n(b, 0.9) for b in range(8, 14)])


def set_up(bridge, root):
    write_vocal(root / "vocal.wav")
    for name, arguments in (("new_project", {"unsaved": "discard"}),
                            ("set_tempo", {"bpm": 120}),
                            ("add_track", {"id": "vox", "type": "audio", "name": "Vocal"}),
                            ("save_project", {"path": str(root / "H5d fit.tocco")}),
                            ("import_audio_file", {"track_id": "vox", "file_path": str(root / "vocal.wav"),
                                                   "start_beat": 0, "region_id": "vox_take"}),
                            ("add_heard_points", {"points": [{"region_id": "vox_take", "at_seconds": 4.0, "kind": "turn",
                                                              "text": "It opens up."}]}),
                            ("add_track", {"id": "keys", "type": "midi", "name": "Keys"}),
                            ("create_midi_region", {"track_id": "keys", "region_id": "steady", "start_beat": 0, "length_beats": 16}),
                            ("add_notes", {"region_id": "steady", "notes": steady_notes()}),
                            ("add_track", {"id": "bass", "type": "midi", "name": "Bass"}),
                            ("create_midi_region", {"track_id": "bass", "region_id": "written", "start_beat": 0, "length_beats": 16}),
                            ("add_notes", {"region_id": "written", "notes": written_notes()})):
        reply = bridge.command(name, arguments)
        check('"success": true' in reply, f"set-up: {name}: {reply[:120]}")


def fit_text(bridge, part):
    reply = bridge.tool("check_part_fit", {"vocal_region_id": "vox_take", "part_region_id": part})
    found = re.search(r'"created_id": "(job_\d+)"', reply)
    check(found is not None, f"check_part_fit returns a job: {reply[:200]}")
    if found is None:
        return ""
    deadline = time.monotonic() + 60
    while time.monotonic() < deadline:
        raw = parse_or_fail(bridge.tool("get_job", {"job_id": found.group(1)}), "get_job reply")
        job = parse_or_fail(raw["result"]["content"][0]["text"], "H5d job")
        if job["status"].lower() not in ("queued", "running"):
            check(job["status"].lower() == "done", f"the check finished: {job}")
            return job.get("result_ref", "")
        time.sleep(0.1)
    check(False, "the check finished within a minute")
    return ""


def verdicts(text):
    """Each numbered check's verdict, in order."""
    return re.findall(r"^\d\. .*?\?\): (holds|DOES NOT HOLD|not measured)\.", text, re.MULTILINE)


def walk(bridge):
    heard = bridge.tool("what_can_you_hear", {})
    check("check_part_fit" in heard, "the sound check points at the tool")
    steady = fit_text(bridge, "steady")
    check(verdicts(steady) == ["DOES NOT HOLD"] * 4, f"the steady part fails all four, and says why: {verdicts(steady)} {steady[:900]}")
    check("A#3 against the sung A3" in steady and "nothing changes" in steady, "it names the clash and the unchanged turn")
    written = fit_text(bridge, "written")
    check(verdicts(written) == ["holds"] * 4, f"the part written for the voice holds all four: {verdicts(written)} {written[:900]}")
    check("Measured, never graded" in written and "Source: take " in written, "it says what it is, and which take it read")
    refused = bridge.tool("check_part_fit", {"vocal_region_id": "vox_take", "part_region_id": "vox_take"})
    check("is not a part with notes" in refused, f"a recording is not a part: {refused[:200]}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", default="build/Release/Tocco.exe")
    exe = Path(parser.parse_args().exe).resolve(strict=True)
    root = REPO / "tests" / "temp" / f"h5d_fit_check_{int(time.time())}"
    root.mkdir(parents=True, exist_ok=False)
    print("H5d: a part checked against the vocal, through a real windowed Tocco", flush=True)
    app = bridge = None
    try:
        app, ipc = start_tocco(exe, root)
        bridge = Bridge(ipc, root)
        set_up(bridge, root)
        walk(bridge)
    finally:
        if bridge is not None:
            terminate_and_wait(bridge.proc, name="H5d bridge")
        if app is not None:
            terminate_and_wait(app, name="H5d Tocco")
        if not FAILURES:
            shutil.rmtree(root, ignore_errors=True)   # kept on failure: its stderr.txt is the evidence
    print("ALL PASSED" if not FAILURES else f"{len(FAILURES)} FAILED", flush=True)
    return 1 if FAILURES else 0


if __name__ == "__main__":
    sys.exit(main())
