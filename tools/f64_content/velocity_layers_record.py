#!/usr/bin/env python3
"""
F64 -- the record of every change balance_velocity_layers.py made to the orchestra,
measured against the files AS IMPORTED (commit 000f4ff, "install the VSCO 2
orchestra"), not against the last run -- so the record stays complete however many
times the balancer has run.

For each changed .sfz: every region whose volume= differs from the imported file
(sample, imported volume, current volume) and every region that was ADDED (the
round-robin hole fills). Writes tools/f64_content/velocity_layers_report.json.

Usage:  python tools/f64_content/velocity_layers_record.py
"""
import json
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
IMPORT_COMMIT = "000f4ff"
REPORT = os.path.join(HERE, "velocity_layers_report.json")


def regions(text):
    """[(sample, key range, velocity range, volume or None)] in file order."""
    out = []
    for block in re.split(r"<region>", re.sub(r"//[^\n]*", "", text))[1:]:
        block = re.split(r"<\w+>", block)[0]
        get = lambda k: (re.search(rf"\b{k}=(\S+)", block) or [None, None])[1]
        sample = (re.search(r"sample=(.+?)\s*(?:\n|$)", block) or [None, ""])[1].strip()
        out.append((sample, (get("lokey"), get("hikey")), (get("lovel"), get("hivel")), get("volume")))
    return out


def imported_text(rel):
    try:
        return subprocess.run(["git", "show", f"{IMPORT_COMMIT}:{rel}"], cwd=REPO, check=True,
                              capture_output=True, text=True, encoding="utf-8").stdout
    except subprocess.CalledProcessError:
        return None


def compare(rel):
    """Changed and added regions of one file, or None when it is as imported."""
    before = imported_text(rel)
    with open(os.path.join(REPO, rel), encoding="utf-8") as fh:
        now = regions(fh.read())
    if before is None:
        return None
    old = regions(before)
    remaining = list(old)
    changed, added = [], []
    for r in now:
        match = next((o for o in remaining if o[:3] == r[:3]), None)
        if match is None:
            added.append({"sample": r[0], "keys": list(r[1]), "volume": r[3]})
            continue
        remaining.remove(match)
        if match[3] != r[3]:
            changed.append({"sample": r[0], "keys": list(r[1]), "velocities": list(r[2]),
                            "volume_imported": match[3], "volume_now": r[3]})
    return {"file": rel, "volume_changed": changed, "regions_added": added} if changed or added else None


def main():
    files = []
    for root, _, names in os.walk(os.path.join(REPO, "assets", "sounds")):
        for n in sorted(names):
            if n.endswith(".sfz"):
                entry = compare(os.path.relpath(os.path.join(root, n), REPO).replace("\\", "/"))
                if entry:
                    files.append(entry)
    record = {"schema": "tocco.f64.velocity_layers/2", "compared_with": f"files as imported in {IMPORT_COMMIT}",
              "made_by": "tools/f64_content/balance_velocity_layers.py (rule in its docstring)", "files": files}
    with open(REPORT + ".tmp", "w", encoding="utf-8", newline="\n") as fh:
        json.dump(record, fh, indent=2); fh.write("\n")
    os.replace(REPORT + ".tmp", REPORT)
    print(f"{len(files)} file(s) changed; {sum(len(f['volume_changed']) for f in files)} volume(s) changed, "
          f"{sum(len(f['regions_added']) for f in files)} region(s) added")
    return 0


if __name__ == "__main__":
    sys.exit(main())
