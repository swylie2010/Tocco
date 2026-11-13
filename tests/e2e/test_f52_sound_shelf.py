"""F52 shelf through published agent routes, isolated profile and licensed fixtures.
Checks every sampled patch's mapped registers/velocities/releases, immutable song,
atomic pack lifecycle, named negative cases and project-owned media after removal.
No microphone capture; run through run.ps1. Data and actual readings are retained.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import time
from harness import StreamQueue, send_json_rpc, terminate_and_wait, parse_or_fail
from test_mcp_e2e import get_shadow_state


class ShelfSession:
    """Own the test process and its bounded published-command connection."""
    def __init__(self, exe, root):
        self.root=root
        self.errors=(root/'stderr.log').open('w',encoding='utf-8')
        env=dict(os.environ,TOCCO_APP_DATA_ROOT=str(root/'profile'))
        self.process=subprocess.Popen([str(exe),'--headless','--project-root',str(root)],
            stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=self.errors,
            text=True,encoding='utf-8',env=env)
        self.process.stdout_queue=StreamQueue(self.process.stdout)

    def tool(self, name, **args):
        response=send_json_rpc(self.process,{'jsonrpc':'2.0','id':52,'method':'tools/call',
            'params':{'name':name,'arguments':args}},timeout=60)
        assert 'error' not in response,(name,response)
        return response['result']

    def command(self, command_name, **args):
        response=self.tool('dispatch_command',command_name=command_name,arguments=args)
        assert response.get('success'),(command_name,response)
        return response

    def job(self, response, expected='done'):
        job_id=response['created_id'];deadline=time.monotonic()+120
        while time.monotonic()<deadline:
            result=self.tool('get_job',job_id=job_id)
            data=parse_or_fail(result['content'][0]['text'])
            if data.get('status') in ('done','failed','cancelled'):
                assert data['status']==expected,data
                return data
            time.sleep(.05)
        raise AssertionError(f'Job {job_id} exceeded 120 seconds; inspect {self.root}')

    @staticmethod
    def content(response):
        return json.JSONDecoder().raw_decode(response['content'][0]['text'])[0]

    def close(self):
        terminate_and_wait(self.process,name='F52 sound shelf proof')
        self.errors.close()


def reference_failures(preset, data):
    """Check actual note windows; leave timbre/usefulness to a listener."""
    notes=data['reference_notes'];assert len(notes)==9,data
    failures=[]
    for register in range(3):
        group=notes[register*3:register*3+3]
        for row in group:
            if row['rms']<=1e-5:failures.append([preset['name'],'dead note',row])
            if row['peak']>=.8:failures.append([preset['name'],'output protection engaged at reference level',row])
        for low,high in zip(group,group[1:]):
            if high['rms']>=4*low['rms']:failures.append([preset['name'],'12 dB velocity jump',low,high])
    return failures


def measure_patches(session):
    catalog=session.content(session.command('list_instrument_presets',limit=100,detail='full'))  # R38 N45: levels are in the full rows
    sampled=[row for row in catalog['items'] if row['type'] in ('sfz','sampler')]
    assert len(sampled)>=12,catalog
    readings=[];failures=[]
    for preset in (row for row in catalog['items'] if row['type']!='vst'):
        assert preset['available'],preset
        completed=session.job(session.command('audition_instrument',preset=preset['asset_id'],play=False))
        data=parse_or_fail(completed['result_ref']);data['asset_id']=preset['asset_id']
        readings.append(data);failures.extend(reference_failures(preset,data))
        print('PATCH',preset['name'],data['audition_trim_db'],flush=True)
    (session.root/'instrument-levels.json').write_text(json.dumps({'patches':readings,'failures':failures},indent=2),encoding='utf-8')
    return failures


def measure_loops(session):
    catalog=session.tool('list_loops',limit=100);readings=[]
    for loop in catalog['loops']:
        if not loop['available']:continue
        completed=session.job(session.command('audition_loop',asset_id=loop['asset_id'],play=False))
        level=parse_or_fail(completed['result_ref']);level['asset_id']=loop['asset_id']
        assert level['rms']>1e-6,loop
        assert level['prepared_peak']*10**(level['audition_trim_db']/20)<=.501189,level
        readings.append(level)
    assert len(readings)>=48,len(readings)
    (session.root/'loop-levels.json').write_text(json.dumps(readings,indent=2),encoding='utf-8')


def install_pack(session):
    fixtures=Path('tests/fixtures/f52_packs').resolve();c=session.command;j=session.job
    bad=j(c('library_pack',action='install',target=str(fixtures/'bad_hash')),expected='failed')
    assert 'Pack hash mismatch' in bad['error'],bad
    installed=parse_or_fail(j(c('library_pack',action='install',target=str(fixtures/'valid')))['result_ref'])
    assert installed['status']=='installed',installed
    listing=session.content(c('list_library_packs',limit=1))
    assert listing['total']==1 and len(listing['items'])==1,listing
    return Path(listing['items'][0]['folder'])


def remove_pack_after_save(session, pack_folder):
    c=session.command;root=session.root
    c('add_track',id='owned',name='Owned loop',type='audio')
    c('save_project',path=str(root/'song.tocco'))
    c('import_audio_file',track_id='owned',file_path=str(pack_folder/'pulse.wav'),start_beat=0)
    (root/'elsewhere').mkdir()
    c('save_project',path=str(root/'elsewhere'/'saved.tocco'))
    removed=parse_or_fail(session.job(c('library_pack',action='remove',target='f52-proof-pack'))['result_ref'])
    assert removed['status']=='removed' and not pack_folder.exists(),removed
    c('load_project',path=str(root/'elsewhere'/'saved.tocco'))
    session.job(c('render_to_file',file_path=str(root/'elsewhere'/'after-removal.wav'),start_beat=0,end_beat=1,sample_rate=44100,bit_depth=16))  # a job since F53 s4
    import wave
    from array import array
    with wave.open(str(root/'elsewhere'/'after-removal.wav'),'rb') as wav:
        samples=array('h',wav.readframes(wav.getnframes()))
    assert max(map(abs,samples))>1000,'Pack removal lost the project-owned loop'


def exercise(exe, root):
    session=ShelfSession(exe,root)
    try:
        before=get_shadow_state(session.process,53)
        failures=measure_patches(session);measure_loops(session)
        after=get_shadow_state(session.process,54)
        assert before['tracks']==after['tracks'],'Audition mutated song tracks'
        remove_pack_after_save(session,install_pack(session))
        assert not failures,failures
        print('F52 SHELF PROOF: PASS',flush=True)
    finally:
        session.close()


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', default='build/Release/Tocco_testing.exe')
    args = parser.parse_args()
    exe = Path(args.exe).resolve()
    root = (Path('.generated') / ('f52-shelf-' + time.strftime('%Y%m%d-%H%M%S'))).resolve()
    root.mkdir(parents=True)
    (root / 'binary.json').write_text(json.dumps({'exe': str(exe), 'sha256': hashlib.sha256(exe.read_bytes()).hexdigest()}, indent=2))
    print('ARTIFACTS:', root, flush=True)
    exercise(exe, root)
