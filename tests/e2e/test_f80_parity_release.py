#!/usr/bin/env python3
"""
F80 — The Parity Release (`tests/e2e/test_f80_parity_release.py`).
Requirements: `Q01`, `Q02`, `Q03` (exercising integrated workflows across `C01–C46`,
`E01–E06`, `T01–T06`, and `R01–R04` on the packaged/installed release build).

Runs all 5 Stage 2 integrated sessions against the extracted production `Tocco.exe`
outside the repository checkout using isolated user data profiles (`TOCCO_APP_DATA_ROOT`),
plus the Stage 3 negative package-corruption refusal proof.
"""

from __future__ import annotations

import base64
import hashlib
import json
import math
import os
import shutil
import struct
import subprocess
import sys
import time
import urllib.error
import urllib.request
import uuid
import wave
import xml.etree.ElementTree as ET
import zipfile
from pathlib import Path

import soundfile as sf

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / "tools"))
sys.path.insert(0, str(REPO_ROOT / "tests" / "e2e"))

import verify_release_package  # noqa: E402
from harness import StreamQueue, parse_or_fail, send_json_rpc, terminate_and_wait  # noqa: E402


def resolve_installed_dir(temp_extract_root: Path) -> Path:
    dist_dir = REPO_ROOT / "dist"
    if dist_dir.is_dir():
        pkg_dirs = sorted(dist_dir.glob("package-*"), key=lambda p: p.stat().st_mtime, reverse=True)
        for pkg_dir in pkg_dirs:
            id_file = pkg_dir / "identity.json"
            if id_file.is_file():
                ident = json.loads(id_file.read_text(encoding="utf-8-sig"))
                installed_candidate = Path(ident.get("installed", ""))
                if (installed_candidate / "Tocco.exe").is_file() and (installed_candidate / "package-manifest.json").is_file():
                    return installed_candidate
                zip_candidate = Path(ident.get("artifact", ""))
                if zip_candidate.is_file():
                    extract_dir = temp_extract_root / "Tocco-Extracted"
                    extract_dir.mkdir(parents=True, exist_ok=True)
                    with zipfile.ZipFile(zip_candidate, "r") as zf:
                        zf.extractall(extract_dir)
                    manifests = list(extract_dir.rglob("package-manifest.json"))
                    if manifests:
                        return manifests[0].parent

    cpack_dir = REPO_ROOT / "build" / "_CPack_Packages" / "win64" / "ZIP" / "Tocco-0.1.0-win64"
    if (cpack_dir / "Tocco.exe").is_file() and (cpack_dir / "package-manifest.json").is_file():
        target = temp_extract_root / "Tocco-Installed"
        if target.exists():
            shutil.rmtree(target, ignore_errors=True)
        shutil.copytree(cpack_dir, target)
        return target

    zip_path = REPO_ROOT / "build" / "Tocco-0.1.3-win64-portable.zip"
    assert zip_path.is_file(), f"No dist/package-*/identity.json, {cpack_dir}, or {zip_path} found; run package.ps1 first."
    extract_dir = temp_extract_root / "Tocco-Extracted"
    extract_dir.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(zip_path, "r") as zf:
        zf.extractall(extract_dir)
    manifests = list(extract_dir.rglob("package-manifest.json"))
    assert manifests, f"No package-manifest.json found inside {zip_path}"
    return manifests[0].parent


class InstalledApp:
    """Isolated installed Tocco.exe process running outside the checkout with its own clean profile."""

    def __init__(self, installed_dir: Path, project_root: Path, app_data_root: Path):
        self.installed_dir = installed_dir
        self.project_root = project_root
        self.app_data_root = app_data_root
        self.project_root.mkdir(parents=True, exist_ok=True)
        self.app_data_root.mkdir(parents=True, exist_ok=True)
        env = dict(os.environ, TOCCO_APP_DATA_ROOT=str(self.app_data_root))
        env.pop("TOCCO_TEST_SAVE_CRASH_AT", None)
        exe = self.installed_dir / "Tocco.exe"
        assert exe.is_file(), f"Installed Tocco.exe missing at {exe}"
        self.process = subprocess.Popen(
            [str(exe), "--headless", "--project-root", str(self.project_root)],
            cwd=str(self.installed_dir),
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            env=env,
        )
        self.process.stdout_queue = StreamQueue(self.process.stdout)
        self.process.stderr_queue = StreamQueue(self.process.stderr)
        self.count = 0
        send_json_rpc(self.process, {"jsonrpc": "2.0", "id": 0, "method": "initialize", "params": {}})

    def raw(self, name: str, args: dict | None = None, timeout: float = 30.0) -> dict:
        self.count += 1
        return send_json_rpc(
            self.process,
            {
                "jsonrpc": "2.0",
                "id": self.count,
                "method": "tools/call",
                "params": {"name": name, "arguments": args or {}},
            },
            timeout=timeout,
        )

    def call_raw(self, name: str, args: dict | None = None, timeout: float = 30.0) -> dict:
        reply = self.raw(name, args or {}, timeout=timeout)
        assert "error" not in reply, reply
        return reply["result"]

    def call_json(self, name: str, args: dict | None = None, expect: bool = True, timeout: float = 30.0):
        reply = self.raw(name, args or {}, timeout=timeout)
        if not expect:
            if "error" in reply:
                return reply["error"].get("message", str(reply["error"]))
            res = reply["result"]
            assert res.get("isError", False), f"{name} was expected to refuse, but succeeded: {res}"
            return res["content"][0]["text"]
        assert "error" not in reply, reply
        res = reply["result"]
        if isinstance(res, dict) and "content" in res and isinstance(res["content"], list):
            assert not res.get("isError", False), f"{name} failed: {res}"
            txt = res["content"][0]["text"]
            return json.JSONDecoder().raw_decode(txt.lstrip())[0]
        return res

    def keep(self, proposal_id: str, seconds: float = 45.0) -> dict:
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            res = self.call_json("accept_musical_proposal", {"proposal_id": proposal_id, "approved_by_user": True})
            if res.get("status") == "accepted":
                return res
            time.sleep(0.05)
        raise AssertionError(f"Keep deadline exceeded for {proposal_id}")

    def command(self, name: str, args: dict | None = None, expect: bool = True, timeout: float = 30.0) -> dict:
        res = self.call_raw("dispatch_command", {"command_name": name, "arguments": args or {}}, timeout=timeout)
        assert res["success"] == expect, (name, res)
        return res

    def command_json(self, name: str, args: dict | None = None, expect: bool = True, timeout: float = 30.0):
        res = self.command(name, args or {}, expect=expect, timeout=timeout)
        txt = res["content"][0]["text"]
        if not expect:
            return txt
        return json.JSONDecoder().raw_decode(txt.lstrip())[0]

    def text(self, res: dict) -> str:
        return res["content"][0]["text"]

    def job(self, job_id: str, seconds: float = 60.0, timeout: float | None = None) -> dict:
        limit = timeout if timeout is not None else seconds
        deadline = time.monotonic() + limit
        while time.monotonic() < deadline:
            job = parse_or_fail(self.text(self.call_raw("get_job", {"job_id": job_id})), "F80 job " + job_id)
            if job["status"].lower() not in ("queued", "running"):
                assert job["status"].lower() in ("done", "completed"), f"Job {job_id} did not complete cleanly: {job}"
                return job
            time.sleep(0.05)
        raise AssertionError(f"F80: job {job_id} did not finish within {limit} s")

    def state(self) -> dict:
        return parse_or_fail(self.text(self.call_raw("get_shadow_state")), "F80 shadow_state")

    def close(self) -> None:
        terminate_and_wait(self.process, name="F80 installed app")


