#!/usr/bin/env python3
"""
F64 stage 1 -- write tools/f64_content/shelf_catalogue.json, the PLANNED patch list.

This is a design document in machine-readable form, not a claim that any patch
plays. Every row says where its sound comes from, which file(s) it depends on,
its intended range, how velocity and sustain behave, its licence, and why it is
meaningfully different from its neighbours. "status" says what still has to
happen before the row can ship:

  installed      the source is already in assets/sounds and/or assets/presets;
                 the row needs only its preset file, a measured loudness trim
                 and the corpus check
  needs-batch2   the source is the FreePats second batch named in the
                 2026-10-11 notes section 5; it is not on disk yet, and the row
                 cannot ship until it is imported with its licence read from
                 the archive
  missing        no redistributable source exists (searched, dated); the row
                 is reported as a gap and never refilled with another sound
  retired        listed so nothing silently reappears: not offered on the shelf

Ranges and velocity-layer counts were measured from the .sfz files on
2026-10-12 (lokey/hikey/key and distinct lovel values). Loudness is NOT
decided here: every row carries the same policy and a trim to be measured by
the corpus check (stage 1 remainder), because the 2026-10-11 clips measured a
23 dB spread at one track setting.

Run: python3 -I tools/f64_content/build_shelf_catalogue.py
"""
import json, os, re, glob

REPO = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
OUT = os.path.join(REPO, "tools", "f64_content", "shelf_catalogue.json")

FAMILIES = ["piano", "electric_piano", "organ", "plucked_strings", "electric_guitar",
            "bass", "bowed_strings", "brass", "winds", "tuned_percussion",
            "synth_lead", "synth_pad"]

LOUDNESS = ("Measured by the corpus check (tests/unit/test_f64_stage1_the_corpus_check.cpp "
            "[.f64-corpus]); trim computed by tools/f64_content/apply_corpus_trims.py, whose "
            "patch_trims.json states the policy in full: shelf-median loudness of a max-velocity "
            "mid-register chord, +-12 dB at most, chord peak kept at or under -3 dBFS (the Oct 3 headroom). Stored in "
            "the patch; the recordings are untouched. null = not measured yet.")


def attach_measurements(rows):
    """Copy each installed row's preset file name and measured trim onto it, from the
    preset generator's report (row id -> file) and apply_corpus_trims.py's record."""
    here = os.path.dirname(os.path.abspath(__file__))
    try:
        with open(os.path.join(here, "shelf_presets_report.json"), encoding="utf-8") as fh:
            files = {r["id"]: r["file"] for r in json.load(fh)["rows"] if "file" in r}
        with open(os.path.join(here, "patch_trims.json"), encoding="utf-8") as fh:
            trims = json.load(fh)["patches"]
    except FileNotFoundError:
        return   # before the first corpus run every trim stays null, as the policy says
    for row in rows:
        stem = files.get(row["id"], "")[:-5]
        if stem in trims:
            row["preset_file"] = stem + ".json"
            row["loudness"]["insertion_trim_db"] = trims[stem]["insertion_trim_db"]

LIC = {
    "freepats_cc0": "CC0 1.0 -- FreePats; THIRD-PARTY-NOTICES 7.1 / 7.1.0 / 7.1.2",
    "vsco_cc0": "CC0 1.0 -- VSCO 2 Community Edition @6dd651d; THIRD-PARTY-NOTICES 7.1.3",
    "tocco_synth": "Tocco's own built-in synthesiser (no third-party audio)",
    "freepats_batch2": "CC0 1.0 -- FreePats second batch, licence read inside each archive 2026-10-12; THIRD-PARTY-NOTICES 7.1.4",
    "none_found": "NONE -- no redistributable source found (FreePats has none; web search 2026-10-12)",
    "batch2_pending": "PENDING -- FreePats second batch; licence must be read from the archive's own licence file before shipping",
}

# Inserts reuse the effect types the engine already has (StateModels EffectType).
# Effects are written in the AUDIO ENGINE's own parameter names (EffectMetadata.h),
# inside "parameters" -- the only form AudioEngine reads. The first draft used the old
# named fields (eqLowGain/eqHighGain, reverbMix); the engine has no low/high-gain EQ and
# no reverb "mix", so those effects were silent no-ops and Bright Grand would have been
# the plain Grand. SetTrackInstrumentCommand now refuses any name the engine lacks.
#
# Tocco's EQ is one high-pass plus ONE peak band, so EQ(lo, hi) becomes up to two EQ
# inserts: a wide peak at 150 Hz for the low change and at 4.5 kHz for the high change
# ("bright" = +hi, "felt"/"dark" = -hi). A zero change adds no band.
def EQ(lo, hi):
    bands = [(150.0, 0.7, lo), (4500.0, 0.5, hi)]
    return [{"type": "EQ", "parameters": {"peak_freq": f, "peak_q": q, "peak_gain": g}}
            for f, q, g in bands if g != 0]
