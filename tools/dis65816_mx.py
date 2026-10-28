#!/usr/bin/env python3
"""Width-tracking 65816 disassembler, and a static `exit_mx_at` prover.

`tools/dis65816.py` assumes 16-bit A/X/Y throughout. That is fine for reading
one routine you already understand, and useless for the question this tool
exists to answer: **what M/X width does a subroutine return in?**

That question has to be answered statically, because the alternative --
believing whatever width the census happened to observe -- is how you get a
wrong `exit_mx_at`, and a wrong `exit_mx_at` makes the recompiler resume every
caller at the wrong width. Unlike `entry_mx`, that is a correctness bug in
generated code, not a throughput one.

The analysis is an ordinary reachability walk over (pc, m, x) states:

  * Instruction *length* depends on M and X (`LDA #` is 2 bytes at m=1, 3 at
    m=0), so tracking the widths is what makes the decode correct in the first
    place. A fixed-width disassembler silently desynchronises at the first
    `SEP`/`REP` and everything after it is fiction.
  * `SEP`/`REP` set and clear the bits. Both edges of a conditional branch are
    followed, each with the widths in force there, so a routine that takes one
    width down one path and another down the other is reported as both.
  * `PHP` / `PLP` is modelled, not surrendered to. It is *the* dominant idiom
    in this ROM -- most subroutines open with `PHP` and close with `PLP` before
    `RTS` -- and a `PLP` that pops the byte its own `PHP` pushed restores
    exactly the widths that were in force at the push.

    The model is **byte-accurate, not per-instruction**, because it has to be:
    `PHA` pushes one byte at m=1 and two at m=0, `PHD` always pushes two, and
    routines here genuinely push at one width and pull at another (`$00:83D9`
    does `PHP/PHB/PHD ... REP #$30 ... PLB/PLB/PLD`). A model that counted
    pushes rather than bytes desynchronises on exactly those routines and then
    reports the `PLP` as popping the caller's data -- which is how six heavily
    called "hub" callees stayed unprovable, and with them two dozen of their
    callers. `TXS`/`TCS` and any pull past the bottom still taint.
  * **Calls are not assumed to preserve the widths.** They usually do, but the
    routines this tool exists to find are exactly the ones that don't, so
    assuming it would beg the question -- a caller of `$00:8205` (which `SEP`s
    at entry and never restores) would have its continuation walked at the
    wrong width and could still be reported PROVEN. At each `JSR`/`JSL` the
    callee's exit width is looked up: first in the cfgs' own `exit_mx_at`
    declarations, since that is what the recompiler will actually use, then by
    proving the callee recursively. If neither answers, the caller taints.
    Recursion and cycles taint rather than assume.
  * Indirect `JMP`s are followed when an `indirect_dispatch` directive in the
    cfgs declares the site's targets. That is not an observation -- the same
    statically-recovered table the recompiler is given. `ptrcall` sites (the
    `PER` + `JMP (table,X)` idiom) resume at `return:`, so every target's exit
    width must agree before the walk can continue past one.
  * Anything else that makes the widths unknowable -- `XCE`, `RTI`, an
    undeclared indirect `JMP`, a `BRK`/`COP`, running off the mapped ROM --
    taints the result. A tainted analysis reports NO verdict rather than a
    guess.

The verdict is three-valued, and the third value is the useful one:

  PROVEN      every reachable `RTS`/`RTL` returns at the same (m, x), and
              nothing tainted the walk.
  CONFLICT    reachable returns disagree.
  UNKNOWN     something untrackable was reached. Says what and where.

## What `exit_mx_at` is allowed to claim

`--verify` answers a *narrower* question than "PROVEN at this entry width",
because the cfg directive is narrower than it looks. `exit_mx_at <addr> <m> <x>`
does not say "entered at M0X0 it returns at M0X0" -- the analyzer broadcasts it
across **all four** entry variants (`analyze.rs:308-315`), so it says "this
routine returns at (m, x) however it was called".

For the commonest idiom in this ROM that claim is false. A `PHP` … `PLP`
routine returns at *whatever width it was entered at*, so a broadcast pinning
it to one width over-claims for the other three. The framework says so itself:
`cfg_loader.py` calls the broadcast "wrong for those (Bug C class)" and
`docs/ABSTRACT_INTERPRETATION_GAPS.md` traces a real rendering bug to one such
hint. The right data model, `exit_mx_at_per_variant`, exists as a field but no
cfg directive writes it -- only the auto-router does.

So `--verify` proves the routine at **all four** entry widths and reports
PROVEN only when all four agree on one exit. That is exactly the claim the
directive makes, and nothing weaker is safe to write down. Use `--mx` on a
single address to ask the narrower per-entry question for reading.

Usage:
    # Disassemble with widths tracked, starting at m=1 x=0:
    python3 tools/dis65816_mx.py 00:8205 --mx 1,0

    # Just the verdict, for one address:
    python3 tools/dis65816_mx.py 02:8B54 --mx 1,0 --exit-only

    # Verify a whole batch (e.g. mx_coverage.py's suggestions):
    python3 tools/dis65816_mx.py --verify 028b54:1,0 00c6e8:0,0 ...

Assumes LoROM (`file_off = bank * 0x8000 + (addr - 0x8000)`), which is what
this ROM is.
"""

from __future__ import annotations

import argparse
import os
import re
import sys

