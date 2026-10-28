#!/usr/bin/env python3
"""Merge MM_MX_CENSUS runs into recomp/*.cfg root declarations.

The host's MM_MX_CENSUS knob (src/main.c) reports, for every JSR/JSL target it
sees execute, which M/X widths it was entered at and which it returned at. One
run only covers what that save state reaches, so the useful artifact is the
union over a cold boot plus every captured state.

Two things come out of the union:

  entry_mx   An address entered at exactly one width across every run has an
             observed entry ABI, and can be declared as a `func` root. That
             matters more than it sounds: the recompiler only AOT-compiles the
             declared variant, and an address it has no root for is not
             compiled at all.
  exit_mx    An address that *returns* at a width it wasn't entered at. The
             analyzer derives exit widths from the bytes on its own and gets
             these right unaided -- adding the annotation was measured to
             produce byte-identical output -- so it is emitted as
             documentation and as a guard, not as a fix.

             Emitted as a standalone `exit_mx_at <24-bit addr> <m> <x>` line.
             The inline `exit_mx:M,X` token on a `func` line parses in both
             cfg loaders but the native analyzer never reads it back
             (`recompiler-rs/src/bin/analyze.rs` builds `declared_exit_modes`
             from `cfg.exit_mx_at` and `cfg.exit_mx_at_per_variant` only), so
             the inline form is silently inert under the default backend.

Indirect-JMP landings are folded in on the same terms. Metal Marines reaches
its per-screen code through `JMP (table,X)` dispatchers, which push nothing and
return nothing, so there is no call to observe -- and static analysis can't
follow them either, which is why those roots would otherwise be hand-written.
The host watches where the jump lands and reports it under a `dispatch` prefix;
a landing is a root with an observed entry width and no return contract, so it
gets the same `entry_mx` treatment and no `exit_mx_at`.

Deliberate limit: an address entered at more than one width is reported but
NOT emitted. The cfg format takes one entry width per root, so picking the
majority would silently strand the other call site in LLE; those need a human
decision. `tools/mx_coverage.py` says which width the decoder is actually
missing.

Usage:
    python3 tools/mx_census_merge.py <census-log>... [--cfg-dir recomp]
                                     [--emit] [--min-states N]

Without --emit it only reports. With --emit it appends a generated block to
each bank cfg, replacing any block it wrote previously (delimited by markers),
so re-running with wider coverage updates in place and never duplicates.

To collect logs:
    MM_MX_CENSUS=1 build/.../MetalMarinesSNESRecomp.exe metalmarines.sfc \
        --qualify 3600 2> cold.txt
    for i in 1 2 3 4 5 6 7 8; do
      MM_MX_CENSUS=1 build/.../MetalMarinesSNESRecomp.exe metalmarines.sfc \
          --load-state savestate_$i.bin --qualify 600 2> ss$i.txt
    done
"""

from __future__ import annotations

import argparse
import collections
import os
import re
import sys

BEGIN = "# --- BEGIN mx_census_merge generated roots ---"
END = "# --- END mx_census_merge generated roots ---"

SITE_RE = re.compile(r"^\$(?P<bank>[0-9A-Fa-f]{2}):(?P<addr>[0-9A-Fa-f]{4})\s+calls=(?P<calls>\d+)")
ENTRY_RE = re.compile(r"(M\dX\d)=(\d+)")
PAIR_RE = re.compile(r"(M\dX\d)->(M\dX\d)=(\d+)")
ABNORMAL_RE = re.compile(r"no-rts-exit=(\d+)")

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

DISPATCH_RE = re.compile(
    r"^dispatch \$(?P<bank>[0-9A-Fa-f]{2}):(?P<addr>[0-9A-Fa-f]{4})\s+"
    r"via=\$(?P<site>[0-9A-Fa-f]{2}:[0-9A-Fa-f]{4})\((?P<kind>[0-9a-f]{2})\)\s+"
    r"lands=(?P<lands>\d+)")


def mx_to_pair(s: str) -> tuple[int, int]:
    return int(s[1]), int(s[3])


