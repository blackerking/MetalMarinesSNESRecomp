#!/usr/bin/env python3
"""Suggest what a routine *does*, from the addresses it touches.

The census finds hundreds of entry points; naming them one at a time by reading
disassembly is the slow part of decompiling. This narrows the search: it walks
each routine with `dis65816_mx`'s width-tracking decoder, collects every
absolute/long address it reads or writes, and scores that against a table of
known SNES hardware registers and this ROM's own mapped WRAM (`docs/RAM_MAP.md`,
`docs/SYMBOL_MAP.md`).

What comes out is **evidence, not a name**. "touches $2116/$2118, called 74x"
says a routine is a VRAM writer; it does not say which one. The intended use is
to rank the unnamed routines by how much they're executed, look at the few that
matter, and confirm by reading them -- with the evidence already gathered.

Ranking by census hit count matters more than it sounds. Metal Marines has ~400
reachable entry points and most run a handful of times; a dozen run tens of
thousands of times and those are where the game actually lives.

Usage:
    python3 tools/classify_routines.py <census-log>...
    python3 tools/classify_routines.py <census-log>... --unnamed --top 25
    python3 tools/classify_routines.py --addr 00:9437 --mx 0,0
"""

from __future__ import annotations

import argparse
import collections
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from dis65816_mx import CfgFacts, Walk, load_rom, OPS  # noqa: E402

# SNES register groups. Deliberately coarse -- the point is to say "this is a
# DMA routine", not to annotate every port.
REGIONS: list[tuple[int, int, str]] = [
    (0x2100, 0x2101, "screen/brightness"),
    (0x2101, 0x2105, "OAM setup"),
    (0x2105, 0x210D, "BG mode/tilemap"),
    (0x210D, 0x2115, "BG scroll"),
    (0x2115, 0x211A, "VRAM port"),
    (0x211A, 0x2121, "mode-7 matrix"),
    (0x2121, 0x2123, "CGRAM port"),
    (0x2123, 0x212C, "window/mask"),
    (0x212C, 0x2134, "layer enable/colour math"),
    (0x2134, 0x2140, "PPU status"),
    (0x2140, 0x2144, "APU ports"),
    (0x4200, 0x4201, "NMI/IRQ enable"),
    (0x4202, 0x4206, "hardware multiply"),
    (0x4207, 0x420C, "IRQ timers / HDMA enable"),
    (0x420B, 0x420C, "DMA trigger"),
    (0x4210, 0x4212, "NMI/IRQ flags"),
    (0x4218, 0x4220, "joypad auto-read"),
    (0x4300, 0x4380, "DMA channel setup"),
]

# Kept in step with docs/SYMBOL_MAP.md as structures are identified. A range
# that is merely *near* a known one is worse than no hint at all, so only add
# an entry once the boundary is actually established.
WRAM_HINTS: list[tuple[int, int, str]] = [
    (0x0010, 0x001A, "dp joypad mirrors"),
    (0x0020, 0x0030, "dp BG scroll shadows"),
    (0x0030, 0x0038, "dp VRAM/OAM list cursors"),
    (0x0040, 0x0046, "dp camera origin"),
    (0x0080, 0x0090, "dp screen/sub-mode selectors"),
    (0x00F0, 0x0100, "dp HDMA table"),
    (0x0300, 0x0400, "PPU shadow regs"),
    (0x0400, 0x0800, "VRAM DMA list A"),
    (0x0800, 0x0A20, "OAM shadow buffer"),
    (0x0A20, 0x0B00, "VRAM DMA list B"),
    (0x0B00, 0x0C00, "palette DMA queue"),
    (0x1000, 0x1010, "input held/edge/repeat state"),
    (0x1010, 0x1020, "VRAM queue cursors"),
    (0x1020, 0x10E0, "VRAM request ring"),
    (0x1500, 0x1600, "entity table (8 bytes each)"),
    (0x1C00, 0x1C40, "map record working copy"),
    (0x1D00, 0x1E00, "player + enemy funds/energy"),
]

SITE_RE = re.compile(r"^\$(?P<b>[0-9A-Fa-f]{2}):(?P<a>[0-9A-Fa-f]{4})\s+calls=")
DISP_RE = re.compile(r"^dispatch \$(?P<b>[0-9A-Fa-f]{2}):(?P<a>[0-9A-Fa-f]{4})\s+.*?lands=(?P<n>\d+)")
ENTRY_SEG_RE = re.compile(r"entry:(?P<seg>.*?)(?:\s{2,}(?:exit:|EXIT-DIFFERS:)|$)")
WIDTH_RE = re.compile(r"(M(\d)X(\d))=(\d+)")
# `name <24-bit addr> <friendly>` and `func <friendly> <pc16> ...`
CFG_NAME_RE = re.compile(r"^\s*name\s+([0-9A-Fa-f]{6})\s+(\S+)", re.M)
CFG_FUNC_RE = re.compile(r"^\s*func\s+(\S+)\s+([0-9A-Fa-f]{4})", re.M)

# Operand-bearing modes that name an absolute address we can classify.
ABS_MODES = {"abs", "absx", "absy", "long", "longx", "iabs", "iabsx", "labs"}
DP_MODES = {"dp", "dpx", "dpy", "idp", "idx", "idy", "ldp", "ldy"}