# ---------------------------------------------------------------------------
# Addressing modes: name -> operand bytes. "m" and "x" are resolved per-state.
MODES = {
    "imp": 0, "acc": 0,
    "imm_m": "m", "imm_x": "x", "imm8": 1,
    "dp": 1, "dpx": 1, "dpy": 1, "idp": 1, "idx": 1, "idy": 1,
    "ldp": 1, "ldy": 1, "sr": 1, "sry": 1, "pei": 1,
    "abs": 2, "absx": 2, "absy": 2, "iabs": 2, "iabsx": 2, "labs": 2,
    "long": 3, "longx": 3,
    "rel8": 1, "rel16": 2, "block": 2,
}

# Full 256-entry opcode map. Length is a function of opcode and M/X only, so
# this table is what makes the walk exact.
OPS: list[tuple[str, str]] = [
    # 0x00
    ("BRK", "imm8"), ("ORA", "idx"), ("COP", "imm8"), ("ORA", "sr"),
    ("TSB", "dp"), ("ORA", "dp"), ("ASL", "dp"), ("ORA", "ldp"),
    ("PHP", "imp"), ("ORA", "imm_m"), ("ASL", "acc"), ("PHD", "imp"),
    ("TSB", "abs"), ("ORA", "abs"), ("ASL", "abs"), ("ORA", "long"),
    # 0x10
    ("BPL", "rel8"), ("ORA", "idy"), ("ORA", "idp"), ("ORA", "sry"),
    ("TRB", "dp"), ("ORA", "dpx"), ("ASL", "dpx"), ("ORA", "ldy"),
    ("CLC", "imp"), ("ORA", "absy"), ("INC", "acc"), ("TCS", "imp"),
    ("TRB", "abs"), ("ORA", "absx"), ("ASL", "absx"), ("ORA", "longx"),
    # 0x20
    ("JSR", "abs"), ("AND", "idx"), ("JSL", "long"), ("AND", "sr"),
    ("BIT", "dp"), ("AND", "dp"), ("ROL", "dp"), ("AND", "ldp"),
    ("PLP", "imp"), ("AND", "imm_m"), ("ROL", "acc"), ("PLD", "imp"),
    ("BIT", "abs"), ("AND", "abs"), ("ROL", "abs"), ("AND", "long"),
    # 0x30
    ("BMI", "rel8"), ("AND", "idy"), ("AND", "idp"), ("AND", "sry"),
    ("BIT", "dpx"), ("AND", "dpx"), ("ROL", "dpx"), ("AND", "ldy"),
    ("SEC", "imp"), ("AND", "absy"), ("DEC", "acc"), ("TSC", "imp"),
    ("BIT", "absx"), ("AND", "absx"), ("ROL", "absx"), ("AND", "longx"),
    # 0x40
    ("RTI", "imp"), ("EOR", "idx"), ("WDM", "imm8"), ("EOR", "sr"),
    ("MVP", "block"), ("EOR", "dp"), ("LSR", "dp"), ("EOR", "ldp"),
    ("PHA", "imp"), ("EOR", "imm_m"), ("LSR", "acc"), ("PHK", "imp"),
    ("JMP", "abs"), ("EOR", "abs"), ("LSR", "abs"), ("EOR", "long"),
    # 0x50
    ("BVC", "rel8"), ("EOR", "idy"), ("EOR", "idp"), ("EOR", "sry"),
    ("MVN", "block"), ("EOR", "dpx"), ("LSR", "dpx"), ("EOR", "ldy"),
    ("CLI", "imp"), ("EOR", "absy"), ("PHY", "imp"), ("TCD", "imp"),
    ("JML", "long"), ("EOR", "absx"), ("LSR", "absx"), ("EOR", "longx"),
    # 0x60
    ("RTS", "imp"), ("ADC", "idx"), ("PER", "rel16"), ("ADC", "sr"),
    ("STZ", "dp"), ("ADC", "dp"), ("ROR", "dp"), ("ADC", "ldp"),
    ("PLA", "imp"), ("ADC", "imm_m"), ("ROR", "acc"), ("RTL", "imp"),
    ("JMP", "iabs"), ("ADC", "abs"), ("ROR", "abs"), ("ADC", "long"),
    # 0x70
    ("BVS", "rel8"), ("ADC", "idy"), ("ADC", "idp"), ("ADC", "sry"),
    ("STZ", "dpx"), ("ADC", "dpx"), ("ROR", "dpx"), ("ADC", "ldy"),
    ("SEI", "imp"), ("ADC", "absy"), ("PLY", "imp"), ("TDC", "imp"),
    ("JMP", "iabsx"), ("ADC", "absx"), ("ROR", "absx"), ("ADC", "longx"),
    # 0x80
    ("BRA", "rel8"), ("STA", "idx"), ("BRL", "rel16"), ("STA", "sr"),
    ("STY", "dp"), ("STA", "dp"), ("STX", "dp"), ("STA", "ldp"),
    ("DEY", "imp"), ("BIT", "imm_m"), ("TXA", "imp"), ("PHB", "imp"),
    ("STY", "abs"), ("STA", "abs"), ("STX", "abs"), ("STA", "long"),
    # 0x90
    ("BCC", "rel8"), ("STA", "idy"), ("STA", "idp"), ("STA", "sry"),
    ("STY", "dpx"), ("STA", "dpx"), ("STX", "dpy"), ("STA", "ldy"),
    ("TYA", "imp"), ("STA", "absy"), ("TXS", "imp"), ("TXY", "imp"),
    ("STZ", "abs"), ("STA", "absx"), ("STZ", "absx"), ("STA", "longx"),
    # 0xA0
    ("LDY", "imm_x"), ("LDA", "idx"), ("LDX", "imm_x"), ("LDA", "sr"),
    ("LDY", "dp"), ("LDA", "dp"), ("LDX", "dp"), ("LDA", "ldp"),
    ("TAY", "imp"), ("LDA", "imm_m"), ("TAX", "imp"), ("PLB", "imp"),
    ("LDY", "abs"), ("LDA", "abs"), ("LDX", "abs"), ("LDA", "long"),
    # 0xB0
    ("BCS", "rel8"), ("LDA", "idy"), ("LDA", "idp"), ("LDA", "sry"),
    ("LDY", "dpx"), ("LDA", "dpx"), ("LDX", "dpy"), ("LDA", "ldy"),
    ("CLV", "imp"), ("LDA", "absy"), ("TSX", "imp"), ("TYX", "imp"),
    ("LDY", "absx"), ("LDA", "absx"), ("LDX", "absy"), ("LDA", "longx"),
    # 0xC0
    ("CPY", "imm_x"), ("CMP", "idx"), ("REP", "imm8"), ("CMP", "sr"),
    ("CPY", "dp"), ("CMP", "dp"), ("DEC", "dp"), ("CMP", "ldp"),
    ("INY", "imp"), ("CMP", "imm_m"), ("DEX", "imp"), ("WAI", "imp"),
    ("CPY", "abs"), ("CMP", "abs"), ("DEC", "abs"), ("CMP", "long"),
    # 0xD0
    ("BNE", "rel8"), ("CMP", "idy"), ("CMP", "idp"), ("CMP", "sry"),
    ("PEI", "pei"), ("CMP", "dpx"), ("DEC", "dpx"), ("CMP", "ldy"),
    ("CLD", "imp"), ("CMP", "absy"), ("PHX", "imp"), ("STP", "imp"),
    ("JML", "labs"), ("CMP", "absx"), ("DEC", "absx"), ("CMP", "longx"),
    # 0xE0
    ("CPX", "imm_x"), ("SBC", "idx"), ("SEP", "imm8"), ("SBC", "sr"),
    ("CPX", "dp"), ("SBC", "dp"), ("INC", "dp"), ("SBC", "ldp"),
    ("INX", "imp"), ("SBC", "imm_m"), ("NOP", "imp"), ("XBA", "imp"),
    ("CPX", "abs"), ("SBC", "abs"), ("INC", "abs"), ("SBC", "long"),
    # 0xF0
    ("BEQ", "rel8"), ("SBC", "idy"), ("SBC", "idp"), ("SBC", "sry"),
    ("PEA", "abs"), ("SBC", "dpx"), ("INC", "dpx"), ("SBC", "ldy"),
    ("SED", "imp"), ("SBC", "absy"), ("PLX", "imp"), ("XCE", "imp"),
    ("JSR", "iabsx"), ("SBC", "absx"), ("INC", "absx"), ("SBC", "longx"),
]
assert len(OPS) == 256, len(OPS)

