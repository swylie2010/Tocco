# Remote & Companion (`developer/REMOTE.md`)

This document records the Stage 1 platform spike and the architecture of Tocco's paired companion remote control, performance surface, scratch idea capture, and portable project archive handoff (`F79: Away from the Desk`, requirements `E05` and `E06`).

---

## 1. Supported Companion Platforms & Transport Spike

### Supported Companion Targets
- **Primary Companion Client (`assets/remote/`):** A zero-dependency, touch-first Web Companion (`index.html`, `app.js`, `styles.css`, `manifest.json`) served directly by Tocco's embedded HTTP/LAN endpoint (`RemoteService::HttpServerThread` in `src/remote/RemoteHttpServer.inc`).
- **Compatible Mobile & Tablet Browsers:**
  - **iOS / iPadOS:** Safari 15+ and Chrome on iPhone and iPad (home-screen Web App manifest supported).
  - **Android:** Chrome / Edge / Firefox on Android phones and tablets.
  - **Desktop / Tablet Windows & macOS:** Edge, Chrome, Firefox, and Safari for local loopback or multi-screen studio setups.

### Transport & Security Model
- **Default Disabled State:** `RemoteService` starts **disabled by default** (`mEnabled = false`). No TCP listener is opened unless the user explicitly enables Remote Control in **View -> Remote & Companion...** (or via the `remote_set_enabled` MCP tool) and starts the endpoint.
- **Bind Scope:** Defaults to `127.0.0.1` (loopback) or `0.0.0.0` (local Wi-Fi / LAN) on a user-selected port (`1024..65535` or `0` for OS-assigned ephemeral port).
- **Microphone Capture & Browser Secure Contexts (No Weakened Browser Security):**
  - Mobile browsers require a Secure Context (`https://` or `http://localhost` / `127.0.0.1`) to expose live `navigator.mediaDevices.getUserMedia({ audio: true })`.
  - Tocco **never** asks users to launch browsers with `--unsafely-treat-insecure-origin-as-secure` or disable TLS verification:
    1. On `localhost` / `127.0.0.1` or behind a local TLS reverse proxy (`https://<lan-ip>`), the companion uses live Web Audio `getUserMedia` with an explicit permission prompt (`1. Request Mic Permission`) and encodes 16-bit mono PCM WAV in the browser.
    2. On plain `http://<lan-ip>` without TLS, the companion automatically offers the standard HTML5 native OS microphone capture sheet (`<input type="file" accept="audio/*" capture="microphone">`), which invokes the native iOS Voice Memos / Android Recorder sheet under full OS permission control without weakening browser security flags.

---

## 2. Explicit Pairing, Session Confirmation & Instant Revocation (Stage 1)

1. **Single-Use Short-Lived Invitation (`createInvitation`):**
   - Generates a unique `invitation_id` (`inv_...`), a 6-digit human-readable `pairing_code`, and a 128-bit `invitation_secret` (`sec_...`) with a bounded TTL (`RemoteLimits::kDefaultInvitationTtlMs = 5 minutes`, clamped to `1 s .. 30 min`).
2. **Companion Pairing Request (`requestPairing` / `POST /api/v1/pair/request`):**
   - Verifies that remote control is enabled, the invitation has not expired, and the invitation has not already been consumed.
   - Constant-time compares both `pairing_code` and `invitation_secret`.
   - Marks the invitation consumed (`consumed = true`) so any replay is immediately refused with `invitation_already_used`.
   - Creates a session in `PendingConfirmation` status (`session_id = sess_...`). No `session_token` is revealed until the desktop user confirms.
3. **Desktop Confirmation (`confirmPairing`):**
   - The desktop user explicitly clicks **Accept Pairing** or **Reject Pairing** in **View -> Remote & Companion...** (or calls `remote_confirm_pairing`).
   - Accepting transitions the session to `Active`, binds it to the current `project_id` and `currentSongSession()`, and issues the 192-bit `session_token` (`tok_...`).
4. **Revocation (`revokeSession` / `revokeAllSessions`):**
   - Immediately transitions the session to `Revoked`, invalidates its `session_token`, releases all held MIDI notes (`triggerLiveNoteOff`), and cancels any incomplete mix/sound gestures without stopping unrelated desktop playback.

---

## 3. Bounded Capability Allowlist & Forbidden-Action Refusal

Every remote packet is checked against an explicit capability allowlist **before** touching project or engine state:

### Allowed Capabilities (`isAllowedAction`)
- `session.heartbeat`, `session.status`, `session.disconnect`
- `transport.play`, `transport.stop`, `transport.record`, `transport.seek`, `transport.set_loop`, `transport.set_metronome`, `transport.set_count_in`
- `mix.set_gain`, `mix.set_pan`, `mix.set_mute`, `mix.set_solo`, `mix.set_arm`, `mix.gesture_begin`, `mix.gesture_move`, `mix.gesture_end`, `mix.gesture_cancel`
- `sound.set_controls`, `sound.set_xy`, `sound.set_arpeggiator`
- `performance.note_on`, `performance.note_off`, `performance.all_notes_off`
- `scratch.upload`

