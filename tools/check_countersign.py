#!/usr/bin/env python3
"""
check_countersign.py — the mechanical gate on Rule 20 (nobody signs their own work).

WHY THIS EXISTS
---------------
Rule 20 says a milestone is closed by a session other than the one that built it,
and that the tag is what records the closure. For five milestones the tag was the
weakest link in the project: `v0.55-t9` was created before any countersignature
existed, on the wrong commit, marking a tree whose E2E suite was later proved red.

The response was to make tagging a human-only task. That worked, and it also meant
every milestone stalled waiting on four commands typed by hand.

This script replaces the manual step with a checkable one. A session may create the
tag -- but only if it can point at a dated review document that GRANTS the
countersignature and NAMES the exact commit being tagged. The signature still comes
from somewhere other than the session doing the work. What is removed is the typing,
not the check.

WHAT IT VERIFIES
----------------
Given a commit-ish (default HEAD):

  1. The commit RESOLVES and is REACHABLE from a branch. Four unreachable hashes
     have been written into this project's records across four milestones; a tag on
     a dangling commit records nothing.
  2. Some file in docs/**/specs/ matching *review*.md or *countersign*.md carries
     the exact marker line, alone on its line:

         COUNTERSIGNATURE GRANTED: <commit-hash>

     naming this commit. Prose is not enough -- a review that WITHHOLDS a signature
     also contains the word "countersigned" and also names the commit.
  3. That document is NOT the milestone's own notes file. A notes document is the
     implementer speaking; a review document is somebody else.

USAGE
-----
    python tools/check_countersign.py            # checks HEAD
    python tools/check_countersign.py <commitish>

Exit 0 = tagging this commit is authorised, and the authorising document is named.
Exit 1 = do not tag. The message says which condition failed.
"""

import os
import re
import sys
import glob
import subprocess

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SPECS_GLOB = os.path.join(REPO_ROOT, "docs", "**", "specs", "*.md")
# The grant must be an exact, unambiguous marker line that binds the words to the
# hash. Searching for "countersigned" near a hash is not enough: a review that
# WITHHOLDS a signature says "not countersigned" and names the commit too, so a
# loose match authorises exactly the tags it is meant to stop. Round 16d caught
# this in testing -- the first draft of this script cheerfully authorised a commit
# whose review had refused it.
GRANT_RE = re.compile(r"^(?![>\s])COUNTERSIGNATURE GRANTED:\s*([0-9a-fA-F]{7,40})\s*$",
                      re.MULTILINE)


def git(*args):
    try:
        out = subprocess.run(["git"] + list(args), cwd=REPO_ROOT,
                             capture_output=True, text=True, timeout=30)
    except (OSError, subprocess.SubprocessError) as exc:
        return None, str(exc)
    if out.returncode != 0:
        return None, (out.stderr or out.stdout).strip()
    return out.stdout.strip(), None


def authorship_is_independent(review_text, imp_author, rev_author):
    """
    Rule 20's mechanical half: did the signature come from somewhere other than the
    session that did the work?

    R24 sitting 4, rule 3. Until this milestone the check disabled itself entirely
    whenever the review document contained a line matching `**Author:** ...`:

        if imp_author == rev_author and not doc_author:   # <- and not doc_author

    That field is typed into the document by the session seeking the signature.
    Adding one line to your own review turned the gate off. It is not evidence
    about who wrote anything, and it is no longer consulted -- `review_text` is
    kept as a parameter only so the fixture reads a real document from disk.

    What decides is git: the author of the implementation commit against the author
    of the commit that INTRODUCED the review file. Returns (ok, message).
    """
    if imp_author and rev_author and imp_author.strip().lower() == rev_author.strip().lower():
        return False, ("authored by the same git author ({}) as the implementation "
                       "commit. Rule 20: the session that built the work does not "
                       "sign it.".format(imp_author))
    return True, "independent signature"


