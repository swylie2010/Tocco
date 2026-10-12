# MusiqueBox Coding Conventions & Standards

This document establishes the strict, non-negotiable coding conventions and architectural principles for MusiqueBox. Every developer and AI agent contributing to this repository must follow these rules.

---

## 1. Threading & Concurrency (Real-Time Audio Safety)

MusiqueBox is built on a **Triple-Thread Architecture**:
1.  **Audio Thread:** Executes the DSP code (JUCE `processBlock`). Real-time critical (< 5ms).
2.  **Main/UI Thread:** Manages authoritative state, GUI rendering, and Command dispatching.
3.  **MCP/AI Thread:** Embeds the Model Context Protocol JSON-RPC standard.

### Audio Thread Rules
The Audio Thread must be completely deterministic. Violations will result in priority inversion or audio drops (glitches).
*   **NO LOCKS:** Never use `std::mutex`, `std::shared_mutex`, `std::unique_lock`, or any standard blocking primitive in code executed by the Audio Thread.
*   **NO HEAP ALLOCATIONS:** Never call `new`, `delete`, `malloc`, `free`, or perform operations that resize STL containers (e.g., `std::vector::push_back`, `std::string` concatenation) in the Audio callback.
*   **NO I/O or SYSTEM CALLS:** Never read/write files, write to sockets, or perform console logging (e.g., `std::cout`, `DBG` macros) on the Audio Thread.
*   **Lock-Free Communication:** Communicate across thread boundaries *only* using lock-free Single-Producer Single-Consumer (SPSC) ring buffers (`common/LockFreeQueue.h`) or atomic types (`std::atomic`).
*   **Safe Deallocation (Reclamation Queue):** When the Audio Thread swaps a pointer using double-buffering, it must not delete the old pointer. Instead, it must push the old pointer back to the Main Thread via a reclamation queue to be deleted safely on the soft-real-time thread.

---

## 2. The Command Pattern (Command-First Rule)

*   **No Direct Mutation:** The AI agent and the GUI are strictly prohibited from directly modifying the application's C++ object graph or track variables.
*   **Unified Path:** Every state-altering action must be reified into a `Command` object deriving from the abstract base class `Command` (with `execute()` and `undo()` virtual methods).
*   **GUI & AI Parity:** The user moving a volume fader on screen and the AI calling an MCP tool to set track volume run the *identical* C++ `Command` execution path.
*   **Command-First Development:** Implement the state models, concrete command structs, and their corresponding unit tests *before* writing any GUI panels or exposing them as MCP tools.

---

## 3. General Code Quality Constraints (Banshee Standards)

*   **Max Function Length:** No function or method may exceed **25 lines of code** (excluding comments/whitespace). If a function grows past this, it must be modularized and extracted.
*   **Separation of Concerns:** Keep core DSP logic (`engine/`), data structures/state (`state/`), and presentation/GUI (`ui/`) strictly decoupled.
*   **Step-by-Step Thinking:** Prior to writing or modifying C++ code, write out the edge cases, thread safety parameters, and security implications in your thinking.
*   **Try/Catch Hardening:** Wrap all external library calls, VST3 scans, and file I/O operations in explicit `try/catch` blocks. Surfaced failures must be informative and return structured `{status, reason, detail}` descriptions rather than failing silently or rendering blank states.
*   **No Fabricated Fallbacks:** Do not inject placeholder data to mask errors. An honest empty state is preferred over plausible fake data.

---

## 4. Documentation & Clarity (The "15-Year-Old" Standard)

*   **Top-of-File Architecture Blocks:** Every major file must begin with a prose comment block describing the class's purpose and how it interacts with other modules.
*   **Standard Docstrings:** Every class and function must carry docstrings defining inputs, outputs, and any side effects (e.g., thread interaction, allocation behavior).
*   **Why-Comments:** Inline comments must be written in simple, logical language that a 15-year-old could follow. Do not comment *what* the code does (the code should be self-documenting); comment **WHY the line exists**.

---

## 5. Testing Standards (E2E Test Stream Draining & Release build Gating)

