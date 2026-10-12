"""F58 installed musical interaction, separate from the tone/marker proofs.
Runs only against an explicitly supplied verified production package. Uses its
Acoustic Piano to make three licensed/local performances, imports them as takes,
compares, splices B's middle phrase, Undo/Redo and reopens. Does not supply a
human listening verdict. Retains all sources, app call trace and SHA256 identities.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile
import wave

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_f56_continuity import Client
from harness import parse_or_fail


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def audio(client, destination):
    result = client.command('render_to_file', {'file_path': str(destination), 'start_beat': 0,
        'end_beat': 12, 'sample_rate': 44100, 'bit_depth': 24})
    client.job(result['created_id'])
    with wave.open(str(destination), 'rb') as reader:
        assert reader.getnframes() == 264600, reader.getnframes()
    return sha(destination)


def performance(client, root, name, pitches, velocity):
    client.command('new_project')
    client.command('add_track', {'id': 'piano', 'name': 'Three piano performances', 'type': 'midi'})
    client.command('set_track_instrument', {'track_id': 'piano', 'preset': 'Acoustic Piano'})
    client.command('set_volume', {'track_id': 'piano', 'volume_db': -12})
    client.command('create_midi_region', {'track_id': 'piano', 'region_id': 'notes', 'start_beat': 0, 'length_beats': 12})
    for beat, pitch in enumerate(pitches):
        client.command('add_midi_note', {'region_id': 'notes', 'pitch': pitch, 'start_beat': beat,
            'length_beats': 0.85, 'velocity': velocity})
    for beat, pitch in ((0,48),(4,43),(8,41)):
        client.command('add_midi_note', {'region_id': 'notes', 'pitch': pitch, 'start_beat': beat,
            'length_beats': 3.85, 'velocity': 0.55})
    client.command('save_project', {'path': str(root / (name + '-notes.tocco'))})
    destination = root / (name + '.wav')
    return destination, audio(client, destination)


def verified_install(identity_path):
    identity = parse_or_fail(identity_path.read_text(encoding='utf-8-sig'), 'F58 installed package identity')
    assert identity['status'] == 'verified', identity
    installed = Path(identity['installed'])
    executable = installed / 'Tocco.exe'
    assert sha(executable) == identity['executable_sha256'], 'installed executable changed'
    return identity, executable


def make_performances(client, root):
    sources = []
    for name, pitches, velocity in (
        ('A',[60,64,67,72,67,64,62,65,69,74,69,65],0.68),
        ('B',[60,64,67,72,74,72,69,67,69,74,69,65],0.75),
        ('C',[60,62,64,67,67,69,71,72,65,64,62,60],0.60)):
        path, digest = performance(client, root, name, pitches, velocity)
        sources.append({'name': name, 'path': str(path), 'sha256': digest})
    return sources


def import_performances(client, sources):
    client.command('new_project')
    for index, source in enumerate(sources):
        name = source['name']
        client.command('add_track', {'id': name, 'name': 'Take ' + name, 'type': 'audio'})
        if index:
            client.command('toggle_mute', {'track_id': name})
        client.command('import_audio_file', {'track_id': name, 'file_path': source['path'],
            'start_beat': 0, 'region_id': name, 'loop_original_bpm': 120, 'loop_bpm_policy': 'ignore'})
    for name in ('B','C'):
        client.command('add_take_from_region', {'region_id': 'A', 'source_region_id': name})
    region = next(t for t in client.state()['tracks'] if t['id']=='A')['regions'][0]
    return [take['take_id'] for take in region['takes']]


def compare_performances(client, ids, sources):
    for index, take_id in enumerate(ids):
        client.command('rename_take', {'region_id': 'A', 'take_id': take_id, 'label': 'Piano ' + sources[index]['name']})
        client.command('select_take', {'region_id': 'A', 'take_id': take_id})
        audition = client.command('audition_take', {'region_id': 'A', 'take_id': take_id, 'play': False})
        client.job(audition['created_id'])
    client.command('select_take', {'region_id': 'A', 'take_id': ids[0]})


def splice_history(client, root, ids):
    before = root / 'original-A.wav'
    original_hash = audio(client, before)
    client.command('splice_take', {'region_id': 'A', 'splices': [{'split_beat': 4, 'take_id': ids[1]}],
        'end_beat': 8, 'crossfade_beats': 0.05})
    comp = root / 'A-with-B-phrase.wav'
    comp_hash = audio(client, comp)
    assert comp_hash != original_hash, 'phrase replacement did not change the audio'
    client.command('undo')
    assert audio(client, root / 'undo-A.wav') == original_hash
    client.command('redo')
    assert audio(client, root / 'redo-comp.wav') == comp_hash
    (root / 'as').mkdir()
    client.command('save_project', {'path': str(root / 'as' / 'passage.tocco')})
    client.command('load_project', {'path': str(root / 'as' / 'passage.tocco')})
    assert audio(client, root / 'as' / 'reopened-comp.wav') == comp_hash
    return before, comp, original_hash, comp_hash


def deliver(report, sources, before, comp, output):
    for source in sources:
        assert sha(source['path']) == source['sha256'], 'original source changed'
    output.mkdir(parents=True, exist_ok=True)
    for source, name in ((before,'original-A.wav'),(Path(sources[1]['path']),'desired-B.wav'),(comp,'comp.wav')):
        shutil.copy2(source, output / name)
    report['listener_files'] = {name: {'path': str(output/name), 'sha256': sha(output/name)}
        for name in ('original-A.wav','desired-B.wav','comp.wav')}
    (Path(report['root']) / 'report.json').write_text(json.dumps(report, indent=2), encoding='utf-8')
    (output / 'identity.json').write_text(json.dumps(report, indent=2), encoding='utf-8')
    print(json.dumps(report, indent=2))


def run(identity_path, output):
    identity, executable = verified_install(identity_path)
    output = output.resolve()
    os.environ['TOCCO_TEST_EXE'] = str(executable)
    root = Path(tempfile.mkdtemp(prefix='Tocco-F58-passage-'))
    os.chdir(root)  # Both executable and cwd are outside checkout fallback ancestry.
    client = Client(root)
    report = {'scope': 'installed three-take musical workflow', 'human_phrase_retained': 'pending',
        'human_seam_objection': 'pending', 'performance_preference': 'not asked', 'package': identity,
        'desired_phrase': 'Take B, beats 4 through 8: D5, C5, A4, G4', 'root': str(root)}
    try:
        sources = make_performances(client, root)
        ids = import_performances(client, sources)
        compare_performances(client, ids, sources)
        before, comp, original_hash, comp_hash = splice_history(client, root, ids)
        report.update({'sources': sources, 'original_sha256': original_hash, 'comp_sha256': comp_hash,
            'take_ids': ids, 'undo_redo_reopen_exact': True, 'calls': client.calls})
        deliver(report, sources, before, comp, output)
    finally:
        client.close()


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--identity', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    run(args.identity, args.output)
