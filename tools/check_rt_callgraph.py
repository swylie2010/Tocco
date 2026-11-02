#!/usr/bin/env python3
"""
check_rt_callgraph.py -- R25 sitting 3 rule 5. The check R18 sitting 4 specified
and never wrote.

WHY THIS EXISTS
---------------
The Real-Time Tripwire catches an allocation while a violating line is RUNNING. It
therefore sees only the paths a test actually drives, and it cannot see a data race
at all -- sitting 2's worst defect, two containers the message thread mutated while
the audio thread walked them, would not have tripped it. It also cannot see a
violation that ships on a path no test covers, which is how 292,000 recorded
violations sat in a log nobody read.

So this is the other half: a source check that walks the static call graph out of
`AudioEngine::processBlock` and refuses a forbidden construct anywhere it can
reach, whether or not any test drives it.

THE RULE IT ENFORCES
--------------------
On the audio thread: do not allocate, do not take a lock, do not touch the
filesystem. The constructs below are how those three appear in this codebase's
source, and the list is written from the rule -- not from what the engine happens
to contain today.

WHAT IT DOES
------------
1. Reads every C++ file under the source roots, with comments and string literals
   blanked out (a `new` in a comment is not an allocation, and this project has
   been bitten by a class name inside a string literal counting as a caller).
2. Finds every function definition and its body by brace matching.
3. Walks the call graph from the named roots. A call is an identifier followed by
   `(` inside a reachable body; a name that matches several definitions pulls in
   all of them, because guessing which one is meant is how a check goes blind.
4. Reports every forbidden construct inside every reachable body, with its file,
   its line, the construct's class, and the function it sits in.
5. Consults an allowlist of reviewed exceptions. An entry must carry a written
   reason; an entry without one is itself an error, because an allowlist of bare
   names is indistinguishable from deleting the check.

EXIT CODES
----------
0  no unallowed violation was found
1  at least one unallowed violation, or a malformed allowlist entry
2  the check could not run (bad arguments, missing paths)

USAGE
-----
    python tools/check_rt_callgraph.py
    python tools/check_rt_callgraph.py --source tests/fixtures/rt_callgraph/forge_lock_guard \\
                                       --root FixtureEngine::processBlock --no-allowlist
"""

from __future__ import annotations

import argparse
import os
import re
import sys
from dataclasses import dataclass, field

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# The engine's own translation units, which is what the spec names. State and UI
# code is message-thread code; pulling it in adds hundreds of name collisions and
# an allowlist full of functions the audio thread cannot actually reach.
DEFAULT_SOURCES = ["src/engine", "src/common"]
DEFAULT_ROOTS = ["AudioEngine::processBlock"]
DEFAULT_ALLOWLIST = "tools/rt_callgraph_allowlist.txt"

SOURCE_SUFFIXES = (".cpp", ".h", ".hpp", ".cc")

# Each entry: (class name, regex). The class names are the three the rule forbids,
# spelled the way the tripwire's own reports spell them, so a source hit and a
# runtime hit can be talked about in the same words.
FORBIDDEN = [
    ("lock", re.compile(r"\bScopedLockType\b")),
    ("lock", re.compile(r"\bScopedLock\b")),
    ("lock", re.compile(r"\bstd::lock_guard\b")),
    ("lock", re.compile(r"\bstd::unique_lock\b")),
    ("lock", re.compile(r"\bstd::scoped_lock\b")),
    ("lock", re.compile(r"\.lock\s*\(\s*\)")),
    ("allocation", re.compile(r"(?<![\w:])new\s+[A-Za-z_]")),
    ("allocation", re.compile(r"\bstd::make_unique\b")),
    ("allocation", re.compile(r"\bstd::make_shared\b")),
    # A `const std::string&` parameter allocates nothing; `std::string x = ...`
    # does. Flagging the reference form made the check report a lambda's own
    # parameter list as an allocation.
    ("allocation", re.compile(r"\bstd::string\b(?!\s*[&*])")),
    ("allocation", re.compile(r"\bstd::to_string\b")),
    ("allocation", re.compile(r"\.toStdString\s*\(")),
    ("allocation", re.compile(r"\bmalloc\b|\bcalloc\b|\brealloc\b")),
    # A container that grows. These are the shape rule 2's defects took: a
    # `bufferL.assign(...)` in the delay line and a `setSize(...)` on the sidechain
    # buffer, both called from the render path, neither visible to the tripwire
    # unless a block happened to be the one that grew them.
    ("allocation", re.compile(r"\.(?:assign|resize|reserve|setSize|ensureStorageAllocated)\s*\(")),
    ("allocation", re.compile(r"\.(?:push_back|emplace_back|emplace|insert)\s*\(")),
    ("file I/O", re.compile(r"\bjuce::File\b")),
    ("file I/O", re.compile(r"\bFileOutputStream\b|\bFileInputStream\b")),
    ("file I/O", re.compile(r"\bstd::ofstream\b|\bstd::ifstream\b|\bstd::fstream\b")),
    ("file I/O", re.compile(r"\bfopen\b|\bfputs\b|\bfflush\b|\bfwrite\b")),
    ("file I/O", re.compile(r"\bappendText\b|\bcreateDirectory\b")),
]

