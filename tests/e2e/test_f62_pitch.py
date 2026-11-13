"""F62 real production command/edit/persistence/export route; isolated song and media.
Independent zero-crossing pitch oracle. Every process uses the drained Client.
Artifacts and literal settings/source hashes are retained for independent review.
"""
import hashlib
import json
import math
from pathlib import Path
import shutil
import struct
import time
import uuid
import wave
from test_f56_continuity import Client, parse_or_fail


def full_job(client, job_id):
    """R38 N38: a pitch reading is summarised by default; read it whole, page by page, as stored."""
    client.job(job_id)  # waits until it is done
    text, offset = '', 0
    while True:
        page = parse_or_fail(client.call('get_job', {'job_id': job_id, 'include': 'full', 'offset': offset,
                                                      'limit': 60000})['content'][0]['text'], 'F62 job page')
        text += page.get('result_ref', '')
        if 'next_offset' not in page:
            return parse_or_fail(text, 'F62 pitch reading')
        offset = page['next_offset']


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def region(client, name='voice'):
    return next(r for t in client.state()['tracks'] for r in t['regions'] if r['id']==name)


def render(client, root, name):
    path=root/(name+'.wav')
    queued=client.command('render_to_file',{'file_path':str(path),'start_beat':0,'end_beat':4,
                                          'sample_rate':44100,'bit_depth':16})
    client.job(queued['created_id'])
    with wave.open(str(path),'rb') as audio:
        assert audio.getnframes()==88200, audio.getnframes()
        data=struct.unpack('<'+'h'*(audio.getnframes()*audio.getnchannels()),audio.readframes(audio.getnframes()))
        mono=data[::audio.getnchannels()]
    return path,mono


def frequency(samples):
    crossings=[]
    for n in range(11026,33075):
        a,b=samples[n-1:n+1]
        if a<=0<b:
            crossings.append(n-1-a/(b-a))
    assert len(crossings)>20, 'Pitch output has no measurable sustained tone'
    return 44100*(len(crossings)-1)/(crossings[-1]-crossings[0])


def accepted(client, job, previous):
    client.job(job)
    deadline=time.monotonic()+5
    while time.monotonic()<deadline:
        current=region(client)
        if current['active_take_id']!=previous:
            return current
        time.sleep(.01)
    raise AssertionError('F62 accepted result did not reach the selected take within 5 seconds')


def unavailable_export(client, root, name):
    queued=client.command('render_to_file',{'file_path':str(root/(name+'.wav')),
        'start_beat':0,'end_beat':4,'sample_rate':44100,'bit_depth':16})
    deadline=time.monotonic()+45
    while time.monotonic()<deadline:
        job=parse_or_fail(client.call('get_job',{'job_id':queued['created_id']})['content'][0]['text'],'F62 unavailable export job')
        if job['status'].lower() not in ('queued','running'):
            assert job['status'].lower()=='failed', job
            assert 'Pitch audio unavailable' in json.dumps(job), job
            return job
        time.sleep(.05)
    raise AssertionError('Unavailable pitch export exceeded 45 seconds')