class Site:
    __slots__ = ("bank", "addr", "entry", "pairs", "abnormal", "states",
                 "calls", "via")

    def __init__(self, bank: int, addr: int) -> None:
        self.bank = bank
        self.addr = addr
        self.entry: collections.Counter = collections.Counter()
        self.pairs: collections.Counter = collections.Counter()
        self.abnormal = 0
        self.states: set[str] = set()
        self.calls = 0
        # Dispatcher sites that jumped here, if this entry is an indirect-JMP
        # landing rather than a call target. Empty for ordinary callees.
        self.via: set[str] = set()

    @property
    def key(self) -> tuple[int, int]:
        return (self.bank, self.addr)

    @property
    def exit_overrides(self) -> dict[str, int]:
        """Exit widths that differ from the entry width, with hit counts."""
        out: collections.Counter = collections.Counter()
        for (e, x), n in self.pairs.items():
            if e != x:
                out[x] += n
        return dict(out)


def parse(paths: list[str]) -> dict[tuple[int, int], Site]:
    sites: dict[tuple[int, int], Site] = {}
    for path in paths:
        tag = os.path.splitext(os.path.basename(path))[0]
        with open(path, encoding="utf-8", errors="replace") as fh:
            for line in fh:
                m = SITE_RE.match(line)
                if not m:
                    continue
                key = (int(m.group("bank"), 16), int(m.group("addr"), 16))
                site = sites.get(key)
                if site is None:
                    site = sites[key] = Site(*key)
                site.states.add(tag)
                site.calls += int(m.group("calls"))
                body = line[m.end():]
                for width, n in entry_counts(body):
                    site.entry[width] += n
                for e, x, n in PAIR_RE.findall(body):
                    site.pairs[(e, x)] += int(n)
                abn = ABNORMAL_RE.search(body)
                if abn:
                    site.abnormal += int(abn.group(1))
                    continue

    for path in paths:
        tag = os.path.splitext(os.path.basename(path))[0]
        with open(path, encoding="utf-8", errors="replace") as fh:
            for line in fh:
                d = DISPATCH_RE.match(line)
                if not d:
                    continue
                key = (int(d.group("bank"), 16), int(d.group("addr"), 16))
                site = sites.get(key)
                if site is None:
                    site = sites[key] = Site(*key)
                site.states.add(tag)
                site.calls += int(d.group("lands"))
                site.via.add(f"${d.group('site')}")
                for width, n in entry_counts(line[d.end():]):
                    site.entry[width] += n
    return sites


def cfg_lines_for_bank(sites: list[Site], declared: set[int]) -> list[str]:
    lines: list[str] = []
    for s in sorted(sites, key=lambda s: s.addr):
        if s.addr in declared:
            continue
        if len(s.entry) != 1:
            continue
        width = next(iter(s.entry))
        m, x = mx_to_pair(width)
        decl = f"func fn_{s.bank:02x}{s.addr:04x}  {s.addr:04x}  entry_mx:{m},{x}"
        states = ','.join(sorted(s.states))
        if s.via:
            comment = (f"# {s.calls} JMP landings via {','.join(sorted(s.via))}, "
                       f"{len(s.states)} state(s): {states}")
        else:
            comment = f"# {s.calls} calls, {len(s.states)} state(s): {states}"
        if s.abnormal:
            comment += f", {s.abnormal} non-RTS exit(s)"
        lines.append(f"{decl:<64}{comment}")
        # An indirect-JMP landing has no return contract to declare.
        over = {} if s.via else s.exit_overrides
        if len(over) == 1:
            ex_m, ex_x = mx_to_pair(next(iter(over)))
            note = f"# observed exit width, differs from entry {width}"
            lines.append(f"{f'exit_mx_at {s.bank:02x}{s.addr:04x} {ex_m} {ex_x}':<64}{note}")
    return lines


