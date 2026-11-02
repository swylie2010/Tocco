"""prune_test_leftovers.py -- keep finished test runs from filling Sowily's disk.

WHY: every E2E run makes a fresh folder under tests/temp (and some unit tests make one under
%TEMP%) and nothing ever removed them. On 2026-10-18 that was ~8.5 GB, the second time a test
quietly filled this disk (the first: 30 GB in September). Green tests say nothing about what a
run leaves behind, so this runs from preflight.ps1 before every build and test.

WHAT IT DOES: for each per-run folder (a name ending in a run id) whose newest file is more
than an hour old -- so a run in progress is never touched -- it deletes every file EXCEPT small
text evidence (.json / .txt / .log under 1 MB), then removes the folders left empty. A run's
report.json, which milestone notes cite as evidence, survives; its WAVs, songs and app data
do not. It never touches a fixed-name folder, a file tracked by git, or anything outside
tests/temp and the per-run Tocco folders in %TEMP%.

Run:  python tools/prune_test_leftovers.py            (prune, print a one-line summary)
      python tools/prune_test_leftovers.py --dry-run  (say what would go, delete nothing)
"""
import os
import re
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RUN_ID = r"[0-9a-z]{8,32}"
TESTS_TEMP_RUN = re.compile(r"^[a-z]\d\d[a-z0-9-]*-" + RUN_ID + r"$")              # f61-reverse-<id>, r31-score-<id>
SYSTEM_TEMP_RUN = re.compile(r"^(ToccoTest_[A-Za-z0-9_]+_[0-9a-f]{32}|tocco-f\d\d[a-z-]*-[0-9a-f]{32})$")
EVIDENCE_SUFFIXES = {".json", ".txt", ".log"}
EVIDENCE_MAX_BYTES = 1024 * 1024
QUIET_SECONDS = 3600                                                               # untouched for an hour = finished


def tracked_paths():
    """Files git tracks under tests/temp: never ours to delete."""
    try:
        out = subprocess.run(["git", "ls-files", "tests/temp"], cwd=ROOT, capture_output=True, text=True, timeout=60)
        return {(ROOT / line).resolve() for line in out.stdout.splitlines() if line}
    except (OSError, subprocess.SubprocessError):
        return None   # cannot tell what is tracked: prune nothing under tests/temp


def newest_write(folder):
    newest = folder.stat().st_mtime
    for path in folder.rglob("*"):
        try:
            newest = max(newest, path.stat().st_mtime)
        except OSError:
            pass
    return newest


def is_evidence(path):
    try:
        return path.suffix.lower() in EVIDENCE_SUFFIXES and path.stat().st_size <= EVIDENCE_MAX_BYTES
    except OSError:
        return True   # cannot read it: keep it


def trim(folder, tracked, dry_run):
    """Delete the bulk of one finished run folder; return bytes freed."""
    freed = 0
    for path in sorted(folder.rglob("*"), key=lambda p: len(p.parts), reverse=True):
        try:
            if path.is_file() and not is_evidence(path) and path.resolve() not in tracked:
                size = path.stat().st_size
                if not dry_run:
                    path.unlink()
                freed += size
            elif path.is_dir() and not dry_run and not any(path.iterdir()):
                path.rmdir()
        except OSError:
            pass   # locked or vanished: leave it for the next run
    if not dry_run and folder.exists() and not any(folder.iterdir()):
        folder.rmdir()
    return freed


def candidates(tracked):
    now = time.time()
    places = []
    if tracked is not None:
        places.append((ROOT / "tests" / "temp", TESTS_TEMP_RUN))
    places.append((Path(tempfile.gettempdir()), SYSTEM_TEMP_RUN))
    for base, pattern in places:
        if not base.is_dir():
            continue
        for folder in base.iterdir():
            if folder.is_dir() and pattern.match(folder.name) and now - newest_write(folder) > QUIET_SECONDS:
                yield folder


def main():
    dry_run = "--dry-run" in sys.argv
    tracked = tracked_paths()
    folders, freed = 0, 0
    for folder in candidates(tracked):
        got = trim(folder, tracked or set(), dry_run)
        if got:
            folders += 1
            freed += got
            if dry_run:
                print("would trim", folder, "{:.1f} MB".format(got / 1e6))
    verb = "would free" if dry_run else "freed"
    print("[prune_test_leftovers] {} {:.1f} MB from {} finished test run folder(s); reports kept".format(verb, freed / 1e6, folders))
    return 0


if __name__ == "__main__":
    sys.exit(main())
