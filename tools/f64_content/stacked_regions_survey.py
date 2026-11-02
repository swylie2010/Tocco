"""For each shipped .sfz: keys where more than one ATTACK region would sound at once
(overlapping key + velocity + rand window + same seq position). Independent of the C++ parser.
F64 stage 1 evidence for kLayersPlayedPerPress = 1. Run from the repository root."""
import glob, os, re, sys

def parse(text):
    text = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
    text = re.sub(r'//[^\n]*', '', text)
    scopes = {'global': {}, 'master': {}, 'group': {}, 'region': None}
    cur = None; regions = []
    order = ['control', 'global', 'master', 'group', 'region']
    def finish():
        if scopes['region'] is not None:
            m = {}
            for k in ('global', 'master', 'group'): m.update(scopes[k])
            m.update(scopes['region']); regions.append(m)
            scopes['region'] = None
    tokens = re.findall(r'<\w+>|[A-Za-z0-9_]+=[^\s<]*(?:\s+(?![A-Za-z0-9_]+=|<)[^\s<]+)*', text)
    for t in tokens:
        if t.startswith('<'):
            finish(); cur = t[1:-1]
            if cur in order:
                for k in order[order.index(cur):]:
                    if k in ('global', 'master', 'group'): scopes[k] = {}
                if cur == 'region': scopes['region'] = {}
            continue
        k, v = t.split('=', 1)
        if cur == 'region': scopes['region'][k] = v
        elif cur in ('global', 'master', 'group'): scopes[cur][k] = v
    finish()
    return regions

def num(m, k, d):
    try: return float(m.get(k, d))
    except ValueError: return d

for f in sorted(glob.glob('assets/sounds/*/*.sfz')):
    regs = [r for r in parse(open(f, encoding='utf-8', errors='replace').read())
            if r.get('trigger', 'attack') == 'attack']
    stacked = set()
    for key in range(128):
        for vel in (20, 64, 100, 127):
            for draw in (0.1, 0.3, 0.6, 0.9):
                for press in range(4):
                    n = 0
                    for r in regs:
                        if 'key' in r: lo = hi = int(num(r, 'key', -1))
                        else: lo, hi = int(num(r, 'lokey', 0)), int(num(r, 'hikey', 127))
                        if not (lo <= key <= hi): continue
                        if not (num(r, 'lovel', 0) <= vel <= num(r, 'hivel', 127)): continue
                        lr, hr = num(r, 'lorand', 0), num(r, 'hirand', 1)
                        if draw < lr or (draw >= hr and hr < 1): continue
                        sl, sp = int(num(r, 'seq_length', 1)), int(num(r, 'seq_position', 1))
                        if press % sl + 1 != sp: continue
                        n += 1
                    if n > 1: stacked.add((key, n))
    keys = sorted({k for k, _ in stacked})
    print(f"{os.path.basename(os.path.dirname(f)):16} attack regions={len(regs):3}  keys with >1 recording at once: {len(keys)}"
          + (f"  e.g. {keys[:6]} max {max(n for _, n in stacked)}" if keys else ''))
