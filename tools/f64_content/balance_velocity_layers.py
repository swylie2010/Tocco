#!/usr/bin/env python3
"""
F64 corpus check (plan item 3) -- make the orchestra's velocity layers hand over
smoothly in Tocco's player.

WHAT WAS WRONG (diagnosed 2026-10-13, notes section 9)
------------------------------------------------------
The VSCO 2 orchestra records each note two to four times, soft to loud, and its
.sfz files set a `volume=` per recording. Those volumes were written for the SFZ
standard's velocity curve, where a soft key press is ~20 dB quieter than a hard
one, so the SOFT recordings were turned UP by as much as +28 dB to meet it.
Tocco's player has its own gentler curve (level x (0.4 + 0.6 x velocity), about
8 dB from softest to loudest) -- the curve every sound Sowily has accepted was
heard with, so it is not changed. Under it the boosted soft recordings came out
LOUDER than the medium ones (Clarinet, Trombone Staccato, Flute...), or 12+ dB
apart (the bowed strings). Seven presets broke F52's velocity rule because of it.

WHAT THIS DOES
--------------
For every key range of every orchestral .sfz, it measures each recording
(its opening 0.6 s, both sides) and adds its volume=, giving the level a listener
gets at the moment one recording hands over to the next. A hand-over must step
UP by 0 to 6 dB (never down; Tocco's own curve adds 2-4 dB more between the
velocities F52 plays, and F52 allows under 12). Where it does not, the softer recording's volume= is reset so
it sits 4 dB under the louder one, working down from the loudest -- which is
never touched, so what Sowily heard at full velocity on 2026-10-11 is unchanged.
Round-robin takes of one layer move together (their own differences are kept).
Hand-overs already within 0..6 dB are left exactly as the file authors wrote them.

It also fills ROUND-ROBIN HOLES: a key that one group of alternating takes
answers and another does not. The player picks a group at random for each note,
so such a key was silent at random; the missing group gets a copy of the other
group's recording for exactly those keys.

Side effects: rewrites only `volume=` lines inside <region> blocks of the files it
changes, adds one "Changes:" line to their header, and inserts the hole-fill
regions -- nothing else; run tools/f64_content/velocity_layers_record.py afterwards for the record
of every change since import (velocity_layers_report.json). Writes beside and swaps in, so an error
never leaves half a file. Running it again finds nothing to change.

Usage:  python tools/f64_content/balance_velocity_layers.py [--dry-run]
"""
import json
import os
import re
import sys

import numpy as np
import soundfile as sf

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
SOUNDS = os.path.join(REPO, "assets", "sounds")
STEP_MIN, STEP_MAX, STEP_SET = 0.0, 6.0, 4.0     # dB at a hand-over
CHANGE_NOTE = "// Changes (F64 corpus check): soft layers' volume= rebalanced for Tocco's velocity curve by tools/f64_content/balance_velocity_layers.py"


def orchestra_files():
    """Every .sfz the VSCO importer put on the shelf (its header names the importer)."""
    out = []
    for root, _, files in os.walk(SOUNDS):
        for f in sorted(files):
            if f.endswith(".sfz"):
                path = os.path.join(root, f)
                with open(path, encoding="utf-8") as fh:
                    if "imported by tools/f64_content/import_vsco.py" in fh.read(2000):
                        out.append(path)
    return sorted(out)


def region_blocks(lines):
    """[(first line, last line, {opcode: (value, line index)})] for each <region>,
    with <group>/<global> values merged underneath (a region's own value wins)."""
    blocks, inherited, header, current = [], {}, None, None
    for i, raw in enumerate(lines):
        line = raw.split("//")[0].strip()
        tag = re.match(r"<(\w+)>", line)
        if tag:
            header = tag.group(1)
            if header in ("group", "master"):
                inherited = {k: v for k, v in inherited.items() if v[2] == "global"}
            if header == "region":
                current = {"first": i, "ops": dict(inherited)}
                blocks.append(current)
            line = line[tag.end():].strip()
        # A value runs to the next "name=" (sample names may hold spaces).
        for key, value in re.findall(r"(\w+)=(.+?)(?=\s+\w+=|$)", line):
            if header == "region" and current is not None:
                current["ops"][key] = (value, i, "region")
            elif header in ("global", "group", "master"):
                inherited[key] = (value, i, header)
    return blocks


NOTE = {"c": 0, "d": 2, "e": 4, "f": 5, "g": 7, "a": 9, "b": 11}


def key_of(text):
    if re.fullmatch(r"-?\d+", text):
        return int(text)
    m = re.fullmatch(r"([a-gA-G])([#b]?)(-?\d+)", text)
    return NOTE[m.group(1).lower()] + {"#": 1, "b": -1, "": 0}[m.group(2)] + (int(m.group(3)) + 1) * 12


