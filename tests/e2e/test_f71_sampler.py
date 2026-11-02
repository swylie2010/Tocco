"""Shipping-host sfizz external-sample qualification; run through run.ps1.
Requires the explicitly installed sfizz 1.2.3 x64 VST3. No download in tests.
"""
import base64
import hashlib
import json
import math
import os
from pathlib import Path
import time
import uuid

from f71_sample_fixture import sample_fixture
from test_f56_continuity import Client
from test_f68_mix import RATE, render, track, wait_for
from test_f71_plugins import comparison
from harness import parse_or_fail


def stale_sample(client, sample, report):
    client.command('set_selection', {'track_ids': ['f71'], 'region_ids': ['notes']})
    context = client.call('get_selected_musical_context')
    note = track(client.state(), 'f71')['regions'][0]['midi_notes'][0]
    proposal = client.call('submit_musical_proposal', {
        'author': 'F71 sampler qualification', 'source_revision': context['source_revision'],
        'selection_revision': context['selection_revision'], 'concern': 'Verify external sample identity.',
        'explanation': 'Move one note by one semitone.', 'range_start_beat': 0, 'range_end_beat': 4,
        'operations': [{'command_name': 'update_midi_note', 'arguments': {
            'note_id': note['id'], 'pitch': 61, 'start_beat': 0, 'length_beats': 2, 'velocity': 0.7}}]})
    queued = client.call('render_musical_proposal', {'proposal_id': proposal['proposal_id']})
    report['before_sample_mutation'] = client.job(queued['preview_job_id'])
    original = sample.read_bytes()
    changed = bytearray(original)
    changed[-100] ^= 64  # same filename and byte count, different PCM content
    sample.write_bytes(changed)
    try:
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            reply = client.raw('accept_musical_proposal', {
                'proposal_id': proposal['proposal_id'], 'approved_by_user': True})
            report['sample_mutation_refusal'] = reply
            if 'error' in reply:
                message = json.dumps(reply['error']).lower()
                assert any(word in message for word in ('changed', 'stale', 'fingerprint', 'identity')), reply
                break
            assert reply['result']['status'] != 'accepted', 'Changed external sample reused old approval'
            time.sleep(0.05)
        else:
            raise AssertionError('External sample invalidation did not resolve within 15 seconds')
        assert track(client.state(), 'f71')['regions'][0]['midi_notes'][0]['pitch'] == 60
    finally:
        sample.write_bytes(original)


