# What Tocco can and cannot do (corrected 2026-11-02)

An honest map for someone deciding whether to use, fork or extend Tocco. Each row says
what exists, what limits it has, and **how far it has been proven**:

- **technical**: historical automated checks and technical review of the milestone
  that built it. Later review found defects; this is not a current blanket pass.
- **heard / used**: a person actually listened to it or used it, at the scope stated.
  *Pending* means nobody has yet, and pending is not a pass.

This is an early functional DAW intended for people to try and give feedback on.
Its purpose is to record, arrange, collaborate with an AI, and export a song.
Commercial polish and universal hardware support are not prerequisites for this preview.

Read the [experimental preview warning and known limits](PREVIEW.md) before using
your own music. The requirement counts below preserve the historical F80 record;
they do not supersede current findings or pending human/device acceptance.

## Recording and takes

| Can do | Limits | Heard / used |
|---|---|---|
| Record audio and MIDI on armed tracks, with a chosen input, monitoring, count-in and latency calibration | one device setting qualified (48 kHz / 480 samples); unplugging and full-disk paths tested in software, not on a wide device matrix | pending: installed hardware exercise |
| Cycle takes, choose/delete, overdub, punch and comp, with one Undo | | presented seams judged not objectionable by the owner; unassisted use pending |
| Tuner, metronome, transport with keyboard equivalents | | pending |

## Editing and arranging

| Can do | Limits | Heard / used |
|---|---|---|
| Select, move, copy, loop, trim, split, join, rename, delete regions; whole-section edits keep tempo/markers aligned | some live-drag and zoom combinations untested | pending |
| Piano roll with controller lanes, quantize, typing and hardware MIDI | | pending |
| Score view kept in step with MIDI; PDF and MusicXML export | notation is a fixed 24-division grid; time-varying keys and loop repetitions not expanded | pending: a musician reading the score |
| Audio timing, groove following, tempo fit; reverse | | Slower/Faster ripple kept by the owner; rest pending |
| Pitch correction and transposition with stated limits, including non-octave tunings | | pending |
| Tempo, meter, key and song-end changes; transposition track with drum opt-out | | pending |

## Sounds, drummer and loops

| Can do | Limits | Heard / used |
|---|---|---|
| Bundled sampled instruments across their playable ranges; patch search, audition, save/recall | CC0/GPL sample libraries, not commercial libraries | 24 representative clips heard by the owner (2026-10-14) |
| A drummer you direct: 8 styles on 3 kits, fills, follows a chosen part | | 19 clips heard (2026-10-16); "differences" between directions heard with a hedge |
| 240 loops (48 earlier plus eight new collections of 24), searchable; user loops; install/update/remove loop packs | | musical usefulness pending |
| 18 instrument patches with 35 playable controls; an arpeggiator with capture to MIDI | live arpeggio does not reach hosted plugins | pending |

## Mixing, effects and rigs

| Can do | Limits | Heard / used |
|---|---|---|
| Gain, pan, mute, solo, meters, buses and sends; automation recorded and edited; freeze; mix reference | | three clips approved by the owner (2026-10-20) |
| 14 built-in effects (EQ, compressor, reverb, delay, ...) with order, bypass, tails, presets, automation | up to 8 built-in inserts per track and master | pending |
| Guitar and bass rigs: amp voices, cabinets, pedals, saved rigs | | pending |
| VST3 and CLAP plugins: scan in a separate process, load, save state, recover from a missing plugin | seven real plugin/format combinations tested; some plugins unsupported (observed: a silent instrument, a crashing multi-output sampler) | pending |

## Songs, files and capacity

| Can do | Limits | Heard / used |
|---|---|---|
| Transactional save, versions, crash recovery, an archive that carries its media | plugins are listed in an archive, not carried | pending: fresh-machine handoff |
| Import audio/MIDI; export mix and stems in several formats; notes, lyrics, sharing destinations | | pending |
| Responsive at 16 and 64 tracks within measured budgets | **255 tracks: not met** (export memory and playback stalls), a visible gap | n/a |
| Installed app: templates, offline searchable Help (F1), keyboard and focus support | | pending: an unfamiliar first-hour user |

## Working with an AI, and extending Tocco

| Can do | Limits | Heard / used |
|---|---|---|
| A built-in MCP server: an agent reads the song and makes the same edits a person can | | used by test agents only |
| Invited AI edits are proposals: hear Original vs Option, Keep (one Undo) or Reject; questions and answers are saved with the song | fresh-model sessions ran on a pre-repair build | owner's answers pending |
| Musical operations: voicings, rhythm, tuning maps, style packs, **turn the tune** (melody upside down/backwards) | calculated, never judged; a turned line may leave the key | pending |
| Style packs written as data by anyone, checked and installed from the app | operation vocabulary version 1 only; no code in packs, by design | a blind author wrote one from the guide alone (F75) |
| Build from a clean checkout; add a native operation by registering one family | Windows only | see `BUILDING.md`'s last recorded run |