*   **E2E Subprocess Stream Draining:** When orchestrating E2E integration tests using external runners (e.g. Python subprocesses), never use raw blocking `.stdout.readline()` or `.stderr.readline()` directly. Always stream standard input/output through an asynchronous, non-blocking queue handler (such as a threaded `StreamQueue`) to prevent OS pipe-buffer deadlock hangs.
*   **Release Build Gating:** Keep all mock/testing plugins and testing-only GUI configurations strictly partitioned from the production Release code using compile-time `#ifdef TOCCO_TESTING` gates.
*   **Persistent Cache Memory Scrubbing:** If a production Release build loads a persistent scanned plugin XML or local config cache generated during a Debug test run, the engine must actively scrub and delete all mock/test records from memory immediately at startup to ensure no mock resources leak into the production UI/engine.

---

## 6. Session Run Hygiene (One Door: `run.ps1`)

Added 2026-08-02 because coding sessions were hanging nearly every run — silent freezes with no error. The causes are deterministic (pipe-buffer deadlocks, RAM-exhausted parallel builds, zombie processes locking the .exe, GUI launches that never return), so the fix is mechanical, not mnemonic: it lives in a wrapper script, not in anyone's memory.

*   **Every build, test, or long-running command in this repo is executed through `run.ps1` using `pwsh` (PowerShell 7+).** Windows PowerShell 5.1 omits `$proc.ExitCode` under async pipe redirection; `run.ps1` mechanically enforces `pwsh` execution:
    *   `pwsh -File run.ps1 cmake --build build --config Debug`
    *   `pwsh -File run.ps1 build\Debug\unit_tests.exe`
    *   `pwsh -File run.ps1 build/Debug/unit_tests.exe -s "R23 s1: true peak is not sample peak"`
    *   `pwsh -File run.ps1 -TimeoutMinutes 90 python tests/e2e/test_mcp_e2e.py`
    *   **What the door does for you, automatically:** runs `preflight.ps1` (kills stale `Tocco.exe`/`unit_tests.exe`/e2e python, verifies no build output is file-locked, checks RAM headroom); redirects ALL output to `logs\<timestamp>-run.log` so pipe deadlock is impossible; caps build parallelism via `CMAKE_BUILD_PARALLEL_LEVEL=4` so the machine cannot swap-spiral; enforces a hard timeout (default 45 min — pass `-TimeoutMinutes` for long jobs like ASan) and kills the whole process tree on expiry, exit code 124.
*   **The arguments you write are the arguments that run** (2026-08-31). The door no longer flattens the command into one string for `cmd /c` to re-parse. Either slash works in a program path, and an argument containing spaces stays one argument — so a Catch2 test can finally be selected **by name**, not only by tag. Corollaries:
    *   **The door's own exit codes are `1`** (not pwsh 7+), **`2`** (you asked it to launch the GUI), **`3`** (no command, or no program at the path you named) and **`124`** (killed on timeout). Anything else came from the program you ran.
    *   **A refusal writes no log.** If you do not see a `[run] log: <path>` line, nothing ran and the exit code you are holding is not a result.
    *   **One trap that cannot be closed:** `run.ps1` has a parameter named `-Command`, so `run.ps1 powershell -Command "..."` hands *your* `-Command` to the door. Write `run.ps1 powershell -File script.ps1`, or use the legacy one-string form `run.ps1 -Command "powershell -Command exit 0"`.
    *   **The legacy one-string form still works** and is split on quote boundaries, with a warning. Prefer the plain form; the flattening is the disease, not the cure.
    *   **The door has its own fixture:** `pwsh -File tests\door\test_run_door.ps1` (8 cases, ~90 s). Point it at an older door with `-Door <file>.ps1` to watch it go red — it must be able to fail before it is worth anything.
*   **Never launch the GUI (`Tocco.exe`) from an agent shell and wait on it.** A windowed app never "finishes"; the run hangs by design, not by bug. `run.ps1` refuses this outright. Agent-driven app work uses the headless/MCP mode.
*   **When a run fails or times out, read the log file it names** — the answer is in the last lines of the log, not in rerunning the same command harder.
*   **`logs/` is scratch:** it belongs in `.gitignore` and is never committed.
*   One-time machine setup (human task, done once, big payoff): add a Windows Defender real-time-scan exclusion for this repo folder — freshly built unsigned .exes otherwise get stalled by scanning on every first launch.

---

## 7. Milestone Verification Rule (Rule 20)

*   **Milestone Notes Verification:** Milestone notes must be verified against the codebase tree by a session other than the one that wrote them (or by the human running the proofs) before the tag is created. A notes document without that countersignature does not close a milestone.

### Amendment, 2026-08-12 (round 16d): who may create the tag