def census(paths: list[str]) -> dict[int, tuple[int, list[tuple[int, int]]]]:
    """{pc24: (total hits, [(m, x), ...])}"""
    hits: dict[int, int] = collections.Counter()
    widths: dict[int, set[tuple[int, int]]] = collections.defaultdict(set)
    for path in paths:
        with open(path, encoding="utf-8", errors="replace") as fh:
            for line in fh:
                m = SITE_RE.match(line) or DISP_RE.match(line)
                if not m:
                    continue
                pc = (int(m.group("b"), 16) << 16) | int(m.group("a"), 16)
                seg = ENTRY_SEG_RE.search(line[m.end():])
                if not seg:
                    continue
                for _w, mm, xx, n in WIDTH_RE.findall(seg.group("seg")):
                    hits[pc] += int(n)
                    widths[pc].add((int(mm), int(xx)))
    return {pc: (n, sorted(widths[pc])) for pc, n in hits.items()}


def cfg_names(cfg_dir: str) -> dict[int, str]:
    out: dict[int, str] = {}
    if not os.path.isdir(cfg_dir):
        return out
    for fn in sorted(os.listdir(cfg_dir)):
        m = re.fullmatch(r"bank([0-9a-f]{2})\.cfg", fn)
        if not m:
            continue
        bank = int(m.group(1), 16)
        text = open(os.path.join(cfg_dir, fn), encoding="utf-8").read()
        for addr, nm in CFG_NAME_RE.findall(text):
            out[int(addr, 16)] = nm
        for nm, pc in CFG_FUNC_RE.findall(text):
            out[(bank << 16) | int(pc, 16)] = nm
    return out


def touched(walk: Walk) -> tuple[collections.Counter, set[int]]:
    """(region label -> count, raw absolute addresses)."""
    labels: collections.Counter = collections.Counter()
    raw: set[int] = set()
    for pc, m, x, _text in walk.lines:
        op = walk.byte(pc)
        if op is None:
            continue
        mnem, mode = OPS[op]
        if mnem in ("JSR", "JSL", "JMP", "JML"):
            continue
        if mode in ABS_MODES:
            addr = walk.word(pc + 1)
        elif mode in DP_MODES:
            addr = walk.byte(pc + 1)
        else:
            continue
        if addr is None:
            continue
        raw.add(addr)
        for lo, hi, label in REGIONS:
            if lo <= addr < hi:
                labels[label] += 1
                break
        else:
            for lo, hi, label in WRAM_HINTS:
                if lo <= addr < hi:
                    labels[label] += 1
                    break
    return labels, raw


def describe(rom: bytes, facts: CfgFacts, pc: int, m: int, x: int) -> tuple[str, int]:
    w = Walk(rom, pc, m, x, facts=facts)
    w.run()
    labels, _raw = touched(w)
    if not labels:
        return "-", len(w.lines)
    return ", ".join(f"{k} x{n}" for k, n in labels.most_common(4)), len(w.lines)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("logs", nargs="*", help="MM_MX_CENSUS logs")
    ap.add_argument("--rom", default="metalmarines.sfc")
    ap.add_argument("--cfg-dir", default="recomp")
    ap.add_argument("--addr", help="classify one address instead")
    ap.add_argument("--mx", default="0,0")
    ap.add_argument("--top", type=int, default=30)
    ap.add_argument("--unnamed", action="store_true",
                    help="only routines with no semantic name yet")
    ap.add_argument("--progress", action="store_true",
                    help="how much of what the game executes is named yet")
    args = ap.parse_args()

    rom = load_rom(args.rom)
    facts = CfgFacts(args.cfg_dir or None)
    names = cfg_names(args.cfg_dir)

    if args.addr:
        a = args.addr.replace("$", "")
        pc = (int(a[:2], 16) << 16) | int(a[3:], 16) if ":" in a else int(a, 16)
        m, x = (int(v) & 1 for v in args.mx.split(","))
        what, n = describe(rom, facts, pc, m, x)
        print(f"${pc >> 16:02X}:{pc & 0xFFFF:04X}  {n} instruction(s)\n  touches: {what}")
        return 0

    if not args.logs:
        ap.error("give census logs, or --addr")
    data = census(args.logs)

    if args.progress:
        # Two numbers, and the second is the one that matters. Counting named
        # entry points treats a routine that runs twice the same as one that
        # runs 188,000 times; weighting by execution says how much of what the
        # game actually *does* is understood.
        named_n = named_hits = 0
        for pc, (hits, _w) in data.items():
            nm = names.get(pc, "")
            if nm and not re.fullmatch(r"fn_[0-9a-f]{6}", nm):
                named_n += 1
                named_hits += hits
        total_n = len(data)
        total_hits = sum(h for h, _w in data.values())
        print(f"entry points named      {named_n:>6} / {total_n:<6} "
              f"({100.0 * named_n / total_n:5.1f}%)")
        print(f"execution volume named  {named_hits:>6} / {total_hits:<6} "
              f"({100.0 * named_hits / total_hits:5.1f}%)")
        print()
        print("The second number is the useful one: entry points are not "
              "equal, and the hot ones were named first on purpose.")
        return 0
    rows = sorted(data.items(), key=lambda kv: -kv[1][0])
    shown = 0
    print(f"{'address':<11}{'hits':>9}  {'name':<28}{'insns':>6}  touches")
    for pc, (hits, widths) in rows:
        nm = names.get(pc, "")
        generic = (not nm) or re.fullmatch(r"fn_[0-9a-f]{6}", nm) is not None
        if args.unnamed and not generic:
            continue
        m, x = widths[0]
        what, n = describe(rom, facts, pc, m, x)
        print(f"${pc >> 16:02X}:{pc & 0xFFFF:04X}   {hits:>9}  {nm or '-':<28}{n:>6}  {what}")
        shown += 1
        if shown >= args.top:
            break
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
