#!/usr/bin/env python3
"""Tocco GUI bridge: connects Claude Desktop (stdio MCP) to a RUNNING Tocco window.

WHY THIS EXISTS
  Claude Desktop can only talk to a local MCP server by launching a program and
  speaking JSON-RPC over stdin/stdout. Tocco's *running GUI* instead listens on a
  file-based IPC channel: it polls the user's Tocco app-data ipc/request.json and
  answers in response.json (McpServer::run, enabled by default; token in ipc/token).
  This script is the adapter: Claude Desktop launches IT over stdio, and it
  relays each message into the live Tocco window's IPC folder. Result: the
  AI drives the same window, same project, same undo stack the human is using —
  no second headless instance.

USAGE (claude_desktop_config.json):
  {
    "mcpServers": {
      "tocco": {
        "command": "python",
        "args": ["C:\\path\\to\\Tocco\\mcp_gui_bridge.py"]
      }
    }
  }
"""

import json
import os
import sys
import time

POLL_S = 0.01      # matches the app's own 10 ms IPC poll
TIMEOUT_S = 120.0  # generous: offline bounce / plugin scans can be slow


def ipc_dir() -> str:
    for i, arg in enumerate(sys.argv):
        if arg == "--ipc-dir" and i + 1 < len(sys.argv):
            return sys.argv[i + 1]
        elif arg.startswith("--ipc-dir="):
            return arg.split("=", 1)[1]
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        return sys.argv[1]
    profile = os.environ.get("TOCCO_APP_DATA_ROOT")
    if profile:
        return os.path.join(profile, "ipc")
    return os.path.join(os.environ.get("APPDATA", os.path.expanduser("~")), "Tocco", "ipc")


def read_token(d: str) -> str:
    try:
        with open(os.path.join(d, "token"), "r", encoding="utf-8") as f:
            return f.read().strip()
    except OSError:
        return ""


def error_line(req_id, message: str) -> str:
    return json.dumps({
        "jsonrpc": "2.0",
        "id": req_id,
        "error": {"code": -32001, "message": message},
    })


def emit(line: str) -> None:
    sys.stdout.write(line + "\n")
    sys.stdout.flush()


def check_sentinel(d: str) -> str:
    sentinel_path = os.path.join(d, "gui_alive.json")
    if not os.path.exists(sentinel_path):
        return f"Tocco GUI heartbeat file missing ({sentinel_path}). Is the Tocco GUI running?"
    try:
        with open(sentinel_path, "r", encoding="utf-8") as f:
            data = json.load(f)
    except Exception as e:
        return f"Failed to parse Tocco GUI heartbeat ({sentinel_path}): {e}"

    ts_unix = data.get("timestamp_unix", 0.0)
    now = time.time()
    if ts_unix > 0 and (now - ts_unix) > 5.0:
        age = now - ts_unix
        return f"Tocco GUI heartbeat is {age:.1f} s stale. Is Tocco hanging or closed?"

    hwnd = str(data.get("hwnd", "0x0"))
    visible = data.get("visible", False)
    if not visible and (hwnd == "0x0" or hwnd == "0x0000000000000000"):
        minimized = data.get("minimized", False)
        return f"Tocco GUI reports window not visible (minimized={minimized}, hwnd={hwnd})."

    return ""


def main() -> None:
    # JSON-RPC speaks UTF-8. On Windows a piped stdout defaults to the console code page (cp1252), which
    # turned a reply's em dash into byte 0x97 and broke the reader on the other end (H5b e2e, 2026-11-08).
    sys.stdin.reconfigure(encoding="utf-8")
    sys.stdout.reconfigure(encoding="utf-8")
    d = ipc_dir()
    req_path = os.path.join(d, "request.json")
    tmp_path = os.path.join(d, "request.json.tmp")
    resp_path = os.path.join(d, "response.json")

    for raw in sys.stdin:
        raw = raw.strip()
        if not raw:
            continue
        try:
            msg = json.loads(raw)
        except json.JSONDecodeError:
            continue  # not a JSON-RPC line; nothing sane to relay

        req_id = msg.get("id")

        if not os.path.isdir(d):
            if req_id is not None:
                emit(error_line(req_id, f"Tocco IPC folder not found: {d}. Is the Tocco window open?"))
            continue

        sentinel_err = check_sentinel(d)
        if sentinel_err:
            if req_id is not None:
                emit(error_line(req_id, sentinel_err))
            continue

        msg["token"] = read_token(d)

        # Clear any stale response from a previous, abandoned exchange.
        try:
            if os.path.exists(resp_path):
                os.remove(resp_path)
        except OSError:
            pass

        with open(tmp_path, "w", encoding="utf-8") as f:
            f.write(json.dumps(msg))
        os.replace(tmp_path, req_path)

        if req_id is None:
            continue  # notification: the app sends no response; don't wait

        deadline = time.monotonic() + TIMEOUT_S
        answered = False
        while time.monotonic() < deadline:
            if os.path.exists(resp_path):
                time.sleep(POLL_S)
                try:
                    with open(resp_path, "r", encoding="utf-8") as f:
                        body = f.read()
                    os.remove(resp_path)
                except OSError:
                    continue
                if body.strip():
                    emit(body.strip())
                    answered = True
                    break
            time.sleep(POLL_S)

        if not answered:
            try:
                if os.path.exists(req_path):
                    os.remove(req_path)
            except OSError:
                pass
            emit(error_line(req_id, "Timed out waiting for Tocco GUI response."))


if __name__ == "__main__":
    main()
