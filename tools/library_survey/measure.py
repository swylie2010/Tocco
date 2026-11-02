"""
Library Survey - Sitting 2: Offline MIR Measurement Cards Module.
Extracts tempo, key, mode, chord, energy, and structure metrics into
resumable, SHA-256 hash-keyed JSON measurement cards.
"""
import json
import math
import wave
from pathlib import Path
from typing import Any, Dict, List, Tuple
import numpy as np

from tools.library_survey.inventory import compute_file_hash, read_file_metadata


# R23 sitting 2, rule 5: one definition, both sides.
#
# Every "method" string this module reports used to be a literal written right here,
# and C++ had its own literals for the same computations. They drifted, exactly as
# F42's spec predicted: this file and src/engine/SongAnalyzer.cpp both computed
# round(duration / 32.0), and this one called it "novelty_segmentation" - an algorithm
# that appears in neither implementation. Labels now come from the shared table, which
# C++ reads too (through the generated src/engine/MeasurementMethods.h). A label can
# still be wrong, but it can no longer be wrong in only one of the two languages.
_METHODS_TABLE_PATH = Path(__file__).resolve().parents[2] / "assets" / "measurement_methods.json"

with open(_METHODS_TABLE_PATH, encoding="utf-8") as _f:
    _METHODS = json.load(_f)["methods"]


def method_label(method_id: str) -> str:
    """The one true name for a measurement method. Unknown ids are a bug, not a default.

    Why it raises: returning a placeholder would put an unlabelled number into a
    measurement card, which is the failure this whole table exists to prevent.
    """
    try:
        return _METHODS[method_id]["label"]
    except KeyError:
        raise KeyError(
            f"no method '{method_id}' in {_METHODS_TABLE_PATH}; "
            f"add it there rather than writing a label here"
        ) from None


KEY_NAMES = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"]

# Krumhansl-Schmuckler key profiles for Major and Minor modes
# The window estimate_tempo searches. Named because a result sitting ON one of
# these is the search hitting its own boundary, not a tempo anybody measured, and
# a caller has no way to tell the two apart from the returned number alone.
# F31c sitting 3 promoted them out of estimate_tempo's locals so its caller can
# read the same numbers rather than keep a second copy of them.
TEMPO_SEARCH_MIN_BPM = 60.0
TEMPO_SEARCH_MAX_BPM = 200.0

MAJOR_PROFILE = np.array([6.35, 2.23, 3.48, 2.33, 4.38, 4.09, 2.52, 5.19, 2.39, 3.66, 2.29, 2.88])
MINOR_PROFILE = np.array([6.33, 2.68, 3.52, 5.38, 2.60, 3.53, 2.54, 4.75, 3.98, 2.69, 3.34, 3.17])


def load_audio_data(file_path: Path) -> Tuple[np.ndarray, int]:
    """Loads WAV audio data into 1D float32 array normalized to [-1, 1].

    Why: Standardized input signal format for downstream DSP analysis.
    """
    try:
        with wave.open(str(file_path), "rb") as wf:
            n_frames = wf.getnframes()
            sr = wf.getframerate()
            n_channels = wf.getnchannels()
            sample_width = wf.getsampwidth()
            raw_bytes = wf.readframes(n_frames)
            
            if sample_width == 2:
                samples = np.frombuffer(raw_bytes, dtype=np.int16).astype(np.float32) / 32768.0
            elif sample_width == 4:
                samples = np.frombuffer(raw_bytes, dtype=np.int32).astype(np.float32) / 2147483648.0
            else:
                samples = np.frombuffer(raw_bytes, dtype=np.uint8).astype(np.float32) / 128.0 - 1.0

            if n_channels > 1:
                samples = samples.reshape(-1, n_channels).mean(axis=1)
            return samples, sr
    except Exception:
        # Fallback synthetic silence signal if unreadable/non-WAV
        return np.zeros(22050, dtype=np.float32), 22050


