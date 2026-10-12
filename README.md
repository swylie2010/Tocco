# Tocco

Current development: [round-31 runway](docs/superpowers/specs/2026-10-05-virtual-parity/README.md), beginning with R31. [Inherited evidence and next owners](docs/superpowers/specs/2026-10-05-virtual-parity/r31-carryovers.md) distinguish accepted scope from pending qualification.

October 5 listening clarification: Sowily chose the original as the passage he felt he could sing over then. This is a situational choice, not a judgment of alternative quality; saved Reject events and original evidence remain unchanged.

Tocco is a highly optimized, real-time, AI-native C++ Digital Audio Workstation (DAW) framework built on JUCE 8. It features multitrack audio/MIDI playback, a C++ soft-synth engine, piano roll editing, live hardware recording, input latency calibration, and a Model Context Protocol (MCP) JSON-RPC bridge allowing Large Language Model (LLM) agents to observe and drive DAW state mutations.

---

## Installed sound shelf

Open **Loops** to search and audition the shipped starter loops or add your own folder. **Packs…** installs, validates or removes an optional loop pack. Drag a loop into a song to keep a project-owned copy. In a track's instrument menu, preview a patch before choosing **Use on track**. Preview level has reset and bypass controls and does not change the inserted mix.

The production ZIP includes the manual and `package-manifest.json`. Build and verify a fresh artifact with `pwsh -File run.ps1 -TimeoutMinutes 90 pwsh -File package.ps1`. The script retains the extracted runtime and an `identity.json` with its hashes. See [the manual](MANUAL.md) for normal use and [loop pack format](docs/loop-pack-format.md) for optional pack authors.

## Key Features

- **Real-Time DSP Engine:** Multi-track mixing, atomic level peaks metering, in-memory resampling audio region playback, and a polyphonic soft-synth (supporting Sine, Square, Triangle, and Sawtooth shapes with ADSR envelope transitions).
- **Interactive Piano Roll Grid:** Scrollable note grids and piano keyboard. Supports double-clicking regions to edit, dragging notes synchronously, and real-time active key highlights.
- **Multitrack Recording:** Arming controls, live input monitoring, and high-performance background file streaming utilizing JUCE `ThreadedWriter` background disk streams.
- **Latency Calibration Utility:** Sends a 1kHz click transient and measures loopback input to automatically calculate reported hardware delay vs real-world roundtrip latency, with sub-millisecond precision manual offset sliders.
- **Model Context Protocol (MCP):** Connects to AI agents over standard input/output (stdio) channels using a lightweight, stateless JSON-RPC 2.0 protocol.

---

## Recommended Free VST3 Plugins

Tocco hosts third-party VST3 instrument and effect plugins out of the box. The following free, open-source VST3 plugins are highly recommended to expand sound generation and processing:

