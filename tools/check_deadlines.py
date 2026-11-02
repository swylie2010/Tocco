#!/usr/bin/env python3
"""
check_deadlines.py — the mechanical half of Rule 23 (the Deadline Rule).

WHY THIS EXISTS
---------------
Tocco froze, silently, dozens of times across its first year. Every freeze looked
like a new situation -- a different test, a different subsystem, a different
Windows quirk -- so notes written about each one never fired on the next. What
repeats is not the situation, it is the SHAPE: two parties waiting on each other
with no clock running.

A note has to be remembered. This script does not. It runs in preflight, it reads
the tree, and it fails loudly when new code adds a wait that can never expire.
That is the whole design: Rule 23 must not depend on anyone -- human or agent --
recognising that the situation is the same one as last time. It never looks the
same.

WHAT IT FLAGS
-------------
ERROR  a wait with no upper bound at all (an infinite block)
WARN   a bound that can be reset indefinitely, or a parse of another process's
       output with no guard -- these hang or mislead in practice but need a human
       to judge the fix

ALLOWLIST
---------
Some hits are genuinely fine (a pure string scan, a deliberate blocking join at
shutdown). Add them to tools/deadline_allowlist.txt as:

    relative/path.cpp:1234:one-line reason it is safe

An allowlist entry with no reason is rejected. "Why it is safe" is the only thing
that makes the next reader able to trust it.

USAGE
-----
    python tools/check_deadlines.py            # scan, print, exit 1 on ERROR
    python tools/check_deadlines.py --warn     # also exit 1 on WARN
    python tools/check_deadlines.py --list     # print every hit, allowlisted too
"""

import os
import re
import sys

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ALLOWLIST_PATH = os.path.join(REPO_ROOT, "tools", "deadline_allowlist.txt")

SCAN_DIRS = ["src", "tests", "guest", "mcp_ipc"]
SCAN_EXTS = (".py", ".cpp", ".h", ".hpp")

# (severity, compiled pattern, short name, what to do instead)
RULES = [
    ("ERROR", re.compile(r"(?:\.|->)\s*waitForProcessToFinish\s*\(\s*-\s*\d+(?:\.\d+)?\s*\)"),
     "child-process-infinite-wait",
     "use one fixed wall-clock deadline and terminate only the owned child on expiry"),
    ("WARN", re.compile(r"\bwhile\s*\(\s*!.*(?:\.|->)\s*waitForProcessToFinish\s*\(\s*\d+\s*\)"),
     "process-poll-resets-deadline",
     "finite polling alone resets the timeout; compare against one deadline computed before the loop"),

    ("ERROR", re.compile(r"WaitForSingleObject\s*\([^)]*INFINITE"),
     "infinite-wait",
     "pass a millisecond bound and handle the timeout branch explicitly"),

    ("ERROR", re.compile(r"\bwhile\s*\(\s*!\s*threadShouldExit\s*\(\)\s*&&\s*!"),
     "spin-until-signalled",
     "add a deadline: capture a start time, break out when it is exceeded, and "
     "report the timeout as a structured error"),

    ("ERROR", re.compile(r"\.\s*wait\s*\(\s*\)"),
     "wait-no-timeout",
     "use a timeout or deadline before waiting"),

    ("ERROR", re.compile(r"\.\s*join\s*\(\s*\)"),
     "thread-join-no-timeout",
     "use a bounded wait or timeout before joining"),

    ("ERROR", re.compile(r"\.\s*communicate\s*\(\s*\)"),
     "communicate-no-timeout",
     "use .communicate(timeout=N)"),

    ("WARN", re.compile(r"^\s*while\s+True\s*:"),
     "loop-may-not-terminate",
     "give the loop a wall-clock deadline computed BEFORE it starts "
     "(deadline = time.monotonic() + N) so per-iteration timeouts cannot reset it"),

    ("WARN", re.compile(r"^\s*while\s*\(\s*true\s*\)"),
     "loop-may-not-terminate",
     "give the loop a bound, or allowlist it if it is a pure in-memory scan"),

    ("WARN", re.compile(r"json\.loads\s*\("),
     "unguarded-parse",
     "wrap in try/except and report the offending text -- another process's "
     "output is untrusted input, and a stray debug line should not read as a "
     "logic failure"),

    ("WARN", re.compile(r"\.\s*readline\s*\(\s*\)"),
     "blocking-readline",
     "read through the StreamQueue helper with a timeout (CONVENTIONS §5)"),
]


def load_allowlist():
    """Returns set of allowed rules/lines and list of malformed entry strings."""
    allowed = set()
    problems = []
    if not os.path.exists(ALLOWLIST_PATH):
        return allowed, problems
    with open(ALLOWLIST_PATH, "r", encoding="utf-8") as fh:
        for raw in fh:
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            parts = line.split(":", 2)
            if len(parts) < 3 or not parts[2].strip():
                problems.append(line)
                continue
            path, lineno = parts[0].strip(), parts[1].strip()
            if not lineno.isdigit():
                problems.append(line)
                continue
            allowed.add((path.replace("\\", "/"), int(lineno)))
    return allowed, problems


