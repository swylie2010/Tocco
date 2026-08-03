import subprocess
import json
import time
import os
import sys
import threading
import queue
import psutil

class StreamQueue:
    def __init__(self, stream):
        self.stream = stream
        self.queue = queue.Queue()
        self.thread = threading.Thread(target=self._populate_queue)
        self.thread.daemon = True
        self.thread.start()

    def _populate_queue(self):
        while True:
            line = self.stream.readline()
            if line:
                self.queue.put(line)
            else:
                self.queue.put(None)
                break

    def readline(self, timeout=10.0):
        try:
            return self.queue.get(timeout=timeout)
        except queue.Empty:
            return None

def send_json_rpc(process, req, timeout=10.0):
    process.stdin.write(json.dumps(req) + "\n")
    process.stdin.flush()
    stdout_queue = getattr(process, "stdout_queue", None)
    if stdout_queue:
        line = stdout_queue.readline(timeout=timeout)
    else:
        line = process.stdout.readline()
    if not line:
        return None
    return json.loads(line.strip())

def main():
    # Set TOCCO_TEST_FAST=1 in environment for fast E2E progress ticks
    os.environ["TOCCO_TEST_FAST"] = "1"
    
    print("Launching Tocco MCP Server in headless mode...")
    exec_path = os.path.join("build", "Debug", "Tocco_testing.exe")
    
    proc = subprocess.Popen(
        [exec_path, "--headless", "--project-root", os.path.abspath(".")],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True
    )
    proc.stdout_queue = StreamQueue(proc.stdout)
    proc.stderr_queue = StreamQueue(proc.stderr)
    
    try:
        # 1. MCP handshake
        init_req = {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {}}
        res = send_json_rpc(proc, init_req)
        assert res is not None and "result" in res, f"Expected initialize result, got: {res}"
        print("[test] Initialization complete.")

        # Give the Python guest process time to start up and finish the handshake with Tocco
        print("[test] Waiting for guest process handshake...")
        time.sleep(3.0)

        # Print whatever has been logged to stderr so far
        print("--- Tocco Stderr Log (Startup) ---")
        while True:
            l = proc.stderr_queue.readline(timeout=0.1)
            if not l:
                break
            print(f"HOST LOG: {l.strip()}")
        print("----------------------------------")

        # 2. Add an audio track
        add_req = {
            "jsonrpc": "2.0", "id": 2, "method": "tools/call",
            "params": {
                "name": "dispatch_command",
                "arguments": {
                    "command_name": "add_track",
                    "arguments": {"id": "trk_audio_test", "name": "Vocal Test", "type": "audio"}
                }
            }
        }
        res = send_json_rpc(proc, add_req)
        assert res is not None and res["result"].get("success") is True, f"Failed to add audio track: {res}"
        print("[test] Audio track added successfully.")

        # 3. Call generate_audio_stub tool
        gen_req = {
            "jsonrpc": "2.0", "id": 3, "method": "tools/call",
            "params": {
                "name": "generate_audio_stub",
                "arguments": {
                    "track_id": "trk_audio_test",
                    "start_beat": 0.0,
                    "length_beats": 4.0,
                    "pitch": 60
                }
            }
        }
        res = send_json_rpc(proc, gen_req)
        
        # If it fails, drain remaining stderr
        if res is None or "error" in res:
            print("--- Tocco Stderr Log (Failure) ---")
            while True:
                l = proc.stderr_queue.readline(timeout=0.1)
                if not l:
                    break
                print(f"HOST LOG: {l.strip()}")
            print("----------------------------------")

        assert res is not None and "result" in res, f"Failed to call generate_audio_stub: {res}"
        
        # Verify result content mentions submission
        text_content = res["result"]["content"][0]["text"]
        print(f"[test] Submission response: {text_content}")
        assert "Job submitted successfully" in text_content, f"Expected submission success, got: {text_content}"
        
        # Extract Job ID
        job_id = text_content.split("Job ID: ")[1].strip()
        print(f"[test] Extracted job ID: {job_id}")

        # 4. Poll shadow state until the audio region is imported
        print("[test] Polling shadow state for imported audio region...")
        region_imported = False
        start_time = time.time()
        while time.time() - start_time < 10.0:
            shadow_req = {
                "jsonrpc": "2.0", "id": 4, "method": "tools/call",
                "params": {"name": "get_shadow_state", "arguments": {}}
            }
            shadow_res = send_json_rpc(proc, shadow_req)
            shadow_text = shadow_res["result"]["content"][0]["text"]
            shadow_data = json.loads(shadow_text)
            
            # Find our track and see if it has regions
            tracks = shadow_data.get("tracks", [])
            target_track = None
            for t in tracks:
                if t["id"] == "trk_audio_test":
                    target_track = t
                    break
                    
            if target_track and target_track.get("regions"):
                regions = target_track["regions"]
                print(f"[test] Regions found on track: {regions}")
                assert len(regions) == 1
                assert regions[0]["start_beat"] == 0.0
                assert regions[0]["length_beats"] == 4.0
                # Audio file path should contain job_id
                audio_file = regions[0]["file_reference"]
                assert job_id in audio_file
                region_imported = True
                break
            time.sleep(0.2)
            
        assert region_imported, "E2E job completion and audio region import failed within timeout."
        print("[test] E2E audio generation run completed and verified successfully!")

        # 5. Verify that launching the client spawns guest/stub_guest.py
        found_guest = False
        for p in psutil.process_iter(['cmdline']):
            try:
                cmd = p.info['cmdline']
                if cmd and any('stub_guest.py' in part for part in cmd):
                    found_guest = True
                    break
            except (psutil.NoSuchProcess, psutil.AccessDenied):
                continue
        assert found_guest, "Spawning check failed: could not find active stub_guest.py subprocess."
        print("[test] Verified active stub_guest.py subprocess is running.")

        # 6. Test guest process death and auto-recovery
        print("[test] Terminating stub_guest.py subprocess to test recovery...")
        killed_guest = False
        for p in psutil.process_iter(['cmdline']):
            try:
                cmd = p.info['cmdline']
                if cmd and any('stub_guest.py' in part for part in cmd):
                    p.terminate()
                    killed_guest = True
                    break
            except (psutil.NoSuchProcess, psutil.AccessDenied):
                continue
        assert killed_guest, "Failed to locate stub_guest.py subprocess to terminate."
        
        time.sleep(2.0)
        
        # Submit a new job to verify client auto-restarts/recovers
        print("[test] Submitting a new job after guest termination to verify recovery...")
        gen_req_new = {
            "jsonrpc": "2.0", "id": 5, "method": "tools/call",
            "params": {
                "name": "generate_audio_stub",
                "arguments": {
                    "track_id": "trk_audio_test",
                    "start_beat": 4.0,
                    "length_beats": 4.0,
                    "pitch": 64
                }
            }
        }
        res_new = send_json_rpc(proc, gen_req_new)
        assert res_new is not None and "result" in res_new, f"Failed to submit post-recovery job: {res_new}"
        text_content_new = res_new["result"]["content"][0]["text"]
        print(f"[test] Post-recovery submission response: {text_content_new}")
        assert "Job submitted successfully" in text_content_new, f"Expected successful post-recovery submit, got: {text_content_new}"
        
        print("[test] Guest process recovery and auto-restart verified successfully!")
        print("ALL E2E GUEST PROTOCOL TESTS PASSED!")
        
    finally:
        # Clean up
        proc.terminate()
        proc.wait()

if __name__ == "__main__":
    main()
