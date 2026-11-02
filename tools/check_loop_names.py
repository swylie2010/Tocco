#!/usr/bin/env python3
"""
check_loop_names.py -- F31c sitting 3. Is the name on the loop true?

WHY THIS EXISTS
---------------
`Pop_Piano_90BPM_F.wav` says it is 90 BPM and in F. Nothing checked either claim:
the tempo and key in `loops_index.json` were written by the same generator that
wrote the audio, so the index and the file agreed because they came from the same
sentence, not because anybody measured anything.

WHAT IT MEASURES WITH, AND WHY NOT ITS OWN
------------------------------------------
F42's `tools/library_survey/measure.py`, unchanged: envelope-autocorrelation tempo
and a Krumhansl-Schmuckler key over a chromagram. A third implementation of tempo
detection in this repository would be a defect, not a deliverable -- R23 sitting 2
found the C++ and Python confidence formulas had already drifted apart once.

THE RULES, AND WHERE THE NUMBERS LIVE
-------------------------------------
`assets/loop_detector_thresholds.json`, under "name_check". Nothing here holds a
copy. The derivation of each number, written before the pack was measured, is in
docs/superpowers/specs/notes/2026-09-02-f31c-sitting3-notes.md SS0.

  * tempo: accepted at the declared value, twice it, or half it, within tolerance.
    The factor of two is the classic autocorrelation error -- F42's survey reports
    181.8 BPM for a file declared at 90 -- and a comparison that ignores it either
    rejects every correct file or accepts every wrong one.
  * key: accepted at the declared root or its relative major/minor. A chromagram
    tells a key from its relative only by the weighting of twelve pitch classes
    that are otherwise identical.
  * percussion declares no key, and is skipped by the index's `key: null` flag
    rather than by looking for "Drums" in a filename.
  * a file that cannot be read is a REFUSAL. measure.load_audio_data returns two
    seconds of silence for an unreadable file and estimate_tempo returns
    (120.0, 0.0) for silence, so a checker that trusted it would report every
    broken file as a confident 120 BPM.

Every refusal names the file and BOTH numbers. "Pop_Piano_90BPM_F.wav: declared
90 BPM, measured 72.4 BPM" is the spec's own wording, and it is a build failure --
never a warning, never a silent pass.

USAGE
-----
    python tools/check_loop_names.py                 # assets/loops
    python tools/check_loop_names.py --loops DIR     # one pack, for fixtures
    python tools/check_loop_names.py --json
"""

from __future__ import annotations

import argparse
import json
import os
import sys
import wave
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[1]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from tools.library_survey import measure  # noqa: E402

THRESHOLDS_PATH = REPO_ROOT / "assets" / "loop_detector_thresholds.json"

# The index writes flats; the chromagram names sharps. Normalising here rather than
# in either of them keeps one spelling of a pitch class in the comparison.
ENHARMONIC = {"AB": "G#", "BB": "A#", "DB": "C#", "EB": "D#", "GB": "F#", "CB": "B", "FB": "E"}


def load_rules(path: Path = THRESHOLDS_PATH) -> dict:
    """The declared numbers. Raises rather than defaulting: a checker that invents
    its own tolerance when the file is missing is a second definition of it."""
    with open(path, "r", encoding="utf-8") as handle:
        doc = json.load(handle)
    rules = doc.get("name_check")
    if not rules:
        raise ValueError(f"{path}: no 'name_check' section")
    for key in ("tempo_tolerance_fraction", "tempo_factors", "allow_relative_key"):
        if key not in rules:
            raise ValueError(f"{path}: name_check is missing '{key}'")
    return rules


def normalise_root(declared: str):
    """`Am` -> ('A', 'minor'); `Fsm` / `F#m` -> ('F#', 'minor'); `Ab` -> ('G#', 'major').

    Returns (root, mode) or None when the string names no root.
    """
    if not declared:
        return None
    text = declared.strip().replace("s", "#") if declared.endswith(("sm", "s")) else declared.strip()
    mode = "minor" if text.endswith("m") else "major"
    root = text[:-1] if mode == "minor" else text
    root = root.strip()
    if not root:
        return None
    upper = root.upper()
    root = ENHARMONIC.get(upper, root[0].upper() + root[1:])
    return (root, mode) if root in measure.KEY_NAMES else None


def relative_root(root: str, mode: str) -> str:
    """The relative major of a minor key, or the relative minor of a major one."""
    index = measure.KEY_NAMES.index(root)
    step = 3 if mode == "minor" else -3
    return measure.KEY_NAMES[(index + step) % 12]


def tempo_pinned_at_search_edge(measured):
    """True when the estimator returned the boundary of its own search window.

    estimate_tempo searches lags between 60 and 200 BPM and returns the strongest.
    A signal with no beat in it -- the pad loops are one slow swell over the whole
    file -- has no peak, so the search returns its ceiling. Every pad in this pack
    reads exactly 200.0 BPM whatever its name says, which is the search hitting the
    wall rather than a tempo anybody measured. Reporting it as "declared 110,
    measured 200" would be writing a number nobody read.
    """
    return (abs(measured - measure.TEMPO_SEARCH_MAX_BPM) < 1e-6
            or abs(measured - measure.TEMPO_SEARCH_MIN_BPM) < 1e-6)


