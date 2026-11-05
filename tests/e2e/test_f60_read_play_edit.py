"""Produce the independent two-bar human exercise through native commands.
The score matches tests/fixtures/f60/independent-phrase.musicxml musically.
Audio is a native synthesizer, not an external model or a device recording.
"""
import hashlib
import json
import uuid
import wave
from pathlib import Path
from pypdf import PdfReader
from test_f56_continuity import Client


def render(client, path):
    queued = client.command("render_to_file", {"file_path": str(path), "start_beat": 0,
        "end_beat": 7, "sample_rate": 48000, "bit_depth": 16})
    client.job(queued["created_id"])
    with wave.open(str(path), "rb") as source:
        assert source.getframerate() == 48000
        assert source.getnframes() >= 168000
        return hashlib.sha256(source.readframes(source.getnframes())).hexdigest()


def run():
    root = Path("tests/temp").resolve() / ("f60-read-play-" + uuid.uuid4().hex)
    root.mkdir(parents=True)
    client = Client(root)
    try:
        client.command("new_project", {"unsaved": "discard"})
        client.command("add_track", {"id": "keys", "name": "Read and play", "type": "midi"})
        client.command("create_midi_region", {"track_id": "keys", "region_id": "phrase", "start_beat": 0, "length_beats": 7})
        events = [(60, 0, 1.5), (64, 1.5, 1/3), (65, 1.5+1/3, 1/3), (67, 1.5+2/3, 1/3), (69, 3, 2)]
        ids = []
        for pitch, onset, duration in events:
            ids.append(client.command("add_midi_note", {"region_id": "phrase", "pitch": pitch,
                "start_beat": onset, "length_beats": duration, "velocity": .6})["created_id"])
        client.command("add_time_signature_event", {"start_beat": 4, "numerator": 3, "denominator": 4})
        client.command("save_project", {"path": str(root / "F60 Read and play.tocco")})
        client.command("export_musicxml", {"file_path": str(root / "read-and-play.musicxml")})
        queued = client.command("export_score_pdf", {"file_path": str(root / "read-and-play.pdf")})
        client.job(queued["created_id"])
        document = PdfReader(root / "read-and-play.pdf", strict=True)
        assert len(document.pages) == 1
        assert len(document.pages[0].get_contents().get_data()) > 100
        before = render(client, root / "before.wav")
        client.command("update_midi_note", {"note_id": ids[-1], "pitch": 71, "start_beat": 3,
            "length_beats": 2, "velocity": .6})
        after = render(client, root / "after.wav")
        assert before != after, "The changed note must change decoded audio"
        client.command("save_project", {"path": str(root / "F60 Changed note.tocco")})
        (root / "exercise.txt").write_text(
            "F60 reading exercise (about five minutes)\n\n"
            "Open read-and-play.pdf and follow before.wav. The first bar has a dotted quarter,\n"
            "an eighth-note triplet, an eighth rest, and A tied into the next bar. The meter\n"
            "changes from 4/4 to 3/4. The final two beats are a rest.\n\n"
            "Open F60 Read and play.tocco in the newly qualified Tocco build. In Score,\n"
            "select the tied A and raise it two semitones. Play it, then Undo. Check that\n"
            "the same note changes in Piano Roll. after.wav is the prepared A-to-B example.\n\n"
            "Observation: Can you read and play this short score, and does changing this\n"
            "note change what you hear? Record the exact answer and any confusing step.\n"
            "Not now and an uncertain answer are valid; this is not a music-quality rating.\n",
            encoding="utf-8")
        evidence = {"expected_events": events, "changed_note": ids[-1], "changed_pitch": 71,
            "before_pcm_sha256": before, "after_pcm_sha256": after, "calls": client.calls,
            "human_observation": "pending", "visual_inspection": "pending"}
        (root / "evidence.json").write_text(json.dumps(evidence, indent=2), encoding="utf-8")
        print("F60 read/play/edit fixture:", root)
    finally:
        client.close()


if __name__ == "__main__":
    run()