BRANCHES = {"BPL", "BMI", "BVC", "BVS", "BCC", "BCS", "BNE", "BEQ"}
RETURNS = {"RTS", "RTL"}
# Reached these and the widths downstream are no longer knowable from here.
# Pushes and pulls that move the stack pointer, in BYTES. "m"/"x" mean the
# width decides: 1 byte when the flag is set, 2 when clear. JSR/JSL are absent
# on purpose -- the callee's RTS/RTL pops what the call pushed, so from this
# function's point of view a call is stack-neutral.
PUSHES = {"PHP": 1, "PHB": 1, "PHK": 1, "PHD": 2, "PEA": 2, "PEI": 2, "PER": 2,
          "PHA": "m", "PHX": "x", "PHY": "x"}
PULLS = {"PLP": 1, "PLB": 1, "PLD": 2, "PLA": "m", "PLX": "x", "PLY": "x"}


def stack_bytes(size, m: int, x: int) -> int:
    if size == "m":
        return 1 if m else 2
    if size == "x":
        return 1 if x else 2
    return size
# Write to the stack pointer directly, so the model can no longer be trusted.
SP_WRITES = {"TXS", "TCS"}

OPAQUE = {"XCE": "XCE swaps carry/emulation; widths are forced in emulation mode",
          "RTI": "RTI restores flags from the stack",
          "BRK": "BRK vectors away",
          "COP": "COP vectors away",
          "STP": "STP halts",
          "WDM": "WDM is not a defined instruction"}


DECL_EXIT_RE = re.compile(
    r"^\s*exit_mx_at\s+([0-9A-Fa-f]{6})\s+([01])\s+([01])", re.M)
# `exit_mx_variant <addr24> <m> <x> <exit m> <exit x>` -- the exit of one
# entry variant. `exit_mx_set` is the same for two or more exits, and the
# emitter rejects it with one; its one-element form is still read here.
DECL_VARIANT_RE = re.compile(
    r"^\s*exit_mx_variant\s+([0-9A-Fa-f]{6})\s+([01])\s+([01])\s+([01])\s+([01])\s*(?:#|$)", re.M)
DECL_SET_RE = re.compile(
    r"^\s*exit_mx_set\s+([0-9A-Fa-f]{6})\s+M([01])X([01])\s+M([01])X([01])\s*(?:#|$)", re.M)

# A callee whose every path loops or ends in a call that never returns: it
# hands nothing back, so it constrains no continuation. Not the same as None,
# which means the exit could not be established.
NORETURN = "noreturn"
# `indirect_dispatch <site> <count> idx:X` -- a register-indexed table the
# recompiler reads from the ROM itself: `JSR (table,X)` is a call through it,
# `JMP (table,X)` a tail transfer.
TABLE_DECL_RE = re.compile(
    r"^\s*indirect_dispatch\s+([0-9A-Fa-f]{1,4})\s+(\d+)\s+idx:[XY]\b", re.M)
