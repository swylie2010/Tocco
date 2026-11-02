"""
make_drum_kits.py -- builds Tocco's two synthesized drum kits from nothing.

F65 (2026-10-14). Sowily chose this over downloading a recorded pack: *"It's like
you'd be wittling them out of thin air. That could be unique thing to hear."*

Every sound here is computed: sine and square oscillators, seeded white noise,
simple filters and envelopes. No sample of any recording is used. The output is
two ordinary SFZ instruments that Tocco's normal sampler plays, so the drummer
reaches them by the same road as the recorded acoustic kit:

    assets/sounds/drum_kit_circuit/Tocco Circuit Kit.sfz      (electronic)
    assets/sounds/hand_percussion/Tocco Hand Percussion.sfz    (congas, bongos...)

Each drum gets three velocity layers (soft hits are darker as well as quieter,
the way a real drum behaves) and two round-robin variants (fresh noise, slight
detune) so a repeated hi-hat is not a machine-gun of one identical file.

The script is deterministic: the same version writes byte-identical files, so a
rebuild never quietly changes a song. Run:

    python tools/make_drum_kits.py            # write both kits + provenance
    python tools/make_drum_kits.py --check    # rebuild in memory, compare hashes
"""

import hashlib
import json
import os
import sys

import numpy as np
import soundfile as sf
from scipy.signal import butter, sosfilt

SR = 48000
TOOL_VERSION = "F65 (2026-10-14) drum synthesizer v1"
REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LAYERS = ((0, 55, 0.45, 0.55), (56, 89, 0.72, 0.8), (90, 127, 1.0, 1.0))  # lovel, hivel, gain, brightness


# --- building blocks ---------------------------------------------------------

def seconds(t):
    """Number of samples in t seconds."""
    return int(round(t * SR))


def time_axis(length):
    """Sample times in seconds for a sound `length` seconds long."""
    return np.arange(seconds(length)) / SR


def decay(t, tau):
    """Exponential fade: 1.0 at the hit, 1/e after tau seconds."""
    return np.exp(-t / tau)


def noise(n, seed):
    """Seeded white noise -- the same seed always gives the same hiss."""
    return np.random.default_rng(seed).uniform(-1.0, 1.0, n)


def band(x, lo, hi, order=2):
    """Keep only frequencies between lo and hi Hz (both clipped to legal range)."""
    hi = min(hi, SR / 2 * 0.95)
    sos = butter(order, [lo, hi], btype="bandpass", fs=SR, output="sos")
    return sosfilt(sos, x)


def highpass(x, f, order=2):
    """Remove everything below f Hz."""
    return sosfilt(butter(order, f, btype="highpass", fs=SR, output="sos"), x)


def lowpass(x, f, order=2):
    """Remove everything above f Hz."""
    return sosfilt(butter(order, min(f, SR / 2 * 0.95), btype="lowpass", fs=SR, output="sos"), x)


def sweep_sine(t, f_start, f_end, tau):
    """A sine whose pitch falls from f_start to f_end -- the 'thump' of a drum head."""
    freq = f_end + (f_start - f_end) * np.exp(-t / tau)
    return np.sin(2 * np.pi * np.cumsum(freq) / SR)


def metal(t, base, ratios, detune):
    """Clangy cymbal tone: square waves at non-harmonic ratios, like the 808's six oscillators."""
    out = np.zeros_like(t)
    for r in ratios:
        out += np.sign(np.sin(2 * np.pi * base * r * detune * t))
    return out / len(ratios)


def attack_ramp(x, ms=0.6):
    """A tiny fade-in so no sound starts with a click from a sudden jump."""
    n = min(len(x), max(1, seconds(ms / 1000)))
    x[:n] *= np.linspace(0.0, 1.0, n)
    return x


def tail_fade(x, ms=8.0):
    """A short fade-out so no sound ends with a click."""
    n = min(len(x), seconds(ms / 1000))
    x[-n:] *= np.linspace(1.0, 0.0, n)
    return x