COMP = lambda thr, ratio: {"type": "Compressor", "parameters": {"threshold": thr, "ratio": ratio,
                                                                  "attack": 10.0, "release": 120.0}}
# wet + dry add to 1, so "mix" means what it says: the share of the sound that is reverb.
VERB = lambda size, mix, damp=0.5: {"type": "Reverb", "parameters": {"room_size": size, "damping": damp,
                                    "wet_level": mix, "dry_level": round(1.0 - mix, 3)}}
CHORUS = lambda rate, depth, mix: {"type": "Chorus", "parameters": {"rate": rate, "depth": depth, "mix": mix}}
DELAY = lambda ms, fb, mix: {"type": "Delay", "parameters": {"delay_ms": ms, "feedback": fb, "mix": mix}}
# A real amplitude tremolo: the Pedalboard's tremolo stage alone (the first draft used a
# 6 ms modulation delay, which wobbles PITCH -- a vibrato -- and is below its 10 ms floor).
TREMOLO = lambda rate, depth: {"type": "Pedalboard", "parameters": {"tremolo_enable": 1.0,
                               "tremolo_rate": rate, "tremolo_depth": depth}}
MODDLY = lambda d, rate, depth, fb, mix: {"type": "ModulationDelay", "parameters": {"delay_ms": d, "rate": rate, "depth": depth, "feedback": fb, "mix": mix}}
SAT = lambda drive, warmth, mix: {"type": "Saturation", "parameters": {"drive": drive, "warmth": warmth, "mix": mix}}
AMP = lambda gain, bass, mid, treble, presence, master: {"type": "AmpSim", "parameters": {"gain": gain, "bass": bass, "mid": mid, "treble": treble, "presence": presence, "master": master, "cab_sim": 1.0}}
WIDE = lambda w: {"type": "StereoWidth", "parameters": {"width": w}}


def sfz(path):
    return {"kind": "sfz", "sfz_path": "assets/sounds/" + path}


def synth(shape, a, d, s, r):
    return {"kind": "synth", "wave_shape": shape, "attack": a, "decay": d, "sustain": s, "release": r}


SINE, SQUARE, TRI, SAW = 0, 1, 2, 3

# (id, name, family, tags, source, inserts, licence key, status, why-distinct)
P = []
def add(pid, name, fam, tags, src, inserts=(), lic="freepats_cc0", status="installed", why=""):
    assert fam in FAMILIES, fam
    flat = []   # EQ() gives a list of bands; every other helper gives one insert
    for fx in inserts:
        flat.extend(fx if isinstance(fx, list) else [fx])
    P.append(dict(id=pid, name=name, family=fam, tags=list(tags), source=src,
                  inserts=flat, licence=LIC[lic], status=status, distinct_because=why))

# 1 PIANO ------------------------------------------------------------------
add("piano_grand", "Grand Piano", "piano", ["acoustic", "piano", "full"], sfz("acoustic_piano/PianoFB 20200401.sfz"),
    why="78-region stereo recording; the reference piano")
add("piano_grand_bright", "Bright Grand", "piano", ["acoustic", "piano", "bright", "pop"], sfz("acoustic_piano/PianoFB 20200401.sfz"),
    [EQ(-1.5, 4.5), COMP(-18, 2.5)], why="cuts through a band mix: lifted top, gentle compression")
add("piano_felt", "Felt Piano", "piano", ["acoustic", "piano", "soft", "intimate"], sfz("acoustic_piano/PianoFB 20200401.sfz"),
    [EQ(2.0, -9.0), VERB(0.35, 0.18, 0.8)], why="dark, close, soft-attack character for quiet songs and film cues")
add("piano_concert_hall", "Concert Hall Piano", "piano", ["acoustic", "piano", "hall", "classical"], sfz("acoustic_piano/PianoFB 20200401.sfz"),
    [VERB(0.85, 0.32, 0.4)], why="solo-recital space: long hall tail")
add("piano_small", "Small Piano", "piano", ["acoustic", "piano", "light", "honky"], sfz("acoustic_piano/PianoFB small 20200401.sfz"),
    why="23-region lighter set: quicker to load, thinner tone")
add("piano_saloon", "Saloon Piano", "piano", ["acoustic", "piano", "honky-tonk", "vintage"], sfz("acoustic_piano/PianoFB small 20200401.sfz"),
    [EQ(-3.0, 3.0), SAT(2.0, 3.0, 0.4), CHORUS(0.4, 2.0, 0.2)], why="old-upright, slightly detuned honky-tonk colour")
add("piano_upright_kw", "Upright Piano", "piano", ["acoustic", "piano", "upright"], {"kind": "sfz", "sfz_path": "assets/sounds/upright_piano/UprightPianoKW-20220221.sfz"},
    lic="freepats_batch2", why="a second, different recorded piano (upright, not grand)")
