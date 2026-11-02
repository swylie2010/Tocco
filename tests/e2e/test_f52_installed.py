"""Production-package F52 acceptance, isolated profile and empty working folder.
Reuses the three shipped examples and the original F51 96-BPM minute's MIDI.
Only published commands edit songs. Python/libsndfile decodes exported audio;
hardware/listening/take decisions remain explicitly human, never inferred here.
Usage through run.ps1: python tests/e2e/test_f52_installed.py --installed DIR
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import time
import tempfile
import numpy as np
import soundfile as sf
from harness import StreamQueue, send_json_rpc, terminate_and_wait, parse_or_fail


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def decode(path, seconds=None):
    data, rate = sf.read(str(path), dtype='float64', always_2d=True)
    assert data.size and np.isfinite(data).all(), path
    duration = len(data) / rate
    if seconds is not None: assert abs(duration - seconds) < .16, (path, duration, seconds)
    def rms(part): return float(np.sqrt(np.mean(part ** 2))) if part.size else 0.0
    report = {'file':str(path), 'sha256':sha(path), 'sample_rate':rate, 'frames':len(data),
        'seconds':duration, 'peak':float(np.max(np.abs(data))), 'rms':rms(data),
        'beginning_rms':rms(data[:rate]), 'end_rms':rms(data[-rate:]),
        'last_50ms_rms':rms(data[-max(1,rate//20):]), 'clipping_samples':int(np.count_nonzero(np.abs(data) >= 1.0))}
    assert report['rms'] > 1e-5 and report['clipping_samples'] == 0, report
    return report, data


class Session:
    def __init__(self, installed, root, log):
        self.installed, self.root, self.log, self.sequence = installed, root, log, 0
        working = root / 'empty-working-directory'; working.mkdir(exist_ok=True)
        self.errors = (root / 'stderr.log').open('a',encoding='utf-8')
        env=dict(os.environ, TOCCO_APP_DATA_ROOT=str(root/'profile'), TOCCO_DISABLE_FILE_IPC='1')
        self.process=subprocess.Popen([str(installed/'Tocco.exe'),'--headless','--project-root',str(root)],
            cwd=working, env=env, stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=self.errors,text=True,encoding='utf-8')
        self.process.stdout_queue=StreamQueue(self.process.stdout)
        self.log.write(json.dumps({'session_pid':self.process.pid,'executable':str(installed/'Tocco.exe'),'working_directory':str(working)})+'\n');self.log.flush()

    def tool(self, tool_name, **args):
        self.sequence+=1
        response=send_json_rpc(self.process,{'jsonrpc':'2.0','id':self.sequence,'method':'tools/call',
            'params':{'name':tool_name,'arguments':args}},timeout=180)
        self.log.write(json.dumps({'tool':tool_name,'arguments':args,'response':response})+'\n');self.log.flush()
        assert 'error' not in response,(tool_name,response)
        return response['result']

    def command(self, command_name, **args):
        result=self.tool('dispatch_command',command_name=command_name,arguments=args)
        assert result.get('success'),(command_name,result)
        return result

    @staticmethod
    def content(result):
        if 'content' not in result: return result
        return json.JSONDecoder().raw_decode(result['content'][0]['text'])[0]

    def state(self): return self.content(self.tool('get_shadow_state'))

    def job(self, result):
        job_id=result['created_id'];deadline=time.monotonic()+180
        while time.monotonic()<deadline:
            state=self.content(self.tool('get_job',job_id=job_id))
            if state['status'] in ('done','failed','cancelled','stale'):
                assert state['status']=='done',state
                return state
            time.sleep(.05)
        raise AssertionError(f'Job {job_id} exceeded 180 seconds')

    def render(self, path, end=96):
        # render_to_file is a job (F53 s4, 2026-09-29): the file exists once the job is done.
        self.job(self.command('render_to_file',file_path=str(path),start_beat=0,end_beat=end,sample_rate=44100,bit_depth=16))
        return decode(path)

    def restart(self):
        # A new process rules out engine/sample caches masking missing media.
        # This is a harness restart; normal GUI Quit is witnessed separately.
        self.close()
        self.__init__(self.installed,self.root,self.log)

    def close(self):
        terminate_and_wait(self.process,name='F52 installed acceptance');self.errors.close()


def verify_install(installed):
    manifest=parse_or_fail((installed/'package-manifest.json').read_text())
    assert manifest['schema']==1 and manifest['application']=='Tocco'
    for item in manifest['files']:
        path=installed/item['path']; assert path.resolve().is_relative_to(installed)
        assert path.is_file() and path.stat().st_size==item['bytes'] and sha(path)==item['sha256'],item
    assert not (installed/'Tocco_testing.exe').exists()
    assert not list(installed.rglob('mock_*'))
    expected={item['path']:item['sha256'] for item in manifest['files']}
    actual={path.relative_to(installed).as_posix() for path in installed.rglob('*')
        if path.is_file() and path.name!='package-manifest.json'}
    assert actual==set(expected),('Installed inventory changed',actual.symmetric_difference(expected))
    expected['$manifest_sha256']=sha(installed/'package-manifest.json')
    return expected


def require_portable_media(value):
    """A moved archive may reference its own media or installed logical assets."""
    keys={'file_reference','sfz_path','frozen_file_reference','reference_track_path'}
    if isinstance(value,dict):
        for key,item in value.items():
            if key in keys and isinstance(item,str) and item:
                path=Path(item)
                assert not path.is_absolute() and '..' not in path.parts,(key,item)
            require_portable_media(item)
    elif isinstance(value,list):
        for item in value:require_portable_media(item)


def template_roundtrip(session, installed, report, template_id):
    template=installed/'assets/templates'/f'{template_id}.json'; before=sha(template)
    session.command('new_from_template',template_id=template_id)
    status=session.content(session.tool('get_gui_status'))
    assert status['project_file_path']=='',status
    state=session.state();end=max(r['start_beat']+r['length_beats'] for t in state['tracks'] for r in t['regions'])
    folder=session.root/'templates'/template_id;folder.mkdir(parents=True)
    session.command('save_project',path=str(folder/'copy.tocco'))
    first,audio=session.render(folder/'before.wav',end)
    session.command('load_project',path=str(folder/'copy.tocco'))
    second,reopened=session.render(folder/'reopened.wav',end)
    assert np.array_equal(audio,reopened),template_id
    # F72: archive_project, publish_song and export_stems are jobs, like render_to_file.
    session.job(session.command('archive_project',destination_folder=str(folder/'archive'),archive_name=template_id))
    archive=next((folder/'archive').rglob('*.mbx'))
    moved=session.root/'moved-templates'/template_id;shutil.copytree(archive.parent,moved)
    session.restart();session.command('load_project',path=str(moved/archive.name))
    require_portable_media(session.state())
    third,archived=session.render(moved/'reopened.wav',end)
    assert np.array_equal(audio,archived),template_id
    assert sha(template)==before
    report['templates'].append({'id':template_id,'unsaved_copy':True,'installed_unchanged':True,
        'decoded_save_reopen_identical':True,'archive_reopen_identical':True,'audio':first,'human_verdict':'Prior Sep12 positive group verdict retained; individual verdict not inferred.'})
    print('TEMPLATE PASS:',template_id,flush=True)



def templates(session, installed, report):
    listing=session.content(session.command('list_project_templates',limit=100))
    before=session.state()['tracks']
    missing=session.tool('dispatch_command',command_name='new_from_template',arguments={'template_id':'../Acoustic Song'})
    assert not missing['success'] and 'unavailable' in missing['content'][0]['text'],missing
    assert session.state()['tracks']==before
    for template_id in ('Acoustic Song','Electronic Groove','Band Arrangement'):
        assert any(row['id']==template_id for row in listing['items'])
        template_roundtrip(session,installed,report,template_id)


def build_first_hour(session):
    c=session.command;root=session.root; song=root/'song'; song.mkdir()
    c('new_project');c('set_tempo',bpm=96);c('set_project_key',key='C minor')
    c('save_project',path=str(song/'First Hour.tocco'))
    loops=session.content(session.tool('list_loops',limit=100))['loops']
    groove=next(row for row in loops if row['file']=='Starter_Pocket_02_96BPM_Unpitched.wav')
    guitar=next(row for row in loops if row['file']=='Starter_Nylon_05_120BPM_Em.wav' and row['mode']=='minor' and row['available'])
    c('add_track',id='piano',name='First Hour Piano',type='midi')
    c('set_track_instrument',track_id='piano',preset='acoustic_piano')
    c('create_midi_region',track_id='piano',start_beat=0,length_beats=96,region_id='melody')
    fixture=parse_or_fail((Path(__file__).resolve().parents[1]/'fixtures/f52_first_hour_midi.json').read_text())
    for index,note in enumerate(fixture['notes']): c('add_midi_note',region_id='melody',note_id=f'melody_{index}',**note)
    c('set_volume',track_id='piano',volume_db=-16)
    c('add_track',id='groove',name='Installed Pocket 02',type='audio')
    for index in range(6):
        c('import_audio_file',track_id='groove',file_path=groove['absolute_path'],start_beat=index*16,region_id=f'groove_{index}')
    c('set_volume',track_id='groove',volume_db=-8)
    c('add_track',id='guitar',name='Installed Guitar Part',type='audio')
    c('import_audio_file',track_id='guitar',file_path=guitar['absolute_path'],start_beat=16,region_id='guitar_part')
    c('set_volume',track_id='guitar',volume_db=-14)
    c('save_project',path=str(song/'First Hour.tocco'))
    return song,fixture,guitar


def edit_first_hour(session, song, fixture, guitar):
    c=session.command
    before,before_audio=session.render(song/'before-timing.wav')
    # Source midpoint starts at beat 24 regardless of authored source BPM.
    source_seconds=8*60/guitar['bpm']
    anchor=c('add_timing_anchor',region_id='guitar_part',source_seconds=source_seconds,target_beat=24.25)['created_id']
    after,after_audio=session.render(song/'after-timing.wav')
    delta=float(np.sqrt(np.mean((after_audio-before_audio)**2)));assert delta>1e-5,delta
    c('undo');_,undone=session.render(song/'timing-undone.wav');assert np.array_equal(before_audio,undone)
    c('redo')
    changed=dict(fixture['notes'][8]);changed['pitch']+=12
    c('update_midi_note',note_id='melody_8',**changed)
    for name,start,length in [('Intro',0,16),('Verse',16,32),('Chorus',48,32),('Outro',80,16)]:
        section=c('add_section',name=name,start_beat=start,length_beats=length)['created_id']
    before_sections=session.state()['tracks']
    before_section_layout=session.state()['project_metadata']['sections']
    # The long piano region crosses Outro's edge. The current shared contract
    # requires the same explicit choice offered by the GUI; never cut silently.
    refused=session.tool('dispatch_command',command_name='move_section',
                         arguments={'section_id':section,'start_beat':96})
    assert refused.get('isError') and 'crosses a section edge' in json.dumps(refused),refused
    assert session.state()['tracks']==before_sections
    assert session.state()['project_metadata']['sections']==before_section_layout
    c('move_section',section_id=section,start_beat=96,crossing_policy='split_at_boundaries')
    moved=session.state()
    assert next(s for s in moved['project_metadata']['sections'] if s['id']==section)['start_beat']==96
    piano=next(t for t in moved['tracks'] if t['id']=='piano')
    assert any(r['start_beat']==96 and r['length_beats']==16 for r in piano['regions']),piano
    c('undo')
    assert session.state()['tracks']==before_sections
    assert session.state()['project_metadata']['sections']==before_section_layout
    return delta


def checkpoint_first_hour(session, song):
    c=session.command
    for beat,value,id_ in [(0,-16,'fade_a'),(80,-16,'fade_b'),(95.75,-36,'fade_c')]:
        c('add_automation_point',track_id='piano',parameter_id='volume',beat=beat,value=value,id=id_)
    c('set_automation_curve_shape',track_id='piano',parameter_id='volume',point_ids=['fade_b'],shape='scurve')
    c('set_audio_region_fades',region_id='groove_5',fade_in_beats=0,fade_out_beats=1)
    c('save_project',path=str(song/'First Hour.tocco'))
    saved=session.job(c('save_named_version',label='F52 completed shelf',note='Original F51 MIDI reused. Sowily previously rejected both F50 alternatives and kept Original. New sounds await listening.'))
    version=parse_or_fail(saved['result_ref'])
    c('set_volume',track_id='guitar',volume_db=-24)
    restore=session.job(c('restore_version',version_id=version['id']))
    deadline=time.monotonic()+30
    while time.monotonic()<deadline:
        listing=session.content(c('list_versions',restore_job_id=restore['job_id']))
        if next(t for t in session.state()['tracks'] if t['id']=='guitar')['volume_db']==-14: break
        time.sleep(.05)
    else: raise AssertionError(('Restore not applied',listing))
    c('undo');assert next(t for t in session.state()['tracks'] if t['id']=='guitar')['volume_db']==-24
    c('redo')


def freeze_and_save_elsewhere(session):
    c=session.command;root=session.root
    c('freeze_track',track_id='piano') # This existing route returns acceptance, not a created job ID.
    deadline=time.monotonic()+30
    while time.monotonic()<deadline:
        if next(t for t in session.state()['tracks'] if t['id']=='piano')['is_frozen']:break
        time.sleep(.05)
    else: raise AssertionError('Accepted freeze did not reach the frozen track state within 30 seconds')
    c('unfreeze_track',track_id='piano')
    piano=next(t for t in session.state()['tracks'] if t['id']=='piano')
    assert not piano['is_frozen'] and not piano['frozen_file_reference']
    elsewhere=root/'song'/'elsewhere';elsewhere.mkdir()
    c('save_project',path=str(elsewhere/'First Hour.tocco'))
    disconnect_original_media(session)
    session.restart();c('load_project',path=str(elsewhere/'First Hour.tocco'))
    return elsewhere


def disconnect_original_media(session):
    """The MCP save route stays in its song sandbox; detach the old owned media."""
    source=(session.root/'song'/'audio').resolve()
    retired=(session.root/'song'/'disconnected-original-media').resolve()
    assert source.parent==retired.parent==(session.root/'song').resolve()
    assert source.is_relative_to(session.root.resolve()) and not retired.exists()
    assert source.is_dir()
    source.rename(retired)


def export_first_hour(session, elsewhere):
    c=session.command
    session.job(c('publish_song',destination_folder=str(elsewhere/'wav'),format='wav',sample_rate=44100,
        bit_depth=16,start_beat=0,end_beat=96,tail_mode='fixed',tail_seconds=2,archive_project=False,export_stems=False))
    master=next((elsewhere/'wav').rglob('*.wav'));final,final_audio=decode(master,62)
    assert final['beginning_rms'] > 1e-5,final
    assert final['last_50ms_rms'] < 1e-4,final
    session.job(c('publish_song',destination_folder=str(elsewhere/'compressed'),format='mp3',sample_rate=44100,
        bit_depth=16,bitrate_kbps=256,start_beat=0,end_beat=96,tail_mode='fixed',tail_seconds=2,archive_project=False,export_stems=False))
    mp3=next((elsewhere/'compressed').rglob('*.mp3'));compressed,_=decode(mp3,62)
    assert compressed['beginning_rms'] > 1e-5,compressed
    assert compressed['last_50ms_rms'] < 1e-4,compressed
    session.job(c('export_stems',destination_folder=str(elsewhere/'stems'),format='wav',sample_rate=44100,bit_depth=16,start_beat=0,end_beat=99.2))
    stems=[decode(path,62)[0] for path in (elsewhere/'stems').glob('*.wav')];assert len(stems)==3,stems
    return final,final_audio,compressed,stems


def reopen_first_hour_archive(session, final_audio):
    c=session.command;root=session.root
    session.job(c('archive_project',destination_folder=str(root/'archive'),archive_name='First Hour Archive'))
    archive=next((root/'archive').rglob('*.mbx'))
    moved=root/'moved-archive';shutil.copytree(archive.parent,moved)
    session.restart();c('load_project',path=str(moved/archive.name))
    require_portable_media(session.state())
    archived,archived_audio=session.render(moved/'reopened.wav',99.2)
    assert np.array_equal(final_audio,archived_audio),'Moved archive changed decoded song'
    return moved/archive.name


def first_hour(session, installed, report):
    song,fixture,guitar=build_first_hour(session)
    delta=edit_first_hour(session,song,fixture,guitar)
    checkpoint_first_hour(session,song)
    elsewhere=freeze_and_save_elsewhere(session)
    final,final_audio,compressed,stems=export_first_hour(session,elsewhere)
    archived_path=reopen_first_hour_archive(session,final_audio)
    report['first_hour']={'timing_change_rms':delta,'timing_undo_identical':True,'sections_undo_identical':True,
        'checkpoint_restore_undo':True,'freeze_unfreeze':True,
        'save_as_original_media_disconnected':True,'save_as_reopened_in_new_process':True,'track_count':3,'bpm':96,'key':'C minor',
        'wav':final,'compressed':compressed,'stems':stems,'archive_audio_identical':True,'archive_reopened_in_new_process':True,
        'song':str(elsewhere/'First Hour.tocco'),'archive':str(archived_path),
        'hardware':'Prior Sep16 live audio/MIDI pass retained; this run records no hardware.',
        'pending_human':['count-in/cycle/punch and take choice','hear timing edit','visible find/add/edit/save/export exercise','new musical content verdict'],
        'collaboration':'Prior reject-both/keep-Original decision retained; no new provider call.'}
    print('FIRST-HOUR WORKFLOW AUTOMATED PASS:',elsewhere,flush=True)


def main():
    parser=argparse.ArgumentParser();parser.add_argument('--installed',type=Path,required=True);args=parser.parse_args()
    installed=args.installed.resolve();before=verify_install(installed)
    repository=Path(__file__).resolve().parents[2]
    assert not installed.is_relative_to(repository), 'Extract the production package outside the repository'
    root=Path(tempfile.mkdtemp(prefix='Tocco-F52-acceptance-')).resolve()
    assert not root.is_relative_to(repository)
    report={'installed':str(installed),'executable_sha256':sha(installed/'Tocco.exe'),
        'independent_decoder':'libsndfile '+sf.__libsndfile_version__,
        'isolation':{'installed_and_song_roots_outside_repository':True,'fresh_profile':True,'empty_working_directory':True,
            'developer_paths':'Not supplied to the app; project sandbox limits media to project and executable assets. OS ACL isolation not claimed.'},
        'templates':[],'status':'running'}
    print('ARTIFACTS:',root,flush=True)
    with (root/'commands.jsonl').open('w',encoding='utf-8') as log:
        session=Session(installed,root,log)
        try:
            templates(session,installed,report);first_hour(session,installed,report)
            assert verify_install(installed)==before
            report['installed_tree_unchanged']=True;report['status']='automated_pass_human_pending'
        except Exception as error:
            report['status']='failed';report['error']=repr(error);raise
        finally:
            session.close();(root/'report.json').write_text(json.dumps(report,indent=2),encoding='utf-8')

if __name__=='__main__':main()
