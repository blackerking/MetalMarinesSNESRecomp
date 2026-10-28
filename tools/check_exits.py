#!/usr/bin/env python3
"""Check every exit width in a tier's manifest against tools/dis65816_mx.py.

The generated code continues after each call at the exit width the manifest
records for the callee. A wrong one is a silent miscompile wherever the code
after the call depends on the width (upstream #162 is one way to get one, a
broadcast `exit_mx_at` that is true of only one entry variant another).
This proves each recorded single exit independently, per entry variant, and
reports the ones it proves *different*:

    python tools/check_exits.py --tier unified

"unknown" (the prover cannot establish an exit) is not an error -- the
prover is narrower than the analyzer in places. "disagree" is: the prover
reached a definite exit and the manifest says another. Exit status 1 then.
Each variant is proven without letting the manifest vouch for it, but with
the manifest's other exits as known -- what the generated code relies on.
"""
from __future__ import annotations

import argparse
import json
import os
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import dis65816_mx as d  # noqa: E402

TIERS = {
    "stock": ("metalmarines.sfc", "recomp", "src/gen"),
    "unified": ("metalmarines_unified.sfc", "recomp-unified", "src/gen-unified"),
    "enhanced": ("metalmarines_enhanced.sfc", "recomp-enhanced", "src/gen-enhanced"),
}


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--tier", choices=sorted(TIERS), default="stock")
    args = ap.parse_args()
    rom_name, cfg_dir, gen = (os.path.join(ROOT, p) for p in TIERS[args.tier])
    manifest = os.path.join(gen, "program_manifest.json")
    if not os.path.exists(manifest):
        print(f"check_exits: {manifest} not found -- regen first", file=sys.stderr)
        return 2

    rom = d.load_rom(rom_name)
    facts = d.CfgFacts(cfg_dir)
    facts.load_manifest(manifest)
    modes = json.load(open(manifest, encoding="utf-8"))["exit_modes"]

    agree = unknown = 0
    disagree = []
    for key, mode in sorted(modes.items()):
        pcs, mx = key.split(":")
        pc, m, x = int(pcs, 16), int(mx[1]), int(mx[3])
        recorded = (mode["m"], mode["x"])
        held = facts.variant_exits.pop((pc & 0xFFFFFF, m, x), None)
        _, detail, widths = d.prove_variant(rom, pc, m, x, facts)
        facts.variant_exits[(pc & 0xFFFFFF, m, x)] = held if held is not None else recorded
        if widths is None:
            unknown += 1
        elif widths == recorded:
            agree += 1
        else:
            disagree.append((key, recorded, widths))

    print(f"check_exits ({args.tier}): {agree} agree, {unknown} unknown, "
          f"{len(disagree)} disagree")
    for key, rec, got in disagree:
        print(f"  {key}: manifest M{rec[0]}X{rec[1]}, proven M{got[0]}X{got[1]} -- "
              f"declare `exit_mx_variant {key[:6].lower()} {key[8]} {key[10]} "
              f"{got[0]} {got[1]}` if the proof holds")
    return 1 if disagree else 0


if __name__ == "__main__":
    raise SystemExit(main())