add("piano_upright_kw_bright", "Bright Upright", "piano", ["acoustic", "piano", "upright", "bright"], {"kind": "sfz", "sfz_path": "assets/sounds/upright_piano_bright/UprightPianoKW-small-bright-20190703.sfz"},
    lic="freepats_batch2", why="the upright's own bright variant as recorded by FreePats")

# 2 ELECTRIC PIANO ---------------------------------------------------------
add("ep_fm2", "FM Electric Piano", "electric_piano", ["electric", "keys", "fm", "80s"], sfz("electric_piano/FM-Piano2 20161112.sfz"),
    why="bell-like FM tine piano; honest synthesised source, named as FM")
add("ep_fm2_chorus", "Chorus Electric Piano", "electric_piano", ["electric", "keys", "chorus", "ballad"], sfz("electric_piano/FM-Piano2 20161112.sfz"),
    [CHORUS(0.6, 6.0, 0.45), VERB(0.4, 0.15)], why="wide, shimmering ballad keys")
add("ep_fm2_suitcase", "Tremolo Electric Piano", "electric_piano", ["electric", "keys", "tremolo", "soul"], sfz("electric_piano/FM-Piano2 20161112.sfz"),
    [TREMOLO(4.5, 0.5), EQ(2.0, -2.0)], why="pulsing amp-tremolo feel for soul and R&B")
add("ep_fm2_drive", "Driven Electric Piano", "electric_piano", ["electric", "keys", "driven", "rock"], sfz("electric_piano/FM-Piano2 20161112.sfz"),
    [SAT(5.0, 2.0, 0.7), EQ(1.0, 1.5)], why="growling rock keys")
add("ep_fm1", "FM Piano Classic", "electric_piano", ["electric", "keys", "fm"], {"kind": "sfz", "sfz_path": "assets/sounds/fm_piano/FM-Piano1 20190916.sfz"},
    lic="freepats_batch2", why="FreePats' other FM piano: different operator recipe")
add("ep_fm1_mellow", "Mellow FM Piano", "electric_piano", ["electric", "keys", "fm", "soft"], {"kind": "sfz", "sfz_path": "assets/sounds/fm_piano/FM-Piano1 20190916.sfz"},
    [EQ(1.5, -6.0), VERB(0.4, 0.2)], lic="freepats_batch2", why="soft, rounded take on FM Piano Classic")

# 3 ORGAN ------------------------------------------------------------------
add("organ_pipe_full", "Pipe Organ Full", "organ", ["organ", "pipe", "church", "loud"], sfz("pipe_organ/OrganLoud.sfz"), lic="vsco_cc0",
    why="full registration recording")
add("organ_pipe_soft", "Pipe Organ Soft", "organ", ["organ", "pipe", "quiet"], sfz("pipe_organ/OrganQuiet.sfz"), lic="vsco_cc0",
    why="quiet registration recording, a different sound, not a level change")
add("organ_cathedral", "Cathedral Organ", "organ", ["organ", "pipe", "cathedral", "hall"], sfz("pipe_organ/OrganLoud.sfz"),
    [VERB(0.95, 0.4, 0.3)], lic="vsco_cc0", why="huge stone-room tail")
add("organ_chapel", "Chapel Organ", "organ", ["organ", "pipe", "small room"], sfz("pipe_organ/OrganQuiet.sfz"),
    [VERB(0.45, 0.2, 0.6), EQ(1.0, -2.0)], lic="vsco_cc0", why="small-room hymn accompaniment")
add("organ_accordion", "Button Accordion", "organ", ["accordion", "free reed", "folk"], sfz("accordion/PRESET Button Accordion HN tuned.sfz"),
    why="recorded free-reed instrument with its own key-release sounds")
add("organ_accordion_musette", "Musette Accordion", "organ", ["accordion", "musette", "french", "folk"], sfz("accordion/PRESET Button Accordion HN tuned.sfz"),
    [CHORUS(5.5, 3.0, 0.5)], why="wet, wavering musette tuning colour")

# 4 ACOUSTIC / PLUCKED STRINGS --------------------------------------------
add("pluck_classical_guitar", "Classical Guitar", "plucked_strings", ["guitar", "nylon", "acoustic"], sfz("acoustic_guitar/SpanishClassicalGuitar-20190618.sfz"),
    why="48-sample nylon-string recording")
add("pluck_classical_guitar_room", "Classical Guitar Room", "plucked_strings", ["guitar", "nylon", "room", "bright"], sfz("acoustic_guitar/SpanishClassicalGuitar-20190618.sfz"),
    [EQ(-2.0, 3.0), VERB(0.4, 0.22)], why="brighter player-in-a-room picture for solo parts")
add("pluck_ukulele", "Ukulele", "plucked_strings", ["ukulele", "strummed", "bright"], sfz("ukulele/Ukulele 20260811.sfz"),
    why="recorded ukulele")
add("pluck_harp", "Concert Harp", "plucked_strings", ["harp", "orchestral"], sfz("harp/ConcertHarp-small-20200702.sfz"),
    why="recorded concert harp, wide range")
