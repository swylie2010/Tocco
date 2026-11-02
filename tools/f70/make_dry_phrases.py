"""F70 stage 3: build the dry guitar and bass phrases every rig is heard through.

WHY THIS EXISTS: an amp is judged on a real instrument's signal -- the pick
attack, the string's decay, a low note that keeps ringing. A sine wave says
nothing about any of that. So the phrases are sequenced from REAL direct
(no amp, no effects) recordings, both CC0 public domain:

  * guitar: FreePats "Electric Guitar FSBS (direct)" 2022-09-11, a Fender guitar
    recorded straight into an instrument input. Not shipped with Tocco; pass
    the folder you unpacked it into (download: freepats.zenvoid.org, Electric
    Guitar > Direct). Only the four short phrases this script writes are kept.
  * bass: FreePats "Finger Bass YR" 2019-09-30, already in assets/sounds/electric_bass.

Notes the bank lacks are made by resampling the nearest recorded note (at most
two semitones), which is said in the provenance file, not hidden.

Usage:  python tools/f70/make_dry_phrases.py <direct-guitar-bank-folder>
Writes: tests/fixtures/f70_dry/*.wav (44.1 kHz mono 24-bit) + PROVENANCE.json
"""
import hashlib
import json
import sys
from pathlib import Path

import numpy as np
import soundfile as sf
from scipy.signal import resample_poly

RATE = 44100
BEAT = 0.5  # 120 bpm
REPO = Path(__file__).resolve().parents[2]
OUT = REPO / "tests" / "fixtures" / "f70_dry"
BASS_DIR = REPO / "assets" / "sounds" / "electric_bass" / "samples" / "finger"
NOTE_NAMES = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"]
used_sources = {}


def midi_of(name):
    """'C#4' -> 61."""
    pitch, octave = name[:-1], int(name[-1])
    return 12 * (octave + 1) + NOTE_NAMES.index(pitch)


