# The Tocco Manual

**First-use routes updated:** F74, 26 October 2026. Written for people using the installed Windows package. Detailed feature sections originated in August and have been revised incrementally. Qualification limits remain explicit.

Press **F1** for searchable offline help and recovery steps. For a short self-guided exercise, use the [first-hour task card](assets/help/first-hour.md). `GUIDE.md` describes the agent interface. No AI account or source checkout is needed to make a song with bundled sounds.

---

## Part 1 — Starting up

### How to open Tocco

Extract the complete ZIP, then open **Tocco.exe**. Keep its assets and resources beside it; do not run inside the ZIP or copy only the executable. Save songs in a writable personal folder such as Documents. Bundled sounds work offline. Optional local packs show size and license during inspection.

In a developer checkout, `Play Tocco.bat` rebuilds before launching. It is not needed for an installed package.

The window opens at 1280 × 720, centred, resizable, and will not go smaller than 800 × 600.

### What you see first

**An empty project.** There is no welcome screen, no template chooser at launch, and no demo song unless you ask for one. The arrange area shows two prompts:

> *No tracks in project. Press '+' or Import to start.*
> *Drag a loop in, or press R to record.*

To start from a template instead, use **File ▸ New from Template…**

**Crash recovery** is the one thing that can interrupt startup. If Tocco closed badly last time and there was unsaved work, you get a dialog titled **Crash Recovery** with three buttons: *Recover*, *Discard*, *Ask me later*.

**Ctrl+Shift+N** opens the template chooser. Acoustic Song, Electronic Groove and Band Arrangement contain music. Songwriter and Vocal Take are recording setups. Open makes an unsaved copy; save your version in Documents.

---

## Part 2 — The window

Top to bottom:

| Area | Where | What it is |
|---|---|---|
| **Menu bar** | Very top, 23 px | File · Edit · View · Track · Playback · Options · Help |
| **Toolbar** | Below the menu, 66 px | Transport buttons, the LCD, snap, and panel toggles |
| **Ruler** | Below the toolbar, 30 px, starting to the right of the track column | Bar numbers. The cycle range shows in amber along the top, the punch range in red along the bottom. **Clicking or dragging the ruler only moves the playhead** — see Part 8 to change a range. |
| **Track column** | Left, 230 px wide | `+ MIDI` and `+ Audio` buttons at the top; one tile per track; a collapsible band of controls at the bottom |
| **Arrange view** | The middle | Your song: track rows, regions, waveforms, automation lanes, the playhead |
| **Right dock** | Right, 280 px | **Either** the Loops browser **or** the Mixer — never both. Loops is on by default. |
| **On-screen keyboard** | Bottom, 96 px | Only when Musical Typing is on |
| **Status bar** | Very bottom, 26 px | What your sound card and MIDI are doing, CPU load, and the **Jobs** button |

The Piano Roll and the Score View are full-screen overlays — when open they replace the arrange view entirely.

**Loops and Mixer remain available at the 800 × 600 minimum window.** Select them through View or the toolbar panel controls; hide the dock to gain arrangement space.

**The toolbar rearranges itself at three widths.** At full width everything is visible. Narrower, the panel toggles move behind a `Panels ▾` popup and a `☰` button appears. Narrowest, only the transport and a `☰` survive, and everything else lives in a drawer that slides in from the right.

### The LCD

Shows **Bar · Beat · Tick · BPM · Time signature · Key**.

- **Click the time signature** to change it — 4/4, 3/4, 6/8, 2/4.
- **Drag the BPM** up or down to change the tempo (half a BPM per pixel; right and left work too). The pointer turns into an up-down arrow over it.
- **Click the BPM** without dragging to type a new tempo — 20 to 300.

### The status bar

It tells you the truth about your hardware in plain language. If it says

> *Tocco can't find a sound card, so it can't play or record. Check your speakers or audio interface are plugged in and enabled in Windows sound settings.*

then that is the actual problem, and Windows' own reason is appended after it. When healthy it reads *"Ready. Audio: <device> (44.1 kHz). MIDI: <names>"*, and a ⚡ appears next to the MIDI list whenever MIDI comes in.

---

## Part 3 — Playing and recording

| What you want | How |
|---|---|
| Play | The round Play button · **Space** · Playback ▸ Play |
| Stop | The round Stop button · **Space** again |
| Record | The round Record button · **R** · Playback ▸ Record |
| Back to the start | **Enter** or **Backspace** |
| Move the playhead | Click or drag anywhere on the ruler (it never makes a loop by accident); clicking empty arrange space also moves it |
| Metronome on/off | The `Click` button on the toolbar, or **K** when Musical Typing is off |
| Count-in on/off and length | Click the `Count-In` toolbar button or press **Shift+K** when Musical Typing is off. **Shift-click** the button to choose 1, 2 or 4 bars; the badge shows the enabled length |
| Choose your audio device | `Audio Settings` at the bottom of the track column, or Options ▸ Audio Settings… |
| Fix timing drift | `Calibrate Latency` in the track column measures it; Options ▸ Driver Trim… lets you type it |

### Before you can record

**Arm the track you want to record into** — click the filled dot beside M and S on its header. Record never arms a track for you. With nothing armed, Record refuses and says so: *"No track is armed for recording. Click the dot (record arm) on the track you want to record into, then press Record."* Nothing is created on disk.

While a take runs, the status bar at the bottom says **● REC** with how long sound has actually been kept and which tracks and inputs it is going into, e.g. *"● REC 0:07 - Vocals (input 1)"*. During a count-in it says *"waiting for the recording point"* instead — nothing is being kept yet.

Typing in a text box never triggers a shortcut, so an "r" typed into a name field will not start recording.

**You must also save the project first.** Press Record on a brand-new project and Tocco refuses with *"Save the project before recording"*. This is deliberate — recordings are stored next to the project file, so there has to be a project file. Press Ctrl+S first.

Tocco also checks, before the transport rolls, that the recording folder can be created, that it can actually write into it, that nothing on the path is a symbolic link, and that the input channel you asked for exists. If any of those fail it refuses rather than pretending.

### Cycle recording gives you takes

Turn on cycle (see Part 8), arm a track, and record. Every pass round the loop is saved as a separate **Take** on the region, labelled "Pass 1", "Pass 2" and so on. You can switch between them later.

If recording refuses to start, read the status message. Save first, arm the intended track and choose an available input. **Ctrl+U** opens Recording Setup & Tuner. Check the input meter and use headphones for microphone monitoring. Use **Ctrl+I** to import a part when recording hardware is unavailable.

### Changing tempo during a song

Turn on **View ▸ Tempo Lane**, then right-click the lane where the change should happen and choose **Add Tempo Change**. Right-click a change for the rest: **Set Tempo…**, **Delete Tempo Change**, **Change Tempo Instantly**, or **Slide To Next Tempo**, which makes a tempo ramp that glides from this change to the next one. A slide needs a change after it to glide towards, so the last change in a song has nothing to slide to.

---

## Part 4 — Tracks

**Making them**

- `+ MIDI` and `+ Audio` buttons at the top of the track column, or the **Track** menu.
- **Track ▸ Add Drummer Track** and **Track ▸ Add Bus Track** are menu-only — there are no buttons for them.

**Each track tile carries**, left to right and top to bottom: a 4-pixel colour strip down the left edge, the track name, three chips (`M` mute, `S` solo, and a filled dot for record-arm), a horizontal volume fader, an instrument chip, a voice picker with a ▶ audition button, a timebase chip on audio tracks (`Musical` or `Linear`), and a level meter with peak-hold and a clip LED.

| What you want | How |
|---|---|
| Select | Click the tile, or a mixer strip, or use **↑ / ↓** |
| Arm for recording | The filled-dot chip |
| Mute | The `M` chip, the mixer strip's `M`, or the **M** key |
| Solo | The `S` chip, the mixer strip's `S`, or the **S** key |
| Rename | **Double-click the name** on the tile (Enter commits, Esc cancels), or right-click ▸ Rename Track |
| Change colour | **Click the colour strip** down the tile's left edge |
| Reorder | **Drag the tile up or down** — it auto-scrolls at the edges and draws a line where it will land. Also right-click ▸ Move Up / Move Down, or **Alt+↑ / Alt+↓** |
| Delete | Right-click ▸ Delete Track, or the **Delete** key with a track selected and no region selected |
| Make the row taller | Drag the bottom edge of the row in the arrange view |
| Clear a clip light | Click the meter |
| Change volume | The mini-fader on the tile (−60 to +6 dB; double-click resets to 0) |

