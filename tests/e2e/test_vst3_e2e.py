import subprocess
import json
import time
import sys
import os
import threading
import queue

# Import from shared E2E harness
sys.path.append(os.path.dirname(__file__))
from harness import StreamQueue, send_request, parse_or_fail, terminate_and_wait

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
        res = send_request(proc, "scan_plugins", req_id=10, timeout=120.0)
        assert res is not None, "Failed to get response for scan_plugins (timed out)"
        assert res.get("result", {}).get("success") == True, f"Failed to trigger scan_plugins: {res}"
        
        # Check if Dexed is in the scanned plugins list and run optional load/unload test
        res = send_request(proc, "get_shadow_state", req_id=11)
        shadow_data = parse_or_fail(res["result"]["content"][0]["text"], "test_vst3 shadow state (plugins)")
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
        proc.stdin.close()
        terminate_and_wait(proc, name="Tocco (vst3 test)")

def verify_release_mock_absence():
    # Paths to search for release / non-testing Tocco.exe
    release_exe = os.path.join("build", "Release", "Tocco.exe")
    if not os.path.exists(release_exe):
        release_exe = os.path.join("build", "Debug", "Tocco.exe")
        
    if not os.path.exists(release_exe):
        print(f"[test] Skipping release mock absence check: {release_exe} not built yet.")
        return
        
    print(f"Launching real packaged Tocco.exe at {release_exe} to check mock absence...")
    proc = subprocess.Popen(
        [release_exe, "--headless", "--project-root", os.path.abspath(".")],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True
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
        
        meta = shadow_data.get("project_metadata", {})
        plugins = meta.get("scanned_plugins", [])
        for p in plugins:
            name = p.get("name", "")
            path = p.get("path", "")
            assert not name.startswith("Mock "), f"Found mock plugin name '{name}' in production executable!"
            assert "_mock_identifier" not in path, f"Found mock plugin path '{path}' in production executable!"
        print("[test] Verified absence of mock plugins in production executable successfully.")
    finally:
        proc.stdin.close()
        terminate_and_wait(proc, name="Tocco (vst3 release mock test)")

if __name__ == "__main__":
    verify_release_mock_absence()
    run_vst3_e2e_tests()
