"""Exercise real reachability scanning against positive and adversarial fixtures."""
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from check_landed import check_command_has_caller


class InlineConstructorTests(unittest.TestCase):
    def test_real_scanner(self):
        cases = [
            ("accept_inline_constructor", "InlineCommand", True),
            ("forge_inline_constructor_only", "InlineCommand", False),
            ("forge_inline_constructor_discard", "InlineCommand", False),
            ("forge_inline_constructor_body", "InlineCommand", False),
            ("split_void_cast", "ForgeSplitVoidCommand", False),
            ("unexecuted_declaration", "ForgeUnexecutedCommand", False),
            ("name_in_string_literal", "ForgeStringLiteralCommand", False),
            ("accept_real_caller", "AcceptRealCallerCommand", True),
        ]
        for fixture, command, expected in cases:
            with self.subTest(fixture=fixture):
                ok, message = check_command_has_caller(
                    command, ROOT, f"tests/fixtures/gates/{fixture}/src", ())
                self.assertEqual(ok, expected, message)
                if expected:
                    self.assertIn("executed caller(s)", message)
                else:
                    self.assertIn("Reachability check failed", message)


if __name__ == "__main__":
    unittest.main()
