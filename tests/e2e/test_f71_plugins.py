"""F71 shipping-process plugin routes; installed binaries only, isolated profile/song.
Run through run.ps1. Keeps measured audio and the command trace for review.
"""
import json
import hashlib
import os
import shutil
from pathlib import Path
import time
import uuid

from test_f56_continuity import Client
from test_f68_mix import render, track, wait_for
from harness import parse_or_fail


def comparison(client, root, report):
    client.command('set_selection', {'track_ids': ['f71'], 'region_ids': ['notes']})
    context = client.call('get_selected_musical_context')
    note = track(client.state(), 'f71')['regions'][0]['midi_notes'][0]
    proposed = client.call('submit_musical_proposal', {'author': 'F71 isolated scripted qualification',
        'source_revision': context['source_revision'], 'selection_revision': context['selection_revision'],
        'concern': 'Compare this real plugin on the next semitone.', 'explanation': 'One bounded note edit.',
        'range_start_beat': 0, 'range_end_beat': 4,
        'operations': [{'command_name': 'update_midi_note', 'arguments': {'note_id': note['id'],
            'pitch': 61, 'start_beat': 0, 'length_beats': 2, 'velocity': 0.7}}]})
    queued = client.call('render_musical_proposal', {'proposal_id': proposed['proposal_id']})
    preview = client.job(queued['preview_job_id'])
    assert preview['uses_plugins'] and preview['candidate_fingerprint'] != preview['source_fingerprint'], preview
    assert Path(preview['original_preview_ref']).is_file() and Path(preview['candidate_preview_ref']).is_file()
    for side in ('original', 'candidate'):
        shutil.copyfile(preview[side + '_preview_ref'], root / ('comparison-' + side + '.wav'))
    report['comparison'] = preview
    report['accepted'] = client.keep(proposed['proposal_id'])
    assert track(client.state(), 'f71')['regions'][0]['midi_notes'][0]['pitch'] == 61
    client.command('undo')
    assert track(client.state(), 'f71')['regions'][0]['midi_notes'][0]['pitch'] == 60


