# How Tocco is put together

A map for someone about to change Tocco. Each section says where the code is, who owns
the data, and **why the guard that will get in your way exists**. Most guards here were
added after a real failure; that failure is named so you can judge whether your change
re-opens it.

Tocco is a desktop DAW in C++20 on JUCE, with an MCP (Model Context Protocol) server
built in so an AI agent can operate it as a first-class user. About 120,000 lines of
source under `src/`, about 265 unit-test files under `tests/unit/`, about forty end-to-end
drivers under `tests/e2e/`.

```
              person                          agent (MCP, JSON-RPC over stdio)
                 |                                         |
        src/ui  (window, panels)                   src/agent/McpServer
                 \                                         /
                  \-- the same Command, the same service --/
                                     |
                       src/state  ProjectState + Command + UndoStack
                         |                 |                  |
             immutable snapshot      src/engine/JobQueue   src/shadow (save/load JSON)
                         |           (heavy work, bounded)
                 src/engine/AudioEngine  ->  audio device
                 (real-time thread)
```

## 1. The song and every change to it (`src/state/`)

- **`ProjectState`** (`src/state/StateModels.h`) is the whole song as plain values:
  tracks, regions, notes, automation, tempo and meter maps, selection, metadata.
  It lives on the message (GUI) thread. Nothing else mutates it.
- **Every mutation is a `Command`** (`src/state/Command.h`): `execute`, `undo`, a name and
  a result message. The vocabulary of named commands is `src/state/CommandVocabulary.h`;
  both the GUI and MCP's `dispatch_command` build commands from that vocabulary, so a
  person and an agent cannot reach different behaviour for the same edit.
- **`UndoStack`** (`src/state/UndoStack.h`) runs commands. `executeCommand` snapshots the
  song before and after; that pair is the Undo entry. One user action = one Undo.
- **Edit protection** (`src/state/EditProtection.h`): if a track promised not to change
  and a command changed it anyway, `UndoStack` restores the "before" song and reports a
  sentence. *Why one place:* a guard written into each of dozens of commands is a guard
  the next command forgets. Freeze was once guarded in exactly one of them.
- **Queries never dirty the song.** Reading context, listing options, previewing: none of
  them may change `ProjectState` or mark it unsaved.

## 2. Real-time audio (`src/engine/AudioEngine.*`)

- The audio callback (`AudioEngine::processBlock`) runs on the device's thread with one
  block of time. **It must not allocate, lock or touch the filesystem**: each can block
  for an unbounded time, and a missed block is an audible click.
- The engine never reads `ProjectState`. The message thread publishes **immutable
  snapshots** (`EngineMidiState`, `ProcessedTrackListState`) through
  `src/common/LockFreeSnapshotHandler.h`; the audio thread picks up the newest and hands
  old ones back to be freed off the audio thread.
- **`RealTimeTripwire`** (`src/common/RealTimeTripwire.h`) arms the audio thread and
  reports any allocation, lock or file access made while armed. It is on in Release
  builds (`TOCCO_RT_VERIFY`, `CMakeLists.txt`) because the clicks it catches only show up
  under real load. `tools/check_rt_callgraph.py` checks statically which functions the
  callback can reach.
- **Previews** have one owner (`src/engine/PreviewOwner.h`): exactly one audible preview
  callback. *Why:* Loops, Versions and Collaboration each used to open their own; Stop
  had to chase every panel, and the fourth one was found by ear.

## 3. Heavy work (`src/engine/JobQueue.h`)

Rendering, analysis, stretching, stem separation, plugin scans and version checkpoints run
as **jobs**: queued, cancellable, with progress and a terminal state (Done, Failed,
Cancelled, Unfinished). They never run on the audio thread and never block the window.

- **Admit before you allocate** (`src/engine/MediaAdmission.h`): one door reads a file's
  header and size, does the arithmetic in 64 bits and refuses with a code and a sentence
  before any buffer is made. *Why:* a header claiming 3 billion frames became a negative
  size and a crash; a half-downloaded WAV "analysed" successfully on silence.
- **Nothing waits forever** (Rule 23, `tools/check_deadlines.py`): every wait has a
  deadline. Preflight refuses new unbounded waits. *Why:* the freezes this project kept
  meeting were all two parties waiting on each other with no clock.

## 4. The window (`src/ui/`)

`MainComponent` (`src/ui/MainComponent.cpp`) owns the window, the track list, the
transport and menus; panels such as `ExploreOptionsPanel`, `PianoRollEditor` and
`LoopBrowserPanel` are separate components. The GUI calls the same services as MCP:
for example `ExploreOptionsPanel` and the `request_musical_options` tool both call
`MusicalOptionStore::request` (`src/agent/MusicalOptions.h`).

- **Every control is reachable by a test.** `MainComponent` publishes each control's
  geometry under a stable key (`addControl("play_btn", ...)`), and
  `generated/control_harness_catalogue.json` lists which promised controls the harness can
  press. The build refuses a promise whose key is not published
  (`tools/check_control_harness_catalogue.py`). *Why:* features were built, tested and
  then unfindable on screen.
- **Plain words, not number boxes.** The owner is not a programmer; controls ask in named
  choices ("Where the chords sit: Higher") and show numbers only as results.

## 5. Saving, loading and what Tocco owns (`src/shadow/`, `src/state/ProjectPersistence.*`)

- A song is one JSON document (`.tocco`), written and read by `src/shadow/ShadowState.h`.
  `ProjectLimits` there caps every collection a file may hold, so a file built to exhaust
  memory is refused while being read.
