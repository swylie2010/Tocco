# Tocco

**Experimental test version — not a stable release. Tocco may crash, behave unexpectedly, or lose or damage your music. Keep separate backups of recordings and complete project folders. Test with copies, never your only copy.**

## Install Tocco — start here

### [⬇ DOWNLOAD TOCCO FOR WINDOWS](https://github.com/swylie2010/Tocco/releases/download/untagged-83a653cc3994cc8b4f02/Tocco-Windows-Install.zip)

The button downloads **Tocco-Windows-Install.zip**. Right-click the downloaded ZIP and choose **Extract All**. Open **Tocco → INSTALL → START HERE**, then press:

**PUSH TO BEGIN INSTALLATION**

Follow the setup wizard. Then open **Tocco** from your Windows Start menu. Windows 10/11, 64-bit PC. No programming tools needed. The download includes the sound library (about 1 GB).

### Uninstall just as easily

Open **INSTALL → START HERE** again and press **Uninstall Tocco**. You can also search the Windows Start menu for **Uninstall Tocco**, or use **Settings → Apps → Installed apps → Tocco Preview (experimental) → Uninstall**. Close Tocco and save your work first. Your songs and personal settings stay.

**Already used GitHub's green Code → Download ZIP button?** Extract that ZIP, open the **[INSTALL](INSTALL)** folder and open **START HERE**. Its setup window helps you get the Windows installer. You do not need to understand or build the source code.

**Private review in progress:** the download is currently an owner-review draft, requiring the owner's GitHub login. Public availability and an unassisted install/uninstall trial are still release requirements. The installer is unsigned; do not turn off Windows security to run it.

Tocco is an early functional DAW for recording, arranging, collaborating with an external AI assistant, and exporting music. Feedback from people trying it is welcome. Start with the [preview guide](developer/PREVIEW.md), [capabilities and limits](developer/CAPABILITIES.md), and [release notes](developer/RELEASE-NOTES-0.1.0-mvp.md). Developers start at [developer/](developer/README.md).

Tocco is a highly optimized, real-time, AI-native C++ Digital Audio Workstation (DAW) framework built on JUCE. It features multitrack audio/MIDI playback, a C++ soft-synth engine, piano roll editing, live hardware recording, input latency calibration, and a Model Context Protocol (MCP) JSON-RPC bridge allowing Large Language Model (LLM) agents to observe and drive DAW state mutations.

---

## Start making music

