#!/usr/bin/env python3
"""
F64 stage 1 item 2 -- write assets/presets/ from shelf_catalogue.json.

How it fits together: build_shelf_catalogue.py is the ONE source of truth for the
shelf (101 planned patches). This script turns each installed row into the preset
file Tocco's instrument menu reads. Tocco's SetTrackInstrumentCommand applies the
row's "inserts" and marks them as the patch's own (F64 stage 2), so a variant such
as Bright Grand really is the grand piano plus its EQ and compression.

Rules, each one a mistake it prevents:
  * A row that is the SAME plain sound as a preset already shipped (same .sfz, no
    effects; or a synth row with the same name) does not get a second file -- that
    would put two identical items in the menu. The existing file is kept as it is;
    only its menu group ("category"), "family" and "tags" are added if missing.
  * A generated file is never written over a hand-made one: every file this script
    writes carries "generated_by", and a file at that path without it is refused.
  * Two menu items may never share a name (the menu and the agent find presets by
    name, so the second would be unreachable). Checked across generated AND existing.
  * Rows whose source is missing (status != "installed") are skipped and listed.
  * Loudness trims come from patch_trims.json (apply_corpus_trims.py), so a re-run keeps them.

Side effects: writes assets/presets/<row id>.json, may add fields to existing
presets, writes tools/f64_content/shelf_presets_report.json. Exit 1 on any refusal,
before anything is written.
"""
import glob
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
PRESETS = os.path.join(REPO, "assets", "presets")
CATALOGUE = os.path.join(HERE, "shelf_catalogue.json")
REPORT = os.path.join(HERE, "shelf_presets_report.json")
GENERATOR = "tools/f64_content/generate_shelf_presets.py"

# The menu groups presets by "category". These reuse the words the shipped sound
# files already use ("Electric Piano", "Strings", "Wind", "Brass"...), so a family
# and the loose sound banks that remain land under the same heading.
MENU_GROUP = {
    "piano": "Acoustic Piano", "electric_piano": "Electric Piano", "organ": "Organ",
    "plucked_strings": "Plucked Strings", "electric_guitar": "Electric Guitar", "bass": "Bass",
    "bowed_strings": "Strings", "brass": "Brass", "winds": "Wind",
    "tuned_percussion": "Percussion", "synth_lead": "Synth Lead", "synth_pad": "Synth Pad",
}


def write_json(path, doc):
    """Write beside, then swap in, so an error never leaves a half-written preset."""
    with open(path + ".tmp", "w", encoding="utf-8", newline="\n") as fh:
        json.dump(doc, fh, indent=4)
        fh.write("\n")
    os.replace(path + ".tmp", path)


def load_existing():
    """Every preset file on disk: {file stem: parsed JSON}."""
    out = {}
    for path in sorted(glob.glob(os.path.join(PRESETS, "*.json"))):
        with open(path, encoding="utf-8") as fh:
            out[os.path.splitext(os.path.basename(path))[0]] = json.load(fh)
    return out


def same_plain_sound(row, preset):
    """True when an existing preset already IS this row: same sound, no effects."""
    if row["inserts"] or preset.get("generated_by") == GENERATOR:
        return False
    src = row["source"]
    if src["kind"] == "sfz":
        return preset.get("sfz_path", preset.get("sfzPath")) == src["sfz_path"]
    return preset.get("type") == "synth" and preset.get("name", "").lower() == row["name"].lower()


def same_name(row, existing):
    """The stem of the existing preset file whose menu name is this row's name, or None."""
    return next((stem for stem, p in existing.items()
                 if p.get("name", stem).lower() == row["name"].lower()), None)


def prior_upgrades():
    """{file: settings before the first upgrade}, carried from the last report so a
    re-run never loses the record of what a hand-made preset used to be."""
    if not os.path.exists(REPORT):
        return {}
    with open(REPORT, encoding="utf-8") as fh:
        rows = json.load(fh).get("rows", [])
    return {r["file"]: r["previous"] for r in rows if "previous" in r}


def measured_trims():
    """{preset stem: insertion_trim_db} from apply_corpus_trims.py's record, or {} before
    the first corpus run. Read here so re-running this generator never drops a trim."""
    path = os.path.join(HERE, "patch_trims.json")
    if not os.path.exists(path):
        return {}
    with open(path, encoding="utf-8") as fh:
        return {stem: p["insertion_trim_db"] for stem, p in json.load(fh)["patches"].items()}


