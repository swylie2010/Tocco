"""F68 public agent route: the mixer, automation and freeze through the real app over MCP.
Isolated temporary project root, no personal audio, no device. Every oracle is worked by hand
from a generated tone -- a 0.5-peak 440 Hz sine, 120 BPM, so one beat is 0.5 s -- and measured
from the exported WAV, never from Tocco's own arithmetic:
  - hard left through a bus: the right channel is silent, the left is 0.5;
  - a volume step to -12 dB at beat 2 (1.0 s): 0.5 before, 0.5 * 10^(-12/20) = 0.1256 after;
  - a fresh freeze compares as no audible difference; Write mode is refused by name;
  - a step whose point ids sort the wrong way as text still plays forwards after load, Undo and
    a section move;
  - a step exactly on a section boundary leaves both sections flat when they are reordered or
    one is copied.
Run only through run.ps1.
"""
import json
import math
import struct
import time
import uuid
import wave
from pathlib import Path

from test_f56_continuity import Client

RATE = 44100
MINUS_12 = 0.5 * 10 ** (-12 / 20)   # 0.12559


def payload(result):
    """A read-only tool's JSON, ignoring the health sentence the server appends after it."""
    text = result['content'][0]['text']
    try:
        value, _ = json.JSONDecoder().raw_decode(text)
    except json.JSONDecodeError as error:
        raise AssertionError('not JSON: ' + text[:300]) from error
    return value


def write_tone(path, seconds=4.0):
    frames = int(seconds * RATE)
    samples = [int(round(0.5 * 32767 * math.sin(2 * math.pi * 440 * n / RATE))) for n in range(frames)]
    with wave.open(str(path), 'wb') as out:
        out.setparams((1, 2, RATE, frames, 'NONE', 'not compressed'))
        out.writeframes(struct.pack('<' + 'h' * frames, *samples))


def render(client, root, name, end_beat=4):
    """Exports [0, end_beat) as 16-bit stereo; returns (left, right) as floats."""
    path = root / (name + '.wav')
    queued = client.command('render_to_file', {'file_path': str(path), 'start_beat': 0, 'end_beat': end_beat,
                                               'sample_rate': RATE, 'bit_depth': 16})
    client.job(queued['created_id'])
    with wave.open(str(path), 'rb') as source:
        assert source.getnchannels() == 2, source.getnchannels()
        pcm = struct.unpack('<' + 'h' * (source.getnframes() * 2), source.readframes(source.getnframes()))
    return [s / 32767 for s in pcm[0::2]], [s / 32767 for s in pcm[1::2]]


def level(channel, start_s, seconds=0.1):
    """Linear peak amplitude of the 440 Hz component over a window of whole cycles."""
    start, count = int(start_s * RATE), int(seconds * RATE)
    re = sum(channel[start + i] * math.cos(2 * math.pi * 440 * (start + i) / RATE) for i in range(count))
    im = sum(channel[start + i] * math.sin(2 * math.pi * 440 * (start + i) / RATE) for i in range(count))
    return 2 * math.hypot(re, im) / count


def wait_for(client, condition, what, seconds=60):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        state = client.state()
        if condition(state):
            return state
        time.sleep(0.1)
    raise AssertionError('F68: timed out waiting for ' + what)


def track(state, track_id):
    return next(t for t in state['tracks'] if t['id'] == track_id)


def mixer_session(client, root, report):
    write_tone(root / 'tone.wav')
    client.command('add_track', {'id': 'a', 'type': 'audio', 'name': 'Tone'})
    client.command('import_audio_file', {'track_id': 'a', 'region_id': 'tone', 'file_path': str(root / 'tone.wav'),
                                         'start_beat': 0, 'loop_original_bpm': 120, 'loop_bpm_policy': 'ignore'})
    client.command('add_bus_track', {'name': 'Room'})
    bus = next(t['id'] for t in client.state()['tracks'] if t['type'] == 'bus')
    client.command('set_pan', {'track_id': 'a', 'pan': -1.0})
    client.command('set_track_output', {'track_id': 'a', 'output_track_id': bus})
    left, right = render(client, root, 'hard_left_via_bus')
    report['hard_left_via_bus'] = {'left': level(left, 1.0), 'right_peak': max(abs(s) for s in right)}
    assert abs(level(left, 1.0) - 0.5) < 0.005, report['hard_left_via_bus']
    assert max(abs(s) for s in right) <= 1 / 32767, report['hard_left_via_bus']

    for beat, value in ((0, 0.0), (2, 0.0), (2, -12.0)):
        client.command('add_automation_point', {'track_id': 'a', 'parameter_id': 'volume', 'beat': beat, 'value': value})
    left, _ = render(client, root, 'step_via_bus')
    report['step_via_bus'] = {'before': level(left, 0.8), 'after': level(left, 1.2)}
    assert abs(level(left, 0.8) - 0.5) < 0.005, report['step_via_bus']
    assert abs(level(left, 1.2) - MINUS_12) < 0.002, report['step_via_bus']

    mix = payload(client.call('get_mix_values', {'beat': 3}))
    a = next(t for t in mix['tracks'] if t['id'] == 'a')
    report['mix_values_at_beat_3'] = a
    assert abs(a['volume_db'] + 12.0) < 1e-3 and a['output'] == bus and a['heard'], a


