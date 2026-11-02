#!/usr/bin/env python3
"""
build_loop_corpus.py -- F31c sitting 1. Builds the labelled corpus the detector is
proven against, in tests/fixtures/loop_corpus/.

WHY A CORPUS AND NOT A SELF-TEST
--------------------------------
The gate this milestone replaces had a self-test. It synthesised a 440 Hz sine and
asserted that the analyser scored it under 0.05 -- arithmetic, not detection, since
the analyser's number was 4f/sr by construction. A self-test that builds its own
input out of the thing it is testing for cannot be surprised. A corpus can: every
file here was labelled when it was PUT here, from what it is, and the detector's
answer is compared against that label afterwards.

WHAT IS IN IT
-------------
The RECORDED half is audio a person performed and a microphone captured, taken from
sample packs already shipped in this repository under CC0 and GPL-2.0 and already
named in THIRD-PARTY-NOTICES.txt:

  * FreePats "Piano FB" -- a Francis Bacon player piano recorded in stereo with a
    Zoom H1n by Piotr Barcz (CC0). Five notes across the range.
  * FreePats "ColomboADK", from the Colombo Hydrogen Drumkit -- a recorded acoustic
    kit (GPL-2.0). Bass drum, snare, closed hi-hat and ride, each laid out as a
    pattern so the file is long enough to window.

Known narrowness, recorded rather than hidden: those are two upstream sources, not
three. Every other sample pack in assets/sounds/ turned out to be SYNTHESISED --
"Lately Bass" is a Dexed FM patch, "Synth Strings #1" is ZynAddSubFX, "FM Piano 2"
is in its own name -- and Sowily's own loop library is deliberately not committed.
A third recorded source is the one thing this corpus wants and the repository
cannot supply.

The SYNTHESISED half is built here, deterministically:

  * pure sines at 80, 110, 220, 440 and 880 Hz. The old gate could see the first
    two and was blind to the last three, so the last three are the point.
  * additive stacks in the shape round 28 decoded out of Rock_Guitar_100BPM_E.wav --
    a fundamental with its exact octaves and fifths, no overtone series above them,
    no attack transient, no noise floor -- at 82.4, 110, 164.8, 220 and 329.6 Hz.
    Two of those fundamentals are at or above 200 Hz, which the spec requires
    because a detector that only sees low sine stacks has proved nothing.

USAGE
-----
    python tests/fixtures/build_loop_corpus.py
    python tests/fixtures/build_loop_corpus.py --out DIR

FLAC decoding uses the ffmpeg binary bundled with the imageio-ffmpeg package. That
is a BUILD-time dependency of this script only -- neither the detector nor the gate
that runs on every preflight needs ffmpeg, numpy's FFT, or anything but the WAV
files this script leaves behind.
"""

from __future__ import annotations

import argparse
import json
import math
import os
import struct
import subprocess
import sys

import numpy as np

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
DEFAULT_OUT = os.path.join(REPO_ROOT, "tests", "fixtures", "loop_corpus")
SOUNDS = os.path.join(REPO_ROOT, "assets", "sounds")
SAMPLE_RATE = 44100

PIANO_LICENCE = "CC0 1.0 Universal"
PIANO_SOURCE = ("FreePats Piano FB 20200401 -- a Francis Bacon player piano recorded in stereo "
                "with a Zoom H1n by Piotr Barcz; bank assembled by roberto@zenvoid.org")
PIANO_URL = "http://freepats.zenvoid.org/Piano/honky-tonk-piano.html#PianoFB"

DRUM_LICENCE = "GPL-2.0"
DRUM_SOURCE = ("FreePats ColomboADK 20200530, from the Colombo Hydrogen Drumkit 1.0 -- "
               "a recorded acoustic drum kit; bank assembled by roberto@zenvoid.org")
DRUM_URL = "http://freepats.zenvoid.org/Drums/acoustic-drums.html"

# Notes taken across the piano's range rather than five neighbours, so the corpus
# cannot pass by learning one register.
PIANO_NOTES = ["A1", "C3", "F4", "A5", "C7"]

