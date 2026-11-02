#!/usr/bin/env python3
"""
check_proof_files.py -- R26 sitting 3. Tests that touch the program.

WHY THIS EXISTS
---------------
Three structural facts about a proof file decide whether it can prove anything
about Tocco, and none of them was checked by a machine:

  1. A proof file must INVOKE at least one production symbol -- a function it
     calls or a class it constructs, not a header it includes.
     tests/unit/test_f30_gates.cpp invoked zero: six std::system("python ...")
     calls, and it was the whole test evidence for a milestone about C++
     reachability.
  2. No test may #include a .cpp file. tests/unit/test_r19_sitting3_residue.cpp
     pulled all of agent/McpServer.cpp into the test binary; what such a test
     exercises is its own copy, not the one the program links.
  3. No test may hardcode an absolute path. Two F29 tests embedded
     C:/Users/user/... -- one fails on any other machine, the other sat
     inside `if (dir.isDirectory())` and passed vacuously everywhere else.

Rule 1 has one exemption, added by R27 sitting 3: a file in which EVERY TEST_CASE
is hidden (Catch2's "." tag prefix). Such a file never runs in a suite, so it is
nobody's proof -- it exists to be selected by name by a door fixture. It is a
property, not a filename list, so it expires the moment a tag loses its dot.

HOW THE PIECES FIT
------------------
production_symbols() reads every header under src/ (blanked of comments and
strings) and collects the names it declares: classes, structs, enums, and
functions. For each test file, invokes_production() looks for a call or a
construction of one of those names in the test's own code. cpp_includes() and
absolute_paths() are line scans of the raw text with comments blanked. main()
prints one line per refusal, naming the file (and the line, for rules 2 and
3), and exits 1 on any.

USAGE
-----
    python tools/check_proof_files.py                       # tests/unit vs src/
    python tools/check_proof_files.py --tests FIXTURE.cpp   # one file
"""

import argparse
import glob
import os
import re
import sys

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_TESTS = "tests/unit"
DEFAULT_SRC = "src"

IDENT = r"[A-Za-z_]\w*"
KEYWORDS = {"if", "for", "while", "switch", "return", "sizeof", "catch", "else", "do",
            "static_cast", "dynamic_cast", "reinterpret_cast", "const_cast", "new", "delete",
            "REQUIRE", "CHECK", "REQUIRE_FALSE", "CHECK_FALSE", "REQUIRE_THROWS", "INFO",
            "SECTION", "TEST_CASE", "FAIL", "WARN", "using", "namespace", "operator",
            "template", "typename", "class", "struct", "enum", "defined", "noexcept"}
# Too short or too generic to be evidence of anything on their own.
MIN_SYMBOL_LENGTH = 4
TYPE_DECL_RE = re.compile(rf"\b(?:class|struct|enum(?:\s+class)?)\s+({IDENT})\b\s*(?::|\{{|final)")
FUNC_DECL_RE = re.compile(rf"\b({IDENT})\s*\([^;{{}}()]*\)\s*(?:const\s*)?(?:noexcept\s*)?(?:override\s*)?(?:final\s*)?(?:=\s*0\s*)?[;{{]")
CPP_INCLUDE_RE = re.compile(r'^\s*#\s*include\s*[<"]([^>"]*\.(?:cpp|cc|cxx))[>"]', re.MULTILINE)
ABSOLUTE_PATH_RE = re.compile(r'"(?:[A-Za-z]:[\\/]|/(?:home|Users|tmp|var|etc|opt|mnt|usr|root)/)')


def blank(text: str) -> str:
    """Comments and string contents to spaces, same length (raw strings too)."""
    out, i, n = [], 0, len(text)
    while i < n:
        if text.startswith("//", i):
            j = text.find("\n", i); j = n if j < 0 else j
            out.append(" " * (j - i)); i = j
        elif text.startswith("/*", i):
            j = text.find("*/", i + 2); j = n if j < 0 else j + 2
            out.append(re.sub(r"[^\n]", " ", text[i:j])); i = j
        elif text[i] in "\"'":
            j = skip_literal(text, i)
            out.append(text[i] + re.sub(r"[^\n]", " ", text[i + 1:j - 1]) + text[j - 1]); i = j
        else:
            out.append(text[i]); i += 1
    return "".join(out)


RAW_STRING_RE = re.compile(r'R"([^()\s\\]{0,16})\(')


def skip_literal(text: str, i: int) -> int:
    """Offset just past the literal starting at i; raw strings by delimiter."""
    raw = RAW_STRING_RE.match(text, i - 1) if i > 0 and text[i - 1] == "R" else None
    if raw:
        close = text.find(")" + raw.group(1) + '"', raw.end())
        return len(text) if close < 0 else close + len(raw.group(1)) + 2
    j = i + 1
    while j < len(text) and text[j] != text[i]:
        j += 2 if text[j] == "\\" else 1
    return min(j + 1, len(text))


def blank_comments_only(text: str) -> str:
    """Comments to spaces, strings kept -- for the rules that read paths."""
    out, i, n = [], 0, len(text)
    while i < n:
        if text.startswith("//", i):
            j = text.find("\n", i); j = n if j < 0 else j
            out.append(" " * (j - i)); i = j
        elif text.startswith("/*", i):
            j = text.find("*/", i + 2); j = n if j < 0 else j + 2
            out.append(re.sub(r"[^\n]", " ", text[i:j])); i = j
        elif text[i] in "\"'":
            j = skip_literal(text, i)
            out.append(text[i:j]); i = j
        else:
            out.append(text[i]); i += 1
    return "".join(out)