def write_harmonic_wav(path: Path, freq_hz: float = 220.0, duration_s: float = 2.0, sr: int = 44100) -> str:
    path.parent.mkdir(parents=True, exist_ok=True)
    n_frames = int(round(duration_s * sr))
    samples = bytearray()
    for i in range(n_frames):
        t = i / float(sr)
        env = min(1.0, i / (0.02 * sr), (n_frames - i) / (0.04 * sr))
        val = env * (
            0.35 * math.sin(2.0 * math.pi * freq_hz * t)
            + 0.12 * math.sin(2.0 * math.pi * (freq_hz * 2.0) * t)
            + 0.05 * math.sin(2.0 * math.pi * (freq_hz * 3.0) * t)
        )
        pcm = max(-32767, min(32767, int(round(val * 32767.0))))
        samples.extend(struct.pack("<h", pcm))
    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(sr)
        wf.writeframes(bytes(samples))
    return hashlib.sha256(path.read_bytes()).hexdigest().lower()


def http_post_json(url: str, payload: dict, timeout: float = 6.0) -> tuple[int, dict]:
    body = json.dumps(payload).encode("utf-8")
    req = urllib.request.Request(
        url, data=body, headers={"Content-Type": "application/json"}, method="POST"
    )
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            raw = resp.read().decode("utf-8")
            return resp.status, json.JSONDecoder().raw_decode(raw.lstrip())[0]
    except urllib.error.HTTPError as err:
        raw = err.read().decode("utf-8", errors="replace")
        try:
            return err.code, json.JSONDecoder().raw_decode(raw.lstrip())[0]
        except Exception:
            return err.code, {"status": "error", "raw": raw}


def verify_decoded_audio(path: Path, min_rms: float = 1e-4) -> dict:
    assert path.is_file() and path.stat().st_size > 256, f"Audio file missing or empty: {path}"
    data, sr = sf.read(str(path), always_2d=True)
    n_frames, n_ch = data.shape
    assert n_frames > int(sr * 0.2), f"Decoded audio too short ({n_frames} frames): {path}"
    sum_sq = 0.0
    peak = 0.0
    for ch in range(n_ch):
        col = data[:, ch]
        for v in col:
            fv = float(v)
            assert math.isfinite(fv), f"Non-finite sample in {path}"
            av = abs(fv)
            if av > peak:
                peak = av
            sum_sq += fv * fv
    rms = math.sqrt(sum_sq / float(n_frames * n_ch))
    assert rms >= min_rms, f"Audio file {path} is silent (rms={rms:.6f} < {min_rms})"
    assert peak <= 1.05, f"Audio file {path} clipped severely (peak={peak:.4f})"
    return {
        "path": str(path),
        "sample_rate": sr,
        "channels": n_ch,
        "frames": n_frames,
        "rms": round(rms, 5),
        "peak": round(peak, 5),
    }


def run_negative_corruption_proofs(installed_dir: Path, work_root: Path, expected_exe_sha: str) -> dict:
    print("[F80] Running Stage 3 negative package-corruption refusal proofs...")
    backup_dir = work_root / "negative_corruption_backups"
    backup_dir.mkdir(parents=True, exist_ok=True)

    # Proof A: Missing / removed bundled sound asset is refused by name
    sound_files = (
        sorted((installed_dir / "assets" / "samples").rglob("*.flac"))
        + sorted((installed_dir / "assets" / "samples").rglob("*.wav"))
        + sorted((installed_dir / "assets" / "loops").rglob("*.wav"))
    )
    assert sound_files, "Expected bundled sound files under assets/samples/ or assets/loops/"
    victim_sound = sound_files[0]
    victim_name = victim_sound.name
    sound_backup = backup_dir / victim_name
    shutil.copy2(victim_sound, sound_backup)
    try:
        victim_sound.unlink()
        ok_a, errors_a, _ = verify_release_package.verify_installed_directory(installed_dir, expected_exe_sha)
    finally:
        shutil.copy2(sound_backup, victim_sound)
    assert not ok_a, "Corrupted package with missing sound asset must be refused!"
    joined_a = "\n".join(errors_a)
    assert victim_name in joined_a, f"Refusal must name missing sound {victim_name}, got:\n{joined_a}"

    # Proof B: Wrong executable identity on Tocco.exe is refused by name
    tocco_exe = installed_dir / "Tocco.exe"
    exe_backup = backup_dir / "Tocco.exe.bak"
    shutil.copy2(tocco_exe, exe_backup)
    try:
        shutil.copy2(installed_dir / "ToccoMovieWorker.exe", tocco_exe)
        ok_b, errors_b, _ = verify_release_package.verify_installed_directory(installed_dir, expected_exe_sha)
    finally:
        shutil.copy2(exe_backup, tocco_exe)
    assert not ok_b, "Corrupted package with wrong Tocco.exe identity must be refused!"
    joined_b = "\n".join(errors_b)
    assert "Tocco.exe" in joined_b and "wrong executable identity" in joined_b, (
        f"Refusal must name Tocco.exe and wrong executable identity, got:\n{joined_b}"
    )

    shutil.rmtree(backup_dir, ignore_errors=True)
    return {
        "missing_sound_refused": True,
        "missing_sound_victim": victim_name,
        "missing_sound_error_sample": errors_a[0],
        "wrong_exe_identity_refused": True,
        "wrong_exe_error_sample": [e for e in errors_b if "wrong executable identity" in e][0],
    }