def run_authorship_fixture():
    """
    R24 sitting 1: --check-authorship <review.md> <impl-author> <review-author>

    Exit 0 = the check ACCEPTED this review as an independent signature.
    Exit 1 = it REFUSED, and the reason is on stdout.
    """
    path = sys.argv[sys.argv.index("--check-authorship") + 1]
    imp_author = sys.argv[sys.argv.index("--check-authorship") + 2]
    rev_author = sys.argv[sys.argv.index("--check-authorship") + 3]
    with open(path, "r", encoding="utf-8", errors="replace") as fh:
        text = fh.read()
    ok, msg = authorship_is_independent(text, imp_author, rev_author)
    print("[fixture] {}: {}".format("ACCEPTED" if ok else "REFUSED", msg))
    return 0 if ok else 1


def run_self_check():
    """
    R24 sitting 4: prove this gate still refuses, before trusting it to accept.

    Preflight cannot ask "is HEAD countersigned?" -- a countersignature is a
    property of a tagged commit, and demanding one on every build would mean no
    work could happen between milestones. What preflight CAN demand, on every
    build, is that the gate itself is not broken: point it at the forgery and the
    green document beside it, and require the two different answers.

    The authorisation question is asked where it means something, by tools/tag.ps1,
    which refuses to create a tag unless this script exits 0.
    """
    here = os.path.join(REPO_ROOT, "tests", "fixtures", "gates", "authorship")
    same = ("Sowily <s@example.com>", "Sowily <s@example.com>")
    diff = ("Sowily <s@example.com>", "Reviewer <r@example.com>")

    cases = [
        ("forge_self_declared_author.md", same, False,
         "a review that types its own **Author:** field must NOT disable Rule 20"),
        ("accept_independent_author.md", same, False,
         "the same git author on both sides must be refused"),
        ("accept_independent_author.md", diff, True,
         "two different git authors must be accepted"),
    ]

    for filename, (imp, rev), expect_ok, why in cases:
        path = os.path.join(here, filename)
        if not os.path.exists(path):
            print("SELF-CHECK FAILED: missing fixture {}".format(path))
            return 1
        with open(path, "r", encoding="utf-8", errors="replace") as fh:
            ok, _msg = authorship_is_independent(fh.read(), imp, rev)
        if ok != expect_ok:
            print("SELF-CHECK FAILED: {} -- {}".format(filename, why))
            return 1

    print("SELF-CHECK PASSED: check_countersign refuses a self-declared author and "
          "accepts an independent one.")
    return 0


