#!/usr/bin/env python3
"""
f53_qualify.py -- F53 stage 4: run the workload matrix on the SHIPPING build and
measure memory over time.

WHY THIS EXISTS
  F53's spec (docs/superpowers/specs/2026-09-18-tocco-f53-room-for-the-song-spec.md,
  Stage 4) asks for the reference workloads to be run on the shipping build,
  "sampled at a fixed documented interval", with plots, the supported envelope
  checked, retention after closing a song measured, underruns and control latency
  reported. Unit tests cannot do that: they run inside the test binary, not the app
  Sowily launches. This script launches the real Tocco.exe and drives it the way the
  agent does (file IPC), on a TEST song it builds itself -- never Sowily's work.

WHAT IT TOUCHES
  - A private folder under %TEMP% holding the generated test audio (ten 5-minute
    48 kHz stereo WAVs, ~580 MB) and the test project. DELETED at the end unless
    --keep-fixtures. It refuses to start with < 3 GB free on that disk.
  - Tocco runs with its OWN app-data folder (TOCCO_APP_DATA_ROOT) so Sowily's
    settings, recent files and session restore are not read or written.
  - The master output is MUTED for the whole run: the window appears, nothing is heard.
  - It stops early, and says so, if the machine drops below 1 GB of free memory.

SAMPLING (the "fixed documented interval")
  Every 1.0 s, from outside the app (psutil): Tocco's private bytes and working set,
  its helper processes' private bytes, and the machine's free memory. Engine
  counters (decoded media, derived cache, underruns, ...) come from Tocco's own
  get_resource_report, read at each phase boundary and every 5 s during waits.

OUTPUT (--out, default docs/superpowers/milestones/f53-qualification/<date>/)
  samples.csv, engine.csv, latency.csv, summary.json, summary.md, memory.png
"""

import argparse
import csv
import datetime
import json
import os
import shutil
import statistics
import subprocess
import sys
import tempfile
import threading
import time
import wave

import numpy as np
import psutil

MIB = 1024 * 1024
GIB = 1024 * MIB
SAMPLE_INTERVAL_S = 1.0
SR = 48000
FILE_SECONDS = 300
BPM = 120.0
FILE_BEATS = FILE_SECONDS * BPM / 60.0  # 600 beats per five-minute file

# Spec §Stage 1 envelope (acceptance budgets, not measurements).
BUDGET = {"decoded": 768 * MIB, "derived": 256 * MIB, "private": 2 * GIB, "combined": 3 * GIB}


# ---------------------------------------------------------------- fixtures
def write_test_file(path, index):
    """Five minutes of 48 kHz stereo: a tone unique to this file plus quiet noise,
    written in one-second chunks so the script never holds the whole file."""
    rng = np.random.default_rng(index)
    hz = 110.0 * (1.0 + index * 0.25)
    with wave.open(path, "wb") as w:
        w.setnchannels(2)
        w.setsampwidth(2)
        w.setframerate(SR)
        t = np.arange(SR) / SR
        for sec in range(FILE_SECONDS):
            tone = 0.2 * np.sin(2 * np.pi * hz * (t + sec))
            noise = 0.02 * rng.standard_normal(SR)
            left, right = tone + noise, tone - noise
            frames = np.stack([left, right], axis=1)
            w.writeframes((np.clip(frames, -1, 1) * 32767).astype("<i2").tobytes())


def make_fixtures(root):
    audio = os.path.join(root, "audio")
    os.makedirs(audio, exist_ok=True)
    paths = []
    for i in range(10):
        p = os.path.join(audio, f"test_take_{i:02d}.wav")
        write_test_file(p, i)
        paths.append(p)
    return paths


