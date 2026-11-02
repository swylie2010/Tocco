"""Independent scratch review. Three tiny temporary-text cases; no app/audio/build.
Expected sub-second test work, with normal governed preflight overhead.
"""
import importlib.util
from pathlib import Path
import sys
import unittest

root = Path(__file__).parent
sys.argv.insert(1, str(root.parent / 'tools' / 'check_proof.py'))
spec = importlib.util.spec_from_file_location('candidate_fixture_helpers', root / 'test_check_proof_observed_failure.py')
helpers = importlib.util.module_from_spec(spec)
spec.loader.exec_module(helpers)

class ReviewerBoundaries(helpers.ObservedFailureTests):
    def test_reason_cannot_exempt_neighbor(self):
        other = '20260927-101000-run.log'
        self.write_log(other, '1')
        citation = self.marker(reason='This was not deliberate; later packaging succeeded.')
        code, output = self.check(citation + '\nlogs/' + other)
        self.assertEqual(code, 1, output)

    def test_reason_cannot_exempt_unannotated_repeat(self):
        citation = self.marker(reason='This was not deliberate; later packaging succeeded.')
        code, output = self.check(citation + '\nlogs/' + self.bad)
        self.assertEqual(code, 1, output)

    def test_earlier_success_cannot_supersede_later_failure(self):
        old = '20260927-090000-run.log'
        self.write_log(old, '0')
        code, output = self.check(self.marker(superseded_by='logs/' + old))
        self.assertEqual(code, 1, output)

suite = unittest.TestSuite(ReviewerBoundaries(name) for name in (
    'test_reason_cannot_exempt_neighbor',
    'test_reason_cannot_exempt_unannotated_repeat',
    'test_earlier_success_cannot_supersede_later_failure'))
result = unittest.TextTestRunner(verbosity=2).run(suite)
sys.exit(not result.wasSuccessful())