def run_session_1_voice_guitar_takes_comp_pitch_export(installed_dir: Path, work_root: Path) -> dict:
    print("[F80] Session 1: Voice/Guitar recording, takes, comping, True Pitch & export...")
    s1_root = work_root / "session1_voice_guitar"
    proj_dir = s1_root / "Project"
    profile_a = s1_root / "ProfileA"
    profile_b = s1_root / "ProfileB"
    proj_dir.mkdir(parents=True, exist_ok=True)

    take1_wav = proj_dir / "vocal_pass_1.wav"
    take2_wav = proj_dir / "vocal_pass_2.wav"
    write_harmonic_wav(take1_wav, freq_hz=220.0, duration_s=4.0)
    write_harmonic_wav(take2_wav, freq_hz=261.63, duration_s=4.0)

    app = InstalledApp(installed_dir, proj_dir, profile_a)
    try:
        app.command("new_project", {"unsaved": "discard"})
        app.command("set_tempo", {"bpm": 120})
        app.command("add_track", {"id": "trk_vocal", "name": "Lead Vocal", "type": "audio"})
        app.command("add_track", {"id": "trk_donor", "name": "Donor Pass", "type": "audio"})

        app.command(
            "import_audio_file",
            {
                "track_id": "trk_vocal",
                "region_id": "reg_vocal",
                "file_path": str(take1_wav),
                "start_beat": 0.0,
                "loop_original_bpm": 120,
                "loop_bpm_policy": "ignore",
            },
        )
        app.command(
            "import_audio_file",
            {
                "track_id": "trk_donor",
                "region_id": "reg_donor",
                "file_path": str(take2_wav),
                "start_beat": 0.0,
                "loop_original_bpm": 120,
                "loop_bpm_policy": "ignore",
            },
        )

        song_path = proj_dir / "Session1_VocalComp.tocco"
        app.command("save_project", {"path": str(song_path)})

        # Add reg_donor as a second take on reg_vocal, then mute donor track
        app.command(
            "add_take_from_region",
            {"region_id": "reg_vocal", "source_region_id": "reg_donor"},
        )
        takes = app.command_json("list_takes", {"region_id": "reg_vocal"})
        assert isinstance(takes, list) and len(takes) >= 2, f"Expected >= 2 takes on reg_vocal, got: {takes}"
        take1_id = takes[0]["take_id"]
        take2_id = takes[-1]["take_id"]
        app.command("toggle_mute", {"track_id": "trk_donor"})

        # Run True Pitch tuning on reg_vocal first (adds a tuned take to reg_vocal's take stack)
        tune_res = app.command("tune_take", {"region_id": "reg_vocal", "strength_pct": 85})
        if str(tune_res.get("created_id", "")).startswith("job_"):
            app.job(tune_res["created_id"])
            deadline = time.monotonic() + 5.0
            while time.monotonic() < deadline:
                t_after = app.command_json("list_takes", {"region_id": "reg_vocal"})
                if isinstance(t_after, list) and len(t_after) >= 3:
                    break
                time.sleep(0.05)

        # Comp/splice beats 0..2 from take1_id and 2..4 from take2_id with crossfade
        app.command(
            "splice_take",
            {
                "region_id": "reg_vocal",
                "splices": [
                    {"split_beat": 0.0, "take_id": take1_id},
                    {"split_beat": 2.0, "take_id": take2_id},
                ],
                "end_beat": 4.0,
                "crossfade_beats": 0.05,
            },
        )

        app.command("save_project", {"path": str(song_path)})
        assert song_path.is_file()

        wav_out = proj_dir / "session1_master.wav"
        q_wav = app.command(
            "render_to_file",
            {
                "file_path": str(wav_out),
                "start_beat": 0,
                "end_beat": 8,
                "sample_rate": 44100,
                "bit_depth": 24,
                "format": "wav",
            },
        )
        app.job(q_wav["created_id"])

        mp3_out = proj_dir / "session1_master.mp3"
        q_mp3 = app.command(
            "render_to_file",
            {
                "file_path": str(mp3_out),
                "start_beat": 0,
                "end_beat": 8,
                "sample_rate": 44100,
                "format": "mp3",
                "bitrate_kbps": 192,
            },
        )
        app.job(q_mp3["created_id"])
        assert mp3_out.is_file() and mp3_out.stat().st_size > 512
    finally:
        app.close()

    # Reopen saved project on a clean profile (ProfileB)
    app_b = InstalledApp(installed_dir, proj_dir, profile_b)
    try:
        app_b.command("load_project", {"unsaved": "discard", "path": str(song_path)})
        state_b = app_b.state()
        vocal_trk = next(t for t in state_b["tracks"] if t["id"] == "trk_vocal")
        vocal_regions = vocal_trk.get("regions", [])
        assert len(vocal_regions) >= 2, f"Expected >= 2 spliced comp regions on trk_vocal, got: {vocal_regions}"
    finally:
        app_b.close()

    audio_metrics = verify_decoded_audio(wav_out)
    return {
        "saved_project": str(song_path),
        "wav_metrics": audio_metrics,
        "mp3_size_bytes": mp3_out.stat().st_size,
        "reopened_clean_profile_comp_regions": len(vocal_regions),
    }


