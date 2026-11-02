# Writing a Tocco style pack

A **style pack** (Sowily's working name: a *flava pack*) is a musical style written down as data.
Tocco reads it and plays it with its own operations on a passage someone selects. Think of a
photo filter, or the samba button on a home keyboard — except you can read exactly what it does,
it shows its result next to the original, and the person decides by ear whether to keep it.

You do not need to write any code, and you cannot: a pack that contains a program is refused.

This guide, the two packs in `assets/packs/`, and Tocco's checker are everything you need. You
should never need to change Tocco itself. If you find you do, that is a defect in Tocco — please
say so.

---

## 1. What a pack is

A folder with a `pack.json` and, optionally, a few `.json`, `.md` or `.txt` files beside it:

```
my-pack/
  pack.json            the pack itself (required)
  guidance.md          notes for a connected AI (optional, read as information only)
  demo_input.json      a short passage the pack is demonstrated on (required)
  demo_expected.json   what the demonstration must produce (required)
```

Rules for the folder (the checker enforces all of them):

- no sub-folders, no links; at most 64 files; each file at most 1 MiB; 4 MiB in total;
- only `.json`, `.md`, `.txt`; nothing that starts like a program or a zip;
- every file except `pack.json` is listed in `pack.json`'s `"files"` with its SHA-256
  (run `python tools/style_pack_hashes.py my-pack` to fill those in).

To share a pack, zip the folder. Tocco unpacks it under the same limits.

## 2. `pack.json`, field by field

| Field | What to write |
|---|---|
| `schema` | always `"tocco.style-pack.1"` |
| `id` | unique, lower case: `yourname.my-style` |
| `version` | three numbers, `1.0.0`. Change it whenever any file changes. |
| `name`, `description` | what it is and what it does, in plain words. Don't claim a whole tradition. |
| `creator`, `license`, `source` | who wrote it, under what licence, and where its ideas came from |
| `operation_api` | `{"min": 1, "below": 2}` for this version of Tocco |
| `tuning` | `{"system": "12-tet", "period": "2:1"}` (the only one this version plays) |
| `meter` | e.g. `[4, 4]`. Tocco refuses a passage in another meter, by name. |
| `sounds_for` | Tocco sound names the pack was written for (folders in `assets/sounds/`). Tocco never swaps a track's sound; it tells the person. |
| `roles` | the part the pack changes and the parts it listens to (see §3) |
| `limits` | `max_notes` (≤ 512), `max_onsets_per_bar` (≤ 32), `max_range_beats` (≤ 128) |
| `seed` | a whole number. Same seed, same result, every time. |
| `parameters` | up to six questions, each with 2–8 **named** choices (see §4) |
| `alternatives` | 1–3 options, each a small recipe (see §5) |
| `guidance` | optional file name: notes for a connected AI. Tocco shows them as data, never as orders. |
| `demonstration` | `{"input": "demo_input.json", "expected": "demo_expected.json"}` (see §7) |
| `files` | file name → SHA-256 for every other file |
| `depends_on` | optional: other packs this one needs, `[{"id", "min_version", "below_version"}]` |
| `reference_corpus` | optional. If present it must name the corpus, its licence, version, sample size, method and what happens with missing data. Tocco does not use it to call anything "common" or "novel". |

An unknown field is refused (it is usually a typo).

## 3. Roles

```json
"roles": {
  "accompaniment": {"song_roles": ["harmony"], "edits": true,  "required": true},
  "lead":          {"song_roles": ["melody"],  "edits": false, "required": false}
}
```

Exactly one role edits. The person (or the connected AI) says which selected track is the harmony
part; if they don't, Tocco works it out (a track playing three or more notes together is harmony,
one note at a time is melody) and says what it assumed. Parts that only listen are never changed.

## 4. Parameters: named choices, not number boxes

```json
{"id": "register", "question": "Where the chords sit", "measures": "mean_pitch", "default": "middle",
 "choices": [
   {"id": "low",    "label": "Low",    "value": {"low": 36, "high": 55}},
   {"id": "middle", "label": "Middle", "value": {"low": 43, "high": 62}}
 ]}
```

- The **label** is what a person reads. Write it for someone who doesn't know music theory.
- The **value** is what a step receives when it says `{"param": "register"}`.
- `measures` names what the choice must change, measured on the result. Tocco's tests check that
  every choice really changes it. One of: `onset_count`, `offbeat_position`, `mean_pitch`,
  `notes_per_onset`, `mean_length`, `velocity_spread`, `velocity_contrast`.
- A parameter that no step or check reads is refused.

## 5. Alternatives and their recipes

Each alternative is a short chain of Tocco operations. `input` is `"passage"` (the part being
changed, as the person selected it) or the id of an earlier step. `output` names the last step.