Track reorder is new, and it is solid: routing, sends, the mixer, the meters and your selection all follow the track when it moves, and Ctrl+Z puts it back.

---

## Part 5 — Regions and editing

A **region** is a block of audio or MIDI on a track.

### Right-click a region

Cut · Copy · Paste · Duplicate · Delete · Split at Playhead · Rename… · Join Regions · Move to Track ▸

On generated audio: Regenerate (as recorded) · Regenerate (from current notes)
On MIDI: Generate Voice from This Region… · Distribute Lyrics… · Check Fit Against a Recording…
On audio: Tune Take (True Pitch)… · Words… · Musical Ideas Heard… · Clear loop tempo (play at native speed)
When there is more than one take: Select Take ▸ · Show/Hide Take Lanes · Delete Active Take

**Right-click empty track space** for: Paste · Create Empty MIDI Region (MIDI tracks) · Generate Drummer Pattern (Drummer tracks).

### Mouse gestures

| Gesture | What happens |
|---|---|
| Drag the middle of a region | Move it |
| Drag within 8 px of the left or right edge | Trim it |
| Double-click empty MIDI track space | Makes a 4-beat empty MIDI region |
| Double-click a MIDI region | Opens the Piano Roll |
| Drag the top-left or top-right corner of an audio region | Fade in / fade out (needs the region to be at least 40 px wide) |
| Drag the horizontal line across an audio region | Region gain |
| Drag the bottom-right corner | Loop / repeat the region |
| Click the `!` badge on a generated region | Regenerates it, because the source MIDI changed |
| Scissors mode, then click | Splits at the click point |

### Keys

