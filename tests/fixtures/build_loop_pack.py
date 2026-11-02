"""
build_loop_pack.py -- generates the shipped loop library, and the provenance
record that says where it came from.

R23 sitting 3, rule 5. The provenance record used to credit all 128 loops to
"Sowily's Tocco Live Session Recordings", author "Sowily". Sowily did not record
them: this script synthesised them, out of sine partials, on 2026-08-26. A false
credit is worse than none -- it is a licensing claim about a person, made in a
file that ships.

This module is the ONE owner of the provenance record's shape. Run it with
--provenance-only to rewrite assets/PROVENANCE.json from the loops already on
disk, without regenerating a single sample of audio.

The audio itself is still synthesised, and is F31c's problem. This file's job is
that the record says so.
"""

import json
import os
import math
import struct
import sys
import wave
import random

# --- Provenance (R23 s3 rules 5 and 6) ---------------------------------------

# What made these files, named. "tool" means a program in this repository; the
# other values the schema accepts are "human" (a person performed it) and
# "model" (a generative model produced it).
GENERATOR_KIND = "tool"
GENERATOR_TOOL = "tests/fixtures/build_loop_pack.py"
GENERATOR_TOOL_VERSION = "F31 (2026-08-26) additive-synthesis loop generator"
GENERATED_DATE = "2026-08-26"  # the mtime every one of the 128 files carries
LOOP_LICENSE = "CC0 1.0 Universal"
LOOP_LICENSE_URL = "https://creativecommons.org/publicdomain/zero/1.0/"
LOOP_URL = "https://github.com/swylie2010/Tocco"
LOOP_SOURCE = ("Synthesised in this repository by tests/fixtures/build_loop_pack.py. "
               "No performance was recorded and no performer is credited.")


def provenance_header():
    """The file-level record: the loops, and nothing stamped over all of them.

    It used to carry a licence, a source, a url and a generator at the top. Every
    one of those was a claim about 128 files made in one place, and that is how a
    folder of synthesised tones came to be described as CC0 material from a named
    source without anybody checking a single file. Provenance is per file or it is
    not provenance; a reader that wants to know about a loop has to look the loop
    up. F31c sitting 2.
    """
    return {"loops": {}}


def provenance_entry(filename):
    """One file's record. `synthesised` is stated outright rather than implied,
    and no performer or author field exists to be read as a human claim."""
    return {
        "generator": GENERATOR_KIND,
        "generated": True,
        "synthesised": True,
        "tool": GENERATOR_TOOL,
        "tool_version": GENERATOR_TOOL_VERSION,
        "source": LOOP_SOURCE,
        "license": LOOP_LICENSE,
        "license_url": LOOP_LICENSE_URL,
        "url": LOOP_URL,
        "original_filename": filename,
        "date_generated": GENERATED_DATE,
        # Retained because check_assets.py and the F24/F31 gates require it. For
        # a generated file it means the date it entered the repository, which is
        # the same day it was generated.
        "date_retrieved": GENERATED_DATE,
    }


def write_provenance(loops_dir, filenames):
    """Writes assets/PROVENANCE.json for exactly `filenames`."""
    data = provenance_header()
    for filename in sorted(filenames):
        data["loops"][filename] = provenance_entry(filename)
    # Serialise fully BEFORE opening the file for writing: 'w' empties the target
    # first, so a failure half way through json.dump leaves a truncated record
    # where a complete one used to be.
    payload = json.dumps(data, indent=2)
    prov_path = os.path.join("assets", "PROVENANCE.json")
    with open(prov_path, 'w', encoding='utf-8') as f:
        f.write(payload)
    print(f"Wrote {prov_path} with {len(data['loops'])} entries")


def rewrite_provenance_only():
    """Rebuilds the record from the loops already on disk. Touches no audio."""
    loops_dir = os.path.join("assets", "loops")
    names = [f for f in os.listdir(loops_dir) if f.lower().endswith(".wav")]
    if not names:
        print(f"No .wav files found in {loops_dir}; refusing to write an empty record.")
        return 1
    write_provenance(loops_dir, names)
    return 0


