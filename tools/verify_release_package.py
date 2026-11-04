#!/usr/bin/env python3
"""
F80 — Release Package Verifier (`tools/verify_release_package.py`).

Verifies that an installed Tocco release directory or ZIP archive:
  1. Contains a valid `package-manifest.json` (`tocco.package-manifest.1`);
  2. Every file listed in `package-manifest.json` exists on disk with exact size and SHA-256;
  3. No unlisted files or test-only binaries (`Tocco_testing.exe`, `ToccoMovieFaultWorker.exe`,
     `unit_tests.exe`, `mock_*`) exist in the installed package;
  4. All required bundled sound assets, SFZ instruments, loops, presets, lessons, companion UI,
     help topics, and release documentation exist and match `assets/PROVENANCE.json` hashes;
  5. `Tocco.exe` matches `--expected-exe-sha256` when supplied (refusing wrong executable identity).
"""

from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import sys
import tempfile
import zipfile
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

import check_required_assets  # noqa: E402

REQUIRED_PACKAGE_FILES = [
    "Tocco.exe",
    "ToccoMovieWorker.exe",
    "verovio.dll",
    "README.md",
    "MANUAL.md",
    "tocco-mcp.exe",
    "tools-catalogue.json",
    "THIRD-PARTY-NOTICES.txt",
    "developer/CAPABILITIES.md",
    "developer/RELEASE-NOTES-0.1.0.md",
    "developer/RELEASING.md",
    "developer/MOVIES.md",
    "developer/REMOTE.md",
    "assets/PROVENANCE.json",
    "assets/help/first-hour.md",
    "assets/lessons/AUTHORING.md",
    "assets/remote/index.html",
    "assets/remote/app.js",
    "assets/remote/styles.css",
    "assets/remote/manifest.json",
]

FORBIDDEN_TEST_PATTERNS = (
    "Tocco_testing.exe",
    "ToccoMovieFaultWorker.exe",
    "MovieFaultWorker.exe",
    "unit_tests.exe",
)


def sha256_of_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(65536), b""):
            digest.update(chunk)
    return digest.hexdigest().lower()


def verify_installed_directory(
    installed_dir: Path,
    expected_exe_sha256: str | None = None,
) -> tuple[bool, list[str], dict]:
    errors: list[str] = []
    summary: dict = {
        "installed_dir": str(installed_dir),
        "manifest_file_count": 0,
        "tocco_exe_sha256": "",
        "lesson_count": 0,
    }

    if not installed_dir.is_dir():
        return False, [f"RELEASE PACKAGE REFUSED: installed directory not found: {installed_dir}"], summary

    manifest_path = installed_dir / "package-manifest.json"
    if not manifest_path.is_file():
        return False, [f"RELEASE PACKAGE REFUSED: missing package-manifest.json in {installed_dir}"], summary

    try:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    except Exception as exc:
        return False, [f"RELEASE PACKAGE REFUSED: invalid package-manifest.json JSON: {exc}"], summary

    if manifest.get("schema") not in (1, "tocco.package-manifest.1") or manifest.get("application", "Tocco") != "Tocco":
        errors.append(
            f"RELEASE PACKAGE REFUSED: unexpected manifest schema '{manifest.get('schema')}' / "
            f"application '{manifest.get('application')}' (expected schema=1, application='Tocco')."
        )

    files_list = manifest.get("files")
    if not isinstance(files_list, list) or not files_list:
        return False, ["RELEASE PACKAGE REFUSED: package-manifest.json contains no 'files' entries."], summary

    manifest_by_path: dict[str, dict] = {}
    for entry in files_list:
        rel_path = str(entry.get("path", "")).replace("\\", "/")
        if not rel_path:
            errors.append("RELEASE PACKAGE REFUSED: manifest entry with empty path.")
            continue
        manifest_by_path[rel_path] = entry
        full_path = installed_dir / rel_path
        if not full_path.is_file():
            errors.append(f"RELEASE PACKAGE REFUSED: missing packaged file '{rel_path}'.")
            continue
        actual_size = full_path.stat().st_size
        expected_size = int(entry.get("bytes", entry.get("size", -1)))
        if expected_size >= 0 and actual_size != expected_size:
            errors.append(
                f"RELEASE PACKAGE REFUSED: size mismatch for '{rel_path}' "
                f"(expected {expected_size} bytes, got {actual_size} bytes)."
            )
        actual_sha = sha256_of_file(full_path)
        expected_sha = str(entry.get("sha256", "")).lower()
        if expected_sha and actual_sha != expected_sha:
            errors.append(
                f"RELEASE PACKAGE REFUSED: SHA-256 mismatch for '{rel_path}' "
                f"(expected {expected_sha}, got {actual_sha})."
            )

    summary["manifest_file_count"] = len(manifest_by_path)

    # Check for unlisted files or forbidden test binaries
    for disk_file in sorted(installed_dir.rglob("*")):
        if not disk_file.is_file():
            continue
        rel = disk_file.relative_to(installed_dir).as_posix()
        if rel == "package-manifest.json":
            continue
        if disk_file.name in FORBIDDEN_TEST_PATTERNS or disk_file.name.startswith("mock_"):
            errors.append(f"RELEASE PACKAGE REFUSED: forbidden test binary present in release package: '{rel}'.")
        if rel not in manifest_by_path:
            errors.append(f"RELEASE PACKAGE REFUSED: unlisted file present in installed package: '{rel}'.")

    # Check required files
    for req_rel in REQUIRED_PACKAGE_FILES:
        req_path = installed_dir / req_rel
        if not req_path.is_file():
            errors.append(f"RELEASE PACKAGE REFUSED: required release file missing: '{req_rel}'.")
        elif req_path.stat().st_size == 0:
            errors.append(f"RELEASE PACKAGE REFUSED: required release file is empty (0 bytes): '{req_rel}'.")

    # Check executable identity
    exe_path = installed_dir / "Tocco.exe"
    if exe_path.is_file():
        actual_exe_sha = sha256_of_file(exe_path)
        summary["tocco_exe_sha256"] = actual_exe_sha
        if expected_exe_sha256:
            norm_expected = expected_exe_sha256.strip().lower()
            if actual_exe_sha != norm_expected:
                errors.append(
                    f"RELEASE PACKAGE REFUSED: wrong executable identity for 'Tocco.exe' "
                    f"(expected SHA-256 {norm_expected}, got {actual_exe_sha})."
                )

    # Check bundled sound/instrument/loop assets and provenance hashes
    assets_dir = installed_dir / "assets"
    asset_errors = check_required_assets.check(assets_dir, check_hash=True)
    for ae in asset_errors:
        errors.append(f"RELEASE PACKAGE REFUSED: sound/asset integrity error: {ae}")

    # Check 16 starter lessons
    lessons_dir = installed_dir / "assets" / "lessons"
    lesson_files = sorted(lessons_dir.glob("*.json")) if lessons_dir.is_dir() else []
    summary["lesson_count"] = len(lesson_files)
    if len(lesson_files) < 16:
        errors.append(
            f"RELEASE PACKAGE REFUSED: expected at least 16 bundled starter lessons in assets/lessons/, found {len(lesson_files)}."
        )

    return len(errors) == 0, errors, summary


