#!/usr/bin/env python3
"""
read_hang_dump.py -- turn a minidump into a readable list of functions on the
stack, on a machine with no debugger installed and no PDB for the build.

WHY THIS EXISTS
---------------
R27 sitting 2 wrote a JobQueue version of the loop browser's scan, measured it
at 21 ms, and then watched the test process die with 0xC0000005. Three separate
guesses at the cause all failed, and the minidump that would have named it could
not be read: cdb is not installed on this machine, and the Release build makes
no PDB. The sitting notes record the decision that sitting 2b opens with an
instrument rather than a fourth guess. This is that instrument.

WHAT IT CAN AND CANNOT TELL YOU
-------------------------------
It does NOT unwind the stack. Unwinding needs the unwind opcodes and a lot of
care, and a wrong unwind invents a call chain that never happened. Instead it
does the honest, dumber thing: it reads every pointer-sized word in the thread's
captured stack, keeps the ones that land inside a loaded module's executable
range, and reports them in stack order. That list is a SUPERSET of the real call
chain -- it contains stale return addresses from calls that already returned.
Every line is therefore labelled `possible`, and the tool says so in its output,
because a list that quietly mixes live frames with dead ones and calls them all
"the stack" is the kind of confident wrong answer that cost sitting 2 three
attempts.

To put a name on an address without symbols it uses two sources:

  1. The PE exception directory (`.pdata`). Every non-leaf function in a 64-bit
     Windows binary has a RUNTIME_FUNCTION entry giving its start and end. That
     turns a return address into "the function beginning at RVA 0x...", which is
     stable enough to group frames and to compare between runs.

  2. The string literals that function references. Release code keeps its
     `__FILE__`, log messages and Catch2 test names in .rdata, reached by
     `lea reg, [rip+disp32]`. Decoding those gives lines like
     `-> "LoopBrowserPanel.cpp"` next to an anonymous function, which is usually
     all the identification a person needs.

THE MATCHING RULE
-----------------
A dump can only be read against the exact binary that produced it. This script
compares each module's TimeDateStamp and SizeOfImage from the dump against the
file on disk and REFUSES to symbolise a module that does not match, printing the
two timestamps instead. Symbolising a rebuilt binary produces plausible function
names for the wrong code, which is worse than no names at all.

USAGE
-----
    python tools/read_hang_dump.py logs/crashdumps/<name>.dmp
    python tools/read_hang_dump.py <dump> --all-threads
    python tools/read_hang_dump.py <dump> --module-dir build/Release

Requires: `pip install minidump pefile`.
"""

from __future__ import annotations

import argparse
import bisect
import datetime
import logging
import os
import struct
import sys

# The minidump package logs a traceback at import-parse time for dumps that do
# not carry a full PEB. Our dumps are MiniDumpNormal and never do; the failure
# is caught internally and is not a problem, so the noise is silenced rather
# than printed above every report.
logging.getLogger().setLevel(logging.CRITICAL)

try:
    import pefile
    from minidump.minidumpfile import MinidumpFile
except ImportError as exc:  # pragma: no cover - environment problem, not logic
    sys.stderr.write(
        "read_hang_dump.py needs two packages that are not installed:\n"
        "    pip install minidump pefile\n"
        f"(import failed: {exc})\n"
    )
    sys.exit(2)


PTR = 8  # These dumps are x64 only; a 32-bit dump is rejected in main().
MIN_STRING_LEN = 4
MAX_STRINGS_PER_FUNCTION = 3


def utc(stamp: int) -> str:
    """Format a PE TimeDateStamp the way both dump and disk record it."""
    if not stamp:
        return "(none)"
    when = datetime.datetime.fromtimestamp(stamp, datetime.timezone.utc)
    return when.strftime("%Y-%m-%d %H:%M:%S UTC")