- **Saves are transactional** (`ProjectPersistence`): write to a temporary file, verify,
  then replace. A save that fails leaves the previous file intact.
- **Schema versions migrate forward and refuse the unknown.** Older songs load; a field
  or schema the build does not understand refuses to load rather than being silently
  dropped (example: `developer/collaboration-history.md`).
- **Data ownership.** The person's recordings, MIDI and imported audio are theirs: Tocco
  never deletes an original, and generated audio (`.generated/` beside a song) goes to the
  Recycle Bin, not to permanent deletion. Per-user settings, caches and logs live in
  `%APPDATA%\Tocco` (`src/common/AppPaths.h`); tests redirect that with
  `TOCCO_APP_DATA_ROOT` so a test run never touches a musician's real profile.
- `.live/shadow_state.json` beside a song is a read-only sidecar for outside readers,
  written on its own thread (`src/shadow/ShadowStateWriter.h`).

## 6. Plugins (`src/engine/PluginScan.*`, `ClapHost.*`)

VST3 and CLAP instruments and effects. **All plugin scanning runs in deadline-bound helper
processes**, never in Tocco itself: a plugin that crashes or hangs while being scanned
takes down the helper, which is reported by name, not the app. Only the engine's main
thread publishes what was discovered. A CLAP plugin that fails during processing latches
a flag the audio thread can read without blocking.

## 7. The agent's door (`src/agent/`)

- **`McpServer`** speaks JSON-RPC 2.0 over stdio (`Tocco.exe --headless`, or the GUI's
  bridge `mcp_gui_bridge.py`). `tools/list` returns the catalogue of tools. Reads
  (`get_shadow_state`) are answered from a snapshot taken on the message thread; writes go
  through the same Command vocabulary as the GUI.
- **Invited AI edits are proposals** (`src/agent/CollaborationProposals.h`): an agent's
  musical edit is held beside the song, bound to the song and selection revision it was
  made against. The person hears Original and Option, then Keeps (one command, one Undo)
  or Rejects. Submitting or rejecting never touches the live song.
- **Musical operations** (`src/theory/`) are bounded, calculated moves (voicings, rhythm,
  tuning, style packs, turning a melody). They produce proposals, never edits.
  `src/theory/OperationFamily.h` is the one place an operation registers;
  `developer/EXTENDING.md` adds one.
- **Guest services** (`src/agent/ServiceRegistry.h`, `assets/services/*.json`) are
  separate helper programs, such as the singing helper `guest/stub_guest.py`, started with
  a validated executable path and spoken to over a line protocol.
- **No feature needs an AI provider** unless it says it invites a model. Tocco never calls
  a network service on its own.

## 8. The guards you will meet at build time

`preflight.ps1` runs before every build and test through `run.ps1`. The checks that read
**code**:

| Check | Refuses | Why it exists |
|---|---|---|
| `check_deadlines.py` | a wait with no deadline | freezes were always two parties waiting with no clock |
| `check_assets.py` | shipped audio its provenance misdescribes (e.g. "performed by a person" but measured as synthesised) | three rounds shipped exactly that |
| `check_required_assets.py` (F76) | a file `assets/PROVENANCE.json` lists, or a sample an `.sfz` names, that is missing or the wrong size | with a shipped sample deleted every other check still passed; an instrument once arrived with none of its samples |
| `check_proof_files.py` | a test that calls nothing in `src/`, includes a `.cpp`, or hard-codes an absolute path | such a test proves nothing on another machine |
| `check_stack_objects.py` | an `AudioEngine` or `MainComponent` declared on a test's stack | one `AudioEngine` is about 560 KB; two in one test overflowed the 1 MB stack and 309 cases silently never ran |
| `check_bpm_arithmetic.py` | converting beats to seconds outside the tempo map | with a tempo map, `beats * 60 / bpm` put beat 8 two seconds from where the map said |
| `check_countersign.py --self-check` | a broken review-signature gate | the gate must be proved to still refuse a forgery |

The checks that read the maintainer's **milestone records** (`check_landed.py`,
`check_doors.py`, `check_ledger.py`, `check_proof.py`) are skipped by name in a public
copy, which does not have those records. Every check ships with a fixture that makes it
fail ("every gate ships with its forgery", `CONVENTIONS.md`), so you can see each one
refuse.

## 9. Known debt (not an ideal architecture)

These are real and owned, not hidden:

| Debt | Evidence | Owner |
|---|---|---|
| Oversized files: `CommandVocabulary.h` 13,700 lines, `MainComponent.cpp` 12,500, `McpServer.cpp` 10,200, `AudioEngine.cpp` 7,300 | `wc -l` | extracted piece by piece when a change touches them, never as a blanket rewrite (F76 extracted the musical-operation registry this way) |
| Windows only; no macOS/Linux build tried | `developer/BUILDING.md` | open |
| `guest/stub_guest.py` probes two model paths on the original developer's machine, then falls back to its built-in voice | `guest/stub_guest.py` (the ONNX probe) | open: a voice model should be configured, not guessed |
| No uninstaller: removing Tocco means deleting its folder and `%APPDATA%\Tocco` by hand | `developer/CAPABILITIES.md` | the owner wants install and uninstall designed together |
| Some Release timing tests are sensitive to machine load | milestone records | open |

See `developer/CAPABILITIES.md` for what Tocco can and cannot do today.
