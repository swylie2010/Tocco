#!/usr/bin/env python3
"""Build F52's deterministic 48-loop starter shelf from bundled instruments.

The phrases are new Tocco arrangements.  They use the already-shipped sample
banks; they are not represented as newly recorded human performances.  Every
output carries the exact source bank and result hash in STARTER_PACK.json and
PROVENANCE.json.  Existing diagnostic fixtures remain untouched.
"""
from __future__ import annotations

import hashlib
import json
import math
import re
import tempfile
from dataclasses import dataclass
from pathlib import Path

import numpy as np
import soundfile as sf
from scipy.io import wavfile
from scipy.signal import resample_poly

ROOT = Path(__file__).resolve().parents[2]
LOOPS = ROOT / "assets" / "loops"
SOUNDS = ROOT / "assets" / "sounds"
RATE = 44_100
BEATS = 16.0
BUILD_DATE = "2026-09-27"
SOURCE_RETRIEVAL_DATE = "2026-09-21"
TONAL_KEYS = ("C", "G", "Dm", "F", "Em", "A", "Bb", "D")


@dataclass(frozen=True)
class Bank:
    name: str
    folder: Path
    creator: str
    source_url: str
    licence: str
    origin: str


BANKS = {
    "drums": Bank("ColomboADK FreePats", SOUNDS / "drum_kit" / "samples",
                  "Marcos Guglielmetti; FreePats assembly by Roberto",
                  "https://freepats.zenvoid.org/", "GPL-2.0-or-later WITH sampling-exception",
                  "recorded acoustic drum-kit samples"),
    "bass": Bank("Finger Bass YR", SOUNDS / "electric_bass" / "samples" / "finger",
                 "Andrea Biasior; FreePats", "https://freepats.zenvoid.org/ElectricGuitar/clean-electric-bass.html",
                 "CC0-1.0", "recorded Yamaha RBX bass samples"),
    "guitar": Bank("Spanish Classical Guitar", SOUNDS / "acoustic_guitar" / "samples",
                   "Roberto / FreePats", "https://freepats.zenvoid.org/Guitar/acoustic-guitar.html",
                   "CC0-1.0", "recorded Spanish classical guitar samples"),
    "keys": Bank("Old Piano FB", SOUNDS / "acoustic_piano" / "samples" / "small",
                 "Piotr Barcz; FreePats", "https://freepats.zenvoid.org/Piano/honky-tonk-piano.html",
                 "CC0-1.0", "recorded Francis Bacon player-piano samples"),
    "ukulele": Bank("Ukulele", SOUNDS / "ukulele" / "samples",
                    "Mateusz Dabrowski; FreePats", "https://freepats.zenvoid.org/GuitarFamily/ukulele.html",
                    "CC0-1.0", "recorded Flight Fireball ukulele samples"),
    "timpani": Bank("Timpani VCSL", SOUNDS / "timpani" / "samples",
                    "Versilian Studios; FreePats assembly by Roberto",
                    "https://freepats.zenvoid.org/Percussion/orchestral-percussion.html",
                    "CC0-1.0", "recorded timpani samples"),
}

NOTE_RE = re.compile(r"^([A-Ga-g])([#b]?)(-?\d+)")
PITCH_CLASS = {"C": 0, "D": 2, "E": 4, "F": 5, "G": 7, "A": 9, "B": 11}


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def note_number(text: str) -> int | None:
    match = NOTE_RE.match(text)
    if not match:
        return None
    letter, accidental, octave = match.groups()
    midi = 12 * (int(octave) + 1) + PITCH_CLASS[letter.upper()]
    return midi + (1 if accidental == "#" else -1 if accidental == "b" else 0)


