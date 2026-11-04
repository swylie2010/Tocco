#!/usr/bin/env python3
"""
f73_qualify.py -- F73 "Capacity with Evidence": the workload generator and recorder.

WHY THIS EXISTS
  F73's spec (docs/superpowers/specs/2026-10-05-virtual-parity/f73-capacity-with-evidence-spec.md)
  asks for three songs to be qualified on the shipping build -- a small 16-track song, a
  64-track song mixing bundled instruments with audio, and a 255-audio-track song built
  from 255 DIFFERENT one-minute recordings -- with memory, timing, dropouts and control
  latency measured, raw traces kept and plots drawn. Unit tests cannot do that: they run
  inside the test binary, not the app Sowily launches. This script launches the real
  Tocco.exe and drives it the way an agent does (file IPC), on TEST songs it builds itself.

  It reuses F53's driver (tools/f53_qualify.py: the app, the 1-second memory sampler, the
  phase bookkeeping) instead of copying it, so the two milestones measure the same way.

WHAT IT TOUCHES
  - A private folder under %TEMP%: the generated recordings (255 x 60 s x 48 kHz stereo
    16-bit is ~2.8 GB for the big song) and the test songs. DELETED at the end unless
    --keep-fixtures. It refuses to start without the space it needs plus 3 GB.
  - Tocco runs with its OWN app-data folder, so Sowily's settings, recent files and session
    restore are never read or written. The master output is MUTED: nothing is heard.
  - It stops early, and says so, if the machine drops below 1 GB of free memory.

THE RECORDINGS ("bounded aggregate level")
  Each file is a tone unique to it (its own frequency) plus its own seeded noise, so no two
  files are the same bytes and Tocco cannot share one decode between them. Every file peaks
  at 0.9 / N for a song of N tracks, so even if all N peaks lined up the mix could not clip.

OUTPUT (--results, default docs/superpowers/milestones/f73-qualification/<date>-<workload>/)
  identity.json (machine, build, device), samples.csv, engine.csv, latency.csv,
  commands.csv (how long each building command took), summary.json, summary.md, memory.png
"""

import argparse
import csv
import datetime
import hashlib
import json
import os
import platform
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
import wave

import numpy as np
import psutil

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import f53_qualify as f53  # noqa: E402  (the shared driver; see the docstring)

MIB, GIB = f53.MIB, f53.GIB
SR = 48000
BPM = 120.0
FILE_SECONDS = 60
FILE_BEATS = FILE_SECONDS * BPM / 60.0       # 120 beats per one-minute recording
HOUR_BEATS = 60 * 60 * BPM / 60.0            # 7,200 beats: the 60-minute arrangement

# Each workload: how many audio tracks, how many bundled-instrument (MIDI) tracks, and
# how many AUDIO region references in total (MIDI regions are counted separately). The spec's numbers (Stage 1), not tuned to pass.
WORKLOADS = {
    "small16": {"audio": 8, "midi": 8, "instruments": 8, "regions": 48, "hour": False},
    # 32 instrument tracks over 16 distinct instruments: parts doubled the way a big arrangement
    # doubles them. (32 distinct ones were measured too: the Q2 probe, 3.4 GB -- see the notes.)
    "mixed64": {"audio": 32, "midi": 32, "instruments": 16, "regions": 256, "hour": False},
    "audio255": {"audio": 255, "midi": 0, "instruments": 0, "regions": 1000, "hour": True},
}


# ---------------------------------------------------------------- recordings
def write_recording(path, index, peak):
    """One minute of 48 kHz stereo: a tone only this file has, plus its own noise,
    written in one-second chunks so the script never holds the whole file."""
    rng = np.random.default_rng(1000 + index)
    hz = 80.0 * (2.0 ** (index / 48.0))   # a quarter-tone ladder: 255 distinct pitches
    t = np.arange(SR) / SR
    with wave.open(path, "wb") as w:
        w.setnchannels(2)
        w.setsampwidth(2)
        w.setframerate(SR)
        for sec in range(FILE_SECONDS):
            tone = 0.8 * np.sin(2 * np.pi * hz * (t + sec))
            noise = 0.2 * rng.uniform(-1.0, 1.0, SR)
            frames = np.stack([tone + noise, tone - noise], axis=1) * peak
            w.writeframes((np.clip(frames, -1, 1) * 32767).astype("<i2").tobytes())


def make_recordings(root, count):
    """`count` distinct recordings, each peaking at 0.9 / count (see the docstring)."""
    folder = os.path.join(root, "audio")
    os.makedirs(folder, exist_ok=True)
    peak = 0.9 / max(1, count)
    paths = []
    for i in range(count):
        p = os.path.join(folder, f"source_{i:03d}.wav")
        write_recording(p, i, peak)
        paths.append(p)
    return paths


def fixture_bytes(count):
    return count * FILE_SECONDS * SR * 2 * 2 + count * 64


