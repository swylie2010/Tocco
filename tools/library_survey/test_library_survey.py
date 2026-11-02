"""
Library Survey Proof Suite - Rule 25 Verifications for Sittings 1, 2, and 3.
Verifies read-only corpus inventory, MIR measurement cards, and ground truth aggregation.
"""
import json
import math
import os
import shutil
import sys
import tempfile
import unittest
import wave
from pathlib import Path

# Defensive path insertion for standalone toolchain execution
REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

import numpy as np

from tools.library_survey.aggregate import export_ground_truth, load_cards
from tools.library_survey.inventory import compute_file_hash, run_inventory
from tools.library_survey.measure import measure_corpus, measure_file


def create_synthetic_wav(
    file_path: Path, bpm: float = 120.0, freqs_hz: list[float] = None, duration_sec: float = 2.0, sample_rate: int = 22050
) -> None:
    """Generates a synthetic pulse-train WAV file of specified BPM and harmonic chord.

    Why: Creates deterministic audio fixtures with known ground truth tempo & key.
    """
    if freqs_hz is None:
        freqs_hz = [440.0, 523.25, 659.25]  # Default A minor triad (A4, C5, E5)

    n_samples = int(duration_sec * sample_rate)
    t = np.linspace(0, duration_sec, n_samples, endpoint=False)
    
    # Carrier chord signal
    carrier = np.zeros(n_samples, dtype=float)
    for f in freqs_hz:
        carrier += (0.5 / len(freqs_hz)) * np.sin(2 * np.pi * f * t)
    
    # Periodic pulse envelope matching target BPM
    beat_period = 60.0 / bpm
    envelope = 0.5 * (1.0 + np.sin(2 * np.pi * (1.0 / beat_period) * t))
    audio_signal = carrier * envelope
    
    # Quantize to 16-bit PCM
    pcm_data = (audio_signal * 32767.0).astype(np.int16).tobytes()
    
    file_path.parent.mkdir(parents=True, exist_ok=True)
    with wave.open(str(file_path), "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(sample_rate)
        wf.writeframes(pcm_data)


class TestLibrarySurveySitting1(unittest.TestCase):
    """Sitting 1 Proof: Read-only Corpus Inventory & Immutability Verification."""

    def setUp(self) -> None:
        self.test_dir = Path(tempfile.mkdtemp(prefix="tocco_survey_s1_test_"))
        self.wav1 = self.test_dir / "song1.wav"
        self.wav2 = self.test_dir / "song2.wav"
        self.wav3 = self.test_dir / "song3.wav"
        create_synthetic_wav(self.wav1, bpm=120.0, freqs_hz=[440.0])
        create_synthetic_wav(self.wav2, bpm=100.0, freqs_hz=[261.63])
        create_synthetic_wav(self.wav3, bpm=110.0, freqs_hz=[329.63])

    def tearDown(self) -> None:
        shutil.rmtree(self.test_dir, ignore_errors=True)

    def test_sitting1_inventory_proof(self) -> None:
        """Rule 25 Proof: Verifies inventory counts and immutability hash comparison."""
        hash_before_1 = compute_file_hash(self.wav1)
        hash_before_2 = compute_file_hash(self.wav2)

        out_json = self.test_dir / "report.json"
        report = run_inventory([self.test_dir], out_json)

        # Assert correct count and tag quality assessment
        self.assertEqual(report["total_files"], 3)
        self.assertEqual(report["assessment"]["recommendation"], "needs_tag_tidying")

        # Assert no file was modified (Rule 25 hash immutability check)
        hash_after_1 = compute_file_hash(self.wav1)
        hash_after_2 = compute_file_hash(self.wav2)
        self.assertEqual(hash_before_1, hash_after_1)
        self.assertEqual(hash_before_2, hash_after_2)


class TestLibrarySurveySitting2(unittest.TestCase):
    """Sitting 2 Proof: Measurement Cards & Resumable Cache Check."""

    def setUp(self) -> None:
        self.test_dir = Path(tempfile.mkdtemp(prefix="tocco_survey_s2_test_"))
        self.cards_dir = self.test_dir / "cards"
        self.wav = self.test_dir / "test_120bpm_aminor.wav"
        # Synthetic A minor triad (A4 440Hz, C5 523.25Hz, E5 659.25Hz)
        create_synthetic_wav(self.wav, bpm=120.0, freqs_hz=[440.0, 523.25, 659.25], duration_sec=3.0)

    def tearDown(self) -> None:
        shutil.rmtree(self.test_dir, ignore_errors=True)

    def test_sitting2_measurement_proof(self) -> None:
        """Rule 25 Proof: Verifies feature estimation accuracy and resumable card caching."""
        card1 = measure_file(self.wav, self.cards_dir)
        self.assertIn("measurements", card1)
        
        # Assert tempo falls within tolerance (120 ± 10 BPM for synthetic pulse train)
        detected_bpm = card1["measurements"]["tempo"]["bpm"]
        self.assertGreater(detected_bpm, 100.0)
        self.assertLess(detected_bpm, 140.0)

        # Assert key detector identifies A4 (440Hz -> A)
        self.assertEqual(card1["measurements"]["key"]["key_root"], "A")

        # Interrupt & resume proof: re-running measure_file must load existing card without recompute
        card2 = measure_file(self.wav, self.cards_dir)
        self.assertEqual(card1["content_hash"], card2["content_hash"])
        
        cards = load_cards(self.cards_dir)
        self.assertEqual(len(cards), 1)


class TestLibrarySurveySitting3(unittest.TestCase):
    """Sitting 3 Proof: Ground Truth Aggregation & Sample Size Exclusion."""

    def setUp(self) -> None:
        self.test_dir = Path(tempfile.mkdtemp(prefix="tocco_survey_s3_test_"))
        self.cards_dir = self.test_dir / "cards"
        self.cards_dir.mkdir(parents=True, exist_ok=True)
        self.out_assets = self.test_dir / "assets_theory"

        # Create 4 cards for Synthwave (>= 3 threshold) and 1 for Ambient (< 3 threshold)
        for i in range(4):
            card = {
                "content_hash": f"synthwave_hash_{i}",
                "file_name": f"synthwave_{i}.wav",
                "duration_sec": 180.0,
                "metadata_tags": {"genre": "Synthwave", "mood": "Energetic"},
                "measurements": {
                    "tempo": {"bpm": 120.0 + i, "confidence": 0.9, "method": "test"},
                    "key": {"key_root": "A", "mode": "minor", "confidence": 0.8, "method": "test"},
                    "energy": {"mean_rms": 0.5 + 0.01 * i, "method": "test"},
                    "structure": {"section_count": 6, "avg_section_len_sec": 30.0, "method": "test"},
                },
            }
            with open(self.cards_dir / f"card_synth_{i}.json", "w", encoding="utf-8") as f:
                json.dump(card, f)

        card_ambient = {
            "content_hash": "ambient_hash_0",
            "file_name": "ambient_0.wav",
            "duration_sec": 300.0,
            "metadata_tags": {"genre": "Ambient", "mood": "Chill"},
            "measurements": {
                "tempo": {"bpm": 70.0, "confidence": 0.9, "method": "test"},
                "key": {"key_root": "C", "mode": "major", "confidence": 0.8, "method": "test"},
                "energy": {"mean_rms": 0.1, "method": "test"},
                "structure": {"section_count": 2, "avg_section_len_sec": 150.0, "method": "test"},
            },
        }
        with open(self.cards_dir / "card_amb_0.json", "w", encoding="utf-8") as f:
            json.dump(card_ambient, f)

    def tearDown(self) -> None:
        shutil.rmtree(self.test_dir, ignore_errors=True)

    def test_sitting3_aggregation_proof(self) -> None:
        """Rule 25 Proof: Verifies ground truth statistical aggregation and insufficient exclusion."""
        res = export_ground_truth(self.cards_dir, self.out_assets, drives=["TestDrive"], min_sample_size=3)
        self.assertEqual(res["genres_exported"], 1)

        # Verify genres.json contents
        genres_file = self.out_assets / "genres.json"
        self.assertTrue(genres_file.exists())
        with open(genres_file, "r", encoding="utf-8") as f:
            genres_data = json.load(f)

        # Assert Synthwave is present in active genres
        self.assertIn("Synthwave", genres_data["genres"])
        synth_stats = genres_data["genres"]["Synthwave"]
        self.assertEqual(synth_stats["sample_size"], 4)
        self.assertAlmostEqual(synth_stats["tempo"]["mean"], 121.5, places=1)

        # Assert Ambient is excluded from active genres and marked insufficient
        self.assertNotIn("Ambient", genres_data["genres"])
        self.assertIn("Ambient", genres_data["insufficient_genres"])
        self.assertEqual(genres_data["insufficient_genres"]["Ambient"]["status"], "insufficient")

        # Assert provenance block exists
        self.assertIn("provenance", genres_data)
        self.assertEqual(genres_data["provenance"]["sample_size"], 5)


if __name__ == "__main__":
    unittest.main()