add("pluck_harp_hall", "Harp in a Hall", "plucked_strings", ["harp", "orchestral", "hall", "ambient"], sfz("harp/ConcertHarp-small-20200702.sfz"),
    [VERB(0.85, 0.35, 0.4)], why="glissando-friendly ambient harp")
add("pluck_steel_guitar", "Steel-String Guitar", "plucked_strings", ["guitar", "steel", "acoustic", "folk"], {"kind": "sfz", "sfz_path": "assets/sounds/acoustic_guitar/(none found).sfz"},
    lic="none_found", status="missing", why="steel strings are the most-used acoustic guitar in pop/folk; nylon cannot stand in. If no redistributable source exists this row is reported missing, not filled with a variant")

# 5 ELECTRIC GUITAR --------------------------------------------------------
EG = sfz("electric_guitar/EGuitarFSBS-clean bridge small 20260807.sfz")
add("eg_clean", "Clean Electric Guitar", "electric_guitar", ["guitar", "electric", "clean"], EG, why="recorded clean bridge pickup")
add("eg_clean_chorus", "Chorus Clean Guitar", "electric_guitar", ["guitar", "electric", "clean", "chorus", "80s"], EG,
    [CHORUS(0.8, 5.0, 0.5), DELAY(380, 0.25, 0.18)], why="80s chorus-and-echo clean tone")
add("eg_fingerpicking", "Fingerpicked Amp", "electric_guitar", ["guitar", "electric", "clean", "amp"], EG,
    [AMP(1.5, 3.0, 2.0, 2.5, 2.0, 1.0)], why="clean amp warmth, existing 'clean fingerpicking' amp setting")
add("eg_crunch", "Crunch Rhythm Guitar", "electric_guitar", ["guitar", "electric", "crunch", "rock"], EG,
    [AMP(4.5, 2.0, 3.0, 1.5, 2.0, 1.0)], why="edge-of-breakup rhythm, existing 'crunch rhythm' amp setting")
add("eg_high_gain", "High-Gain Guitar", "electric_guitar", ["guitar", "electric", "distortion", "metal"], EG,
    [AMP(8.5, 4.0, 1.5, 3.0, 3.0, 0.8)], why="saturated metal rhythm")
add("eg_lead", "Lead Guitar", "electric_guitar", ["guitar", "electric", "lead", "solo"], EG,
    [AMP(6.5, 2.5, 4.0, 2.5, 2.5, 0.9), DELAY(420, 0.3, 0.2)], why="singing solo tone with echo")
add("eg_jazz", "Jazz Guitar", "electric_guitar", ["guitar", "electric", "jazz", "warm"], {"kind": "sfz", "sfz_path": "assets/sounds/electric_guitar_jazz/EGuitarFSBS-jazz bridge 20260807 (2 takes).sfz"},
    lic="freepats_batch2", why="neck-pickup jazz recording, a different guitar sound at the source")
add("eg_distortion_recorded", "Distorted Guitar", "electric_guitar", ["guitar", "electric", "distortion", "recorded"], {"kind": "sfz", "sfz_path": "assets/sounds/electric_guitar_distorted/EGuitarFSBS-dist1 bridge 20220911 (2 takes).sfz"},
    lic="freepats_batch2", why="distortion recorded through a real amp, not simulated")

# 6 BASS -------------------------------------------------------------------
add("bass_finger", "Finger Bass", "bass", ["bass", "electric", "finger"], sfz("electric_bass/FingerBassYR 20190930.sfz"),
    why="recorded Yamaha finger bass")
add("bass_finger_punchy", "Punchy Finger Bass", "bass", ["bass", "electric", "compressed", "pop"], sfz("electric_bass/FingerBassYR 20190930.sfz"),
    [EQ(3.0, -4.0), COMP(-20, 4.5)], why="the existing 'Bass' channel strip: tight and even for pop/rock")
add("bass_lately", "Lately Bass", "bass", ["bass", "synth", "fm", "80s"], sfz("bass/LatelyBass 20240409.sfz"),
    why="classic FM synth bass")
add("bass_upright", "Upright Jazz Bass", "bass", ["bass", "upright", "acoustic", "jazz", "pizzicato"], sfz("contrabass/ContrabassPizz.sfz"), lic="vsco_cc0",
    why="recorded plucked double bass: walking jazz lines")
add("bass_sub", "Sub Bass", "bass", ["bass", "synth", "sub", "hip-hop"], synth(SINE, 0.005, 0.3, 0.9, 0.12), lic="tocco_synth",
    why="pure low sine for 808-style hip-hop and EDM")
add("bass_saw", "Saw Bass", "bass", ["bass", "synth", "saw", "edm"], synth(SAW, 0.004, 0.25, 0.6, 0.1),
    [EQ(2.0, -6.0), SAT(3.0, 2.0, 0.5)], lic="tocco_synth", why="buzzy, warm saw for electronic bass lines")