def read(path: str) -> str:
    try:
        with open(path, encoding="utf-8", errors="replace") as handle:
            return handle.read()
    except OSError as error:
        print(f"check_proof_files: cannot read {path}: {error}")
        sys.exit(2)


def production_symbols(src_root: str) -> set[str]:
    """Every class, struct, enum and function name declared under src/."""
    names = set()
    for path in glob.glob(os.path.join(src_root, "**", "*"), recursive=True):
        if not path.endswith((".h", ".hpp")):
            continue
        code = blank(read(path))
        names |= set(TYPE_DECL_RE.findall(code))
        names |= set(FUNC_DECL_RE.findall(code))
    return {n for n in names if len(n) >= MIN_SYMBOL_LENGTH and n not in KEYWORDS}


def invokes_production(code: str, symbols: set[str]) -> str | None:
    """The first production symbol the test calls or constructs, else None.

    A call is `name(`; a construction is `Name var`, `Name(`, `Name{` or
    `Name<`. A name that merely appears in an #include or a comment is not
    an invocation -- those were blanked before we got here."""
    for m in re.finditer(rf"\b({IDENT})\s*(?:::\s*({IDENT})\s*)?(?=\(|\{{|<|\s+{IDENT}\b)", code):
        for name in (m.group(1), m.group(2)):
            if name in symbols and name not in KEYWORDS:
                return name
    return None


def cpp_includes(text: str) -> list[tuple[int, str]]:
    """(line, included path) for every #include of a .cpp file."""
    return [(text.count("\n", 0, m.start()) + 1, m.group(1)) for m in CPP_INCLUDE_RE.finditer(text)]


def absolute_paths(text: str) -> list[tuple[int, str]]:
    """(line, the literal's start) for every absolute path in a string."""
    hits = []
    for m in ABSOLUTE_PATH_RE.finditer(text):
        end = text.find('"', m.end())
        literal = text[m.start():end + 1 if end > 0 else m.end() + 40]
        hits.append((text.count("\n", 0, m.start()) + 1, literal))
    return hits


def every_case_is_hidden(code: str) -> bool:
    """True when the file declares at least one TEST_CASE and EVERY one is hidden.

    Rule 1 asks whether a file can prove anything about Tocco. A file whose cases
    are all hidden (Catch2's "." tag prefix) never runs in a suite, so it is not
    anybody's proof and rule 1 has nothing to say about it. R27 sitting 3's
    tests/unit/test_r27_sitting3_door_fixtures.cpp is the case this exists for: two
    cases that break on purpose so tools/run_suite.ps1's count line can be watched
    going red, plus the cases behind them that then never run.

    This is deliberately not an allowlist of filenames. The exemption is a property
    the file has to keep earning: the day someone drops the "." from a tag, that case
    starts running in every suite and rule 1 applies to the file again -- which is
    the same edit this project most wants to catch, since an unhidden crashing case
    would stop the suite finishing at all.
    """
    tags = re.findall(r'TEST_CASE\s*\([^,)]*,\s*"([^"]*)"', code)
    return bool(tags) and all(t.lstrip().startswith("[.") for t in tags)


def check_file(path: str, symbols: set[str], root: str) -> list[str]:
    """Every refusal for one test file, each naming the rule it breaks."""
    rel = os.path.relpath(path, root).replace("\\", "/")
    raw = read(path)
    problems = []
    if invokes_production(blank(raw), symbols) is None and not every_case_is_hidden(raw):
        problems.append(f"{rel}: invokes no production symbol. It includes headers or runs "
                        f"other programs, but calls nothing in src/; it cannot prove anything "
                        f"about Tocco's own code (rule 1)")
    for line, inc in cpp_includes(raw):
        problems.append(f"{rel}:{line}: includes a .cpp file ({inc}). The test exercises its own "
                        f"copy of that translation unit, not the one the program links (rule 2)")
    for line, literal in absolute_paths(blank_comments_only(raw)):
        problems.append(f"{rel}:{line}: hardcodes an absolute path {literal}. It fails, or passes "
                        f"vacuously, on any machine that is not this one; resolve from the "
                        f"repository root instead (rule 3)")
    return problems


def parse_args(argv):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--tests", default=DEFAULT_TESTS, help="a directory of test files, or one file")
    parser.add_argument("--src", default=DEFAULT_SRC, help="production source root")
    parser.add_argument("--root", default=REPO_ROOT)
    return parser.parse_args(argv)


def main(argv) -> int:
    args = parse_args(argv)
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    tests = os.path.join(args.root, args.tests)
    paths = [tests] if os.path.isfile(tests) else sorted(glob.glob(os.path.join(tests, "**", "*.cpp"), recursive=True))
    if not paths:
        print(f"check_proof_files: no test files under {args.tests}; a check of nothing is not a check")
        return 2
    symbols = production_symbols(os.path.join(args.root, args.src))
    problems = [p for path in paths for p in check_file(path, symbols, args.root)]
    for line in problems:
        print(f"  - {line}")
    if problems:
        print(f"check_proof_files: REFUSED -- {len(problems)} problem(s) in {len(paths)} file(s).")
        return 1
    print(f"check_proof_files: ACCEPTED {len(paths)} file(s): every one calls something in src/ "
          f"(or declares nothing but hidden cases), includes no .cpp, and hardcodes no absolute path.")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
