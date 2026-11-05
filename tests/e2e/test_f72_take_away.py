"""F72 -- A Song You Can Take Away, through the real app over MCP (C39, C40, C41).

Every run uses a fresh temporary project root AND a fresh app-data folder (a clean user profile),
no personal audio, no audio device. The audio is a generated test tone. Three parts:

  1. CRASH AT EVERY STEP OF A SAVE. A song is saved complete (120 BPM). A second copy of Tocco
     opens it, changes the tempo to 140, adds a clip, and saves -- and is killed (TOCCO_TEST_SAVE_CRASH_AT,
     test copy only) at one named step: staged, media, jobs, undo, marker, project. A THIRD fresh
     process then opens the song. Before the song file is installed the song must open at 120 and
     the cut-off save must be named; after it, at 140 and "nothing was lost". Never a mixture.
  2. UNICODE AND A LONG PATH, MOVED TO ANOTHER ROOT. A song in a folder named with accents,
     CJK and a symbol, nested past Windows' old 260-character limit, is saved, archived, the archive
     MOVED into a different project root, and opened by a fresh process with its own clean profile.
     Its export must be byte-identical to the original's. Then one carried sound is deleted from a
     second copy of the archive (the planted defect) and the same check must FAIL: the open names
     the missing file and the export differs.
  3. OUTSIDE DECODING. Each format the app offers is exported through the agent route and read
     back by ffprobe/ffmpeg -- not by Tocco and not by Windows Media Foundation -- at the rate,
     channel count, sample format and (for MP3/AAC) bitrate that was asked for.

Run only through run.ps1:  pwsh -File run.ps1 -TimeoutMinutes 30 python tests/e2e/test_f72_take_away.py
Writes tests/temp/f72-*/report.json. Cost: ~12 short app launches; at most ~2 MB of audio, deleted.
"""
import json
import math
import os
import shutil
import struct
import subprocess
import sys
import time
import uuid
import wave
from pathlib import Path

from harness import StreamQueue, send_json_rpc, terminate_and_wait, parse_or_fail

EXE = Path(os.environ.get("TOCCO_TEST_EXE", "build/Release/Tocco_testing.exe")).resolve()
FFMPEG_DIRS = [Path(os.environ.get("LOCALAPPDATA", "")) / "Programs/kdenlive/bin"]
STEPS = ["staged", "media", "jobs", "undo", "marker", "project"]


class App:
    """One isolated Tocco process: its own project root and its own app-data (a clean profile)."""

    def __init__(self, root, app_data, crash_at=None):
        env = dict(os.environ, TOCCO_APP_DATA_ROOT=str(app_data))
        env.pop("TOCCO_TEST_SAVE_CRASH_AT", None)
        if crash_at:
            env["TOCCO_TEST_SAVE_CRASH_AT"] = crash_at
        self.process = subprocess.Popen([str(EXE), "--headless", "--project-root", str(root)],
                                        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                        text=True, encoding="utf-8", env=env)
        self.process.stdout_queue = StreamQueue(self.process.stdout)
        self.process.stderr_queue = StreamQueue(self.process.stderr)
        self.count = 0
        send_json_rpc(self.process, {"jsonrpc": "2.0", "id": 0, "method": "initialize", "params": {}})

    def call(self, name, args=None, timeout=30.0):
        self.count += 1
        reply = send_json_rpc(self.process, {"jsonrpc": "2.0", "id": self.count, "method": "tools/call",
                                             "params": {"name": name, "arguments": args or {}}}, timeout=timeout)
        assert "error" not in reply, reply
        return reply["result"]

    def command(self, name, args=None, expect=True):
        result = self.call("dispatch_command", {"command_name": name, "arguments": args or {}})
        assert result["success"] == expect, (name, result)
        return result

    def text(self, result):
        return result["content"][0]["text"]

    def job(self, job_id, seconds=60):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            job = parse_or_fail(self.text(self.call("get_job", {"job_id": job_id})), "F72 job " + job_id)
            if job["status"].lower() not in ("queued", "running"):
                return job
            time.sleep(0.05)
        raise AssertionError("F72: job %s did not finish within %d s" % (job_id, seconds))

    def bpm(self):
        return parse_or_fail(self.text(self.call("get_shadow_state")), "F72 state")["project_metadata"]["bpm"]

    def close(self):
        terminate_and_wait(self.process, name="F72 isolated app")


