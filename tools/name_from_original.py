#!/usr/bin/env python3
"""Name a hacked ROM's routines after the original's, by instruction shape.

The Enhanced hack rewrote the program banks wholesale, but mostly by moving
the original's code and changing parts of it; the routines are still largely
the original's. This finds, for each routine the recompiler found in the
hack (its manifest), the original routine it is, and writes the original's
name as a `symbol` line -- a name only, no new root, nothing the analysis
sees.

Three ways a routine is matched, each checked against the call graph:

* **exact** -- the same instructions, in order (the width-tracking walk of
  tools/dis65816_mx.py), comparing each opcode and the operands relocation
  cannot move: direct page, immediates below $8000, WRAM and register
  absolutes. ROM addresses and branch displacements are left out. Kept only
  when one original name fits one hack routine.
* **calls** -- a matched pair calls the same number of routines in the same
  order and agrees at every already-named position, so the unnamed callees
  correspond too.
* **fuzzy** -- the most similar instruction sequence (difflib) of 6 or more
  instructions, at least 0.8 similar and 0.1 ahead of the runner-up.

A match is dropped if any callee it names is one the original routine does
not call. Rounds of calls and fuzzy repeat until nothing changes.

    python tools/name_from_original.py            # report
    python tools/name_from_original.py --emit     # write the cfg blocks

Defaults: the original is the stock tier (recomp/, src/gen), the hack the
Enhanced tier (recomp-enhanced/, src/gen-enhanced). Regenerate the hack's
tier twice afterwards (the first regen rewrites funcs.h).
"""
from __future__ import annotations

import argparse
import collections
import difflib
import json
import os
import re
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import dis65816_mx as d  # noqa: E402

BEGIN = "# --- BEGIN name_from_original generated symbols ---"
END = "# --- END name_from_original generated symbols ---"


def func_names(cfg_dir: str) -> dict[int, str]:
    """pc24 (FastROM bit masked) -> name, from every `func` line."""
    out = {}
    for name in sorted(os.listdir(cfg_dir)):
        m = re.fullmatch(r"bank([0-9a-f]{2})\.cfg", name)
        if not m:
            continue
        bank = int(m.group(1), 16)
        text = open(os.path.join(cfg_dir, name), encoding="utf-8").read()
        for f in re.finditer(r"^func\s+(\w+)\s+([0-9a-fA-F]{4})\b", text, re.M):
            out[((bank << 16) | int(f.group(2), 16)) & 0x7FFFFF] = f.group(1)
    return out


def pseudo_routines(cfg_dir: str) -> set[str]:
    """Names the original's cfg declares but calls `not a routine` in their
    comment -- a table's overrun word read as a pointer, landing inside some
    real routine. Their instructions are that routine's tail, so a copy of
    the routine resembles them; only a table position may pair one."""
    out = set()
    for name in sorted(os.listdir(cfg_dir)):
        if not re.fullmatch(r"bank[0-9a-f]{2}\.cfg", name):
            continue
        text = open(os.path.join(cfg_dir, name), encoding="utf-8").read()
        for m in re.finditer(r"^func\s+(\w+)\s+[0-9a-fA-F]{4}\b[^#\n]*#[^\n]*\bnot a routine\b",
                             text, re.M):
            out.add(m.group(1))
    return out


def hand_symbols(cfg_dir: str) -> dict[int, str]:
    """pc24 (masked) -> name, from the `symbol` lines written by hand: every
    one outside the generated block. They are never rewritten, never given
    to another routine, and seed the matching where the original has the
    name."""
    out = {}
    for name in sorted(os.listdir(cfg_dir)):
        if not re.fullmatch(r"bank[0-9a-f]{2}\.cfg", name):
            continue
        text = open(os.path.join(cfg_dir, name), encoding="utf-8").read()
        if BEGIN in text:
            head, rest = text.split(BEGIN, 1)
            text = head + rest.split(END, 1)[1]
        for m in re.finditer(r"^symbol\s+([0-9a-fA-F]{6})\s+(\w+)", text, re.M):
            out[int(m.group(1), 16) & 0x7FFFFF] = m.group(2)
    return out


