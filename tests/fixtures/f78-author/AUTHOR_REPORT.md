# Independent author probe — 2026-10-30

Author: Codex, separate delegated lesson author. This is a data-only author-usability probe, not teacher/novice acceptance or an independent final implementation review.

Format references read: assets/lessons/AUTHORING.md and only assets/lessons/piano-01.json. No implementation files, detectors, application or test results were consulted. Shared-memory index/recall guide and relevant repository contribution/convention instructions were read. No application, build or test was run; catalogue validation remains for the governed-run owner. The finished lesson was staged under a non-JSON filename and renamed.

New original content: neighbor-return.json, ID author-probe-piano-neighbor-return, version 1, task neighbor-return. The short C-D-C exercise and instructions were newly authored for this probe, with CC0-1.0 declared. This fixture is outside the shipped catalogue and does not change course or acceptance requirements.

## Independently declared musical expectations

At 60 BPM with zero input compensation, the expected (MIDI pitch, onset ms) sequence is (60, 0), (62, 2000), (60, 4000). Each authored duration is 750 ms; the start-inclusive/end-exclusive practice range is [0, 6000) ms. At 120 BPM these onsets would be 0, 1000 and 2000 ms, with 375 ms durations; the musical beat positions stay 0, 2 and 4.

- Correct: the exact expected sequence should yield three correct pitches and three in-tolerance starts, no missed or extra notes.
- Wrong note: replace only (62, 2000) with (64, 2000). The middle expected D was not played; E was played instead. This must not be fully correct. Given the guide's equal-pitch pairing description, expect one missed D and one extra E, with two correct C events; do not assume a dedicated wrong-pitch pairing exists.
- Missing note: omit (62, 2000), while preserving both C events. Expect one missed D, two correct matched notes, and no extra notes.
- Late note: move only D to 2200 ms. Its pitch remains correct, but +200 ms exceeds the initial 80 ms tolerance and remains inside the half-second pairing window. Expect three pitch matches, one late onset, two in-tolerance onsets, and no missed or extra notes.
- Unavailable or quiet input: report inability to assess separately; do not interpret this as the genuine missing-D performance above.

## Guide ambiguities found without implementation lookup

1. The guide mentions runtime admission bounds and a declared range but supplies no numeric limits or precise rule for notes ending at the range boundary. This lesson stays well inside the example's size and range.
2. The guide does not specify portable ID grammar, task-ID uniqueness scope, or duplicate order handling. Lowercase ASCII letters and hyphens and a distinctive ID were chosen conservatively.
3. The guide requests catalogue validation but does not provide an exact UI workflow or command for validating a separate author directory without changing the shipped course.
4. Equal-pitch pairing explains why a changed note may become missed plus extra, but authors would benefit from an explicit wrong-note example and the resulting feedback categories.

No claim of successful load, playback, grading, human readability acceptance or installed-package behavior is made. Shared-memory checkpoint coordination is reserved to the lead agent.

## Follow-up — 2026-10-30, after author-guide revision

Codex independent author reread the revised assets/lessons/AUTHORING.md without inspecting implementation or runtime results. The original report above and original neighbor-return.json remain historical author-attempt evidence. The initial filename did not match its lesson ID. No successful load of that original file was observed or claimed.

The revised guide explicitly requires <id>.json and states ID/task grammar, task-ID scope, sorting and duplicate-order behavior. It supplies numeric admission bounds including note-end containment, a disposable installed-package validation workflow, and a wrong-note/late-note example. These additions address the four initial ambiguities for this small exercise.

Created corrected/author-probe-piano-neighbor-return.json by copying the original lesson bytes, staging with a non-JSON suffix, then renaming to match the lesson ID. No musical data, text, revision or independent expected outcomes changed. The oracle above predates the guide's added example and remains the author's independent expectation.

Remaining minor documentation inconsistency: the format table says normalized velocity is greater than 0 through 1, whereas the detailed admission bounds require 0.01 through 1. Authors using a value such as 0.005 could interpret the table as allowing it. This fixture uses 0.6 and is unaffected. No other blocker for authoring this small lesson was found in the revised guide.

No application, build or tests were run. Lead-owned checks must establish original-filename refusal and corrected-file admission, import and feedback; this follow-up claims only a corrected artifact and guide review, not those results or human teacher/novice acceptance.
