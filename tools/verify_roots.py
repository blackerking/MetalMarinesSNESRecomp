#!/usr/bin/env python3
"""Check that every declared root is a real entry point.

A root declared one byte off still disassembles into plausible code -- it just
skips the opening `PHP`, and the emitted function's closing `PLP` then pops the
caller's stack. That is silent, so it needs a check.

The check is: **is this address the target of a decoded call?** Every root
should be reachable as a `JSR`/`JSL` target, an `indirect_dispatch` target, or a
`JMP` landing recorded by the census.

Byte-pattern searching does not work for this, and the failure is not
hypothetical. Scanning for `20 <lo> <hi>` reports six callers of `$00:8664`;
all six are `REP #$20` followed by `STZ $86`, where the `20` is an operand
byte. The same trap is recorded in `docs/ROM_MAP.md` for a `JSL` scan. So this
tool decodes instead: it walks each declared root with `dis65816_mx` and
collects the call targets that decoding actually produces.

Usage:
    python3 tools/verify_roots.py
    python3 tools/verify_roots.py --quiet     # only report problems
"""

from __future__ import annotations

import argparse
import glob
import os
import re
import subprocess
import sys

CFG_GLOB = "recomp/bank0*.cfg"
ROM = "metalmarines.sfc"
DIS = os.path.join("tools", "dis65816_mx.py")


def declared_roots() -> list[tuple[int, int, str, str]]:
    out = []
    for path in sorted(glob.glob(CFG_GLOB)):
        bank = int(path[-6:-4], 16)
        for line in open(path, encoding="utf-8", errors="replace"):
            m = re.match(r"func\s+(\S+)\s+([0-9a-f]{4})\s+entry_mx:(\S+)", line)
            if not m:
                continue
            addr = int(m.group(2), 16)
            if addr < 0x8000:
                addr += 0x8000
            out.append((bank, addr, m.group(1), m.group(3)))
    return out


def dispatch_targets() -> set[tuple[int, int]]:
    got = set()
    for path in glob.glob(CFG_GLOB):
        for line in open(path, encoding="utf-8", errors="replace"):
            m = re.search(r"targets:([0-9a-f,]+)", line)
            if not m:
                continue
            for tok in m.group(1).split(","):
                if len(tok) == 6:
                    got.add((int(tok[:2], 16), int(tok[2:], 16)))
    return got


def jmp_landing(line: str) -> bool:
    return "JMP landings" in line


