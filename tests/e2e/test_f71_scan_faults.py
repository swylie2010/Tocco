"""Adversarial DLL scanner faults through the shipping app. Not compatibility evidence.
The opt-in fixture is built locally; each case owns its profile and empty song.
"""
import json
import hashlib
import os
from pathlib import Path
import time
import uuid
from test_f56_continuity import Client
from test_f68_mix import wait_for, track


def run():
    os.environ.setdefault('TOCCO_TEST_EXE', str(Path('build/Release/Tocco.exe').resolve()))
    plugin = Path('build/Release/f71_clap_fault.clap').resolve()
    assert plugin.is_file(), 'Build the explicit f71_clap_fault target first'
    root = Path('tests/temp').resolve() / ('f71-faults-' + uuid.uuid4().hex)
    root.mkdir(parents=True)
    report = [{'build_identity': {
        'exe_sha256': hashlib.sha256(Path(os.environ['TOCCO_TEST_EXE']).read_bytes()).hexdigest(),
        'fixture_sha256': hashlib.sha256(plugin.read_bytes()).hexdigest()}}]
    previous = os.environ.get('TOCCO_F71_FIXTURE_MODE')
    try:
        for mode in ('scan-crash', 'scan-timeout'):
            os.environ['TOCCO_F71_FIXTURE_MODE'] = mode
            folder = root / mode
            folder.mkdir()
            client = Client(folder)
            try:
                client.command('new_project')
                client.command('add_track', {'id': 'survivor', 'name': 'Keep this song', 'type': 'midi'})
                started = time.monotonic()
                client.command('rescan_plugin', {'plugin_path': str(plugin)})
                status = wait_for(client, lambda s: s['project_metadata']['plugin_scan_status'] != 'scanning', mode, 20)
                elapsed = time.monotonic() - started
                assert elapsed < 15, (mode, elapsed)
                assert track(status, 'survivor')['name'] == 'Keep this song'
                known = json.dumps(client.command('list_plugins'))
                assert str(plugin).replace('\\', '\\\\') in known and 'QUARANTIN' in known.upper(), known
                report.append({'mode': mode, 'seconds': elapsed, 'song_survived': True, 'result': known})
            finally:
                client.close()
        os.environ['TOCCO_F71_FIXTURE_MODE'] = ''
        folder = root / 'native-crash-recovery'
        folder.mkdir()
        saved = folder / 'committed.tocco'
        client = Client(folder)
        try:
            client.command('new_project')
            client.command('rescan_plugin', {'plugin_path': str(plugin)})
            wait_for(client, lambda s: s['project_metadata']['plugin_scan_status'] != 'scanning', 'recovery fixture scan', 20)
            client.command('add_track', {'id': 'recover', 'name': 'Latest committed song', 'type': 'midi'})
            client.command('create_midi_region', {'track_id': 'recover', 'region_id': 'notes', 'start_beat': 0, 'length_beats': 4})
            client.command('add_midi_note', {'region_id': 'notes', 'pitch': 60, 'start_beat': 0, 'length_beats': 2, 'velocity': 0.7})
            client.command('add_insert_effect', {'track_id': 'recover', 'effect_id': 'fault', 'effect_type': 'vst_plugin',
                'plugin_path': str(plugin), 'plugin_name': 'F71 Fault Fixture', 'is_instrument': True})
            client.command('save_project', {'path': str(saved)})
        finally:
            client.close()
        os.environ['TOCCO_F71_FIXTURE_MODE'] = 'process-crash'
        client = Client(folder)
        try:
            client.command('load_project', {'path': str(saved)})
            client.command('render_to_file', {'file_path': str(folder / 'crash.wav'), 'start_beat': 0,
                'end_beat': 4, 'sample_rate': 44100, 'bit_depth': 16})
            crash_exit = client.process.wait(timeout=15)
            assert crash_exit != 0, crash_exit
        finally:
            client.close()
        # Keep crash mode on: safe recovery must never execute the retained plugin.
        client = Client(folder)
        try:
            client.command('load_project', {'path': str(saved), 'disable_plugins': True})
            restored = track(client.state(), 'recover')
            assert restored['name'] == 'Latest committed song'
            assert restored['regions'][0]['midi_notes'][0]['pitch'] == 60
            assert 'disabled for recovery' in restored['inserts'][0]['plugin_unavailable_reason']
            report.append({'mode': 'native-process-crash', 'exit': crash_exit, 'safe_recovery': restored})
        finally:
            client.close()
        for mode in ('activation-failure', 'process-error'):
            os.environ['TOCCO_F71_FIXTURE_MODE'] = mode
            folder = root / mode
            folder.mkdir()
            client = Client(folder)
            try:
                client.command('new_project')
                client.command('rescan_plugin', {'plugin_path': str(plugin)})
                wait_for(client, lambda s: s['project_metadata']['plugin_scan_status'] != 'scanning', mode, 20)
                client.command('add_track', {'id': 'failure', 'type': 'midi', 'name': 'Failed plugin remains named'})
                client.command('create_midi_region', {'track_id': 'failure', 'region_id': 'notes', 'start_beat': 0, 'length_beats': 4})
                client.command('add_midi_note', {'region_id': 'notes', 'pitch': 60, 'start_beat': 0, 'length_beats': 2, 'velocity': 0.7})
                client.command('add_insert_effect', {'track_id': 'failure', 'effect_id': 'fault', 'effect_type': 'vst_plugin',
                    'plugin_path': str(plugin), 'plugin_name': 'F71 Fault Fixture', 'is_instrument': True})
                queued = client.command('render_to_file', {'file_path': str(folder / 'refused.wav'), 'start_beat': 0,
                    'end_beat': 4, 'sample_rate': 44100, 'bit_depth': 16})
                try:
                    client.job(queued['created_id'])
                except AssertionError as error:
                    message = str(error)
                    assert 'plugin' in message.lower() and ('instantiate' in message.lower() or 'processing' in message.lower()), message
                    report.append({'mode': mode, 'refusal': message, 'song_survived': True})
                else:
                    raise AssertionError(mode + ' silently exported successful audio')
                assert track(client.state(), 'failure')['inserts'][0]['plugin_name'] == 'F71 Fault Fixture'
            finally:
                client.close()
    finally:
        if previous is None:
            os.environ.pop('TOCCO_F71_FIXTURE_MODE', None)
        else:
            os.environ['TOCCO_F71_FIXTURE_MODE'] = previous
        (root / 'report.json').write_text(json.dumps(report, indent=2), encoding='utf-8')
        print('F71 scanner fault evidence:', root, flush=True)


if __name__ == '__main__':
    run()
