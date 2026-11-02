#!/usr/bin/env python3
"""
check_stack_objects.py -- R27 sitting 1. Nothing large lives on the stack.

WHY THIS EXISTS
---------------
The unit-test binary is one process on one 1,048,576-byte main-thread stack.
One `AudioEngine` is roughly 560 KB of it -- `HostedPlugin hostedPlugins[8]`
with four fixed char buffers per plugin inside each of 32 `TrackDsp`,
`ActiveRecordingNote mActiveRecordingNotes[32][128]`, thirteen DSP objects per
strip. MSVC gives every block-scope object in a function its own slot in the one
frame, so a TEST_CASE with an `AudioEngine` in each of two SECTIONs asks for
1,136,096 bytes and dies on its first instruction, whatever ran before it.

That is exactly what happened on 2026-09-02: the Release suite registered 595
cases, ran 286, and Catch2 printed an ordinary-looking summary. 309 cases had
not run and nothing said so.

The number moves. Every member added to the engine takes from the margin of all
153 functions that were already spending half the stack, so a test that fits
today fails in a later milestone through no edit of its own. A bigger /STACK
buys time and hides the next one. Heaping the object is the fix, and this is the
check that keeps it heaped: the program itself has always done this
(src/app/main.cpp:151 allocates its engine), and tests now do it through
tests/unit/TestFixtures.h.

CONVENTIONS.md §15 (Rule 28) is the rule; this is its enforcement.

WHAT IT REFUSES
---------------
A block-scope declaration, anywhere under tests/, of any type in BIG_TYPES:

    AudioEngine engine;                             refused
    MainComponent mainComp(project, engine, undo);  refused

    auto engineOwner = TestFixtures::makeEngine();  accepted
    AudioEngine& engine = *engineOwner;             accepted (a reference)
    std::unique_ptr<AudioEngine> engine;            accepted (a pointer)

tests/fixtures/ is skipped: the red fixtures there exist to be refused, and a
gate that refused its own forgeries during a normal run could never be tested
against them (Rule 27).

USAGE
-----
    python tools/check_stack_objects.py                        # all of tests/
    python tools/check_stack_objects.py --tests FIXTURE.cpp    # one file
"""

import argparse
import glob
import os
import re
import sys

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_TESTS = "tests"
SKIP_DIRS = {"fixtures", "temp"}

# The table. A type belongs here when a single instance costs a serious fraction
# of the stack, or when it owns one that does. The measured sizes are printed on
# every run of tests/unit/test_r27_sitting1_the_frame.cpp, which also holds the
# budget that goes red when one of them grows.
BIG_TYPES = {
    "AudioEngine": ("about 560 KB -- more than half the 1,048,576-byte stack",
                    "TestFixtures::makeEngine()"),
    "MainComponent": ("it constructs the whole UI tree and is named in Rule 28",
                      "TestFixtures::makeMainComponent(project, engine, undoStack)"),
}

STACK_RESERVE = 1_048_576

# TYPE followed by an identifier. The type may be namespace-qualified: the first
# version of this check matched only the bare name, and missed 28 sites spelled
# `MusiqueBox::AudioEngine engine;` -- including the 1,147,008-byte frame in
# test_level_meters.cpp, which survived the whole migration because of it. A gate
# that only sees one spelling of the thing it forbids is not a gate.
#
# The character before the qualifier still must not be one that makes this
# something other than a fresh object: & and * are references and pointers, < is a
# template argument, and a word character or : means it is part of a longer name.
DECLARATION_RE = {
    name: re.compile(rf"(?<![\w:<>&*])((?:[A-Za-z_]\w*::)*){name}\s+([A-Za-z_]\w*)\s*[;({{=]")
    for name in BIG_TYPES
}
FIXTURE_RE = re.compile(r"TestFixtures::(make[A-Za-z_]\w*)")
# `class TestAudioEngine : public AudioEngine {` -- a derived type is the base
# plus its own members, so it costs at least as much frame. Tests define these
# locally, so they are collected per file rather than listed in the table above.
# This was the third spelling the check could not see: the subclass at
# test_commands.cpp:4091 kept the last 565,552-byte frame in the binary.
DERIVED_RE = re.compile(r"\b(?:class|struct)\s+([A-Za-z_]\w*)\s*(?:final\s*)?:\s*"
                        r"(?:public\s+|protected\s+|private\s+|virtual\s+)*"
                        r"(?:[A-Za-z_]\w*::)*(" + "|".join(BIG_TYPES) + r")\b")
