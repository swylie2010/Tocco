#!/usr/bin/env python3
"""
check_bpm_arithmetic.py -- F32c sitting 1. One authority owns beats and seconds.

WHY THIS EXISTS
---------------
`60.0` next to a BPM is a conversion between musical time and clock time, and
under a tempo map that conversion has no answer that does not say WHERE on the
timeline it is being asked. `beats * 60 / bpm` is only right for a song with one
tempo. F32 built a real tempo map and then left fourteen of these scalars in
place, so the map was carried by the parts of the program that asked the map and
ignored by the parts that did their own arithmetic -- and the two disagreed about
where beat 8 was by two whole seconds.

F32 section 1.3 asked for this check and it was never written. This is it.

THE AUTHORITY
-------------
src/state/TempoMap.h, src/common/TempoTable.h and src/common/TimeConverter.h ARE
the conversion. They are where 60.0 belongs, and they are not scanned.
Everywhere else asks them:

    map.beatsToSecondsSpan(a, b, defaultBpm)   how long a stretch of beats lasts
    map.advanceSeconds(fromBeat, seconds)      where a position lands after a time
    map.beatsSpanForSeconds(fromBeat, secs)    how many beats a duration covers
    view.advanceBeats(fromBeat, samples)       the same, on the audio thread

WHAT IT REFUSES
---------------
Any statement outside the authority that multiplies or divides by 60.0 (or
60000000.0, the MIDI tempo meta value) while naming a BPM or a tempo -- unless
that exact expression is in tools/bpm_arithmetic_allowlist.txt with a reason.

An allowlist entry is one of two things and says which:

    SCALAR-IS-CORRECT   this value really is one fixed tempo -- a loop file's own
                        BPM, a detector's answer about a foreign recording, a
                        MIDI file's tempo meta event. A file has one tempo; the
                        map only decides which one it is.
    OWED:<owner>        this site is wrong today and a named sitting owns it.
                        Printed, with its owner, on every run. It is a debt on
                        the record, not an approval.

An entry that matches nothing is refused too: a name on a list is not an
exemption, and a site that moved must be looked at again rather than carried
forward.

WHAT IT CANNOT SEE, said out loud (Rule 24)
-------------------------------------------
It reads statements, not types. A conversion that never writes 60 -- one that
hides the number in a constant, or divides by a `secondsPerBeat` computed three
functions away -- passes this check. It is a tripwire on the shape the project
actually keeps writing, not a proof that every conversion asks the map.

USAGE
-----
    python tools/check_bpm_arithmetic.py
    python tools/check_bpm_arithmetic.py --src tests/fixtures/bpm_arithmetic/forge.cpp
    python tools/check_bpm_arithmetic.py --allowlist <file>
"""

import argparse
import glob
import os
import re
import sys

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_SRC = "src"
DEFAULT_ALLOWLIST = "tools/bpm_arithmetic_allowlist.txt"

# The conversion itself. These files are the answer, so they hold the arithmetic.
AUTHORITY = {
    "src/state/TempoMap.h",
    "src/common/TempoTable.h",
    "src/common/TimeConverter.h",
}

LITERAL_RE = re.compile(r"(?<![\w.])(60\.0f?|60000000\.0f?)(?![\w.])")
SUBJECT_RE = re.compile(r"\b\w*(?:bpm|tempo)\w*\b", re.IGNORECASE)
VERDICTS = ("SCALAR-IS-CORRECT", "OWED:")


def blank(text: str) -> str:
    """Comments and string contents to spaces, same length, newlines kept.

    Shared shape with tools/check_stack_objects.py: a checker that reads a
    comment as code refuses documentation, and one that reads a string as code
    refuses its own error messages."""
    out, i, n = [], 0, len(text)
    while i < n:
        if text.startswith("//", i):
            j = text.find("\n", i)
            j = n if j < 0 else j
            out.append(" " * (j - i))
            i = j
        elif text.startswith("/*", i):
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append(re.sub(r"[^\n]", " ", text[i:j]))
            i = j
        elif text[i] in "\"'":
            j = i + 1
            while j < n and text[j] != text[i]:
                j += 2 if text[j] == "\\" else 1
            j = min(j + 1, n)
            out.append(text[i] + re.sub(r"[^\n]", " ", text[i + 1:j - 1]) + text[j - 1:j])
            i = j
        else:
            out.append(text[i])
            i += 1
    return "".join(out)


