#!/usr/bin/env python3
"""
check_proof.py — the mechanical half of Rule 19 (proofs must be checkable).

WHY THIS EXISTS
---------------
Four consecutive milestones (T9R, T9C, T9F, and the round-15/16 reviews of them)
were closed on proof claims that the repository itself contradicted: log paths
outside the repo, a "PASS (exit 0)" citing a log that ended EXIT: 1, a "194 test
cases passed" citing a log with no Catch2 summary in it at all, and a green claim
whose only supporting run was filtered to a single test case.

None of those needed judgement to catch. Each was a string comparison against a
file already sitting on disk. So it should not be a human's job, or a reviewer's
memory, to notice. It should be this script, run before anyone is asked to
countersign anything.

WHAT IT CHECKS
--------------
Given a milestone notes document, for every `logs/...` path it cites:

  1. The file EXISTS. A cited log that is not in the repo is not a proof.
  2. Its last line is `EXIT: <integer>`. A BLANK exit code means run.ps1 could not
     read the process's result -- the instrument is broken, and NOTHING measured
     during that window can be trusted (see Rule 24).
  3. That exit code is 0 -- unless the notes explicitly mark the citation as a
     deliberate-failure run (a line containing "deliberate" near the citation),
     or carries an exact observed-failure annotation whose exit and successful
     superseding log are checked separately. Neither supplies green unit proof.
  4. If the log ran `unit_tests.exe`, it contains a Catch2 summary line, and it
     does NOT contain a `Filters:` header. A filtered run is a slice, not a suite,
     and a run with no summary never finished.
  5. The log's start time postdates the mtime of `build/Debug/unit_tests.exe`
     when the log ran a unit binary -- staleness has bitten this project four times.
     (Skipped with a note if the binary is absent, e.g. on a clean checkout.)

And two things about the notes AS A WHOLE, added 2026-08-12 (round 16c), because
T9F-2 passed this checker while citing no passing unit run at all -- a set of zero
valid citations satisfied "every citation is valid":

  6. The notes cite at least one UNFILTERED unit run that carries a Catch2 summary
     and exited 0 -- or state, on its own line, exactly:
         NO GREEN UNIT PROOF: <reason>
     Absence of a green run is an acceptable state. Silent absence is not.
  7. The notes cite a run of each of the four E2E suites -- or declare each missing
     one the same way:
         NO E2E PROOF <suite>: <reason>

DIAGNOSTIC CITATIONS
--------------------
A citation marked "deliberate" or "[diagnostic]" within three lines is a run that
was MEANT to fail or MEANT to be filtered -- a repro of a defect, or a fail-then-pass
demonstration. Those two expectations are waived for it. Staleness is NOT waived:
a diagnostic run of an old binary proves nothing about today's code.

OBSERVED FAILURE CITATIONS
-------------------------
A historical unexpected failure may be retained without claiming it succeeded:
    `logs/20260926-215328-run.log` [observed-failure {"exit": 1, "superseded_by": "logs/20260926-220654-run.log", "reason": "Extraction failed; the corrected package was subsequently verified."}]
This annotation applies only to that citation, not neighboring or repeated
unannotated citations. The exact nonzero exit, the explanation and the recovery
log are mandatory. The recovery is checked as ordinary passing evidence, without
inheriting any diagnostic exemption. Unit failures never supply green unit
credit, and their staleness check still applies. A reviewer must separately check
that the successful recovery actually covers the failed operation.

USAGE
-----
    python tools/check_proof.py                       # newest notes doc
    python tools/check_proof.py docs/.../notes-t9f.md # a specific one

Exit code 0 = every cited proof stands up. Non-zero = at least one does not.
"""

import os
import re
import sys
import glob
import json
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from suite_proof import validate_suite

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SPECS_DIR = os.path.join(REPO_ROOT, "docs", "superpowers", "specs")
UNIT_BINARY = os.path.join(REPO_ROOT, "build", "Debug", "unit_tests.exe")

