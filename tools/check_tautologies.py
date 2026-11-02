#!/usr/bin/env python3
"""
check_tautologies.py -- R26 sitting 2. The tautology sweep, done by shape.

WHY THIS EXISTS
---------------
R19 sitting 2's sweep looked for two hardcoded strings -- the two tautologies
round 27 happened to name -- and asserted their count was zero. It detected the
examples, not the shape, and it excluded itself. Round 28 then found seven
assertions in the suite that pass for reasons unrelated to what they claim.

This script reads every test file and reports the SHAPES an unfailable
assertion takes. Seven shapes, from the R26 spec, section 2, rule 1:

  literal-comparison        a comparison with no variable in it at all
  struct-default            REQUIRE on a field no production code assigns
  nonnegative-by-construction  `x >= 0` on a size(), a count, an unsigned
  guarded-assertion         an assertion inside an `if` with no failing else,
                            so a false condition skips it and the test passes
  self-supplied-value       the expected value was invented by the test and
                            either handed to the function beside the literal
                            it was proved equal to, or never handed to any
                            function and then compared against the output
  reimplemented-logic       the test computes the production branch inline and
                            asserts on its own result
  double-negation           REQUIRE_FALSE(x == false): asserting nothing
                            happened, under a title saying something did

Every detector is structural (it reads code with comments and string
literals blanked, so a shape named inside a string does not trip it), and
every one is approximate in the direction of over-reporting: a reader can
strike a finding with a reason in the allowlist, a shape the sweep cannot
see cannot be struck by anyone.

HOW THE PIECES FIT
------------------
load_test() blanks comments and strings (preserving offsets, so the raw text
can still be read for names). find_assertions() lists every REQUIRE / CHECK
with its line and expression. Each shape_*() function takes a TestFile and
returns Findings. main() runs them over every file, prints one line per
finding, applies the allowlist, and exits 1 on any finding not allowed.

USAGE
-----
    python tools/check_tautologies.py                # tests/unit against src/
    python tools/check_tautologies.py --tests tests/fixtures/tautologies/red \\
                                      --src tests/fixtures/tautologies/src
"""

import argparse
import glob
import os
import re
import sys
from dataclasses import dataclass, field

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_TESTS = "tests/unit"
DEFAULT_SRC = "src"
DEFAULT_ALLOWLIST = "tools/tautology_allowlist.txt"
# The project deserialiser writes every field; a test that never loads a
# project never runs it. Files matching this are not counted as writers.
DEFAULT_DESERIALISER = "ShadowState"

ASSERT_MACROS = ("REQUIRE_FALSE", "CHECK_FALSE", "REQUIRE", "CHECK")
FAILING_MACROS = re.compile(r"\bFAIL\s*\(|\b(?:REQUIRE|CHECK)\s*\(\s*false\s*\)")
ASSERT_RE = re.compile(r"\b(REQUIRE_FALSE|CHECK_FALSE|REQUIRE|CHECK)\s*\(")
TITLE_RE = re.compile(r"\b(TEST_CASE|SECTION)\s*\(\s*\"((?:[^\"\\]|\\.)*)\"")
NUMBER = r"[0-9]+(?:\.[0-9]*)?(?:[eE][-+]?[0-9]+)?[fFuUlL]*"
IDENT = r"[A-Za-z_]\w*"
KEYWORDS = {"for", "if", "while", "switch", "sizeof", "return", "catch", "INFO",
            "SECTION", "TEST_CASE", "static_cast", "REQUIRE", "CHECK",
            "REQUIRE_FALSE", "CHECK_FALSE", "REQUIRE_THAT", "Approx"}


@dataclass
class Assertion:
    line: int
    macro: str
    expr: str
    start: int   # offset of the macro in the file
    end: int     # offset just past the closing paren


@dataclass
class TestFile:
    path: str
    raw: str
    code: str    # comments and string contents blanked, same length as raw
    assertions: list = field(default_factory=list)

    def line_of(self, offset: int) -> int:
        return self.raw.count("\n", 0, offset) + 1

    def title_at(self, offset: int) -> str:
        """The nearest TEST_CASE or SECTION title above an offset."""
        best = ""
        for match in TITLE_RE.finditer(self.raw):
            if match.start() > offset:
                break
            best = match.group(2)
        return best


