"""F57 stage 3 -- the agent's door to takes a crash left recording, through the real app.

Runs Tocco_testing headless in an isolated folder. Leaves in the song's
recorded_audio folder exactly what a crash leaves -- a take whose WAV header
still claims 0 frames, beside its recovery marker -- then proves the agent:
lists it with the seconds really on disk, is refused a choice that is not one,
adds it as a new region (one Undo step) from a repaired copy without touching
the original, is not offered it twice, and that Undo takes the region away.
Nothing here arms, monitors or records.
"""
import sys
import json
import uuid
import wave
import struct
from pathlib import Path
sys.path.insert(0, str(Path('tests/e2e').resolve()))
from test_f56_continuity import Client


def text_of(result):
    return result['content'][0]['text']


def json_of(result):
    # The reply may carry the song's health line after the JSON; read only the JSON.
    return json.JSONDecoder().raw_decode(text_of(result))[0]


def crashed_take(path, frames):
    """A 16-bit mono 44.1 kHz WAV whose data-size field says 0, like a crash leaves it."""
    with wave.open(str(path), 'wb') as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(44100)
        w.writeframes(struct.pack('<h', 8000) * frames)
    raw = bytearray(path.read_bytes())
    data_at = raw.index(b'data')
    raw[data_at + 4:data_at + 8] = b'\x00\x00\x00\x00'
    path.write_bytes(bytes(raw))


root = Path('tests/temp').resolve() / ('f57-recovery-' + uuid.uuid4().hex)
root.mkdir()
client = Client(root)
try:
    client.command('new_project')
    client.command('add_track', {'id': 'voice', 'name': 'Vocals', 'type': 'audio'})
    song = root / 'song.tocco'
    client.command('save_project', {'path': str(song)})

    recorded = root / 'recorded_audio'
    recorded.mkdir(exist_ok=True)
    take = recorded / 'track_voice_20261006_crash.wav'
    crashed_take(take, 88200)                                   # two seconds on disk
    original = take.read_bytes()
    (recorded / (take.name + '.recording.json')).write_text(json.dumps({
        'song': 'song.tocco', 'track_id': 'voice', 'track_name': 'Vocals', 'take_file': take.name,
        'first_pass_start_beat': 4.0, 'later_pass_start_beat': 4.0, 'latency_seconds': 0.0,
        'started_at': '2026-10-06T06:00:00'}))

    listed = json_of(client.command('list_interrupted_takes'))['interrupted_takes']
    assert len(listed) == 1, listed
    assert listed[0]['track_name'] == 'Vocals' and abs(listed[0]['seconds_on_disk'] - 2.0) < 1e-6, listed

    refused = client.raw('dispatch_command', {'command_name': 'recover_interrupted_takes',
                                              'arguments': {'choice': 'maybe'}})
    assert "choice must be 'add' or 'leave_out'" in json.dumps(refused), refused

    added = text_of(client.command('recover_interrupted_takes', {'choice': 'add'}))
    assert 'still recording when Tocco closed: Vocals 0:02' in added, added
    regions = next(t for t in client.state()['tracks'] if t['id'] == 'voice')['regions']
    assert len(regions) == 1 and abs(regions[0]['start_beat'] - 4.0) < 1e-9, regions
    assert take.read_bytes() == original                         # the original is never touched
    assert (recorded / 'track_voice_20261006_crash_recovered.wav').exists()
    assert json_of(client.command('list_interrupted_takes'))['interrupted_takes'] == []

    client.command('undo')
    regions = next(t for t in client.state()['tracks'] if t['id'] == 'voice')['regions']
    assert regions == [], regions

    print(json.dumps({'listed': listed, 'added': added, 'refused': refused}, indent=2))
finally:
    client.close()
