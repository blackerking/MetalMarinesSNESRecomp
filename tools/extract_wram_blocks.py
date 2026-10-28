#!/usr/bin/env python3
"""Find every block the WRAM decompressor expands, and pick out the text.

`extract_graphics.py` does this for the VRAM decompressor at `00:DA8B`. This
is the same idea for `00:DA4B`, which is where all four of this game's script
blocks come from -- and how two of them were found only by accident, one save
state at a time.

The call convention (see docs/SYMBOL_MAP.md) is `A` = source bank, `Y` =
source address, `X` = destination offset, `DB` = destination bank. Callers set
those with immediates shortly before the `JSL`, so walking backwards a few
instructions recovers them without running anything.

Blocks that decompress to 16-bit entries whose attribute byte is a constant
`$20` are script text; everything else is data. That single test is what
separates them, and it is what turns "find the text" from a save-state hunt
into a static sweep.

    python tools/extract_wram_blocks.py
    python tools/extract_wram_blocks.py --dump-dir extracted_assets/wram
"""
import argparse
import os
import sys

JSL = 0x22
TARGET = (0x4B, 0xDA, 0x00)          # JSL $00DA4B
LDA_IMM16 = 0xA9
LDY_IMM16 = 0xA0
LDX_IMM16 = 0xA2

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from decompress import decompress            # noqa: E402


def lorom(off):
    return off // 0x8000, 0x8000 + (off % 0x8000)


def call_sites(rom):
    out = []
    for i in range(len(rom) - 4):
        if rom[i] == JSL and tuple(rom[i + 1:i + 4]) == TARGET:
            out.append(i)
    return out


def scan_back(rom, jsl_off, window=48):
    """Recover A/Y/X immediates set shortly before the call.

    Deliberately simple: look for the three 16-bit immediate loads in the
    bytes before the JSL and take the last of each. Callers here set them
    close together, and a wrong guess is harmless because the result is
    validated by whether the block decompresses to anything sane.
    """
    a = y = x = None
    start = max(0, jsl_off - window)
    i = start
    while i < jsl_off:
        op = rom[i]
        if op in (LDA_IMM16, LDY_IMM16, LDX_IMM16) and i + 2 < jsl_off:
            val = rom[i + 1] | (rom[i + 2] << 8)
            if op == LDA_IMM16:
                a = val
            elif op == LDY_IMM16:
                y = val
            else:
                x = val
            i += 3
            continue
        i += 1
    return a, y, x


def looks_like_text(block, sample=512):
    """16-bit entries with a constant $20 attribute -- the script signature."""
    n = min(len(block) // 2, sample)
    if n < 32:
        return False
    attrs = [block[2 * k + 1] for k in range(n)]
    return attrs.count(0x20) >= n * 0.95


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--rom", default="metalmarines.sfc")
    ap.add_argument("--dump-dir")
    args = ap.parse_args()

    with open(args.rom, "rb") as f:
        rom = f.read()
    sites = call_sites(rom)
    print("%d call sites of JSL $00DA4B\n" % len(sites))

    seen = {}
    for site in sites:
        a, y, x = scan_back(rom, site)
        if a is None or y is None:
            continue
        bank = a & 0xFF
        if not (0 <= bank < len(rom) // 0x8000) or y < 0x8000:
            continue
        src = bank * 0x8000 + (y - 0x8000)
        if src in seen or src >= len(rom):
            continue
        try:
            block, end = decompress(rom, src, max_out=0x10000)
        except Exception:
            continue
        if len(block) < 64:
            continue
        seen[src] = (bank, y, x, len(block), end - src, looks_like_text(block))

    print("%-11s %-9s %-9s %8s %8s  %s"
          % ("call", "source", "dest", "in", "out", "kind"))
    for src in sorted(seen):
        bank, y, x, out_n, in_n, is_text = seen[src]
        print("0x%06x  %02X:%04X   $7F%04X  %8d %8d  %s"
              % (src, bank, y, x or 0, in_n, out_n,
                 "TEXT" if is_text else "data"))
        if args.dump_dir:
            os.makedirs(args.dump_dir, exist_ok=True)
            name = "%02x_%04x%s.bin" % (bank, y, "_text" if is_text else "")
            block, _ = decompress(rom, src, max_out=0x10000)
            with open(os.path.join(args.dump_dir, name), "wb") as f:
                f.write(block)

    n_text = sum(1 for v in seen.values() if v[5])
    print("\n%d distinct blocks, %d of them text." % (len(seen), n_text))


if __name__ == "__main__":
    main()
