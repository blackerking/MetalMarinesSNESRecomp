#!/usr/bin/env python3
"""Call targets that no declared root decodes onto.

`verify_roots.py --missing` answers a related question from the analyzer's
side. This one works from `dis65816_mx`'s own decode: it collects every
`JSR`/`JSL` **taken from a decoded instruction**, not from a byte match, and
reports the targets that lie outside every declared root's instruction stream.

The distinction matters. A coverage set contains operand bytes as well as
opcodes, so scanning it for `$20`/`$22` finds things like `$00:8021`, which is
`20 52 69 67` -- the middle of "Rights" in the copyright string. A byte scan
reports 104 such phantoms; taking targets from decoded instructions leaves 2,
and both are real.

Run it to a fixpoint: declaring a target can expose the calls it makes.
"""
from __future__ import annotations

import glob
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dis65816_mx as D  # noqa: E402

CFG_GLOB = "recomp/bank0*.cfg"
ROM = "metalmarines.sfc"
CODE_BANKS = (0, 2, 3)


def main() -> int:
    rom = D.load_rom(ROM)
    facts = D.CfgFacts("recomp")
    cov = {b: set() for b in CODE_BANKS}
    calls = set()

    for path in sorted(glob.glob(CFG_GLOB)):
        bank = int(re.search(r"bank(\d+)", path).group(1), 16)
        text = open(path, encoding="utf-8", errors="replace").read()
        for m in re.finditer(
                r"^func\s+\S+\s+([0-9a-f]{4})\s+entry_mx:(\d),(\d)", text, re.M):
            try:
                w = D.Walk(rom, (bank << 16) | int(m.group(1), 16),
                           int(m.group(2)), int(m.group(3)),
                           facts=facts, memo={})
                w.run()
            except Exception:
                continue
            for line in w.lines:
                pc24, mw, xw, text_line = line
                b2 = (pc24 >> 16) & 0xFF
                call = re.search(r"JS([LR]) \$([0-9A-F]{4,6})", text_line)
                if call:
                    v = int(call.group(2), 16)
                    tb, ta = (((v >> 16) & 0xFF, v & 0xFFFF)
                              if call.group(1) == "L" else (b2, v))
                    if tb in CODE_BANKS and ta >= 0x8000:
                        calls.add((tb, ta))
                if b2 not in cov:
                    continue
                off = D.lorom_off(pc24)
                if off is None:
                    continue
                try:
                    ln = D.op_len(D.OPCODES[rom[off]][1], mw, xw)
                except Exception:
                    ln = 2
                for k in range(ln):
                    cov[b2].add((pc24 + k) & 0xFFFF)

    missing = [(b, t) for b, t in sorted(calls) if t not in cov[b]]
    print("%d call target(s) taken from decoded instructions; "
          "%d outside every declared root" % (len(calls), len(missing)))
    for b, t in missing:
        off = b * 0x8000 + t - 0x8000
        print("  $%02X:%04X   first bytes %s"
              % (b, t, " ".join("%02x" % rom[off + k] for k in range(6))))
    if missing:
        print("\ncfg lines to consider (verify each is really an entry first):")
        for b, t in missing:
            print("  func fn_%02x%04x  %04x  entry_mx:0,0" % (b, t, t))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
