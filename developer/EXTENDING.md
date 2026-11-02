# Extending Tocco: two worked examples

Tocco has two doors for adding musical capability. Pick by what you are making:

| You want to add | Door | Needs C++? | Needs a rebuild? |
|---|---|---|---|
| a musical **style**: how a part is re-voiced and re-timed, as choices a person picks | **style pack** (data) | no | no: install it from the app |
| a new kind of **musical move** Tocco does not have yet | **native musical operation** | yes | yes |

Both end in the same place: an *option* the person hears against the original in
**Review Musical Options**, then Keeps (one Undo) or Rejects. Neither one edits the song
directly. Both are reachable by a person (the Explore window) and by an agent (MCP)
through one shared service, so the two can never behave differently.

---

## Example 1: a style pack (declarative, no code)

The complete guide is [`style-packs/AUTHORING.md`](style-packs/AUTHORING.md). The two
packs in `assets/packs/` are its worked examples:
`assets/packs/swung-small-ensemble-comping/` (written from the guide and the checker with
no change to Tocco's code) and `assets/packs/straight-electronic-groove/`.

What you need to know before you start, in brief:

- **Schema and versioning.** A pack is a folder with `pack.json` (schema
  `tocco.style-pack.1`) and the files it lists, each with its SHA-256. Its `version` is
  three numbers and must change whenever any file changes. `operation_api`
  (`{"min": 1, "below": 2}`) says which version of Tocco's pack operations it was written
  for; Tocco refuses a pack whose range does not include its own (`kPackOperationApi` in
  `src/packs/StylePack.h`).
- **Validation.** `Options > Style Packs > Check without installing...` (or MCP
  `check_style_pack`) runs every check at once: schema, hashes, sounds named, every recipe
  step, and the pack's own demonstration (`demo_input.json` must produce exactly what
  `demo_expected.json` says, note count and fingerprint). Install only happens if every
  check passes; a refused install leaves nothing behind.
- **Commands and Undo.** A pack never touches the song. Each alternative becomes one
  option; Keep applies it as one command and one Undo.
- **Where it appears.** Explore window > *Style pack*, and MCP `list_style_packs`,
  `read_style_pack`, `request_musical_options` with `"operation": "apply_style_pack"`.
  No registration step: installing is registering.
- **Audio proof.** The checker proves the notes are repeatable. Whether they sound right
  is a listening job: install it and hear every alternative in Review before calling it
  musically accepted.
- **Migration and deprecation.** A kept option records the pack's id, version, SHA-256,
  seed and choices, so updating or removing a pack never changes what someone already
  kept. If the pack operations change incompatibly, Tocco will publish
  `tocco.pack-ops.2` with `operation_api` 2; packs that declare `"below": 2` keep loading
  in every Tocco that still provides version 1, and are refused by name, not
  misinterpreted, in one that does not.

**Proof it works without private knowledge:** in F75, an agent given only the authoring
guide, the two example packs and the two published tools wrote a new pack
(`blindauthor.offbeat-skank`, now `tests/fixtures/f75-blind-pack`). The checker refused
it three times with named problems, then accepted it, and it installed and produced
options. No Tocco code changed. Its questions are answered at the end of
`style-packs/AUTHORING.md`.

---

## Example 2: a native musical operation ("Turn the tune")

`src/theory/MelodyTurnOperation.cpp` is the worked example: it turns one melody line
upside down (every step up becomes the same step down), backwards (same pitches in
reverse order, on the same rhythm) or both. Read it alongside this section; it is about
250 lines and every part below points into it.

### What an operation is

A **pure function** from `OperationInput` (the selected passage, as notes and regions, and
the request's `hard_constraints`) to `OperationOutcome` (up to three options, each a list
of edits plus what changed, what stayed and calculated checks), declared in
`src/theory/MusicalOperations.h`. It reads no files, touches no song, starts no thread and
never runs on the audio thread. The service around it (`src/agent/MusicalOptions.cpp`)
gathers the passage from the live song, checks the song and selection revisions are
current, runs the operation, stores the result and turns a chosen option into a proposal.