@dataclass
class Finding:
    shape: str
    path: str
    line: int
    detail: str
    allowed: str = ""

    def location(self) -> str:
        return f"{self.path}:{self.line}"


# --- reading -----------------------------------------------------------------

def blank(text: str) -> str:
    """Replace comment bodies and string contents with spaces, same length.

    Why same length: offsets into the blanked text stay valid in the raw text,
    so a finding can quote the real title beside a structural match."""
    out = []
    i, n = 0, len(text)
    while i < n:
        two = text[i:i + 2]
        if two == "//":
            j = text.find("\n", i)
            j = n if j < 0 else j
            out.append(" " * (j - i)); i = j
        elif two == "/*":
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append(re.sub(r"[^\n]", " ", text[i:j])); i = j
        elif text[i] == "#" and (i == 0 or text[i - 1] == "\n" or text[:i].rstrip(" \t").endswith("\n")):
            # A preprocessor line is not code: `#if defined(_WIN32)` is not an if.
            j = text.find("\n", i)
            j = n if j < 0 else j
            out.append(" " * (j - i)); i = j
        elif text[i] in "\"'":
            j = skip_literal(text, i)
            out.append(text[i] + re.sub(r"[^\n]", " ", text[i + 1:j - 1]) + text[j - 1]); i = j
        else:
            out.append(text[i]); i += 1
    return "".join(out)


RAW_STRING_RE = re.compile(r'R"([^()\s\\]{0,16})\(')


def skip_literal(text: str, i: int) -> int:
    """Return the offset just past the string or char literal starting at i.

    A raw string `R"delim( ... )delim"` may contain quotes; stopping at the
    first one blanked whole stretches of CommandVocabulary.h, which is full of
    raw JSON."""
    raw = RAW_STRING_RE.match(text, i - 1) if i > 0 and text[i - 1] == "R" else None
    if raw:
        close = text.find(")" + raw.group(1) + '"', raw.end())
        return len(text) if close < 0 else close + len(raw.group(1)) + 2
    quote = text[i]
    j = i + 1
    while j < len(text) and text[j] != quote:
        j += 2 if text[j] == "\\" else 1
    return min(j + 1, len(text))


def balanced(text: str, open_at: int) -> int:
    """Offset just past the bracket that closes the one at open_at."""
    pairs = {"(": ")", "{": "}", "[": "]"}
    close = pairs[text[open_at]]
    depth = 0
    for j in range(open_at, len(text)):
        if text[j] == text[open_at]:
            depth += 1
        elif text[j] == close:
            depth -= 1
            if depth == 0:
                return j + 1
    return len(text)


def find_assertions(tf: TestFile) -> list[Assertion]:
    """Every REQUIRE/CHECK macro in the file with its balanced expression."""
    found = []
    for match in ASSERT_RE.finditer(tf.code):
        open_at = match.end() - 1
        end = balanced(tf.code, open_at)
        expr = tf.code[open_at + 1:end - 1].strip()
        found.append(Assertion(tf.line_of(match.start()), match.group(1), expr, match.start(), end))
    return found


def load_test(path: str) -> TestFile:
    """Read one test file; a file that cannot be read is a loud stop."""
    try:
        with open(path, encoding="utf-8", errors="replace") as handle:
            raw = handle.read()
    except OSError as error:
        print(f"check_tautologies: cannot read {path}: {error}")
        sys.exit(2)
    tf = TestFile(path=path, raw=raw, code=blank(raw))
    tf.assertions = find_assertions(tf)
    return tf


def load_source(root: str) -> str:
    """All production code under root, blanked and concatenated."""
    chunks = []
    for path in sorted(glob.glob(os.path.join(root, "**", "*"), recursive=True)):
        if path.endswith((".h", ".hpp", ".cpp", ".cc")):
            with open(path, encoding="utf-8", errors="replace") as handle:
                chunks.append((path, blank(handle.read())))
    return chunks


# --- the seven shapes ----------------------------------------------------------

