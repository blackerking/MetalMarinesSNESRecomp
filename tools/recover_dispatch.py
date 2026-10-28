#!/usr/bin/env python3
"""Recover `JMP (table,X)` dispatch tables from the ROM into cfg directives.

Every screen and sub-mode in this game is entered through one idiom, and it is
a **call**, not a jump:

    LDA $80          ; mode selector in direct page
    ASL A
    TAX
    PER $867C        ; push a return address...
    JMP ($8683,X)    ; ...then jump through the table

Static analysis cannot follow the `JMP`, so without an `indirect_dispatch`
directive the entire per-screen half of the game is not merely uncompiled --
it is invisible. And the handlers, being entered by jump, are equally invisible
to a JSR/JSL census, so `MM_MX_CENSUS`'s indirect-JMP landings are what tell
you the sites exist in the first place.

## Getting the extent right matters in both directions

The emitted code switches on the *loaded pointer* and sends anything unlisted
to a `default:` that logs an out-of-bounds dispatch and **skips the handler**.
So:

  too short   a real handler is silently not executed.
  too long    the decoder treats whatever follows the table as code. If that
              is `$FF` filler or a run of zeros, it poisons every function that
              reaches it.

Both were hit here. The extent rule is: read entries until the table reaches
the lowest target that lies *after* it -- targets *below* the table are legal
and do occur, so a naive "lowest target" bound stops early and reports almost
nothing. That rule fitted 15 of the 16 tables exactly.

The sixteenth, `$00:D8EE`, is the one whose table sits *after* its targets.
With no forward target to bound it the rule ran on until it hit a word below
$8000, picking up `$E208` (`$FF` filler) and `$CF20` (zeros) as entries 11 and
12 -- and the decoder duly compiled filler as code. Removing those two was
worth 21 AOT-eligible functions and 1.6 points of coverage on its own.

Hence the filler check below: a target whose first bytes are all `$00` or all
`$FF` is not a handler, and the table ended before it. Do not skip it.

## The independent check: what the ROM bounds the index to

Extents recovered from *data* can be confirmed from *code*. A dispatcher that
indexes a table almost always range-checks first:

    LDA $7F0040,X / AND #$03FF / DEC A
    CMP #$000B / BCS skip          <- eleven entries, said by the ROM
    ASL A / TAX / JMP ($DA25,X)

`--check-bounds` walks each dispatch site's enclosing routine with
`dis65816_mx` and reports any small `CMP #imm` immediately followed by a
conditional branch shortly before the jump. Where that bound and the recovered
extent agree, the table is confirmed from two independent directions — exactly
the evidence that was missing when the `$00:D8EE` table silently over-ran into
filler. Where they disagree, believe the code.

Both constraints on the match matter. Without them `CMP #$4000` at `$03:8083`
— a 16-bit value test with nothing to do with any table — reads as a table size
and produces a confident false disagreement.

"ROM does not range-check" is a result, not a gap. `ScreenMode_Dispatch` is the
clearest case: `LDA $80 / ASL A / TAX / PER / JMP ($8683,X)`, with nothing
stopping an out-of-range `dp $80`. For those tables the recovered extent is the
only thing keeping the dispatch in bounds, so getting it right matters more,
not less.

Usage:
    python3 tools/recover_dispatch.py <census-log>...          # report
    python3 tools/recover_dispatch.py <census-log>... --emit   # write cfgs

The census logs supply the site list (via `MM_MX_CENSUS`'s `dispatch` lines)
and the landings used to cross-check each recovered table. Everything else --
extents, targets, the `PER` return address -- is read from the ROM.
"""

from __future__ import annotations

import argparse
import collections
import os
import re
import sys

BEGIN = "# --- BEGIN recover_dispatch generated tables ---"
END = "# --- END recover_dispatch generated tables ---"
DISPATCH_RE = re.compile(
    r"^dispatch \$(?P<bank>[0-9A-Fa-f]{2}):(?P<addr>[0-9A-Fa-f]{4})\s+"
    r"via=\$(?P<sb>[0-9A-Fa-f]{2}):(?P<sa>[0-9A-Fa-f]{4})")

OP_JMP_ABSX = 0x7C
OP_PER = 0x62


