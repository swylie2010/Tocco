"""Post-runway 2026-11-01: every tool answers in its OWN words.

The reply text came from the undo stack's last result message, which nothing cleared between
tools. A tool that writes none answered with whatever an EARLIER tool left there:
list_plugins replied with the guitar-rig catalogue, export_stems with "Score export queued",
archive_project with the restore's sentence. And read tools whose answer is plain text
(list_tempo_map, list_plugins, get_automation_mode) said only "Command executed successfully.",
the answer riding in created_id, which an MCP client does not show the model.

Native client, no model, no hardware. Its temp folder is removed at the end.
"""
import shutil
import sys
import uuid
from pathlib import Path

from test_f72_take_away import App

RIG_MARK = "No rig (clean DI)"


def text(result):
    return result["content"][0]["text"]


def run():
    root = Path("tests/temp").resolve() / ("post-runway-replies-" + uuid.uuid4().hex)
    root.mkdir(parents=True)
    app = App(root, root / "profile")
    try:
        app.command("new_project", {"unsaved": "discard"})
        app.command("add_track", {"id": "keys", "type": "midi", "name": "Keys"})
        app.command("add_tempo_event", {"start_beat": 8, "bpm": 96})
        assert RIG_MARK in text(app.call("list_rigs"))
        replies = {
            "list_tempo_map": text(app.call("list_tempo_map")),
            "list_plugins": text(app.call("list_plugins")),
            "get_automation_mode": text(app.call("get_automation_mode", {"track_id": "keys"})),
        }
        for name, reply in replies.items():
            assert RIG_MARK not in reply, (name, "answered with list_rigs' text", reply[:200])
        assert "bpm=96" in replies["list_tempo_map"], replies["list_tempo_map"][:300]
        assert "PLUGINS FOUND" in replies["list_plugins"], replies["list_plugins"][:300]
        assert replies["get_automation_mode"].startswith("Read"), replies["get_automation_mode"][:300]
        # A queued job answers for itself, not with the previous job's sentence.
        app.command("create_midi_region", {"track_id": "keys", "region_id": "r", "start_beat": 0, "length_beats": 4})
        app.call("add_notes", {"region_id": "r", "notes": [{"pitch": 60, "start_beat": 0, "length_beats": 1}]})
        out = root / "out"
        out.mkdir()
        assert "Score export queued" in text(app.call("export_score_pdf", {"file_path": str(out / "s.pdf")}))
        stems = text(app.call("export_stems", {"destination_folder": str(out / "stems"), "end_beat": 4}))
        assert "Score export" not in stems, stems[:300]
        print("POST-RUNWAY REPLIES PASSED: " + "; ".join(n + " -> " + r[:40].replace("\n", " | ")
                                                    for n, r in replies.items()) + "; export_stems -> " + stems[:40])
    finally:
        app.close()
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    try:
        run()
    except AssertionError as failure:
        print("POST-RUNWAY REPLIES FAILED: " + repr(failure)[:2000])
        sys.exit(1)