# --- the electronic kit ------------------------------------------------------
# Each voice takes (variant, brightness): variant 0/1 is the round-robin copy,
# brightness 0.55..1.0 darkens soft hits.

def kick(v, b):
    t = time_axis(0.9)
    body = sweep_sine(t, 155 + 6 * v, 46, 0.045) * decay(t, 0.28)
    click = highpass(noise(len(t), 11 + v), 2500) * decay(t, 0.004) * 0.5 * b
    return body + click


def snare(v, b):
    t = time_axis(0.45)
    tone = (np.sin(2 * np.pi * 185 * t) + 0.6 * np.sin(2 * np.pi * 330 * t)) * decay(t, 0.06)
    hiss = band(noise(len(t), 21 + v), 1500, 4000 + 6000 * b) * decay(t, 0.13)
    return 0.55 * tone + 1.2 * hiss


def clap(v, b):
    t = time_axis(0.5)
    env = np.zeros_like(t)
    for start in (0.0, 0.011, 0.023):
        env += decay(np.clip(t - start, 0, None), 0.006) * (t >= start)
    env += 0.6 * decay(np.clip(t - 0.03, 0, None), 0.11) * (t >= 0.03)
    return band(noise(len(t), 31 + v), 900, 2200 + 2500 * b) * env * 1.6


def rim(v, b):
    t = time_axis(0.12)
    ping = np.sin(2 * np.pi * (1650 + 20 * v) * t) * decay(t, 0.012)
    tick = highpass(noise(len(t), 41 + v), 3000) * decay(t, 0.002)
    return ping + 0.4 * b * tick


def hat(length, tau, v, b, seed):
    t = time_axis(length)
    tone = metal(t, 205, (1.0, 1.4471, 1.6170, 1.9265, 2.5028, 2.6637), 1 + 0.003 * v)
    sizzle = noise(len(t), seed + v) * 0.5
    return highpass(band(tone + sizzle, 6000, 15000 + 4000 * b), 7000) * decay(t, tau) * 2.2


def closed_hat(v, b):
    return hat(0.18, 0.035, v, b, 51)


def open_hat(v, b):
    return hat(0.9, 0.32, v, b, 61)


def crash(v, b):
    t = time_axis(2.6)
    tone = metal(t, 310, (1.0, 1.342, 1.738, 2.13, 2.59, 3.07), 1 + 0.004 * v)
    wash = noise(len(t), 71 + v)
    return highpass(tone * 0.6 + wash, 3500) * decay(t, 0.9) * (0.7 + 0.3 * b) * 1.4


def ride(v, b):
    t = time_axis(1.8)
    bell = (np.sin(2 * np.pi * 2350 * t) + 0.5 * np.sin(2 * np.pi * 3520 * t)) * decay(t, 0.35)
    tone = highpass(metal(t, 410, (1.0, 1.52, 2.03, 2.71), 1 + 0.002 * v), 5000) * decay(t, 0.7)
    return 0.35 * bell + 0.9 * tone


def tom(freq):
    def voice(v, b):
        t = time_axis(0.8)
        body = sweep_sine(t, freq * 1.6, freq * (1 + 0.01 * v), 0.05) * decay(t, 0.22)
        return body + band(noise(len(t), 81 + v), 300, 2500) * decay(t, 0.01) * 0.3 * b
    return voice


# (name, voice, peak level). Levels balance the kit the way a drummer's hands do:
# the kick and snare lead, cymbals sit underneath. All one peak made a hi-hat as
# loud as the kick.
CIRCUIT = {
    36: ("Kick", kick, 0.89), 37: ("Rim", rim, 0.55), 38: ("Snare", snare, 0.8), 39: ("Clap", clap, 0.7),
    41: ("Low Tom", tom(82), 0.75), 42: ("Closed Hat", closed_hat, 0.42), 45: ("Mid Tom", tom(118), 0.72),
    46: ("Open Hat", open_hat, 0.42), 48: ("High Tom", tom(165), 0.7), 49: ("Crash", crash, 0.5),
    51: ("Ride", ride, 0.42),
}


