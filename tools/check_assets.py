#!/usr/bin/env python3
"""
check_assets.py -- Mechanical asset gate for Tocco.

F26 sitting 3 built it. R23 sitting 3 added the provenance schema. F31c sitting 1
replaced the part that listened.

WHAT CHANGED IN F31c, AND WHY
-----------------------------
This file used to estimate spectral flatness from the zero-crossing rate:

    zcr = crossings / len(samples)
    flatness_est = min(1.0, zcr * 2.0)          # deleted

For a pure tone of frequency f at sample rate sr that is 4f/sr -- a linear
function of pitch and of nothing else -- and the production threshold of 0.01
solves to f = 110.25 Hz. Measured against the shipped analyser: 80 Hz flagged,
110 Hz flagged, 120 Hz passed, 440 Hz passed. The gate could see round 26's
110 Hz sine and no other synthesised file in existence. Then it printed
"Real asset count: 128", a claim the code could not make.

Worse, it disagreed with itself: production refused below 0.01 and the self-test
required above 0.05, same units, same file. Now every number this gate compares
against lives in assets/loop_detector_thresholds.json and nowhere else, and the
measuring is done by tools/loop_analysis.py, which computes flatness from an FFT
and five other quantities beside it.

WHAT THIS GATE REFUSES
----------------------
  1. A provenance record that breaks its schema -- unchanged from R23.
  2. An audio file the detector cannot classify: unreadable, too short to window,
     or silent. The old analyser returned (-120.0, 0.0, True) for anything it
     could not unpack and a flatness of 0.0 would have been flagged only by the
     accident of falling through the same branch.
  3. A file whose provenance credits a PERSON with performing it and which the
     detector measures as synthesised. That is the exact defect three rounds
     shipped, stated as a rule a machine can apply.
  4. assets/templates/ holding anything that is not JSON, and an SFZ sound set
     missing from THIRD-PARTY-NOTICES.txt -- both unchanged.

It does NOT refuse a file that measures as synthesised and says so in its
provenance. Tocco is allowed to ship generated audio. It is not allowed to
call it a recording.

USAGE
-----
    python tools/check_assets.py
    python tools/check_assets.py --self-test            # detector vs the corpus
    python tools/check_assets.py --check-audio FILE     # one file, exit 0/1
    python tools/check_assets.py --check-pack DIR      # one pack fixture, exit 0/1
"""

import json
import os
import re
import sys

TOOLS_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.dirname(TOOLS_DIR)
if TOOLS_DIR not in sys.path:
    sys.path.insert(0, TOOLS_DIR)

import loop_analysis  # noqa: E402  (path is set immediately above)

CORPUS_DIR = os.path.join(REPO_ROOT, "tests", "fixtures", "loop_corpus")

# --- Provenance schema (R23 sitting 3, rule 6) --------------------------------

# The generator kinds a provenance entry may claim. "human" means a person
# performed or recorded the audio; "tool" means a program in this repository
# made it; "model" means a generative model produced it.
GENERATOR_KINDS = ("human", "tool", "model")

# Fields that credit a PERSON. On a file that says it was generated, any of
# these is a false human claim -- which is exactly what shipped before R23:
# 128 synthesised loops crediting "Sowily's Tocco Live Session Recordings",
# author "Sowily".
HUMAN_CLAIM_FIELDS = ("author", "performer", "performed_by", "recorded_by", "artist")

# Present on every entry, whatever made the file.
REQUIRED_ENTRY_FIELDS = ("generator", "license", "source", "url", "date_retrieved")

# The licence families that belong to somebody else. A file claiming one of these
# is claiming to have come from outside this repository, and has to say where from.
THIRD_PARTY_LICENCE_MARKERS = ("CC0", "CC BY", "CC-BY", "CREATIVE COMMONS", "GPL",
                               "MIT", "APACHE", "BSD", "PUBLIC DOMAIN")