# Key roots mapping to MIDI pitches and Hz
KEY_ROOTS = {
    "C": (60, 261.63), "Cm": (60, 261.63),
    "Am": (57, 220.0),
    "E": (52, 164.81), "Em": (52, 164.81),
    "F": (53, 174.61), "F#m": (54, 185.00),
    "G": (55, 196.00), "Ab": (56, 207.65),
    "Bb": (58, 233.08), "Bm": (59, 246.94),
    "Dm": (62, 293.66)
}

# Scale intervals for keys
SCALE_INTERVALS = {
    "minor": [0, 3, 7, 10, 12, 15, 19],
    "major": [0, 4, 7, 11, 12, 16, 19]
}

GENRES = ["Pop", "Rock", "Electronic", "Jazz", "HipHop", "Ambient", "Funk", "Blues", "Country", "Classical"]
INSTRUMENTS = [
    ("Drums", ["drums", "percussion", "groove", "beats"]),
    ("Bass", ["bass", "lowend", "groove", "sub"]),
    ("Piano", ["keys", "piano", "chords", "acoustic"]),
    ("Synth", ["synth", "lead", "melodic", "electronic"]),
    ("Guitar", ["guitar", "acoustic", "strum", "electric"]),
    ("Pad", ["pad", "ambient", "chords", "warm"]),
    ("Organ", ["organ", "keys", "vintage", "vibes"]),
    ("Brass", ["brass", "horns", "stabs", "ensemble"])
]

BPMS = [70.0, 80.0, 90.0, 96.0, 100.0, 110.0, 120.0, 128.0, 130.0, 140.0]
KEYS = ["Am", "C", "Dm", "Em", "F", "G", "Bm", "F#m", "Ab", "E", "Bb", "Cm"]

PERCUSSION_INSTRUMENTS = ("Drums", "Percussion")


def index_entry(filename, genre, instrument, tags, bpm, key):
    """One loop's row in loops_index.json.

    The ONE definition, called by main() and by rewrite_index_only(). It used to
    live inline in main(), and the shipped index had since been edited by hand in
    two ways this script did not know about -- percussion keys nulled, and every
    `placeholder` flipped to false -- so the file's stated owner could no longer
    reproduce it. Both rules live here now.

    `placeholder` is True because everything this script writes is synthesised. A
    loop stops being a placeholder when real audio replaces it and its provenance
    names who made it, not when someone edits this flag.

    `key` is None for percussion: a drum loop declares no key, and a key written
    into a drum row is a claim the audio cannot support.
    """
    percussion = instrument in PERCUSSION_INSTRUMENTS
    return {
        "filename": filename,
        "name": f"{genre} {instrument} {int(bpm)}BPM {key}",
        "bpm": bpm,
        "key": None if percussion else key,
        "mode": "minor" if key.endswith("m") else "major",
        "genre": genre,
        "instrument": instrument,
        "duration_beats": 8.0,
        "tags": tags + [genre.lower(), instrument.lower()],
        "placeholder": True,
    }


def parse_loop_filename(filename):
    """`Pop_Drums_70BPM_Am.wav` -> (genre, instrument, tags, bpm, key), or None.

    Reads back the name this script gave the file. Anything it cannot parse is
    refused rather than guessed at.
    """
    stem = filename[:-4] if filename.lower().endswith(".wav") else filename
    parts = stem.split("_")
    if len(parts) != 4:
        return None
    genre, instrument, bpm_part, key_part = parts
    if not bpm_part.upper().endswith("BPM"):
        return None
    try:
        bpm = float(bpm_part[:-3])
    except ValueError:
        return None
    tags = next((t for name, t in INSTRUMENTS if name == instrument), None)
    if tags is None or genre not in GENRES:
        return None
    key = key_part[:-1] + "#" if key_part.endswith("s") else key_part
    if key_part.endswith("sm"):
        key = key_part[:-2] + "#m"
    return genre, instrument, list(tags), bpm, key