class Rom:
    def __init__(self, path: str):
        with open(path, "rb") as fh:
            self.data = fh.read()

    def off(self, pc24: int) -> int:
        return ((pc24 >> 16) & 0x7F) * 0x8000 + ((pc24 & 0xFFFF) - 0x8000)

    def byte(self, pc24: int) -> int:
        o = self.off(pc24)
        return self.data[o] if 0 <= o < len(self.data) else 0

    def word(self, pc24: int) -> int:
        return self.byte(pc24) | (self.byte(pc24 + 1) << 8)

    def is_filler(self, pc24: int, n: int = 8) -> bool:
        o = self.off(pc24)
        chunk = self.data[o:o + n]
        return len(chunk) == n and len(set(chunk)) == 1 and chunk[0] in (0x00, 0xFF)


def sites_from_census(paths: list[str]) -> dict[int, set[int]]:
    """{dispatch site pc24: {observed landing pc24}}"""
    out: dict[int, set[int]] = collections.defaultdict(set)
    for path in paths:
        with open(path, encoding="utf-8", errors="replace") as fh:
            for line in fh:
                m = DISPATCH_RE.match(line)
                if m:
                    site = (int(m.group("sb"), 16) << 16) | int(m.group("sa"), 16)
                    land = (int(m.group("bank"), 16) << 16) | int(m.group("addr"), 16)
                    out[site].add(land)
    return out


def recover(rom: Rom, site: int) -> dict:
    if rom.byte(site) != OP_JMP_ABSX:
        return {"site": site, "error": f"opcode ${rom.byte(site):02X}, expected $7C"}
    bank = site & 0xFF0000
    table = bank | rom.word(site + 1)
    base = table & 0xFFFF

    entries: list[int] = []
    bound = 0x10000
    while len(entries) < 256:
        pos = base + len(entries) * 2
        if pos >= bound:
            break
        value = rom.word(bank | pos)
        if value < 0x8000:                      # not a code pointer at all
            break
        if rom.is_filler(bank | value):         # past the end: filler, not a handler
            break
        if value > base:
            bound = min(bound, value)
        entries.append(value)

    # `PER` immediately before the JMP makes this a call: handlers RTS to the
    # pushed address plus one.
    ret = None
    per = site - 3
    if rom.byte(per) == OP_PER:
        rel = rom.word(per + 1)
        if rel >= 0x8000:
            rel -= 0x10000
        ret = ((per + 3 + rel) + 1) & 0xFFFF

    return {"site": site, "table": table, "entries": entries, "return": ret,
            "mode": "ptrcall" if ret is not None else "ptrtail"}


def directive(rec: dict) -> str:
    bank = rec["site"] >> 16
    tgts = ",".join(f"{bank:02x}{t:04x}" for t in rec["entries"])
    line = (f"indirect_dispatch {rec['site'] & 0xFFFF:04x} {len(rec['entries'])} "
            f"{rec['mode']} targets:{tgts}")
    if rec["return"] is not None:
        line += f" return:{rec['return']:04x}"
    return line


def rewrite(path: str, lines: list[str]) -> None:
    text = open(path, encoding="utf-8").read()
    block = "\n".join([
        BEGIN,
        "# Written by tools/recover_dispatch.py. Extents and targets are read",
        "# from the ROM; the census only supplies the site list and the landings",
        "# used to cross-check. Do not hand-edit -- fix the tool.",
        *lines, END]) + "\n"
    if BEGIN in text:
        head, rest = text.split(BEGIN, 1)
        text = head + block + rest.split(END, 1)[1].lstrip("\n")
    else:
        text = text.rstrip("\n") + "\n\n" + block
    open(path, "w", encoding="utf-8", newline="\n").write(text)


BRANCH_AFTER_CMP = ("BCS", "BCC", "BEQ", "BNE")
# A dispatch index bound is necessarily a small number, and the check sits
# immediately before the jump. Both limits are needed: without them any
# 16-bit comparison in the routine reads as a table size.
MAX_PLAUSIBLE_BOUND = 64
BOUND_SEARCH_BYTES = 48