def freeze_session(client, report):
    client.command('set_track_output', {'track_id': 'a', 'output_track_id': 'master'})
    client.command('freeze_track', {'track_id': 'a'})
    wait_for(client, lambda s: track(s, 'a')['is_frozen'], 'the freeze to finish')
    queued = payload(client.call('compare_freeze', {'track_id': 'a', 'beats': 8}))
    assert queued['status'] == 'queued' and queued['job_id'], queued   # a bounded job, not the message thread
    comparison = client.job(queued['job_id'])
    report['compare_freeze'] = comparison
    assert comparison['ok'] and comparison['largest_difference_db'] < -80, comparison
    assert 'No audible difference' in comparison['summary'], comparison


def paste_session(client, report):
    """Review 1, finding 1, through the shipping route: a clip that begins and ends with a step,
    pasted onto the bus-routed lane's existing step at beat 2, leaves at most two points on a beat."""
    clip = [{'beat': 0, 'value': -6}, {'beat': 0, 'value': -3}, {'beat': 1, 'value': -3}, {'beat': 1, 'value': -9}]
    client.command('paste_automation_points', {'track_id': 'a', 'parameter_id': 'volume', 'points': clip, 'at_beat': 2})
    lanes = payload(client.call('list_automation_points', {'track_id': 'a', 'parameter_id': 'volume'}))
    lane = lanes[0] if isinstance(lanes, list) else lanes['lanes'][0]
    beats = [round(p['beat'], 6) for p in lane['points']]
    report['pasted_lane_beats'] = beats
    assert all(beats.count(b) <= 2 for b in beats), beats


def modes_session(client, report):
    reply = client.call('dispatch_command', {'command_name': 'set_automation_mode',
                                             'arguments': {'track_id': 'a', 'mode': 'Write'}})
    text = json.dumps(reply)
    report['write_mode_refusal'] = text[:400]
    assert reply.get('success') is False and all(m in text for m in ('Read', 'Touch', 'Latch')), text
    client.command('set_automation_mode', {'track_id': 'a', 'mode': 'Latch'})
    assert track(client.state(), 'a')['automation_mode'] == 'Latch'


def step_order_session(client, root, report):
    """Review 2, finding 1, through the shipping route: a step whose two point ids cross a digit
    count (arriving "ap_9", leaving "ap_10" -- the wrong order as text) still plays 0.5 before
    beat 2 and 0.1256 after it once the song is saved and loaded, after an unrelated edit is
    undone, and after a section is added and moved far from the automation."""
    client.command('new_project')
    write_tone(root / 'tone.wav')
    client.command('add_track', {'id': 'a', 'type': 'audio', 'name': 'Tone'})
    client.command('import_audio_file', {'track_id': 'a', 'region_id': 'tone', 'file_path': str(root / 'tone.wav'),
                                         'start_beat': 0, 'loop_original_bpm': 120, 'loop_bpm_policy': 'ignore'})

    def add(beat, value):
        made = client.command('add_automation_point', {'track_id': 'a', 'parameter_id': 'volume', 'beat': beat, 'value': value})
        return int(made['created_id'].rsplit('_', 1)[1])

    number, filler = add(0, 0.0), 0
    while str(number + 1).strip('9'):   # place fillers until the next id is 9, 99, ...
        assert filler < 200, number
        number, filler = add(20 + filler, -12.0), filler + 1
    arriving, leaving = add(2, 0.0), add(2, -12.0)
    assert str(arriving) > str(leaving), (arriving, leaving)   # the precondition: text order is wrong

    def plays_forwards(label):
        left, _ = render(client, root, 'step_order_' + label)
        report.setdefault('step_order', {})[label] = {'before': level(left, 0.8), 'after': level(left, 1.2)}
        assert abs(level(left, 0.8) - 0.5) < 0.005, (label, report['step_order'][label])
        assert abs(level(left, 1.2) - MINUS_12) < 0.002, (label, report['step_order'][label])

    song = root / 'step_order.tocco'
    client.command('save_project', {'path': str(song)})
    client.command('load_project', {'path': str(song)})
    plays_forwards('after_save_and_load')
    client.command('set_volume', {'track_id': 'a', 'volume_db': -1.0})
    client.call('undo', {})
    plays_forwards('after_undo')
    section = client.command('add_section', {'name': 'Late', 'start_beat': 30, 'length_beats': 4})['created_id']
    client.command('move_section', {'section_id': section, 'start_beat': 40})
    plays_forwards('after_section_move')


