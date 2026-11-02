#!/usr/bin/env python3
"""
F64 stage 1 -- make an oversized round-robin instrument fit Tocco's 600 MB budget.

Why: the FreePats FSBS electric guitars record every note FOUR times (a "round
robin", so repeated notes don't sound machine-gunned). Decoded, the jazz pack needs
696 MB and the distorted pack 836 MB; Tocco's sample player refuses anything over
600 MB (Sowily's R28 decision, 2026-09-10) -- so the pack failed to load.

What it does: inside every <group> marked "//+ RandomRegion: Yes", keep the first
KEEP regions and re-share the random range between them (0-0.5, 0.5-1 for two).
Every recorded note and both velocity layers survive; only alternate takes go.
The packs are CC0, so a derived .sfz may ship. Sample files are not touched.

Usage:  python trim_round_robins.py <file.sfz> [<file.sfz> ...]
Side effects: writes "<name> (2 takes).sfz" beside each input, and renames the
original to "<name>.sfz.4takes" so the folder offers one instrument, not two.
Re-running on an already-trimmed folder is refused rather than trimming twice.
"""
import os
import re
import sys

KEEP = 2


def trim_group(block):
    """Keep the first KEEP <region>s of one round-robin group, re-sharing lorand/hirand.

    Input: the text of one <group> (header + regions). Output: the trimmed text.
    """
    parts = block.split("<region>")
    head, regions = parts[0], parts[1:KEEP + 1]
    out = [head]
    for i, region in enumerate(regions):
        lo, hi = i / len(regions), (i + 1) / len(regions)
        # Each kept take gets an equal slice of the dice roll, so none is favoured.
        region = re.sub(r"lorand=\S+", f"lorand={lo:g}", region)
        region = re.sub(r"hirand=\S+", f"hirand={hi:g}", region)
        out.append(region if region.endswith("\n\n") else region.rstrip("\n") + "\n\n")
    return "<region>".join(out)


def trim_text(text):
    """Trim every round-robin group in an .sfz text; returns (new_text, groups_trimmed)."""
    pieces = text.split("<group>")
    trimmed = 0
    for i in range(1, len(pieces)):
        if "RandomRegion: Yes" in pieces[i] and pieces[i].count("<region>") > KEEP:
            pieces[i] = trim_group(pieces[i])
            trimmed += 1
    return "<group>".join(pieces), trimmed


def trim_file(path):
    """Write the trimmed sibling and set the original aside. Returns a one-line report."""
    if os.path.exists(path + ".4takes"):
        return f"REFUSED {path}: already trimmed (found .4takes beside it)"
    with open(path, encoding="utf-8", newline="") as fh:
        text = fh.read()
    new_text, groups = trim_text(text)
    if groups == 0:
        return f"SKIPPED {path}: no round-robin group has more than {KEEP} takes"
    # Tocco's menu reads "//+ Name:" -- say in the name that this is the 2-take build.
    new_text = re.sub(r"(//\+ Name: [^\r\n]*)", r"\1 (2 takes)", new_text, count=1)
    out = path[:-4] + " (2 takes).sfz"
    with open(out + ".part", "w", encoding="utf-8", newline="") as fh:
        fh.write(new_text)
    os.replace(out + ".part", out)
    os.replace(path, path + ".4takes")
    return f"OK {os.path.basename(out)}: {groups} groups trimmed to {KEEP} takes, " \
           f"{text.count('<region>')} -> {new_text.count('<region>')} regions"


def main(argv):
    """Trim each named file; exit 1 if any was refused or not found."""
    bad = 0
    for path in argv:
        if not (path.lower().endswith(".sfz") and os.path.isfile(path)):
            print(f"NOT FOUND or not .sfz: {path}")
            bad += 1
            continue
        line = trim_file(path)
        bad += not line.startswith("OK")
        print(line)
    return 1 if bad or not argv else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