def main() -> int:
    parser = argparse.ArgumentParser(description="Verify F80 Tocco release package integrity.")
    parser.add_argument("--installed", type=Path, help="Path to extracted/installed Tocco directory.")
    parser.add_argument("--zip", type=Path, help="Path to packaged Tocco release .zip archive.")
    parser.add_argument("--expected-exe-sha256", type=str, default=None, help="Expected SHA-256 of Tocco.exe.")
    parser.add_argument("--json-out", type=Path, default=None, help="Optional path to write verification JSON report.")
    args = parser.parse_args()

    if not args.installed and not args.zip:
        print("ERROR: Specify --installed <dir> or --zip <archive.zip>.", file=sys.stderr)
        return 2

    temp_extract_dir: tempfile.TemporaryDirectory[str] | None = None
    try:
        target_dir = args.installed
        if args.zip:
            if not args.zip.is_file():
                print(f"RELEASE PACKAGE REFUSED: zip archive not found: {args.zip}", file=sys.stderr)
                return 1
            temp_extract_dir = tempfile.TemporaryDirectory(prefix="tocco_verify_pkg_")
            extract_root = Path(temp_extract_dir.name)
            with zipfile.ZipFile(args.zip, "r") as zf:
                zf.extractall(extract_root)
            candidates = list(extract_root.rglob("package-manifest.json"))
            if not candidates:
                print(f"RELEASE PACKAGE REFUSED: no package-manifest.json inside {args.zip}", file=sys.stderr)
                return 1
            target_dir = candidates[0].parent

        assert target_dir is not None
        ok, errors, summary = verify_installed_directory(target_dir, args.expected_exe_sha256)
        report = {
            "ok": ok,
            "errors": errors,
            "summary": summary,
        }
        if args.json_out:
            args.json_out.parent.mkdir(parents=True, exist_ok=True)
            args.json_out.write_text(json.dumps(report, indent=2), encoding="utf-8")

        if not ok:
            for err in errors:
                print(err, file=sys.stderr)
            return 1

        print(
            f"RELEASE PACKAGE VERIFIED: {summary['manifest_file_count']} manifest files, "
            f"{summary['lesson_count']} lessons, Tocco.exe sha256={summary['tocco_exe_sha256']}"
        )
        return 0
    finally:
        if temp_extract_dir is not None:
            shutil.rmtree(temp_extract_dir.name, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