def rom_bound(rom_bytes: bytes, site: int, cfg_dir: str) -> tuple[int, int] | None:
    """(bound, pc of the CMP) the ROM checks the dispatch index against.

    Walks the routine that contains the site and looks for `CMP #imm` followed
    by a conditional branch, taking the last one before the jump. Returns None
    when no enclosing root is declared or no such check is found -- absence of
    a bound is not evidence of anything.
    """
    try:
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        from dis65816_mx import CfgFacts, Walk, OPS
    except ImportError:
        return None

    bank = site >> 16
    # Nearest declared root at or before the site, in the same bank.
    roots: list[tuple[int, int, int]] = []
    path = os.path.join(cfg_dir, f"bank{bank:02x}.cfg")
    if not os.path.exists(path):
        return None
    for m in re.finditer(r"^\s*func\s+\S+\s+([0-9A-Fa-f]{4})\s+entry_mx:([01]),([01])",
                         open(path, encoding="utf-8").read(), re.M):
        pc = (bank << 16) | int(m.group(1), 16)
        if pc <= site:
            roots.append((pc, int(m.group(2)), int(m.group(3))))
    if not roots:
        return "no-root"
    start, m_, x_ = max(roots)
    if site - start > 0x400:              # too far to plausibly be the same routine
        return "no-root"

    facts = CfgFacts(cfg_dir)
    w = Walk(rom_bytes, start, m_, x_, facts=facts)
    w.run()
    best = None
    lines = sorted(w.lines)
    for i, (pc, mm, xx, text) in enumerate(lines):
        if pc >= site or not text.startswith("CMP #"):
            continue
        if i + 1 >= len(lines) or lines[i + 1][3].split()[0] not in BRANCH_AFTER_CMP:
            continue
        value = int(text.split("#$")[1], 16)
        # An index bound is small and sits just before the jump. Without both
        # constraints this picks up unrelated comparisons -- `CMP #$4000` at
        # $03:8083 is a 16-bit value test, not a table size, and taking it at
        # face value produced a confident false "DISAGREES".
        if not (1 <= value <= MAX_PLAUSIBLE_BOUND):
            continue
        if site - pc > BOUND_SEARCH_BYTES:
            continue
        best = (value, pc)
    return best        # None here means: walked it, the ROM does not range-check


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("logs", nargs="+", help="MM_MX_CENSUS logs")
    ap.add_argument("--rom", default="metalmarines.sfc")
    ap.add_argument("--cfg-dir", default="recomp")
    ap.add_argument("--emit", action="store_true")
    ap.add_argument("--check-bounds", action="store_true",
                    help="cross-check each recovered extent against the range "
                         "check the ROM performs before the jump")
    args = ap.parse_args()

    rom = Rom(args.rom)
    sites = sites_from_census(args.logs)
    if not sites:
        print("no `dispatch` lines found -- was MM_MX_CENSUS set?", file=sys.stderr)
        return 1

    by_bank: dict[int, list[str]] = collections.defaultdict(list)
    print(f"{'site':<11}{'table':<8}{'n':<5}{'mode':<9}{'landings':<10}check")
    problems = 0
    for site in sorted(sites):
        rec = recover(rom, site)
        if "error" in rec:
            print(f"${site >> 16:02X}:{site & 0xFFFF:04X}   {rec['error']}")
            problems += 1
            continue
        observed = sites[site]
        missing = sorted(o & 0xFFFF for o in observed if (o & 0xFFFF) not in rec["entries"])
        end = (rec["table"] & 0xFFFF) + len(rec["entries"]) * 2
        note = "ok" if not missing else (
            "MISSING " + ",".join(f"{m:04X}" for m in missing))
        if missing:
            problems += 1
        bound_note = ""
        if args.check_bounds:
            b = rom_bound(rom.data, site, args.cfg_dir)
            if b == "no-root":
                bound_note = "   bound: no enclosing root declared"
            elif b is None:
                # A real finding, not a gap: nothing stops an out-of-range
                # selector here, so the recovered extent is the only thing
                # keeping the dispatch in bounds.
                bound_note = "   bound: ROM does not range-check"
            elif b[0] == len(rec["entries"]):
                bound_note = f"   bound: CMP #${b[0]:X} at ${b[1] & 0xFFFF:04X} CONFIRMS"
            else:
                bound_note = (f"   bound: CMP #${b[0]:X} at ${b[1] & 0xFFFF:04X} "
                              f"DISAGREES with {len(rec['entries'])}")
                problems += 1
        print(f"${site >> 16:02X}:{site & 0xFFFF:04X}   ${rec['table'] & 0xFFFF:04X}   "
              f"{len(rec['entries']):<5}{rec['mode']:<9}{len(observed):<10}"
              f"ends ${end:04X}, {note}{bound_note}")
        by_bank[site >> 16].append(directive(rec))

    print(f"\n{sum(len(v) for v in by_bank.values())} table(s), {problems} problem(s)")
    if not args.emit:
        print("dry run -- pass --emit to write")
        return 1 if problems else 0
    for bank, lines in sorted(by_bank.items()):
        path = os.path.join(args.cfg_dir, f"bank{bank:02x}.cfg")
        if os.path.exists(path):
            rewrite(path, lines)
            print(f"wrote {len(lines)} to {path}")
    return 1 if problems else 0


if __name__ == "__main__":
    raise SystemExit(main())
