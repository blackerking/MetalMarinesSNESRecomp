#!/usr/bin/env python3
"""Find ROM regions nothing in the game ever reaches.

Unions the `MM_ROM_TOUCH` bitmaps from several runs and reports the gaps. Every
byte the CPU read and every byte any DMA sourced is marked, so what remains is
data no code path in those runs reached — the raw material for finding cut
content, unused graphics, and leftovers.

**A gap is a candidate, not a finding.** The captures visit maybe a third of
this game's screens; 118 dispatch-table entries are reached by no save state at
all, and their handlers and graphics will show up here looking exactly like cut
content. The two are told apart by evidence, not by the size of the gap:

  * a gap inside a bank that executes    -> probably a screen the runs miss
  * a gap in a bank with no code at all  -> more likely data, cut or otherwise
  * a gap that decodes as plausible tiles -> worth a look either way

So the report leans on `docs/BANK_MAP.md`'s classification rather than
pronouncing, and prints enough for a human to judge. Widening the save-state
coverage shrinks the candidate list; whatever survives that is the interesting
part.

Usage:
    python3 tools/rom_unused.py <bitmap>...
    python3 tools/rom_unused.py <bitmap>... --min 2048     # bigger gaps only
    python3 tools/rom_unused.py <bitmap>... --tiles        # guess tile-ness
"""

from __future__ import annotations

import argparse
import os
import sys

BANK_SIZE = 0x8000


def load(paths: list[str], size: int) -> bytearray:
    """Union of the bitmaps, one bit per ROM byte."""
    out = bytearray((size + 7) // 8)
    for path in paths:
        with open(path, "rb") as fh:
            data = fh.read()
        if len(data) * 8 < size:
            print(f"{path}: bitmap covers {len(data) * 8} bytes, ROM is {size}",
                  file=sys.stderr)
        for i in range(min(len(data), len(out))):
            out[i] |= data[i]
    return out


def gaps(bits: bytearray, size: int, min_len: int):
    run_start = None
    for i in range(size):
        hit = bits[i >> 3] & (1 << (i & 7))
        if hit:
            if run_start is not None and i - run_start >= min_len:
                yield run_start, i - run_start
            run_start = None
        elif run_start is None:
            run_start = i
    if run_start is not None and size - run_start >= min_len:
        yield run_start, size - run_start


def lorom_addr(off: int) -> str:
    return f"${off // BANK_SIZE:02X}:{0x8000 + off % BANK_SIZE:04X}"


def looks_like_tiles(rom: bytes, off: int, n: int) -> bool:
    """Very rough 4bpp-ness test: SNES tile data has a wide byte spread and
    few long runs. Filler and text tables fail one or the other."""
    chunk = rom[off:off + min(n, 4096)]
    if len(chunk) < 256:
        return False
    if len(set(chunk)) < 24:               # filler, or a tiny alphabet
        return False
    longest = run = 1
    for a, b in zip(chunk, chunk[1:]):
        run = run + 1 if a == b else 1
        longest = max(longest, run)
    return longest < 64


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("bitmaps", nargs="+")
    ap.add_argument("--rom", default="metalmarines.sfc")
    ap.add_argument("--min", type=int, default=1024, help="smallest gap to report")
    ap.add_argument("--tiles", action="store_true", help="flag gaps that look like tile data")
    ap.add_argument("--top", type=int, default=40)
    args = ap.parse_args()

    with open(args.rom, "rb") as fh:
        rom = fh.read()
    size = len(rom)
    bits = load(args.bitmaps, size)

    touched = sum(bin(b).count("1") for b in bits)
    found = sorted(gaps(bits, size, args.min), key=lambda g: -g[1])
    total_gap = sum(n for _o, n in found)

    print(f"ROM {size} bytes; {touched} read across {len(args.bitmaps)} run(s) "
          f"({100.0 * touched / size:.1f}%)")
    print(f"{len(found)} unread run(s) of >= {args.min} bytes, "
          f"{total_gap} bytes total ({100.0 * total_gap / size:.1f}%)\n")

    # Per-bank summary first: a bank that is entirely unread is a different
    # kind of result from a hole inside a live one.
    banks = size // BANK_SIZE
    dead = []
    for b in range(banks):
        lo, hi = b * BANK_SIZE, (b + 1) * BANK_SIZE
        n = sum(1 for i in range(lo, hi) if bits[i >> 3] & (1 << (i & 7)))
        if n == 0:
            dead.append(b)
    if dead:
        runs, start = [], dead[0]
        for a, c in zip(dead, dead[1:] + [None]):
            if c != (a + 1 if a is not None else None):
                runs.append((start, a))
                start = c
        print("banks with nothing read at all: " + ", ".join(
            f"${a:02X}" if a == b else f"${a:02X}-${b:02X}" for a, b in runs))
        print()

    print(f"{'offset':<10}{'address':<12}{'size':>8}  note")
    for off, n in found[:args.top]:
        note = ""
        if args.tiles and looks_like_tiles(rom, off, n):
            note = "looks like tile data"
        print(f"0x{off:06X}  {lorom_addr(off):<12}{n:>8}  {note}")
    if len(found) > args.top:
        print(f"... and {len(found) - args.top} more")

    print("\nA gap is a candidate, not a finding -- see this tool's header. "
          "Cross-check\nagainst tools/map_screens.py: the screens no save state "
          "reaches account for\nmuch of this, and more captures shrink the list.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