DISPATCH_DECL_RE = re.compile(
    r"^\s*indirect_dispatch\s+([0-9A-Fa-f]{1,4})\s+\d+\s+(ptrcall|ptrtail\S*|rtsstack)"
    r"[^\n]*?targets:([0-9A-Fa-f,]+)(?:[^\n]*?return:([0-9A-Fa-f]{1,4}))?", re.M)


class CfgFacts:
    """What the bank cfgs already assert, so the prover agrees with the
    recompiler instead of second-guessing it.

    `exit_mx_at` is the exit width the analyzer will use for that callee.
    `indirect_dispatch` is the statically-recovered target list for a
    `JMP (table,X)` site -- reading it here is not smuggling in an
    observation, it is the same fact the recompiler is handed.
    """

    def __init__(self, cfg_dir: str | None):
        self.exits: dict[int, tuple[int, int]] = {}
        self.variant_exits: dict[tuple[int, int, int], tuple[int, int]] = {}
        self.exit_sets: dict[tuple[int, int, int], frozenset] = {}
        self.dispatch: dict[int, tuple[list[int], int | None]] = {}
        # Table form: site -> entry count. Keyed with the FastROM bit masked,
        # like `dispatch`, so a site in bank $00's cfg also covers $80.
        self.tables: dict[int, int] = {}
        if not cfg_dir or not os.path.isdir(cfg_dir):
            return
        for name in sorted(os.listdir(cfg_dir)):
            m = re.fullmatch(r"bank([0-9a-f]{2})\.cfg", name)
            if not m:
                continue
            bank = int(m.group(1), 16)
            text = open(os.path.join(cfg_dir, name), encoding="utf-8").read()
            for a, em, ex in DECL_EXIT_RE.findall(text):
                self.exits[int(a, 16) & 0xFFFFFF] = (int(em), int(ex))
            for a, vm, vx, em, ex in (DECL_VARIANT_RE.findall(text) +
                                      DECL_SET_RE.findall(text)):
                self.variant_exits[(int(a, 16) & 0xFFFFFF, int(vm), int(vx))] = (int(em), int(ex))
            for site, mode, tgts, ret in DISPATCH_DECL_RE.findall(text):
                pc = (bank << 16) | (int(site, 16) & 0xFFFF)
                targets = [int(t, 16) & 0xFFFFFF for t in tgts.split(",") if t]
                ret_pc = ((bank << 16) | (int(ret, 16) & 0xFFFF)) if ret else None
                self.dispatch[pc & 0x7FFFFF] = (targets, ret_pc)
            for site, count in TABLE_DECL_RE.findall(text):
                self.tables[((bank << 16) | (int(site, 16) & 0xFFFF)) & 0x7FFFFF] = int(count)

    def load_manifest(self, path: str) -> int:
        """Take the exits the recompiler's analyzer established as known.

        `program_manifest.json`'s `exit_modes` are the widths the generated
        code already resumes callers at -- the same standing as a declaration
        in the cfg. Declarations still win. Returns how many were added.
        """
        import json
        added = 0
        manifest = json.load(open(path, encoding="utf-8"))

        def var_key(key):
            pcs, _, var = key.partition(":")
            return (int(pcs, 16), int(var[1]), int(var[3]))

        for key, mode in manifest["exit_modes"].items():
            k = var_key(key)
            if k not in self.variant_exits:
                self.variant_exits[k] = (int(mode["m"]), int(mode["x"]))
                added += 1
        # Where the analyzer could only narrow the exit to a set, the set is
        # still a fact: the caller goes on in each of its widths.
        for key, modes in manifest.get("exit_mode_sets", {}).items():
            k = var_key(key)
            if k not in self.variant_exits and k not in self.exit_sets:
                self.exit_sets[k] = frozenset((int(md["m"]), int(md["x"])) for md in modes)
                added += 1
        return added


def lorom_off(pc24: int) -> int | None:
    bank, addr = (pc24 >> 16) & 0x7F, pc24 & 0xFFFF
    if addr < 0x8000:
        return None
    return bank * 0x8000 + (addr - 0x8000)


def op_len(mode: str, m: int, x: int) -> int:
    n = MODES[mode]
    if n == "m":
        return 1 + (1 if m else 2)
    if n == "x":
        return 1 + (1 if x else 2)
    return 1 + n