## Composing to picture, practice, and companion control (F77-F80)

| Can do | Limits | Heard / used |
|---|---|---|
| Composing to picture (F77): import a local reference movie, crash-isolated `ToccoMovieWorker.exe` decode, transport-synced separate Movie window, movie offset, cue markers, aligned WAV or muxed MP4 soundtrack export | Windows Media Foundation H.264/AAC path; no timeline thumbnail lane; unsupported codecs refused | automated E2E + installed package checks recorded; owner creative signoff pending |
| Practice and lessons (F78): 16 bundled starter lessons (8 piano + 8 guitar) with CC0 scores/backing audio, speed control (`50%..100%`), A/B loop, count-in, timing/pitch assessment, plain-language coaching, local progress, and JSON lesson authoring (`assets/lessons/AUTHORING.md`) | no wait-for-note mode; guitar audio pitch assessment is monophonic only; live MIDI hardware keyboard and live acoustic guitar input await physical hardware | automated MIDI + mono audio assessment verified; live hardware session pending |
| Away from the desk (F79): opt-in paired Web Companion (`assets/remote/`, `developer/REMOTE.md`) over local HTTP/LAN with single-use pairing code + desktop confirmation, instant revocation, transport/mix/sound/XY/arpeggiator/pad/keyboard control, disconnect note-off cleanup, quarantined scratch audio upload + preview/audition/one-Undo import, and conflict-aware project archive handoff (`keep_both`) | remote starts disabled by default; mobile browsers on plain `http://<lan-ip>` use the native OS mic capture sheet unless accessed via `localhost` or TLS | automated loopback + HTTP E2E verified; physical phone/tablet Wi-Fi pass pending |

## Release qualification & requirement ledger (`0.1.0-mvp`, F80)

 Per `docs/superpowers/specs/2026-10-05-virtual-parity/coverage.md`, requirement counts are reported separately from the historical 8-category baseline score (`80.90 +- 5` core / `83.75` harness from `docs/superpowers/specs/2026-10-05-virtual-parity/baseline-audit.md`):

| Requirement family | Total | Recorded at F80 (historical) | Fully verified (human + hardware inclusive) | Scoped owner listening / principal blockers |
|---|---:|---:|---:|---|
| Core (`C01-C46`) | 46 | 46 | 0 | Scoped owner listening/decisions recorded on `C01`, `C06`, `C08-C10`, `C14`, `C20`, `C23`, `C24`, `C30`, `C35`, `C36`; `C42` misses 255-track ceiling (met at 16 & 64 tracks); live physical mic/guitar/MIDI hardware passes & remaining creative listening signoffs pending |
| Extended (`E01-E06`) | 6 | 6 | 0 | Owner creative/device signoffs on movie (`E01-E02`), lessons (`E03-E04`), and physical phone/tablet remote (`E05-E06`) pending |
| Tocco (`T01-T06`) | 6 | 6 | 0 | Blind model style-pack/extension authors passed in F75/F76; owner situated listening answers (`T01-T03`), public repo decision (`T04`), and outside human author trials (`T04-T06`) pending |
| Repair (`R01-R04`) | 4 | 4 | 4 (Technical) | Starting-line repair & carryover reconciliation obligations closed in R31 and maintained through F80 |
| Release (`Q01-Q03`) | 3 | 3 | 3 (Technical) | Five integrated installed workflows, Release/Debug suites, corrupted-package refusal, and honest release reporting completed in F80 |

See [release notes](RELEASE-NOTES-0.1.0-mvp.md) for corrected boundaries and links to
the maintained manifest and authoring guides.

## Things a newcomer should know

- **Getting it.** As of 2026-10-29 the source repository (github.com/swylie2010/Tocco) is
  private, so the route to a copy is the owner. Making it public is the owner's decision.
- **Installation and removal.** The setup edition registers a Windows uninstaller;
  the portable ZIP does not. See [the preview guide](PREVIEW.md#install-and-remove).
  Keep separate backups; do not delete application data to uninstall the program.
- **Windows only.** Nothing has been tried on macOS or Linux.
- **The singing voice is a placeholder.** `guest/stub_guest.py` makes a vowel-formant
  buzz. A real voice model is not bundled or downloaded, and its loading code still
  probes two paths on the original developer's machine before falling back.
- **Load-sensitive tests.** A few Release timing tests can fail on a busy machine; the
  milestone records name them.
- **No AI provider is needed** for anything above. Tocco never calls a network service
  on its own.
