#!/usr/bin/env python3
"""Which WRAM addresses the compiled code uses, who uses them, and which the
docs explain -- decomp_status.py's question asked of variables instead of
routines.

    python tools/ram_xref.py                     # unified tier, undocumented first
    python tools/ram_xref.py --tier stock --limit 40
    python tools/ram_xref.py --addr 1d08 0f00    # every site, with its routine

Every compiled routine variant in the tier's manifest is walked with
tools/dis65816_mx.py at the width it is compiled for, and each instruction
whose operand names a WRAM address is recorded against that routine:

    long  `$7E:xxxx` / `$7F:xxxx` -- exact, whatever DB and D hold.
    abs   an absolute operand below `$2000` -- the low-WRAM mirror in every
          bank this game runs code and data from (DB `$00`-`$3F`, `$80`-`$BF`,
          `$7E`). A routine running with DB = `$7F` would mean `$7F:0xxx`
          instead; none is known to touch low addresses that way.
    dp    a direct-page operand, only with `--dp`, and only from routines that
          do not move D themselves. D is not always 0 (RAM_MAP.md lists the
          bases, and some are pointers set by the caller), so a dp reading
          stays a hint.

An indexed absolute below `$0100` -- `LDA $003A,X` -- is left out too unless
`--fields` asks for it: this game reaches struct fields that way, with X
holding the struct's address, so the operand is an offset, not page 0.
Absolute operands from `$2000` up are left out: below `$8000` they are I/O,
and above it ROM tables unless DB is `$7E`/`$7F`, which this walk does not
track. Indexed and indirect forms are recorded at their base address.

"Documented" is read from the docs as written: `$7E:1D08`, `$7E1D08`,
`$1D08` (low WRAM), `$00:1D08`, `dp $80`, `$7E1000/1001`, and a range
`$7E:1500`-`$7E:15FF` covers what lies in it where it heads a table row or a
section -- in prose a range is usually a remark. RAM_MAP.md is the map;
an address only another doc explains is reported as such -- the cheapest
ones to move into it.
"""
from __future__ import annotations

import argparse
import collections
import glob
import json
import os
import re
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import dis65816_mx as d  # noqa: E402
import decomp_status as ds  # noqa: E402

TIERS = {
    "stock": ("metalmarines.sfc", "recomp", "src/gen"),
    "unified": ("metalmarines_unified.sfc", "recomp-unified", "src/gen-unified"),
    "enhanced": ("metalmarines_enhanced.sfc", "recomp-enhanced", "src/gen-enhanced"),
}

WRITES = {"STA", "STX", "STY", "STZ"}
MODIFIES = {"INC", "DEC", "ASL", "LSR", "ROL", "ROR", "TSB", "TRB"}
NOT_DATA = {"JMP", "JSR", "JML", "JSL", "PEA", "PER", "BRL", "MVN", "MVP"}
ABS_MODES = {"abs", "absx", "absy"}
LONG_MODES = {"long", "longx"}
DP_MODES = {"dp", "dpx", "dpy", "idp", "idx", "idy", "ldp", "ldy"}
MOVES_D = {"TCD", "PLD"}


def wram(addr24: int) -> str:
    return f"${addr24 >> 16:02X}:{addr24 & 0xFFFF:04X}"


def accesses(rom, facts, pc, m, x, want_dp, want_fields=False):
    """(addr24, kind, access, site, text) for every WRAM operand in one variant."""
    w = d.Walk(rom, pc, m, x, facts=facts)
    w.run()
    moves_d = any(d.OPS[w.byte(site)][0] in MOVES_D for site, *_ in w.lines)
    out = []
    for site, lm, lx, text in w.lines:
        mnem, mode = d.OPS[w.byte(site)]
        if mnem in NOT_DATA:
            continue
        rw = "W" if mnem in WRITES else "M" if mnem in MODIFIES else "R"
        if mode in LONG_MODES:
            bank, lo = w.byte(site + 3), w.word(site + 1)
            if bank is None or lo is None:
                continue
            bank &= 0xFF
            if bank in (0x7E, 0x7F):
                out.append(((bank << 16) | lo, "long", rw, site, text))
            elif (bank & 0x7F) < 0x40 and lo < 0x2000:
                out.append((0x7E0000 | lo, "long", rw, site, text))
        elif mode in ABS_MODES:
            lo = w.word(site + 1)
            if lo is None or lo >= 0x2000:
                continue
            if mode != "abs" and lo < 0x100 and not want_fields:
                continue          # `LDA $003A,X`, X a struct pointer: field +$3A
            out.append((0x7E0000 | lo, "abs", rw, site, text))
        elif want_dp and mode in DP_MODES and not moves_d:
            lo = w.byte(site + 1)
            if lo is not None:
                out.append((0x7E0000 | lo, "dp", rw, site, text))
    return out


