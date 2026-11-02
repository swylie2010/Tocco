"""Isolated native F66 fixture for observed UI checks, launched through run.ps1.

Uses the established test_gui_ipc transport, verifies get_gui_status visibility,
and leaves interaction to the operator. Never reads a personal profile. The
operator writes STOP after observing creation/acquisition; a 15-minute bound
always closes only the owned process. This is not an unattended UI test.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time

from harness import StreamQueue, send_json_rpc, terminate_and_wait
from test_f66_library import source_file

REPO = Path(__file__).resolve().parents[2]


def exercise(exe, root):
    root.mkdir(parents=True, exist_ok=False)
    source = source_file(root / "source")
    pack = root / "Pack fixture"
    shutil.copytree(REPO / "tests/fixtures/f52_packs/valid", pack)
    manifest = json.loads((pack / "tocco-pack.json").read_text())
    manifest.update(id="f66-gui-fixture", version="1.0", license="Diagnostic fixture only; not shipped music")
    (pack / "tocco-pack.json").write_text(json.dumps(manifest))
    env = dict(os.environ, TOCCO_APP_DATA_ROOT=str(root / "profile"), TOCCO_IPC_IN_PROJECT="1")
    env.pop("TOCCO_DISABLE_FILE_IPC", None)
    stderr = (root / "app-stderr.txt").open("w", encoding="utf-8")
    app = subprocess.Popen([str(exe), "--project-root", str(root), "--enable-file-ipc"],
        env=env, cwd=root, stdout=subprocess.DEVNULL, stderr=stderr)
    bridge = None
    try:
        deadline = time.monotonic() + 60
        ipc = root / "mcp_ipc"
        while not (ipc / "gui_alive.json").exists() and time.monotonic() < deadline:
            assert app.poll() is None, "GUI exited during startup"
            time.sleep(.1)
        assert (ipc / "gui_alive.json").exists(), "GUI visibility sentinel did not appear"
        bridge = subprocess.Popen([sys.executable, str(REPO / "mcp_gui_bridge.py"), "--ipc-dir", str(ipc)],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=stderr, text=True, encoding="utf-8")
        bridge.stdout_queue = StreamQueue(bridge.stdout)

        def tool(name, **arguments):
            response = send_json_rpc(bridge, {"jsonrpc": "2.0", "id": 66, "method": "tools/call",
                "params": {"name": name, "arguments": arguments}}, timeout=30)
            assert "error" not in response, response
            return response["result"]

        def command(command_name, **arguments):
            response = tool("dispatch_command", command_name=command_name, arguments=arguments)
            assert response.get("success"), (command_name, response)

        status = json.loads(tool("get_gui_status")["content"][0]["text"])
        assert status["visible"] is True, status
        command("add_track", id="gui_audio", type="audio", name="F66 GUI fixture")
        command("save_project", path=str(root / "UI fixture.tocco"))
        command("import_audio_file", track_id="gui_audio", file_path=str(source), start_beat=0, region_id="gui_phrase")
        command("set_selection", track_id="gui_audio", region_id="gui_phrase")
        (root / "ready.json").write_text(json.dumps({"pid": app.pid, "status": status,
            "create_destination": str(root / "My GUI loop"), "pack_source": str(pack)}, indent=2))
        print("GUI FIXTURE READY:", root, flush=True)
        deadline = time.monotonic() + 900
        while not (root / "STOP").exists() and time.monotonic() < deadline:
            assert app.poll() is None, "GUI closed before observation finished"
            time.sleep(.25)
        assert (root / "STOP").exists(), "Native observation exceeded 15 minutes"
        created = root / "My GUI loop/loops_index.json"
        packs = root / "profile/library_packs"
        pointer = packs / "f66-gui-fixture/current.json"
        # Initial installs publish the whole home atomically; updates use a pointer.
        revision = json.loads(pointer.read_text())["revision"] if pointer.exists() else "f66-gui-fixture"
        installed = (packs / revision / "tocco-pack.json").resolve()
        assert installed.is_relative_to(packs.resolve()), "Pack revision escaped fixture root"
        assert created.exists() and installed.exists(), "Observed workflow did not create both artifacts"
        row = json.loads(created.read_text())["loops"][0]
        assert row["author"] == "F66 GUI fixture", row
        version = json.loads(installed.read_text())["version"]
        assert version == "1.0", version
        (root / "result.json").write_text(json.dumps({"created_author": row["author"],
            "installed_version": version,
            "visible_status": status, "status": "artifact checks passed; see operator observations"}, indent=2))
        print("F66 GUI artifact checks passed", flush=True)
    finally:
        if bridge:
            terminate_and_wait(bridge, name="F66 owned GUI bridge")
        terminate_and_wait(app, name="F66 owned GUI fixture")
        stderr.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path)
    parser.add_argument("--identity", type=Path)
    parser.add_argument("--root", type=Path, required=True)
    args = parser.parse_args()
    if args.identity:
        identity = json.loads(args.identity.read_text())
        assert identity["status"] == "verified"
        args.exe = Path(identity["installed"]) / "Tocco.exe"
        assert hashlib.sha256(args.exe.read_bytes()).hexdigest() == identity["executable_sha256"]
    if not args.exe:
        parser.error("provide --identity or --exe")
    exercise(args.exe.resolve(), args.root.resolve())
