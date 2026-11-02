#!/usr/bin/env python3
"""
F64 stage 1 -- fetch the FreePats second batch named in the shelf catalogue.

How it fits together: shelf_catalogue.json lists 10 patches whose sound source is
"needs-batch2". This script downloads the FreePats packs those patches need into a
staging folder OUTSIDE assets/ (nothing here installs anything), reads each pack's
licence from the files INSIDE the archive (F47 method -- a web page's claim is an
inference, the pack's own cc0.txt/readme is the term that travels with the audio),
and writes a manifest of what arrived: archive hash, size, licence sentence, creator.

Installing into assets/sounds/ is a separate, later step, done only after Sowily has
heard the sounds (F47 precedent: listen before install).

The download, unpack and licence-reading helpers are imported from F47's batch-2
fetcher so the two batches are judged by exactly the same rule.

Side effects: writes tools/f64_content/staging_batch2/<folder>/ and
tools/f64_content/freepats_batch2_manifest.json. Network access to github.com and
freepats.zenvoid.org.
"""
import datetime
import hashlib
import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "f47_sourcing"))
from fetch_batch2 import fetch, licence_from_pack, AUDIO  # noqa: E402

STAGE = os.path.join(HERE, "staging_batch2")
DOWNLOADS = os.path.join(STAGE, "_archives")
# Windows' own tar is libarchive: it opens .7z and .tar.gz alike. Python's py7zr
# could not open some FreePats .7z here (F47 README), and is not installed.
WIN_TAR = os.path.join(os.environ.get("SystemRoot", r"C:\Windows"), "System32", "tar.exe")
MANIFEST = os.path.join(HERE, "freepats_batch2_manifest.json")
GH = "https://github.com/freepats"
FP = "https://freepats.zenvoid.org"

# (staging folder, human name, catalogue patch ids it feeds, archives to try IN ORDER)
TARGETS = [
    ("upright_piano", "Upright Piano KW", ["piano_upright_kw"], [
        f"{FP}/Piano/UprightPianoKW/UprightPianoKW-SFZ+FLAC-20220221.7z"]),
    ("upright_piano_bright", "Upright Piano KW (small, bright)", ["piano_upright_kw_bright"], [
        f"{FP}/Piano/UprightPianoKW/UprightPianoKW-small-bright-SFZ+FLAC-20190703.7z"]),
    ("fm_piano1", "FM Piano 1", ["ep_fm1", "ep_fm1_mellow"], [
        f"{GH}/fm-piano1/releases/download/2019-09-16/FM-Piano1-SFZ+FLAC-20190916.7z",
        f"{GH}/fm-piano1/releases/download/2019-09-16/FM-Piano1-SFZ+WAV-20190916.7z"]),
    ("eguitar_jazz", "Electric Guitar FSBS jazz", ["eg_jazz"], [
        f"{GH}/electric-guitar-FSBS-jazz/releases/download/2026-08-07/EGuitarFSBS-jazz-SFZ+FLAC-20260807.7z",
        f"{GH}/electric-guitar-FSBS-jazz/releases/download/2026-08-07/EGuitarFSBS-jazz-SFZ+WAV-20260807.7z"]),
    ("eguitar_dist1", "Electric Guitar FSBS distortion 1", ["eg_distortion_recorded"], [
        f"{GH}/electric-guitar-FSBS-dist1/releases/download/2022-09-11/EGuitarFSBS-dist1-SFZ+FLAC-20220911.7z",
        f"{GH}/electric-guitar-FSBS-dist1/releases/download/2022-09-11/EGuitarFSBS-dist1-SFZ+WAV-20220911.7z"]),
    ("tenor_sax", "Tenor Saxophone", ["wn_tenor_sax"], [
        f"{FP}/Reed/TenorSaxophone/TenorSaxophone-SFZ+FLAC-20200717.tar.gz"]),
    ("synth_square", "Synth Square (lead)", ["ld_batch2_lead"], [
        f"{GH}/synth-square/releases/download/2020-05-12/SynthSquare-SFZ+FLAC-20200512.7z",
        f"{GH}/synth-square/releases/download/2020-05-12/SynthSquare-SFZ+WAV-20200512.7z"]),
    ("sweep_pad", "Sweep Pad", ["pd_batch2_pad"], [
        f"{GH}/sweep-pad/releases/download/2019-08-13/SweepPad-SFZ+FLAC-20190813.7z",
        f"{GH}/sweep-pad/releases/download/2019-08-13/SweepPad-SFZ+WAV-20190813.7z"]),
]