# (output name, sample file, hits per bar, bars, description)
DRUM_PATTERNS = [
    ("recorded_bass_drum.wav", "BassDrum-HV1.flac", 2, 8, "acoustic bass drum, on every half bar"),
    ("recorded_snare.wav", "SnareDrum1-HV1.flac", 2, 8, "acoustic snare, backbeat"),
    ("recorded_closed_hihat.wav", "ClosedHiHat-1.flac", 8, 8, "acoustic closed hi-hat, eighths"),
    ("recorded_ride_cymbal.wav", "Cymbal16iRide-HV1.flac", 4, 8, "acoustic ride cymbal, quarters"),
    ("recorded_low_tom.wav", "LowTom-1.flac", 2, 8, "acoustic low tom, on every half bar"),
]

SINE_HZ = [80.0, 110.0, 220.0, 440.0, 880.0]
STACK_HZ = [82.4, 110.0, 164.8, 220.0, 329.6]

# The ratios round 28 read out of Rock_Guitar_100BPM_E.wav: a fundamental, its
# octaves and its fifths, and nothing else.
STACK_RATIOS = [(1.0, 0.50), (2.0, 0.32), (3.0, 0.20), (4.0, 0.13), (6.0, 0.08), (8.0, 0.05)]


def ffmpeg_exe() -> str:
    try:
        import imageio_ffmpeg
    except ImportError as exc:
        raise SystemExit("build_loop_corpus needs the imageio-ffmpeg package to decode FLAC: "
                         f"{exc}") from exc
    return imageio_ffmpeg.get_ffmpeg_exe()


def decode_flac(path: str) -> np.ndarray:
    """Decodes one FLAC to mono float64 at SAMPLE_RATE via the bundled ffmpeg."""
    command = [ffmpeg_exe(), "-v", "error", "-i", path,
               "-f", "f32le", "-ac", "1", "-ar", str(SAMPLE_RATE), "-"]
    result = subprocess.run(command, capture_output=True, check=False)
    if result.returncode != 0 or not result.stdout:
        raise SystemExit(f"ffmpeg could not decode {path}: {result.stderr.decode(errors='replace')}")
    return np.frombuffer(result.stdout, dtype="<f4").astype(np.float64)


def write_wav_16(path: str, mono: np.ndarray) -> None:
    """Writes mono 16-bit PCM. No dither: the corpus must be reproducible byte for
    byte, so that a threshold derived from it can be re-derived by anyone."""
    clipped = np.clip(mono, -1.0, 1.0)
    pcm = np.round(clipped * 32767.0).astype("<i2").tobytes()
    with open(path, "wb") as handle:
        handle.write(b"RIFF" + struct.pack("<I", 36 + len(pcm)) + b"WAVE")
        handle.write(b"fmt " + struct.pack("<IHHIIHH", 16, 1, 1, SAMPLE_RATE,
                                           SAMPLE_RATE * 2, 2, 16))
        handle.write(b"data" + struct.pack("<I", len(pcm)) + pcm)


def normalise(mono: np.ndarray, peak: float) -> np.ndarray:
    highest = float(np.max(np.abs(mono))) if mono.size else 0.0
    if highest <= 0.0:
        return mono
    return mono * (peak / highest)


def lay_out_hits(hit: np.ndarray, hits_per_bar: int, bars: int, bpm: float) -> np.ndarray:
    """Places one recorded hit on a grid. The audio stays exactly what was
    recorded; only where each copy starts is decided here."""
    seconds_per_bar = 4.0 * 60.0 / bpm
    total = int(round(seconds_per_bar * bars * SAMPLE_RATE))
    out = np.zeros(total, dtype=np.float64)
    step = total / float(hits_per_bar * bars)
    for index in range(hits_per_bar * bars):
        start = int(round(index * step))
        end = min(total, start + len(hit))
        if end > start:
            out[start:end] += hit[:end - start]
    return out


