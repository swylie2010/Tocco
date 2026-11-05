"""Give each original 24/25/30fps movie literal clicks through the real app.
Run through run.ps1 with --fixtures pointing to an explicit passing native fixture
folder. Independent FFmpeg verifies start/middle/end flashes and audio landmarks.
"""
import argparse
import array
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import uuid
import wave
from test_f72_take_away import App
from test_f77_movie import wait_job, imported


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--fixtures", required=True)
    parser.add_argument("--ffmpeg-dir", required=True)
    args = parser.parse_args()
    fixtures = Path(args.fixtures).resolve()
    root = Path("tests/temp").resolve() / ("f77-rates-" + uuid.uuid4().hex)
    root.mkdir()
    report = {"root": str(root), "rates": []}
    for fps in (24, 25, 30):
        source = fixtures / f"flash-{fps}.mp4"
        original_hash = hashlib.sha256(source.read_bytes()).hexdigest()
        folder = root / str(fps)
        folder.mkdir()
        clicks = folder / "literal-clicks.wav"
        samples = array.array("h", [0]) * 96000
        for sample in (9600, 48000, 86400):
            samples[sample] = 24575
        with wave.open(str(clicks), "wb") as wav:
            wav.setnchannels(1)
            wav.setsampwidth(2)
            wav.setframerate(48000)
            wav.writeframes(samples.tobytes())
        app = App(folder, folder / "profile")
        try:
            app.command("new_project", {"unsaved": "discard"})
            app.command("save_project", {"path": str(folder / "song.tocco")})
            app.command("add_track", {"id": "clicks", "type": "audio", "name": "Literal clicks"})
            app.command("import_audio_file", {"track_id": "clicks", "file_path": str(clicks),
                                             "start_beat": 0, "loop_bpm_policy": "ignore"})
            wait_job(app, "import_movie", {"path": str(source), "reference_audio": False})
            movie = imported(app)
            assert abs(movie["frame_rate"] - fps) < .01
            destination = folder / f"numbered-flash-click-{fps}.mp4"
            wait_job(app, "export_movie_soundtrack", {"destination": str(destination),
                     "mix_original": False, "movie_output": True})
            assert hashlib.sha256(source.read_bytes()).hexdigest() == original_hash
        finally:
            app.close()
        def video_essence(file):
            extracted = subprocess.run([str(Path(args.ffmpeg_dir) / "ffmpeg.exe"), "-v", "error",
                "-i", str(file), "-map", "0:v:0", "-c:v", "copy", "-bsf:v", "h264_mp4toannexb",
                "-f", "h264", "pipe:1"], capture_output=True, timeout=45)
            assert extracted.returncode == 0, extracted.stderr.decode(errors="replace")
            return hashlib.sha256(extracted.stdout).hexdigest()
        source_video_hash, delivered_video_hash = video_essence(source), video_essence(destination)
        assert delivered_video_hash == source_video_hash, "Compressed video changed during movie export"
        measurement = folder / "external-measurement.json"
        result = subprocess.run([sys.executable, str(Path(__file__).with_name("verify_f77_media.py")),
            "--movie", str(destination), "--ffmpeg-dir", args.ffmpeg_dir, "--report", str(measurement),
            "--fps", str(fps)], capture_output=True, text=True, timeout=180)
        (folder / "external.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        report["rates"].append({"fps": fps, "source": str(source), "source_sha256": original_hash,
                               "compressed_video_sha256": source_video_hash,
                               "movie": str(destination), "external_exit": result.returncode,
                               "measurement": str(measurement)})
        (root / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
        assert result.returncode == 0, result.stdout + result.stderr
    # Prove the external measurement rejects its intended fault, not just a
    # malformed container: this playable copy has one second of added audio delay.
    bad = root / "one-second-audio-error.mp4"
    result = subprocess.run([str(Path(args.ffmpeg_dir) / "ffmpeg.exe"), "-v", "error", "-y",
        "-i", str(root / "25/numbered-flash-click-25.mp4"), "-c:v", "copy", "-af", "adelay=1000:all=1",
        "-c:a", "aac", "-t", "2", str(bad)], capture_output=True, timeout=45)
    assert result.returncode == 0, result.stderr.decode(errors="replace")
    rejected = subprocess.run([sys.executable, str(Path(__file__).with_name("verify_f77_media.py")),
        "--movie", str(bad), "--ffmpeg-dir", args.ffmpeg_dir, "--report", str(root / "negative-measurement.json")],
        capture_output=True, text=True, timeout=180)
    (root / "negative.log").write_text(rejected.stdout + rejected.stderr, encoding="utf-8")
    assert rejected.returncode != 0 and "No audio landmark near 0.2s" in rejected.stderr, rejected.stderr
    report["external_one_second_error_detected"] = True
    report["negative_fixture"] = str(bad)
    (root / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