def shape_literal_comparison(tf: TestFile, _src) -> list[Finding]:
    """A comparison whose two sides contain no variable at all."""
    strip = re.compile(rf"static_cast<[^>]*>|std::(?:min|max|abs)|\b(?:true|false|nullptr)\b"
                       rf"|{NUMBER}|\"[^\"]*\"|'[^']*'|[()\s,+\-*/%<>=!&|]")
    findings = []
    for a in tf.assertions:
        if not re.search(r"==|!=|<=|>=|<|>", a.expr):
            continue
        if strip.sub("", a.expr) == "":
            findings.append(Finding("literal-comparison", tf.path, a.line,
                                    f"`{a.expr}` compares literals to literals; no variable can change it"))
    return findings


def shape_struct_default(tf: TestFile, src, deserialiser=DEFAULT_DESERIALISER) -> list[Finding]:
    """REQUIRE(obj.field == literal) where no code the test exercises writes field.

    "Exercises" is approximated statically: every production writer of the
    field sits inside a class (or `Class::method`) the test file never names.
    Writers in the deserialiser do not count unless the test loads a project,
    and a test that writes the field itself is a round-trip, not this shape."""
    member = re.compile(rf"^(?:{IDENT}(?:\.|->|\[[^\]]*\]))+({IDENT})\s*(?:==|!=)\s*"
                        rf"(?:{NUMBER}|\"[^\"]*\"|true|false)\s*$")
    loads = re.search(r"LoadProjectCommand|deserializeProject|parseProject", tf.code)
    findings = []
    for a in tf.assertions:
        match = member.match(a.expr)
        if not match:
            continue
        name = match.group(1)
        writer = writer_pattern(name)
        if writer.search(tf.code):
            continue
        owners = set()
        for path, code in src:
            if deserialiser in path and not loads:
                continue
            owners |= {owner for m in writer.finditer(code) for owner in owners_of(code, m.start())}
        reached = [o for o in owners if re.search(rf"\b{o}\b", tf.code)]
        if not reached:
            where = ", ".join(sorted(owners)) or "nothing in production"
            findings.append(Finding("struct-default", tf.path, a.line,
                                    f"`{name}` is written only by {where}, none of which this test names; "
                                    f"the assertion holds on the field's declared default"))
    return findings


def writer_pattern(name: str) -> re.Pattern:
    """A write is `=`, `++`, `--`, `+=`, `-=` on the member, or a constructor
    init-list entry `, name(`. Aggregate initialisation names no field and
    cannot be seen; that is the over-reporting direction, by design."""
    return re.compile(rf"(?:\.|->)\s*{name}\s*(?:=(?!=)|\+\+|--|\+=|-=)|^\s*{name}\s*(?:=(?!=)|\+\+|--|\+=|-=)"
                      rf"|\+\+\s*{name}\b|[:,]\s*{name}\s*\(", re.MULTILINE)


CLASS_RE = re.compile(rf"\b(?:class|struct)\s+({IDENT})\b[^;{{]*\{{")
FUNCTION_RE = re.compile(rf"\b(?:({IDENT})::)?({IDENT})\s*\([^;{{}}()]*\)\s*(?:const\s*)?(?:noexcept\s*)?(?:override\s*)?\{{")


def owners_of(code: str, offset: int) -> set[str]:
    """What a test would have to name to run the write at offset.

    The classes whose bodies enclose it; for an out-of-line `Class::method`,
    the class; for a free function, the function's own name. A method's name
    is never an owner on its own -- `execute` names every command at once."""
    owners = {m.group(1) for m in CLASS_RE.finditer(code, 0, offset)
              if enclosing_body(code, m) and offset < enclosing_body(code, m)}
    for m in FUNCTION_RE.finditer(code, 0, offset):
        end = enclosing_body(code, m)
        if end is None or offset >= end:
            continue
        if m.group(1):
            owners.add(m.group(1))
        elif not owners:
            owners.add(m.group(2))
    return owners


def enclosing_body(code: str, m: re.Match) -> int | None:
    """Offset past the `{...}` body that a class or function match opens."""
    open_at = code.find("{", m.start(), m.end())
    return None if open_at < 0 else balanced(code, open_at)