def rewrite_index_only():
    """Rebuilds assets/loops/loops_index.json from the loops already on disk.

    Touches no audio. It exists because the index and this script had drifted
    apart: the shipped flags said `placeholder: false` over 128 synthesised files
    while the code that is supposed to own them had said True for two rounds.
    """
    loops_dir = os.path.join("assets", "loops")
    names = sorted(f for f in os.listdir(loops_dir) if f.lower().endswith(".wav"))
    if not names:
        print(f"No .wav files found in {loops_dir}; refusing to write an empty index.")
        return 1

    entries = []
    unparsed = []
    for filename in names:
        parsed = parse_loop_filename(filename)
        if parsed is None:
            unparsed.append(filename)
            continue
        genre, instrument, tags, bpm, key = parsed
        entries.append(index_entry(filename, genre, instrument, tags, bpm, key))

    if unparsed:
        print(f"Refusing to write the index: {len(unparsed)} file(s) this script "
              f"cannot name, starting with {unparsed[0]}")
        return 1

    # Serialise fully BEFORE opening the file: 'w' empties the target first, so a
    # failure half way through json.dump leaves a truncated index where a whole
    # one used to be.
    payload = json.dumps({"loops": entries}, indent=2)
    index_path = os.path.join(loops_dir, "loops_index.json")
    with open(index_path, "w", encoding="utf-8") as handle:
        handle.write(payload)
    print(f"Wrote {index_path} with {len(entries)} entries, every one placeholder: true")
    return 0