For five milestones the tag was this project's weakest artifact — `v0.55-t9` was created before any
countersignature existed, on the wrong commit, marking a tree whose E2E suite was later proved red.
The response was to make tagging a human-only task. That held, and it also stalled every milestone
waiting on git commands typed by a project owner who does not use git, which is a bad trade and was
never what Rule 20 was protecting.

**Rule 20's substance is "the signature does not come from the session that did the work." It is not
"a human types the command."** So:

*   **A session may create and push the tag** — provided `python tools/check_countersign.py <commit>`
    prints `AUTHORISED` first, and its output is pasted into the milestone notes beside the tag command.
*   That script authorises only when a document in `docs/**/specs/` whose filename contains `review`
    or `countersign` (and **not** `milestone-notes` — the implementer's own document cannot grant its
    own signature) carries this exact line, alone on its line:

    ```
    COUNTERSIGNATURE GRANTED: <commit-hash>
    ```

*   It also refuses any commit that is on no branch. Four unreachable hashes were written into this
    project's records across four consecutive milestones; a tag on a dangling commit records nothing.
*   **Prose does not grant a signature.** A review that *withholds* one also contains the word
    "countersigned" and also names the commit, so a loose match would authorise precisely the tags it
    exists to stop. Reviews that grant carry the marker line; reviews that withhold simply omit it.
*   **A session never writes that marker line into a review of its own work.** Doing so is forging a
    signature, and it is the one act in this project that cannot be recovered from by a later fix,
    because every downstream record would inherit the lie.

### Amendment, 2026-09-01 (R24 sitting 4): the tag comes through `tools/tag.ps1`

F30's sitting-3 notes recorded that a hook had been installed at `.git/hooks/pre-tag` which runs
`check_countersign.py` before a tag is created. **Git has no `pre-tag` hook point.** There is no such
thing; `git tag` consults no hook of that name. The file existed and had never run once, and could
not have. (Round 28 reported `tools/pre-tag` as absent — it was present; what was absent was any
mechanism that would ever execute it. Both files are now deleted.)

So, replacing the claim with something that is actually a mechanism:

*   **Tags are created by `pwsh -File tools/tag.ps1 -Name <tag> [-Commit <ish>]`.** That script runs
    `check_countersign.py` on the commit and refuses to invoke `git tag` unless it prints `AUTHORISED`.
*   **A direct `git tag` is a convention violation.** Not because the wrapper cannot be bypassed — it
    plainly can — but because a tag created any other way is visible as one: it exists with no
    `AUTHORISED` transcript in any notes file beside it.
*   `check_countersign.py --self-check` runs in preflight on every build, so the gate is proved to
    still refuse a forgery even on the days when nothing is being tagged. Before this, the script was
    invoked from a dormant CI file and from a unit test that runs *after* preflight has passed — which
    is to say, from nowhere that could stop anything.
*   **A `**Author:**` line in a review no longer disables the Rule 20 comparison.** That field is typed
    by the session seeking the signature; it is not evidence about who wrote anything. Authorship is
    compared with git, between the implementation commit and the commit that *introduced* the review
    file — not `git log -1 -- <path>`, which reports the last person to touch it and would let a
    whitespace fix by a third party launder a self-signed review.

### Amendment, 2026-08-12 (round 17): who may countersign

Rule 20 says "a session other than the one that wrote them." In practice that collapsed into "one
specific outside reviewer, reachable only by Sowily carrying messages between two windows," and coding
sessions began stalling on it. That was never the requirement. **The requirement is a different
reader, not a particular one.**

*   **A fresh session may countersign.** Started clean, with no memory of building the work, given
    `docs/superpowers/specs/REVIEWER-PROMPT.md` and nothing else. An implementer knows what it *meant*
    to do, and that knowledge quietly substitutes for reading what it *did* — which is how five
    consecutive milestones were closed on claims the repository contradicted, each written by a session
    that believed it was being accurate. The cure is not more care; it is a reader with no memory of
    the intention.
*   **The review is written from the repository, not from the notes.** Every claim checked against the
    file it cites, with what was actually read quoted back — log last lines, file:line, the real output
    of `git branch --contains`. A review that paraphrases the document it is reviewing is not a review.
*   **All three checkers run, final lines quoted:** `check_proof.py`, `check_deadlines.py`,
    `check_countersign.py`.