### Explicitly Refused Capabilities (`isExplicitlyForbiddenAction`)
- Any action naming shell/process execution (`shell.*`, `exec`, `powershell`, `cmd`, `bash`, `system`), arbitrary filesystem access (`fs.*`, `file.*`, `delete_file`, `write_file`), plugin installation/scanning (`plugin.*`, `vst.*`), or AI provider/model configuration (`ai.*`, `llm.*`, `provider.*`, `api_key`) is refused immediately with `status: "refused"`, `code: "forbidden_capability"` and zero state mutation.

---

## 4. Ordering, Idempotency, Revision Safety & Disconnect Cleanup (Stage 2)

- **Monotonic Sequence & Duplicate Idempotency:**
  - Each `RemoteSession` tracks `lastSequence` and caches `lastResponseCached`.
  - If `sequence == session.lastSequence` (network retry), Tocco returns the cached response with `"duplicate_replayed": true` without re-executing the command or creating a second Undo entry.
  - If `sequence < session.lastSequence`, Tocco refuses with `code: "out_of_order_sequence"`.
- **Song & Revision Conflict Detection:**
  - Every mutating command checks `project_id`, `song_session`, and `expected_revision` against `project.projectId`, `currentSongSession()`, and `undoStack.getVersion()`.
  - Stale revisions or switched songs are refused with `code: "revision_conflict"` or `"project_switched"`, returning a fresh `current_song` snapshot so the companion can resynchronize cleanly.
- **Bounded Touch Gestures:**
  - `mix.gesture_begin` captures the initial track parameter value (`startValueDb` / `startPan`).
  - `mix.gesture_move` updates live engine monitoring without pushing intermediate Undo entries.
  - `mix.gesture_end` restores the pre-drag value and commits a single `SetVolumeCommand` or `SetPanCommand` on `UndoStack`.
  - `mix.gesture_cancel` (or disconnect/timeout/revocation/song-switch) restores the initial value and leaves zero Undo entries.
- **No Hung Notes on Disconnect or Lost Note-Off:**
  - Each session tracks active `heldNotes` (`(trackId, pitch)`).
  - On `disconnectSession`, `sweepExpiredSessions` (heartbeat timeout), `revokeSession`, `setEnabled(false)`, or `SongSwitch::retireSongBeingLeft` / `reconcileSongContext`, `releaseSessionPerformanceStateLocked` immediately sends `triggerLiveNoteOff` for every held note on that session and restores any incomplete gesture, while leaving desktop transport playback untouched.

---

## 5. Scratch Capture & Portable Project Archive Handoff (Stage 3)

### Scratch Capture Quarantine & One-Step Undoable Import
1. **Quarantine Staging (`stageScratchCapture` / `stageScratchCaptureBytes`):**
   - Verifies SHA-256 integrity, enforces bounded file size (`RemoteLimits::kMaxScratchWavBytes = 24 MiB`) and duration (`RemoteLimits::kMaxScratchDurationSeconds = 120.0 s`), checks free disk space (`storageRefusal`), and validates audio headers via `admitMediaFile` (`MediaAdmission.h`).
   - Stores the WAV and metadata (`title`, `userNotes`, `musicalIntention`, `clientLabel`, `sampleRate`, `channels`, `durationSeconds`, `sha256`) in `%APPDATA%\Tocco\remote\scratch\`.
2. **Destination Preview & Audition (`previewScratchDestination`, `auditionScratchCapture`):**
   - Computes exact bar/beat placement (`barAndBeatAt` + `TempoMap::secondsToBeatsSpan`) and previews whether a new Audio track will be created or an existing unlocked/unfrozen Audio track will be used.
   - Auditions the staged WAV through `AudioEngine::previews()` (`PreviewOwner`) without mutating `ProjectState` or `UndoStack`.
3. **Import (`ImportScratchCaptureCommand`):**
   - Copies the WAV into the song's `audio/` folder when the song has a saved project folder, creates the Audio track (if `"new"`) and `Region` with `Take`, and appends preserved `userNotes` / `musicalIntention` to `project.songNotes`.
   - Direct `ImportScratchCaptureCommand::undo` restores `project.tracks`, `project.songNotes`, and cleans up the copied project audio file while keeping the staged capture in `%APPDATA%\Tocco\remote\scratch\`; when executed through `UndoStack`, `SnapshotCommand` retains the copied file reference while the entry remains on the redo stack and releases it under R22 s3 rule 5 when evicted or cleared.

### Portable Project Archive Reconciliation (`ReconcileArchiveHandoffCommand`)
1. **Packaging & Staging (`exportProjectArchiveForHandoff`, `stageIncomingArchiveHandoff`):**
   - Uses `archiveProject` and `archiveSelfContainmentProblems` (`ProjectArchive.h`) to verify self-containment (song file, `CONTENTS.txt`, copied audio assets, no external absolute path references).
   - Computes a content digest across the archive and compares `projectId` and `sourceVersion` against the open song and target directory.
2. **Conflict Classification & Refusal of Silent Overwrite:**
   - Classifies transfers as `none` (clean), `duplicate_transfer`, `older_than_open_project`, `newer_than_open_project`, `diverged_revision`, or `destination_exists`.
   - Any attempt to reconcile a conflicting handoff with `policy: "overwrite"` is refused with an explicit explanation.
   - Choosing `policy: "keep_both"` (`versioned_import`) imports the archive into a suffixed sibling folder (`<Name>_handoff_<id>`), preserving the existing project untouched and verifying self-containment after copy.
