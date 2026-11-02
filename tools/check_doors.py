#!/usr/bin/env python3
"""
check_doors.py -- Rule 27-A. Remove the door and require the test to notice.

WHY THIS EXISTS
---------------
F30 was called "The Gate That Cannot Be Forged", and Rule 27-A was its headline
deliverable: comment out each production call site in a scratch tree, rebuild, and
require the named test to fail. `grep -rn "27-A|rebuild|scratch" tools/*.py`
returned nothing. Not a weak implementation -- an absent one.

Everything else this project checks about reachability is a text question: does
this string appear in that file, does this class have an executing caller. Those
catch a door that was never wired. They cannot catch the other case, which is the
one that keeps happening: a door that IS wired, and a test that passes whether or
not it is. An entry whose test still passes with its door removed is an entry
whose test does not test the door.

WHAT IT DOES
------------
Sweeps every `## Reachability` section under docs/superpowers/specs/ (specs and
notes alike, whatever the runway row's status says -- a struck milestone's dead
door is still a dead door), and sorts every entry into one of:

  NEVER INSTALLED  the file does not exist, or the symbol the entry names is not
                   in it. The door cannot be removed because it was never put in.
                   Costs nothing to detect and needs no build.

  REMOVED, TEST FAILED    the door was commented out, the target rebuilt, and the
                          named test went red. The entry is honest.

  REMOVED, TEST PASSED    the door was commented out and the test passed anyway.
                          The test does not test the door.

  INCONCLUSIVE            commenting the line out broke the build. Silently
                          counting a compile error as "the test failed" would make
                          this check unfalsifiable in the same way the gates it
                          replaces were.

The sample is deterministic, seeded by the commit hash, rotating so every entry is
covered within a stated number of runs, and it PRINTS the sample size and the
entries sampled. A sample nobody can audit is a sample nobody can trust.

USAGE
-----
    python tools/check_doors.py                 # the free sweep: never-installed only
    python tools/check_doors.py --sample 2      # plus 2 door-removal rebuilds
    python tools/check_doors.py --list          # every entry found, with its file
    python tools/check_doors.py --strict        # exit 1 on NEVER INSTALLED too

Exit 0 = nothing sampled failed its removal test.
Exit 1 = a sampled door was removed and its test did not notice (or --strict and a
         door was never installed).

WHY THE DEFAULT SAMPLE IS 0 -- THE MEASUREMENT
---------------------------------------------
Measured on this machine, 2026-09-01, `--sample 1 --target unit_tests --tag
[r24_gates]`, wall clock:

    green baseline (build + run, nothing removed)   40 s
    one removal cycle (comment, rebuild, run, restore)   51 s
    total for a sample of one                        91 s

Almost all of it is relinking musique_core and unit_tests; the sweep itself is
under a second. Preflight runs before every build and every test invocation, and
the rest of it completes in about five seconds. One rebuild is more than ten times
the whole of the rest of preflight, and 251 installed doors at 51 s each is three
and a half hours.

So preflight runs this check at --sample 0. That is not a hollowed-out version of
it: the never-installed sweep is the half that catches round 28's actual finding,
it reads every manifest in the project including the ones in notes files that no
gate had ever opened, and it costs nothing. The rebuild half is run deliberately --
before a tag, or when a milestone's reachability is in question -- and the numbers
above are why, rather than a guess about why.

A KNOWN LIMIT, WORTH READING BEFORE TRUSTING A VERDICT
-----------------------------------------------------
The removal half asks "did the test notice?", and it has to be TOLD which test. A
manifest entry names a surface, a file, a symbol and a command -- it does not name
the test that covers the door. So the operator passes --tag, and a verdict of
"REMOVED, TEST PASSED" means "the tests under that tag did not notice", which is
only a finding about the door if that tag is the door's own coverage.

Run with a tag that has nothing to do with the entry and every door looks untested.
The first live run of this check did exactly that. The fix that would remove the
ambiguity is a manifest that names its test, which is F44's territory (a catalogue
generated from the reachability manifests, where an entry with no harness case is a
build failure). Until then: choose the tag deliberately, and read the transcript
rather than the exit code.
"""