class ModuleImage:
    """One loaded module, with whatever we could learn from its file on disk.

    `matched` is the whole point: it is False when the file on disk is a
    different build from the one in the dump, and every naming step checks it.
    """

    def __init__(self, name, base, size, timestamp):
        self.name = name
        self.base = base
        self.size = size
        self.timestamp = timestamp
        self.path = None
        self.matched = False
        self.mismatch_reason = "not looked for"
        self.code_ranges = []       # [(start_rva, end_rva)] of executable sections
        self.data_ranges = []       # [(start_rva, end_rva, bytes)] for string reads
        self.func_starts = []       # sorted RVAs of RUNTIME_FUNCTION starts
        self.func_ends = {}         # start_rva -> end_rva
        self.exports = {}           # rva -> exported name
        self.map_symbols = []       # sorted [(rva, name)] from a linker .map file
        self.map_path = None
        self._label_cache = {}

    @property
    def short(self) -> str:
        return os.path.basename(self.name)

    def contains(self, address: int) -> bool:
        return self.base <= address < self.base + self.size

    def is_code(self, address: int) -> bool:
        """True when the address falls in a section marked executable.

        Without this every stack-resident data pointer into the image would be
        reported as a frame.
        """
        if not self.contains(address):
            return False
        if not self.code_ranges:
            # No section table available (unmatched module): the module range is
            # the best we can do, and the caller knows it is unnamed anyway.
            return True
        rva = address - self.base
        return any(start <= rva < end for start, end in self.code_ranges)


def load_pe(module: ModuleImage, search_dirs) -> None:
    """Find `module`'s file, confirm it is the same build, and read its tables.

    Sets `matched` / `mismatch_reason` and, only when matched, fills in the
    section ranges, the .pdata function table and the export table.
    """
    path = find_module_file(module, search_dirs)
    if path is None:
        module.mismatch_reason = "file not found on this machine"
        return
    module.path = path
    try:
        pe = pefile.PE(path, fast_load=True)
    except Exception as exc:  # pefile raises many types for a bad file
        module.mismatch_reason = f"could not be parsed ({exc})"
        return

    disk_stamp = pe.FILE_HEADER.TimeDateStamp
    disk_size = pe.OPTIONAL_HEADER.SizeOfImage
    if disk_stamp != module.timestamp:
        module.mismatch_reason = (
            f"DIFFERENT BUILD -- dump {utc(module.timestamp)}, "
            f"disk {utc(disk_stamp)}"
        )
        pe.close()
        return
    if disk_size != module.size:
        module.mismatch_reason = (
            f"DIFFERENT BUILD -- SizeOfImage dump {module.size}, disk {disk_size}"
        )
        pe.close()
        return

    module.matched = True
    module.mismatch_reason = ""
    read_sections(module, pe)
    read_function_table(module, pe)
    read_exports(module, pe)
    read_map_file(module, pe.OPTIONAL_HEADER.ImageBase)
    pe.close()


def find_module_file(module: ModuleImage, search_dirs):
    """Return a path to the module's file, preferring the one the dump names."""
    if os.path.isfile(module.name):
        return module.name
    for directory in search_dirs:
        candidate = os.path.join(directory, module.short)
        if os.path.isfile(candidate):
            return candidate
    return None


def read_sections(module: ModuleImage, pe) -> None:
    """Record which parts of the image are code and keep the data for strings."""
    executable = 0x20000000  # IMAGE_SCN_MEM_EXECUTE
    for section in pe.sections:
        start = section.VirtualAddress
        end = start + max(section.Misc_VirtualSize, section.SizeOfRawData)
        if section.Characteristics & executable:
            module.code_ranges.append((start, end))
        else:
            module.data_ranges.append((start, end, section.get_data()))