```json
{"id": "A", "label": "Pulse: the full chord on a steady grid. Usually the most driving.",
 "differences": {"role": "...", "density": "...", "register": "...", "rhythm": "...", "voicing": "..."},
 "steps": [
   {"id": "voiced", "op": "voice_chords",   "input": "passage", "args": {"strategy": "close_position", "register": {"param": "register"}}},
   {"id": "pulsed", "op": "strike_pattern", "input": "voiced",  "args": {"onsets": [0, 0.5, 1, 1.5, 2, 2.5, 3, 3.5], "gate": 0.6}}
 ],
 "output": "pulsed",
 "checks": [{"check": "onsets_on_grid", "grid": 0.5}]}
```

`differences` says, in words, how this option differs in role, density, register, rhythm and
voicing. All five are required; they are shown to the person beside the option.

Limits: at most 12 steps; a step may feed at most two others; no step may feed itself (directly or
round a loop). Before anything runs, Tocco works out the most notes each option could make on the
selected passage and refuses if that is over `limits.max_notes`.

### The operations (`tocco.pack-ops.1`)

| Operation | Arguments | What it does |
|---|---|---|
| `voice_chords` | `strategy`: `close_position` / `open_position` / `register_shift`; optional `register` {low, high} (12–48 apart), `max_voice_movement` (1–24), `keep_top_voice` | Re-voices the chords (notes starting together, 3 or more) with Tocco's voicing operation: same chord, notes re-stacked, smallest total movement |
| `reshape_rhythm` | `variant`: `strong_pulses` / `off_pulses`; `density` (0.25–2); `pulse_grid` (beats, 1/32–4); optional `swing` (0–0.49 of a step) | Tocco's rhythm operation: thins or thickens the notes on a grid |
| `strike_pattern` | `onsets` (beat positions within one bar, rising); `gate` (0.05–1: how much of the gap to the next strike each chord rings); optional `accents` (loudness 0.05–1, used in turn), `swing_position` (0.5–0.75: where an off-beat "and" lands; 0.667 is triplet swing), `anticipate` (0–1 beats: a strike this close before a chord change plays the next chord early) | Re-plays each chord on a repeating pattern |
| `keep_voices` | `count` (1–8) | Keeps that many notes per chord: the lowest, then from the top down, choosing first the notes that add a chord tone not yet kept (so a thinned chord keeps its whole triad) |
| `fold_into_register` | `register` {low, high} | Moves notes by octaves into the range |
| `stay_below_role` | `role`; optional `gap` (semitones, default 1) | Moves notes down by octaves until they sit under the listening part |
| `vary_velocity` | `amount` (0–0.25) | Small loudness differences, decided by the seed (same seed, same result) |

### The checks

Checks are facts you declare about your own result. If one fails, that option is **withheld** and
the person is told why. They are not a score of style or quality.

| Check | Arguments |
|---|---|
| `onsets_on_grid` | `grid` (beats); optional `swing_position` |
| `register_within` | `register` {low, high} |
| `stay_below_role` | `role` |
| `max_notes_per_onset` | `count` |
| `onsets_per_bar_between` | `min`, `max` |

An option whose result is identical to the original is not offered ("made no musical change").

## 6. What the person sees

In a region's menu: **Explore musical options > Style pack**. They pick your pack, say which track
is the part to change, and answer your questions. Tocco shows the sounds the pack was written for,
what it will touch, and for each option exactly what changes and what stays. An option goes to
**Review Musical Options**: they hear Original and Option, then Keep (one Undo) or Reject. A kept
option records your pack's id, version, SHA-256, the seed and the choices, so a later update or
removal of your pack never changes what they kept.

A connected AI does the same through MCP: `list_style_packs`, `read_style_pack`, then
`request_musical_options` with `"operation": "apply_style_pack"` and
`"hard_constraints": {"pack_id": "...", "parameters": {"register": "low"}}`.

## 7. The demonstration

`demo_input.json` holds a short passage in your pack's roles:

```json
{"bars": 8, "parts": {"accompaniment": [{"pitch": 48, "start": 0, "length": 4, "velocity": 0.7}],
                      "lead": [{"pitch": 76, "start": 0, "length": 1.5, "velocity": 0.8}]}}
```

`demo_expected.json` says what each option must produce on it with the default choices and your
seed:

```json
{"A": {"notes": 256, "notes_sha256": "..."}, "B": {"notes": 96, "notes_sha256": "..."}}
```

Leave the numbers as 0 and "" the first time, fill the file fingerprints with
`tools/style_pack_hashes.py`, and run the checker. It refuses the placeholder expectations
and reports what each option actually made, with its fingerprint. Check the note counts
against your intended recipe, copy the reported counts and fingerprints into the expected
file, then re-run `tools/style_pack_hashes.py` because that file changed.

Check again. Once the pack passes, install it and listen to its alternatives in Tocco before
calling the result musically accepted. If it needs changes, revise the recipe and repeat the
checks and listening. The fingerprints prove repeatability; they do not prove musical quality.

