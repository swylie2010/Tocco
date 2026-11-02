"""Independent CMND periodicity measurement of production-generated voice WAVs."""
import hashlib, json, sys, wave
from pathlib import Path
import numpy as np

def read(path):
    with wave.open(str(path),'rb') as f:
        rate,channels,width,count=f.getframerate(),f.getnchannels(),f.getsampwidth(),f.getnframes()
        raw=f.readframes(count)
    if width==2:
        values=np.frombuffer(raw,dtype='<i2').astype(float)/32768
    elif width==3:
        b=np.frombuffer(raw,dtype=np.uint8).reshape(-1,3).astype(np.int32)
        values=b[:,0]+256*b[:,1]+65536*b[:,2]
        values=np.where(values>=8388608,values-16777216,values)/8388608
    else:
        raise AssertionError(('Unexpected PCM width',width))
    return rate,values.reshape(-1,channels).mean(axis=1)

def pitch(frame,rate):
    frame=frame-frame.mean()
    if np.sqrt(np.mean(frame**2))<.01: return None
    upper=int(rate/60); lower=int(rate/450)
    differences=np.zeros(upper+1)
    for lag in range(1,upper+1):
        delta=frame[:len(frame)-upper]-frame[lag:len(frame)-upper+lag]
        differences[lag]=np.dot(delta,delta)
    cmnd=np.ones(upper+1)
    cmnd[1:]=differences[1:]*np.arange(1,upper+1)/np.maximum(np.cumsum(differences[1:]),1e-20)
    candidates=[lag for lag in range(lower+1,upper-1)
                if cmnd[lag]<.15 and cmnd[lag]<=cmnd[lag-1] and cmnd[lag]<cmnd[lag+1]]
    if not candidates: return None
    lag=candidates[0]
    a,b,c=cmnd[lag-1:lag+2]
    offset=(a-c)/(2*(a-2*b+c))
    return rate/(lag+offset)

root=Path(sys.argv[1]).resolve()
rate,original=read(root/'original.wav')
window=int(.06*rate); hop=int(.01*rate)
centres=range(int(.08*rate),len(original)-window-int(.04*rate),hop)
reference={n:pitch(original[n:n+window],rate) for n in centres}
report={'source_sha256':hashlib.sha256((root/'original.wav').read_bytes()).hexdigest(),
        'oracle':'independent CMND, 60 ms windows/10 ms hop; periodicity <0.15; 60–450 Hz; RMS >=0.01',
        'onset_exclusion_seconds':.08,'offset_exclusion_seconds':.04,'duration_samples':len(original),
        'human_artifact_verdict':'pending','formant_preservation':'unsupported'}
for name,semitones in [('down-two',-2),('up-two',2)]:
    out_rate,output=read(root/(name+'.wav'))
    assert out_rate==rate and len(output)==len(original), 'Transposition changed duration'
    shifts=[]
    for n,before in reference.items():
        after=pitch(output[n:n+window],rate)
        if before is not None and after is not None:
            shifts.append(1200*np.log2(after/before))
    assert len(shifts)>=5, ('Insufficient independently measurable voiced windows',name,len(shifts))
    median=float(np.median(shifts)); error=median-semitones*100
    report[name]={'measured_windows':len(shifts),'median_shift_cents':median,'median_error_cents':error,
                  'max_absolute_error_cents':float(np.max(np.abs(np.array(shifts)-semitones*100)))}
    assert abs(error)<=25, ('Vocal median transposition error exceeds 25 cents',name,report[name])
print('F62_VOICE_MEASUREMENTS',json.dumps(report))
(root/'measurements.json').write_text(json.dumps(report,indent=2))
