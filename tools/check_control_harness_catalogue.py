#!/usr/bin/env python3
"""Generate and verify F44's reachability-derived control catalogue."""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

import check_landed


GEOMETRY_BY_COMMAND = {
    "TransportPlayCommand": "play_btn",
    "SetMasterVolumeCommand": "master_gain",
    "ToggleMuteCommand": "track.*.mute",
    "ToggleSoloCommand": "track.*.solo",
    "SetTempoCommand": "tempo_slider",
    "TogglePunchCommand": "punch_btn",
    "SetMetronomeCommand": "metronome_btn",
    "AddMasterInsertCommand": "master_insert_chain",
    "SetVolumeCommand": "track.*.gain",
    "SetTrackAutomationModeCommand": "automation_btn",
    "AcceptCollaborationProposalCommand": "collaboration_keep",
}


def manifest_entries(spec_root: Path) -> list[dict]:
    entries: list[dict] = []
    for spec in sorted(spec_root.glob("*.md")):
        text = spec.read_text(encoding="utf-8", errors="replace")
        for chunk in text.split("## Reachability")[1:]:
            section = chunk.split("\n##")[0]
            for raw in section.splitlines():
                if not check_landed.is_entry_line(raw):
                    continue
                parsed = check_landed.parse_entry(raw)
                if parsed is None:
                    raise ValueError(f"unparseable reachability entry: {spec.name}: {raw.strip()}")
                source, symbol, command = parsed
                surface = re.search(r"\b(GUI|MCP|CLI)\b", raw).group(1)
                identity = f"{spec.name}|{surface}|{source}|{symbol or ''}|{command}"
                entries.append({
                    "id": identity,
                    "spec": spec.name,
                    "surface": surface,
                    "source": source,
                    "symbol": (symbol or "").strip("\"'"),
                    "command": command,
                    "manifest": raw.strip(),
                })
    return entries


def geometry_keys(source: Path) -> set[str]:
    text = source.read_text(encoding="utf-8", errors="replace")
    return set(re.findall(r'addControl\("([^"]+)"', text))


def default_case(entry: dict) -> dict:
    case = dict(entry)
    geometry = GEOMETRY_BY_COMMAND.get(entry["command"])
    if entry["surface"] == "MCP":
        case.update(coverage="agent", geometry_key="",
                    limit="Agent-only surface; it has no on-screen geometry.")
    elif geometry:
        case.update(coverage="control", geometry_key=geometry, limit="")
    elif entry["source"].endswith("AppMenuBarModel.cpp"):
        case.update(coverage="menu", geometry_key="",
                    limit="Menu item is addressed by command id and label, not component geometry.")
    else:
        case.update(coverage="honest_limit", geometry_key="",
                    limit="Historical manifest does not declare a stable shadow-state control key.")
    return case


def generated_document(entries: list[dict], old: dict | None) -> dict:
    old_cases = {case["id"]: case for case in (old or {}).get("cases", [])}
    cases = []
    for entry in entries:
        prior = old_cases.get(entry["id"])
        if prior:
            case = dict(entry)
            case.update({key: prior.get(key, "") for key in ("coverage", "geometry_key", "limit")})
        else:
            case = default_case(entry)
        cases.append(case)
    return {"schema": 1, "manifest_count": len(entries), "cases": cases}


def validate(document: dict, entries: list[dict], geometry_source: Path) -> list[str]:
    failures: list[str] = []
    cases = document.get("cases", [])
    expected_ids = [entry["id"] for entry in entries]
    actual_ids = [case.get("id") for case in cases]
    if actual_ids != expected_ids:
        missing = next((entry["manifest"] for entry in entries if entry["id"] not in set(actual_ids)), None)
        failures.append("catalogue does not match reachability manifests"
                        + (f": missing {missing}" if missing else ""))
    if document.get("manifest_count") != len(entries):
        failures.append(f"manifest_count is {document.get('manifest_count')}, expected {len(entries)}")
    published = geometry_keys(geometry_source)
    for case in cases:
        coverage = case.get("coverage")
        key = case.get("geometry_key", "")
        if coverage == "control":
            literal_key = key.replace("track.*.", "")
            dynamic_ok = key.startswith("track.*.") and f'prefix + "{literal_key}"' in geometry_source.read_text(encoding="utf-8")
            if key not in published and not dynamic_ok:
                failures.append(f"{case.get('manifest')}: geometry key '{key}' is not published")
        elif not case.get("limit"):
            failures.append(f"{case.get('manifest')}: non-control case must state its honest limit")
    return failures


