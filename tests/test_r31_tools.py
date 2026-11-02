"""R31 on-disk positive and named negative fixtures through production checkers.
Cost: temp copies and scanner subprocesses, no app/audio/network, under 5 seconds.
"""
import contextlib
import importlib.util
import io
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest
import os
from types import SimpleNamespace

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import check_proof
sys.path.insert(0, str(ROOT / 'tests/e2e'))
import harness


class Tools(unittest.TestCase):
    def test_live_silent_peer_is_timeout_not_eof(self):
        read_fd, write_fd = os.pipe()
        with os.fdopen(read_fd, 'r') as stream:
            peer = SimpleNamespace(stdout_queue=harness.StreamQueue(stream))
            try:
                with self.assertRaisesRegex(harness.HarnessTimeoutError, 'No response arrived before the deadline'):
                    harness._recv_matching_response(peer, 1, 'save_project', timeout=0.02)
                self.assertFalse(peer.stdout_queue.eof_reached)
            finally:
                os.close(write_fd)
                peer.stdout_queue.thread.join(timeout=1)

    def test_closed_peer_reports_actual_eof(self):
        peer = SimpleNamespace(stdout_queue=harness.StreamQueue(io.StringIO('')))
        peer.stdout_queue.thread.join(timeout=1)
        with self.assertRaisesRegex(harness.HarnessTimeoutError, 'EOF reached'):
            harness._recv_matching_response(peer, 1, 'save_project', timeout=0.02)

    def test_deadline_shapes(self):
        for fixture, expected in [('negative_member', 'child-process-infinite-wait'),
                                  ('negative_pointer', 'child-process-infinite-wait'),
                                  ('negative_multiline', 'child-process-infinite-wait'), ('finite', None), ('resetting', 'process-poll-resets-deadline')]:
            with self.subTest(fixture=fixture):
                path = ROOT / 'tests/fixtures/gates/r31/deadlines' / fixture
                run = subprocess.run([sys.executable, str(ROOT / 'tools/check_deadlines.py'), '--list', '--warn', '--scan-root', str(path)],
                                     capture_output=True, text=True, timeout=15)
                self.assertEqual(run.returncode, 1 if expected else 0, run.stdout + run.stderr)
                if expected:
                    self.assertIn(expected, run.stdout)
                else:
                    self.assertIn('finite/wait.cpp:1', run.stdout)
                    self.assertIn('.waitForProcessToFinish(10000)', run.stdout)

    def test_whole_suite_evidence(self):
        fixtures = {'green': None, 'green_sections': None,
                    'duplicate_execution': 'SUITE SHARD SUMMARY',
                    'missing': 'SUITE SHARD MISSING', 'duplicate': 'SUITE SHARD MEMBERSHIP',
                    'filtered': 'FILTERED SHARD', 'stale': 'STALE SUITE BINARY',
                    'mismatched': 'SUITE SHARD IDENTITY', 'failed_wrapper': 'EXIT 1',
                    'incomplete1092': 'SUITE INCOMPLETE', 'stale_source': 'STALE SUITE SOURCE',
                    'wrong_config': 'SUITE BUILD IDENTITY'}
        for fixture, expected in fixtures.items():
            with self.subTest(fixture=fixture), tempfile.TemporaryDirectory() as directory:
                root = pathlib.Path(directory)
                shutil.copytree(ROOT / 'tests/fixtures/gates/r31/suites' / fixture, root, dirs_exist_ok=True)
                binary = root / 'build/Release/unit_tests.exe'; binary.parent.mkdir(parents=True)
                shutil.copyfile(root / 'binary-identity.txt', binary)
                prior = check_proof.REPO_ROOT; check_proof.REPO_ROOT = str(root)
                output = io.StringIO()
                try:
                    with contextlib.redirect_stdout(output):
                        code = check_proof.check_single_notes(str(root / 'notes.md'))
                finally:
                    check_proof.REPO_ROOT = prior
                self.assertEqual(code, 1 if expected else 0, output.getvalue())
                if expected:
                    self.assertIn(expected, output.getvalue())


if __name__ == '__main__':
    unittest.main()