## 8. Checking and installing

- **Options > Style Packs > Check without installing...** — runs every check and lists every
  problem at once. Nothing is installed.
- **Install from a folder...** / **Install from a .zip...** — installs only if every check passes.
  A refused install leaves nothing behind.
- MCP: `check_style_pack` and `install_style_pack` with a full path.

### Without the window (added F76, from the second blind author's questions)

- **Where to keep your pack while you write it:** any folder you like; Tocco reads it only
  when you check or install it. Installing copies it, so later edits need a new version.
- **Talking to Tocco by MCP:** start `Tocco.exe --headless --project-root <a folder you made>`
  (or `Tocco_testing.exe`, from a source build). It speaks JSON-RPC 2.0, one message per line,
  on its standard input and output: send `initialize`, then `tools/call` requests. It does
  not exit when its input closes, so stop the process when you are done. There is no
  `--help` flag; an unknown argument just opens the window.
- **Where an install lands:** `%APPDATA%\Tocco\StylePacks\<id>@<version>\` for `Tocco.exe`.
  `Tocco_testing.exe` uses a **fresh temporary profile on every start** (under
  `%TEMP%\ToccoTests\`), so a pack installed there is gone next time, unless you set the
  environment variable `TOCCO_APP_DATA_ROOT` to a folder of your own before starting it.
- **From installed pack to options**, in order: build or open a passage, `set_selection` on
  its regions, **save the song** (options need a stable project id),
  `get_selected_musical_context` for `source_revision` and `selection_revision`, then
  `request_musical_options` with `"operation": "apply_style_pack"`, your `pack_id`, and
  `track_roles` naming which track is your `harmony` part. The options' `edits` hold every
  note, which is how to check pitches by hand; the checker shows only counts and fingerprints.
- The two example packs' `$comment` still names `docs/style-packs/AUTHORING.md`, this guide's
  old path; their bytes are pinned by SHA-256, so the comment changes only with a new version.

## 9. What packs cannot do (on purpose)

No code, scripts, plug-ins, models or web addresses. No changes to a track's sound, mix or tempo,
and no changes outside the selected passage. No claims that a result is good, authentic or new.
If your style needs logic these operations cannot express, that needs a new, separately reviewed
version of the operation vocabulary — not a workaround inside a pack.

---

## Answers to the first blind author's questions (F75, 2026-10-28)

An outside author wrote `tests/fixtures/f75-blind-pack` from this guide alone. These are
the points they had to guess, answered from what Tocco actually does.

- **Sound names.** `sounds_for` must name sounds Tocco has, or the checker refuses the pack
  ("Tocco has no sound ..."). Today's sounds: accordion, acoustic_guitar, acoustic_piano, bass,
  bassoon, brass, cello_section, clarinet, contrabass, drum_kit, drum_kit_circuit, electric_bass,
  electric_guitar, electric_guitar_distorted, electric_guitar_jazz, electric_piano, flute, fm_piano,
  french_horn, glockenspiel, hand_percussion, hang, harp, marimba, oboe, ocarina, organ, piccolo,
  pipe_organ, recorder, solo_violin, strings, synth_lead, synth_lead_square, synth_pad,
  synth_pad_sweep, tenor_sax, timpani, trombone, trumpet, tuba, tubular_bells, ukulele,
  upright_piano, upright_piano_bright, viola_section, violin_section, xylophone. The two example
  packs are copies of `assets/packs/` in the installed folder.
- **`voice_chords` keeps the bass.** Unless told otherwise, the lowest voice keeps the chord's bass
  pitch class (`keep_bass_pitch_class`, default true, shown by `list_musical_operations`). A narrow
  register can therefore have no voicing at all; the refusal now names the register and this rule.
- **Which seed.** The pack's `seed` is used for its own demonstration (what the checker compares
  with `demo_expected.json`). A person's or agent's request uses the `seed` given in that request,
  or 0 if none, and says so. Same request seed, same result.
- **"Every choice changes its measure."** Tocco's own test suite checks this for the packs it ships,
  for every option whose recipe reads that parameter. The checker does not yet measure it for your
  pack, so check it yourself: request each choice and compare.
- **Save before asking for options.** `request_musical_options` needs a saved song (so options belong
  to a stable song). In headless mode, songs are saved inside the project root Tocco was started
  with (`--project-root`); a path outside it is refused.
- **`demo_input.json`.** Follow the example packs' shape exactly; `start` and `length` are in beats
  from the start of the passage, and `$comment` keys are allowed and ignored.
- **`limits`.** `max_onsets_per_bar` bounds how many beat positions a recipe step may list for one
  bar (checked when the pack is checked). A passage longer than `max_range_beats`, or a result with
  more than `max_notes` notes, is refused by name when options are requested; nothing is cut down.
