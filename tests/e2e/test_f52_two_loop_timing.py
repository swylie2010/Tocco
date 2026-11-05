"""F52: two annotated four-bar loops, nonzero placement, tempo/key matching,
one-insertion Undo and Save As/source-disconnection proof. Python's wave decoder
measures the exported artifact, independently of Tocco's region metadata.
Only generated test tones are used. No audio device capture or personal media.
Run through run.ps1. Artifacts and readings stay in .generated/f52-two-loop-*.
"""
import argparse
from array import array
import hashlib
import json
import math
import os
from pathlib import Path
import subprocess
import sys
import time
import wave

from harness import StreamQueue, send_json_rpc, terminate_and_wait
from test_mcp_e2e import get_shadow_state

SR = 44100
# Independently annotated song positions: 120 BPM until beat 24 (12 s),
# then 90 BPM. First phrase occupies beats 8..24; second occupies 32..48.
EXPECTED = [4, 4.5, 5, 5.5, 6, 6.5, 7, 7.5, 8, 8.5, 9, 9.5, 10, 10.5, 11, 11.5,
            17.333333, 18, 18.666667, 19.333333, 20, 20.666667, 21.333333, 22,
            22.666667, 23.333333, 24, 24.666667, 25.333333, 26, 26.666667, 27.333333]


def write_phrase(path, frequency):
    """16 beats at 100 BPM, 250 ms pitched attacks on every beat."""
    pcm = array("h", [0]) * 423360  # 9.6 s; independent source annotation
    for beat in range(16):
        start = beat * 26460
        for sample in range(11025):
            envelope = min(1.0, sample / 220.0, (11025 - sample) / 441.0)
            pcm[start + sample] = round(10000 * envelope * math.sin(2 * math.pi * frequency * sample / SR))
    if sys.byteorder != "little":
        pcm.byteswap()
    with wave.open(str(path), "wb") as output:
        output.setparams((1, 2, SR, 0, "NONE", "not compressed"))
        output.writeframes(pcm.tobytes())


def decode(path):
    """Read interleaved PCM with Python, not Tocco's audio reader."""
    with wave.open(str(path), "rb") as reader:
        assert reader.getsampwidth() == 2, path
        samples = array("h", reader.readframes(reader.getnframes()))
        if sys.byteorder != "little":
            samples.byteswap()
        return reader.getframerate(), samples[::reader.getnchannels()]


def measure(path):
    rate, pcm = decode(path)
    onsets = []
    quiet = int(0.2 * rate)
    for i, sample in enumerate(pcm):
        if abs(sample) > 700:
            if quiet >= int(0.2 * rate):
                onsets.append(i / rate)
            quiet = 0
        else:
            quiet += 1
    frequencies = []
    # Stable interiors of the second note of each phrase, away from attacks.
    for start in (4.59, 18.10):
        crossings = []
        for i in range(round(start * rate), round((start + 0.08) * rate)):
            if pcm[i] <= 0 < pcm[i + 1]:
                crossings.append(i - pcm[i] / (pcm[i + 1] - pcm[i]))
        assert len(crossings) > 10, (start, crossings)
        frequencies.append((len(crossings) - 1) * rate / (crossings[-1] - crossings[0]))
    return {"sample_rate": rate, "duration_seconds": len(pcm) / rate,
            "onsets_seconds": onsets, "frequencies_hz": frequencies,
            "wav_sha256": hashlib.sha256(path.read_bytes()).hexdigest()}


def validate(reading):
    onsets = reading["onsets_seconds"]
    assert len(onsets) == 32, ("Expected 32 independently annotated attacks", reading)
    # Existing F47 absolute-start allowance is 100 ms; R29 beat spacing is 20 ms.
    # We retain both and report every absolute error, not just total duration.
    assert max(abs(a - b) for a, b in zip(onsets, EXPECTED)) < 0.1, ("Absolute onset position exceeds 100 ms", reading)
    for group, spacing in ((onsets[:16], 0.5), (onsets[16:], 2 / 3)):
        assert max(abs(b - a - spacing) for a, b in zip(group, group[1:])) < 0.02, ("Beat spacing exceeds 20 ms", reading)
    # A4 -> C5 (+3 semitones), D4 -> C4 (-2); existing stretch pitch tolerance 2 Hz.
    assert abs(reading["frequencies_hz"][0] - 523.251131) < 2, ("A4 must transpose to C5 within 2 Hz", reading)
    assert abs(reading["frequencies_hz"][1] - 261.625565) < 2, ("D4 must transpose to C4 within 2 Hz", reading)
    assert abs(reading["duration_seconds"] - 28.0) < 1 / SR, ("Expected a 28 second export", reading)