def shape_nonnegative(tf: TestFile, _src) -> list[Finding]:
    """`x >= 0` where x cannot be negative: a size, a count, an unsigned."""
    forms = [re.compile(r"^(.+?)\s*>=\s*0[uUlL]*$"), re.compile(r"^0[uUlL]*\s*<=\s*(.+)$")]
    unsigned_decl = re.compile(rf"\b(?:size_t|std::size_t|unsigned(?:\s+\w+)?|u?int\d+_t|juce::uint\d+)\s+({IDENT})\b")
    unsigned_names = set(unsigned_decl.findall(tf.code))
    findings = []
    for a in tf.assertions:
        operand = next((m.group(1).strip() for f in forms if (m := f.match(a.expr))), None)
        if operand is None:
            continue
        by_call = re.search(r"\.(?:size|length|count|getNumChildren)\s*\(\s*\)$", operand)
        by_type = re.fullmatch(IDENT, operand) and operand in unsigned_names
        if by_call or by_type:
            findings.append(Finding("nonnegative-by-construction", tf.path, a.line,
                                    f"`{a.expr}` cannot fail: the left side is non-negative by its type"))
    return findings


def branch_end(code: str, pos: int) -> int:
    """Offset past the statement or block that starts at pos (after `if (...)`)."""
    while pos < len(code) and code[pos].isspace():
        pos += 1
    if pos < len(code) and code[pos] == "{":
        return balanced(code, pos)
    semi = code.find(";", pos)
    return len(code) if semi < 0 else semi + 1


def else_end(code: str, pos: int) -> int | None:
    """If an else follows pos, the offset past the whole else chain; else None."""
    j = pos
    while j < len(code) and code[j].isspace():
        j += 1
    if not code.startswith("else", j):
        return None
    j += 4
    k = j
    while k < len(code) and code[k].isspace():
        k += 1
    if code.startswith("if", k) and re.match(r"if\s*\(", code[k:]):
        cond_end = balanced(code, code.index("(", k))
        then_end = branch_end(code, cond_end)
        chained = else_end(code, then_end)
        return chained if chained is not None else then_end
    return branch_end(code, j)


def shape_guarded(tf: TestFile, _src) -> list[Finding]:
    """An assertion inside `if (...)` with no else branch that can fail.

    When the condition is false the assertion never runs and the test passes.
    A then-branch made only of FAIL / REQUIRE(false) is the opposite pattern
    -- a guard that fails -- and is not reported."""
    findings = []
    for match in re.finditer(r"\bif\s*\(", tf.code):
        cond_end = balanced(tf.code, match.end() - 1)
        then_end = branch_end(tf.code, cond_end)
        body = tf.code[cond_end:then_end]
        inside = [a for a in tf.assertions if cond_end <= a.start < then_end]
        if not inside or all(FAILING_MACROS.match(tf.code[a.start:a.end]) for a in inside):
            continue
        after = else_end(tf.code, then_end)
        if after is not None and (ASSERT_RE.search(tf.code[then_end:after]) or FAILING_MACROS.search(tf.code[then_end:after])):
            continue
        cond = re.sub(r"\s+", " ", tf.raw[match.end():cond_end - 1]).strip()
        lines = ", ".join(str(a.line) for a in inside)
        findings.append(Finding("guarded-assertion", tf.path, tf.line_of(match.start()),
                                f"`if ({cond})` guards the assertion(s) at line {lines} with no else "
                                f"that fails; when the condition is false they never run and the test passes"))
    return findings


def literal_value(text: str):
    """A comparable value for a numeric literal, else the text itself."""
    try:
        return float(re.sub(r"[fFuUlL]+$", "", text))
    except ValueError:
        return text


def shape_self_supplied(tf: TestFile, _src) -> list[Finding]:
    """The expected value came from the test, not from the code under test."""
    return handed_in_beside_its_twin(tf) + invented_and_never_handed_over(tf)


def handed_in_beside_its_twin(tf: TestFile) -> list[Finding]:
    """A call receives an identifier the test proved equal to a literal, and
    that same literal, so the function is comparing two values the test made
    equal. (`evaluateLoopMatch("C", 90.0, ..., targetBpmAt10, ...)` after
    `REQUIRE(targetBpmAt10 == 90.0)`.)"""
    # Only a value the test ASSERTED equal counts as proved: `int i = 0;` in a
    # for-header is initialisation, not a claim, and it is everywhere.
    proved = re.compile(rf"\b(?:REQUIRE|CHECK)\s*\(\s*({IDENT})\s*==\s*({NUMBER})\s*\)")
    call = re.compile(rf"\b({IDENT})\s*\(([^;{{}}]*)\)\s*;")
    findings = []
    for m in call.finditer(tf.code):
        if m.group(1) in KEYWORDS:
            continue
        args = [x.strip() for x in m.group(2).split(",")]
        literals = {literal_value(x) for x in args if re.fullmatch(NUMBER, x)}
        for ident in (x for x in args if re.fullmatch(IDENT, x)):
            for p in proved.finditer(tf.code, 0, m.start()):
                name, shown = p.group(1), p.group(2)
                if name == ident and literal_value(shown) in literals:
                    findings.append(Finding("self-supplied-value", tf.path, tf.line_of(m.start()),
                                            f"`{ident}` was asserted equal to {shown} at line "
                                            f"{tf.line_of(p.start())} and handed to `{m.group(1)}` beside that "
                                            f"same literal; the function is comparing two values the test supplied"))
                    break
    return findings