# Words that look like a call but are not one.
NOT_A_CALL = {
    "if", "for", "while", "switch", "catch", "return", "sizeof", "static_cast",
    "dynamic_cast", "const_cast", "reinterpret_cast", "decltype", "throw", "new",
    "delete", "noexcept", "alignof", "and", "or", "not", "case", "do", "else",
}

DEFINITION_RE = re.compile(
    r"(?P<name>[A-Za-z_]\w*(?:::[A-Za-z_~]\w*)*)\s*"
    r"\((?P<args>[^;{}()]*)\)\s*"
    r"(?:const\s*)?(?:noexcept(?:\s*\([^)]*\))?\s*)?(?:override\s*)?(?:final\s*)?"
    r"(?:->\s*[\w:<>,&*\s]+)?\s*\{"
)


@dataclass
class Function:
    """One function definition: where it is, and what its body says."""

    name: str            # as written, e.g. "AudioEngine::processBlock" or "prepare"
    plain: str           # the part after the last "::"
    path: str            # repo-relative
    start_line: int
    body: str
    body_offset: int     # index into the file text where the body starts
    file_text: str = field(repr=False, default="")

    @property
    def key(self) -> str:
        return f"{self.path}:{self.start_line}:{self.name}"


def blank_comments_and_strings(text: str) -> str:
    """Replaces comment and string-literal content with spaces, keeping every
    newline, so line numbers still match the original file.

    WHY: `// never allocate here` must not be read as an allocation, and a class
    name inside a string literal is not a call -- R24 paid for that one.
    """
    out = []
    i = 0
    n = len(text)
    while i < n:
        c = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if c == "/" and nxt == "/":
            while i < n and text[i] != "\n":
                out.append(" ")
                i += 1
        elif c == "/" and nxt == "*":
            out.append("  ")
            i += 2
            while i < n and not (text[i] == "*" and i + 1 < n and text[i + 1] == "/"):
                out.append("\n" if text[i] == "\n" else " ")
                i += 1
            if i < n:
                out.append("  ")
                i += 2
        elif c in ("'", '"'):
            quote = c
            out.append(quote)
            i += 1
            while i < n and text[i] != quote:
                if text[i] == "\\" and i + 1 < n:
                    out.append("  ")
                    i += 2
                    continue
                out.append("\n" if text[i] == "\n" else " ")
                i += 1
            if i < n:
                out.append(quote)
                i += 1
        else:
            out.append(c)
            i += 1
    return "".join(out)


def match_body(text: str, brace_index: int) -> tuple[str, int]:
    """Returns the text between `brace_index`'s `{` and its matching `}`, and the
    index just past the closing brace. Unbalanced input returns the rest of the
    file, which shows up as an over-broad body rather than a silent miss."""
    depth = 0
    i = brace_index
    n = len(text)
    while i < n:
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return text[brace_index + 1:i], i + 1
        i += 1
    return text[brace_index + 1:], n


CLASS_RE = re.compile(r"\b(?:class|struct)\s+(?P<name>[A-Za-z_]\w*)(?:\s*:[^;{]*)?\s*\{")


def class_ranges(text: str) -> list[tuple[str, int, int]]:
    """Every `class X { ... }` / `struct X { ... }` body in one file, as
    (name, start, end) over the file's character offsets."""
    ranges: list[tuple[str, int, int]] = []
    for match in CLASS_RE.finditer(text):
        brace = match.end() - 1
        _body, after = match_body(text, brace)
        ranges.append((match.group("name"), brace, after))
    return ranges


def enclosing_class(ranges: list[tuple[str, int, int]], offset: int) -> str | None:
    """The innermost class whose body contains `offset`, or None."""
    best: tuple[str, int, int] | None = None
    for entry in ranges:
        if entry[1] <= offset < entry[2]:
            if best is None or entry[1] > best[1]:
                best = entry
    return best[0] if best else None


