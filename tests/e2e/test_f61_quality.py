"""Bounded F61 sound fixtures through shipping timing commands/export.
Three seconds each, 48 kHz stereo, no device/provider/user media. Synthetic
percussion, a harmonic/formant vowel (not a recorded singer), and a sustained
major triad. Both existing windows at .75/1/1.25 duration. Files are retained for
human listening; numeric acceptance never supplies an audible-quality verdict.
"""
import hashlib
import json
import uuid
import wave
from pathlib import Path
import numpy as np
from test_f56_continuity import Client

RATE = 48000
HITS = (.25,.75,1.4,2,2.6)


def write(path, left):
    audio = np.stack((left, left*.5), axis=1)
    with wave.open(str(path), 'wb') as out:
        out.setparams((2,2,RATE,len(left),'NONE','not compressed'))
        out.writeframes(np.round(audio*32767).astype('<i2').tobytes())


def read(path):
    with wave.open(str(path), 'rb') as audio:
        assert audio.getframerate() == RATE and audio.getnchannels() == 2
        return np.frombuffer(audio.readframes(audio.getnframes()),dtype='<i2').reshape(-1,2)/32768


def peak_hz(signal, expected):
    """Interpolated FFT peak in a predeclared +/- 5% neighborhood."""
    central = signal[len(signal)//4:3*len(signal)//4]
    power = abs(np.fft.rfft(central*np.hanning(len(central))))
    bins = np.fft.rfftfreq(len(central),1/RATE)
    choices = np.flatnonzero((bins > expected*.95) & (bins < expected*1.05))
    at = choices[np.argmax(power[choices])]
    y = np.log(np.maximum(power[at-1:at+2],1e-15))
    offset = .5*(y[0]-y[2])/(y[0]-2*y[1]+y[2])
    return (at+offset)*RATE/len(central)


def hit_carriers(signal, ratio):
    """Median positive-crossing period within each known pitched hit.

    The 10--60 ms window excludes the attack and contains nine 180 Hz cycles.
    Each hit must independently supply at least five complete measured cycles.
    A sparse full-phrase FFT peak confounds carrier pitch with spacing/phase:
    independent exact-180 Hz control WAVs fail that old metric by 21 cents.
    """
    pitches=[]
    for onset in HITS:
        start=round((onset*ratio+.010)*RATE); end=round((onset*ratio+.060)*RATE)
        sample=signal[start:end]
        indices=np.flatnonzero((sample[:-1] <= 0) & (sample[1:] > 0))
        crossings=indices-sample[indices]/(sample[indices+1]-sample[indices])
        assert len(crossings) >= 6, f'Too few carrier cycles at onset {onset}, ratio {ratio}'
        pitches.append(float(RATE/np.median(np.diff(crossings))))
    return pitches


def pitch_controls(root):
    """On-disk independent positives and negatives through the actual pitch gate."""
    results=[]
    for ratio in (.75,1,1.25):
        for detune in (0,8,-12,12):
            carrier=180*2**(detune/1200)
            t=np.arange(round(3*RATE*ratio))/RATE; signal=np.zeros(len(t))
            for index,onset in enumerate(HITS):
                local=t-onset*ratio
                signal+=np.where(local >= 0,.35*np.exp(-np.maximum(local,0)*35/ratio)
                    *np.sin(2*np.pi*carrier*local+index*np.pi/2),0)
            path=root/f'carrier-control-{ratio}-{detune}.wav'; write(path,signal)
            cents=[float(1200*np.log2(hz/180)) for hz in hit_carriers(read(path)[:,0],ratio)]
            accepted=all(abs(value) <= 10 for value in cents)
            assert accepted == (abs(detune) <= 10), (ratio,detune,cents)
            results.append({'ratio':ratio,'declared_cents':detune,'measured_cents':cents,
                'accepted':accepted,'file':str(path),'sha256':hashlib.sha256(path.read_bytes()).hexdigest()})
    return results


def fixtures():
    t = np.arange(3*RATE)/RATE
    envelope = np.minimum(1,t/.025)*np.minimum(1,(3-t)/.025)
    poly = sum(.09*np.sin(2*np.pi*f*t) for f in (220,275,330))*envelope
    # A periodic glottal source filtered by fixed /a/-like formants. This is
    # controlled voiced synthesis; general singing/speech remains unqualified.
    voice = sum((np.exp(-((220*h-750)/160)**2)+.7*np.exp(-((220*h-1200)/220)**2)
                +.15)*np.sin(2*np.pi*220*h*t)/h for h in range(1,18))
    voice = voice/max(abs(voice))*.3*envelope
    drums = np.zeros(len(t))
    for at in HITS:
        local = t-at
        drums += np.where(local >= 0,.35*np.exp(-np.maximum(local,0)*35)
            *np.sin(2*np.pi*180*local),0)
    return [('percussion',drums,(180,)),('synthesized-vowel',voice,(220,)),
            ('sustained-polyphonic',poly,(220,275,330))]


def run():
    root = Path('tests/temp').resolve()/('f61-quality-'+uuid.uuid4().hex)
    root.mkdir(parents=True)
    controls=pitch_controls(root)
    client = Client(root); results = []; failures = []
    try:
        for name, source, pitches in fixtures():
            original = root/(name+'-source.wav'); write(original,source)
            source_step = float(np.max(abs(np.diff(source))))
            for shorter in (False,True):
                for ratio in (.75,1,1.25):
                    client.command('new_project')
                    client.command('add_track',{'id':'audio','type':'audio','name':name})
                    client.command('import_audio_file',{'track_id':'audio','region_id':'phrase',
                        'file_path':str(original),'start_beat':0,'loop_original_bpm':120,'loop_bpm_policy':'applied'})
                    client.command('add_timing_anchor',{'region_id':'phrase','source_seconds':1.5,'target_beat':3})
                    anchors = client.state()['tracks'][0]['regions'][0]['takes'][0]['timing_map']['anchors']
                    # Free-drag follows the final interior anchor with the end.
                    # Set the final edge last, after that intentional ripple.
                    for anchor in anchors[1:]:
                        client.command('move_timing_anchor',{'region_id':'phrase','anchor_id':anchor['id'],
                            'target_beat':anchor['target_offset_beats']*ratio})
                    actual = client.state()['tracks'][0]['regions'][0]['takes'][0]['timing_map']['anchors']
                    assert abs(actual[-1]['target_offset_beats']-6*ratio) < 1e-9
                    client.command('set_timing_window',{'region_id':'phrase','short_window':shorter})
                    output = root/f'{name}-{int(shorter)}-{ratio}.wav'
                    queued = client.command('render_to_file',{'file_path':str(output),'start_beat':0,
                        'end_beat':6*ratio,'sample_rate':RATE,'bit_depth':16})
                    client.job(queued['created_id']); audio = read(output)
                    balance = float(np.sqrt(np.mean(audio[:,1]**2)/np.mean(audio[:,0]**2)))
                    # A discontinuity exceeding 4x the source's worst sample step
                    # is an automatic click suspect, not a subjective sound score.
                    step = float(np.max(abs(np.diff(np.r_[0,audio[:,0],0]))))
                    spectral_cents = [float(1200*np.log2(peak_hz(audio[:,0],p)/p)) for p in pitches]
                    cents = ([float(1200*np.log2(hz/180)) for hz in hit_carriers(audio[:,0],ratio)]
                        if name == 'percussion' else spectral_cents)
                    checks = {'duration':len(audio) == round(len(source)*ratio),
                        'finite_peak':bool(np.isfinite(audio).all() and np.max(abs(audio)) < .95),
                        'channel_balance':abs(balance-.5) <= .01,
                        'continuity':step <= max(.02,4*source_step),
                        'pitch':all(abs(value) <= 10 for value in cents)}
                    failures.extend(f'{name}/{shorter}/{ratio}/{key}' for key,value in checks.items() if not value)
                    results.append({'source':name,'duration_ratio':ratio,'short_window':shorter,
                        'frames':len(audio),'channel_ratio':balance,'largest_step':step,
                        'source_largest_step':source_step,'pitch_error_cents':cents,
                        'spectral_peak_error_cents':spectral_cents,
                        'pitch_method':'per-hit carrier periods' if name == 'percussion' else 'stationary component FFT',
                        'checks':checks,'file':str(output),'sha256':hashlib.sha256(output.read_bytes()).hexdigest()})
        report = {'results':results,'failures':failures,'pitch_controls':controls,'human_listening':'pending',
            'voice_scope':'Controlled synthesized vowel; recorded singing and speech not qualified.'}
        (root/'report.json').write_text(json.dumps(report,indent=2),encoding='utf-8')
        print(json.dumps({'root':str(root),'renders':len(results),'failures':failures,'human_listening':'pending'}))
        assert not failures, failures
    finally:
        client.close()


if __name__ == '__main__':
    run()
