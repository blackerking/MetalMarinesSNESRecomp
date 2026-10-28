#!/usr/bin/env python3
"""Which declared routine actually contains an address?

Twice in this project an address was attributed to the wrong routine by taking
the nearest preceding entry in the symbol list. That heuristic is wrong
whenever a short routine is followed by an undeclared one -- and this ROM is
full of short routines that end in `RTS` a few bytes after their entry.

This tool decodes each declared root and reports the ones whose instruction
stream actually reaches the queried address.

    tools/owner_of.py 03a199 03a597 02ac1f
"""
from __future__ import annotations

import glob
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from dis65816_mx import CfgFacts, Walk, load_rom  # noqa: E402

CFG_GLOB = "recomp/bank0*.cfg"
ROM = "metalmarines.sfc"


def roots() -> list[tuple[int, str, int, int]]:
    """(pc24, name, m, x) for every declared func."""
    out = []
    for path in sorted(glob.glob(CFG_GLOB)):
        bank = int(path[-6:-4], 16)
        for line in open(path, encoding="utf-8", errors="replace"):
            m = re.match(r"func\s+(\S+)\s+([0-9a-f]{4})\s+entry_mx:(\d),(\d)", line)
            if not m:
                continue
            addr = int(m.group(2), 16)
            if addr < 0x8000:
                addr += 0x8000
            out.append(((bank << 16) | addr, m.group(1),
                        int(m.group(3)), int(m.group(4))))
    return out


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    rom = load_rom(ROM)
    facts = CfgFacts("recomp")
    all_roots = roots()

    for arg in sys.argv[1:]:
        q = int(arg.replace("$", "").replace(":", ""), 16)
        bank = q >> 16
        hits = []
        for pc, name, m, x in all_roots:
            if (pc >> 16) != bank or pc > q:
                continue
            try:
                w = Walk(rom, pc, m, x, facts=facts, memo={})
                w.run()
            except Exception:
                continue
            if any(line[0] == q for line in w.lines):
                hits.append((pc, name, len(w.lines)))
        print("$%02X:%04X" % (bank, q & 0xFFFF))
        if not hits:
            print("    contained in no declared routine -- "
                  "the code here is reached some other way")
        for pc, name, n in sorted(hits, key=lambda h: -h[0]):
            print("    $%02X:%04X  %-28s (%d instructions decoded)"
                  % (pc >> 16, pc & 0xFFFF, name, n))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