# --- hand percussion ---------------------------------------------------------

def membrane(freq, tau, slap=0.0):
    """A hand drum: a skin rings at a few non-harmonic modes, struck by a palm."""
    def voice(v, b):
        t = time_axis(0.7)
        f = freq * (1 + 0.006 * v)
        tone = np.zeros_like(t)
        for ratio, amp in ((1.0, 1.0), (1.59, 0.45 * b), (2.14, 0.25 * b), (2.65, 0.12 * b)):
            tone += amp * np.sin(2 * np.pi * f * ratio * t * (1 + 0.04 * decay(t, 0.02)))
        hand = band(noise(len(t), 91 + v + int(freq)), 400, 3000 + 3000 * slap) * decay(t, 0.006)
        return tone * decay(t, tau) + hand * (0.35 + slap)
    return voice


def clave(v, b):
    t = time_axis(0.25)
    return (np.sin(2 * np.pi * (2480 + 15 * v) * t) + 0.2 * b * np.sin(2 * np.pi * 5100 * t)) * decay(t, 0.035)


def shaker(v, b):
    t = time_axis(0.22)
    env = np.minimum(t / 0.035, 1.0) * decay(np.clip(t - 0.035, 0, None), 0.04)
    return band(noise(len(t), 101 + v), 4500, 9000 + 5000 * b) * env * 2.5


def tambourine(v, b):
    t = time_axis(0.6)
    jingle = metal(t, 520, (1.0, 1.33, 1.71, 2.29, 3.01), 1 + 0.004 * v)
    return highpass(jingle * 0.5 + noise(len(t), 111 + v) * 0.4, 5000) * decay(t, 0.13) * 2.0


def cowbell(v, b):
    t = time_axis(0.5)
    tone = np.sign(np.sin(2 * np.pi * 562 * t)) + np.sign(np.sin(2 * np.pi * 845 * t))
    return band(tone, 400, 3000 + 2000 * b) * decay(t, 0.09) * 0.8


HAND = {
    54: ("Tambourine", tambourine, 0.4), 56: ("Cowbell", cowbell, 0.5),
    60: ("High Bongo", membrane(390, 0.09), 0.7), 61: ("Low Bongo", membrane(285, 0.11), 0.72),
    62: ("Muted High Conga", membrane(260, 0.035, slap=0.5), 0.75), 63: ("Open High Conga", membrane(250, 0.16), 0.8),
    64: ("Low Conga", membrane(178, 0.2), 0.85), 70: ("Shaker", shaker, 0.38), 75: ("Clave", clave, 0.55),
}


# --- rendering and writing ---------------------------------------------------

def finish(x, level, gain):
    """Normalise to the drum's own peak level, apply the velocity layer's gain, de-click both ends."""
    x = np.asarray(x, dtype=np.float64)
    peak = np.max(np.abs(x)) or 1.0
    return tail_fade(attack_ramp(x / peak * level * gain))


def file_name(key, name, layer, variant):
    return f"{key:03d}_{name.replace(' ', '')}_v{layer + 1}_rr{variant + 1}.wav"


def render_kit(voices):
    """Every file of a kit, as {relative path: float samples}."""
    files = {}
    for key, (name, voice, level) in voices.items():
        for li, (_, _, gain, bright) in enumerate(LAYERS):
            for v in (0, 1):
                files["samples/" + file_name(key, name, li, v)] = finish(voice(v, bright), level, gain)
    return files