def run():
    os.environ.setdefault('TOCCO_TEST_EXE', str(Path('build/Release/Tocco.exe').resolve()))
    root = Path('tests/temp').resolve() / ('f71-' + uuid.uuid4().hex)
    root.mkdir(parents=True)
    report = {'root': str(root), 'exe': os.environ['TOCCO_TEST_EXE'],
              'exe_sha256': hashlib.sha256(Path(os.environ['TOCCO_TEST_EXE']).read_bytes()).hexdigest()}
    client = Client(root)
    try:
        client.command('new_project')
        client.command('add_track', {'id': 'f71', 'type': 'midi', 'name': 'Real Dexed'})
        client.command('create_midi_region', {'track_id': 'f71', 'region_id': 'notes', 'start_beat': 0, 'length_beats': 4})
        client.command('add_midi_note', {'region_id': 'notes', 'pitch': 60, 'start_beat': 0, 'length_beats': 2, 'velocity': 0.7})
        began = time.monotonic()
        client.command('scan_plugins')
        client.state()
        report['scan_dispatch_and_query_seconds'] = time.monotonic() - began
        assert report['scan_dispatch_and_query_seconds'] < 3, report
        client.command('cancel_plugin_scan')
        wait_for(client, lambda s: s['project_metadata']['plugin_scan_status'] != 'scanning', 'scan cancellation', 15)
        assert track(client.state(), 'f71')['name'] == 'Real Dexed'
        path = str(Path(os.environ.get('TOCCO_F71_PLUGIN_PATH', r'C:\Program Files\Common Files\CLAP\Dexed.clap')).resolve())
        client.command('rescan_plugin', {'plugin_path': path})
        scanned = wait_for(client, lambda s: s['project_metadata']['plugin_scan_status'] != 'scanning', 'real plugin scan', 20)
        plugin = next(p for p in scanned['project_metadata']['scanned_plugins'] if p['path'].lower() == path.lower())
        report['plugin'] = plugin
        client.command('add_insert_effect', {'track_id': 'f71', 'effect_id': 'dexed', 'effect_type': 'vst_plugin',
            'plugin_path': path, 'plugin_name': plugin['name'], 'is_instrument': True, 'state_base64': '', 'parameters': {}})
        left, right = render(client, root, 'real-plugin')
        report['peak'] = max(abs(x) for x in left + right)
        assert report['peak'] > 0.001, report
        client.command('set_plugin_parameter', {'track_id': 'f71', 'plugin_id': 'dexed', 'parameter_name': 'Cutoff', 'value': 0.23})
        song = root / 'real.tocco'
        client.command('save_project', {'path': str(song)})
        client.command('load_project', {'path': str(song)})
        fx = track(client.state(), 'f71')['inserts'][0]
        report['reopened_insert'] = fx
        assert abs(fx['parameters']['Cutoff'] - 0.23) < 0.001, fx
        assert fx['state_base64'], 'Project save omitted the actual vendor state'
        render(client, root, 'reopened-plugin')
        client.command('freeze_track', {'track_id': 'f71'})
        wait_for(client, lambda s: track(s, 'f71')['is_frozen'], 'real plugin freeze')
        render(client, root, 'frozen-plugin')
        client.command('unfreeze_track', {'track_id': 'f71'})
        comparison(client, root, report)
        static, _ = render(client, root, 'before-automation')
        controls = parse_or_fail(client.command('list_plugin_parameters', {'track_id': 'f71', 'plugin_id': 'dexed'})['created_id'], 'F71 plugin parameters')
        target = next(p['automation_id'] for p in controls if p['name'] == 'Cutoff')
        report['automation_target'] = target
        client.command('add_automation_point', {'track_id': 'f71', 'parameter_id': target, 'beat': 0, 'value': 0.0})
        client.command('add_automation_point', {'track_id': 'f71', 'parameter_id': target, 'beat': 1, 'value': 1.0})
        automated, _ = render(client, root, 'automated-plugin')
        report['automation_peak'] = max(abs(x) for x in automated)
        assert report['automation_peak'] > 0.001
        assert len(static) == len(automated)
        report['automation_difference_rms'] = (sum((a - b) ** 2 for a, b in zip(static, automated)) / len(static)) ** 0.5
        assert report['automation_difference_rms'] > 0.00001, report['automation_difference_rms']
        # F72: archive_project is a job, like render_to_file; wait for it before opening the copy.
        client.job(client.command('archive_project', {'destination_folder': str(root), 'archive_name': 'archived'})['created_id'])
        archive = root / 'archived' / 'archived.mbx'
        assert archive.is_file(), list(root.rglob('*.mbx'))
        client.command('load_project', {'path': str(archive)})
        assert track(client.state(), 'f71')['inserts'][0]['plugin_path'] == path
        render(client, archive.parent, 'archive-reopened-plugin')
        # Change only our saved project, never the installed plugin or user files.
        missing = root / 'removed.clap'
        saved = parse_or_fail(song.read_text(encoding='utf-8'), 'F71 saved project for missing-plugin fixture')
        saved['tracks'][0]['inserts'][0]['plugin_path'] = str(missing)
        missing_song = root / 'missing.tocco'
        missing_song.write_text(json.dumps(saved), encoding='utf-8')
        client.command('load_project', {'path': str(missing_song)})
        restored = track(client.state(), 'f71')['inserts'][0]
        report['missing_insert'] = restored
        assert restored['plugin_path'] == str(missing), restored
        assert restored['plugin_unavailable_reason'], restored
        queued = client.command('render_to_file', {'file_path': str(root / 'must-not-render.wav'), 'start_beat': 0,
            'end_beat': 4, 'sample_rate': 44100, 'bit_depth': 16})
        try:
            client.job(queued['created_id'])
        except AssertionError as error:
            report['offline_refusal'] = str(error)
            assert 'plugin' in str(error).lower() and 'instantiate' in str(error).lower(), str(error)
        else:
            raise AssertionError('Missing real plugin silently exported a substitute sound')
        report['ok'] = True
    finally:
        report['calls'] = client.calls
        (root / 'report.json').write_text(json.dumps(report, indent=2), encoding='utf-8')
        client.close()
        print('F71 evidence:', root, flush=True)


if __name__ == '__main__':
    run()