# ---------------------------------------------------------------- the app
class Tocco:
    """One shipping Tocco.exe with its own data folder, spoken to over file IPC."""

    def __init__(self, exe, root):
        self.root = root
        self.ipc = os.path.join(root, "mcp_ipc")
        env = os.environ.copy()
        env["TOCCO_APP_DATA_ROOT"] = os.path.join(root, "appdata")
        env["TOCCO_IPC_IN_PROJECT"] = "1"
        env.pop("TOCCO_DISABLE_FILE_IPC", None)
        os.makedirs(env["TOCCO_APP_DATA_ROOT"], exist_ok=True)
        self.proc = subprocess.Popen([exe, "--project-root", root, "--enable-file-ipc"], cwd=root, env=env,
                                     stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.lock = threading.Lock()
        self.next_id = 1
        self._wait_alive(30.0)

    def _wait_alive(self, limit):
        sentinel = os.path.join(self.ipc, "gui_alive.json")
        deadline = time.monotonic() + limit
        while time.monotonic() < deadline:
            if os.path.exists(sentinel) and os.path.exists(os.path.join(self.ipc, "token")):
                return
            if self.proc.poll() is not None:
                raise RuntimeError(f"Tocco exited during startup (code {self.proc.returncode}).")
            time.sleep(0.2)
        raise RuntimeError(f"Tocco did not start its IPC channel within {limit:.0f} s ({sentinel}).")

    def call(self, tool, arguments=None, timeout=600.0):
        """One tools/call round trip. Returns the parsed result object."""
        with self.lock:
            req_id = self.next_id
            self.next_id += 1
            with open(os.path.join(self.ipc, "token"), encoding="utf-8") as f:
                token = f.read().strip()
            msg = {"jsonrpc": "2.0", "id": req_id, "method": "tools/call", "token": token,
                   "params": {"name": tool, "arguments": arguments or {}}}
            resp = os.path.join(self.ipc, "response.json")
            if os.path.exists(resp):
                os.remove(resp)
            tmp = os.path.join(self.ipc, "request.json.tmp")
            with open(tmp, "w", encoding="utf-8") as f:
                f.write(json.dumps(msg))
            os.replace(tmp, os.path.join(self.ipc, "request.json"))
            return self._await(resp, req_id, tool, timeout)

    def _await(self, resp, req_id, tool, timeout):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if os.path.exists(resp):
                time.sleep(0.01)
                try:
                    with open(resp, encoding="utf-8") as f:
                        body = f.read()
                    os.remove(resp)
                except OSError:
                    continue
                if body.strip():
                    try:
                        return json.loads(body)
                    except json.JSONDecodeError as e:
                        raise RuntimeError(f"{tool}: unreadable reply ({e}): {body[:200]!r}")
            if self.proc.poll() is not None:
                raise RuntimeError(f"Tocco exited (code {self.proc.returncode}) during {tool}.")
            time.sleep(0.01)
        raise RuntimeError(f"{tool}: no reply within {timeout:.0f} s.")

    def command(self, name, arguments=None, timeout=600.0):
        """dispatch_command; raises with Tocco's own words if it refused."""
        reply = self.call("dispatch_command", {"command_name": name, "arguments": arguments or {}}, timeout)
        result = reply.get("result", {})
        if reply.get("error") or not result.get("success", False):
            raise RuntimeError(f"{name} refused: {json.dumps(reply)[:400]}")
        return result

    def tool_json(self, tool, arguments=None):
        """A read-only tool's answer. Some tools reply with their object as `result`,
        others wrap it as text in result.content[0] (both shapes exist in McpServer)."""
        reply = self.call(tool, arguments)
        if "error" in reply:
            raise RuntimeError(f"{tool} failed: {json.dumps(reply['error'])[:300]}")
        result = reply.get("result", {})
        if isinstance(result, dict) and "content" in result:
            return json.loads(result["content"][0]["text"])
        return result

    def close(self):
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=15)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait(timeout=15)


# ---------------------------------------------------------------- sampling
class Sampler(threading.Thread):
    """Every SAMPLE_INTERVAL_S: Tocco + helper memory and machine free memory."""

    def __init__(self, pid, path):
        super().__init__(daemon=True)
        self.process = psutil.Process(pid)
        self.phase = "startup"
        self.t0 = time.monotonic()
        self.rows = []
        self.stop_event = threading.Event()
        self.low_memory = False
        self.path = path

    def run(self):
        while not self.stop_event.wait(SAMPLE_INTERVAL_S):
            try:
                self.rows.append(self._sample())
            except psutil.Error:
                break

    def _sample(self):
        mem = self.process.memory_info()
        helpers = 0
        for child in self.process.children(recursive=True):
            try:
                helpers += child.memory_info().private
            except psutil.Error:
                pass
        free = psutil.virtual_memory().available
        self.low_memory |= free < GIB
        return {"t_s": round(time.monotonic() - self.t0, 1), "phase": self.phase,
                "private_mib": round(mem.private / MIB, 1), "working_set_mib": round(mem.rss / MIB, 1),
                "helpers_private_mib": round(helpers / MIB, 1), "machine_free_mib": round(free / MIB, 1)}

    def finish(self):
        self.stop_event.set()
        self.join(timeout=5)
        write_csv(self.path, self.rows)