# Named so the manifest says it plainly instead of the row silently vanishing.
NOT_AVAILABLE = [
    {"patch_ids": ["pluck_steel_guitar"], "title": "Steel-string acoustic guitar",
     "reason": "FreePats' catalogue has no steel-string acoustic guitar (only Spanish "
               "classical nylon and ukulele, both already installed). Reported missing."},
]


def unpack(blob, name, dest):
    """Save the archive, then let Windows tar extract it into dest.

    Raises CalledProcessError if tar cannot open it, so the caller tries the next URL.
    Side effects: the archive file under _archives/, extracted files under dest.
    """
    os.makedirs(DOWNLOADS, exist_ok=True)
    os.makedirs(dest, exist_ok=True)
    path = os.path.join(DOWNLOADS, name)
    with open(path + ".part", "wb") as fh:
        fh.write(blob)
    os.replace(path + ".part", path)
    subprocess.run([WIN_TAR, "-xf", path, "-C", dest], check=True,
                   capture_output=True, timeout=900)


def try_archives(urls, dest):
    """Download and unpack the first archive that works.

    Inputs: candidate URLs in preference order, the folder to unpack into.
    Output: (record dict, ok flag). Side effect: files under dest.
    """
    rec = {"attempts": []}
    for url in urls:
        name = os.path.basename(url)
        try:
            blob = fetch(url, timeout=600)
            unpack(blob, name, dest)
        except Exception as exc:  # noqa: BLE001 -- every failure is recorded, never hidden
            rec["attempts"].append(f"{name}: {type(exc).__name__}: {str(exc)[:80]}")
            continue
        rec.update(archive=name, url=url, archive_bytes=len(blob),
                   archive_sha256=hashlib.sha256(blob).hexdigest())
        return rec, True
    return rec, False


def count_files(root, exts):
    """How many files under root end with one of exts (proves the pack is not empty)."""
    return sum(1 for _b, _d, fs in os.walk(root) for f in fs if f.lower().endswith(exts))


def fetch_one(folder, title, patch_ids):
    """Fetch one pack and describe it. Returns the manifest row."""
    dest = os.path.join(STAGE, folder)
    rec, ok = try_archives(TARGETS_BY_FOLDER[folder], dest)
    rec.update(folder=folder, title=title, patch_ids=patch_ids,
               date_retrieved=datetime.date.today().isoformat())
    if not ok:
        rec["error"] = "no archive on offer could be downloaded and opened here"
        return rec
    lic, creator, evidence = licence_from_pack(dest)
    rec.update(licence=lic, creator=creator, licence_evidence=evidence,
               sfz_files=count_files(dest, (".sfz",)), audio_files=count_files(dest, AUDIO))
    return rec


def write_manifest(rows):
    """Write via a temp file so an error never leaves a half-written manifest."""
    tmp = MANIFEST + ".tmp"
    with open(tmp, "w", encoding="utf-8") as fh:
        json.dump({"schema": "tocco.f64.freepats_batch2/1", "packs": rows,
                   "not_available": NOT_AVAILABLE}, fh, indent=2)
    os.replace(tmp, MANIFEST)


TARGETS_BY_FOLDER = {f: urls for f, _t, _p, urls in TARGETS}


def main():
    """Fetch every target, print one line each, write the manifest. Exit 1 on any gap."""
    os.makedirs(STAGE, exist_ok=True)
    rows, bad = [], 0
    for folder, title, patch_ids, _urls in TARGETS:
        rec = fetch_one(folder, title, patch_ids)
        rows.append(rec)
        problem = rec.get("error") or ("" if rec.get("licence") else "NO LICENCE FILE IN PACK")
        bad += bool(problem)
        print(f"{folder:22} {str(rec.get('licence')):8} {rec.get('sfz_files', 0):2} sfz "
              f"{rec.get('audio_files', 0):4} audio {rec.get('archive_bytes', 0) / 1e6:7.1f} MB  "
              f"{problem or rec.get('creator') or ''}"[:160])
    write_manifest(rows)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
