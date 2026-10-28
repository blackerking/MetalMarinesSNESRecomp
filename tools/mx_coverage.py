#!/usr/bin/env python3
"""Cross-check MM_MX_CENSUS observations against what actually got compiled.

`mx_census_merge.py` answers "which roots can I declare". This answers the
question that actually matters afterwards: **of the (address, entry width)
pairs the game really executes, how many have an AOT body?**

Both kinds of entry point are scored -- ordinary JSR/JSL targets and the
indirect-JMP landings the per-screen dispatchers jump to -- weighted by how
often each was actually entered.

The answer is not "the declared roots". `src/gen/dispatch_v2.c` carries a
four-slot variant table per address --

    { 0x00DA8Bu, { DecompressToVram_M0X0, NULL, DecompressToVram_M1X0, NULL }, 0 },
                     M0X0          M0X1        M1X0          M1X1

-- and the decoder fills slots it discovers through call-graph edges, not just
the one the cfg root seeds. `DecompressToVram` is declared `entry_mx:0,0` yet
has an M1X0 body too, because a caller reaches it that way. Equally, an
address can be *in* the table with every slot NULL.

A NULL slot for a width the census observed is a call that runs interpreted at
runtime. `src/gen/program_manifest.json` says which of two very different
things that means, and the tool reports it, because only one is fixable by
editing a cfg:

  disposition `lle_only`   The decoder considered this variant and bailed. The
                           `reasons` list says why (`unproven_call`, `brk`,
                           `structural_poison`, ...). More roots will not help.
  absent from manifest     The decoder never considered the variant at all --
                           nothing declared it and no call edge reached it at
                           that width. Declaring a `func` root at exactly that
                           width is what closes the gap.

Declaring a root at a width the decoder already found gains nothing, which is
the trap this tool exists to avoid.

For `lle_only` gaps the tool goes one step further and names the *callee* that
blocked each one. `truncated_call_continuation` means the decoder hit a JSR/JSL
whose continuation it could not follow, because it could not work out what M/X
width that callee returns in -- usually because the callee is itself poisoned
(a `BRK` in a data region, say) and its exit is underivable. That is precisely
what `exit_mx_at` exists to supply, and the census has the answer, so the tool
prints the directive with its evidence.

Handle those suggestions with more care than the root suggestions. A wrong
`entry_mx` only costs throughput; a wrong `exit_mx_at` makes the decoder resume
callers at the wrong width, which is a correctness bug in generated code.

What comes out here is a **candidate list, not a patch**. Every line is
evidence -- the census only ever saw one exit width for that callee -- and
evidence is not proof: an unexecuted path could `SEP` and return at another
width. Run the candidates through

    python3 tools/dis65816_mx.py --verify <addr>:<m>,<x> ...

which answers the same question statically, by walking the routine with the
widths tracked, and declare only what it returns PROVEN. On the first full
batch that was 23 of 39, and all 23 agreed with the census exactly.

Usage:
    python3 tools/mx_coverage.py <census-log>... [--dispatch src/gen/dispatch_v2.c]
                                 [--manifest src/gen/program_manifest.json]
"""

from __future__ import annotations

import argparse
import collections
import json
import os
import re
import sys

SITE_RE = re.compile(r"^\$(?P<bank>[0-9A-Fa-f]{2}):(?P<addr>[0-9A-Fa-f]{4})\s+calls=(?P<calls>\d+)")
ENTRY_RE = re.compile(r"(M\dX\d)=(\d+)")
# { 0xBBAAAAu, { A, B, C, D }, N },  /* name */
ROW_RE = re.compile(
    r"\{\s*0x([0-9A-Fa-f]{6})u,\s*\{\s*([^}]*)\}\s*,\s*\d+\s*\}\s*,\s*(?:/\*\s*(\S+)\s*\*/)?")

DISPATCH_RE = re.compile(
    r"^dispatch \$(?P<bank>[0-9A-Fa-f]{2}):(?P<addr>[0-9A-Fa-f]{4})\s+.*?lands=(?P<lands>\d+)")

# The census line is:  entry: M1X0=389  exit: M1X0->M1X0=389
# Both halves spell widths the same way, so the entry counts must be read from
# the entry segment alone -- scanning the whole line double-counts every
# function whose exit width matches its entry.
ENTRY_SEG_RE = re.compile(r"entry:(?P<seg>.*?)(?:\s{2,}(?:exit:|EXIT-DIFFERS:)|$)")


