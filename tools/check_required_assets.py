#!/usr/bin/env python3
"""
check_required_assets.py -- F76 stage 1. A build refuses, by name, an asset that is missing.

WHY THIS EXISTS
---------------
Before F76, deleting a shipped instrument sample from a checkout changed nothing a build
could see: preflight's asset gate (check_assets.py) checks what the provenance SAYS about
each file and how the audio MEASURES, and printed SUCCESS with the sample gone. The app
would then ship an instrument with a hole in it. This project has paid for that shape
before: an .sfz copied with none of its samples, every check green, the instrument
arriving EMPTY. An index is not an asset.

WHAT IT REFUSES
---------------
  1. A file that assets/PROVENANCE.json lists (every shipped loop and sound) but that is
     not on disk, or (sounds that record their size) whose size differs from the record.
  2. A sample an .sfz instrument under assets/sounds/ names but that is not on disk.
     Sample paths follow Tocco's own reader (src/common/SfzSamplePaths.h): a value runs
     to the next opcode, not the next space, and is relative to the .sfz's folder.
Each refusal names the file and what listed it. `--hash` also compares every recorded
SHA-256 (slower; part of the release checklist, not every build).

Run with no arguments from the repository root. `--self-test` runs the forgeries in
tests/fixtures/required_assets/ and requires every one to be refused by name.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
FIXTURES = REPO_ROOT / "tests" / "fixtures" / "required_assets"
OPCODE_AFTER_SPACE = re.compile(r"\s[A-Za-z0-9_]+=")


def sample_paths_in_line(line: str) -> list[str]:
    """Port of sfzSamplePathsInLine: 'sample=' preceded by start/space; value ends at the next opcode."""
    paths, pos = [], 0
    while True:
        pos = line.find("sample=", pos)
        if pos < 0:
            return paths
        if pos != 0 and not line[pos - 1].isspace():
            pos += 7
            continue
        start = pos + 7
        found = OPCODE_AFTER_SPACE.search(line, start)
        end = found.start() if found else len(line)
        value = line[start:end].rstrip()
        if value:
            paths.append(value)
        pos = end


COUNTS = {"listed": 0, "sfz": 0, "samples": 0}


def sfz_problems(assets: Path) -> list[str]:
    problems = []
    for sfz in sorted((assets / "sounds").rglob("*.sfz")):
        COUNTS["sfz"] += 1
        for number, raw in enumerate(sfz.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
            line = raw.split("//", 1)[0]
            for rel in sample_paths_in_line(line):
                COUNTS["samples"] += 1
                target = sfz.parent / rel.replace("\\", "/")
                if not target.is_file():
                    problems.append(f"{target.relative_to(assets.parent).as_posix()}: missing; "
                                    f"named by {sfz.relative_to(assets.parent).as_posix()} line {number}")
    return problems


def provenance_problems(assets: Path, check_hash: bool) -> list[str]:
    record = assets / "PROVENANCE.json"
    if not record.is_file():
        return [f"{record.relative_to(assets.parent).as_posix()}: missing; it lists every shipped asset"]
    data = json.loads(record.read_text(encoding="utf-8"))
    problems = []
    for folder in ("loops", "sounds"):
        for name, entry in (data.get(folder) or {}).items():
            COUNTS["listed"] += 1
            path = assets / folder / name
            shown = path.relative_to(assets.parent).as_posix()
            if not path.is_file():
                problems.append(f"{shown}: missing; listed in assets/PROVENANCE.json ({folder})")
                continue
            size = entry.get("bytes")
            if isinstance(size, int) and path.stat().st_size != size:
                problems.append(f"{shown}: {path.stat().st_size} bytes, but PROVENANCE.json records {size}")
            digest = entry.get("sha256")
            if check_hash and digest and hashlib.sha256(path.read_bytes()).hexdigest() != digest:
                problems.append(f"{shown}: SHA-256 differs from PROVENANCE.json")
    return problems


def check(assets: Path, check_hash: bool = False) -> list[str]:
    return provenance_problems(assets, check_hash) + sfz_problems(assets)


def self_test() -> int:
    """Green must pass; every forge_* must be refused, naming the file its README says."""
    failures = []
    green = check(FIXTURES / "green" / "assets", check_hash=True)
    if green:
        failures.append(f"green fixture refused: {green[0]}")
    forges = sorted(p for p in FIXTURES.glob("forge_*") if p.is_dir())
    for forge in forges:
        expected = (forge / "EXPECT.txt").read_text(encoding="utf-8").strip()
        found = check(forge / "assets", check_hash=True)
        if not any(expected in line for line in found):
            failures.append(f"{forge.name}: expected a refusal naming '{expected}', got {found or 'nothing'}")
    if not forges:
        failures.append("no forge_* fixtures found: a gate never seen refusing proves nothing")
    for failure in failures:
        print(f"[check_required_assets] SELF-TEST FAILED: {failure}")
    if not failures:
        print(f"[check_required_assets] self-test passed: green accepted, {len(forges)} forgeries refused by name.")
    return 1 if failures else 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[1])
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--hash", action="store_true", help="also compare every recorded SHA-256")
    parser.add_argument("--assets", type=Path, default=REPO_ROOT / "assets")
    args = parser.parse_args()
    if args.self_test:
        return self_test()
    problems = check(args.assets, args.hash)
    for problem in problems[:40]:
        print(f"[check_required_assets] MISSING: {problem}")
    if len(problems) > 40:
        print(f"[check_required_assets] ... and {len(problems) - 40} more")
    if problems:
        print(f"[check_required_assets] REFUSED: {len(problems)} required asset problem(s). First: {problems[0]}")
        return 1
    print(f"[check_required_assets] ACCEPTED: all {COUNTS['listed']} files PROVENANCE.json lists and all {COUNTS['samples']} "
          f"sample references in {COUNTS['sfz']} .sfz instruments are present"
          + (" and match their SHA-256." if args.hash else " (sizes checked; --hash for SHA-256)."))
    return 0


if __name__ == "__main__":
    sys.exit(main())
