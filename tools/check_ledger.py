#!/usr/bin/env python3
"""
check_ledger.py -- R26 sitting 1, rule 6. The ledger of round-28 assertions is
read by a machine, not taken on trust.

WHY THIS EXISTS
---------------
Round 28 traced 38 named assertions across six milestones and found 34 of them
could not pass against the code in the tree -- while their runway cells carried
precise passing-assertion counts. R19 sitting 3 had been asked for a closing
ledger and produced one sentence: "All round-27 audit findings closed by name
across R18, F28, F29, F30, F31, and R19." It names zero findings.

So the ledger at docs/superpowers/specs/ledger/round-28-assertions.md is a table
with one row per assertion, and this script refuses it unless:

  1. it holds EXACTLY the expected number of rows (38, from the review);
  2. every row carries a disposition, and it is one of two words --
     `built` or `struck`. "Adjusted", "rewritten", "clarified" and
     "superseded" are the forbidden move wearing a word;
  3. a `built` row names the milestone that closed it, and RUNWAY.md marks
     that milestone complete;
  4. a `struck` row carries a written reason;
  5. the assertion each row names still exists in its file, VERBATIM. The one
     move this milestone forbids is editing an assertion to match the code,
     and that edit is invisible in a diff summary -- so the ledger carries the
     assertion's text and this check greps for it. A row whose text is gone
     is reported as "edited or deleted", which is the finding, not a nuisance.

HOW THE PIECES FIT
------------------
parse_ledger() turns the markdown table into rows. runway_status() reads
RUNWAY.md once into {milestone id: status cell}. check_rows() applies rules
2-5 to each row and returns a list of refusals, each naming the row and the
rule. main() prints them and exits 1 on any, 0 on none, 2 if a file it needs
is missing (a check that cannot find its input must not say yes).

USAGE
-----
    python tools/check_ledger.py                       # the real ledger
    python tools/check_ledger.py --ledger FIXTURE --expect-rows 2
"""

import argparse
import os
import re
import sys
from dataclasses import dataclass

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_LEDGER = "docs/superpowers/specs/ledger/round-28-assertions.md"
DEFAULT_RUNWAY = "RUNWAY.md"

# The review counted 38. That number is the requirement, not a reading of the
# ledger -- a ledger with 37 rows has lost one, and a check that counted the
# ledger's own rows to decide how many rows it should have would never notice.
EXPECTED_ROWS = 38

# The two permitted dispositions, and no third.
PERMITTED = ("built", "struck")

# What "marked complete" means in a RUNWAY.md status cell: one of these words,
# and none of the words that take completion away. PARTIAL is matched as a
# whole word so that "PARTIALLY COUNTERSIGNED" (R13, built) is not caught by
# it while "PARTIAL (round 28)" (F42, not built) is.
#
# A commit hash is deliberately NOT required here. R23's row carries none on
# purpose (its hashes live in its notes, to keep check_landed's manifest rule
# off a row that was partial at the time), and whether a claimed commit is real
# and reachable is check_landed.py's question. This check asks only: does the
# runway say the milestone that closed this row is built?
COMPLETE_WORDS = ("BUILT", "COUNTERSIGNED", "COMPLETED", "SHIPPED", "✅")
INCOMPLETE_RE = re.compile(r"\bSTRUCK\b|\bNOT STARTED\b|\bFABRICATED\b|\bWITHHELD\b|\bPARTIAL\b")
MILESTONE_ID_RE = re.compile(r"\b([A-Z]{1,4}\d+[A-Za-z]?(?:-\d+)?|GATE\s*\d+)\b")

# One ledger row: the six columns of the table, in order.
LEDGER_COLUMNS = 6


@dataclass
class Row:
    number: str
    location: str      # tests/unit/file.cpp:LINE
    milestone: str     # e.g. "F33 s1"
    asserts: str       # the assertion's text, verbatim
    disposition: str   # built | struck | (blank)
    closed_by: str     # milestone for built; reason for struck


