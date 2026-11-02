# The F32c corpus — five songs that must keep sounding the same

**Written:** 2026-09-04, F32c sitting 4
**Spec:** `docs/superpowers/specs/2026-08-30-tocco-f32c-tempo-that-plays-spec.md` §4
**Read by:** `tests/unit/test_f32c_sitting4_the_corpus_regresses.cpp`

## What these are

Five real `.tocco` project files — the same format Sowily's own songs are saved in,
written by the program's own `serializeProject` and read back by its own
`deserializeProject`. Not maps built in a test body. F32 sitting 4's proof was
called "Corpus Regression" and had no corpus in it; this is the corpus.

| file | what it exists to keep working | marker note |
|---|---|---|
| `01_recorded_take.tocco` | a committed recording (an audio region carrying a `Recorded` take) | beat 12 |
| `02_punch_and_cycle.tocco` | punch bounds, pre/post-roll, count-in, and a cycle range | beat 10 |
| `03_comped_vocal.tocco` | comping — three takes on one region and a choice of which plays | beat 16 |
| `04_automation_ride.tocco` | a volume ride and a pan move, with real points | beat 9 |
| `05_loops_and_stretch.tocco` | a looped region, and audio stamped 90 BPM in a 120 BPM song | beat 14 |

Between them they cover the seven kinds of content F32c §4.1 names: recording,
punch, cycle, comping, automation, loop regions, stretched audio. The test asserts
each of the seven separately, so a corpus that lost one of them cannot pass as a
whole one.

## The marker

Every project carries one extra MIDI track, `trk_marker`, holding a single A4 at
the beat in the table. It is there to be measured: rendered alone, the first sample
that is not silence **is** that note, so "where does the song put beat 12" has an
answer in seconds that a person can check. The five beats are all different, so a
copy-pasted expected value in one row cannot pass in another.

## The audio is not checked in

Each project refers to `audio/corpus_tone.wav` — a relative reference under the
project's own folder, which is the shape R22 sitting 1 made the stored form. The
bytes are **not** in this directory. The test copies the `.tocco` into a scratch
folder and writes the tone there from a formula in its own header (24 s of 220 Hz
at 0.8, with the first 64 samples full-scale so the file has a transient at its
head). So the corpus is five text files and no binaries, the audio is reproducible
rather than remembered, and a test run never writes into this directory.

## Regenerating them

The generator is a hidden Catch2 case — hidden, because a fixture a normal test run
can rewrite is a fixture that agrees with whatever the code does today.

```
build\Release\unit_tests.exe "[corpus_build]"
```

Then look at the diff and commit it. If a change to the save format rewrites these
files, that diff is the change to the save format, and it should be read as one.