# ── what the docs explain ─────────────────────────────────────────────────
ADDR = (r"(?:\$(?P<b>7[EF]):?(?P<a>[0-9A-Fa-f]{4})"      # $7E:1D08, $7E1D08
        r"|\$(?:00|80):(?P<c>[01][0-9A-Fa-f]{3})"          # $00:1D08 (low mirror)
        r"|dp \$(?P<d>[0-9A-Fa-f]{2})(?![0-9A-Fa-f])"      # dp $80
        r"|(?<![:\w$#])\$(?P<e>[01][0-9A-Fa-f]{3})(?![0-9A-Fa-f:]))")  # $1D08, not #$0001
RANGE = re.compile(r"`?" + ADDR.replace("?P<", "?P<s") + r"`?\s*(?:-|–|to)\s*`?"
                   + ADDR + r"`?")
SINGLE = re.compile(ADDR)
SLASH = re.compile(r"\$(7[EF]):?([0-9A-Fa-f]{4})/([0-9A-Fa-f]{4})")
OFFSET = re.compile(r"\+\$([0-9A-Fa-f]{1,3})(?![0-9A-Fa-f])")
OFFSET_RANGE = re.compile(r"\+\$([0-9A-Fa-f]{1,3})`?\s*(?:-|–)\s*`?\+\$([0-9A-Fa-f]{1,3})")


def _value(m, prefix=""):
    g = lambda k: m.group(prefix + k)  # noqa: E731
    if g("a"):
        return (int(g("b"), 16) << 16) | int(g("a"), 16)
    for k in ("c", "d", "e"):
        if g(k):
            return 0x7E0000 | int(g(k), 16)
    return None


def documented(paths):
    """{addr24: set of doc names}, plus [(lo, hi, doc)] ranges."""
    exact = collections.defaultdict(set)
    ranges = []
    for path in paths:
        doc = os.path.basename(path)
        text = open(path, encoding="utf-8", errors="replace").read()
        # A range documents what lies in it only where it is the subject: a
        # table row's first cell or a heading. In prose it is usually a remark
        # ("the first 8KB, `$7E:0000`-`$7E:1FFF`") that would cover everything.
        #
        # A struct is documented as a base and field offsets: a section headed
        # `$7E:1B00` (or a paragraph led by a bold `$7E:1500`) whose `+$10`,
        # `+$0E`-`+$32` name its fields. Those count against the base until the
        # next section.
        bases: list[int] = []
        for line in text.splitlines():
            heading = line.startswith("#")
            if line.startswith("## "):
                bases = []
            if heading or line.startswith("**`$"):
                found = [v for v in (_value(m) for m in SINGLE.finditer(line)) if v]
                if found:
                    bases = found[:1] if line.startswith("**") else found
            if line.startswith("|"):
                subject = line.split("|")[1]
            elif heading:
                subject = line
            else:
                subject = None
            if subject is not None:
                for m in RANGE.finditer(subject):
                    lo, hi = _value(m, "s"), _value(m)
                    if lo is not None and hi is not None and lo <= hi and hi - lo < 0x10000:
                        ranges.append((lo, hi, doc))
            for base in bases:
                for m in OFFSET_RANGE.finditer(subject or ""):
                    lo, hi = int(m.group(1), 16), int(m.group(2), 16)
                    if lo <= hi < 0x1000:
                        ranges.append((base + lo, base + hi + 1, doc))
                for m in OFFSET.finditer(line):
                    exact[base + int(m.group(1), 16)].add(doc)
        for m in SLASH.finditer(text):
            bank = int(m.group(1), 16) << 16
            exact[bank | int(m.group(2), 16)].add(doc)
            exact[bank | int(m.group(3), 16)].add(doc)
        for m in SINGLE.finditer(text):
            v = _value(m)
            if v is not None:
                exact[v].add(doc)
    return exact, ranges


