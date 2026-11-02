"""Bounded external FFplay fixture for visible F77 inspection.
Run through run.ps1. It closes only its own player after STOP or90seconds.
Playback is observed through computer-use; independent sync measurement is separate.
"""
import argparse
import json
from pathlib import Path
import subprocess
import time


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--movie", required=True)
    parser.add_argument("--player", required=True)
    parser.add_argument("--root", required=True)
    args = parser.parse_args()
    root = Path(args.root).resolve()
    root.mkdir(parents=True, exist_ok=False)
    with (root / "player.log").open("w", encoding="utf-8") as log:
        process = subprocess.Popen([str(Path(args.player).resolve()), "-loglevel", "info", "-loop", "0",
            "-volume", "25", "-window_title", "F77 external playback", "-x", "640", "-y", "384",
            str(Path(args.movie).resolve())], stdout=log, stderr=log)
        try:
            (root / "ready.json").write_text(json.dumps({"pid": process.pid, "movie": args.movie,
                "player": args.player, "deadline_seconds": 90}), encoding="utf-8")
            deadline = time.monotonic() + 90
            while time.monotonic() < deadline and not (root / "STOP").exists():
                assert process.poll() is None, "External player exited before observation ended"
                time.sleep(.1)
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=5)
    print("Owned external player closed after STOP or its fixed deadline.")


if __name__ == "__main__":
    main()
