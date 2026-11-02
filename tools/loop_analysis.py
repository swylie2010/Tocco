#!/usr/bin/env python3
"""
loop_analysis.py -- F31c sitting 1. The detector that measures what "played" means.

WHY THIS EXISTS
---------------
Three rounds shipped 128 additive sine stacks as a loop library, and three rounds
of gate did not notice. The gate this replaces did not compute spectral flatness
at all; it estimated it from the zero-crossing rate:

    zcr = crossings / len(samples)
    flatness_est = min(1.0, zcr * 2.0)

For a pure tone of frequency f at sample rate sr, zcr = 2f/sr, so that estimate is
4f/sr -- a linear function of PITCH and nothing else. Production flagged a file
below 0.01, which solves to f = 110.25 Hz. The gate could see round 26's 110 Hz
sine and no other synthesised file in existence. Rock_Guitar_100BPM_E.wav, a stack
of exact octaves and fifths, scored 0.0313 and passed.

So this module measures SIX independent quantities from the actual signal, on the
principle that any single one of them can be defeated by an adder of noise but all
of them cannot be defeated at once without recording something:

  1. spectral flatness      -- FFT-based, geometric mean over arithmetic mean of
                               the power spectrum, median across windowed frames.
  2. noise fraction         -- the share of frame energy that does NOT lie on the
                               detected partial peaks: the spec's harmonic-to-noise
                               ratio taken globally.
  3. harmonic prominence    -- the same idea taken LOCALLY: how far each partial
                               stands above its own skirt, in dB, median over the
                               strongest partials. LOWER is more like a recording.
  4. inharmonicity          -- how far the measured partials sit from the ideal
                               integer series built on the best-fit fundamental, in
                               cents. A synthesised stack is built FROM that series
                               and scores near zero.
  5. attack time            -- the envelope's 10%-to-90% rise at each onset, median
                               in milliseconds.
  6. high-band roll-off     -- how far the top octave sits below the presence band,
                               in dB. A stack has nothing above its partials but the
                               quantisation floor, so its spectrum goes flat.

TWO OF THE SIX DECIDE, AND THE FILE SAYS WHICH
----------------------------------------------
Only harmonic prominence and inharmonicity separated the two populations of the
sitting-1 corpus. The other four are measured and reported on every file, because
a verdict a person can check is worth more than a verdict they must trust -- but
they carry no threshold and no vote, because a threshold placed inside an overlap
is a coin toss wearing a number and this project has shipped three of those. The
measured numbers, and the gap or overlap each one showed, are in
docs/superpowers/specs/notes/2026-09-02-f31c-sitting1-notes.md.

A file is called PLAYED only when EVERY voting axis passes. A majority vote is
defeated by gaming the majority; this asks an adder of noise to defeat all of them
at once.

THRESHOLDS LIVE IN ONE FILE
---------------------------
assets/loop_detector_thresholds.json, read here and by
src/engine/LoopContentDetector.cpp. Nothing in this module hardcodes a threshold.
The old gate disagreed with ITSELF -- 0.01 in production and 0.05 in its self-test,
same units, same file -- which is the specific defect that rule forbids.

A FILE THAT CANNOT BE CLASSIFIED IS A FAILURE
---------------------------------------------
Unreadable, too short to window, or silent returns verdict "unclassifiable" with a
reason. The gate treats that as a refusal. The old analyser returned
(-120.0, 0.0, True) for anything it could not unpack, and a flatness of 0.0 would
have been flagged only by the accident of falling through the same branch.

USAGE
-----
    python tools/loop_analysis.py FILE...            # one line per file
    python tools/loop_analysis.py --json FILE...     # machine-readable
    python tools/loop_analysis.py --corpus DIR       # DIR/labels.json, scored
"""

from __future__ import annotations

import argparse
import json
import math
import os
import struct
import sys

import numpy as np

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
THRESHOLDS_PATH = os.path.join(REPO_ROOT, "assets", "loop_detector_thresholds.json")

PLAYED = "played"
SYNTHESISED = "synthesised"
UNCLASSIFIABLE = "unclassifiable"

AXIS_NAMES = ("spectral_flatness", "noise_fraction", "harmonic_prominence_db",
              "inharmonicity_cents", "attack_ms", "high_band_rolloff_db")