add("bass_square", "Square Bass", "bass", ["bass", "synth", "square", "retro"], synth(SQUARE, 0.004, 0.2, 0.5, 0.08),
    [EQ(1.5, -5.0)], lic="tocco_synth", why="hollow chiptune/retro bass")
add("bass_synth_lead_low", "Synth Bass", "bass", ["bass", "synth", "multisampled"], sfz("synth_lead/SynthBassLead 20200522.sfz"),
    [EQ(2.0, -3.0)], why="multi-sampled analogue-style bass, used low")

# 7 BOWED STRINGS ----------------------------------------------------------
V = "vsco_cc0"
add("str_violins", "Violin Section", "bowed_strings", ["strings", "violins", "ensemble", "legato"], sfz("violin_section/ViolinEnsSusVib.sfz"), lic=V, why="sustained violin section")
add("str_violins_trem", "Violins Tremolo", "bowed_strings", ["strings", "violins", "tremolo", "tension"], sfz("violin_section/ViolinEnsTrem.sfz"), lic=V, why="tremolo articulation recording")
add("str_violins_pizz", "Violins Pizzicato", "bowed_strings", ["strings", "violins", "pizzicato"], sfz("violin_section/ViolinEnsPizz.sfz"), lic=V, why="plucked articulation recording")
add("str_violins_spic", "Violins Spiccato", "bowed_strings", ["strings", "violins", "short", "spiccato"], sfz("violin_section/ViolinEnsSpic.sfz"), lic=V, why="bouncing short-bow recording for ostinatos")
add("str_violas", "Viola Section", "bowed_strings", ["strings", "violas", "ensemble"], sfz("viola_section/ViolaEnsSusVib.sfz"), lic=V, why="sustained violas: the middle voice")
add("str_violas_pizz", "Violas Pizzicato", "bowed_strings", ["strings", "violas", "pizzicato"], sfz("viola_section/ViolaEnsPizz.sfz"), lic=V, why="plucked violas")
add("str_cellos", "Cello Section", "bowed_strings", ["strings", "cellos", "ensemble"], sfz("cello_section/CelloEnsSusVib.sfz"), lic=V, why="sustained cellos")
add("str_cellos_pizz", "Cellos Pizzicato", "bowed_strings", ["strings", "cellos", "pizzicato"], sfz("cello_section/CelloEnsPizz.sfz"), lic=V, why="plucked cellos")
add("str_cellos_trem", "Cellos Tremolo", "bowed_strings", ["strings", "cellos", "tremolo"], sfz("cello_section/CelloEnsTrem.sfz"), lic=V, why="low tremolo for suspense")
add("str_contrabass", "Contrabass", "bowed_strings", ["strings", "double bass", "bowed"], sfz("contrabass/ContrabassSusVB.sfz"), lic=V, why="bowed foundation of the section")
add("str_solo_violin", "Solo Violin", "bowed_strings", ["strings", "violin", "solo", "expressive"], sfz("solo_violin/SViolinVib.sfz"), lic=V, why="a single player, not a section")
add("str_solo_violin_pizz", "Solo Violin Pizzicato", "bowed_strings", ["strings", "violin", "solo", "pizzicato"], sfz("solo_violin/SViolinPizz.sfz"), lic=V, why="single plucked violin")
add("str_synth_strings", "Synth Strings", "bowed_strings", ["strings", "synth", "70s", "disco"], sfz("strings/SynthStrings1 20200528.sfz"),
    why="honest synthesised string machine, labelled as synth")

# 8 BRASS ------------------------------------------------------------------
add("br_trumpet", "Trumpet", "brass", ["brass", "trumpet", "solo"], sfz("trumpet/TrumpetSus.sfz"), lic=V, why="sustained trumpet")
add("br_trumpet_stac", "Trumpet Staccato", "brass", ["brass", "trumpet", "short", "stabs"], sfz("trumpet/TrumpetStac.sfz"), lic=V, why="short-note recording for stabs and fanfares")
add("br_trumpet_mute", "Muted Trumpet", "brass", ["brass", "trumpet", "mute", "jazz"], sfz("trumpet/TrumpetStraightMuteSus.sfz"), lic=V, why="straight-mute recording: nasal, distant")
add("br_horn", "French Horn", "brass", ["brass", "horn", "orchestral", "warm"], sfz("french_horn/FHornSus.sfz"), lic=V, why="six velocity layers of warm horn")
add("br_horn_stac", "French Horn Staccato", "brass", ["brass", "horn", "short"], sfz("french_horn/FHornStac.sfz"), lic=V, why="short horn recording")
add("br_trombone", "Trombone", "brass", ["brass", "trombone"], sfz("trombone/TromboneSus.sfz"), lic=V, why="sustained trombone")
add("br_trombone_stac", "Trombone Staccato", "brass", ["brass", "trombone", "short"], sfz("trombone/TromboneStac.sfz"), lic=V, why="short trombone")
add("br_tuba", "Tuba", "brass", ["brass", "tuba", "low"], sfz("tuba/TubaSus.sfz"), lic=V, why="the brass bass")
add("br_synth_brass", "Synth Brass", "brass", ["brass", "synth", "80s"], sfz("brass/SynthBrass2 20240610.sfz"),
    why="multi-sampled synth brass, labelled as synth")