def write_csv(path, rows):
    if not rows:
        return
    with open(path, "w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0].keys()))
        w.writeheader()
        w.writerows(rows)


# ---------------------------------------------------------------- the run
class Run:
    """The workload matrix. Each phase labels the sampler, then records engine counters."""

    def __init__(self, app, sampler, root, files, out):
        self.app, self.sampler, self.root, self.files, self.out = app, sampler, root, files, out
        self.engine_rows = []
        self.notes = []  # what each phase did, in words, for summary.md

    def enter(self, phase):
        self.sampler.phase = phase
        print(f"[f53_qualify] {datetime.datetime.now():%H:%M:%S} phase: {phase}", flush=True)
        self.check_machine()

    def check_machine(self):
        if self.sampler.low_memory:
            raise RuntimeError("the machine dropped below 1 GB free memory; stopped to protect it.")

    def engine(self, label):
        r = self.app.tool_json("get_resource_report")
        e, p = r.get("engine", {}), r.get("process", {})
        self.engine_rows.append({
            "t_s": round(time.monotonic() - self.sampler.t0, 1), "phase": self.sampler.phase, "label": label,
            "private_mib": _mib(p.get("privateBytes")), "decoded_mib": _mib(e.get("decodedMediaBytes")),
            "decoded_files": e.get("decodedFiles"), "regions": e.get("regionsReferencingMedia"),
            "derived_mib": _mib(e.get("derivedCacheBytes")), "held_mib": _mib(e.get("heldAfterEvictionBytes")),
            "streamed_files": e.get("streamedFiles"), "stream_window_mib": _mib(e.get("streamWindowBytes")),
            # F53 s4: finished stretches kept on disk (disk space, not memory).
            "on_disk_mib": _mib(e.get("derivedOnDiskBytes")), "disk_stretch_regions": e.get("diskStretchRegions"),
            "disk_refusals": e.get("diskRenderFailures"),
            # F53 s4 (Q5): silent blocks of streamed audio. Windows are now let go far from the
            # playhead and taken back before it arrives; a late one shows up HERE, not as an underrun.
            "stream_fell_behind": e.get("streamFellBehindBlocks"), "stream_jump_waits": e.get("streamJumpWaitBlocks"),
            "underruns": r.get("underruns"), "sample_rate": r.get("sampleRate"), "block": r.get("blockSize"),
            "refusals": e.get("mediaRefusals")})
        return self.engine_rows[-1]

    def hold(self, seconds, label):
        """Wait while sampling; read the engine every 5 s."""
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            time.sleep(min(5.0, max(0.0, end - time.monotonic())))
            self.engine(label)
            self.check_machine()

    def wait_for_jobs(self, limit):
        deadline = time.monotonic() + limit
        next_engine = time.monotonic()
        while time.monotonic() < deadline:
            listing = self.app.tool_json("list_jobs")
            if listing.get("busy_count", 0) == 0:
                self._refuse_failed_jobs(listing)
                return
            if time.monotonic() >= next_engine:  # engine counters every 5 s while waiting too
                self.engine("waiting for jobs")
                next_engine = time.monotonic() + 5.0
            self.check_machine()
            time.sleep(1.0)
        raise RuntimeError(f"jobs still busy after {limit:.0f} s.")

    def _refuse_failed_jobs(self, listing):
        """Stop the run, with Tocco's own reason, if a job failed since the last wait.

        WHY: "nothing is busy" also means "the job FAILED". Run 4 took a failed freeze
        for a finished one and only stopped at the unfreeze, with the wrong sentence.
        Side effect: remembers which failures it has already reported.
        """
        seen = self.__dict__.setdefault("_reported_failures", set())
        for job in listing.get("jobs", []):
            if job.get("status") != "failed" or job.get("job_id") in seen:
                continue
            seen.add(job.get("job_id"))
            raise RuntimeError(f"job '{job.get('kind')}' failed in Tocco: {job.get('error', '(no reason given)')}")


def _mib(v):
    return None if v is None else round(v / MIB, 1)


def phase_startup(run):
    run.enter("empty startup")
    run.app.command("set_master_mute", {"muted": True})
    run.hold(20, "idle")
    run.notes.append("Empty startup, idle 20 s, master muted.")


def phase_starter_songs(run):
    templates = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "assets", "templates")
    for name in ("Demo Song", "Acoustic Song", "Songwriter"):
        run.enter(f"starter: {name}")
        copy = os.path.join(run.root, f"{name}.json")
        shutil.copyfile(os.path.join(templates, f"{name}.json"), copy)
        run.app.command("load_project", {"path": copy}, timeout=120)
        run.app.command("set_master_mute", {"muted": True})
        run.app.command("play")
        run.hold(10, "playing")
        run.app.command("stop")
        run.engine("stopped")
    run.notes.append("Opened the three starter songs (Demo Song, Acoustic Song, Songwriter); 10 s play each.")