class Walk:
    """Reachability walk over (pc, m, x) from one entry point."""

    def __init__(self, rom: bytes, entry: int, m: int, x: int, limit: int = 20000,
                 facts: "CfgFacts | None" = None, memo: dict | None = None,
                 stack: frozenset = frozenset(), depth: int = 0,
                 assume: dict | None = None):
        self.rom = rom
        self.entry = entry
        self.start = (m, x)
        self.limit = limit
        self.facts = facts if facts is not None else CfgFacts(None)
        self.memo = memo if memo is not None else {}
        self.callers = stack          # entries currently being proved, for cycles
        self.depth = depth
        # (pc, m, x) -> (m, x): the claim under proof, used for the recursive
        # calls back into it. See prove_variant.
        self.assume = assume or {}
        self.seen: set[tuple] = set()
        self.lines: list[tuple[int, int, int, str]] = []
        self.exits: set[tuple[int, int]] = set()      # (m, x) at RTS/RTL
        self.tails: list[tuple[int, int]] = []        # (site, target) tail JMPs
        self.taint: list[tuple[int, str]] = []        # (site, why)
        self.calls: set[int] = set()

    def byte(self, pc24: int) -> int | None:
        off = lorom_off(pc24)
        if off is None or off >= len(self.rom):
            return None
        return self.rom[off]

    def word(self, pc24: int) -> int | None:
        lo, hi = self.byte(pc24), self.byte(pc24 + 1)
        return None if lo is None or hi is None else lo | (hi << 8)

    def callee_exits(self, target: int, m: int, x: int) -> frozenset | None:
        """The widths the callee may return in -- empty if it provably never
        returns -- or None if that cannot be established.

        Declared exits win, because that is what the recompiler uses -- the
        one for this entry variant (`exit_mx_variant`, or the manifest's) before a
        broadcast `exit_mx_at`, then the manifest's sets. Otherwise prove it
        recursively. A recursive call back into a claim under proof takes the
        claim (`assume`); any other cycle, and excessive depth, give up.
        """
        key = (target, m, x)
        declared = self.facts.variant_exits.get(key)
        if declared is not None:
            return frozenset({declared})
        if key in self.assume:
            return frozenset({self.assume[key]})
        declared = self.facts.exits.get(target)
        if declared is not None:
            return frozenset({declared})
        if key in self.facts.exit_sets:
            return self.facts.exit_sets[key]
        if key in self.memo:
            return self.memo[key]
        if target in self.callers or self.depth >= 16:
            return None
        sub = Walk(self.rom, target, m, x, self.limit, self.facts, self.memo,
                   self.callers | {target}, self.depth + 1, self.assume)
        sub.run()
        verdict, _ = sub.verdict()
        # PROVEN, CONFLICT and NORETURN all come from an untainted walk, so the
        # set of returns it saw is exactly the set the callee can return in.
        answer = frozenset(sub.exits) if verdict in ("PROVEN", "CONFLICT", "NORETURN") else None
        self.memo[key] = answer
        return answer

    def callee_exit(self, target: int, m: int, x: int):
        """One width, NORETURN, or None -- for callers that need a single
        answer."""
        s = self.callee_exits(target, m, x)
        if s is None:
            return None
        if not s:
            return NORETURN
        return next(iter(s)) if len(s) == 1 else None

    def run(self) -> None:
        # State is (pc, m, x, stack). `stack` is a tuple with one entry per
        # pushed BYTE: ("P", m, x) for the byte a PHP pushed (carrying the
        # widths it captured) and ("-",) for every other byte. None means the
        # model has been invalidated and no PLP can be trusted again.
        work = [(self.entry, *self.start, ())]
        while work:
            if len(self.seen) > self.limit:
                self.taint.append((0, f"walk exceeded {self.limit} states"))
                return
            pc, m, x, stack = work.pop()
            key = (pc, m, x, stack)
            if key in self.seen:
                continue
            self.seen.add(key)

            op = self.byte(pc)
            if op is None:
                self.taint.append((pc, "ran off the mapped ROM window"))
                continue
            mnem, mode = OPS[op]
            size = op_len(mode, m, x)
            self.lines.append((pc, m, x, self.render(pc, op, mnem, mode, m, x)))
            nxt = (pc & 0xFF0000) | ((pc + size) & 0xFFFF)

            if mnem in OPAQUE:
                self.taint.append((pc, OPAQUE[mnem]))
                continue
            if mnem in RETURNS:
                # A return with bytes of its own still pushed pops them as the
                # return address -- a computed jump, not a return to the caller.
                if stack and mnem in ("RTS", "RTL"):
                    self.taint.append((pc, f"{mnem} with {len(stack)} byte(s) this "
                                           f"routine pushed still on the stack"))
                    continue
                self.exits.add((m, x))
                continue
            if mnem in SP_WRITES:
                # SP was reassigned; every later pull pops something this walk
                # cannot see. Keep decoding (widths are unchanged here) but drop
                # the stack model so a later PLP taints instead of lying.
                work.append((nxt, m, x, None))
                continue
            if mnem in PUSHES:
                nbytes = stack_bytes(PUSHES[mnem], m, x)
                if stack is None:
                    work.append((nxt, m, x, None))
                elif len(stack) + nbytes > 64:
                    self.taint.append((pc, "stack model exceeded 64 bytes"))
                else:
                    tok = ("P", m, x) if mnem == "PHP" else ("-",)
                    work.append((nxt, m, x, stack + (tok,) * nbytes))
                continue
            if mnem in PULLS:
                nbytes = stack_bytes(PULLS[mnem], m, x)
                if stack is None:
                    self.taint.append((pc, f"{mnem} after the stack pointer was "
                                           f"reassigned -- popped value unknown"))
                    continue
                if len(stack) < nbytes:
                    self.taint.append((pc, f"{mnem} with nothing pushed in this "
                                           f"routine -- popping the caller's data"))
                    continue
                popped, rest = stack[-nbytes:], stack[:-nbytes]
                if mnem == "PLP":
                    if popped[-1][0] != "P":
                        self.taint.append((pc, "PLP pops a byte that was not "
                                               "pushed by a PHP"))
                        continue
                    # The flags come back exactly as the matching PHP left them.
                    work.append((nxt, popped[-1][1], popped[-1][2], rest))
                else:
                    work.append((nxt, m, x, rest))
                continue
            if mnem == "SEP" or mnem == "REP":
                imm = self.byte(pc + 1) or 0
                bit_m, bit_x = (imm >> 5) & 1, (imm >> 4) & 1
                if mnem == "SEP":
                    m, x = (m | bit_m), (x | bit_x)
                else:
                    m, x = (m & ~bit_m) & 1, (x & ~bit_x) & 1
                work.append((nxt, m, x, stack))
                continue
            if mnem in BRANCHES:
                rel = self.byte(pc + 1) or 0
                if rel >= 0x80:
                    rel -= 0x100
                work.append((nxt, m, x, stack))                         # not taken
                work.append(((pc & 0xFF0000) | ((pc + size + rel) & 0xFFFF), m, x, stack))
                continue
            if mnem == "BRA" or mnem == "BRL":
                rel = (self.byte(pc + 1) or 0) if mnem == "BRA" else (self.word(pc + 1) or 0)
                if mnem == "BRA" and rel >= 0x80:
                    rel -= 0x100
                elif mnem == "BRL" and rel >= 0x8000:
                    rel -= 0x10000
                work.append(((pc & 0xFF0000) | ((pc + size + rel) & 0xFFFF), m, x, stack))
                continue
            if mnem == "JMP" and mode == "abs":
                work.append(((pc & 0xFF0000) | (self.word(pc + 1) or 0), m, x, stack))
                continue
            if mnem == "JML" and mode == "long":
                lo = self.word(pc + 1) or 0
                bank = self.byte(pc + 3) or 0
                target = (bank << 16) | lo
                # A tail call: the target's own return goes straight to this
                # routine's caller, so its exit is this routine's exit -- as
                # long as nothing of this routine's is left on the stack for
                # that return to pop.
                if stack:
                    self.taint.append((pc, f"tail JML with {len(stack)} byte(s) "
                                           f"this routine pushed still on the stack"))
                    continue
                after = self.callee_exits(target, m, x)
                if after is None:
                    self.tails.append((pc, target))
                    continue
                self.exits |= after
                continue
            if mnem in ("JMP", "JML"):     # (abs), (abs,X), [abs]
                decl = self.facts.dispatch.get(pc & 0x7FFFFF)
                table = self.table_targets(pc)
                if decl is None and table is not None:
                    # Table tail: as for a tail JML, each target's exit is
                    # this routine's, provided nothing of ours is on the stack.
                    if stack:
                        self.taint.append((pc, f"table JMP with {len(stack)} byte(s) "
                                               f"this routine pushed still on the stack"))
                        continue
                    per_target = [self.callee_exits(t, m, x) for t in table]
                    if None in per_target:
                        self.taint.append(
                            (pc, "table JMP -- a target's exit width could not be established"))
                        continue
                    self.exits |= set().union(*per_target)
                    continue
                if decl is None:
                    self.taint.append(
                        (pc, f"indirect {mnem} -- no indirect_dispatch declares "
                             f"this site's targets"))
                    continue
                targets, ret_pc = decl
                per_target = [self.callee_exits(t, m, x) for t in targets]
                if None in per_target:
                    self.taint.append(
                        (pc, f"indirect {mnem} -- a declared target's exit "
                             f"width could not be established"))
                    continue
                widths = set().union(*per_target)
                if ret_pc is None:
                    # ptrtail: control leaves for good. Each target's exit is
                    # one of this routine's exits.
                    self.exits |= widths
                    continue
                # ptrcall: each target returns to ret_pc in its own width, so
                # the walk goes on there once per width the targets leave --
                # a PLP further on may well make them all the same again. The
                # target's RTS took the two bytes the PER pushed.
                if stack is not None:
                    if len(stack) < 2 or stack[-1] != ("-",) or stack[-2] != ("-",):
                        self.taint.append(
                            (pc, f"ptrcall {mnem} without the PER's return "
                                 f"address on top of the stack"))
                        continue
                    stack = stack[:-2]
                for em, ex in widths:
                    work.append((ret_pc, em, ex, stack))
                continue
            if mnem in ("JSR", "JSL"):
                # A call does not change the caller's widths unless the callee
                # says so, which is exactly the fact under investigation. Record
                # it and keep going at the current widths.
                if mode == "abs":
                    target = (pc & 0xFF0000) | (self.word(pc + 1) or 0)
                elif mode == "long":
                    target = ((self.byte(pc + 3) or 0) << 16) | (self.word(pc + 1) or 0)
                else:
                    table = self.table_targets(pc)
                    if table is None:
                        self.taint.append((pc, "indirect JSR -- callee not statically known"))
                        continue
                    # A call through a declared table: every target is entered
                    # at the current widths and returns here in its own.
                    self.calls.update(table)
                    per_target = [self.callee_exits(t, m, x) for t in table]
                    if None in per_target:
                        self.taint.append(
                            (pc, "table JSR -- a target's exit width could not be established"))
                        continue
                    for em, ex in set().union(*per_target):
                        work.append((nxt, em, ex, stack))
                    continue
                self.calls.add(target)
                after = self.callee_exits(target, m, x)
                if after is None:
                    self.taint.append(
                        (pc, f"call to ${target >> 16:02X}:{target & 0xFFFF:04X} "
                             f"-- its exit width could not be established, so the "
                             f"width here is unknown"))
                    continue
                for em, ex in after:         # empty: nothing comes back
                    work.append((nxt, em, ex, stack))
                continue
            work.append((nxt, m, x, stack))

    def table_targets(self, pc: int) -> list[int] | None:
        """The targets of a declared `idx:X` table at this `JSR`/`JMP
        (table,X)`, read from the ROM in the program bank."""
        count = self.facts.tables.get(pc & 0x7FFFFF) if self.facts else None
        if count is None:
            return None
        base = self.word(pc + 1)
        if base is None:
            return None
        out = []
        for i in range(count):
            w = self.word((pc & 0xFF0000) | ((base + 2 * i) & 0xFFFF))
            if w is None:
                return None
            out.append((pc & 0xFF0000) | w)
        return out

    def render(self, pc: int, op: int, mnem: str, mode: str, m: int, x: int) -> str:
        if mode in ("imp", "acc"):
            return mnem + (" A" if mode == "acc" else "")
        if mode == "imm_m" or mode == "imm_x":
            wide = (mode == "imm_m" and not m) or (mode == "imm_x" and not x)
            v = self.word(pc + 1) if wide else self.byte(pc + 1)
            return f"{mnem} #${v:0{4 if wide else 2}X}" if v is not None else f"{mnem} #?"
        if mode == "imm8":
            v = self.byte(pc + 1)
            return f"{mnem} #${v:02X}" if v is not None else f"{mnem} #?"
        if mode == "rel8":
            rel = self.byte(pc + 1) or 0
            if rel >= 0x80:
                rel -= 0x100
            return f"{mnem} ${(pc + 2 + rel) & 0xFFFF:04X}"
        if mode == "rel16":
            rel = self.word(pc + 1) or 0
            if rel >= 0x8000:
                rel -= 0x10000
            return f"{mnem} ${(pc + 3 + rel) & 0xFFFF:04X}"
        if MODES[mode] == 3:
            lo, bank = self.word(pc + 1) or 0, self.byte(pc + 3) or 0
            return f"{mnem} ${bank:02X}{lo:04X}" + (",X" if mode == "longx" else "")
        if MODES[mode] == 2:
            v = self.word(pc + 1) or 0
            suffix = {"abs": "", "absx": ",X", "absy": ",Y", "iabs": ")",
                      "iabsx": ",X)", "labs": "]", "block": "", "rel16": ""}[mode]
            prefix = {"iabs": "(", "iabsx": "(", "labs": "["}.get(mode, "")
            return f"{mnem} {prefix}${v:04X}{suffix}"
        v = self.byte(pc + 1) or 0
        suffix = {"dp": "", "dpx": ",X", "dpy": ",Y", "idp": ")", "idx": ",X)",
                  "idy": "),Y", "ldp": "]", "ldy": "],Y", "sr": ",S",
                  "sry": ",S),Y", "pei": ")"}[mode]
        prefix = {"idp": "(", "idx": "(", "idy": "(", "ldp": "[", "ldy": "[",
                  "sry": "("}.get(mode, "")
        return f"{mnem} {prefix}${v:02X}{suffix}"

    def verdict(self) -> tuple[str, str]:
        if self.taint:
            site, why = self.taint[0]
            where = f"${site >> 16:02X}:{site & 0xFFFF:04X}" if site else "walk"
            extra = f" (+{len(self.taint) - 1} more)" if len(self.taint) > 1 else ""
            return "UNKNOWN", f"{where}: {why}{extra}"
        if self.tails:
            site, tgt = self.tails[0]
            return "UNKNOWN", (f"${site >> 16:02X}:{site & 0xFFFF:04X}: tail JML to "
                               f"${tgt >> 16:02X}:{tgt & 0xFFFF:04X} -- exits there, "
                               f"analyse that address instead")
        if not self.exits:
            # Nothing tainted and no tail left: every path loops or calls
            # something that never returns.
            return "NORETURN", "no reachable RTS/RTL -- never returns"
        if len(self.exits) > 1:
            return "CONFLICT", ", ".join(f"M{m}X{x}" for m, x in sorted(self.exits))
        m, x = next(iter(self.exits))
        return "PROVEN", f"M{m}X{x}"


