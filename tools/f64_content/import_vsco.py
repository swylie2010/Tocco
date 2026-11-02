#!/usr/bin/env python3
"""
F64 stage 1 -- bring the chosen VSCO 2 Community Edition instruments into
assets/sounds/, reproducibly.

WHAT THIS DOES, IN ORDER
------------------------
1. Reads the library's file list at ONE pinned commit (never "latest"), so a
   second run fetches exactly the same bytes.
2. Downloads each chosen .sfz and every recording it names into a STAGING
   folder you pass in. That folder holds downloaded (untrusted) data only;
   this script lives elsewhere and never runs anything from it.
3. Checks every downloaded file against the git fingerprint the library's own
   file list publishes. A file that does not match is refused, not converted.
4. Converts each WAV to FLAC at the same bit depth (lossless: the sound is
   bit-for-bit the same, the file is smaller) inside assets/sounds/<folder>/.
5. Rewrites each .sfz so it names the FLAC files by a path inside its own
   folder, and puts a provenance header on top.
6. Writes tools/f64_content/vsco_import_manifest.json: source path, fingerprint,
   FLAC hash and size for every file, so what shipped can be checked later.

LICENCE: VSCO 2 CE is CC0 1.0 (read from the LICENSE file at the pinned commit
on 2026-10-11). Tocco may copy, modify and ship it without credit; it is
credited anyway in THIRD-PARTY-NOTICES.txt.

Run from the repository root (python -I keeps the staging folder off the
import path):
    python -I tools/f64_content/import_vsco.py <staging-folder>
"""
import hashlib
import json
import os
import re
import sys
import urllib.parse
import urllib.request

import soundfile as sf

REPO = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
SOUNDS = os.path.join(REPO, "assets", "sounds")
MANIFEST = os.path.join(REPO, "tools", "f64_content", "vsco_import_manifest.json")

LIBRARY = "sgossner/VSCO-2-CE"
COMMIT = "6dd651d55dde97fd4028699be9d4481f26917891"   # SFZ branch head, 2019-01-17
RAW = f"https://raw.githubusercontent.com/{LIBRARY}/{COMMIT}/"
TREE = f"https://api.github.com/repos/{LIBRARY}/git/trees/{COMMIT}?recursive=1"

# Which VSCO instruments ship, and the Tocco folder each lands in. Chosen for
# F64's twelve families: bowed strings, brass, winds and tuned percussion had
# no recorded instrument before, and the organ was a one-sample placeholder.
# Key-switch (-KS) files are left out: they need a switching control Tocco's
# player does not have, and their articulations ship here as separate files.
SELECTION = {
    "violin_section": ["ViolinEnsSusVib.sfz", "ViolinEnsTrem.sfz", "ViolinEnsPizz.sfz", "ViolinEnsSpic.sfz"],
    "viola_section": ["ViolaEnsSusVib.sfz", "ViolaEnsPizz.sfz"],
    "cello_section": ["CelloEnsSusVib.sfz", "CelloEnsPizz.sfz", "CelloEnsTrem.sfz"],
    "solo_violin": ["SViolinVib.sfz", "SViolinPizz.sfz"],
    "contrabass": ["ContrabassSusVB.sfz", "ContrabassPizz.sfz"],
    "trumpet": ["TrumpetSus.sfz", "TrumpetStac.sfz", "TrumpetStraightMuteSus.sfz"],
    "french_horn": ["FHornSus.sfz", "FHornStac.sfz"],
    "trombone": ["TromboneSus.sfz", "TromboneStac.sfz"],
    "tuba": ["TubaSus.sfz"],
    "flute": ["FluteSusVib.sfz", "FluteStac.sfz"],
    "piccolo": ["PiccoloSus.sfz"],
    "oboe": ["OboeSusVib.sfz"],
    "clarinet": ["ClarinetSus.sfz", "ClarinetStac.sfz"],
    "bassoon": ["BassoonSus.sfz"],
    "marimba": ["Marimba.sfz"],
    "glockenspiel": ["Glockenspiel.sfz"],
    "pipe_organ": ["OrganLoud.sfz", "OrganQuiet.sfz"],
}
# Sowily set the budget at about 400 MB on 2026-10-11. This selection measures
# about 360 MB of FLAC (the first projection, ~490 MB, was wrong: most VSCO
# recordings are quiet and compress to a third of their WAV size).