import argparse
import hashlib
import os
import re
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from check_landed import is_entry_line, parse_entry, run_git  # noqa: E402

REPO_ROOT = Path(__file__).resolve().parent.parent
SPECS_DIR = REPO_ROOT / "docs" / "superpowers" / "specs"
CMAKE = os.environ.get("TOCCO_CMAKE",
                       str(Path.home() / ".platformio" / "packages" / "tool-cmake" / "bin" / "cmake.exe"))


OWED_BY_RE = re.compile(r"\*\(sitting\s+(\d+)\)\*", re.IGNORECASE)


def owed_by_sitting(line):
    """
    Which sitting of a multi-sitting milestone owes this door, if the entry says.

    WHY THIS EXISTS (F39c sitting 1). Two gates in this project reason about the
    word "landed" and they did not agree. check_landed.py reads PARTIAL and asks
    nothing of a row carrying it; check_doors.py asked every door of a milestone
    that had landed "in any degree". So the FIRST sitting of a three-sitting
    milestone was made to owe the doors its own spec says sittings 2 and 3 will
    build, and the broken-promise count -- which test_r24_sitting3_rule27a.cpp
    pins at zero -- went to two the moment F39c sitting 1 landed. Those two
    entries are not broken promises. They are promises not yet due.

    The fix is PER ENTRY, not per row, deliberately. Exempting a whole PARTIAL
    milestone would stop the gate asking about the doors its LANDED sittings did
    claim, which is most of them and the ones that matter. An entry says which
    sitting owes it, in its own line:

        - Choose an amp preset *(new)* *(sitting 2)*: GUI src/ui/... -> ...

    and nothing else changes. An entry with no marker is owed now, exactly as
    before. An entry that names a sitting is printed by name, with its sitting,
    every run, in its own bucket with its own count -- which is more visible than
    the silence it replaces, not less.
    """
    m = OWED_BY_RE.search(line)
    return int(m.group(1)) if m else None


def collect_entries(specs_dir=None):
    """
    Every manifest entry in the project, with the document it came from.

    Deliberately not filtered by runway status. check_landed.py only looks at rows
    claiming completion; a door claimed by a milestone that was later struck is
    exactly the door nobody is watching.

    specs_dir exists so R24's red fixture can point this sweep at a fixture
    manifest. The alternative -- asserting that the live tree still contains a
    particular dead door -- is a test of the census rather than the rule, and it
    goes red on the day somebody fixes the thing it names.
    """
    entries = []
    root = Path(specs_dir).resolve() if specs_dir else SPECS_DIR
    for path in sorted(root.rglob("*.md")):
        try:
            text = path.read_text(encoding="utf-8", errors="replace")
        except OSError:
            continue
        if "## Reachability" not in text:
            continue
        for chunk in text.split("## Reachability")[1:]:
            section = chunk.split("\n##")[0]
            for line in section.splitlines():
                line = line.strip()
                if not line or not is_entry_line(line):
                    continue
                parsed = parse_entry(line)
                if parsed is None:
                    continue
                src_rel, symbol, cmd_class = parsed
                entries.append({
                    "doc": path.relative_to(REPO_ROOT).as_posix(),
                    "line": line,
                    "src": src_rel,
                    "symbol": (symbol or "").strip("\"'"),
                    "cmd": cmd_class,
                    "owed_by": owed_by_sitting(line),
                })
    return entries