def write_tone(path, hz, seconds=1.0, rate=44100):
    path.parent.mkdir(parents=True, exist_ok=True)
    with wave.open(str(path), "wb") as out:
        out.setnchannels(1)
        out.setsampwidth(2)
        out.setframerate(rate)
        frames = b"".join(struct.pack("<h", int(12000 * math.sin(2 * math.pi * hz * i / rate))) for i in range(int(seconds * rate)))
        out.writeframes(frames)


def song_with_clip(app, root, wav_name, hz):
    """A new song with one imported tone clip; `root` must be inside the app's project root."""
    write_tone(root / "incoming" / wav_name, hz)
    app.command("new_project", {"unsaved": "discard"})
    app.command("set_tempo", {"bpm": 120})
    app.command("add_track", {"id": "vox", "type": "audio", "name": "Vox"})
    app.command("import_audio_file", {"track_id": "vox", "file_path": str(root / "incoming" / wav_name),
                                      "start_beat": 0, "region_id": "clip_a"})


def wait_for_exit(process, seconds=20):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        code = process.poll()
        if code is not None:
            return code
        time.sleep(0.05)
    raise AssertionError("F72: the crashing copy of Tocco did not exit within %d s" % seconds)


def crash_at_step(base, step, report):
    """Part 1, one step: complete save at 120 BPM, a save at 140 cut off at `step`, then reopen."""
    root = base / ("crash-" + step)
    original = root / "Song" / "song.tocco"
    # The save that is cut off is a Save As into a folder that already holds a complete older
    # save of the song, so it has a sound to copy (the "media" step) and an older song to keep.
    song = root / "Song" / "Copy" / "song.tocco"
    first = App(root, root / "profile-1")
    try:
        # The clips live inside the song's own folder: once the song is open, that folder is the
        # only place Tocco will import from (the project-root rule), as for a person.
        song_with_clip(first, original.parent, "a.wav", 330)
        first.command("save_project", {"path": str(original)})
        first.command("save_project", {"path": str(song)})
    finally:
        first.close()
    write_tone(original.parent / "incoming" / "b.wav", 550)
    crasher = App(root, root / "profile-2", crash_at=step)
    try:
        crasher.command("load_project", {"unsaved": "discard", "path": str(original)})
        crasher.command("set_tempo", {"bpm": 140})
        # A new clip means the save has media to copy, so the "media" step really happens.
        crasher.command("import_audio_file", {"track_id": "vox", "file_path": str(original.parent / "incoming" / "b.wav"),
                                              "start_beat": 4, "region_id": "clip_b"})
        try:
            crasher.call("dispatch_command", {"command_name": "save_project", "arguments": {"path": str(song)}}, timeout=15)
        except Exception:
            pass  # the process died mid-reply, which is the point
        code = wait_for_exit(crasher.process)
    finally:
        crasher.close()
    reader = App(root, root / "profile-3")
    try:
        opened = reader.command("load_project", {"unsaved": "discard", "path": str(song)})
        message, bpm = reader.text(opened), reader.bpm()
    finally:
        reader.close()
    finished = step == "project"
    report[step] = {"exit": code, "bpm": bpm, "message": message[:400]}
    assert code == 97, (step, code)
    assert bpm == (140 if finished else 120), (step, bpm)  # one complete save or the other, never a mix
    if finished:
        assert "nothing was lost" in message, (step, message)
    else:
        assert "was cut off part-way" in message and "was not used" in message, (step, message)


def export_wav(app, path, end_beat=8):
    queued = app.command("render_to_file", {"file_path": str(path), "start_beat": 0, "end_beat": end_beat,
                                            "sample_rate": 44100, "bit_depth": 24})
    job = app.job(queued["created_id"])
    return job


