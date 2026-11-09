"""make_gapless_mp3_fixture.py -- writes tests/fixtures/r37/click-at-4800.mp3 with a real LAME encoder.

WHY (R37 N35): an mp3 starts with the encoder's lead-in (usually 1,105 samples), so a vocal imported
as mp3 sat 23 ms late against the same vocal as wav. LAME records the exact lead-in and tail in the
file's first frame; Tocco now reads it. The test needs a file a real encoder wrote, never bytes typed
by hand, so this script drives LAME itself (the copy Audacity installs) and keeps the recipe here.

The sound: one second of silence at 48 kHz mono with a single full-scale click at sample 4,800.
Usage: python -I tools/make_gapless_mp3_fixture.py [path to libmp3lame.dll]
Side effects: writes the fixture file. Needs Windows and a libmp3lame.dll.
"""
import ctypes
import os
import sys

RATE, LENGTH, CLICK = 48000, 48000, 4800
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tests", "fixtures", "r37", "click-at-4800.mp3")


def encode(lame_path):
    """Returns the finished mp3 bytes, with LAME's tag frame (lead-in and tail) written first."""
    lame = ctypes.CDLL(lame_path)
    lame.lame_init.restype = ctypes.c_void_p
    gf = ctypes.c_void_p(lame.lame_init())
    if not gf:
        raise RuntimeError("lame_init failed")
    for setter, value in (("lame_set_in_samplerate", RATE), ("lame_set_out_samplerate", RATE),
                          ("lame_set_num_channels", 1), ("lame_set_mode", 3), ("lame_set_brate", 128),
                          ("lame_set_bWriteVbrTag", 1)):
        getattr(lame, setter)(gf, value)
    if lame.lame_init_params(gf) < 0:
        raise RuntimeError("lame_init_params failed")
    pcm = (ctypes.c_short * LENGTH)()
    pcm[CLICK] = 32767
    out = ctypes.create_string_buffer(LENGTH * 2 + 16384)
    n = lame.lame_encode_buffer(gf, pcm, pcm, LENGTH, out, len(out))
    data = out.raw[:n]
    n = lame.lame_encode_flush(gf, out, len(out))
    data += out.raw[:n]
    tag = ctypes.create_string_buffer(8192)
    size = lame.lame_get_lametag_frame(gf, tag, len(tag))
    lame.lame_close(gf)
    if size <= 0:
        raise RuntimeError("LAME gave no tag frame")
    return tag.raw[:size] + data[size:]   # the first frame was reserved for the tag


def main():
    lame_path = sys.argv[1] if len(sys.argv) > 1 else r"C:\Program Files\Audacity\libmp3lame.dll"
    data = encode(lame_path)
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    temp = OUT + ".tmp"
    with open(temp, "wb") as f:
        f.write(data)
    os.replace(temp, OUT)
    print(f"wrote {os.path.normpath(OUT)}: {len(data)} bytes, LAME tag {'present' if b'LAME' in data[:1024] else 'MISSING'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