def phase_ten_files(run):
    run.enter("ten five-minute files")
    run.app.command("new_project")
    run.app.command("set_master_mute", {"muted": True})
    run.app.command("set_tempo", {"bpm": BPM})
    for i, path in enumerate(run.files):
        run.app.command("add_track", {"id": f"trk_{i}", "name": f"Take {i}", "type": "audio"})
        run.app.command("import_audio_file", {"track_id": f"trk_{i}", "file_path": path, "start_beat": 0.0,
                                              "region_id": f"rgn_{i}_0", "loop_bpm_policy": "ignore"}, timeout=300)
    run.hold(10, "ten files loaded")
    run.notes.append("New song, ten tracks, one unique 5-minute 48 kHz stereo file each.")


def phase_duplicates(run):
    run.enter("100 regions over the 10 files")
    for i in range(10):
        for k in range(1, 10):
            run.app.command("duplicate_region", {"region_id": f"rgn_{i}_0", "new_region_id": f"rgn_{i}_{k}",
                                                 "start_beat": FILE_BEATS * k})
    run.hold(10, "100 regions")
    run.notes.append("Nine duplicates of each region later in the song: 100 regions, still 10 files.")


STRETCH_BPMS = [100.0, 105.0, 110.0, 115.0, 125.0, 130.0, 135.0, 140.0]


def phase_stretched(run):
    run.enter("eight stretched variants")
    # 120 is left out on purpose: a region "recorded" at the song's own tempo plays at
    # native speed, so it is not a stretch. Runs 1-18 used 100 + 5n, which hit 120 at
    # n = 4 and measured SEVEN stretches while saying eight (the 7-vs-8 puzzle, 09-30).
    assert BPM not in STRETCH_BPMS and len(STRETCH_BPMS) == 8
    for n, bpm in enumerate(STRETCH_BPMS):
        run.app.command("set_region_loop_bpm", {"track_id": f"trk_{n}", "region_id": f"rgn_{n}_1",
                                                "loop_original_bpm": bpm})
    run.wait_for_jobs(1800)  # stretches are background jobs now (F53 s4)
    row = run.engine("stretches ready")
    _refuse_short_of_eight_stretches(row)
    run.app.command("seek", {"position_beats": FILE_BEATS})
    run.app.command("play")
    run.hold(20, "playing stretched")
    run.app.command("stop")
    run.notes.append("Eight regions given a different original tempo (100-140 BPM, never the song's 120) so each"
                     " is time-stretched; the run checks all eight are stretches on disk; played 20 s over them.")


def _refuse_short_of_eight_stretches(row):
    """The spec's workload is EIGHT stretched variants; a run that measured fewer must not print a verdict."""
    regions = row.get("disk_stretch_regions")
    if regions == len(STRETCH_BPMS):
        return
    raise RuntimeError(
        f"expected {len(STRETCH_BPMS)} stretched regions on disk, Tocco reports {regions} "
        f"(disk refusals: {row.get('disk_refusals')}). Either a variant plays at native speed "
        f"(its tempo equals the song's) or the disk refused a stretch (see the refusals count).")


def phase_export(run):
    run.enter("export 5 minutes")
    target = os.path.join(run.root, "export_test.wav")
    run.app.command("render_to_file", {"file_path": target, "start_beat": 0.0, "end_beat": FILE_BEATS,
                                       "sample_rate": SR, "bit_depth": 24}, timeout=60)
    run.wait_for_jobs(1800)
    run.engine("after export")
    size = os.path.getsize(target) if os.path.exists(target) else 0
    run.notes.append(f"Exported the first 5 minutes (10 tracks) to WAV 48 kHz/24-bit: {size / MIB:.0f} MB written.")
    if os.path.exists(target):
        os.remove(target)


