#!/usr/bin/env python3
"""Prove callee exit widths from the manifest until the pipeline stops moving.

`truncated_call_continuation` is the single biggest reason a variant ends up
`lle_only`: the decoder reached a `JSR`/`JSL`, could not work out what M/X width
that callee returns in, and had to stop following the caller. Every such site is
already named in `src/gen/program_manifest.json` as

    unproven_call_at_<SITE>_to_<TARGET>_m<M>x<X>

which is a complete question -- an address and the widths it is entered at --
so `tools/dis65816_mx.py` can answer it with no reference to what any run
happened to execute. These are facts about the bytes; there is no observation
here to be wrong about, which is what makes the loop safe to automate. (Exit
widths taken from `MM_MX_CENSUS` are *not* safe to automate: see
`docs/PHASE2_AOT.md`.)

Answering one round unblocks callers, which lets the decoder walk further,
which names new unproven callees -- so this iterates: prove, write, regen,
repeat.

It does **not** run blindly to a fixpoint, because more proofs are not
monotonically better. Every proof lets the decoder reach further, and some of
what it then reaches it cannot compile -- so a round can add declarations and
still leave the pipeline worse off. Measured here: running to convergence took
645 AOT-eligible / 90.4% weighted coverage, where stopping three rounds earlier
gave 671 / 91.2%. So each round is scored, and a round that does not improve
the objective is rolled back and the loop stops. The objective is weighted
coverage when census logs are supplied (the honest one -- it measures what the
game actually executes), and AOT-eligible count otherwise.

`--also` takes extra candidates, which is how the census feeds in:
`tools/mx_coverage.py` suggests callees from what actually ran, and those cover
sites the manifest has not named yet. They go through the same prover, so a
wrong suggestion is simply not declared -- the census can only ever widen the
search, never lower the bar.

Each proof is of one entry variant -- the one the site enters it at -- and is
written as `exit_mx_variant <addr> <m> <x> <exit m> <exit x>`. A broadcast
`exit_mx_at` would state the same exit for all four entry variants; most
routines restore their entry width, so that holds for the variant proven and
not for the others.

Writes into a delimited block per bank cfg and rewrites it in place, so it is
safe to re-run. Declarations made by hand elsewhere in the file are left alone
and are never re-proposed: a hand `exit_mx_at` covers every variant of its
address, a hand `exit_mx_variant` the one it names.

Usage:
    python3 tools/prove_exits.py            # dry run: report what it would add
    python3 tools/prove_exits.py --emit     # write, regen, and iterate
    python3 tools/prove_exits.py --emit --max-rounds 3
"""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys

BEGIN = "# --- BEGIN prove_exits generated exit widths ---"
END = "# --- END prove_exits generated exit widths ---"
PREAMBLE = [
    "# Written by tools/prove_exits.py. Every line was proved statically by",
    "# tools/dis65816_mx.py --verify-variant: a width-tracking walk from the",
    "# callee's entry at the named widths that follows both edges of every",
    "# branch and models PHP/PLP, reaching only RTS/RTL sites that agree on",
    "# (m, x). One entry variant per line. No runtime observation is involved.",
    "#",
    "# Do not hand-edit. Add hand-proved lines outside this block instead --",
    "# addresses declared elsewhere in the file are never re-proposed here.",
]

UNPROVEN_RE = re.compile(
    r"unproven_call_at_[0-9A-Fa-f]{6}_to_(?P<target>[0-9A-Fa-f]{6})"
    r"_m(?P<m>\d)x(?P<x>\d)")
DECL_RE = re.compile(r"^\s*exit_mx_at\s+([0-9A-Fa-f]{6})\b", re.M)
VARIANT_RE = re.compile(
    r"^\s*exit_mx_variant\s+(?P<a>[0-9A-Fa-f]{6})\s+(?P<m>[01])\s+(?P<x>[01])"
    r"\s+(?P<em>[01])\s+(?P<ex>[01])", re.M)

Row = tuple[str, int, int, int, int]       # address, entry m, x, exit m, x


def banks(cfg_dir: str) -> dict[int, str]:
    out = {}
    for name in sorted(os.listdir(cfg_dir)):
        m = re.fullmatch(r"bank([0-9a-f]{2})\.cfg", name)
        if m:
            out[int(m.group(1), 16)] = os.path.join(cfg_dir, name)
    return out