def statement_bounds(code: str, offset: int) -> tuple[int, int]:
    """The statement around `offset`: back to the last ; or } and on to the next.

    Statements, not lines. The expression this refuses is easy to spread over
    three lines, and a line-by-line check would then see none of it.

    An opening brace is NOT a boundary, and that is deliberate: the first version
    treated it as one, so `tempos.push_back({ stamp, 60.0 / secondsPerQuarter })`
    had its subject -- the word `tempos` -- cut off by the brace of its own
    initialiser list, and the one MIDI-import conversion in the tree was the one
    site the check could not see. Widening a window can only find more sites, and
    a site found in error costs a line on the allowlist; a site missed costs a
    tempo map that half the program ignores."""
    start = max(code.rfind(ch, 0, offset) for ch in ";}")
    ends = [pos for pos in (code.find(ch, offset) for ch in ";}") if pos >= 0]
    return start + 1, (min(ends) if ends else len(code))


def is_connected(code: str, start: int, end: int) -> bool:
    """True when the literal is multiplied or divided by something.

    `std::clamp(baseBpm * 1.05, 60.0, 180.0)` is a floor of sixty beats a minute
    and not a conversion; `if (bpm < 60.0)` is a comparison. Both name a BPM
    beside a 60 and neither converts anything, so the operator is what decides."""
    i = start - 1
    while i >= 0 and code[i] in " \t\n(":
        i -= 1
    if i >= 0 and code[i] in "*/":
        return True
    j = end
    while j < len(code) and code[j] in " \t\n)":
        j += 1
    return j < len(code) and code[j] in "*/"


def line_of(text: str, offset: int) -> int:
    return text.count("\n", 0, offset) + 1


def read(path: str) -> str:
    try:
        with open(path, encoding="utf-8", errors="replace") as handle:
            return handle.read()
    except OSError as error:
        print(f"check_bpm_arithmetic: cannot read {path}: {error}")
        sys.exit(2)