add("br_saw_brass", "Saw Brass", "brass", ["brass", "synth", "saw", "stabs"], synth(SAW, 0.06, 0.25, 0.75, 0.25),
    [EQ(-1.0, -2.0), CHORUS(0.5, 3.0, 0.3)], lic="tocco_synth", why="slow-swell saw stab, existing 'Saw Brass' preset refined")

# 9 WINDS ------------------------------------------------------------------
add("wn_flute", "Flute", "winds", ["winds", "flute", "solo"], sfz("flute/FluteSusVib.sfz"), lic=V, why="sustained vibrato flute")
add("wn_flute_stac", "Flute Staccato", "winds", ["winds", "flute", "short"], sfz("flute/FluteStac.sfz"), lic=V, why="six-layer short flute")
add("wn_piccolo", "Piccolo", "winds", ["winds", "piccolo", "high"], sfz("piccolo/PiccoloSus.sfz"), lic=V, why="the top of the orchestra")
add("wn_oboe", "Oboe", "winds", ["winds", "oboe", "double reed"], sfz("oboe/OboeSusVib.sfz"), lic=V, why="reedy, plaintive solo voice")
add("wn_clarinet", "Clarinet", "winds", ["winds", "clarinet", "single reed"], sfz("clarinet/ClarinetSus.sfz"), lic=V, why="sustained clarinet")
add("wn_clarinet_stac", "Clarinet Staccato", "winds", ["winds", "clarinet", "short"], sfz("clarinet/ClarinetStac.sfz"), lic=V, why="four-layer short clarinet")
add("wn_bassoon", "Bassoon", "winds", ["winds", "bassoon", "low", "double reed"], sfz("bassoon/BassoonSus.sfz"), lic=V, why="the woodwind bass")
add("wn_recorder", "Recorder", "winds", ["winds", "recorder", "baroque", "folk"], sfz("recorder/Recorder-20201205.sfz"), why="34-region recorder")
add("wn_recorder_soft", "Soft Recorder", "winds", ["winds", "recorder", "soft"], sfz("recorder/RecorderN1-20201205.sfz"), why="FreePats' N1 recording set")
add("wn_recorder_breathy", "Breathy Recorder", "winds", ["winds", "recorder", "breathy"], sfz("recorder/RecorderN2-20201205.sfz"), why="FreePats' N2 recording set")
add("wn_ocarina", "Ocarina", "winds", ["winds", "ocarina", "folk", "game"], sfz("ocarina/Ocarina 20241002.sfz"), why="pure, hollow vessel flute")
add("wn_tenor_sax", "Tenor Saxophone", "winds", ["winds", "saxophone", "jazz", "rnb"], {"kind": "sfz", "sfz_path": "assets/sounds/tenor_sax/TenorSaxophone-20200717.sfz"},
    lic="freepats_batch2", why="the most-requested pop/jazz wind; F47 found it in the FreePats catalogue")

# 10 TUNED PERCUSSION ------------------------------------------------------
add("tp_marimba", "Marimba", "tuned_percussion", ["mallets", "marimba", "wood"], sfz("marimba/Marimba.sfz"), lic=V, why="warm wooden bars")
add("tp_xylophone", "Xylophone", "tuned_percussion", ["mallets", "xylophone", "bright"], sfz("xylophone/Xylophone-MediumMallets-20200706.sfz"), why="hard, bright wooden bars")
add("tp_glockenspiel", "Glockenspiel", "tuned_percussion", ["mallets", "glockenspiel", "metal", "bells"], sfz("glockenspiel/Glockenspiel.sfz"), lic=V, why="steel bars, music-box sparkle")
add("tp_tubular_bells", "Tubular Bells", "tuned_percussion", ["bells", "chimes", "orchestral"], sfz("tubular_bells/TubularBells small 20241130.sfz"), why="long-ringing chimes")
add("tp_timpani", "Timpani", "tuned_percussion", ["drums", "timpani", "orchestral"], sfz("timpani/Timpani 20240809.sfz"), why="tuned kettle drums with alternating takes")
add("tp_hang", "Hang Drum", "tuned_percussion", ["handpan", "hang", "ambient", "world"], sfz("hang/Hang-D-minor 20220330.sfz"),
    why="D-minor handpan; its range is that one scale and the label says so")
add("tp_marimba_ambient", "Ambient Marimba", "tuned_percussion", ["mallets", "marimba", "ambient", "echo"], sfz("marimba/Marimba.sfz"),
    [DELAY(375, 0.35, 0.25), VERB(0.7, 0.3)], lic=V, why="echoing mallet texture for intros and beds")

