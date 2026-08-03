import sys
import os
import json
import time
import math
import wave
import struct
import threading

# Keep track of active jobs and lock
active_jobs = {}
jobs_lock = threading.Lock()

def mpr(msg):
    sys.stdout.write(json.dumps(msg) + "\n")
    sys.stdout.flush()

def generate_sine_wave(file_path, pitch, bpm, beats, sample_rate=44100):
    # midi pitch to frequency
    freq = 440.0 * (2.0 ** ((pitch - 69) / 12.0))
    duration = beats * (60.0 / bpm)
    num_samples = int(duration * sample_rate)
    
    # Ensure directory exists
    dir_name = os.path.dirname(file_path)
    if dir_name and not os.path.exists(dir_name):
        os.makedirs(dir_name, exist_ok=True)
        
    with wave.open(file_path, 'wb') as wav:
        wav.setnchannels(1)  # mono
        wav.setsampwidth(2)   # 16-bit
        wav.setframerate(sample_rate)
        
        # Max amplitude for 16-bit signed PCM is 32767
        amplitude = 32767 * 0.5 # half volume to avoid clipping
        
        data = []
        for i in range(num_samples):
            t = i / sample_rate
            val = int(amplitude * math.sin(2 * math.pi * freq * t))
            data.append(struct.pack('<h', val))
            
        wav.writeframes(b''.join(data))
    return num_samples

def heartbeat_loop():
    while True:
        mpr({"jsonrpc": "2.0", "method": "alive", "params": {}})
        time.sleep(2.0)

def render_job_thread(job_id, pitch, bpm, beats, file_path):
    # Use shorter render steps for faster unit tests or debugging,
    # but the spec asks for "waits ~20s in 40 progress ticks".
    # We can check a speedup flag or just use 0.5s ticks.
    total_steps = 40
    step_duration = 0.5 # 20 seconds total
    if os.environ.get("TOCCO_TEST_FAST") == "1":
        step_duration = 0.01
    
    for step in range(total_steps):
        # Check cancellation
        with jobs_lock:
            if job_id not in active_jobs:
                # job was cancelled or deleted
                return
            if active_jobs[job_id].get("cancelled", False):
                mpr({
                    "jsonrpc": "2.0",
                    "method": "job_result",
                    "params": {
                        "job_id": job_id,
                        "status": "cancelled",
                        "audio_file": file_path,
                        "sample_rate": 44100,
                        "length_samples": 0,
                        "reason": "cancelled by host"
                    }
                })
                del active_jobs[job_id]
                return
                
        # Send progress
        fraction = (step + 1) / total_steps
        mpr({
            "jsonrpc": "2.0",
            "method": "job_progress",
            "params": {
                "job_id": job_id,
                "fraction": fraction,
                "stage": "rendering"
            }
        })
        time.sleep(step_duration)
        
    # Final check before output
    with jobs_lock:
        if job_id not in active_jobs or active_jobs[job_id].get("cancelled", False):
            return
            
    try:
        num_samples = generate_sine_wave(file_path, pitch, bpm, beats)
        mpr({
            "jsonrpc": "2.0",
            "method": "job_result",
            "params": {
                "job_id": job_id,
                "status": "ok",
                "audio_file": file_path,
                "sample_rate": 44100,
                "length_samples": num_samples,
                "reason": ""
            }
        })
    except Exception as e:
        mpr({
            "jsonrpc": "2.0",
            "method": "job_result",
            "params": {
                "job_id": job_id,
                "status": "error",
                "audio_file": file_path,
                "sample_rate": 44100,
                "length_samples": 0,
                "reason": str(e)
            }
        })
        
    with jobs_lock:
        if job_id in active_jobs:
            del active_jobs[job_id]

def main():
    # Start heartbeat thread in background
    hb = threading.Thread(target=heartbeat_loop, daemon=True)
    hb.start()
    
    # Read stdin line-by-line
    while True:
        line = sys.stdin.readline()
        if not line:
            break
        line = line.strip()
        if not line:
            continue
        try:
            req = json.loads(line)
        except Exception:
            continue
            
        method = req.get("method")
        req_id = req.get("id")
        params = req.get("params", {})
        
        if method == "hello":
            mpr({
                "jsonrpc": "2.0",
                "id": req_id,
                "result": {
                    "protocol_version": "1.0",
                    "capabilities": ["sine_test"],
                    "model_name": "tocco_stub"
                }
            })
        elif method == "submit_job":
            job_id = params.get("job_id")
            job_params = params.get("params", {})
            
            pitch = job_params.get("pitch", 69)
            bpm = job_params.get("bpm", 120.0)
            beats = job_params.get("beats", 4.0)
            file_path = job_params.get("filePath")
            
            with jobs_lock:
                active_jobs[job_id] = {
                    "cancelled": False,
                    "file_path": file_path
                }
                
            # Send immediate submit_job queued response
            mpr({
                "jsonrpc": "2.0",
                "id": req_id,
                "result": {
                    "job_id": job_id,
                    "status": "queued"
                }
            })
            
            # Start render thread
            t = threading.Thread(target=render_job_thread, args=(job_id, pitch, bpm, beats, file_path), daemon=True)
            t.start()
            
        elif method == "cancel_job":
            job_id = params.get("job_id")
            success = False
            with jobs_lock:
                if job_id in active_jobs:
                    active_jobs[job_id]["cancelled"] = True
                    success = True
                    
            mpr({
                "jsonrpc": "2.0",
                "id": req_id,
                "result": {
                    "job_id": job_id,
                    "status": "cancelled" if success else "not_found"
                }
            })

if __name__ == "__main__":
    main()
