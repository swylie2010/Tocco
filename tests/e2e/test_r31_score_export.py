"""R31 shared MCP score-export route: isolated song/files, no recording or model.
One bounded renderer launch, existing drained IPC client, expected a few seconds.
"""
import json
from pathlib import Path
import uuid
from test_f56_continuity import Client

root = Path('tests/temp').resolve() / ('r31-score-' + uuid.uuid4().hex)
root.mkdir()
client = Client(root)
try:
    client.command('new_project')
    client.command('add_track', {'id': 'keys', 'name': 'Score fixture', 'type': 'midi'})
    client.command('create_midi_region', {'track_id': 'keys', 'region_id': 'bar', 'start_beat': 0, 'length_beats': 4})
    client.command('add_midi_note', {'region_id': 'bar', 'pitch': 60, 'start_beat': 0, 'length_beats': 1, 'velocity': 0.5})
    client.command('save_project', {'path': str(root / 'song.tocco')})
    before = (root / 'song.tocco').read_bytes()
    blocked = client.raw('dispatch_command', {'command_name': 'export_score_pdf',
        'arguments': {'file_path': str(root.parent / 'outside.pdf')}})
    assert 'error' in blocked or blocked.get('result', {}).get('success') is False, blocked
    assert 'SEC2' in str(blocked), blocked
    output = root / 'score.pdf'
    output.write_bytes(b'previous destination bytes')
    queued = client.command('export_score_pdf', {'file_path': str(output)})
    job = client.job(queued['created_id'])
    assert output.read_bytes().startswith(b'%PDF-'), job
    assert (root / 'song.tocco').read_bytes() == before
    assert not list(root.glob('.tocco-score-*'))
    print(json.dumps({'job': job, 'queued': queued, 'path_refusal': blocked, 'pdf_bytes': output.stat().st_size}, indent=2))
finally:
    client.close()