def runway_status_by_spec(runway_path=None):
    """
    Map each spec path named in RUNWAY.md to its status cell.

    A door that does not exist means two different things depending on who claimed
    it. A milestone marked complete that names a door nobody can open has broken a
    promise. A milestone that has not started yet is describing what it intends to
    build -- that is what a spec is for, and reporting it as a defect would bury
    the real findings under the whole remaining runway.

    Both are printed. They are printed apart.
    """
    statuses = {}
    # runway_path exists so R24's fixtures can supply a row of their own. The
    # OWED BY A LATER SITTING bucket only applies to a milestone that has landed,
    # so a fixture manifest with no row in any runway can never reach it, and a
    # bucket no fixture can reach is a bucket nobody has watched say no.
    runway = Path(runway_path) if runway_path else REPO_ROOT / "RUNWAY.md"
    if not runway.exists():
        return statuses
    for line in runway.read_text(encoding="utf-8", errors="replace").splitlines():
        if not line.startswith("|"):
            continue
        parts = [p.strip() for p in line.split("|")]
        if len(parts) < 5:
            continue
        statuses[parts[3].strip("`")] = parts[4]
    return statuses


def claims_completion(status_cell):
    """
    Has this milestone landed in any degree?

    Deliberately NOT `"not started" in cell`. Several cells read
    `STRUCK from "Not started" to STARTED (round 28)` -- the phrase appears inside
    a sentence saying the opposite, and a substring test reads those rows as
    unstarted and hides their dead doors, which are exactly the ones R24 was
    written to name. A row that has not started says so first, or not at all.
    """
    cell = status_cell.strip().lstrip("*_~⚠️❌✅ ").lower()
    return not cell.startswith("not started")


def classify_installed(entry):
    """Is there a door here at all? Returns (installed, reason)."""
    src_path = REPO_ROOT / entry["src"]
    if not src_path.exists():
        return False, f"file '{entry['src']}' does not exist"
    if not entry["symbol"]:
        return True, "no symbol named; nothing to look up"
    text = src_path.read_text(encoding="utf-8", errors="ignore")
    if entry["symbol"] not in text:
        return False, f"symbol '{entry['symbol']}' is in no line of '{entry['src']}'"
    return True, "symbol present"


def door_line_number(entry):
    """The line the door lives on -- the first occurrence of its symbol."""
    src_path = REPO_ROOT / entry["src"]
    for i, line in enumerate(src_path.read_text(encoding="utf-8", errors="ignore").splitlines(), 1):
        if entry["symbol"] and entry["symbol"] in line:
            return i
    return None


def pick_sample(entries, size, seed_commit):
    """
    Deterministic, rotating, and printable.

    The offset comes from the commit hash, so the same tree always samples the same
    entries -- a check whose selection nobody can reproduce is a check nobody can
    argue with. The window rotates, so N runs at size S cover S*N entries and the
    docstring can state how many runs it takes to see everything.
    """
    if size <= 0 or not entries:
        return []
    digest = hashlib.sha256(seed_commit.encode("utf-8")).hexdigest()
    offset = int(digest[:8], 16) % len(entries)
    return [entries[(offset + i) % len(entries)] for i in range(min(size, len(entries)))]


def build_and_run(test_target, catch_tag):
    """Rebuild the test target and run it. Returns (built, test_passed, detail)."""
    build = subprocess.run([CMAKE, "--build", "build", "--config", "Debug",
                            "--target", test_target],
                           cwd=REPO_ROOT, capture_output=True, text=True,
                           encoding="utf-8", errors="replace")
    if build.returncode != 0:
        tail = "\n".join(build.stdout.splitlines()[-6:])
        return False, False, tail

    exe = REPO_ROOT / "build" / "Debug" / f"{test_target}.exe"
    args = [str(exe)] + ([catch_tag] if catch_tag else [])
    run = subprocess.run(args, cwd=REPO_ROOT, capture_output=True, text=True,
                         encoding="utf-8", errors="replace")
    tail = "\n".join(run.stdout.splitlines()[-4:])
    return True, run.returncode == 0, tail


