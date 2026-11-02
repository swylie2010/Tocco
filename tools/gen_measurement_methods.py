"""Generate src/engine/MeasurementMethods.h from assets/measurement_methods.json.

R23 sitting 2, rule 5. The method label a measurement reports is written in exactly
one place - the JSON - and both analysers read it from there. Python reads the JSON
directly at runtime. C++ cannot, without making a string constant depend on a file
being present at run time, so it gets these constants generated into a header.

A generated file that is checked in can go stale. It cannot go stale QUIETLY here:
tests/unit/test_r23_sitting2_confidence_is_computed.cpp reads the JSON off disk and
compares it against these compiled constants, so regenerating is not a discipline
anybody has to remember - forgetting it turns the suite red.

Run:  python tools/gen_measurement_methods.py
      python tools/gen_measurement_methods.py --check    (exit 1 if the header is stale)
"""
from __future__ import annotations

import argparse
import json
import os
import sys
import tempfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
TABLE_PATH = REPO_ROOT / "assets" / "measurement_methods.json"
HEADER_PATH = REPO_ROOT / "src" / "engine" / "MeasurementMethods.h"


def cpp_identifier(method_id: str) -> str:
    """Turn a table key into the PascalCase tail of a C++ constant name."""
    return "".join(part.capitalize() for part in method_id.split("_"))


def cpp_string_literal(value: str) -> str:
    """Escape a Python string for inclusion in a C++ narrow string literal."""
    escaped = value.replace("\\", "\\\\").replace('"', '\\"')
    escaped = escaped.replace("\n", "\\n").replace("\r", "\\r").replace("\t", "\\t")
    return f'"{escaped}"'


def render_header(table: dict) -> str:
    methods = table["methods"]
    lines: list[str] = []
    add = lines.append

    add("// GENERATED FILE - DO NOT EDIT BY HAND.")
    add("//")
    add("// Source of truth:  assets/measurement_methods.json")
    add("// Generator:        tools/gen_measurement_methods.py")
    add("//")
    add("// Editing this file by hand will be undone the next time the generator runs, and")
    add("// test_r23_sitting2_confidence_is_computed.cpp will fail in the meantime because it")
    add("// reads the JSON off disk and compares it to what is compiled in here. If a label")
    add("// is wrong, fix assets/measurement_methods.json and re-run the generator.")
    add("//")
    add("// R23 sitting 2, rule 5: one definition, both sides. The C++ and Python analysers")
    add("// measure some of the same things, and when each named its own method they drifted")
    add("// until both computed round(duration / 32.0) under two different names, one of which")
    add("// described an algorithm neither implemented.")
    add("#pragma once")
    add("")
    add("#include <array>")
    add("#include <cstddef>")
    add("")
    add("namespace MusiqueBox {")
    add("namespace MeasurementMethods {")
    add("")
    add(f"inline constexpr int kTableVersion = {int(table['version'])};")
    add("")

    for method_id, entry in methods.items():
        ident = cpp_identifier(method_id)
        add(f"// {method_id}: {entry['describes']}")
        if entry.get("confidence_basis"):
            add(f"// confidence: {entry['confidence_basis']}")
        add(f"inline constexpr const char* k{ident}Id = {cpp_string_literal(method_id)};")
        add(f"inline constexpr const char* k{ident}Label = {cpp_string_literal(entry['label'])};")
        if entry.get("unit"):
            add(f"inline constexpr const char* k{ident}Unit = {cpp_string_literal(entry['unit'])};")
        add("")

    # A flat id/label pair list, so the proof can walk the whole table without
    # knowing any method's name - a test that names them by hand would only ever
    # check the ones somebody remembered to add.
    add("struct Entry {")
    add("    const char* id;")
    add("    const char* label;")
    add("};")
    add("")
    add(f"inline constexpr std::array<Entry, {len(methods)}> kAll = {{{{")
    for method_id, entry in methods.items():
        add(f"    Entry{{{cpp_string_literal(method_id)}, {cpp_string_literal(entry['label'])}}},")
    add("}};")
    add("")
    add("} // namespace MeasurementMethods")
    add("} // namespace MusiqueBox")
    add("")
    return "\n".join(lines)


def write_atomically(path: Path, text: str) -> None:
    """Never truncate the target before the replacement content exists.

    A bare open(path, 'w') empties the file first; an error between that and the
    write leaves nothing at all behind.
    """
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(dir=str(path.parent), suffix=".tmp")
    try:
        with os.fdopen(fd, "w", encoding="utf-8", newline="\n") as handle:
            handle.write(text)
        os.replace(tmp_name, path)
    except BaseException:
        try:
            os.unlink(tmp_name)
        except OSError:
            pass
        raise


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true",
                        help="do not write; exit 1 if the checked-in header is stale")
    args = parser.parse_args()

    try:
        table = json.loads(TABLE_PATH.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        print(f"[gen] cannot read {TABLE_PATH}: {exc}", file=sys.stderr)
        return 2

    rendered = render_header(table)

    if args.check:
        try:
            current = HEADER_PATH.read_text(encoding="utf-8")
        except OSError:
            print(f"[gen] STALE: {HEADER_PATH} does not exist", file=sys.stderr)
            return 1
        if current != rendered:
            print(f"[gen] STALE: {HEADER_PATH} does not match {TABLE_PATH}. "
                  f"Run: python tools/gen_measurement_methods.py", file=sys.stderr)
            return 1
        print(f"[gen] up to date: {HEADER_PATH}")
        return 0

    write_atomically(HEADER_PATH, rendered)
    print(f"[gen] wrote {HEADER_PATH} ({len(table['methods'])} methods)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
