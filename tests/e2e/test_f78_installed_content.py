"""F78 package faults, restoration and version-separated history in an owned install.
Run through run.ps1 with TOCCO_TEST_EXE pointing to the newly extracted production copy.
Original lesson bytes are restored even on assertion failure; source assets are untouched.
"""
import hashlib
import json
import os
from pathlib import Path
import tempfile
import uuid
from test_f72_take_away import App
from test_f78_practice import assess, command_data, events, state


def independent_author(app, repo, directory, report, owned):
    """Use a separate author's literal C-D-C oracle, not implementation-derived events."""
    source = repo / "tests/fixtures/f78-author/neighbor-return.json"
    original = source.read_bytes()
    identity = "author-probe-piano-neighbor-return"
    assert (source.parent / "corrected" / (identity + ".json")).read_bytes() == original
    wrong_name = directory / "neighbor-return.json"
    corrected = directory / (identity + ".json")
    assert not wrong_name.exists() and not corrected.exists()
    owned.extend([wrong_name, corrected])
    wrong_name.write_bytes(original)
    refused = command_data(app, "list_lessons")
    assert len(refused["lessons"]) == 16 and any("identity" in e.lower() for e in refused["errors"]), refused
    wrong_name.rename(corrected)
    catalogue = command_data(app, "list_lessons")
    assert len(catalogue["lessons"]) == 17 and catalogue["errors"] == [], catalogue
    imported = app.command("open_lesson", {"lesson_id": identity})["created_id"]
    track = next(item for item in state(app)["tracks"] if item["id"] == imported)
    assert [n["pitch"] for n in track["regions"][0]["midi_notes"]] == [60, 62, 60]
    attempts = {
        "correct": (events((60, 62, 60), (0, 2, 4)), {"matched": 3, "missed": 0, "extra": 0, "late": 0}),
        "wrong": (events((60, 64, 60), (0, 2, 4)), {"matched": 2, "missed": 1, "extra": 1}),
        "missing": (events((60, 60), (0, 4)), {"matched": 2, "missed": 1, "extra": 0}),
        "late": (events((60, 62, 60), (0, 2.2, 4)), {"matched": 2, "late": 1, "missed": 0, "extra": 0}),
    }
    measured = {}
    for name, (played, expected) in attempts.items():
        result = assess(app, played, lesson_id=identity)
        assert result["status"] == "assessed", result
        assert all(result[key] == value for key, value in expected.items()), (name, result)
        measured[name] = result
    assert corrected.read_bytes() == original and source.read_bytes() == original
    report["independent_author"] = {"sha256": hashlib.sha256(original).hexdigest(),
                                    "original_filename_refusal": refused["errors"], "outcomes": measured}
    corrected.unlink()
    assert len(command_data(app, "list_lessons")["lessons"]) == 16


def run():
    exe = Path(os.environ["TOCCO_TEST_EXE"]).resolve()
    repo = Path(__file__).resolve().parents[2]
    assert not exe.is_relative_to(repo), "Must exercise an installed runtime outside the checkout"
    assert exe.is_relative_to(Path(tempfile.gettempdir()).resolve()), "Only owned temporary package copies"
    assert exe.name == "Tocco.exe"
    lesson = exe.parent / "assets/lessons/piano-01.json"
    assert (lesson.parent / "AUTHORING.md").is_file(), "Installed manual authoring link must exist"
    original = lesson.read_bytes()
    root = Path.cwd() / ("f78-installed-fault-" + uuid.uuid4().hex)
    root.mkdir()
    report = {"executable": str(exe), "original_sha256": hashlib.sha256(original).hexdigest()}
    app = App(root, root / "profile")
    owned = []
    try:
        first = assess(app, events())
        command_data(app, "save_practice_attempt", {"summary": first})
        lesson.write_bytes(b'{"schema_version":1,')
        incomplete = command_data(app, "list_lessons")
        assert len(incomplete["lessons"]) == 15 and any("piano-01.json" in e for e in incomplete["errors"]), incomplete
        app.command("open_lesson", {"lesson_id": "piano-01"}, expect=False)
        report["interrupted_content"] = incomplete["errors"]
        missing = json.loads(original)
        missing["media"] = ["missing-lesson.wav"]
        lesson.write_text(json.dumps(missing), encoding="utf-8")
        media = command_data(app, "list_lessons")
        assert len(media["lessons"]) == 15 and any("media" in e.lower() for e in media["errors"]), media
        report["missing_media"] = media["errors"]
        changed = json.loads(original)
        changed["version"] = 2
        lesson.write_text(json.dumps(changed), encoding="utf-8")
        second = assess(app, events())
        command_data(app, "save_practice_attempt", {"summary": second})
        history = command_data(app, "get_practice_history")
        assert [item["version"] for item in history] == [1, 2], history
        report["versions"] = [item["version"] for item in history]
        lesson.write_bytes(original)
        restored = command_data(app, "list_lessons")
        assert len(restored["lessons"]) == 16 and restored["errors"] == [], restored
        report["restored"] = "16 lessons; no errors"
        independent_author(app, repo, lesson.parent, report, owned)
    finally:
        lesson.write_bytes(original)
        for path in owned:
            if path.exists():
                path.unlink()
        app.close()
        report["restored_sha256"] = hashlib.sha256(lesson.read_bytes()).hexdigest()
        (root / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    run()
