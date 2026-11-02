#!/usr/bin/env python3
"""
F64 corpus check (plan item 3) -- turn the corpus report's loudness readings into
one level trim per patch, so the shelf's instruments arrive at a similar loudness.

HOW IT FITS
-----------
tests/unit/test_f64_stage1_the_corpus_check.cpp "[.f64-corpus]" plays every
shipped patch through Tocco's real player and writes corpus_report.json. For each
patch it records how loud a max-velocity four-note chord in the middle of its
range is (K-weighted, loudest 400 ms -- roughly how loud an ear finds it), the
chord's peak, and the trim that was already applied when it was measured.

The policy (the same sentence is written into the catalogue):
  * target = the MEDIAN loudness of all patches as they were before any trim (set
    once, kept in patch_trims.json), so the shelf moves as little as possible;
  * trim moves each patch to the target, limited to -12..+12 dB;
  * never so much that the chord's peak goes above -3 dBFS (no clipping, and the
    October 3 headroom repair is kept: trims only ever spend headroom that is there);
  * rounded to 0.5 dB; a step under 0.5 dB is not taken.
Each run STEPS every patch toward the target from where it really measured (see
trim_for); rerun the corpus check and this until it reports 0 changed.

Side effects: writes tools/f64_content/patch_trims.json (the record: per preset
file, its raw loudness and peak, the target and the trim) and sets ONLY the field
"insertion_trim_db" in each measured assets/presets/*.json (generated and
hand-made alike). Writes beside and swaps in. Refuses, writing nothing, if the
report is missing a preset or holds a refusal.

Usage:  python tools/f64_content/apply_corpus_trims.py [--dry-run]
"""
import json
import os
import statistics
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
PRESETS = os.path.join(REPO, "assets", "presets")
REPORT = os.path.join(HERE, "corpus_report.json")
TRIMS = os.path.join(HERE, "patch_trims.json")
# -3 dBFS, not -1: the October 3 headroom repair left the loudest bundled chord at about
# -2.4 dBFS; a -1 dBFS ceiling spent that margin, so two trimmed tracks together could clip
# (independent review finding 3, 2026-10-13).
LIMIT_DB, PEAK_CEILING_DB, STEP_DB = 12.0, -3.0, 0.5
POLICY = ("Measured by the corpus check (tests/unit/test_f64_stage1_the_corpus_check.cpp "
          "[.f64-corpus]): a max-velocity mid-register four-note chord at the default track "
          "(0 dB) and master, loudness K-weighted over its loudest 400 ms. Trim = the shelf's "
          "median loudness minus the patch's, limited to +-12 dB and to whatever keeps the "
          "chord's peak at or under -3 dBFS (the Oct 3 headroom); rounded to 0.5 dB, never upward past that. Stored in the patch "
          "(insertion_trim_db), applied where the instrument meets its effects; the recordings "
          "are untouched. Computed by tools/f64_content/apply_corpus_trims.py.")


def write_json(path, doc, indent=4):
    """Write beside, then swap in, so an error never leaves a half-written file."""
    with open(path + ".tmp", "w", encoding="utf-8", newline="\n") as fh:
        json.dump(doc, fh, indent=indent)
        fh.write("\n")
    os.replace(path + ".tmp", path)


def measured_rows(report):
    """{preset stem: (trim in force, loudness, peak, clipped samples)} as measured."""
    return {row["file"][:-5]: (float(row.get("trim_db_applied", 0.0)), row["chord_loudness_db"],
                               row["chord_peak_db"], int(row.get("chord_clipped_samples", 0)))
            for row in report["patches"]}


