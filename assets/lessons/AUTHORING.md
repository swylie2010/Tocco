# Author a Tocco lesson

The starter course is sixteen original, data-only JSON files in `assets/lessons`: eight piano and eight guitar. Each file is a complete lesson; no network, model, video or external recording is required. Embedded MIDI events are both the playable demonstration and the explicitly authored expected musical sequence. They were not transcribed by a detector.

Copy a nearby lesson, give it a new stable `id`, and change the text and events. Do not modify C++ to add a lesson. Use a temporary non-JSON filename while writing, then rename the completed file into the catalogue; never expose half-written JSON. Validate through the application's lesson catalogue before distributing it. Invalid or missing content must be reported, never replaced by a fabricated lesson.

The final filename must be exactly `<id>.json`. Both `id` and `task_id` contain 1–64 lowercase ASCII letters, digits, hyphens or underscores. The lesson ID identifies a file uniquely; a task ID is stable within that lesson and may recur in another lesson. For example, ID `my-piano-turn` requires filename `my-piano-turn.json`.

## Format 1

| Field | Meaning |
|---|---|
| `schema_version` | Integer 1. Unsupported formats are refused. |
| `id`, `version`, `task_id` | Stable lesson identifier, positive integer content revision, stable exercise identifier. Increment version whenever instructions, events or assessment change. |
| `title`, `instrument`, `order` | Display name, `piano` or `guitar`, course position. |
| `explanation`, `practice_hint` | Self-contained instructions and a manageable practice suggestion. |
| `assessment`, `assessment_note` | `midi_notes`, `monophonic_audio`, or `not_assessed`; explain exactly what feedback can establish. |
| `tempo_bpm` | Demonstration's starting tempo; beat locations remain musical beats when tempo changes. |
| `practice_start_beat`, `practice_end_beat` | Start-inclusive/end-exclusive passage in beats. |
| `events` | Explicit objects with `beat`, `duration_beats`, MIDI `note` (60 = middle C) and normalized `velocity` (0.01 through 1). Simultaneous events form a chord. |
| `chord_reference` | Human-readable keys, fingering or fret reference. Guitar strings run 6 (thickest) to 1 (thinnest); diagrams explicitly say thick-to-thin, with x meaning do not play. |
| `media` | Empty for this embedded-MIDI course. Do not add an external asset unless the installed loader supports and validates that asset. |
| `license`, `author` | Rights identifier and source attribution. |

Example: beat 0, MIDI note 60, duration 0.8 at 60 BPM means middle C starts immediately and lasts 0.8 seconds. A next note at beat 2 leaves a rest. Do not use seconds as beat values. Notes must fit the declared range. Keep short lessons within the runtime's documented admission bounds.

### Admission bounds and validation

- At most 128 JSON lessons per catalogue, each at most 128 KiB; 1–512 events per lesson.
- `version` is an integer 1–100000; `order` is an integer 1–128. Piano sorts before guitar, then numeric order, then ID; duplicate order values are allowed.
- Tempo is 30–240 BPM. Range bounds are within 0–480 beats, end is at least 0.25 and greater than start, and the passage is at most 120 seconds at its declared tempo.
- MIDI note is an integer 0–127; velocity is 0.01–1; duration is 0.01–64 beats. The note starts inside the passage and its end may equal the passage end, but cannot extend beyond it.
- Required title, explanation, practice hint, assessment note, licence and author text must each be nonempty and at most 16000 characters. Keep the chord/key reference readable. External media is currently unsupported: use `media: []`.

Validate in a disposable extraction of the Tocco package, using its `assets/lessons` directory and a separate test song/profile. There is no arbitrary-directory catalogue command. Reopen **View → Learn / Practice** to refresh the list; a malformed file is named as unavailable. Through the command interface, dispatch `list_lessons` with `{}` and inspect both `lessons` and `errors`, then dispatch `open_lesson` with `{"lesson_id":"my-piano-turn"}`. Confirm the added editable notes against your independently written musical expectations. Changing lesson JSON needs no C++ build. Keep the previous lesson bytes so you can restore a failed installation.

## Assessment and uncertainty

| Task | Supported feedback | Limits |
|---|---|---|
| Piano single notes over MIDI | Pitch and onset comparisons | Does not judge tone, fingering, expression or release quality. |
| Guitar single notes over audio | Confident monophonic pitch and onset comparisons | Clean isolated notes only; overlapping strings, noise and uncertain pitch cannot establish correctness. |
| Piano/guitar chord demonstrations | Diagram and reference playback | `not assessed`; no invented polyphonic percentage. |
| No device, refused capture, quiet input | Explain inability to assess | Never convert this into a failed musical performance. |

The initial onset tolerance is +/-80 ms after calibrated input compensation. Display actual tempo, tolerance and compensation beside any attempt. Different settings and different lesson versions are not evidence of improvement. Retaining progress is optional; do not retain audio automatically or infer musical taste from scores.

The current comparator pairs equal-pitch events within half a second. Events farther apart are reported as missed and extra rather than assigned a speculative relationship. Guitar analysis requires an explicit declaration of isolated single notes with rests; a mono file alone does not establish that it contains only one note at a time. Pitch confidence must reach 0.8 and the pitch allowance is 50 cents. This is not a qualified polyphonic detector.

For a new exercise, write correct, wrong-note, missing-note and late-note expected outcomes independently of the detector. At 60 BPM, a note authored at beat 1 starts at 1000 ms: a 1200 ms onset is late at an 80 ms tolerance. Test unavailable/quiet input separately from a genuine missed note. Chord exercises must never enter monophonic scoring.

For example, expect C–D–C (MIDI 60, 62, 60) at 0, 2 and 4 seconds. Playing C–E–C at those times yields two matched notes, one missed D and one extra E. Playing D at 2.2 seconds instead yields two matched starts and one late start, with no missed or extra events.

## Rights and human review

All starter-course text and note sequences were newly authored for Tocco by Codex on 2026-10-30. See the course RIGHTS.md. No Apple lessons, commercial songs, recorded performers or third-party video are included. Sound playback uses Tocco's existing instruments under their separately recorded licences.

A novice or teacher still needs to review at least piano 01 and 08 plus guitar 01 and 08 (or other two per instrument) for clarity, playable reference and useful feedback. Record exact lesson version, actual device/settings, observations and unresolved problems. Automated validation is not that human review. The starter course is not currently claimed to have passed it.