# What the instrument menu shows (the //+ Name: and //+ Category: lines the
# picker reads). Categories reuse the words the shipped instruments already use,
# so the menu does not grow near-duplicate groups.
LABELS = {
    "ViolinEnsSusVib.sfz": ("Violin Section (Sustained, Vibrato)", "Strings"),
    "ViolinEnsTrem.sfz": ("Violin Section (Tremolo)", "Strings"),
    "ViolinEnsPizz.sfz": ("Violin Section (Pizzicato)", "Strings"),
    "ViolinEnsSpic.sfz": ("Violin Section (Spiccato)", "Strings"),
    "SViolinVib.sfz": ("Solo Violin (Vibrato)", "Strings"),
    "SViolinPizz.sfz": ("Solo Violin (Pizzicato)", "Strings"),
    "CelloEnsTrem.sfz": ("Cello Section (Tremolo)", "Strings"),
    "ViolaEnsSusVib.sfz": ("Viola Section (Sustained, Vibrato)", "Strings"),
    "ViolaEnsPizz.sfz": ("Viola Section (Pizzicato)", "Strings"),
    "CelloEnsSusVib.sfz": ("Cello Section (Sustained, Vibrato)", "Strings"),
    "CelloEnsPizz.sfz": ("Cello Section (Pizzicato)", "Strings"),
    "ContrabassSusVB.sfz": ("Contrabass (Sustained, Vibrato)", "Strings"),
    "ContrabassPizz.sfz": ("Contrabass (Pizzicato)", "Strings"),
    "TrumpetSus.sfz": ("Trumpet (Sustained)", "Brass"),
    "TrumpetStac.sfz": ("Trumpet (Staccato)", "Brass"),
    "TrumpetStraightMuteSus.sfz": ("Trumpet (Straight Mute)", "Brass"),
    "FHornSus.sfz": ("French Horn (Sustained)", "Brass"),
    "FHornStac.sfz": ("French Horn (Staccato)", "Brass"),
    "TromboneSus.sfz": ("Trombone (Sustained)", "Brass"),
    "TromboneStac.sfz": ("Trombone (Staccato)", "Brass"),
    "TubaSus.sfz": ("Tuba (Sustained)", "Brass"),
    "FluteSusVib.sfz": ("Flute (Sustained, Vibrato)", "Wind"),
    "FluteStac.sfz": ("Flute (Staccato)", "Wind"),
    "PiccoloSus.sfz": ("Piccolo (Sustained)", "Wind"),
    "OboeSusVib.sfz": ("Oboe (Sustained, Vibrato)", "Wind"),
    "ClarinetSus.sfz": ("Clarinet (Sustained)", "Wind"),
    "ClarinetStac.sfz": ("Clarinet (Staccato)", "Wind"),
    "BassoonSus.sfz": ("Bassoon (Sustained)", "Wind"),
    "Marimba.sfz": ("Marimba", "Percussion"),
    "Glockenspiel.sfz": ("Glockenspiel", "Percussion"),
    "OrganLoud.sfz": ("Pipe Organ (Full)", "Organ"),
    "OrganQuiet.sfz": ("Pipe Organ (Soft)", "Organ"),
}


def fetch(url, attempts=3):
    """Bytes at `url`. Retries a dropped connection; any other failure stops the run."""
    last = None
    for _ in range(attempts):
        try:
            req = urllib.request.Request(url, headers={"User-Agent": "Tocco-F64-import"})
            with urllib.request.urlopen(req, timeout=60) as resp:
                return resp.read()
        except OSError as exc:     # URLError and timeouts are OSErrors
            last = exc
    raise RuntimeError(f"could not download {url}: {last}")


def git_blob_sha1(data):
    """The fingerprint git gives a file: sha1 of 'blob <size>\\0' + contents."""
    return hashlib.sha1(b"blob %d\0" % len(data) + data).hexdigest()


def library_files():
    """{path: (git fingerprint, size)} for every file at the pinned commit."""
    tree = json.loads(fetch(TREE))
    if tree.get("truncated"):
        raise RuntimeError("the library's file list came back truncated; refusing to guess")
    return {t["path"]: (t["sha"], t.get("size", 0)) for t in tree["tree"] if t["type"] == "blob"}


def sample_lines(sfz_text):
    """(default_path, [(line index, sample path)]) -- read the way the files are
    written: one setting per line, the folder under <control> default_path."""
    default_path, samples = "", []
    lines = sfz_text.splitlines()
    for i, line in enumerate(lines):
        body = line.split("//", 1)[0].strip()
        if body.startswith("default_path="):
            default_path = body[len("default_path="):].strip().replace("\\", "/")
        elif body.startswith("sample="):
            samples.append((i, body[len("sample="):].strip().replace("\\", "/")))
    return default_path, samples


def verified_download(path, files, staging):
    """Downloads `path` into staging and refuses it unless its fingerprint matches."""
    if path not in files:
        raise RuntimeError(f"{path} is named by an instrument but is not in the library")
    data = fetch(RAW + urllib.parse.quote(path))
    if git_blob_sha1(data) != files[path][0]:
        raise RuntimeError(f"{path} does not match the library's fingerprint; refused")
    local = os.path.join(staging, path.replace("/", os.sep))
    os.makedirs(os.path.dirname(local), exist_ok=True)
    with open(local + ".part", "wb") as fh:
        fh.write(data)
    os.replace(local + ".part", local)
    return local, files[path][0]


