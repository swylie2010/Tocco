"""Real isolated-installation missing-codec-helper fault and recovery.
Set TOCCO_TEST_EXE to that installation's Tocco.exe; run through run.ps1.
Only the explicitly named installation's helper is temporarily moved, then restored.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import uuid
import wave
from test_f72_take_away import App, EXE
from test_f77_movie import wait_job, imported, metadata


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--installation", required=True)
    parser.add_argument("--movie", required=True)
    args = parser.parse_args()
    installation = Path(args.installation).resolve()
    assert EXE.parent == installation and EXE.name.lower() == "tocco.exe"
    assert installation != Path("build/Release").resolve(), "Use an isolated package, not the working build"
    assert installation != Path("build/Debug").resolve(), "Use an isolated package, not the working build"
    helper = installation / "ToccoMovieWorker.exe"
    backup = installation / "ToccoMovieWorker.f77-disabled"
    assert helper.is_file() and not backup.exists()
    expected = hashlib.sha256(helper.read_bytes()).hexdigest()
    root = Path("tests/temp").resolve() / ("f77-missing-worker-" + uuid.uuid4().hex)
    root.mkdir()
    app = App(root, root / "profile")
    report = {"installation": str(installation), "helper_sha256": expected}
    try:
        app.command("new_project", {"unsaved": "discard"})
        app.command("save_project", {"path": str(root / "song.tocco")})
        wait_job(app, "import_movie", {"path": str(Path(args.movie).resolve()), "reference_audio": False})
        before = imported(app)
        destination = root / "preserve.wav"
        original = b"Original destination must survive missing codec helper"
        destination.write_bytes(original)
        helper.rename(backup)
        try:
            report["refusal"] = wait_job(app, "export_movie_soundtrack", {"destination": str(destination),
                "mix_original": False, "movie_output": False}, success=False)
            assert "worker is missing" in report["refusal"]["error"].lower(), report["refusal"]
            assert destination.read_bytes() == original
            assert metadata(app) == before
            report["destination_and_song_preserved"] = True
        finally:
            assert not helper.exists(), "Unexpected helper replacement; original backup retained"
            backup.rename(helper)
        assert hashlib.sha256(helper.read_bytes()).hexdigest() == expected
        report["recovery"] = wait_job(app, "export_movie_soundtrack", {"destination": str(destination),
            "mix_original": False, "movie_output": False})
        with wave.open(str(destination), "rb") as wav:
            assert wav.getframerate() == 48000 and wav.getnchannels() == 2 and wav.getnframes() == 96000
        report["restored_helper_and_recovered"] = True
    finally:
        app.close()
        (root / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
