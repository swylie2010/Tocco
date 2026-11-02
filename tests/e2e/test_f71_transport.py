"""Shipping CLAP transport: a DLL independently checks 90 BPM from beat four.
It rejects absent/wrong flags or block positions. A wrong range is the red control.
No real vendor compatibility is inferred from this deliberately strict fixture.
"""
import hashlib
import json
import os
from pathlib import Path
import struct
import uuid
import wave
from test_f56_continuity import Client
from test_f68_mix import wait_for


def run():
    os.environ.setdefault('TOCCO_TEST_EXE', str(Path('build/Release/Tocco.exe').resolve()))
    root = Path('tests/temp').resolve() / ('f71-transport-' + uuid.uuid4().hex)
    root.mkdir(parents=True)
    plugin = Path('build/Release/f71_clap_fault.clap').resolve()
    report = {'exe_sha256': hashlib.sha256(Path(os.environ['TOCCO_TEST_EXE']).read_bytes()).hexdigest(),
              'fixture_sha256': hashlib.sha256(plugin.read_bytes()).hexdigest()}
    previous = os.environ.get('TOCCO_F71_FIXTURE_MODE')
    os.environ['TOCCO_F71_FIXTURE_MODE'] = 'transport-check'
    client = Client(root)
    try:
        client.command('new_project')
        client.command('set_tempo', {'bpm': 90})
        client.command('add_track', {'id': 'clock', 'type': 'midi', 'name': 'Transport consumer'})
        client.command('rescan_plugin', {'plugin_path': str(plugin)})
        wait_for(client, lambda s: s['project_metadata']['plugin_scan_status'] != 'scanning', 'transport fixture scan', 20)
        client.command('add_insert_effect', {'track_id': 'clock', 'effect_id': 'clock_plugin',
            'effect_type': 'vst_plugin', 'plugin_path': str(plugin), 'plugin_name': 'F71 Fault Fixture', 'is_instrument': True})
        for start, filename in ((4, 'correct-clock.wav'), (3, 'wrong-position.wav')):
            path = root / filename
            queued = client.command('render_to_file', {'file_path': str(path), 'start_beat': start,
                'end_beat': start + 1, 'sample_rate': 48000, 'bit_depth': 16})
            if start == 3:
                try:
                    client.job(queued['created_id'])
                except AssertionError as error:
                    assert 'plugin failed while processing' in str(error).lower(), str(error)
                    report['wrong_position_refused'] = str(error)
                else:
                    raise AssertionError('Transport fixture accepted a wrong starting beat')
                continue
            client.job(queued['created_id'])
            with wave.open(str(path), 'rb') as audio:
                frames = audio.getnframes()
                samples = struct.unpack('<' + 'h' * (frames * audio.getnchannels()), audio.readframes(frames))
            report['frames'] = frames
            report['peak'] = max(abs(value) for value in samples) / 32768
            assert abs(frames - 32000) <= 1, report  # one beat at 90 BPM is 2/3 second
            assert report['peak'] > 0.01, report
        report['ok'] = True
    finally:
        client.close()
        if previous is None:
            os.environ.pop('TOCCO_F71_FIXTURE_MODE', None)
        else:
            os.environ['TOCCO_F71_FIXTURE_MODE'] = previous
        (root / 'report.json').write_text(json.dumps(report, indent=2), encoding='utf-8')
        print('F71 transport evidence:', root, flush=True)


if __name__ == '__main__':
    run()