def run_session_2_loops_drummer_synth_sections_automation(installed_dir: Path, work_root: Path) -> dict:
    print("[F80] Session 2: Loop, Drummer, Synth song with section changes & automation...")
    s2_root = work_root / "session2_arrangement"
    proj_dir = s2_root / "Project"
    profile = s2_root / "Profile"
    stems_dir = proj_dir / "stems"
    proj_dir.mkdir(parents=True, exist_ok=True)
    stems_dir.mkdir(parents=True, exist_ok=True)

    app = InstalledApp(installed_dir, proj_dir, profile)
    try:
        app.command("new_project", {"unsaved": "discard"})
        app.command("set_tempo", {"bpm": 120})

        # 1. Drummer track
        app.command("add_track", {"id": "drums", "name": "Studio Drummer", "type": "drummer"})
        app.command("generate_drummer_pattern", {"track_id": "drums", "start_beat": 0, "length_beats": 8})

        # 2. Synth MIDI track with preset, patch control, and arpeggiator
        app.command("add_track", {"id": "pad", "name": "Arp Synth", "type": "midi"})
        app.command("set_track_instrument", {"track_id": "pad", "preset": "soft_pad"})
        app.command("set_patch_control", {"track_id": "pad", "control_id": "space", "value": 0.7})
        app.command(
            "set_arpeggiator",
            {"track_id": "pad", "enabled": True, "mode": "up_down", "rate": "1/8", "octaves": 2, "gate": 0.75},
        )
        app.command("create_midi_region", {"track_id": "pad", "region_id": "pad_r", "start_beat": 0, "length_beats": 8})
        notes = [
            {"pitch": p, "start_beat": 0, "length_beats": 8, "velocity": 0.65}
            for p in (52, 56, 59, 64)
        ]
        app.command("add_notes", {"region_id": "pad_r", "notes": notes})

        # 3. Audio track with bundled loop from installed assets/loops/
        loops = sorted((installed_dir / "assets" / "loops").rglob("*.wav")) + sorted(
            (installed_dir / "assets" / "loops").rglob("*.flac")
        )
        assert loops, "No bundled starter loops found in installed assets/loops/"
        loop_copy = proj_dir / loops[0].name
        shutil.copy2(loops[0], loop_copy)
        app.command("add_track", {"id": "keys", "name": "Starter Loop", "type": "audio"})
        app.command(
            "import_audio_file",
            {
                "track_id": "keys",
                "region_id": "keys_r",
                "file_path": str(loop_copy),
                "start_beat": 0,
                "loop_original_bpm": 120,
                "loop_bpm_policy": "ignore",
            },
        )

        # 4. Sections and boundary-splitting section reorder
        sec_intro = app.command("add_section", {"name": "Intro", "start_beat": 0.0, "length_beats": 4.0})["created_id"]
        sec_verse = app.command("add_section", {"name": "Verse", "start_beat": 4.0, "length_beats": 4.0})["created_id"]
        app.command(
            "reorder_section",
            {"section_id": sec_verse, "before_section_id": sec_intro, "crossing_policy": "split_at_boundaries"},
        )

        # 5. Curve-shaped volume automation
        app.command(
            "add_automation_point",
            {"track_id": "pad", "parameter_id": "volume", "beat": 0.0, "value": -12.0, "id": "pt_a"},
        )
        app.command(
            "add_automation_point",
            {"track_id": "pad", "parameter_id": "volume", "beat": 8.0, "value": -4.0, "id": "pt_b"},
        )
        app.command(
            "set_automation_curve_shape",
            {"track_id": "pad", "parameter_id": "volume", "point_ids": ["pt_a"], "shape": "scurve"},
        )

        # 6. Export master WAV and per-track stems
        master_wav = proj_dir / "session2_master.wav"
        q_master = app.command(
            "render_to_file",
            {"file_path": str(master_wav), "start_beat": 0, "end_beat": 8, "sample_rate": 44100, "bit_depth": 24},
        )
        app.job(q_master["created_id"])

        q_stems = app.command(
            "export_stems",
            {"destination_folder": str(stems_dir), "start_beat": 0, "end_beat": 8, "sample_rate": 44100, "bit_depth": 24},
        )
        app.job(q_stems["created_id"])
    finally:
        app.close()

    master_metrics = verify_decoded_audio(master_wav)
    stem_files = sorted(stems_dir.glob("*.wav"))
    assert len(stem_files) >= 3, f"Expected >= 3 stem WAVs, found {[p.name for p in stem_files]}"
    for sf_path in stem_files:
        verify_decoded_audio(sf_path, min_rms=1e-5)

    return {
        "master_metrics": master_metrics,
        "stem_count": len(stem_files),
        "bundled_loop_used": loops[0].name,
    }


