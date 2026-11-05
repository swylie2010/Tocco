"""F56: two separate native clients, real preview/export audio, no model or hardware.
Runs under run.ps1; subprocess streams use the established draining harness.
Artifacts are deliberately retained under tests/temp/f56-* for inspection.
"""
import hashlib
import json
import os
import shutil
from pathlib import Path
import subprocess
import uuid
import time
import wave

from harness import StreamQueue, send_json_rpc, terminate_and_wait, parse_or_fail


class Client:
    def __init__(self, root):
        exe = Path(os.environ.get("TOCCO_TEST_EXE", "build/Release/Tocco_testing.exe")).resolve()
        environment = dict(os.environ, TOCCO_APP_DATA_ROOT=str(Path(root) / "app-data"))
        self.process = subprocess.Popen([str(exe), "--headless", "--project-root", str(root)],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, encoding="utf-8", env=environment)
        self.process.stdout_queue = StreamQueue(self.process.stdout)
        self.process.stderr_queue = StreamQueue(self.process.stderr)
        self.count = 0
        self.calls = []
        send_json_rpc(self.process, {"jsonrpc": "2.0", "id": 0, "method": "initialize", "params": {}})

    def raw(self, name, args):
        self.count += 1
        started = time.monotonic()
        reply = send_json_rpc(self.process, {"jsonrpc": "2.0", "id": self.count, "method": "tools/call",
            "params": {"name": name, "arguments": args}})
        self.calls.append({"tool": name, "request_bytes": len(json.dumps(args, separators=(",", ":")).encode()),
            "response_bytes": len(json.dumps(reply, separators=(",", ":")).encode()), "elapsed_s": time.monotonic() - started})
        return reply

    def call(self, name, args=None):
        reply = self.raw(name, args or {})
        assert "error" not in reply, reply
        return reply["result"]

    def command(self, name, args=None):
        result = self.call("dispatch_command", {"command_name": name, "arguments": args or {}})
        assert result["success"], result
        return result

    def state(self):
        return parse_or_fail(self.call("get_shadow_state")["content"][0]["text"], "F56 shadow state")

    def job(self, job_id):
        deadline = time.monotonic() + 45
        while time.monotonic() < deadline:
            job = parse_or_fail(self.call("get_job", {"job_id": job_id})["content"][0]["text"], "F56 job " + job_id)
            if job["status"].lower() not in ("queued", "running"):
                assert job["status"].lower() == "done", job
                return parse_or_fail(job["result_ref"], "F56 job result " + job_id) if job.get("result_ref", "").startswith("{") else job
            time.sleep(0.05)
        raise AssertionError("F56 job deadline exceeded")

    def keep(self, proposal_id):
        deadline = time.monotonic() + 45
        while time.monotonic() < deadline:
            result = self.call("accept_musical_proposal", {"proposal_id": proposal_id, "approved_by_user": True})
            if result["status"] == "accepted":
                return result
            time.sleep(0.05)
        raise AssertionError("F56 Keep deadline exceeded")

    def close(self):
        terminate_and_wait(self.process, name="F56 isolated client")


def midi(state, track):
    return next(t["regions"][0]["midi_notes"] for t in state["tracks"] if t["id"] == track)


def pcm(path):
    with wave.open(str(path), "rb") as source:
        shape = (source.getnchannels(), source.getframerate(), source.getsampwidth(), source.getnframes())
        return shape, source.readframes(source.getnframes())


