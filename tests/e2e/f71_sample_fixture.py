"""Generated sample plus sfizz 1.2.3's documented version-0 component state.

Source: sfztools/sfizz-ui tag 1.2.3, plugins/vst/SfizzVstState.{cpp,h}.
The seed only selects a sample; subsequent persistence uses vendor-returned state.
JUCE's VST3 wrapper uses its MemoryBlock encoding inside binary XML.
No recordings or downloaded musical assets are used.
"""
import math
from pathlib import Path
import struct
import wave


def juce_base64(data):
    alphabet = '.ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+'
    bits = int.from_bytes(data, 'little')
    return str(len(data)) + '.' + ''.join(alphabet[(bits >> shift) & 63]
        for shift in range(0, len(data) * 8, 6))


def sample_fixture(root):
    root = Path(root).resolve()
    root.mkdir(parents=True, exist_ok=True)
    sample = root / 'generated-tone.wav'
    with wave.open(str(sample), 'wb') as output:
        output.setparams((1, 2, 48000, 0, 'NONE', 'not compressed'))
        output.writeframes(b''.join(struct.pack('<h', round(7000 * math.sin(2 * math.pi * 261.625565 * n / 48000)))
            for n in range(96000)))
    sfz = root / 'generated-instrument.sfz'
    sfz.write_text('<region> sample=generated-tone.wav pitch_keycenter=60 lokey=0 hikey=127 ampeg_release=0.05\n', encoding='utf-8')
    path = sfz.as_posix().encode('utf-8') + b'\0'
    # v0: uint64 version, length-prefixed UTF-8 path, volume dB, voices,
    # oversampling log2, preload frames; later fields use sfizz defaults.
    component = struct.pack('<QI', 0, len(path)) + path + struct.pack('<fiii', 0.0, 64, 0, 8192)
    xml = ('<VST3PluginState><IComponent>' + juce_base64(component)
           + '</IComponent></VST3PluginState>').encode('utf-8')
    state = struct.pack('<II', 0x21324356, len(xml)) + xml + b'\0'
    (root / 'seed-state.bin').write_bytes(state)
    return sfz, sample, state