def collect_files(sources: list[str]) -> list[str]:
    files: list[str] = []
    for source in sources:
        path = source if os.path.isabs(source) else os.path.join(REPO_ROOT, source)
        if os.path.isfile(path):
            files.append(path)
        elif os.path.isdir(path):
            for root, _dirs, names in os.walk(path):
                for name in sorted(names):
                    if name.endswith(SOURCE_SUFFIXES):
                        files.append(os.path.join(root, name))
        else:
            print(f"check_rt_callgraph: no such source path: {source}", file=sys.stderr)
            sys.exit(2)
    return files


def parse_functions(files: list[str]) -> list[Function]:
    functions: list[Function] = []
    for path in files:
        with open(path, "r", encoding="utf-8", errors="replace") as handle:
            raw = handle.read()
        text = blank_comments_and_strings(raw)
        rel = os.path.relpath(path, REPO_ROOT).replace("\\", "/")

        classes = class_ranges(text)

        pos = 0
        while True:
            match = DEFINITION_RE.search(text, pos)
            if match is None:
                break
            name = match.group("name")
            brace = match.end() - 1
            plain = name.split("::")[-1]
            if plain in NOT_A_CALL:
                pos = match.end()
                continue
            if "::" not in name:
                # A member defined inside its class body -- most of AudioEngine.h --
                # is written as a bare name. Without this it is indexed only under
                # `process` or `prepare`, and a root named `Class::method` is never
                # found at all.
                owner = enclosing_class(classes, match.start())
                if owner is not None:
                    name = f"{owner}::{plain}"
            body, after = match_body(text, brace)
            functions.append(Function(
                name=name,
                plain=plain,
                path=rel,
                start_line=text.count("\n", 0, match.start()) + 1,
                body=body,
                body_offset=brace + 1,
                file_text=text,
            ))
            # Continue INSIDE the body as well, so a lambda or a nested class
            # method is not skipped -- but the enclosing function keeps the body,
            # so a violation inside a lambda is still reported against it.
            pos = match.end()
    return functions


def build_index(functions: list[Function]) -> dict[str, list[Function]]:
    index: dict[str, list[Function]] = {}
    for function in functions:
        index.setdefault(function.plain, []).append(function)
        index.setdefault(function.name, []).append(function)
    return index


# A member call -- `line.process(...)`, `writer->write(...)` -- is a call. Excluding
# those was the first version of this check, and it saw 59 functions where the
# engine has hundreds: a detector blind to most of what it is pointed at.
CALL_RE = re.compile(r"(?<![\w])(?:[A-Za-z_]\w*\s*::\s*)*(?P<name>[A-Za-z_]\w*)\s*\(")


def reachable_from(roots: list[str], index: dict[str, list[Function]]) -> tuple[list[Function], dict[str, str]]:
    """Breadth-first walk of the call graph. Returns every function a root can
    reach, roots included, and the caller each one was first reached through -- so
    the tool can show the chain rather than asserting reachability and expecting
    to be believed. A name with several definitions contributes all of them."""
    seen: dict[str, Function] = {}
    came_from: dict[str, str] = {}
    queue: list[Function] = []
    for root in roots:
        for function in index.get(root, []):
            if function.key not in seen:
                seen[function.key] = function
                queue.append(function)
    if not queue:
        return [], {}

    head = 0
    while head < len(queue):
        current = queue[head]
        head += 1
        for call in CALL_RE.finditer(current.body):
            name = call.group("name")
            if name in NOT_A_CALL:
                continue
            for callee in index.get(name, []):
                if callee.key not in seen:
                    seen[callee.key] = callee
                    came_from[callee.key] = current.key
                    queue.append(callee)
    return list(seen.values()), came_from


@dataclass
class Violation:
    path: str
    line: int
    kind: str
    function: str
    text: str
    chain: str = ""


def chain_to(function: Function, came_from: dict[str, str], by_key: dict[str, Function]) -> str:
    """The call chain the walk first reached this function by, root first. Printed
    beside every violation: a reachability claim nobody can check is the kind of
    claim this project has been burned by."""
    names = [function.name]
    key = function.key
    guard = 0
    while key in came_from and guard < 64:
        key = came_from[key]
        caller = by_key.get(key)
        if caller is None:
            break
        names.append(caller.name)
        guard += 1
    return " -> ".join(reversed(names))


