#!/usr/bin/env python3
"""
F64 check: for every key of every orchestra file, the AVERAGE loudness of its loudest
takes (the regions that answer velocity 127) is what it was as imported (000f4ff),
within 1 dB. That is the promise balance_velocity_layers.py now keeps: rule B never
moves a loudest layer, and rule A only moves twin takes toward their shared average --
so full-velocity playing sounds as loud as what Sowily heard on 2026-10-11.

Exit 1 and list the keys when the promise is broken.
Usage:  python tools/f64_content/check_loudest_takes.py
"""
import importlib.util
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
spec = importlib.util.spec_from_file_location("balance", os.path.join(HERE, "balance_velocity_layers.py"))
balance = importlib.util.module_from_spec(spec)
spec.loader.exec_module(balance)


def loudest_by_key(sfz, lines, cache):
    """{key: average heard dB of the regions that answer velocity 127 there}."""
    out = {}
    for block, lo, hi, lovel, hivel, rand in balance.sounding(balance.region_blocks(lines)):
        if hivel == 127:
            level = balance.heard_db(sfz, block, cache)
            for k in range(max(21, lo), min(108, hi) + 1):
                out.setdefault(k, []).append(level)
    return {k: sum(v) / len(v) for k, v in out.items()}


def main():
    cache, worst, broken = {}, 0.0, []
    for sfz in balance.orchestra_files():
        rel = os.path.relpath(sfz, REPO).replace(os.sep, "/")
        old = subprocess.run(["git", "show", f"000f4ff:{rel}"], cwd=REPO, capture_output=True,
                             text=True, encoding="utf-8").stdout
        before = loudest_by_key(sfz, old.splitlines(True), cache)
        with open(sfz, encoding="utf-8") as fh:
            now = loudest_by_key(sfz, fh.readlines(), cache)
        for k in before.keys() & now.keys():
            d = now[k] - before[k]
            worst = max(worst, abs(d))
            if abs(d) > 1.0:
                broken.append(f"{rel} key {k}: {d:+.2f} dB")
    print("\n".join(broken))
    print(f"worst change of a key's loudest-take average: {worst:.2f} dB; {len(broken)} key(s) over 1 dB")
    return 1 if broken else 0


if __name__ == "__main__":
    sys.exit(main())