E2E_SUITES = ["test_mcp_e2e.py", "test_vst3_e2e.py",
              "test_guest_protocol.py", "test_abuse.py"]

LOG_RE = re.compile(r"logs[/\\]([0-9]{8}-[0-9]{6}-run\.log)")
# R27 sitting 3 replaced the way the suite is run, and with it the shape of its logs.
# tools/run_suite.ps1 writes one log PER SHARD -- raw Catch2 output, no run.ps1 header
# and no trailing "EXIT: <n>" -- so a proof written to Rule 28 cited nothing this
# checker could see and came back "No logs/ citations found". A gate that cannot read
# the evidence the rules now demand refuses every honest proof, which is worse than no
# gate: the next session's cheapest fix is to stop citing.
SHARD_LOG_RE = re.compile(
    r"logs[/\\](suite-[0-9]{8}-[0-9]{6}-(?:Release|Debug)-shard[0-9]{2}\.log)")
EXIT_RE = re.compile(r"^EXIT:\s*(\S+)?\s*$")
CATCH2_SUMMARY_RE = re.compile(
    r"All tests passed \(|^test cases:\s*\d+|^assertions:\s*\d+", re.MULTILINE)


def newest_notes():
    """
    The newest milestone notes file, by the DATE IN ITS FILENAME.

    R24 sitting 4. This used to sort by mtime, which is not a record of anything:
    correcting a typo in a notes file from three weeks ago made it "the newest",
    and preflight would then gate the whole build on a document nobody was working
    on. R24 corrected four old notes files in one sitting and moved the target four
    times.

    Filenames in this project are `YYYY-MM-DD-<milestone>-notes.md`, and that date
    is written deliberately by the session that owns the work. mtime is a side
    effect of touching the file. Ties fall back to mtime.
    """
    hits = glob.glob(os.path.join(SPECS_DIR, "**", "*notes*.md"), recursive=True)
    if not hits:
        return None

    def key(path):
        m = re.search(r"(\d{4})-(\d{2})-(\d{2})", os.path.basename(path))
        stamp = m.group(0) if m else "0000-00-00"
        return (stamp, os.path.getmtime(path))

    return sorted(hits, key=key)[-1]


def all_notes():
    return sorted(glob.glob(os.path.join(SPECS_DIR, "**", "*notes*.md"), recursive=True))


def read_text(path):
    with open(path, "r", encoding="utf-8", errors="replace") as fh:
        return fh.read()


def last_meaningful_line(text):
    for line in reversed(text.splitlines()):
        if line.strip():
            return line.strip()
    return ""


def parse_observed_failure(line, match, problems):
    """Only an annotation on this exact citation can explain its nonzero exit."""
    suffix = line[match.end():].lstrip("` ")
    prefix = "[observed-failure"
    if not suffix.startswith(prefix):
        return None
    payload = suffix[len(prefix):].lstrip()
    try:
        value, end = json.JSONDecoder().raw_decode(payload)
        if not payload[end:].startswith("]"):
            raise ValueError("expected closing ] after the JSON object")
        validate_observed_fields(value)
        return value
    except (ValueError, TypeError) as error:
        problems.append(("logs/" + match.group(1), "INVALID OBSERVED FAILURE",
                         str(error)))
        return None


def validate_observed_fields(value):
    """An exact nonzero result, concrete recovery log and explanation are required."""
    fields = {"exit", "superseded_by", "reason"}
    if not isinstance(value, dict) or set(value) != fields:
        raise ValueError("expected exactly exit, superseded_by and reason")
    if type(value["exit"]) is not int or value["exit"] == 0:
        raise ValueError("exit must be a nonzero integer, not a boolean or string")
    if not isinstance(value["superseded_by"], str) or not LOG_RE.fullmatch(value["superseded_by"]):
        raise ValueError("superseded_by must name one repository-relative run log")
    if not isinstance(value["reason"], str) or not value["reason"].strip():
        raise ValueError("reason must explain the failure and its disposition")


