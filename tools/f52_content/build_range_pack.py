"""F66 original arranged phrases, using F52's existing sample renderer/lineage.

Eight collections, each six rhythmic sentences x four harmonic/answer forms.
The normalized event score is retained: tempo/key/encoding never establish
independence. Existing starter audio is never rewritten. No human performance
or listening approval is implied by generated arrangements.
"""
from __future__ import annotations

import hashlib
import json
from pathlib import Path

import numpy as np
from scipy.io import wavfile

import build_starter_pack as base

COLLECTIONS = (
    ("Pocket Workshop", "Drums", "drums", 84),
    ("Finger Conversations", "Bass", "bass", 84),
    ("Wooden Room", "Guitar/Strings", "guitar", 84),
    ("Piano Stories", "Keys", "keys", 84),
    ("Small Strings", "Melody", "ukulele", 84),
    ("Night Pulse", "Bass", "pulse", 96),
    ("Glass Steps", "Melody", "glass", 96),
    ("Air and Space", "Texture", "air", 72),
)
RHYTHMS = ((0, 1.5, 2.5), (0, .75, 2, 3.5), (0, 1, 2.75),
           (0, .5, 1.75, 3), (0, 1.25, 2.5, 3.25), (0, .75, 1.5, 2.25, 3.5))
PROGRESSIONS = ((0, 3, 4, 0), (0, 5, 3, 4), (0, 4, 5, 3), (0, 2, 3, 4))
for label, folder, name, creator in (
    ("pulse", "synth_lead", "Synth Bass & Lead (Surge)", "Elf of Happy and Love; Roberto / FreePats"),
    ("glass", "fm_piano", "FM Piano (Hexter)", "Roberto / FreePats"),
    ("air", "synth_pad", "Synth Pad Choir (ZynAddSubFX)", "Elf of Happy and Love; Roberto / FreePats"),
):
    base.BANKS[label] = base.Bank(name, base.SOUNDS / folder / "samples", creator,
                                 "https://freepats.zenvoid.org/", "CC0-1.0",
                                 "recorded software-synthesizer samples (see bundled README/license)")


def events_for(kind: str, variant: int) -> list:
    """Write four-bar questions/answers in scale degrees, independent of key."""
    rhythm, form = variant // 4, variant % 4
    events = []
    for bar, degree in enumerate(PROGRESSIONS[form]):
        for step, onset in enumerate(RHYTHMS[rhythm]):
            if kind == "drums":
                events.append((bar * 4 + onset, .2, "kick", .57 if step == 0 else .4))
            else:
                notes = ([degree, degree + 4, degree + 8] if kind == "air" else
                         [degree - 7, degree + 4, degree + 9] if kind == "guitar" else
                         [degree, degree + 2, degree + 4] if kind == "keys"
                         else [degree + ((step + bar + form) % 3) * (2 if kind in ("glass", "ukulele") else 4)])
                if kind == "pulse": notes = [degree + (step % 2) * 7 + (2 if bar == 3 else 0)]
                if kind == "glass": notes = [degree + (0, 4, 2, 6, 7, 3)[(step + bar) % 6]]
                for voice, note in enumerate(notes):
                    offset = (.2 * voice if step % 2 else .1 * voice) if kind == "guitar" else 0
                    duration = 1.7 if kind == "air" else .6 if kind in ("bass", "pulse") else .9
                    events.append((bar * 4 + onset + offset, duration, note, .4 if step else .55))
        if kind == "drums":
            for onset in (1, 3):
                events.append((bar * 4 + onset, .25, "snare", .48))
            for step in range(8):
                events.append((bar * 4 + step * .5, .12, "hat", .17 if step % 2 else .22))
            # Four distinct answers, not gain/tempo variants of the same pattern.
            for step in range(form + 1):
                events.append((bar * 4 + 3 + step / (form + 1), .2, "tom" if bar == 3 else "open", .2))
    return sorted(events)


def synth_note(kind: str, midi: int, frames: int) -> np.ndarray:
    """Original bounded subtractive/additive voices; never mislabeled sampled."""
    t = np.arange(frames, dtype=np.float64) / base.RATE
    f = 440 * 2 ** ((midi - 69) / 12)
    if kind == "pulse":
        signal = sum(np.sin(2 * np.pi * f * h * t) / h ** 1.5 for h in (1, 2, 3, 5, 7))
        envelope = np.exp(-t * 4)
    elif kind == "glass":
        signal = np.sin(2 * np.pi * f * t) + .3 * np.sin(2 * np.pi * f * 3 * t)
        envelope = np.exp(-t * 3)
    else:
        signal = sum(np.sin(2 * np.pi * f * h * t) / h ** 2 for h in (1, 2, 3, 4))
        envelope = np.minimum(t / .15, 1) * np.exp(-t * .35)
    edge = min(441, frames)
    envelope[:edge] *= np.linspace(0, 1, edge)
    envelope[-edge:] *= np.linspace(1, 0, edge)
    return (signal * envelope * .35).astype(np.float32)