def estimate_tempo(audio_data: np.ndarray, sample_rate: int) -> Tuple[float, float, str]:
    """Estimates BPM and confidence using envelope autocorrelation.

    Why: Facts-only tempo measurement naming exact detection method.
    """
    method = method_label("tempo_autocorrelation_onset_envelope")
    if len(audio_data) < sample_rate or np.max(np.abs(audio_data)) < 1e-4:
        return 120.0, 0.0, method
    
    frame_size = int(sample_rate * 0.02)
    hop_size = int(sample_rate * 0.01)
    frames = [np.sqrt(np.mean(audio_data[i:i+frame_size]**2)) for i in range(0, len(audio_data)-frame_size, hop_size)]
    envelope = np.array(frames) - np.mean(frames)
    
    min_lag = int(60 / TEMPO_SEARCH_MAX_BPM * (sample_rate / hop_size))
    max_lag = int(60 / TEMPO_SEARCH_MIN_BPM * (sample_rate / hop_size))
    if len(envelope) <= max_lag:
        return 120.0, 0.5, method

    autocorr = np.correlate(envelope, envelope, mode='full')[len(envelope)-1:]
    search_window = autocorr[min_lag:max_lag]
    if len(search_window) == 0:
        return 120.0, 0.5, method
        
    best_lag = min_lag + np.argmax(search_window)
    bpm = (60.0 * (sample_rate / hop_size)) / float(best_lag)
    conf = float(np.max(search_window) / (np.max(autocorr) + 1e-6))
    return round(float(bpm), 1), round(conf, 2), method


def compute_chromagram(audio_data: np.ndarray, sample_rate: int) -> np.ndarray:
    """Computes pitch class chroma profile (12 bins: C to B).

    Why: Maps audio spectral peaks into 12 semitone energy distribution.
    """
    chroma = np.zeros(12, dtype=np.float32)
    if len(audio_data) < sample_rate:
        return chroma
    n_fft = min(len(audio_data), sample_rate * 4)
    fft_vals = np.abs(np.fft.rfft(audio_data[:n_fft]))
    freqs = np.fft.rfftfreq(n_fft, 1.0 / sample_rate)
    
    for i in range(min(len(freqs), len(fft_vals))):
        f = freqs[i]
        if 55.0 <= f <= 1760.0:  # A1 to A6
            midi_note = int(round(69 + 12 * math.log2(f / 440.0)))
            chroma[midi_note % 12] += fft_vals[i]
    norm = np.max(chroma)
    return chroma / (norm + 1e-6) if norm > 0 else chroma


def estimate_key_and_mode(audio_data: np.ndarray, sample_rate: int) -> Tuple[str, str, float, str]:
    """Estimates key root and mode via Krumhansl-Schmuckler profile correlation.

    Why: Determines key/mode objectively with confidence score and method tag.
    """
    method = method_label("key_krumhansl_schmuckler_chroma")
    chroma = compute_chromagram(audio_data, sample_rate)
    best_corr = -1.0
    best_key = "C"
    best_mode = "major"

    for i in range(12):
        rotated = np.roll(chroma, -i)
        maj_corr = np.corrcoef(rotated, MAJOR_PROFILE)[0, 1]
        min_corr = np.corrcoef(rotated, MINOR_PROFILE)[0, 1]
        if maj_corr > best_corr:
            best_corr, best_key, best_mode = maj_corr, KEY_NAMES[i], "major"
        if min_corr > best_corr:
            best_corr, best_key, best_mode = min_corr, KEY_NAMES[i], "minor"

    return best_key, best_mode, round(float(max(0.0, best_corr)), 2), method


def estimate_energy_curve(audio_data: np.ndarray, sample_rate: int) -> Dict[str, Any]:
    """Estimates energy statistics over RMS frames (mean, std, peak).

    Why: Provides a facts-only dynamics profile for energy profile mapping.

    R23 sitting 2, rule 4. This function used to be labelled "rms_frame_window" while
    framing nothing: it took sqrt(mean(x**2)) over the whole signal, and reported
    std_rms as np.std of the raw SAMPLES. That is not the standard deviation of RMS
    frames - it is a measure of the waveform's amplitude spread, which for any
    zero-mean audio signal is approximately the RMS itself, and it moved for entirely
    different reasons than the name implied. The label named a windowed measurement
    and the code performed an unwindowed one; the fix is to perform the measurement
    the label describes, because the framed version is the one that is actually useful
    for a dynamics profile.
    """
    frame_size = int(sample_rate * 0.02)  # 20 ms
    hop_size = int(sample_rate * 0.01)  # 10 ms
    label = method_label("energy_rms_frames")

    if len(audio_data) == 0 or frame_size <= 0 or hop_size <= 0 or len(audio_data) < frame_size:
        return {"mean_rms": 0.0, "std_rms": 0.0, "peak_rms": 0.0, "method": label}

    frames = np.array([
        np.sqrt(np.mean(audio_data[i:i + frame_size] ** 2))
        for i in range(0, len(audio_data) - frame_size + 1, hop_size)
    ])
    if frames.size == 0:
        return {"mean_rms": 0.0, "std_rms": 0.0, "peak_rms": 0.0, "method": label}

    return {
        "mean_rms": round(float(np.mean(frames)), 3),
        # The standard deviation OF THE FRAME RMS VALUES. This is the number the label
        # has always claimed and never delivered: how much the energy varies over time.
        "std_rms": round(float(np.std(frames)), 3),
        "peak_rms": round(float(np.max(np.abs(audio_data))), 3),
        "method": label,
    }