Use the Windows setup executable for an installation you can remove through **Settings > Apps > Installed apps > Tocco Preview (experimental) > Uninstall**. The optional portable ZIP does not register an uninstaller: extract the whole ZIP and open **Tocco.exe**. See [installation and removal](developer/PREVIEW.md#install-and-remove), including how to remove an older ZIP copy without losing songs.

Press **F1** for searchable offline help. Choose **File > New from Template** (Ctrl+Shift+N): Acoustic Song, Electronic Groove or Band Arrangement. Use Options > Audio Settings if you hear nothing. Save your copy in Documents; import with Ctrl+I, save with Ctrl+S and export with Ctrl+E. Bundled sounds need no download or AI provider. See the [manual](MANUAL.md).

## Installed sound shelf

Open **Loops** to search and audition 240 non-placeholder loops, including eight new collections, or add your own folder. **Packs…** installs, updates, validates or removes an optional loop pack and offers **Create Loop from Selection**. Drag a loop into a song to keep a project-owned copy. In a track's instrument menu, preview a patch before choosing **Use on track**. Preview level has reset and bypass controls and does not change the inserted mix.

The setup and portable ZIP include the manual, AI bridge and `package-manifest.json`. With NSIS installed and `makensis` on PATH, build and verify fresh artifacts with `pwsh -File run.ps1 -TimeoutMinutes 90 pwsh -File package.ps1`. Use `-PortableOnly` explicitly if you only need the ZIP. The script retains the extracted runtime and an `identity.json` with artifact hashes. See [the manual](MANUAL.md) for normal use and [loop pack format](developer/loop-pack-format.md) for optional pack authors.

## Key Features

- **Real-Time DSP Engine:** Multi-track mixing, atomic level peaks metering, in-memory resampling audio region playback, and a polyphonic soft-synth (supporting Sine, Square, Triangle, and Sawtooth shapes with ADSR envelope transitions).
- **Interactive Piano Roll Grid:** Scrollable note grids and piano keyboard. Supports double-clicking regions to edit, dragging notes synchronously, and real-time active key highlights.
- **Multitrack Recording:** Arming controls, live input monitoring, and high-performance background file streaming utilizing JUCE `ThreadedWriter` background disk streams.
- **Latency Calibration Utility:** Sends a 1kHz click transient and measures loopback input to automatically calculate reported hardware delay vs real-world roundtrip latency, with sub-millisecond precision manual offset sliders.
- **Model Context Protocol (MCP):** Connects to AI agents over standard input/output (stdio) channels using a lightweight, stateless JSON-RPC 2.0 protocol.

---

## Optional plugins

Tocco hosts VST3 and CLAP instrument and effect plugins. External plugins are optional and are not bundled. Obtain them from their authors under their own licence terms. Compatibility varies; try plugins in a disposable project before relying on them.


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

When launched in `--headless` mode, Tocco executes an MCP server over stdio. Use `tools/list` to discover the installed build's current tool catalogue. Two core operations are:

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
- **Audio File I/O:** `import_audio_file` (`track_id`, `file_path`, `start_beat`), `import_midi_file` (`track_id`, `file_path`, `start_beat`), `render_to_file` (`file_path`, `start_beat`, `end_beat`; runs as a background job -- returns `created_id`, the file exists when `get_job` says `done`)
- **Midi Note Editing:** `add_midi_note`, `update_midi_note`, `delete_midi_notes`

---

## Building, testing and extending

**[developer/BUILDING.md](developer/BUILDING.md)** takes a fresh copy to a built, tested and
packaged app: Windows, Visual Studio 2019 Build Tools, CMake, PowerShell 7 and Python
(`python -m pip install -r requirements.txt`; numpy is needed to build). Its steps are run
by `tools/prove_clean_checkout.ps1` in a clean copy, so the guide is tested, not just written.
The first configure downloads JUCE and Catch2 at pinned commits; after that no network is needed.

The short form, from the folder holding `CMakeLists.txt`:

```powershell
pwsh -File run.ps1 -TimeoutMinutes 30 cmake -S . -B build -G "Visual Studio 16 2019" -A x64
pwsh -File run.ps1 -TimeoutMinutes 300 cmake --build build --config Release
pwsh -File run.ps1 -TimeoutMinutes 240 pwsh -File tools/run_suite.ps1 -Config Release
```

Unit tests always go through `tools/run_suite.ps1`, which reports how many cases were
*executed* against how many were *registered*. End-to-end tests drive `Tocco_testing.exe`
over MCP: `python tests/e2e/test_mcp_e2e.py`.

More for developers, in [developer/](developer/README.md): how Tocco is put together and
why its guards exist ([ARCHITECTURE](developer/ARCHITECTURE.md)), adding a style pack or a
native musical operation ([EXTENDING](developer/EXTENDING.md)), what works and what does not
([CAPABILITIES](developer/CAPABILITIES.md)), dependencies and licences
([MANIFEST](developer/MANIFEST.md)), problem reports ([ISSUES](developer/ISSUES.md)) and
the release checklist ([RELEASING](developer/RELEASING.md)). Forking and contributing:
[CONTRIBUTING.md](CONTRIBUTING.md).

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

Forks are welcome under the AGPLv3: see [CONTRIBUTING.md](CONTRIBUTING.md) for what that allows and requires.

Copyright © 2026 Sowily. All rights reserved.
