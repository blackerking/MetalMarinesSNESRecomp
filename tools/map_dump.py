#!/usr/bin/env python3
"""Dump a stage map from the ROM -- see `docs/MAP_FORMAT.md`.

A map is 4096 bytes: two islands, each a 32x32 grid of 16-bit cells, with
byte 0 the elevation (0-3) and byte 1 the terrain tile id (7 bits).

Stage 20 is deliberately refused: `Stage_LoadAndInit` diverts it to `$01:E000`,
which is not in map format. Passing --raw dumps it anyway.

Usage:
    python3 tools/map_dump.py --stage 0
    python3 tools/map_dump.py --stage 9 --field elevation
    python3 tools/map_dump.py --all --stats
"""

from __future__ import annotations

import argparse
from collections import Counter

WATER_ID = 0x16
CELLS = 2048
SIDE = 32
CLASS_TABLE = 0x8176          # bank $03


def map_offset(stage: int) -> tuple[int, str]:
    """File offset of a stage's map, and how the ROM addresses it."""
    if stage >= 20:
        return 0x00E000, "$01:E000 (special case -- not map format)"
    bank = 0x04 if stage < 8 else (0x05 if stage < 16 else 0x06)
    addr = 0x8000 + (stage & 7) * 0x1000
    return bank * 0x8000 + (addr - 0x8000), f"${bank:02X}:{addr:04X}"


def cells(rom: bytes, off: int):
    d = rom[off:off + 0x1000]
    return [(d[i * 2], d[i * 2 + 1]) for i in range(CELLS)]


def render(grid, half: int, field: str) -> list[str]:
    sub = grid[half * 1024:(half + 1) * 1024]
    if field == "elevation":
        return ["".join("." if e == 0 else str(e) for e, _ in sub[r * SIDE:(r + 1) * SIDE])
                for r in range(SIDE)]
    ramp = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"
    order = [v for v, _ in Counter(t for _, t in sub).most_common()]
    sym = {v: ("~" if v == WATER_ID else ramp[min(i, len(ramp) - 1)])
           for i, v in enumerate(order)}
    return ["".join(sym[t] for _, t in sub[r * SIDE:(r + 1) * SIDE]) for r in range(SIDE)]


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--rom", default="metalmarines.sfc")
    ap.add_argument("--stage", type=int, default=0)
    ap.add_argument("--all", action="store_true", help="every stage")
    ap.add_argument("--field", choices=("terrain", "elevation"), default="terrain")
    ap.add_argument("--stats", action="store_true", help="counts instead of pictures")
    ap.add_argument("--raw", action="store_true", help="dump stage 20 anyway")
    args = ap.parse_args()

    with open(args.rom, "rb") as fh:
        rom = fh.read()

    stages = range(21) if args.all else [args.stage]
    for st in stages:
        off, where = map_offset(st)
        print(f"\n=== stage {st}  {where}  file 0x{off:06X} ===")
        if st >= 20 and not args.raw:
            print("  not in map format -- see docs/MAP_FORMAT.md; pass --raw to dump anyway")
            continue
        grid = cells(rom, off)
        if args.stats:
            elev = Counter(e for e, _ in grid)
            water = sum(1 for _, t in grid if t == WATER_ID)
            print(f"  elevation {dict(sorted(elev.items()))}")
            print(f"  water {water}/{CELLS} ({100*water//CELLS}%), "
                  f"{len(set(t for _, t in grid))} distinct terrain ids")
            continue
        for half in (0, 1):
            print(f"  island {half}  ($7E:{0x7000 + half*0x800:04X})")
            for line in render(grid, half, args.field):
                print("    " + line)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