**Keep it off the audio thread.** An operation produces *edits*, and the edits become a
command when the person Keeps them. Real-time code is never involved, so none of the
audio-callback rules apply to your arithmetic, and none of your code can cause a click.

### The five steps

1. **Write the function** in a new file `src/theory/<Name>Operation.cpp`:
   `OperationOutcome run<Name>Operation(const OperationInput&)`. Validate every field of
   `hard_constraints` first and refuse by name in `outcome.refusal`: a sentence that says
   what is wrong and what would work (`MelodyTurnOperation.cpp`, `readRequest` and
   `gatherLine`). Never round, guess or silently drop: if a request cannot be met exactly,
   refuse it, or leave that option out and say why in `outcome.unsupported`.
2. **Express each option as edits** with the helpers in
   `src/theory/MusicalOperationsDetail.h`: `updateEdit`, `addEdit`, `deleteEdit`. These
   are ordinary commands from the shared vocabulary (`update_midi_note` and friends), so
   Keep, Undo and edit protection work with no code of yours. At most
   `kMaxOperationEdits` (32) edits per option.
3. **Calculate the checks from the result**, never assert them. "Rhythm kept" in the example
   reads each edit back and compares it with the original note (`rhythmKept`). A check
   that is `true` by construction proves nothing.
4. **Describe it once** in a `MusicalOperationFamily` (`src/theory/OperationFamily.h`):
   its catalogue name, a menu label and a one-sentence purpose in plain words, a Help
   paragraph, its catalogue entry for agents, its `run` function, the questions the
   Explore window asks (named choices, never number boxes), how each check reads as a
   sentence, and which track role it may edit (`onlyRole`). See `melodyTurnFamily()` at the
   end of the example.
5. **Register it, in two places:**
   - add `all.push_back(<name>Family());` to `registeredFamilies()` in
     `src/theory/MusicalOperations.cpp`, and declare `<name>Family()` in
     `src/theory/OperationFamily.h`;
   - add `src/theory/<Name>Operation.cpp` to `TOCCO_CORE_SOURCES` in `CMakeLists.txt`.

   Your tests need one more line: add `tests/unit/test_<name>.cpp` to the `unit_tests`
   source list in `CMakeLists.txt` (next to `tests/unit/test_f76_melody_turns.cpp`).

   That is all the wiring there is. The family list feeds the MCP catalogue
   (`list_musical_operations`), the MCP tool description, the known-operation check and its
   refusal sentence, the Help text, the Explore window's menu, its questions and its check
   sentences. You do not edit `ExploreOptionsPanel.cpp` or `McpServer.cpp`.

### Schema and versioning

- Each catalogue entry carries `"version": 1`. Change the version when that operation's
  inputs, outputs or meaning change.
- The whole catalogue has `kMusicalOperationCatalogueVersion`
  (`src/theory/MusicalOperations.h`). It moves when the set of operations changes:
  F55 adding style packs moved it to `f55.catalogue.1`, F76 adding Turn the tune to
  `f76.catalogue.1`. Two tests pin it on purpose (`tests/unit/test_f54_stage1_operations.cpp`,
  `tests/e2e/test_mcp_e2e.py`); update them in the same change, with a comment saying why.
  The unit test also pins the exact **set of operation names** and the catalogue's 8 KiB size
  limit, so adding an operation always means adding its name there too.
- In a fork, name your catalogue versions so they cannot collide with upstream's, for example
  `<yourfork>.catalogue.1`, and bump the number each time your set of operations changes.
- Every kept option records the operation, its version and the catalogue version it came
  from, so history stays readable after the catalogue moves on.

### Migration and deprecation

- **Never change what an existing name means.** If an operation's behaviour must change
  incompatibly, add a new name (or bump that entry's `version` and keep accepting the
  old inputs), and say so in its catalogue entry.
- **Retiring an operation:** keep its name in the catalogue with a purpose that says it is
  retired and what replaces it, and make `run` refuse with that sentence, for at least
  one released version. Saved songs never depend on an operation existing: a kept option
  is already ordinary notes plus a record of where it came from.