def validate_provenance(prov_json):
    """Returns a list of human-readable schema problems; empty means valid.

    Why a schema and not a spot check: the false credit was uniform across all
    128 entries, so any check that sampled would have passed it, and any check
    that only looked for the specific string "Sowily" would pass the next wrong
    name. This asks what the record CLAIMS, not what it says.
    """
    problems = []
    for field in HUMAN_CLAIM_FIELDS:
        if prov_json.get(field):
            problems.append(f"top level claims a person in '{field}': {prov_json[field]!r}")

    loops = prov_json.get("loops")
    if not isinstance(loops, dict) or not loops:
        problems.append("no 'loops' object, or it is empty")
        return problems

    for name, entry in loops.items():
        if not isinstance(entry, dict):
            problems.append(f"{name}: entry is not an object")
            continue
        for field in REQUIRED_ENTRY_FIELDS:
            if not entry.get(field):
                problems.append(f"{name}: missing or empty '{field}'")
        kind = entry.get("generator")
        if kind not in GENERATOR_KINDS:
            problems.append(f"{name}: generator {kind!r} is not one of {GENERATOR_KINDS}")
            continue
        if kind == "human":
            continue
        if not entry.get("tool"):
            problems.append(f"{name}: generator is {kind!r} but names no 'tool'")
        if not entry.get("generated"):
            problems.append(f"{name}: generator is {kind!r} but 'generated' is not true")
        for field in HUMAN_CLAIM_FIELDS:
            if entry.get(field):
                problems.append(f"{name}: generated file credits a person in '{field}': {entry[field]!r}")
    return problems


def validate_licence_claims(prov_json):
    """The other half of a provenance record: does the licence match the source?

    R23 required a licence field. It did not require the licence to be one anybody
    could act on, so 128 files generated in this repository carried "CC0 1.0
    Universal" beside a source that named the generator, and nothing objected. The
    three rules here are the F31c spec's, stated so a machine can apply them:

      1. A file that credits a PERSON has to name them. The forbidden direction --
         a person credited on a generated file -- has been checked since R23; this
         is the same rule the other way round, and it is the one that was missing
         when a generated pack was described as performances by a named author.
      2. A file that credits a person must not also claim a tool made it.
      3. A file claiming somebody else's licence must give an absolute URL saying
         where it came from. A licence with no upstream is a licence nobody can
         check.
    """
    problems = []
    for name, entry in (prov_json.get("loops") or {}).items():
        if not isinstance(entry, dict):
            continue
        kind = entry.get("generator")
        licence = str(entry.get("license") or "")
        url = str(entry.get("url") or "")

        if kind == "human":
            if not any(entry.get(field) for field in HUMAN_CLAIM_FIELDS):
                problems.append(f"{name}: generator is 'human' but no field names the person "
                                f"(one of {', '.join(HUMAN_CLAIM_FIELDS)})")
            if entry.get("tool"):
                problems.append(f"{name}: credits a person AND claims a tool made it: "
                                f"{entry['tool']!r}")

        third_party = any(marker in licence.upper() for marker in THIRD_PARTY_LICENCE_MARKERS)
        if third_party and not url.lower().startswith(("http://", "https://")):
            problems.append(f"{name}: claims licence {licence!r} but its 'url' is {url!r}, "
                            "which is not somewhere the claim can be checked")
    return problems