def entry_variants(manifest: str) -> dict[int, tuple[int, int]]:
    """pc24 (masked) -> one entry variant the recompiler emitted for it."""
    nodes = json.load(open(manifest, encoding="utf-8"))["nodes"]
    out = {}
    for k in sorted(nodes):
        out.setdefault(int(k[:6], 16) & 0x7FFFFF, (int(k[8]), int(k[10])))
    return out


STABLE_1 = ("imm8", "dp", "dpx", "dpy", "idp", "idx", "idy", "ldp", "ldy", "sr", "sry", "pei")


def describe(rom: bytes, facts, pc: int, mx: tuple[int, int]):
    """(fingerprint, ordered direct call targets, dispatch tables in order:
    each a list of its targets) of one routine variant."""
    w = d.Walk(rom, pc, mx[0], mx[1], facts=facts)
    w.run()
    sig, calls, tables = [], [], []
    for site, lm, lx, _ in sorted(w.lines):
        op = w.byte(site)
        mnem, mode = d.OPS[op]
        operand = None
        if mode in ("imm_m", "imm_x"):
            wide = (mode == "imm_m" and not lm) or (mode == "imm_x" and not lx)
            v = w.word(site + 1) if wide else w.byte(site + 1)
            operand = v if v is not None and v < 0x8000 else None
        elif mode in STABLE_1:
            operand = w.byte(site + 1)
        elif mode in ("abs", "absx", "absy") and mnem not in ("JMP", "JSR"):
            v = w.word(site + 1)
            operand = v if v is not None and v < 0x8000 else None
        elif mode in ("long", "longx") and mnem not in ("JML", "JSL"):
            bank = w.byte(site + 3)
            if bank in (0x7E, 0x7F):
                operand = (bank << 16) | (w.word(site + 1) or 0)
        # The hack rewrote every `PER ret-1 / JMP (table,X)` dispatch call as
        # `NOP / NOP / NOP / JSR (table,X)`: count both as the latter.
        if op == 0x62 and w.byte(site + 3) == 0x7C:
            sig.extend([(0xEA, None)] * 3)
            continue
        # (No `continue` here: the table below is still collected -- skipping
        # it hid every one of the original's dispatch tables from the
        # table-position rule until 2026-10-13.)
        sig.append((0xFC, None) if op == 0x7C and w.byte(site - 3) == 0x62 else (op, operand))
        if mode in ("iabs", "iabsx"):
            decl = facts.dispatch.get(site & 0x7FFFFF)
            targets = decl[0] if decl else w.table_targets(site)
            if targets:
                tables.append([t & 0x7FFFFF for t in targets])
        if mnem in ("JSR", "JSL") and mode in ("abs", "long"):
            t = ((site & 0xFF0000) | (w.word(site + 1) or 0)) if mode == "abs" else \
                (((w.byte(site + 3) or 0) << 16) | (w.word(site + 1) or 0))
            calls.append(t & 0x7FFFFF)
    return tuple(sig), calls, tables