def docs_for(addr, exact, ranges):
    got = set(exact.get(addr, ()))
    for lo, hi, doc in ranges:
        if lo <= addr <= hi:
            got.add(doc)
    return got


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--tier", choices=sorted(TIERS), default="unified")
    ap.add_argument("--dp", action="store_true",
                    help="also count direct-page operands (D assumed 0; see above)")
    ap.add_argument("--fields", action="store_true",
                    help="also count indexed absolutes below $0100 (see above)")
    ap.add_argument("--all", action="store_true", help="list documented addresses too")
    ap.add_argument("--limit", type=int, default=60)
    ap.add_argument("--addr", nargs="+", help="print every site for these addresses")
    args = ap.parse_args()

    rom_name, cfg_dir, gen_dir = (os.path.join(ROOT, p) for p in TIERS[args.tier])
    manifest = os.path.join(gen_dir, "program_manifest.json")
    if not os.path.exists(manifest):
        print(f"ram_xref: {manifest} not found -- regen first", file=sys.stderr)
        return 2
    rom = d.load_rom(rom_name)
    facts = d.CfgFacts(cfg_dir)
    facts.load_manifest(manifest)
    addr_name, *_ = ds.load(cfg_dir, gen_dir)

    def name_of(pc):
        return (addr_name.get(pc) or addr_name.get(pc & 0x7FFFFF)
                or addr_name.get(pc | 0x800000) or f"${pc:06X}")

    uses = collections.defaultdict(lambda: collections.defaultdict(set))  # addr -> routine -> rw
    kinds = collections.defaultdict(set)
    sites = collections.defaultdict(set)
    nodes = json.load(open(manifest, encoding="utf-8"))["nodes"]
    for key in nodes:
        pc, var = int(key[:6], 16), key.split(":")[1]
        routine = name_of(pc)
        for addr, kind, rw, site, text in accesses(rom, facts, pc, int(var[1]),
                                                   int(var[3]), args.dp, args.fields):
            uses[addr][routine].add(rw)
            kinds[addr].add(kind)
            sites[addr].add((site, text, routine))

    if args.addr:
        for a in args.addr:
            v = d.parse_addr(a)
            v = v if v > 0xFFFF else 0x7E0000 | v
            print(f"{wram(v)}: {len(uses.get(v, {}))} routine(s)")
            for site, text, routine in sorted(sites.get(v, ())):
                print(f"  ${site:06X}  {text:<22} {routine}")
        return 0

    paths = sorted(glob.glob(os.path.join(ROOT, "docs", "*.md")))
    exact, ranges = documented(paths)
    rows = []
    in_map = elsewhere = nowhere = 0
    in_ram_map = {a for a, docs in exact.items() if "RAM_MAP.md" in docs}
    in_ram_map |= {lo for lo, _, doc in ranges if doc == "RAM_MAP.md"}
    for addr, by in uses.items():
        docs = docs_for(addr, exact, ranges)
        # `LDA $1501 / AND #$FF00` is the house's off-by-one word read
        # (RAM_MAP.md): the high byte is the field at $1502. A read-only odd
        # address whose neighbour above is documented counts as that field.
        if not docs and addr & 1 and all(s <= {"R"} for s in by.values()):
            docs = {d_ + " (+1 read)" for d_ in docs_for(addr + 1, exact, ranges)}
        if any(d_.startswith("RAM_MAP.md") for d_ in docs):
            in_map += 1
            where = "RAM_MAP" + (" (+1 read)" if "RAM_MAP.md" not in docs else "")
        elif docs:
            elsewhere += 1
            where = ",".join(sorted(x.split(".md")[0] for x in docs))
        else:
            nowhere += 1
            # The field of a documented base the docs have not reached yet
            # reads differently from a variable nobody has looked at: say so.
            near = [b for b in in_ram_map if addr - 16 < b < addr]
            where = f"near {wram(max(near))}+{addr - max(near):X}" if near else "-"
        rw = "".join(c for c in "RMW" if any(c in s for s in by.values()))
        rows.append((where.startswith("RAM_MAP"), not docs, -len(by), addr, rw, where, sorted(by)))

    print(f"ram_xref ({args.tier}): {len(uses)} WRAM addresses named by "
          f"{len(nodes)} compiled variants -- {in_map} in RAM_MAP.md, "
          f"{elsewhere} only elsewhere in docs/, {nowhere} nowhere")
    print(f"\n{'address':<9} {'kind':<9} {'rw':<3} {'n':>3}  {'documented in':<22} routines")
    shown = 0
    # Undocumented first, then explained-elsewhere; each by how many routines use it.
    for in_ram_map, _, neg, addr, rw, where, names in sorted(rows, key=lambda r: (r[0], not r[1], r[2], r[3])):
        if in_ram_map and not args.all:
            continue
        if shown >= args.limit:
            break
        more = f" +{len(names) - 4}" if len(names) > 4 else ""
        print(f"{wram(addr):<9} {'/'.join(sorted(kinds[addr])):<9} {rw:<3} {-neg:>3}  "
              f"{where[:22]:<22} {', '.join(names[:4])}{more}")
        shown += 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