def check_observed_failure(name, code, observed, problems, notes_lower):
    """Retain a known failure; separately validate the named successful recovery."""
    rel = "logs/" + name
    if code != str(observed["exit"]):
        problems.append((rel, "OBSERVED EXIT MISMATCH",
                         "declared EXIT {} but log ends EXIT {}".format(observed["exit"], code)))
    recovery = LOG_RE.fullmatch(observed["superseded_by"]).group(1)
    if recovery == name:
        problems.append((rel, "SELF-SUPERSEDING FAILURE", "a failed run cannot supersede itself"))
        return
    if not recovery_is_later(name, recovery, problems):
        return
    count_before = len(problems)
    check_log(recovery, "", problems, notes_lower)
    if len(problems) == count_before and code == str(observed["exit"]):
        print("  observed failure retained: {} EXIT {}; recovery {} passed citation checks. "
              "The failed run supplies no green unit proof.".format(rel, code, observed["superseded_by"]))


def recovery_is_later(name, recovery, problems):
    """The runner's timestamped log names must put recovery after failure."""
    import datetime
    try:
        failed_at = datetime.datetime.strptime(name[:15], "%Y%m%d-%H%M%S")
        recovered_at = datetime.datetime.strptime(recovery[:15], "%Y%m%d-%H%M%S")
        if recovered_at <= failed_at:
            raise ValueError("the superseding run must be later than the failed run")
        return True
    except ValueError as error:
        problems.append(("logs/" + name, "INVALID RECOVERY CHRONOLOGY", str(error)))
        return False