def read_function_table(module: ModuleImage, pe) -> None:
    """Read .pdata -- the list of every non-leaf function's start and end.

    This is what lets an arbitrary return address be reported as a function
    rather than as a bare offset, on a build with no symbols at all.
    """
    directory = pe.OPTIONAL_HEADER.DATA_DIRECTORY[
        pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_EXCEPTION"]
    ]
    if not directory.VirtualAddress or not directory.Size:
        return
    try:
        blob = pe.get_data(directory.VirtualAddress, directory.Size)
    except Exception:
        return
    for offset in range(0, len(blob) - 11, 12):
        begin, end, _unwind = struct.unpack_from("<III", blob, offset)
        if begin == 0 or end <= begin:
            continue
        module.func_starts.append(begin)
        module.func_ends[begin] = end
    module.func_starts.sort()


def read_exports(module: ModuleImage, pe) -> None:
    """Exported names, for the system DLLs where they are the only names we get."""
    try:
        pe.parse_data_directories(
            directories=[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_EXPORT"]]
        )
    except Exception:
        return
    table = getattr(pe, "DIRECTORY_ENTRY_EXPORT", None)
    if table is None:
        return
    for symbol in table.symbols:
        if symbol.name and symbol.address:
            module.exports[symbol.address] = symbol.name.decode("ascii", "replace")


def read_map_file(module: ModuleImage, image_base: int) -> None:
    """Read the linker's .map beside the binary, if one was produced.

    A MSVC map file has one line per symbol:

        0001:0004a2b0  ?inspect@AssetInspector@... 000000014004b2b0 f i AssetInspector.obj

    Only the second and third columns matter: the decorated name and the
    address, from which the RVA is the address minus the image base. This is the
    difference between a report that says `func_0c4950` and one that says which
    function of ours was running -- and it costs nothing at compile time,
    because /MAP does not change a single instruction.

    A map from a DIFFERENT build would be worse than none, so this is only
    called for a module that already matched on TimeDateStamp and SizeOfImage,
    and the map itself must be newer than nothing -- it is written by the same
    link that produced the binary.
    """
    if module.path is None:
        return
    candidate = os.path.splitext(module.path)[0] + ".map"
    if not os.path.isfile(candidate):
        return
    symbols = []
    try:
        with open(candidate, "r", encoding="utf-8", errors="replace") as handle:
            for line in handle:
                parsed = parse_map_line(line, image_base)
                if parsed is not None:
                    symbols.append(parsed)
    except OSError:
        return
    symbols.sort()
    module.map_symbols = symbols
    module.map_path = candidate


def parse_map_line(line: str, image_base: int):
    """One `SECT:OFFSET name address ...` map line as (rva, name), or None."""
    fields = line.split()
    if len(fields) < 3 or ":" not in fields[0]:
        return None
    section, _, offset = fields[0].partition(":")
    if not section.isdigit():
        return None
    try:
        int(offset, 16)
        address = int(fields[2], 16)
    except ValueError:
        return None
    if address < image_base:
        return None
    return (address - image_base, fields[1])


def map_name_for(module: ModuleImage, rva: int):
    """The nearest preceding symbol name from the map file, or None."""
    if not module.map_symbols:
        return None
    index = bisect.bisect_right(module.map_symbols, (rva, "￿")) - 1
    if index < 0:
        return None
    return module.map_symbols[index][1]


def function_start_for(module: ModuleImage, rva: int):
    """The RUNTIME_FUNCTION containing `rva`, or None if it is not in one."""
    if not module.func_starts:
        return None
    index = bisect.bisect_right(module.func_starts, rva) - 1
    if index < 0:
        return None
    start = module.func_starts[index]
    return start if rva < module.func_ends[start] else None


def read_string_at(module: ModuleImage, rva: int):
    """Read a printable literal at `rva`, ASCII or UTF-16, or None.

    Release binaries keep __FILE__, log text and Catch2 test names here, and one
    of those beside an anonymous function is usually enough to recognise it.
    """
    for start, end, blob in module.data_ranges:
        if not start <= rva < end:
            continue
        raw = blob[rva - start: rva - start + 200]
        ascii_text = printable_prefix(raw)
        if len(ascii_text) >= MIN_STRING_LEN:
            return ascii_text
        wide = printable_prefix(raw[0::2]) if raw[1:2] == b"\x00" else ""
        if len(wide) >= MIN_STRING_LEN:
            return wide
        return None
    return None


def printable_prefix(raw: bytes) -> str:
    """The leading run of printable ASCII in `raw`, stopping at the first NUL."""
    out = []
    for byte in raw:
        if byte == 0:
            break
        if byte < 0x20 or byte > 0x7E:
            return ""
        out.append(chr(byte))
    return "".join(out)


def label_function(module: ModuleImage, start_rva: int) -> str:
    """Name a function from its exports, or from the literals it points at.

    Scans the function body for `lea reg, [rip+disp32]` -- REX.W, opcode 0x8D,
    ModRM with mod=00 and rm=101 -- and resolves each target in the data
    sections. That is how a Release frame with no symbol still comes back as
    `-> "AssetInspector.cpp"`.
    """
    if start_rva in module._label_cache:
        return module._label_cache[start_rva]
    # A real name beats every heuristic below it, so the map file is asked first.
    name = map_name_for(module, start_rva)
    if name:
        module._label_cache[start_rva] = name
        return name
    if start_rva in module.exports:
        label = module.exports[start_rva]
        module._label_cache[start_rva] = label
        return label

    end_rva = module.func_ends.get(start_rva, start_rva)
    body = code_bytes(module, start_rva, end_rva)
    found = []
    for offset in range(0, max(0, len(body) - 7)):
        if not (0x48 <= body[offset] <= 0x4F):
            continue
        if body[offset + 1] != 0x8D:
            continue
        modrm = body[offset + 2]
        if (modrm & 0xC7) != 0x05:  # mod == 00 and r/m == 101 -> RIP-relative
            continue
        disp = struct.unpack_from("<i", body, offset + 3)[0]
        target = start_rva + offset + 7 + disp
        text = read_string_at(module, target)
        if text and text not in found:
            found.append(text)
            if len(found) >= MAX_STRINGS_PER_FUNCTION:
                break
    label = " ".join(f'"{t}"' for t in found) if found else ""
    module._label_cache[start_rva] = label
    return label


def code_bytes(module: ModuleImage, start_rva: int, end_rva: int) -> bytes:
    """The raw bytes of one function, taken straight from the code sections."""
    if module.path is None:
        return b""
    try:
        pe = pefile.PE(module.path, fast_load=True)
        data = pe.get_data(start_rva, max(0, end_rva - start_rva))
        pe.close()
        return data
    except Exception:
        return b""


def called_functions(module: ModuleImage, start_rva: int):
    """The functions a function calls directly, from its `call rel32` opcodes.

    A worker-thread body often holds no string of its own -- it is a lambda or a
    thread trampoline. What it CALLS almost always does, so one level of callees
    is usually the difference between `func_3f6040` and a recognisable name.
    """
    end_rva = module.func_ends.get(start_rva, start_rva)
    body = code_bytes(module, start_rva, end_rva)
    targets = []
    for offset in range(0, max(0, len(body) - 4)):
        if body[offset] != 0xE8:  # call rel32
            continue
        rel = struct.unpack_from("<i", body, offset + 1)[0]
        target = start_rva + offset + 5 + rel
        callee = function_start_for(module, target)
        if callee is not None and callee != start_rva and callee not in targets:
            targets.append(callee)
    return targets


def explain_function(module: ModuleImage, start_rva: int) -> None:
    """Print everything we can say about one function without symbols."""
    if not module.matched:
        print(f"{module.short} cannot be explained: {module.mismatch_reason}")
        return
    end_rva = module.func_ends.get(start_rva)
    if end_rva is None:
        print(f"0x{start_rva:x} is not the start of a function in {module.short}'s .pdata")
        return
    own = label_function(module, start_rva)
    print(f"\n{module.short}!func_{start_rva:06x}  ({end_rva - start_rva} bytes)")
    print(f"  own strings : {own or '(none)'}")
    callees = called_functions(module, start_rva)
    print(f"  calls {len(callees)} function(s) directly:")
    for callee in callees:
        label = label_function(module, callee)
        print(f"    func_{callee:06x}  {label or '(no strings)'}")


def module_for(modules, address: int):
    """The loaded module containing `address`, or None."""
    for module in modules:
        if module.contains(address):
            return module
    return None


def stack_words(reader, start: int, size: int):
    """Every pointer-sized word of a captured stack, as (address, value)."""
    try:
        reader.move(start)
        blob = reader.read(size)
    except Exception:
        return []
    words = []
    for offset in range(0, len(blob) - PTR + 1, PTR):
        words.append((start + offset, struct.unpack_from("<Q", blob, offset)[0]))
    return words


def describe(modules, address: int) -> str:
    """One report line for a code address: module, offset, function, label."""
    module = module_for(modules, address)
    if module is None:
        return f"0x{address:016x}  (no loaded module)"
    rva = address - module.base
    if not module.matched:
        # The reason is printed once in the module table; repeating it on every
        # frame buries the addresses the reader came for.
        return f"0x{address:016x}  {module.short}+0x{rva:x}  [unnamed -- see module table]"
    start = function_start_for(module, rva)
    if start is None:
        return f"0x{address:016x}  {module.short}+0x{rva:x}  (not in .pdata: leaf or data)"
    label = label_function(module, start)
    inside = rva - start
    text = f"0x{address:016x}  {module.short}!func_{start:06x}+0x{inside:x}"
    return f"{text}  -> {label}" if label else text


def report_thread(thread, reader, modules, args) -> None:
    """Print the possible frames for one thread, newest first."""
    context = thread.ContextObject
    rip = getattr(context, "Rip", 0)
    rsp = getattr(context, "Rsp", 0)
    print(f"\n--- thread {thread.ThreadId} (0x{thread.ThreadId:x}) ---")
    if rip:
        print(f"  Rip  {describe(modules, rip)}")
    if rsp:
        print(f"  Rsp  0x{rsp:016x}")

    stack = thread.Stack
    words = stack_words(reader, stack.StartOfMemoryRange, stack.MemoryLocation.DataSize)
    if not words:
        print("  (no stack memory captured for this thread)")
        return

    shown = 0
    previous_start = None
    for address, value in words:
        module = module_for(modules, value)
        if module is None or not module.is_code(value):
            continue
        start = (
            function_start_for(module, value - module.base) if module.matched else None
        )
        # Consecutive words pointing into the same function are one frame's worth
        # of saved registers, not several frames; collapse them.
        if start is not None and start == previous_start:
            continue
        previous_start = start
        print(f"  [{shown:3d}] @0x{address:012x}  {describe(modules, value)}")
        shown += 1
        if shown >= args.max_frames:
            print(f"  ... stopped at --max-frames {args.max_frames}")
            break
    if shown == 0:
        print("  (no words on this stack point into a module's code)")


def load_sidecar(dump_path: str):
    """Print the crash catcher's record and return the faulting thread id.

    The dumps this project takes are MiniDumpNormal and carry no exception
    stream, so the exception code, thread and address live in a `.txt` beside
    the dump. Without reading it there is no way to know WHICH thread faulted,
    and reporting the first thread in the list instead is how a crash report
    ends up describing a thread that was quietly writing a log file.
    """
    sidecar = dump_path + ".txt"
    if not os.path.isfile(sidecar):
        return None
    try:
        with open(sidecar, "r", encoding="utf-8", errors="replace") as handle:
            text = handle.read().strip()
    except OSError as exc:
        print(f"sidecar unreadable: {exc}")
        return None
    if not text:
        return None
    print(f"catcher recorded: {text}")
    for field in text.split():
        if field.startswith("thread="):
            try:
                return int(field.split("=", 1)[1])
            except ValueError:
                return None
    return None


def build_modules(dump, search_dirs):
    """Every module in the dump, each matched against its file on disk."""
    modules = []
    for record in dump.modules.modules:
        module = ModuleImage(
            record.name, record.baseaddress, record.size, record.timestamp
        )
        load_pe(module, search_dirs)
        modules.append(module)
    return modules


def print_module_table(modules) -> None:
    """Say which modules can be named and which cannot, before any frames."""
    print("\nmodules (only MATCHED ones can be named):")
    for module in modules:
        if module.matched:
            named = f", {len(module.map_symbols)} named from {os.path.basename(module.map_path)}" if module.map_path else ""
            print(
                f"  MATCHED   {module.short:<28} {len(module.func_starts):6d} functions{named}"
            )
    unmatched = [m for m in modules if not m.matched]
    interesting = [m for m in unmatched if "Windows" not in m.name]
    for module in interesting:
        print(f"  unmatched {module.short:<28} {module.mismatch_reason}")
    system = len(unmatched) - len(interesting)
    if system:
        print(f"  unmatched {system} system DLLs (normal; not looked for)")


def main() -> int:
    parser = argparse.ArgumentParser(
        description="List the functions possibly on a thread's stack in a minidump, "
        "without a debugger or PDBs."
    )
    parser.add_argument("dump", help="path to the .dmp file")
    parser.add_argument(
        "--module-dir",
        action="append",
        default=[],
        help="extra directory to look for module files in "
        "(default: build/Release, build/Debug)",
    )
    parser.add_argument(
        "--all-threads",
        action="store_true",
        help="report every thread, not only the faulting one",
    )
    parser.add_argument("--max-frames", type=int, default=60)
    parser.add_argument(
        "--explain",
        action="append",
        default=[],
        help="hex RVA of a function in the main module: print its strings and the "
        "strings of everything it calls, instead of a thread report",
    )
    args = parser.parse_args()

    if not os.path.isfile(args.dump):
        sys.stderr.write(f"no such dump: {args.dump}\n")
        return 2

    search_dirs = args.module_dir + [
        os.path.join("build", "Release"),
        os.path.join("build", "Debug"),
        os.path.dirname(os.path.abspath(args.dump)),
    ]

    try:
        dump = MinidumpFile.parse(args.dump)
    except Exception as exc:
        sys.stderr.write(f"could not parse {args.dump}: {exc}\n")
        return 2

    print(f"dump: {args.dump}")
    faulting_id = load_sidecar(args.dump)
    modules = build_modules(dump, search_dirs)
    print_module_table(modules)

    if args.explain:
        # The main module is modules[0] by definition of the loader's list.
        for rva_text in args.explain:
            explain_function(modules[0], int(rva_text, 16))
        return 0

    print(
        "\nEvery line below is a POSSIBLE frame: this is a scan of the stack, not "
        "an unwind,\nso it includes return addresses from calls that already "
        "returned. Read it top down."
    )

    reader = dump.get_reader().get_buffered_reader()
    threads = dump.threads.threads
    faulting = pick_faulting_thread(threads, faulting_id)
    for thread in threads if args.all_threads else ([faulting] if faulting else []):
        report_thread(thread, reader, modules, args)
    if not args.all_threads and len(threads) > 1:
        print(
            f"\n({len(threads) - 1} other threads in this dump; --all-threads shows them)"
        )
    return 0


def pick_faulting_thread(threads, faulting_id):
    """The thread the catcher named, or the first one with a warning why not."""
    if not threads:
        return None
    if faulting_id is not None:
        for thread in threads:
            if thread.ThreadId == faulting_id:
                return thread
        print(
            f"\nWARNING: the catcher named thread {faulting_id}, which is not in "
            "this dump. Showing the first thread instead -- it is probably not the "
            "one that faulted."
        )
    else:
        print(
            "\nWARNING: no faulting thread recorded beside this dump. Showing the "
            "first thread, which is not necessarily the one that faulted."
        )
    return threads[0]


if __name__ == "__main__":
    sys.exit(main())