def decoded_call_targets(bank: int, addr: int, mx: str) -> set[tuple[int, int]]:
    """Run the width-tracking disassembler and read back its `calls:` line."""
    try:
        r = subprocess.run(
            [sys.executable, DIS, f"{bank:02x}:{addr:04x}", "--mx", mx, "--cfg-dir", ""],
            capture_output=True, text=True, timeout=60)
    except (subprocess.TimeoutExpired, OSError):
        return set()
    got = set()
    for line in r.stdout.splitlines():
        if not line.startswith("calls:"):
            continue
        for tok in re.findall(r"\$([0-9A-Fa-f]{2}):([0-9A-Fa-f]{4})", line):
            got.add((int(tok[0], 16), int(tok[1], 16)))
    return got


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--quiet", action="store_true")
    ap.add_argument("--missing", action="store_true",
                    help="report decoded call targets that are NOT declared roots")
    args = ap.parse_args()

    roots = declared_roots()
    disp = dispatch_targets()

    # Two `func` lines at one address are accepted silently by the emitter.
    # Whether that is a mistake depends on the entry widths.
    #
    #   same address, SAME entry_mx  -> redundant, and one name wins
    #                                   arbitrarily. Hard failure.
    #   same address, different mx   -> a deliberate request for a second
    #                                   entry variant. Legitimate, but only
    #                                   when the width is observed or proved --
    #                                   a guessed one cost 29 LLE variants
    #                                   once. Reported, not failed.
    by_key: dict[tuple[int, int, str], list[str]] = {}
    by_addr: dict[tuple[int, int], set[str]] = {}
    for bank, addr, name, mx in roots:
        by_key.setdefault((bank, addr, mx), []).append(name)
        by_addr.setdefault((bank, addr), set()).add(mx)
    hard = {k: v for k, v in by_key.items() if len(v) > 1}
    if hard:
        print("%d (address, entry_mx) pair(s) declared more than once:" % len(hard))
        for (bank, addr, mx), names in sorted(hard.items()):
            print("  $%02X:%04X entry_mx:%s  %s" % (bank, addr, mx,
                  "  |  ".join(names)))
        return 1
    # A root's name must not end in an M/X variant suffix. The emitter appends
    # `_M<0|1>X<0|1>` to every variant it generates and also emits a `void`
    # alias under the bare name, so a root called `Foo_M0X0` produces an alias
    # that collides with root `Foo`'s own M0X0 body -- same symbol, one
    # returning void and one RecompReturn. MSVC rejects it with C2371 in every
    # translation unit that includes funcs.h, which is all of them. Found the
    # first time src/gen was compiled, and invisible until then: the cfg, the
    # disassembly and the qualify hashes are all perfectly happy with it.
    suffixed = [(bank, addr, name) for bank, addr, name, _ in roots
                if re.search(r"_M[01]X[01]$", name)]
    if suffixed:
        print("%d root name(s) end in an emitter variant suffix:" % len(suffixed))
        for bank, addr, name in sorted(suffixed):
            print("  $%02X:%04X  %s  -- rename; the emitter appends this itself"
                  % (bank, addr, name))
        return 1

    # One root per address, full stop. Two roots at one address are fine for
    # everything the interpreter does -- but they do not link. The emitter
    # names the bodies after one of the two roots and still emits a void alias
    # for each, so the other alias calls symbols nobody defines. $00:C753 cost
    # exactly one AOT variant to settle (811 -> 810, still 0 LLE) and the
    # second width now takes the interp_tier_dispatch path, which is what that
    # path is for.
    multi = {k: v for k, v in by_addr.items() if len(v) > 1}
    if multi:
        print("%d address(es) declared more than once:" % len(multi))
        for (bank, addr), mxs in sorted(multi.items()):
            print("  $%02X:%04X  entry widths %s -- the second alias will not "
                  "link" % (bank, addr, ", ".join(sorted(mxs))))
        return 1

    # Every indirect_dispatch must name the JMP/JSR (abs,X) itself as its site
    # and site+3 as its return. Nine declarations once pointed `return` at the
    # address the preceding PER pushes, which is one byte early -- behaviour
    # stayed correct because the emitter fell back to the interpreter, but it
    # cost fourteen LLE variants that had no reason to be there.
    rom = None
    try:
        rom = open(ROM, "rb").read()
    except OSError:
        pass
    if rom:
        problems = []
        for path in sorted(glob.glob(CFG_GLOB)):
            bank = int(path[-6:-4], 16)
            base = bank * 0x8000
            for line in open(path, encoding="utf-8", errors="replace"):
                m = re.match(r"indirect_dispatch\s+([0-9a-f]{4})\s+(\d+)\s+\S+"
                             r"\s+targets:(\S+)\s+return:([0-9a-f]{4})", line)
                if not m:
                    continue
                site = int(m.group(1), 16)
                ret = int(m.group(4), 16)
                op = rom[base + site - 0x8000]
                if op not in (0x7C, 0xFC):
                    problems.append("$%02X:%04X opcode $%02X is neither $7C nor $FC"
                                    % (bank, site, op))
                if ret != site + 3:
                    problems.append("$%02X:%04X return $%04X should be $%04X"
                                    % (bank, site, ret, site + 3))
                if len(m.group(3).split(",")) != int(m.group(2)):
                    problems.append("$%02X:%04X count %s does not match the target list"
                                    % (bank, site, m.group(2)))
        if problems:
            print("%d dispatch declaration problem(s):" % len(problems))
            for p_ in problems:
                print("  " + p_)
            return 1

    landings = set()
    for path in glob.glob(CFG_GLOB):
        bank = int(path[-6:-4], 16)
        for line in open(path, encoding="utf-8", errors="replace"):
            m = re.match(r"func\s+\S+\s+([0-9a-f]{4})\s", line)
            if m and jmp_landing(line):
                a = int(m.group(1), 16)
                landings.add((bank, a + 0x8000 if a < 0x8000 else a))

    # The start set must include dispatch targets, not just `func` roots. The
    # disassembler stops at a dispatch site rather than following it, so a
    # routine whose only entry is a table target is never decoded -- and every
    # call *it* makes stays invisible. That is how bank $2D sat on the
    # unreferenced list while $00:A9AF was reading it twice.
    starts = {(b, a, mx) for b, a, _, mx in roots}
    starts |= {(b, a, "0,0") for (b, a) in disp}
    starts = sorted(starts)

    print(f"decoding {len(starts)} entry points "
          f"({len(roots)} roots + dispatch targets)...")
    called: set[tuple[int, int]] = set()
    for i, (bank, addr, mx) in enumerate(starts):
        called |= decoded_call_targets(bank, addr, mx)
        if not args.quiet and i % 50 == 0:
            print(f"  {i}/{len(starts)}")

    if args.missing:
        declared = {(b, a) for b, a, _, _ in roots}
        gaps = sorted(t for t in called if t not in declared and t[0] < 0x10)
        print("")
        print("%d decoded call target(s) with no root declaration:" % len(gaps))
        for bank, addr in gaps:
            print(f"  ${bank:02X}:{addr:04X}")
        return 0

    problems = []
    for bank, addr, name, _ in roots:
        key = (bank, addr)
        if key in called or key in disp or key in landings:
            continue
        neighbours = [d for d in (-1, 1, -2, 2) if (bank, addr + d) in called]
        problems.append((bank, addr, name, neighbours))

    print()
    if not problems:
        print(f"all {len(roots)} roots are decoded call targets, dispatch targets, "
              f"or recorded JMP landings")
        return 0
    print(f"{len(problems)} root(s) with no decoded reference:")
    for bank, addr, name, nb in problems:
        note = ""
        if nb:
            note = "  <-- but $%02X:%04X IS called" % (bank, addr + nb[0])
        print(f"  ${bank:02X}:{addr:04X}  {name}{note}")
    return 1 if any(nb for _, _, _, nb in problems) else 0


if __name__ == "__main__":
    raise SystemExit(main())
