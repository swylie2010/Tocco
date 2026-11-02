import json
import os
import struct
import wave
import math

def generate_wav(filepath, duration_sec, freq=440.0, sample_rate=44100):
    num_samples = int(duration_sec * sample_rate)
    with wave.open(filepath, 'w') as wav_file:
        wav_file.setnchannels(1) # Mono
        wav_file.setsampwidth(2) # 16-bit
        wav_file.setframerate(sample_rate)
        
        # Generate synthesized tone with gentle envelope and subtle beat clicks
        data = bytearray()
        for i in range(num_samples):
            t = i / float(sample_rate)
            # Base synth tone
            sample_val = 0.3 * math.sin(2.0 * math.pi * freq * t)
            # Harmonic
            sample_val += 0.15 * math.sin(4.0 * math.pi * freq * t)
            # Rhythmic modulation every quarter note (beat)
            beat_phase = (t * 2.0) % 1.0
            beat_env = math.exp(-4.0 * beat_phase)
            sample_val *= (0.5 + 0.5 * beat_env)
            
            # Clamp to 16-bit signed int range
            int_val = int(max(-32767, min(32767, sample_val * 32767)))
            data.extend(struct.pack('<h', int_val))
            
        wav_file.writeframes(data)

def main():
    loops_dir = os.path.join("assets", "loops")
    os.makedirs(loops_dir, exist_ok=True)
    
    genres = ["Pop", "Rock", "Electronic", "Jazz", "HipHop", "Ambient", "Funk", "Blues", "Country", "Classical"]
    instruments = [
        ("Drums", ["drums", "percussion", "groove"]),
        ("Bass", ["bass", "lowend", "groovy"]),
        ("Piano", ["keys", "piano", "chords"]),
        ("Synth", ["synth", "lead", "melodic"]),
        ("Guitar", ["guitar", "acoustic", "strum"]),
        ("Pad", ["pad", "ambient", "chords"]),
        ("Organ", ["organ", "keys", "vintage"]),
        ("Brass", ["brass", "horns", "stabs"])
    ]
    bpms = [70.0, 80.0, 90.0, 96.0, 100.0, 110.0, 120.0, 128.0, 130.0, 140.0]
    keys = ["Am", "C", "Dm", "Em", "F", "G", "Bm", "F#m", "Ab", "E", "Bb", "Cm"]
    
    key_freqs = {
        "C": 261.63, "Cm": 261.63, "Am": 220.0, "E": 329.63, "Em": 329.63,
        "F": 349.23, "F#m": 369.99, "G": 392.00, "Ab": 415.30, "Bb": 466.16,
        "Bm": 493.88, "Dm": 293.66
    }
    
    loops = []
    loop_count = 0
    
    for g_idx, genre in enumerate(genres):
        for i_idx, (inst, tags) in enumerate(instruments):
            for b_idx, bpm in enumerate(bpms):
                if loop_count >= 205:
                    break
                key = keys[(g_idx + i_idx + b_idx) % len(keys)]
                key_filename = key.replace("#", "s")
                filename = f"{genre}_{inst}_{int(bpm)}BPM_{key_filename}.wav"
                filepath = os.path.join(loops_dir, filename)
                
                # Duration: 2 bars at specified BPM
                duration_sec = (60.0 / bpm) * 8.0 # 8 beats = 2 bars of 4/4
                freq = key_freqs.get(key, 440.0)
                
                # Vary pitch for different instruments
                if inst == "Bass":
                    freq /= 2.0
                elif inst == "Pad" or inst == "Organ":
                    freq *= 1.5
                elif inst == "Drums":
                    freq = 110.0
                    
                generate_wav(filepath, duration_sec, freq=freq)
                
                name = f"{genre} {inst} {int(bpm)}BPM {key}"
                all_tags = tags + [genre.lower(), inst.lower()]
                
                loops.append({
                    "filename": filename,
                    "name": name,
                    "bpm": bpm,
                    "key": key,
                    "tags": all_tags,
                    "genre": genre,
                    "placeholder": True
                })
                loop_count += 1
            if loop_count >= 205:
                break
        if loop_count >= 205:
            break
            
    index_data = {
        "license": "CC0 1.0 Universal",
        "placeholder": True,
        "loops": loops
    }
    
    index_path = os.path.join(loops_dir, "loops_index.json")
    with open(index_path, 'w', encoding='utf-8') as f:
        json.dump(index_data, f, indent=2)
        
    print(f"Successfully generated {len(loops)} placeholder loops and loops_index.json in {loops_dir}")

if __name__ == "__main__":
    main()