def phase_freeze(run):
    run.enter("freeze / unfreeze")
    # Every workload track holds ten 5-minute regions (50 min), past Tocco's 20-minute
    # render ceiling, so freezing one is REFUSED by design (run 5: "Render duration
    # (3000 s) exceeds ... 1200 s"). An eleventh track holding one of the same files
    # (5 min) is frozen instead -- inside the full 100-region song, so the memory
    # measured is still a freeze under the heavy workload.
    run.app.command("add_track", {"id": "trk_freeze", "name": "Freeze", "type": "audio"})
    run.app.command("import_audio_file", {"track_id": "trk_freeze", "file_path": run.files[9], "start_beat": 0.0,
                                          "region_id": "rgn_freeze", "loop_bpm_policy": "ignore"}, timeout=300)
    run.app.command("freeze_track", {"track_id": "trk_freeze"}, timeout=1800)
    run.wait_for_jobs(1800)
    run.engine("frozen")
    run.app.command("unfreeze_track", {"track_id": "trk_freeze"}, timeout=300)
    run.hold(5, "unfrozen")
    run.notes.append("Froze and unfroze an eleventh track holding one 5-minute file (every workload track is"
                     " 50 min, over the 20-minute render ceiling, so freezing one is refused by design).")


def phase_separation(run):
    run.enter("separation")
    try:
        run.app.command("separate_stems", {"track_id": "trk_0", "audio_path": run.files[0]}, timeout=1800)
        run.wait_for_jobs(1800)
        run.notes.append("Separated take 0 (the built-in frequency split when no learned model is installed).")
    except RuntimeError as e:
        run.notes.append(f"Separation NOT measured: {e}")
    run.engine("after separation")


def phase_open_close(run, cycles):
    run.enter(f"{cycles} save/open cycles")
    song = os.path.join(run.root, "qualify_song.tocco")
    run.app.command("save_project", {"path": song}, timeout=300)
    for c in range(cycles):
        run.app.command("new_project")
        run.app.command("load_project", {"path": song}, timeout=300)
        run.engine(f"cycle {c + 1}")
    run.app.command("set_master_mute", {"muted": True})
    run.notes.append(f"Saved the test song, then {cycles} times: close (new empty song) and open it again.")
    return song


def phase_long_play(run, minutes):
    run.enter(f"playback {minutes} min")
    # The first two file-lengths (10 min): plain regions, then the eight stretched ones.
    # The whole song (6000 beats) is over Tocco's 4000-beat cycle limit -- run 6 was refused.
    run.app.command("set_cycle_region", {"start_beat": 0.0, "end_beat": FILE_BEATS * 2})
    run.app.command("set_cycle_enabled", {"enabled": True})
    run.app.command("play")
    run.hold(minutes * 60, "long playback")
    run.app.command("stop")
    run.notes.append(f"Played the test song {minutes} min with a 10-minute cycle on (master muted).")


def phase_close_and_settle(run, seconds):
    run.enter("song closed, settling")
    run.app.command("new_project")
    run.app.command("set_master_mute", {"muted": True})
    run.hold(seconds, "closed")
    run.notes.append(f"Closed the song (new empty song) and let it settle {seconds} s.")


def measure_latency(run, n=40):
    """An ordinary control (mute a track) through the agent's route, timed twice:
    the ROUND TRIP (what this script waits) and Tocco's OWN handling time, which the
    reply carries as `tocco_handled_ms` (F53 s4). The round trip includes the file
    channel's polling -- Tocco looks for a request every 100 ms, so up to 100 ms of
    it is waiting to be noticed (runs 1-18 judged that; the old note here said
    "~20 ms", which was wrong). The 100 ms target is judged on Tocco's own time."""
    run.enter("control latency")
    rows = []
    for i in range(n):
        t = time.perf_counter()
        reply = run.app.call("dispatch_command", {"command_name": "toggle_mute",
                                                  "arguments": {"track_id": "trk_1"}})
        trip = round((time.perf_counter() - t) * 1000.0, 2)
        if reply.get("error") or not reply.get("result", {}).get("success", False):
            raise RuntimeError(f"toggle_mute refused: {json.dumps(reply)[:400]}")
        handled = ((reply.get("result") or {}).get("_meta") or {}).get("tocco_handled_ms")
        if not isinstance(handled, (int, float)):
            raise RuntimeError("Tocco's reply has no tocco_handled_ms -- this build predates it; "
                               "the round trip alone cannot be judged (it includes the 100 ms polling).")
        rows.append({"i": i, "ms": trip, "tocco_ms": handled})
    write_csv(os.path.join(run.out, "latency.csv"), rows)
    return dict(_percentiles(rows, "tocco_ms"), n=n,
                **{f"trip_{k}": v for k, v in _percentiles(rows, "ms").items()})