def run_session_3_midi_notation_tempo_key_print(installed_dir: Path, work_root: Path) -> dict:
    print("[F80] Session 3: MIDI/notation composition with tempo/key changes, turn_the_tune & print...")
    s3_root = work_root / "session3_notation"
    proj_dir = s3_root / "Project"
    profile = s3_root / "Profile"
    proj_dir.mkdir(parents=True, exist_ok=True)

    app = InstalledApp(installed_dir, proj_dir, profile)
    try:
        app.command("new_project", {"unsaved": "discard"})
        app.command("set_project_key", {"key": "G minor"})
        app.command("add_time_signature_event", {"start_beat": 4.0, "numerator": 3, "denominator": 4})
        app.command("add_tempo_event", {"start_beat": 0.0, "bpm": 112.0, "curve_type": "linear_ramp"})
        app.command("add_tempo_event", {"start_beat": 4.0, "bpm": 96.0, "curve_type": "step"})

        app.command("add_track", {"id": "trk_flute", "name": "Chamber Flute", "type": "midi"})
        app.command(
            "create_midi_region",
            {"track_id": "trk_flute", "region_id": "reg_flute", "start_beat": 0.0, "length_beats": 12.0},
        )
        melody = [60, 62, 64, 65, 67]
        for i, pitch in enumerate(melody):
            app.command(
                "add_midi_note",
                {
                    "region_id": "reg_flute",
                    "pitch": pitch,
                    "start_beat": i * 2.0,
                    "length_beats": 1.8,
                    "velocity": 0.75,
                },
            )

        app.command("set_selection", {"track_ids": ["trk_flute"], "region_ids": ["reg_flute"]})
        song_path = proj_dir / "Session3_Score.tocco"
        app.command("save_project", {"path": str(song_path)})

        # Exercise F76 propose_melody_turns ("Turn the tune")
        ctx = app.call_json("get_selected_musical_context")
        options = app.call_json(
            "request_musical_options",
            {
                "operation": "propose_melody_turns",
                "source_revision": ctx["source_revision"],
                "selection_revision": ctx["selection_revision"],
                "intention": "turn the melody upside down around its first note",
                "hard_constraints": {"axis": "first_note"},
            },
        )
        upside = next(c["candidate_id"] for c in options["candidates"] if c["label"].startswith("Upside down"))
        proposed = app.call_json(
            "submit_musical_option",
            {"result_id": options["result_id"], "candidate_id": upside, "author": "F80 Session 3"},
        )
        render_info = app.call_json("render_musical_proposal", {"proposal_id": proposed["proposal_id"]})
        app.job(render_info["preview_job_id"])
        app.keep(proposed["proposal_id"])

        midi_out = proj_dir / "session3_score.mid"
        xml_out = proj_dir / "session3_score.musicxml"
        pdf_out = proj_dir / "session3_score.pdf"

        app.command("export_midi_file", {"file_path": str(midi_out)})
        app.command("export_musicxml", {"file_path": str(xml_out)})
        pdf_q = app.command("export_score_pdf", {"file_path": str(pdf_out), "track_id": "trk_flute"})
        app.job(pdf_q["created_id"])
    finally:
        app.close()

    assert midi_out.is_file() and midi_out.read_bytes().startswith(b"MThd")
    assert xml_out.is_file()
    tree = ET.parse(str(xml_out))
    root = tree.getroot()
    assert root.tag.endswith("score-partwise")
    notes_xml = list(root.iter("note"))
    assert len(notes_xml) >= 5

    pdf_bytes = pdf_out.read_bytes()
    assert pdf_bytes.startswith(b"%PDF-"), "Score PDF must begin with %PDF- header"
    assert b"/Type /Page" in pdf_bytes, "Score PDF must contain at least one rendered page"

    return {
        "midi_bytes": len(midi_out.read_bytes()),
        "musicxml_notes": len(notes_xml),
        "pdf_bytes": len(pdf_bytes),
    }


def ensure_f77_movie_fixture(target_mp4: Path) -> None:
    manifest_path = REPO_ROOT / "tests" / "temp" / "f77-fixtures.json"
    need_gen = True
    if manifest_path.is_file():
        try:
            m = json.loads(manifest_path.read_text(encoding="utf-8-sig"))
            if Path(m.get("audio_movie", "")).is_file():
                need_gen = False
        except Exception:
            need_gen = True
    if need_gen:
        unit_exe = REPO_ROOT / "build" / "Release" / "unit_tests.exe"
        subprocess.run(
            [str(unit_exe), "F77 offset WAV and movie export preserve source and old destinations"],
            cwd=str(REPO_ROOT),
            check=True,
            capture_output=True,
            text=True,
            timeout=60,
        )
    m = json.loads(manifest_path.read_text(encoding="utf-8-sig"))
    shutil.copy2(Path(m["audio_movie"]), target_mp4)