def boundary_step_session(client, root, report, edit):
    """Review 3, finding 1, through the shipping route. Section A (beats 0-8, 0-4 s) plays the tone
    at 0 dB (0.5); exactly on its end the volume steps to -12 dB, and section B (8-16) plays at
    0.1256. After `edit` each section must keep its own flat level -- before the repair A faded
    towards -12 (0.414, 0.246, 0.137). The levels to expect at each second are given by `edit`."""
    client.command('new_project')
    write_tone(root / 'tone.wav')
    client.command('add_track', {'id': 'a', 'type': 'audio', 'name': 'Tone'})
    for region, beat in (('ra', 0), ('rb', 8)):
        client.command('import_audio_file', {'track_id': 'a', 'region_id': region, 'file_path': str(root / 'tone.wav'),
                                             'start_beat': beat, 'loop_original_bpm': 120, 'loop_bpm_policy': 'ignore'})
    for beat, value in ((0, 0.0), (8, 0.0), (8, -12.0), (16, -12.0)):
        client.command('add_automation_point', {'track_id': 'a', 'parameter_id': 'volume', 'beat': beat, 'value': value})
    a = client.command('add_section', {'name': 'A', 'start_beat': 0, 'length_beats': 8})['created_id']
    b = client.command('add_section', {'name': 'B', 'start_beat': 8, 'length_beats': 8})['created_id']
    name, expected = edit(client, a, b)
    left, _ = render(client, root, 'boundary_' + name, end_beat=24)
    measured = {t: level(left, t) for t in expected}
    report.setdefault('boundary_step', {})[name] = {str(t): v for t, v in measured.items()}
    for t, want in expected.items():
        assert abs(measured[t] - want) < 0.005, (name, t, measured)


def reorder_b_before_a(client, a, b):
    client.command('reorder_section', {'section_id': b, 'before_section_id': a})
    return 'reorder', {0.5: MINUS_12, 3.7: MINUS_12, 4.5: 0.5, 6.0: 0.5, 7.7: 0.5}


def copy_a(client, a, b):
    client.command('duplicate_section', {'section_id': a})
    return 'duplicate', {0.5: 0.5, 2.0: 0.5, 3.7: 0.5, 6.0: 0.5, 7.7: 0.5, 9.0: MINUS_12}


def main():
    root = Path('tests/temp').resolve() / ('f68-' + uuid.uuid4().hex)
    root.mkdir(parents=True)
    client = Client(root)
    report = {'root': str(root)}
    try:
        client.command('new_project')
        mixer_session(client, root, report)
        paste_session(client, report)
        freeze_session(client, report)
        modes_session(client, report)
        step_order_session(client, root, report)
        boundary_step_session(client, root, report, reorder_b_before_a)
        boundary_step_session(client, root, report, copy_a)
        report.update(status='passed', calls=len(client.calls))
        (root / 'report.json').write_text(json.dumps(report, indent=2), encoding='utf-8')
        print('F68_MIX_PASS', root / 'report.json', 'calls', len(client.calls))
    except Exception as error:
        report.update(status='failed', error=repr(error), calls=len(client.calls))
        (root / 'report.json').write_text(json.dumps(report, indent=2), encoding='utf-8')
        print('F68_MIX_FAIL', root / 'report.json', repr(error), flush=True)
        raise
    finally:
        client.close()


if __name__ == '__main__':
    main()