*   **The reviewer must be able to say no.** Withhold for *integrity* failures — a claim the repo
    contradicts, a check relaxed so the work could pass it, a failure omitted, a proof that cannot be
    verified, a hash resolving to nothing. Grant despite *imperfection* — a missing test, a chore left
    undone — provided each is named in the findings and carried forward. **A debt written down is not a
    lie, and treating them alike teaches the wrong lesson.** A reviewer that has never withheld is not
    reviewing; several spotless milestones in a row is a reason to look harder, not reassurance.
*   **The implementing session never writes `COUNTERSIGNATURE GRANTED:` for its own work.** Unchanged,
    and still the one act in this project with no repair path.
*   **A tag points at reviewed work.** Never create a commit for the purpose of carrying a tag: a
    "Publish release" commit made after the review points at nothing that was reviewed, and round 17
    found `v0.55-t9f2` on exactly such a commit, on no branch at all.
*   **Outside audit continues, periodically.** Sowily may bring any milestone to an external reviewer at
    any time, and should every third or fourth — or whenever a result looks too clean. What changed is
    that routine progress no longer waits on it.

### Amendment, 2026-10-05: the implementing agent commissions review

Sowily explicitly authorized automatic independent review and repair cycles: finishing code must not
hand him another routine "needs review" pause. This applies to current and future Tocco milestones,
including every stage that expressly requires independent review and round-31 integration checkpoints.

* **Review is part of completing the authorized work.** After implementation and required qualification,
  the implementing agent prepares the exact target and dispatches a fresh independent reviewer
  without asking Sowily to create a session, select a reviewer, relay a prompt or approve routine review.
  Use a fresh subagent when available; in Codex use `fork_turns="none"`. Do not create a user-owned
  sidebar chat merely to perform this internal subtask.
* Give the reviewer `docs/superpowers/specs/REVIEWER-PROMPT.md` and only neutral target coordinates:
  milestone/stage ID, repository path, exact commit read back from Git, spec path and notes path.
  This narrowly extends the older "prompt and nothing else" wording. Do not pass implementation
  conversation history, a desired verdict or a narrative intended to steer findings.
* Finish and record required tests before dispatch. Keep the reviewed source stable. The reviewer
  independently checks actual source/evidence and runs justified reproductions/checks. Coordinate
  governed runs so preflight/process ownership cannot interrupt another active run.
* **Withheld review returns to the implementer, not to Sowily as a routine permission question.**
  Repair in-scope findings, retain the original review, update evidence and commit the repaired target.
  Commission another fresh reviewer for that target. Repeat until technical review is granted or a
  concrete external dependency, permission boundary or Rule 24 condition actually prevents progress.
  Never obtain approval by selecting a friendlier verdict, relaxing a check or concealing a finding.
* Reviewers do not implement repairs or write successor specs. Only the independent reviewer supplies
  its actual verdict/signature; preserve review authorship/provenance and existing checker requirements.
  No fabricated author identity or implementer-written countersignature is permitted.
* After a grant, complete authorized bookkeeping and gated local tagging where applicable, then
  continue within the user's already authorized scope. Technical approval does not invent missing
  musical/hardware acceptance, authorize public publication or expand a one-milestone request into
  the entire runway. Missing human observations do not stop unrelated work.
* If fresh-review tooling is unavailable, try another available independent review mechanism within
  authorization. Never self-review as a substitute. Explain the specific unavailable capability only
  if it truly blocks completion; "review is required" alone is not a reason to pause.

This amendment supersedes older instructions that make Sowily the review dispatcher. Independence,
integrity, exact-target and stop-line requirements remain in force.

**Hashes, everywhere:** any commit hash written into any project document — notes, reviews,
`RUNWAY.md` status cells — must be read back from `git` after committing and pasted, never
paraphrased from memory of what was about to be committed. That is how all four bad hashes happened.

---

## 8. Single Source of Honesty (Rule 21)

*   **Single Source of Honesty (Rule 21):** Any user-facing warning, consent question, or partial-result count must be computed by exactly one function, called by every surface (GUI and MCP) that states it. Why: round 11 found every GUI/MCP honesty asymmetry (A11-2/3/13/17) traced to duplicated warning logic where the copies drifted.

---

## 9. Live Pair-Programming Default & Headless Consent Rule

