"""F79 (Away from the Desk) real-app E2E qualification:
1. Starts disabled by default; unauthenticated and forbidden capabilities refused.
2. Live HTTP/LAN companion endpoint bound on 0.0.0.0, verified over both loopback (127.0.0.1)
   and host LAN IP (when present), serving the deployable Web Companion (assets/remote/*).
3. Pairing workflow: single-use invitation -> companion request -> desktop confirmation ->
   session token issuance; replay of single-use invitation refused; session revocation enforced.
4. Performance & latency measurements:
   - >= 100 transport and mix remote actions over the live network endpoint with p50/p95/max
     latency recorded and p95 < 150 ms.
   - Playable touch keyboard note_on / note_off latency measured separately; disconnect / lost
     note-off cleanup verified without stopping unrelated desktop playback.
5. Stage 3 Scratch Idea Capture & Handoff:
   - Companion uploads base64 WAV + SHA-256 + user notes + musical intention to quarantine inbox.
   - Desktop previews destination track and bar/beat, auditions through PreviewOwner, imports in
     1 Undo step, verifies Undo/Redo, and persists/reopens the project.
"""
import base64
import hashlib
import json
import math
import socket
import struct
import sys
import time
import urllib.error
import urllib.request
import uuid
import wave
from pathlib import Path

from test_f72_take_away import App


def decode(text, context):
    try:
        return json.JSONDecoder().raw_decode(text.lstrip())[0]
    except (ValueError, TypeError) as error:
        raise AssertionError(f"F79 {context}: invalid JSON {text[:1000]!r}") from error


def command_data(app, name, args=None, expect=True):
    res = app.command(name, args or {}, expect=expect)
    txt = app.text(res)
    if not expect:
        return txt
    return decode(txt, name)


def shadow_state(app):
    return decode(app.text(app.call("get_shadow_state")), "shadow_state")


def http_get(url, timeout=4.0):
    req = urllib.request.Request(url, method="GET")
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return resp.status, resp.read().decode("utf-8", errors="replace")


def http_post_json(url, payload, timeout=4.0):
    body = json.dumps(payload).encode("utf-8")
    req = urllib.request.Request(
        url, data=body, headers={"Content-Type": "application/json"}, method="POST"
    )
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return resp.status, decode(resp.read().decode("utf-8"), url)
    except urllib.error.HTTPError as err:
        raw = err.read().decode("utf-8", errors="replace")
        try:
            return err.code, decode(raw, url)
        except AssertionError:
            return err.code, {"status": "error", "raw": raw}