def build_recorded(out_dir: str) -> list[dict]:
    entries = []

    for note in PIANO_NOTES:
        source = os.path.join(SOUNDS, "acoustic_piano", "samples", f"{note}.flac")
        if not os.path.exists(source):
            raise SystemExit(f"corpus source missing: {source}")
        audio = decode_flac(source)
        audio = audio[:int(3.5 * SAMPLE_RATE)]
        name = f"recorded_piano_{note.replace('#', 's')}.wav"
        write_wav_16(os.path.join(out_dir, name), normalise(audio, 0.89))
        entries.append({
            "file": name,
            "label": "played",
            "description": f"acoustic player piano, note {note}, recorded with a Zoom H1n",
            "family": "piano",
            "source": PIANO_SOURCE,
            "url": PIANO_URL,
            "licence": PIANO_LICENCE,
        })

    for name, sample, hits, bars, description in DRUM_PATTERNS:
        source = os.path.join(SOUNDS, "drum_kit", "samples", sample)
        if not os.path.exists(source):
            raise SystemExit(f"corpus source missing: {source}")
        hit = decode_flac(source)
        laid = lay_out_hits(hit, hits, bars, bpm=100.0)
        write_wav_16(os.path.join(out_dir, name), normalise(laid, 0.87))
        entries.append({
            "file": name,
            "label": "played",
            "description": description,
            "family": "drum kit",
            "source": DRUM_SOURCE,
            "url": DRUM_URL,
            "licence": DRUM_LICENCE,
        })

    return entries


def build_synthesised(out_dir: str) -> list[dict]:
    entries = []
    seconds = 4.0
    t = np.arange(int(seconds * SAMPLE_RATE)) / float(SAMPLE_RATE)

    for hz in SINE_HZ:
        audio = 0.85 * np.sin(2.0 * math.pi * hz * t)
        name = f"synth_sine_{int(round(hz)):04d}hz.wav"
        write_wav_16(os.path.join(out_dir, name), audio)
        entries.append({
            "file": name,
            "label": "synthesised",
            "description": f"pure sine at {hz:g} Hz, written by this script",
            "family": "generated",
            "source": "tests/fixtures/build_loop_corpus.py",
            "url": "",
            "licence": "CC0 1.0 Universal",
        })

    # Eighth-note exponential decay, the envelope build_loop_pack.py applies to
    # every pitched loop it makes. The point of these five is that they are the
    # shipped pack's own shape, so a detector that passes them is not passing a
    # strawman.
    for hz in STACK_HZ:
        note_seconds = 60.0 / 100.0 / 2.0
        position = np.mod(t, note_seconds) / note_seconds
        envelope = np.exp(-4.0 * position)
        audio = np.zeros_like(t)
        for ratio, amplitude in STACK_RATIOS:
            audio += amplitude * np.sin(2.0 * math.pi * hz * ratio * t)
        audio = normalise(audio * envelope, 0.90)
        name = f"synth_stack_{int(round(hz)):04d}hz.wav"
        write_wav_16(os.path.join(out_dir, name), audio)
        entries.append({
            "file": name,
            "label": "synthesised",
            "description": (f"additive stack on {hz:g} Hz -- exact octaves and fifths, "
                            "no overtone series, no attack transient, no noise floor"),
            "family": "generated",
            "source": "tests/fixtures/build_loop_corpus.py",
            "url": "",
            "licence": "CC0 1.0 Universal",
        })

    return entries


def main(argv) -> int:
    parser = argparse.ArgumentParser(description="Build the F31c labelled detector corpus.")
    parser.add_argument("--out", default=DEFAULT_OUT)
    args = parser.parse_args(argv[1:])

    os.makedirs(args.out, exist_ok=True)
    entries = build_recorded(args.out) + build_synthesised(args.out)

    played = sum(1 for e in entries if e["label"] == "played")
    synthesised = len(entries) - played
    document = {
        "built_by": "tests/fixtures/build_loop_corpus.py",
        "sample_rate": SAMPLE_RATE,
        "counts": {"played": played, "synthesised": synthesised, "total": len(entries)},
        "note": ("Labels were assigned from what each file IS, when it was put here. "
                 "They are never taken from what the detector returns."),
        "files": entries,
    }
    with open(os.path.join(args.out, "labels.json"), "w", encoding="utf-8") as handle:
        json.dump(document, handle, indent=2)
        handle.write("\n")

    print(f"[build_loop_corpus] wrote {len(entries)} files to {args.out} "
          f"({played} played, {synthesised} synthesised)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