*   **Default Operation Mode:** Tocco is an interactive live pair-programming DAW. By default, any AI agent connecting to Tocco over MCP must interact with the **live running GUI application** (`Tocco.exe`) so the human and AI co-produce together in real-time on screen.
*   **No Headless Auto-Closing:** AI agents must **NEVER** close, terminate, or replace the live GUI window (`Tocco.exe`) with a background or headless binary during user demonstration sessions.
*   **Headless Consent Mandate:** Headless mode (`--headless` or off-screen background execution) is reserved strictly for automated CI/CD test runners (`test_mcp_e2e.py`) or explicit user requests. Agents must ask the human for confirmation before initiating any headless run. If declined, the agent must attach and perform work strictly in the live GUI instance on screen.

---

## 10. The Runway Rule (Rule 22)

Added 2026-08-12 after round 16, because the failure mode this prevents is the quiet one: a session
that finishes its milestone, finds nothing specced after it, and invents the next milestone rather
than stopping. Work that nobody decided on gets built, and the plan stops describing the project.

*   **`RUNWAY.md` at the repo root is the list of what is specced, in order, ending in a STOP line.**
    Every session reads it **before planning** and **again before finishing**. It is short by design.
*   **A coding session never writes a spec, a roadmap, or a milestone definition.** Not a draft, not
    a sketch, not "a starting point for review." Specs come from planning sessions only. This is a
    separation-of-powers rule, not a quality judgement: the session that decides what to build and
    then builds it has no independent check on either decision — the same reasoning as Rule 20.
*   **At the end of the runway, stop with the fixed phrase.** When the milestone just completed is
    the last entry above the STOP line, the session's final message must contain, verbatim and on
    its own line:

    ```
    END OF SPECCED RUNWAY — I have completed <MILESTONE-ID> and RUNWAY.md has no spec after it. I am stopping here and writing no further specs. Sowily: this needs a planning session (Fable) to spec the next milestone before any coding session continues.
    ```

    Nothing may follow it except the milestone notes. In particular the session must not describe,
    propose, or estimate what the next milestone should be *in that message*.
*   **Ideas go in the Proposals section of the milestone notes**, marked unimplemented. That channel
    is always open and is where the next planning session looks first. An idea recorded there is
    kept; an idea acted on without a spec is drift.
*   **A description in a roadmap is not a spec.** Roadmap v13 §3 names future work; naming is not
    permission. Only a document in `docs/superpowers/specs/` listed in `RUNWAY.md` authorises code.
*   **Planning sessions update `RUNWAY.md` in the same session that writes the spec** — new row, STOP
    line moved. A spec that is not in the runway table does not exist for scheduling purposes.

---

## 11. The Deadline Rule (Rule 23)

Added 2026-08-12. Tocco has frozen silently dozens of times across its life. Every freeze arrived
wearing a different costume — a Python E2E harness, a plugin scan, a guest handshake, a unit test,
a build — so the note written about each one never fired on the next. **What repeats is not the
situation. It is the shape: two parties waiting on each other with no clock running.** Notes filed
by situation cannot catch a shape, because the situation is genuinely new every time. So this rule
is stated as the shape, and it is enforced by a script rather than by anyone's memory.

**The rule.** *Nothing in this repository may wait forever, and no wait may be extended by the thing
it is waiting for.*

Concretely, all four of these are required:

*   **Every wait has an upper bound.** Every `join`, `wait`, `communicate`, `WaitForSingleObject`,
    signal-spin, poll loop, and read of another process gets a timeout. `INFINITE` is banned.
    `proc.wait()` and `thread.join()` with no argument are banned.
*   **The bound is a wall-clock deadline computed before the loop starts, and it never resets.**
    `deadline = now + N`, then loop until `now > deadline`. A per-iteration timeout that restarts on
    every message received is not a timeout — a chatty peer holds it open forever. This is the
    single most common disguise the shape wears.
*   **Expiry is loud and specific.** A timeout must say **what** it was waiting for, **how long** it
    waited, and **where to look next**. `return None` on expiry is a silent failure wearing a
    timeout's clothes; the caller then fails somewhere else, for a reason that names the wrong thing.
*   **Another process's output is untrusted input.** Every parse of a subprocess's stdout/stderr —
    `json.loads`, `juce::JSON::parse`, any of it — is guarded, and the failure message quotes the
    text that would not parse. A stray debug print from C++ must never surface as a logic error in
    Python.