def to_flac(wav_path, flac_path):
    """Lossless WAV -> FLAC at the source's own bit depth. Returns (sha256, bytes)."""
    info = sf.info(wav_path)
    subtype = "PCM_24" if info.subtype in ("PCM_24", "PCM_32", "FLOAT", "DOUBLE") else "PCM_16"
    audio, rate = sf.read(wav_path, always_2d=True, dtype="float64" if subtype == "PCM_24" else "int16")
    os.makedirs(os.path.dirname(flac_path), exist_ok=True)
    sf.write(flac_path + ".part.flac", audio, rate, subtype=subtype, format="FLAC")
    os.replace(flac_path + ".part.flac", flac_path)
    with open(flac_path, "rb") as fh:
        return hashlib.sha256(fh.read()).hexdigest(), os.path.getsize(flac_path)


def header(sfz_name, folder):
    name, category = LABELS[sfz_name]
    return (f"//+ Name: {name}\n//+ Category: {category}\n"
            f"// Tocco F64: imported by tools/f64_content/import_vsco.py on 2026-10-11.\n"
            f"// Source: VSCO 2 Community Edition, {sfz_name}, commit {COMMIT[:12]}\n"
            f"//   https://github.com/{LIBRARY} -- licence CC0 1.0 (Versilian Studios / Sam Gossner)\n"
            f"// Changes: samples converted WAV -> FLAC losslessly; default_path folded into each\n"
            f"//   sample= path so the instrument names only files inside assets/sounds/{folder}/.\n\n")


def import_instrument(folder, sfz_name, files, staging, manifest):
    """One .sfz: fetch, verify, convert, rewrite. Returns the FLAC bytes added."""
    text = fetch(RAW + urllib.parse.quote(sfz_name)).decode("utf-8", errors="replace")
    default_path, samples = sample_lines(text)
    lines = text.splitlines()
    added = 0
    for index, sample in samples:
        source = default_path + sample
        rel = "samples/" + os.path.splitext(source.split("/")[-2] + "/" + sample.split("/")[-1])[0] + ".flac"
        target = os.path.join(SOUNDS, folder, rel.replace("/", os.sep))
        key = f"{folder}/{rel}"
        if not os.path.exists(target):
            wav, fingerprint = verified_download(source, files, staging)
            digest, size = to_flac(wav, target)
            os.remove(wav)    # the FLAC is the same sound; do not keep both on a full disk
            manifest[key] = dict(source=source, git_sha1=fingerprint, sha256=digest, bytes=size)
            added += size
        elif key not in manifest:
            # Converted by a run that was stopped before it saved the record: the
            # FLAC is whole (written under a temporary name, then renamed), so
            # record it now rather than leave a shipped file with no entry.
            with open(target, "rb") as fh:
                digest = hashlib.sha256(fh.read()).hexdigest()
            manifest[key] = dict(source=source, git_sha1=files[source][0], sha256=digest,
                                 bytes=os.path.getsize(target))
        lines[index] = re.sub(r"sample=.*", "sample=" + rel, lines[index])
    lines = [l for l in lines if not l.split("//", 1)[0].strip().startswith("default_path=")]
    with open(os.path.join(SOUNDS, folder, sfz_name), "w", encoding="utf-8", newline="\n") as fh:
        fh.write(header(sfz_name, folder) + "\n".join(lines) + "\n")
    return added


def main():
    missing = [n for names in SELECTION.values() for n in names if n not in LABELS]
    if missing:
        print(f"No menu name for: {', '.join(missing)}")
        return 2
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    staging = os.path.abspath(sys.argv[1])
    if staging.startswith(REPO):
        print("The staging folder must be outside the repository.")
        return 2
    files = library_files()
    manifest = json.load(open(MANIFEST, encoding="utf-8")) if os.path.exists(MANIFEST) else {}
    total = 0
    try:
        for folder, names in SELECTION.items():
            for name in names:
                added = import_instrument(folder, name, files, staging, manifest)
                total += added
                print(f"  {folder:16} {name:28} +{added / 1e6:6.1f} MB")
    finally:
        with open(MANIFEST + ".tmp", "w", encoding="utf-8") as fh:   # whole file or none
            json.dump(dict(sorted(manifest.items())), fh, indent=1)
        os.replace(MANIFEST + ".tmp", MANIFEST)
    print(f"\n{total / 1e6:.1f} MB of FLAC added; {len(manifest)} files in the manifest")
    return 0


if __name__ == "__main__":
    sys.exit(main())
