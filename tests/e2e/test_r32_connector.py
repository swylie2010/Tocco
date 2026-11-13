"""R32 end-to-end: tocco-mcp.exe used exactly the way an AI app uses it.

WHY THIS EXISTS
  On 2026-11-03 a strict client could not connect at all, two sessions at once both timed
  out, and the old connector refused even the first "hello" while Tocco was closed. Sowily:
  "The MCP should be accessible and usable at the earliest moment." Unit tests check the
  window's replies; this checks the real connector program over real pipes:

    A0. (R39 / N56) An AI app starting up sends lists and probes on its own; the connector
       answers each at once and Tocco is still closed 30 s later.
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

from harness import parse_or_fail   # H2: Tocco's replies are another program's output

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
        # 52 since Hearing H1 added what_can_you_hear to the smaller list; 55 since R38 added
        # what_can_you_play, read_song_card and check_part_fit (the introduction names them).
        # 57 since R39 added read_song_feel and set_song_feel (what_can_you_play names them).
        check(len(names) == 57 and "find_tools" in names, f"{len(names)} tools listed, find_tools among them")
        check("what_can_you_hear" in names, "the sound check is on the smaller list")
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


def phase_third_retest(exe, ipc_dir):
    """R37: the 0.1.4 retest's findings, seen the way an AI client sees them."""
    print("B3. R37: replies stay parseable, extras are named, delivered reports are not errors")
    c = Connector(exe, ipc_dir)
    try:
        c.send({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18"}})
        reply, _, raw = call(c, 40, "dispatch_command", {"command_name": "list_tracks", "arguments": {}})
        blocks = reply["result"]["content"]
        print("  raw block starts:", [b["text"][:40] for b in blocks], "| joined tail:", "".join(b["text"] for b in blocks)[-60:])
        json.loads(blocks[0]["text"])
        check(True, "N21: the first block of list_tracks is JSON on its own")
        check("created_id" not in reply["result"], "N17: the listing is not repeated in created_id")
        reply, _, _ = call(c, 41, "dispatch_command", {"command_name": "get_tempo", "arguments": {"nosuch": 1}})
        print("  extra argument reply:", json.dumps(reply)[:220])
        reply, _, _ = call(c, 42, "dispatch_command", {"command_name": "add_track",
                                                       "arguments": {"type": "midi", "id": "trk_r37", "colour_typo": 1}})
        check("colour_typo" in json.dumps(reply), "N17: a misspelt argument is named in the reply")
        reply, _, _ = call(c, 43, "list_jobs", {"limit": 1})
        text = reply["result"]["content"][0]["text"] if "content" in reply["result"] else json.dumps(reply["result"])
        print("  list_jobs:", text[:200])
        check("total" in json.dumps(reply), "N13: list_jobs says how many there are in all")
    finally:
        c.close()


def phase_doorway(exe, ipc_dir):
    """R37 N31: two tools listed, and every tool reached through them, through a real window."""
    print("B4. R37 N31: the doorway lists two tools and reaches the rest")
    c = Connector(exe, ipc_dir, extra=("--tools", "doorway"))
    try:
        hello, _, _ = c.send({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18"}})
        check("run_tool" in json.dumps(hello), "the introduction tells the AI how to use the doorway")
        listed, _, raw = c.send({"jsonrpc": "2.0", "id": 2, "method": "tools/list", "params": {}})
        names = [t["name"] for t in listed["result"]["tools"]]
        check(names == ["find_tools", "run_tool"], f"two tools listed, {len(raw)} characters: {names}")
        found, _, _ = call(c, 50, "find_tools", {"query": "tempo"})
        check("set_tempo" in json.dumps(found), "find_tools finds set_tempo")
        ran, _, _ = call(c, 51, "run_tool", {"name": "set_tempo", "arguments": {"bpm": 134}})
        print("  run_tool set_tempo:", json.dumps(ran)[:160])
        check(ran["result"].get("isError") is False, "run_tool runs a tool the list never showed")
        job, _, _ = call(c, 52, "run_tool", {"name": "list_jobs", "arguments": {"limit": 1}})
        check("busy_count" in json.dumps(job), "run_tool reaches a tool outside the command registry too")
        through, _, _ = call(c, 53, "run_tool", {"name": "find_tools", "arguments": {"query": "sidechain"}})
        check("result" in through and "sidechain" in json.dumps(through).lower(), "run_tool can call find_tools")
        empty, _, _ = call(c, 54, "run_tool", {})
        check("find_tools" in json.dumps(empty), f"run_tool with no name says what it needs: {json.dumps(empty)[:120]}")
        bad, _, _ = call(c, 55, "run_tool", {"name": "set_tempo", "arguments": {"bpm": 5000}})
        check("must be from" in json.dumps(bad), "a value rule still refuses through the doorway")
    finally:
        c.close()


def phase_retest_tools(exe, ipc_dir):
    """R37: N5, N9, N14, N25, each as an AI meets it."""
    print("B5. R37: bus names, ramps, undo, help")
    c = Connector(exe, ipc_dir)
    try:
        c.send({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18"}})
        reply, _, _ = call(c, 60, "dispatch_command", {"command_name": "listen",
                                                       "arguments": {"start_beat": 0, "end_beat": 4, "bus_name": "Nosuch"}})
        check("no track or bus called" in json.dumps(reply), f"N5 listen names a missing bus: {json.dumps(reply)[:150]}")
        reply, _, _ = call(c, 61, "dispatch_command", {"command_name": "add_tempo_event",
                                                       "arguments": {"start_beat": 9000, "bpm": 100, "curve_type": "linear_ramp"}})
        check("holds steady" in json.dumps(reply), "N9 a ramp with nothing after it says so")
        reply, _, _ = call(c, 62, "dispatch_command", {"command_name": "search_help", "arguments": {"query": "sidechain"}})
        check("No matching help" not in json.dumps(reply), f"N25 help finds the manual: {json.dumps(reply)[:150]}")
        # Hearing H1: the sound check answers through the real connector, in plain words.
        reply, _, _ = call(c, 68, "dispatch_command", {"command_name": "what_can_you_hear", "arguments": {}})
        heard = json.dumps(reply)
        # H2: the words line names the reader if one is installed, or how the person installs one if not.
        check("What Tocco can hear" in heard and ("ask_to_install_speech_reader" in heard or "hear_words region_id" in heard),
              f"H1 what_can_you_hear answers: {heard[:150]}")
        # N4: a note held from beat 0 must still sound when listening from beat 8.
        call(c, 63, "dispatch_command", {"command_name": "add_track", "arguments": {"type": "midi", "id": "trk_held"}})
        call(c, 64, "dispatch_command", {"command_name": "set_track_instrument",
                                         "arguments": {"track_id": "trk_held", "wave_shape": 0, "attack": 0.01, "sustain": 1.0}})
        call(c, 65, "dispatch_command", {"command_name": "create_midi_region",
                                         "arguments": {"track_id": "trk_held", "start_beat": 0, "length_beats": 16, "region_id": "rgn_held"}})
        call(c, 66, "dispatch_command", {"command_name": "add_notes", "arguments": {"region_id": "rgn_held", "notes": [
            {"pitch": 60, "start_beat": 0, "length_beats": 16, "velocity": 0.8}]}})
        heard, _, _ = call(c, 67, "dispatch_command", {"command_name": "listen",
                                                       "arguments": {"start_beat": 8, "end_beat": 10, "track_id": "trk_held"}})
        print("  held note:", json.dumps(heard)[:260])
        check("-120" not in json.dumps(heard), "N4 a held note is heard from the middle of it")
        phase_running_h2_words(c)
    finally:
        c.close()


def phase_running_h2_words(c):
    """Hearing H2 through the real connector: hear_words refuses plainly, and the install question,
    if Tocco has a window to show it in, cannot be answered with an install button by an AI."""
    reply, _, _ = call(c, 90, "dispatch_command", {"command_name": "hear_words", "arguments": {"region_id": "nope"}})
    check("There is no region nope" in json.dumps(reply), f"H2 hear_words names a missing region: {json.dumps(reply)[:150]}")
    reply, _, _ = call(c, 91, "dispatch_command", {"command_name": "ask_to_install_speech_reader", "arguments": {}})
    asked = json.dumps(reply)
    if "window is not open" in asked:
        # A headless Tocco has no window to ask in: it must say so, never pretend the person was asked.
        check("Ask the person to open Tocco" in asked, f"H2 with no window, the ask says so: {asked[:150]}")
        print("  (this Tocco is headless: the install question had no window, so the button guard is proven by [h2] only)")
        return
    check("Only the person can choose" in asked, f"H2 the install question opened: {asked[:150]}")
    dialogs, _, _ = call(c, 92, "list_dialogs", {})
    try:
        rows = parse_or_fail(dialogs["result"]["content"][0]["text"], "list_dialogs text").get("dialogs", [])
    except (RuntimeError, KeyError, IndexError, TypeError) as error:
        check(False, f"H2 list_dialogs answered something unreadable ({error}): {json.dumps(dialogs)[:200]}")
        return
    row = next((r for r in rows if r.get("title") == "Install Speech Reader"), None)
    check(row is not None and "person_only" in row, f"H2 list_dialogs marks it person-only: {json.dumps(rows)[:200]}")
    if row is None:
        return
    install = next((b for b in row.get("buttons", []) if "tiny.en" in str(b)), "tiny.en (78 MB)")
    reply, _, _ = call(c, 93, "answer_dialog", {"dialog_id": row["dialog_id"], "choice": install})
    check("Only the person can answer" in json.dumps(reply), f"H2 an AI cannot press install: {json.dumps(reply)[:150]}")
    reply, _, _ = call(c, 94, "answer_dialog", {"dialog_id": row["dialog_id"], "choice": "close"})
    check("error" not in reply, f"H2 an AI can close it: {json.dumps(reply)[:150]}")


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


# R39 / N56: what a real AI app sends on its own at start-up (Claude Desktop, 2026-11-12).
STARTUP_SET = [
    {"jsonrpc": "2.0", "id": "server-discover-probe-1", "method": "server/discover", "params": {}},
    {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-11-25"}},
    {"jsonrpc": "2.0", "method": "notifications/initialized"},
    {"jsonrpc": "2.0", "id": 2, "method": "tools/list", "params": {}},
    {"jsonrpc": "2.0", "id": 3, "method": "resources/list", "params": {}},
    {"jsonrpc": "2.0", "id": 4, "method": "resources/templates/list", "params": {}},
    {"jsonrpc": "2.0", "id": 5, "method": "prompts/list", "params": {}},
    {"jsonrpc": "2.0", "id": 6, "method": "ping"},
]
QUIET_WAIT_S = 30  # Claude2's test: after the start-up set, Tocco must still be closed 30 s later


def send_for_id(c, message, timeout):
    """Like Connector.send, but a late reply to an EARLIER question is skipped, not taken as this one's."""
    reply, secs, raw = c.send(message, timeout=timeout)
    while reply is not None and "id" in message and reply.get("id") != message["id"] and secs < timeout:
        started = time.perf_counter()
        try:
            raw = c.lines.get(timeout=timeout - secs)
        except queue.Empty:
            return None, timeout, ""
        reply, secs = json.loads(raw), secs + time.perf_counter() - started
    return reply, secs, raw


def phase_startup_never_opens(exe, ipc_dir, data_root):
    """N56: an AI app starting up must not open Tocco. Every reply comes at once, from the connector."""
    print("A0. An AI app starts up: every start-up request answered, and Tocco stays closed")
    before = tocco_pids()
    # If the connector wrongly opens Tocco, that copy gets a throwaway data folder, never Sowily's.
    c = Connector(exe, ipc_dir, env=dict(os.environ, TOCCO_APP_DATA_ROOT=data_root))
    replies = {}
    try:
        for message in STARTUP_SET:
            reply, secs, raw = send_for_id(c, message, timeout=5.0)
            if "id" in message:
                replies[message["method"]] = reply
                check(reply is not None and secs < 2.0, f"{message['method']} answered in {secs:.2f} s")
                if reply is not None:
                    strict(reply, raw, message["method"])
        resources = ((replies.get("resources/list") or {}).get("result") or {}).get("resources", [])
        check(len(resources) == 9 and all("uri" in r for r in resources), f"resources/list: {len(resources)} resources")
        templates = ((replies.get("resources/templates/list") or {}).get("result") or {}).get("resourceTemplates")
        check(templates == [], "resources/templates/list: an empty list, said plainly")
        for unknown in ("server/discover", "prompts/list"):
            code = ((replies.get(unknown) or {}).get("error") or {}).get("code")
            check(code == -32601, f"{unknown}: Method not found ({code})")
        time.sleep(QUIET_WAIT_S)
        started = tocco_pids() - before
        check(not started, f"Tocco still closed {QUIET_WAIT_S} s later (new Tocco.exe: {sorted(started)})")
    finally:
        c.close()
        for pid in tocco_pids() - before:  # a failure must not leave a stray window behind
            subprocess.run(["taskkill", "/F", "/PID", str(pid)], capture_output=True, timeout=30)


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
        phase_startup_never_opens(connector, ipc_dir, root)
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
        phase_third_retest(connector, ipc_dir)
        phase_doorway(connector, ipc_dir)
        phase_retest_tools(connector, ipc_dir)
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
