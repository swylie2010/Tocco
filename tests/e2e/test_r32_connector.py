"""R32 end-to-end: tocco-mcp.exe used exactly the way an AI app uses it.

WHY THIS EXISTS
  On 2026-11-03 a strict client could not connect at all, two sessions at once both timed
  out, and the old connector refused even the first "hello" while Tocco was closed. Sowily:
  "The MCP should be accessible and usable at the earliest moment." Unit tests check the
  window's replies; this checks the real connector program over real pipes:

    A. Tocco closed: initialize, notifications/initialized, ping and tools/list are all
       answered by the connector at once (strict JSON-RPC envelope, one line each).
    B. Tocco running: a read tool and a write tool go through the connector to Tocco and back.
    C. Two connectors at once against one Tocco: both answered, nothing crossed.
    D. (R33 #1, the 0.1.1 stress test) Tocco busy: its heartbeat a minute old, as when 30
       renders kept it busy. The connector must still reach it and must NOT start a second
       Tocco -- that copy took the AI's calls away on Sowily's second computer.

  So no window appears on the screen, Tocco runs headless with the file channel on and its
  own throwaway data folder (TOCCO_APP_DATA_ROOT). A headless Tocco writes no window
  heartbeat, so this script writes one for it -- the connector then treats it as open.

USAGE
  python -I tests/e2e/test_r32_connector.py [--build build/Release]
  Exit 0 = every check passed; 1 = a check failed (each printed); 2 = could not start.
"""
import argparse
import json
import os
import queue
import shutil
import subprocess
import sys
import tempfile
import threading
import time

ENVELOPE = {"jsonrpc", "id", "result", "error"}
failures = []


def check(ok, what):
    """Record one check; print it either way so the log shows what was proven."""
    print(("  PASS  " if ok else "  FAIL  ") + what)
    if not ok:
        failures.append(what)


class Connector:
    """One tocco-mcp.exe, spoken to over its stdin/stdout, replies matched by id."""

    def __init__(self, exe, ipc_dir, env=None, extra=()):
        self.proc = subprocess.Popen([exe, "--ipc-dir", ipc_dir, *extra], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.DEVNULL, text=True, encoding="utf-8", bufsize=1, env=env)
        self.lines = queue.Queue()
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        for line in self.proc.stdout:
            self.lines.put(line)

    def send(self, message, timeout=30.0):
        """Send one message. Output: (reply dict or None, seconds, raw line). None = no reply in 1 s for a notification."""
        started = time.perf_counter()
        self.proc.stdin.write(json.dumps(message) + "\n")
        self.proc.stdin.flush()
        wait = 1.0 if "id" not in message else timeout
        try:
            raw = self.lines.get(timeout=wait)
        except queue.Empty:
            return None, time.perf_counter() - started, ""
        return json.loads(raw), time.perf_counter() - started, raw

    def close(self):
        try:
            self.proc.stdin.close()
            self.proc.wait(timeout=10)
        except (OSError, subprocess.TimeoutExpired):
            self.proc.kill()


def strict(reply, raw, what):
    """The reply is one line with only the JSON-RPC envelope keys."""
    check(reply is not None and set(reply) <= ENVELOPE and ("result" in reply) != ("error" in reply),
          f"{what}: strict JSON-RPC envelope (keys {sorted(reply) if reply else None})")
    check(raw.count("\n") == 1, f"{what}: exactly one line on the wire")


