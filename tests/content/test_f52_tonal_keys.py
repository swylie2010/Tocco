"""Cost: no GUI/audio rendering; reads one musical oracle and 48 PCM files (~36 MB).

These explicit pitch classes/chords express the advertised major/natural-minor
keys and compatible four-bar parts, independently of the builder's arithmetic.
Run through run.ps1. Old production code is the retained failing regression.
"""
import json
from pathlib import Path
import sys
import unittest
import wave
import numpy as np

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tools.f52_content import build_starter_pack as pack

EXPECTED = json.loads((Path(__file__).parent / 'fixtures/f52_harmony_expected.json').read_text(encoding='utf-8'))
ROLES = ('bass', 'guitar', 'ukulele', 'keys')


class TonalKeys(unittest.TestCase):
    """Check note plans against named musical expectations, not implementation formulas."""

    def test_declared_keys_match_fixture(self):
        """Every tonal output must use the independently stated key for its variant."""
        for bank, _, _, variant, _, key, _ in pack.output_specs():
            if bank != 'drums':
                self.assertEqual(key, EXPECTED[variant]['key'])

    def test_notes_belong_to_advertised_scale(self):
        """A plain major/minor starter phrase must not hide unlabelled chromatic notes."""
        for index, expected in enumerate(EXPECTED):
            for role in ROLES:
                with self.subTest(variant=index + 1, role=role, key=expected['key']):
                    notes = {event[2] % 12 for event in pack.tonal_events(index, role)}
                    self.assertTrue(notes)
                    self.assertFalse(notes - set(expected['scale']), 'notes outside advertised scale')

    def test_parts_follow_the_same_named_chords(self):
        """Bass, arpeggios and keyboard voicings must agree in each of the four bars."""
        for index, expected in enumerate(EXPECTED):
            for role in ROLES:
                events = pack.tonal_events(index, role)
                for bar, chord in enumerate(expected['chords']):
                    with self.subTest(variant=index + 1, role=role, bar=bar + 1):
                        notes = {note % 12 for beat, _, note, _ in events if bar * 4 <= beat < (bar + 1) * 4 and (role != 'keys' or beat == bar * 4)}
                        wanted = {chord[0]} if role == 'bass' else set(chord)
                        self.assertEqual(notes, wanted, 'parts disagree with the named chord')


    def test_shipped_level_evidence_matches_audio(self):
        """Rebuilding must retain measured level disclosures that match the actual PCM."""
        index = json.loads((ROOT / 'assets/loops/loops_index.json').read_text(encoding='utf-8'))
        for row in index['loops']:
            if not row.get('starter_pack'): continue
            with self.subTest(file=row['filename']):
                self.assertIn('audition_rms_dbfs', row, 'missing measured RMS evidence')
                self.assertIn('audition_peak_dbfs', row, 'missing measured peak evidence')
                self.assertTrue(row.get('audition_reference'), 'missing audition reference')
                with wave.open(str(ROOT / 'assets/loops' / row['filename']), 'rb') as wav:
                    audio = np.frombuffer(wav.readframes(wav.getnframes()), dtype='<i2').astype(float) / 32768
                rms = np.linalg.norm(audio) / np.sqrt(len(audio))
                self.assertAlmostEqual(row['audition_rms_dbfs'], 20 * np.log10(rms), places=5)
                self.assertAlmostEqual(row['audition_peak_dbfs'], 20 * np.log10(max(abs(audio))), places=5)


if __name__ == '__main__':
    unittest.main(verbosity=2)