def _percentiles(rows, key):
    ms = sorted(r[key] for r in rows)
    return {"p50_ms": ms[len(ms) // 2], "p95_ms": ms[int(0.95 * (len(ms) - 1))], "max_ms": ms[-1]}


# ---------------------------------------------------------------- verdicts
def median_private(rows, phase, last_n):
    vals = [r["private_mib"] for r in rows if r["phase"] == phase]
    return statistics.median(vals[-last_n:]) if vals else None


def verdicts(samples, engine_rows, latency):
    """Each spec target as MEASURED vs TARGET with a pass/fail word. Missing = not measured."""
    peak_private = max((r["private_mib"] for r in samples), default=None)
    peak_combined = max((r["private_mib"] + r["helpers_private_mib"] for r in samples), default=None)
    peak_decoded = max((r["decoded_mib"] or 0 for r in engine_rows), default=None)
    peak_derived = max((r["derived_mib"] or 0 for r in engine_rows), default=None)
    baseline = median_private(samples, "empty startup", 10)
    settled = median_private(samples, "song closed, settling", 30)
    allowance = None if baseline is None else max(128.0, 0.10 * baseline)
    under = [r["underruns"] for r in engine_rows if r["underruns"] is not None]
    out = [
        _row("Tocco private memory, peak", peak_private, BUDGET["private"] / MIB),
        _row("Tocco + helpers, peak", peak_combined, BUDGET["combined"] / MIB),
        _row("Decoded audio held, peak", peak_decoded, BUDGET["decoded"] / MIB),
        _row("Derived (stretch/timing) cache, peak", peak_derived, BUDGET["derived"] / MIB),
    ]
    if baseline is not None and settled is not None:
        out.append(_row("Back to baseline after closing (growth)", round(settled - baseline, 1), allowance))
    out.append({"what": "Device underruns during the run", "measured": (under[-1] - under[0]) if under else None,
                "target": 0, "unit": "", "verdict": _word((under[-1] - under[0]) if under else None, 0)})
    out.append({"what": "Control handled by Tocco, p95 (mute; from the reply)", "measured": latency["p95_ms"],
                "target": 100, "unit": "ms", "verdict": _word(latency["p95_ms"], 100)})
    out.append({"what": "Control round trip p95 (adds the channel's 100 ms polling)",
                "measured": latency.get("trip_p95_ms"), "target": "--", "unit": "ms", "verdict": "measured only"})
    # Streamed-audio silences (Q5). Counters grow for the engine's life and are read at phase
    # boundaries, so a growth WITHIN the playback phase is what playback itself caused.
    fell = _growth(engine_rows, "stream_fell_behind")
    out.append({"what": "Streamed audio fell behind the disk (silent blocks)", "measured": fell,
                "target": 0, "unit": "blocks", "verdict": _word(fell, 0)})
    jumps = _growth(engine_rows, "stream_jump_waits", phase="playback")
    out.append({"what": "Jump waits during the long playback (silent blocks; Play itself may cost one per region)",
                "measured": jumps, "target": "--", "unit": "",
                "verdict": "measured only" if jumps is not None else "NOT MEASURED"})
    return out, {"baseline_mib": baseline, "settled_mib": settled, "allowance_mib": allowance}


def _growth(engine_rows, key, phase=None):
    """How much a cumulative engine counter grew (over the phases whose name starts with `phase`, or the
    whole run). None = never read. A prefix, because the playback phase is named for its length (run 18)."""
    vals = [r[key] for r in engine_rows
            if r.get(key) is not None and (phase is None or str(r["phase"]).startswith(phase))]
    return (vals[-1] - vals[0]) if vals else None


def _row(what, measured, target):
    # A sum of two 0.1-MiB readings prints as 2240.1000000000004 unless rounded (run 13).
    measured = None if measured is None else round(measured, 1)
    return {"what": what, "measured": measured, "target": round(target, 1), "unit": "MiB",
            "verdict": _word(measured, target)}


def _word(measured, target):
    if measured is None:
        return "NOT MEASURED"
    return "within" if measured <= target else "OVER"


# ---------------------------------------------------------------- outputs
def plot(samples, engine_rows, path):
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    fig, ax = plt.subplots(figsize=(13, 6.5), dpi=110)
    t = [r["t_s"] / 60.0 for r in samples]
    ax.plot(t, [r["private_mib"] for r in samples], label="Tocco private memory", linewidth=2.2, color="#1f5fa8")
    ax.plot(t, [r["private_mib"] + r["helpers_private_mib"] for r in samples], label="Tocco + helpers",
            linewidth=1.4, color="#6a8fc0", linestyle="--")
    et = [r["t_s"] / 60.0 for r in engine_rows]
    ax.plot(et, [r["decoded_mib"] or 0 for r in engine_rows], label="Decoded audio", color="#2e7d32", linewidth=1.6)
    ax.plot(et, [r["derived_mib"] or 0 for r in engine_rows], label="Stretch/timing cache", color="#b35900",
            linewidth=1.6)
    for y, name in ((BUDGET["private"] / MIB, "private budget 2 GiB"), (BUDGET["decoded"] / MIB, "decoded 768 MiB"),
                    (BUDGET["derived"] / MIB, "cache 256 MiB")):
        ax.axhline(y, color="#888888", linewidth=0.9, linestyle=":")
        ax.text(0.2, y + 15, name, fontsize=11, color="#444444")
    _shade_phases(ax, samples)
    ax.set_xlabel("minutes since Tocco started", fontsize=13)
    ax.set_ylabel("MiB", fontsize=13)
    ax.set_title("F53 qualification: memory over the workload matrix (shipping build)", fontsize=14)
    ax.tick_params(labelsize=11)
    ax.legend(fontsize=11, loc="upper right")
    fig.tight_layout()
    fig.savefig(path)
    plt.close(fig)


def _shade_phases(ax, samples):
    start, current, band = 0.0, None, 0
    for r in samples + [{"t_s": samples[-1]["t_s"] if samples else 0, "phase": None}]:
        if r["phase"] != current:
            if current is not None:
                x0, x1 = start / 60.0, r["t_s"] / 60.0
                if band % 2:
                    ax.axvspan(x0, x1, color="#000000", alpha=0.05)
                ax.text((x0 + x1) / 2, ax.get_ylim()[1] * 0.02, current, rotation=90, fontsize=9,
                        ha="center", va="bottom", color="#333333")
                band += 1
            current, start = r["phase"], r["t_s"]


def write_summary(out, meta, rows, retention, latency, notes, error):
    lines = [f"# F53 qualification run — {meta['started']}", "",
             f"Build: `{meta['exe']}` (modified {meta['exe_time']}). Device: {meta['device']}.",
             f"Sampling: every {SAMPLE_INTERVAL_S:.0f} s (process memory, from outside the app); engine counters every 5 s"
             " and at each phase boundary.", ""]
    if error:
        lines += [f"**RUN STOPPED EARLY:** {error}", ""]
    lines += ["| Target | Measured | Budget | Verdict |", "|---|---|---|---|"]
    for r in rows:
        m = "—" if r["measured"] is None else f"{r['measured']} {r['unit']}"
        lines.append(f"| {r['what']} | {m} | {r['target']} {r['unit']} | {r['verdict']} |")
    lines += ["", f"Baseline (median of the last 10 s of empty startup): {retention['baseline_mib']} MiB; "
              f"after closing the song (median of the last 30 s): {retention['settled_mib']} MiB; "
              f"allowed growth max(128 MiB, 10%) = {retention['allowance_mib']} MiB.",
              f"Control over {latency['n']} mutes -- Tocco's own handling: p50 {latency['p50_ms']} ms, p95"
              f" {latency['p95_ms']} ms, max {latency['max_ms']} ms; round trip: p50 {latency.get('trip_p50_ms')} ms,"
              f" p95 {latency.get('trip_p95_ms')} ms, max {latency.get('trip_max_ms')} ms (the round trip adds the"
              f" file channel's polling: Tocco looks for a request every 100 ms).",
              "", "## What was run", ""] + [f"- {n}" for n in notes]
    with open(os.path.join(out, "summary.md"), "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")


# ---------------------------------------------------------------- main
def parse_args():
    repo = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--exe", default=os.path.join(repo, "build", "Release", "Tocco.exe"))
    ap.add_argument("--out", default=os.path.join(repo, "docs", "superpowers", "milestones", "f53-qualification",
                                                  datetime.date.today().isoformat()))
    ap.add_argument("--play-minutes", type=int, default=30, help="long playback phase (spec: 30)")
    ap.add_argument("--cycles", type=int, default=20, help="save/open cycles (spec: 20)")
    ap.add_argument("--settle-seconds", type=int, default=120)
    ap.add_argument("--keep-fixtures", action="store_true")
    ap.add_argument("--stop-after", choices=STOP_POINTS, default=None,
                    help="close the song and settle right after this step (pins retention to a step)")
    return ap.parse_args()


STOP_POINTS = ["starters", "files", "duplicates", "stretched", "export", "freeze", "separation", "cycles"]
NO_LATENCY = {"n": 0, "p50_ms": None, "p95_ms": None, "max_ms": None}


def run_matrix(run, args):
    """The workload in order. With --stop-after, the song is closed and left to settle
    right after that step -- so a retention figure can be pinned to the step that
    left memory behind (Q9: run 7 kept 1.5 GB after closing, cause unmeasured).
    Returns the latency figures; a stopped run did not measure them, and says so."""
    steps = [("starters", phase_starter_songs), ("files", phase_ten_files), ("duplicates", phase_duplicates),
             ("stretched", phase_stretched), ("export", phase_export), ("freeze", phase_freeze),
             ("separation", phase_separation), ("cycles", lambda r: phase_open_close(r, args.cycles))]
    phase_startup(run)
    for name, step in steps:
        step(run)
        if name == args.stop_after:
            run.notes.append(f"Stopped the workload after '{name}' (--stop-after), then closed the song.")
            phase_close_and_settle(run, args.settle_seconds)
            return dict(NO_LATENCY)
    latency = measure_latency(run)
    phase_long_play(run, args.play_minutes)
    phase_close_and_settle(run, args.settle_seconds)
    return latency


def main():
    args = parse_args()
    if not os.path.isfile(args.exe):
        sys.exit(f"Tocco not found at {args.exe} -- build the Release app first.")
    root = tempfile.mkdtemp(prefix="tocco_f53_qualify_")
    if shutil.disk_usage(root).free < 3 * GIB:
        shutil.rmtree(root, ignore_errors=True)
        sys.exit("Less than 3 GB free on the temp disk; the test audio needs ~0.6 GB plus exports. Not started.")
    os.makedirs(args.out, exist_ok=True)
    meta = {"started": f"{datetime.datetime.now():%Y-%m-%d %H:%M}", "exe": args.exe,
            "exe_time": f"{datetime.datetime.fromtimestamp(os.path.getmtime(args.exe)):%Y-%m-%d %H:%M}",
            "device": "unknown", "root": root}
    print(f"[f53_qualify] writing test audio to {root}", flush=True)
    files = make_fixtures(root)
    app, sampler, run, latency, error = None, None, None, {"n": 0, "p50_ms": None, "p95_ms": None, "max_ms": None}, None
    try:
        app = Tocco(args.exe, root)
        sampler = Sampler(app.proc.pid, os.path.join(args.out, "samples.csv"))
        sampler.start()
        run = Run(app, sampler, root, files, args.out)
        latency = run_matrix(run, args)
    except Exception as e:  # the run stops; what was measured is still written
        error = str(e)
        print(f"[f53_qualify] STOPPED: {error}", flush=True)
    finally:
        finish(app, sampler, run, meta, latency, error, args, root)
    return 1 if error else 0


def finish(app, sampler, run, meta, latency, error, args, root):
    if sampler:
        sampler.finish()
    if app:
        app.close()
    samples = sampler.rows if sampler else []
    engine_rows = run.engine_rows if run else []
    write_csv(os.path.join(args.out, "engine.csv"), engine_rows)
    rates = [r for r in engine_rows if r.get("sample_rate")]
    if rates:
        meta["device"] = f"{rates[-1]['sample_rate']} Hz, {rates[-1]['block']}-sample blocks"
    if samples:
        rows, retention = verdicts(samples, engine_rows, latency)
        plot(samples, engine_rows, os.path.join(args.out, "memory.png"))
        write_summary(args.out, meta, rows, retention, latency, run.notes if run else [], error)
        with open(os.path.join(args.out, "summary.json"), "w", encoding="utf-8") as f:
            json.dump({"meta": meta, "verdicts": rows, "retention": retention, "latency": latency,
                       "error": error}, f, indent=2)
    if not args.keep_fixtures:
        shutil.rmtree(root, ignore_errors=True)
    print(f"[f53_qualify] done{' (STOPPED EARLY)' if error else ''}; results in {args.out}", flush=True)


if __name__ == "__main__":
    sys.exit(main())
