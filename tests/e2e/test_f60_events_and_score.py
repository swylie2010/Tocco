"""F60 event oracle through the native command route and portable files.
Uses the existing drained IPC harness. Isolated song, no hardware or AI calls.
The tiny MIDI decoder reads raw events (no library note-pair repair).
"""
import json
import struct
import uuid
from pathlib import Path
from xml.etree import ElementTree as ET
from test_f56_continuity import Client


def vlq(data, offset):
    value = 0
    for _ in range(4):
        byte = data[offset]
        offset += 1
        value = value * 128 + (byte & 127)
        if byte < 128:
            return value, offset
    raise AssertionError("Malformed MIDI variable integer")


def events(path):
    """Read track messages at absolute ticks without matching same-pitch notes."""
    data = path.read_bytes()
    assert data[:4] == b"MThd"
    _, tracks, division = struct.unpack(">HHH", data[8:14])
    assert division == 960
    offset = 14
    result = []
    for track in range(tracks):
        assert data[offset:offset + 4] == b"MTrk"
        size = struct.unpack(">I", data[offset + 4:offset + 8])[0]
        end = offset + 8 + size
        offset += 8
        tick, running = 0, 0
        while offset < end:
            delta, offset = vlq(data, offset)
            tick += delta
            status = data[offset]
            if status >= 128:
                offset += 1
                running = status
            else:
                status = running
            if status == 255:
                offset += 1
                length, offset = vlq(data, offset)
                offset += length
            elif status in (240, 247):
                length, offset = vlq(data, offset)
                offset += length
            else:
                length = 1 if status & 240 in (192, 208) else 2
                message = list(data[offset:offset + length])
                result.append((track, tick, status & 240, message))
                offset += length
    return result


def run():
    root = Path("tests/temp").resolve() / ("f60-" + uuid.uuid4().hex)
    root.mkdir(parents=True)
    client = Client(root)
    try:
        client.command("new_project", {"unsaved": "discard"})
        client.command("add_track", {"id": "keys", "name": "Piano", "type": "midi"})
        client.command("create_midi_region", {"track_id": "keys", "region_id": "phrase", "start_beat": 4, "length_beats": 4})
        ids = []
        for pitch, start, duration, velocity in ((60, .13, .61, .5), (60, .47, 1.13, .75),
                (64, 2, 1 / 3, .6), (65, 7 / 3, 1 / 3, .6), (66, 8 / 3, 1 / 3, .6)):
            note = client.command("add_midi_note", {"region_id": "phrase", "pitch": pitch,
                "start_beat": start, "length_beats": duration, "velocity": velocity})
            ids.append(note["created_id"])
        client.command("quantize_midi_region", {"region_id": "phrase", "grid_beats": .25, "note_ids": [ids[0]]})
        for beat, kind, number, value in ((.25, 0, 64, 127), (1.75, 0, 64, 0), (2, 1, 0, .5), (3, 1, 0, 0)):
            client.command("add_midi_controller_event", {"region_id": "phrase", "beat": beat,
                "type": kind, "num": number, "value": value})
        client.command("save_project", {"path": str(root / "Étude F60.tocco")})
        before = (root / "Étude F60.tocco").read_bytes()
        client.command("export_midi_file", {"file_path": str(root / "phrase.mid")})
        actual = events(root / "phrase.mid")
        # Whole-tick tolerance reflects only SMF's 960 ticks/quarter resolution.
        ons = [t for _, t, status, values in actual if status == 144 and values[0] == 60 and values[1]]
        offs = [t for _, t, status, values in actual if values[0] == 60 and (status == 128 or (status == 144 and not values[1]))]
        assert ons == [4080, 4291], ons
        assert len(offs) == 2 and abs(offs[0] - 4665.6) <= .5 and offs[1] == 5376, offs
        controls = [(t, values) for _, t, status, values in actual if status == 176 and values[0] == 64]
        assert (4080, [64, 127]) in controls and (5520, [64, 0]) in controls, controls
        bends = [(t, values[0] + 128 * values[1]) for _, t, status, values in actual if status == 224]
        assert (5760, 12288) in bends and (6720, 8192) in bends, bends
        client.command("export_musicxml", {"file_path": str(root / "phrase.musicxml")})
        xml = ET.parse(root / "phrase.musicxml")
        for note_id in ids[2:]:
            node = xml.find(f".//note[@id='{note_id}']")
            assert node is not None and node.findtext("duration") == "8"
            assert node.findtext("time-modification/actual-notes") == "3"
        assert (root / "Étude F60.tocco").read_bytes() == before
        (root / "evidence.json").write_text(json.dumps({"events": actual, "ids": ids,
            "calls": client.calls}, indent=2), encoding="utf-8")
        print("F60 event oracle passed:", root)
    finally:
        client.close()


if __name__ == "__main__":
    run()