def preset_for(row):
    """The preset document for one catalogue row."""
    src = row["source"]
    doc = {"name": row["name"], "generated_by": GENERATOR, "schema": "tocco.patch/1",
           "category": MENU_GROUP[row["family"]], "family": row["family"], "tags": row["tags"]}
    if src["kind"] == "sfz":
        doc.update(type="sfz", sfz_path=src["sfz_path"])
    else:
        doc.update(type="synth", wave_shape=src["wave_shape"], attack=src["attack"],
                   decay=src["decay"], sustain=src["sustain"], release=src["release"])
    if row["inserts"]:
        doc["inserts"] = row["inserts"]
    return doc


def plan(rows, existing):
    """Decide every write before doing any. Returns (writes, report, refusals)."""
    writes, report, refusals = {}, [], []
    prior = prior_upgrades()
    for row in rows:
        if row["status"] != "installed":
            report.append({"id": row["id"], "name": row["name"], "action": "skipped", "why": row["status"]})
            continue
        match = next((stem for stem, p in existing.items() if same_plain_sound(row, p)), None)
        if match:
            doc = dict(existing[match])
            for key, value in (("category", MENU_GROUP[row["family"]]), ("family", row["family"]), ("tags", row["tags"])):
                doc.setdefault(key, value)
            writes[match] = doc
            report.append({"id": row["id"], "name": row["name"], "action": "existing preset kept",
                           "file": match + ".json", "menu_name": doc.get("name")})
            continue
        named = same_name(row, existing)
        if named and existing[named].get("generated_by") == GENERATOR:
            # This script's own file from an earlier run: rewrite it where it is.
            writes[named] = preset_for(row)
            entry = {"id": row["id"], "name": row["name"], "action": "generated", "file": named + ".json"}
            if named + ".json" in prior:
                entry.update(action="upgraded existing preset", previous=prior[named + ".json"])
            report.append(entry)
            continue
        if named and row["source"]["kind"] == "synth" and existing[named].get("type") == "synth":
            # The catalogue redesigns this hand-made built-in synth preset (cleaner
            # envelope plus effects). Same file, same menu name -- a second "Saw Lead"
            # would be unreachable. Songs are unaffected: a track stores its own settings.
            writes[named] = preset_for(row)
            report.append({"id": row["id"], "name": row["name"], "action": "upgraded existing preset",
                           "file": named + ".json", "previous": existing[named]})
            continue
        if row["id"] in existing and existing[row["id"]].get("generated_by") != GENERATOR:
            refusals.append(f"{row['id']}.json exists and was not written by this script")
        writes[row["id"]] = preset_for(row)
        report.append({"id": row["id"], "name": row["name"], "action": "generated", "file": row["id"] + ".json"})
    return writes, report, refusals


def duplicate_names(existing, writes):
    """Menu names used by more than one preset file, after the planned writes."""
    final = dict(existing)
    final.update(writes)
    seen, dupes = {}, []
    for stem, doc in sorted(final.items()):
        key = doc.get("name", stem).lower()
        if key in seen:
            dupes.append(f"'{doc.get('name', stem)}' in {seen[key]}.json and {stem}.json")
        seen[key] = stem
    return dupes


def main():
    """Plan, refuse on any conflict, then write. Prints a one-line summary."""
    with open(CATALOGUE, encoding="utf-8") as fh:
        rows = json.load(fh)["patches"]
    existing = load_existing()
    writes, report, refusals = plan(rows, existing)
    refusals += [f"duplicate menu name {d}" for d in duplicate_names(existing, writes)]
    if refusals:
        print("REFUSED, nothing written:\n  " + "\n  ".join(refusals))
        return 1
    trims = measured_trims()
    for stem, doc in writes.items():
        if trims.get(stem, 0.0) != 0.0:   # the corpus check's measured level travels with the patch
            doc["insertion_trim_db"] = trims[stem]
        for key in ("controls_version", "controls"):   # F67: authored controls survive a re-run
            if key in existing.get(stem, {}):
                doc[key] = existing[stem][key]
        write_json(os.path.join(PRESETS, stem + ".json"), doc)
    write_json(REPORT, {"schema": "tocco.f64.shelf_presets_report/1", "rows": report})
    counts = {a: sum(1 for r in report if r["action"] == a)
              for a in ("generated", "upgraded existing preset", "existing preset kept", "skipped")}
    print(f"{len(rows)} catalogue rows: {counts}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
