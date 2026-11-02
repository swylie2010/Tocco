"""Low-cost gate tests: tiny temporary text logs, no app/build/audio process.

The checker path is explicit, allowing the unchanged live gate to fail the new
historical-citation case before the scratch candidate is tested. Original six
log-classification tests are loaded unchanged against the selected checker.
"""
from contextlib import redirect_stdout
from datetime import datetime
import importlib.util
import io
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

repo = Path(__file__).resolve().parents[1]
checker_path = Path(sys.argv.pop(1)) if len(sys.argv) > 1 else repo / 'tools/check_proof.py'

def load_module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module

proof = load_module('proposed_check_proof', checker_path)
original_tests = load_module('existing_log_kind_tests', repo / 'tests/test_check_proof_log_kind.py')
original_tests.proof = proof


class ObservedFailureTests(unittest.TestCase):
    bad = '20260927-100000-run.log'
    good = '20260927-110000-run.log'

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='Tocco-proof-citation-test-')
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        (self.root / 'logs').mkdir()
        self.write_log(self.bad, '1')
        self.write_log(self.good, '0')

    def write_log(self, name, exit_code, command='pwsh -File package.ps1', body=''):
        tail = '' if exit_code is None else f'EXIT: {exit_code}\n'
        (self.root / 'logs' / name).write_text(f'COMMAND: {command}\n{body}\n{tail}', encoding='utf-8')

    def marker(self, **changes):
        value = {'exit': 1, 'superseded_by': 'logs/' + self.good,
                 'reason': 'Extraction failed; later packaging verified the complete artifact.'}
        value.update(changes)
        return f'`logs/{self.bad}` [observed-failure {json.dumps(value)}]'

    def check(self, citation, declare_unit_absent=True, binary=None):
        declarations = '\n'.join('NO E2E PROOF ' + s + ': checker fixture only.' for s in proof.E2E_SUITES)
        if declare_unit_absent:
            declarations += '\nNO GREEN UNIT PROOF: text-log checker fixture, not product qualification.'
        note = self.root / 'notes.md'
        note.write_text(citation + '\n\n\n\n' + declarations, encoding='utf-8')
        output = io.StringIO()
        with patch.object(proof, 'REPO_ROOT', str(self.root)), patch.object(
                proof, 'UNIT_BINARY', str(binary or self.root / 'absent.exe')), redirect_stdout(output):
            result = proof.check_single_notes(str(note))
        return result, output.getvalue()

    def assert_rejected(self, citation, headline):
        code, output = self.check(citation)
        self.assertEqual(code, 1, output)
        self.assertIn(headline, output)

    def test_exact_historical_failure_and_passing_recovery_is_retained(self):
        code, output = self.check(self.marker())
        self.assertEqual(code, 0, output)
        self.assertIn('observed failure retained:', output)

    def test_plain_failure_is_still_rejected(self):
        self.assert_rejected('logs/' + self.bad, '[EXIT 1]')

    def test_declared_exit_mismatch_is_rejected(self):
        self.assert_rejected(self.marker(exit=2), 'OBSERVED EXIT MISMATCH')

    def test_zero_cannot_be_declared_as_historical_failure(self):
        self.assert_rejected(self.marker(exit=0), 'INVALID OBSERVED FAILURE')

    def test_boolean_cannot_masquerade_as_exit_one(self):
        self.assert_rejected(self.marker(exit=True), 'INVALID OBSERVED FAILURE')

    def test_numeric_string_is_not_an_exit_integer(self):
        self.assert_rejected(self.marker(exit='1'), 'INVALID OBSERVED FAILURE')

    def test_blank_exit_is_still_rejected(self):
        self.write_log(self.bad, '')
        self.assert_rejected(self.marker(), 'EXIT CODE BLANK')

    def test_missing_exit_is_still_rejected(self):
        self.write_log(self.bad, None)
        self.assert_rejected(self.marker(), 'NO EXIT LINE')

    def test_missing_failed_log_is_rejected(self):
        (self.root / 'logs' / self.bad).unlink()
        self.assert_rejected(self.marker(), 'CITED BUT MISSING')

    def test_missing_recovery_is_rejected(self):
        (self.root / 'logs' / self.good).unlink()
        self.assert_rejected(self.marker(), 'CITED BUT MISSING')

    def test_failed_recovery_cannot_inherit_nearby_diagnostic_words(self):
        self.write_log(self.good, '1')
        self.assert_rejected('Deliberate diagnostic context.\n' + self.marker(), '[EXIT 1]')

    def test_blank_recovery_is_rejected(self):
        self.write_log(self.good, '')
        self.assert_rejected(self.marker(), 'EXIT CODE BLANK')

    def test_self_recovery_is_rejected(self):
        self.assert_rejected(self.marker(superseded_by='logs/' + self.bad), 'SELF-SUPERSEDING FAILURE')

    def test_recovery_cannot_escape_repository_log_directory(self):
        self.assert_rejected(self.marker(superseded_by='../logs/' + self.good), 'INVALID OBSERVED FAILURE')

    def test_absent_explanation_is_rejected(self):
        self.assert_rejected(self.marker(reason='   '), 'INVALID OBSERVED FAILURE')

    def test_unknown_fields_are_rejected(self):
        self.assert_rejected(self.marker(ignore=True), 'INVALID OBSERVED FAILURE')

    def test_incomplete_annotation_is_rejected(self):
        self.assert_rejected(self.marker()[:-1], 'INVALID OBSERVED FAILURE')

    def test_annotation_does_not_cover_a_neighboring_failure(self):
        other = '20260927-101000-run.log'
        self.write_log(other, '1')
        self.assert_rejected(self.marker() + '\nlogs/' + other, '[EXIT 1]')

    def test_repeated_unannotated_citation_is_still_rejected(self):
        self.assert_rejected(self.marker() + '\nlogs/' + self.bad, '[EXIT 1]')

    def test_unit_failure_never_supplies_green_unit_credit(self):
        self.write_log(self.bad, '1', 'build/Debug/unit_tests.exe', 'test cases: 2 | 1 failed')
        code, output = self.check(self.marker(), declare_unit_absent=False)
        self.assertEqual(code, 1, output)
        self.assertIn('NO GREEN UNIT PROOF, UNDECLARED', output)

    def test_crashed_unit_can_be_disclosed_but_not_as_green_proof(self):
        self.write_log(self.bad, '1', 'build/Debug/unit_tests.exe', 'crash before summary')
        code, output = self.check(self.marker())
        self.assertEqual(code, 0, output)
        self.assertIn('failed run supplies no green unit proof', output)

    def test_filtered_recovery_unit_is_rejected(self):
        self.write_log(self.good, '0', 'build/Debug/unit_tests.exe [focused]',
                       'Filters: [focused]\nAll tests passed (1 assertion in 1 test case)')
        self.assert_rejected(self.marker(), 'FILTERED RUN')

    def test_summaryless_recovery_unit_is_rejected(self):
        self.write_log(self.good, '0', 'build/Debug/unit_tests.exe')
        self.assert_rejected(self.marker(), 'NO CATCH2 SUMMARY')

    def test_stale_failed_unit_is_rejected_despite_annotation(self):
        self.write_log(self.bad, '1', 'build/Debug/unit_tests.exe', 'crash')
        binary = self.root / 'unit_tests.exe'
        binary.write_bytes(b'fixture only')
        built = datetime(2026, 9, 27, 10, 1).timestamp()
        os.utime(binary, (built, built))
        code, output = self.check(self.marker(), binary=binary)
        self.assertEqual(code, 1, output)
        self.assertIn('STALE BINARY', output)


if __name__ == '__main__':
    suite = unittest.defaultTestLoader.loadTestsFromModule(original_tests)
    suite.addTests(unittest.defaultTestLoader.loadTestsFromTestCase(ObservedFailureTests))
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    sys.exit(not result.wasSuccessful())
