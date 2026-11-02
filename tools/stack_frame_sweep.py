#!/usr/bin/env python3
"""
stack_frame_sweep.py -- R27 sitting 1. What every function in a binary asks of
the stack, and whether the binary has that much.

WHY THIS EXISTS
---------------
On 2026-09-02 the Release unit-test binary registered 595 cases and ran 286.
One test function needed 1,136,096 bytes of stack -- two `AudioEngine`s in two
SECTIONs of one Catch2 TEST_CASE, each given its own slot in the one function
frame by MSVC -- on a main thread whose stack is 1,048,576 bytes. It died on its
first instruction, and the 309 cases registered behind it never ran.

That is a compile-time fact about the binary, so it can be read straight out of
the binary, with no debugger and no symbols.

HOW IT WORKS
------------
MSVC emits exactly this prologue for any function whose frame exceeds one page:

    mov  eax, <frame size>      B8 xx xx xx xx
    call __chkstk               E8 rr rr rr rr
    sub  rsp, rax               48 2B E0

so every frame over ~4 KB announces its own size in five bytes of the image.
The scan finds each of those, and the PE optional header gives the stack the
thread will actually have (SizeOfStackReserve). A frame at or above the reserve
cannot run, whatever ran before it; a frame at half the reserve leaves whatever
it calls the other half, which is the near-miss population that makes the crash
point wander from build to build.

The spec's original measurement used `objdump -d`. objdump is not installed on
Sowily's machine, so this reads the bytes itself -- no binutils, no pefile, no
pip install. It reproduces the three figures in the spec exactly.

USAGE
-----
    python tools/stack_frame_sweep.py build/Release/unit_tests.exe
    python tools/stack_frame_sweep.py build/Debug/unit_tests.exe --top 20
    python tools/stack_frame_sweep.py <exe> --budget-fraction 0.5

Exit codes: 0 = no frame reaches the stack reserve; 1 = at least one does
(that binary cannot run those functions); 2 = the file could not be read.
"""

import argparse
import re
import struct
import sys

# mov eax, imm32 / call rel32 / sub rsp, rax -- the MSVC __chkstk prologue.
CHKSTK_PROLOGUE = re.compile(rb"\xb8(....)\xe8(....)\x48\x2b\xe0", re.S)

# The buckets the R27 spec reported, so a later sweep is comparable to the first.
BUCKETS = [
    (1_048_576, None, "over the stack reserve (cannot run)"),
    (500_000, 1_048_576, "500 K - 1 M (half the stack or more)"),
    (200_000, 500_000, "200 K - 500 K"),
    (65_536, 200_000, "64 K - 200 K"),
    (0, 65_536, "under 64 K"),
]


def read_image(path: str) -> bytes:
    try:
        with open(path, "rb") as handle:
            return handle.read()
    except OSError as error:
        print(f"stack_frame_sweep: cannot read {path}: {error}")
        sys.exit(2)


def stack_reserve(image: bytes) -> int:
    """SizeOfStackReserve from the PE optional header, in bytes."""
    pe_offset = struct.unpack_from("<I", image, 0x3C)[0]
    if image[pe_offset:pe_offset + 4] != b"PE\0\0":
        print("stack_frame_sweep: not a PE image (no PE signature)")
        sys.exit(2)
    optional = pe_offset + 4 + 20
    magic = struct.unpack_from("<H", image, optional)[0]
    if magic != 0x20B:
        print(f"stack_frame_sweep: only PE32+ (x64) images are read; magic {magic:#x}")
        sys.exit(2)
    return struct.unpack_from("<Q", image, optional + 72)[0]


def frame_sizes(image: bytes) -> list[int]:
    """Every frame size a __chkstk prologue in this image asks for, descending."""
    sizes = [struct.unpack("<I", m.group(1))[0] for m in CHKSTK_PROLOGUE.finditer(image)]
    return sorted(sizes, reverse=True)


def histogram(sizes: list[int], reserve: int) -> list[tuple[str, int]]:
    """The R27 buckets, with the top one re-cut to this binary's real reserve."""
    rows = []
    for low, high, label in BUCKETS:
        if high is None:
            low, label = reserve, f"over the stack reserve of {reserve:,} (cannot run)"
        rows.append((label, sum(1 for s in sizes if s >= low and (high is None or s < high))))
    return rows


def parse_args(argv):
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("binary", help="a PE32+ executable, e.g. build/Release/unit_tests.exe")
    parser.add_argument("--top", type=int, default=10, help="how many of the largest frames to list")
    parser.add_argument("--budget-fraction", type=float, default=1.0,
                        help="refuse a frame at or above this fraction of the stack reserve")
    parser.add_argument("--limit-bytes", type=int, default=None,
                        help="refuse a frame at or above this many bytes, whatever this "
                             "binary's own reserve is. Use it to judge the test binary against "
                             "the stack the SHIPPED program runs on (1048576): a frame that only "
                             "fits because unit_tests links with /STACK:8388608 has not been fixed.")
    return parser.parse_args(argv)


def main(argv) -> int:
    args = parse_args(argv)
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    image = read_image(args.binary)
    reserve = stack_reserve(image)
    sizes = frame_sizes(image)
    if not sizes:
        print(f"stack_frame_sweep: no __chkstk prologue found in {args.binary}; "
              f"a sweep that measured nothing is not a measurement")
        return 2

    limit = args.limit_bytes if args.limit_bytes is not None else int(reserve * args.budget_fraction)
    print(f"stack_frame_sweep: {args.binary}")
    print(f"  stack reserve : {reserve:,} bytes")
    print(f"  frames probed : {len(sizes)} (functions with a frame over one page)")
    print(f"  largest frame : {sizes[0]:,} bytes ({100.0 * sizes[0] / reserve:.1f}% of the stack)")
    for label, count in histogram(sizes, reserve):
        print(f"  {count:5d}  {label}")
    print(f"  top {args.top}: " + ", ".join(f"{s:,}" for s in sizes[:args.top]))

    over = [s for s in sizes if s >= limit]
    if over:
        against = (f"the {limit:,}-byte stack the shipped program runs on"
                   if args.limit_bytes is not None
                   else f"{args.budget_fraction:.0%} of the {reserve:,}-byte stack")
        print(f"stack_frame_sweep: REFUSED -- {len(over)} frame(s) at or above {limit:,} bytes "
              f"({against}). The largest is "
              f"{over[0]:,}. A function whose frame does not fit dies on its first instruction, "
              f"and every test registered behind it never runs (Rule 28).")
        return 1
    print(f"stack_frame_sweep: ACCEPTED -- every one of {len(sizes)} probed frames is under "
          f"{limit:,} bytes, so no function in this binary is refused its frame by the stack "
          f"it runs on.")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
