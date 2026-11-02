#!/usr/bin/env python3
"""
check_landed.py — Mechanical Runway Gate for Tocco.

Parses RUNWAY.md. For every active completed/countersigned row:
1. Commit hash is valid, branch-reachable, and touches non-docs paths.
2. Milestone notes file exists in docs/superpowers/specs/notes/ matching milestone ID.
3. Test assertion count claims are backed by logs in logs/ matching the milestone session.
4. (If spec contains ## Reachability) Every named command has a caller outside tests/, tools/, and definition file.

Exits 0 if all active completed rows pass verification.
Exits 1 if any active completed row fails verification.
"""

import sys
import re
import subprocess
from pathlib import Path

def get_repo_root():
    return Path(__file__).resolve().parent.parent

def run_git(args, cwd):
    result = subprocess.run(["git"] + args, cwd=cwd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    return result.returncode, result.stdout.strip(), result.stderr.strip()

def check_commit_reachable(commit_hash, repo_root):
    # Check if commit exists
    rc, stdout, stderr = run_git(["rev-parse", "--verify", f"{commit_hash}^{{commit}}"], repo_root)
    if rc != 0:
        return False, f"Commit '{commit_hash}' does not exist in repository."

    # Check if reachable from any branch
    rc, stdout, stderr = run_git(["branch", "--contains", commit_hash], repo_root)
    if rc != 0 or not stdout:
        return False, f"Commit '{commit_hash}' is not reachable from any branch."

    # Check if commit touches non-docs paths
    rc, stdout, stderr = run_git(["show", "--stat", "--name-only", "--format=", commit_hash], repo_root)
    if rc == 0:
        changed_files = [f.strip() for f in stdout.splitlines() if f.strip()]
        non_docs_files = [f for f in changed_files if not (f.startswith("docs/") or f == "RUNWAY.md")]
        if not non_docs_files:
            return False, f"Commit '{commit_hash}' touches ONLY docs/ or RUNWAY.md — no code implementation found (A23-6)."
    
    return True, stdout

def verify_milestone_notes(milestone_name, spec_rel_path, repo_root):
    # Extract milestone ID like T9F-2, F14c, R12, P1, F5, 2.5
    raw = re.sub(r"[*~_#:\\(\\)]", "", milestone_name).strip()
    id_match = re.search(r"\b([A-Za-z]\d+[a-z]?|T\d+F-\d+|\d+\.\d+|P\d+|GATE\s*\d+)\b", raw, re.IGNORECASE)
    if id_match:
        clean_id = id_match.group(1).lower()
    else:
        clean_id = raw.split()[0].replace("—", "").replace("–", "").replace("§", "").strip().lower()

    clean_id_nodash = clean_id.replace("-", "").replace(".", "")
    notes_dir = repo_root / "docs" / "superpowers" / "specs" / "notes"
    specs_dir = repo_root / "docs" / "superpowers" / "specs"

    id_pattern = re.compile(rf"\b{re.escape(clean_id)}\b|\b{re.escape(clean_id_nodash)}\b", re.IGNORECASE)

    found = False
    for d in [notes_dir, specs_dir]:
        if d.exists():
            for p in d.glob("*.md"):
                name = p.name.lower()
                if id_pattern.search(name) or ("corrections" in milestone_name.lower() and "corrections" in name):
                    found = True
                    break
        if found:
            break
            
    if not found:
        return False, f"No milestone-notes file matching '\\b{clean_id}\\b' found in docs/superpowers/specs/notes/ or docs/superpowers/specs/."
    return True, ""

def get_commit_timestamp(commit_hash, repo_root):
    rc, stdout, _ = run_git(["log", "-1", "--format=%ct", commit_hash], repo_root)
    if rc == 0 and stdout.strip().isdigit():
        return int(stdout.strip())
    return 0

LOG_CITATION_RE = re.compile(r"logs[/\\]([\w.\-]+\.(?:log|txt|xml))")
CATCH2_COUNT_RE = re.compile(
    r"All tests passed \(([\d,]+) assertions?|^\s*assertions:\s*([\d,]+)", re.MULTILINE)

def verify_test_assertion_claims(status_cell, commit_hash, repo_root, logs_dir=None):
    """
    A number in a status cell has to come from somewhere, and the cell has to say
    where.

    R24 sitting 2, rule 7. Two escapes are gone:

      * The old check was `if count in txt or raw_num in txt` -- a plain substring
        match against every file under logs/, with no tie to the commit, the
        milestone, or a Catch2 summary line. A claim of 346 was satisfied by a log
        containing 1346. The fixture is
        tests/fixtures/gates/rows/forge_substring_assertion_count.md.

      * The old check skipped any count with the word "unattested" within fifty
        characters. RUNWAY.md:89 -- F30's own row -- read "97,493 assertions
        (unattested)". An unattested count is a claim with no evidence behind it,
        which is precisely what this gate exists to refuse, so the word now buys
        nothing. The fixture is forge_unattested_suffix.md.

    The rule that replaces them: the cell names the log, the log carries a Catch2
    summary line, and the number in the cell is a number in that summary.
    """
    # A milestone identifier is not an assertion count. In particular, the F50
    # row names "two F47 assertions"; without the letter guard below, the gate
    # reads that as a second claim for 47 assertions and rejects the truthful
    # 158-assertion log cited by the same row.
    counts = re.findall(r"(?<![A-Za-z])(\d{1,3}(?:,\d{3})+|\d+)\s*(?:new\s*)?(?:Catch2\s*)?assertions",
                        status_cell, re.IGNORECASE)
    if not counts:
        return True, ""

    logs_root = Path(logs_dir) if logs_dir else (repo_root / "logs")
    cited = LOG_CITATION_RE.findall(status_cell)

    for count in counts:
        raw_num = count.replace(",", "")
        if int(raw_num) < 10:
            continue

        if not cited:
            return False, (f"Status cell claims '{count} assertions' but names no log. "
                           f"A count has to say which run it came from: cite the run as "
                           f"logs/<file> in the same cell.")

        summary_numbers = set()
        read_any = False
        for name in cited:
            log_path = logs_root / name
            if not log_path.exists():
                return False, (f"Status cell cites 'logs/{name}', which is not in the "
                               f"repository. A path is not a proof.")
            read_any = True
            txt = log_path.read_text(encoding="utf-8", errors="ignore")
            for m in CATCH2_COUNT_RE.finditer(txt):
                summary_numbers.add((m.group(1) or m.group(2)).replace(",", ""))

        if not read_any:
            return False, f"Status cell claims '{count} assertions' with no readable log cited."

        if not summary_numbers:
            return False, (f"Status cell claims '{count} assertions' but the log(s) it cites "
                           f"({', '.join('logs/' + c for c in cited)}) carry no Catch2 summary "
                           f"line. A run that printed no summary counted nothing.")

        if raw_num not in summary_numbers:
            return False, (f"Status cell claims '{count} assertions'; the cited log's Catch2 "
                           f"summary reports {', '.join(sorted(summary_numbers))}. "
                           f"Commit {commit_hash}.")

    return True, ""

# A numbered human gate -- "GATE 16 — Sowily's twenty minutes". Its proof is Sowily
# performing it, so it has no commit. Anything else claiming completion needs one.
GATE_ROW_RE = re.compile(r"\bGATE\s*\d+\b", re.IGNORECASE)

DEFAULT_SRC_ROOT = "src/"
DEFAULT_EXCLUDE_PREFIXES = ("tests/", "tools/", "docs/")

STRING_LITERAL_RE = re.compile(r'"(?:\\.|[^"\\])*"')
CHAR_LITERAL_RE = re.compile(r"'(?:\\.|[^'\\])'")
LINE_COMMENT_RE = re.compile(r"//.*$")

def strip_noncode(line):
    r"""
    Blank out string literals, character literals and trailing line comments.

    Round 28's third forgery is a command class named only inside a quoted string
    -- a log message or a tooltip. `\bX\s*\(` matches happily inside a literal, so
    the gate reported a caller for a class the translation unit never constructs.
    Text the compiler treats as data is not a call site.
    """
    line = STRING_LITERAL_RE.sub('""', line)
    line = CHAR_LITERAL_RE.sub("' '", line)
    return LINE_COMMENT_RE.sub("", line)

def _region_after(file_lines, index, max_lines=40):
    """
    The statements a constructed local can still be used by: from its declaration
    to the end of its enclosing block, bounded.

    The old guard asked its question one line at a time, so round 27's two-line
    shape -- construction on one line, `(void)cmd;` on the next -- walked straight
    through it. Execution is a property of a region, not of a line.
    """
    depth = 0
    out = []
    for i in range(index, min(index + max_lines, len(file_lines))):
        code = strip_noncode(file_lines[i])
        out.append((i + 1, code))
        depth += code.count("{") - code.count("}")
        if i > index and depth < 0:
            break
    return out

def _nested_in_call(code, match):
    """
    Is this construction sitting inside another call's argument list?

    `mUndoStack.executeCommand(std::make_unique<PublishSongCommand>(p), mProject)`
    constructs and runs in one statement. The name on the left of the `=` is the
    result of the dispatch, not the command, so tracking it as the command's
    variable would report the project's most common execution shape as dead.

    Measured by unbalanced parentheses to the left of the construction.
    """
    if match is None:
        return False
    prefix = code[:match.start()]
    return prefix.count("(") > prefix.count(")")

def _is_executed(var, region):
    """
    Does anything in this region actually RUN the object called `var`?

    Naming it is not running it. `(void)var;` is the opposite of running it: it is
    a written statement that the value is deliberately discarded.
    """
    v = re.escape(var)
    discard = re.compile(r"\(\s*void\s*\)\s*" + v + r"\b")
    executors = [
        re.compile(v + r"\s*(?:\.|->)\s*execute\s*\("),
        re.compile(v + r"\s*(?:\.|->)\s*undo\s*\("),
        re.compile(r"\bexecute\w*\s*\([^;]*\b" + v + r"\b"),
        re.compile(r"\bprocessLine\s*\([^;]*\b" + v + r"\b"),
        re.compile(r"\bstd::move\s*\(\s*" + v + r"\s*\)"),
        re.compile(r"\breturn\s+" + v + r"\b"),
        re.compile(r"\w+\s*(?:\.|->)\s*\w+\s*\([^;]*\b" + v + r"\b"),
        re.compile(r"\b\w+\s*\([^;]*\b" + v + r"\b"),
    ]
    for lineno, code in region:
        if discard.search(code):
            continue
        for ex in executors:
            if ex.search(code):
                return True, lineno, code.strip()
    return False, None, None

def check_command_has_caller(command_class, repo_root, src_root=DEFAULT_SRC_ROOT,
                             exclude_prefixes=DEFAULT_EXCLUDE_PREFIXES):
    """
    Does this command class have a caller that EXECUTES it?

    R24 sitting 2. Four rules, each written against a forgery on disk under
    tests/fixtures/gates/ that the previous version of this function accepted:

      1. Construction without execution is a refusal, detected across statements
         rather than per line (`forge_split_void_cast`).
      2. A declaration nothing ever uses is not a caller
         (`forge_unexecuted_declaration`).
      3. A class name inside a string literal, a character literal or a comment is
         not a caller (`forge_command_name_in_string_literal`).
      4. A refusal is never suppressed by an unrelated match. The old
         `unexecuted_found and not callers` meant one other mention anywhere in
         src/ silenced the finding entirely.

    src_root and exclude_prefixes exist so the red fixtures can aim this exact
    function at a fixture tree. A fixture assembled in a test's string literals
    would only exercise a reimplementation of the rule.

    Returns (ok, message). On success the message names the file, the line and the
    executing expression that was accepted, so the acceptance can be read and
    disputed rather than taken on trust.
    """
    rc, stdout, stderr = run_git(["grep", "-n", "--no-index", command_class, "--", src_root], repo_root)
    if rc != 0 or not stdout:
        return False, f"Reachability check failed: command '{command_class}' has no caller outside tests."

    file_cache = {}
    callers = []
    unexecuted = []

    decl_re = re.compile(rf"\b{command_class}\s+([A-Za-z_]\w*)\s*[\(;=\{{]")
    heap_re = re.compile(rf"\bmake_(?:unique|shared)\s*<\s*(?:\w+::)?{command_class}\s*>|\bnew\s+(?:\w+::)?{command_class}\b")
    temp_re = re.compile(rf"(?<!::)(?<!~)\b{command_class}\s*\(")
    static_re = re.compile(rf"\b{command_class}::")
    assign_re = re.compile(r"\b(?:auto|[A-Za-z_][\w:<>,\s\*&]*?)\s+([A-Za-z_]\w*)\s*=")

    for line in stdout.splitlines():
        parts = line.split(":", 2)
        if len(parts) < 3:
            continue
        filepath = parts[0].replace("\\", "/")
        try:
            lineno = int(parts[1])
        except ValueError:
            continue

        if not filepath.endswith(".cpp"):
            continue
        if any(filepath.startswith(p) for p in exclude_prefixes):
            continue

        raw = parts[2].strip()
        if raw.startswith("//") or raw.startswith("/*") or raw.startswith("*"):
            continue

        code = strip_noncode(raw)
        if command_class not in code:
            # The name survived only inside a literal or a comment.
            continue

        # An inline constructor with a member-initializer list defines the
        # command; it does not construct a discarded temporary. Remove only
        # the signature, retaining any constructions inside its body.
        code = re.sub(rf"^\s*(?:explicit\s+)?{re.escape(command_class)}\s*"
                      r"\([^()]*\)\s*:(?!:)", "", code, count=1)
        if command_class not in code:
            continue

        if static_re.search(code):
            callers.append(f"{filepath}:{lineno} ({raw})")
            continue

        if filepath not in file_cache:
            try:
                file_cache[filepath] = (repo_root / filepath).read_text(encoding="utf-8", errors="ignore").splitlines()
            except OSError:
                file_cache[filepath] = []
        file_lines = file_cache[filepath]
        region = _region_after(file_lines, lineno - 1) if file_lines else [(lineno, code)]

        var = None
        m = decl_re.search(code)
        heap_m = heap_re.search(code)
        temp_m = temp_re.search(code)

        # A construction sitting inside another call's argument list has already
        # been handed to something -- `executeCommand(std::make_unique<X>(p), …)`
        # is the project's normal way of running a command. The variable on the
        # left of the `=` there is the RESULT, not the command.
        consumed_inline = _nested_in_call(code, (heap_m or temp_m or m))

        if consumed_inline:
            callers.append(f"{filepath}:{lineno} ({raw})")
            continue

        if m:
            var = m.group(1)
        elif heap_m:
            a = assign_re.search(code)
            var = a.group(1) if a else None
            if var is None:
                # An unnamed heap construction is being handed straight to
                # something -- a container, a queue, a call. That IS execution.
                callers.append(f"{filepath}:{lineno} ({raw})")
                continue
        elif temp_m:
            # A temporary. It is executed only if this same statement runs it.
            after = code[code.index(command_class):]
            if ".execute(" in after or "->execute(" in after:
                callers.append(f"{filepath}:{lineno} ({raw})")
            else:
                unexecuted.append(f"{filepath}:{lineno} ({raw})")
            continue
        else:
            continue

        ok, exec_line, exec_code = _is_executed(var, region)
        if ok:
            callers.append(f"{filepath}:{lineno} -> executed at {filepath}:{exec_line} ({exec_code})")
        else:
            unexecuted.append(f"{filepath}:{lineno} ({raw})")

    # A refusal is never suppressed by an unrelated match. If a manifest entry
    # names a door, that door's construction is the one that must execute.
    if unexecuted:
        more = f" (and {len(unexecuted) - 1} more)" if len(unexecuted) > 1 else ""
        return False, (f"Reachability check failed: command '{command_class}' is constructed "
                       f"but never executed at {unexecuted[0]}{more}.")

    if not callers:
        return False, (f"Reachability check failed: command '{command_class}' has no executed caller "
                       f"outside tests -- every occurrence is a comment, a string literal or a declaration.")

    return True, f"Found {len(callers)} executed caller(s); first: {callers[0]}"

def milestone_id(milestone_name):
    """
    The milestone's ID -- F43, R18, T9F-2, P1, 2.5 -- with markdown decoration
    stripped. One derivation, used by both the notes-existence check and the
    notes-file resolution, so the two cannot disagree about what a row is called.
    """
    raw = re.sub(r"[*~_#:\\()]", "", milestone_name).strip()
    m = re.search(r"\b([A-Za-z]\d+[a-z]?|T\d+F-\d+|\d+\.\d+|P\d+|GATE\s*\d+)\b", raw, re.IGNORECASE)
    if m:
        return m.group(1).lower()
    tokens = raw.split()
    if not tokens:
        return ""
    return tokens[0].replace("—", "").replace("–", "").replace("§", "").strip().lower()

def resolve_notes_file(milestone_name, spec_file, notes_dir):
    """
    Pick the notes files that belong to a runway row.

    Isolated as its own function so R24's `forge_manifest_in_notes_file` fixture
    can exercise the real selection rule against a fixture notes directory. A
    manifest that lives in a notes file this returns nothing for is never examined
    by any gate, which is how F22 shipped five sittings behind a one-line
    manifest.

    R24 sitting 2, rule 8. Identity comes from the milestone ID with its markdown
    decoration stripped -- not from `milestone_name.lower().split()[0]`, which for
    the row `**F43 - Tocco Hears A Song**` is the string `**f43`, and `**f43` is in
    no filename anywhere. That one token meant notes_file resolved to None for
    essentially every row in the table, so every reachability manifest living in a
    notes file rather than a spec was never examined by any gate.

    Returns every matching notes file, because a milestone has one per sitting and
    each may carry its own manifest.
    """
    if not notes_dir or not Path(notes_dir).exists():
        return []

    clean_id = milestone_id(milestone_name)
    id_pattern = re.compile(rf"\b{re.escape(clean_id)}\b|\b{re.escape(clean_id.replace('-', '').replace('.', ''))}\b",
                            re.IGNORECASE) if clean_id else None

    hits = []
    for p in sorted(Path(notes_dir).rglob("*.md")):
        if spec_file and Path(spec_file).stem in p.stem:
            hits.append(p)
        elif id_pattern and id_pattern.search(p.stem):
            hits.append(p)
    return hits

SURFACE_RE = re.compile(r"\b(GUI|MCP|CLI)\b")
SOURCE_PATH_RE = re.compile(r"\b(?:src|guest|mcp_ipc)/\S+\.\w+")
COMMAND_TOKEN_RE = re.compile(r"\b[A-Z][A-Za-z0-9_]*Command\b")
LIST_ITEM_RE = re.compile(r"^[-*]\s+")
TABLE_SEPARATOR_RE = re.compile(r"^\|[\s:|-]+\|?\s*$")

def is_entry_line(line):
    """
    Is this line of a Reachability section an ENTRY, as opposed to prose?

    R24 sitting 2, rule 6. The old parity check counted lines containing an arrow
    and then iterated over that same filter, so numerator and denominator were
    the same set: an entry written without an arrow was invisible to both sides
    and parity passed at 0 of 0 while the door it named went unchecked.

    A Reachability section holds both entries and prose, so this has to draw a
    line, and where it draws it decides what the gate can see. An entry is a list
    item or a table row that does at least one of three things: names a surface
    (GUI / MCP / CLI), names a file under a source root, or names a class ending
    in Command. Anything a manifest entry must contain, in other words. A bullet
    that does none of those is a sentence, and several sittings wrote their
    summary prose under this heading.

    The three tests are ORed on purpose. An entry that forgets its surface is
    still caught by its path; one that forgets its path is still caught by its
    command name. Requiring all three would let a malformed entry slip out of the
    denominator, which is the exact hole this rule closes.
    """
    stripped = line.strip()
    is_list = bool(LIST_ITEM_RE.match(stripped))
    is_row = stripped.startswith("|")
    if not (is_list or is_row):
        return False
    if is_row and TABLE_SEPARATOR_RE.match(stripped):
        return False

    body = stripped.replace("`", "")
    return bool(SURFACE_RE.search(body) or SOURCE_PATH_RE.search(body) or COMMAND_TOKEN_RE.search(body))

def parse_entry(line):
    """
    Pull (source file, symbol, command class) out of one manifest entry.

    The project writes entries in two shapes and wraps paths in backticks about
    half the time:

        - Separate stems: GUI src/ui/AppMenuBarModel.cpp:"Separate Stems..." -> SeparateStemsCommand
        | GUI | `src/ui/MainComponent.cpp:RenderToFileCommand` | `RenderToFileCommand` |

    Both are accepted. Returns None when the line does not carry all three parts,
    and None is a refusal -- an entry the gate cannot read is an entry the gate
    cannot check, and calling that a pass is how a manifest became decorative.
    """
    body = line.strip().replace("`", "")

    if body.startswith("|"):
        cells = [c.strip() for c in body.strip().strip("|").split("|") if c.strip()]
        surface_idx = next((i for i, c in enumerate(cells) if SURFACE_RE.fullmatch(c.strip())), None)
        if surface_idx is None or surface_idx + 2 > len(cells) - 1:
            return None
        locator = cells[surface_idx + 1]
        cmd = cells[surface_idx + 2]
        m = re.fullmatch(r"([^\s:]+)(?::(\"[^\"]+\"|'[^']+'|\S+))?", locator)
        if not m:
            return None
        cmd_m = re.fullmatch(r"([A-Za-z_]\w*)", cmd)
        if not cmd_m:
            return None
        return m.group(1), m.group(2), cmd_m.group(1)

    body = LIST_ITEM_RE.sub("", body)
    m = re.search(
        r"(?:GUI|MCP|CLI)\s+([^\s:]+)(?::(\"[^\"]+\"|'[^']+'|[^\s]+?))?\s*->\s*([A-Za-z_]\w*)",
        body)
    if not m:
        return None
    return m.group(1), m.group(2), m.group(3)

def check_reachability_manifest(spec_path, notes_path, repo_root,
                                src_root=DEFAULT_SRC_ROOT,
                                exclude_prefixes=DEFAULT_EXCLUDE_PREFIXES):
    """
    Every door a milestone claims must be a door a person can open.

    R24 sitting 2 changed four things about this check:

      4. The one-sentence exemption is gone. `check_landed.py:184` returned
         `(True, 'Explicit exemption stated.')` for any section containing the
         words "adds no user-facing capability" -- and returned BEFORE parsing a
         single entry, so the sentence held even beside entries that were
         genuinely broken. A milestone may still claim no user-facing capability,
         but only by shipping a section with ZERO entries. A section that lists
         doors is checked, without exception. There is no sentence you can add
         beside a broken entry to silence it.

      6. Parity counts entries, not arrow-bearing lines (see is_entry_line). An
         entry that will not parse is a parse failure, and a parse failure is a
         refusal.

      9. Every entry is checked, including the last. This used to return on the
         first failure, so a builder who fixed one entry and re-ran saw the
         second, never the remaining nine.

    Returns (ok, message).
    """
    content = ""
    if spec_path and Path(spec_path).exists():
        content += "\n" + Path(spec_path).read_text(encoding="utf-8", errors="replace")
    # notes_path may be a single path or every notes file the milestone owns --
    # one per sitting, each free to carry its own manifest. All of them are read.
    notes_list = [] if notes_path is None else (
        [notes_path] if isinstance(notes_path, (str, Path)) else list(notes_path))
    for np in notes_list:
        if np and Path(np).exists():
            content += "\n" + Path(np).read_text(encoding="utf-8", errors="replace")

    if "## Reachability" not in content:
        return True, ""

    failures = []
    entries_seen = 0
    parsed_count = 0

    # A spec and its notes file may each carry a manifest; both are checked.
    for chunk in content.split("## Reachability")[1:]:
        reach_section = chunk.split("\n##")[0]
        raw_lines = [line.strip() for line in reach_section.splitlines() if line.strip()]

        entry_lines = [l for l in raw_lines if is_entry_line(l)]
        entries_seen += len(entry_lines)

        for line in entry_lines:
            parsed = parse_entry(line)
            if parsed is None:
                failures.append(
                    "Reachability check failed: unparseable entry -- an entry names one "
                    "surface, one file, one symbol and one command: " + line[:120])
                continue

            parsed_count += 1
            src_file_rel, symbol, cmd_class = parsed
            src_path = repo_root / src_file_rel
            if not src_path.exists():
                failures.append(f"Reachability check failed: source file '{src_file_rel}' does not exist.")
                continue
            if symbol and symbol.strip('"\''):
                sym_clean = symbol.strip('"\'')
                src_txt = src_path.read_text(encoding="utf-8", errors="ignore")
                if sym_clean not in src_txt:
                    failures.append(f"Reachability check failed: symbol '{sym_clean}' not found in '{src_file_rel}'.")
                    continue

            ok, msg = check_command_has_caller(cmd_class, repo_root, src_root, exclude_prefixes)
            if not ok:
                failures.append(msg)

    if failures:
        head = failures[0]
        more = f" (and {len(failures) - 1} more: {'; '.join(failures[1:4])})" if len(failures) > 1 else ""
        return False, head + more

    if entries_seen == 0:
        # The only way to claim no user-facing capability: list no doors at all.
        return True, "No entries: milestone claims no user-facing capability."

    return True, f"{parsed_count} entry/entries verified."

SITTING_HEADING_RE = re.compile(r"^##\s*\d+\.\s*.*?\bSitting\s+(\d+)\b", re.IGNORECASE | re.MULTILINE)
SITTING_MENTION_RE = re.compile(r"\bs(?:itting)?\s*(\d+)\b", re.IGNORECASE)
NO_CAPABILITY_RE = re.compile(
    r"\bsitting\s+(\d+)\b[^.\n]*\b(?:adds|introduces|carries)\s+no\s+user-facing\s+capability",
    re.IGNORECASE)

def check_manifest_completeness(spec_path, notes_paths):
    """
    A five-sitting milestone may not ship behind a one-line manifest.

    R24 sitting 4, rule 5. F22 has five sittings and one entry; no gate could see
    that, because nothing compared the manifest against the shape of the spec it
    belongs to. Sittings 4 and 5 of F22 contained zero lines of implementing code,
    and the manifest was silent about both.

    The rule: count the `## N. Sitting N` headings in the spec. Each sitting must
    be accounted for, by one of three things --

      1. an entry that names it ("... (sitting 3)"),
      2. a written statement that it adds nothing
         ("Sitting 3 introduces no user-facing capability"),
      3. or an unattributed entry left over in the pool.

    (3) is what lets the project's existing manifests, which do not tag entries by
    sitting, pass without a retrofit -- while still failing the case this rule
    exists for, because one entry cannot cover five sittings.

    Returns (ok, message).
    """
    if not spec_path or not Path(spec_path).exists():
        return True, ""

    spec_text = Path(spec_path).read_text(encoding="utf-8", errors="replace")
    sittings = sorted({int(n) for n in SITTING_HEADING_RE.findall(spec_text)})
    if not sittings:
        return True, ""

    content = spec_text
    notes_list = [] if notes_paths is None else (
        [notes_paths] if isinstance(notes_paths, (str, Path)) else list(notes_paths))
    for np in notes_list:
        if np and Path(np).exists():
            content += "\n" + Path(np).read_text(encoding="utf-8", errors="replace")

    if "## Reachability" not in content:
        return True, ""

    entries, declared = [], set()
    for chunk in content.split("## Reachability")[1:]:
        section = chunk.split("\n##")[0]
        for m in NO_CAPABILITY_RE.finditer(section):
            declared.add(int(m.group(1)))
        for line in section.splitlines():
            line = line.strip()
            if line and is_entry_line(line):
                entries.append(line)

    unattributed = []
    attributed = set()
    for line in entries:
        found = {int(n) for n in SITTING_MENTION_RE.findall(line) if int(n) in sittings}
        if found:
            attributed |= found
        else:
            unattributed.append(line)

    unaccounted = [n for n in sittings if n not in attributed and n not in declared]
    if len(unattributed) < len(unaccounted):
        missing = ", ".join(str(n) for n in unaccounted[len(unattributed):])
        return False, (f"Manifest completeness: the spec has {len(sittings)} sitting(s) and the "
                       f"manifest carries {len(entries)} entr(ies). Sitting(s) {missing} are "
                       f"neither named by an entry nor declared to add no user-facing capability.")
    return True, ""

def parse_runway_and_verify():
    repo_root = get_repo_root()
    runway_path = repo_root / "RUNWAY.md"

    if not runway_path.exists():
        print(f"ERROR: {runway_path} not found.")
        sys.exit(1)

    content = runway_path.read_text(encoding="utf-8")
    lines = content.splitlines()

    errors, checked_count, runway_rows = verify_runway_lines(lines, repo_root)

    # P3 3 Item 5: A milestone notes file with a "Not started" row is a failure
    notes_dir = repo_root / "docs" / "superpowers" / "specs" / "notes"
    if notes_dir.exists():
        for p in notes_dir.glob("*.md"):
            for m_name, (r_num, s_path, s_cell) in runway_rows.items():
                if ("Not started" in s_cell or "NOT STARTED" in s_cell.upper()) and (p.stem in s_path or m_name.lower().split()[0] in p.stem):
                    errors.append(f"Row #{r_num} ('{m_name}'): Notes file '{p.name}' exists but RUNWAY status reads 'Not started'.")

    print(f"[check_landed] Parsed {runway_path.name}: checked {checked_count} completed/countersigned row(s).")

    if errors:
        print(f"\n[check_landed] FAILED with {len(errors)} error(s):")
        for err in errors:
            clean_err = err.encode('ascii', errors='replace').decode('ascii')
            print(f"  [FAIL] {clean_err}")
        sys.exit(1)
    else:
        print("[check_landed] SUCCESS: All completed runway rows reference valid, branch-reachable code commits with notes & verified assertions.")
        sys.exit(0)

def verify_runway_lines(lines, repo_root, logs_dir=None):
    """
    Run the row-level checks over the lines of a runway table.

    Split out of parse_runway_and_verify so R24's row fixtures
    (`forge_gate_in_title`, `forge_substring_assertion_count`,
    `forge_unattested_suffix`) run through this exact code rather than a copy of
    it living in a test.

    Returns (errors, checked_count, runway_rows).
    """
    claim_keywords = ["✅", "DONE", "SHIPPED", "VERIFIED", "COUNTERSIGNED", "COMPLETED", "PASSED"]
    commit_hex_pattern = re.compile(r"`([0-9a-fA-F]{7,40})`|\bcommit\s+([0-9a-fA-F]{7,40})\b", re.IGNORECASE)

    errors = []
    checked_count = 0

    table_started = False
    runway_rows = {}

    for line_num, line in enumerate(lines, 1):
        if "| #" in line and "Milestone" in line:
            table_started = True
            continue
        if table_started and line.startswith("|---"):
            continue
        if table_started and not line.startswith("|"):
            if line.strip() == "" or line.startswith("---") or line.startswith("##"):
                table_started = False
                continue

        if table_started and line.startswith("|"):
            parts = [p.strip() for p in line.split("|")]
            if len(parts) >= 5:
                row_num = parts[1]
                milestone_name = parts[2]
                spec_rel_path = parts[3].strip("`")
                status_cell = parts[4]

                if milestone_name.startswith("~~"):
                    continue

                runway_rows[milestone_name] = (row_num, spec_rel_path, status_cell)

                status_upper = status_cell.upper()
                matches = commit_hex_pattern.findall(status_cell)
                hashes = [m[0] if m[0] else m[1] for m in matches]

                has_commit_hash = len(hashes) > 0
                has_claim_keyword = any(kw in status_upper for kw in claim_keywords)

                should_check = has_commit_hash or (has_claim_keyword and not ("STRUCK" in status_upper or "WITHHELD" in status_upper or "PARTIAL" in status_upper or "NOT STARTED" in status_upper or "PENDING" in status_upper))

                if should_check:
                    checked_count += 1
                    if not hashes:
                        # R24 sitting 2, rule 5. The old test was `"GATE" in
                        # milestone_name.upper()` -- the word anywhere in the
                        # title. F30, "The Gate That Cannot Be Forged", used it on
                        # itself to claim completion with no commit at all, and
                        # F30's own spec had ordered this exemption deleted.
                        #
                        # What remains is not a softened version of it, it is a
                        # different rule: a row is exempt only if it IS a gate --
                        # a numbered human gate, whose proof is Sowily performing
                        # it, and which therefore has no commit by nature. A
                        # milestone that merely mentions the word is checked like
                        # every other milestone.
                        if not GATE_ROW_RE.search(milestone_name):
                            clean_status = status_cell[:50].encode('ascii', errors='ignore').decode('ascii')
                            errors.append(f"Row #{row_num} ('{milestone_name}'): Status claims completion ({clean_status}...) but specifies no commit hash.")
                    else:
                        first_hash = hashes[0]
                        for ch in hashes:
                            ok, msg = check_commit_reachable(ch, repo_root)
                            if not ok:
                                errors.append(f"Row #{row_num} ('{milestone_name}'): Commit `{ch}` invalid: {msg}")

                        # Check notes existence
                        ok_notes, msg_notes = verify_milestone_notes(milestone_name, spec_rel_path, repo_root)
                        if not ok_notes:
                            errors.append(f"Row #{row_num} ('{milestone_name}'): {msg_notes}")

                        # Check reachability manifest from both spec and notes
                        spec_file = repo_root / spec_rel_path
                        notes_dir = repo_root / "docs" / "superpowers" / "specs" / "notes"
                        notes_file = resolve_notes_file(milestone_name, spec_file, notes_dir)
                        ok_reach, msg_reach = check_reachability_manifest(spec_file, notes_file, repo_root)
                        if not ok_reach:
                            errors.append(f"Row #{row_num} ('{milestone_name}'): {msg_reach}")

                        ok_full, msg_full = check_manifest_completeness(spec_file, notes_file)
                        if not ok_full:
                            errors.append(f"Row #{row_num} ('{milestone_name}'): {msg_full}")

                        # Verify assertion claims against logs
                        ok_claims, msg_claims = verify_test_assertion_claims(status_cell, first_hash, repo_root, logs_dir)
                        if not ok_claims:
                            errors.append(f"Row #{row_num} ('{milestone_name}'): {msg_claims}")

    return errors, checked_count, runway_rows

def run_self_test():
    repo_root = get_repo_root()
    print("[self-test] Running synthetic gate failure fixtures...")

    # Fixture 1: Synthetic uncalled command check
    ok_cmd, msg_cmd = check_command_has_caller("FakeUncalledCommandClass99999", repo_root)
    if ok_cmd or "no caller outside tests" not in msg_cmd:
        print(f"[self-test] FAILED: synthetic uncalled command fixture did not reject correctly. got ok={ok_cmd}, msg={msg_cmd}")
        sys.exit(1)
    print("  [pass] Fixture 1: synthetic uncalled command correctly rejected.")

    # Fixture 2: Synthetic spec reachability manifest with uncalled command
    tmp_spec = repo_root / "tests" / "temp_synthetic_reachability_spec.md"
    try:
        tmp_spec.write_text("## Reachability\n- synthetic-test: GUI src/ui/MainComponent.cpp:MainComponent -> UncalledSyntheticCommand99999\n", encoding="utf-8")
        ok_reach, msg_reach = check_reachability_manifest(tmp_spec, None, repo_root)
        if ok_reach or "no caller outside tests" not in msg_reach:
            print(f"[self-test] FAILED: reachability manifest fixture did not fail correctly. got ok={ok_reach}, msg={msg_reach}")
            sys.exit(1)
        print("  [pass] Fixture 2: reachability manifest uncalled command correctly rejected.")
    finally:
        if tmp_spec.exists():
            tmp_spec.unlink()

    print("[self-test] SUCCESS: All synthetic gate failure fixtures passed.")
    sys.exit(0)

def _arg(name, default=None):
    """Read `--name value` out of sys.argv."""
    if name in sys.argv:
        idx = sys.argv.index(name)
        if idx + 1 < len(sys.argv):
            return sys.argv[idx + 1]
    return default

def run_fixture_mode():
    """
    R24 sitting 1: run one check against one fixture on disk and report the
    verdict, so a test can assert that this gate refuses that forgery BY NAME.

    Every mode here calls the same functions the real runway sweep calls. The
    fixture supplies the input; nothing about the rule is re-implemented. Exit 0
    means the check ACCEPTED the fixture, exit 1 means it REFUSED it and the
    reason is on stdout -- the same polarity as the gate itself.

        --check-manifest <file.md>      [--src-root DIR] [--allow-tests-dir]
        --check-command  <ClassName>    [--src-root DIR] [--allow-tests-dir]
        --check-row      <file.md>      [--logs-dir DIR]
        --resolve-notes  "<row name>"   --notes-dir DIR [--spec <file.md>]
    """
    repo_root = get_repo_root()
    # Fixture trees live under tests/, which the real sweep excludes by design.
    # --allow-tests-dir turns that exclusion off for the fixture root only.
    exclude = () if "--allow-tests-dir" in sys.argv else DEFAULT_EXCLUDE_PREFIXES
    src_root = _arg("--src-root", DEFAULT_SRC_ROOT)

    if "--check-manifest" in sys.argv:
        fixture = Path(_arg("--check-manifest"))
        ok, msg = check_reachability_manifest(fixture, None, repo_root, src_root, exclude)
        print(f"[fixture] {'ACCEPTED' if ok else 'REFUSED'}: {msg}")
        return 0 if ok else 1

    if "--check-command" in sys.argv:
        ok, msg = check_command_has_caller(_arg("--check-command"), repo_root, src_root, exclude)
        print(f"[fixture] {'ACCEPTED' if ok else 'REFUSED'}: {msg}")
        return 0 if ok else 1

    if "--check-row" in sys.argv:
        fixture = Path(_arg("--check-row"))
        lines = fixture.read_text(encoding="utf-8").splitlines()
        errors, checked, _rows = verify_runway_lines(lines, repo_root, _arg("--logs-dir"))
        if not errors:
            print(f"[fixture] ACCEPTED: {checked} row(s) checked, no error raised.")
            return 0
        for err in errors:
            print(f"[fixture] REFUSED: {err.encode('ascii', errors='replace').decode('ascii')}")
        return 1

    if "--resolve-notes" in sys.argv:
        name = _arg("--resolve-notes")
        spec = _arg("--spec")
        found = resolve_notes_file(name, Path(spec) if spec else None, _arg("--notes-dir"))
        if not found:
            print(f"[fixture] ACCEPTED: no notes file resolved for row '{name}' -- its manifest is never read.")
            return 0
        ok, msg = check_reachability_manifest(None, found, repo_root, src_root, exclude)
        print(f"[fixture] resolved notes file(s): {', '.join(f.name for f in found)}")
        print(f"[fixture] {'ACCEPTED' if ok else 'REFUSED'}: {msg}")
        return 0 if ok else 1

    print("[fixture] ERROR: no fixture mode given. See run_fixture_mode() docstring.")
    return 2

FIXTURE_FLAGS = ("--check-manifest", "--check-command", "--check-row", "--resolve-notes")

if __name__ == "__main__":
    if "--self-test" in sys.argv:
        run_self_test()
    if any(f in sys.argv for f in FIXTURE_FLAGS):
        sys.exit(run_fixture_mode())
    parse_runway_and_verify()
