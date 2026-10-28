#!/usr/bin/env python3
"""Locate a screen's tilemaps in the ROM by matching them against live VRAM.

Metal Marines has no string table. Text is baked into tilemaps as runs of
tile indices, where the tiles themselves are word fragments from a packed
per-screen subset font -- the label "PRICE" is five tiles, $94-$98, not five
letters. See docs/ROM_MAP.md.

That makes "where is this text in the ROM" hard to answer by searching for
letters, but easy to answer the other way round: capture VRAM while the
screen is on-screen, take the tilemap rows the PPU is actually displaying,
and search the ROM for the same bytes. SNES tilemap entries are 16-bit
(low = tile index bits 0-7, high = flip/priority/palette + index bits 8-9),
so a row of on-screen text is a very distinctive byte pattern -- long runs of
consecutive indices sharing one attribute byte.

Capture VRAM with:
    MM_DUMP_AT=<frame> MM_VRAM_DUMP_PATH=v.bin ./MetalMarinesSNESRecomp ...

Then:
    python tools/find_tilemaps.py v.bin
    python tools/find_tilemaps.py v.bin --min-run 8
    python tools/find_tilemaps.py --pattern 94,95,96,97,98   # no VRAM needed

The last form finds a known label directly: the base-deployment "PRICE" label
is tiles $94-$98, so `94 ?? 95 ?? 96 ?? 97 ?? 98 ??` finds that tilemap
directly.
"""
import argparse
import sys

TILEMAP_BASES = range(0, 0x10000, 0x800)   # BG map bases are 2KB-aligned

# Two full A-Z fonts sit in the base-deployment screen's VRAM, read straight
# off the tile sheet: row $2 reads "CDEFGHIJKLMNOPQR", so $20 is 'C' and 'A'
# lands on $1E; the second font starts four rows later at $3C. Both run
# contiguously A..Z with no gaps.
#
# This is why the earlier "there is no string table, everything is a packed
# subset font" conclusion was too pessimistic. It is true of the *labels* --
# MAP, WAR FUNDS, ENERGY, PRICE and TIME are each pre-composed multi-tile
# artwork, which is what the $94-$98 "PRICE" run is -- but anything drawn
# with these fonts is one tile per letter and can be searched for as text.
FONTS = {"a": 0x1E, "b": 0x3C}


def encode(text, base):
    """Text -> tile indices. Returns None if a character isn't in the font."""
    out = []
    for ch in text.upper():
        if not ("A" <= ch <= "Z"):
            return None
        out.append(base + ord(ch) - ord("A"))
    return out


def lorom(off):
    return off // 0x8000, 0x8000 + (off % 0x8000)


def find_pattern(rom, indices):
    """Find `tile, ??, tile, ??, ...` runs. Returns [(offset, attr_bytes)]."""
    out = []
    n = len(indices)
    for i in range(len(rom) - 2 * n):
        if all(rom[i + 2 * k] == indices[k] for k in range(n)):
            attrs = {rom[i + 2 * k + 1] for k in range(n)}
            out.append((i, attrs))
    return out


def vram_runs(vram, min_run):
    """Pull runs of consecutive tile indices sharing one attribute byte."""
    runs = []
    for base in TILEMAP_BASES:
        block = vram[base:base + 0x800]
        if len(block) < 0x800:
            continue
        k = 0
        while k < 0x400:
            attr = block[k * 2 + 1]
            start = k
            while (k + 1 < 0x400
                   and block[(k + 1) * 2] == (block[k * 2] + 1) & 0xFF
                   and block[(k + 1) * 2 + 1] == attr):
                k += 1
            length = k - start + 1
            if length >= min_run:
                runs.append((base, start, [block[(start + j) * 2]
                                           for j in range(length)], attr))
            k += 1
    return runs


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("vram", nargs="?", help="VRAM dump (MM_VRAM_DUMP_PATH)")
    ap.add_argument("--rom", default="metalmarines.sfc")
    ap.add_argument("--pattern", help="comma-separated tile indices, e.g. 94,95,96")
    ap.add_argument("--text", help="find a word written in either A-Z font")
    ap.add_argument("--min-run", type=int, default=5,
                    help="shortest consecutive run to bother searching (default 5)")
    args = ap.parse_args()

    with open(args.rom, "rb") as f:
        rom = f.read()

    if args.text:
        total = 0
        for name, fbase in FONTS.items():
            idx = encode(args.text, fbase)
            if idx is None:
                sys.exit("--text takes A-Z only (the fonts have no other glyphs)")
            hits = find_pattern(rom, idx)
            total += len(hits)
            print("font %s (A=$%02X): %s -> %d hit(s)"
                  % (name, fbase, " ".join("%02x" % i for i in idx), len(hits)))
            for off, attrs in hits:
                b, a = lorom(off)
                print("    file 0x%06x = %02x:%04x   attr %s"
                      % (off, b, a, " ".join("%02x" % x for x in sorted(attrs))))
        if not total:
            print("(not found -- the label may be pre-composed artwork rather"
                  " than font text, or the tilemap may be compressed)")
        return

    if args.pattern:
        idx = [int(x, 16) for x in args.pattern.replace(" ", "").split(",")]
        hits = find_pattern(rom, idx)
        print("pattern %s -> %d hit(s)"
              % (" ".join("%02x ??" % i for i in idx), len(hits)))
        for off, attrs in hits:
            b, a = lorom(off)
            print("  file 0x%06x = %02x:%04x   attr %s"
                  % (off, b, a, " ".join("%02x" % x for x in sorted(attrs))))
        return

    if not args.vram:
        sys.exit("give a VRAM dump, or --pattern")

    with open(args.vram, "rb") as f:
        vram = f.read()

    runs = vram_runs(vram, args.min_run)
    print("%d consecutive-index run(s) of >= %d tiles in VRAM\n"
          % (len(runs), args.min_run))
    found = 0
    for base, start, idx, attr in runs:
        hits = find_pattern(rom, idx)
        if not hits:
            continue
        found += 1
        print("VRAM map $%04x + %3d : %d tiles  %s  attr %02x"
              % (base, start, len(idx),
                 " ".join("%02x" % i for i in idx[:12])
                 + (" ..." if len(idx) > 12 else ""), attr))
        for off, _ in hits[:8]:
            b, a = lorom(off)
            print("    ROM 0x%06x = %02x:%04x" % (off, b, a))
    print("\n%d of %d runs located in the ROM." % (found, len(runs)))
    if found < len(runs):
        print("Runs with no ROM hit are normally built at runtime (numbers,"
              " the redraw queue at $0400) or come from compressed data --"
              " see extract_graphics.py.")


if __name__ == "__main__":
    main()