def split_cells(line: str) -> list[str]:
    """Split one markdown table line on pipes that are not escaped as `\\|`.

    Why: assertion text can contain `||`, so a plain split would shred it."""
    cells = re.split(r"(?<!\\)\|", line.strip())
    # The line starts with a pipe, so the first piece is empty; it usually ends
    # with one too, but a row written without the trailing pipe is still a row.
    if cells and cells[0].strip() == "":
        cells = cells[1:]
    if cells and cells[-1].strip() == "":
        cells = cells[:-1]
    return [c.replace("\\|", "|").strip() for c in cells]


def is_separator(cells: list[str]) -> bool:
    """True for the `|---|---|` line under a table header."""
    return all(re.fullmatch(r":?-{3,}:?", c) for c in cells if c) and any(cells)


def parse_ledger(text: str) -> list[Row]:
    """Return every data row of the ledger's table.

    A row is a table line whose first cell is a number. The header, the
    separator, and any prose are skipped -- prose is precisely what this
    ledger format exists to make insufficient."""
    rows = []
    for line in text.splitlines():
        if not line.lstrip().startswith("|"):
            continue
        cells = split_cells(line)
        if is_separator(cells) or not cells or not cells[0].isdigit():
            continue
        cells += [""] * (LEDGER_COLUMNS - len(cells))
        rows.append(Row(*cells[:LEDGER_COLUMNS]))
    return rows


def milestone_id(name_cell: str) -> str | None:
    """Pull the id ("R22", "F33c", "GATE 17") out of a runway milestone cell."""
    clean = re.sub(r"[*`~]", "", name_cell)
    match = MILESTONE_ID_RE.search(clean)
    return match.group(1).replace(" ", "").upper() if match else None


def runway_status(text: str) -> dict[str, tuple[str, bool]]:
    """Map every runway milestone id to (status cell, is_complete).

    A struck-through row (`~~name~~`) is never complete, whatever its cell
    says, because the strike-through IS the project's verdict on it."""
    statuses = {}
    for line in text.splitlines():
        if not line.startswith("|"):
            continue
        cells = split_cells(line)
        if len(cells) < 4 or not cells[0].isdigit():
            continue
        struck_through = cells[1].startswith("~~")
        ident = milestone_id(cells[1])
        if ident:
            statuses[ident] = (cells[3], not struck_through and is_complete(cells[3]))
    return statuses


def is_complete(status_cell: str) -> bool:
    """Decide whether a runway status cell marks its milestone complete."""
    upper = status_cell.upper()
    if INCOMPLETE_RE.search(upper):
        return False
    return any(word in upper for word in COMPLETE_WORDS)


def normalise(code: str) -> str:
    """Collapse whitespace so a re-indented assertion still matches."""
    return re.sub(r"\s+", " ", code.strip("` ")).strip()


def assertion_present(row: Row, root: str) -> str | None:
    """Rule 5: the assertion's text must still be in its file, verbatim.

    Returns None when it is, else the refusal. Line numbers drift when a file
    is edited above the assertion, so the TEXT is what is checked; the line is
    reported so a reader can find it."""
    path = row.location.rsplit(":", 1)[0]
    full = os.path.join(root, path)
    if not os.path.isfile(full):
        return f"names a proof file that does not exist: {path}"
    try:
        with open(full, encoding="utf-8", errors="replace") as handle:
            source = normalise(handle.read())
    except OSError as error:
        return f"proof file could not be read: {path} ({error})"
    if normalise(row.asserts) not in source:
        return (f"the assertion `{row.asserts}` no longer appears in {path}: "
                f"it was edited or deleted. A failing assertion is closed by building "
                f"the thing it asserts or struck in this ledger; it is never edited to "
                f"match the code")
    return None