### Proving it

Three proofs, each in the example's tests:

- **Arithmetic, by hand.** `tests/unit/test_f76_melody_turns.cpp` writes the melody and
  the expected turns by hand in its header comment (C4 D4 E4 F4 G4 upside down around C4
  is C4 A#3 G#3 G3 F3) and never calls production code to work out what it expects.
- **The surfaces.** The same file opens the Explore window, picks *Turn the tune* from the
  menu, finds options and reads the check sentences; and
  `tests/e2e/test_f76_melody_turns.py` is an agent that learns the operation from
  `list_musical_operations` alone, runs it and keeps one option.
- **By ear (audio proof).** The `[audio]` case keeps the upside-down turn, renders the song
  offline and measures every note's pitch (YIN, `src/engine/PitchAnalyzer.h`): each must
  sound within 5 cents of the hand-computed frequency. Then one Undo restores the melody.
  Measure whatever *your* requirement predicts: pitch for a pitch move; for a length or timing
  move, loudness (RMS) in the window that should now be silent. Measure it **before** Keep as
  well, so the test can see the change and could fail.
- The agent-route test drives `Tocco_testing.exe`, which building `unit_tests` does not
  rebuild. Build it too:
  `pwsh -File run.ps1 -TimeoutMinutes 120 cmake --build build --config Release --target Tocco_testing`,
  and point the e2e at it with `TOCCO_TEST_EXE` (an absolute path).
- The window's test helpers are on `ExploreOptionsPanel` (`src/ui/ExploreOptionsPanel.h`):
  `familyCombo()`, `choice(i)`, `choiceQuestion(i)`, `findOptions()`, `optionCombo()`,
  `resultText()`, `purposeText()`. Pick your family **by its menu text**, not by a number:
  menu ids after the first four follow the order of the registration list.

**Make it able to fail.** Remove your `all.push_back(...)` line and rebuild: every one of
those tests must go red, saying the operation is unknown. Rebuild `Tocco_testing` too if you
want the agent test to go red with them. F76 ran exactly that plant; the record is in its
milestone notes. One reading trap: during a plant, `tools/run_suite.ps1` prints
`shard NN 1/1 ok (exit 1)` per shard. "ok" there means *every registered case ran*, not that
it passed; the `case failures` line and the run's `EXIT:` say red.

### Things this guide had to discover (so you do not)

- Before F76, adding an operation meant editing seven places by hand, two of them in the
  Explore window and one in the MCP server. If you find a place that still names
  operations one by one, that is a bug: report it.
- `track_roles` decide which tracks an operation may edit. A track nobody assigned a role
  is editable by every operation; `"fixed"` is never edited; set `onlyRole` if your
  operation should only touch, say, `melody` tracks.
- Drum tracks are not offered to operations unless the family sets `editsDrummerTracks`.
- The panel shows a check only if the family gives it a sentence in `checkWords`
  (`register_low_observed` / `within_register` are shared and already have one).
- **"The selected notes"** an operation sees are the passage's notes that are editable and not
  preserved: `PassageNote::editable && !preserved`. A note that runs past the end of the
  selected range is marked not editable by the service. Preserved notes neither change nor
  count as neighbours.
- **Pass each note's own cents** to `updateEdit` (`n.cents`). Passing `0.0` silently retunes a
  note that sits between piano keys. The example refuses tuned notes anyway, but copy the
  safe form.
- At most 32 edits per option (`kMaxOperationEdits`); refuse a larger selection by name.
- The service does not stop an edit from reaching past the end of its region. If your move can
  lengthen or move notes (joining notes across regions, say), decide and test what happens at
  a region boundary.

---

## Where to go from here

- Building and testing: [`BUILDING.md`](BUILDING.md).
- How the parts fit and why the guards exist: [`ARCHITECTURE.md`](ARCHITECTURE.md).
- What works, what does not, and known debt: [`CAPABILITIES.md`](CAPABILITIES.md).
- Forking, licence and contributions: [`../CONTRIBUTING.md`](../CONTRIBUTING.md).
