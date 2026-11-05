"""F78 real-app lesson practice, explicit events and generated mono audio.
Run through run.ps1. Two isolated app launches, no hardware/user recordings/model.
Reports and the authored 8-second sine fixture remain under tests/temp/f78-e2e-*.
"""
import json
import math
import struct
import sys
import uuid
import wave
from pathlib import Path
from test_f72_take_away import App


def decode(text, context):
    """The command envelope may append song-health text after its JSON value."""
    try:
        return json.JSONDecoder().raw_decode(text.lstrip())[0]
    except (ValueError, TypeError) as error:
        raise AssertionError(f"F78 {context}: invalid JSON {text[:1000]!r}") from error


def command_data(app, name, args=None):
    return decode(app.text(app.command(name, args)), name)


def state(app):
    return decode(app.text(app.call("get_shadow_state")), "shadow state")


def events(notes=(60, 60, 60, 60), times=(0, 2, 4, 6)):
    return [{"note": note, "seconds": seconds, "confidence": 1, "cents": 0}
            for note, seconds in zip(notes, times)]


def assess(app, performed, **changes):
    args = {"lesson_id": "piano-01", "tempo_bpm": 60, "events": performed,
            "device_available": True, "permission_granted": True, "signal_present": True}
    args.update(changes)
    return command_data(app, "assess_lesson", args)


def verify_feedback(app, report):
    """Literal middle-C starts are independently specified at 0,2,4,6 seconds."""
    cases = {
        "correct": (events(), {"matched": 4, "missed": 0, "extra": 0, "late": 0}),
        "wrong": (events((60, 61, 60, 60)), {"matched": 3, "missed": 1, "extra": 1}),
        "missing": (events()[:3], {"matched": 3, "missed": 1, "extra": 0}),
        "late": (events(times=(0, 2.2, 4, 6)), {"matched": 3, "late": 1, "missed": 0}),
    }
    report["feedback"] = {}
    for name, (performed, expected) in cases.items():
        result = assess(app, performed)
        assert result["status"] == "assessed", (name, result)
        for key, value in expected.items():
            assert result[key] == value, ("F78 incorrect-performance fixture", name, key, result)
        report["feedback"][name] = result
    for flag in ("signal_present", "permission_granted", "device_available"):
        result = assess(app, [], **{flag: False})
        assert result["status"] == "not_assessed" and result["missed"] == 0, (flag, result)
        report["feedback"][flag] = result
    chord = assess(app, [], lesson_id="guitar-06")
    assert chord["status"] == "not_assessed" and "Polyphonic" in chord["reason"], chord
    compensated = assess(app, events(times=(.1, 2.1, 4.1, 6.1)), input_compensation_seconds=.1)
    assert compensated["matched"] == 4 and compensated["input_compensation_seconds"] == .1, compensated
    report["feedback"]["compensated"] = compensated
    assert command_data(app, "get_practice_history") == [], "Assessment must not automatically save history"


def verify_import(app, song, report):
    app.command("new_project", {"unsaved": "discard"})
    app.command("add_track", {"id": "existing", "name": "Keep me", "type": "midi"})
    created = app.command("open_lesson", {"lesson_id": "piano-01"})["created_id"]
    tracks = state(app)["tracks"]
    lesson = next(track for track in tracks if track["id"] == created)
    assert [note["pitch"] for note in lesson["regions"][0]["midi_notes"]] == [60, 60, 60, 60], lesson
    app.command("undo")
    assert [track["id"] for track in state(app)["tracks"]] == ["existing"]
    app.command("redo")
    assert any(track["id"] == created for track in state(app)["tracks"])
    app.command("save_project", {"path": str(song)})
    report["import"] = {"track_id": created, "pitches": [60, 60, 60, 60], "undo_redo": "passed"}
    return created