- **Surge XT** ([surge-synthesizer.github.io](https://surge-synthesizer.github.io/)): A feature-packed open-source hybrid synthesizer with extensive oscillator modes, filters, and modulation options.
- **Dexed** ([asb2m10.github.io/dexed](https://asb2m10.github.io/dexed/)): An accurate FM multi-platform synth plugin closely modeled on the Yamaha DX7.
- **Vital** ([vital.audio](https://vital.audio/)): A high-quality spectral warping wavetable synthesizer with intuitive visual modulation and preset routing.


---

## Keyboard Shortcuts (Keybindings)

Tocco supports full keyboard controls for transport, editing, and typing.

| Action | Shortcut Key | Description |
|---|---|---|
| **Toggle Play/Stop** | `Spacebar` | Play or stop session transport playback. Commits any active recording. |
| **Toggle Record** | `R` / `r` | Start or stop recording on armed tracks. |
| **Go to Beginning** | `Return` / `Backspace` | Seeks the playhead position directly back to `0.0` beats. |
| **Undo Action** | `Ctrl + Z` | Rollback the last executed transaction in the undo stack. |
| **Redo Action** | `Ctrl + Y` / `Ctrl + Shift + Z` | Redo the last undone command transaction. |
| **Octave Down** | `Z` / `z` | Lowers the musical typing keyboard octave by one. |
| **Octave Up** | `X` / `x` | Raises the musical typing keyboard octave by one. |
| **Musical Typing** | `A` to `'` keys | Play note inputs live (A-row = white keys, W-row = black keys). |

---

## C++ Core Architecture

Tocco is built on a strict **Triple-Thread Architecture**:
1. **Audio Thread (Real-Time):** Executes digital signal processing in JUCE `processBlock` callback. Operates under lock-free, allocation-free, and non-blocking rules.
2. **Main/UI Thread:** Manages GUI rendering, user interactions, and dispatches mutation transactions.
3. **MCP Server Thread:** Processes stdio JSON-RPC streams asynchronously, dispatching commands to the main thread.

### The Command Pattern
All mutations to track, region, note, or parameter states are reified as `Command` objects executing through the C++ `UndoStack`. The GUI panels and the remote MCP server use the identical command vocabulary execution path.

---

## Model Context Protocol (MCP) Tools

When launched in `--headless` mode, Tocco executes an MCP server over stdio. It exposes two tools to LLM agents:

### 1. `get_shadow_state`
Retrieves a JSON representation of the entire DAW project:
```json
{
  "jsonrpc": "2.0",
  "id": 1,
  "method": "tools/call",
  "params": {
    "name": "get_shadow_state",
    "arguments": {}
  }
}
```

### 2. `dispatch_command`
Applies a state-altering command. The `command_name` specifies the mutation, and `arguments` contains its parameters:
```json
{
  "jsonrpc": "2.0",
  "id": 2,
  "method": "tools/call",
  "params": {
    "name": "dispatch_command",
    "arguments": {
      "command_name": "add_track",
      "arguments": {
        "id": "trk_1",
        "name": "Bass Synth",
        "type": "midi"
      }
    }
  }
}
```

#### Command Vocabulary Reference:
- **Tracks:** `add_track`, `delete_track`, `rename_track`, `arm_track`
- **Transport:** `play`, `stop`, `seek` (`position_beats`), `set_tempo` (`bpm`), `set_time_signature` (`numerator`, `denominator`), `toggle_record`
- **Mixing:** `set_volume` (`track_id`, `volume_db`), `set_pan` (`track_id`, `pan`), `toggle_mute` (`track_id`)
- **Audio File I/O:** `import_audio_file` (`track_id`, `filePath`), `import_midi_file` (`track_id`, `filePath`), `render_to_file` (`filePath`, `start_beat`, `end_beat`; runs as a background job -- returns `created_id`, the file exists when `get_job` says `done`)
- **Midi Note Editing:** `add_midi_note`, `update_midi_note`, `delete_midi_notes`

---

## Build & Test Instructions

### Prerequisites
- CMake (version 3.22 or higher)
- Visual Studio 2019/2022 C++ compilers (Windows)
- **Git, and an internet connection for the first build.** CMake fetches JUCE and
  Catch2 from GitHub at configure time; they are not vendored in this repository.
  Later builds work offline.
- Python 3.10+ (only for the integration tests; standard library only, nothing to install)

Expect the first build to take a while — it compiles JUCE and Verovio from source
as well as Tocco itself.

### Build compilation
To build the DAW natively from the repository root:
```bash
cmake -B build -S . -DCMAKE_BUILD_TYPE=Debug
cmake --build build
```
This builds three targets under `build/Debug/`:
- `Tocco.exe` - The native GUI DAW application.
- `unit_tests.exe` - The C++ unit test runner.
- `musique_core.lib` - The core engine static library.

### Running C++ Unit Tests
All unit tests are written using Catch2:
```bash
./build/Debug/unit_tests.exe
```

### Running E2E Python Integration Tests
Simulates an LLM agent controlling the DAW in headless mode over MCP:
These use only the Python standard library — there is nothing to `pip install`.
```bash
python tests/e2e/test_mcp_e2e.py
```
*(Alternatively, execute the helper script `powershell -File run_tests.ps1` to compile and run all suites in sequence).*

---

## Licensing

Tocco is **dual-licensed**. Pick the door that fits you.

### Door 1 — Free, under the AGPLv3

Tocco is free software under the [GNU Affero General Public License v3](LICENSE). You may download it, build it, use it, and modify it for yourself at no cost — including making music you sell, and using it in a commercial studio. Nothing is owed for using Tocco.

The condition is this: **if you distribute Tocco, or a modified version of it, or run it as a network service, you must release your complete corresponding source code under the AGPLv3 as well.** You cannot take Tocco closed-source. This applies to the network case too — that is the difference between the AGPL and the ordinary GPL, and it is deliberate, because Tocco embeds an MCP server designed to be driven remotely.

### Door 2 — Commercial licence

If you want to build a **closed-source or proprietary** product on top of Tocco, the AGPLv3 does not permit it. A separate commercial licence is available from the copyright holder on negotiated terms. Contact Sowily.

### Third-party obligations

Tocco builds on JUCE, which is *itself* dual-licensed under AGPLv3 or a paid commercial licence. JUCE's free "Starter" tier allows closed-source distribution only while gross revenue across all JUCE-based work remains under **USD $20,000/year**.

**A commercial licence to Tocco does not grant you any rights to JUCE.** You must obtain your own JUCE licence directly from Raw Material Software. The same is true of Verovio (LGPLv3) and the other components listed in [THIRD-PARTY-NOTICES.txt](THIRD-PARTY-NOTICES.txt).

### Contributing

Tocco does not currently accept outside contributions. This is not unfriendliness — accepting a patch would give its author copyright over part of Tocco, which would remove the ability to offer Door 2 at all. If contributions open in future, a Contributor Licence Agreement will be required first.

Copyright © 2026 Sowily. All rights reserved.