def decode(path: Path) -> np.ndarray:
    audio, input_rate = sf.read(path, dtype="float32", always_2d=True)
    if audio.size == 0:
        raise RuntimeError(f"No decoded audio in {path}")
    audio = np.asarray(audio.mean(axis=1), dtype=np.float32)
    if input_rate != RATE:
        common = math.gcd(input_rate, RATE)
        audio = resample_poly(audio, RATE // common, input_rate // common).astype(np.float32)
    peak = float(np.max(np.abs(audio)))
    return audio / peak * 0.82 if peak > 0 else audio


def pitched_sources(bank: Bank) -> dict[int, tuple[Path, np.ndarray]]:
    found: dict[int, tuple[Path, np.ndarray]] = {}
    for path in sorted(bank.folder.glob("*")):
        midi = note_number(path.stem)
        if midi is not None and path.suffix.lower() in {".wav", ".flac"}:
            found[midi] = (path, decode(path))
    if not found and bank.name == "Finger Bass YR":
        names = ["E", "F", "F#", "G", "G#", "A", "A#", "B", "C", "C#", "D", "D#"]
        for midi, name in enumerate(names, 28):
            path = bank.folder / f"{name}.flac"
            found[midi] = (path, decode(path))
    if not found:
        raise RuntimeError(f"No pitched samples in {bank.folder}")
    return found


def drum_sources(bank: Bank) -> dict[str, tuple[Path, np.ndarray]]:
    names = {
        "kick": "BassDrum-MV1.flac", "snare": "SnareDrum1-HV3.flac",
        "hat": "ClosedHiHat-3.flac", "open": "OpenHiHat-2.flac",
        "tom": "MidTom-2.flac", "ride": "Cymbal16iRide-MV2.flac",
    }
    return {name: (bank.folder / filename, decode(bank.folder / filename))
            for name, filename in names.items()}


def transpose(sample: np.ndarray, semitones: int) -> np.ndarray:
    ratio = 2.0 ** (semitones / 12.0)
    positions = np.arange(0.0, len(sample), ratio, dtype=np.float64)
    return np.interp(positions, np.arange(len(sample)), sample).astype(np.float32)


def fade_to_length(sample: np.ndarray, samples: int) -> np.ndarray:
    out = np.zeros(samples, dtype=np.float32)
    used = min(samples, len(sample))
    out[:used] = sample[:used]
    fade = min(441, used)
    if fade:
        out[used - fade:used] *= np.linspace(1.0, 0.0, fade, dtype=np.float32)
    return out


def add_note(mix: np.ndarray, beat: float, duration: float, midi: int, velocity: float,
             sources: dict[int, tuple[Path, np.ndarray]], bpm: float, used: set[Path]) -> None:
    root = min(sources, key=lambda candidate: abs(candidate - midi))
    path, source = sources[root]
    used.add(path)
    note = fade_to_length(transpose(source, midi - root), int(duration * 60.0 / bpm * RATE))
    start = int(beat * 60.0 / bpm * RATE)
    end = min(len(mix), start + len(note))
    if start < len(mix):
        mix[start:end] += note[:end - start] * velocity


def finish(mix: np.ndarray) -> tuple[np.ndarray, float, float, float]:
    peak = float(np.max(np.abs(mix)))
    if peak > 0.501187:
        mix *= 0.501187 / peak  # -6 dBFS inserted-media ceiling; never hidden in metadata.
    edge = min(441, len(mix))
    mix[-edge:] *= np.linspace(1.0, 0.0, edge, dtype=np.float32)
    return mix, *measure_levels(mix)


def measure_levels(mix: np.ndarray) -> tuple[float, float, float]:
    """Measure the supplied PCM values so rounded preview trim preserves peak headroom."""
    peak = max(float(np.max(np.abs(mix))), 1.0e-12)
    rms = max(float(np.sqrt(np.mean(np.square(mix, dtype=np.float64)))), 1.0e-12)
    peak_db = 20.0 * math.log10(peak)
    rms_db = 20.0 * math.log10(rms)
    audition_trim = min(max(-6.0, min(6.0, -20.0 - rms_db)), -6.0 - peak_db)
    return peak_db, rms_db, audition_trim


def scale_note(tonic: int, scale: tuple[int, ...], degree: int) -> int:
    """Resolve a scale degree so every part follows the advertised major/minor key."""
    octave, step = divmod(degree, len(scale))
    return tonic + octave * 12 + scale[step]


def tonal_context(index: int) -> tuple[int, tuple[int, ...], list[int]]:
    """Derive pitches from the same key labels published in the shelf metadata."""
    key = TONAL_KEYS[index]
    tonic = note_number(key.removesuffix("m") + ("1" if key == "Bb" else "2"))
    if tonic is None:
        raise ValueError(f"Invalid starter key: {key}")
    scale = (0, 2, 3, 5, 7, 8, 10) if key.endswith("m") else (0, 2, 4, 5, 7, 9, 11)
    progressions = ([0, 3, 4, 5], [0, 5, 3, 4], [0, 4, 3, 5], [0, 3, 5, 4])
    return tonic, scale, progressions[index % 4]


def bass_events(index: int, tonic: int, scale: tuple[int, ...], progression: list[int]) -> list:
    """Follow the shared chords; 04/06 have their own complete rhythmic phrases."""
    if index in (3, 5):
        return independent_bass_events(index, tonic, scale, progression)
    rhythms = ([0, 1.5, 2, 3], [0, 1, 2.5, 3.5], [0, .75, 2, 3.25], [0, 1.5, 2.75, 3.5])
    events = []
    for bar, degree in enumerate(progression):
        root = scale_note(tonic, scale, degree)
        for step, pos in enumerate(rhythms[index % 4]):
            events.append((bar * 4 + pos, .42 if step else .75,
                           root + (12 if step == 3 else 0), .54 + .04 * (step % 2)))
    return events


def plucked_events(index: int, tonic: int, scale: tuple[int, ...], progression: list[int]) -> list:
    """Use diatonic chord tones without changing the guitar/ukulele rhythmic shapes."""
    shape = [0, 2, 4, 7, 4, 2] if index % 2 == 0 else [0, 4, 7, 2, 4, 7]
    events = []
    for bar, degree in enumerate(progression):
        for step in range(8):
            note = scale_note(tonic + 24, scale, degree + shape[(step + index) % len(shape)])
            events.append((bar * 4 + step * .5, .38, note, .30 + .025 * (step % 3)))
    return events


def keys_events(index: int, tonic: int, scale: tuple[int, ...], progression: list[int]) -> list:
    """Voice shared chords; 04/06 use separate comping and melodic answers."""
    if index in (3, 5):
        return independent_keys_events(index, tonic, scale, progression)
    events = []
    for bar, degree in enumerate(progression):
        for tone in (0, 2, 4):
            note = scale_note(tonic + 24, scale, degree + tone)
            events.append((bar * 4, 3.65, note, .22))
        answer = scale_note(tonic + 36, scale, degree + (0, 1, 2, 4)[(bar + index) % 4])
        events.append((bar * 4 + 2.5, 1.0, answer, .24))
    return events


# These are authored musical motifs, not modulo variants of another part.
# Each bass tuple is (beat, duration, octave, velocity).
BASS_PHRASES = {
    3: ((0, .70, 0, .57), (1.25, .32, 0, .43), (1.75, .25, 1, .48),
        (2.5, .60, 0, .54), (3.5, .30, 1, .44)),
    5: ((0, 1.45, 0, .56), (2, .35, 1, .46), (2.75, .30, 0, .42),
        (3.25, .55, 0, .51)),
}

# Separate strum grooves, with actual rests and different rhythmic groupings.
# Entries are (beat, duration, upstroke). Chords follow the shared harmonic plan.
UKE_STRUMS = (
    ((0, .65, False), (1.5, .32, True), (2, .60, False), (3.5, .28, True)),
    ((0, .40, False), (.75, .22, True), (1.5, .36, False), (2.5, .40, True), (3.25, .32, False)),
    ((0, 1.25, False), (2, .50, False), (2.75, .22, True), (3.5, .30, True)),
    ((0, .28, False), (1, .28, False), (1.5, .20, True), (2.75, .35, True), (3.5, .24, False)),
    ((0, .70, False), (1.25, .35, True), (2.5, .45, False), (3.25, .32, True)),
    ((0, .32, False), (.5, .28, True), (1.75, .20, True), (2, .60, False), (3, .55, False)),
    ((0, 1.60, False), (2.25, .55, True), (3.25, .40, False)),
    ((0, .30, False), (.75, .30, True), (1.25, .30, False), (2, .30, False),
     (2.75, .30, True), (3.5, .30, False)),
)


def independent_bass_events(index: int, tonic: int, scale: tuple, progression: list) -> list:
    events = []
    for bar, degree in enumerate(progression):
        root = scale_note(tonic, scale, degree)
        for beat, length, octave, velocity in BASS_PHRASES[index]:
            events.append((bar * 4 + beat, length, root + octave * 12, velocity))
        if bar == 3 and index == 5:
            # Short octave pickup closes the sustained answer phrase.
            events[-1] = (15.25, .30, root, .51)
            events.append((15.75, .20, root + 12, .43))
    return events


def independent_keys_events(index: int, tonic: int, scale: tuple, progression: list) -> list:
    events = []
    comping = ((0, .8), (1.5, .35), (2.75, .55)) if index == 3 else ((0, 1.35), (3, .6))
    answers = ((3.5, .3, 2),) if index == 3 else ((1.75, .5, 4), (2.5, .35, 2))
    for bar, degree in enumerate(progression):
        for beat, length in comping:
            for tone in (0, 2, 4):
                note = scale_note(tonic + 24, scale, degree + tone)
                events.append((bar * 4 + beat, length, note, .22 if beat == 0 else .18))
        for beat, length, tone in answers:
            note = scale_note(tonic + 36, scale, degree + tone)
            events.append((bar * 4 + beat, length, note, .25))
    return events


def ukulele_events(index: int, tonic: int, scale: tuple, progression: list) -> list:
    """Strum complementary chord grooves instead of replaying the nylon arpeggios."""
    events = []
    for bar, degree in enumerate(progression):
        for beat, length, upstroke in UKE_STRUMS[index]:
            tones = (4, 2, 0) if upstroke else (0, 2, 4)
            strength = .14 if upstroke else .18
            if bar == 3 and beat >= 3:
                strength *= .85  # ease the last answer into the loop boundary
            for string, tone in enumerate(tones):
                note = scale_note(tonic + 24, scale, degree + tone)
                events.append((bar * 4 + beat + string * .012, length, note, strength))
    return events


def tonal_events(index: int, role: str) -> list[tuple[float, float, int, float]]:
    """Build compatible parts from one harmonic plan rather than independent semitone offsets."""
    tonic, scale, progression = tonal_context(index)
    renderers = {"bass": bass_events, "guitar": plucked_events,
                 "ukulele": ukulele_events, "keys": keys_events}
    return renderers[role](index, tonic, scale, progression)


def render_tonal(bank_key: str, role: str, index: int, bpm: float) -> tuple[np.ndarray, set[Path]]:
    sources = pitched_sources(BANKS[bank_key])
    mix = np.zeros(int(BEATS * 60.0 / bpm * RATE), dtype=np.float32)
    used: set[Path] = set()
    for event in tonal_events(index, role):
        add_note(mix, *event, sources, bpm, used)
    return mix, used


# Tom/ride interlocking accompaniments. No copied kick/snare/hat drum bed.
# Per row: tom onsets, ride onsets, closed-hat punctuation, in beats per bar.
PERCUSSION_MOTIFS = (
    ((0, 1.5, 2.5, 3.25), (.5, 2, 3.5), (1, 3)),
    ((0, .75, 2, 2.75), (1.5, 3.5), (.5, 1, 2.5, 3)),
    ((0, 1.25, 1.75, 3), (.5, 1.5, 2.5, 3.5), (2, 3.25)),
    ((.5, 2, 2.5, 3.5), (0, 1, 3), (.75, 1.75, 2.75)),
    ((0, 1, 2.5, 3.25, 3.5), (.75, 2, 3), (.5, 1.5, 2.75)),
    ((.25, .75, 1.5, 2.25, 3), (0, 1, 2, 3.5), (1.25, 2.75)),
    ((0, .5, 1.5, 2.75, 3.75), (1, 2.5), (.75, 2, 3.25)),
    ((0, .75, 1.75, 2.5, 3), (.25, 1.25, 2.75, 3.75), (.5, 1.5, 2, 3.5)),
)


def percussion_events(index: int) -> list:
    events = []
    for bar in range(4):
        for voice, beats in zip(("tom", "ride", "hat"), PERCUSSION_MOTIFS[index]):
            for beat in beats:
                gain = {"tom": .33, "ride": .15, "hat": .13}[voice]
                if voice == "tom" and beat in (0, 2):
                    gain *= 1.2
                events.append((bar * 4 + beat, voice, gain))
        if bar == 3:
            # A brief tom answer develops the four-bar phrase without a full kit.
            for beat in (3.25, 3.5, 3.75):
                if beat not in PERCUSSION_MOTIFS[index][0]:
                    events.append((bar * 4 + beat, "tom", .24))
    return sorted(events)


def render_percussion(index: int, bpm: float) -> tuple[np.ndarray, set[Path]]:
    sources = drum_sources(BANKS["drums"])
    mix = np.zeros(int(BEATS * 60.0 / bpm * RATE), dtype=np.float32)
    used: set[Path] = set()
    for beat, name, gain in percussion_events(index):
        path, sample = sources[name]
        used.add(path)
        start = int(beat * 60.0 / bpm * RATE)
        end = min(len(mix), start + len(sample))
        mix[start:end] += sample[:end - start] * gain
    return mix, used


def render_drums(index: int, bpm: float) -> tuple[np.ndarray, set[Path]]:
    if index >= 8:
        return render_percussion(index - 8, bpm)
    sources = drum_sources(BANKS["drums"])
    mix = np.zeros(int(BEATS * 60.0 / bpm * RATE), dtype=np.float32)
    used: set[Path] = set()
    kick_steps = [{0, 6, 8, 11}, {0, 3, 8, 10}, {0, 5, 8, 14}, {0, 7, 10, 13}][index % 4]
    for step in range(64):
        beat = step * .25
        hits: list[tuple[str, float]] = []
        local = step % 16
        if local in kick_steps: hits.append(("kick", .62))
        if local in {4, 12}: hits.append(("snare", .50))
        if local % (2 if index < 4 else 1) == 0: hits.append(("hat", .18 if local % 4 else .24))
        if index % 3 == 1 and local == 15: hits.append(("open", .20))
        if index >= 6 and local in {11, 14}: hits.append(("tom", .26))
        if index == 7 and local in {0, 8}: hits.append(("ride", .18))
        for name, gain in hits:
            path, sample = sources[name]
            used.add(path)
            start = int(beat * 60.0 / bpm * RATE)
            end = min(len(mix), start + len(sample))
            mix[start:end] += sample[:end - start] * gain
    return mix, used


def output_specs() -> list[tuple[str, str, str, int, float, str, str]]:
    tempos = [90.0, 96.0, 100.0, 110.0, 120.0, 124.0, 128.0, 140.0]
    specs = []
    groups = [
        ("drums", "Drums", "drums", "Pocket"),
        ("bass", "Bass", "bass", "Ground"),
        ("guitar", "Guitar/Strings", "guitar", "Nylon"),
        ("keys", "Keys", "keys", "Honky Keys"),
        ("ukulele", "Guitar/Strings", "ukulele", "Bright Uke"),
        ("drums", "Percussion", "drums", "Toms and Ride"),
    ]
    for bank, role, render_role, title in groups:
        for index, bpm in enumerate(tempos):
            key = "" if bank == "drums" else TONAL_KEYS[index]
            specs.append((bank, role, render_role, index, bpm, key, f"{title} {index + 1:02d}"))
    return specs


def prepare_staging() -> Path:
    """Keep current audio intact until every replacement has rendered successfully."""
    LOOPS.mkdir(parents=True, exist_ok=True)
    return Path(tempfile.mkdtemp(prefix=".f52-staging-", dir=LOOPS))


def load_catalogues() -> tuple[dict, dict, list[dict]]:
    index_path = LOOPS / "loops_index.json"
    provenance_path = ROOT / "assets" / "PROVENANCE.json"
    index = json.loads(index_path.read_text(encoding="utf-8"))
    provenance = json.loads(provenance_path.read_text(encoding="utf-8"))
    old = [row for row in index["loops"] if not row.get("starter_pack")]
    return index, provenance, old

def render_spec(spec: tuple, staging: Path) -> tuple[dict, dict, dict]:
    bank_key, role, render_role, variant, bpm, key, title = spec
    sequence = variant + (8 if role == "Percussion" else 0)
    mix, used = (render_drums(sequence, bpm) if bank_key == "drums"
                 else render_tonal(bank_key, render_role, variant, bpm))
    mix, peak_db, rms_db, audition_trim = finish(mix)
    safe = re.sub(r"[^A-Za-z0-9]+", "_", title).strip("_")
    key_token = key.replace("#", "s") if key else "Unpitched"
    filename = f"Starter_{safe}_{int(bpm)}BPM_{key_token}.wav"
    destination = staging / filename
    pcm = np.round(np.clip(mix, -1, 1) * 32767).astype(np.int16)
    wavfile.write(destination, RATE, pcm)
    peak_db, rms_db, audition_trim = measure_levels(pcm.astype(np.float64) / 32768.0)
    sources = [{"path": str(path.relative_to(ROOT)).replace("\\", "/"), "sha256": sha256(path)}
               for path in sorted(used)]
    return loop_row(filename, title, role, variant, bpm, key, audition_trim, peak_db, rms_db), \
        provenance_row(filename, bank_key, destination, sources), \
        manifest_row(filename, bank_key, role, bpm, key, destination, mix, sources,
                     peak_db, rms_db, audition_trim)


def loop_row(filename: str, title: str, role: str, variant: int, bpm: float,
             key: str, trim: float, peak: float, rms: float) -> dict:
    return {"filename": filename, "name": title, "bpm": bpm,
            "bpm_confidence": "authored_exact", "key": key,
            "key_confidence": "unpitched" if not key else "authored_exact",
            "mode": "" if not key else "minor" if key.endswith("m") else "major",
            "genre": "Starter", "instrument": role, "duration_beats": BEATS,
            "pickup_beats": 0.0, "tail_beats": 0.0, "audition_trim_db": round(trim, 6),
            "starter_pack": True, "placeholder": False, "source_category": "SAMPLED",
            "tags": [role.lower(), "starter", "sample-based", f"variant-{variant + 1}"],
            "audition_rms_dbfs": round(rms, 6), "audition_peak_dbfs": round(peak, 6),
            "audition_reference": "Native phrase; -20 dBFS RMS target / -6 dBFS peak ceiling. Prepared preview remeasures.",
            # An unpitched part (drums, percussion) must never follow a song
            # transposition: without this flag a +2 change re-pitches the kit.
            "fixed_pitch": not key}


def provenance_row(filename: str, bank_key: str, destination: Path,
                   source_rows: list[dict]) -> dict:
    bank = BANKS[bank_key]
    return {
            "generator": "tool", "generated": True, "synthesised": False,
            "content_class": "sample_based_arrangement", "tool": "tools/f52_content/build_starter_pack.py",
            "tool_version": "F52 independent-arrangement repair", "source": f"Tocco-authored phrase rendered from {bank.origin}; not a newly recorded human performance.",
            "creator": "Tocco project arrangement; source bank credits retained", "source_bank": bank.name,
            "source_creator": bank.creator,
            "source_url": bank.source_url, "url": bank.source_url, "license": bank.licence, "date_generated": BUILD_DATE,
            "date_retrieved": SOURCE_RETRIEVAL_DATE, "result_sha256": sha256(destination), "source_files": source_rows,
        }


def manifest_row(filename: str, bank_key: str, role: str, bpm: float, key: str,
                 destination: Path, mix: np.ndarray, sources: list[dict],
                 peak: float, rms: float, trim: float) -> dict:
    bank = BANKS[bank_key]
    return {"filename": filename, "sha256": sha256(destination), "bytes": destination.stat().st_size,
            "sample_rate": RATE, "channels": 1, "frames": len(mix), "duration_beats": BEATS,
            "role": role, "bpm": bpm, "key": key, "content_class": "sample_based_arrangement",
            "source_bank": bank.name, "source_creator": bank.creator,
            "source_url": bank.source_url, "license": bank.licence,
            "source_files": sources, "peak_dbfs": round(peak, 3), "rms_dbfs": round(rms, 3),
            "audition_trim_db": round(trim, 6), "pickup_beats": 0.0, "tail_beats": 0.0}


def publish(staging: Path, index: dict, provenance: dict, old: list[dict],
            new_rows: list[dict], manifest_rows: list[dict]) -> None:
    for staged in staging.glob("*.wav"):
        staged.replace(LOOPS / staged.name)
    staging.rmdir()
    index["loops"] = new_rows + old
    index["starter_pack"] = {"schema_version": 1, "count": len(new_rows),
                             "generated": BUILD_DATE, "diagnostic_fixtures_follow": True}
    (LOOPS / "loops_index.json").write_text(json.dumps(index, indent=2) + "\n", encoding="utf-8")
    (ROOT / "assets" / "PROVENANCE.json").write_text(
        json.dumps(provenance, indent=2) + "\n", encoding="utf-8")
    manifest = {"schema_version": 1, "pack_id": "tocco-starter-1", "generated": BUILD_DATE,
                "audition_reference": "Native full phrase: -20 dBFS RMS target, +/-6 dB correction capped for -6 dBFS peak headroom; prepared preview remeasures; source media unchanged",
                "inserted_media_peak_ceiling_dbfs": -6.0, "loops": manifest_rows}
    (LOOPS / "STARTER_PACK.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")


def main() -> int:
    staging = prepare_staging()
    index, provenance, old = load_catalogues()
    provenance["loops"] = {name: row for name, row in provenance["loops"].items()
                           if not name.startswith("Starter_")}
    rendered = [render_spec(spec, staging) for spec in output_specs()]
    new_rows = [row[0] for row in rendered]
    for loop, record, _manifest in rendered:
        provenance["loops"][loop["filename"]] = record
    manifest_rows = [row[2] for row in rendered]
    publish(staging, index, provenance, old, new_rows, manifest_rows)

    print(f"F52 starter pack: {len(new_rows)} loops, {sum(row['bytes'] for row in manifest_rows)} bytes")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
