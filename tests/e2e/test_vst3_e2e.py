import subprocess
import json
import time
import sys
import os
import threading
import queue
import tempfile
import shutil

# Import from shared E2E harness
sys.path.append(os.path.dirname(__file__))
from harness import StreamQueue, send_request, parse_or_fail, terminate_and_wait
from vst3_mock_absence import (verify_binaries, verify_shadow_plugin_list,
                               report_shadow_evidence, selftest)

def wait_for_scan(proc, timeout=125.0):
    """Read the completed asynchronous scan, with one fixed wall-clock bound."""
    deadline = time.monotonic() + timeout
    request_id = 1000
    while time.monotonic() < deadline:
        remaining = deadline - time.monotonic()
        res = send_request(proc, "get_shadow_state", req_id=request_id,
                           timeout=min(5.0, remaining))
        request_id += 1
        assert res is not None and "result" in res, f"Scan state query failed: {res}"
        shadow = parse_or_fail(res["result"]["content"][0]["text"], "VST3 scan state")
        status = shadow.get("project_metadata", {}).get("plugin_scan_status")
        if status != "scanning":
            return shadow
        time.sleep(0.05)
    raise AssertionError(f"VST3 scan did not finish within {timeout}s; inspect the isolated app log")


def stop_vst3_host(proc):
    """Cancel owned scanner work before terminating its host and deleting its profile."""
    try:
        if proc.poll() is None:
            send_request(proc, "cancel_plugin_scan", req_id=9000, timeout=5.0)
            wait_for_scan(proc, timeout=15.0)
    finally:
        proc.stdin.close()
        terminate_and_wait(proc, name="Tocco (VST3 test)")


def run_vst3_e2e_tests():
    print("Launching Tocco MCP Server in headless test mode...")
    proc = subprocess.Popen(
        # os.path.join, not a "build/Debug/..." literal: Windows CreateProcess
        # rejects a RELATIVE path written with forward slashes, so this test could
        # never launch anything on Windows and failed with a bare "file not found"
        # that named a file which was sitting right there.
        [os.path.join("build", "Debug", "Tocco_testing.exe"),
         "--headless", "--project-root", os.path.abspath(".")],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True
    )
    proc.stdout_queue = StreamQueue(proc.stdout)
    proc.stderr_queue = StreamQueue(proc.stderr)
    
    try:
        # Initialize first per MCP protocol
        init_res = send_request(proc, "initialize", req_id=1)
        assert init_res is not None and "result" in init_res
        
        # 1. Get initial shadow state to check VST3 metadata
        res = send_request(proc, "get_shadow_state", req_id=2)
        assert res is not None, "Failed to get response for get_shadow_state"
        assert "result" in res, f"Expected result in get_shadow_state response: {res}"
        
        # Parse the inner shadow state text
        shadow_text = res["result"]["content"][0]["text"]
        shadow_data = parse_or_fail(shadow_text, "test_vst3 shadow state (init)")
        
        meta = shadow_data.get("project_metadata", {})
        assert "plugin_scan_status" in meta, "plugin_scan_status missing from project metadata"
        assert "scanned_plugins" in meta, "scanned_plugins missing from project metadata"
        
        plugins = meta["scanned_plugins"]
        print(f"Initial scanned plugins list: {plugins}")
        assert len(plugins) >= 2, "Expected at least 2 mock plugins registered"
        
        # Check mock synth and EQ names
        names = [p["name"] for p in plugins]
        assert "Mock Synth" in names, "Mock Synth missing"
        assert "Mock EQ" in names, "Mock EQ missing"
        
        # 2. Add MIDI track
        res = send_request(proc, "add_track", {
            "id": "trk_midi_1",
            "name": "E2E Synth Track",
            "type": "midi"
        }, req_id=3)
        assert res.get("result", {}).get("success") == True, f"Failed to add MIDI track: {res}"
        
        # 3. Add Insert Effect (VST3 Instrument)
        res = send_request(proc, "add_insert_effect", {
            "track_id": "trk_midi_1",
            "effect_id": "fx_vst_synth",
            "effect_type": "vst_plugin",
            "plugin_path": "Mock Synth_mock_identifier",
            "plugin_name": "Mock Synth",
            "is_instrument": True,
            "state_base64": "",
            "parameters": {}
        }, req_id=4)
        assert res.get("result", {}).get("success") == True, f"Failed to add VST3 insert: {res}"
        
        # Verify it was added to shadow state
        res = send_request(proc, "get_shadow_state", req_id=5)
        shadow_data = parse_or_fail(res["result"]["content"][0]["text"], "test_vst3 shadow state (insert)")
        track = shadow_data["tracks"][0]
        assert len(track["inserts"]) == 1, "VST3 insert was not added to track"
        assert track["inserts"][0]["id"] == "fx_vst_synth", "VST3 ID mismatch"
        
        # 4. Set Plugin Parameter
        res = send_request(proc, "set_plugin_parameter", {
            "track_id": "trk_midi_1",
            "plugin_id": "fx_vst_synth",
            "parameter_name": "cutoff",
            "value": 1500.0
        }, req_id=6)
        assert res.get("result", {}).get("success") == True, f"Failed to set plugin parameter: {res}"
        
        # Verify parameter was mutated in shadow state
        res = send_request(proc, "get_shadow_state", req_id=7)
        shadow_data = parse_or_fail(res["result"]["content"][0]["text"], "test_vst3 shadow state (param)")
        track = shadow_data["tracks"][0]
        params = track["inserts"][0]["parameters"]
        assert params.get("cutoff") == 1500.0, f"Cutoff value not updated: {params}"
        
        # 5. Remove Insert Effect
        res = send_request(proc, "remove_insert_effect", {
            "track_id": "trk_midi_1",
            "effect_id": "fx_vst_synth"
        }, req_id=8)
        assert res.get("result", {}).get("success") == True, f"Failed to remove VST3 insert: {res}"
        
        # Verify it was removed
        res = send_request(proc, "get_shadow_state", req_id=9)
        shadow_data = parse_or_fail(res["result"]["content"][0]["text"], "test_vst3 shadow state (remove)")
        track = shadow_data["tracks"][0]
        assert len(track["inserts"]) == 0, "VST3 insert was not removed from track"
        
        # 6. Trigger Plugin Scan
        res = send_request(proc, "scan_plugins", req_id=10, timeout=300.0)
        assert res is not None, "Failed to get response for scan_plugins (timed out)"
        assert res.get("result", {}).get("success") == True, f"Failed to trigger scan_plugins: {res}"
        
        # Check if Dexed is in the scanned plugins list and run optional load/unload test
        shadow_data = wait_for_scan(proc)
        assert shadow_data["project_metadata"]["plugin_scan_status"] == "completed", shadow_data["project_metadata"]
        # R29: read the list through the SHAPE check, so a nested or renamed
        # field is a sentence rather than an AttributeError twenty lines later.
        # forbid_mocks is off here: this is Tocco_testing.exe, which is built to
        # contain the mock plugins on purpose. Their absence is asserted against
        # the shipped binary, in verify_release_mock_absence.
        verify_shadow_plugin_list(shadow_data.get("project_metadata"), forbid_mocks=False)
        plugins = shadow_data.get("project_metadata", {}).get("scanned_plugins", [])

        dexed_plugin = None
        for p in plugins:
            if "dexed" in p["name"].lower():
                dexed_plugin = p
                break
                
        if dexed_plugin:
            print(f"Optional Gate: Dexed is present ({dexed_plugin['path']}). Loading it...")
            res = send_request(proc, "add_insert_effect", {
                "track_id": "trk_midi_1",
                "effect_id": "fx_dexed",
                "effect_type": "vst_plugin",
                "plugin_path": dexed_plugin["path"],
                "plugin_name": dexed_plugin["name"],
                "is_instrument": True,
                "state_base64": "",
                "parameters": {}
            }, req_id=12)
            assert res.get("result", {}).get("success") == True, f"Failed to load Dexed: {res}"
            
            # Remove it to clean up
            res = send_request(proc, "remove_insert_effect", {
                "track_id": "trk_midi_1",
                "effect_id": "fx_dexed"
            }, req_id=13)
            assert res.get("result", {}).get("success") == True, f"Failed to remove Dexed: {res}"
            print("Successfully loaded and unloaded Dexed VST3 plugin without crashes.")
            
        print("All G3/B3 VST3 hosting E2E integration test assertions passed successfully!")
        
    finally:
        stop_vst3_host(proc)