def check_log(name, cited_near, problems, notes_lower, observed=None):
    rel = "logs/" + name
    path = os.path.join(REPO_ROOT, "logs", name)

    if not os.path.exists(path):
        problems.append((rel, "CITED BUT MISSING",
                         "the notes cite this log; it is not in the repository"))
        return False

    text = read_text(path)
    last = last_meaningful_line(text)
    m = EXIT_RE.match(last)

    if not m:
        problems.append((rel, "NO EXIT LINE",
                         "last line is {!r}; run.ps1 always writes 'EXIT: <n>' last "
                         "-- this run was killed, or the log was truncated".format(last[:60])))
        return False

    code = m.group(1)
    deliberate = "deliberate" in cited_near.lower()
    if code is None:
        problems.append((rel, "EXIT CODE BLANK",
                         "the log ends 'EXIT:' with no number. run.ps1 could not read "
                         "the process result, so this run proves nothing either way. "
                         "Rule 24: the instrument is broken -- stop and report it, do "
                         "not substitute a number you believe"))
        # Deliberately does NOT return: the remaining checks still tell the
        # reader something true about this run, and a broken exit code is
        # exactly when the other evidence matters most.
    elif observed is not None:
        check_observed_failure(name, code, observed, problems, notes_lower)
    elif code != "0" and not deliberate:
        problems.append((rel, "EXIT {}".format(code),
                         "non-zero, and the citation is not marked as a deliberate "
                         "failure run"))

    # A build or orchestration log can mention unit_tests in its output before
    # any binary exists. Only a direct unit-binary invocation is unit-run proof.
    # Keep the legacy heuristic for older logs without a COMMAND header.
    command = re.match(r'COMMAND:\s*(?:"([^"]+)"|(\S+))', text)
    if command:
        program = (command.group(1) or command.group(2)).replace("\\", "/")
        is_unit = program.rsplit("/", 1)[-1].lower() in ("unit_tests", "unit_tests.exe")
    else:
        is_unit = "unit_tests" in text[:400]
    if is_unit and not deliberate and observed is None:
        if "Filters:" in text:
            filt = [l for l in text.splitlines() if l.startswith("Filters:")]
            problems.append((rel, "FILTERED RUN",
                             "{} -- a slice is not the suite; cite an unfiltered run"
                             .format(filt[0][:60] if filt else "Filters: ...")))
        if not CATCH2_SUMMARY_RE.search(text):
            problems.append((rel, "NO CATCH2 SUMMARY",
                             "the binary never printed its result banner, so the suite "
                             "did not finish -- whatever count the notes state was not "
                             "observed from this run"))
    # Staleness is checked for EVERY unit run, diagnostic or not: a repro against
    # a stale binary reproduces last week's behaviour, which is worse than nothing.
    if is_unit:
        if os.path.exists(UNIT_BINARY):
            stamp = name[:15]  # YYYYMMDD-HHMMSS
            try:
                import datetime
                started = datetime.datetime.strptime(stamp, "%Y%m%d-%H%M%S")
                built = datetime.datetime.fromtimestamp(os.path.getmtime(UNIT_BINARY))
                # Log names carry local time; file mtimes come from the filesystem's
                # clock. Those agree on Windows, where this project runs -- but not
                # when the repo is read over a mount that reports UTC, which is how
                # review sessions see it. If the binary appears to have been built
                # after the newest log even exists, the two clocks disagree and the
                # comparison is meaningless, so say so instead of crying staleness.
                newest_log = max(
                    (os.path.basename(p)[:15] for p in
                     glob.glob(os.path.join(REPO_ROOT, "logs", "*-run.log"))),
                    default=stamp)
                newest = datetime.datetime.strptime(newest_log, "%Y%m%d-%H%M%S")
                if built > newest + datetime.timedelta(minutes=30):
                    print("  note: skipped the staleness check for {} -- the binary's "
                          "timestamp ({}) is later than the newest log ({}), so the "
                          "filesystem and log clocks disagree. Re-run this check on "
                          "the machine that built it.".format(rel, built, newest))
                elif started < built:
                    problems.append((rel, "STALE BINARY",
                                     "the run started {} but unit_tests.exe was built {} "
                                     "-- the run tested an older binary"
                                     .format(started, built)))
            except ValueError:
                pass

    if "SUITE: executed " in text or "SUITE MANIFEST:" in text:
        # A named selection failure can stop before a manifest exists. It is
        # diagnostic evidence only, and can never supply whole-suite credit.
        if deliberate and "SUITE MANIFEST:" not in text:
            return False
        suite_failures = validate_suite(text, REPO_ROOT, allow_filtered=deliberate)
        for headline, detail in suite_failures:
            problems.append((rel, headline, detail))
        return not suite_failures and code == "0" and not deliberate and observed is None
    return is_unit and not deliberate and observed is None and "Filters:" not in text and \
        CATCH2_SUMMARY_RE.search(text) is not None and code == "0"


def check_shard_log(name, cited_near, problems):
    """One tools/run_suite.ps1 shard log. Different evidence, so different questions.

    A shard log has no EXIT line and no process result in it -- that lives in the
    count line the notes quote. What it CAN show is whether the shard finished
    (Catch2 always prints its summary when it is allowed to) and whether it was a
    slice rather than part of a whole run.

    It CANNOT satisfy check 6, and this function deliberately does not feed it.
    A green shard is 38 cases out of 608; treating one as "a passing unit run" would
    let a red suite claim a green proof by citing whichever sixteenth happened to
    pass. A milestone with no passing suite still has to write down that it has none.
    """
    rel = "logs/" + name
    path = os.path.join(REPO_ROOT, "logs", name)

    if not os.path.exists(path):
        problems.append((rel, "CITED BUT MISSING",
                         "the notes cite this shard log; it is not in the repository"))
        return False

    text = read_text(path)
    near = cited_near.lower()
    deliberate = ("deliberate" in near or "[diagnostic]" in near
                  or "did not run" in near or "died" in near)

    if not CATCH2_SUMMARY_RE.search(text):
        if not deliberate:
            problems.append((rel, "NO CATCH2 SUMMARY",
                             "this shard printed no result banner, so it did not finish. "
                             "If that is the point of the citation, say so beside it"))
        return False

    if "Filters:" in text and not deliberate:
        filt = [l for l in text.splitlines() if l.startswith("Filters:")]
        problems.append((rel, "FILTERED SHARD",
                         "{} -- a shard of a FILTERED run is a slice of a slice; cite "
                         "shards of an unfiltered run"
                         .format(filt[0][:60] if filt else "Filters: ...")))
        return False

    return True


