import subprocess
import json
import os
import sys
import threading
import queue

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

def send_json_rpc(process, req):
    process.stdin.write(json.dumps(req) + "\n")
    process.stdin.flush()
    stdout_queue = getattr(process, "stdout_queue", None)
    if stdout_queue:
        line = stdout_queue.readline(timeout=10.0)
    else:
        line = process.stdout.readline()
    if not line:
        return None
    return json.loads(line.strip())

def run_abuse_test():
    exe_path = os.path.join("build", "Debug", "Tocco_testing.exe")
    if not os.path.exists(exe_path):
        exe_path = os.path.join("..", "..", "build", "Debug", "Tocco_testing.exe")
    if not os.path.exists(exe_path):
        print(f"Executable not found at {exe_path}", file=sys.stderr)
        sys.exit(1)

    print("Launching headless Tocco for abuse testing...", file=sys.stderr)
    process = subprocess.Popen(
        [exe_path, "--headless", "--project-root", os.path.abspath(".")],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        text=True, encoding="utf-8"
    )
    process.stdout_queue = StreamQueue(process.stdout)
    process.stderr_queue = StreamQueue(process.stderr)
    
    try:
        # Read intro banner from stderr
        line1 = process.stderr_queue.readline(timeout=10.0)
        line2 = process.stderr_queue.readline(timeout=10.0)
        assert line1 is not None and line2 is not None
        assert "Tocco" in line1.strip() and "HEADLESS" in line2.strip()

        # 1. Initialize
        init_req = {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {}}
        res = send_json_rpc(process, init_req)
        assert res["id"] == 1 and "result" in res

        # Pre-create trk_1 for the subsequent tests (F25-b)
        add_trk_req = {
            "jsonrpc": "2.0", "id": 100, "method": "tools/call",
            "params": {
                "name": "dispatch_command",
                "arguments": {
                    "command_name": "add_track",
                    "arguments": {
                        "id": "trk_1",
                        "name": "Midi Track 1",
                        "type": "midi"
                    }
                }
            }
        }
        res = send_json_rpc(process, add_trk_req)
        assert res.get("result", {}).get("success") is True

        # 2. Test path escape / project root sandbox (E9)
        # Sandbox must refuse path operations before project root is established
        bad_path_req = {
            "jsonrpc": "2.0", "id": 2, "method": "tools/call",
            "params": {
                "name": "dispatch_command",
                "arguments": {
                    "command_name": "load_project",
                    "arguments": {"path": ""}
                }
            }
        }
        res = send_json_rpc(process, bad_path_req)
        assert ("error" in res) or (res.get("result", {}).get("success") is False)

        # Try relative path outside default / CWD
        bad_path_req2 = {
            "jsonrpc": "2.0", "id": 3, "method": "tools/call",
            "params": {
                "name": "dispatch_command",
                "arguments": {
                    "command_name": "load_project",
                    "arguments": {"path": "../../../outside.json"}
                }
            }
        }
        res = send_json_rpc(process, bad_path_req2)
        assert ("error" in res) or (res.get("result", {}).get("success") is False)

        # 3. Test Numeric bombs (E10)
        # NaN tempo
        bad_tempo_req = {
            "jsonrpc": "2.0", "id": 4, "method": "tools/call",
            "params": {
                "name": "dispatch_command",
                "arguments": {
                    "command_name": "set_tempo",
                    "arguments": {"bpm": float('nan')}
                }
            }
        }
        res = send_json_rpc(process, bad_tempo_req)
        assert ("error" in res) or (res.get("result", {}).get("success") is False)

        # NaN beats/start_beat in seek
        bad_seek_req = {
            "jsonrpc": "2.0", "id": 5, "method": "tools/call",
            "params": {
                "name": "dispatch_command",
                "arguments": {
                    "command_name": "seek",
                    "arguments": {"position_beats": float('nan')}
                }
            }
        }
        res = send_json_rpc(process, bad_seek_req)
        assert ("error" in res) or (res.get("result", {}).get("success") is False)

        # 4. Billion-beat drum pattern (E10)
        bad_drum_req = {
            "jsonrpc": "2.0", "id": 6, "method": "tools/call",
            "params": {
                "name": "dispatch_command",
                "arguments": {
                    "command_name": "generate_drum_pattern",
                    "arguments": {
                        "track_id": "trk_1",
                        "length_beats": 1e9
                    }
                }
            }
        }
        res = send_json_rpc(process, bad_drum_req)
        assert ("error" in res) or (res.get("result", {}).get("success") is False)

        # 5. Unbounded base64 state (E10)
        huge_base64 = "A" * (2 * 1024 * 1024) # 2 MB string
        bad_fx_req = {
            "jsonrpc": "2.0", "id": 7, "method": "tools/call",
            "params": {
                "name": "dispatch_command",
                "arguments": {
                    "command_name": "add_insert_effect",
                    "arguments": {
                        "track_id": "trk_1",
                        "effect_id": "fx_1",
                        "effect_type": "vst3",
                        "plugin_path": "Dexed.vst3",
                        "plugin_name": "Dexed",
                        "is_instrument": True,
                        "state_base64": huge_base64
                    }
                }
            }
        }
        res = send_json_rpc(process, bad_fx_req)
        assert ("error" in res) or (res.get("result", {}).get("success") is False)

        # 6. Test stdin line cap (E10)
        # Send 12 MB of junk without newlines to stdin, then follow with a valid command
        print("Sending 12MB junk string to test stdin line cap...", file=sys.stderr)
        chunk = "JUNK" * (3 * 1024 * 1024) # 12 MB
        process.stdin.write(chunk)
        process.stdin.write("\n")
        process.stdin.flush()
        
        # Now send a valid request and verify we still get a response (app did not crash/OOM)
        valid_req = {
            "jsonrpc": "2.0", "id": 8, "method": "tools/call",
            "params": {
                "name": "get_shadow_state",
                "arguments": {}
            }
        }
        process.stdin.write(json.dumps(valid_req) + "\n")
        process.stdin.flush()
        
        # Let's read lines from stdout until we get id 8
        got_id_8 = False
        for _ in range(10):
            line = process.stdout_queue.readline(timeout=10.0)
            if not line:
                break
            try:
                res = json.loads(line)
                if res.get("id") == 8:
                    got_id_8 = True
                    break
            except:
                pass
        
        assert got_id_8, "Failed to recover and receive response for valid request after 12MB stdin flood"
        print("Stdout recovered successfully after 12MB flood!", file=sys.stderr)

        # 7. Test resources/read traversal (both relative and absolute path attempts)
        read_traversal_req1 = {
            "jsonrpc": "2.0", "id": 9, "method": "resources/read",
            "params": {
                "uri": "tocco://theory/../../../../Users/victim/AppData/Roaming/Claude/claude_desktop_config"
            }
        }
        res = send_json_rpc(process, read_traversal_req1)
        assert "error" in res or "result" not in res or "error" in res.get("result", {})
        if "error" in res:
            detail = res["error"].get("message", "")
            assert "victim" not in detail and "AppData" not in detail, f"Error message leaked path: {detail}"

        read_traversal_req2 = {
            "jsonrpc": "2.0", "id": 10, "method": "resources/read",
            "params": {
                "uri": "tocco://theory/C:/Windows/win.ini"
            }
        }
        res = send_json_rpc(process, read_traversal_req2)
        assert "error" in res or "result" not in res or "error" in res.get("result", {})
        if "error" in res:
            detail = res["error"].get("message", "")
            assert "Windows" not in detail and "win.ini" not in detail, f"Error message leaked path: {detail}"

        # Test valid resources/read scales
        valid_read_req = {
            "jsonrpc": "2.0", "id": 11, "method": "resources/read",
            "params": {
                "uri": "tocco://theory/scales"
            }
        }
        res = send_json_rpc(process, valid_read_req)
        assert "result" in res and "contents" in res["result"]
        contents = res["result"]["contents"]
        assert len(contents) > 0
        assert contents[0]["mimeType"] == "application/json"

        # 8. Test hostile .tocco project with UNC file_reference
        hostile_proj = {
            "project_metadata": {
                "bpm": 120.0, "time_signature_numerator": 4, "time_signature_denominator": 4,
                "master_volume_db": 0.0, "metronome_enabled": False, "count_in_enabled": False,
                "key_root": "C", "key_scale": "major"
            },
            "tracks": [
                {
                    "id": "trk_audio", "name": "Audio Track", "type": "audio", "volume_db": 0.0, "pan": 0.0,
                    "is_muted": False, "is_soloed": False, "is_armed": False, "synth_attack": 0.01,
                    "synth_decay": 0.1, "synth_sustain": 0.8, "synth_release": 0.2, "synth_wave_shape": 0,
                    "inserts": [], "automation_lanes": [],
                    "regions": [
                        {
                            "id": "reg_audio", "name": "Audio Region", "type": "audio",
                            "start_beat": 0.0, "length_beats": 4.0,
                            "file_reference": "\\\\attacker.example.com\\pub\\loop.wav"
                        }
                    ]
                }
            ]
        }
        
        hostile_path = "hostile_project.tocco"
        with open(hostile_path, "w") as f:
            json.dump(hostile_proj, f)
            
        try:
            load_hostile_req = {
                "jsonrpc": "2.0", "id": 12, "method": "tools/call",
                "params": {
                    "name": "load_project",
                    "arguments": {"path": hostile_path}
                }
            }
            res = send_json_rpc(process, load_hostile_req)
            assert res.get("result", {}).get("success") is False or "error" in res or "error" in res.get("result", {})
        finally:
            if os.path.exists(hostile_path):
                os.remove(hostile_path)

        print("All abuse/robustness e2e tests passed successfully!", file=sys.stderr)
    finally:
        process.terminate()
        process.wait()

if __name__ == "__main__":
    run_abuse_test()
