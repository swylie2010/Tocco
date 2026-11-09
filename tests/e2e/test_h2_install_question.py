"""Hearing H2 -- an AI can open the speech-reader question, but only the person can install.

WHY: a speech model costs the person 78 MB to 1.5 GB of disk and internet (plan rule 4), so the
choice is theirs. An AI opens the question with ask_to_install_speech_reader; answer_dialog must
then refuse every install button and still let the AI close it. The unit case [h2] proves the guard
on a hand-built window; this proves it the way it is reached: a real, windowed Tocco, over MCP.

How it runs: Tocco starts with its own throwaway data folder and project folder under tests/temp,
so the person's settings and models are never touched, and only this Tocco is closed afterwards.
Run through run.ps1:  python tests/e2e/test_h2_install_question.py [--exe build/Release/Tocco.exe]
"""
import argparse
import json
import os
import shutil
from pathlib import Path
import subprocess
import sys
import time
from harness import StreamQueue, parse_or_fail, send_json_rpc, terminate_and_wait

REPO = Path(__file__).resolve().parents[2]
FAILURES = []


def check(ok, label):
    """Prints PASS or FAIL for one claim and remembers failures for the exit code."""
    print(("  PASS  " if ok else "  FAIL  ") + label, flush=True)
    if not ok:
        FAILURES.append(label)


def start_tocco(exe, root):
    """Starts a windowed Tocco in `root` and waits for its window. Returns the process and its IPC folder."""
    env = dict(os.environ, TOCCO_APP_DATA_ROOT=str(root / "profile"), TOCCO_IPC_IN_PROJECT="1")
    env.pop("TOCCO_DISABLE_FILE_IPC", None)
    app = subprocess.Popen([str(exe), "--project-root", str(root), "--enable-file-ipc"], env=env, cwd=root,
                           stdout=subprocess.DEVNULL, stderr=(root / "stderr.txt").open("w", encoding="utf-8"))
    ipc, deadline = root / "mcp_ipc", time.monotonic() + 60
    while not (ipc / "gui_alive.json").exists() and time.monotonic() < deadline:
        if app.poll() is not None:
            raise RuntimeError("Tocco exited while starting; see stderr.txt in " + str(root))
        time.sleep(.1)
    if not (ipc / "gui_alive.json").exists():
        raise RuntimeError("Tocco showed no window within 60 seconds")
    return app, ipc


class Bridge:
    """The MCP connection an AI would use, through mcp_gui_bridge.py."""

    def __init__(self, ipc, root):
        self.proc = subprocess.Popen([sys.executable, str(REPO / "mcp_gui_bridge.py"), "--ipc-dir", str(ipc)],
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=(root / "bridge_stderr.txt").open("w", encoding="utf-8"),
                                     text=True, encoding="utf-8")
        self.proc.stdout_queue = StreamQueue(self.proc.stdout)
        self.sequence = 0

    def tool(self, name, arguments):
        """Calls one MCP tool and returns its reply as text."""
        self.sequence += 1
        reply = send_json_rpc(self.proc, {"jsonrpc": "2.0", "id": self.sequence, "method": "tools/call",
                                          "params": {"name": name, "arguments": arguments}}, timeout=30)
        return json.dumps(reply)

    def command(self, name, arguments):
        return self.tool("dispatch_command", {"command_name": name, "arguments": arguments})


def question_row(bridge):
    """The Install Speech Reader row from list_dialogs, or None."""
    raw = bridge.tool("list_dialogs", {})
    # Tocco's reply is another program's output: parse_or_fail reports a garbled one with its text.
    reply = parse_or_fail(raw, "list_dialogs reply")
    try:
        inner = reply["result"]["content"][0]["text"]
    except (KeyError, IndexError, TypeError) as error:
        raise AssertionError(f"list_dialogs answered without text ({error}): {raw[:300]}") from error
    rows = parse_or_fail(inner, "list_dialogs text").get("dialogs", [])
    return next((r for r in rows if r.get("title") == "Install Speech Reader"), None)