def run_session_4_movie_lessons_companion_handoff(installed_dir: Path, work_root: Path) -> dict:
    print("[F80] Session 4: Movie soundtrack + lessons/practice + companion remote/scratch/archive handoff...")
    s4_root = work_root / "session4_integrated"
    proj_dir = s4_root / "Project"
    profile_a = s4_root / "ProfileA"
    profile_b = s4_root / "ProfileB"
    proj_dir.mkdir(parents=True, exist_ok=True)

    import test_f78_practice  # noqa: E402

    movie_path = proj_dir / "reference_scene.mp4"
    ensure_f77_movie_fixture(movie_path)
    assert movie_path.is_file() and movie_path.stat().st_size > 1024

    app = InstalledApp(installed_dir, proj_dir, profile_a)
    try:
        app.command("new_project", {"unsaved": "discard"})
        app.command("set_tempo", {"bpm": 120})
        song_file = proj_dir / "Session4_Studio.tocco"
        app.command("save_project", {"path": str(song_file)})

        # --- Part A: Movie Scoring (F77 / E01-E02) ---
        imp_q = app.command("import_movie", {"path": str(movie_path), "reference_audio": True})
        app.job(imp_q["created_id"])
        deadline = time.monotonic() + 5.0
        while time.monotonic() < deadline:
            mv = app.command_json("get_movie", {})
            if mv and mv.get("path"):
                break
            time.sleep(0.05)
        app.command("set_movie_offset", {"seconds": 0.25})
        app.command("add_track", {"id": "trk_cue", "name": "Cue Strings", "type": "midi"})
        app.command("set_track_instrument", {"track_id": "trk_cue", "preset": "soft_pad"})
        app.command("create_midi_region", {"track_id": "trk_cue", "region_id": "reg_cue", "start_beat": 0.0, "length_beats": 4.0})
        for p in (60, 64, 67):
            app.command(
                "add_midi_note",
                {"region_id": "reg_cue", "pitch": p, "start_beat": 0.0, "length_beats": 3.5, "velocity": 0.8},
            )

        cue_wav = proj_dir / "movie_cue.wav"
        q_cue_wav = app.command(
            "export_movie_soundtrack",
            {"destination": str(cue_wav), "mix_original": False, "movie_output": False},
        )
        app.job(q_cue_wav["created_id"])
        verify_decoded_audio(cue_wav)

        cue_mp4 = proj_dir / "movie_cue_muxed.mp4"
        q_cue_mp4 = app.command(
            "export_movie_soundtrack",
            {"destination": str(cue_mp4), "mix_original": False, "movie_output": True},
        )
        app.job(q_cue_mp4["created_id"])
        assert cue_mp4.is_file() and cue_mp4.stat().st_size > 2048

        # --- Part B: Lessons & Practice (F78 / E03-E04) ---
        lessons_data = app.command_json("list_lessons", {})
        lessons_list = lessons_data if isinstance(lessons_data, list) else lessons_data.get("lessons", [])
        assert len(lessons_list) >= 16

        piano_open = app.command("open_lesson", {"lesson_id": "piano-01"})
        assert piano_open.get("created_id")
        played_events = [
            {"note": 60, "seconds": float(s), "confidence": 1, "cents": 0}
            for s in (0, 2, 4, 6)
        ]
        piano_eval = app.command_json(
            "assess_lesson",
            {
                "lesson_id": "piano-01",
                "tempo_bpm": 60,
                "events": played_events,
                "device_available": True,
                "permission_granted": True,
                "signal_present": True,
            },
        )
        assert piano_eval.get("status") == "assessed" and piano_eval.get("matched") == 4

        guitar_wav = proj_dir / "guitar_practice_take.wav"
        test_f78_practice.write_guitar(guitar_wav)
        ga_res = app.command(
            "assess_lesson_audio",
            {
                "lesson_id": "guitar-01",
                "path": str(guitar_wav),
                "tempo_bpm": 60,
                "monophonic_confirmed": True,
            },
        )
        ga_job = app.job(ga_res["created_id"], timeout=125.0)
        ga_eval = json.loads(ga_job["result_ref"])
        assert ga_eval.get("status") == "assessed" and ga_eval.get("matched") == 4

        # --- Part C: Companion Remote, Scratch Capture & Portable Handoff (F79 / E05-E06) ---
        r_state = app.command_json(
            "remote_set_enabled",
            {"enabled": True, "start_endpoint": True, "port": 0, "bind_address": "127.0.0.1"},
        )
        port = int(r_state["endpoint_port"])
        assert port > 0
        base_url = f"http://127.0.0.1:{port}"

        inv = app.command_json("remote_create_invitation", {"device_hint": "F80 Companion Tablet", "ttl_ms": 60000})

        code_http, pair_resp = http_post_json(
            f"{base_url}/api/v1/pair/request",
            {
                "invitation_id": inv["invitation_id"],
                "pairing_code": inv["pairing_code"],
                "invitation_secret": inv["invitation_secret"],
                "client_label": "F80 Companion Tablet",
                "platform": "ios_safari",
            },
        )
        assert code_http == 200 and pair_resp.get("status") == "pending_confirmation"
        assert "session_token" not in pair_resp, "session_token must not be returned before desktop confirmation"
        sess_id = pair_resp["session_id"]

        conf = app.command_json("remote_confirm_pairing", {"session_id": sess_id, "accept": True})
        token = conf["session_token"]
        assert token.startswith("tok_")

        # Sync initial song state via session.heartbeat
        _, hb_resp = http_post_json(
            f"{base_url}/api/v1/command",
            {
                "session_id": sess_id,
                "session_token": token,
                "sequence": 1,
                "action": "session.heartbeat",
            },
        )
        assert hb_resp.get("status") == "ok", f"session.heartbeat failed: {hb_resp}"
        song_ctx = hb_resp["song"]
        proj_id = song_ctx["project_id"]
        song_sess = song_ctx["song_session"]
        rev = int(song_ctx["revision"])

        # Execute sound.set_controls with brightness + resonance, scratch.upload, and live note_on over HTTP
        _, cmd1 = http_post_json(
            f"{base_url}/api/v1/command",
            {
                "session_id": sess_id,
                "session_token": token,
                "sequence": 2,
                "project_id": proj_id,
                "song_session": song_sess,
                "expected_revision": rev,
                "action": "sound.set_controls",
                "track_id": "trk_cue",
                "brightness": 0.75,
                "resonance": 0.40,
                "attack": 0.08,
                "release": 0.50,
            },
        )
        assert cmd1.get("status") == "ok", f"sound.set_controls failed: {cmd1}"
        rev = int(cmd1.get("song", {}).get("revision", rev))

        scratch_wav = proj_dir / "voice_memo.wav"
        scratch_sha = write_harmonic_wav(scratch_wav, freq_hz=330.0, duration_s=1.0)
        scratch_b64 = base64.b64encode(scratch_wav.read_bytes()).decode("ascii")
        _, cmd3 = http_post_json(
            f"{base_url}/api/v1/command",
            {
                "session_id": sess_id,
                "session_token": token,
                "sequence": 3,
                "project_id": proj_id,
                "song_session": song_sess,
                "expected_revision": rev,
                "action": "scratch.upload",
                "title": "Bridge Motif Memo",
                "user_notes": "Hummed away from desk",
                "musical_intention": "Try doubling strings in bar 2",
                "sha256": scratch_sha,
                "wav_base64": scratch_b64,
            },
        )
        assert cmd3.get("status") == "ok", f"scratch.upload failed: {cmd3}"
        capture_id = cmd3["capture_id"]

        _, cmd2 = http_post_json(
            f"{base_url}/api/v1/command",
            {
                "session_id": sess_id,
                "session_token": token,
                "sequence": 4,
                "project_id": proj_id,
                "song_session": song_sess,
                "expected_revision": rev,
                "action": "performance.note_on",
                "track_id": "trk_cue",
                "pitch": 64,
                "velocity": 0.9,
            },
        )
        assert cmd2.get("status") == "ok", f"performance.note_on failed: {cmd2}"

        # Disconnect companion and verify held note is cleaned up immediately
        _, disc = http_post_json(
            f"{base_url}/api/v1/disconnect",
            {"session_id": sess_id, "session_token": token, "reason": "walked_back_to_desk"},
        )
        assert disc.get("status") == "ok"
        snap_after = app.command_json("remote_status", {})
        sess_row = next(s for s in snap_after["sessions"] if s["session_id"] == sess_id)
        assert sess_row["held_notes_count"] == 0

        # Import scratch capture in 1 Undo step, verify Undo/Redo and project media
        tracks_before_scratch = len(app.state()["tracks"])
        app.command(
            "remote_import_scratch_capture",
            {"capture_id": capture_id, "target_track_id": "new", "start_beat": 4.0, "append_to_song_notes": True},
        )
        copied_scratch = proj_dir / "audio" / f"scratch_{capture_id}.wav"
        assert copied_scratch.is_file()
        assert len(app.state()["tracks"]) == tracks_before_scratch + 1

        app.command("undo")
        assert len(app.state()["tracks"]) == tracks_before_scratch

        app.command("redo")
        assert len(app.state()["tracks"]) == tracks_before_scratch + 1
        assert copied_scratch.is_file()
        app.command("save_project", {"path": str(song_file)})

        # Archive project for portable handoff and reopen on a clean profile
        archive_dest = proj_dir / "Archives"
        archive_dest.mkdir(parents=True, exist_ok=True)
        arch_q = app.command(
            "archive_project",
            {"destination_folder": str(archive_dest), "archive_name": "Session4_Archive"},
        )
        arch_job = app.job(arch_q["created_id"])
        arch_info = json.loads(arch_job["result_ref"])
        archive_folder = Path(arch_info["archive_folder"])
    finally:
        app.close()

    transferred_root = s4_root / "Transferred"
    transferred_root.mkdir(parents=True, exist_ok=True)
    moved_archive = transferred_root / "Session4_Archive"
    shutil.move(str(archive_folder), str(moved_archive))
    archived_song_path = moved_archive / "Session4_Archive.mbx"
    if not archived_song_path.is_file():
        candidates = list(moved_archive.glob("*.mbx")) + list(moved_archive.glob("*.tocco"))
        assert candidates, f"Archived song file missing in {moved_archive}"
        archived_song_path = candidates[0]

    # Open the transferred archive on a fresh clean profile (ProfileB)
    app_b = InstalledApp(installed_dir, transferred_root, profile_b)
    try:
        app_b.command("load_project", {"unsaved": "discard", "path": str(archived_song_path)})
        st_b = app_b.state()
        assert len(st_b.get("tracks", [])) >= 2
        assert "Hummed away from desk" in st_b["project_metadata"].get("song_notes", "")
    finally:
        app_b.close()

    return {
        "movie_wav_exported": str(cue_wav),
        "movie_mp4_size": cue_mp4.stat().st_size,
        "lessons_verified": len(lessons_list),
        "archived_song": str(archived_song_path),
    }