def run():
    os.environ.setdefault('TOCCO_TEST_EXE', str(Path('build/Release/Tocco.exe').resolve()))
    root = Path('tests/temp').resolve() / ('f71-sampler-' + uuid.uuid4().hex)
    root.mkdir(parents=True)
    sfz, sample, seed = sample_fixture(root / 'external-resources')
    plugin_path = Path(os.environ.get('TOCCO_F71_SFIZZ_PATH', r'C:\Program Files\Common Files\VST3\sfizz.vst3')).resolve()
    report = {'root': str(root), 'exe': os.environ['TOCCO_TEST_EXE'],
        'exe_sha256': hashlib.sha256(Path(os.environ['TOCCO_TEST_EXE']).read_bytes()).hexdigest(),
        'asset_sha256': {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in (sfz, sample)},
        'fixture_origin': 'Generated PCM and SFZ; sfizz upstream version-0 state seed; subsequent saves use vendor state.'}
    client = Client(root)
    try:
        client.command('new_project')
        client.command('add_track', {'id': 'f71', 'type': 'midi', 'name': 'External sample instrument'})
        client.command('create_midi_region', {'track_id': 'f71', 'region_id': 'notes', 'start_beat': 0, 'length_beats': 4})
        client.command('add_midi_note', {'region_id': 'notes', 'pitch': 60, 'start_beat': 0, 'length_beats': 2, 'velocity': 0.7})
        client.command('rescan_plugin', {'plugin_path': str(plugin_path)})
        scanned = wait_for(client, lambda s: s['project_metadata']['plugin_scan_status'] != 'scanning', 'sfizz scan', 20)
        plugin = next(p for p in scanned['project_metadata']['scanned_plugins']
            if p['path'].lower() == str(plugin_path).lower() and p['name'] == 'sfizz')
        report['plugin'] = plugin
        client.command('add_insert_effect', {'track_id': 'f71', 'effect_id': 'sampler', 'effect_type': 'vst_plugin',
            'plugin_path': str(plugin_path), 'plugin_name': plugin['name'], 'is_instrument': True,
            'state_base64': base64.b64encode(seed).decode(), 'parameters': {}})
        client.command('set_plugin_dependencies', {'track_id': 'f71', 'plugin_id': 'sampler', 'files': [str(sfz), str(sample)]})
        left, right = render(client, root, 'sampled-instrument')
        report['peak'] = max(abs(x) for x in left + right)
        assert report['peak'] > 0.001, report
        # Independent musical oracle: generated middle-C sample remains middle C.
        window = left[int(RATE * 0.1):int(RATE * 0.6)]
        crossings = sum(a <= 0 < b for a, b in zip(window, window[1:]))
        report['measured_hz'] = crossings / (len(window) / RATE)
        assert abs(report['measured_hz'] - 261.625565) < 5, report
        controls = parse_or_fail(client.command('list_plugin_parameters', {'track_id': 'f71', 'plugin_id': 'sampler'})['created_id'], 'F71 sampler parameters')
        report['controls'] = controls
        control = next(p for p in controls if 'volume' in p['name'].lower())
        client.command('set_plugin_parameter', {'track_id': 'f71', 'plugin_id': 'sampler',
            'parameter_name': control['parameter_id'], 'value': 0.65})
        song = root / 'sampled.tocco'
        client.command('save_project', {'path': str(song)})
        client.command('load_project', {'path': str(song)})
        fx = track(client.state(), 'f71')['inserts'][0]
        report['reopened_insert'] = fx
        assert fx['state_base64'] and base64.b64decode(fx['state_base64']) != seed
        assert abs(fx['parameters'][control['parameter_id']] - 0.65) < 0.001, fx
        assert set(fx['plugin_assets']) == {str(sfz), str(sample)}, fx
        reopened, _ = render(client, root, 'reopened-sample')
        assert max(abs(x) for x in reopened) > 0.001
        client.command('freeze_track', {'track_id': 'f71'})
        wait_for(client, lambda s: track(s, 'f71')['is_frozen'], 'sample freeze')
        frozen, _ = render(client, root, 'frozen-sample')
        assert max(abs(x) for x in frozen) > 0.001
        client.command('unfreeze_track', {'track_id': 'f71'})
        stale_sample(client, sample, report)
        comparison(client, root, report)
        static, _ = render(client, root, 'before-automation')
        for beat, value in ((0, 0.2), (1, 0.9)):
            client.command('add_automation_point', {'track_id': 'f71', 'parameter_id': control['automation_id'], 'beat': beat, 'value': value})
        automated, _ = render(client, root, 'automated-sample')
        assert len(static) == len(automated)
        report['automation_difference_rms'] = math.sqrt(sum((a-b)**2 for a,b in zip(static,automated))/len(static))
        assert report['automation_difference_rms'] > 0.00001, report
        # F72: archive_project is a job, like render_to_file; wait for it before opening the copy.
        client.job(client.command('archive_project', {'destination_folder': str(root), 'archive_name': 'sample-archive'})['created_id'])
        archive = root / 'sample-archive' / 'sample-archive.mbx'
        client.command('load_project', {'path': str(archive)})
        archived, _ = render(client, archive.parent, 'archive-sample')
        assert max(abs(x) for x in archived) > 0.001
        report['archive_scope'] = 'Reopened with declared external resources still present; whole-project portability belongs to F72.'
        report['ok'] = True
    finally:
        report['calls'] = client.calls
        (root / 'report.json').write_text(json.dumps(report, indent=2), encoding='utf-8')
        client.close()
        print('F71 sampler evidence:', root, flush=True)


if __name__ == '__main__':
    run()