def level_db(path, offset, cache):
    """The opening 0.375 s of a recording, both sides, in dB: what a short played note IS.
    History (2026-10-13): the loudest 300 ms anywhere said little about a bowed note that
    swells for seconds; 0.6 s still let a slow soft viola swell sit 12 dB under its medium
    layer at the 0.375 s the shelf's own reference notes last (the F52 shelf E2E). So the
    window is the shortest note the shelf's gates play."""
    if path not in cache:
        data, rate = sf.read(path, always_2d=True, dtype="float32")
        body = data[offset:offset + int(0.375 * rate)]
        cache[path] = 10 * np.log10(max(float(np.mean(body ** 2)) if len(body) else 0.0, 1e-18))
    return cache[path]


def layers_by_key_range(sfz, blocks, cache):
    """{(lokey, hikey, rand group): [layer, ...]} sorted soft->loud; a layer = its regions.
    The random take group (lorand/hirand) is part of the key: groups may split velocity
    differently, and mixing them made a whole-range take look like a MIDDLE layer and
    moved three loudest layers (found by the independent review, 2026-10-13)."""
    groups = {}
    for b in blocks:
        ops = {k: v[0] for k, v in b["ops"].items()}
        if ops.get("trigger") == "release" or "sample" not in ops:
            continue
        lo = key_of(ops.get("lokey", ops.get("key", "0"))); hi = key_of(ops.get("hikey", ops.get("key", "127")))
        vel = (int(ops.get("lovel", 0)), int(ops.get("hivel", 127)))
        sample = os.path.join(os.path.dirname(sfz), ops["sample"].replace("\\", "/"))
        level = level_db(sample, int(ops.get("offset", 0)), cache) + float(ops.get("volume", 0))
        rand = (float(ops.get("lorand", 0)), float(ops.get("hirand", 1)))
        groups.setdefault((lo, hi, rand), {}).setdefault(vel, []).append((b, level))
    return {k: [v[vel] for vel in sorted(v)] for k, v in groups.items()}


def plan_changes(layers):
    """Volume changes (dB) per region block so each hand-over steps up STEP_MIN..STEP_MAX."""
    changes = []
    for i in range(len(layers) - 2, -1, -1):          # from the loudest down
        louder = np.mean([lvl for _, lvl in layers[i + 1]])
        softer = np.mean([lvl for _, lvl in layers[i]])
        step = louder - softer
        if STEP_MIN <= step <= STEP_MAX:
            continue
        delta = (louder - STEP_SET) - softer
        layers[i] = [(b, lvl + delta) for b, lvl in layers[i]]
        changes += [(b, delta, step) for b, _ in layers[i]]
    return changes


def sounding(blocks):
    """(block, lokey, hikey, lovel, hivel, rand group) for every playable region."""
    out = []
    for b in blocks:
        o = {k: v[0] for k, v in b["ops"].items()}
        if o.get("trigger") == "release" or "sample" not in o:
            continue
        out.append((b, key_of(o.get("lokey", o.get("key", "0"))), key_of(o.get("hikey", o.get("key", "127"))),
                    int(o.get("lovel", 0)), int(o.get("hivel", 127)),
                    (float(o.get("lorand", 0)), float(o.get("hirand", 1)))))
    return out


def round_robin_holes(blocks):
    """Keys where one round-robin take group has NO recording although another does.
    The player picks a group at random per note, so such a key is silent at random
    (found 2026-10-13: solo violin pizzicato, keys 95-96, half the time).
    Returns [(key, missing group, the other group's region block)]."""
    regs = sounding(blocks)
    groups = sorted({r[5] for r in regs})
    found = []
    for k in range(max(21, min(r[1] for r in regs)), min(108, max(r[2] for r in regs)) + 1):
        here = [r for r in regs if r[1] <= k <= r[2]]
        for g in groups:
            if here and not any(r[5] == g for r in here):
                donor = next(r for r in here if r[5] != g)
                found.append((k, g, donor[0]))
    return found


def fill_text(lines, donor, keys):
    """A copy of the donor region limited to `keys` (contiguous), for the group that lacks them."""
    text = []
    for i in range(donor["first"], len(lines)):
        line = lines[i]
        if i > donor["first"] and re.match(r"\s*<\w+>", line):
            break
        line = re.sub(r"lokey=\S+", f"lokey={keys[0]}", line)
        text.append(re.sub(r"hikey=\S+", f"hikey={keys[-1]}", line))
    return text


def plan_fills(lines, blocks):
    """{line to insert before: text}: each hole filled inside the group that lacks it,
    just before that group's first region, so the copy inherits the group's settings."""
    fills = {}
    holes = round_robin_holes(blocks)
    for (g, donor) in {(g, id(d)): (g, d) for _, g, d in holes}.values():
        keys = sorted(k for k, hg, d in holes if hg == g and d is donor)
        first = next(r[0]["first"] for r in sounding(blocks) if r[5] == g)
        fills[first] = fills.get(first, []) + fill_text(lines, donor, keys)
    return fills, holes