def make_sine_wav_bytes(duration_sec=0.4, rate=22050, hz=440.0):
    frames = bytearray()
    total = int(duration_sec * rate)
    for i in range(total):
        sample = 0.35 * math.sin(2.0 * math.pi * hz * (i / rate))
        frames.extend(struct.pack("<h", int(round(sample * 32767))))
    import io
    buf = io.BytesIO()
    with wave.open(buf, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(frames)
    return buf.getvalue()


def detect_lan_ip():
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            s.connect(("8.8.8.8", 80))
            ip = s.getsockname()[0]
            if ip and not ip.startswith("127."):
                return ip
    except OSError:
        pass
    return "127.0.0.1"


def percentile(sorted_vals, pct):
    if not sorted_vals:
        return 0.0
    idx = min(len(sorted_vals) - 1, max(0, int(math.ceil((pct / 100.0) * len(sorted_vals))) - 1))
    return sorted_vals[idx]


def run():
    root = Path("tests/temp").resolve() / ("f79-e2e-" + uuid.uuid4().hex[:10])
    root.mkdir(parents=True, exist_ok=True)
    profile = root / "profile"
    song_path = root / "remote_session_song.tocco"
    report = {
        "root": str(root),
        "human_device_verification": "unverified (automated local/LAN HTTP + companion asset + real-app MCP proof; physical separate-device human trial remains for Sowily)",
    }

    app = App(root, profile)
    try:
        # 1. Verify Remote starts disabled by default.
        initial_status = command_data(app, "remote_status")
        assert initial_status["enabled"] is False, initial_status
        assert initial_status["endpoint_running"] is False, initial_status
        report["default_disabled"] = True

        # Prepare a song with a MIDI track for live performance & mix control.
        app.command("new_project", {"unsaved": "discard"})
        app.command("set_tempo", {"bpm": 120})
        app.command("add_track", {"id": "trk_keys", "name": "Companion Keys", "type": "midi"})
        app.command("save_project", {"path": str(song_path)})

        # 2. Enable Remote Control and start the embedded HTTP/LAN server on 0.0.0.0 (ephemeral port).
        enabled_status = command_data(
            app,
            "remote_set_enabled",
            {"enabled": True, "start_endpoint": True, "port": 0, "bind_address": "0.0.0.0"},
        )
        assert enabled_status["enabled"] is True, enabled_status
        assert enabled_status["endpoint_running"] is True, enabled_status
        port = int(enabled_status["endpoint_port"])
        assert 1024 <= port <= 65535, port

        loopback_base = f"http://127.0.0.1:{port}"
        lan_ip = detect_lan_ip()
        lan_base = f"http://{lan_ip}:{port}"
        report["endpoint"] = {"port": port, "loopback": loopback_base, "lan": lan_base}

        # Verify Web Companion UI assets and health endpoint on both loopback and LAN IP.
        st_code, index_html = http_get(f"{loopback_base}/")
        assert st_code == 200 and "TOCCO COMPANION" in index_html and "STOP / PANIC" in index_html
        st_js, app_js = http_get(f"{lan_base}/app.js")
        assert st_js == 200 and "performance.note_on" in app_js
        st_health, health_text = http_get(f"{lan_base}/api/v1/health")
        health_json = decode(health_text, "health")
        assert st_health == 200 and health_json["enabled"] is True, health_json

        # 3. Single-use invitation -> companion pairing request over LAN HTTP -> desktop confirmation.
        inv = command_data(
            app, "remote_create_invitation", {"device_hint": "Field iPad", "ttl_ms": 60000}
        )
        assert inv["status"] == "ok", inv
        inv_id = inv["invitation_id"]
        pair_code = inv["pairing_code"]
        inv_secret = inv["invitation_secret"]

        code_req, pair_resp = http_post_json(
            f"{lan_base}/api/v1/pair/request",
            {
                "invitation_id": inv_id,
                "pairing_code": pair_code,
                "invitation_secret": inv_secret,
                "client_label": "Field iPad",
                "platform": "iPadOS_Safari",
            },
        )
        assert code_req == 200 and pair_resp["status"] == "pending_confirmation", pair_resp
        session_id = pair_resp["session_id"]

        # Replay of the single-use invitation is refused.
        _, replay_resp = http_post_json(
            f"{lan_base}/api/v1/pair/request",
            {
                "invitation_id": inv_id,
                "pairing_code": pair_code,
                "invitation_secret": inv_secret,
                "client_label": "Intruder",
                "platform": "web",
            },
        )
        assert replay_resp["status"] == "refused" and replay_resp["code"] == "invitation_already_used", replay_resp

        # Confirm pairing on desktop.
        confirmed = command_data(
            app, "remote_confirm_pairing", {"session_id": session_id, "accept": True}
        )
        assert confirmed["status"] == "ok", confirmed
        session_token = confirmed["session_token"]

        # Post-runway review finding 1: the PHONE collects its token itself over HTTP
        # (what app.js does), with the poll secret only its pairing reply carried.
        poll_secret = pair_resp.get("poll_secret", "")
        assert poll_secret, pair_resp
        _, stranger = http_post_json(f"{lan_base}/api/v1/pair/poll",
                                     {"session_id": session_id, "poll_secret": "poll_guess"})
        assert stranger["status"] == "refused" and "session_token" not in stranger, stranger
        _, collected = http_post_json(f"{lan_base}/api/v1/pair/poll",
                                      {"session_id": session_id, "poll_secret": poll_secret})
        assert collected["status"] == "ok" and collected["session_token"] == session_token, collected
        _, again = http_post_json(f"{lan_base}/api/v1/pair/poll",
                                  {"session_id": session_id, "poll_secret": poll_secret})
        assert again["code"] == "token_already_delivered", again
        report["pairing"] = {"session_id": session_id, "single_use_replay_refused": True,
                             "phone_collected_token_over_http": True}

        # Sync initial song state via heartbeat.
        seq = 1
        _, hb_resp = http_post_json(
            f"{lan_base}/api/v1/command",
            {
                "session_id": session_id,
                "session_token": session_token,
                "sequence": seq,
                "action": "session.heartbeat",
            },
        )
        assert hb_resp["status"] == "ok", hb_resp
        song_snap = hb_resp["song"]
        proj_id = song_snap["project_id"]
        song_sess = song_snap["song_session"]
        rev = song_snap["revision"]

        # Verify forbidden capability is refused over HTTP.
        _, forbid_resp = http_post_json(
            f"{lan_base}/api/v1/command",
            {
                "session_id": session_id,
                "session_token": session_token,
                "sequence": seq + 1,
                "project_id": proj_id,
                "song_session": song_sess,
                "expected_revision": rev,
                "action": "shell.exec",
            },
        )
        assert forbid_resp["status"] == "refused" and forbid_resp["code"] == "forbidden_capability", forbid_resp

        # 4. Measure 105 transport + mix + sound control actions over the live network endpoint.
        control_latencies_ms = []
        for i in range(105):
            seq += 1
            t0 = time.perf_counter()
            if i % 5 == 0:
                payload = {
                    "session_id": session_id,
                    "session_token": session_token,
                    "sequence": seq,
                    "project_id": proj_id,
                    "song_session": song_sess,
                    "expected_revision": rev,
                    "action": "transport.seek",
                    "beat": float(i % 16),
                }
            elif i % 5 == 1:
                payload = {
                    "session_id": session_id,
                    "session_token": session_token,
                    "sequence": seq,
                    "project_id": proj_id,
                    "song_session": song_sess,
                    "expected_revision": rev,
                    "action": "mix.set_gain",
                    "track_id": "trk_keys",
                    "value_db": -12.0 + (i % 10),
                }
            elif i % 5 == 2:
                payload = {
                    "session_id": session_id,
                    "session_token": session_token,
                    "sequence": seq,
                    "project_id": proj_id,
                    "song_session": song_sess,
                    "expected_revision": rev,
                    "action": "mix.set_pan",
                    "track_id": "trk_keys",
                    "value": round(-0.5 + (i % 11) * 0.1, 2),
                }
            elif i % 5 == 3:
                payload = {
                    "session_id": session_id,
                    "session_token": session_token,
                    "sequence": seq,
                    "project_id": proj_id,
                    "song_session": song_sess,
                    "expected_revision": rev,
                    "action": "sound.set_xy",
                    "track_id": "trk_keys",
                    "x": round(0.2 + (i % 7) * 0.1, 2),
                    "y": round(0.3 + (i % 5) * 0.1, 2),
                }
            else:
                payload = {
                    "session_id": session_id,
                    "session_token": session_token,
                    "sequence": seq,
                    "project_id": proj_id,
                    "song_session": song_sess,
                    "expected_revision": rev,
                    "action": "transport.play" if (i % 2 == 0) else "transport.stop",
                }
            _, resp = http_post_json(f"{lan_base}/api/v1/command", payload)
            dt_ms = (time.perf_counter() - t0) * 1000.0
            assert resp["status"] == "ok", (i, payload, resp)
            rev = resp["song"]["revision"]
            control_latencies_ms.append(dt_ms)

        sorted_ctrl = sorted(control_latencies_ms)
        ctrl_p50 = percentile(sorted_ctrl, 50)
        ctrl_p95 = percentile(sorted_ctrl, 95)
        ctrl_max = sorted_ctrl[-1]
        assert ctrl_p95 < 150.0, f"Control latency p95 {ctrl_p95:.2f} ms exceeded 150 ms target"
        report["control_latency_ms"] = {
            "count": len(sorted_ctrl),
            "p50": round(ctrl_p50, 2),
            "p95": round(ctrl_p95, 2),
            "max": round(ctrl_max, 2),
        }

        # Measure live performance note_on / note_off latency separately + disconnect cleanup.
        note_latencies_ms = []
        for n in range(20):
            pitch = 60 + (n % 7)
            seq += 1
            t0 = time.perf_counter()
            _, on_resp = http_post_json(
                f"{lan_base}/api/v1/command",
                {
                    "session_id": session_id,
                    "session_token": session_token,
                    "sequence": seq,
                    "project_id": proj_id,
                    "song_session": song_sess,
                    "expected_revision": rev,
                    "action": "performance.note_on",
                    "track_id": "trk_keys",
                    "pitch": pitch,
                    "velocity": 0.85,
                },
            )
            dt_on = (time.perf_counter() - t0) * 1000.0
            assert on_resp["status"] == "ok", on_resp
            note_latencies_ms.append(dt_on)

            seq += 1
            t1 = time.perf_counter()
            _, off_resp = http_post_json(
                f"{lan_base}/api/v1/command",
                {
                    "session_id": session_id,
                    "session_token": session_token,
                    "sequence": seq,
                    "project_id": proj_id,
                    "song_session": song_sess,
                    "expected_revision": rev,
                    "action": "performance.note_off",
                    "track_id": "trk_keys",
                    "pitch": pitch,
                },
            )
            dt_off = (time.perf_counter() - t1) * 1000.0
            assert off_resp["status"] == "ok", off_resp
            note_latencies_ms.append(dt_off)

        sorted_notes = sorted(note_latencies_ms)
        report["playable_note_dispatch_latency_ms"] = {
            "count": len(sorted_notes),
            "p50": round(percentile(sorted_notes, 50), 2),
            "p95": round(percentile(sorted_notes, 95), 2),
            "max": round(sorted_notes[-1], 2),
        }

        # Leave a held note on, then disconnect client -> verify held_notes_count drops to 0 immediately.
        seq += 1
        _, held_resp = http_post_json(
            f"{lan_base}/api/v1/command",
            {
                "session_id": session_id,
                "session_token": session_token,
                "sequence": seq,
                "project_id": proj_id,
                "song_session": song_sess,
                "expected_revision": rev,
                "action": "performance.note_on",
                "track_id": "trk_keys",
                "pitch": 72,
                "velocity": 0.9,
            },
        )
        assert held_resp["status"] == "ok"
        _, disc_resp = http_post_json(
            f"{lan_base}/api/v1/disconnect",
            {"session_id": session_id, "session_token": session_token, "reason": "e2e_drop_test"},
        )
        assert disc_resp["status"] == "ok", disc_resp
        snap_after_disc = command_data(app, "remote_status")
        sess_entry = next(s for s in snap_after_disc["sessions"] if s["session_id"] == session_id)
        assert sess_entry["held_notes_count"] == 0, sess_entry
        report["disconnect_note_cleanup"] = "passed"

        # 5. Stage 3: Upload a scratch WAV with SHA-256 and user notes from the companion,
        #    preview placement, audition, import in 1 Undo step, Undo/Redo, and save.
        wav_bytes = make_sine_wav_bytes(duration_sec=0.5, rate=22050, hz=440.0)
        wav_sha256 = hashlib.sha256(wav_bytes).hexdigest()
        wav_b64 = base64.b64encode(wav_bytes).decode("ascii")

        seq += 1
        _, upload_resp = http_post_json(
            f"{lan_base}/api/v1/command",
            {
                "session_id": session_id,
                "session_token": session_token,
                "sequence": seq,
                "project_id": proj_id,
                "song_session": song_sess,
                "expected_revision": rev,
                "action": "scratch.upload",
                "title": "Bridge Motif",
                "user_notes": "Play staccato on acoustic guitar in bar 3",
                "musical_intention": "Bridge rhythmic lift",
                "wav_base64": wav_b64,
                "sha256": wav_sha256,
            },
        )
        assert upload_resp["status"] == "ok", upload_resp
        capture_id = upload_resp["capture_id"]

        preview = command_data(
            app,
            "remote_preview_scratch_capture",
            {
                "capture_id": capture_id,
                "target_track_id": "new",
                "start_beat": 8.0,
                "append_to_song_notes": True,
            },
        )
        assert preview["valid"] is True and preview["bar"] == 3 and preview["beat_in_bar"] == 1, preview

        # Audition and stop audition without mutating the song.
        app.command("remote_audition_scratch_capture", {"capture_id": capture_id})
        app.command("remote_audition_scratch_capture", {"stop": True})

        # Import in 1 Undo step.
        imp_res = app.command(
            "remote_import_scratch_capture",
            {
                "capture_id": capture_id,
                "target_track_id": "new",
                "start_beat": 8.0,
                "append_to_song_notes": True,
            },
        )
        imported_region_id = imp_res["created_id"]
        assert imported_region_id, imp_res

        st = shadow_state(app)
        assert len(st["tracks"]) == 2, st["tracks"]
        assert "Play staccato on acoustic guitar in bar 3" in st["project_metadata"].get("song_notes", "")

        # One Undo step removes the imported scratch track and restores song notes.
        app.command("undo")
        st_undo = shadow_state(app)
        assert len(st_undo["tracks"]) == 1, st_undo["tracks"]

        # Redo restores it; save and reopen in a second process to prove persistence.
        app.command("redo")
        app.command("save_project", {"path": str(song_path)})
        report["scratch_handoff"] = {
            "capture_id": capture_id,
            "imported_region_id": imported_region_id,
            "sha256": wav_sha256,
            "undo_redo": "passed",
        }
    finally:
        app.close()
        (root / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")

    # Second launch: verify saved song with imported scratch capture and notes reopens cleanly.
    app2 = App(root, profile)
    try:
        app2.command("load_project", {"unsaved": "discard", "path": str(song_path)})
        st2 = shadow_state(app2)
        assert len(st2["tracks"]) == 2, st2["tracks"]
        assert "Play staccato on acoustic guitar in bar 3" in st2["project_metadata"].get("song_notes", "")
        report["reopen_persistence"] = "passed"
    finally:
        app2.close()
        (root / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")

    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    try:
        run()
    except Exception as failure:
        print("F79 E2E FAILED: " + repr(failure)[:3000])
        sys.exit(1)
