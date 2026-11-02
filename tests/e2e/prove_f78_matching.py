"""Run through run.ps1. Remove real pitch/onset discrimination separately, prove the
named independently authored incorrect-performance case fails, then restore exact bytes.
Own the build lease exclusively; no user data or acceptance thresholds are changed.
"""
import hashlib
import json
import subprocess
from pathlib import Path

SOURCE = Path("src/practice/PracticeFeedback.cpp")
ROOT = Path("docs/milestones/f78-evidence/mutation")
NAME = "F78 incorrect performance fails pitch and onset matching by name"


def invoke(args, label, timeout=600):
    result = subprocess.run(args, capture_output=True, text=True, encoding="utf-8",
                            errors="replace", timeout=timeout)
    text = result.stdout + "\n" + result.stderr
    (ROOT / (label + ".txt")).write_text(text, encoding="utf-8")
    return result.returncode, text


def build(label):
    code, text = invoke(["cmake", "--build", "build", "--config", "Release", "--target", "unit_tests"], label)
    assert code == 0, (label, code, text[-4000:])


def check(label, passing):
    code, text = invoke(["build/Release/unit_tests.exe", NAME], label, 120)
    if passing:
        assert code == 0 and "All tests passed" in text, (label, code, text[-4000:])
    else:
        assert code != 0 and NAME in text and "FAILED" in text, (label, code, text[-4000:])
        expected = {"pitch-removed": "wrong.matched == 2", "onset-removed": "late.late == 1"}[label]
        assert expected in " ".join(text.split()), ("Wrong refusal", label, text[-4000:])
    return {"exit": code, "named_case": NAME}


def run():
    ROOT.mkdir(parents=True, exist_ok=True)
    original = SOURCE.read_bytes()
    text = original.decode("utf-8")
    report = {"original_sha256": hashlib.sha256(original).hexdigest()}
    try:
        report["baseline"] = check("baseline", True)
        old = "a.midiNote != e.midiNote"
        assert text.count(old) == 1
        SOURCE.write_bytes(text.replace(old, "false /* F78 planted missing pitch comparison */").encode("utf-8"))
        build("pitch-build")
        report["pitch_removed"] = check("pitch-removed", False)
        old = "if (offset < -tolerance - 1e-9)"
        other = "else if (offset > tolerance + 1e-9)"
        assert text.count(old) == 1 and text.count(other) == 1
        changed = text.replace(old, "if (false /* F78 planted missing early comparison */)")
        changed = changed.replace(other, "else if (false /* F78 planted missing late comparison */)")
        SOURCE.write_bytes(changed.encode("utf-8"))
        build("onset-build")
        report["onset_removed"] = check("onset-removed", False)
    finally:
        SOURCE.write_bytes(original)
        assert SOURCE.read_bytes() == original
        build("restored-build")
        report["restored"] = check("restored", True)
        report["restored_sha256"] = hashlib.sha256(SOURCE.read_bytes()).hexdigest()
        (ROOT / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    run()