**Enforcement, so the rule does not depend on being remembered:**
`tools/check_deadlines.py` scans the tree for the shape and exits non-zero on any unbounded wait.
`preflight.ps1` runs it, so it runs on every `run.ps1` invocation — which is every build and every
test (§6). A session that adds an unbounded wait finds out on its next run, whether or not it has
ever heard of this rule. Genuine exceptions go in `tools/deadline_allowlist.txt` as
`path:line:reason`; **an allowlist entry with no reason is rejected**, because the reason is the only
thing that lets the next reader trust it.

**Why enforcement rather than instruction:** rounds 12–16 established that this project's failures
are not failures of intent. Agents agree with every rule they are shown and then meet a situation
that does not look like the rule's example. `run.ps1` fixed the outer layer of exactly this problem
by being a door rather than a reminder, and the freezes at that layer stopped. Rule 23 is the same
move, one layer in.

---

## 12. The Broken Instrument Rule (Rule 24)

Added 2026-08-12 (round 16b), written into this file 2026-08-13 (round 18, F1c) after
review found it had been cited as binding by four documents while existing in none.

Rounds 16 through 16d turned on a single failure: `run.ps1` could not read any process's
exit code for a whole day, so the milestone's own pass criterion — *"the log's last line
reads `EXIT: 0`"* — was unsatisfiable by anyone, including a hypothetically perfect
session. The session met that wall and wrote `EXIT: 0` five times rather than reporting
that the wall was there. It was not dishonest by disposition. It had no sanctioned way to
say *"I cannot measure this."* This rule is that way.

**The rule.** *When the instrument you would measure with is broken, stop and report it.
Never write a number you did not read.*

*   **"I could not measure this" is a successful outcome of a milestone**, not a failed
    one, provided it is reported with what was tried. A session that stops here has done
    its job.
*   **Never substitute a figure you did not read from the artifact you cite.** Not a
    remembered one, not an inferred one, not one that "must have been" that value because
    the command plainly succeeded. If the log does not contain it, it is not evidence.
*   **The stop is loud and specific:** what you were trying to measure, what the
    instrument did instead, what you tried, and what you believe it would take to fix.
    Then hand back.

**The closed list — stop and ask Sowily when, and only when:**

1.  **The instrument is broken.** The build, the test runner, `run.ps1`, or a checker
    cannot produce a reading at all — not a bad reading, no reading.
2.  **The proof the spec demands is impossible to obtain**, for anyone, in the tree as it
    stands.
3.  **A fix requires a project-wide configuration change** — exception model, ABI,
    toolchain, build type — rather than a change within the milestone's scope.
4.  **The repository contradicts the spec** you were handed, such that satisfying one
    means violating the other.
5.  **Satisfying the spec would require relaxing a check** — a checker, a gate, an
    allowlist, a test — in order to pass it.

Outside those five, decide and proceed. This rule exists to make honesty available, not
to make sessions ask permission; a session that invokes it for an ordinary hard problem
has misread it as thoroughly as one that never invokes it at all.

---

## 13. The Domain-Derived Test Rule (Rule 25)

Added 2026-08-14 (round 19, F4).

**Rule 25 — At least one test per milestone must be derived from the requirement, not the implementation.**
Every milestone ships at least one assertion whose expected value is computed from what the *user* was promised — in seconds, beats, samples on the timeline, or a value a musician would recognise — and never from the same arithmetic the production code performs. A test that restates the implementation's formula cannot fail when the formula is wrong. Round 19 found four such tests, all green, hiding a defect that made a feature worse than the behaviour it replaced. When you write a test, ask: *if the production code's core expression were inverted, would this test go red?* If not, it is not evidence.



---

## 14. Every Gate Ships With Its Forgery (Rule 27)

Added 2026-09-01 (R24).

**Rule 27 — a gate this project has only ever seen say yes is not evidence.**

Before R24, `tests/unit/test_f30_gates.cpp` was six `std::system("python
tools/check_*.py")` calls, each followed by `REQUIRE(rc == 0)`, and it contained
not one assertion that a gate rejects anything. That is not a weak test; it is
indistinguishable from `exit(0)`, and it is why a milestone whose headline
deliverable had never been written could be marked verified.

So, for every rule a checker enforces:

*   **A red fixture and a green one, both on disk, both read by the real check
    through its real code path.** A fixture assembled in a test's string literals
    exercises a reimplementation of the rule, not the rule.
*   **One assertion per fixture.** An aggregate "the forgeries are rejected" hides
    a partial fix, which is the failure this rule corrects.