def phase_smaller_set(exe, ipc_dir):
    """R36: the smaller list, reached the way an AI app reaches it, with Tocco closed."""
    print("A2. The smaller tool list is a choice, and nothing is locked away")
    c = Connector(exe, ipc_dir, extra=("--tools", "smaller"))
    try:
        init, _, _ = c.send({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18"}})
        check("find_tools" in init["result"]["instructions"], "the introduction says how to reach the rest")
        tools, _, raw = c.send({"jsonrpc": "2.0", "id": 2, "method": "tools/list", "params": {}})
        names = [t["name"] for t in tools["result"]["tools"]]
        tokens = len(raw) // 4
        check(len(names) == 51 and "find_tools" in names, f"{len(names)} tools listed, find_tools among them")
        check("set_sidechain_source" not in names, "a specialist tool is not listed")
        check(tokens < 10000, f"the list costs about {tokens} tokens")
        found, _, _ = c.send({"jsonrpc": "2.0", "id": 3, "method": "tools/call", "params": {"name": "find_tools", "arguments": {"query": "sidechain"}}})
        text = found["result"]["content"][0]["text"]
        check("set_sidechain_source" in text and "inputSchema" in text, "find_tools hands over an unlisted tool's full definition")
    finally:
        c.close()
    c = Connector(exe, ipc_dir, extra=("--tools", "smalle"))
    try:
        tools, _, _ = c.send({"jsonrpc": "2.0", "id": 1, "method": "tools/list", "params": {}})
        check(len(tools["result"]["tools"]) > 300, "a mistyped choice gives every tool, never fewer")
    finally:
        c.close()


def phase_closed(exe, ipc_dir):
    print("A. Tocco closed: the connector answers by itself")
    c = Connector(exe, ipc_dir)
    try:
        init, secs, raw = c.send({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {
            "protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "r32-e2e", "version": "1"}}})
        strict(init, raw, "initialize")
        result = (init or {}).get("result", {})
        check(secs < 2.0, f"initialize answered in {secs:.2f} s (under 2 s, no window needed)")
        check(result.get("protocolVersion") == "2025-06-18", "protocol version negotiated to the client's")
        check(result.get("serverInfo", {}).get("name") == "Tocco", "server calls itself Tocco")
        check("get_selected_musical_context" in result.get("instructions", ""), "instructions introduce Tocco")
        silent, _, _ = c.send({"jsonrpc": "2.0", "method": "notifications/initialized"})
        check(silent is None, "notifications/initialized gets no reply")
        ping, _, raw = c.send({"jsonrpc": "2.0", "id": 2, "method": "ping"})
        strict(ping, raw, "ping")
        tools, secs, raw = c.send({"jsonrpc": "2.0", "id": 3, "method": "tools/list", "params": {}})
        strict(tools, raw, "tools/list")
        count = len((tools or {}).get("result", {}).get("tools", []))
        check(count > 300 and secs < 2.0, f"tools/list: {count} tools in {secs:.2f} s from the saved list")
    finally:
        c.close()


def keep_heartbeat(ipc_dir, stop):
    """Write the window heartbeat a headless Tocco does not write, every half second."""
    while not stop.is_set():
        beat = {"pid": 0, "visible": True, "timestamp_unix": time.time()}
        tmp = os.path.join(ipc_dir, "gui_alive.json.tmp")
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(beat, f)
        try:
            os.replace(tmp, os.path.join(ipc_dir, "gui_alive.json"))
        except PermissionError:
            pass  # a reader has the file open this instant (Windows); the next beat replaces it
        stop.wait(0.5)


def start_tocco(tocco_exe, data_root):
    """Headless Tocco with the file channel on, using its own data folder. Waits for its token."""
    env = dict(os.environ, TOCCO_APP_DATA_ROOT=data_root)
    env.pop("TOCCO_DISABLE_FILE_IPC", None)
    proc = subprocess.Popen([tocco_exe, "--headless", "--enable-file-ipc"], stdin=subprocess.PIPE,
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env)
    token = os.path.join(data_root, "ipc", "token")
    deadline = time.time() + 120
    while time.time() < deadline and not os.path.exists(token):
        time.sleep(0.2)
    return proc, os.path.exists(token)


def call(c, rid, name, arguments):
    reply, secs, raw = c.send({"jsonrpc": "2.0", "id": rid, "method": "tools/call",
                               "params": {"name": name, "arguments": arguments}}, timeout=60)
    return reply, secs, raw


def phase_running(exe, ipc_dir):
    print("B. Tocco running: read and write through the connector")
    c = Connector(exe, ipc_dir)
    try:
        c.send({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18"}})
        read, secs, raw = call(c, 10, "get_engine_status", {})
        strict(read, raw, "read tool")
        check(read is not None and "result" in read, f"read tool answered by Tocco in {secs:.2f} s")
        write, secs, raw = call(c, 11, "dispatch_command", {"command_name": "add_track",
                                                            "arguments": {"type": "midi", "id": "trk_r32_e2e"}})
        strict(write, raw, "write tool")
        text = json.dumps(write)
        check(write is not None and "result" in write and "trk_r32_e2e" in text,
              f"write tool added a track through the connector ({secs:.2f} s)")
        state, _, _ = call(c, 12, "get_shadow_state", {})
        check("trk_r32_e2e" in json.dumps(state), "the new track is in Tocco's song state")
    finally:
        c.close()


def phase_failed_ai_call(exe, ipc_dir):
    """R36 N2 and the tool choice, through a real window."""
    print("B2. A failed AI call answers the AI; an unlisted tool still works")
    c = Connector(exe, ipc_dir, extra=("--tools", "smaller"))
    try:
        c.send({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18"}})
        for rid, tool, arguments in ((30, "critique_range", {"start_beat": 0, "end_beat": 4}),
                                     (31, "critique_range", {"start_beat": 0, "end_beat": 4, "service_id": "nosuch"}),
                                     (32, "suggest_part", {"track_id": "trk_r32_e2e", "start_beat": 0, "length_beats": 4})):
            reply, _, _ = call(c, rid, tool, arguments)
            text = json.dumps(reply)
            check(reply is not None and "Command execution returned false" not in text and "service" in text.lower(),
                  f"{tool} says why in a sentence: {text[:150]}")
        time.sleep(1.5)   # a pop-up, if one were coming, is raised a moment after the reply
        dialogs, _, _ = call(c, 33, "list_dialogs", {})
        check("SVS" not in json.dumps(dialogs) and "did not finish" not in json.dumps(dialogs).lower(),
              f"no pop-up stands in front of the musician: {json.dumps(dialogs)[:150]}")
        unlisted, _, _ = call(c, 34, "get_engine_status", {})
        check(unlisted is not None and "result" in unlisted, "a tool the smaller list does not show still works by name")
    finally:
        c.close()


def phase_two_at_once(exe, ipc_dir):
    print("C. Two AI connections at once")
    a, b = Connector(exe, ipc_dir), Connector(exe, ipc_dir)
    results = {}

    def run(name, conn, rid):
        conn.send({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {}})
        results[name] = call(conn, rid, "get_engine_status", {})

    try:
        threads = [threading.Thread(target=run, args=("a", a, "alpha")), threading.Thread(target=run, args=("b", b, "beta"))]
        for t in threads:
            t.start()
        for t in threads:
            t.join(timeout=90)
        for name, rid in (("a", "alpha"), ("b", "beta")):
            reply = results.get(name, (None,))[0]
            check(reply is not None and reply.get("id") == rid and "result" in reply,
                  f"connection {name} got its own answer (id {rid!r})")
        conn_root = os.path.join(ipc_dir, "conn")
        check(not os.path.exists(os.path.join(ipc_dir, "response.json")), "nothing was answered into the shared folder")
    finally:
        a.close()
        b.close()
    leftovers = os.listdir(conn_root) if os.path.isdir(conn_root) else []
    check(leftovers == [], f"each connector removed its own folder on exit (left: {leftovers})")


def tocco_pids():
    """Process ids of every Tocco.exe running now (tasklist, CSV form)."""
    out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq Tocco.exe", "/FO", "CSV", "/NH"],
                         capture_output=True, text=True, timeout=30).stdout
    return {int(line.split('","')[1]) for line in out.splitlines() if line.startswith('"Tocco.exe"')}


def phase_busy(exe, ipc_dir, data_root):
    print("D. Tocco busy (heartbeat a minute old): reached, and no second Tocco started")
    with open(os.path.join(ipc_dir, "gui_alive.json"), "w", encoding="utf-8") as f:
        json.dump({"pid": 0, "visible": True, "timestamp_unix": time.time() - 60}, f)
    before = tocco_pids()
    # Any Tocco this connector might wrongly start gets the throwaway data folder, never Sowily's.
    c = Connector(exe, ipc_dir, env=dict(os.environ, TOCCO_APP_DATA_ROOT=data_root))
    try:
        c.send({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {}})
        reply, secs, raw = call(c, 20, "get_engine_status", {})
        check(reply is not None and "result" in reply, f"a busy Tocco is still reached ({secs:.2f} s)")
        check(reply is not None and isinstance(reply.get("result", {}).get("content"), list),
              "the reply carries MCP content (R33 #4)")
    finally:
        c.close()
    time.sleep(2.0)
    started = tocco_pids() - before
    check(not started, f"no second Tocco was started (new Tocco.exe: {sorted(started)})")
    for pid in started:  # a failure must not leave a stray window behind
        subprocess.run(["taskkill", "/F", "/PID", str(pid)], capture_output=True, timeout=30)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", default=os.path.join("build", "Release"))
    args = parser.parse_args()
    connector = os.path.abspath(os.path.join(args.build, "tocco-mcp.exe"))
    tocco = os.path.abspath(os.path.join(args.build, "Tocco.exe"))
    if not (os.path.exists(connector) and os.path.exists(tocco)):
        print(f"could not start: build {connector} and {tocco} first")
        return 2
    root = tempfile.mkdtemp(prefix="tocco_r32_e2e_")
    ipc_dir = os.path.join(root, "ipc")
    os.makedirs(ipc_dir)
    stop = threading.Event()
    tocco_proc = None
    try:
        phase_closed(connector, ipc_dir)
        phase_smaller_set(connector, ipc_dir)
        tocco_proc, ready = start_tocco(tocco, root)
        if not ready:
            print("could not start: headless Tocco published no token within 120 s")
            return 2
        threading.Thread(target=keep_heartbeat, args=(ipc_dir, stop), daemon=True).start()
        time.sleep(1.0)
        phase_running(connector, ipc_dir)
        phase_failed_ai_call(connector, ipc_dir)
        phase_two_at_once(connector, ipc_dir)
        stop.set()
        time.sleep(1.0)
        phase_busy(connector, ipc_dir, root)
    finally:
        stop.set()
        if tocco_proc:
            tocco_proc.kill()
            tocco_proc.wait(timeout=30)
        shutil.rmtree(root, ignore_errors=True)
    print(f"{'ALL PASSED' if not failures else str(len(failures)) + ' FAILED'}")
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