def run_session_5_fresh_collaborator_and_protected_element(installed_dir: Path, work_root: Path) -> dict:
    print("[F80] Session 5: Save/reopen with fresh AI collaborator & protected musical element...")
    s5_root = work_root / "session5_collaboration"
    proj_dir = s5_root / "Project"
    profile_a = s5_root / "ProfileA"
    profile_b = s5_root / "ProfileB"
    proj_dir.mkdir(parents=True, exist_ok=True)

    song_path = proj_dir / "Session5_ProtectedMelody.tocco"
    question_str = "Does Steady Pulse leave more room for the vocal entrance at bar 1 than Open Voicing?"
    answer_str = "Steady Pulse leaves bar 1 clearer; keep the lead melody untouched."

    # Session A: Author melody + chords, protect the melody, generate style-pack options, record comparison question + answer, save
    concern_str = "Keep the chorus lead melody intact while exploring chord movement underneath."
    app_a = InstalledApp(installed_dir, proj_dir, profile_a)
    try:
        app_a.command("new_project", {"unsaved": "discard"})
        app_a.command("set_tempo", {"bpm": 116})
        app_a.command("add_track", {"id": "trk_mel", "name": "Lead Melody", "type": "midi"})
        app_a.command(
            "create_midi_region",
            {"track_id": "trk_mel", "region_id": "reg_mel", "start_beat": 0.0, "length_beats": 16.0},
        )
        app_a.command("add_track", {"id": "trk_harm", "name": "Harmony Bed", "type": "midi"})
        app_a.command(
            "create_midi_region",
            {"track_id": "trk_harm", "region_id": "reg_harm", "start_beat": 0.0, "length_beats": 16.0},
        )
        for bar in range(4):
            for pitch in ([48, 55, 60, 64] if bar % 2 == 0 else [41, 48, 53, 57]):
                app_a.command(
                    "add_midi_note",
                    {
                        "region_id": "reg_harm",
                        "pitch": pitch,
                        "start_beat": bar * 4.0,
                        "length_beats": 4.0,
                        "velocity": 0.7,
                    },
                )
            app_a.command(
                "add_midi_note",
                {
                    "region_id": "reg_mel",
                    "pitch": 76 if bar % 2 == 0 else 77,
                    "start_beat": bar * 4.0,
                    "length_beats": 4.0,
                    "velocity": 0.8,
                },
            )

        app_a.command("set_selection", {"track_ids": ["trk_harm", "trk_mel"], "region_ids": ["reg_harm", "reg_mel"]})
        app_a.command("save_project", {"path": str(song_path)})
        pack_src = REPO_ROOT / "tests" / "fixtures" / "f56-independent-pack"
        pack_dst = proj_dir / "f56-independent-pack"
        shutil.copytree(pack_src, pack_dst)
        app_a.call_json("install_style_pack", {"path": str(pack_dst)})
        ctx = app_a.call_json("get_selected_musical_context")
        identity = {"project_id": ctx["project_id"], "source_revision": ctx["source_revision"]}

        # Record a musical intention while protecting Lead Melody (reg_mel)
        app_a.call_json(
            "write_musical_intention",
            dict(
                identity,
                action="create",
                wording=concern_str,
                author="F80 Session A",
                start_beat=0,
                end_beat=16,
                protected_ids=["reg_mel"],
            ),
        )

        opts = app_a.call_json(
            "request_musical_options",
            {
                "operation": "apply_style_pack",
                "source_revision": ctx["source_revision"],
                "selection_revision": ctx["selection_revision"],
                "intention": concern_str,
                "track_roles": {"trk_harm": "harmony", "trk_mel": "melody"},
                "hard_constraints": {"pack_id": "codex.sparse-offbeat-support"},
                "seed": 7,
            },
        )
        proposals = []
        for choice in ("A", "B"):
            prop = app_a.call_json(
                "submit_musical_option",
                {"result_id": opts["result_id"], "candidate_id": choice, "author": "F80 Session A"},
            )
            proposals.append(prop["proposal_id"])
            rnd = app_a.call_json("render_musical_proposal", {"proposal_id": proposals[-1]})
            app_a.job(rnd["preview_job_id"])

        asked = app_a.call_json(
            "record_musical_comparison",
            dict(
                identity,
                action="ask",
                question=question_str,
                use_case="singing over it today",
                asked_by="F80 Session A",
                intention_id="",
                proposal_ids=proposals,
            ),
        )
        app_a.call_json(
            "record_musical_comparison",
            {
                "project_id": identity["project_id"],
                "action": "respond",
                "comparison_id": asked["comparison_id"],
                "choice": "original",
                "words": answer_str,
                "responder": "F80 Session A",
            },
        )
        for p_id in proposals:
            app_a.call_json("reject_musical_proposal", {"proposal_id": p_id, "reason": "Keep original in Session 5 fixture."})
        app_a.command("save_project", {"path": str(song_path)})
    finally:
        app_a.close()

    # Session B: Fresh collaborator process on clean ProfileB opens the saved .tocco path alone
    app_b = InstalledApp(installed_dir, proj_dir, profile_b)
    try:
        app_b.command("load_project", {"unsaved": "discard", "path": str(song_path)})
        focused = app_b.call_json("get_selected_musical_context")
        conversation = focused["conversation"]
        asked_b = conversation["recent_comparisons"][0]
        assert asked_b["question"] == question_str, asked_b
        assert asked_b["current_response"]["words"] == answer_str, asked_b
        assert "reg_mel" in conversation["intention"]["protected_ids"], conversation["intention"]

        # Attempt to submit a proposal touching the protected melody region -> must be refused naming "protected object"
        st_b = app_b.state()
        mel_track = next(t for t in st_b["tracks"] if t["id"] == "trk_mel")
        note = mel_track["regions"][0]["midi_notes"][0]
        refusal_txt = app_b.call_json(
            "submit_musical_proposal",
            {
                "author": "F80 Session B",
                "source_revision": focused["source_revision"],
                "selection_revision": focused["selection_revision"],
                "concern": concern_str,
                "intention_id": conversation["intention"]["id"],
                "explanation": "Deliberate protected-note violation",
                "range_start_beat": 0,
                "range_end_beat": 16,
                "operations": [
                    {
                        "command_name": "update_midi_note",
                        "arguments": {
                            "note_id": note["id"],
                            "pitch": 60,
                            "start_beat": note["start_beat"],
                            "length_beats": note["length_beats"],
                            "velocity": note["velocity"],
                        },
                    }
                ],
            },
            expect=False,
        )
        assert "protected object" in refusal_txt.lower(), f"Refusal must name 'protected object', got: {refusal_txt}"
    finally:
        app_b.close()

    return {
        "saved_song": str(song_path),
        "protected_region_id": "reg_mel",
        "recovered_question": question_str,
        "protected_refusal_message": refusal_txt,
    }