def load(path):
    """Mono float audio at RATE; remembers the file's hash for the provenance record."""
    data, rate = sf.read(str(path), dtype="float64", always_2d=True)
    used_sources[str(path.relative_to(path.parents[3]))] = hashlib.sha256(path.read_bytes()).hexdigest()
    mono = data.mean(axis=1)
    if rate == RATE:
        return mono
    # The guitar bank is 48 kHz; a polyphase resampler keeps the pick attack intact.
    g = np.gcd(RATE, rate)
    return resample_poly(mono, RATE // g, rate // g)


def shift(audio, semitones):
    """Resample to move pitch (and length) by `semitones` -- the tape-speed way."""
    if semitones == 0:
        return audio
    ratio = 2.0 ** (semitones / 12.0)
    positions = np.arange(0, len(audio) - 1, ratio)
    return np.interp(positions, np.arange(len(audio)), audio)


class GuitarBank:
    """Picks the nearest recorded note; `take` rotates the four round-robin takes."""

    def __init__(self, folder):
        self.files = {}
        for f in sorted(Path(folder).glob("samples/bridge/*.flac")):
            parts = f.stem.split("_")
            soft = "soft" in parts
            self.files.setdefault((midi_of(parts[0]), soft), []).append(f)
        self.count = 0

    def note(self, midi, soft=False):
        keys = [k for k in self.files if k[1] == soft] or list(self.files)
        best = min(keys, key=lambda k: abs(k[0] - midi))
        if abs(best[0] - midi) > 2:
            raise SystemExit(f"No recorded guitar note within 2 semitones of {midi}.")
        takes = self.files[best]
        self.count += 1
        return shift(load(takes[self.count % len(takes)]), midi - best[0])


def bass_note(midi):
    """Finger Bass YR: one file per pitch class from E1 (28) to D#2 (39)."""
    if not 28 <= midi <= 39:
        raise SystemExit(f"Bass note {midi} is outside the recorded E1..D#2.")
    return load(BASS_DIR / f"{NOTE_NAMES[midi % 12]}.flac")


def place(track, audio, at_sec, length_sec, fade_sec=0.012):
    """Mixes `audio` into `track` at `at_sec`, damped after `length_sec` like a hand on the string."""
    start = int(at_sec * RATE)
    keep = min(len(audio), int(length_sec * RATE), len(track) - start)
    piece = audio[:keep].copy()
    fade = min(int(fade_sec * RATE), keep)
    piece[keep - fade:] *= np.linspace(1.0, 0.0, fade)
    track[start:start + keep] += piece


def strum(track, bank, notes, at_sec, length_sec, gap=0.014):
    """Down-strum: each string a little after the one above it."""
    for i, n in enumerate(notes):
        place(track, bank.note(midi_of(n)), at_sec + i * gap, length_sec - i * gap, 0.03)


def guitar_riff(bank):
    """Transient picking: eighth-note power chords, each damped by the next."""
    track = np.zeros(int(8.5 * RATE))
    pattern = [("E2", "B2"), ("E2", "B2"), ("G2", "D3"), ("E2", "B2"),
               ("A2", "E3"), ("A2", "E3"), ("G2", "D3"), ("F#2", "C#3")] * 4
    for i, chord in enumerate(pattern):
        strum(track, bank, chord, i * BEAT / 2, BEAT / 2 - 0.01, gap=0.004)
    return track


def guitar_chords(bank):
    """Open chords left ringing: the decay and the sustain an amp has to carry."""
    track = np.zeros(int(9.0 * RATE))
    chords = [["E2", "B2", "E3", "G#3", "B3", "E4"], ["A2", "E3", "A3", "C#4", "E4"],
              ["D3", "A3", "D4", "F#4"], ["E2", "B2", "E3", "G#3", "B3", "E4"]]
    for bar, chord in enumerate(chords):
        strum(track, bank, chord, bar * 4 * BEAT, 2 * BEAT)
        strum(track, bank, chord, bar * 4 * BEAT + 2 * BEAT, 2 * BEAT)
    return track


def guitar_lead(bank):
    """Single notes held long: how a rig sustains, and what it does as a note dies."""
    track = np.zeros(int(9.0 * RATE))
    melody = [("E4", 1), ("G4", 0.5), ("A4", 0.5), ("B4", 2), ("D5", 1), ("B4", 1),
              ("A4", 1), ("G4", 1), ("E4", 4)]
    t = 0.0
    for name, beats in melody:
        place(track, bank.note(midi_of(name)), t, beats * BEAT - 0.01, 0.02)
        t += beats * BEAT
    return track


def bass_groove():
    """Eighth notes, then a low E left to sustain for two bars."""
    track = np.zeros(int(9.0 * RATE))
    line = [28, 28, 31, 28, 33, 33, 31, 30] * 2
    for i, midi in enumerate(line):
        place(track, bass_note(midi), i * BEAT / 2, BEAT / 2 - 0.02, 0.015)
    place(track, bass_note(28), 4 * 2 * BEAT, 8 * BEAT, 0.2)
    return track


def write(name, audio, peak_db=-6.0):
    """Scaled so the loudest moment sits at `peak_db` -- an ordinary interface DI level."""
    gain = 10 ** (peak_db / 20.0) / max(1e-9, np.max(np.abs(audio)))
    path = OUT / f"{name}.wav"
    sf.write(str(path), audio * gain, RATE, subtype="PCM_24")
    return {"file": path.name, "seconds": round(len(audio) / RATE, 3), "peak_dbfs": peak_db,
            "gain_applied_db": round(20 * np.log10(gain), 2),
            "sha256": hashlib.sha256(path.read_bytes()).hexdigest()}


def main():
    if len(sys.argv) != 2 or not Path(sys.argv[1]).is_dir():
        raise SystemExit(__doc__)
    bank = GuitarBank(sys.argv[1])
    OUT.mkdir(parents=True, exist_ok=True)
    phrases = [write("guitar_riff_picked", guitar_riff(bank)),
               write("guitar_chords_ringing", guitar_chords(bank)),
               write("guitar_lead_sustained", guitar_lead(bank)),
               write("bass_groove_low_sustain", bass_groove())]
    record = {"made_by": "tools/f70/make_dry_phrases.py", "tempo_bpm": 120,
              "licence": "CC0 1.0 (both source banks); these phrases are likewise CC0",
              "guitar_source": "FreePats Electric Guitar FSBS (direct) 2022-09-11, direct recordings, no amp",
              "bass_source": "FreePats Finger Bass YR 2019-09-30 (assets/sounds/electric_bass)",
              "synthesis": "none -- recorded notes placed in time; up to 2 semitones of resampling where a note was not recorded",
              "phrases": phrases, "source_files": used_sources}
    (OUT / "PROVENANCE.json").write_text(json.dumps(record, indent=2))
    print(json.dumps(phrases, indent=2))


if __name__ == "__main__":
    main()