def unicode_long_path(base, report):
    """Part 2: save, archive, move to a different root, reopen fresh, compare exports; then the planted defect."""
    deep = base / "uni" / "Café 音楽 ✓"
    while len(str(deep)) < 280:
        deep = deep / "a-rather-long-folder-name-for-paths"
    song = deep / "Söng — 1.tocco"
    app = App(base / "uni", base / "uni" / "profile-1")
    try:
        song_with_clip(app, base / "uni", "tone.wav", 440)
        app.command("save_project", {"path": str(song)})
        before = deep / "before.wav"
        assert export_wav(app, before)["status"].lower() == "done"
        archived = app.job(app.command("archive_project", {"destination_folder": str(deep), "archive_name": "Ünïcode Archive"})["created_id"])
        assert archived["status"].lower() == "done", archived
        archive = parse_or_fail(archived["result_ref"], "F72 archive job result")
    finally:
        app.close()
    other_root = base / "other-root"
    moved = other_root / "Ünïcode Archive"
    other_root.mkdir(parents=True)
    shutil.move(archive["archive_folder"], str(moved))
    planted = other_root / "planted"
    shutil.copytree(str(moved), str(planted))
    report["unicode_path_chars"] = len(str(song))
    for name, folder in (("moved", moved), ("planted", planted)):
        if name == "planted":
            carried = parse_or_fail((folder / "ARCHIVE_CONTENTS.json").read_text(encoding="utf-8"), "F72 archive contents")["carried"]
            (folder / carried[0]["reference"]).unlink()  # the defect a careless archiver would make
        reader = App(other_root, other_root / ("profile-" + name))
        try:
            opened = reader.command("load_project", {"unsaved": "discard", "path": str(folder / "Ünïcode Archive.mbx")})
            after = folder / "after.wav"
            job = export_wav(reader, after)
            report[name] = {"open": reader.text(opened)[:300], "export": job["status"]}
            same = after.exists() and after.read_bytes() == before.read_bytes()
        finally:
            reader.close()
        if name == "moved":
            assert same, "the moved archive does not export the same audio"
            assert "missing" not in report[name]["open"], report[name]
        else:
            assert not same, "PLANTED DEFECT NOT CAUGHT: a sound was deleted and the export still matched"
            assert "missing" in report[name]["open"], report[name]
            relink_in_fresh_profile(other_root, folder, moved / carried[0]["reference"], before, report)


def relink_in_fresh_profile(other_root, folder, good_copy, before, report):
    """Stage 1 relink from a clean profile and a different root: the damaged copy's missing sound is
    found again in a folder the person points at, the song is saved, and a FRESH profile reopens it
    and exports exactly the original audio."""
    found = other_root / "found again"
    found.mkdir()
    shutil.copyfile(str(good_copy), str(found / good_copy.name))
    fixer = App(other_root, other_root / "profile-relink")
    try:
        fixer.command("load_project", {"unsaved": "discard", "path": str(folder / "Ünïcode Archive.mbx")})
        relinked = fixer.command("relink_asset", {"path": str(found)})
        fixer.command("save_project", {"path": str(folder / "Ünïcode Archive.mbx")})
    finally:
        fixer.close()
    reader = App(other_root, other_root / "profile-after-relink")
    try:
        opened = reader.command("load_project", {"unsaved": "discard", "path": str(folder / "Ünïcode Archive.mbx")})
        after = folder / "after-relink.wav"
        export_wav(reader, after)
        report["relinked"] = {"relink": reader.text(relinked)[:300], "open": reader.text(opened)[:300]}
    finally:
        reader.close()
    assert "missing" not in report["relinked"]["open"], report["relinked"]
    assert after.read_bytes() == before.read_bytes(), "after relinking, the export is not the original audio"


def ffprobe():
    for folder in FFMPEG_DIRS:
        if (folder / "ffprobe.exe").exists():
            return folder / "ffprobe.exe"
    found = shutil.which("ffprobe")
    return Path(found) if found else None


