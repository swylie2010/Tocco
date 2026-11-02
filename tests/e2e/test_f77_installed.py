"""Exercise a verified extracted installation with cwd/profile/song outside the checkout.
Run through run.ps1 after package.ps1; this owns no existing user installation.
"""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import uuid

REPO = Path(__file__).resolve().parents[2]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--installation", required=True)
    parser.add_argument("--manifest", required=True)
    parser.add_argument("--movie", required=True)
    args = parser.parse_args()
    installation = Path(args.installation).resolve(strict=True)
    assert not installation.is_relative_to(REPO), "Installed qualification must not discover checkout fallbacks"
    exe = installation / "Tocco.exe"
    assert exe.is_file() and (installation / "ToccoMovieWorker.exe").is_file()
    assert (installation / "developer/MOVIES.md").is_file(), "Installed codec/dependency declaration is missing"
    env = dict(os.environ, TOCCO_TEST_EXE=str(exe),
               TOCCO_F77_FIXTURE_MANIFEST=str(Path(args.manifest).resolve(strict=True)))
    env["PATH"] = str(Path(os.environ["SystemRoot"]) / "System32")
    assert shutil.which("ffmpeg", path=env["PATH"]) is None
    root = REPO / "tests/temp" / ("f77-installed-" + uuid.uuid4().hex)
    root.mkdir()
    report = {"installation": str(installation), "cwd": str(installation),
              "runtime_path": env["PATH"], "ffmpeg_on_runtime_path": False, "steps": []}
    steps = [("workflow", [str(Path(__file__).resolve().with_name("test_f77_movie.py"))]),
             ("missing-worker", [str(Path(__file__).resolve().with_name("test_f77_missing_worker.py")),
                "--installation", str(installation), "--movie", str(Path(args.movie).resolve(strict=True))])]
    for name, arguments in steps:
        result = subprocess.run([sys.executable, *arguments], cwd=installation, env=env,
                                capture_output=True, text=True, encoding="utf-8", timeout=180)
        log = root / (name + ".log")
        log.write_text(result.stdout + result.stderr, encoding="utf-8")
        report["steps"].append({"name": name, "exit": result.returncode, "log": str(log)})
        (root / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
        assert result.returncode == 0, result.stdout + result.stderr
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