def generate_audio_loop(instrument, genre, key_name, bpm, duration_sec, sample_rate=44100):
    num_samples = int(duration_sec * sample_rate)
    buffer = [0.0] * num_samples
    
    root_midi, root_hz = KEY_ROOTS.get(key_name, (57, 220.0))
    is_minor = key_name.endswith("m")
    scale_type = "minor" if is_minor else "major"
    intervals = SCALE_INTERVALS[scale_type]
    
    rng = random.Random(hash(f"{instrument}_{genre}_{key_name}_{bpm}") & 0xFFFFFFFF)
    
    seconds_per_beat = 60.0 / bpm
    samples_per_beat = int(seconds_per_beat * sample_rate)
    samples_per_8th = samples_per_beat // 2
    samples_per_16th = samples_per_beat // 4
    
    if instrument == "Drums":
        for i in range(num_samples):
            t = i / float(sample_rate)
            beat_idx = (i // samples_per_beat) % 8
            sub_8th = (i // samples_per_8th) % 16
            sub_16th = (i // samples_per_16th) % 32
            
            pos_in_beat = (i % samples_per_beat) / float(sample_rate)
            pos_in_8th = (i % samples_per_8th) / float(sample_rate)
            pos_in_16th = (i % samples_per_16th) / float(sample_rate)
            
            val = 0.0
            
            # Kick drum on 1 and 3 (plus syncopated 16ths based on genre)
            kick_triggers = [0, 8, 14, 22] if genre in ["HipHop", "Funk"] else [0, 8, 12, 16, 24]
            if sub_16th in kick_triggers:
                if pos_in_16th < 0.25:
                    k_freq = 150.0 * math.exp(-30.0 * pos_in_16th) + 48.0
                    k_env = math.exp(-14.0 * pos_in_16th)
                    val += 0.65 * math.sin(2.0 * math.pi * k_freq * pos_in_16th) * k_env
                    if pos_in_16th < 0.004:
                        val += 0.3 * (rng.random() * 2.0 - 1.0)
                        
            # Snare drum on 2 and 4 (sub_16th 4 and 12, or 8 and 24)
            if sub_16th in [4, 12, 20, 28]:
                if pos_in_16th < 0.25:
                    s_body_env = math.exp(-22.0 * pos_in_16th)
                    s_noise_env = math.exp(-16.0 * pos_in_16th)
                    body = 0.45 * math.sin(2.0 * math.pi * 185.0 * pos_in_16th) * s_body_env
                    noise = 0.55 * (rng.random() * 2.0 - 1.0) * s_noise_env
                    val += body + noise
                    
            # Closed / Open Hi-Hat
            if sub_8th % 2 == 0: # 8th note
                if pos_in_8th < 0.06:
                    hh_env = math.exp(-45.0 * pos_in_8th)
                    val += 0.25 * (rng.random() * 2.0 - 1.0) * hh_env
            else: # offbeat 8th
                if pos_in_8th < 0.12:
                    open_hh_env = math.exp(-20.0 * pos_in_8th)
                    val += 0.22 * (rng.random() * 2.0 - 1.0) * open_hh_env
                    
            # Ghost notes / Percussion noise
            if sub_16th % 4 == 3:
                if pos_in_16th < 0.04:
                    val += 0.1 * (rng.random() * 2.0 - 1.0) * math.exp(-50.0 * pos_in_16th)
                    
            buffer[i] = val

    elif instrument == "Bass":
        # Bassline playing fundamental and octaves / scale tones
        bass_hz = root_hz / 2.0 if root_hz > 200.0 else root_hz
        if bass_hz > 150.0: bass_hz /= 2.0
        
        # Bass note sequence
        note_pattern = [0, 0, 7, 0, 3, 0, 5, 2] # scale degrees
        for i in range(num_samples):
            t = i / float(sample_rate)
            sub_8th = (i // samples_per_8th)
            pos_in_8th = (i % samples_per_8th) / float(sample_rate)
            
            deg = note_pattern[sub_8th % len(note_pattern)]
            semitones = intervals[deg % len(intervals)]
            freq = bass_hz * (2.0 ** (semitones / 12.0))
            
            env = math.exp(-4.0 * pos_in_8th)
            
            # Rich harmonics for bass tone
            val = 0.5 * math.sin(2.0 * math.pi * freq * t)
            val += 0.25 * math.sin(4.0 * math.pi * freq * t)
            val += 0.12 * math.sin(6.0 * math.pi * freq * t)
            val += 0.06 * math.sin(8.0 * math.pi * freq * t)
            # Add subtle sub-plucked noise transient
            if pos_in_8th < 0.005:
                val += 0.15 * (rng.random() * 2.0 - 1.0)
                
            buffer[i] = val * env

    else:
        # Pitched chordal / melodic instruments (Piano, Synth, Guitar, Pad, Organ, Brass)
        # We ensure fundamental pitch matches root_hz
        chord_degrees = [0, 2, 4] # triad root, 3rd, 5th
        for i in range(num_samples):
            t = i / float(sample_rate)
            sub_8th = (i // samples_per_8th)
            pos_in_8th = (i % samples_per_8th) / float(sample_rate)
            
            val = 0.0
            for chord_pos, deg in enumerate(chord_degrees):
                semitones = intervals[deg % len(intervals)]
                freq = root_hz * (2.0 ** (semitones / 12.0))
                
                # ADSR style envelope
                if instrument == "Pad":
                    env = 0.5 * (1.0 - math.cos(2.0 * math.pi * t / duration_sec))
                else:
                    env = math.exp(-3.0 * pos_in_8th)
                    
                # Harmonic synthesis per instrument
                if instrument == "Piano":
                    tone = 0.4 * math.sin(2.0 * math.pi * freq * t)
                    tone += 0.2 * math.sin(4.0 * math.pi * freq * t)
                    tone += 0.1 * math.sin(6.0 * math.pi * freq * t)
                    if pos_in_8th < 0.003: tone += 0.1 * (rng.random() * 2.0 - 1.0)
                elif instrument == "Guitar":
                    tone = 0.4 * math.sin(2.0 * math.pi * freq * t + 0.1 * math.sin(8.0 * math.pi * freq * t))
                    tone += 0.2 * math.sin(4.0 * math.pi * freq * t)
                    if pos_in_8th < 0.005: tone += 0.15 * (rng.random() * 2.0 - 1.0)
                elif instrument == "Organ":
                    tone = 0.3 * math.sin(2.0 * math.pi * freq * t)
                    tone += 0.3 * math.sin(4.0 * math.pi * freq * t)
                    tone += 0.2 * math.sin(6.0 * math.pi * freq * t)
                    # Leslie rotary tremolo
                    tone *= (1.0 + 0.2 * math.sin(2.0 * math.pi * 6.0 * t))
                elif instrument == "Brass":
                    tone = 0.35 * math.sin(2.0 * math.pi * freq * t)
                    tone += 0.25 * math.sin(4.0 * math.pi * freq * t)
                    tone += 0.18 * math.sin(6.0 * math.pi * freq * t)
                    tone += 0.12 * math.sin(8.0 * math.pi * freq * t)
                elif instrument == "Synth":
                    tone = 0.35 * math.sin(2.0 * math.pi * freq * t)
                    tone += 0.25 * math.sin(2.0 * math.pi * (freq * 1.003) * t) # detuned
                    tone += 0.15 * math.sin(4.0 * math.pi * freq * t)
                else: # Pad
                    tone = 0.3 * math.sin(2.0 * math.pi * freq * t)
                    tone += 0.15 * math.sin(4.0 * math.pi * freq * t)
                    
                val += tone * env
                
            buffer[i] = val
            
    # Normalize buffer to peak 0.70
    max_val = max(abs(v) for v in buffer)
    if max_val > 1e-6:
        scale = 0.70 / max_val
        buffer = [v * scale for v in buffer]
        
    return buffer

def write_wav(filepath, buffer, sample_rate=44100):
    with wave.open(filepath, 'w') as wav_file:
        wav_file.setnchannels(1) # Mono
        wav_file.setsampwidth(2) # 16-bit
        wav_file.setframerate(sample_rate)
        
        data = bytearray()
        for sample_val in buffer:
            int_val = int(max(-32767, min(32767, sample_val * 32767)))
            data.extend(struct.pack('<h', int_val))
            
        wav_file.writeframes(data)

def main():
    loops_dir = os.path.join("assets", "loops")
    os.makedirs(loops_dir, exist_ok=True)
    
    # 1. Clean out existing files in tests/fixtures/scratch_loops
    for item in os.listdir(loops_dir):
        item_path = os.path.join(loops_dir, item)
        if os.path.isfile(item_path):
            os.remove(item_path)
            
    loops_metadata = []
    provenance_data = provenance_header()

    loop_count = 0
    target_count = 128
    
    for g_idx, genre in enumerate(GENRES):
        for i_idx, (inst, tags) in enumerate(INSTRUMENTS):
            for b_idx, bpm in enumerate(BPMS):
                if loop_count >= target_count:
                    break
                key = KEYS[(g_idx + i_idx + b_idx) % len(KEYS)]
                key_filename = key.replace("#", "s")
                filename = f"{genre}_{inst}_{int(bpm)}BPM_{key_filename}.wav"
                filepath = os.path.join(loops_dir, filename)
                
                # Duration: 2 bars at specified BPM = (60/bpm) * 8 beats
                duration_sec = (60.0 / bpm) * 8.0
                
                audio_buffer = generate_audio_loop(inst, genre, key, bpm, duration_sec)
                write_wav(filepath, audio_buffer)
                
                loops_metadata.append(index_entry(filename, genre, inst, tags, bpm, key))
                
                provenance_data["loops"][filename] = provenance_entry(filename)

                loop_count += 1
            if loop_count >= target_count:
                break
        if loop_count >= target_count:
            break
            
    # Write loops_index.json
    # No blanket "license" or "placeholder" at the top. One field stamped over a
    # whole folder is how 128 generated files came to carry a licence nobody had
    # checked file by file.
    index_data = {"loops": loops_metadata}
    index_path = os.path.join(loops_dir, "loops_index.json")
    with open(index_path, 'w', encoding='utf-8') as f:
        json.dump(index_data, f, indent=2)
        
    # Write assets/PROVENANCE.json
    prov_path = os.path.join("assets", "PROVENANCE.json")
    with open(prov_path, 'w', encoding='utf-8') as f:
        json.dump(provenance_data, f, indent=2)
        
    print(f"Generated {len(loops_metadata)} synthesised placeholder loops in {loops_dir}")
    print(f"Wrote assets/PROVENANCE.json with {len(provenance_data['loops'])} entries")

if __name__ == "__main__":
    if "--provenance-only" in sys.argv:
        sys.exit(rewrite_provenance_only())
    if "--index-only" in sys.argv:
        sys.exit(rewrite_index_only())
    main()