def main() -> int:
    work_root = REPO_ROOT / "tests" / "temp" / f"f80-e2e-{uuid.uuid4().hex[:10]}"
    work_root.mkdir(parents=True, exist_ok=True)
    try:
        installed_dir = resolve_installed_dir(work_root)
        release_exe = REPO_ROOT / "build" / "Release" / "Tocco.exe"
        expected_sha = (
            verify_release_package.sha256_of_file(release_exe)
            if release_exe.is_file()
            else verify_release_package.sha256_of_file(installed_dir / "Tocco.exe")
        )

        # 1. Verify intact installed package
        ok_pkg, pkg_errors, pkg_summary = verify_release_package.verify_installed_directory(installed_dir, expected_sha)
        assert ok_pkg, "Intact installed package failed verification:\n" + "\n".join(pkg_errors)

        # 2. Negative corruption refusal proofs
        neg_proof = run_negative_corruption_proofs(installed_dir, work_root, expected_sha)

        # 3. Run all 5 Stage 2 integrated sessions on the installed build
        s1 = run_session_1_voice_guitar_takes_comp_pitch_export(installed_dir, work_root)
        s2 = run_session_2_loops_drummer_synth_sections_automation(installed_dir, work_root)
        s3 = run_session_3_midi_notation_tempo_key_print(installed_dir, work_root)
        s4 = run_session_4_movie_lessons_companion_handoff(installed_dir, work_root)
        s5 = run_session_5_fresh_collaborator_and_protected_element(installed_dir, work_root)

        report = {
            "status": "PASS",
            "package_summary": pkg_summary,
            "negative_corruption_proofs": neg_proof,
            "session_1_voice_guitar": s1,
            "session_2_loops_drummer_synth": s2,
            "session_3_midi_notation_print": s3,
            "session_4_movie_lessons_remote": s4,
            "session_5_collaboration_protected": s5,
        }
        evidence_dir = REPO_ROOT / "docs" / "milestones" / "f80-evidence"
        evidence_dir.mkdir(parents=True, exist_ok=True)
        (evidence_dir / "f80-integrated-acceptance-report.json").write_text(
            json.dumps(report, indent=2), encoding="utf-8"
        )
        print("F80 PARITY RELEASE E2E: ALL 5 INTEGRATED SESSIONS + NEGATIVE CORRUPTION PROOFS PASSED.")
        return 0
    finally:
        shutil.rmtree(work_root, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
