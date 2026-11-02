"""Proof logs must be classified by the launched program, not build output."""
import importlib.util
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

SPEC = importlib.util.spec_from_file_location(
    "check_proof", Path(__file__).resolve().parents[1] / "tools" / "check_proof.py")
proof = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(proof)


class LogKindTests(unittest.TestCase):
    def check_log(self, command, output="", exit_code=0):
        with tempfile.TemporaryDirectory() as root:
            logs = Path(root) / "logs"
            logs.mkdir()
            name = "20260921-230000-run.log"
            (logs / name).write_text(
                f"COMMAND: {command}\n{output}\nEXIT: {exit_code}\n", encoding="utf-8")
            problems = []
            with patch.object(proof, "REPO_ROOT", root), patch.object(
                    proof, "UNIT_BINARY", str(Path(root) / "absent.exe")):
                green = proof.check_log(name, "", problems, "")
            return green, problems

    def test_orchestration_is_not_direct_unit_proof(self):
        green, problems = self.check_log(
            "pwsh -File verify.ps1",
            "Checking: cmake --build build --target unit_tests\n"
            "All tests passed (8 assertions in 2 test cases)")
        self.assertFalse(green)
        self.assertEqual(problems, [])

    def test_build_is_not_unit_proof(self):
        self.assertEqual(self.check_log("cmake --build build --target unit_tests"), (False, []))

    def test_direct_binary_still_requires_summary(self):
        green, problems = self.check_log("build/Debug/unit_tests.exe")
        self.assertFalse(green)
        self.assertIn("NO CATCH2 SUMMARY", [p[1] for p in problems])

    def test_quoted_direct_binary_can_prove_unfiltered_run(self):
        self.assertEqual(self.check_log(
            '"C:\\work with spaces\\build\\Debug\\unit_tests.exe"',
            "All tests passed (8 assertions in 2 test cases)"), (True, []))

    def test_filtered_direct_run_is_rejected(self):
        green, problems = self.check_log(
            "build/Debug/unit_tests.exe [focused]",
            "Filters: [focused]\nAll tests passed (8 assertions in 2 test cases)")
        self.assertFalse(green)
        self.assertIn("FILTERED RUN", [p[1] for p in problems])

    def test_failed_orchestration_is_rejected(self):
        green, problems = self.check_log("pwsh -File verify.ps1", exit_code=1)
        self.assertFalse(green)
        self.assertIn("EXIT 1", [p[1] for p in problems])


if __name__ == "__main__":
    unittest.main()