def check_disposition(row: Row, statuses: dict) -> str | None:
    """Rules 2-4: a permitted word, and what that word requires."""
    word = row.disposition.strip("*` ").lower()
    if not word:
        return "has no disposition. An open row is an open finding"
    if word not in PERMITTED:
        return (f"'{row.disposition}' is not a disposition. The permitted words are "
                f"'built' and 'struck'; there is no third column")
    if word == "built":
        return check_built(row, statuses)
    if not row.closed_by.strip():
        return "is struck with no reason. A strike without a reason is a deletion"
    return None


def check_built(row: Row, statuses: dict) -> str | None:
    """A built row names a milestone, and RUNWAY.md marks it complete."""
    ident = milestone_id(row.closed_by)
    if not ident:
        return f"is built but names no closing milestone in '{row.closed_by}'"
    if ident not in statuses:
        return f"is built by {ident}, which is not a row in RUNWAY.md"
    status, complete = statuses[ident]
    if not complete:
        head = re.sub(r"\s+", " ", status)[:70]
        return (f"is built by {ident}, which RUNWAY.md does not mark complete "
                f"(its status reads: {head}...)")
    return None


def check_rows(rows: list[Row], statuses: dict, root: str) -> list[str]:
    """Apply every per-row rule; return one refusal line per defect."""
    refusals = []
    for row in rows:
        label = f"row {row.number} ({row.location})"
        problem = check_disposition(row, statuses)
        if problem:
            refusals.append(f"{label} {problem}.")
        missing = assertion_present(row, root)
        if missing:
            refusals.append(f"{label} {missing}.")
    return refusals


def check_count(rows: list[Row], expected: int) -> list[str]:
    """Rule 1: exactly the expected number of rows, and say what is missing."""
    if len(rows) == expected:
        return []
    missing = expected - len(rows)
    if missing > 0:
        return [f"{len(rows)} of {expected} rows present; {missing} missing. "
                f"A sentence that says the findings were closed is not a row per finding."]
    return [f"{len(rows)} rows present; {expected} expected. The review counted "
            f"{expected} and a ledger cannot grow findings the review did not name."]


def read_text(path: str) -> str:
    """Read a file the check depends on; a missing input is a loud exit 2."""
    try:
        with open(path, encoding="utf-8", errors="replace") as handle:
            return handle.read()
    except OSError as error:
        print(f"check_ledger: cannot read {path}: {error}")
        sys.exit(2)


def parse_args(argv: list[str]) -> argparse.Namespace:
    """The command line: which ledger, which runway, how many rows."""
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--ledger", default=DEFAULT_LEDGER, help="ledger markdown file")
    parser.add_argument("--runway", default=DEFAULT_RUNWAY, help="RUNWAY.md to read status from")
    parser.add_argument("--expect-rows", type=int, default=EXPECTED_ROWS,
                        help=f"rows the ledger must hold (default {EXPECTED_ROWS}, from round 28)")
    parser.add_argument("--root", default=REPO_ROOT,
                        help="directory proof-file paths are relative to")
    return parser.parse_args(argv)


def main(argv: list[str]) -> int:
    """Run every rule and print the verdict. Exit 0 accepted, 1 refused."""
    args = parse_args(argv)
    # preflight reads this through a Windows console pipe whose code page cannot
    # carry the runway's own status glyphs; a crash while printing a refusal
    # would turn a refusal into a traceback.
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    ledger_path = os.path.join(args.root, args.ledger)
    runway_path = os.path.join(args.root, args.runway)
    rows = parse_ledger(read_text(ledger_path))
    statuses = runway_status(read_text(runway_path))

    refusals = check_count(rows, args.expect_rows) + check_rows(rows, statuses, args.root)
    if refusals:
        print(f"check_ledger: REFUSED {args.ledger} -- {len(refusals)} problem(s):")
        for line in refusals:
            print(f"  - {line}")
        return 1
    built = sum(1 for r in rows if r.disposition.strip("*` ").lower() == "built")
    print(f"check_ledger: ACCEPTED {args.ledger}: {len(rows)} rows, every one built or "
          f"struck ({built} built, {len(rows) - built} struck), every assertion still "
          f"in its file verbatim.")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
