"""F61 independent selected-window PCM oracle through the real agent/export route.
Isolated generated stereo source; no microphones, devices, providers or user songs.
The existing Client drains both pipes and bounds every IPC/job wait.
"""
import hashlib
import json
import struct
import time
import uuid
import wave
from pathlib import Path
from test_f56_continuity import Client


def pcm(path, sample_rate=48000):
    with wave.open(str(path), 'rb') as source:
        assert source.getnchannels() == 2 and source.getsampwidth() == 2
        assert source.getframerate() == sample_rate
        raw = source.readframes(source.getnframes())
    values = struct.unpack('<' + 'h' * (len(raw) // 2), raw)
    return list(zip(values[::2], values[1::2]))


def render(client, root, name, beats=2, sample_rate=48000):
    path = root / (name + '.wav')
    queued = client.command('render_to_file', {'file_path': str(path), 'start_beat': 0,
        'end_beat': beats, 'sample_rate': sample_rate, 'bit_depth': 16})
    client.job(queued['created_id'])
    result = pcm(path, sample_rate)
    assert len(result) == round(beats * sample_rate / 2), len(result)
    return result


def run():
    root = Path('tests/temp').resolve() / ('f61-reverse-' + uuid.uuid4().hex)
    root.mkdir(parents=True)
    source = root / 'source.wav'
    samples = []
    for frame in range(144000):
        # Only the middle second belongs to the selected region. Distinct outer
        # constants make accidental whole-file reversal immediately observable.
        if frame < 48000:
            pair = (11000, -13000)
        elif frame >= 96000:
            pair = (-17000, 19000)
        else:
            n = frame - 48000
            pair = (1000 + n % 997, -3000 - n % 701)
        samples.extend(pair)
    with wave.open(str(source), 'wb') as output:
        output.setparams((2, 2, 48000, 144000, 'NONE', 'not compressed'))
        output.writeframes(struct.pack('<' + 'h' * len(samples), *samples))
    original_hash = hashlib.sha256(source.read_bytes()).hexdigest()
    client = Client(root)
    try:
        client.command('new_project')
        client.command('add_track', {'id': 'audio', 'type': 'audio', 'name': 'Stereo oracle'})
        client.command('import_audio_file', {'track_id': 'audio', 'region_id': 'window',
            'file_path': str(source), 'start_beat': 0, 'loop_original_bpm': 120, 'loop_bpm_policy': 'ignore'})
        client.command('trim_region', {'region_id': 'window', 'start_beat': 2, 'end_beat': 4})
        client.command('move_region', {'region_id': 'window', 'track_id': 'audio', 'start_beat': 0})
        forward = render(client, root, 'forward')
        expected = [(1000 + n % 997, -3000 - n % 701) for n in range(48000)]
        assert forward == expected, 'Forward export does not match the literal selected source window'
        client.command('set_region_reverse', {'region_id': 'window', 'reversed': True})
        backward = render(client, root, 'reverse')
        assert backward == expected[::-1], 'Reverse export does not match the literal selected source window'
        assert backward == forward[::-1], 'Selected-window sample order is not reversed'
        status = client.call('list_timing_anchors', {'region_id':'window'})
        status_deadline = time.monotonic() + 20
        while status['playback_status'] == 'preparing' and time.monotonic() < status_deadline:
            time.sleep(.01)
            status = client.call('list_timing_anchors', {'region_id':'window'})
        assert status['reverse_requested'] and status['playback_status'] == 'playing', status
        assert status['playback_preview'] == 'none' and 'Reverse' in status['playback_message'], status
        client.command('undo')
        assert render(client, root, 'undo') == forward
        client.command('redo')
        assert render(client, root, 'redo') == backward
        client.command('save_project', {'path': str(root / 'song.tocco')})
        client.command('load_project', {'path': str(root / 'song.tocco')})
        assert render(client, root, 'reopened') == backward
        client.command('set_audio_region_fades', {'region_id':'window',
            'fade_in_beats':.25,'fade_out_beats':.25})
        faded = render(client, root, 'reverse-fades')
        assert abs(faded[0][0]) <= 1 and abs(faded[-1][0]) <= 2
        assert faded[12000:36000] == backward[12000:36000]
        client.command('undo')
        client.command('set_region_loop', {'region_id':'window','loop_enabled':True,'loop_length_beats':2})
        client.command('trim_region', {'region_id':'window','start_beat':0,'end_beat':4})
        looped = render(client, root, 'reverse-loop', 4)
        assert looped == backward + backward, 'Reverse loop did not repeat the selected source window'
        client.command('undo'); client.command('undo')
        at_freeze_rate = render(client, root, 'reverse-at-freeze-rate', sample_rate=44100)
        client.command('freeze_track', {'track_id':'audio'})
        deadline = time.monotonic() + 45
        while not client.state()['tracks'][0]['is_frozen'] and time.monotonic() < deadline:
            time.sleep(.05)
        assert client.state()['tracks'][0]['is_frozen'], 'Freeze completion deadline exceeded'
        frozen = render(client, root, 'reverse-frozen', sample_rate=44100)
        # Shipping freeze uses 44.1 kHz float PCM. Compare at that same rate so
        # this checks the transform rather than an extra resampling generation.
        assert max(abs(a-b) for x,y in zip(frozen,at_freeze_rate) for a,b in zip(x,y)) <= 1
        client.command('unfreeze_track', {'track_id':'audio'})
        client.command('set_region_reverse', {'region_id': 'window', 'reversed': False})
        assert render(client, root, 'restored') == forward
        assert hashlib.sha256(source.read_bytes()).hexdigest() == original_hash
        # Five-minute source exceeds the normal 64 MiB decoded-media streaming
        # threshold. Only its selected one-second window is reversed/exported.
        long_source = root/'five-minute-source.wav'
        with wave.open(str(source),'rb') as audio:
            audio.setpos(48000); one_second = audio.readframes(48000)
        with wave.open(str(long_source),'wb') as audio:
            audio.setparams((2,2,48000,300*48000,'NONE','not compressed'))
            for _ in range(300): audio.writeframesraw(one_second)
        client.command('new_project')
        client.command('add_track', {'id':'audio','type':'audio','name':'Long source'})
        client.command('import_audio_file', {'track_id':'audio','region_id':'window',
            'file_path':str(long_source),'start_beat':0,'loop_original_bpm':120,'loop_bpm_policy':'ignore'})
        client.command('trim_region', {'region_id':'window','start_beat':200,'end_beat':202})
        client.command('move_region', {'region_id':'window','track_id':'audio','start_beat':0})
        client.command('set_region_reverse', {'region_id':'window','reversed':True})
        assert render(client,root,'long-source-reverse') == backward
        resources = client.call('get_resource_report')
        assert resources['engine']['streamedFiles'] == 1
        assert resources['engine']['decodedFiles'] == 0
        report = {'root': str(root), 'frames': 48000, 'channels': 2,
            'source_sha256': original_hash, 'reverse_pcm_exact': True,
            'literal_selected_source_pcm_exact': True,
            'agent_reverse_status': status,
            'undo_redo_reopen_exact': True, 'loop_exact':True,
            'fades_and_freeze':True, 'long_source_reverse_exact':True,
            'resources':resources, 'calls': client.calls}
        (root / 'report.json').write_text(json.dumps(report, indent=2), encoding='utf-8')
        print(json.dumps(report))
    finally:
        client.close()


if __name__ == '__main__':
    run()