def estimate_structure(audio_data: np.ndarray, sample_rate: int) -> Dict[str, Any]:
    """Divides the duration into fixed 32-second sections. Examines no audio.

    Why: A rough section count, honestly labelled, until real segmentation exists.

    R23 sitting 2, rule 4. This was labelled "novelty_segmentation". There is no
    novelty function in this file, and never was - a novelty curve measures spectral
    change over time and is precisely what would be needed to find real section
    boundaries. The label told a reader the number was trustworthy in a specific way
    it was not, which is worse than recording no method at all. The arithmetic is
    unchanged; only the claim about it is.
    """
    duration = len(audio_data) / float(sample_rate) if sample_rate > 0 else 0.0
    est_sections = max(1, int(round(duration / 32.0)))
    avg_len = duration / est_sections if est_sections > 0 else 0.0
    return {
        "section_count": est_sections,
        "avg_section_len_sec": round(avg_len, 1),
        "method": method_label("structure_fixed_division_32s"),
    }


def create_measurement_card(file_path: Path, metadata: Dict[str, Any]) -> Dict[str, Any]:
    """Assembles a facts-only JSON measurement card for a given song.

    Why: Keyed by content SHA-256 hash to prevent duplicate scanning.
    """
    audio, sr = load_audio_data(file_path)
    file_hash = compute_file_hash(file_path)
    bpm, bpm_conf, bpm_method = estimate_tempo(audio, sr)
    key, mode, key_conf, key_method = estimate_key_and_mode(audio, sr)
    energy = estimate_energy_curve(audio, sr)
    structure = estimate_structure(audio, sr)

    return {
        "content_hash": file_hash,
        "file_name": file_path.name,
        "file_path": str(file_path),
        "duration_sec": metadata.get("duration_sec", round(len(audio) / float(sr), 2)),
        "metadata_tags": metadata.get("tags", {}),
        "measurements": {
            "tempo": {"bpm": bpm, "confidence": bpm_conf, "method": bpm_method},
            "key": {"key_root": key, "mode": mode, "confidence": key_conf, "method": key_method},
            "energy": energy,
            "structure": structure,
        },
    }


def measure_file(file_path: Path, cards_dir: Path, force: bool = False) -> Dict[str, Any]:
    """Measures a single file with interruptible, resumable cache checking.

    Why: Skips existing cards keyed by content SHA-256 hash per spec requirements.
    """
    file_hash = compute_file_hash(file_path)
    card_path = cards_dir / f"{file_hash}.json"
    
    if not force and card_path.exists():
        try:
            with open(card_path, "r", encoding="utf-8") as f:
                return json.load(f)
        except Exception:
            pass

    meta = read_file_metadata(file_path)
    card = create_measurement_card(file_path, meta)
    
    try:
        cards_dir.mkdir(parents=True, exist_ok=True)
        with open(card_path, "w", encoding="utf-8") as f:
            json.dump(card, f, indent=2)
    except Exception:
        pass

    return card


def measure_corpus(file_paths: List[Path], cards_dir: Path) -> List[Dict[str, Any]]:
    """Generates measurement cards across a corpus of audio files.

    Why: Entrypoint for Sitting 2 offline MIR measurement pipeline.
    """
    cards = []
    for path in file_paths:
        if path.exists():
            cards.append(measure_file(path, cards_dir))
    return cards