def sfz_text(title, voices):
    """The SFZ instrument: one group per drum and velocity layer, two round-robin regions."""
    lines = [f"//+ Name: {title}", f"//+ Generator: {TOOL_VERSION}", "", "<global>", " ampeg_release=0.08", " loop_mode=one_shot", ""]
    for key, (name, _, _) in voices.items():
        lines.append(f"// {name}")
        for li, (lo, hi, _, _) in enumerate(LAYERS):
            lines += ["<group>", f" key={key}", f" lovel={lo} hivel={hi}"]
            for v in (0, 1):
                lines += ["<region>", f" lorand={v * 0.5} hirand={0.5 + v * 0.5}", f" sample={'samples/' + file_name(key, name, li, v)}"]
        lines.append("")
    return "\n".join(lines)


def wav_bytes(samples):
    """The exact bytes a 24-bit mono WAV of these samples would have (for hashing and --check)."""
    import io
    buf = io.BytesIO()
    sf.write(buf, samples.astype(np.float32), SR, subtype="PCM_24", format="WAV")
    return buf.getvalue()


KITS = (("drum_kit_circuit", "Tocco Circuit Kit", CIRCUIT, "electronic drum kit"),
        ("hand_percussion", "Tocco Hand Percussion", HAND, "hand percussion"))


def provenance_entry(data, role, sound_set):
    return {"generator": "tool", "generated": True, "synthesised": True, "tool": "tools/make_drum_kits.py",
            "tool_version": TOOL_VERSION,
            "source": "Synthesised in this repository by tools/make_drum_kits.py. No performance was recorded and no performer is credited.",
            "license": "CC0-1.0", "url": "https://github.com/swylie2010/Tocco", "date_retrieved": "2026-10-14",
            "sha256": hashlib.sha256(data).hexdigest(), "bytes": len(data), "musical_role": role,
            "sound_set": sound_set, "creator": "Tocco (generated)", "pitch": "unpitched"}


def build():
    """{repo-relative path: bytes} for every file both kits consist of, plus provenance entries."""
    out, prov = {}, {}
    for folder, title, voices, role in KITS:
        for rel, samples in render_kit(voices).items():
            data = wav_bytes(samples)
            out[f"assets/sounds/{folder}/{rel}"] = data
            prov[f"{folder}/{rel}"] = provenance_entry(data, role, folder)
        out[f"assets/sounds/{folder}/{title}.sfz"] = sfz_text(title, voices).encode("utf-8")
    return out, prov


def write_all(files, prov):
    for rel, data in files.items():
        path = os.path.join(REPO, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path + ".tmp", "wb") as handle:   # never a bare truncating write
            handle.write(data)
        os.replace(path + ".tmp", path)
    prov_path = os.path.join(REPO, "assets", "PROVENANCE.json")
    with open(prov_path, encoding="utf-8") as handle:
        record = json.load(handle)
    record["sounds"].update(prov)
    with open(prov_path + ".tmp", "w", encoding="utf-8") as handle:
        json.dump(record, handle, indent=2, ensure_ascii=False)
        handle.write("\n")
    os.replace(prov_path + ".tmp", prov_path)


def same_on_disk(rel, data):
    """True when the file on disk holds these bytes. SFZ is text, and git may check
    it out with Windows line endings -- that is the same instrument, not a change."""
    path = os.path.join(REPO, rel)
    if not os.path.exists(path):
        return False
    with open(path, "rb") as handle:
        disk = handle.read()
    if rel.endswith(".sfz"):
        return disk.replace(b"\r\n", b"\n") == data.replace(b"\r\n", b"\n")
    return disk == data


def check(files):
    """Exit 1 if any file on disk differs from what this version would write."""
    bad = [rel for rel, data in files.items() if not same_on_disk(rel, data)]
    for rel in bad:
        print(f"[make_drum_kits] differs from a fresh build: {rel}")
    return 1 if bad else 0


if __name__ == "__main__":
    built, provenance = build()
    if "--check" in sys.argv:
        sys.exit(check(built))
    write_all(built, provenance)
    print(f"[make_drum_kits] wrote {len(built)} files ({sum(len(d) for d in built.values()) // 1024} KB)")
