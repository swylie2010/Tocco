#!/usr/bin/env python3
"""Tocco's offline stem-separation guest (JSON-RPC 2.0, one object per line).

The guest deliberately does not download a model.  A locally installed Demucs
runtime and an explicitly configured, checksum-verified htdemucs weight file
are required.  This keeps the DAW offline and prevents unlicensed or silently
changed weights from becoming part of a project.
"""

from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import threading
import time
from typing import Any

PROTOCOL_VERSION = "1.0"
MODEL_NAME = "htdemucs"
MODEL_VERSION = "Demucs 4 / htdemucs"
MODEL_LICENSE = "Demucs code: MIT; model weights: not bundled, user must verify rights"

_write_lock = threading.Lock()
_jobs_lock = threading.Lock()
_cancel_events: dict[str, threading.Event] = {}
_processes: dict[str, subprocess.Popen[str]] = {}
_stopping = threading.Event()
MAX_DIAGNOSTIC_BYTES = 8 * 1024 * 1024
MAX_DIAGNOSTIC_TAIL_BYTES = 64 * 1024
DEFAULT_DEADLINE_SECONDS = 15 * 60


def emit(message: dict[str, Any]) -> None:
    with _write_lock:
        sys.stdout.write(json.dumps(message, separators=(",", ":")) + "\n")
        sys.stdout.flush()


def notify(method: str, params: dict[str, Any]) -> None:
    emit({"jsonrpc": "2.0", "method": method, "params": params})


def heartbeat() -> None:
    while not _stopping.wait(2.0):
        notify("alive", {"service": "stem_separator"})


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def configured_model() -> tuple[Path | None, str | None]:
    configured = os.environ.get("TOCCO_DEMUCS_MODEL", "").strip()
    expected = os.environ.get("TOCCO_DEMUCS_MODEL_SHA256", "").strip().lower()
    if not configured:
        return None, "MODEL_UNAVAILABLE: TOCCO_DEMUCS_MODEL is not set; no model weights are bundled"
    model = Path(configured).resolve()
    if not model.is_file():
        return None, f"MODEL_UNAVAILABLE: configured htdemucs weight file does not exist: {model}"
    if len(expected) != 64:
        return None, "MODEL_UNAVAILABLE: TOCCO_DEMUCS_MODEL_SHA256 must name the expected SHA-256"
    actual = sha256(model)
    if actual != expected:
        return None, f"MODEL_UNAVAILABLE: htdemucs weight checksum mismatch (expected {expected}, got {actual})"
    try:
        __import__("demucs")
        __import__("torch")
    except Exception as exc:
        return None, f"RUNTIME_UNAVAILABLE: Demucs 4 and PyTorch are required in the Tocco Python environment ({exc})"
    return model, None


def terminal(job_id: str, status: str, *, audio_file: str = "", reason: str = "", started: float) -> None:
    notify("job_result", {
        "job_id": job_id,
        "status": status,
        "audio_file": audio_file,
        "reason": reason,
        "latency_seconds": time.monotonic() - started,
    })


def drain_diagnostics(stream: Any, path: Path) -> None:
    """Drain child output without allowing diagnostics to grow without bound."""
    segment_limit = MAX_DIAGNOSTIC_BYTES // 2
    written = 0
    output = path.open("wb")
    try:
        while True:
            chunk = stream.read(64 * 1024)
            if not chunk:
                break
            if written + len(chunk) > segment_limit:
                output.close()
                rotated = path.with_suffix(path.suffix + ".1")
                rotated.unlink(missing_ok=True)
                if path.exists():
                    os.replace(path, rotated)
                output = path.open("wb")
                written = 0
            output.write(chunk)
            output.flush()
            written += len(chunk)
    finally:
        output.close()


def diagnostic_tail(path: Path) -> str:
    remaining = MAX_DIAGNOSTIC_TAIL_BYTES
    chunks: list[bytes] = []
    for candidate in (path, path.with_suffix(path.suffix + ".1")):
        if remaining <= 0 or not candidate.is_file():
            continue
        with candidate.open("rb") as handle:
            size = candidate.stat().st_size
            take = min(size, remaining)
            handle.seek(size - take)
            chunks.append(handle.read(take))
            remaining -= take
    return b"\n".join(chunks).decode("utf-8", errors="replace").strip()