# 11 SYNTH LEADS -----------------------------------------------------------
add("ld_synth_lead", "Analog Lead", "synth_lead", ["synth", "lead", "multisampled"], sfz("synth_lead/SynthBassLead 20200522.sfz"),
    [DELAY(320, 0.25, 0.15)], why="multi-sampled analogue-style lead")
add("ld_saw", "Saw Lead", "synth_lead", ["synth", "lead", "saw", "edm"], synth(SAW, 0.01, 0.2, 0.8, 0.25),
    [CHORUS(0.3, 4.0, 0.35), DELAY(300, 0.3, 0.2)], lic="tocco_synth", why="wide detuned-feeling saw for EDM toplines")
add("ld_square", "Square Lead", "synth_lead", ["synth", "lead", "square", "retro"], synth(SQUARE, 0.005, 0.15, 0.7, 0.15),
    [DELAY(250, 0.2, 0.15)], lic="tocco_synth", why="hollow retro lead")
add("ld_chip", "Chiptune Lead", "synth_lead", ["synth", "lead", "8-bit", "game"], synth(SQUARE, 0.001, 0.05, 0.9, 0.02), lic="tocco_synth",
    why="dry, instant 8-bit square: game music")
add("ld_sine_whistle", "Whistle Lead", "synth_lead", ["synth", "lead", "sine", "soft"], synth(SINE, 0.04, 0.2, 0.85, 0.3),
    [VERB(0.5, 0.25)], lic="tocco_synth", why="pure, soft whistle-like melody voice")
add("ld_triangle_flute", "Soft Triangle Lead", "synth_lead", ["synth", "lead", "triangle", "mellow"], synth(TRI, 0.02, 0.2, 0.8, 0.25),
    [CHORUS(0.4, 2.0, 0.25)], lic="tocco_synth", why="mellow, flute-like synth melody")
add("ld_pluck", "Synth Pluck", "synth_lead", ["synth", "pluck", "short", "edm"], synth(SAW, 0.001, 0.12, 0.0, 0.1),
    [DELAY(375, 0.4, 0.25), VERB(0.5, 0.2)], lic="tocco_synth", why="short plucked arpeggio voice with rhythmic echo")
add("ld_driven", "Driven Lead", "synth_lead", ["synth", "lead", "distorted", "rock"], synth(SAW, 0.005, 0.2, 0.85, 0.2),
    [SAT(6.0, 1.5, 0.8), EQ(-1.0, 2.0)], lic="tocco_synth", why="distorted, aggressive solo synth")
add("ld_batch2_lead", "Sampled Square Lead", "synth_lead", ["synth", "lead", "square", "multisampled"], {"kind": "sfz", "sfz_path": "assets/sounds/synth_lead_square/SynthSquare 20200512.sfz"},
    lic="freepats_batch2", why="a second multi-sampled lead source so the family is not one recording plus oscillators")

# 12 SYNTH PADS / TEXTURES -------------------------------------------------
add("pd_choir", "Choir Pad", "synth_pad", ["synth", "pad", "choir", "vocal"], sfz("synth_pad/SynthPadChoir 20200516.sfz"), why="multi-sampled synth choir")
add("pd_choir_space", "Space Choir", "synth_pad", ["synth", "pad", "choir", "ambient"], sfz("synth_pad/SynthPadChoir 20200516.sfz"),
    [VERB(0.95, 0.45, 0.3), WIDE(1.6)], why="vast ambient choir wash")
add("pd_soft", "Soft Pad", "synth_pad", ["synth", "pad", "soft", "warm"], synth(TRI, 0.8, 0.5, 0.9, 1.0),
    [CHORUS(0.3, 5.0, 0.4), VERB(0.7, 0.3)], lic="tocco_synth", why="slow-swelling warm bed")
add("pd_bright", "Bright Pad", "synth_pad", ["synth", "pad", "bright", "pop"], synth(SAW, 0.5, 0.6, 0.85, 0.9),
    [CHORUS(0.4, 6.0, 0.5), EQ(-2.0, 2.0), VERB(0.7, 0.3)], lic="tocco_synth", why="shimmering saw pad for pop choruses")
add("pd_string_machine", "String Machine Pad", "synth_pad", ["synth", "pad", "strings", "70s"], sfz("strings/SynthStrings1 20200528.sfz"),
    [CHORUS(0.5, 6.0, 0.5), VERB(0.6, 0.3)], why="ensemble-chorus string machine used as a pad")
add("pd_dark_drone", "Dark Drone", "synth_pad", ["synth", "texture", "drone", "film"], synth(SAW, 1.5, 1.0, 1.0, 2.0),
    [EQ(3.0, -12.0), MODDLY(20.0, 0.15, 6.0, 0.4, 0.5), VERB(0.9, 0.4)], lic="tocco_synth", why="low, slowly moving drone for film and tension")
add("pd_glass", "Glass Texture", "synth_pad", ["synth", "texture", "bell", "ambient"], synth(SINE, 0.01, 1.2, 0.2, 1.8),
    [DELAY(450, 0.5, 0.3), VERB(0.9, 0.4)], lic="tocco_synth", why="bell-like echoing texture")