def declared(paths: dict[int, str]) -> set:
    """What the hand-written part of the cfgs already declares: an address
    (a broadcast `exit_mx_at` covers all its variants) or an (address, m, x)
    entry variant. The generated block is not counted."""
    found: set = set()
    for path in paths.values():
        text = open(path, encoding="utf-8").read()
        if BEGIN in text:
            head, rest = text.split(BEGIN, 1)
            text = head + rest.split(END, 1)[1]
        found.update(a.lower() for a in DECL_RE.findall(text))
        found.update((v["a"].lower(), int(v["m"]), int(v["x"]))
                     for v in VARIANT_RE.finditer(text))
    return found


def pending(manifest: str, skip: set) -> list[tuple[str, int, int]]:
    with open(manifest, encoding="utf-8") as fh:
        nodes = json.load(fh).get("nodes", {})
    want: set[tuple[str, int, int]] = set()
    for node in nodes.values():
        for reason in node.get("reasons", []):
            m = UNPROVEN_RE.match(reason)
            if not m:
                continue
            key = (m.group("target").lower(), int(m.group("m")), int(m.group("x")))
            if key[0] not in skip and key not in skip:
                want.add(key)
    return sorted(want)


def prove(root: str, rom: str, cfg_dir: str, manifest: str,
          targets: list[tuple[str, int, int]]) -> list[Row]:
    if not targets:
        return []
    cmd = [sys.executable, os.path.join(root, "tools", "dis65816_mx.py"),
           "--rom", rom, "--cfg-dir", cfg_dir, "--manifest", manifest,
           "--verify-variant"] + [f"{a}:{m},{x}" for a, m, x in targets]
    res = subprocess.run(cmd, capture_output=True, text=True, cwd=root)
    if res.returncode != 0:
        print(res.stderr, file=sys.stderr)
        raise SystemExit(f"dis65816_mx.py failed ({res.returncode})")
    return [(v["a"].lower(), int(v["m"]), int(v["x"]), int(v["em"]), int(v["ex"]))
            for v in VARIANT_RE.finditer(res.stdout)]


def rewrite(path: str, rows: list[Row]) -> None:
    text = open(path, encoding="utf-8").read()
    block = "\n".join([BEGIN, *PREAMBLE,
                       *[f"exit_mx_variant {a} {m} {x} {em} {ex}"
                         for a, m, x, em, ex in sorted(rows)],
                       END]) + "\n"
    if BEGIN in text:
        head, rest = text.split(BEGIN, 1)
        text = head + block + rest.split(END, 1)[1].lstrip("\n")
    else:
        text = text.rstrip("\n") + "\n\n" + block
    open(path, "w", encoding="utf-8", newline="\n").write(text)


def find_bash() -> str:
    """Locate a POSIX bash for regen.sh.

    On Windows a bare "bash" resolves to the WSL launcher, which is not the Git
    Bash this project builds under; it fails with a "no distributions
    installed" message rather than anything that looks like a build error.
    Prefer $BASH, then Git's own.
    """
    if os.environ.get("BASH"):
        return os.environ["BASH"]
    for candidate in (r"C:\Program Files\Git\usr\bin\bash.exe",
                      r"C:\Program Files\Git\bin\bash.exe",
                      r"C:\Program Files (x86)\Git\bin\bash.exe"):
        if os.path.exists(candidate):
            return candidate
    return "bash"


def coverage(root: str, logs: list[str]) -> float | None:
    """Weighted share of observed entries that have an AOT body, via
    tools/mx_coverage.py. None when no census logs were supplied."""
    if not logs:
        return None
    res = subprocess.run(
        [sys.executable, os.path.join(root, "tools", "mx_coverage.py"), *logs],
        capture_output=True, text=True, cwd=root)
    m = re.search(r"\((\d+\.\d+)%\)", res.stdout)
    return float(m.group(1)) if m else None


TIERS = {"recomp": "stock", "recomp-enhanced": "enhanced", "recomp-unified": "unified"}