def entry_counts(text: str):
    """[(width, hits)] from a census line's `entry:` segment only."""
    m = ENTRY_SEG_RE.search(text)
    if not m:
        return []
    return [(w, int(n)) for w, n in ENTRY_RE.findall(m.group("seg"))]


PAIR_RE = re.compile(r"(M\dX\d)->(M\dX\d)=(\d+)")

SLOT_ORDER = ["M0X0", "M0X1", "M1X0", "M1X1"]


def parse_census(paths: list[str]):
    """(entry_widths, jmp_landings, exit_widths, runs_seen_in) keyed by pc24

    Both kinds of entry point count. An indirect-JMP landing is not a call, so
    it carries no return contract, but it is still an address the game enters
    at a specific width and so still needs a compiled variant for that width.
    """
    out: dict[int, collections.Counter] = collections.defaultdict(collections.Counter)
    landings: set[int] = set()
    exits: dict[int, collections.Counter] = collections.defaultdict(collections.Counter)
    runs: dict[int, set[str]] = collections.defaultdict(set)
    for path in paths:
        with open(path, encoding="utf-8", errors="replace") as fh:
            for line in fh:
                m = SITE_RE.match(line)
                if m:
                    pc24 = (int(m.group("bank"), 16) << 16) | int(m.group("addr"), 16)
                    for width, n in entry_counts(line[m.end():]):
                        out[pc24][width] += n
                    runs[pc24].add(path)
                    for _e, x, n in PAIR_RE.findall(line[m.end():]):
                        exits[pc24][x] += int(n)
                    continue
                d = DISPATCH_RE.match(line)
                if d:
                    pc24 = (int(d.group("bank"), 16) << 16) | int(d.group("addr"), 16)
                    landings.add(pc24)
                    for width, n in entry_counts(line[d.end():]):
                        out[pc24][width] += n
    return out, landings, exits, runs


