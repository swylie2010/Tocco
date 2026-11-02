#!/usr/bin/env python3
"""
F64 -- convert the shipped channel strips' dead effect settings into ones the audio
engine actually reads. Sowily, 2026-10-12: "I guess we should fix them rather than put
it off. we might forget later."

Why: AudioEngine reads an effect's settings only from its "parameters", under the
names in src/state/EffectMetadata.h. Five shipped channel strips described their EQ
as eqLowGain/eqHighGain and their reverb amount as reverbMix. The file reader accepted
those, and the engine ignored them: the EQs never changed the sound, and every reverb
played the engine's default amount. (Compressor, Chorus, Delay and Limiter fields do
reach the engine, so they are left exactly as they are.)

The conversion is the one the F64 shelf uses (build_shelf_catalogue.py), so a "bright"
strip and a "bright" patch mean the same thing:
  * EQ low/high gain -> up to two EQ inserts, each a wide peak band: 150 Hz (Q 0.7) for
    the low change, 4.5 kHz (Q 0.5) for the high change. Tocco's EQ has ONE peak band,
    so two changes need two EQ inserts. A zero change adds no band.
  * reverbMix m -> wet_level m, dry_level 1 - m (the share of the sound that is reverb).

Usage: python tools/f64_content/fix_channel_strip_dead_fields.py
Side effects: rewrites only strips that contain a dead field; prints one line each.
Running it again finds nothing left to convert and changes nothing.
"""
import glob
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
STRIPS = os.path.join(HERE, "..", "..", "assets", "channel_strips")


def eq_bands(fx):
    """One old EQ insert -> the engine-readable EQ inserts that mean the same."""
    bands = [(150.0, 0.7, fx.get("eqLowGain", 0.0)), (4500.0, 0.5, fx.get("eqHighGain", 0.0))]
    return [{"type": "EQ", "isBypassed": fx.get("isBypassed", False),
             "parameters": {"peak_freq": f, "peak_q": q, "peak_gain": g}}
            for f, q, g in bands if g != 0]


def reverb(fx):
    """reverbMix -> wet/dry; the room size and damping fields already reach the engine."""
    out = {k: v for k, v in fx.items() if k != "reverbMix"}
    mix = fx["reverbMix"]
    out["parameters"] = dict(fx.get("parameters", {}), wet_level=mix, dry_level=round(1.0 - mix, 3))
    return out


def convert(inserts):
    """Return (new inserts, how many inserts changed)."""
    out, changed = [], 0
    for fx in inserts:
        if fx.get("type") == "EQ" and ("eqLowGain" in fx or "eqHighGain" in fx):
            out.extend(eq_bands(fx)); changed += 1
        elif fx.get("type") == "Reverb" and "reverbMix" in fx:
            out.append(reverb(fx)); changed += 1
        else:
            out.append(fx)
    return out, changed


def main():
    """Convert every strip that needs it; write beside, then swap in."""
    for path in sorted(glob.glob(os.path.join(STRIPS, "*.json"))):
        with open(path, encoding="utf-8") as fh:
            doc = json.load(fh)
        inserts, changed = convert(doc.get("inserts", []))
        if not changed:
            continue
        doc["inserts"] = inserts
        with open(path + ".tmp", "w", encoding="utf-8", newline="\n") as fh:
            json.dump(doc, fh, indent=2, ensure_ascii=False)
            fh.write("\n")
        os.replace(path + ".tmp", path)
        print(f"{os.path.basename(path):24} {changed} effect(s) converted -> {len(inserts)} inserts")
    return 0


if __name__ == "__main__":
    sys.exit(main())