def invented_and_never_handed_over(tf: TestFile) -> list[Finding]:
    """A container of literals the test invents, never passes to anything,
    and then compares against the code's output."""
    invented = re.compile(rf"\b(?:std::vector|std::array)\s*<[^;=]*>\s+({IDENT})\s*(?:=\s*)?\{{[^;]*\}}\s*;")
    findings = []
    for m in invented.finditer(tf.code):
        name = m.group(1)
        rest = tf.code[m.end():]
        calls = re.finditer(rf"\b({IDENT})\s*\([^;()]*\b{name}\b", rest)
        if any(call.group(1) not in KEYWORDS for call in calls):
            continue
        compared = re.search(rf"(?:==|!=)\s*{name}\b|\b{name}\s*(?:\[[^\]]*\])?\s*(?:==|!=)", rest)
        # `REQUIRE(result == expected)` is an ordinary expected value. The shape is
        # a comparison OUTSIDE any assertion: the test computing its own verdict
        # from data the code never received.
        if compared and not any(a.start <= m.end() + compared.start() < a.end for a in tf.assertions):
            findings.append(Finding("self-supplied-value", tf.path, tf.line_of(m.start()),
                                    f"`{name}` is invented here from literals, handed to no function, and "
                                    f"compared against the output at line {tf.line_of(m.end() + compared.start())}; "
                                    f"the code under test never saw it"))
    return findings


def shape_reimplemented(tf: TestFile, _src) -> list[Finding]:
    """The test computes the production branch itself and asserts on its result."""
    return compound_expected(tf) + branch_written_subject(tf)


def compound_expected(tf: TestFile) -> list[Finding]:
    """`bool expected = a.x && !(b.y < k);` then `REQUIRE(call() == expected)`."""
    local = re.compile(rf"\b(?:const\s+)?(?:bool|auto)\s+({IDENT})\s*=\s*([^;]*(?:&&|\|\|)[^;]*);")
    findings = []
    for m in local.finditer(tf.code):
        name = m.group(1)
        if len(re.findall(rf"{IDENT}\.{IDENT}", m.group(2))) < 2:
            continue
        for a in tf.assertions:
            if a.start > m.end() and re.search(rf"\)\s*==\s*{name}\b|\b{name}\s*==\s*{IDENT}[\w.>-]*\(", a.expr):
                findings.append(Finding("reimplemented-logic", tf.path, a.line,
                                        f"the expected side `{name}` is a boolean the test computed at line "
                                        f"{tf.line_of(m.start())} from the same measurements; the assertion "
                                        f"restates the test's own formula"))
    return findings


def branch_written_subject(tf: TestFile) -> list[Finding]:
    """The asserted object was written inside the test's own if/else."""
    findings = []
    for m in re.finditer(r"\b(?:if\s*\(|else\b)", tf.code):
        start = balanced(tf.code, m.end() - 1) if m.group().startswith("if") else m.end()
        end = branch_end(tf.code, start)
        body = tf.code[start:end]
        for w in re.finditer(rf"\b({IDENT})\.(?:{IDENT}\s*=(?!=)|push_back\s*\()", body):
            subject = w.group(1)
            for a in tf.assertions:
                if a.start > end and re.match(rf"{subject}\.", a.expr):
                    findings.append(Finding("reimplemented-logic", tf.path, a.line,
                                            f"`{subject}` was written by the test's own if/else at line "
                                            f"{tf.line_of(start + w.start())}; the assertion checks what the "
                                            f"test wrote, not what production computed"))
                    break
    return dedupe(findings)