def validate_pack_labels(index_json, prov_json, verdicts):
    """The index, the record and the audio have to agree about what is real.

    A `placeholder` is a loop the pack admits is not a recording. The flag is worth
    nothing on its own -- it was `false` on 128 synthesised files for three rounds --
    so it is held against the other two sources here:

      * a loop the pack does NOT call a placeholder is either a credited recording
        or an explicitly labelled sample-based arrangement with hash-addressed
        source lineage;
      * a loop the pack DOES call a placeholder must not credit a person.

    Neither the flag nor the record can be flipped on its own to make a file look
    like a recording, which is the whole point of there being two of them.
    """
    problems = []
    loops = prov_json.get("loops") or {}
    for row in (index_json.get("loops") or []):
        if not isinstance(row, dict):
            continue
        name = row.get("filename")
        if not name:
            problems.append("an index row has no 'filename'")
            continue
        entry = loops.get(name) or {}
        kind = entry.get("generator")
        content_class = entry.get("content_class")
        placeholder = bool(row.get("placeholder"))
        verdict = verdicts.get(name)

        if placeholder:
            if kind == "human":
                problems.append(f"{name}: labelled a placeholder, but its provenance credits "
                                "a person with performing it")
            if content_class == "sample_based_arrangement":
                problems.append(f"{name}: labelled a placeholder, but its provenance calls it "
                                "a sample-based arrangement")
            continue

        if content_class == "sample_based_arrangement":
            source_files = entry.get("source_files")
            if kind != "tool" or entry.get("synthesised") is not False:
                problems.append(f"{name}: a sample-based arrangement must say generator 'tool' "
                                "and synthesised false")
            if not isinstance(source_files, list) or not source_files:
                problems.append(f"{name}: a sample-based arrangement has no source_files lineage")
            else:
                for source in source_files:
                    path = source.get("path") if isinstance(source, dict) else None
                    digest = source.get("sha256") if isinstance(source, dict) else None
                    if not path or not isinstance(digest, str) or not re.fullmatch(r"[0-9a-f]{64}", digest):
                        problems.append(f"{name}: a source_files entry needs a path and lowercase "
                                        "SHA-256 digest")
                        break
            # Spectral heuristics distinguish some fixture waveforms from played
            # recordings; they do not decide whether an arrangement of traceable
            # acoustic samples is musically useful. F52 deliberately measures but
            # does not auto-label timbre quality.
            continue

        if kind != "human":
            problems.append(f"{name}: the pack presents it as real audio, but its provenance "
                            f"says a {kind!r} made it")
        if verdict is not None and verdict != loop_analysis.PLAYED:
            problems.append(f"{name}: the pack presents it as real audio, but it measures as "
                            f"{verdict}")
    return problems


def validate_unpitched_parts_hold_pitch(index_json):
    """Refuse a keyless drum or percussion loop that would follow a transposition.

    The song's transposition track re-pitches every region that is not
    fixed_pitch. A drum loop without the flag therefore changes its kit sound
    when the song moves key -- 36 shipped loops did exactly that until
    2026-10-31.
    """
    problems = []
    for row in (index_json.get("loops") or []):
        if not isinstance(row, dict):
            continue
        if row.get("instrument") in ("Drums", "Percussion") and not row.get("key") \
                and row.get("fixed_pitch") is not True:
            problems.append(f"{row.get('filename')}: an unpitched {row.get('instrument')} loop "
                            "must say fixed_pitch true, or a song transposition re-pitches it")
    return problems


# --- The listening half -------------------------------------------------------


def describe(result):
    """One line of measured numbers, so a refusal can be read and disputed."""
    metrics = result.metrics
    if not metrics or result.verdict == loop_analysis.UNCLASSIFIABLE:
        return result.reason
    return (f"prominence {metrics['harmonic_prominence_db']:.1f} dB, "
            f"inharmonicity {metrics['inharmonicity_cents']:.2f} cents, "
            f"flatness {metrics['spectral_flatness']:.2e}, "
            f"attack {metrics['attack_ms']:.2f} ms, "
            f"roll-off {metrics['high_band_rolloff_db']:.1f} dB")


def run_self_test():
    """The detector against the labelled corpus, not against its own arithmetic.

    The self-test this replaces synthesised a 440 Hz sine and asserted the
    analyser scored it under 0.05 -- but the analyser's score was 4f/sr by
    construction, so the assertion was arithmetic and could not fail. This one
    can: every file in tests/fixtures/loop_corpus was labelled from what it IS
    when it was put there, and any disagreement is named and exits 1.
    """
    if not os.path.isdir(CORPUS_DIR):
        print(f"[check_assets] FAILED: the detector corpus is missing: {CORPUS_DIR}")
        print("  Rebuild it with: python tests/fixtures/build_loop_corpus.py")
        return 1

    wrong, rows = loop_analysis.score_corpus(CORPUS_DIR)
    for row in rows:
        if not row["correct"]:
            print(f"  - {row['file']}: labelled {row['expected']}, "
                  f"detector says {row['verdict']} ({row['reason'] or 'no reason given'})")
    if wrong:
        print(f"[check_assets] SELF-TEST FAILED: {wrong} of {len(rows)} corpus files "
              f"classified wrongly.")
        return 1
    print(f"[check_assets] SELF-TEST PASSED: {len(rows)} corpus files, "
          f"every one classified as labelled.")
    return 0