# ---------------------------------------------------------------- identity
def sha256_of(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def git(*args):
    try:
        repo = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
        return subprocess.run(["git", *args], cwd=repo, capture_output=True, text=True,
                              timeout=30).stdout.strip()
    except (OSError, subprocess.SubprocessError) as e:
        return f"unknown ({e})"


def machine_identity(exe, root):
    """What this run ran on. Everything read, nothing typed in: a field that could not be
    read says so rather than guessing."""
    vm = psutil.virtual_memory()
    disk = shutil.disk_usage(root)
    return {
        "computer": platform.node(), "os": platform.platform(), "cpu": platform.processor(),
        "logical_cpus": psutil.cpu_count(), "physical_cpus": psutil.cpu_count(logical=False),
        "ram_total_gib": round(vm.total / GIB, 2), "ram_available_at_start_gib": round(vm.available / GIB, 2),
        "fixture_disk_free_gib": round(disk.free / GIB, 2), "fixture_folder": root,
        "build_exe": exe, "build_sha256": sha256_of(exe),
        "build_modified": f"{datetime.datetime.fromtimestamp(os.path.getmtime(exe)):%Y-%m-%d %H:%M:%S}",
        "source_head": git("rev-parse", "HEAD"), "source_dirty": bool(git("status", "--porcelain", "--untracked-files=no")),
        "python": sys.version.split()[0],
    }


def busiest_processes(n=8):
    """The heaviest other programs at the moment (the 'competing processes' the spec asks to declare)."""
    rows = []
    for p in psutil.process_iter(["name", "memory_info"]):
        try:
            rows.append((p.info["memory_info"].rss, p.info["name"]))
        except (psutil.Error, TypeError, AttributeError):
            continue
    rows.sort(reverse=True)
    return [{"name": name, "working_set_mib": round(rss / MIB)} for rss, name in rows[:n]]


# ---------------------------------------------------------------- the machine guard
class GuardedSampler(f53.Sampler):
    """F53's 1-second sampler, plus a guard: the moment the machine has under 1 GB of
    RAM free, Tocco is stopped THERE, mid-command if need be.

    WHY: F53's check ran only between phases. Probe 1 (2026-10-24) spent two minutes
    inside one phase importing files while Tocco grew to 3.9 GB and the machine fell to
    85 MB free -- the check never ran, and Windows was paging. A guard that waits for
    the next phase is not a guard. Side effect: kills the test Tocco it watches."""

    def _sample(self):
        row = super()._sample()
        if self.low_memory and not getattr(self, "tripped", False):
            self.tripped = True
            print(f"[f73_qualify] machine below 1 GB free ({row['machine_free_mib']} MiB); stopping Tocco now.", flush=True)
            try:
                self.process.kill()
            except psutil.Error:
                pass
        return row


# ---------------------------------------------------------------- the run
class CapacityRun(f53.Run):
    """F53's phases and counters, plus F73's: each building command is timed, and the
    engine row also carries the callback and strip counters F73 added."""

    def __init__(self, app, sampler, root, files, out):
        super().__init__(app, sampler, root, files, out)
        self.command_rows = []
        self.instrument_rows = []   # Tocco's memory before/after each instrument load

    def timed(self, name, arguments=None, timeout=600.0):
        """One command, timed twice: the round trip, and Tocco's own handling (the reply's
        tocco_handled_ms) -- the difference is the file channel's polling and queueing."""
        t = time.perf_counter()
        reply = self.app.call("dispatch_command", {"command_name": name, "arguments": arguments or {}}, timeout)
        trip = round((time.perf_counter() - t) * 1000.0, 1)
        result = reply.get("result", {})
        if reply.get("error") or not result.get("success", False):
            raise RuntimeError(f"{name} refused: {json.dumps(reply)[:400]}")
        self.command_rows.append({"phase": self.sampler.phase, "command": name, "ms": trip,
                                  "tocco_ms": ((reply.get("result") or {}).get("_meta") or {}).get("tocco_handled_ms")})
        return result

    def engine(self, label):
        row = super().engine(label)
        report = self.app.tool_json("get_resource_report")
        timing = report.get("callback", {}) or {}
        e = report.get("engine", {}) or {}
        row.update({
            "prepared_strips": e.get("preparedStrips"), "loaded_instruments": e.get("loadedInstruments"),
            "instruments_mib": f53._mib(e.get("instrumentBytes")),
            # The process heap: live allocations vs what it has committed (freed but kept for reuse).
            "heap_allocated_mib": f53._mib((report.get("process", {}) or {}).get("heapAllocatedBytes")),
            "heap_committed_mib": f53._mib((report.get("process", {}) or {}).get("heapCommittedBytes")),
            # The Undo history: two copies of the song per step, kept even after the agent's
            # New Project (which can be undone). Empty on a build that does not report it.
            "undo_steps": (report.get("undo", {}) or {}).get("steps"),
            "undo_mib": f53._mib((report.get("undo", {}) or {}).get("approxBytes")),
            "callbacks": timing.get("blocks"), "late_callbacks": timing.get("lateBlocks"),
            "callback_p95_us": timing.get("durationP95Micros"), "callback_max_us": timing.get("durationMaxMicros"),
            "period_us": timing.get("periodMicros"), "gaps": timing.get("gapBlocks"),
            "longest_gap_us": timing.get("longestIntervalMicros"),
            "message_stall_ms": (report.get("messageThread", {}) or {}).get("longestStallMs"),
        })
        return row


def add_audio_tracks(run, files):
    """One audio track per recording, its first region at beat 0: every track plays at once."""
    for i, path in enumerate(files):
        run.timed("add_track", {"id": f"aud_{i}", "name": f"Source {i}", "type": "audio"})
        run.timed("import_audio_file", {"track_id": f"aud_{i}", "file_path": path, "start_beat": 0.0,
                                        "region_id": f"ar_{i}_0", "loop_bpm_policy": "ignore"}, timeout=300)


def pick_bundled_instruments(run, count, distinct):
    """Ask Tocco for its own installed sampled instruments (never a list typed here)."""
    # Rows as InstrumentAudition.cpp writes them: "items", each with "preset" (the key
    # set_track_instrument takes), "type" and "available" (its samples are on disk).
    found, offset = [], 0
    while offset < 1000:
        page = run.app.tool_json("list_instrument_presets", {"offset": offset, "limit": 100})
        items = page.get("items") or []
        if not items:
            break
        for p in items:
            if p.get("type") in ("sfz", "sampler") and p.get("available") is True and p.get("preset"):
                found.append(p["preset"])
        offset += 100
    if not found:
        raise RuntimeError("Tocco listed no installed instrument with its samples present.")
    chosen = found[:max(1, min(distinct, len(found)))]
    return [chosen[i % len(chosen)] for i in range(count)]


def add_midi_tracks(run, count, song_beats, distinct):
    """`count` bundled-instrument tracks over `distinct` instruments, each a four-bar phrase
    repeated to `song_beats`. Each instrument load records Tocco's memory before and after."""
    presets = pick_bundled_instruments(run, count, distinct)
    for i in range(count):
        tid, rid = f"mid_{i}", f"mr_{i}_0"
        run.timed("add_track", {"id": tid, "name": f"Instrument {i}", "type": "midi"})
        before = psutil.Process(run.app.proc.pid).memory_info().private
        run.timed("set_track_instrument", {"track_id": tid, "preset": presets[i]}, timeout=300)
        after = psutil.Process(run.app.proc.pid).memory_info().private
        run.instrument_rows.append({"track": tid, "preset": presets[i], "private_before_mib": round(before / MIB, 1),
                                    "private_after_mib": round(after / MIB, 1), "grew_mib": round((after - before) / MIB, 1)})
        run.timed("create_midi_region", {"track_id": tid, "start_beat": 0.0, "length_beats": 16.0, "region_id": rid})
        root = 48 + (i * 5) % 24
        notes = [{"pitch": root + (0, 4, 7, 12)[k % 4], "start_beat": float(k), "length_beats": 0.9,
                  "velocity": 0.6} for k in range(16)]
        run.timed("add_notes", {"region_id": rid, "notes": notes})
        for k in range(1, int(song_beats // 16)):
            run.timed("duplicate_region", {"region_id": rid, "new_region_id": f"mr_{i}_{k}", "start_beat": 16.0 * k})
    return presets


def spread_audio_regions(run, n_tracks, total_regions, span_beats):
    """Duplicates of each track's recording until the song holds `total_regions` region
    references, spread evenly after the first minute across `span_beats`."""
    extra = total_regions - n_tracks
    slots = max(1, int((span_beats - FILE_BEATS) // FILE_BEATS))
    for j in range(extra):
        track = j % n_tracks
        start = FILE_BEATS * (1 + (j * 7 + track) % slots)
        run.timed("duplicate_region", {"region_id": f"ar_{track}_0", "new_region_id": f"ar_{track}_{1 + j // n_tracks}",
                                       "start_beat": start})


def phase_build(run, spec):
    run.enter("build the song")
    run.timed("new_project")
    run.app.command("set_master_mute", {"muted": True})
    run.timed("set_tempo", {"bpm": BPM})
    span = HOUR_BEATS if spec["hour"] else FILE_BEATS * 3
    add_audio_tracks(run, run.files)
    if spec["midi"]:
        add_midi_tracks(run, spec["midi"], span, spec["instruments"])
    spread_audio_regions(run, spec["audio"], spec["regions"], span)
    run.hold(15, "built")
    regions = run.engine("built")["regions"]
    run.notes.append(f"New song: {spec['audio']} audio tracks (each its own 60-s 48 kHz stereo recording) and "
                     f"{spec['midi']} bundled-instrument tracks; {regions} audio regions reference media; "
                     f"song length {span / BPM:.0f} min at {BPM:.0f} BPM.")


def phase_tempo_edits(run):
    """The spec's tempo edits: three tempo changes, then one taken away again."""
    run.enter("tempo edits")
    for beat, bpm in ((64.0, 126.0), (128.0, 112.0), (192.0, 120.0)):
        run.timed("add_tempo_event", {"start_beat": beat, "bpm": bpm, "curve_type": "step"})
    run.wait_for_jobs(1800)
    run.engine("after tempo edits")
    run.notes.append("Tempo edits: 126 BPM at beat 64, 112 at 128, back to 120 at 192 (step changes); jobs waited for.")


def measure_playing_latency(run, n=40):
    """F53's mute timing, but WHILE THE SONG PLAYS -- the case a musician meets."""
    run.app.command("play")
    try:
        target = "aud_1"
        rows = []
        for i in range(n):
            t = time.perf_counter()
            reply = run.app.call("dispatch_command", {"command_name": "toggle_mute", "arguments": {"track_id": target}})
            trip = round((time.perf_counter() - t) * 1000.0, 2)
            if reply.get("error") or not reply.get("result", {}).get("success", False):
                raise RuntimeError(f"toggle_mute refused: {json.dumps(reply)[:400]}")
            rows.append({"i": i, "ms": trip, "tocco_ms": ((reply.get("result") or {}).get("_meta") or {}).get("tocco_handled_ms")})
    finally:
        run.app.command("stop")
    f53.write_csv(os.path.join(run.out, "latency.csv"), rows)
    return dict(f53._percentiles(rows, "tocco_ms"), n=n,
                **{f"trip_{k}": v for k, v in f53._percentiles(rows, "ms").items()})


def phase_long_play(run, minutes):
    run.enter(f"playback {minutes} min")
    # A cycle over the first minute: every track of the song plays, the whole time.
    run.app.command("set_cycle_region", {"start_beat": 0.0, "end_beat": FILE_BEATS})
    run.app.command("set_cycle_enabled", {"enabled": True})
    run.app.command("play")
    run.hold(minutes * 60, "long playback")
    run.app.command("stop")
    run.app.command("set_cycle_enabled", {"enabled": False})
    run.notes.append(f"Played {minutes} min with a cycle over the first minute, where every track plays (master muted).")


STABLE_WINDOW_SAMPLES = 30   # the window the retention verdict takes its median over (f53.verdicts)
STABLE_RANGE_MIB = 2.0       # "stable": the whole window within this much
STABLE_CAP_S = 300           # never wait longer than this; say so if it was not reached


def phase_close_until_stable(run, min_seconds):
    """Close the song and wait until Tocco's memory STOPS MOVING -- the spec's "until retention
    behavior is stable" -- rather than for a fixed time. A 3-minute watch (2026-10-25) found the
    closed song's memory still draining ~22 MiB every 5 s at the old fixed 20 s, for ~30 s, and
    then flat for minutes; judging the drain as the plateau over-stated retention. Waits at least
    `min_seconds`, then until the last STABLE_WINDOW_SAMPLES samples span <= STABLE_RANGE_MIB,
    at most STABLE_CAP_S; the time it took (or that it never settled) goes in the notes."""
    run.enter("song closed, settling")
    run.app.command("new_project")
    run.app.command("set_master_mute", {"muted": True})
    started = time.monotonic()
    run.hold(min_seconds, "closed")
    while not _memory_stable(run.sampler.rows) and time.monotonic() - started < STABLE_CAP_S:
        run.hold(5, "closed")
    waited = round(time.monotonic() - started)
    if _memory_stable(run.sampler.rows):
        run.notes.append(f"Closed the song (new empty song); its memory was stable (last {STABLE_WINDOW_SAMPLES} "
                         f"samples within {STABLE_RANGE_MIB} MiB) after {waited} s.")
    else:
        run.notes.append(f"Closed the song (new empty song); its memory was STILL MOVING after the {STABLE_CAP_S} s "
                         "cap -- the retention figure is not a plateau.")


def _memory_stable(rows):
    vals = [r["private_mib"] for r in rows if r["phase"] == "song closed, settling"][-STABLE_WINDOW_SAMPLES:]
    return len(vals) >= STABLE_WINDOW_SAMPLES and max(vals) - min(vals) <= STABLE_RANGE_MIB


def phase_retention(run, song, repeats):
    """Open and close the song `repeats` times, settling 20 s closed each time, so the
    closed-song memory can be seen to stop climbing (the spec's 'until stable')."""
    run.enter("retention: open/close")
    for k in range(repeats):
        run.app.command("load_project", {"path": song}, timeout=600)
        run.app.command("set_master_mute", {"muted": True})
        run.hold(10, f"open {k + 1}")
        run.app.command("new_project")
        run.app.command("set_master_mute", {"muted": True})
        run.hold(20, f"closed {k + 1}")
    run.notes.append(f"Retention: opened and closed the saved song {repeats} times, 20 s closed each time.")


# ---------------------------------------------------------------- stage 3: the 60-minute song
def phase_near_the_end(run):
    """Seek and cycle in the last two minutes of the hour, and play there."""
    run.enter("cycle near the end")
    run.timed("set_cycle_region", {"start_beat": HOUR_BEATS - 240.0, "end_beat": HOUR_BEATS - 120.0})
    run.app.command("set_cycle_enabled", {"enabled": True})
    run.timed("seek", {"position_beats": HOUR_BEATS - 200.0})
    run.app.command("play")
    run.hold(60, "playing near the end")   # passes the cycle wrap at least once
    run.app.command("stop")
    run.app.command("set_cycle_enabled", {"enabled": False})
    run.notes.append("Cycle 58:00-59:00 set, sought to 58:20 and played 60 s through the wrap.")


def phase_hour_export(run):
    """Export the whole hour to a file; check the file's length is the hour."""
    run.enter("export the hour")
    target = os.path.join(run.root, "hour.wav")
    t = time.monotonic()
    run.timed("render_to_file", {"file_path": target, "start_beat": 0.0, "end_beat": HOUR_BEATS,
                                 "sample_rate": SR, "bit_depth": 24}, timeout=60)
    run.wait_for_jobs(5400)
    took = time.monotonic() - t
    with wave.open(target, "rb") as w:
        seconds = w.getnframes() / w.getframerate()
    size = os.path.getsize(target)
    os.remove(target)
    run.engine("after the hour export")
    if abs(seconds - 3600.0) > 0.05:
        raise RuntimeError(f"the hour export holds {seconds:.3f} s, not 3600 s")
    run.notes.append(f"Exported the whole 60-minute song (255 tracks) to WAV 48 kHz/24-bit: {size / GIB:.2f} GB, "
                     f"{seconds:.2f} s long, in {took / 60:.1f} min.")


def phase_cancel_export(run):
    """Start the hour export again, cancel it after 10 s, time how long it takes to stop."""
    run.enter("cancel an export")
    target = os.path.join(run.root, "cancelled.wav")
    result = run.timed("render_to_file", {"file_path": target, "start_beat": 0.0, "end_beat": HOUR_BEATS,
                                          "sample_rate": SR, "bit_depth": 24}, timeout=60)
    job = result.get("created_id")
    time.sleep(10)
    t = time.perf_counter()
    run.app.call("cancel_job", {"job_id": job})
    status = None
    while time.perf_counter() - t < 60:
        rows = [j for j in run.app.tool_json("list_jobs").get("jobs", []) if j.get("job_id") == job]
        status = rows[0].get("status") if rows else "gone"
        if status not in ("running", "pending", "queued"):
            break
        time.sleep(0.05)
    stopped_ms = round((time.perf_counter() - t) * 1000.0)
    # The job is marked cancelled the moment Cancel is pressed; the render notices at its next
    # block and only then deletes its half-written temp file. That deletion is when the work
    # really stopped -- probe 4 looked before it and called the file "left behind".
    leftovers = []
    while time.perf_counter() - t < 10.0:
        leftovers = [n for n in os.listdir(run.root) if n.startswith("cancelled")]
        if not leftovers:
            break
        time.sleep(0.01)
    gone_ms = round((time.perf_counter() - t) * 1000.0)
    run.notes.append(f"Cancelled an hour export 10 s in: job '{status}' {stopped_ms} ms after Cancel; its "
                     f"half-written file " + (f"gone {gone_ms} ms after Cancel." if not leftovers
                                              else f"STILL THERE 10 s later: {leftovers}."))
    if leftovers:
        raise RuntimeError(f"a cancelled export left {leftovers} for more than 10 s")


def phase_freeze_long_track(run):
    """Freeze one track whose regions run across the hour, then unfreeze it."""
    run.enter("freeze a track across the hour")
    t = time.monotonic()
    run.timed("freeze_track", {"track_id": "aud_3"}, timeout=120)
    run.wait_for_jobs(3600)
    run.engine("frozen")
    took = time.monotonic() - t
    run.timed("unfreeze_track", {"track_id": "aud_3"}, timeout=300)
    run.hold(5, "unfrozen")
    run.notes.append(f"Froze and unfroze track aud_3, whose regions run to the end of the hour, in {took / 60:.1f} min.")


# ---------------------------------------------------------------- stage 2: the device matrix
MATRIX_RATES = (44100, 48000)
MATRIX_BLOCKS = (128, 256, 512)


def try_device_setting(run, rate, block):
    """Ask Tocco for one setting. Returns None when applied, else Tocco's own refusal sentence."""
    reply = run.app.call("dispatch_command", {"command_name": "set_audio_device",
                                              "arguments": {"sample_rate": rate, "block_size": block}})
    if not reply.get("error") and reply.get("result", {}).get("success", False):
        return None
    return json.dumps(reply.get("error") or reply.get("result"))[:400]


def timing_now(run):
    report = run.app.tool_json("get_resource_report")
    return report.get("callback") or {}, report.get("underruns"), report.get("underrunsCount")


def measure_one_setting(run, rate, block, seconds):
    """Play the song `seconds` at this setting, the second half with track aud_0 armed and
    monitoring its input (live input through the output -- nothing recorded or saved)."""
    run.hold(3, f"settle {rate}/{block}")   # a device restart is not part of the measurement
    device = run.app.tool_json("get_audio_device")
    before, xr0, means = timing_now(run)
    run.app.command("play")
    run.hold(seconds / 2, f"play {rate}/{block}")
    run.app.command("arm_track", {"track_id": "aud_0", "arm": True})
    run.app.command("set_track_monitor", {"track_id": "aud_0", "monitor": True})
    run.hold(seconds / 2, f"monitor {rate}/{block}")
    latency = measure_playing_latency_rows(run, 20)
    run.app.command("stop")
    run.app.command("arm_track", {"track_id": "aud_0", "arm": False})
    after, xr1, _ = timing_now(run)
    return {"sample_rate": rate, "block": block, "applied": "yes",
            "device": device.get("device"), "driver": device.get("driver"),
            "reported_round_trip_ms": device.get("reported_round_trip_ms"),
            "period_us": after.get("periodMicros"), "blocks": _delta(after, before, "blocks"),
            "late_blocks": _delta(after, before, "lateBlocks"), "gap_blocks": _delta(after, before, "gapBlocks"),
            "p95_us_since_device_start": after.get("durationP95Micros"),
            "max_us_since_device_start": after.get("durationMaxMicros"),
            "device_count": None if xr0 is None or xr1 is None else xr1 - xr0, "device_count_means": means,
            "mute_p95_ms": latency["p95_ms"], "mute_trip_p95_ms": latency["trip_p95_ms"]}


def _delta(after, before, key):
    a, b = after.get(key), before.get(key)
    return None if a is None or b is None else a - b


def measure_playing_latency_rows(run, n):
    rows = []
    for i in range(n):
        t = time.perf_counter()
        reply = run.app.call("dispatch_command", {"command_name": "toggle_mute", "arguments": {"track_id": "aud_1"}})
        rows.append({"ms": round((time.perf_counter() - t) * 1000.0, 2), "tocco_ms": ((reply.get("result") or {}).get("_meta") or {}).get("tocco_handled_ms")})
    return {"p95_ms": f53._percentiles(rows, "tocco_ms")["p95_ms"], "trip_p95_ms": f53._percentiles(rows, "ms")["p95_ms"]}


def phase_device_matrix(run, seconds_each):
    run.enter("device matrix")
    run.app.command("set_cycle_region", {"start_beat": 0.0, "end_beat": FILE_BEATS})
    run.app.command("set_cycle_enabled", {"enabled": True})
    rows = []
    for rate in MATRIX_RATES:
        for block in MATRIX_BLOCKS:
            refusal = try_device_setting(run, rate, block)
            if refusal is not None:
                rows.append({"sample_rate": rate, "block": block, "applied": "no", "refusal": refusal})
                continue
            rows.append(measure_one_setting(run, rate, block, seconds_each))
    # The device's OWN setting is always measured too: a device that offers none of the
    # settings above (this laptop's speakers offer only 48 kHz / 480) still needs one measured
    # configuration with a track monitoring its input (spec stage 2).
    own = run.app.tool_json("get_audio_device")
    own_rate, own_block = own.get("sample_rate"), own.get("block_size")
    measured = any(r.get("applied") == "yes" and r.get("sample_rate") == own_rate and r.get("block") == own_block
                   for r in rows)
    if own_rate and own_block and not measured:
        row = measure_one_setting(run, own_rate, own_block, seconds_each)
        row["applied"] = "the device's own setting"
        rows.append(row)
    f53.write_csv(os.path.join(run.out, "device_matrix.csv"), _uniform(rows))
    run.notes.append(f"Device matrix: {len(rows)} settings asked for; each applied one played {seconds_each} s "
                     "(second half with one track armed and monitoring its input; nothing recorded).")
    return rows


def _uniform(rows):
    keys = []
    for r in rows:
        keys += [k for k in r if k not in keys]
    return [{k: r.get(k) for k in keys} for r in rows]


def run_device_matrix(run, args, spec):
    f53.phase_startup(run)
    phase_build(run, spec)
    phase_device_matrix(run, args.matrix_seconds)
    return dict(f53.NO_LATENCY)


def run_workload(run, args, spec):
    if args.device_matrix:
        return run_device_matrix(run, args, spec)
    f53.phase_startup(run)
    f53.phase_starter_songs(run)
    phase_build(run, spec)
    if args.stop_after_build:
        run.notes.append("Stopped after building the song (--stop-after-build).")
        return dict(f53.NO_LATENCY)
    if spec["midi"] or args.tempo_edits:
        phase_tempo_edits(run)
    if spec["hour"] and not args.skip_long_song:
        phase_near_the_end(run)
        phase_hour_export(run)
        phase_cancel_export(run)
        phase_freeze_long_track(run)
    song = f53.phase_open_close(run, args.cycles)
    latency = measure_playing_latency(run)
    phase_long_play(run, args.play_minutes)
    phase_retention(run, song, args.retention)
    phase_close_until_stable(run, args.settle_seconds)
    return latency


# ---------------------------------------------------------------- verdicts and outputs
def capacity_verdicts(samples, engine_rows, latency):
    rows, retention = f53.verdicts(samples, engine_rows, latency)
    # The 768 MiB budget is "decoded + read-ahead audio held in memory" (F53 envelope, row 1);
    # F53's harness judged the decoded half only. Both together, at the same reading:
    both = max(((r["decoded_mib"] or 0) + (r["stream_window_mib"] or 0) for r in engine_rows), default=None)
    rows.append(f53._row("Decoded + read-ahead windows, peak (the budget's own definition)", both,
                         f53.BUDGET["decoded"] / MIB))
    late = f53._growth(engine_rows, "late_callbacks")
    gaps = f53._growth(engine_rows, "gaps")
    worst = max((r["callback_max_us"] for r in engine_rows if r.get("callback_max_us") is not None), default=None)
    period = next((r["period_us"] for r in reversed(engine_rows) if r.get("period_us")), None)
    rows.append({"what": "Callbacks that took longer than their own period (Tocco's own lateness)", "measured": late,
                 "target": 0, "unit": "blocks", "verdict": f53._word(late, 0)})
    rows.append({"what": "Callback slowest block", "measured": worst, "target": period, "unit": "us",
                 "verdict": f53._word(worst, period) if period else "NOT MEASURED"})
    rows.append({"what": "Gaps between callbacks over twice the period (device or Windows late to call)",
                 "measured": gaps, "target": "--", "unit": "", "verdict": "measured only" if gaps is not None else "NOT MEASURED"})
    stall = max((r["message_stall_ms"] for r in engine_rows if r.get("message_stall_ms") is not None), default=None)
    rows.append({"what": "Longest message-thread stall seen (GUI frozen for this long)", "measured": stall,
                 "target": "--", "unit": "ms", "verdict": "measured only" if stall is not None else "NOT MEASURED"})
    return rows, retention


def write_outputs(out, meta, identity, run, sampler, latency, error, args):
    samples = sampler.rows if sampler else []
    engine_rows = run.engine_rows if run else []
    f53.write_csv(os.path.join(out, "engine.csv"), engine_rows)
    f53.write_csv(os.path.join(out, "commands.csv"), run.command_rows if run else [])
    f53.write_csv(os.path.join(out, "instruments.csv"), run.instrument_rows if run else [])
    rates = [r for r in engine_rows if r.get("sample_rate")]
    if rates:
        meta["device"] = f"{rates[-1]['sample_rate']} Hz, {rates[-1]['block']}-sample blocks"
    with open(os.path.join(out, "identity.json"), "w", encoding="utf-8") as f:
        json.dump({"meta": meta, "machine": identity, "competing_processes_at_start": meta.get("competing")}, f, indent=2)
    if not samples:
        return
    rows, retention = capacity_verdicts(samples, engine_rows, latency)
    f53.plot(samples, engine_rows, os.path.join(out, "memory.png"))
    f53.write_summary(out, meta, rows, retention, latency, run.notes if run else [], error)
    _prepend_title(out, meta)
    with open(os.path.join(out, "summary.json"), "w", encoding="utf-8") as f:
        json.dump({"meta": meta, "verdicts": rows, "retention": retention, "latency": latency,
                   "commands": _command_summary(run.command_rows if run else []), "error": error}, f, indent=2)


def _prepend_title(out, meta):
    """F53's summary writer titles every page 'F53'; this run is F73's and says so."""
    path = os.path.join(out, "summary.md")
    with open(path, encoding="utf-8") as f:
        body = f.read().split("\n", 1)[1]
    with open(path, "w", encoding="utf-8") as f:
        f.write(f"# F73 qualification run ({meta['workload']}) — {meta['started']}\n{body}")


def _command_summary(rows):
    by = {}
    for r in rows:
        by.setdefault(r["command"], []).append(r["ms"])
    return {k: {"n": len(v), "p50_ms": statistics.median(v), "max_ms": max(v)} for k, v in by.items()}


def keep_app_log(root, out, cap=20 * MIB):
    """The test Tocco's own log (its private app-data folder is deleted with the fixtures).
    Only the last cap bytes, so a chatty run cannot fill the results folder."""
    found = [os.path.join(d, "tocco_app.log") for d, _, names in os.walk(os.path.join(root, "appdata"))
             if "tocco_app.log" in names]
    if not found:
        return
    src = found[0]
    try:
        with open(src, "rb") as f:
            f.seek(max(0, os.path.getsize(src) - cap))
            tail = f.read()
        with open(os.path.join(out, "tocco_app.log"), "wb") as f:
            f.write(tail)
    except OSError as e:
        print(f"[f73_qualify] could not keep the app log: {e}", flush=True)


# ---------------------------------------------------------------- main
def parse_args():
    repo = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--workload", choices=sorted(WORKLOADS), required=True)
    ap.add_argument("--exe", default=os.path.join(repo, "build", "Release", "Tocco.exe"))
    ap.add_argument("--results", dest="out", default=None,
                    help="results folder (not --out: run.ps1, a PowerShell script, takes -out as its own -OutVariable)")
    ap.add_argument("--play-minutes", type=int, default=30, help="long playback (spec: 30)")
    ap.add_argument("--cycles", type=int, default=20, help="save/open cycles (spec: 20)")
    ap.add_argument("--retention", type=int, default=5, help="open/close repeats after the run")
    ap.add_argument("--settle-seconds", type=int, default=120)
    ap.add_argument("--tempo-edits", action="store_true", help="also make the tempo edits on an audio-only song")
    ap.add_argument("--keep-fixtures", action="store_true")
    ap.add_argument("--stop-after-build", action="store_true", help="build the song, then stop (for profiling)")
    ap.add_argument("--skip-long-song", action="store_true", help="skip the stage-3 hour export/cancel/freeze phases")
    ap.add_argument("--device-matrix", action="store_true",
                    help="stage 2: build the song, then play it at 44.1/48 kHz x 128/256/512 (skips the capacity phases)")
    ap.add_argument("--matrix-seconds", type=int, default=120, help="playback per device setting")
    args = ap.parse_args()
    if args.out is None:
        args.out = os.path.join(repo, "docs", "superpowers", "milestones", "f73-qualification",
                                f"{datetime.datetime.now():%Y-%m-%d-%H%M}-{args.workload}{'-matrix' if args.device_matrix else ''}")
    return args


def main():
    args = parse_args()
    spec = WORKLOADS[args.workload]
    if not os.path.isfile(args.exe):
        sys.exit(f"Tocco not found at {args.exe} -- build the Release app first.")
    root = tempfile.mkdtemp(prefix=f"tocco_f73_{args.workload}_")
    need = fixture_bytes(spec["audio"]) + 3 * GIB
    if shutil.disk_usage(root).free < need:
        shutil.rmtree(root, ignore_errors=True)
        sys.exit(f"Needs {need / GIB:.1f} GB free on the temp disk (recordings + exports + 3 GB spare). Not started.")
    os.makedirs(args.out, exist_ok=True)
    identity = machine_identity(args.exe, root)
    meta = {"workload": args.workload, "started": f"{datetime.datetime.now():%Y-%m-%d %H:%M}", "exe": args.exe,
            "exe_time": identity["build_modified"], "device": "unknown", "root": root,
            "cache": "warm: the recordings were written just before Tocco started, so Windows may still hold "
                     "some of them in its file cache", "competing": busiest_processes()}
    print(f"[f73_qualify] writing {spec['audio']} recordings to {root}", flush=True)
    files = make_recordings(root, spec["audio"])
    app = sampler = run = None
    latency, error = dict(f53.NO_LATENCY), None
    try:
        app = f53.Tocco(args.exe, root)
        sampler = GuardedSampler(app.proc.pid, os.path.join(args.out, "samples.csv"))
        sampler.start()
        run = CapacityRun(app, sampler, root, files, args.out)
        latency = run_workload(run, args, spec)
    except Exception as e:  # the run stops; what was measured is still written
        error = f"{type(e).__name__}: {e}"
        print(f"[f73_qualify] STOPPED: {error}", flush=True)
    finally:
        if sampler:
            sampler.finish()
        if app:
            app.close()
        write_outputs(args.out, meta, identity, run, sampler, latency, error, args)
        keep_app_log(root, args.out)
        if not args.keep_fixtures:
            shutil.rmtree(root, ignore_errors=True)
    print(f"[f73_qualify] done{' (STOPPED EARLY)' if error else ''}; results in {args.out}", flush=True)
    return 1 if error else 0


if __name__ == "__main__":
    sys.exit(main())
