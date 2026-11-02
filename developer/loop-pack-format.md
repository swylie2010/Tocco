# Optional loop packs

An optional pack is a local folder, installed from Loops → Packs. Schema 1 contains audio/data only. It does not install software or plug-ins. Loose personal folders can still be added directly.

The folder contains `tocco-pack.json`, `PROVENANCE.json`, `loops/loops_index.json`, and the declared loop files. Example manifest:

```json
{"schema":1,"kind":"loops","id":"my-grooves","title":"My Grooves",
 "files":[{"path":"PROVENANCE.json","sha256":"<64 lowercase hex characters>"},
          {"path":"loops/loops_index.json","sha256":"<64 lowercase hex characters>"},
          {"path":"loops/groove.wav","sha256":"<64 lowercase hex characters>"}]}
```

The index is an object with a `loops` array. Each entry names a unique audio filename directly inside `loops`, plus its name, instrument/role, BPM (0 means unknown), key (empty means unknown), duration, provenance category and optional audition trim. Use the installed starter index as the metadata reference. The provenance document is a JSON object; retain the creator, source, license, recording/sample-based/synthesized description and rights for every sound you distribute. Installation validates data integrity, not a license grant.

Declared paths must remain inside the pack and cannot use parent components, absolute paths, links or backslashes. IDs use lowercase letters, numbers, `_` or `-`, up to 64 characters. Only WAV, FLAC, AIFF/AIF, JSON, TXT and MD files are copied. Limits are 250 MiB, 4096 declared files, 2048 loops, 10 minutes per decoded mono/stereo loop at 8–192 kHz, 128 installed packs and 120 seconds per operation. Preview's smaller frame limit is reported separately; insertion remains the ordinary audio import route.

Every declared SHA-256 is checked, every indexed audio file is completely decoded, and the staged copy is checked again before atomic publication. A same-ID install refuses until explicitly removed. Cancellation or a failed validation never publishes a partial folder. Extra undeclared files are not copied. Removal retains a private retired copy and reports its path for reinstallation; it does not remove source or project-owned media.

Agent routes: `library_pack` with `action` (`inspect`, `install`, `update`, `remove`) and `target` (absolute source folder, or installed ID for remove). Poll the returned job ID with `get_job`; terminal failure names its cause. `list_library_packs` is paged. Loop audition remeasures each selected phrase; imported audio keeps its original mix level.

F66 adds explicit versioned updates. Include `version` and `license` in the manifest so inspection can show them with the validated byte size. The GUI inspects before offering Install/Update. An update requires an installed ID and a nonempty version, validates a new immutable revision, then atomically replaces its small current-revision pointer. Cancellation before that replacement leaves the previous selection intact. Prior revisions remain privately retained; songs own their inserted audio. Removal returns the current revision's reinstall path. Archives/download URLs are not accepted: obtain and unpack a trusted local data folder before inspection; incomplete files fail hash/decode validation.

Index fields `free_time: true` and `fixed_pitch: true` are explicit exceptions. Free-time audio plays at its recorded speed even if its filename contains a tempo. Fixed-pitch audio ignores key matching and the song's transposition lane. These flags travel into owned inserted regions, including save/reopen. A user-created MIDI loop uses the selected MIDI instrument voice; the preview names it. MIDI loops can carry `duration_beats` (up to 256) to preserve trailing rests on insertion.

Select one region, open **Loops → Packs → Create Loop from Selection**, enter a new absolute folder path and the author's name, then choose Audio or MIDI. Audio renders the selected region's current sound before its fader/master mix; MIDI retains its notes for later use with another instrument. The command creates a self-contained folder and adds it to My folders, without changing the song or its Undo history. Existing destinations are refused. Source recordings are preserved. The worker is limited to 60 seconds of material, 256 beats and a 120-second deadline; cancellation never publishes a partial folder. A rendered region spanning tempo changes is explicitly marked free-time instead of assigning a false single BPM. No redistribution rights are inferred for personal material.

The equivalent agent command is `create_loop` with `region_id`, `destination`, `author`, and optional boolean `midi`. `list_loops` supports `query`, pagination and all/favorites/recent views. Preview level matching is only for comparison: it is not written into the song's mix.

Keep an authored MIDI loop together with its `loops_index.json`: Tocco uses the index's beat duration to retain the selection's trailing rests. Moving only the MIDI file does not retain that library boundary.

Loose files in one folder must have distinct normalized identities: for example, `one.wav` and `one.mid` conflict and produce a named folder error. Metadata discovery refuses folders exceeding 4096 files or 100 milliseconds of enumeration. The time budget is checked between filesystem entries; it cannot interrupt an individual operating-system file call. Audio validation and pack inspection run on the cancellable background lane, independently of preview/export.
