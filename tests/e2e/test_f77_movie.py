"""F77 real MCP movie workflow. Original generated H264/AAC, no user media.
Run through run.ps1 after a current Release build. Fixture comes from an explicit manifest written by the current native test.
Optional existing ffprobe independently inspects output; absence remains unverified. Jobs and subprocesses
have deadlines; report and movies remain in tests/temp/f77-e2e-*.
"""
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time
import uuid
import wave
from pathlib import Path
from test_f72_take_away import App, ffprobe


def external(args):
    result = subprocess.run([str(a) for a in args], capture_output=True, text=True,
                            encoding="utf-8", timeout=45)
    assert result.returncode == 0, result.stderr[-3000:]
    return result.stdout


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def metadata(app):
    result = app.call("get_movie")
    text = result["content"][0]["text"]
    assert not result.get("isError", False), result
    return json.JSONDecoder().raw_decode(text.lstrip())[0]


def wait_job(app, command, args, success=True):
    queued = app.command(command, args)
    result = app.job(queued["created_id"], seconds=60)
    assert (result["status"].lower() == "done") == success, result
    return result


def imported(app):
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        movie = metadata(app)
        if movie and movie.get("path"):
            return movie
        time.sleep(0.05)
    raise AssertionError("Import job finished but movie command never reached the song")


def run():
    root = Path("tests/temp").resolve() / ("f77-e2e-" + uuid.uuid4().hex)
    root.mkdir(parents=True)
    manifest_path = Path(os.environ.get("TOCCO_F77_FIXTURE_MANIFEST", "tests/temp/f77-fixtures.json"))
    assert manifest_path.is_file(), "Run the current native F77 fixture test first; fixture manifest missing"
    manifest = json.loads(manifest_path.read_text(encoding="utf-8-sig"))
    fixture = Path(manifest["audio_movie"])
    assert fixture.is_file() and digest(fixture) == manifest["sha256"], "Fixture identity differs from manifest"
    source_folder = root.with_name(root.name + "-fixture-source")
    source_folder.mkdir()
    source = source_folder / "original-flash-click.mp4"
    shutil.copy2(fixture, source)
    probe = ffprobe()
    original_hash = digest(source)
    report = {"root": str(root), "source_sha256": original_hash, "external_probe": str(probe) if probe else "unavailable; external playback remains unverified", "fixture_manifest": str(manifest_path)}
    app = App(root, root / "app-data")
    try:
        song = root / "song.tocco"
        app.command("new_project", {"unsaved": "discard"})
        app.command("save_project", {"path": str(song)})
        report["import"] = wait_job(app, "import_movie", {"path": str(source), "reference_audio": True})
        movie = imported(app)
        assert movie["width"] == manifest["width"] and movie["height"] == manifest["height"], movie
        assert abs(movie["duration_seconds"] - 2) < 0.1 and movie["has_audio"], movie
        assert movie["identity"] == original_hash, movie
        app.command("set_movie_offset", {"seconds": 0.5})
        assert metadata(app)["offset_seconds"] == 0.5
        app.command("undo")
        assert metadata(app)["offset_seconds"] == 0
        app.command("redo")
        app.command("save_project", {"path": str(song)})
        app.command("new_project", {"unsaved": "discard"})
        app.command("load_project", {"unsaved": "discard", "path": str(song)})
        reopened = metadata(app)
        assert reopened["identity"] == original_hash and reopened["offset_seconds"] == 0.5, reopened
        for movie_output, filename in ((False, "soundtrack.wav"), (True, "soundtrack.mp4")):
            target = root / filename
            report[filename] = wait_job(app, "export_movie_soundtrack", {
                "destination": str(target), "mix_original": True, "movie_output": movie_output})
            assert target.is_file() and target.stat().st_size > 100, "Export did not deliver a media file"
            if probe:
                info = json.loads(external([probe, "-v", "error", "-show_streams", "-show_format", "-of", "json", target]))
                assert abs(float(info["format"]["duration"]) - 2) < 0.12, info
                assert any(s["codec_type"] == "audio" for s in info["streams"]), info
                if movie_output:
                    assert any(s["codec_type"] == "video" and s["codec_name"] == "h264" for s in info["streams"]), info
                report[filename]["probe"] = info
            elif not movie_output:
                with wave.open(str(target), "rb") as wav:
                    assert wav.getnchannels() == 2 and wav.getframerate() == 48000
                    assert abs(wav.getnframes() / wav.getframerate() - 2) < 0.01
                report[filename]["independent_wav_parse"] = True
            else:
                report[filename]["external_playback"] = "pending; no ffprobe installed"
        assert digest(source) == original_hash, "Export modified the source movie"
        bad = root / "unsupported.mp4"
        bad.write_bytes(b"This is deliberately not a movie")
        report["unsupported"] = wait_job(app, "import_movie", {"path": str(bad)}, success=False)
        assert metadata(app) == reopened, "Rejected input changed the movie"
        owned = root / reopened["path"]
        assert owned.resolve() != source.resolve(), "Import failed to own its movie copy"
        previous = owned.read_bytes()
        destination = root / "preserve.wav"
        destination.write_bytes(b"old destination must survive")
        try:
            # A valid empty MP4 free box changes identity without corrupting the
            # media: this must reach the changed-source guard, not codec refusal.
            owned.write_bytes(previous + b"\x00\x00\x00\x08free")
            report["changed_source"] = wait_job(app, "export_movie_soundtrack", {
                "destination": str(destination), "mix_original": False, "movie_output": False}, success=False)
            assert "changed" in report["changed_source"]["error"].lower(), report["changed_source"]
            assert destination.read_bytes() == b"old destination must survive"
        finally:
            owned.write_bytes(previous)
        report["automated_workflow_passed"] = True
    finally:
        app.close()
        (root / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    try:
        run()
    except Exception as error:
        print("F77 E2E FAILED:", repr(error))
        sys.exit(1)