**Ctrl+C / Ctrl+X / Ctrl+V** copy, cut, paste · **Ctrl+D** duplicate · **Delete** · **Ctrl+T** or **`\`** split at playhead · **← / →** nudge by the snap value.

Undo is **Ctrl+Z**, redo is **Ctrl+Y** or **Ctrl+Shift+Z**, and the history is 100 steps deep.

**Snap** is the combo on the toolbar: Bar · Beat · ¼ Beat · ⅛ Beat · 1/16 Beat · Triplet · Off. It defaults to Beat.

Use Shift-click or a marquee on empty arrange space to select several regions. Editing applies to the selection; Ctrl+Z undoes. Audio joining remains subject to the availability shown in its menu.

---

### Song sections

Sections name the parts of a song: Intro, Verse, Chorus. They sit in the **section strip**, the narrow band just under the ruler.

**To start one**, use either way:

- Choose **Track ▸ Add Section**. A four-bar section appears at the playhead.
- **Drag along the section strip** from where the section should start to where it should end. Right-clicking an empty part of the strip also offers **Add Section**.

**To change one**, click it to select the regions inside it, drag its middle to move it, or drag either edge to resize it. Right-click it for the rest:

| Choice | What it does |
|---|---|
| Rename Section | Gives it your own name |
| Duplicate Section | Copies the section and what is in it. The menu says what will move before you choose |
| Move Earlier · Move Later | Swaps it with its neighbour |
| Select All In Section | Selects everything inside it |
| Move Section To Beat… | Moves it to an exact place |
| Delete Section | Choose to keep what is inside, or delete what starts inside and close the gap |

If a region crosses the edge of a section you move, Tocco asks what to do with it, and never cuts it silently. Undo reverses any of these.

---

## Part 6 — Takes

Takes retain the original performances while you choose or assemble a keeper.

**Takes are created by:** each pass of a cycle recording, each vocal generation, and each Tune Take. To compare imported clips or separately recorded regions, right-click the target region and choose **Add Another Region as a Take…**. The donor region stays in the song; mute its track or move it out of the passage if you want to hear only the target.

Right-click the region and use **Select Take ▸** or click a visible take lane to choose a performance. Each choice is one Undo step. **Rename Active Take…** changes its label. **Audition Take (selection unchanged) ▸** compares a take without changing the song or adding an Undo step; Stop cancels it. Audition uses the current listening window, bypassing track mute, solo and fader settings, and is limited to two minutes.

To keep a phrase from another take, choose **Select Take ▸ Splice Takes…**, pick the take, and enter the phrase's start and exclusive end in beats relative to the region. Audio crossfades default to 0.05 beat; their overlap stays inside the chosen interval. The fade wedges show their extent. Material outside the phrase stays as it was. Undo restores the region in one step. Original take payloads and audio files remain available in the resulting spans.

A partial recorded pass plays only its captured extent. It cannot replace a longer fixed comp span. Trimming a comp moves its source window rather than squeezing the whole recording into the new length. MIDI notes crossing a boundary are clipped, and each selected phrase restores its source controller and sustain state.

For MIDI, choose **MIDI recording: Replace interval** or **MIDI recording: Overdub** before recording. Overdub is the saved default; Replace removes existing notes only inside the recording interval. The original remains a separate take.

**Remove Active Take Choice (Undo available)** removes a choice and keeps its source file. A sole choice or a take used by another span of the same comp cannot be removed. **Inspect Protected Take Sources** lists current and Undo/Redo references and the protected kept-version store. Missing or unreadable sources are refused by name.

---

## Part 7 — The Piano Roll

**Open it** by double-clicking a MIDI region, or with the `Edit` button in the Mixer's *This Track* stack. **Esc** or `Back to Timeline` closes it.

**Tools:** `✏ Draw` (default — click empty grid to add a note) and `▭ Select` (box-select only).

**Along the toolbar:** a `Quantize` button with a grid combo (1/4, 1/8, 1/16 default, 1/8 triplet) and a **strength slider** from 0 to 100 % — so you can tighten timing without making it robotic. Transpose buttons `−12 · −1 · +1 · +12`. A **`Scale Snap`** toggle that keeps notes inside the project key. A **tuning combo**. And the **cents inspector**, an up/down spinner from −1200 ¢ to +1200 ¢ that applies a pitch offset to every selected note.

**Below the grid** is a lane selector: Velocity · Sustain · PitchBend · Lyrics. Drag inside the lane to edit values, and type lyrics per note in the Lyrics lane.

**Gestures:** click a note to select (Shift adds), drag to move, drag the right 8 px to resize, box-select on empty space, **Delete** removes. Right-click ▸ Distribute Lyrics…

The Piano Roll deliberately swallows S, M and the arrow keys so they do not leak out to the arranger.

---

## Part 8 — Cycle and punch

Both show on the ruler — cycle in amber along the top, punch in red along the bottom. **Ordinarily the ruler only moves the playhead.** A tap, a drag, a wobble: none of them makes, moves or switches on a cycle or punch range. You change a range on purpose, from the Playback menu. *(Changed 2026-09-18, R30 — before this, any drag on the ruler made a loop.)*

| What you want | How |
|---|---|
| Loop playback on or off | **C**, or Playback ▸ Cycle (loop playback). Turning it off keeps the range for next time |
| Set or change the cycle range | Playback ▸ **Edit Cycle Range** (ticked while on). The ruler gets an amber outline and a label. Drag across empty ruler to draw a new range, drag its middle to move it, drag an edge to resize it. Drawing a range does **not** start looping — press C for that |
| Finish editing | **Esc**, or untick Playback ▸ Edit Cycle Range |
| Cancel a drag half-way | **Esc** while still holding the mouse — the range goes back where it was |
| Undo a range change | **Ctrl+Z** — one step per drag |
| Remove the cycle range entirely | Playback ▸ **Clear Cycle** |
| Set or change the punch range | Playback ▸ **Edit Punch Range** — the same way, with a red outline. It does not switch punch on |
| Turn punch on or off | The `Punch` toolbar button, or Playback ▸ Toggle Punch In/Out |

Opening or starting a song always puts the ruler back to only moving the playhead.

**Punch replaces the selected span in an audio or MIDI recording.** Arm the intended track, draw a valid red range inside the song, then enable Punch and record. Recording is kept inside that range; the surrounding original performance stays in place. Audio joins use short crossfades. The transport uses the configured pre-roll and post-roll. Leave Cycle off for a single replacement, and turn Punch off when you want ordinary recording again.

---

## Part 9 — Instruments and sounds

**Click the instrument chip** on a track tile (or on a mixer strip) to get the picker:

- **Find an instrument...** — type any words (*soft piano*, *brass*, *pizz*) or pick a family; Preview, then **Use on track**. Nothing changes until you press it.
- **Save this sound as my patch...** — keeps this track's instrument, its envelope and every built-in effect on it, in order, under **My Patches** (it lives in your own Tocco folder, not the program's). A shipped instrument's name, an external plugin effect, or a sound whose files are missing is refused with the reason.
- **Built-in Synth ▸** Sine · Square · Triangle · Sawtooth · Default Piano
- **Sampled (SFZ & Presets) ▸** everything in `assets\presets\` — about 115 patches in twelve families (F64) — plus the sampled instrument packs
- **VST3 & CLAP Instruments ▸** every plugin Tocco has scanned
- `Open Plugin Window` when a plugin instrument is loaded
- `Plugin Manager & Scan...`

**The sampled instruments that ship** cover piano, electric piano, organ, plucked strings, electric guitar, bass, bowed strings, brass, winds, tuned percussion, synth leads and synth pads. Some patches are a recording plus effects that come with it (Bright Grand is the grand piano with EQ and gentle compression). Effects that came with a patch are replaced when you choose another instrument; effects you added yourself stay. The status line says which.

**Every patch carries its own measured level** (F64): the shelf's recordings arrived up to 36 dB apart, so each patch brings a trim, measured by Tocco's corpus check, that brings it near the others. It is applied where the instrument meets its effects; your fader is never moved. A song made before F64 keeps playing exactly as it did until you choose an instrument again.

**A missing instrument is silent, never a stand-in.** If an instrument's files cannot be loaded (moved, deleted, too big), its track plays nothing and the reason is logged — before F64 it quietly played a sine wave or the built-in piano instead. A key no recording answers is silent too, as on any sampler.

Each native patch offers **Preview at measured level**, **Bypass preview level trim**, **Reset preview to measured level**, and **Use on track**. Preview plays low, middle and high mapped notes at three velocities without replacing your selected sound. Its fixed audition fader is −9 dB; measured correction targets −20 dBFS phrase RMS with at least 6 dB sample-peak headroom, and boosts no more than 6 dB. Bypass removes the measured correction while retaining that monitor fader. Use on track plays at the patch's own measured level (above), not the preview's correction. A preview of an instrument that cannot load fails with the reason. Stop ends previews even when their preparation is still running.

### The Plugin Manager

`Plugin Manager & Scan...` opens a window with three lists.

- **Folders you added.** `Scan All Plugins` searches the standard Windows
  plugin folders. If a plugin lives somewhere else — a portable copy, a shared
  drive, a synth that never ran an installer — press **`Add Folder...`**, pick
  the folder, then scan again. Each folder has a `Remove` button.
- **Plugins found.** Everything the last scan turned up. Each row has a
  **`Remove`** button, which takes the plugin off the list *and keeps it off*
  every future scan. A row marked `[QUARANTINED]` is one that crashed the
  scanner — that is Tocco's decision, not yours, and `Clear All Quarantine`
  lets those be tried again.
- **Plugins you removed.** Everything `Remove` took away, each with a
  **`Restore`** button. Removing is never permanent and never deletes a file
  from your disk; it only changes what Tocco lists.

The line at the bottom always says what the three lists add up to, and any
refusal — a folder that no longer exists, one already in the list, or a whole
drive (which would take many minutes to search) — says so there in a sentence.

> **Tocco does not ship any plugins.** It only hosts the ones you install. If
> you want free ones to start with, Dexed, Helm and Surge XT are all excellent
> and free; get them from their own websites. See `THIRD-PARTY-NOTICES.txt`.

An AI agent gets the same five doors over MCP: `list_plugins`,
`add_plugin_folder`, `remove_plugin_folder`, `exclude_plugin`, `restore_plugin`.

### Hosted Plugin Formats & Policy

Tocco hosts **VST3** (`.vst3`) and **CLAP** (`.clap`) plugins on Windows. Compatibility depends on the individual plugin; the F71 qualification notes record the tested versions.

For **sfizz 1.2.3**, choose the standard **sfizz** instrument. Its **sfizz-multi** component crashed during qualification and is not in the verified compatibility set. Essential Keyboards 2.1.1 loaded but produced no sound in the test; the cause remains unresolved. Tested alternatives include Dexed 1.0.1 and Surge XT 1.3.4; the qualification notes describe the exact checks and limits.

- **VST3:** Scanning includes directory bundles. Parameter editing, automation, saved state and plugin editors use the existing host.
- **CLAP:** Discovery reads the plugin's real descriptor and loads its entrypoint. The editor is Tocco's generic parameter editor; native CLAP custom interfaces are not supported. The host bounds ports, channels, parameters, events, block size and saved-state size, and refuses unsupported initialization.
- **AudioUnit (AU):** AudioUnit (`.component`) is a macOS-only architecture and is unavailable on Windows.
- **VST2:** VST2 is a legacy format requiring a proprietary Steinberg license that Tocco does not hold and cannot ship.

The plugin manager's Scan button becomes Cancel while scanning. Each candidate runs in an isolated helper with a ten-second deadline; failed candidates are quarantined. Scan cancellation preserves the open song.

In a plugin editor, **Set external sample/resource files...** records up to 128 files through an undoable command. Comparisons hash declared resources, saved settings and plugin bundle contents, within 4096 files and 2 GiB. Links and over-limit dependencies are refused. Plugins may use other files or generate different audio on each pass, so their comparisons remain observation-based: listen to the pinned renders and Keep within two minutes. Unknown dependencies are labelled non-reproducible.

A missing plugin leaves a named slot with its state retained; its instrument does not become a different synth. Exports refuse missing or failed active plugins. Native plugin processing still runs inside Tocco and can crash the app. Use **File > Open Without Plugins...** to recover a saved song with its plugin slots inactive for that session. Remove the failing insert or use this safe-open option again: a normal Open may load the plugin again. This option does not recover edits that were never saved or autosaved.

**ADSR and wave-shape sliders** (Attack · Decay · Sustain · Release · Wave) live in the Mixer's *This Track* stack.

**Drummer tracks** get their own stack in the Mixer: Style combo, Intensity, Complexity, a `Fill` button and a `Generate Pattern` button. There is a red `(4/4 Only)` label because that is genuinely the limit today.

Find an instrument groups the installed shelf by family and supports preview before Use on track. Guitar, brass, organ, lead and pad sounds are available in the current shelf.

### The arpeggiator

An arpeggiator plays a held chord as a pattern, one note at a time. Select a MIDI track and press **Sound controls & arpeggiator**, then turn on **Arpeggiator** and choose its pattern, speed and octaves. **Latch** keeps the last chord going after you let go of the keys. Your written notes never change. To turn the pattern into ordinary notes you can edit, select a region and use the capture button: the chords stay as the take before it.

---

## Part 10 — The singing voice

This is what Tocco is for, so it gets an honest section.

| What you want | How |
|---|---|
| Sing a MIDI region | Right-click the region ▸ **Generate Voice from This Region…** |
| Sing with full control | The `Generate` button in the track column — a dialog with source region, target track, start beat, length and pitch |
| Redo an existing vocal | Right-click ▸ Regenerate (as recorded) or Regenerate (from current notes) |
| Redo because the notes changed | Click the `!` badge on the region |
| Choose a voice | The voice combo on each track tile, or the project-wide `Voice Selection` combo in the track column |
| Preview a voice | The `▶` button beside the tile's voice combo |
| Put words to notes | Right-click ▸ **Distribute Lyrics…**, or type them in the Piano Roll's Lyrics lane |

Before generating, Tocco checks whether any notes fall outside the range you asked for and warns you: *"N notes (and their lyrics) outside the requested range will not be sung."* Only one generation runs at a time; a second attempt says *"SVS Engine Busy"*.

The voice itself is produced by a helper program (`guest\stub_guest.py`) that Tocco starts in the background. When it is not running, the voice combos read *"No voices — guest not started"* or *"Start voice service"*.

Voice audition submits the selected voice to the configured service and plays its returned file. An unavailable service or voice must report an error. Voice-model setup is optional and is not needed for the bundled first-hour songs.

---

## Part 11 — Tuning, cents and the microtonal side

This is the part of Tocco with the most real engineering behind it, and it works.

**Per-note cents.** Every MIDI note carries a `pitchOffsetCents` value. It is saved, it undoes, and — this is the important part — **it is audible**, both through the synth and through sampled instruments. The door is the **cents inspector in the Piano Roll**, ±1200 ¢ in 1 ¢ steps.

**Project tuning.** Tunings are loaded from `assets\theory\tunings.json`, each with a name, a description and a table of 12 or 24 cents values — 24-entry tables give you quarter-tone systems. The **tuning combo in the Piano Roll toolbar is the only GUI door** to this. If the tuning file is missing, Tocco falls back to 12-tone equal temperament and says so loudly in the log rather than pretending.

**Key and scale.** File ▸ Set Project Key… gives you the twelve chromatic roots and — in the GUI — major and minor. The scales file itself supports arbitrary scales with per-degree cents; the menu just doesn't offer them yet. The Piano Roll's `Scale Snap` snaps to whatever scale is loaded, and it is cents-aware.

**Quarter-tone input** is the `¼ Tone` toggle on the on-screen keyboard.

**Tune Take (True Pitch)** is the pitch correction. Right-click an audio region ▸ **Tune Take (True Pitch)…**; the dialog shows the target tuning and asks for a correction strength from 0 to 100 % (80 is the default). For audio it runs a real YIN pitch detector in the background, segments the notes against the project tuning, resynthesizes, and adds the result as a **new take** labelled "(Tuned 80%)". For MIDI it interpolates the notes toward the tuning's cents offsets. **It is never destructive — your original take is always kept.**

> **Known problem.** The `¼ Tone` button changes what is *recorded* but not what you *hear* while playing. The +50 ¢ offset reaches the recorder; the monitored note is sent at plain equal temperament. Play a quarter tone and it sounds ordinary; look at it afterwards and the offset is there.

---

## Part 12 — Mixing

The Mixer is the right dock (toolbar `Mixer` button, or View ▸ Mixer Panel). It has two tabs.

**This Track** — everything about the selected track: volume in dB, instrument, preset, wave shape, ADSR, an `Edit` button, the Drummer stack when relevant, then **Pan**, the **Insert FX** slot list, and the **Input** routing combo. Pinned at the bottom, always visible: the **Master fader** with its own meter, an output-pair combo, master **`M`** and **`Dim`**.

**All Tracks** — a horizontally scrolling console of channel strips. Each strip has a vertical fader (−60 to +6 dB), a pan slider, `M`, `S`, an **automation-mode button** (Read · Touch · Latch), an instrument chip, an **output selector** (Master or any bus), a **send rotary** with a target-bus combo, an editable name, and a meter. Strips come in three widths: Narrow, Standard, Wide.

**Busses and sends:** Track ▸ Add Bus Track makes the bus; the strip's output selector routes to it; the send rotary and target combo set the aux send.

Every fader and pan move becomes **one undoable step** on mouse-up — you hear it live while you drag, and Ctrl+Z takes back the whole gesture, not a hundred tiny ones.

**What the mixer promises (F68).** However a track leaves its strip — to the master, to a bus, or through a send — it goes through the same fader, so the same rules hold everywhere:

- A track routed to a bus keeps its pan and its volume and pan automation.
- A post-fader send follows the fader, automation included: fade a vocal and its reverb fades with it. A pre-fader send ignores the fader.
- **Solo** plays the soloed tracks *and every bus they feed* — solo a vocal and you still hear its reverb return. Soloing a VCA group solos its tracks.
- A VCA group's level adds to a track's fader, even while the fader is automated.
- The **metronome click** is added after the master: the master fader and master effects do not change it.
- The **master meter, clip light and loudness (LUFS) reading** measure the mix an export would contain. **Dim** and **Mono** change only what your speakers get, so they no longer move the meter. Hover a meter to see what it measures.

**Freezing a track.** The ❄ chip on a track header renders the track's instrument and effects to audio, to save processing power. While it works the chip reads **FREEZING…**; if it fails it reads **FREEZE FAILED** and its tooltip says why. A frozen track keeps its fader, pan, mute, sends and automation — those still play live on top of the frozen audio — and the frozen audio includes 10 seconds of tail after the last region, so reverb and delay ring out. (A delay set to ring longer than that is cut at 10 seconds.) Click the chip again to unfreeze. If the frozen audio file has gone missing, the track plays live from its instrument and effects and the status line says so, instead of going silent.

To check a frozen track still sounds the same, **right-click the track name** and choose **Hear 8 bars played live** or **Hear the same 8 bars frozen** (from the playhead). The status line gives the largest difference in dB — below −60 dB it says *No audible difference*.

> **Known problems.** Pre/post-fader and send-bypass settings exist in the data and have no control in the window — they can only be changed through the agent interface. VCA membership is available from a track header's right-click > VCA Group menu.

---

## Part 13 — Effects

The **Insert FX** slot list appears in the Mixer's *This Track* stack.

Press **`+`** for the picker: **Built-in Effects** — `EQ`, `Compressor`, `Reverb` — and **VST3 Effects**, every non-instrument plugin you have scanned.

Sensible defaults are set for you when you add one: the EQ arrives with a high-pass at 80 Hz and a flat peak band; the compressor at −20 dB threshold, 4:1, 10 ms attack, 100 ms release; the reverb at a half-size room with a 33 % wet mix.

**Click a slot** to open its editor. Each slot has a **bypass** toggle and a **remove** button. Chains cap at eight inserts.

The built-in picker now includes Delay, Chorus and Limiter. Click an insert for its editor; presets and tempo-sync controls appear where supported. The installed picker is the current list.

**Ducking** turns one track down while another plays, such as a bass under a kick, or music under a voice. Use the ducking chip in each track's header: choose **Set as Duck Source** on the track that leads, then **Duck this Track** on each track that should drop. **Remove Ducking** undoes it.

**Sidechain** is the manual version. Open a Compressor's editor and pick another track under **Sidechain**: the compressor then reacts to that track instead of its own sound.

---

## Part 14 — Automation

Turn on automation mode with the `Automation` toolbar button, View ▸ Automation Mode, or the `Panels ▾` popup. **Esc** exits.

| Gesture | What happens |
|---|---|
| Double-click empty lane space | Adds a point |
| Double-click a point | Deletes it |
| Drag a point | Moves it; snapped on release, one undo step |
| Click a point | Selects it (Shift+click adds it to the selection, or takes it out) |
| **Ctrl+A** | Selects every point on the lane |
| **Delete** | Deletes the selected points |
| **Ctrl+C / Ctrl+V** | Copies the selected points; pastes them at the playhead |
| Right-click a point | Its curve: Linear, Exponential or S-Curve |
| Choose the lane | The combo next to the Automation button: Volume, Pan, any insert parameter — or **Master Volume**, which has its own row below the tracks |
| Set a track's mode | The mode button on its mixer strip: Read · Touch · Latch |
| **Write by hand** | With the track in Touch or Latch, grab a fader or pan **during playback** |

**The three modes.** All three *play* the lane. They differ only in what happens when you grab a control while the song plays:

- **Read** — grabbing a control does not record. (If the lane drives that control, the lane still wins, and the status line says so.)
- **Touch** — records while you hold the control; when you let go, the lane goes back to what it was.
- **Latch** — records while you hold it, then keeps your last value until you press Stop (or the cycle jumps back).

Either way the whole pass is **one undoable step**, and it changes only the part of the song you rode over — before and after it, the lane is as it was. While you hold a control you hear your hand, not the lane. (There used to be a fourth mode, Write; it behaved exactly like Latch, so it was removed. Songs saved with Write open in Latch.)

What the faders show during playback is the lane's value, from the same rule the audio uses, and the agent's `get_mix_values` reports the same numbers. A step — two points on one beat — lands on its exact sample. Plugin parameters are automatable too.

---

## Part 15 — Loops

The Loops browser is the right dock by default (toolbar `Loops` button, or View ▸ Loops Panel). Clicking `Loops` while it is already showing hides the dock; clicking it while the Mixer is showing swaps them.

Use **Add…** to register a local folder as a My folder; the list always shows the installed starter shelf together with every My folder you have registered, each row labelled **MY FOLDER**. The dropdown beside Add/Remove/Rescan picks which one Remove and Rescan act on — the starter shelf itself cannot be removed. **Rescan** refreshes the picked folder's files and availability; **Cancel** stops the background checks. **Remove** unregisters the picked folder from Tocco without deleting your source files; the rest of the list is unaffected. Search and the **Key · Genre · Inst · Tag** filters narrow the whole list.

**Double-click an audio row** to preview it; double-click again to stop. **Drag a row onto a track** to import it at the point you dropped it. Dropping a loop stops its preview, and so does Stop. **Level trim** applies the loop's measured audition gain to preview only; turn it off to bypass it. It does not alter the source file or the inserted track's mix.

Preview preparation runs in the background at the current playhead's tempo/key. The status line reports the matching and measured correction. **Reset** restores preview volume to 80% and enables measured correction; **Level trim** bypasses or restores it. Whole-phrase RMS sets the correction, and the prepared audio's peak caps it to leave 6 dB headroom. Relative dynamics and source files stay intact. A preview currently accepts up to four million source frames of mono/stereo 8–192 kHz audio; a larger or unreadable file gets a named explanation.

Use **Packs… → Install loop pack…** and select a folder containing `tocco-pack.json`. Tocco checks declared file hashes and decodes every loop before publishing the pack as a whole. Select a **Pack:** folder for **Validate selected pack and show details** or **Remove selected pack (keep song media)**. Removal hides the installed copy and retains it at the reported reinstallation path. Your original folder and media already copied into songs remain intact. Library operations do not enter the song's Undo history. Ordinary loose audio folders still use **Add…**, without needing a pack manifest.

**Update loop pack…** checks a replacement folder and shows its size, version and license before acquisition. The previous revision stays selected until the complete update is ready. Packs are local data folders; download or archive handling is outside this dialog.

To reuse a phrase, select one region and choose **Packs… → Create Loop from Selection**. Enter a new absolute folder path and an author name. **Audio** keeps the selected region's current sound before the track fader and master effects. **MIDI** keeps its notes; audition uses the selected MIDI instrument track and names that voice. The new owned folder appears under My folders. Creation preserves the source and song Undo, refuses existing destinations, and supports up to 60 seconds or 256 beats. Audio rendered across tempo changes is marked free-time. Preview level correction is only for listening; it does not change the inserted mix.

Use the **All loops / Favorites / Recently auditioned** selector below Search to return to a sound. Select a row and toggle **Favorite** to keep or remove it. Favorites persist across songs and app restarts. Recently auditioned holds the last 32 successfully started loop previews, newest first; selecting a row or trying an unreadable file does not add it. Search and the musical filters apply within each view. Tab to the list, move with the arrow keys, and press **Enter** to preview; use **Stop** to end the audition. Hover a row for its full name and source path. These choices do not dirty your song or consume a musical Undo step.

Agents can query `list_instrument_presets` (with `query` and `family` -- the same search as Find an instrument), `list_library_packs` and `list_project_templates`, with `offset`/`limit`. `save_track_patch` saves a track's sound to My Patches (key `user:<name>`). `audition_instrument` and `audition_loop` return a job ID; their completed `result_ref` contains actual level/preparation metadata. `play: false` measures without opening an output. `library_pack` accepts inspect/install/update/remove. `library_folder` registers or unregisters an absolute user-folder path through the same registry as Add/Remove. `create_loop` takes a region ID, new destination folder, author and optional MIDI choice; it returns a job ID. `new_from_template` creates the same unsaved copy as the GUI.

Agents use `list_loops` with `view: "all"`, `"favorites"`, or `"recent"`, plus the existing `offset` and `limit`. Each row includes `favorite` and `recent_rank` (zero is newest; minus one means not recent). `set_loop_favorite` takes an exact registered `asset_id` and a boolean `favorite`. If saved choices cannot be read, the query names the problem and returns unknown flags; it does not erase the settings. Removing a folder keeps its favorites for reconnection.

Select a row to inspect its tempo and key. Enter a known correction and choose **Save info** to store it in that folder's manifest for preview and insertion. The preparation line explains matching and transposition. In songs with tempo changes, preview uses the tempo at the current playhead; insertion uses the tempo at the drop position. Preview at the intended insertion beat to hear that matching.

Tocco looks for its starter shelf in `assets\loops\` beside the app. Local folders can contain loose `*.wav, *.aif, *.aiff, *.mp3, *.flac, *.mid, *.midi` files; no manifest is needed to discover them. Audio preview requires a decodable audio file. A connected agent's `list_loops` query, with no `folder` argument, sees the same aggregate the browser shows — the starter shelf plus every registered My folder — and reports each row's paths, annotations, availability and which folder it came from; an explicit `folder` argument still inspects just that one folder.

The installed starter shelf includes sample-based musical arrangements. Keep **Hide placeholders** enabled for the normal musical view; disable it deliberately to inspect diagnostic fixtures. The older diagnostic tones have not been relabeled as performances.

An indexed sound whose source file is absent stays in the list with a **missing file** label and cannot be dragged into the song. Reconnect its source and choose **Rescan**. A disconnected My folder stays picked in the dropdown and is reported as missing, including after hiding and reopening the panel — it is not silently swapped for another folder, but the starter shelf and every other registered My folder remain usable in the list.

---

## Part 16 — The score

**View ▸ Score View** is the only door. It replaces the window body.

Controls: `Close` · `Print` · page navigation · a track selector (the whole project, or one track) · a zoom slider.

**"Print" is really "make a PDF using Microsoft Edge."** Tocco writes an A4 HTML page of the engraved music to a temporary file and asks Edge to convert it. There is no Windows print dialog and no path that does not involve Edge. If Edge is not installed, printing does not work.

If the score area paints a red message about Verovio resources, the `data` folder next to the app is missing — that is a build problem, not something you did.

> **Note.** `GUIDE.md` claims the score applies a 1/16-beat display quantisation. It does not; the score is engraved straight from the notes, so very fine timing will look busy on the page.

---

## Part 17 — Getting the song out

### Audio

**File ▸ Export WAV… / Ctrl+E**, or the `Export` button in the track column. (The menu still says WAV; the dialog defaults to MP3.)

The Export Settings dialog gives you:

- **Format:** choose an available format in the dialog; WAV and AIFF are uncompressed, MP3 and AAC require their Windows encoder
- **MP3 bitrate:** 128 · 192 · 256 (default) · 320 kbps
- **Range:** whole project, or a custom start and end beat
- **Sample rate:** 44.1 · 48 · 88.2 · 96 kHz
- **Bit depth:** 16 · 24 · 32-float (WAV only)

The render happens **in the background** as a job — you keep working. It is an offline stereo mixdown, capped at 1200 seconds or 4000 beats. An existing file is backed up before being overwritten. MP3 encoding uses Windows Media Foundation, so **MP3 export is Windows-only**.

### Other formats

**File ▸ Finish Song…** is the delivery route for a song you want to keep or share. Choose the song as it is now or a named version, then choose whole song, selected regions, or the cycle bracket. You can also enter a custom beat range. The dialog offers WAV, MP3 or AIFF, no tail, a fixed tail, or an auto tail with a maximum of 30 seconds, and optional pre-master stems. The song card records the exact source revision and exported range. Tocco decodes the finished audio before accepting it; if a requested stem or archive fails, it leaves any earlier finished export in place.

**File ▸ Save Named Version…** keeps a named snapshot beside the saved song. **File ▸ Versions…** lets you compare, listen to, and restore it. Finish Song can export one of these versions without first replacing the open song. A version with missing or damaged media or required processing is refused for publishing; Tocco will not substitute a different sound with the same filename.

Finish Song offers WAV, MP3 and AIFF. MP3 requires its Windows encoder; WAV and AIFF do not need an optional encoder. AAC/M4A is available only through Export Audio when its Windows encoder is available. Finish Song does not offer AAC because it cannot yet read back and verify that format.

- **MIDI:** File ▸ Export MIDI File… / **Ctrl+Shift+M**
- **MusicXML:** File ▸ Export MusicXML… / **Ctrl+Shift+X**
- **PDF of the score:** File ▸ Print Score… (see Part 16)

Export validates the requested format and quality. WAV supports 16/24-bit PCM or 32-bit float; AIFF supports 16/24-bit. MP3 supports 32/44.1/48 kHz and AAC supports 44.1/48 kHz. Windows Media Foundation supplies compressed encoders; choose WAV if one is unavailable. Check Jobs for completion or a failure reason. A late archive cancellation can leave a completed archive; inspect the destination before retrying.

Export Audio writes a stereo file. Finish Song also offers stems.

---

## Part 18 — Saving and opening

| What | How | Notes |
|---|---|---|
| New project | File ▸ New Project · **Ctrl+N** | Asks about unsaved changes first |
| New from template | File ▸ New from Template… | See below |
| Open | File ▸ Open Project… · **Ctrl+O** | `.tocco` projects are preferred; legacy `.json` and `.mbx` projects remain loadable |
| Open a recent one | File ▸ Open Recent ▸ | Only appears when there is history |
| Save | File ▸ Save Project · **Ctrl+S** | Falls through to Save As the first time |
| Save As | File ▸ Save Project As… · **Ctrl+Shift+S** | Adds `.tocco` when no supported extension is entered |

**Templates.** The chooser describes installed files, with playable songs first. Try Acoustic Song, Electronic Groove or Band Arrangement. Play auditions; Open makes an unsaved copy. Save into your own folder. Missing promised templates are reported.

**Autosave** runs every 30 seconds when there is something to save, written safely via a temporary file. For a saved project it lives beside it as `<project>.tocco.autosave`; for a project you have never saved it goes to `%APPDATA%\Tocco\unsaved.tocco.autosave`. It is deleted when you save properly and when you quit cleanly — which is why the Crash Recovery dialog only appears when something went wrong.

The window title shows the project name with a `*` when there are unsaved changes.

**Style packs** are sets of musical choices written by people, and an AI can use them when it offers you options. Tocco ships with some; open **Options ▸ Style Packs…** to look through them, check one, or install one from a folder or a .zip file.

**Generated audio cleanup** (Options ▸ Generated audio cleanup, ticked by default). Every sound the AI makes is saved in a `.generated` folder beside the song. When you open a saved song, Tocco moves the ones nothing can bring back to the **Windows Recycle Bin** — never a permanent delete — and the status bar says how many and how big, for example *Moved 3 unused generated sounds (2.1 MB) to the Recycle Bin.* A sound is kept if it is in the song, in its Undo history, in another song in the same folder, in a backup, a saved version, an autosave, a song on the Recent list, or a job still running — or if it was made in the last three days. On a network or USB drive nothing is moved, because there is no Recycle Bin there. Untick it and nothing is ever moved; if any song in the folder has it unticked, that folder is left alone. To get a sound back, restore it from the Recycle Bin (it goes back to the same `.generated` folder); Tocco remembers it moved that sound once and never moves it again. Nothing is moved from an online-only OneDrive file, a subst drive, or a drive whose Recycle Bin is set to delete immediately.

Saving uses a staged transaction and reports failures. If it fails, keep the song open and use Save As to a writable folder with space. Interrupted transactions are identified on open. Saving does not remove generated audio; separately controlled cleanup runs on open.

---

## Part 19 — The Jobs tray

The **`Jobs: N`** button lives in the status bar. Click it for a small panel headed *"Active & Recent Jobs"* showing up to four jobs, each with a title, status, a progress bar, an estimated time, and a red **Cancel**.

Background jobs are used for: audio export, Tune Take, voice audition, vocal generation, reading a recording's words, and installing a speech reader.

Read each job's status and failure detail. Cancel requests cancellation; completion and cancellation can race near output commit. Check the destination before retrying.

---

## Part 20 — The agent interface

Tocco runs a full agent control channel in the background — in normal GUI mode too, not just headless. An AI assistant can drive the app: it exposes hundreds of tools covering essentially every command in the program (the exact, current list is `tools-catalogue.json` beside Tocco, written by the build from the live catalogue), plus live reference material for scales, chords, rhythms and tunings.

It also writes a live picture of the project to `.live\shadow_state.json` ten times a second, including where every control, track and region is on screen, so an assistant can see what you see.

You do not have to do anything to enable this and you do not have to use it.

**Connecting an AI app** (Options ▸ Connect an AI…). Tick the AI apps that should be able to use Tocco and press Connect. Tocco adds one entry to each app's settings and keeps a copy of the file as it was. Disconnect takes the entry out again.

Apps that run free local models work too, if they support MCP, the common way AI apps use tools. LM Studio, AnythingLLM and Qwen Code are in the list. A model running by itself needs an app like that around it, and it must be able to use tools.

**Tools: Doorway, Smaller or All.** Each row has its own choice, and it decides how much Tocco costs an AI app in conversations that never touch Tocco. *Doorway* is where every app starts: the AI sees two tools, one that finds any Tocco tool and one that runs it, so Tocco costs almost nothing until it is used. *Smaller* shows 50 tools for making, mixing and saving a song, about 6,300 tokens. *All* shows everything, about 42,000 tokens before the AI reads your first word. Nothing is taken away by the shorter lists: every tool still works. Click the choice to change it, then press Connect. You can change it back at any time.

For an app that isn't listed:

| Your app | What to press |
|---|---|
| Keeps its MCP servers in a settings file | **Choose its settings file…** adds it to the list; then press Connect. Disconnecting it also takes it off the list |
| Has a form for adding a server | **Copy Tocco's location**, paste it as the command, leave the arguments empty |
| Asks you to paste a block of JSON | **Copy the setup text** |

The optional singing helper is resolved beside the executable; a project folder is not its installation location. Missing helpers or models produce an explanation, not a fabricated voice.

---

## Part 21 — Every keyboard shortcut

| Key | What it does |
|---|---|
| **Space** | Play / Stop (commits an in-progress recording) |
| **R** | Record |
| **C** | Cycle on/off |
| **Enter** / **Backspace** | Playhead to the start |
| **Delete** | Delete the selected region; with nothing selected it does nothing (delete a track from its name's right-click menu) |
| **M** | Mute the selected track |
| **S** | Solo the selected track |
| **Ctrl+T** or **`\`** | Split the selected region at the playhead |
| **← / →** | Nudge the region by the snap value |
| **↑ / ↓** | Move the track selection |
| **Alt+↑ / Alt+↓** | Move the selected track up or down in the list |
| **Ctrl+Z** | Undo |
| **Ctrl+Y** or **Ctrl+Shift+Z** | Redo |
| **Ctrl+C / X / V** | Copy / cut / paste a region |
| **Ctrl+D** | Duplicate |
| **Ctrl+N** | New project |
| **Ctrl+O** | Open |
| **Ctrl+S / Ctrl+Shift+S** | Save / Save As |
| **Ctrl+I** | Import audio or MIDI |
| **Ctrl+E** | Export audio |
| **Ctrl+Shift+M** | Export MIDI |
| **Ctrl+Shift+X** | Export MusicXML |
| **Ctrl+K** | Musical Typing and the on-screen keyboard |
| **Ctrl + = / Ctrl + −** | Zoom the timeline in / out |
| **Ctrl + mouse wheel** | Zoom around the pointer |
| **Shift + wheel** | Scroll sideways |
| **Wheel** | Scroll up and down |
| **Esc** | Close Help · close the Piano Roll · leave Scissors · leave Automation |
| **F1** or **?** | Help |
| **A W S E D F T G Y H U J K O L P ; '** | Play notes (Musical Typing only) |
| **Z / X** | Octave down / up (Musical Typing only) |

M, S and the arrow keys are ignored while Musical Typing is on, so they do not fight with the note keys.

**F1** opens searchable help. Tab moves to readable results; Escape closes Help and returns focus to the main window.

---

## Part 22 — Where Tocco keeps things

| Thing | Where |
|---|---|
| Your project | Wherever you save it. `.tocco` preferred; `.json` and `.mbx` compatible |
| Autosave (saved project) | Beside it, `<project>.tocco.autosave` |
| Autosave (never saved) | `%APPDATA%\Tocco\unsaved.tocco.autosave` |
| Recordings | `<project folder>\recorded_audio\track_<id>_<date>_<time>.wav` |
| Tuned takes | `tuned_<region>_<take>.wav` in the project's audio folder |
| Exports | Wherever the file chooser points; it starts in your home folder |
| App data | `%APPDATA%\Tocco\` |
| App log | `%APPDATA%\Tocco\logs\tocco_app.log` |
| Recent projects list | `%APPDATA%\Tocco\recent_projects.txt` |
| Your registered My folders | `%APPDATA%\Tocco\loop_user_folders.json` |
| Loops that ship (the starter shelf) | `assets\loops\` beside the app |
| Instrument presets | `assets\presets\*.json` |
| Sampled instruments | `assets\sounds\<category>\*.sfz` |
| Templates | `assets\templates\<Name>.json` |
| Tunings, scales, chords | `assets\theory\` |
| Singing helper | `guest\stub_guest.py` |

Tocco refuses UNC paths, `..` traversal, symbolic links, and anything outside the project root when it writes files.

---

## Part 23 — Qualification limits

Changing tempo, audio punch, takes, multi-region editing, instrument/effect shelves, rigs, stems and archives are implemented. Their presence does not imply every workflow or device has been accepted by a musician.

F73 qualified 16- and 64-track workloads on one 48 kHz/480-sample device setting. Its 255-track case exceeded the export memory target and had playback stalls. Broader physical device/DPI checks and the F74 unfamiliar-user trial remain pending. No universal hardware compatibility claim is made.

---

## Part 24 — If something goes wrong

1. **Check the status bar.** It says in plain English what your sound card and MIDI are doing.
2. **Check the app log** at `%APPDATA%\Tocco\logs\tocco_app.log`. Error lines start with `ERROR:` and are usually specific.
3. **If the build failed and Tocco did not open,** the newest file in the `logs\` folder next to the app says why. Give that to the next coding session.
4. **If Tocco closed badly,** reopen it — the Crash Recovery dialog will offer you your work back.
5. **If monitoring sounds doubled,** check whether interface direct monitoring and Tocco monitoring are both on. Preserve the take if the file itself is affected.

---




# Frequency-band split

**File > Separate Into Stems...** asks the registered offline htdemucs guest for
vocals, drums, bass, and other. Tocco never downloads weights: a local model must
be configured and checksum-verified. If the runtime or model is unavailable,
the same command may make four approximate bands, explicitly labelled
**Frequency-band split (not source separation)**: low,
transient, voice-range, and residual. It is a filter-based editing aid, not
instrument source separation. Each created track shows an isolation estimate
computed from that band and the remainder of the mix.

## The words of a recording

Tocco can read the words of a recorded vocal with a free speech reader (whisper.cpp) that runs on this computer. Nothing you record is sent anywhere.

**Install a speech reader first.** Choose **Help ▸ Install Speech Reader…** and pick a size: tiny.en (78 MB), base.en (148 MB), small.en (488 MB) or medium.en (1.5 GB). Bigger reads better and takes longer. Nothing downloads until you choose, and each download is checked before it is used. An AI can ask you with this same question, but only you can choose a size.

**Read, correct, put in.** Right-click a recording ▸ **Words…**. Press **Read the Words**: the window says how far it has got, and **Stop Reading** stops it. What the reader heard appears in the window. Words it was unsure of are marked **(?)**. It can mishear, and over music it can write words nobody sang, so fix every marked word and remove the marks. Then press **Put In**. You can also just type the words yourself. Putting words in is one step that **Edit ▸ Undo** takes back (close the window first).

**Where the words came from is kept.** The window and the sound check show it, for example *"Read from take take_1 by the speech reader (tiny.en), then corrected by the person in Tocco's Words window"*. An AI reads the same line, so it knows whether you checked them.

For an AI: `hear_words` reads (it never changes the song), `set_recording_words` puts in words the person agreed to, and `what_can_you_hear` says whether a speech reader is installed.

## What I Heard

**File ▸ What I Heard…** is a sheet of what someone heard in the song: what it is about, its mood, and where it turns. Each point is tied to a moment of a recording, like *0:42.0 in "Vocal"*. Tocco never measures meaning. The sheet is where an AI writes what it thinks it heard, so you can see it and set it right.

- **Change any point's words**, tick **Remove** to take a point out, or add your own at the bottom (recording, moment like `1:23.4`, kind, words). **Save** puts every change in as one step; **Edit ▸ Undo** takes it back (close the window first).
- **A point you change is yours.** The sheet keeps what the AI had written beside it, and an AI can never change or remove it. An AI can only add points and change its own.
- **The AI reads your changes.** After you save, an AI that reads the sheet sees each point you changed and what it had said.

For an AI: `read_heard_sheet`, `add_heard_points` and `change_heard_point`; `what_can_you_hear` points to them.

## Musical Ideas

**File ▸ Musical Ideas…** is a catalogue of musical ideas: the ingredients music has used for centuries and keeps reshuffling, like the sigh, the lament bass, the lift into a chorus, or the stop before the hook. Each entry says what the idea is, how it looks in notes, what it has meant, what it is set against, where it shows up (songs by name and year only), and where that knowledge came from.

- **Look up by meaning.** Type what you want the music to do, like *release after holding back*, and the list shows the closest ideas first.
- **Your word on each.** Mark an idea **Checked: I agree** or **Wrong: leave it out**. An idea marked wrong is never offered to an AI.
- **Correct or add.** Change any words and **Save**, or press **New Idea** to add your own. The 30 built-in ideas were drafted by an AI from memory and start *unchecked*; some of their examples may be wrong.
- Your ideas live in Tocco's own data folder, not in a song, so every song and every AI sees them.

For an AI: `find_musical_ideas` (by meaning; no words lists everything), `read_musical_idea`, and `add_musical_idea` (it stays unchecked until you check it). These are ideas to weigh, not recipes, and nothing here stores the melody or words of anyone's song.

### Checking a part against the vocal

Right-click a part (a MIDI region) ▸ **Check Fit Against a Recording…**, choose the recording, and press **Check**. Tocco reads the recording and answers four questions about the part, each with what it measured:

1. **Room where the voice is busy:** does the part play fewer notes while the voice sings than in its rests?
2. **Busier where the voice pushes:** in each phrase sung 3 dB or more above the usual, does the part play more, or harder?
3. **A change at each turn:** for each *turn* on the What I Heard sheet, does the part change from the bar before to the bar after (how many notes, how high, how hard)?
4. **No clash:** is the part ever a half step from the sung note, heard together?

Each answer is *holds*, *does not hold*, or *not measured* (with why). There is no score. A part can break a check on purpose; the check is a question to answer, not a mistake. It also says which notes the part leans on against the notes the voice sings. Nothing in the song changes.

The recording must play at the song's tempo, once: a looped or time-stretched recording is not checked, and the window says so.

For an AI: `check_part_fit` runs the same check and returns the same words. Fix the part and check again.

### Ideas from your corrections

When you change what an AI wrote on the **What I Heard** sheet, or write a point yourself, that is a correction: something you heard that the AI did not. An AI can offer the musical idea your correction teaches to the catalogue (for example, *"not sad, defiant: the line drops low and hard"* becomes **the low defiant drop**). Tocco writes beside it which point it came from and what you wrote.

Nothing is taken on trust. Open **File ▸ Musical Ideas…**: ideas waiting for your word are at the top of the list, marked *waiting for your word*, and the window says how many there are. Read each one. To accept it, choose **Checked: I agree**; to reject it, choose **Wrong: leave it out**; then press **Save**. A rejected idea is never offered to an AI. Only one idea can come from each correction.

For an AI: `read_heard_sheet` shows which points are the person's; `propose_idea_from_correction` offers one.

### Musical ideas heard in a recording

Right-click a recording ▸ **Musical Ideas Heard…** and press **Listen**. Tocco reads the recording's notes and names the ideas from the catalogue it can see in them, each at its time (and its bar and beat, when the recording plays at the song's tempo): a **sigh** (a phrase ending on a falling half or whole step), a **leap** up of a fifth to an octave and a half onto a held note, a falling **lament line** of four or more notes, and a five-note **figure sung three or more times** close together, as a hook comes back. Notes too quiet to be singing (breath, or other sound bleeding into the recording) and notes far below where the voice sits are set aside first, and the listening says how many. Nothing in the song changes.

These are shapes, not meanings. A sigh at 1:12 may be grief, or just where the tune comes to rest; the word sung there and the song decide. **Musical Ideas…** in the same window opens the catalogue, where you can read any idea named, correct it, or mark it wrong. An idea you mark wrong is left out of the next listening, and the listening says it was left out. Tocco listens for these four shapes only, so far.

For an AI: `spot_musical_ideas` runs the same listening and returns the same words.

## Musical conversation saved with a song (F56)

Select a passage, open its region menu and choose **Review musical options...**.
Write what you want in the concern field and choose **Remember concern**. To keep
particular notes unchanged, select those notes and enable **Preserve selected notes**.
Changing the wording later keeps existing protection unless you change that control.
Save the song to carry the concern into a later session. It applies to this song;
it does not set a preference for every project.

Use **Explore musical options** to invite alternatives. In the review window,
prepare the sound and hear **Original** and **Option**, then choose **Keep**,
**Reject** or **Defer**. Keep changes the music in one Undo step. Undo leaves the
decision in history and marks it undone; Redo keeps its attribution.

**History / next** reads saved decisions. **Copy history** puts retained history on
the clipboard so you can paste it into a file. **Archive concern** offers the saved
concerns, including an option to clear wording and protection. Previously made
decisions remain part of history. Reopened pending options require a fresh preview
and decision; reopening never approves an option for you.

See [conversation storage and retention](developer/collaboration-history.md) for the
history limits, migration behavior and comparison-verification limitations.


## Music to picture

Choose **File → Import Movie** to attach one MP4 reference movie with H.264 video
and optional AAC audio. Choose picture only, or also import its audio as a separate
track. Import replaces the previous reference movie; Undo restores it. Tocco keeps
an owned copy with the song, including Save As and archives.

Open **File → Movie Window** to watch picture follow playback, pause, seeks and cycle.
The movie start is in seconds: enter a positive value to start the movie later in
the song, or a negative value to begin the song partway through the movie. Tempo
edits change musical beats without changing the movie clock. Optional imported
reference audio is an independent track; changing movie offset does not move it.

Choose **File → Finish Song: Soundtrack / Movie** to export an aligned WAV or a new
MP4 copy. Choose whether to replace or mix the original movie audio. The aligned
soundtrack matches the movie duration; uncovered time is silence and tails beyond
the end are cut. MP4 may report a slightly longer duration from AAC encoder padding.
The source movie is preserved. Jobs shows progress, cancellation and any
codec or write failure. The movie window reports frame time, presentation lag and
estimated skipped frames separately.

See [movie formats and limits](developer/MOVIES.md) for supported Windows codecs,
resource bounds and soundtrack details.

## Learn / Practice

Open **View → Learn / Practice...** and choose one of sixteen short original
lessons: eight piano/keyboard and eight guitar. Read the instructions, practice
hint and note or chord reference before playing.

**Add editable lesson track** adds the demonstration to the current song without
replacing its tracks. Undo removes that added track. **Play / pause** controls the
song transport; **Repeat passage** sets the song's cycle range and moves to its
start. Enter a comfortable BPM and choose **Apply tempo** to slow the MIDI example
without changing its pitches. Tempo and repeat affect the current song. The note
strip and **Now** display follow the lesson during playback. **Mute / unmute demo**
toggles the demonstration track added from this window.

Record your own playing separately with Tocco's normal recording controls. For
piano, choose your recorded MIDI region in the lesson window, aligned to the
practice start, then choose **Assess chosen MIDI region**. Use a fixed-tempo song;
variable-tempo MIDI practice is not assessed. For guitar, first confirm **Audio
contains isolated single notes with rests, no chords**, then choose **Assess mono
audio file** and select a mono recording whose beginning aligns with the practice
start. Play one clear note at a time and mute overlapping strings. This action
reads your chosen file; it does not start a recording. Jobs shows audio-analysis
progress and cancellation.

Feedback compares note pitch and start time, with timing tolerance ±80 ms,
pitch tolerance ±50 cents and minimum confidence 0.8. Enter a measured input-delay
compensation in seconds if needed. Results distinguish matched, early/late,
missed, extra and uncertain events. Quiet input, unavailable input and refused
capture are not poor-performance scores. Chord lessons provide reference playback
and diagrams but say **not assessed**: polyphonic guitar scoring is unsupported.
The feedback does not judge tone, fingering, expression or musical taste.

Attempts are not saved automatically. **Save this attempt locally** stores a
summary with lesson/version/task and the tempo, tolerance and compensation used;
it does not retain the recording. The newest 200 summaries are kept. **Show history** reads these summaries. Different
versions or settings are not comparable improvement scores. **Delete local
history** removes all saved practice summaries and cannot be undone; it does not
delete your song or recordings.

Agent commands use the same lesson and feedback services: `list_lessons`,
`open_lesson`, `assess_lesson`, `assess_lesson_audio`, `save_practice_attempt`,
`get_practice_history` and `delete_practice_history`. Explicit event assessment uses
seconds from the practice start. See [lesson authoring](assets/lessons/AUTHORING.md)
to add data-only lessons without changing C++.

## Remote & Companion (Away from the Desk)

Open **View → Remote & Companion...** to control transport, track mix, F67 Sound
Controls, and playable touch pads/keyboard from a paired phone or tablet, or to
import scratch audio ideas and portable project archives.

- **Pairing and revocation:** Remote control starts **disabled by default**. Turn on
  **Enable Remote & Companion Control**, then click **Start Endpoint**. The default
  `127.0.0.1` address reaches only this PC. For a phone on the same network, use a
  LAN bind such as `0.0.0.0` and open a PC LAN URL shown by Tocco. Click
  **Generate Single-Use Invitation**, enter the invitation ID and pairing code
  on the companion page, select the pending device and click **Confirm Pairing**
  on the desktop. Click **Revoke Session** or **Revoke All** to disconnect a
  device and immediately release any held MIDI notes or incomplete mix gestures
  without stopping desktop playback.
- **Scratch idea capture and import:** Companion scratch recordings (or local WAV
  captures with notes and situated musical intention) arrive in the quarantine
  staging inbox after audio and checksum validation. Choose a destination Audio
  track (or `<Create New Audio Track>`) and start beat, click **Preview Destination**
  or **Audition Scratch** to listen through the preview bus without changing your
  song, and click **Import Scratch Idea (1 Undo)** to add the audio region and optional
  Song Notes in a single Undo step.
- **Portable project archive reconciliation:** **Reconcile Archive (Keep Both)**
  operates on an incoming archive already staged by a connected client. This
  window currently has no control to stage an arbitrary archive folder. There is
  no **Attempt Overwrite** button; the reconciliation service refuses conflicting
  overwrite requests and supports keeping a separate copy.

See [Remote & Companion architecture and platform spike](developer/REMOTE.md) for
supported mobile browsers, microphone permission handling, and protocol details.

## Release Notes & Capabilities Matrix (`0.1.0`)

See [Capabilities & Limits](developer/CAPABILITIES.md) and [Release Notes (`0.1.0`)](developer/RELEASE-NOTES-0.1.0.md) for the full release candidate capability summary, supported hardware envelope, explicit exclusions, license notices, and extension examples.
