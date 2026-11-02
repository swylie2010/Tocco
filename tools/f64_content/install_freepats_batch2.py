#!/usr/bin/env python3
"""
F64 stage 1 -- install the FreePats second batch. Sowily heard all eight clips on
2026-10-12 and said: "Those all sound good."

How it fits together: fetch_freepats_batch2.py staged eight packs (licence read from
inside each), trim_round_robins.py cut the two FSBS guitars to two takes per note so
they fit the 600 MB budget, and this script copies each pack into its OWN new folder
under assets/sounds/. Own folders, because the new guitars use the very same sample
file names as the clean guitar already installed (samples/bridge/C2_s1_01.flac ...),
and the synths would clash on samples/C2.flac -- copying into the existing folders
would silently overwrite recordings that are already shipping.

What is copied: the .sfz, the pack's .txt files (licence + readme travel with the
audio), and ONLY the samples that .sfz names. Takes 3 and 4 of the guitars are not
shipped; the full pack is identified by its archive hash in the batch-2 manifest.

Refuses to run into a folder that already exists, so it can never overwrite.
Side effects: new folders under assets/sounds/. Prints one line per instrument.
"""
import os
import re
import shutil
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
STAGE = os.path.join(HERE, "staging_batch2")
SOUNDS = os.path.join(REPO, "assets", "sounds")

# staging folder -> (new assets/sounds folder, picker category: the group its siblings
# already show under today; F64 stage 2 rebuilds the picker by family)
INSTALL = {
    "upright_piano":        ("upright_piano",             "Acoustic Piano"),
    "upright_piano_bright": ("upright_piano_bright",      "Acoustic Piano"),
    "fm_piano1":            ("fm_piano",                  "Electric Piano"),
    "eguitar_jazz":         ("electric_guitar_jazz",      "electric_guitar"),
    "eguitar_dist1":        ("electric_guitar_distorted", "electric_guitar"),
    "tenor_sax":            ("tenor_sax",                 "Wind"),
    "synth_square":         ("synth_lead_square",         "synth_lead"),
    "sweep_pad":            ("synth_pad_sweep",           "synth_pad"),
}


def pack_root(folder):
    """The one directory inside a staging folder that holds the .sfz."""
    hits = [b for b, _d, fs in os.walk(os.path.join(STAGE, folder)) if any(f.endswith(".sfz") for f in fs)]
    if len(hits) != 1:
        raise RuntimeError(f"{folder}: expected one folder with an .sfz, found {hits}")
    return hits[0]


def referenced_samples(sfz_text):
    """Every sample= path the instrument plays, normalised to forward slashes."""
    return sorted({m.strip().replace("\\", "/") for m in re.findall(r"sample=([^\r\n]+)", sfz_text)})


def with_category(sfz_text, category):
    """Put the picker category on line one, unless the pack already declares one."""
    if "//+ Category:" in sfz_text:
        return sfz_text
    return f"//+ Category: {category}\n" + sfz_text


def install_one(stage_folder, dest_folder, category):
    """Copy one pack. Returns (files copied, bytes). Raises if dest exists or a sample is missing."""
    src, dest = pack_root(stage_folder), os.path.join(SOUNDS, dest_folder)
    if os.path.exists(dest):
        raise RuntimeError(f"refusing: {dest} already exists")
    sfz = [f for f in os.listdir(src) if f.endswith(".sfz")][0]
    text = open(os.path.join(src, sfz), encoding="utf-8", newline="").read()
    wanted = referenced_samples(text) + [f for f in os.listdir(src) if f.lower().endswith(".txt")]
    missing = [w for w in wanted if not os.path.isfile(os.path.join(src, w))]
    if missing:
        raise RuntimeError(f"{stage_folder}: the .sfz names files the pack lacks: {missing[:3]}")
    os.makedirs(dest)
    total = 0
    for rel in wanted:
        out = os.path.join(dest, rel)
        os.makedirs(os.path.dirname(out), exist_ok=True)
        shutil.copy2(os.path.join(src, rel), out)
        total += os.path.getsize(out)
    with open(os.path.join(dest, sfz), "w", encoding="utf-8", newline="") as fh:
        fh.write(with_category(text, category))
    return len(wanted) + 1, total


def main():
    """Install every pack; stop at the first refusal so nothing is half-done silently."""
    grand = 0
    for stage_folder, (dest_folder, category) in INSTALL.items():
        n, size = install_one(stage_folder, dest_folder, category)
        grand += size
        print(f"{dest_folder:27} {n:4} files {size / 1e6:7.1f} MB  category={category}")
    print(f"installed {grand / 1e6:.1f} MB")
    return 0


if __name__ == "__main__":
    sys.exit(main())