def outside_decode(base, report):
    """Part 3: every format, read back by ffprobe at what was asked for."""
    probe = ffprobe()
    if probe is None:
        report["outside_decoder"] = "ffprobe not found: outside decoding NOT performed"
        print("[F72] ffprobe not found; outside decoding not performed")
        return
    root = base / "formats"
    app = App(root, root / "profile")
    cases = [("wav", 44100, 16, 0, "pcm_s16le"), ("wav", 48000, 24, 0, "pcm_s24le"), ("wav", 96000, 32, 0, "pcm_f32le"),
             ("aiff", 44100, 16, 0, "pcm_s16be"), ("aiff", 48000, 24, 0, "pcm_s24be"),
            ] + [("mp3", r, 16, k, "mp3") for r in (32000, 44100, 48000) for k in (128, 192, 256, 320)]               + [("m4a", r, 16, k, "aac") for r in (44100, 48000) for k in (96, 128, 160, 192)]
    rows = []
    try:
        text = app.text(app.command("list_export_formats"))
        try:  # the JSON answer, then the health sentence every command appends
            listed = json.JSONDecoder().raw_decode(text)[0]
        except ValueError as error:
            raise AssertionError("list_export_formats did not answer JSON: " + text[:300]) from error
        report["formats_listed"] = listed
        assert [f["format"] for f in listed] == ["wav", "aiff", "mp3", "m4a"], listed
        assert all(f["available_here"] for f in listed), listed  # asked of Windows, on this computer
        song_with_clip(app, root, "tone.wav", 440)
        for fmt, rate, bits, kbps, codec in cases:
            path = root / ("out_%s_%d_%d%s" % (fmt, rate, kbps or bits, {"wav": ".wav", "aiff": ".aiff", "mp3": ".mp3", "m4a": ".m4a"}[fmt]))
            args = {"file_path": str(path), "start_beat": 0, "end_beat": 8, "sample_rate": rate, "bit_depth": bits, "format": fmt}
            if kbps:
                args["bitrate_kbps"] = kbps
            job = app.job(app.command("render_to_file", args)["created_id"])
            assert job["status"].lower() == "done", (fmt, rate, job)
            out = subprocess.run([str(probe), "-v", "error", "-show_streams", "-show_format", "-of", "json", str(path)],
                                 capture_output=True, text=True, timeout=30)
            info = parse_or_fail(out.stdout, "ffprobe output for " + path.name)
            stream = info["streams"][0]
            row = {"file": path.name, "codec": stream["codec_name"], "rate": int(stream["sample_rate"]),
                   "channels": stream["channels"], "duration": float(info["format"]["duration"]),
                   "bit_rate": int(info["format"].get("bit_rate", 0))}
            rows.append(row)
            assert row["codec"] == codec and row["rate"] == rate and row["channels"] == 2, row
            assert abs(row["duration"] - 4.0) < 0.15, row  # 8 beats at 120 BPM
            if kbps:
                assert abs(row["bit_rate"] / 1000.0 - kbps) / kbps < 0.2, row
        refused = app.command("render_to_file", {"file_path": str(root / "bad.mp3"), "start_beat": 0, "end_beat": 8,
                                                 "sample_rate": 96000, "format": "mp3"})
        job = app.job(refused["created_id"])
        assert job["status"].lower() == "failed" and "does not offer 96000 Hz" in job["error"], job
        assert not (root / "bad.mp3").exists()
    finally:
        app.close()
    report["outside_decoder"] = str(probe)
    report["formats"] = rows


def wav_rms(path):
    """RMS of a 24-bit stereo WAV's left channel, read with Python's own wave module."""
    with wave.open(str(path), "rb") as source:
        raw = source.readframes(source.getnframes())
        frames = source.getnframes()
    total = 0.0
    for i in range(0, len(raw), 6):
        v = int.from_bytes(raw[i:i + 3], "little", signed=True) / 8388608.0
        total += v * v
    return math.sqrt(total / max(frames, 1)), frames