def load_allowlist(path: str, shown: str) -> tuple[list, list]:
    """(entries, complaints). Format, one per line:

        <path> | <expression as written> | <SCALAR-IS-CORRECT|OWED:owner> | <why>
    """
    entries, complaints = [], []
    if not os.path.isfile(path):
        return entries, [f"the allowlist {shown} does not exist; a check whose "
                         f"exemptions cannot be read is not a check"]
    for number, raw in enumerate(read(path).splitlines(), start=1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        parts = [part.strip() for part in line.split("|")]
        if len(parts) != 4:
            complaints.append(f"{shown}:{number}: needs four fields "
                              f"(path | expression | verdict | reason), found {len(parts)}")
            continue
        where, expression, verdict, reason = parts
        if not verdict.startswith(VERDICTS):
            complaints.append(f"{shown}:{number}: verdict must be SCALAR-IS-CORRECT "
                              f"or OWED:<owner>, found '{verdict}'")
            continue
        if verdict.startswith("OWED:") and len(verdict) <= len("OWED:"):
            complaints.append(f"{shown}:{number}: OWED: must name who owns the fix")
            continue
        if len(reason) < 20:
            complaints.append(f"{shown}:{number}: the reason is {len(reason)} characters; "
                              f"an exemption with no argument behind it is a name on a list")
            continue
        entries.append({"path": where.replace("\\", "/"), "expression": expression,
                        "verdict": verdict, "reason": reason, "line": number, "used": 0})
    return entries, complaints


def sites(path: str, root: str) -> list:
    """Every conversion-shaped statement in one file."""
    rel = os.path.relpath(path, root).replace("\\", "/")
    code = blank(read(path))
    found = []
    for match in LITERAL_RE.finditer(code):
        start, end = statement_bounds(code, match.start())
        statement = " ".join(code[start:end].split())
        if not SUBJECT_RE.search(statement):
            continue
        if not is_connected(code, match.start(), match.end()):
            continue
        found.append({"path": rel, "line": line_of(code, match.start()),
                      "statement": statement, "literal": match.group(1)})
    return found


def gather(src: str) -> list:
    if os.path.isfile(src):
        return [src]
    return [p for p in sorted(glob.glob(os.path.join(src, "**", "*.*"), recursive=True))
            if p.endswith((".cpp", ".h", ".hpp", ".cc"))]


def match_entry(site: dict, entries: list):
    for entry in entries:
        if entry["path"] != site["path"]:
            continue
        if " ".join(entry["expression"].split()) in site["statement"]:
            entry["used"] += 1
            return entry
    return None


def parse_args(argv):
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--src", default=DEFAULT_SRC, help="a source tree, or one file")
    parser.add_argument("--allowlist", default=DEFAULT_ALLOWLIST)
    parser.add_argument("--root", default=REPO_ROOT)
    return parser.parse_args(argv)


def main(argv) -> int:
    args = parse_args(argv)
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    entries, complaints = load_allowlist(os.path.join(args.root, args.allowlist),
                                         args.allowlist)
    paths = [p for p in gather(os.path.join(args.root, args.src))
             if os.path.relpath(p, args.root).replace("\\", "/") not in AUTHORITY]
    if not paths:
        print(f"check_bpm_arithmetic: no sources under {args.src}; "
              f"a check of nothing is not a check")
        return 2

    refusals, owed, correct = [], [], []
    for path in paths:
        for site in sites(path, args.root):
            entry = match_entry(site, entries)
            if entry is None:
                refusals.append(f"{site['path']}:{site['line']}: {site['statement']} -- "
                                f"a {site['literal']} conversion outside "
                                f"{', '.join(sorted(AUTHORITY))}. Ask the map "
                                f"(beatsToSecondsSpan / advanceSeconds / beatsSpanForSeconds), "
                                f"or put the expression in {args.allowlist} with a reason")
            elif entry["verdict"].startswith("OWED:"):
                owed.append(f"{site['path']}:{site['line']}: {entry['verdict']} -- {entry['reason']}")
            else:
                correct.append(f"{site['path']}:{site['line']}")
    # Only a run that actually read the file can call its exemption stale. A
    # fixture run pointed at one file has not looked at the others, and a check
    # that reported them missing would be reporting on what it did not measure.
    scanned = {os.path.relpath(p, args.root).replace("\\", "/") for p in paths}
    for entry in entries:
        if entry["used"] == 0 and entry["path"] in scanned:
            complaints.append(f"{args.allowlist}:{entry['line']}: nothing matches "
                              f"'{entry['expression']}' in {entry['path']} any more. The site "
                              f"moved or changed; look at it again rather than carrying the "
                              f"exemption forward")

    for line in complaints:
        print(f"  ! {line}")
    for line in refusals:
        print(f"  - {line}")
    if refusals or complaints:
        print(f"check_bpm_arithmetic: REFUSED -- {len(refusals)} unlisted conversion(s) and "
              f"{len(complaints)} allowlist fault(s) across {len(paths)} file(s). A scalar "
              f"BPM answers 'how long is beat 8' with the tempo of bar 1, and a song that "
              f"changes tempo is then wrong by however much it changed.")
        return 1

    for line in owed:
        print(f"  owed: {line}")
    print(f"check_bpm_arithmetic: ACCEPTED {len(paths)} file(s): "
          f"{len(correct)} conversion(s) where a scalar is the right answer, "
          f"{len(owed)} owed by a named sitting, 0 unlisted. The authority is "
          f"{', '.join(sorted(AUTHORITY))}.")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