def run_separation(job_id: str, params: dict[str, Any]) -> None:
    started = time.monotonic()
    inner = params.get("params") or {}
    requested_deadline = float(inner.get("deadline_seconds", DEFAULT_DEADLINE_SECONDS))
    deadline = started + max(1.0, min(requested_deadline, DEFAULT_DEADLINE_SECONDS))
    cancel = _cancel_events[job_id]
    try:
        notify("job_progress", {"job_id": job_id, "fraction": -1.0, "stage": "validating local model (progress indeterminate)"})
        model, refusal = configured_model()
        if refusal:
            terminal(job_id, "error", reason=refusal, started=started)
            return
        if cancel.is_set():
            terminal(job_id, "cancelled", reason="Separation cancelled", started=started)
            return

        input_path = Path(str(inner.get("input_path", ""))).resolve()
        output_dir = Path(str(inner.get("output_dir", ""))).resolve()
        manifest_path = Path(str(inner.get("manifest_path", ""))).resolve()
        if not input_path.is_file():
            terminal(job_id, "error", reason=f"Input audio file does not exist: {input_path}", started=started)
            return
        output_dir.mkdir(parents=True, exist_ok=True)
        manifest_path.parent.mkdir(parents=True, exist_ok=True)

        notify("job_progress", {"job_id": job_id, "fraction": -1.0, "stage": "loading htdemucs (progress indeterminate)"})
        command = [
            sys.executable, "-m", "demucs.separate", "--repo", str(model.parent),
            "-n", model.stem, "-o", str(output_dir), str(input_path),
        ]
        process_log_path = output_dir / f"{job_id}-demucs.log"
        popen_options: dict[str, Any] = {"stdout": subprocess.PIPE, "stderr": subprocess.STDOUT}
        if os.name != "nt":
            popen_options["start_new_session"] = True
        process = subprocess.Popen(command, **popen_options)
        assert process.stdout is not None
        drain_thread = threading.Thread(target=drain_diagnostics,
                                        args=(process.stdout, process_log_path), daemon=True)
        drain_thread.start()
        with _jobs_lock:
            _processes[job_id] = process
        notify("job_progress", {"job_id": job_id, "fraction": -1.0, "stage": "separating sources (progress indeterminate)"})
        while process.poll() is None:
            if cancel.wait(0.25):
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=5)
                drain_thread.join(timeout=2)
                terminal(job_id, "cancelled", reason="Separation cancelled", started=started)
                return
            if time.monotonic() >= deadline:
                process.kill()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    pass
                drain_thread.join(timeout=2)
                terminal(job_id, "error", reason="SEPARATOR_TIMEOUT: immutable elapsed deadline expired", started=started)
                # Exiting the guest makes the host close its kill-on-close Job
                # Object, which tears down any stubborn Demucs descendants.
                os._exit(124)
        drain_thread.join(timeout=2)
        if process.returncode != 0:
            detail = diagnostic_tail(process_log_path)[-1000:]
            terminal(job_id, "error", reason=f"MODEL_FAILED: htdemucs exited {process.returncode}: {detail}", started=started)
            return

        result_dir = output_dir / model.stem / input_path.stem
        stems = {name: str((result_dir / f"{name}.wav").resolve()) for name in ("vocals", "drums", "bass", "other")}
        missing = [name for name, path in stems.items() if not Path(path).is_file()]
        if missing:
            terminal(job_id, "error", reason="MODEL_FAILED: missing output stems: " + ", ".join(missing), started=started)
            return

        result = {
            "schema_version": 1,
            "algorithm": "source_separation_model",
            "label": "Source separation — htdemucs",
            "model": MODEL_NAME,
            "model_version": MODEL_VERSION,
            "license": MODEL_LICENSE,
            "weights_sha256": sha256(model),
            "stems": stems,
            "quality": {"available": False, "basis": "No fixture calibration installed"},
        }
        temporary = manifest_path.with_suffix(manifest_path.suffix + ".tmp")
        temporary.write_text(json.dumps(result, indent=2), encoding="utf-8")
        os.replace(temporary, manifest_path)
        notify("job_progress", {"job_id": job_id, "fraction": 1.0, "stage": "writing result"})
        terminal(job_id, "ok", audio_file=str(manifest_path), started=started)
    except Exception as exc:
        terminal(job_id, "error", reason=f"SEPARATOR_GUEST_ERROR: {type(exc).__name__}: {exc}", started=started)
    finally:
        with _jobs_lock:
            _processes.pop(job_id, None)
            _cancel_events.pop(job_id, None)


def handle(request: dict[str, Any]) -> None:
    rpc_id = request.get("id")
    method = request.get("method")
    params = request.get("params") or {}
    if method == "hello":
        emit({"jsonrpc": "2.0", "id": rpc_id, "result": {
            "protocol_version": PROTOCOL_VERSION,
            "capabilities": ["separate_stems"],
            "model_name": MODEL_VERSION,
            "license": MODEL_LICENSE,
        }})
    elif method == "submit_job":
        job_id = str(params.get("job_id", ""))
        if params.get("capability") != "separate_stems" or not job_id:
            emit({"jsonrpc": "2.0", "id": rpc_id, "error": {"code": -32602, "message": "Expected separate_stems capability and job_id"}})
            return
        with _jobs_lock:
            if job_id in _cancel_events:
                emit({"jsonrpc": "2.0", "id": rpc_id, "error": {"code": -32000, "message": "Job already exists"}})
                return
            _cancel_events[job_id] = threading.Event()
        emit({"jsonrpc": "2.0", "id": rpc_id, "result": {"status": "queued", "job_id": job_id}})
        threading.Thread(target=run_separation, args=(job_id, params), daemon=True).start()
    elif method == "cancel_job":
        job_id = str(params.get("job_id", ""))
        with _jobs_lock:
            event = _cancel_events.get(job_id)
            process = _processes.get(job_id)
        if event:
            event.set()
        if process and process.poll() is None:
            process.terminate()
        emit({"jsonrpc": "2.0", "id": rpc_id, "result": {"status": "cancelling" if event else "not_found", "job_id": job_id}})
    else:
        emit({"jsonrpc": "2.0", "id": rpc_id, "error": {"code": -32601, "message": f"Unknown method: {method}"}})


def main() -> int:
    threading.Thread(target=heartbeat, daemon=True).start()
    try:
        for line in sys.stdin:
            try:
                request = json.loads(line)
            except Exception as exc:
                offending = line[:160].replace("\r", "\\r").replace("\n", "\\n")
                emit({"jsonrpc": "2.0", "id": None, "error": {"code": -32700, "message": f"Invalid request near {offending!r}: {exc}"}})
                continue
            try:
                handle(request)
            except Exception as exc:
                emit({"jsonrpc": "2.0", "id": request.get("id"), "error": {"code": -32603, "message": f"Request failed: {exc}"}})
    finally:
        _stopping.set()
        with _jobs_lock:
            for event in _cancel_events.values():
                event.set()
            for process in _processes.values():
                if process.poll() is None:
                    process.terminate()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