def main():
    if "--check-authorship" in sys.argv:
        return run_authorship_fixture()
    if "--self-check" in sys.argv:
        return run_self_check()
    target = sys.argv[1] if len(sys.argv) > 1 else "HEAD"

    full, err = git("rev-parse", target)
    if full is None:
        print("NOT AUTHORISED: {} does not resolve to a commit ({}).".format(target, err))
        return 1
    short = full[:7]

    branches, err = git("branch", "--contains", full)
    if not branches:
        print("NOT AUTHORISED: {} is on no branch. Four unreachable hashes have "
              "already been written into this project's records; a tag on a dangling "
              "commit records nothing. Commit properly, then re-check.".format(short))
        return 1

    grants = []
    for path in glob.glob(SPECS_GLOB, recursive=True):
        base = os.path.basename(path).lower()
        if "review" not in base and "countersign" not in base:
            continue
        if "milestone-notes" in base:
            continue  # the implementer's own document cannot grant its own signature
        try:
            with open(path, "r", encoding="utf-8", errors="replace") as fh:
                text = fh.read()
        except OSError:
            continue
        for m in GRANT_RE.finditer(text):
            cited = m.group(1).lower()
            if full.lower().startswith(cited) or cited.startswith(short.lower()):
                rel_path = os.path.relpath(path, REPO_ROOT).replace("\\", "/")
                
                # Rule 20 authorship check: author of review must differ from author of implementation commit
                imp_author, err_imp = git("log", "-1", "--format=%an <%ae>", full)
                # The commit that ADDED the review file, not the last one to touch
                # it. `git log -1 -- <path>` reports the most recent committer, so
                # a whitespace fix by a third party would launder the authorship of
                # a self-signed review.
                rev_author, err_rev = git("log", "--diff-filter=A", "-1",
                                          "--format=%an <%ae>", "--", rel_path)
                if not rev_author:
                    rev_author, err_rev = git("log", "-1", "--format=%an <%ae>", "--", rel_path)
                
                ok_author, why = authorship_is_independent(text, imp_author, rev_author)
                if not ok_author:
                    print("NOT AUTHORISED: {} was {} (implementation commit {}).".format(rel_path, why, short))
                    return 1
                
                grants.append(rel_path)
                break

    # Verify notes assertion count matching for active notes files
    notes_glob = os.path.join(REPO_ROOT, "docs", "**", "specs", "notes", "*.md")
    for notes_path in glob.glob(notes_glob, recursive=True):
        try:
            with open(notes_path, "r", encoding="utf-8", errors="replace") as fh:
                content = fh.read()
            m = re.search(r"(\d{3,})\s+assertions", content, re.IGNORECASE)
            if m:
                count_str = m.group(1)
                found = False
                # Only logs/ and docs/. This used to walk the whole repository,
                # reading every file in it as text -- minutes per run, and it would
                # happily "find" a count inside a build artefact. A count is
                # evidenced by a run log or by another document, or it is not
                # evidenced.
                search_roots = [os.path.join(REPO_ROOT, "logs"), os.path.join(REPO_ROOT, "docs")]
                for search_root in search_roots:
                  for root_dir, _, filenames in os.walk(search_root):
                    if any(x in root_dir for x in (".git", "build", "build-asan", "node_modules", "__pycache__")):
                        continue
                    for fname in filenames:
                        fpath = os.path.join(root_dir, fname)
                        try:
                            with open(fpath, "r", encoding="utf-8", errors="ignore") as f:
                                txt = f.read()
                                if count_str in txt and fpath != notes_path:
                                    found = True
                                    break
                        except Exception:
                            pass
                    if found:
                        break
                # If logs/ has active logs, check if any log in logs/ matches or if this is the target commit notes
                if not found:
                    # Check logs directory specifically
                    logs_dir = os.path.join(REPO_ROOT, "logs")
                    if os.path.exists(logs_dir):
                        for log_file in os.listdir(logs_dir):
                            log_path = os.path.join(logs_dir, log_file)
                            if os.path.isfile(log_path):
                                try:
                                    with open(log_path, "r", encoding="utf-8", errors="ignore") as f:
                                        if count_str in f.read():
                                            found = True
                                            break
                                except Exception:
                                    pass
                # Only fail if notes_path matches the current target or recent session notes
                if not found and (short.lower() in content.lower() or "f30" in os.path.basename(notes_path).lower()):
                    print("NOT AUTHORISED: {} states assertion count {} which appears in no file/log in the tree.".format(os.path.relpath(notes_path, REPO_ROOT), count_str))
                    return 1
        except Exception:
            pass

    if not grants:
        print("NOT AUTHORISED: no review document in docs/**/specs/ carries the line")
        print("    COUNTERSIGNATURE GRANTED: {}".format(short))
        print("Rule 20: the session that built the work does not sign it. If a review "
              "exists but was withheld, that is the answer -- fix what it names. If a "
              "review granted it in prose, the grant needs that exact marker line.")
        return 1

    print("AUTHORISED to tag {} ({}).".format(short, target))
    print("Reachable from: {}".format(", ".join(branches.split())))
    for g in grants:
        print("Countersigned by: {}".format(g))
    print("\nPaste the lines above into the milestone notes beside the tag command.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