def run():
    Path("tests/temp").mkdir(exist_ok=True)
    root = Path("tests/temp").resolve() / ("f56-" + uuid.uuid4().hex)
    root.mkdir()
    first_path, second_path = root / "first/song.tocco", root / "first/reopened/song.tocco"
    concern = "This chorus is too busy; preserve the melody and make room for the vocal."
    pack_path = Path("tests/fixtures/f56-independent-pack").resolve()
    pack_id = "codex.sparse-offbeat-support"
    client = Client(root)
    started = time.monotonic()
    report = {"model": "none", "human_verdict": "pending", "root": str(root)}
    try:
        client.call("install_style_pack", {"path": str(pack_path)})
        client.command("new_project", {"unsaved": "discard"})
        for track in ("f56_keys", "f56_melody"):
            client.command("add_track", {"id": track, "name": track, "type": "midi"})
            client.command("create_midi_region", {"track_id": track, "region_id": track + "_region", "start_beat": 0, "length_beats": 32})
            client.command("set_volume", {"track_id": track, "volume_db": -24})
        for bar in range(8):
            start = bar * 4
            pitches = [48, 55, 60, 64] if bar % 2 == 0 else [41, 48, 53, 57]
            for pitch in pitches:
                client.command("add_midi_note", {"region_id": "f56_keys_region", "pitch": pitch,
                    "start_beat": start, "length_beats": 4, "velocity": 0.7})
        for bar in range(8):
            start, pitch = bar * 4, 76 if bar % 2 == 0 else 77
            client.command("add_midi_note", {"region_id": "f56_melody_region", "pitch": pitch,
                "start_beat": start, "length_beats": 4, "velocity": 0.8})
        client.command("set_selection", {"track_ids": ["f56_keys", "f56_melody"],
            "region_ids": ["f56_keys_region", "f56_melody_region"]})
        client.command("save_project", {"path": str(first_path)})
        context = client.call("get_selected_musical_context")
        identity = {"project_id": context["project_id"], "source_revision": context["source_revision"]}
        remembered = client.call("write_musical_intention", dict(identity, action="create", wording=concern,
            author="scripted F56 acceptance fixture", start_beat=0, end_beat=32, protected_ids=["f56_melody_region"]))
        forged = client.raw("write_musical_intention", dict(identity, action="record", id="forged", status="accepted"))
        assert "candidate decisions require" in forged["error"]["message"], forged
        before = client.state()
        option_started = time.monotonic()
        options = client.call("request_musical_options", {"operation": "apply_style_pack",
            "source_revision": context["source_revision"], "selection_revision": context["selection_revision"],
            "intention": concern, "track_roles": {"f56_keys": "harmony", "f56_melody": "melody"},
            "hard_constraints": {"pack_id": pack_id}, "seed": 11})
        assert len(options["candidates"]) == 2, options
        proposals, previews = [], []
        for choice in ("A", "B"):
            proposed = client.call("submit_musical_option", {"result_id": options["result_id"], "candidate_id": choice,
                "author": "scripted F56 acceptance fixture"})
            proposals.append(proposed["proposal_id"])
            if choice == "A":
                manual = {key: proposed[key] for key in ("author", "concern", "explanation", "expected_effect",
                    "source_revision", "selection_revision", "range_start_beat", "range_end_beat", "operations") if key in proposed}
                report["matched_manual_proposal_bytes"] = len(json.dumps(manual, separators=(",", ":")).encode())
            queued = client.call("render_musical_proposal", {"proposal_id": proposals[-1]})
            previews.append(client.job(queued["preview_job_id"]))
            shutil.copy2(previews[-1]["candidate_preview_ref"], root / ("option-" + choice.lower() + ".wav"))
            if choice == "A":
                shutil.copy2(previews[-1]["original_preview_ref"], root / "original.wav")
                report["time_to_first_audible_option_s"] = time.monotonic() - option_started
        report["time_to_first_options_rendered_s"] = time.monotonic() - started
        client.call("reject_musical_proposal", {"proposal_id": proposals[0], "reason": "Fixture choice: retain the second alternative."})
        kept = client.keep(proposals[1])
        approved = client.state()
        assert midi(approved, "f56_melody") == midi(before, "f56_melody"), "Protected melody changed"
        client.command("undo")
        assert midi(client.state(), "f56_keys") == midi(before, "f56_keys")
        history = client.call("read_musical_history", {"project_id": identity["project_id"]})
        assert any(r["id"] == proposals[1] and r["status"] == "undone" for r in history["records"]), history
        client.command("redo")
        assert midi(client.state(), "f56_keys") == midi(approved, "f56_keys")
        client.command("save_project", {"path": str(second_path)})
        report["first_client_calls"] = client.count
        report["first_client_trace"] = client.calls
        report["preview"] = previews[1]
        candidate_pcm = pcm(previews[1]["candidate_preview_ref"])
        assert previews[1]["common_audition_gain"] == 1, previews[1]
    finally:
        client.close()

    # This client receives only a file path, not earlier messages or objects.
    client = Client(second_path.parent)
    try:
        client.call("install_style_pack", {"path": str(pack_path)})
        client.command("load_project", {"unsaved": "discard", "path": str(second_path)})
        focused = client.call("get_selected_musical_context")
        assert focused["conversation"]["intention"]["wording"] == concern, focused
        assert len(json.dumps(focused, separators=(",", ":")).encode()) <= 8192
        history = client.call("read_musical_history", {"project_id": focused["project_id"]})
        assert {r["status"] for r in history["records"]} >= {"accepted", "rejected"}, history
        assert midi(client.state(), "f56_melody") == midi(before, "f56_melody")
        # The intentionally wrong-scope revision is refused before preview or commit.
        note = midi(client.state(), "f56_melody")[0]
        bad = client.raw("submit_musical_proposal", {"author": "fresh fixture client", "source_revision": focused["source_revision"],
            "selection_revision": focused["selection_revision"], "concern": concern, "explanation": "Deliberate protected-note violation",
            "range_start_beat": 0, "range_end_beat": 32, "operations": [{"command_name": "update_midi_note", "arguments": {
                "note_id": note["id"], "pitch": 60, "start_beat": note["start_beat"], "length_beats": note["length_beats"], "velocity": note["velocity"]}}]})
        assert "protected object" in bad["error"]["message"], bad
        output = second_path.parent / "approved.wav"
        job = client.command("render_to_file", {"file_path": str(output), "start_beat": 0, "end_beat": 32,
            "sample_rate": 44100, "bit_depth": 16})
        client.job(job["created_id"])
        final_pcm = pcm(output)
        assert final_pcm == candidate_pcm, "Decoded final export differs from the approved candidate"
        # A fresh, valid revision uses the recovered concern and leaves protected MIDI alone.
        protected_notes = [note["id"] for note in midi(client.state(), "f56_melody")]
        followup = client.call("request_musical_options", {"operation": "propose_rhythm_variants",
            "source_revision": focused["source_revision"], "selection_revision": focused["selection_revision"],
            "intention": focused["conversation"]["intention"]["wording"],
            "track_roles": {"f56_keys": "harmony", "f56_melody": "melody"},
            "hard_constraints": {"pulse_grid": 0.5, "density": 1.0, "swing": 0.25,
                "protected_note_ids": protected_notes}, "seed": 12})
        revised = client.call("submit_musical_option", {"result_id": followup["result_id"],
            "candidate_id": "A", "author": "fresh fixture client"})
        queued = client.call("render_musical_proposal", {"proposal_id": revised["proposal_id"]})
        damaged = client.job(queued["preview_job_id"])
        Path(damaged["candidate_preview_ref"]).write_bytes(b"deliberately corrupt fixture preview")
        deadline = time.monotonic() + 45
        while time.monotonic() < deadline:
            refused = client.raw("accept_musical_proposal", {"proposal_id": revised["proposal_id"], "approved_by_user": True})
            if "error" in refused:
                assert "missing or corrupt" in refused["error"]["message"], refused
                break
            assert refused["result"]["status"] != "accepted", refused
            time.sleep(0.05)
        else:
            raise AssertionError("Corrupt preview verification did not finish")
        client.call("defer_musical_proposal", {"proposal_id": revised["proposal_id"],
            "project_id": focused["project_id"], "source_revision": focused["source_revision"],
            "reason": "Fresh revision awaits a new listening decision."})
        assert midi(client.state(), "f56_melody") == midi(before, "f56_melody")
        report.update({"fresh_client_calls": client.count, "focused_context_bytes": len(json.dumps(focused).encode()),
            "manual_full_state_bytes": len(json.dumps(client.state()).encode()), "export_shape": final_pcm[0],
            "decoded_export_sha256": hashlib.sha256(final_pcm[1]).hexdigest(), "tail_policy": "none",
            "format": "stereo 44100 Hz 16-bit PCM", "elapsed_s": time.monotonic() - started})
        report["fresh_client_trace"] = client.calls
        report["comparison_limit"] = "Manual proposal bytes are the equivalent pinned edit payload, not a model run. Tokens and manual authoring time are unmeasured."
        (root / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
        print(json.dumps(report, indent=2))
    finally:
        client.close()


if __name__ == "__main__":
    run()