def parse_dispatch(path: str) -> dict[int, tuple[str, list[bool]]]:
    """{pc24: (name, [slot_filled x4])}"""
    with open(path, encoding="utf-8") as fh:
        text = fh.read()
    table: dict[int, tuple[str, list[bool]]] = {}
    for m in ROW_RE.finditer(text):
        pc24 = int(m.group(1), 16)
        slots = [s.strip() for s in m.group(2).split(",")]
        if len(slots) != 4:
            continue
        name = m.group(3) or f"bank_{pc24 >> 16:02X}_{pc24 & 0xFFFF:04X}"
        table[pc24] = (name, [s != "NULL" and s != "" for s in slots])
    return table


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("logs", nargs="+")
    ap.add_argument("--dispatch", default=os.path.join("src", "gen", "dispatch_v2.c"))
    ap.add_argument("--manifest", default=os.path.join("src", "gen", "program_manifest.json"))
    args = ap.parse_args()

    census, landings, exits, runs = parse_census(args.logs)
    if not census:
        print("no census lines found -- was MM_MX_CENSUS set?", file=sys.stderr)
        return 1
    if not os.path.exists(args.dispatch):
        print(f"{args.dispatch} not found -- run tools/regen.sh first", file=sys.stderr)
        return 1
    table = parse_dispatch(args.dispatch)
    nodes: dict = {}
    if os.path.exists(args.manifest):
        with open(args.manifest, encoding="utf-8") as fh:
            nodes = json.load(fh).get("nodes", {})
    print(f"census: {len(census)} entry points "
          f"({len(census) - len(landings)} call targets, "
          f"{len(landings)} indirect-JMP landings)   "
          f"dispatch table: {len(table)} entries   "
          f"manifest: {len(nodes)} variants\n")

    gaps: list[tuple[int, str, int, str, str, str]] = []  # pc24, width, hits, name, why, detail
    covered_calls = missed_calls = 0
    for pc24, widths in census.items():
        row = table.get(pc24)
        for width, hits in widths.items():
            filled = bool(row) and row[1][SLOT_ORDER.index(width)]
            if filled:
                covered_calls += hits
            else:
                missed_calls += hits
                node = nodes.get(f"{pc24:06X}:{width}")
                if node is None:
                    why, detail = "never decoded", "declare a root at this width"
                else:
                    why = node.get("disposition", "?")
                    reasons = collections.Counter(
                        r.split("_at_")[0] for r in node.get("reasons", []))
                    detail = ", ".join(f"{k}x{v}" for k, v in reasons.most_common(3)) or "-"
                gaps.append((pc24, width, hits, row[0] if row else "-", why, detail))

    total = covered_calls + missed_calls
    pct = 100.0 * covered_calls / total if total else 0.0
    print(f"observed entries with an AOT body for the width they were entered "
          f"at: {covered_calls}/{total} ({pct:.1f}%)\n")

    if not gaps:
        print("no gaps: every observed (address, width) pair has a compiled variant.")
        return 0

    print(f"{len(gaps)} observed (address, width) pair(s) with no compiled body, "
          f"by call volume:\n")
    print(f"{'address':<12}{'width':<7}{'hits':>9} {'kind':<5} "
          f"{'why':<15}{'name':<26}detail")
    for pc24, width, hits, name, why, detail in sorted(gaps, key=lambda g: -g[2]):
        kind = "jmp" if pc24 in landings else "call"
        print(f"${pc24 >> 16:02X}:{pc24 & 0xFFFF:04X}    {width:<7}{hits:>9} {kind:<5} "
              f"{why:<15}{name:<26}{detail}")

    actionable = sorted((g for g in gaps if g[4] == "never decoded"), key=lambda g: -g[2])
    if actionable:
        print(f"\n{len(actionable)} of those are actionable -- add to the matching "
              f"bank cfg, then regen and re-run this tool:\n")
        for pc24, width, hits, _name, _why, _d in actionable:
            m, x = int(width[1]), int(width[3])
            print(f"  func fn_{pc24 >> 16:02x}{pc24 & 0xFFFF:04x}  "
                  f"{pc24 & 0xFFFF:04x}  entry_mx:{m},{x}"
                  f"    # {hits} observed calls at this width")
    stuck = sorted((g for g in gaps if g[4] == "lle_only"), key=lambda g: -g[2])
    if not stuck:
        return 0

    print(f"\n{len(stuck)} are `lle_only`: the decoder considered them and "
          f"bailed. More roots will not help.")

    # Which callee blocked each one, and can the census answer for it?
    suggestions: dict[tuple[int, str], list[tuple[int, str, int]]] = {}
    for pc24, width, hits, _name, _why, _detail in stuck:
        node = nodes.get(f"{pc24:06X}:{width}")
        if node is None:
            continue
        blockers: set[int] = set()
        for r in node.get("reasons", []):
            if r.startswith("unproven_call_at_"):
                try:
                    blockers.add(int(r.split("_to_")[1].split("_")[0], 16))
                except (IndexError, ValueError):
                    pass
        for d in node.get("demands", []):
            if d.get("kind") in ("direct_call", "direct_tail_call"):
                tgt = (d.get("target") or {}).get("pc24")
                if isinstance(tgt, int):
                    blockers.add(tgt)
        for b in blockers:
            ex = exits.get(b)
            if not ex or len(ex) != 1:
                continue
            ex_width = next(iter(ex))
            key = (b, ex_width)
            suggestions.setdefault(key, []).append((pc24, width, hits))

    if not suggestions:
        print("No callee has a single observed exit width, so there is nothing\n"
              "to suggest -- the `detail` column names the blockers.")
        return 0

    ranked = sorted(suggestions.items(),
                    key=lambda kv: -sum(h for _p, _w, h in kv[1]))
    print(f"\n{len(ranked)} callee(s) have a single observed exit width and are "
          f"cited by a blocked variant. Verify these, then declare the ones that "
          f"come back PROVEN:\n")
    for (b, ex_width), blocked in ranked:
        ex_m, ex_x = int(ex_width[1]), int(ex_width[3])
        hits = exits[b][ex_width]
        nruns = len(runs.get(b, ()))
        who = ", ".join(f"${p >> 16:02X}:{p & 0xFFFF:04X}/{w}" for p, w, _h in blocked[:3])
        if len(blocked) > 3:
            who += f", +{len(blocked) - 3} more"
        print(f"  exit_mx_at {b >> 16:02x}{b & 0xFFFF:04x} {ex_m} {ex_x}"
              f"    # {hits} returns at {ex_width}, {nruns} run(s); unblocks {who}")
    print("\nThese are observations, not proof -- an unexecuted path could SEP and\n"
          "return at another width, and a wrong exit_mx_at is a correctness bug in\n"
          "generated code, not a throughput one. Prove them first:\n")
    print("  python3 tools/dis65816_mx.py --verify " + " ".join(
        f"{b >> 16:02x}{b & 0xFFFF:04x}:{','.join(str(int(v)) for v in (ex_width[1], ex_width[3]))}"
        for (b, ex_width), _blocked in ranked[:8]) + (" ..." if len(ranked) > 8 else ""))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