add("pd_batch2_pad", "Sweep Pad", "synth_pad", ["synth", "pad", "sweep", "warm", "multisampled"], {"kind": "sfz", "sfz_path": "assets/sounds/synth_pad_sweep/SweepPad 20190813.sfz"},
    lic="freepats_batch2", why="second multi-sampled pad source")

# RETIRED -------------------------------------------------------------------
RETIRED = [dict(id="organ_church_stub", source=sfz("organ/ChurchOrgan.sfz"),
                reason="The one-sample synthesised placeholder (THIRD-PARTY-NOTICES 7.1.1). The recorded VSCO pipe organs replace it; Spec: 'no placeholder sounds labelled finished'. Old songs that name this file must still open and play it (no silent substitution); it just leaves the shelf.")]


def velocity_layers(text):
    """How many loudness layers the file records. A layer's floor is its lovel; a group
    that only says hivel= starts at the bottom (SFZ default lovel=1), so it counts as
    floor 1. Counting lovel= alone under-counted the FSBS guitars as one layer."""
    floors = {max(1, int(v)) for v in re.findall(r'lovel=(\d+)', text)}
    if re.search(r'hivel=\d+', text):
        floors.add(1)
    return max(1, len(floors))


def measured_ranges():
    """lokey/hikey/key and velocity layers per .sfz, read from disk."""
    names = {'c': 0, 'd': 2, 'e': 4, 'f': 5, 'g': 7, 'a': 9, 'b': 11}
    def key(v):
        v = v.strip().lower()
        if re.fullmatch(r'-?\d+', v): return int(v)
        m = re.fullmatch(r'([a-g])(#|b)?(-?\d+)', v)
        if not m: return None
        return names[m[1]] + (1 if m[2] == '#' else -1 if m[2] == 'b' else 0) + 12 * (int(m[3]) + 1)
    out = {}
    for f in glob.glob(os.path.join(REPO, "assets", "sounds", "*", "*.sfz")):
        text = re.sub(r'//.*', '', open(f, errors='ignore').read())
        keys = [k for name, v in re.findall(r'\b(lokey|hikey|key)=(\S+)', text) if (k := key(v)) is not None]
        rel = os.path.relpath(f, REPO).replace("\\", "/")
        out[rel] = dict(range=[min(keys), max(keys)] if keys else None,
                        velocity_layers=velocity_layers(text),
                        looped='loop_mode' in text or 'loop_start' in text,
                        release_samples='trigger=release' in text,
                        regions=text.count('<region>'))
    return out


def main():
    ranges = measured_ranges()
    for p in P:
        src = p["source"]
        if src["kind"] == "sfz":
            m = ranges.get(src["sfz_path"])
            p["dependencies"] = [src["sfz_path"]] + (["(every sample the .sfz names -- listed by SfzDependencies at build time)"] if m else [])
            if m:
                p["range"] = m["range"]
                p["velocity"] = (f"{m['velocity_layers']} recorded velocity layers" if m["velocity_layers"] > 1
                                 else "one recorded layer; player scales level by velocity (0.4 + 0.6 v)")
                p["sustain"] = ("looped: holds while the key is down" if m["looped"]
                                else "unlooped recording: a note held past the recording's length ends (VSCO takes measured ~11 s)")
                if m["release_samples"]: p["sustain"] += "; plays recorded key-release sounds"
            else:
                p["range"] = None; p["velocity"] = p["sustain"] = "unknown until imported"
        else:
            p["dependencies"] = []
            p["range"] = [24, 108]
            p["velocity"] = "synthesised; level scales with velocity (0.4 + 0.6 v)"
            p["sustain"] = ("held at sustain level until release" if src["sustain"] > 0
                            else "decays to silence while held (sustain 0): a pluck")
        p["loudness"] = {"policy": LOUDNESS, "insertion_trim_db": None}
    attach_measurements(P)
    fam_counts = {f: sum(1 for p in P if p["family"] == f) for f in FAMILIES}
    installed = sum(1 for p in P if p["status"] == "installed")
    doc = dict(
        schema="tocco.f64.shelf_catalogue/1",
        generated_by="tools/f64_content/build_shelf_catalogue.py",
        note="PLANNED catalogue (stage 1 design). Not a claim that any row plays: see status, and the corpus report once built.",
        totals=dict(planned=len(P), installed_source=installed,
                    needs_batch2=sum(1 for p in P if p["status"] == "needs-batch2"),
                    missing=[p["name"] for p in P if p["status"] == "missing"], per_family=fam_counts),
        patches=P, retired=RETIRED)
    # Written beside, then swapped in, so a crash never leaves a half-written catalogue.
    with open(OUT + ".tmp", "w", newline="\n") as fh:
        json.dump(doc, fh, indent=2); fh.write("\n")
    os.replace(OUT + ".tmp", OUT)
    print(json.dumps(doc["totals"], indent=2))


if __name__ == "__main__":
    main()