def tempo_verdict(declared, measured, rules):
    """Returns (ok, detail). `detail` always carries both numbers.

    The accepted factors are tried FIRST and the boundary wording only ever replaces
    a failure message. A first attempt put the boundary test in front, and it turned
    nine correctly-named loops into failures: a loop declared 100 BPM measuring 200
    is the octave rule working, and 200 is also the search ceiling. The two cases are
    indistinguishable from the returned number alone.

    Stated limitation, since it cannot be fixed here: for a loop declared at exactly
    100, 200, 60 or 30 BPM, a non-measurement pinned at the boundary is accepted as a
    correct octave. Separating them needs an estimator that reports it hit its own
    wall, which is F42's business.
    """
    tolerance = float(rules["tempo_tolerance_fraction"])
    for factor in rules["tempo_factors"]:
        target = declared * float(factor)
        if target <= 0:
            continue
        if abs(measured - target) <= target * tolerance:
            relation = "" if float(factor) == 1.0 else f" (x{factor:g}, the octave rule)"
            return True, (f"declared {declared:g} BPM, measured {measured:g} BPM{relation}")

    if tempo_pinned_at_search_edge(measured):
        return False, (f"declared {declared:g} BPM, and NO tempo was measured: the estimator "
                       f"searches {measure.TEMPO_SEARCH_MIN_BPM:g}-{measure.TEMPO_SEARCH_MAX_BPM:g} "
                       f"BPM and returned {measured:g}, its own boundary. A loop with no onsets "
                       f"has no tempo to find")

    tried = ", ".join(f"{declared * float(f):g}" for f in rules["tempo_factors"])
    return False, (f"declared {declared:g} BPM, measured {measured:g} BPM; "
                   f"within {tolerance * 100:g}% of none of {tried}")


def key_verdict(declared, measured_root, measured_mode, rules):
    parsed = normalise_root(declared)
    if parsed is None:
        return False, f"declared key {declared!r}, which names no root this checker knows"
    root, mode = parsed
    if measured_root == root:
        return True, f"declared key {root}{'m' if mode == 'minor' else ''}, measured {measured_root} {measured_mode}"
    if rules.get("allow_relative_key") and measured_root == relative_root(root, mode):
        return True, (f"declared key {root}{'m' if mode == 'minor' else ''}, measured "
                      f"{measured_root} {measured_mode} (its relative; a chromagram cannot "
                      f"separate the two)")
    return False, (f"declared key {root}{'m' if mode == 'minor' else ''}, measured "
                   f"{measured_root} {measured_mode}")


def readable(path: Path):
    """True when the file really opens as a WAV. measure.load_audio_data hands back
    silence for anything it cannot read, and silence measures as a confident-looking
    120 BPM."""
    try:
        with wave.open(str(path), "rb") as handle:
            return handle.getnframes() > 0 and handle.getframerate() > 0
    except Exception:
        return False


def check_pack(loops_dir: Path, rules: dict):
    """Returns (rows, refusals). One row per index entry, in index order."""
    index_path = loops_dir / "loops_index.json"
    if not index_path.exists():
        return [], [f"{loops_dir}: no loops_index.json"]

    with open(index_path, "r", encoding="utf-8") as handle:
        entries = json.load(handle).get("loops") or []

    rows, refusals = [], []
    for entry in entries:
        name = entry.get("filename")
        if not name:
            refusals.append("an index row has no 'filename'")
            continue
        path = loops_dir / name
        row = {"file": name, "declared_bpm": entry.get("bpm"), "declared_key": entry.get("key")}

        if not path.exists():
            refusals.append(f"{name}: listed in the index, but there is no such file")
            rows.append(row)
            continue
        if not readable(path):
            refusals.append(f"{name}: cannot be read as a WAV, so neither its tempo nor its "
                            "key was measured")
            rows.append(row)
            continue

        audio, sample_rate = measure.load_audio_data(path)
        bpm, bpm_confidence, _ = measure.estimate_tempo(audio, sample_rate)
        root, mode, key_confidence, _ = measure.estimate_key_and_mode(audio, sample_rate)
        row.update(measured_bpm=bpm, bpm_confidence=bpm_confidence,
                   measured_key=root, measured_mode=mode, key_confidence=key_confidence)

        declared_bpm = row["declared_bpm"]
        if declared_bpm:
            ok, detail = tempo_verdict(float(declared_bpm), float(bpm), rules)
            row["tempo"] = detail
            if not ok:
                refusals.append(f"{name}: {detail}")

        declared_key = row["declared_key"]
        if declared_key:                      # percussion declares None, and is skipped
            ok, detail = key_verdict(str(declared_key), root, mode, rules)
            row["key"] = detail
            if not ok:
                refusals.append(f"{name}: {detail}")
        else:
            row["key"] = "declares no key (percussion)"

        rows.append(row)
    return rows, refusals


def main(argv) -> int:
    parser = argparse.ArgumentParser(description="Check that a loop's name matches its audio.")
    parser.add_argument("--loops", default=str(REPO_ROOT / "assets" / "loops"))
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args(argv[1:])

    try:
        rules = load_rules()
    except Exception as exc:
        print(f"[check_loop_names] FAILED: cannot read the name-check rules: {exc}")
        return 1

    rows, refusals = check_pack(Path(args.loops), rules)

    if args.json:
        print(json.dumps({"rows": rows, "refusals": refusals}, indent=2))
        return 1 if refusals else 0

    if refusals:
        print(f"[check_loop_names] FAILED: {len(refusals)} loop(s) do not match their names:")
        for refusal in refusals:
            print(f"  - {refusal}")
        return 1

    keyed = sum(1 for row in rows if row.get("declared_key"))
    percussion = len(rows) - keyed
    print(f"[check_loop_names] SUCCESS: {len(rows)} loop(s) measured. Every declared tempo "
          f"matches the audio within {float(rules['tempo_tolerance_fraction']) * 100:g}% "
          f"(or an octave of it), and every one of the {keyed} that declares a key is in it "
          f"(or its relative). {percussion} declare no key (percussion) and were not "
          f"key-checked.")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
