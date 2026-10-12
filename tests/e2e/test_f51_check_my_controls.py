"""
test_f51_check_my_controls.py -- F51 stage 2, end to end, against the real binaries.

What it proves (each step names the executable it ran):
  1. The hidden test copy (--verify-controls) runs one check and writes a report
     in which that check PASSED.
  2. The same check with --plant FAILS under its own name (Tocco_testing only).
  3. Plain Tocco.exe ignores --plant, so the instrument cannot ship: the same
     request PASSES there.
  4. The whole run executes >= 25 checks, hears >= 15, and fails none.
  5. The agent door: a headless MCP server's run_control_harness returns at
     once with "still running", then get_control_report shows the finished
     report -- and the server's own song was not changed (track count unchanged).

Every child is started with stdout/stderr sent to DEVNULL or drained by
StreamQueue (CONVENTIONS §5), and every wait has a deadline (Rule 23).

Usage: python tests/e2e/test_f51_check_my_controls.py [--config Debug|Release]
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time

sys.path.append(os.path.dirname(__file__))
from harness import StreamQueue, parse_or_fail, send_json_rpc, terminate_and_wait  # noqa: E402

CONFIG = "Release" if "--config" in sys.argv and sys.argv[sys.argv.index("--config") + 1] == "Release" else "Debug"
TESTING_EXE = os.path.abspath(os.path.join("build", CONFIG, "Tocco_testing.exe"))
PLAIN_EXE = os.path.abspath(os.path.join("build", CONFIG, "Tocco.exe"))
ONE_CHECK = "Track mute"


def run_child(exe, extra, timeout_s):
    """Runs the hidden test copy; returns (exit_code, report_dict_or_None)."""
    run = tempfile.mkdtemp(prefix="tocco_f51_e2e_")
    report = os.path.join(run, "report.json")
    args = [exe, "--verify-controls", "--report", report, "--data-root", os.path.join(run, "appdata")] + extra
    try:
        code = subprocess.run(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=timeout_s).returncode
        if not os.path.exists(report):
            return code, None
        with open(report, encoding="utf-8") as handle:
            text = handle.read()
        # parse_or_fail names the offending text when the child wrote something that is not JSON.
        return code, parse_or_fail(text, report)
    finally:
        shutil.rmtree(run, ignore_errors=True)


def executed_rows(report):
    return [row for row in report["entries"] if row["disposition"] == "executed"]


def step_one_check_passes():
    code, report = run_child(TESTING_EXE, ["--only", ONE_CHECK], 180)
    assert code == 0 and report is not None, f"{TESTING_EXE}: exit {code}, report {report}"
    rows = executed_rows(report)
    assert len(rows) == 1 and rows[0]["name"] == ONE_CHECK and rows[0]["passed"], rows
    print(f"[1] {os.path.basename(TESTING_EXE)} --only '{ONE_CHECK}': PASS ({rows[0]['after']})")


def step_planted_check_fails_by_name():
    code, report = run_child(TESTING_EXE, ["--only", ONE_CHECK, "--plant", ONE_CHECK], 180)
    assert code == 0 and report is not None, f"exit {code}"
    rows = executed_rows(report)
    assert len(rows) == 1 and rows[0]["name"] == ONE_CHECK and not rows[0]["passed"], rows
    assert rows[0]["failure"], rows
    print(f"[2] planted '{ONE_CHECK}': FAIL as required -- {rows[0]['failure']}")


def step_plain_tocco_ignores_the_plant():
    code, report = run_child(PLAIN_EXE, ["--only", ONE_CHECK, "--plant", ONE_CHECK], 180)
    assert code == 0 and report is not None, f"{PLAIN_EXE}: exit {code}"
    rows = executed_rows(report)
    assert len(rows) == 1 and rows[0]["passed"], rows
    print(f"[3] {os.path.basename(PLAIN_EXE)} ignored --plant: PASS")


def step_whole_run_counts():
    started = time.monotonic()
    code, report = run_child(TESTING_EXE, [], 900)
    assert code == 0 and report is not None, f"exit {code}"
    rows = executed_rows(report)
    heard = [row for row in rows if row["audible"]]
    failed = [row for row in rows if not row["passed"]]
    for row in failed:
        print(f"    FAIL {row['name']}: {row['failure']} (before {row['before']} / after {row['after']})")
    assert len(rows) >= 25 and len(heard) >= 15 and not failed, (len(rows), len(heard), len(failed))
    print(f"[4] whole run: {len(rows)} executed, {len(heard)} heard, 0 failed, "
          f"{time.monotonic() - started:.0f} s -- {report['summary']}")


def call_tool(proc, req_id, name, arguments=None):
    req = {"jsonrpc": "2.0", "id": req_id, "method": "tools/call",
           "params": {"name": name, "arguments": arguments or {}}}
    res = send_json_rpc(proc, req, timeout=30.0)
    assert res is not None and "result" in res, f"{name}: {res}"
    return res["result"]


def step_agent_door():
    project_root = tempfile.mkdtemp(prefix="tocco_f51_mcp_")
    proc = subprocess.Popen([TESTING_EXE, "--headless", "--project-root", project_root],
                            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    proc.stdout_queue = StreamQueue(proc.stdout)
    proc.stderr_queue = StreamQueue(proc.stderr)
    try:
        added = call_tool(proc, 1, "dispatch_command", {"command_name": "add_track",
                          "arguments": {"id": "trk_server_song", "name": "Server Song", "type": "audio"}})
        assert added.get("success") is True, added
        before = parse_or_fail(call_tool(proc, 5, "get_shadow_state")["content"][0]["text"], "get_shadow_state")
        first = call_tool(proc, 2, "exercise_control", {"control_key": ONE_CHECK})
        assert "Still running" in first["content"][0]["text"], first["content"][0]["text"][:300]
        deadline = time.monotonic() + 240
        text = ""
        while time.monotonic() < deadline:
            time.sleep(2)
            text = call_tool(proc, 3, "get_control_report")["content"][0]["text"]
            if "Still running" not in text:
                break
        assert "Still running" not in text, "the agent's check did not finish within 240 s"
        assert f"PASS {ONE_CHECK}" in text, text[:600]
        after = parse_or_fail(call_tool(proc, 4, "get_shadow_state")["content"][0]["text"], "get_shadow_state")
        # The server's own song: one track, same id and mix fields before and after the check.
        shape = lambda state: [(t["id"], t.get("volume_db"), t.get("is_muted")) for t in state["tracks"]]
        assert len(shape(before)) == 1 and shape(before)[0][0] == "trk_server_song", shape(before)
        assert shape(before) == shape(after), f"the server's song changed: {shape(before)} -> {shape(after)}"
        print("[5] MCP exercise_control -> still running -> finished report with PASS; server song unchanged")
    finally:
        terminate_and_wait(proc, timeout=10.0, name="Tocco MCP")
        shutil.rmtree(project_root, ignore_errors=True)


def main():
    for exe in (TESTING_EXE, PLAIN_EXE):
        assert os.path.exists(exe), f"missing {exe}"
    print(f"Executables: {TESTING_EXE} ({time.ctime(os.path.getmtime(TESTING_EXE))}), "
          f"{PLAIN_EXE} ({time.ctime(os.path.getmtime(PLAIN_EXE))})")
    step_one_check_passes()
    step_planted_check_fails_by_name()
    step_plain_tocco_ignores_the_plant()
    step_agent_door()
    step_whole_run_counts()
    print("F51 stage 2 E2E: ALL STEPS PASSED")


if __name__ == "__main__":
    try:
        main()
    except AssertionError as err:
        print(f"F51 stage 2 E2E: FAILED -- {err}")
        sys.exit(1)