ALL_MX = ((0, 0), (0, 1), (1, 0), (1, 1))


def prove_broadcast(rom: bytes, pc: int, facts, memo) -> tuple[str, str, tuple[int, int] | None]:
    """Can `exit_mx_at pc m x` be written for this address?

    Only if every entry width leads to the same exit width, since the directive
    is broadcast over all four. Returns (verdict, detail, exit widths).
    """
    seen: set[tuple[int, int]] = set()
    for m, x in ALL_MX:
        w = Walk(rom, pc, m, x, facts=facts, memo=memo)
        w.run()
        verdict, detail = w.verdict()
        if verdict != "PROVEN":
            return verdict, f"entered M{m}X{x}: {detail}", None
        seen |= w.exits
        if len(seen) > 1:
            return ("ENTRY-DEPENDENT",
                    "exit follows the entry width (" +
                    ", ".join(f"M{a}X{b}" for a, b in sorted(seen)) +
                    ") -- exit_mx_at broadcasts one value over all four "
                    "entry variants, so it cannot express this", None)
    return "PROVEN", f"M{next(iter(seen))[0]}X{next(iter(seen))[1]} from every entry", next(iter(seen))


def prove_variant(rom: bytes, pc: int, m: int, x: int, facts) -> tuple[str, str, tuple[int, int] | None]:
    """The exit width of one entry variant -- what `exit_mx_variant` declares.

    First a plain walk. If that cannot finish because the routine is reached
    again from inside itself (a dispatcher whose handler is the main loop that
    calls the dispatcher), the claim is proved by induction: assume the inner
    call returns at width E and check that every return then comes out at E.
    That is sound for the property claimed -- *if* the routine returns, it
    returns at E -- because an inner call that returns does so by a shorter
    run than the outer one. Each attempt gets its own memo, so nothing proved
    under an assumption is reused without it.
    """
    w = Walk(rom, pc, m, x, facts=facts, memo={}, stack=frozenset({pc}))
    w.run()
    verdict, detail = w.verdict()
    if verdict == "PROVEN":
        return verdict, detail, next(iter(w.exits))
    if verdict != "UNKNOWN":
        return verdict, detail, None
    for guess in ALL_MX:
        w2 = Walk(rom, pc, m, x, facts=facts, memo={}, stack=frozenset({pc}),
                  assume={(pc, m, x): guess})
        w2.run()
        v2, _ = w2.verdict()
        if v2 == "PROVEN" and w2.exits == {guess}:
            return "PROVEN", (f"M{guess[0]}X{guess[1]}, by induction over the "
                              f"routine's calls back into itself"), guess
    return verdict, detail, None