def verify_history(app, profile, report):
    first = assess(app, events())
    first["recording"] = "DO_NOT_RETAIN_PCM"
    command_data(app, "save_practice_attempt", {"summary": first})
    second = assess(app, events(times=(0, 1, 2, 3)), tempo_bpm=120)
    command_data(app, "save_practice_attempt", {"summary": second})
    history = command_data(app, "get_practice_history")
    assert len(history) == 2, history
    assert [entry["tempo_bpm"] for entry in history] == [60, 120], history
    assert all(entry["version"] == 1 and entry["task_id"] == "main" for entry in history), history
    assert "DO_NOT_RETAIN_PCM" not in (profile / "practice-history.json").read_text(encoding="utf-8-sig")
    report["history"] = history
    report["changed_version"] = "Covered by native service regression; this E2E does not modify installed lessons"


def write_guitar(path):
    """Open high E: authored onsets 0,2,4,6 seconds, 0.8-second notes; 44.1k mono PCM."""
    rate = 44100
    frames = bytearray()
    for index in range(rate * 8):
        seconds = index / rate
        phase = seconds % 2
        amplitude = .4 if phase < .8 else 0
        sample = amplitude * math.sin(2 * math.pi * 329.6275569 * seconds)
        frames.extend(struct.pack("<h", round(sample * 32767)))
    with wave.open(str(path), "wb") as output:
        output.setparams((1, 2, rate, 0, "NONE", "not compressed"))
        output.writeframes(frames)


def verify_audio(app, root, report):
    source = root / "original-open-E.wav"
    write_guitar(source)
    before = source.read_bytes()
    queued = app.command("assess_lesson_audio", {"lesson_id": "guitar-01", "path": str(source), "tempo_bpm": 60, "monophonic_confirmed": True})
    job = app.job(queued["created_id"], seconds=125)
    assert job["status"].lower() == "done", job
    result = decode(job["result_ref"], "audio assessment job")
    assert result["status"] == "assessed" and result["matched"] == 4, result
    assert result["missed"] == 0 and result["extra"] == 0, result
    assert source.read_bytes() == before, "Assessment changed original audio"
    report["audio"] = result
    refused = app.command("assess_lesson_audio", {"lesson_id": "guitar-01", "path": str(source),
                                                "tempo_bpm": 60, "monophonic_confirmed": False})
    refused_job = app.job(refused["created_id"], seconds=125)
    assert refused_job["status"].lower() == "done", refused_job
    refusal = decode(refused_job["result_ref"], "undeclared monophonic audio")
    assert refusal["status"] == "not_assessed", refusal
    assert refusal["matched"] == 0 and refusal["missed"] == 0, refusal
    assert refusal["reason"], refusal
    report["audio_monophonic_not_confirmed"] = refusal


def run():
    root = Path("tests/temp").resolve() / ("f78-e2e-" + uuid.uuid4().hex)
    root.mkdir(parents=True)
    profile = root / "profile"
    song = root / "lesson.tocco"
    report = {"root": str(root), "human_review": "pending; no novice/teacher acceptance claimed"}
    app = App(root, profile)
    try:
        catalogue = command_data(app, "list_lessons")
        assert catalogue["status"] == "ok" and len(catalogue["lessons"]) == 16, catalogue
        assert catalogue["errors"] == [], catalogue
        assert sum(lesson["instrument"] == "piano" for lesson in catalogue["lessons"]) == 8
        assert sum(lesson["instrument"] == "guitar" for lesson in catalogue["lessons"]) == 8
        report["catalogue_count"] = 16
        created = verify_import(app, song, report)
        verify_feedback(app, report)
        verify_history(app, profile, report)
        verify_audio(app, root, report)
    finally:
        app.close()
        (root / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    app = App(root, profile)
    try:
        app.command("load_project", {"unsaved": "discard", "path": str(song)})
        lesson = next(track for track in state(app)["tracks"] if track["id"] == created)
        assert len(lesson["regions"][0]["midi_notes"]) == 4, lesson
        assert len(command_data(app, "get_practice_history")) == 2
        app.command("delete_practice_history")
        assert command_data(app, "get_practice_history") == []
        assert not (profile / "practice-history.json").exists()
        report["reopen_and_delete"] = "passed"
    finally:
        app.close()
        (root / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    try:
        run()
    except Exception as failure:
        print("F78 E2E FAILED: " + repr(failure)[:3000])
        sys.exit(1)


