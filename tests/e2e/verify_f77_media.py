"""Independent FFmpeg measurement of the original F77 flash/click fixture.
Run through run.ps1. This parses/decodes media; visible player acceptance is separate.
"""
import argparse
import array
import hashlib
import json
from pathlib import Path
import subprocess


def run(command):
    result = subprocess.run([str(x) for x in command], capture_output=True, timeout=45)
    assert result.returncode == 0, result.stderr.decode(errors="replace")[-3000:]
    return result.stdout


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--movie", required=True)
    parser.add_argument("--ffmpeg-dir", required=True)
    parser.add_argument("--report", required=True)
    parser.add_argument("--fps", type=int, choices=(24, 25, 30), default=25)
    args = parser.parse_args()
    movie, binaries = Path(args.movie).resolve(), Path(args.ffmpeg_dir)
    ffmpeg, ffprobe = binaries / "ffmpeg.exe", binaries / "ffprobe.exe"
    metadata = json.loads(run([ffprobe, "-v", "error", "-show_streams", "-show_format", "-of", "json", movie]))
    video = next(x for x in metadata["streams"] if x["codec_type"] == "video")
    audio = next(x for x in metadata["streams"] if x["codec_type"] == "audio")
    assert video["codec_name"] == "h264" and audio["codec_name"] == "aac"
    assert (video["width"], video["height"]) == (160, 96)
    assert 1.9 < float(metadata["format"]["duration"]) < 2.1
    frames = json.loads(run([ffprobe, "-v", "error", "-select_streams", "v:0", "-show_frames",
                            "-show_entries", "frame=best_effort_timestamp_time", "-of", "json", movie]))["frames"]
    pixels = run([ffmpeg, "-v", "error", "-i", movie, "-map", "0:v:0", "-fps_mode", "passthrough",
                  "-f", "rawvideo", "-pix_fmt", "rgb24", "pipe:1"])
    size = 160 * 96 * 3
    assert len(pixels) == len(frames) * size
    flashes = []
    for index, frame in enumerate(frames):
        offset = index * size + (48 * 160 + 80) * 3
        red, green, blue = pixels[offset:offset + 3]
        if green > 180 and red < 100 and blue < 100:
            flashes.append(float(frame["best_effort_timestamp_time"]))
    samples = array.array("f", run([ffmpeg, "-v", "error", "-i", movie, "-map", "0:a:0",
                                    "-ar", "48000", "-ac", "1", "-f", "f32le", "pipe:1"]))
    measurements = []
    for expected in (0.2, 1.0, 1.8):
        assert flashes, "No green flash decoded by the independent reader"
        flash = min(flashes, key=lambda value: abs(value - expected))
        begin, end = int((expected - .1) * 48000), int((expected + .1) * 48000)
        peak = max(range(begin, end), key=lambda index: abs(samples[index]))
        click = peak / 48000
        assert abs(samples[peak]) > .1, f"No audio landmark near {expected}s"
        measurements.append({"expected_seconds": expected, "flash_seconds": flash,
                             "click_seconds": click, "click_peak": abs(samples[peak]),
                             "av_difference_seconds": click - flash})
    report = {"movie": str(movie), "sha256": hashlib.sha256(movie.read_bytes()).hexdigest(),
              "reader": run([ffmpeg, "-version"]).decode().splitlines()[0],
              "metadata": metadata, "landmarks": measurements, "limit_seconds": 1 / args.fps,
              "external_visible_playback": "not measured by this script"}
    Path(args.report).write_text(json.dumps(report, indent=2), encoding="utf-8")
    for point in measurements:
        expected_frame_time = round(point["expected_seconds"] * args.fps) / args.fps
        assert abs(point["flash_seconds"] - expected_frame_time) < .001, f"Wrong flash landmark: {point}"
        assert abs(point["click_seconds"] - point["expected_seconds"]) <= 1 / args.fps, point
        assert abs(point["av_difference_seconds"]) <= 1 / args.fps, point
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
