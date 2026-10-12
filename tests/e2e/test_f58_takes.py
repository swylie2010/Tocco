"""F58 actual application route in an isolated song. No audio device/microphone.
Imports three tones, compares choices, auditions without selection, splices one
phrase, Undo/Redo, Save As/reopen, named missing source and source ownership.
Standard wave generation supplies independent marker frames; PCM assertions read
the app's actual rendered WAV. Uses the existing drained, bounded Client.
"""
import hashlib
import json
import math
import os
from pathlib import Path
import struct
import sys
import uuid
import wave

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_f56_continuity import Client


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def source(path, index):
    markers = (24000, 168000, 312000)
    frames = [int(0.15 * 32767 * math.sin(2 * math.pi * (160 + 80 * index) * n / 48000)) for n in range(432000)]
    frames[markers[index]] = 26213
    with wave.open(str(path), 'wb') as output:
        output.setparams((1, 2, 48000, 432000, 'NONE', 'not compressed'))
        output.writeframes(struct.pack('<' + 'h' * len(frames), *frames))


def region(state, region_id):
    return next(r for t in state['tracks'] for r in t['regions'] if r['id'] == region_id)


def render(client, root, name):
    path = root / name
    queued = client.command('render_to_file', {'file_path': str(path), 'start_beat': 0, 'end_beat': 12,
                                               'sample_rate': 48000, 'bit_depth': 16})
    client.job(queued['created_id'])
    with wave.open(str(path), 'rb') as audio:
        assert audio.getnframes() == 288000, (audio.getnframes(), name)
        assert audio.getnchannels() == 2
        raw = audio.readframes(288000)
    values = struct.unpack('<' + 'h' * (len(raw) // 2), raw)
    return values[::2], path


def prepare_sources(client, root):
    client.command('new_project')
    client.command('add_track', {'id': 'target', 'name': 'Three performances', 'type': 'audio'})
    client.command('set_pan', {'track_id': 'target', 'pan': -1})
    for index, name in enumerate(('A', 'B', 'C')):
        path = root / (name + '.wav')
        source(path, index)
        if index:
            client.command('add_track', {'id': name, 'name': 'Donor ' + name, 'type': 'audio'})
            client.command('toggle_mute', {'track_id': name})
        client.command('import_audio_file', {'track_id': 'target' if index == 0 else name, 'file_path': str(path),
            'start_beat': 0, 'region_id': name, 'loop_original_bpm': 120, 'loop_bpm_policy': 'ignore'})
    # Independent offsets: donor B skips two source beats, C four.
    for name, start, end in (('B',2,14),('C',4,16),('A',0,12)):
        client.command('trim_region', {'region_id': name, 'start_beat': start, 'end_beat': end})
    for name in ('B', 'C'):
        client.command('add_take_from_region', {'region_id': 'A', 'source_region_id': name})
    takes = region(client.state(), 'A')['takes']
    assert len(takes) == 3, takes
    return [take['take_id'] for take in takes]


def compare_takes(client, ids):
    for take_id in ids:
        client.command('select_take', {'region_id': 'A', 'take_id': take_id})
        assert region(client.state(), 'A')['active_take_id'] == take_id
    client.command('rename_take', {'region_id': 'A', 'take_id': ids[1], 'label': 'Keep this phrase'})
    selected = region(client.state(), 'A')['active_take_id']
    preview = client.command('audition_take', {'region_id': 'A', 'take_id': ids[0], 'play': False})
    result = client.job(preview['created_id'])
    assert result['frames'] > 0, result
    assert region(client.state(), 'A')['active_take_id'] == selected
    client.command('select_take', {'region_id': 'A', 'take_id': ids[0]})
    return result


def splice_and_history(client, root, ids):
    original, _ = render(client, root, 'original.wav')
    before = client.state()
    client.command('splice_take', {'region_id': 'A', 'splices': [{'split_beat': 4, 'take_id': ids[1]}],
                                  'end_beat': 8, 'crossfade_beats': 0.05})
    comp, path = render(client, root, 'comp.wav')
    assert comp[:96000] == original[:96000], 'material before phrase changed'
    assert comp[192000:] == original[192000:], 'material after phrase changed'
    assert comp[120000] > 22937, 'B marker did not land at timeline beat 5'
    # Export uses a copied song and consumes no musical Undo entry.
    client.command('undo')
    assert region(client.state(), 'A')['active_take_id'] == ids[0]
    assert region(client.state(), 'A')['takes'] == region(before, 'A')['takes']
    client.command('redo')
    redo, _ = render(client, root, 'redo.wav')
    assert redo == comp
    (root / 'as').mkdir()
    client.command('save_project', {'path': str(root / 'as' / 'saved.tocco')})
    client.command('load_project', {'path': str(root / 'as' / 'saved.tocco')})
    reopened, _ = render(client, root / 'as', 'reopened.wav')
    assert reopened == comp
    return comp, path


def typed_refusals(client):
    active = region(client.state(), 'A_comp_2')['active_take_id']
    cases = (
        ({'splices': ['not an object']}, 'splices'),
        ({'splices': [{'split_beat': 'bad', 'take_id': active}]}, 'split_beat'),
        ({'splices': [{'split_beat': 0, 'take_id': active}], 'crossfade_beats': 'bad'}, 'crossfade_beats'),
    )
    replies = []
    for payload, named in cases:
        before = client.state()
        reply = client.raw('dispatch_command', {'command_name': 'splice_take',
            'arguments': dict(payload, region_id='A_comp_2')})
        assert 'error' in reply or reply.get('result', {}).get('success') is False, reply
        assert named in json.dumps(reply), reply
        assert client.state() == before, 'malformed splice mutated the song'
        replies.append(reply)
    return replies


def modes_and_refusal(client):
    client.command('set_midi_recording_mode', {'mode': 'replace'})
    assert client.state()['project_metadata']['midi_overdub'] is False
    client.command('undo')
    assert client.state()['project_metadata']['midi_overdub'] is True
    before = client.state()
    refused = client.call('dispatch_command', {'command_name': 'splice_take', 'arguments': {
        'region_id': 'A_comp_2', 'splices': [{'split_beat': 0, 'take_id': 'wrong_source'}]}})
    assert not refused['success'] and 'wrong_source' in json.dumps(refused), refused
    assert client.state() == before
    return {'wrong_source': refused, 'typed_inputs': typed_refusals(client)}


def run():
    root = Path('tests/temp').resolve() / ('f58-' + uuid.uuid4().hex)
    root.mkdir()
    client = Client(root)
    report = {'scope': 'isolated real application; no hardware or human listening', 'root': str(root)}
    try:
        ids = prepare_sources(client, root)
        preview = compare_takes(client, ids)
        comp, path = splice_and_history(client, root, ids)
        report.update({'take_ids': ids, 'preview': preview, 'ownership': client.command('inspect_take_sources'),
            'comp_sha256': digest(path), 'frames': len(comp), 'outside_unchanged': True,
            'undo_redo_reopen_pcm_equal': True, 'wrong_source_refusal': modes_and_refusal(client),
            'binary_sha256': digest(os.environ.get('TOCCO_TEST_EXE', 'build/Release/Tocco_testing.exe')),
            'calls': client.calls})
        (root / 'report.json').write_text(json.dumps(report, indent=2), encoding='utf-8')
        print(json.dumps(report, indent=2))
    finally:
        client.close()


if __name__ == '__main__':
    run()
