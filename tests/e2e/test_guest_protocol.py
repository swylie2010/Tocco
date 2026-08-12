import subprocess
import json
import time
import os
import sys
import threading
import queue
import psutil

# Import from shared E2E harness
sys.path.append(os.path.dirname(__file__))
from harness import StreamQueue, send_json_rpc

def create_source_midi(proc, track_id, region_id, start_beat, length_beats):
    create_region_req = {
        "jsonrpc": "2.0", "id": 100, "method": "tools/call",
        "params": {
            "name": "create_midi_region",
            "arguments": {
                "track_id": track_id,
                "start_beat": start_beat,
                "length_beats": length_beats,
                "region_id": region_id
            }
        }
    }
    res = send_json_rpc(proc, create_region_req)
    assert res is not None and res["result"].get("success") is True, f"Failed to create region {region_id}"

    add_note_req = {
        "jsonrpc": "2.0", "id": 101, "method": "tools/call",
        "params": {
            "name": "add_midi_note",
            "arguments": {
                "region_id": region_id,
                "pitch": 60,
                "start_beat": 0.0,
                "length_beats": length_beats
            }
        }
    }
    res = send_json_rpc(proc, add_note_req)
    assert res is not None and res["result"].get("success") is True, f"Failed to add note to {region_id}"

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

        # 2b. Add a MIDI track, MIDI region, and note for SVS generation
        add_midi_req = {
            "jsonrpc": "2.0", "id": 20, "method": "tools/call",
            "params": {
                "name": "dispatch_command",
                "arguments": {
                    "command_name": "add_track",
                    "arguments": {"id": "trk_midi_test", "name": "MIDI Test", "type": "midi"}
                }
            }
        }
        res = send_json_rpc(proc, add_midi_req)
        assert res is not None and res["result"].get("success") is True, f"Failed to add MIDI track: {res}"
        
        create_source_midi(proc, "trk_midi_test", "rgn_midi_test", 0.0, 4.0)
        create_source_midi(proc, "trk_midi_test", "rgn_midi_test_2", 4.0, 4.0)
        create_source_midi(proc, "trk_midi_test", "rgn_midi_test_3", 8.0, 4.0)
        create_source_midi(proc, "trk_midi_test", "rgn_midi_test_4", 12.0, 4.0)
        create_source_midi(proc, "trk_midi_test", "rgn_midi_test_5", 16.0, 4.0)
        create_source_midi(proc, "trk_midi_test", "rgn_midi_test_6", 20.0, 4.0)
        print("[test] MIDI track, regions, and notes created successfully.")

        # 3. Call generate_audio_stub tool
        gen_req = {
            "jsonrpc": "2.0", "id": 3, "method": "tools/call",
            "params": {
                "name": "generate_audio_stub",
                "arguments": {
                    "target_track_id": "trk_audio_test",
                    "source_region_id": "rgn_midi_test",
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
                assert regions[0]["length_beats"] == 4.1
                # Audio file path should contain job_id
                audio_file = regions[0]["file_reference"]
                assert job_id in audio_file
                region_imported = True
                break
            time.sleep(0.2)
            
        assert region_imported, "E2E job completion and audio region import failed within timeout."
        print("[test] E2E audio generation run completed and verified successfully!")

        # Helper to check if stub_guest is running inside the child tree of Tocco (proc.pid)
        def get_guest_processes():
            guests = []
            try:
                parent = psutil.Process(proc.pid)
                for child in parent.children(recursive=True):
                    cmd = child.cmdline()
                    if cmd and any('stub_guest.py' in part for part in cmd):
                        guests.append(child)
            except Exception:
                pass
            return guests

        def is_guest_running():
            return len(get_guest_processes()) > 0

        # 5. Verify that launching the client spawns guest/stub_guest.py
        assert is_guest_running(), "Spawning check failed: could not find active stub_guest.py subprocess in Tocco's process tree."
        print("[test] Verified active stub_guest.py subprocess is running.")

        # 6. Test guest process death and auto-recovery
        print("[test] Terminating stub_guest.py subprocess to test recovery...")
        guests = get_guest_processes()
        assert len(guests) > 0, "Failed to locate stub_guest.py subprocess to terminate."
        guests[0].terminate()
        
        time.sleep(2.0)
        
        # Submit a new job to verify client auto-restarts/recovers
        print("[test] Submitting a new job after guest termination to verify recovery...")
        gen_req_new = {
            "jsonrpc": "2.0", "id": 5, "method": "tools/call",
            "params": {
                "name": "generate_audio_stub",
                "arguments": {
                    "target_track_id": "trk_audio_test",
                    "source_region_id": "rgn_midi_test_2",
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
        job_id_new = text_content_new.split("Job ID: ")[1].strip()

        # Immediate double-submit check while job is active: must return error code -32001
        print("[test] Testing immediate double-submit rejection (-32001)...")
        gen_req_busy = {
            "jsonrpc": "2.0", "id": 541, "method": "tools/call",
            "params": {"name": "generate_audio_stub", "arguments": {"target_track_id": "trk_audio_test", "source_region_id": "rgn_midi_test", "start_beat": 8.0, "length_beats": 4.0, "pitch": 60}}
        }
        res_busy = send_json_rpc(proc, gen_req_busy)
        assert res_busy is not None and "error" in res_busy, f"Expected busy error, got: {res_busy}"
        assert res_busy["error"].get("code") == -32001, f"Expected error code -32001, got: {res_busy['error']}"

        # Wait for job to complete so guest is no longer busy
        print("[test] Waiting for post-recovery job to complete...")
        job_done = False
        start_time = time.time()
        while time.time() - start_time < 10.0:
            shadow_req = {
                "jsonrpc": "2.0", "id": 55, "method": "tools/call",
                "params": {"name": "get_shadow_state", "arguments": {}}
            }
            shadow_res = send_json_rpc(proc, shadow_req)
            shadow_text = shadow_res["result"]["content"][0]["text"]
            shadow_data = json.loads(shadow_text)
            tracks = shadow_data.get("tracks", [])
            for t in tracks:
                if t["id"] == "trk_audio_test":
                    for r in t.get("regions", []):
                        if job_id_new in r.get("file_reference", ""):
                            job_done = True
                            break
            if job_done:
                break
            time.sleep(0.2)
        assert job_done, "Post-recovery job failed to complete in time."

        print("[test] Guest process recovery and auto-restart verified successfully!")

        # 7. Test Guest oversized line protection (pitch=99)
        print("[test] Submitting job with pitch=99 to trigger guest oversized line...")
        gen_req_oversized = {
            "jsonrpc": "2.0", "id": 6, "method": "tools/call",
            "params": {
                "name": "generate_audio_stub",
                "arguments": {
                    "target_track_id": "trk_audio_test",
                    "source_region_id": "rgn_midi_test_3",
                    "start_beat": 8.0,
                    "length_beats": 4.0,
                    "pitch": 99
                }
            }
        }
        res_oversized = send_json_rpc(proc, gen_req_oversized)
        assert res_oversized is not None and "result" in res_oversized
        
        # Now wait to see if the guest process dies/stops
        time.sleep(2.0)
        assert not is_guest_running(), "Expected guest process to be killed after sending oversized line"
        print("[test] Guest oversized line protection verified successfully!")

        # 8. Test Guest nested JSON depth protection (pitch=100)
        # Re-submit a job to restart guest, but with pitch=100
        print("[test] Submitting job with pitch=100 to trigger guest deep JSON nesting...")
        gen_req_deep = {
            "jsonrpc": "2.0", "id": 7, "method": "tools/call",
            "params": {
                "name": "generate_audio_stub",
                "arguments": {
                    "target_track_id": "trk_audio_test",
                    "source_region_id": "rgn_midi_test_4",
                    "start_beat": 12.0,
                    "length_beats": 4.0,
                    "pitch": 100
                }
            }
        }
        res_deep = send_json_rpc(proc, gen_req_deep)
        assert res_deep is not None and "result" in res_deep
        
        # Wait to see if guest process dies/stops
        time.sleep(2.0)
        assert not is_guest_running(), "Expected guest process to be killed after sending deeply nested JSON"
        print("[test] Guest JSON nesting depth protection verified successfully!")

        # 9. Test Guest Job Cancel (count onJobCancelled == 1 and assert the outbound cancel_job message)
        # Re-submit a normal job to ensure guest starts again
        print("[test] Submitting a job to cancel...")
        gen_req_cancel = {
            "jsonrpc": "2.0", "id": 8, "method": "tools/call",
            "params": {
                "name": "generate_audio_stub",
                "arguments": {
                    "target_track_id": "trk_audio_test",
                    "source_region_id": "rgn_midi_test_5",
                    "start_beat": 16.0,
                    "length_beats": 4.0,
                    "pitch": 65
                }
            }
        }
        res_cancel = send_json_rpc(proc, gen_req_cancel)
        assert res_cancel is not None and "result" in res_cancel
        text_content_cancel = res_cancel["result"]["content"][0]["text"]
        job_id_cancel = text_content_cancel.split("Job ID: ")[1].strip()
        print(f"[test] Submitting job completed. Job ID to cancel: {job_id_cancel}")

        # Immediately send cancel_job call
        print("[test] Cancelling job...")
        cancel_req = {
            "jsonrpc": "2.0", "id": 9, "method": "tools/call",
            "params": {
                "name": "cancel_job",
                "arguments": {
                    "job_id": job_id_cancel
                }
            }
        }
        res_cancel_call = send_json_rpc(proc, cancel_req)
        assert res_cancel_call is not None and "result" in res_cancel_call
        print(f"[test] Cancel call result: {res_cancel_call}")

        # Wait to let cancellation flow through
        time.sleep(2.0)
        
        # Verify stderr for cancel_job logs
        print("[test] Verifying stderr for cancel_job logs...")
        cancel_sent_logged = False
        notify_cancelled_logged = 0
        while True:
            l = proc.stderr_queue.readline(timeout=0.1)
            if not l:
                break
            print(f"HOST LOG: {l.strip()}")
            if "Sending cancel_job request" in l:
                cancel_sent_logged = True
            if "notifyCancelled" in l:
                notify_cancelled_logged += 1

        assert cancel_sent_logged, "Outbound cancel_job message not logged to stderr"
        assert notify_cancelled_logged == 1, f"Expected exactly 1 notifyCancelled log, got: {notify_cancelled_logged}"

        # Double check shadow state to ensure no region was imported for the cancelled job
        shadow_req = {
            "jsonrpc": "2.0", "id": 10, "method": "tools/call",
            "params": {"name": "get_shadow_state", "arguments": {}}
        }
        shadow_res = send_json_rpc(proc, shadow_req)
        shadow_text = shadow_res["result"]["content"][0]["text"]
        shadow_data = json.loads(shadow_text)
        tracks = shadow_data.get("tracks", [])
        for t in tracks:
            if t["id"] == "trk_audio_test":
                regions = t.get("regions", [])
                for r in regions:
                    assert r["start_beat"] != 16.0, "Found region that should have been cancelled!"
        print("[test] Guest job cancellation E2E verified successfully!")

        # 10. Test Guest Sandbox-escape protection (pitch=101)
        # Re-submit job to restart guest, but with pitch=101 (returns path outside sandbox)
        print("[test] Submitting job with pitch=101 to trigger guest sandbox escape...")
        gen_req_escape = {
            "jsonrpc": "2.0", "id": 11, "method": "tools/call",
            "params": {
                "name": "generate_audio_stub",
                "arguments": {
                    "target_track_id": "trk_audio_test",
                    "source_region_id": "rgn_midi_test_6",
                    "start_beat": 20.0,
                    "length_beats": 4.0,
                    "pitch": 101
                }
            }
        }
        res_escape = send_json_rpc(proc, gen_req_escape)
        print(f"[test] Sandbox escape response: {res_escape}")
        assert res_escape is not None and "result" in res_escape
        
        # Now wait to see if the guest process dies/stops
        print("[test] Waiting for guest process to terminate on sandbox violation...")
        time.sleep(3.0)
        
        # Drain and print stderr to see any security warnings
        print("--- Tocco Stderr Log (Sandbox Check) ---")
        while True:
            l = proc.stderr_queue.readline(timeout=0.2)
            if not l:
                break
            print(f"HOST LOG: {l.strip()}")
        print("----------------------------------------")
        
        assert not is_guest_running(), "Expected guest process to be killed after sandbox violation attempt"
        print("[test] Guest sandbox-escape protection verified successfully!")

        print("ALL E2E GUEST PROTOCOL TESTS PASSED!")
        
    finally:
        # Clean up entire child tree of proc
        try:
            parent = psutil.Process(proc.pid)
            children = parent.children(recursive=True)
            for child in children:
                try:
                    child.kill()
                except Exception:
                    pass
        except Exception:
            pass
        proc.terminate()
        proc.wait()

if __name__ == "__main__":
    main()