def check_is_allowed(rel, lineno, text, allowed):
    """Checks if (rel, lineno) is exactly allowed."""
    if (rel, lineno) in allowed:
        return True
    return False

def iter_source_files(scan_dirs=None):
    default_scan = scan_dirs is None
    for d in (scan_dirs if scan_dirs is not None else SCAN_DIRS):
        base = os.path.join(REPO_ROOT, d)
        if not os.path.isdir(base):
            continue
        for dirpath, dirnames, filenames in os.walk(base):
            dirnames[:] = [x for x in dirnames
                           if x not in (".git", "build", "__pycache__", "thirdparty")]
            # tests/fixtures/gates/ holds R24's red fixtures: files written to be
            # REFUSED by these very checks, compiled by nothing and run by
            # nothing. Scanning them would make the tree permanently red for the
            # deliberate defect they exist to demonstrate.
            #
            # This is an exclusion, which is the shape of the exemptions R24
            # deletes, so it is bounded on purpose: it applies only to the
            # default sweep. Pass --scan-root at that directory and the check
            # refuses it, and R24 sitting 1 asserts exactly that. An exclusion
            # you can still aim the gate at is not an escape hatch.
            if default_scan:
                rel_dir = os.path.relpath(dirpath, REPO_ROOT).replace("\\", "/")
                if rel_dir.startswith("tests/fixtures/gates"):
                    dirnames[:] = []
                    continue
            for name in filenames:
                if name.endswith(SCAN_EXTS):
                    full = os.path.join(dirpath, name)
                    rel = os.path.relpath(full, REPO_ROOT).replace("\\", "/")
                    yield rel, full


def scan(scan_dirs=None):


    hits = []
    for rel, full in iter_source_files(scan_dirs):
        try:
            with open(full, "r", encoding="utf-8", errors="replace") as fh:
                lines = fh.readlines()
        except OSError as exc:
            print("could not read {}: {}".format(rel, exc), file=sys.stderr)
            continue
        # Member calls may span lines; retain physical line coordinates for the refusal.
        source = "".join("\n" if line.strip().startswith(("//", "#", "*", "/*")) else line for line in lines)
        severity, pattern, name, advice = RULES[0]
        for match in pattern.finditer(source):
            line = source.count("\n", 0, match.start()) + 1
            hits.append((severity, rel, line, name, advice, match.group(0).strip()))
        for i, text in enumerate(lines, start=1):
            stripped = text.strip()
            # Skip obvious comments -- a mention in prose is not a wait.
            if stripped.startswith(("//", "#", "*", "/*")):
                continue
            for severity, pattern, name, advice in RULES[1:]:
                if pattern.search(text):
                    hits.append((severity, rel, i, name, advice, stripped[:110]))
    return hits


def main():
    show_all = "--list" in sys.argv
    warn_fatal = "--warn" in sys.argv

    # R24 sitting 1: point the REAL scanner at a fixture tree instead of src/,
    # so this gate can be seen to reject an unbounded wait rather than only ever
    # to accept a tree that happens to contain none.
    scan_dirs = None
    if "--scan-root" in sys.argv:
        scan_dirs = [sys.argv[sys.argv.index("--scan-root") + 1]]

    allowed, bad_entries = load_allowlist()
    for entry in bad_entries:
        print("allowlist entry has no reason, ignoring: {}".format(entry))

    hits = scan(scan_dirs)
    errors, warns, skipped = [], [], []
    for hit in hits:
        severity, rel, lineno, name, advice, text = hit
        if check_is_allowed(rel, lineno, text, allowed):
            skipped.append(hit)
            continue
        (errors if severity == "ERROR" else warns).append(hit)


    def show(group, header):
        if not group:
            return
        print("\n{} ({})".format(header, len(group)))
        print("-" * 72)
        for severity, rel, lineno, name, advice, text in group:
            print("{}:{}  [{}]".format(rel, lineno, name))
            print("    {}".format(text))
            print("    -> {}.".format(advice))

    show(errors, "UNBOUNDED WAITS -- these can hang forever")
    show(warns, "SUSPECT WAITS -- bounded in theory, resettable or unguarded in practice")
    if show_all:
        show(skipped, "ALLOWLISTED")
        finite = re.compile(r"(?:\.|->)\s*waitForProcessToFinish\s*\(\s*\d+\s*\)")
        for rel, full in iter_source_files(scan_dirs):
            with open(full, encoding="utf-8", errors="replace") as source:
                for line, expression in enumerate(source, 1):
                    match = finite.search(expression)
                    if match and not expression.strip().startswith(("//", "#", "*")):
                        print("FINITE PROCESS WAIT: {}:{} {} (call bound; inspect the outer deadline)"
                              .format(rel, line, match.group(0)))

    print("\n{} error(s), {} warning(s), {} allowlisted.".format(
        len(errors), len(warns), len(skipped)))

    if errors or (warns and warn_fatal):
        print("Rule 23: nothing in this repo may wait forever. Fix it, or add a "
              "line with a reason to tools/deadline_allowlist.txt.")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