def rewrite(path, lines, changes, fills):
    """Set each changed region's own volume= (adding one if it inherited it), and
    insert the round-robin fills."""
    edits = {}
    for block, delta, _ in changes:
        value, line, scope = block["ops"].get("volume", ("0", None, "none"))
        new = round(float(value) + delta, 1)
        if scope == "region":
            edits[line] = re.sub(r"volume=\S+", f"volume={new:g}", lines[line])
        else:
            edits.setdefault(block["first"], lines[block["first"]].rstrip("\n") + f"\nvolume={new:g}\n")
    out = []
    for i, l in enumerate(lines):
        out += fills.get(i, [])
        out.append(edits.get(i, l))
    if CHANGE_NOTE + "\n" not in out:
        last_header = max(i for i, l in enumerate(out[:12]) if l.startswith("//"))
        out.insert(last_header + 1, CHANGE_NOTE + "\n")
    with open(path + ".tmp", "w", encoding="utf-8", newline="") as fh:
        fh.writelines(out)
    os.replace(path + ".tmp", path)


TAKE_SPREAD_DB = 3.0   # alternating takes of one note may differ this much (natural playing)


def heard_db(sfz, block, cache):
    """A region's level as heard: its recording's opening plus its volume=."""
    ops = {k: v[0] for k, v in block["ops"].items()}
    path = os.path.join(os.path.dirname(sfz), ops["sample"].replace("\\", "/"))
    return level_db(path, int(ops.get("offset", 0)), cache) + float(ops.get("volume", 0))


def plan_take_matching(sfz, blocks, cache):
    """RULE A (2026-10-13, found by the F52 shelf E2E): alternating takes of the SAME
    note at the SAME velocity, from different random take groups, may not differ by
    more than TAKE_SPREAD_DB -- in several staccato/pizzicato files they did by up to
    12 dB, so a repeated note went loud-quiet-loud. Each such take moves to the takes'
    AVERAGE, so the level of the note as a whole (and of the loudest layer) is kept.
    A region is compared at its own recorded pitch with takes ending at its top velocity."""
    regs = sounding(blocks)
    changes = []
    for block, lo, hi, lovel, hivel, rand in regs:
        ops = {k: v[0] for k, v in block["ops"].items()}
        key = key_of(ops.get("pitch_keycenter", str(lo)))
        # Twins only: takes that top out at the SAME velocity. Where groups split velocity
        # differently (FHornStac soft layers end at 41 in one group, 62 in the other) the
        # takes are different layers, and comparing them fought rule B forever.
        peers = [r for r in regs if r[1] <= key <= r[2] and r[4] == hivel]
        if len({r[5] for r in peers}) < 2:
            continue
        levels = [heard_db(sfz, r[0], cache) for r in peers]
        if max(levels) - min(levels) <= TAKE_SPREAD_DB:
            continue
        mean = sum(levels) / len(levels)
        changes.append((block, mean - heard_db(sfz, block, cache), max(levels) - min(levels)))
    return changes


def main():
    """Plan every file's changes, print them, and write them unless --dry-run. Rule B
    (layers) is applied and written first, then the file is read again for rule A
    (takes). The cumulative record
    (imported -> now) is velocity_layers_record.py's job, run after."""
    dry = "--dry-run" in sys.argv
    cache = {}
    for sfz in orchestra_files():
        with open(sfz, encoding="utf-8", newline="") as fh:
            lines = fh.readlines()
        blocks = region_blocks(lines)
        layers = layers_by_key_range(sfz, blocks, cache)
        changes = [c for key in sorted(layers) for c in plan_changes(layers[key])]
        fills, gaps = plan_fills(lines, blocks)
        rel = os.path.relpath(sfz, REPO).replace("\\", "/")
        print(f"{rel}: {len(changes)} region(s) rebalanced, {len(gaps)} round-robin hole(s) filled")
        if dry:
            continue
        if changes or fills:
            rewrite(sfz, lines, changes, fills)
            with open(sfz, encoding="utf-8", newline="") as fh:
                lines = fh.readlines()
        # Rule A LAST: where two take groups split velocity differently (FHornStac: 3
        # layers vs 2) the rules disagree by a fraction of a dB; ending on A keeps
        # repeated notes even, and A's half-spread nudge leaves B's 0..6 dB hand-overs
        # inside their range (checked: a second run changes nothing).
        takes = plan_take_matching(sfz, region_blocks(lines), cache)
        if takes:
            print(f"{rel}: {len(takes)} alternating take(s) brought to their average")
            rewrite(sfz, lines, takes, {})

if __name__ == "__main__":
    main()
