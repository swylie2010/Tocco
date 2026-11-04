"""Write Tocco's MCP tool catalogue beside the built app, and refuse a catalogue a strict client would reject.

WHY THIS EXISTS (R32, 2026-11-04)
  `tocco-mcp.exe` (the connector an AI app launches) must answer `tools/list` the moment it
  starts, even when the Tocco window is closed: Claude Code connects every MCP server at the
  start of every session, so opening Tocco just to list tools would pop a window up each time.
  So the build asks the real server for its list once and saves it as tools-catalogue.json.

  The same step is the conformance gate. On 2026-11-03 a strict client refused Tocco's whole
  list over three empty schemas, and OpenAI-side validators reject arrays without `items`.
  If the list breaks one of those rules, this script exits non-zero and names each problem,
  so a broken list can never be shipped -- the build fails instead of the user's AI.

USAGE
  python -I tools/write_tool_catalogue.py <path to Tocco.exe> <output json>
  Exit 0 = written and conformant. Exit 1 = refused (problems printed, nothing written).
  Exit 2 = Tocco could not be asked (did not start, or did not answer in time).

HOW IT TALKS TO TOCCO
  Starts `Tocco.exe --headless` with pipes, sends initialize / notifications/initialized /
  tools/list as an MCP client would, matches replies by id, then ends the process.
"""
import json
import os
import queue
import re
import subprocess
import sys
import threading

ANSWER_TIMEOUT_S = 120  # a cold Debug start reads the whole sound library index
NAME_RULE = re.compile(r"^[a-zA-Z0-9_-]{1,64}$")  # OpenAI's function-name rule: the strictest common one
ENVELOPE_KEYS = {"jsonrpc", "id", "result", "error"}


def start_tocco(exe):
    """Launch Tocco headless with stdio pipes. Output: the process. Side effect: a child process."""
    return subprocess.Popen([exe, "--headless"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            stderr=subprocess.DEVNULL, text=True, encoding="utf-8", bufsize=1)


def read_messages(stream, out_queue):
    """Split Tocco's stdout into whole JSON objects (it may pretty-print) and queue each one."""
    buf, depth, in_str, esc = "", 0, False, False
    for ch in iter(lambda: stream.read(1), ""):
        if depth == 0 and ch.isspace():
            continue
        buf += ch
        if in_str:
            esc, in_str = (False, in_str) if esc else (ch == "\\", ch != '"')
            continue
        if ch == '"':
            in_str = True
        elif ch in "{[":
            depth += 1
        elif ch in "}]":
            depth -= 1
            if depth == 0:
                out_queue.put(buf)
                buf = ""


def ask(proc, replies, message):
    """Send one JSON-RPC message. Output: its reply (matched by id), or None for a notification."""
    proc.stdin.write(json.dumps(message) + "\n")
    proc.stdin.flush()
    if "id" not in message:
        return None
    while True:
        reply = json.loads(replies.get(timeout=ANSWER_TIMEOUT_S))
        if reply.get("id") == message["id"]:
            return reply


def schema_problems(path, schema, top, problems):
    """Walk one JSON Schema; append each thing a strict client would refuse to `problems`."""
    if not isinstance(schema, dict):
        problems.append(f"{path}: schema is not an object")
        return
    kind = schema.get("type")
    if kind == "object":
        props = schema.get("properties")
        if top and not isinstance(props, dict):
            problems.append(f"{path}: object schema without a properties map")
        for name, sub in (props or {}).items():
            schema_problems(f"{path}.{name}", sub, False, problems)
        missing = [r for r in schema.get("required", []) if r not in (props or {})]
        if missing:
            problems.append(f"{path}: required names missing properties {missing}")
    elif kind == "array":
        if "items" not in schema:
            problems.append(f"{path}: array without items")
        else:
            schema_problems(f"{path}[]", schema["items"], False, problems)
    elif kind is None and not any(k in schema for k in ("enum", "anyOf", "oneOf", "allOf")):
        problems.append(f"{path}: no type")
    elif top:
        problems.append(f"{path}: input schema type is {kind!r}, must be 'object'")


def catalogue_problems(reply):
    """Check the whole tools/list reply. Output: list of plain-language problems (empty = conformant)."""
    problems = [f"reply has a non-JSON-RPC top-level key {k!r}" for k in reply if k not in ENVELOPE_KEYS]
    tools = (reply.get("result") or {}).get("tools")
    if not isinstance(tools, list) or not tools:
        return problems + ["tools/list returned no tools"]
    seen = set()
    for tool in tools:
        name = str(tool.get("name"))
        if not NAME_RULE.match(name):
            problems.append(f"{name}: name is not plain letters, digits, _ or - (max 64)")
        if name in seen:
            problems.append(f"{name}: listed twice")
        seen.add(name)
        if not str(tool.get("description", "")).strip():
            problems.append(f"{name}: no description")
        schema_problems(name, tool.get("inputSchema"), True, problems)
    return problems


def fetch_tool_list(exe):
    """Run the handshake against a real Tocco. Output: the tools/list reply. Raises on no answer."""
    proc = start_tocco(exe)
    replies = queue.Queue()
    threading.Thread(target=read_messages, args=(proc.stdout, replies), daemon=True).start()
    try:
        ask(proc, replies, {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {
            "protocolVersion": "2025-06-18", "capabilities": {},
            "clientInfo": {"name": "tocco-build-catalogue", "version": "1"}}})
        ask(proc, replies, {"jsonrpc": "2.0", "method": "notifications/initialized"})
        return ask(proc, replies, {"jsonrpc": "2.0", "id": 2, "method": "tools/list", "params": {}})
    finally:
        proc.kill()


def write_atomically(path, text):
    """Write via a sibling temp file so a failed write never leaves a half catalogue behind."""
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    os.replace(tmp, path)


def main(argv):
    if len(argv) != 3:
        print(__doc__)
        return 2
    exe, out = argv[1], argv[2]
    try:
        reply = fetch_tool_list(exe)
    except (OSError, queue.Empty, json.JSONDecodeError) as exc:
        print(f"write_tool_catalogue: could not ask Tocco for its tools ({exc.__class__.__name__}: {exc}). "
              f"Check that {exe} exists and starts with --headless.")
        return 2
    problems = catalogue_problems(reply)
    if problems:
        print(f"write_tool_catalogue: REFUSED -- {len(problems)} problem(s) a strict AI client would reject:")
        for p in problems:
            print(f"  - {p}")
        return 1
    tools = reply["result"]["tools"]
    write_atomically(out, json.dumps({"tools": tools}, ensure_ascii=False, separators=(",", ":")))
    print(f"write_tool_catalogue: {len(tools)} tools, conformant, written to {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
