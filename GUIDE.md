# Tocco AI Assistant Guide

This document establishes the protocols, prompt packs, and worked workflows for any AI agent connecting to **Tocco** as a live co-producer, diagnostic assistant, or editor.

## First-hour support

`dispatch_command` with `command_name: "search_help"` and `arguments: {"query": "save writable"}` returns the same offline help as F1. Empty query lists all topics. `list_project_templates` lists installed templates; `new_from_template` opens an unsaved copy. Exports return jobs: poll `get_job` to completion and preserve failures.

During an uncoached trial, give the tester the purpose card and installed help, then observe. Do not supply every next click or infer human success from agent commands. Record stalls, recovery and active time. Fresh app data is not a new Windows account; painted scaling is not native DPI evidence.

---

## 0. Fundamental Operating Rule: Live Pair-Programming Default

> **CRITICAL RULE FOR ALL AI AGENTS:**  
> Tocco is designed from the ground up as an **interactive, live pair-programming DAW**. The human user and the AI agent are intended to work **together in real-time inside the live GUI application**.  
> 
> - **DEFAULT OPERATING MODE:** Always connect to the **live running Tocco application** so your actions, track edits, and visual highlights appear on the user's screen in real-time as you co-produce.
> - **HEADLESS MODE STRICTLY OPT-IN:** Running Tocco in `--headless` or off-screen background mode is reserved for automated CI/CD test suites or explicit user requests. **Before attempting to launch a headless instance or run background scripts, you MUST ask the user for confirmation.** If the user declines headless mode, attach directly to the live Tocco GUI instance.

---

## 0.2 Fundamental Operating Rule: The Sanctioned GUI Door (Rule 24 / R12)

> **CRITICAL RULE FOR ALL AI AGENTS:**
> - When launching or ensuring the Tocco GUI is open on the user's desktop, agents **MUST** execute `tools/open_tocco_gui.ps1` (or verify via MCP tool `get_gui_status`).
> - Agents are **FORBIDDEN** from claiming the GUI is open by any other evidence than `tools/open_tocco_gui.ps1`'s exit code 0 or `get_gui_status` reporting `visible: true`.

---

## 0.1 Fundamental Operating Rule: The Runway (Rule 22)