def generated_header(document: dict) -> str:
    limited = [case for case in document["cases"] if case["coverage"] != "control"]
    lines = [
        "#pragma once",
        "#include <array>",
        "#include <cstddef>",
        "namespace MusiqueBox::GeneratedControlCatalogue {",
        f"inline constexpr std::size_t manifestCaseCount = {document['manifest_count']};",
        f"inline constexpr std::array<const char*, {len(limited)}> honestLimits = {{",
    ]
    for case in limited:
        statement = f"{case['manifest']} -- {case['limit']}"
        lines.append(f"    {json.dumps(statement)},")
    lines.extend(["};", "} // namespace MusiqueBox::GeneratedControlCatalogue", ""])
    return "\n".join(lines)


def check_public_copy(args: argparse.Namespace) -> int:
    """F76: a public copy of Tocco carries the catalogue but not the milestone notes it is
    generated from (docs/superpowers stays private). The half that checks the CODE still
    runs: every promised on-screen control key is published by the GUI and the C++ header
    matches the catalogue. Only "does it match the notes" is skipped, and it says so."""
    if args.write:
        print(f"check_control_harness_catalogue: REFUSED: --write regenerates from the milestone records in {args.spec_root}, which this copy does not have")
        return 1
    if not args.catalogue.exists():
        print(f"check_control_harness_catalogue: REFUSED: catalogue missing: {args.catalogue}")
        return 1
    document = json.loads(args.catalogue.read_text(encoding="utf-8"))
    entries = [{"id": case.get("id"), "manifest": case.get("manifest", "")} for case in document.get("cases", [])]
    failures = validate(document, entries, args.geometry_source)
    if not args.header.exists() or args.header.read_text(encoding="utf-8") != generated_header(document):
        failures.insert(0, "checked-in C++ catalogue header differs from the checked-in catalogue")
    if failures:
        print("check_control_harness_catalogue: REFUSED: " + failures[0])
        for failure in failures[1:]:
            print("  " + failure)
        return 1
    print(f"check_control_harness_catalogue: ACCEPTED {len(entries)} cases against the code. "
          f"No milestone records here ({args.spec_root} absent: a public copy), so the match to them was not checked.")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--spec-root", type=Path, default=Path("docs/superpowers/specs"))
    parser.add_argument("--catalogue", type=Path, default=Path("generated/control_harness_catalogue.json"))
    parser.add_argument("--geometry-source", type=Path, default=Path("src/ui/MainComponent.cpp"))
    parser.add_argument("--header", type=Path, default=Path("src/ui/ControlHarnessCatalogue.generated.h"))
    parser.add_argument("--write", action="store_true")
    args = parser.parse_args()
    if not args.spec_root.exists():
        return check_public_copy(args)
    try:
        entries = manifest_entries(args.spec_root)
    except ValueError as exc:
        print(f"check_control_harness_catalogue: REFUSED: {exc}")
        return 1
    old = json.loads(args.catalogue.read_text(encoding="utf-8")) if args.catalogue.exists() else None
    generated = generated_document(entries, old)
    if args.write:
        args.catalogue.parent.mkdir(parents=True, exist_ok=True)
        args.catalogue.write_text(json.dumps(generated, indent=2) + "\n", encoding="utf-8")
        args.header.parent.mkdir(parents=True, exist_ok=True)
        args.header.write_text(generated_header(generated), encoding="utf-8")
        print(f"WROTE {len(entries)} reachability-derived harness cases to {args.catalogue}")
        return 0
    if old is None:
        print(f"check_control_harness_catalogue: REFUSED: catalogue missing: {args.catalogue}")
        return 1
    failures = validate(old, entries, args.geometry_source)
    expected_header = generated_header(generated)
    if not args.header.exists() or args.header.read_text(encoding="utf-8") != expected_header:
        failures.insert(0, "checked-in C++ catalogue header differs from the reachability catalogue")
    if old != generated:
        failures.insert(0, "checked-in catalogue differs from generated reachability catalogue")
    if failures:
        print("check_control_harness_catalogue: REFUSED: " + failures[0])
        for failure in failures[1:]:
            print("  " + failure)
        return 1
    print(f"check_control_harness_catalogue: ACCEPTED {len(entries)} cases; catalogue is current and diffable.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
