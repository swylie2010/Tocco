"""Isolated F77 visual fixture. Run through run.ps1; only its own app is closed.
An operator uses the visible menus. STOP or a fixed 15-minute deadline ends it.
Optional action.json sends a normal MCP command and writes response.json.
"""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time
from harness import StreamQueue, send_json_rpc, terminate_and_wait

REPO = Path(__file__).resolve().parents[2]

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", required=True)
    parser.add_argument("--movie", required=True)
    parser.add_argument("--exe", default="build/Release/Tocco.exe")
    parser.add_argument("--load-project", help="Existing isolated generated qualification song only")
    args = parser.parse_args()
    root, exe = Path(args.root).resolve(), Path(args.exe).resolve()
    root.mkdir(parents=True, exist_ok=False)
    movie = root / "original-numbered.mp4"
    shutil.copy2(Path(args.movie), movie)
    env = dict(os.environ, TOCCO_APP_DATA_ROOT=str(root / "profile"), TOCCO_IPC_IN_PROJECT="1")
    env.pop("TOCCO_DISABLE_FILE_IPC", None)
    stderr = (root / "stderr.txt").open("w", encoding="utf-8")
    app = subprocess.Popen([str(exe), "--project-root", str(root), "--enable-file-ipc"],
        env=env, cwd=root, stdout=subprocess.DEVNULL, stderr=stderr)
    bridge = None
    try:
        deadline = time.monotonic() + 60
        ipc = root / "mcp_ipc"
        while not (ipc / "gui_alive.json").exists() and time.monotonic() < deadline:
            assert app.poll() is None, "Visual fixture app exited during startup"
            time.sleep(.1)
        assert (ipc / "gui_alive.json").exists(), "No visible GUI within 60 seconds"
        bridge = subprocess.Popen([sys.executable, str(REPO / "mcp_gui_bridge.py"), "--ipc-dir", str(ipc)],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=stderr, text=True, encoding="utf-8")
        bridge.stdout_queue = StreamQueue(bridge.stdout)
        sequence = 0
        def rpc(method, parameters):
            nonlocal sequence
            sequence += 1
            result = send_json_rpc(bridge, {"jsonrpc":"2.0", "id":sequence, "method":method,
                "params":parameters}, timeout=30)
            assert "error" not in result, result
            return result["result"]
        def tool(name, arguments):
            return rpc("tools/call", {"name":name,"arguments":arguments})
        def command(name, arguments):
            return tool("dispatch_command", {"command_name":name,"arguments":arguments})
        command("new_project", {"unsaved": "discard"})
        command("save_project", {"path":str(root / ("F77 " + root.name + ".tocco"))})
        if args.load_project:
            project = Path(args.load_project).resolve(strict=True)
            assert project.is_relative_to(REPO / "tests/temp"), "Only owned generated fixtures are permitted"
            command("load_project", {"unsaved": "discard", "path": str(project)})
        (root / "ready.json").write_text(json.dumps({"pid":app.pid,"movie":str(movie),
            "status":tool("get_gui_status",{})},indent=2),encoding="utf-8")
        deadline = time.monotonic() + 900
        while time.monotonic() < deadline and not (root / "STOP").exists():
            assert app.poll() is None, "Visual fixture app exited"
            action = root / "action.json"
            if action.exists():
                raw = action.read_text(encoding="utf-8-sig")
                try:
                    request = json.loads(raw)
                except json.JSONDecodeError as error:
                    raise AssertionError(f"Malformed visual action: {raw[:1000]!r}") from error
                action.unlink()
                if "resource" in request:
                    response = rpc("resources/read", {"uri":request["resource"]})
                elif "tool" in request:
                    response = tool(request["tool"], request.get("arguments",{}))
                else:
                    response = command(request["command_name"], request.get("arguments",{}))
                (root / "response.json").write_text(json.dumps(response,indent=2),encoding="utf-8")
                with (root / "actions.jsonl").open("a", encoding="utf-8") as trace:
                    trace.write(json.dumps({"time": time.time(), "request": request, "response": response}) + "\n")
            time.sleep(.1)
        print("F77 visual fixture closed after STOP or its fixed deadline",flush=True)
    finally:
        if bridge is not None: terminate_and_wait(bridge,name="F77 visual bridge")
        terminate_and_wait(app,name="F77 visual fixture")
        stderr.close()

if __name__ == "__main__":
    main()
