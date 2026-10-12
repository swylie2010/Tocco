"""F57 stage 1 -- the agent's door to the recording setup, through the real app.

Runs Tocco_testing headless in an isolated folder (no microphone, no speakers:
headless opens no audio device). Proves the agent sees the same setup the
Recording Setup window shows, that its switches are the shared undoable
commands, that refusals arrive as sentences, and that the tuner refuses an
input that does not exist instead of inventing a reading.
"""
import sys
import json
import uuid
from pathlib import Path
sys.path.insert(0, str(Path('tests/e2e').resolve()))
from test_f56_continuity import Client


def track(state, track_id):
    return next(t for t in state['tracks'] if t['id'] == track_id)


root = Path('tests/temp').resolve() / ('f57-setup-' + uuid.uuid4().hex)
root.mkdir()
client = Client(root)
try:
    client.command('new_project')
    client.command('add_track', {'id': 'voice', 'name': 'Vocals', 'type': 'audio'})
    client.command('add_track', {'id': 'keys', 'name': 'Keys', 'type': 'midi'})

    before = client.call('get_record_setup')
    assert before['can_record'] is False, before                 # nothing armed yet
    assert 'No track is armed' in before['refusal'], before
    assert before['device']['open'] is False, before              # headless: no device
    rows = {t['track_id']: t for t in before['tracks']}
    assert rows['voice']['monitoring'] is True and rows['voice']['stereo'] is False, rows
    assert rows['voice']['activity'] == 'input missing', rows     # no device, so no input 1
    assert rows['keys']['midi_channel'] == 0, rows

    client.command('arm_track', {'track_id': 'voice', 'arm': True})
    client.command('set_track_monitor', {'track_id': 'voice', 'monitor': False})
    client.command('set_track_input_width', {'track_id': 'voice', 'channels': 2})
    client.command('set_track_midi_channel', {'track_id': 'keys', 'channel': 2})
    after = client.call('get_record_setup')
    rows = {t['track_id']: t for t in after['tracks']}
    assert after['can_record'] is True and after['refusal'] == '', after
    assert rows['voice']['armed'] is True and rows['voice']['monitoring'] is False, rows
    assert rows['voice']['stereo'] is True and rows['voice']['input'].endswith('(stereo)'), rows
    assert rows['keys']['midi_channel'] == 2, rows
    assert 'Recording starts at bar 1, beat 1' in after['start_plan'], after
    assert after['feedback_warning'] == '', after                  # no route to howl

    state = client.state()
    assert track(state, 'voice')['monitor_input'] is False, track(state, 'voice')
    assert track(state, 'voice')['input_channel_count'] == 2, track(state, 'voice')
    assert track(state, 'keys')['midi_channel'] == 2, track(state, 'keys')

    client.command('undo')                                          # the MIDI channel
    assert track(client.state(), 'keys')['midi_channel'] == 0

    refused = client.raw('dispatch_command', {'command_name': 'set_track_monitor',
                                              'arguments': {'track_id': 'keys', 'monitor': True}})
    refused_text = json.dumps(refused)
    assert 'audio tracks only' in refused_text, refused

    no_input = client.raw('get_tuner_reading', {'input': 1})
    assert 'error' in no_input and 'does not exist' in no_input['error']['message'], no_input

    print(json.dumps({'before': before, 'after': after, 'refused': refused, 'tuner': no_input}, indent=2))
finally:
    client.close()