def declared_addrs(path: str) -> set[int]:
    """Addresses already declared by hand, i.e. outside the generated block."""
    out: set[int] = set()
    if not os.path.exists(path):
        return out
    inside = False
    with open(path, encoding="utf-8") as fh:
        for line in fh:
            st = line.strip()
            if st == BEGIN:
                inside = True
                continue
            if st == END:
                inside = False
                continue
            if inside:
                continue
            tok = st.split()
            if len(tok) >= 3 and tok[0] == "func":
                try:
                    out.add(int(tok[2], 16))
                except ValueError:
                    pass
            elif len(tok) >= 2 and tok[0] == "name":
                try:
                    out.add(int(tok[1], 16) & 0xFFFF)
                except ValueError:
                    pass
    return out


def rewrite(path: str, block: list[str]) -> None:
    with open(path, encoding="utf-8") as fh:
        text = fh.read()
    generated = "\n".join([BEGIN,
                           "# Written by tools/mx_census_merge.py from MM_MX_CENSUS runs.",
                           "# Every entry width below was OBSERVED at runtime, never assumed.",
                           "# Edit the tool or the census inputs, not this block.",
                           *block,
                           END]) + "\n"
    if BEGIN in text:
        head, rest = text.split(BEGIN, 1)
        _, tail = rest.split(END, 1)
        text = head + generated + tail.lstrip("\n")
    else:
        if not text.endswith("\n"):
            text += "\n"
        text += "\n" + generated
    with open(path, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(text)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("logs", nargs="+", help="MM_MX_CENSUS stderr logs")
    ap.add_argument("--cfg-dir", default="recomp")
    ap.add_argument("--emit", action="store_true", help="write the cfg blocks")
    ap.add_argument("--min-states", type=int, default=1,
                    help="only emit roots seen in at least N runs (default 1)")
    args = ap.parse_args()

    sites = parse(args.logs)
    if not sites:
        print("no census lines found -- was MM_MX_CENSUS set?", file=sys.stderr)
        return 1

    by_bank: dict[int, list[Site]] = collections.defaultdict(list)
    for s in sites.values():
        by_bank[s.bank].append(s)

    n_disp = sum(1 for s in sites.values() if s.via)
    print(f"{len(sites)} entry points across {len(args.logs)} run(s) "
          f"({len(sites) - n_disp} call targets, {n_disp} indirect-JMP landings)")

    multi = [s for s in sites.values() if len(s.entry) > 1]
    if multi:
        print(f"\n{len(multi)} entered at more than one width -- NOT emitted, "
              f"one root can only declare one entry width:")
        for s in sorted(multi, key=lambda s: s.key):
            widths = " ".join(f"{k}={v}" for k, v in sorted(s.entry.items()))
            print(f"  ${s.bank:02X}:{s.addr:04X}  {widths}")

    exits = [s for s in sites.values() if s.exit_overrides]
    if exits:
        print(f"\n{len(exits)} return at a width they weren't entered at "
              f"(exit_mx -- a decoder correctness issue for their callers):")
        for s in sorted(exits, key=lambda s: s.key):
            pairs = "  ".join(f"{e}->{x} x{n}"
                              for (e, x), n in sorted(s.pairs.items()) if e != x)
            note = "" if len(s.exit_overrides) == 1 else "  [MULTIPLE exit widths -- needs a human]"
            print(f"  ${s.bank:02X}:{s.addr:04X}  {pairs}  "
                  f"({len(s.states)} state(s)){note}")

    total_new = 0
    for bank in sorted(by_bank):
        path = os.path.join(args.cfg_dir, f"bank{bank:02x}.cfg")
        if not os.path.exists(path):
            print(f"\nbank ${bank:02X}: no {path}, skipping "
                  f"({len(by_bank[bank])} target(s) seen)")
            continue
        eligible = [s for s in by_bank[bank] if len(s.states) >= args.min_states]
        block = cfg_lines_for_bank(eligible, declared_addrs(path))
        total_new += len(block)
        print(f"\nbank ${bank:02X}: {len(block)} new root(s) for {path}")
        if args.emit:
            rewrite(path, block)
        else:
            for line in block:
                print(f"  {line}")

    print(f"\n{total_new} new root(s) total"
          f"{' -- written' if args.emit else ' -- dry run, pass --emit to write'}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