def shape_double_negation(tf: TestFile, _src) -> list[Finding]:
    """REQUIRE_FALSE(x == false) and its family: asserting that nothing happened."""
    negative_inside = re.compile(r"==\s*false\b|!=\s*true\b|^\s*!")
    findings = []
    for a in tf.assertions:
        hit = a.macro.endswith("_FALSE") and negative_inside.search(a.expr)
        hit = hit or (not a.macro.endswith("_FALSE") and re.match(r"^!\s*\(.*(?:==\s*false|!=\s*true)", a.expr))
        if hit:
            findings.append(Finding("double-negation", tf.path, a.line,
                                    f"`{a.macro}({a.expr})` asserts that nothing happened, under the title "
                                    f"\"{tf.title_at(a.start)}\""))
    return findings


SHAPES = [shape_literal_comparison, shape_struct_default, shape_nonnegative, shape_guarded,
          shape_self_supplied, shape_reimplemented, shape_double_negation]


def dedupe(findings: list[Finding]) -> list[Finding]:
    seen, out = set(), []
    for f in findings:
        key = (f.shape, f.path, f.line)
        if key not in seen:
            seen.add(key); out.append(f)
    return out


# --- allowlist and main ----------------------------------------------------------

def load_allowlist(path: str) -> list[tuple[str, str, str]]:
    """Entries `file | shape | reason`; an entry without a reason is refused."""
    if not os.path.isfile(path):
        return []
    entries = []
    with open(path, encoding="utf-8") as handle:
        for number, line in enumerate(handle, 1):
            if not line.strip() or line.lstrip().startswith("#"):
                continue
            parts = [p.strip() for p in line.split("|")]
            if len(parts) != 3 or not parts[2]:
                print(f"check_tautologies: malformed allowlist entry at {path}:{number}: "
                      f"expected `file:line | shape | reason`, and the reason is required")
                sys.exit(1)
            entries.append(tuple(parts))
    return entries


def apply_allowlist(findings: list[Finding], entries) -> None:
    for f in findings:
        for location, shape, reason in entries:
            if f.shape == shape and f.location().replace("\\", "/").endswith(location):
                f.allowed = reason


def parse_args(argv):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--tests", default=DEFAULT_TESTS, help="directory of test .cpp files")
    parser.add_argument("--src", default=DEFAULT_SRC, help="production source root, for struct-default")
    parser.add_argument("--allowlist", default=DEFAULT_ALLOWLIST)
    parser.add_argument("--no-allowlist", action="store_true")
    parser.add_argument("--root", default=REPO_ROOT)
    return parser.parse_args(argv)


def sweep(tests_dir: str, src_dir: str) -> list[Finding]:
    """Run every shape over every test file under tests_dir."""
    # A directory is swept whole; a single file is swept alone, so a fixture
    # can be exercised one forgery at a time (Rule 27: one assertion per fixture).
    if os.path.isfile(tests_dir):
        paths = [tests_dir]
    else:
        paths = sorted(glob.glob(os.path.join(tests_dir, "**", "*.cpp"), recursive=True))
    if not paths:
        print(f"check_tautologies: no test files under {tests_dir}; a sweep of nothing is not a sweep")
        sys.exit(2)
    src = load_source(src_dir)
    findings = []
    for path in paths:
        tf = load_test(path)
        for shape in SHAPES:
            findings.extend(shape(tf, src))
    return dedupe(findings)


def main(argv) -> int:
    args = parse_args(argv)
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    findings = sweep(os.path.join(args.root, args.tests), os.path.join(args.root, args.src))
    entries = [] if args.no_allowlist else load_allowlist(os.path.join(args.root, args.allowlist))
    apply_allowlist(findings, entries)
    for f in sorted(findings, key=lambda f: (f.path, f.line)):
        rel = os.path.relpath(f.path, args.root).replace("\\", "/")
        tag = "  [allowed: " + f.allowed + "]" if f.allowed else ""
        print(f"{f.shape:28} {rel}:{f.line}  {f.detail}{tag}")
    open_count = sum(1 for f in findings if not f.allowed)
    print(f"check_tautologies: {len(findings)} finding(s) across {len(set(f.path for f in findings))} file(s); "
          f"{len(findings) - open_count} allowed by review, {open_count} open.")
    return 1 if open_count else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
