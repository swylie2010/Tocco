#!/usr/bin/env python3
"""R28 lifecycle fixture: crash while a descendant ignores normal shutdown."""
import json
import os
from pathlib import Path
import subprocess
import sys
import time


def send(value):
    sys.stdout.write(json.dumps(value, separators=(",", ":")) + "\n")
    sys.stdout.flush()


if len(sys.argv) == 3 and sys.argv[1] == "--child":
    target = Path(sys.argv[2])
    deadline = time.monotonic() + 30.0
    with target.open("ab", buffering=0) as output:
        while time.monotonic() < deadline:
            output.write(b"x")
            time.sleep(0.02)
    raise SystemExit(0)


for line in sys.stdin:
    try:
        request = json.loads(line)
    except Exception as exc:
        send({"jsonrpc": "2.0", "id": None, "error": {
            "code": -32700, "message": f"invalid fixture request near {line[:160]!r}: {exc}"}})
        continue
    method = request.get("method")
    if method == "hello":
        send({"jsonrpc": "2.0", "id": request.get("id"), "result": {
            "protocol_version": "1.0", "capabilities": ["spawn_stubborn_child"]}})
    elif method == "submit_job":
        params = request.get("params") or {}
        inner = params.get("params") or {}
        target = str(inner.get("sentinel", ""))
        subprocess.Popen([sys.executable, __file__, "--child", target],
                         stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                         stderr=subprocess.DEVNULL, close_fds=True,
                         creationflags=(subprocess.CREATE_NEW_PROCESS_GROUP if os.name == "nt" else 0),
                         start_new_session=(os.name != "nt"))
        send({"jsonrpc": "2.0", "id": request.get("id"), "result": {
            "status": "queued", "job_id": params.get("job_id")}})
        time.sleep(0.25)
        os._exit(17)