def render(kind: str, events: list, bpm: float, sources: dict) -> tuple:
    """Render actual source notes; retain every dependency used by the phrase."""
    mix = np.zeros(round(16 * 60 / bpm * base.RATE), dtype=np.float32)
    used = set()
    for beat, duration, degree, gain in events:
        if kind == "drums":
            path, note = sources[degree]
            used.add(path)
        else:
            octave = 36 if kind in ("bass", "pulse") else 60 if kind in ("ukulele", "glass") else 48
            midi = base.scale_note(octave, (0, 2, 4, 5, 7, 9, 11), degree)
            if sources:
                base.add_note(mix, beat, duration, midi, gain, sources, bpm, used)
                continue
            note = synth_note(kind, midi, round(duration * 60 / bpm * base.RATE))
        start = round(beat * 60 / bpm * base.RATE)
        count = min(len(note), len(mix) - start)
        mix[start:start + count] += note[:count] * gain
    return base.finish(mix)[0], used


def write_phrase(staging: Path, collection: tuple, variant: int, sources: dict) -> tuple:
    title, role, kind, tempo = collection
    bpm = tempo + (variant // 4) * (7 if kind in ("pulse", "glass") else 5)
    events = events_for(kind, variant)
    mix, used = render(kind, events, bpm, sources)
    filename = f"Range_{title.replace(' ', '_')}_{variant + 1:02d}_{bpm}BPM_{'Unpitched' if kind == 'drums' else 'C'}.wav"
    path = staging / filename
    pcm = np.round(np.clip(mix, -1, 1) * 32767).astype(np.int16)
    wavfile.write(path, base.RATE, pcm)
    peak, rms, trim = base.measure_levels(pcm.astype(np.float64) / 32768)
    lineage = [{"path": p.relative_to(base.ROOT).as_posix(), "sha256": base.sha256(p)} for p in sorted(used)]
    key = "" if kind == "drums" else "C"
    row = base.loop_row(filename, f"{title} {variant + 1:02d}", role, variant, bpm, key, trim, peak, rms)
    row.update(starter_pack=False, range_pack=True, genre=title, collection=title,
               meter="4/4", downbeat_seconds=0, duration_seconds=len(pcm) / base.RATE,
               free_time=False, fixed_pitch=kind == "drums", author="Tocco / Codex",
               tags=[title.lower(), role.lower(), "f66", "sample-based" if sources else "synthesised"],
               source_category="SAMPLED" if sources else "SYNTH")
    if sources:
        provenance = base.provenance_row(filename, kind, path, lineage)
    else:
        provenance = dict(generator="tool", generated=True, synthesised=True,
                          content_class="synthesised_arrangement", source="Original Tocco oscillator arrangement; no recorded performer.",
                          creator="Tocco / Codex", license="CC0-1.0", source_files=[])
    provenance.update(tool="tools/f52_content/build_range_pack.py", tool_version="F66-1",
                      date_generated="2026-10-16", result_sha256=base.sha256(path))
    row["license"] = provenance["license"]
    score = json.dumps(events, separators=(",", ":"))
    manifest = dict(row, sha256=base.sha256(path), bytes=path.stat().st_size,
                    frames=len(pcm), sample_rate=base.RATE, channels=1,
                    pattern_sha256=hashlib.sha256(score.encode()).hexdigest(),
                    events=events, source_files=lineage, provenance=provenance)
    return row, provenance, manifest


def main() -> None:
    """Build in staging, reject duplicates, then publish with full audit records."""
    staging = base.prepare_staging()
    rendered = []
    for collection in COLLECTIONS:
        kind = collection[2]
        sources = (base.drum_sources(base.BANKS[kind]) if kind == "drums" else
                   base.pitched_sources(base.BANKS[kind]) if kind in base.BANKS else {})
        rows = [write_phrase(staging, collection, variant, sources) for variant in range(24)]
        assert len({r[2]["pattern_sha256"] for r in rows}) == 24
        rendered.extend(rows)
        print(f"Rendered {collection[0]}: 24 unique event patterns", flush=True)
    assert len({r[2]["sha256"] for r in rendered}) == 192
    index, provenance, _ = base.load_catalogues()
    index["loops"] = [r for r in index["loops"] if not r.get("range_pack")] + [r[0] for r in rendered]
    for row, prov, _ in rendered:
        provenance["loops"][row["filename"]] = prov
    for path in staging.glob("*.wav"):
        path.replace(base.LOOPS / path.name)
    staging.rmdir()
    for path, data in ((base.LOOPS / "loops_index.json", index),
                       (base.ROOT / "assets/PROVENANCE.json", provenance),
                       (base.LOOPS / "RANGE_PACK.json", dict(schema=1, version="1.0.0", loops=[r[2] for r in rendered]))):
        pending = path.with_suffix(".json.pending")
        pending.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
        pending.replace(path)
    print("F66: 192 new arrangements; existing starter media preserved")


if __name__ == "__main__":
    main()
