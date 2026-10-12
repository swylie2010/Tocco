"""Assert the native revised-protection refusal using the independent review's
exact fixture sequence. The original diagnostic remains unchanged in evidence."""
import sys
import json
import uuid
from pathlib import Path
sys.path.insert(0, str(Path('tests/e2e').resolve()))
from test_f56_continuity import Client

root = Path('tests/temp').resolve() / ('f56-review-' + uuid.uuid4().hex)
root.mkdir()
client = Client(root)
try:
    client.command('new_project')
    client.command('add_track', {'id':'keys','name':'Review fixture','type':'midi'})
    client.command('create_midi_region', {'track_id':'keys','region_id':'passage','start_beat':0,'length_beats':4})
    client.command('add_midi_note', {'region_id':'passage','pitch':60,'start_beat':0,'length_beats':1,'velocity':0.5})
    client.command('set_selection', {'track_ids':['keys'],'region_ids':['passage']})
    client.command('save_project', {'path':str(root / 'song.tocco')})
    context = client.call('get_selected_musical_context')
    note = client.state()['tracks'][0]['regions'][0]['midi_notes'][0]
    identity = {'project_id':context['project_id'],'source_revision':context['source_revision']}
    intention = client.call('write_musical_intention', dict(identity, action='create', wording='Review fixture',author='independent review',start_beat=0,end_beat=4,protected_ids=[]))
    proposal = client.call('submit_musical_proposal', {'author':'independent review','concern':'Review fixture','explanation':'Raise note','expected_effect':'Higher pitch','source_revision':context['source_revision'],'selection_revision':context['selection_revision'],'range_start_beat':0,'range_end_beat':4,'operations':[{'command_name':'update_midi_note','arguments':dict(note_id=note['id'],pitch=72,start_beat=0,length_beats=1,velocity=0.5)}]})
    revised = client.call('write_musical_intention', dict(identity,action='revise',intention_id=intention['intention']['id'],wording='Now preserve this note',author='independent review',start_beat=0,end_beat=4,protected_ids=[note['id']]))
    result = client.raw('render_musical_proposal', {'proposal_id':proposal['proposal_id']})
    assert 'error' in result, result
    assert 'protected object' in result['error']['message'], result
    report = {'protected_id':note['id'],'revised_intention':revised['intention'],'render_response':result}
    print(json.dumps(report,indent=2))
finally:
    client.close()
