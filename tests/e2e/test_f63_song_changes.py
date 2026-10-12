"""F63 command-route evidence with an independent sustained-tone pitch oracle.

Retains isolated source, exports, project and call report. No microphone or
human-listening result is simulated by this headless session.
"""
import hashlib
import json
import math
from pathlib import Path
import struct
import time
import uuid
import wave
import xml.etree.ElementTree as ET
from test_f56_continuity import Client


def render(client, root, name, expected_frames=264600):
    path = root / (name + '.wav')
    queued = client.command('render_to_file', {'file_path': str(path),
        'start_beat': 0, 'end_beat': 12, 'sample_rate': 44100, 'bit_depth': 16})
    client.job(queued['created_id'])
    with wave.open(str(path), 'rb') as source:
        assert source.getnframes() == expected_frames, source.getnframes()
        pcm = source.readframes(source.getnframes())
        samples = struct.unpack('<' + 'h' * (len(pcm) // 2), pcm)
        return samples[::source.getnchannels()]


def frequency(samples, start, end):
    crossings = []
    for index in range(int(start * 44100), int(end * 44100)):
        a, b = samples[index - 1:index + 1]
        if a <= 0 < b:
            crossings.append(index - 1 - a / (b - a))
    assert len(crossings) > 100, 'Expected a measurable sustained tone'
    return 44100 * (len(crossings) - 1) / (crossings[-1] - crossings[0])


def assert_pitch(samples, initial=440, changed=493.883301):
    before, after = frequency(samples, 1, 2), frequency(samples, 4.5, 5.5)
    assert abs(before - initial) < .5, before
    assert abs(after - changed) < .5, after
    return {'before_hz': before, 'after_hz': after}


def malformed_events(client):
    before = client.state()
    for command, arguments in (
        ('set_transposition_event', {'start_beat': 8, 'semitones': 2.5}),
        ('set_transposition_event', {'start_beat': '8', 'semitones': 2}),
        ('set_transposition_event', {'start_beat': 8, 'semitones': True}),
        ('add_tempo_event', {'start_beat': '8', 'bpm': 120}),
        ('add_time_signature_event', {'start_beat': 8, 'numerator': 3.5, 'denominator': 4}),
        ('set_track_transpose_follow', {'track_id': 'voice', 'follow': 'false'})):
        reply = client.raw('dispatch_command', {'command_name': command, 'arguments': arguments})
        assert 'error' in reply or reply.get('result', {}).get('success') is False, reply
    after = client.state()
    assert after['tracks'] == before['tracks']
    assert after['project_metadata']['transposition_map'] == before['project_metadata']['transposition_map']
    for field in ('tempo_events', 'time_signature_events'):
        assert after['project_metadata'][field] == before['project_metadata'][field]


def timeline_landmarks(client, root):
    source = root / 'impulse.wav'
    with wave.open(str(source), 'wb') as audio:
        audio.setparams((1, 2, 48000, 480, 'NONE', 'not compressed'))
        audio.writeframes(struct.pack('<480h', 12000, *([0] * 479)))
    client.command('new_project')
    client.command('add_track', {'id': 'landmarks', 'name': 'Landmarks', 'type': 'audio'})
    client.command('add_tempo_event', {'start_beat': 0, 'bpm': 120, 'curve_type': 'step'})
    client.command('add_tempo_event', {'start_beat': 32, 'bpm': 60, 'curve_type': 'step'})
    client.command('add_time_signature_event', {'start_beat': 48, 'numerator': 3, 'denominator': 4})
    for beat in (32, 48, 51):
        client.command('import_audio_file', {'track_id': 'landmarks', 'region_id': 'at-' + str(beat),
            'file_path': str(source), 'start_beat': beat, 'loop_bpm_policy': 'ignore'})
    assert all(region['loop_original_bpm'] == 60 for region in client.state()['tracks'][0]['regions'])
    client.command('save_project', {'path': str(root / 'timeline.tocco')})
    output = root / 'timeline.wav'
    queued = client.command('render_to_file', {'file_path': str(output), 'start_beat': 0,
        'end_beat': 54, 'sample_rate': 48000, 'bit_depth': 16})
    client.job(queued['created_id'])
    with wave.open(str(output), 'rb') as audio:
        assert audio.getnframes() == 1824000, audio.getnframes()
        pcm = audio.readframes(audio.getnframes())
        samples = struct.unpack('<' + 'h' * (len(pcm) // 2), pcm)[::audio.getnchannels()]
    peaks = []
    for expected in (768000, 1536000, 1680000):
        peak = max(range(expected - 8, expected + 9), key=lambda n: abs(samples[n]))
        assert abs(samples[peak]) > 100, 'Missing timeline landmark'
        assert abs(peak - expected) <= 1, (expected, peak)
        peaks.append(peak)
    return {'duration_samples': len(samples), 'peak_samples': peaks}


def native_after_tempo_change(client, root, source):
    client.command('new_project')
    client.command('add_track', {'id': 'native', 'name': 'Native speed', 'type': 'audio'})
    client.command('add_tempo_event', {'start_beat': 0, 'bpm': 120})
    client.command('add_tempo_event', {'start_beat': 4, 'bpm': 60})
    client.command('import_audio_file', {'track_id': 'native', 'region_id': 'native-tone',
        'file_path': str(source), 'start_beat': 4, 'loop_bpm_policy': 'ignore'})
    baseline = render(client, root, 'native-after-tempo', 441000)
    assert abs(frequency(baseline, 3, 4) - 440) < .5
    assert max(abs(value) for value in baseline[round(8.5 * 44100):]) < 2, 'Native source duration changed'
    client.command('set_transposition_event', {'start_beat': 8, 'semitones': 2})
    shifted = render(client, root, 'native-after-tempo-shifted', 441000)
    before, after = frequency(shifted, 3, 4), frequency(shifted, 7, 8)
    assert abs(before - 440) < .5, before
    assert abs(after - 493.883301) < .5, after
    client.command('set_track_transpose_follow', {'track_id': 'native', 'follow': False})
    assert render(client, root, 'native-after-tempo-fixed', 441000) == baseline
    return {'before_hz': before, 'after_hz': after}


def section_session(client, root):
    client.command('new_project')
    client.command('add_track', {'id': 'keys', 'name': 'Section keys', 'type': 'midi'})
    sections = []
    for name, start, pitch, offset in (('A', 0, 60, 0), ('B', 8, 69, 2), ('C', 16, 64, 0)):
        sections.append(client.command('add_section', {'name': name, 'start_beat': start,
            'length_beats': 8})['created_id'])
        client.command('create_midi_region', {'track_id': 'keys', 'region_id': name,
            'start_beat': start, 'length_beats': 8})
        client.command('add_midi_note', {'region_id': name, 'pitch': pitch,
            'start_beat': 0, 'length_beats': 8, 'velocity': .6})
        client.command('set_transposition_event', {'start_beat': start, 'semitones': offset})
    saved = root / 'sections.tocco'
    client.command('save_project', {'path': str(saved)})
    client.command('load_project', {'path': str(saved)})
    before = client.state()
    client.command('reorder_section', {'section_id': sections[1], 'before_section_id': sections[0]})
    moved = client.state()
    regions = moved['tracks'][0]['regions']
    assert next(r for r in regions if r['id'] == 'B')['start_beat'] == 0
    events = moved['project_metadata']['transposition_map']['events']
    assert next(e for e in events if e['start_beat'] == 0)['semitones'] == 2
    assert next(e for e in events if e['start_beat'] == 8)['semitones'] == 0
    score = root / 'moved.musicxml'
    client.command('export_musicxml', {'file_path': str(score)})
    assert ET.parse(score).find('.//pitch/step').text == 'B'
    client.command('undo')
    restored = client.state()
    (root / 'section-before.json').write_text(json.dumps(before, indent=2), encoding='utf-8')
    (root / 'section-restored.json').write_text(json.dumps(restored, indent=2), encoding='utf-8')
    assert restored['tracks'] == before['tracks'], 'Section Undo changed material'
    assert restored['project_metadata']['transposition_map'] == before['project_metadata']['transposition_map']
    return {'section_ids': sections, 'moved_first_pitch': 'B', 'undo': 'exact material and events'}


def recording_session(client, root):
    client.command('new_project')
    client.command('add_track', {'id': 'capture', 'name': 'Headless capture', 'type': 'audio'})
    client.command('add_tempo_event', {'start_beat': 0, 'bpm': 120})
    client.command('add_tempo_event', {'start_beat': 1, 'bpm': 60})
    client.command('add_time_signature_event', {'start_beat': 2, 'numerator': 3, 'denominator': 4})
    client.command('set_transposition_event', {'start_beat': 2, 'semitones': 2})
    client.command('set_count_in', {'count_in_bars': 1})
    client.command('arm_track', {'track_id': 'capture', 'arm': True})
    saved = root / 'recorded.tocco'
    client.command('save_project', {'path': str(saved)})
    configured = client.state()
    client.command('load_project', {'path': str(saved)})
    reopened = client.state()
    assert reopened['tracks'] == configured['tracks']
    for field in ('tempo_events', 'time_signature_events', 'transposition_map', 'count_in_bars'):
        assert reopened['project_metadata'][field] == configured['project_metadata'][field]
    return {'setup_reopen': 'exact', 'capture': 'pending real audio callback / hardware session',
        'reason': 'Headless MCP has no realtime audio device; transport does not advance.'}


def persisted_opt_out_admission(client, root):
    try:
        saved = root / 'opt-out-valid.tocco'
        client.command('save_project', {'path': str(saved)})
        original = json.loads(saved.read_text(encoding='utf-8'))
        client.command('load_project', {'path': str(saved)})
        before = client.state()
        for name, value in (('string', 'false'), ('number', 0), ('null', None)):
            document = json.loads(json.dumps(original))
            document['tracks'][0]['follow_project_transpose'] = value
            bad = root / ('opt-out-invalid-' + name + '.tocco')
            bad.write_text(json.dumps(document), encoding='utf-8')
            reply = client.call('dispatch_command', {'command_name': 'load_project', 'arguments': {'path': str(bad)}})
            assert not reply['success'] and 'boolean' in json.dumps(reply).lower(), reply
            assert client.state()['tracks'] == before['tracks']
        return {'valid_boolean': 'reopened', 'string_number_null': 'refused atomically'}
    except (OSError, UnicodeError, json.JSONDecodeError) as error:
        raise RuntimeError('Persisted opt-out fixture could not be read/written: ' + str(error)) from error


def main():
    root = Path('tests/temp').resolve() / ('f63-song-' + uuid.uuid4().hex)
    root.mkdir(parents=True)
    source = root / 'source.wav'
    with wave.open(str(source), 'wb') as audio:
        audio.setparams((1, 2, 44100, 264600, 'NONE', 'not compressed'))
        audio.writeframes(struct.pack('<' + 'h' * 264600,
            *[int(10000 * math.sin(2 * math.pi * 440 * n / 44100)) for n in range(264600)]))
    source_hash = hashlib.sha256(source.read_bytes()).hexdigest()
    client = Client(root)
    report = {'root': str(root), 'source_sha256': source_hash}
    try:
        client.command('new_project')
        client.command('add_track', {'id': 'voice', 'name': 'Eligible tone', 'type': 'audio'})
        malformed_events(client)
        client.command('import_audio_file', {'track_id': 'voice', 'region_id': 'tone',
            'file_path': str(source), 'start_beat': 0, 'loop_original_bpm': 120, 'loop_bpm_policy': 'ignore'})
        baseline = render(client, root, 'baseline')
        client.command('set_transposition_event', {'start_beat': 8, 'semitones': 2})
        report['event_pitch'] = assert_pitch(render(client, root, 'event'))
        client.command('set_region_loop', {'region_id': 'tone', 'loop_enabled': True, 'loop_length_beats': 4})
        report['third_cycle_pitch'] = assert_pitch(render(client, root, 'third-cycle'))
        client.command('undo')
        client.command('set_track_transpose_follow', {'track_id': 'voice', 'follow': False})
        assert render(client, root, 'fixed') == baseline, 'Fixed-pitch track changed'
        client.command('undo')
        assert_pitch(render(client, root, 'undo-opt-out'))
        client.command('undo')
        assert render(client, root, 'undo-event') == baseline, 'Event Undo changed source playback'
        client.command('redo')
        assert_pitch(render(client, root, 'redo-event'))
        saved = root / 'song.tocco'
        client.command('save_project', {'path': str(saved)})
        client.command('load_project', {'path': str(saved)})
        report['reopened_pitch'] = assert_pitch(render(client, root, 'reopened'))
        before_tuning = client.state()['tracks'][0]['regions'][0]['active_take_id']
        queued = client.command('tune_take', {'region_id': 'tone', 'strength_pct': 100,
            'transpose_semitones': 2, 'quantize_to_key': False})
        client.job(queued['created_id'])
        deadline = time.monotonic() + 5
        while client.state()['tracks'][0]['regions'][0]['active_take_id'] == before_tuning and time.monotonic() < deadline:
            time.sleep(.01)
        assert client.state()['tracks'][0]['regions'][0]['active_take_id'] != before_tuning
        report['accepted_take_plus_song'] = assert_pitch(render(client, root, 'tuned-plus-song'),
            493.883301, 554.365262)
        client.command('save_project', {'path': str(saved)})
        client.command('load_project', {'path': str(saved)})
        assert_pitch(render(client, root, 'tuned-reopened'), 493.883301, 554.365262)
        client.command('add_timing_anchor', {'region_id': 'tone', 'source_seconds': 2, 'target_beat': 4.25})
        report['timing_and_pitch'] = assert_pitch(render(client, root, 'timed-and-tuned'), 493.883301, 554.365262)
        client.command('save_project', {'path': str(saved)})
        client.command('load_project', {'path': str(saved)})
        assert_pitch(render(client, root, 'timed-reopened'), 493.883301, 554.365262)
        client.command('freeze_track', {'track_id': 'voice'})
        deadline = time.monotonic() + 45
        while not client.state()['tracks'][0]['is_frozen'] and time.monotonic() < deadline:
            time.sleep(.05)
        assert client.state()['tracks'][0]['is_frozen'], 'Freeze did not finish'
        report['frozen_pitch'] = assert_pitch(render(client, root, 'frozen'), 493.883301, 554.365262)
        refused = client.call('dispatch_command', {'command_name': 'set_transposition_event',
            'arguments': {'start_beat': 8, 'semitones': 3}})
        assert not refused['success'] and 'unfreeze' in json.dumps(refused).lower(), refused
        client.command('unfreeze_track', {'track_id': 'voice'})
        client.command('set_transposition_event', {'start_beat': 8.25, 'semitones': 0})
        close_events = render(client, root, 'close-events')
        short_span = close_events[round(4.025 * 44100):round(4.100 * 44100)]
        short_rms = math.sqrt(sum(value * value for value in short_span) / len(short_span))
        assert short_rms > 500, ('Closely spaced pitch events dropped the sustained audio', short_rms)
        report['close_event_rms'] = short_rms
        assert hashlib.sha256(source.read_bytes()).hexdigest() == source_hash
        report['native_after_tempo'] = native_after_tempo_change(client, root, source)
        report['timeline'] = timeline_landmarks(client, root)
        report['section_session'] = section_session(client, root)
        report['recording_session'] = recording_session(client, root)
        report['persisted_opt_out'] = persisted_opt_out_admission(client, root)
        report.update(status='passed', calls=client.calls, human_listening='pending')
        (root / 'report.json').write_text(json.dumps(report, indent=2), encoding='utf-8')
        print('F63_SONG_CHANGES_PASS', root / 'report.json', 'calls', len(client.calls))
    except Exception as error:
        report.update(status='failed', error=repr(error), calls=client.calls, human_listening='pending')
        (root / 'report.json').write_text(json.dumps(report, indent=2), encoding='utf-8')
        print('F63_SONG_CHANGES_FAIL', root / 'report.json', repr(error), flush=True)
        raise
    finally:
        client.close()


if __name__ == '__main__':
    main()
