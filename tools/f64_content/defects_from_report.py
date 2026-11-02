#!/usr/bin/env python3
"""
F64: the recorded-defect list, written FROM corpus_report.json -- never typed by hand.
(A hand-written list drifted from the report twice; independent re-review finding 2.)

Prints a Markdown section: every non-tuning defect sentence exactly as the corpus check
wrote it, then the patches whose recordings measure out of tune on suitable notes with
their worst reading. Paste-free use: notes §5 is replaced by this output, between the
markers "<!-- defects-from-report:start -->" and "<!-- defects-from-report:end -->".

Usage:  python tools/f64_content/defects_from_report.py [notes.md to update in place]
"""
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
START, END = "<!-- defects-from-report:start -->", "<!-- defects-from-report:end -->"


def section(report):
    lines = [START, f"Generated from `tools/f64_content/corpus_report.json` ({report.get('generated_at')}) "
                    "by `tools/f64_content/defects_from_report.py`.", ""]
    other, tuning = [], []
    for p in report["patches"]:
        tunes = [d for d in p["defects"] if ": out of tune by " in d]
        other += [f"* {p['name']} — {d}" for d in p["defects"] if d not in tunes]
        if tunes:
            worst = max(tunes, key=lambda d: abs(float(re.search(r"by (-?[\d.]+) cents", d).group(1))))
            tuning.append(f"{p['name']} (worst: {worst})")
    lines += ["**Not tuning** (each sentence as the check wrote it):", ""] + (other or ["* none"]) + [""]
    lines += [f"**Recording tuning, {len(tuning)} patches** (suitable notes > 5 cents; not retuned — see below):", ""]
    lines += [f"* {t}" for t in tuning] + ["", END]
    return "\n".join(lines)


def main():
    with open(os.path.join(HERE, "corpus_report.json"), encoding="utf-8") as fh:
        text = section(json.load(fh))
    if len(sys.argv) < 2:
        print(text)
        return 0
    with open(sys.argv[1], encoding="utf-8") as fh:
        notes = fh.read()
    if START not in notes or END not in notes:
        print(f"REFUSED: {sys.argv[1]} has no {START} ... {END} markers")
        return 1
    notes = notes[:notes.index(START)] + text + notes[notes.index(END) + len(END):]
    with open(sys.argv[1] + ".tmp", "w", encoding="utf-8", newline="\n") as fh:
        fh.write(notes)
    os.replace(sys.argv[1] + ".tmp", sys.argv[1])
    print(f"updated {sys.argv[1]}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