def check_single_notes(target):
    if not target or not os.path.exists(target):
        print("no milestone notes document found to check: {}".format(target))
        return 1

    rel_target = os.path.relpath(target, REPO_ROOT).replace("\\", "/")
    print("Checking proof citations in: {}".format(rel_target))

    notes = read_text(target)
    notes_lower = notes.lower()
    lines = notes.splitlines()

    seen = []
    shards = []
    problems = []
    for idx, line in enumerate(lines):
        # Typed metadata must not activate the legacy nearby-word exemption.
        # Citation scanning below still sees every original path on these lines.
        context = "\n".join(part.split("[observed-failure", 1)[0]
                            for part in lines[max(0, idx - 3): idx + 2])
        for m in LOG_RE.finditer(line):
            name = m.group(1)
            observed = parse_observed_failure(line, m, problems)
            if (name, observed) in [(s, annotation) for s, _, annotation in seen]:
                continue
            seen.append((name, context, observed))
        for m in SHARD_LOG_RE.finditer(line):
            name = m.group(1)
            if name in [s for s, _ in shards]:
                continue
            shards.append((name, context))

    if not seen and not shards:
        print("No logs/ citations found. Rule 19 requires repo-relative log paths "
              "for every proof claim -- a milestone with none is not proven.")
        return 1

    green_unit = False
    for name, context, observed in seen:
        if check_log(name, context, problems, notes_lower, observed):
            green_unit = True
    for name, context in shards:
        check_shard_log(name, context, problems)   # validated, but never counts as green

    # Check 6 -- a milestone with no passing unit run must SAY so.
    if not green_unit and "no green unit proof:" not in notes_lower:
        problems.append(("(the notes as a whole)", "NO GREEN UNIT PROOF, UNDECLARED",
                         "not one cited log is an unfiltered unit run that carries a "
                         "Catch2 summary and exited 0. That may be the honest state of "
                         "the project -- but it has to be written down. Add a line: "
                         "'NO GREEN UNIT PROOF: <reason>'"))

    # Check 7 -- same for each E2E suite.
    for suite in E2E_SUITES:
        if suite in notes_lower:
            continue
        if "no e2e proof {}:".format(suite) in notes_lower:
            continue
        problems.append(("(the notes as a whole)", "E2E SUITE UNCITED: {}".format(suite),
                         "no run of this suite is cited and its absence is not declared. "
                         "Add the citation, or the line "
                         "'NO E2E PROOF {}: <reason>'".format(suite)))

    print("{} log(s) and {} suite shard log(s) cited.\n".format(len(seen), len(shards)))
    if problems:
        print("PROOF FAILURES ({})".format(len(problems)))
        print("-" * 72)
        for rel, headline, detail in problems:
            print("{}  [{}]".format(rel, headline))
            print("    {}".format(detail))
        print("\nRule 19: a claim that cannot be checked from the repository is not a "
              "proof. Do not countersign this milestone.")
        return 1

    print("Citations validated for their stated purpose. Observed failures remain "
          "failures, not green proof. Passing unit citations require an unfiltered "
          "Catch2 summary; a green unit run and all four E2E suites are either cited "
          "or explicitly declared absent.")
    return 0


def main():
    if "--all" in sys.argv:
        targets = all_notes()
        failed = False
        print("[check_proof] Checking proof citations across {} notes files...".format(len(targets)))
        for t in targets:
            rc = check_single_notes(t)
            if rc != 0:
                failed = True
        return 1 if failed else 0

    target = sys.argv[1] if len(sys.argv) > 1 else newest_notes()
    return check_single_notes(target)


if __name__ == "__main__":
    sys.exit(main())
