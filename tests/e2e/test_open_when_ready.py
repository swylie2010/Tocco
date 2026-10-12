"""F53 Q11: the control channel opens only once the window is ready to answer.

Run 25 (2026-10-02) stopped at startup: the first command timed out after the
message thread's 10 s limit. The server thread published its token and started
taking requests BEFORE the window, audio device and session restore were built,
all on the message thread -- so a request sent the moment the channel looked open
waited behind the whole startup (2.4-4.7 s warm, measured; longer cold) with the
10 s clock already running.

The rule tested: once the token is published, Tocco answers promptly. It tests
the shipping Release Tocco.exe (TOCCO_EXE to override), the way tools launch it.

Run: python -m pytest tests/e2e/test_open_when_ready.py
"""
import json
import os
import shutil
import subprocess
import tempfile
import time

REPO = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
EXE = os.environ.get("TOCCO_EXE", os.path.join(REPO, "build", "Release", "Tocco.exe"))
PROMPT_S = 1.5         # channel polls every 100 ms; measured 2.4-4.7 s before the fix
STARTUP_LIMIT_S = 60.0


def _wait_for(path, proc, limit):
    deadline = time.monotonic() + limit
    while time.monotonic() < deadline:
        if os.path.exists(path):
            return
        assert proc.poll() is None, f"Tocco exited during startup (code {proc.returncode})"
        time.sleep(0.02)
    raise AssertionError(f"{path} did not appear within {limit:.0f} s")


def _first_reply(ipc):
    """Send one command the moment the token exists; return (seconds, reply)."""
    token = open(os.path.join(ipc, "token"), encoding="utf-8").read().strip()
    msg = {"jsonrpc": "2.0", "id": 1, "method": "tools/call", "token": token,
           "params": {"name": "set_master_mute", "arguments": {"muted": True}}}
    tmp = os.path.join(ipc, "request.json.tmp")
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(msg, f)
    sent = time.monotonic()
    os.replace(tmp, os.path.join(ipc, "request.json"))
    resp = os.path.join(ipc, "response.json")
    while not os.path.exists(resp) and time.monotonic() - sent < 30:
        time.sleep(0.01)
    took = time.monotonic() - sent
    assert os.path.exists(resp), f"no reply within 30 s of sending the first command"
    time.sleep(0.05)  # let the writer finish the file
    text = open(resp, encoding="utf-8").read()
    try:
        return took, json.loads(text)
    except ValueError as e:
        raise AssertionError(f"reply was not JSON ({e}): {text[:300]!r}")


def test_first_command_after_the_token_is_answered_promptly():
    root = tempfile.mkdtemp(prefix="tocco_open_when_ready_")
    env = dict(os.environ, TOCCO_APP_DATA_ROOT=os.path.join(root, "appdata"), TOCCO_IPC_IN_PROJECT="1")
    env.pop("TOCCO_DISABLE_FILE_IPC", None)
    os.makedirs(env["TOCCO_APP_DATA_ROOT"])
    proc = subprocess.Popen([EXE, "--project-root", root, "--enable-file-ipc"], cwd=root, env=env,
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        ipc = os.path.join(root, "mcp_ipc")
        _wait_for(os.path.join(ipc, "token"), proc, STARTUP_LIMIT_S)
        took, reply = _first_reply(ipc)
        assert "error" not in reply, f"first command failed: {reply.get('error')}"
        assert took < PROMPT_S, f"first command took {took:.2f} s after the token appeared (limit {PROMPT_S})"
    finally:
        proc.kill()
        proc.wait(timeout=15)
        shutil.rmtree(root, ignore_errors=True)