# --- thresholds ---------------------------------------------------------------


def load_thresholds(path: str = THRESHOLDS_PATH) -> dict:
    """The one declared source of every number this detector compares against.

    Raises rather than defaulting. A detector that silently falls back to
    built-in numbers when its threshold file is missing is a second definition of
    the thresholds, which is the thing the single-source rule forbids.
    """
    with open(path, "r", encoding="utf-8") as handle:
        doc = json.load(handle)
    required = ("verdict_axes", "analysis")
    missing = [key for key in required if key not in doc]
    if missing:
        raise ValueError(f"{path}: missing threshold key(s): {missing}")
    return doc


# --- reading audio ------------------------------------------------------------


class AudioReadError(Exception):
    pass


def _parse_fmt(chunk: bytes):
    """Returns (format_tag, channels, sample_rate, bits_per_sample).

    Written by hand rather than with the wave module because that module refuses
    WAVE_FORMAT_EXTENSIBLE outright and reports IEEE float as a 4-byte integer,
    and the file this gate exists to catch could arrive as either.
    """
    if len(chunk) < 16:
        raise AudioReadError("fmt chunk shorter than 16 bytes")
    fmt_tag, channels, sample_rate, _byte_rate, _align, bits = struct.unpack("<HHIIHH", chunk[:16])
    if fmt_tag == 0xFFFE:
        if len(chunk) < 40:
            raise AudioReadError("WAVE_FORMAT_EXTENSIBLE without a SubFormat GUID")
        fmt_tag = struct.unpack("<H", chunk[24:26])[0]
    return fmt_tag, channels, sample_rate, bits