def run_audio_fixture():
    """--check-audio FILE: the real detector over one file. Exit 0 played, 1 not.

    R24 sitting 1 added this so the gate could be SEEN to refuse something. It
    used to apply a pitch-derived number; it now applies the same detector and
    the same thresholds the whole-tree run applies.
    """
    path = sys.argv[sys.argv.index("--check-audio") + 1]
    result = loop_analysis.analyse(path)
    if result.verdict == loop_analysis.PLAYED:
        print(f"[fixture] ACCEPTED: measures as played -- {describe(result)}")
        return 0
    print(f"[fixture] REFUSED: measures as {result.verdict} -- {describe(result)}")
    return 1


def run_pack_fixture():
    """--check-pack DIR: the label and licence rules over one pack on disk.

    Rule 27: a gate this project has only ever seen say yes is not evidence. The
    fixtures under tests/fixtures/loop_pack/ are real folders holding a real
    loops_index.json and a real PROVENANCE.json, read by the real validators
    through this entry point. Audio is optional; a fixture that ships a .wav gets
    it measured, so the "presented as real but measures as synthesised" rule can
    be exercised too.
    """
    directory = sys.argv[sys.argv.index("--check-pack") + 1]

    def load(name):
        path = os.path.join(directory, name)
        if not os.path.exists(path):
            return {}
        with open(path, "r", encoding="utf-8") as handle:
            return json.load(handle)

    try:
        index_json = load("loops_index.json")
        prov_json = load("PROVENANCE.json")
    except Exception as exc:
        print(f"[pack] REFUSED: cannot read the pack: {exc}")
        return 1

    verdicts = {}
    for name in sorted(os.listdir(directory)):
        if name.lower().endswith(".wav"):
            verdicts[name] = loop_analysis.analyse(os.path.join(directory, name)).verdict

    problems = (validate_provenance(prov_json) if prov_json else [])
    problems += validate_licence_claims(prov_json)
    problems += validate_pack_labels(index_json, prov_json, verdicts)

    if problems:
        print(f"[pack] REFUSED: {len(problems)} problem(s):")
        for problem in problems:
            print(f"  - {problem}")
        return 1
    print(f"[pack] ACCEPTED: {len(index_json.get('loops') or [])} loop(s); the index, the "
          f"provenance and {len(verdicts)} measured file(s) agree.")
    return 0


# --- The whole-tree run -------------------------------------------------------


def check_templates(repo_root):
    templates_dir = os.path.join(repo_root, "assets", "templates")
    if not os.path.exists(templates_dir):
        return []
    offenders = []
    for root, dirs, files in os.walk(templates_dir):
        for name in files:
            if not name.lower().endswith(".json"):
                offenders.append(os.path.relpath(os.path.join(root, name), templates_dir))
        for name in dirs:
            offenders.append(os.path.relpath(os.path.join(root, name), templates_dir) + "/")
    return offenders


def collect_audio(repo_root):
    audio_files = []
    for directory in (os.path.join(repo_root, "assets", "loops"),
                      os.path.join(repo_root, "assets", "samples")):
        if not os.path.exists(directory):
            continue
        for root, _, files in os.walk(directory):
            for name in files:
                if name.lower().endswith((".wav", ".aif", ".aiff", ".flac")):
                    audio_files.append(os.path.join(root, name))
    return sorted(audio_files)