def scan(functions: list[Function], came_from: dict[str, str] | None = None) -> list[Violation]:
    violations: list[Violation] = []
    by_key = {f.key: f for f in functions}
    came_from = came_from or {}
    for function in functions:
        for kind, pattern in FORBIDDEN:
            for hit in pattern.finditer(function.body):
                absolute = function.body_offset + hit.start()
                line = function.file_text.count("\n", 0, absolute) + 1
                line_start = function.file_text.rfind("\n", 0, absolute) + 1
                line_end = function.file_text.find("\n", absolute)
                snippet = function.file_text[line_start:line_end if line_end != -1 else None]
                violations.append(Violation(
                    path=function.path,
                    line=line,
                    kind=kind,
                    function=function.name,
                    text=snippet.strip(),
                    chain=chain_to(function, came_from, by_key),
                ))
    violations.sort(key=lambda v: (v.path, v.line, v.kind))
    deduped: list[Violation] = []
    for violation in violations:
        if deduped and (deduped[-1].path, deduped[-1].line, deduped[-1].kind) == (violation.path, violation.line, violation.kind):
            continue
        deduped.append(violation)
    return deduped


@dataclass
class AllowEntry:
    function: str
    kind: str
    reason: str


def load_allowlist(path: str) -> list[AllowEntry]:
    """Reads `function | class | reason` lines. A line missing its reason is an
    error: an allowlist that does not say WHY is a switched-off check wearing a
    check's name."""
    full = path if os.path.isabs(path) else os.path.join(REPO_ROOT, path)
    if not os.path.exists(full):
        print(f"check_rt_callgraph: allowlist not found: {path}", file=sys.stderr)
        sys.exit(2)

    entries: list[AllowEntry] = []
    with open(full, "r", encoding="utf-8") as handle:
        for number, raw in enumerate(handle, start=1):
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            parts = [part.strip() for part in line.split("|")]
            if len(parts) != 3 or not all(parts):
                print(f"{path}:{number}: malformed allowlist entry -- expected "
                      f"'function | class | reason', and every field must be filled in.",
                      file=sys.stderr)
                sys.exit(1)
            entries.append(AllowEntry(function=parts[0], kind=parts[1], reason=parts[2]))
    return entries


def is_allowed(violation: Violation, entries: list[AllowEntry]) -> AllowEntry | None:
    for entry in entries:
        if entry.kind not in (violation.kind, "*"):
            continue
        if entry.function == violation.function or entry.function == violation.function.split("::")[-1]:
            return entry
    return None


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--source", action="append", default=None,
                        help="file or directory to read (repeatable). Default: " + ", ".join(DEFAULT_SOURCES))
    parser.add_argument("--root", action="append", default=None,
                        help="qualified function to walk out from (repeatable). Default: " + ", ".join(DEFAULT_ROOTS))
    parser.add_argument("--allowlist", default=DEFAULT_ALLOWLIST, help="reviewed exceptions, with a reason each")
    parser.add_argument("--no-allowlist", action="store_true", help="consult no allowlist at all")
    parser.add_argument("--list-reachable", action="store_true", help="print the reachable function list and stop")
    args = parser.parse_args()

    sources = args.source or DEFAULT_SOURCES
    roots = args.root or DEFAULT_ROOTS

    functions = parse_functions(collect_files(sources))
    index = build_index(functions)
    reachable, came_from = reachable_from(roots, index)

    if not reachable:
        print(f"check_rt_callgraph: none of the roots were found: {', '.join(roots)}", file=sys.stderr)
        print("A check that finds no root reports a clean tree and means nothing.", file=sys.stderr)
        return 2

    if args.list_reachable:
        for function in sorted(reachable, key=lambda f: (f.path, f.start_line)):
            print(f"{function.path}:{function.start_line}: {function.name}")
        print(f"{len(reachable)} function(s) reachable from {', '.join(roots)}")
        return 0

    entries = [] if args.no_allowlist else load_allowlist(args.allowlist)
    violations = scan(reachable, came_from)

    refused: list[Violation] = []
    allowed = 0
    for violation in violations:
        entry = is_allowed(violation, entries)
        if entry is None:
            refused.append(violation)
        else:
            allowed += 1

    print(f"check_rt_callgraph: {len(reachable)} function(s) reachable from {', '.join(roots)}; "
          f"{len(violations)} forbidden construct(s) found, {allowed} allowed by review.")

    if refused:
        print()
        for violation in refused:
            print(f"{violation.path}:{violation.line}: {violation.kind} in {violation.function}")
            print(f"    {violation.text}")
            print(f"    reached by: {violation.chain}")
        print()
        print(f"REFUSED: {len(refused)} construct(s) reachable from the audio thread are not "
              f"on the reviewed allowlist.")
        print("On the audio thread: do not allocate, do not take a lock, do not touch the filesystem.")
        return 1

    print("Clean: nothing reachable from the audio thread allocates, locks or touches a file, "
          "except the reviewed exceptions in " + (args.allowlist if not args.no_allowlist else "(none)") + ".")
    return 0


if __name__ == "__main__":
    sys.exit(main())