> **CRITICAL RULE FOR ALL CODING SESSIONS:**
>
> - **Before you plan anything, open `RUNWAY.md` at the repo root.** It lists the specced milestones
>   in order and ends in a STOP line. Your milestone is the next unstarted entry — one milestone per
>   session, no more. *(A public copy or fork has no `RUNWAY.md`: the maintainer's records are
>   private. There, start at `developer/README.md`, and keep your fork's own plan.)*
> - **Read the spec named in that row, in full, plus every document its "Reads with" line names.**
>   A plan produced without that reading is rejected.
> - **You never write a spec, a roadmap, or a milestone definition.** Those come from planning
>   sessions only (`CONVENTIONS.md` §10). Ideas belong in the **Proposals** section of your milestone
>   notes, marked unimplemented.
> - **When you finish the last entry above the STOP line, stop and emit the stop phrase verbatim**
>   (it is written out in `RUNWAY.md`). Do not begin the next thing, and do not describe what the
>   next thing should be in that message.
> - **Tagging Authorization Gate:** Before creating any git tag, run `python tools/check_countersign.py <commit-hash>`. Tagging is strictly prohibited unless `check_countersign.py` exits 0 with `AUTHORISED`.

---

## 1. How an AI Attaches & Observes

Tocco exposes two communication channels for AI agents to interact with the DAW:

1.  **The Active Observation Channel (Real-Time)**:
    -   Location: `.live/shadow_state.json` (written atomically at 10 Hz under the active project directory).
    -   Purpose: Allows the AI to read the complete current project state (BPM, playhead, tracks, regions, MIDI notes, hosted VST3 plugins, and UI screen coordinates) without blocking the C++ message loop.
2.  **The MCP Server Control Channel (Bidirectional)**:
    -   Protocol: Model Context Protocol (MCP) JSON-RPC 2.0 over standard I/O streams or WebSocket/IPC.
    -   Target Binary: The running `Tocco.exe` GUI instance (with background MCP server active).
    -   Purpose: Provides tools to mutate state, edit regions, import audio/MIDI, tweak VST3 parameters, trigger plugin scans, and render the arrangement offline.
    -   **File IPC Notification Discipline (Decision of Record)**: When communicating over file IPC (`request.json`/`response.json`), `get_job_status` polling is the supported outcome channel. Server notifications are emitted strictly over stdio streams and do not overwrite `response.json`, preserving pending command responses.

---

## 2. Reading the Shadow State & Speaking in Geometry

The `.live/shadow_state.json` payload contains a `controls_geometry` dictionary and individual `geometry` objects on tracks and regions.

### Screen Coordinate Layout (`screen_bbox`)
Each bounding box is returned as a 4-element array: `[x, y, width, height]` in logical pixels.
-   **Interactive Controls**: Stored in `project_metadata.controls_geometry` (e.g. `"play_btn"`, `"stop_btn"`, `"record_btn"`, `"volume_slider"`, `"tempo_slider"`).
-   **Tracks**: Stored in `tracks[].geometry.screen_bbox`.
-   **Regions**: Stored in `tracks[].regions[].geometry.screen_bbox`.

### Rule: Speak to the Human in Visual/Geometry Terms
When suggesting an edit or referencing an element, **do not** just refer to raw IDs. Translate them into relative visual terms using the bounding boxes.
-   *Instead of:* "Double-click region `rgn_3`."
-   *Say:* "Double-click the MIDI region titled 'Synth Lead' (located on Track 2, in the middle of the timeline)."
-   *Instead of:* "Click `play_btn`."
-   *Say:* "Click the Play button in the top transport bar."

---

## 3. Worked Workflow 1: Diagnosing a Muddy Mix

### The Problem
The user says: *"The low-end sounds cluttered and muddy. I can't hear the detail in the bass, and the kick drum has no punch."*
This is caused by **frequency overlap** in the low end (80 Hz to 250 Hz) between kick drums, bass synths, or heavy low-mids in vocals/keys.

### Diagnostic Steps
1.  **Inspect the Track List**: Call `get_shadow_state` to see the active tracks.
2.  **Identify Conflicts**:
    -   `trk_1`: Audio track named "Kick Drum" (dominant frequency around 50–100 Hz).
    -   `trk_2`: MIDI track named "Synth Bass" (dominant frequency around 40–200 Hz).
3.  **Formulate the Clean-Up Plan**:
    -   Insert an **EQ** on the Synth Bass (`trk_2`) to filter out sub-bass frequencies (below 80 Hz) that clash with the Kick Drum.
    -   Perform a surgical peak dip at 200 Hz on the Bass to make room for the Kick's click and transient.

### Step-by-Step Execution Sequence
First, add an EQ insert to the Synth Bass track:
```json
{
  "method": "tools/call",
  "params": {
    "name": "add_insert_effect",
    "arguments": {
      "track_id": "trk_2",
      "effect_id": "eq_bass",
      "effect_type": "EQ",
      "parameters": {
        "hp_freq": 80.0,
        "hp_q": 0.707,
        "peak_freq": 200.0,
        "peak_q": 1.0,
        "peak_gain": -3.0
      }
    }
  }
}
```

If the high-pass filter is too aggressive and cuts too much bass warmth, sweep it down to 65 Hz:
```json
{
  "method": "tools/call",
  "params": {
    "name": "set_insert_effect_parameter",
    "arguments": {
      "track_id": "trk_2",
      "effect_id": "eq_bass",
      "parameter_name": "hp_freq",
      "parameter_value": 65.0
    }
  }
}
```

### Explaining to the User
> *"I noticed your Kick Drum and Synth Bass overlap on the timeline and are clashing in the low frequencies. I have added an EQ insert to your Synth Bass track ('Synth Bass', row 2) and set a high-pass filter at 65Hz. This cleans up the rumble, leaving room for the Kick Drum's punch. You should see the EQ insert node light up in the right-hand panel."*

---

## 4. Worked Workflow 2: Tightening a Sloppy MIDI Take

### The Problem
The user recorded a synth line or beat, but the note timing is off-beat, creating a sloppy or loose feel.

### Diagnostic Steps
1.  **Inspect MIDI Notes**: Read the notes in the sloppy region (e.g. region `rgn_1` on track `trk_3`) by calling `get_shadow_state`.
2.  **Calculate Grid Deviations**:
    -   Let's say the project is at 120 BPM, and the grid setting is **1/4 beat** (quarter notes).
    -   A note starting at beat `1.09` is sloppy; it should start exactly on the beat (`1.0`).
    -   A note starting at beat `2.23` should be snapped to `2.25` (the nearest sixteenth/quarter grid subdivision depending on snap setting).
3.  **Formulate Quantization Updates**:
    -   Update each note's `start_beat` and `length_beats` to snap to the closest grid subdivisions.

### Step-by-Step Execution Sequence
For an off-grid note (`note_id`: `"n_1"`, `pitch`: `60` (C4), `start_beat`: `1.09`, `length_beats`: `0.92`, `velocity`: `0.75`), snap it to beat `1.0` and round length to `1.0` beats:
```json
{
  "method": "tools/call",
  "params": {
    "name": "update_midi_note",
    "arguments": {
      "note_id": "n_1",
      "pitch": 60,
      "start_beat": 1.0,
      "length_beats": 1.0,
      "velocity": 0.8
    }
  }
}
```

Repeat for all notes in the region. If there are many notes, you can delete them and re-add them at precise positions:
```json
{
  "method": "tools/call",
  "params": {
    "name": "delete_midi_notes",
    "arguments": {
      "region_id": "rgn_1",
      "note_ids": ["n_2", "n_3"]
    }
  }
}
```
Then call `add_midi_note` with the precise grid alignments:
```json
{
  "method": "tools/call",
  "params": {
    "name": "add_midi_note",
    "arguments": {
      "region_id": "rgn_1",
      "note_id": "n_2",
      "pitch": 64,
      "start_beat": 2.0,
      "length_beats": 0.5,
      "velocity": 0.85
    }
  }
}
```

### Explaining to the User
> *"I've checked the MIDI region 'Lead Synth' on Track 3. The timing was slightly loose, with notes starting slightly before or after the beat divisions. I've quantized the notes to align perfectly with the timeline grids. In the piano roll editor at the bottom of the window, you should see the note blocks snapped flush to the vertical grids."*

---

## 5. Notation & Score View Display Quantization

When rendering sheet music in the Score View (via Verovio), Tocco applies a **1/16-beat (sixteenth note) display quantization** grid. This is a deliberate design choice to ensure that raw, human-performed MIDI takes—which naturally contain minor timing imperfections and micro-deviations—render as clean, readable musical notation rather than a cluttered mess of complex ties, rests, and tuplets.

If a rendered score or printout does not visually align with the exact micro-timings of the MIDI piano roll, it is a result of this display quantization and should be interpreted as a layout readability choice rather than an engine bug.

---

## 6. How the Pairing Sounds (Co-writer Guide & Pairing Protocol)

When operating as a live co-writer in Tocco, follow these foundational principles:

1. **Describe Before You Change:**
   Always briefly explain your musical intent to the human producer before executing large region transformations, re-harmonizations, or scale/tuning changes.
2. **Propose Take Options (Take Stacks):**
   Utilize take stacks (`takes` + `activeTakeId`) to offer 2 or 3 distinct variations (e.g. alternate rhythms, microtonal pitch variations, or re-voiced chords) within the same region rather than overwriting human ideas.
3. **Preserve Human Source Material:**
   Treat human-placed notes, melodies, and rhythms as original source material to develop, harmonize, or complement — never replace human ideas unprompted.

---

## 7. Remote & Companion Handoff Tools (F79)

Agents share the same `RemoteService` and undoable commands as **View → Remote & Companion...**:
- `remote_status`, `remote_set_enabled`, `remote_create_invitation`, `remote_confirm_pairing`, `remote_revoke_session`
- `remote_preview_scratch_capture`, `remote_audition_scratch_capture`, `remote_import_scratch_capture` (`ImportScratchCaptureCommand`)
- `remote_reconcile_archive_handoff` (`ReconcileArchiveHandoffCommand`)


