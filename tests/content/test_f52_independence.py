"""Cost: <1 s event-plan work; no GUI, sample decoding or audio rendering.

F47/F52 require independent arrangements; transposition, tempo, uniform gain
and swapping instrument banks must not hide an identical score. These checks
reject that definite defect, not certify musical usefulness or near-duplicates.
"""
from collections import defaultdict
from fractions import Fraction
import json
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tools.f52_content import build_starter_pack as pack


def score(events):
    ordered = sorted(events)
    origin = min(note for beat, _, note, _ in ordered if beat == ordered[0][0])
    return tuple((Fraction(str(beat)), Fraction(str(length)), note - origin)
                 for beat, length, note, _ in ordered)


def repeated_scores(rows):
    groups = defaultdict(list)
    for name, events in rows:
        groups[score(events)].append(name)
    return [names for names in groups.values() if len(names) > 1]


class Independence(unittest.TestCase):
    def test_each_tonal_family_has_eight_arrangements(self):
        for role in ('bass', 'keys', 'guitar', 'ukulele'):
            with self.subTest(role=role):
                repeated = repeated_scores([(f'{role} {i + 1:02}', pack.tonal_events(i, role))
                                            for i in range(8)])
                self.assertEqual(repeated, [], 'transposed/re-timed arrangements cannot count twice')

    def test_instrument_substitution_does_not_create_a_new_score(self):
        rows = [(f'{role} {i + 1:02}', pack.tonal_events(i, role))
                for role in ('bass', 'keys', 'guitar', 'ukulele') for i in range(8)]
        self.assertEqual(repeated_scores(rows), [], 'instrument changes cannot conceal identical scores')

    def test_retained_duplicates_fail_by_name(self):
        path = ROOT / 'docs/superpowers/specs/evidence/2026-09-27-f52-independence-audit/audit.json'
        old = json.loads(path.read_text(encoding='utf-8'))['loops']
        for family in ('Ground', 'Honky Keys'):
            rows = [(row['filename'], row['raw_tonal_events']) for row in old
                    if row['family'] == family and row['variant'] in (2, 6)]
            with self.subTest(family=family):
                self.assertEqual(repeated_scores(rows), [[name for name, _ in rows]])

    def test_gain_and_note_order_cannot_hide_a_duplicate(self):
        original = [(0, 1, 60, .5), (1.5, .5, 67, .25), (3, .75, 64, .4)]
        shifted = [(beat, length, note + 5, gain * .5)
                   for beat, length, note, gain in reversed(original)]
        self.assertEqual(repeated_scores([('original', original), ('shifted', shifted)]),
                         [['original', 'shifted']])


if __name__ == '__main__':
    unittest.main(verbosity=2)