def match(orig, hack, seed=None):
    """orig/hack: pc -> (sig, calls); orig also carries names. Returns
    {hack pc: (name, how)}. seed: {hack pc: (name, how)} from another walk,
    taken first where it does not clash, so its names anchor the rules."""
    onames, O = orig
    by_name = {n: pc for pc, n in onames.items()}
    H = hack

    by_sig = collections.defaultdict(set)
    for pc, n in onames.items():
        if pc in O and len(O[pc][0]) >= 3:
            by_sig[O[pc][0]].add(n)
    exact = {}
    for pc, (sig, _, _) in H.items():
        cand = by_sig.get(sig, set())
        if len(cand) == 1:
            exact[pc] = next(iter(cand))
    twice = {n for n, c in collections.Counter(exact.values()).items() if c > 1}
    mapping = {pc: n for pc, n in exact.items() if n not in twice}
    how = {pc: "exact" for pc in mapping}
    for pc, (n, h) in sorted((seed or {}).items()):
        if pc in H and pc not in mapping and n not in mapping.values():
            mapping[pc], how[pc] = n, h
    used = set(mapping.values())

    def consistent(pc, n):
        named = {mapping.get(t) for t in H[pc][1]} - {None}
        return named <= ({onames.get(t) for t in O[by_name[n]][1]} - {None})

    changed = True
    while changed:
        changed = False
        for pc, n in list(mapping.items()):
            hc, oc = H[pc][1], O[by_name[n]][1]
            if len(hc) != len(oc):
                continue
            if any(t in mapping and mapping[t] != onames.get(u) for t, u in zip(hc, oc)):
                continue
            for t, u in zip(hc, oc):
                m = onames.get(u)
                if m and t in H and t not in mapping and m not in used and consistent(t, m):
                    mapping[t], how[t] = m, "calls"
                    used.add(m)
                    changed = True
        free = [n for n in onames.values() if n not in used and by_name[n] in O]
        for pc in H:
            if pc in mapping or len(H[pc][0]) < 6:
                continue
            sm = difflib.SequenceMatcher(autojunk=False)
            sm.set_seq2(H[pc][0])
            scores = []
            for n in free:
                sig = O[by_name[n]][0]
                if abs(len(sig) - len(H[pc][0])) > max(8, len(sig) // 3):
                    continue
                sm.set_seq1(sig)
                if sm.real_quick_ratio() < 0.75 or sm.quick_ratio() < 0.75:
                    continue
                scores.append((sm.ratio(), n))
            if not scores:
                continue
            scores.sort(reverse=True)
            best, n = scores[0]
            second = scores[1][0] if len(scores) > 1 else 0.0
            if best >= 0.8 and best - second >= 0.1 and consistent(pc, n):
                mapping[pc], how[pc] = n, f"fuzzy {best:.2f}"
                used.add(n)
                free.remove(n)
                changed = True
        # aligned calls: where the hack added or dropped calls, align the two
        # call lists on their named callees; between two anchors, equally
        # long runs of unnamed hack callees and free original ones pair up
        # (each still has to look like its partner, 0.6).
        for pc, n in list(mapping.items()):
            hc, oc = H[pc][1], O[by_name[n]][1]
            if len(hc) == len(oc):
                continue
            hn = [mapping.get(t, f"?{t:06X}") for t in hc]
            on = [onames.get(u, f"!{u:06X}") for u in oc]
            sm = difflib.SequenceMatcher(None, hn, on, autojunk=False)
            for tag, i1, i2, j1, j2 in sm.get_opcodes():
                if tag != "replace" or i2 - i1 != j2 - j1:
                    continue
                for t, u in zip(hc[i1:i2], oc[j1:j2]):
                    m = onames.get(u)
                    if not m or t not in H or t in mapping or m in used:
                        continue
                    ratio = difflib.SequenceMatcher(None, O[u][0], H[t][0],
                                                    autojunk=False).ratio()
                    if ratio >= 0.6 and consistent(t, m):
                        mapping[t], how[t] = m, f"aligned {ratio:.2f}"
                        used.add(m)
                        changed = True
        # table positions: in matched routines, the n-th dispatch table of the
        # one pairs with the n-th of the other, entry by entry, as long as
        # every entry already named on both sides agrees.
        for pc, n in list(mapping.items()):
            ht, ot = H[pc][2], O[by_name[n]][2]
            for htab, otab in zip(ht, ot):
                pairs = list(zip(htab, otab))
                if any(t in mapping and onames.get(u) and mapping[t] != onames.get(u)
                       for t, u in pairs):
                    continue
                for t, u in pairs:
                    m = onames.get(u)
                    if m and t in H and t not in mapping and m not in used and consistent(t, m):
                        mapping[t], how[t] = m, "table"
                        used.add(m)
                        changed = True
        # callees -> caller: an unnamed routine whose named callees are all
        # called by exactly one free original routine, and which still looks
        # like it (0.6) -- how a routine the hack changed more than the fuzzy
        # bar allows is found, from what it calls.
        free = [n for n in onames.values() if n not in used and by_name[n] in O]
        for pc in H:
            if pc in mapping:
                continue
            named = {mapping.get(t) for t in H[pc][1]} - {None}
            if len(named) < 2:
                continue
            cands = [n for n in free
                     if named <= ({onames.get(t) for t in O[by_name[n]][1]} - {None})]
            if len(cands) != 1:
                continue
            n = cands[0]
            ratio = difflib.SequenceMatcher(None, O[by_name[n]][0], H[pc][0],
                                            autojunk=False).ratio()
            if ratio >= 0.6:
                mapping[pc], how[pc] = n, f"callers {ratio:.2f}"
                used.add(n)
                free.remove(n)
                changed = True
    for pc in [p for p, n in mapping.items() if not consistent(p, n)]:
        del mapping[pc]
    return {pc: (n, how[pc]) for pc, n in mapping.items()}


def merge(results, onames, O, H):
    """Each result in turn adds what the earlier ones lack. Where two
    disagree -- a routine named differently, or a name given to different
    routines -- the call graph decides: a contested name that a named caller
    contradicts (p named m calls t named n, but the original m does not call
    n) is dropped, and another result's candidate takes its place.
    Uncontested names stay even where the hack moved a call to another
    caller. O/H: the full fingerprints (with the manifests' widths)."""
    by_name = {n: pc for pc, n in onames.items()}
    rank = {"hand": -1, "exact": 0, "table": 1, "calls": 2}
    banned = set()
    contested = set()
    for a in results:
        for b in results:
            where = {n: pc for pc, (n, _) in b.items()}
            for pc, (n, _) in a.items():
                if (pc in b and b[pc][0] != n) or where.get(n, pc) != pc:
                    contested.add((pc, n))

    def build():
        out, used = {}, set()
        for res in results:
            for pc, (n, how) in sorted(res.items()):
                if pc in out or n in used or (pc, n) in banned:
                    continue
                out[pc] = (n, how)
                used.add(n)
        return out

    while True:
        out = build()
        bad = set()
        for p, (m, mh) in out.items():
            ocalls = {onames.get(u) for u in O[by_name[m]][1]} - {None}
            for t in H[p][1]:
                if t in out and out[t][0] not in ocalls:
                    n, nh = out[t]
                    # a contested one goes; of two, the weaker
                    cand = [x for x in ((p, m, mh), (t, n, nh)) if x[:2] in contested]
                    if cand:
                        worst = max(cand, key=lambda x: rank.get(x[2].split()[0], 3))
                        bad.add(worst[:2])
        if not bad:
            return out
        banned |= bad


def write_blocks(cfg_dir: str, result: dict[int, tuple[str, str]], hack_banks: dict[int, int]) -> None:
    by_cfg = collections.defaultdict(list)
    for pc, (n, how) in sorted(result.items()):
        full = hack_banks.get(pc, pc)
        by_cfg[(full >> 16) & 0x7F].append(f"symbol {full:06x} {n}   # {how}")
    for name in sorted(os.listdir(cfg_dir)):
        m = re.fullmatch(r"bank([0-9a-f]{2})\.cfg", name)
        if not m:
            continue
        lines = by_cfg.get(int(m.group(1), 16), [])
        path = os.path.join(cfg_dir, name)
        text = open(path, encoding="utf-8").read()
        if BEGIN in text:
            head, rest = text.split(BEGIN, 1)
            text = head.rstrip("\n") + "\n" + rest.split(END, 1)[1]
        if lines:
            block = "\n".join([
                BEGIN,
                "# Written by tools/name_from_original.py: the original's name for each",
                "# routine whose instructions match one of its, checked against the call",
                "# graph (see the tool). Names only -- no roots. Do not hand-edit.",
                *lines, END])
            text = text.rstrip("\n") + "\n\n" + block + "\n"
        open(path, "w", encoding="utf-8", newline="\n").write(text)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--orig-rom", default="metalmarines.sfc")
    ap.add_argument("--orig-cfg", default="recomp")
    ap.add_argument("--orig-manifest", default="src/gen/program_manifest.json")
    ap.add_argument("--rom", default="metalmarines_enhanced.sfc")
    ap.add_argument("--cfg-dir", default="recomp-enhanced")
    ap.add_argument("--manifest", default="src/gen-enhanced/program_manifest.json")
    ap.add_argument("--emit", action="store_true")
    args = ap.parse_args()
    os.chdir(ROOT)

    orom, hrom = d.load_rom(args.orig_rom), d.load_rom(args.rom)
    onames = func_names(args.orig_cfg)
    ovar, hvar = entry_variants(args.orig_manifest), entry_variants(args.manifest)
    # the hack runs from the FastROM mirror: keep the address it was found at
    hack_full = {}
    for k in json.load(open(args.manifest, encoding="utf-8"))["nodes"]:
        hack_full.setdefault(int(k[:6], 16) & 0x7FFFFF, int(k[:6], 16))

    def fingerprints(with_manifest: bool):
        ofacts, hfacts = d.CfgFacts(args.orig_cfg), d.CfgFacts(args.cfg_dir)
        if with_manifest:
            ofacts.load_manifest(args.orig_manifest)
            hfacts.load_manifest(args.manifest)
        O = {pc: describe(orom, ofacts, pc, ovar.get(pc, (1, 0))) for pc in onames}
        H = {pc: describe(hrom, hfacts, hack_full[pc], mx) for pc, mx in hvar.items()}
        return O, H

    # Two walks. With the cfg alone a walk stops at the first call whose exit
    # the cfg cannot prove; with the exit widths the generated code relies on
    # (the manifests) it goes on. Neither is enough by itself: the short
    # fingerprints match routines the hack changed only past such a call
    # (ScreenMode_Dispatch), but the two sides can stop in different places --
    # the original's Mode16_StageClear ended at `JSL SceneChain_Run`, the
    # hack's went on -- and two dispatchers that differ only in what follows
    # look alike (Scene2_Dispatch and Scene6_Dispatch, which the short walk
    # once confused). So both are matched, merged, and every name is then
    # checked against the full call graph from its callers' side.
    O1, H1 = fingerprints(False)
    O2, H2 = fingerprints(True)
    hand = hand_symbols(args.cfg_dir)
    names = set(onames.values())
    seed = {pc: (n, "hand") for pc, n in hand.items() if n in names}
    pseudo = pseudo_routines(args.orig_cfg)

    def run(O, H, seed):
        res = match((onames, O), H, seed=seed)
        return {pc: nh for pc, nh in res.items()
                if nh[0] not in pseudo or nh[1] in ("table", "hand")}
    first = run(O1, H1, seed)
    result = merge([seed, first, run(O2, H2, seed), run(O2, H2, {**first, **seed})],
                   onames, O2, H2)
    taken = set(hand.values())
    result = {pc: nh for pc, nh in result.items() if pc not in hand and nh[0] not in taken}
    kinds = collections.Counter(h.split()[0] for _, h in result.values())
    print(f"{len(result)} of {len(H2)} routines named from {len(onames)} original names: "
          + ", ".join(f"{k} {v}" for k, v in sorted(kinds.items())))
    if args.emit:
        write_blocks(args.cfg_dir, result, hack_full)
        print(f"written to {args.cfg_dir}/bank*.cfg")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