def remove_door_and_test(entry, test_target, catch_tag, transcript):
    """
    Comment out the door, rebuild, run, restore.

    The restore is in a `finally` and is verified against git afterwards. This
    check edits the working tree, so it refuses to start on a file that is already
    modified -- it must never be the thing that loses someone's work.
    """
    rel = entry["src"]
    lineno = door_line_number(entry)
    if lineno is None:
        transcript.append(f"    could not locate the door line; skipped")
        return "INCONCLUSIVE"

    rc, out, _ = run_git(["status", "--porcelain", "--", rel], REPO_ROOT)
    if out.strip():
        transcript.append(f"    {rel} is already modified in the working tree; refusing to edit it")
        return "INCONCLUSIVE"

    path = REPO_ROOT / rel
    original = path.read_text(encoding="utf-8", errors="ignore")
    lines = original.splitlines(keepends=True)
    transcript.append(f"    commenting out {rel}:{lineno}  {lines[lineno - 1].strip()[:100]}")

    try:
        lines[lineno - 1] = "// R24 check_doors: door removed for this run\n"
        path.write_text("".join(lines), encoding="utf-8")

        started = time.time()
        built, passed, tail = build_and_run(test_target, catch_tag)
        elapsed = time.time() - started
        transcript.append(f"    build: {'ok' if built else 'FAILED'}   ({elapsed:.0f}s)")
        if not built:
            transcript.append("    " + tail.replace("\n", "\n    "))
            return "INCONCLUSIVE"
        transcript.append(f"    test:  {'PASSED' if passed else 'failed'}   {tail.splitlines()[-1][:90] if tail else ''}")
        return "REMOVED, TEST PASSED" if passed else "REMOVED, TEST FAILED"
    finally:
        path.write_text(original, encoding="utf-8")
        rc, out, _ = run_git(["status", "--porcelain", "--", rel], REPO_ROOT)
        if out.strip():
            transcript.append(f"    !! {rel} did not restore cleanly -- restore it by hand before continuing")
        else:
            transcript.append(f"    restored {rel}")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--sample", type=int, default=0,
                    help="how many doors to actually remove and rebuild (default 0; see module docstring)")
    ap.add_argument("--target", default="unit_tests", help="test target to rebuild")
    ap.add_argument("--tag", default="", help="Catch2 tag to run after rebuilding")
    ap.add_argument("--list", action="store_true", help="print every entry found")
    ap.add_argument("--strict", action="store_true", help="exit 1 on NEVER INSTALLED as well")
    ap.add_argument("--manifest-dir", default=None,
                    help="sweep this directory instead of docs/superpowers/specs (R24 fixtures)")
    ap.add_argument("--runway", default=None,
                    help="read milestone statuses from this file instead of RUNWAY.md (R24 fixtures)")
    args = ap.parse_args()

    entries = collect_entries(Path(args.manifest_dir) if args.manifest_dir else None)
    _, head, _ = run_git(["rev-parse", "HEAD"], REPO_ROOT)
    head = head or "no-head"

    print(f"[check_doors] Rule 27-A. {len(entries)} manifest entr(ies) across "
          f"{len(set(e['doc'] for e in entries))} document(s).")

    never_installed = []
    installed = []
    for e in entries:
        ok, why = classify_installed(e)
        (installed if ok else never_installed).append((e, why))

    if args.list:
        for e, why in never_installed + installed:
            print(f"    {e['src']}:{e['symbol'] or '-'} -> {e['cmd']}   [{e['doc']}]")

    statuses = runway_status_by_spec(args.runway)
    broken_promises, not_yet_built, owed_later = [], [], []
    for e, why in never_installed:
        status = statuses.get(e["doc"], "")
        if not claims_completion(status):
            not_yet_built.append((e, why))
        elif e.get("owed_by") is not None:
            owed_later.append((e, why))
        else:
            broken_promises.append((e, why))

    print(f"\n[check_doors] NEVER INSTALLED, CLAIMED BY A MILESTONE THAT HAS LANDED "
          f"({len(broken_promises)}) -- a door that cannot be removed because it was "
          f"never put in:")
    if not broken_promises:
        print("    (none)")
    for e, why in sorted(broken_promises, key=lambda x: (x[0]["doc"], x[0]["symbol"])):
        name = e["symbol"] or e["cmd"]
        print(f"    \"{name}\" -> {e['cmd']}: {why}")
        print(f"        claimed by {e['doc']}")

    print(f"\n[check_doors] OWED BY A LATER SITTING ({len(owed_later)}) -- the milestone "
          f"has landed in part and the entry itself says which sitting builds this door. "
          f"Listed by name so that a promise cannot hide in here:")
    if not owed_later:
        print("    (none)")
    for e, why in sorted(owed_later, key=lambda x: (x[0]["doc"], x[0]["owed_by"], x[0]["symbol"])):
        name = e["symbol"] or e["cmd"]
        print(f'    sitting {e["owed_by"]}: "{name}" -> {e["cmd"]}: {why}')
        print(f'        named by {e["doc"]}')

    print(f"\n[check_doors] NOT YET BUILT ({len(not_yet_built)}) -- named by a spec whose "
          f"milestone has not started. This is what a spec is for; listed so the count "
          f"above is not diluted by it:")
    if not not_yet_built:
        print("    (none)")
    for doc in sorted(set(e["doc"] for e, _ in not_yet_built)):
        names = sorted(e["symbol"] or e["cmd"] for e, _ in not_yet_built if e["doc"] == doc)
        print(f"    {Path(doc).name}: {', '.join(names)}")

    never_installed = broken_promises

    sample = pick_sample(installed, args.sample, head)

    if sample:
        # A GREEN BASELINE FIRST, or the whole check is circular.
        #
        # Learned the hard way on this check's first live run: it removed a real
        # door, rebuilt, saw the target go red and reported "REMOVED, TEST FAILED
        # -- the entry is honest". The target had been red before the door was
        # touched, for an unrelated reason. Against a permanently red target, every
        # door in the project reads as honest and the check certifies nothing.
        print(f"\n[check_doors] Baseline: building and running '{args.target}' "
              f"{args.tag or '(whole suite)'} with nothing removed.")
        started = time.time()
        built, passed, tail = build_and_run(args.target, args.tag)
        print(f"    build: {'ok' if built else 'FAILED'}   test: "
              f"{'PASSED' if passed else 'failed'}   ({time.time() - started:.0f}s)")
        if not (built and passed):
            print("\n[check_doors] INCONCLUSIVE: the target is not green before any door "
                  "is removed, so a red result after removal would prove nothing. Fix the "
                  "target, or name a tag that is green, then re-run.")
            print("    " + (tail or "").replace("\n", "\n    "))
            return 1
    runs_to_cover = (len(installed) + args.sample - 1) // args.sample if args.sample > 0 else 0
    print(f"\n[check_doors] DOOR REMOVAL: sample size {args.sample} of {len(installed)} "
          f"installed door(s), seeded by HEAD {head[:7]}"
          + (f"; every entry is covered within {runs_to_cover} run(s) at this size."
             if args.sample > 0 else "; the rebuild half is not running (see --help)."))

    failures = []
    for e, _why in sample:
        transcript = []
        print(f"\n  {e['src']}:{e['symbol']} -> {e['cmd']}   [{e['doc']}]")
        verdict = remove_door_and_test(e, args.target, args.tag, transcript)
        for line in transcript:
            print(line)
        print(f"    verdict: {verdict}")
        if verdict == "REMOVED, TEST PASSED":
            failures.append(e)

    print()
    if failures:
        print(f"[check_doors] FAILED: {len(failures)} door(s) were removed and the suite did not notice:")
        for e in failures:
            print(f"  [FAIL] \"{e['symbol']}\" -> {e['cmd']} ({e['doc']}): its test does not test its door.")
        return 1

    if args.strict and never_installed:
        print(f"[check_doors] FAILED: {len(never_installed)} entr(ies) name a door that does not exist.")
        return 1

    print("[check_doors] SUCCESS: no sampled door was removed without its test noticing.")
    if never_installed:
        print(f"           {len(never_installed)} never-installed entr(ies) reported above; "
              f"run with --strict to make that fatal.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