def main():
    if "--self-test" in sys.argv:
        sys.exit(run_self_test())

    if "--check-audio" in sys.argv:
        sys.exit(run_audio_fixture())

    if "--check-pack" in sys.argv:
        sys.exit(run_pack_fixture())

    repo_root = REPO_ROOT

    offenders = check_templates(repo_root)
    if offenders:
        print(f"[check_assets] FAILED: assets/templates/ contains non-JSON content: {offenders}")
        sys.exit(1)

    audio_files = collect_audio(repo_root)
    if not audio_files:
        print("[check_assets] FAILED: No shipped loop/sample audio asset files found in "
              "assets/loops or assets/samples.")
        sys.exit(1)

    prov_path = os.path.join(repo_root, "assets", "PROVENANCE.json")
    if not os.path.exists(prov_path):
        print("[check_assets] FAILED: Missing assets/PROVENANCE.json")
        sys.exit(1)
    try:
        with open(prov_path, "r", encoding="utf-8") as handle:
            prov_json = json.load(handle)
    except Exception as exc:
        print(f"[check_assets] FAILED: Invalid assets/PROVENANCE.json: {exc}")
        sys.exit(1)

    schema_problems = validate_provenance(prov_json)
    if schema_problems:
        print(f"[check_assets] FAILED: assets/PROVENANCE.json breaks its schema "
              f"({len(schema_problems)} problem(s)):")
        for problem in schema_problems[:20]:
            print(f"  - {problem}")
        sys.exit(1)
    prov_loops = prov_json.get("loops", {})

    tp_path = os.path.join(repo_root, "THIRD-PARTY-NOTICES.txt")
    if not os.path.exists(tp_path):
        print("[check_assets] FAILED: Missing THIRD-PARTY-NOTICES.txt")
        sys.exit(1)
    with open(tp_path, "r", encoding="utf-8", errors="ignore") as handle:
        tp_content = handle.read()

    sounds_dir = os.path.join(repo_root, "assets", "sounds")
    if os.path.exists(sounds_dir):
        for root, _, files in os.walk(sounds_dir):
            for name in files:
                if name.lower().endswith(".sfz") and name not in tp_content:
                    print(f"[check_assets] FAILED: Sound set {name} is missing from "
                          "THIRD-PARTY-NOTICES.txt")
                    sys.exit(1)

    try:
        thresholds = loop_analysis.load_thresholds()
    except Exception as exc:
        print(f"[check_assets] FAILED: cannot read the detector thresholds: {exc}")
        sys.exit(1)

    index_path = os.path.join(repo_root, "assets", "loops", "loops_index.json")
    index_json = {}
    if os.path.exists(index_path):
        try:
            with open(index_path, "r", encoding="utf-8") as handle:
                index_json = json.load(handle)
        except Exception as exc:
            print(f"[check_assets] FAILED: Invalid assets/loops/loops_index.json: {exc}")
            sys.exit(1)

    licence_problems = validate_licence_claims(prov_json)
    if licence_problems:
        print(f"[check_assets] FAILED: {len(licence_problems)} licence claim(s) do not match "
              "their source:")
        for problem in licence_problems[:20]:
            print(f"  - {problem}")
        sys.exit(1)

    failures = []
    verdicts = {}
    played = synthesised = 0
    for file_path in audio_files:
        file_name = os.path.basename(file_path)
        in_loops = os.path.basename(os.path.dirname(file_path)) == "loops"
        entry = prov_loops.get(file_name)

        if in_loops and entry is None:
            failures.append((file_name, "Missing entry in assets/PROVENANCE.json"))
            continue

        result = loop_analysis.analyse(file_path, thresholds)
        if result.verdict == loop_analysis.UNCLASSIFIABLE:
            failures.append((file_name, f"The detector could not classify it: {result.reason}"))
            continue

        verdicts[file_name] = result.verdict
        if result.verdict == loop_analysis.PLAYED:
            played += 1
        else:
            synthesised += 1

        claims_a_person = entry is not None and entry.get("generator") == "human"
        if claims_a_person and result.verdict == loop_analysis.SYNTHESISED:
            failures.append((file_name,
                             "Provenance credits a person with performing it, but it "
                             f"measures as synthesised -- {describe(result)}"))

    label_problems = validate_pack_labels(index_json, prov_json, verdicts)
    label_problems += validate_unpitched_parts_hold_pitch(index_json)
    for problem in label_problems:
        failures.append(("assets/loops/loops_index.json", problem))

    if failures:
        print(f"[check_assets] FAILED: {len(failures)} asset(s) refused:")
        for name, reason in failures:
            print(f"  - {name}: {reason}")
        sys.exit(1)

    placeholders = sum(1 for row in (index_json.get("loops") or [])
                       if isinstance(row, dict) and row.get("placeholder"))
    print(f"[check_assets] SUCCESS: {len(audio_files)} asset(s) checked. "
          f"{played} measure as played, {synthesised} as synthesised. "
          f"{placeholders} loop(s) are labelled placeholders; every other loop is either "
          f"a credited recording or a traceable sample-based arrangement.")
    sys.exit(0)


if __name__ == "__main__":
    main()
