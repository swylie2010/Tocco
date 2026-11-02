"""F67 public agent route: patch controls and the arpeggiator through the real app over MCP.

Isolated temporary project root, no personal audio, no device. The arpeggio oracle is worked
by hand: at 120 BPM an eighth note is 0.25 s, so a held C-major chord (C4 E4 G4, a sine
synth) is heard at 0, 0.25, 0.5, 0.75 s as 261.6, 329.6, 392.0, 261.6 Hz -- measured from the
exported WAV, never from Tocco's own arithmetic. Run only through run.ps1.
"""
import json
import struct
import uuid
import wave
from pathlib import Path

from test_f56_continuity import Client

C4, E4, G4 = 261.63, 329.63, 392.0


def payload(result):
    """A read-only tool's JSON, ignoring the health sentence the server appends after it."""
    text = result['content'][0]['text']
    value, _ = json.JSONDecoder().raw_decode(text)
    return value


def refused(client, name, args, words):
    reply = client.call('dispatch_command', {'command_name': name, 'arguments': args})
    text = json.dumps(reply)
    assert reply.get('success') is False and words in text, (name, text)


def render(client, root, name, end_beat=4):
    path = root / (name + '.wav')
    queued = client.command('render_to_file', {'file_path': str(path), 'start_beat': 0, 'end_beat': end_beat,
                                               'sample_rate': 44100, 'bit_depth': 16})
    client.job(queued['created_id'])
    with wave.open(str(path), 'rb') as source:
        pcm = source.readframes(source.getnframes())
        channels = source.getnchannels()
    return list(struct.unpack('<' + 'h' * (len(pcm) // 2), pcm))[::channels]


def heard(samples):
    """Onsets after silence (seconds) and the pitch of each note from whole periods."""
    notes, quiet, i = [], 1000, 0
    while i < len(samples):
        loud = abs(samples[i]) > 100
        if loud and quiet >= 300:
            end, silent = i, 0
            while end < len(samples) and silent < 300:
                silent = 0 if abs(samples[end]) > 100 else silent + 1
                end += 1
            ups = [j for j in range(i + 100, end - 400) if samples[j] < 0 <= samples[j + 1]]
            hz = (len(ups) - 1) / ((ups[-1] - ups[0]) / 44100) if len(ups) > 2 else 0
            notes.append((i / 44100, hz))
            i, quiet = end, 300
            continue
        quiet = 0 if loud else quiet + 1
        i += 1
    return notes


def check_arpeggio(notes):
    expected = [(0.0, C4), (0.25, E4), (0.5, G4), (0.75, C4)]
    assert len(notes) >= 4, notes
    for (t, hz), (want_t, want_hz) in zip(notes, expected):
        assert abs(t - want_t) < 0.003 and abs(hz - want_hz) / want_hz < 0.03, (notes, expected)
    return [{'seconds': t, 'hz': hz} for t, hz in notes[:8]]


def controls_session(client, report):
    client.command('add_track', {'id': 'lead', 'name': 'Lead', 'type': 'midi'})
    client.command('set_track_instrument', {'track_id': 'lead', 'preset': 'saw_lead'})
    listing = payload(client.command('list_patch_controls', {'track_id': 'lead'}))
    controls = listing['patch_controls']['controls']
    assert [c['id'] for c in controls] == ['width', 'echo', 'release'], controls
    assert all(r['available'] and r['agrees'] for c in controls for r in c['resolved']), controls
    client.command('set_patch_control', {'track_id': 'lead', 'control_id': 'echo', 'value': 1.0})
    echo = next(c for c in payload(client.command('list_patch_controls', {'track_id': 'lead'}))['patch_controls']['controls'] if c['id'] == 'echo')
    assert abs(echo['resolved'][0]['value_on_track'] - 0.4) < 1e-4, echo
    refused(client, 'set_patch_control', {'track_id': 'lead', 'control_id': 'wobble', 'value': 1}, 'width, echo, release')
    target = echo['targets'][0]['parameter_id']
    refused(client, 'edit_patch_control_map', {'track_id': 'lead', 'control_id': 'width', 'action': 'set_target',
                                               'parameter_id': target, 'min': 0, 'max': 0.3}, 'would both move')
    client.command('record_patch_control_motion', {'track_id': 'lead', 'control_id': 'echo',
                                                   'points': [{'beat': 0, 'value': 0}, {'beat': 4, 'value': 1}]})
    refused(client, 'record_patch_control_motion', {'track_id': 'lead', 'control_id': 'release',
                                                    'points': [{'beat': 0, 'value': 0}, {'beat': 4, 'value': 1}]}, 'cannot be automated')
    client.command('undo')
    client.command('undo')
    after = next(c for c in payload(client.command('list_patch_controls', {'track_id': 'lead'}))['patch_controls']['controls'] if c['id'] == 'echo')
    assert abs(after['value'] - 0.5) < 1e-6, after   # two Undos: the motion, then the move
    report['controls'] = {'listed': [c['label'] for c in controls], 'echo_target': target}


def arpeggio_session(client, root, report):
    client.command('add_track', {'id': 'arp', 'name': 'Arp', 'type': 'midi'})
    client.command('set_track_instrument', {'track_id': 'arp', 'attack': 0.01, 'decay': 0.05, 'sustain': 1.0,
                                            'release': 0.01, 'wave_shape': 0})
    client.command('create_midi_region', {'track_id': 'arp', 'start_beat': 0, 'length_beats': 4, 'region_id': 'chord'})
    client.command('add_notes', {'region_id': 'chord', 'notes': [
        {'note_id': 'c', 'pitch': 60, 'start_beat': 0, 'length_beats': 4},
        {'note_id': 'e', 'pitch': 64, 'start_beat': 0, 'length_beats': 4},
        {'note_id': 'g', 'pitch': 67, 'start_beat': 0, 'length_beats': 4}]})
    client.command('toggle_mute', {'track_id': 'lead'})   # the controls session left it playing: mute it
    refused(client, 'set_arpeggiator', {'track_id': 'arp', 'gate': 5}, 'gate must be')
    client.command('set_arpeggiator', {'track_id': 'arp', 'enabled': True, 'mode': 'up', 'rate': '1/8', 'gate': 0.5})
    live = render(client, root, 'arpeggio')
    report['arpeggio_heard'] = check_arpeggio(heard(live))
    captured = client.command('capture_arpeggio', {'region_id': 'chord'})
    assert captured.get('created_id'), captured
    baked = render(client, root, 'captured')
    assert baked == live, 'Capture as MIDI changed what is heard'
    region = next(t for t in client.state()['tracks'] if t['id'] == 'arp')['regions'][0]
    assert len(region['midi_notes']) == 8 and len(region['takes']) == 2, region
    saved = root / 'f67.tocco'
    client.command('save_project', {'path': str(saved)})
    client.command('load_project', {'path': str(saved)})
    arp = next(t for t in client.state()['tracks'] if t['id'] == 'arp')['arpeggiator']
    assert arp['enabled'] and arp['rate'] == '1/8' and arp['mode'] == 'up', arp
    assert render(client, root, 'reopened') == live, 'The reopened song plays differently'
    report['capture_take'] = captured['created_id']


def main():
    root = Path('tests/temp').resolve() / ('f67-' + uuid.uuid4().hex)
    root.mkdir(parents=True)
    client = Client(root)
    report = {'root': str(root)}
    try:
        client.command('new_project')
        controls_session(client, report)
        arpeggio_session(client, root, report)
        report.update(status='passed', calls=client.calls, human_listening='pending')
        (root / 'report.json').write_text(json.dumps(report, indent=2), encoding='utf-8')
        print('F67_SOUND_CONTROLS_PASS', root / 'report.json', 'calls', len(client.calls))
    except Exception as error:
        report.update(status='failed', error=repr(error), calls=client.calls)
        (root / 'report.json').write_text(json.dumps(report, indent=2), encoding='utf-8')
        print('F67_SOUND_CONTROLS_FAIL', root / 'report.json', repr(error), flush=True)
        raise
    finally:
        client.close()


if __name__ == '__main__':
    main()