def verify_release_mock_absence():
    # R29 §3. Two instruments of different shapes; see tests/e2e/vst3_mock_absence.py
    # for why, and for the control that stops a broken search reading as a clean bill.
    selftest()

    config = "Release"
    release_exe = os.path.join("build", "Release", "Tocco.exe")
    if not os.path.exists(release_exe):
        config = "Debug"
        release_exe = os.path.join("build", "Debug", "Tocco.exe")

    if not os.path.exists(release_exe):
        raise AssertionError(
            "Neither build/Release/Tocco.exe nor build/Debug/Tocco.exe exists, so the "
            "mock-plugin guard cannot run. This used to print 'skipping' and return, "
            "which is how the guard went unexecuted from 2026-08-16 to 2026-09-10."
        )

    verify_binaries(release_exe, os.path.join("build", config, "Tocco_testing.exe"))

    print(f"Launching real packaged Tocco.exe at {release_exe} to check mock absence...")
    # The production binary deliberately refuses an unwritable application-data
    # root. Give this headless test its own writable root, independent of the
    # desktop account's Roaming directory and its permissions.
    data_root = tempfile.mkdtemp(prefix="ToccoVst3Headless_")
    environment = os.environ.copy()
    environment["TOCCO_APP_DATA_ROOT"] = data_root
    proc = subprocess.Popen(
        [release_exe, "--headless", "--project-root", os.path.abspath(".")],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        env=environment
    )
    proc.stdout_queue = StreamQueue(proc.stdout)
    proc.stderr_queue = StreamQueue(proc.stderr)
    
    try:
        init_res = send_request(proc, "initialize", req_id=1)
        assert init_res is not None and "result" in init_res
        
        res = send_request(proc, "get_shadow_state", req_id=2)
        assert res is not None and "result" in res
        shadow_text = res["result"]["content"][0]["text"]
        shadow_data = parse_or_fail(shadow_text, "test_vst3 release mock check")
        
        meta = shadow_data.get("project_metadata")
        examined = verify_shadow_plugin_list(meta)

        # An empty list before a scan says only that nothing has looked yet, so
        # ask the app to look, then read it again.
        if examined == 0:
            res = send_request(proc, "scan_plugins", req_id=3, timeout=5.0)
            assert res.get("result", {}).get("success") is True, res
            shadow_data = wait_for_scan(proc)
            assert shadow_data["project_metadata"]["plugin_scan_status"] == "completed", shadow_data["project_metadata"]
            meta = shadow_data.get("project_metadata")
            examined = verify_shadow_plugin_list(meta)

        report_shadow_evidence(examined, meta.get("plugin_scan_status"), release_exe)
        print("[test] Verified absence of mock plugins in production executable successfully.")
    finally:
        stop_vst3_host(proc)
        shutil.rmtree(data_root)

if __name__ == "__main__":
    verify_release_mock_absence()
    run_vst3_e2e_tests()
