#!/usr/bin/env python3
"""F52 install/content gate for the starter shelf.

Checks the files an installed build receives, not the builder's intentions:
manifest/index/provenance agreement, decoded WAV identity, source-sample hashes,
role floor, size ceiling, preview level metadata, and twelve loadable SFZ presets.
"""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import sys
import wave


ROOT = Path(__file__).resolve().parents[1]
ASSETS = ROOT / "assets"
LOOPS = ASSETS / "loops"


def load(path: Path):
    return json.loads(path.read_text(encoding="utf-8"))


def digest(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            h.update(block)
    return h.hexdigest()


def check_audio(row: dict, hashes: set[str], errors: list[str]) -> tuple[str, int]:
    name = row.get("filename", "")
    path = LOOPS / name
    if not path.is_file():
        errors.append(f"{name}: missing audio")
        return "", 0
    actual = digest(path)
    if actual != row.get("sha256"):
        errors.append(f"{name}: output SHA-256 mismatch")
    if actual in hashes:
        errors.append(f"{name}: duplicate decoded asset identity")
    hashes.add(actual)
    check_wave(path, row, errors)
    return actual, path.stat().st_size


def check_wave(path: Path, row: dict, errors: list[str]) -> None:
    name = row.get("filename", "")
    try:
        with wave.open(str(path), "rb") as wav:
            if wav.getnframes() <= 0 or wav.getnchannels() not in (1, 2):
                errors.append(f"{name}: decoded WAV is empty or has unsupported channels")
            if wav.getframerate() != row.get("sample_rate"):
                errors.append(f"{name}: decoded sample rate disagrees with manifest")
    except (wave.Error, EOFError) as exc:
        errors.append(f"{name}: cannot decode WAV: {exc}")


def check_index(name: str, indexed: dict, errors: list[str]) -> None:
    fields = ("bpm", "bpm_confidence", "key", "key_confidence",
              "pickup_beats", "tail_beats", "audition_trim_db")
    for field in fields:
        if field not in indexed:
            errors.append(f"{name}: index omits {field}")
    if indexed.get("placeholder") is not False or indexed.get("starter_pack") is not True:
        errors.append(f"{name}: starter/placeholder labels disagree")
    if not -6.0 <= float(indexed.get("audition_trim_db", 99.0)) <= 6.0:
        errors.append(f"{name}: audition trim is outside +/-6 dB")


def check_audition_headroom(name: str, indexed: dict, errors: list[str]) -> None:
    """A source-peak ceiling alone does not protect a boosted preview."""
    from array import array
    try:
        with wave.open(str(LOOPS / name), "rb") as wav:
            if wav.getsampwidth() != 2:
                raise ValueError("starter reference requires 16-bit PCM")
            samples = array("h", wav.readframes(wav.getnframes()))
        if sys.byteorder != "little": samples.byteswap()
        peak = max(map(abs, samples), default=0) / 32768.0
        trim = float(indexed["audition_trim_db"])
        if peak * 10 ** (trim / 20) > 10 ** (-6 / 20) + 1e-6:
            errors.append(f"{name}: native audition exceeds -6 dBFS peak headroom")
    except (OSError, wave.Error, ValueError, KeyError) as exc:
        errors.append(f"{name}: cannot check audition headroom: {exc}")


def check_source(name: str, source: dict, errors: list[str]) -> None:
    source_path = ROOT / source.get("path", "")
    expected = source.get("sha256", "")
    if not source_path.is_file() or not re.fullmatch(r"[0-9a-f]{64}", expected):
        errors.append(f"{name}: invalid source record {source.get('path')!r}")
    elif digest(source_path) != expected:
        errors.append(f"{name}: source hash changed for {source.get('path')}")


def check_provenance(name: str, actual: str, record: dict, errors: list[str]) -> None:
    if record.get("content_class") != "sample_based_arrangement":
        errors.append(f"{name}: not classified as sample_based_arrangement")
    if record.get("result_sha256") != actual:
        errors.append(f"{name}: provenance result hash mismatch")
    if not record.get("source_creator"):
        errors.append(f"{name}: source creator is not named")
    sources = record.get("source_files")
    if not isinstance(sources, list) or not sources:
        errors.append(f"{name}: no source lineage")
        return
    for source in sources:
        check_source(name, source, errors)


def check_role_floor(roles: dict[str, int], errors: list[str]) -> None:
    for role in ("Drums", "Percussion", "Bass", "Guitar/Strings", "Keys"):
        if roles.get(role, 0) < (8 if role != "Guitar/Strings" else 16):
            errors.append(f"role {role!r} has {roles.get(role, 0)} loops")


def count_loadable_presets() -> int:
    loadable = 0
    for preset_path in sorted((ASSETS / "presets").glob("*.json")):
        preset = load(preset_path)
        if preset.get("type") != "sfz":
            continue
        sfz = ROOT / preset.get("sfz_path", "")
        if sfz.is_file() and "sample=" in sfz.read_text(encoding="utf-8", errors="ignore").lower():
            loadable += 1
    return loadable


def check_rows(rows: list[dict], by_name: dict, provenance: dict,
               errors: list[str]) -> tuple[int, dict[str, int]]:
    roles: dict[str, int] = {}
    hashes: set[str] = set()
    total_bytes = 0
    for row in rows:
        name = row.get("filename", "")
        role = row.get("role", "")
        roles[role] = roles.get(role, 0) + 1
        actual, size = check_audio(row, hashes, errors)
        total_bytes += size
        check_index(name, by_name.get(name, {}), errors)
        check_audition_headroom(name, by_name.get(name, {}), errors)
        check_provenance(name, actual, provenance.get(name, {}), errors)
    return total_bytes, roles


def report(errors: list[str], total_bytes: int, loadable: int) -> int:
    if errors:
        print(f"[check_f52_starter_pack] FAILED: {len(errors)} problem(s)")
        for problem in errors[:50]:
            print(f"  - {problem}")
        return 1
    print("[check_f52_starter_pack] SUCCESS: "
          f"48 decoded, hash-pinned loops ({total_bytes} bytes), role floor met; "
          f"{loadable} loadable SFZ presets audited.")
    return 0


def select_root() -> None:
    global ROOT, ASSETS, LOOPS
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", type=Path, default=ROOT,
                        help="Source or installed Tocco root containing assets/")
    ROOT = parser.parse_args().root.resolve()
    ASSETS = ROOT / "assets"
    LOOPS = ASSETS / "loops"


def main() -> int:
    select_root()
    errors: list[str] = []
    manifest = load(LOOPS / "STARTER_PACK.json")
    index = load(LOOPS / "loops_index.json")
    provenance = load(ASSETS / "PROVENANCE.json").get("loops", {})
    rows = manifest.get("loops", [])
    by_name = {row.get("filename"): row for row in index.get("loops", [])}
    if len(rows) != 48:
        errors.append(f"starter manifest has {len(rows)} loops, expected 48")
    total_bytes, roles = check_rows(rows, by_name, provenance, errors)
    check_role_floor(roles, errors)
    if total_bytes > 250 * 1024 * 1024:
        errors.append(f"starter audio is {total_bytes} bytes, above 250 MiB")
    loadable = count_loadable_presets()
    if loadable < 12:
        errors.append(f"only {loadable} SFZ presets have a loadable sample mapping; expected 12")
    return report(errors, total_bytes, loadable)


if __name__ == "__main__":
    sys.exit(main())
