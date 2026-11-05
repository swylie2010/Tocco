"""F60 native multipage export; isolate app data and use system Edge discovery.
Checks parsed pages and preserves artifacts for actual raster inspection.
The selected executable may be an isolated installation; no clean-machine claim.
"""
import hashlib
import json
import time
import uuid
from pathlib import Path
from pypdf import PdfReader
from test_f56_continuity import Client
from harness import parse_or_fail


def completed(client, identity):
    deadline = time.monotonic() + 90
    while time.monotonic() < deadline:
        job = parse_or_fail(client.call("get_job", {"job_id": identity})["content"][0]["text"], "F60 PDF job")
        if job["status"].lower() not in ("queued", "running"):
            assert job["status"].lower() == "done", job
            return job
        time.sleep(.05)
    raise AssertionError("F60 PDF export exceeded 90 seconds; inspect job and app logs")


def run():
    root = Path("tests/temp").resolve() / ("f60-print-" + uuid.uuid4().hex)
    root.mkdir(parents=True)
    output_dir = root / ("Long score destination " * 3).strip() / ("Another destination segment " * 2).strip()
    output_dir.mkdir(parents=True)
    client = Client(root)
    try:
        client.command("new_project", {"unsaved": "discard"})
        client.command("add_track", {"id": "keys", "name": "Piano", "type": "midi"})
        client.command("create_midi_region", {"track_id": "keys", "region_id": "score", "start_beat": 0, "length_beats": 320})
        notes = [{"pitch": 60 + (i % 8), "start_beat": i, "length_beats": .75, "velocity": .5} for i in range(320)]
        client.command("add_notes", {"region_id": "score", "notes": notes})
        client.command("save_project", {"path": str(root / "Étude — 夜.tocco")})
        pdf = output_dir / ("Étude — 夜 " + "score " * 10 + ".pdf")
        assert len(str(pdf)) > 260
        queued = client.command("export_score_pdf", {"file_path": str(pdf)})
        job = completed(client, queued["created_id"])
        document = PdfReader(pdf, strict=True)
        assert len(document.pages) >= 2, len(document.pages)
        for index, page in enumerate(document.pages, 1):
            assert page.get_contents() is not None and len(page.get_contents().get_data()) > 100
            assert 590 < float(page.mediabox.width) < 600
            assert 837 < float(page.mediabox.height) < 847
            assert f"{index} / {len(document.pages)}" in page.extract_text()
        assert "Étude — 夜" in document.pages[0].extract_text()
        assert not list(output_dir.glob(".tocco-score-*"))
        assert not list(output_dir.glob(".tocco-pdf-*"))
        result = {"pdf": str(pdf), "sha256": hashlib.sha256(pdf.read_bytes()).hexdigest(),
                  "pages": len(document.pages), "job": job, "calls": client.calls,
                  "visual_inspection": "pending", "clean_machine": "not performed"}
        (root / "evidence.json").write_text(json.dumps(result, indent=2, ensure_ascii=False), encoding="utf-8")
        print(json.dumps(result, indent=2))
    finally:
        client.close()


if __name__ == "__main__":
    run()