def walk(bridge, profile):
    """The AI's whole path: ask, look, try to install, close. Nothing may be downloaded."""
    asked = bridge.command("ask_to_install_speech_reader", {})
    check("Only the person can choose" in asked, f"the question opens in Tocco's window: {asked[:160]}")
    row = question_row(bridge)
    check(row is not None, "list_dialogs shows the Install Speech Reader question")
    if row is None:
        return
    check("person_only" in row, f"it is marked person-only: {json.dumps(row)[:200]}")
    for button in [b for b in row.get("buttons", []) if ".en" in str(b)]:
        refused = bridge.tool("answer_dialog", {"dialog_id": row["dialog_id"], "choice": button})
        check("Only the person can answer" in refused, f"an AI cannot press '{button}': {refused[:140]}")
    check(question_row(bridge) is not None, "after every refusal the question is still waiting for the person")
    closed = bridge.tool("answer_dialog", {"dialog_id": row["dialog_id"], "choice": "close"})
    check('"isError": true' not in closed, f"an AI can close it: {closed[:140]}")
    time.sleep(1)
    check(question_row(bridge) is None, "the question is gone after close")
    jobs = bridge.tool("list_jobs", {})
    check("speech_model_install" not in jobs, "no install job was started")
    models = profile / "speech-models"
    check(not models.exists() or not any(models.iterdir()), "no speech model was downloaded")


def write_tone(path):
    """A 2-second 220 Hz tone, made here: no real audio is ever used in a test (plan rule 5)."""
    import math, struct, wave
    with wave.open(str(path), "wb") as out:
        out.setnchannels(1); out.setsampwidth(2); out.setframerate(16000)
        out.writeframes(b"".join(struct.pack("<h", int(8000 * math.sin(2 * math.pi * 220 * i / 16000)))
                                 for i in range(32000)))


def words_in(bridge, root):
    """H2 part 2 over MCP: set_recording_words puts agreed words in, Tocco writes the source, undo takes them out."""
    tone = root / "tone.wav"
    write_tone(tone)
    for name, arguments in (("add_track", {"id": "vox", "type": "audio", "name": "Vocal"}),
                            ("save_project", {"path": str(root / "H2 words.tocco")}),
                            ("import_audio_file", {"track_id": "vox", "file_path": str(tone), "start_beat": 0, "region_id": "vox_take"})):
        reply = bridge.command(name, arguments)
        check('"success": true' in reply, f"set-up: {name}: {reply[:120]}")
    put = bridge.command("set_recording_words", {"region_id": "vox_take", "words": "hold on\nlet go", "from": "the_person"})
    check("Source recorded: Given by the person to an AI" in put, f"words go in, and Tocco says the source: {put[:200]}")
    heard = bridge.command("what_can_you_hear", {})
    check("region vox_take: 4 word(s). Source: Given by the person to an AI" in heard,
          f"the sound check shows the words and where they came from: {heard[heard.find('Words:'):][:220]}")
    made_up = bridge.command("set_recording_words", {"region_id": "vox_take", "words": "x", "from": "a_reliable_source"})
    check('"isError": true' in made_up, f"an AI cannot name its own source: {made_up[:160]}")
    undone = bridge.tool("undo", {})
    check('"isError": true' not in undone, f"undo answers: {undone[:120]}")
    heard = bridge.command("what_can_you_hear", {})
    check("no lyrics are in the song" in heard, "after undo the words are gone again")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", default="build/Release/Tocco.exe")
    exe = Path(parser.parse_args().exe).resolve(strict=True)
    root = REPO / "tests" / "temp" / f"h2_install_question_{int(time.time())}"
    root.mkdir(parents=True, exist_ok=False)
    print("H2: the speech-reader question, through a real windowed Tocco", flush=True)
    app = bridge = None
    try:
        app, ipc = start_tocco(exe, root)
        bridge = Bridge(ipc, root)
        bridge.command("new_project", {"unsaved": "discard"})
        walk(bridge, root / "profile")
        words_in(bridge, root)
    finally:
        if bridge is not None:
            terminate_and_wait(bridge.proc, name="H2 bridge")
        if app is not None:
            terminate_and_wait(app, name="H2 Tocco")
        if not FAILURES:
            shutil.rmtree(root, ignore_errors=True)   # kept on failure: its stderr.txt is the evidence
    print("ALL PASSED" if not FAILURES else f"{len(FAILURES)} FAILED", flush=True)
    return 1 if FAILURES else 0


if __name__ == "__main__":
    sys.exit(main())