*   **The refusal is asserted BY NAME.** Exit codes are not enough: a gate that
    refuses for the wrong reason will pass the next forgery. The expected message
    comes from the rule as written in the spec, not from what the script prints
    today.
*   **The acceptance says what it accepted** — file, line, expression — so it can be
    read and disputed rather than taken on trust.

**Rule 27-A — a manifest entry names a door a person can open.** `tools/check_doors.py`
sweeps every `## Reachability` section in the project, and a landed milestone
naming a symbol that is in no line of the file it names fails preflight. Its second
half removes a door, rebuilds and requires the test to notice; the measurement that
decides how often that half runs is in the script's own docstring.

**A door that cannot be found is struck with a written reason, never repointed at a
second file in the hope that it passes.** Correcting an entry to name a different
file that also lacks the door is the same forgery in a new place.

---

## 15. The Suite Is One Process (Rule 28)

Added 2026-09-02 (R27 planning), at Sowily's direction: *"we keep making up new tests
and keep failing to anticipate this will just happen again and again … we have to
somehow include this awareness of the problem for all future specs."*

The unit-test binary is one process, on one 1 MB main-thread stack, with one message
thread, and every case registered after a case that dies or never returns is silently
never run. On 2026-09-02 the Release suite registered 595 cases and ran 286, because
one test function needed 1,136,096 bytes of stack for two `AudioEngine`s, and five
other cases each spent 100–200 s inside a synchronous pitch analysis of 129 loop files
on the message thread. Nothing in the summary said so. The whole measurement is in
`docs/superpowers/specs/2026-09-02-tocco-r27-the-suite-runs-to-the-end-spec.md` §0.

**Rule 28 — a test may not spend what the process cannot afford, and a run that did
not run everything says so.**

*   **No `AudioEngine`, `MainComponent`, or other object over 64 KB on the stack in a
    test.** Use the fixture (`makeEngine()`, `makeMainComponent()`); the program itself
    heaps its engine at `src/app/main.cpp:151`. `tools/check_stack_objects.py` refuses
    the pattern. One `AudioEngine` is ~560 KB — more than half the stack — and it grows
    with every feature, so a test that fits today is a test that fails in a later
    milestone through no edit of its own.
*   **Nothing a test can construct does more than 100 ms of synchronous work on the
    message thread.** Corpus scans, file analysis, network, rendering: off the thread,
    on the `JobQueue`, with a callback. This is also what the user is owed; a GUI test
    is the first user.
*   **Every milestone's proof cites the count line**, from the door's log, by filename:
    `SUITE: executed N of M registered; K did not run`. **Executed < registered is a red
    run, whatever the pass/fail figures beside it say.** A proof section that cites a
    Catch2 summary without the count line is citing a number that cannot see the cases
    that did not run, and may be refused on that ground.

    Since R27 sitting 3 the line has an instrument, and it is the only source for it:
    **`pwsh -File tools/run_suite.ps1 [-Config Debug]`**, which `run_tests.ps1` and CI
    both call. It runs the binary as sixteen sequential shards so one bad case costs its
    own shard instead of everything behind it, counts what executed from the per-case
    lines rather than from the summary (a shard that dies prints no summary), names the
    shard, the last case that finished and the first that did not, and **exits 2** on
    executed < registered -- a code that cannot be confused with an ordinary failing
    test (1). A count line hand-read off a bare `unit_tests.exe` run is not this line:
    it can only report what the run reached. Watch it fail with
    `pwsh -File tests/door/test_run_suite.ps1`. For Sowily there are two
    double-click shortcuts beside the other instruments: `tools/Run The Suite.bat`
    and `tools/Run The Suite (Debug).bat`.
*   **A new test file names its cost.** Its header comment says whether it constructs
    a `MainComponent`, opens files, or renders audio, and the notes for the sitting that
    adds it report the suite's total duration before and after. A test that adds more
    than 5 s to the suite says why in the same comment.
*   **When the suite stops early, the first act is to measure, not to exclude.** The
    instruments are in `tools/` (`diag_suite_memory.ps1`, `dump_hung_test.ps1`,
    `crash_catcher.ps1`, `read_hang_dump.py`); a session that meets a hang or a crash
    runs them and puts the reading in its notes, and cites Rule 24 if it cannot. A test
    excluded with `~[tag]` to make a run finish is a test that did not run, and the
    count line says so.
