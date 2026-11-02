"""
style_pack_hashes.py -- fill in the "files" fingerprints of a Tocco style pack.

A style pack (tocco.style-pack.1) lists every file beside pack.json with its
SHA-256, so Tocco can tell that nothing was swapped after the author signed off.
Writing those 64-character fingerprints by hand is error-prone; this does it.

    python tools/style_pack_hashes.py path/to/my-pack

It rewrites only the "files" object of pack.json (keeping every other field and
their order) and prints what it wrote. It never judges the pack: Tocco's own
checker does that (Options > Style Packs > Check without installing..., or the
MCP tool check_style_pack). Standard library only.
"""
import hashlib
import json
import os
import pathlib
import sys

ALLOWED = {".json", ".md", ".txt"}


def fingerprints(folder: pathlib.Path) -> dict:
    """SHA-256 of every pack file except pack.json, by name, sorted."""
    out = {}
    for f in sorted(folder.iterdir(), key=lambda p: p.name):
        if f.name == "pack.json" or f.name.startswith(".") or not f.is_file():
            continue
        if f.suffix.lower() not in ALLOWED:
            raise SystemExit(f"'{f.name}' is not .json, .md or .txt; Tocco would refuse it. Remove it first.")
        out[f.name] = hashlib.sha256(f.read_bytes()).hexdigest()
    return out


def main(argv) -> int:
    if len(argv) != 2:
        print(__doc__)
        return 2
    folder = pathlib.Path(argv[1])
    manifest = folder / "pack.json"
    if not manifest.is_file():
        print(f"No pack.json in {folder}")
        return 1
    try:
        pack = json.loads(manifest.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        print(f"pack.json could not be read: {exc}")
        return 1
    pack["files"] = fingerprints(folder)
    # Written beside it, then swapped in: a failure part-way leaves the old pack.json whole.
    temp = manifest.with_name(".pack.json.tmp")
    temp.write_text(json.dumps(pack, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    os.replace(temp, manifest)
    for name, digest in pack["files"].items():
        print(f"{digest}  {name}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