def exercise(exe, root):
    source = root / "source"
    source.mkdir()
    write_phrase(source / "First phrase.wav", 440.0)
    write_phrase(source / "Second phrase.wav", 293.664768)
    (source / "loops_index.json").write_text(json.dumps({"loops": [
        {"filename": "First phrase.wav", "bpm": 100, "key": "A", "duration_beats": 16},
        {"filename": "Second phrase.wav", "bpm": 100, "key": "D", "duration_beats": 16}]}))
    env = dict(os.environ, TOCCO_APP_DATA_ROOT=str(root / "profile"))
    with (root / "stderr.log").open("w", encoding="utf-8") as errors:
        process = subprocess.Popen([str(exe), "--headless", "--project-root", str(root)],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=errors,
            text=True, encoding="utf-8", env=env)
        process.stdout_queue = StreamQueue(process.stdout)
        def command(command_name, **args):
            result = send_json_rpc(process, {"jsonrpc": "2.0", "id": 52, "method": "tools/call",
                "params": {"name": "dispatch_command", "arguments": {
                    "command_name": command_name, "arguments": args}}}, timeout=60)
            assert result.get("result", {}).get("success"), (command_name, result)
            return result
        def export(path, **render_args):
            # render_to_file is a job (F53 s4, 2026-09-29): wait for it before reading the file
            # or touching the media it reads.
            job_id = command("render_to_file", file_path=str(path), **render_args)["result"]["created_id"]
            deadline = time.monotonic() + 120  # computed once (Rule 23)
            while time.monotonic() < deadline:
                reply = send_json_rpc(process, {"jsonrpc": "2.0", "id": 53, "method": "tools/call",
                    "params": {"name": "get_job", "arguments": {"job_id": job_id}}}, timeout=60)
                job = json.loads(reply["result"]["content"][0]["text"])
                if job["status"] not in ("queued", "running"):
                    assert job["status"] == "done", job
                    return
                time.sleep(0.05)
            raise AssertionError(f"export job {job_id} did not finish within 120 s")
        try:
            command("set_tempo", bpm=120)
            command("add_tempo_event", start_beat=0, bpm=120)
            command("add_tempo_event", start_beat=24, bpm=90)
            command("set_project_key", key="C major")
            command("add_track", id="phrases", name="Annotated phrases", type="audio")
            command("save_project", path=str(root / "original.tocco"))
            for name, beat, rid in (("First phrase.wav", 8, "first"), ("Second phrase.wav", 32, "second")):
                command("import_audio_file", track_id="phrases", file_path=str(source / name), start_beat=beat, region_id=rid)
            state = get_shadow_state(process, 53)
            regions = state["tracks"][0]["regions"]
            assert [r["length_beats"] for r in regions] == [16, 16], regions
            command("undo")
            assert [r["id"] for r in get_shadow_state(process, 54)["tracks"][0]["regions"]] == ["first"]
            command("redo")
            render = dict(start_beat=0, end_beat=48, sample_rate=SR, bit_depth=16)
            export(root / "before.wav", **render)
            destination = root / "elsewhere"
            destination.mkdir()
            command("save_project", path=str(destination / "saved.tocco"))
            disconnected = root / "disconnected-source"
            assert source.resolve().parent == root and disconnected.resolve().parent == root
            source.rename(disconnected)  # verified owned test directory only
            command("load_project", unsaved="discard", path=str(destination / "saved.tocco"))
            reopened_export = destination / "after.wav"
            export(reopened_export, **render)
            before, after = measure(root / "before.wav"), measure(reopened_export)
            reading = {"exe": str(exe), "exe_sha256": hashlib.sha256(exe.read_bytes()).hexdigest(),
                       "expected_onsets_seconds": EXPECTED, "before": before, "after": after}
            (root / "readings.json").write_text(json.dumps(reading, indent=2))
            validate(before)
            validate(after)
            assert decode(root / "before.wav") == decode(reopened_export), "Save As/disconnect/reopen changed decoded media"
            print(json.dumps(reading, indent=2))
        finally:
            terminate_and_wait(process, name="F52 two-loop proof")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", default="build/Debug/Tocco_testing.exe")
    args = parser.parse_args()
    root = (Path(".generated") / ("f52-two-loop-" + time.strftime("%Y%m%d-%H%M%S"))).resolve()
    root.mkdir(parents=True)
    print("ARTIFACTS:", root, flush=True)
    exercise(Path(args.exe).resolve(), root)
    print("F52 TWO-LOOP PROOF: PASS (32 onsets, both pitches, one Undo, identical reopened PCM)")
