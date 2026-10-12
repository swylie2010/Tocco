"""F61 hand-placed landmarks through agent commands and the production exporter.
Three stereo impulses occupy nonuniform source positions in a trimmed region.
Expected output seconds are literal consequences of the 120 -> 60 BPM fixture.
No device, provider or user audio is accessed. IPC uses the bounded Client.
"""
import json
import math
import struct
import uuid
import wave
from pathlib import Path
from test_f56_continuity import Client


def run():
    root = Path('tests/temp').resolve() / ('f61-timing-' + uuid.uuid4().hex)
    root.mkdir(parents=True)
    samples = [0] * 168000
    for start in (36000,60000,96000):
        for i in range(1440):
            samples[start+i] = round(25000*math.exp(-120*i/48000)*math.sin(2*math.pi*1000*i/48000))
    path = root / 'source.wav'
    stereo = [value for sample in samples for value in (sample,round(sample*.5))]
    with wave.open(str(path), 'wb') as output:
        output.setparams((2,2,48000,168000,'NONE','not compressed'))
        output.writeframes(struct.pack('<'+'h'*len(stereo),*stereo))
    client = Client(root)
    try:
        client.command('new_project')
        client.command('add_track', {'id':'audio','name':'Independent landmarks','type':'audio'})
        client.command('import_audio_file', {'track_id':'audio','region_id':'phrase','file_path':str(path),
            'start_beat':0,'loop_original_bpm':120,'loop_bpm_policy':'applied'})
        client.command('trim_region', {'region_id':'phrase','start_beat':1,'end_beat':6})
        client.command('move_region', {'region_id':'phrase','track_id':'audio','start_beat':6})
        before_analysis = client.state()['tracks'][0]['regions'][0]
        analyses = []
        for _ in range(2):
            queued = client.call('detect_transients', {'region_id':'phrase','sensitivity':.5})
            analyses.append(client.job(queued['job_id']))
        assert analyses[0] == analyses[1], 'Repeated transient analysis moved its source positions'
        assert client.state()['tracks'][0]['regions'][0] == before_analysis, 'Analysis mutated anchors or source'
        client.command('add_tempo_event', {'start_beat':0,'bpm':120,'curve_type':'step'})
        client.command('add_tempo_event', {'start_beat':8,'bpm':60,'curve_type':'step'})
        # Off the ordinary tempo-fit grid by 50/50/100 ms, well beyond the 5 ms
        # tolerance: an engine which bypasses the timing map cannot pass this.
        for source, beat in ((.75,6.6),(1.25,7.4),(2,9.1)):
            client.command('add_timing_anchor', {'region_id':'phrase','source_seconds':source,'target_beat':beat})
        region = client.state()['tracks'][0]['regions'][0]
        end = region['takes'][0]['timing_map']['anchors'][-1]['id']
        client.command('move_timing_anchor', {'region_id':'phrase','anchor_id':end,'target_beat':10})
        reports = []
        for short in (False,True):
            client.command('set_timing_window', {'region_id':'phrase','short_window':short})
            out = root / ('short.wav' if short else 'standard.wav')
            job = client.command('render_to_file', {'file_path':str(out),'start_beat':6,'end_beat':10,
                'sample_rate':48000,'bit_depth':16})
            client.job(job['created_id'])
            with wave.open(str(out),'rb') as audio:
                assert audio.getnframes() == 144000, audio.getnframes()
                raw = audio.readframes(144000)
            left = struct.unpack('<'+'h'*(len(raw)//2),raw)[::2]
            found = []; quiet = 4800
            for i,value in enumerate(left):
                if abs(value) > 3000:
                    if quiet >= 4800: found.append(i)
                    quiet = 0
                else: quiet += 1
            assert len(found) == 3, found
            assert all(abs(a-b) <= 240 for a,b in zip(found,(14400,33600,100800))), found
            # Apply the same declared peak/continuity limits as the quality
            # matrix to this nonuniform edit, which exercises quiet-attack repair.
            source_step = max(abs(b-a) for a,b in zip([0]+samples,samples+[0]))
            output_step = max(abs(b-a) for a,b in zip([0]+list(left),list(left)+[0]))
            assert max(abs(v) for v in left) < .95*32768
            assert output_step <= max(.02*32768,4*source_step), (output_step,source_step)
            reports.append({'short_window':short,'onsets':found,'expected':[14400,33600,100800],
                'tolerance_frames':240,'largest_step_pcm':output_step,'source_largest_step_pcm':source_step})
        (root/'report.json').write_text(json.dumps(reports,indent=2),encoding='utf-8')
        print(json.dumps({'root':str(root),'results':reports}))
    finally:
        client.close()


if __name__ == '__main__':
    run()