def trim_for(applied, loudness, peak, clipped, target):
    """The policy above, for one patch, as a STEP from the trim in force when measured.
    Why a step and not a formula: the trim goes in BEFORE the patch's effects, and a
    compressor or a distortion does not pass a level change through one-for-one
    (measured 2026-10-13: one pass left 13 patches off target). So each run moves
    every patch toward the target from where it really landed; two or three runs
    converge, and a run that would change nothing proves it. A clipped peak reads
    0 dBFS whatever the true overshoot, so a clipping patch steps down by 6 dB more."""
    step = target - loudness
    headroom = PEAK_CEILING_DB - peak - (6.0 if clipped else 0.0)
    trim = max(-LIMIT_DB, min(LIMIT_DB, applied + min(step, headroom)))
    if abs(trim - applied) < STEP_DB and peak <= PEAK_CEILING_DB:
        return applied   # close enough: leave it, so the run can settle
    trim = round(trim / STEP_DB) * STEP_DB
    # Rounding may never carry the peak over the ceiling (four patches sat just above
    # -1 dBFS by rounding up -- review finding 4): step down until it is under.
    while peak + (trim - applied) > PEAK_CEILING_DB + 1e-9 and trim > -LIMIT_DB:
        trim -= STEP_DB
    return 0.0 if abs(trim) < STEP_DB else trim


def first_target(rows):
    """The target is set ONCE -- the median loudness of the shelf as it was before any
    trim (the first run) -- and kept in patch_trims.json, so later runs aim at the
    same level instead of chasing a median that their own trims have moved."""
    if os.path.exists(TRIMS):
        with open(TRIMS, encoding="utf-8") as fh:
            return float(json.load(fh)["target_loudness_db"])
    if any(r[0] != 0.0 for r in rows.values()):
        raise SystemExit("REFUSED: trims are already in the presets but patch_trims.json is gone, "
                         "so the original target cannot be known. Restore it from git.")
    return statistics.median(r[1] for r in rows.values())


def problems(report, rows):
    """Reasons to write nothing: a preset the report lacks, or a patch that was refused."""
    found = [f"{r['file']}: {d}" for r in report["patches"] for d in r["defects"] if d.startswith(("refused", "render failed"))]
    for f in sorted(os.listdir(PRESETS)):
        with open(os.path.join(PRESETS, f), encoding="utf-8") as fh:
            if f.endswith(".json") and json.load(fh).get("type") != "vst" and f[:-5] not in rows:
                found.append(f"{f}: not in the corpus report -- rerun [.f64-corpus]")
    return found


def main():
    dry = "--dry-run" in sys.argv
    with open(REPORT, encoding="utf-8") as fh:
        report = json.load(fh)
    rows = measured_rows(report)
    refusals = problems(report, rows)
    if refusals:
        print("REFUSED, nothing written:\n  " + "\n  ".join(refusals))
        return 1
    target = first_target(rows)
    trims = {stem: trim_for(*rows[stem], target) for stem in rows}
    record = {"schema": "tocco.f64.patch_trims/1", "policy": POLICY, "target_loudness_db": round(target, 2),
              "report_generated_at": report.get("generated_at"),
              "patches": {stem: {"measured_loudness_db": round(rows[stem][1], 2), "measured_peak_db": round(rows[stem][2], 2),
                                 "measured_with_trim_db": rows[stem][0], "insertion_trim_db": trims[stem]}
                          for stem in sorted(trims)}}
    changed = 0
    for stem, trim in sorted(trims.items()):
        path = os.path.join(PRESETS, stem + ".json")
        with open(path, encoding="utf-8") as fh:
            doc = json.load(fh)
        if doc.get("insertion_trim_db", 0.0) != trim:
            changed += 1
            doc["insertion_trim_db"] = trim
            if not dry:
                write_json(path, doc)
    if not dry:
        write_json(TRIMS, record, indent=2)
    spread = [r[1] for r in rows.values()]
    print(f"target {target:.1f} dB; measured spread {min(spread):.1f}..{max(spread):.1f}; "
          f"trims {min(trims.values()):+.1f}..{max(trims.values()):+.1f} dB; {changed} preset(s) changed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
