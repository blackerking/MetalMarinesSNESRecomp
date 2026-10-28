#!/usr/bin/env python3
"""Correlate dispatch-table entries with the save states that reach them.

Every screen in this game is entered through `JMP (table,X)` on a direct-page
selector — `dp $80` for the top-level screen mode, `$82` and `$84` for the
sub-mode levels below it. `tools/recover_dispatch.py` recovers *which* targets
a table holds. This answers the other half: **which of them are which screen**.

The method is correlation, not disassembly. A save state is a known situation
— "the map view", "selecting a weapon" — so the table entries a run spends its
frames in are that situation's handlers. One run tells you little; nine runs
that each sit in a different entry tell you a lot, and the entries no run ever
reaches tell you which parts of the game the captures do not cover, which is
just as useful.

That last point is the reason to keep re-running this. An entry with zero hits
is not dead code; it is a gap in the save states.

Usage:
    python3 tools/map_screens.py <census-log>...
    python3 tools/map_screens.py <census-log>... --site 00:867A
"""

from __future__ import annotations

import argparse
import collections
import os
import re
import sys

DISPATCH_RE = re.compile(
    r"^dispatch \$(?P<b>[0-9A-Fa-f]{2}):(?P<a>[0-9A-Fa-f]{4})\s+"
    r"via=\$(?P<sb>[0-9A-Fa-f]{2}):(?P<sa>[0-9A-Fa-f]{4})\S*\s+lands=(?P<n>\d+)")
CFG_DISPATCH_RE = re.compile(
    r"^\s*indirect_dispatch\s+([0-9A-Fa-f]{1,4})\s+(\d+)\s+\S+[^\n]*?targets:([0-9A-Fa-f,]+)",
    re.M)
CFG_NAME_RE = re.compile(r"^\s*(?:name\s+([0-9A-Fa-f]{6})\s+(\S+)|func\s+(\S+)\s+([0-9A-Fa-f]{4}))",
                         re.M)


def tables(cfg_dir: str) -> dict[int, list[int]]:
    """{dispatch site pc24: [target pc24]} from the cfgs."""
    out: dict[int, list[int]] = {}
    if not os.path.isdir(cfg_dir):
        return out
    for fn in sorted(os.listdir(cfg_dir)):
        m = re.fullmatch(r"bank([0-9a-f]{2})\.cfg", fn)
        if not m:
            continue
        bank = int(m.group(1), 16)
        text = open(os.path.join(cfg_dir, fn), encoding="utf-8").read()
        for site, _n, tl in CFG_DISPATCH_RE.findall(text):
            out[(bank << 16) | int(site, 16)] = [int(t, 16) for t in tl.split(",") if t]
    return out


def names(cfg_dir: str) -> dict[int, str]:
    out: dict[int, str] = {}
    if not os.path.isdir(cfg_dir):
        return out
    for fn in sorted(os.listdir(cfg_dir)):
        m = re.fullmatch(r"bank([0-9a-f]{2})\.cfg", fn)
        if not m:
            continue
        bank = int(m.group(1), 16)
        for addr, nm, fnm, fpc in CFG_NAME_RE.findall(
                open(os.path.join(cfg_dir, fn), encoding="utf-8").read()):
            if addr:
                out[int(addr, 16)] = nm
            else:
                out[(bank << 16) | int(fpc, 16)] = fnm
    return out


def landings(paths: list[str]) -> dict[int, dict[int, dict[str, int]]]:
    out: dict[int, dict[int, dict[str, int]]] = collections.defaultdict(dict)
    for path in paths:
        run = os.path.splitext(os.path.basename(path))[0]
        run = re.sub(r"^mx[_-]?", "", run)
        with open(path, encoding="utf-8", errors="replace") as fh:
            for line in fh:
                m = DISPATCH_RE.match(line)
                if not m:
                    continue
                site = (int(m.group("sb"), 16) << 16) | int(m.group("sa"), 16)
                tgt = (int(m.group("b"), 16) << 16) | int(m.group("a"), 16)
                out[site].setdefault(tgt, {})[run] = int(m.group("n"))
    return out


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("logs", nargs="+")
    ap.add_argument("--cfg-dir", default="recomp")
    ap.add_argument("--site", help="only this dispatch site, e.g. 00:867A")
    args = ap.parse_args()

    tabs = tables(args.cfg_dir)
    if not tabs:
        print(f"no indirect_dispatch tables in {args.cfg_dir} -- run "
              f"tools/recover_dispatch.py first", file=sys.stderr)
        return 1
    seen = landings(args.logs)
    nm = names(args.cfg_dir)

    want = None
    if args.site:
        a = args.site.replace("$", "")
        want = (int(a[:2], 16) << 16) | int(a[3:], 16)

    total_gaps = 0
    for site in sorted(tabs):
        if want is not None and site != want:
            continue
        entries = tabs[site]
        runs_here = seen.get(site, {})
        covered = sum(1 for t in entries if t in runs_here)
        print(f"\n=== $%02X:%04X — %d entries, %d reached, %d never ===" % (
            site >> 16, site & 0xFFFF, len(entries), covered, len(entries) - covered))
        print(f"{'idx':<4}{'target':<12}{'hits':>9}  {'name':<26}reached by")
        for i, t in enumerate(entries):
            got = runs_here.get(t, {})
            tot = sum(got.values())
            who = ", ".join(f"{k}({v})" for k, v in
                            sorted(got.items(), key=lambda kv: -kv[1])) or "-- never --"
            print(f"{i:<4}${t >> 16:02X}:{t & 0xFFFF:04X}   {tot:>9}  "
                  f"{nm.get(t, ''):<26}{who}")
        total_gaps += len(entries) - covered

    print(f"\n{total_gaps} table entr(ies) no capture reaches. Each is a screen "
          f"or sub-mode\nthe save states do not cover -- not dead code.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