def parse_addr(s: str) -> int:
    s = s.replace("$", "")
    if ":" in s:
        b, a = s.split(":")
        return (int(b, 16) << 16) | int(a, 16)
    return int(s, 16)


def load_rom(path: str) -> bytes:
    if not os.path.exists(path):
        print(f"{path} not found", file=sys.stderr)
        raise SystemExit(1)
    with open(path, "rb") as fh:
        return fh.read()


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("addr", nargs="?", help="bank:addr, e.g. 00:8205")
    ap.add_argument("--mx", default="1,1", help="entry widths M,X (default 1,1)")
    ap.add_argument("--rom", default="metalmarines.sfc")
    ap.add_argument("--cfg-dir", default="recomp",
                    help="bank cfgs to read exit_mx_at and indirect_dispatch "
                         "facts from (pass '' to prove from bytes alone)")
    ap.add_argument("--ignore-declared-exits", action="store_true",
                    help="keep the indirect_dispatch facts but prove every "
                         "callee exit from scratch instead of trusting an "
                         "existing exit_mx_at. Use this to re-validate a set "
                         "of declarations without the circularity of letting "
                         "them vouch for each other.")
    ap.add_argument("--exit-only", action="store_true", help="print the verdict only")
    ap.add_argument("--verify", nargs="+", metavar="ADDR:M,X",
                    help="batch mode: verdict per address, cfg lines for the PROVEN ones")
    ap.add_argument("--verify-variant", nargs="+", metavar="ADDR:M,X",
                    help="batch mode for single entry variants: proves the exit of "
                         "exactly that entry width and prints `exit_mx_variant` lines")
    ap.add_argument("--manifest", metavar="JSON",
                    help="also take the exit widths in this program_manifest.json "
                         "as known -- what the generated code already relies on")
    args = ap.parse_args()

    rom = load_rom(args.rom)
    facts = CfgFacts(args.cfg_dir or None)
    if args.manifest:
        n = facts.load_manifest(args.manifest)
        print(f"({n} exit widths taken from {args.manifest})")
    if args.ignore_declared_exits:
        facts.exits = {}
    memo: dict = {}

    if args.verify_variant:
        lines: list[str] = []
        print(f"{'variant':<18}{'verdict':<12}detail")
        for spec in args.verify_variant:
            a, mx = spec.rsplit(":", 1)
            pc = parse_addr(a)
            m, x = (int(v) & 1 for v in mx.split(","))
            v, detail, widths = prove_variant(rom, pc, m, x, facts)
            print(f"${pc >> 16:02X}:{pc & 0xFFFF:04X} M{m}X{x}    {v:<12}{detail}")
            if widths is not None:
                lines.append(f"exit_mx_variant {pc >> 16:02x}{pc & 0xFFFF:04x} {m} {x} "
                             f"{widths[0]} {widths[1]}")
        if lines:
            print(f"\n{len(lines)} proven -- per entry variant, safe to paste:\n")
            for line in lines:
                print("  " + line)
        else:
            print("\nnothing proven; declare none of these")
        return 0

    if args.verify:
        proven: list[tuple[int, int, int]] = []
        print(f"{'address':<12}{'verdict':<16}detail")
        done: set[int] = set()
        for spec in args.verify:
            a, _, mx = spec.partition(":")
            if "," not in mx:
                a, mx = spec.rsplit(":", 1) if spec.count(":") > 1 else (spec, args.mx)
            pc = parse_addr(a)
            if pc in done:
                continue
            done.add(pc)
            v, detail, widths = prove_broadcast(rom, pc, facts, memo)
            print(f"${pc >> 16:02X}:{pc & 0xFFFF:04X}    {v:<16}{detail}")
            if widths is not None:
                proven.append((pc, widths[0], widths[1]))
        if proven:
            print(f"\n{len(proven)} proven -- safe to paste into the matching bank cfg:\n")
            for pc, em, ex in proven:
                print(f"  exit_mx_at {pc >> 16:02x}{pc & 0xFFFF:04x} {em} {ex}")
        else:
            print("\nnothing proven; declare none of these")
        return 0

    if not args.addr:
        ap.error("give an address, or --verify")
    pc = parse_addr(args.addr)
    m, x = (int(v) & 1 for v in args.mx.split(","))
    w = Walk(rom, pc, m, x, facts=facts, memo=memo)
    w.run()
    v, detail = w.verdict()

    if not args.exit_only:
        for site, lm, lx, text in sorted(w.lines):
            print(f"${site >> 16:02X}:{site & 0xFFFF:04X}  m{lm}x{lx}  {text}")
        print()
        if w.calls:
            print("calls: " + ", ".join(f"${c >> 16:02X}:{c & 0xFFFF:04X}"
                                        for c in sorted(w.calls)))
        print(f"{len(w.lines)} instruction(s), {len(w.seen)} (pc,m,x) state(s)")
    print(f"exit verdict: {v} -- {detail}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