def main():
    root=(Path('tests/temp')/('f62-pitch-'+uuid.uuid4().hex)).resolve(); root.mkdir(parents=True)
    source=root/'source.wav'
    with wave.open(str(source),'wb') as audio:
        audio.setparams((1,2,44100,88200,'NONE','not compressed'))
        hz=440*2**(35/1200)
        audio.writeframes(struct.pack('<'+'h'*88200,*[int(10000*math.sin(2*math.pi*hz*n/44100)) for n in range(88200)]))
    source_hash=digest(source); client=Client(root); report={'root':str(root),'source_sha256':source_hash}
    try:
        client.command('new_project'); client.command('add_track',{'id':'track','type':'audio','name':'F62 pitch'})
        client.command('import_audio_file',{'track_id':'track','region_id':'voice','file_path':str(source),
                                          'start_beat':0,'loop_original_bpm':120,'loop_bpm_policy':'ignore'})
        original=region(client)['active_take_id']
        original_choice=original or 'voice_take_1'
        before_analysis=client.state()
        analysis_job=client.command('analyze_pitch',{'region_id':'voice'})
        analysis=full_job(client,analysis_job['created_id'])
        assert analysis['source_sha256']==source_hash
        assert analysis['noteEvents'] and any(frame['confidence']>=.65 for frame in analysis['frames'])
        assert client.state()==before_analysis, 'Pitch analysis mutated the song'
        original_export,original_samples=render(client,root,'original')
        for shift in (-2,2):
            previous=region(client)['active_take_id']
            bypass_job=client.command('tune_take',{'region_id':'voice','strength_pct':0,'transpose_semitones':shift})
            bypass=accepted(client,bypass_job['created_id'],previous)
            bypass_take=next(t for t in bypass['takes'] if t['take_id']==bypass['active_take_id'])
            assert parse_or_fail(bypass_take['pitch_profile_json'],'F62 bypass metadata')['operation']=='bypass'
            assert render(client,root,'bypass-'+str(shift))[1]==original_samples, 'Zero strength did not bypass transposition'
            client.command('undo')
            assert region(client)['active_take_id']==original_choice
        original=region(client)['active_take_id']
        report['zero_strength_transpose_bypass']=[-2,2]
        queued=client.command('tune_take',{'region_id':'voice','strength_pct':100,'selected_note':0,
                                         'quantize_to_key':True,'expected_source_sha256':analysis['source_sha256']})
        tuned=accepted(client,queued['created_id'],original); tuned_id=tuned['active_take_id']
        corrected_path,corrected=render(client,root,'corrected')
        error=1200*math.log2(frequency(corrected)/440)
        assert abs(error)<=5, ('F62 correction route failed detuned-frequency oracle',error)
        report['correction_error_cents']=error
        client.command('undo'); assert region(client)['active_take_id']==original_choice
        assert render(client,root,'undo-original')[1]==original_samples
        client.command('redo'); assert region(client)['active_take_id']==tuned_id
        assert render(client,root,'redo')[1]==corrected
        client.command('select_take',{'region_id':'voice','take_id':original_choice})
        assert render(client,root,'original-again')[1]==original_samples
        client.command('splice_take',{'region_id':'voice','splices':[{'split_beat':1,'take_id':tuned_id}],
                                     'end_beat':3,'crossfade_beats':.05})
        comp=render(client,root,'comp')[1]
        assert comp[:18000]==original_samples[:18000], 'Splice altered audio before the selected phrase'
        client.command('undo'); assert region(client)['active_take_id']==original_choice
        client.command('redo'); assert render(client,root,'comp-redo')[1]==comp
        target=root/'saved-as'; target.mkdir()
        client.command('save_project',{'path':str(target/'song.tocco')})
        client.command('load_project',{'path':str(target/'song.tocco')})
        assert render(client,target,'reopened')[1]==comp, 'Save As/reopen substituted pitch audio'
        client.command('freeze_track',{'track_id':'track'})
        deadline=time.monotonic()+45
        while not client.state()['tracks'][0]['is_frozen'] and time.monotonic()<deadline:
            time.sleep(.05)
        assert client.state()['tracks'][0]['is_frozen'], 'F62 freeze completion exceeded 45 seconds'
        frozen=render(client,target,'frozen')[1]
        assert max(abs(a-b) for a,b in zip(frozen,comp))<=1, 'Freeze changed audio beyond one PCM16 conversion unit'
        client.command('unfreeze_track',{'track_id':'track'})
        audible=next(r for track in client.state()['tracks'] for r in track['regions']
                     if r['active_take_id']==tuned_id)
        selected=next(t for t in audible['takes'] if t['take_id']==tuned_id)
        derived=Path(selected['file_reference'])
        if not derived.is_absolute(): derived=target/derived
        derived=derived.resolve(); derived.relative_to(root)
        accepted_bytes=derived.read_bytes()
        assert digest(derived)==parse_or_fail(selected['pitch_profile_json'],'F62 accepted profile')['output_sha256']
        missing=derived.with_suffix('.f62-held')
        assert not missing.exists()
        try:
            derived.rename(missing)
            report['missing_result_refusal']=unavailable_export(client,target,'missing-result')
        finally:
            if missing.exists(): missing.rename(derived)
        try:
            derived.write_bytes(accepted_bytes+b'changed accepted audio')
            report['changed_result_refusal']=unavailable_export(client,target,'changed-result')
        finally:
            derived.write_bytes(accepted_bytes)
        assert render(client,target,'restored-pitch')[1]==comp
        assert digest(source)==source_hash, 'Original source was changed'
        report.update(status='passed',human_listening='pending',calls=client.calls)
        (root/'report.json').write_text(json.dumps(report,indent=2))
        print('F62_EDITING_SESSION_PASS',json.dumps(report))
    finally:
        client.close()


if __name__=='__main__':
    main()
