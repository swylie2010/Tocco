# Tocco 0.1.0-mvp release notes

**Experimental test version.** This preview may crash, behave unexpectedly, or lose or damage music. Use copies and keep separate backups of original recordings and complete project folders. See [the preview guide](PREVIEW.md) for installation, removal, AI collaboration and known limits.

Documentation corrected 2026-11-02 against the current source. The historical F80
release tag is `v0.93-f80`. Subsequent source repairs do not change an existing ZIP:
use the package manifest and executable hash to identify the build being tested.

## Release status

The planned MVP implementation is complete. That is not a declaration of
universal hardware compatibility or finished musical quality.
Post-release review has found additional correctness and usability defects, and
repairs are continuing. A historical milestone grant or passing suite must not be
read as proof that every workflow works on the current package.

Human listening, unfamiliar-user trials, physical phone/tablet use, and the wider
audio-device and display-scaling matrix remain incomplete. The 255-track capacity
target was not met. Earlier 16- and 64-track qualification is evidence for the
particular measured workloads, not a promise that every project of that size fits.

## What is included

- Multitrack audio and MIDI recording, input monitoring, count-in, cycle takes,
  comping, MIDI editing, audio timing edits and pitch correction.
- A searchable loop shelf, sampled instruments and patches, programmable drummer,
  guitar/bass rigs, playable sound controls and arpeggiation.
- Arrangement sections, tempo and meter changes, automation, track/bus mixing,
  built-in effects and VST3/CLAP plugin hosting.
- Transactional project saving, named versions, media ownership, portable archives,
  mix/stem export, MIDI export and notation/PDF export.
- A separate Movie window, reference movie import, cue markers and aligned
  soundtrack/movie export. There is no timeline thumbnail strip or scene-cut detector.
- Sixteen piano/guitar lessons with practice playback and note/timing feedback.
  There is no wait-for-note mode; audio assessment is monophonic, not guitar-chord recognition.
- An optional desktop-hosted Web Companion, pairing with desktop confirmation,
  remote performance controls and scratch audio import.
- Local MCP tools and data-only musical style packs. Query `tools/list` for the
  installed executable's actual tool names and input schemas.

See [MANUAL](../MANUAL.md) for operations and [GUIDE](../GUIDE.md) for getting started.
The catalogue in the installed build is authoritative for available sounds;
older release-note counts of seven instruments and eighteen presets were incorrect.

## Known boundaries

- Windows 10/11 x64 is the build target. macOS/Linux and AU/VST2 are not qualified.
- The default build enables WASAPI. ASIO is not enabled. Supported rates and buffer
  sizes depend on the chosen device; no general 64–512-sample hardware claim is made.
- Plugin scanning is isolated, but plugin audio processing runs inside Tocco.
  A native plugin crash can still affect the application. CLAP restart handling
  remains an open issue; use tested plugin/version combinations.
- Bus sends from buses and several effect-tail/tempo-sync edge cases remain under
  review. Verify a critical project's rendered output before relying on it.
- The Web Companion is disabled initially and uses plain HTTP. The desktop panel's
  default loopback address reaches only this PC. A LAN bind is needed for a phone;
  physical separate-device qualification remains pending.
- The drummer targets 4/4. Author other meters as MIDI parts.
- No production neural singing model is bundled. The guest stub is a development
  fixture. Optional external plugins, services and model weights are separate.

## Build, package and extension instructions

Use [BUILDING](BUILDING.md) and [RELEASING](RELEASING.md) for the maintained commands,
including the required run.ps1 wrapper, tests and package verification. Do not use
an old release note's guessed ZIP filename or verification arguments.

Use the loader-matched authoring guides and copy their working examples:

- [Style packs](style-packs/AUTHORING.md): a folder containing `pack.json`.
- [Lessons](../assets/lessons/AUTHORING.md): the documented `schema_version: 1` format.
- [Loop packs](loop-pack-format.md).
- [Native extensions](EXTENDING.md).

The earlier inline style-pack and lesson examples did not match these formats and
have been removed rather than left as instructions that fail when copied.

## Dependencies and content rights

[MANIFEST](MANIFEST.md), [LICENSE](../LICENSE),
[THIRD-PARTY-NOTICES](../THIRD-PARTY-NOTICES.txt) and the per-file
`assets/PROVENANCE.json` records are the maintained references. The build pins JUCE
and Catch2 by commit. JUCE uses AGPLv3 or a commercial licence; Verovio is LGPLv3.
Bundled content includes both CC0 assets and Hydrogen drum samples under
GPL-2.0-or-later with a sampling exception. The previous all-CC0, JUCE 8.0.3,
Verovio 6.1.0, Catch2 3.7.1 and bundled-LAME statements were not accurate.