def imports_round_trip(base, exported, report):
    """Part 3b: the files part 3 exported come back in as audio, and a MIDI file comes back as the same notes."""
    root = base / "formats"
    app = App(root, root / "profile-import")
    rows = []
    try:
        for name in exported:
            app.command("new_project", {"unsaved": "discard"})
            app.command("set_tempo", {"bpm": 120})
            app.command("add_track", {"id": "imp", "type": "audio", "name": "Imported"})
            aac = name.endswith(".m4a")
            imported = app.command("import_audio_file", {"track_id": "imp", "file_path": str(root / name), "start_beat": 0,
                                                         "region_id": "imp_clip", "loop_bpm_policy": "ignore"}, expect=not aac)
            if aac:
                # Tocco has no AAC reader: the import is refused, by name, with what to do instead.
                said = app.text(imported)
                rows.append({"imported": name, "refused": said[:200]})
                assert "AAC (.m4a) is not among them" in said and "Convert it to WAV or MP3" in said, said
                continue
            out = root / ("reimported_" + name + ".wav")
            job = export_wav(app, out)
            assert job["status"].lower() == "done", (name, job)
            rms, frames = wav_rms(out)
            rows.append({"imported": name, "rms": round(rms, 4), "frames": frames})
            assert rms > 0.05, (name, rms)  # the tone came back in, not silence
        app.command("new_project", {"unsaved": "discard"})
        app.command("set_tempo", {"bpm": 120})
        app.command("add_track", {"id": "keys", "type": "midi", "name": "Keys"})
        app.command("create_midi_region", {"track_id": "keys", "region_id": "r", "start_beat": 0, "length_beats": 4})
        for i, pitch in enumerate([60, 64, 67, 72]):
            app.command("add_midi_note", {"region_id": "r", "pitch": pitch, "start_beat": i, "length_beats": 1, "velocity": .7})
        midi = root / "round_trip.mid"
        exported_midi = app.command("export_midi_file", {"file_path": str(midi)})
        app.command("add_track", {"id": "back", "type": "midi", "name": "Back"})
        app.command("import_midi_file", {"track_id": "back", "file_path": str(midi), "start_beat": 0, "tempo_policy": "keep"})
        state = parse_or_fail(app.text(app.call("get_shadow_state")), "F72 state")
        back = [t for t in state["tracks"] if t["id"] == "back"][0]
        pitches = sorted(n["pitch"] for r in back["regions"] for n in r["midi_notes"])
        report["midi_round_trip"] = {"pitches": pitches, "export_said": app.text(exported_midi)[:300]}
        assert pitches == [60, 64, 67, 72], pitches
        assert "not in the MIDI file" in app.text(exported_midi), app.text(exported_midi)
    finally:
        app.close()
    report["imports"] = rows


def main():
    base = Path("tests/temp").resolve() / ("f72-" + uuid.uuid4().hex[:8])
    base.mkdir(parents=True)
    report = {"root": str(base), "exe": str(EXE)}
    started = time.monotonic()
    try:
        for step in STEPS:
            crash_at_step(base, step, report)
            print("[F72] crash at %-8s -> reopened at %s BPM" % (step, report[step]["bpm"]))
        unicode_long_path(base, report)
        print("[F72] unicode/long path archive moved and reopened; planted defect caught; relinked in a fresh profile")
        outside_decode(base, report)
        print("[F72] outside decoding: %s" % report.get("outside_decoder"))
        imports_round_trip(base, ["out_aiff_48000_24.aiff", "out_mp3_44100_128.mp3", "out_m4a_48000_192.m4a"], report)
        print("[F72] AIFF and MP3 re-imported with sound; AAC import refused by name; MIDI round trip kept every note")
    finally:
        report["seconds"] = round(time.monotonic() - started, 1)
        (base / "report.json").write_text(json.dumps(report, indent=2, ensure_ascii=False), encoding="utf-8")
    print("[F72] PASS in %.1f s -- report %s" % (report["seconds"], base / "report.json"))


if __name__ == "__main__":
    main()