def read_wav_mono(path: str):
    """Reads a RIFF/WAVE file and returns (mono float64 in [-1, 1], sample rate).

    Channels are averaged rather than dropped: a stereo file whose content sits
    only in the right channel is still content, and taking channel 0 alone would
    have called it silent.
    """
    try:
        with open(path, "rb") as handle:
            raw = handle.read()
    except OSError as exc:
        raise AudioReadError(f"cannot open: {exc}") from exc

    if len(raw) < 12 or raw[:4] != b"RIFF" or raw[8:12] != b"WAVE":
        raise AudioReadError("not a RIFF/WAVE file")

    fmt = None
    data = None
    pos = 12
    while pos + 8 <= len(raw):
        cid = raw[pos:pos + 4]
        size = struct.unpack("<I", raw[pos + 4:pos + 8])[0]
        body = raw[pos + 8:pos + 8 + size]
        if cid == b"fmt ":
            fmt = body
        elif cid == b"data":
            data = body
        pos += 8 + size + (size & 1)

    if fmt is None:
        raise AudioReadError("no fmt chunk")
    if data is None:
        raise AudioReadError("no data chunk")

    fmt_tag, channels, sample_rate, bits = _parse_fmt(fmt)
    if channels < 1:
        raise AudioReadError("fmt chunk declares zero channels")
    if sample_rate <= 0:
        raise AudioReadError("fmt chunk declares a sample rate of zero")

    if fmt_tag == 1 and bits == 16:
        samples = np.frombuffer(data[:len(data) // 2 * 2], dtype="<i2").astype(np.float64) / 32768.0
    elif fmt_tag == 1 and bits == 24:
        usable = len(data) // 3 * 3
        trio = np.frombuffer(data[:usable], dtype=np.uint8).reshape(-1, 3).astype(np.int32)
        packed = trio[:, 0] | (trio[:, 1] << 8) | (trio[:, 2] << 16)
        packed = np.where(packed & 0x800000, packed - 0x1000000, packed)
        samples = packed.astype(np.float64) / 8388608.0
    elif fmt_tag == 1 and bits == 32:
        samples = np.frombuffer(data[:len(data) // 4 * 4], dtype="<i4").astype(np.float64) / 2147483648.0
    elif fmt_tag == 1 and bits == 8:
        samples = (np.frombuffer(data, dtype=np.uint8).astype(np.float64) - 128.0) / 128.0
    elif fmt_tag == 3 and bits == 32:
        samples = np.frombuffer(data[:len(data) // 4 * 4], dtype="<f4").astype(np.float64)
    elif fmt_tag == 3 and bits == 64:
        samples = np.frombuffer(data[:len(data) // 8 * 8], dtype="<f8").astype(np.float64)
    else:
        raise AudioReadError(f"unsupported format tag {fmt_tag} at {bits} bits")

    usable = len(samples) // channels * channels
    if usable == 0:
        raise AudioReadError("data chunk holds no whole frames")
    mono = samples[:usable].reshape(-1, channels).mean(axis=1)
    return mono, sample_rate


# --- the four measurements ----------------------------------------------------


def spectral_flatness(mono, sample_rate, cfg):
    """Median Wiener entropy over Hann-windowed frames. Returns (value, frames).

    Geometric mean over arithmetic mean of the power spectrum, restricted to the
    audible band so a DC offset and the anti-alias roll-off cannot move it. Median
    rather than mean because one loud transient frame should not decide what the
    whole file is.
    """
    size = int(cfg["frame_size"])
    hop = int(cfg["hop_size"])
    if len(mono) < size:
        return float("nan"), 0

    lo = int(math.floor(cfg["band_low_hz"] * size / sample_rate))
    hi = int(math.ceil(min(cfg["band_high_hz"], sample_rate * 0.45) * size / sample_rate))
    lo = max(lo, 1)
    hi = min(hi, size // 2)
    if hi - lo < 8:
        return float("nan"), 0

    window = np.hanning(size)
    floor = float(cfg["power_floor"])
    values = []
    for start in range(0, len(mono) - size + 1, hop):
        frame = mono[start:start + size] * window
        if float(np.max(np.abs(frame))) < float(cfg["frame_silence_peak"]):
            continue
        power = np.abs(np.fft.rfft(frame)) ** 2
        band = power[lo:hi] + floor
        values.append(float(np.exp(np.mean(np.log(band))) / np.mean(band)))
    if not values:
        return float("nan"), 0
    return float(np.median(values)), len(values)


def loudest_spectrum(mono, cfg):
    """The power spectrum of the highest-energy frame, or None if none qualifies."""
    size = int(cfg["frame_size"])
    hop = int(cfg["hop_size"])
    if len(mono) < size:
        return None
    window = np.hanning(size)
    best = None
    best_energy = -1.0
    for start in range(0, len(mono) - size + 1, hop):
        frame = mono[start:start + size] * window
        energy = float(np.sum(frame * frame))
        if energy > best_energy:
            best_energy = energy
            best = frame
    if best is None or best_energy <= 0.0:
        return None
    return np.abs(np.fft.rfft(best)) ** 2


def peak_bins(power, cfg, floor_db=None):
    """Local maxima no more than floor_db below the loudest bin.

    Defaults to the wide `peak_floor_db` used for the energy split. The partial
    fit passes the much stricter `partial_floor_db` instead: a peak 60 dB down is
    part of the noise floor, and counting the noise floor's local maxima as
    partials is what made the most obviously synthetic file in the pack measure
    as the most inharmonic.
    """
    if len(power) < 3:
        return np.empty(0, dtype=int)
    interior = power[1:-1]
    rising = interior > power[:-2]
    falling = interior > power[2:]
    idx = np.nonzero(rising & falling)[0] + 1
    if idx.size == 0:
        return idx
    limit = float(cfg["peak_floor_db"]) if floor_db is None else float(floor_db)
    cutoff = float(np.max(power)) * (10.0 ** (limit / 10.0))
    return idx[power[idx] >= cutoff]


def refine_peak_hz(power, index, bin_hz):
    """Sub-bin peak frequency by parabolic interpolation on the log magnitude.

    Without this, a partial is only located to +/- half a bin -- +/- 1.35 Hz at
    a 16384-point frame and 44.1 kHz, which is +/- 9 cents at 250 Hz. An
    inharmonicity threshold in cents cannot be finer than its own frequency
    resolution, and 9 cents of measurement noise is the same size as the effect.
    """
    if index <= 0 or index >= len(power) - 1:
        return index * bin_hz
    a, b, c = (math.log(max(power[index + off], 1e-30)) for off in (-1, 0, 1))
    denominator = a - 2.0 * b + c
    if abs(denominator) < 1e-30:
        return index * bin_hz
    offset = 0.5 * (a - c) / denominator
    if not -1.0 < offset < 1.0:
        return index * bin_hz
    return (index + offset) * bin_hz


def noise_fraction(power, cfg):
    """The share of band energy that does not lie on a detected partial peak.

    Reported as a fraction rather than a harmonic-to-noise ratio in dB so the
    direction never has to be remembered: higher is more like a recording, for
    every one of this detector's four numbers.
    """
    if power is None:
        return float("nan")
    total = float(np.sum(power[1:]))
    if total <= 0.0:
        return float("nan")
    peaks = peak_bins(power, cfg, cfg["partial_floor_db"])
    if peaks.size == 0:
        return 1.0
    width = int(cfg["peak_band_bins"])
    mask = np.zeros(len(power), dtype=bool)
    for bin_index in peaks:
        mask[max(1, bin_index - width):min(len(power), bin_index + width + 1)] = True
    harmonic = float(np.sum(power[mask]))
    return max(0.0, min(1.0, 1.0 - harmonic / total))


def inharmonicity_cents(power, sample_rate, cfg):
    """RMS deviation of the partials from the best-fitting integer series, in cents.

    The fundamental is SEARCHED for rather than assumed. Rock_Guitar_100BPM_E.wav
    has its lowest partial at 164 Hz with energy at 1.5 times that, which looks
    wildly inharmonic against a 164 Hz fundamental and perfectly harmonic against
    82 Hz. Taking the lowest peak as f0 would therefore have scored the most
    obviously synthetic file in the pack as the most organic. Each candidate f0 is
    the lowest partial divided by a small integer, and the one that explains the
    partials best wins -- which is the honest reading of "the ideal integer series
    built on the detected fundamental".
    """
    if power is None:
        return float("nan")
    peaks = peak_bins(power, cfg, cfg["partial_floor_db"])
    if peaks.size == 0:
        return float("nan")

    bin_hz = sample_rate / float(int(cfg["frame_size"]))
    amplitudes = np.sqrt(power[peaks])
    order = np.argsort(-amplitudes)[:int(cfg["max_partials"])]
    peaks = peaks[order]
    freqs = np.array([refine_peak_hz(power, int(i), bin_hz) for i in peaks])
    freqs = freqs[freqs >= float(cfg["band_low_hz"])]

    # One or two partials is not a measurement failure: a lone sinusoid lies
    # exactly on the series it is the whole of, which is 0 cents of deviation and
    # the most synthetic answer there is. Returning NaN here made every pure tone
    # in the corpus "unclassifiable" -- the exact file the previous gate existed
    # to catch, refused by the new one for want of a second partial.
    if freqs.size < int(cfg["min_partials"]):
        return 0.0

    max_harmonic = int(cfg["max_harmonic_number"])
    lowest = float(np.min(freqs))
    best = float("nan")
    for divisor in range(1, int(cfg["fundamental_search_divisors"]) + 1):
        f0 = lowest / divisor
        if f0 <= 0.0:
            break
        numbers = np.clip(np.round(freqs / f0), 1, max_harmonic)
        deviation = 1200.0 * np.log2(freqs / (numbers * f0))
        # Unweighted. Amplitude weighting let the fundamental -- which sits on the
        # series by construction, at 0 cents -- drown out the upper partials, where
        # a real instrument's inharmonicity actually lives: it scored a recorded
        # piano at 4.4 cents and a synthesised stack at 2.8.
        score = float(np.sqrt(np.mean(deviation ** 2)))
        if math.isnan(best) or score < best:
            best = score
    return best


def harmonic_prominence_db(power, sample_rate, cfg):
    """How far the partials stand above their own local skirt, in dB. LOWER = a recording.

    The spec's harmonic-to-noise axis, measured locally. Measured globally -- the
    share of total energy off the peaks, which is noise_fraction below and is still
    reported -- it does not separate the populations, because total energy is
    dominated by whichever partials are loudest, whatever made them: a recorded
    piano scored 0.0028 and a synthesised stack 0.1499, the wrong way round.

    Locally it separates by more than 60 dB. A synthesised sinusoid stands on
    nothing: the bins either side of it hold only the quantisation floor, so the
    partial towers 107 to 124 dB over its neighbourhood. An instrument recorded in
    a room stands on the skirt of its own bow, breath, hammer and reverb, and never
    cleared 47 dB anywhere in the sitting-1 corpus.
    """
    if power is None:
        return float("nan")
    peaks = peak_bins(power, cfg, cfg["partial_floor_db"])
    if peaks.size == 0:
        return float("nan")

    bin_hz = sample_rate / float(int(cfg["frame_size"]))
    peaks = peaks[np.argsort(-power[peaks])][:int(cfg["prominence_partials"])]
    half = max(1, int(round(float(cfg["skirt_half_width_hz"]) / bin_hz)))
    guard = int(cfg["skirt_guard_bins"])

    values = []
    for index in peaks:
        low, high = max(1, index - half), min(len(power), index + half + 1)
        skirt = np.concatenate([power[low:max(low, index - guard)],
                                power[min(high, index + guard + 1):high]])
        if skirt.size < int(cfg["skirt_min_bins"]):
            continue
        floor = max(float(np.median(skirt)), 1e-30)
        values.append(10.0 * math.log10(max(float(power[index]), 1e-30) / floor))
    if not values:
        return float("nan")
    return float(np.median(values))


def high_band_rolloff_db(power, sample_rate, cfg):
    """How far the top octave sits below the presence band, in dB. Higher = a recording.

    The fifth measurement, and the only one that separated the two populations
    cleanly on the sitting-1 corpus. It exists because the four the spec named did
    not, and the honest thing to do about that was to say so and measure the
    difference that is actually there rather than place a threshold inside an
    overlap. See the sitting notes for the numbers.

    What it reads: a synthesised additive stack has NOTHING above its handful of
    partials except the quantisation floor, so its spectrum goes flat -- the top
    octave sits at the same level as the presence band, a roll-off near 0 dB.
    An instrument recorded in a room keeps going down: string noise, breath, hiss
    and reverb all decay with frequency, and the top octave lands tens of dB below.
    """
    if power is None:
        return float("nan")
    normalised = power / float(np.max(power))
    bin_hz = sample_rate / float(int(cfg["frame_size"]))
    freqs = np.arange(len(normalised)) * bin_hz
    nyquist_limit = sample_rate * 0.45

    def band_median_db(low, high):
        high = min(high, nyquist_limit)
        if high <= low:
            return float("nan")
        mask = (freqs >= low) & (freqs < high)
        if not mask.any():
            return float("nan")
        return 10.0 * math.log10(max(float(np.median(normalised[mask])), 1e-30))

    reference = band_median_db(float(cfg["rolloff_reference_low_hz"]), float(cfg["rolloff_reference_high_hz"]))
    top = band_median_db(float(cfg["rolloff_top_low_hz"]), float(cfg["rolloff_top_high_hz"]))
    if math.isnan(reference) or math.isnan(top):
        return float("nan")
    return reference - top


def attack_ms(mono, sample_rate, cfg):
    """Median 10%-to-90% envelope rise across detected onsets, in milliseconds.

    A generated tone reaches full amplitude on the sample it starts. A struck,
    bowed, blown or plucked instrument takes time, and so does the room it was
    recorded in.
    """
    hop = max(1, int(round(sample_rate * float(cfg["envelope_hop_ms"]) / 1000.0)))
    frames = len(mono) // hop
    if frames < int(cfg["min_envelope_frames"]):
        return float("nan")
    env = np.sqrt(np.mean(np.square(mono[:frames * hop].reshape(frames, hop)), axis=1))
    peak = float(np.max(env))
    if peak <= 0.0:
        return float("nan")

    # Onsets are the rises in the envelope, not the crossings of a level: a note
    # struck while the previous one is still ringing never crosses back under a
    # fixed floor, and a first pass that armed on one found the second note of a
    # bar and nothing after it.
    rise = np.diff(env, prepend=env[0])
    threshold = float(np.max(rise)) * float(cfg["onset_rise_fraction"])
    if threshold <= 0.0:
        return float("nan")
    spacing = max(1, int(round(float(cfg["onset_min_spacing_ms"]) / float(cfg["envelope_hop_ms"]))))
    onsets = []
    last = -spacing
    for i in range(1, frames):
        if rise[i] >= threshold and i - last >= spacing:
            onsets.append(i)
            last = i
    if not onsets:
        return float("nan")

    window = int(cfg["attack_window_frames"])
    times = []
    for onset in onsets:
        # Walk back to where this rise began, so the 10% point is measured from
        # the foot of the attack and not from the middle of it.
        start = onset
        while start > 0 and env[start - 1] < env[start] and onset - start < window:
            start -= 1
        end = min(frames, onset + window)
        segment = env[start:end]
        if segment.size < 3:
            continue
        base = float(segment[0])
        local_peak = float(np.max(segment))
        span_level = local_peak - base
        if span_level <= 0.0:
            continue
        low, high = base + 0.1 * span_level, base + 0.9 * span_level
        above_low = np.nonzero(segment >= low)[0]
        above_high = np.nonzero(segment >= high)[0]
        if above_low.size == 0 or above_high.size == 0:
            continue
        span = int(above_high[0]) - int(above_low[0])
        if span < 0:
            continue
        times.append(span * hop * 1000.0 / sample_rate)
    if not times:
        return float("nan")
    return float(np.median(times))


# --- the verdict --------------------------------------------------------------


class LoopAnalysis:
    """One file's four numbers, the axes they satisfy, and the verdict."""

    def __init__(self, path, verdict, reason="", metrics=None, axes=None, played_axes=0):
        self.path = path
        self.verdict = verdict
        self.reason = reason
        self.metrics = metrics or {}
        self.axes = axes or {}
        self.played_axes = played_axes

    def to_dict(self):
        return {
            "file": os.path.basename(self.path),
            "verdict": self.verdict,
            "reason": self.reason,
            "metrics": self.metrics,
            "axes": self.axes,
            "played_axes": self.played_axes,
        }

    def line(self):
        if self.verdict == UNCLASSIFIABLE:
            return f"{os.path.basename(self.path):<52} {UNCLASSIFIABLE:<14} {self.reason}"
        m = self.metrics
        return (f"{os.path.basename(self.path):<46} {self.verdict:<13} "
                f"flat {m['spectral_flatness']:.1e} noise {m['noise_fraction']:.4f} "
                f"prom {m['harmonic_prominence_db']:6.1f}dB inh {m['inharmonicity_cents']:8.2f}c "
                f"atk {m['attack_ms']:6.2f}ms roll {m['high_band_rolloff_db']:6.1f}dB")


def analyse(path, thresholds=None):
    """Measures one file and returns a verdict. Never raises for a bad file."""
    th = thresholds if thresholds is not None else load_thresholds()
    cfg = th["analysis"]

    try:
        mono, sample_rate = read_wav_mono(path)
    except AudioReadError as exc:
        return LoopAnalysis(path, UNCLASSIFIABLE, f"unreadable: {exc}")

    seconds = len(mono) / float(sample_rate)
    if seconds < float(cfg["min_seconds"]):
        return LoopAnalysis(path, UNCLASSIFIABLE,
                            f"too short to window: {seconds:.3f}s < {cfg['min_seconds']}s")

    peak = float(np.max(np.abs(mono))) if mono.size else 0.0
    if peak < float(cfg["silence_peak"]):
        return LoopAnalysis(path, UNCLASSIFIABLE, f"silent: peak {peak:.8f}")

    flatness, frames = spectral_flatness(mono, sample_rate, cfg)
    power = loudest_spectrum(mono, cfg)
    noise = noise_fraction(power, cfg)
    prominence = harmonic_prominence_db(power, sample_rate, cfg)
    inharm = inharmonicity_cents(power, sample_rate, cfg)
    attack = attack_ms(mono, sample_rate, cfg)
    rolloff = high_band_rolloff_db(power, sample_rate, cfg)

    metrics = {
        "spectral_flatness": flatness,
        "noise_fraction": noise,
        "harmonic_prominence_db": prominence,
        "inharmonicity_cents": inharm,
        "attack_ms": attack,
        "high_band_rolloff_db": rolloff,
        "peak": peak,
        "seconds": seconds,
        "sample_rate": sample_rate,
        "frames_analysed": frames,
    }

    unmeasured = [name for name in AXIS_NAMES if math.isnan(metrics[name])]
    if unmeasured:
        return LoopAnalysis(path, UNCLASSIFIABLE,
                            "could not measure: " + ", ".join(unmeasured), metrics)

    # Only the axes the corpus showed a gap on decide the verdict. The rest are
    # measured and reported so a human can dispute the call, but a threshold
    # placed inside an overlap is a coin toss wearing a number, and this project
    # has shipped three of those.
    minimums = th.get("minimums", {})
    maximums = th.get("maximums", {})
    axes = {}
    for name in th["verdict_axes"]:
        if name in minimums:
            axes[name] = metrics[name] >= float(minimums[name])
        else:
            axes[name] = metrics[name] <= float(maximums[name])
    played_axes = sum(1 for satisfied in axes.values() if satisfied)

    # EVERY voting axis must agree before a file is called played. The spec's
    # reason for measuring several quantities is that any one of them can be
    # gamed by an adder of noise -- and a majority vote is gamed by gaming the
    # majority, while this rule requires defeating all of them at once. It also
    # errs the safe way for a gate: the cost of wrongly refusing a real recording
    # is a sentence in the notes, and the cost of wrongly accepting a sine stack
    # is three rounds of this project's history.
    verdict = PLAYED if played_axes == len(axes) else SYNTHESISED
    reason = "" if verdict == PLAYED else (
        "fails " + ", ".join(name for name, ok in axes.items() if not ok))
    return LoopAnalysis(path, verdict, reason, metrics, axes, played_axes)


# --- corpus scoring -----------------------------------------------------------


def score_corpus(directory, thresholds=None):
    """Runs the detector over a labelled corpus. Returns (wrong_count, rows).

    Expected values come from labels.json, written when the corpus was built.
    They are never taken from what the detector returns.
    """
    th = thresholds if thresholds is not None else load_thresholds()
    with open(os.path.join(directory, "labels.json"), "r", encoding="utf-8") as handle:
        labels = json.load(handle)["files"]

    rows = []
    wrong = 0
    for entry in labels:
        path = os.path.join(directory, entry["file"])
        result = analyse(path, th)
        correct = result.verdict == entry["label"]
        if not correct:
            wrong += 1
        row = result.to_dict()
        row["expected"] = entry["label"]
        row["description"] = entry.get("description", "")
        row["correct"] = correct
        rows.append(row)
    return wrong, rows


def main(argv):
    parser = argparse.ArgumentParser(description="Measure whether audio was played or synthesised.")
    parser.add_argument("files", nargs="*")
    parser.add_argument("--json", action="store_true")
    parser.add_argument("--corpus", metavar="DIR")
    args = parser.parse_args(argv[1:])

    th = load_thresholds()

    if args.corpus:
        wrong, rows = score_corpus(args.corpus, th)
        if args.json:
            print(json.dumps({"wrong": wrong, "rows": rows}, indent=2))
        else:
            for row in rows:
                mark = "ok   " if row["correct"] else "WRONG"
                m = row["metrics"]
                if row["verdict"] == UNCLASSIFIABLE:
                    print(f"{mark} {row['file']:<50} expected {row['expected']:<13} "
                          f"got {row['verdict']:<14} {row['reason']}")
                else:
                    print(f"{mark} {row['file']:<40} exp {row['expected']:<12} "
                          f"got {row['verdict']:<13} flat {m['spectral_flatness']:.1e} "
                          f"prom {m['harmonic_prominence_db']:6.1f}dB "
                          f"inh {m['inharmonicity_cents']:8.2f}c "
                          f"atk {m['attack_ms']:6.2f}ms roll {m['high_band_rolloff_db']:6.1f}dB")
            print(f"\n{len(rows) - wrong}/{len(rows)} classified correctly.")
        return 1 if wrong else 0

    if not args.files:
        parser.error("give files, or --corpus DIR")

    results = [analyse(path, th) for path in args.files]
    if args.json:
        print(json.dumps([r.to_dict() for r in results], indent=2))
    else:
        for result in results:
            print(result.line())
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