def regen(root: str, cfg_dir: str) -> tuple[int, int]:
    env = dict(os.environ, PYTHON=sys.executable)
    tier = TIERS.get(os.path.basename(os.path.normpath(cfg_dir)), "stock")
    res = subprocess.run([find_bash(), "tools/regen.sh", "--no-tests", "--tier", tier],
                         capture_output=True, text=True, cwd=root, env=env)
    if res.returncode != 0:
        print(res.stdout[-3000:], res.stderr[-3000:], file=sys.stderr)
        raise SystemExit("regen.sh failed")
    # The analyzer's own "analysis: N AOT-eligible" line goes to stderr; the
    # emitter's summary is on stdout. Read either.
    out = res.stdout + res.stderr
    m = (re.search(r"v2_emit: \d+ roots, (\d+) exact AOT variants, (\d+) LLE variants", out)
         or re.search(r"analysis: (\d+) AOT-eligible, (\d+) LLE-only", out))
    if not m:
        raise SystemExit("regen.sh printed no AOT/LLE summary -- cannot score the round")
    return int(m.group(1)), int(m.group(2))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--cfg-dir", default="recomp")
    ap.add_argument("--manifest", default=os.path.join("src", "gen", "program_manifest.json"))
    ap.add_argument("--rom", default="metalmarines.sfc")
    ap.add_argument("--emit", action="store_true", help="write the cfg blocks and regen")
    ap.add_argument("--max-rounds", type=int, default=8)
    ap.add_argument("--census", nargs="*", default=[], metavar="LOG",
                    help="MM_MX_CENSUS logs. When given, rounds are scored by "
                         "weighted coverage of what actually executes rather "
                         "than by raw AOT-eligible count -- the more honest "
                         "objective, since a round can raise the count while "
                         "lowering how much of the hot path is compiled.")
    ap.add_argument("--also", nargs="*", default=[], metavar="ADDR:M,X",
                    help="extra candidates to try each round, e.g. the ones "
                         "tools/mx_coverage.py suggests from census evidence. "
                         "They are still only declared if the prover proves "
                         "them, so passing a wrong guess here is harmless.")
    args = ap.parse_args()

    root = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
    os.chdir(root)
    paths = banks(args.cfg_dir)
    if not paths:
        print(f"no bank*.cfg under {args.cfg_dir}", file=sys.stderr)
        return 1
    if not os.path.exists(args.manifest):
        print(f"{args.manifest} not found -- run tools/regen.sh first", file=sys.stderr)
        return 1

    # Carry forward whatever a previous run of this tool already wrote, so a
    # re-run is idempotent rather than starting from an empty block.
    # Broadcast lines a version before per-variant output may have left in the
    # block are dropped: whatever they still answer is re-proposed and proven
    # per variant.
    accumulated: dict[tuple[str, int, int], Row] = {}
    for path in paths.values():
        text = open(path, encoding="utf-8").read()
        if BEGIN in text:
            block = text.split(BEGIN, 1)[1].split(END, 1)[0]
            for v in VARIANT_RE.finditer(block):
                row = (v["a"].lower(), int(v["m"]), int(v["x"]), int(v["em"]), int(v["ex"]))
                accumulated[row[:3]] = row

    hand = declared(paths)
    total_new = 0

    def write_all(rows: dict[tuple[str, int, int], Row]) -> None:
        by_bank: dict[int, list[Row]] = {b: [] for b in paths}
        for row in rows.values():
            bank = int(row[0][:2], 16)
            if bank in by_bank:
                by_bank[bank].append(row)
        for bank, rs in by_bank.items():
            rewrite(paths[bank], rs)

    def score() -> tuple[float, str]:
        aot, lle = regen(root, args.cfg_dir)
        cov = coverage(root, args.census)
        if cov is None:
            return float(aot), f"{aot} AOT-eligible, {lle} LLE-only"
        return cov, f"{aot} AOT-eligible, {lle} LLE-only, {cov:.1f}% covered"

    best = None
    if args.emit:
        best, how = score()
        print(f"baseline: {how}")

    for rnd in range(1, args.max_rounds + 1):
        skip = hand | set(accumulated)
        todo = pending(args.manifest, skip)
        for spec in args.also:
            a, _, mx = spec.partition(":")
            a = a.lower().replace("$", "").replace(":", "")
            if a in skip or "," not in mx:
                continue
            m, x = (int(v) & 1 for v in mx.split(","))
            if (a, m, x) not in todo:
                todo.append((a, m, x))
        todo.sort()
        found = prove(root, args.rom, args.cfg_dir, args.manifest, todo)
        print(f"round {rnd}: {len(todo)} unproven callee(s) named, {len(found)} proved")
        if not found:
            break
        if not args.emit:
            total_new += len(found)
            for a, m, x, em, ex in sorted(found):
                print(f"  exit_mx_variant {a} {m} {x} {em} {ex}")
            break
        previous = dict(accumulated)
        for row in found:
            accumulated[row[:3]] = row
        write_all(accumulated)
        now, how = score()
        if best is not None and now <= best:
            print(f"          -> {how} -- no better than {best:g}, rolling back")
            accumulated = previous
            write_all(accumulated)
            regen(root, args.cfg_dir)
            break
        print(f"          -> {how}")
        best = now
        total_new += len(found)

    print(f"\n{len(accumulated)} exit width(s) declared "
          f"({total_new} added this run, {rnd} round(s))"
          f"{'' if args.emit else ' -- dry run, pass --emit to write'}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