# `class AudioEngine;` and friends are declarations of the type, not of an object.
TYPE_KEYWORD_RE = re.compile(r"\b(?:class|struct|enum|typedef|using|friend)\b")


def blank(text: str) -> str:
    """Comments and string contents to spaces, same length, newlines kept."""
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


def read(path: str) -> str:
    try:
        with open(path, encoding="utf-8", errors="replace") as handle:
            return handle.read()
    except OSError as error:
        print(f"check_stack_objects: cannot read {path}: {error}")
        sys.exit(2)


def line_of(text: str, offset: int) -> int:
    return text.count("\n", 0, offset) + 1


def check_file(path: str, root: str) -> tuple[list[str], list[str]]:
    """(refusals, fixture uses) for one file, each naming file, line and name."""
    rel = os.path.relpath(path, root).replace("\\", "/")
    code = blank(read(path))
    refusals = []

    # The table, plus any type this file derives from something in the table.
    types = dict(BIG_TYPES)
    patterns = dict(DECLARATION_RE)
    for derived, base in DERIVED_RE.findall(code):
        types[derived] = (f"it derives from {base}, so it is at least as large",
                          BIG_TYPES[base][1].replace("makeEngine()",
                                                     f"std::make_unique<{derived}>()"))
        patterns[derived] = re.compile(
            rf"(?<![\w:<>&*])((?:[A-Za-z_]\w*::)*){derived}\s+([A-Za-z_]\w*)\s*[;({{=]")

    for name, (why, instead) in types.items():
        for match in patterns[name].finditer(code):
            line_start = code.rfind("\n", 0, match.start()) + 1
            if TYPE_KEYWORD_RE.search(code[line_start:match.start()]):
                continue
            line = line_of(code, match.start())
            refusals.append(f"{name} on the stack at {rel}:{line} (`{match.group(2)}`) -- "
                            f"{why}. Use {instead} and bind a reference to it; the object "
                            f"is the same, the frame is not (Rule 28)")
    uses = [f"{rel}:{line_of(code, m.start())}: TestFixtures::{m.group(1)}"
            for m in FIXTURE_RE.finditer(code)]
    return refusals, uses


def gather(tests: str) -> list[str]:
    if os.path.isfile(tests):
        return [tests]
    found = []
    for path in sorted(glob.glob(os.path.join(tests, "**", "*.*"), recursive=True)):
        if not path.endswith((".cpp", ".h", ".hpp", ".cc")):
            continue
        parts = set(os.path.relpath(path, tests).replace("\\", "/").split("/")[:-1])
        if parts & SKIP_DIRS:
            continue
        found.append(path)
    return found


def parse_args(argv):
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--tests", default=DEFAULT_TESTS, help="a directory of tests, or one file")
    parser.add_argument("--root", default=REPO_ROOT)
    return parser.parse_args(argv)


def main(argv) -> int:
    args = parse_args(argv)
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    paths = gather(os.path.join(args.root, args.tests))
    if not paths:
        print(f"check_stack_objects: no test sources under {args.tests}; "
              f"a check of nothing is not a check")
        return 2

    refusals, uses = [], []
    for path in paths:
        found, used = check_file(path, args.root)
        refusals.extend(found)
        uses.extend(used)

    for line in refusals:
        print(f"  - {line}")
    if refusals:
        print(f"check_stack_objects: REFUSED -- {len(refusals)} stack object(s) in "
              f"{len(paths)} file(s). The stack is {STACK_RESERVE:,} bytes and it is "
              f"shared by the whole call chain; a case that cannot get its frame takes "
              f"every case registered behind it with it.")
        return 1
    shown = ", ".join(uses[:3]) if uses else "none"
    print(f"check_stack_objects: ACCEPTED {len(paths)} file(s): no "
          f"{' or '.join(BIG_TYPES)} is declared at block scope. "
          f"{len(uses)} fixture call(s) found, e.g. {shown}.")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
