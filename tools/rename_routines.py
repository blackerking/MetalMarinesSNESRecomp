#!/usr/bin/env python3
"""Rename compiled routines everywhere a name is written, and prove the
generated code changed in nothing but the names.

    python tools/rename_routines.py snapshot           # copy src/gen* aside
    python tools/rename_routines.py apply Old=New ...  # edit cfgs, docs, host code
    bash tools/regen.sh --tier unified  (and stock, enhanced -- twice each)
    python tools/rename_routines.py check Old=New ...  # compare with the snapshot

`apply` rewrites, as whole words:

* every tier's bank cfgs -- `func` lines, `symbol`/`name` lines and other
  routines' comments that mention the old name. The renamed `func` line's
  own comment gains "Was <Old>", unless it already says so;
* `docs/*.md`, `README.md` and `CONTRIBUTING.md`, in backticks only, and
  not on a line that tells the history ("was", "renamed", "earlier" ...);
* host code under `src/` and `tools/` that calls a generated variant by
  name (`Old_M0X0`) or names the routine in a comment.

A rename needs two regenerations per tier: the first still emits the old
name from funcs.h's aliases and rewrites funcs.h, the second emits the new
one. `check` then reads every generated `.c` of the three tiers, maps the
old names to the new in the snapshot, ignores the digests, and compares
the sorted lines -- the emit order follows the names. Anything else that
changed is printed; a clean rename prints `0` for every tier.
"""
from __future__ import annotations

import argparse
import glob
import os
import re
import shutil
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
TIERS = ("src/gen", "src/gen-unified", "src/gen-enhanced")
CFG_DIRS = ("recomp", "recomp-unified", "recomp-enhanced")
HISTORY = re.compile(r"\b(was|Was|were|formerly|renamed|old name|earlier|used to|"
                     r"first written|credited)\b")
SNAPSHOT = os.path.join(ROOT, "build-aot", "rename-snapshot")


def pairs(args: list[str]) -> list[tuple[str, str]]:
    out = []
    for a in args:
        old, sep, new = a.partition("=")
        if not sep or not re.fullmatch(r"[A-Za-z_]\w*", old) or not re.fullmatch(r"[A-Za-z_]\w*", new):
            raise SystemExit(f"rename_routines: '{a}' is not Old=New")
        out.append((old, new))
    return out


def rewrite(path: str, fn) -> bool:
    raw = open(path, encoding="utf-8", newline="").read()
    nl = "\r\n" if "\r\n" in raw else "\n"
    lines = raw.split(nl)
    new = [fn(line) for line in lines]
    if new == lines:
        return False
    open(path, "w", encoding="utf-8", newline="").write(nl.join(new))
    return True


def apply(ren: list[tuple[str, str]]) -> int:
    changed = []

    def cfg_line(line: str) -> str:
        m = re.match(r"^(\s*func\s+)(\w+)(\s+)([0-9A-Fa-f]{4}\b.*)$", line)
        for old, new in ren:
            if m and m.group(2) == old:
                pad = " " * max(1, len(m.group(3)) - (len(new) - len(old)))
                rest = re.sub(r"\b%s\b" % old, new, m.group(4))
                if "#" in rest and f"Was {old}" not in rest:
                    rest = rest.rstrip()
                    rest += ("" if rest.endswith(".") else ".") + f" Was {old}"
                line = f"{m.group(1)}{new}{pad}{rest}"
                m = None
            else:
                line = re.sub(r"\b%s\b(?!_M[01]X[01])" % old, new, line) \
                    if not re.search(r"\bWas %s\b" % old, line) else line
        return line

    for d in CFG_DIRS:
        for p in sorted(glob.glob(os.path.join(ROOT, d, "bank*.cfg"))):
            if rewrite(p, cfg_line):
                changed.append(p)

    def doc_line(line: str) -> str:
        if HISTORY.search(line):
            return line
        for old, new in ren:
            line = line.replace(f"`{old}`", f"`{new}`")
        return line

    docs = glob.glob(os.path.join(ROOT, "docs", "*.md")) + \
        [os.path.join(ROOT, f) for f in ("README.md", "CONTRIBUTING.md")]
    for p in sorted(docs):
        if not os.path.exists(p):
            continue
        if rewrite(p, doc_line):
            changed.append(p)

    def code_line(line: str) -> str:
        for old, new in ren:
            line = re.sub(r"\b%s(_M[01]X[01])\b" % old, new + r"\1", line)
            if re.match(r"\s*(#|//|\*|/\*)", line) or "#" in line:
                line = re.sub(r"\b%s\b" % old, new, line)
        return line

    code = glob.glob(os.path.join(ROOT, "src", "*.[ch]")) + \
        glob.glob(os.path.join(ROOT, "tools", "*.py"))
    for p in sorted(code):
        if os.path.basename(p) == os.path.basename(__file__):
            continue
        if rewrite(p, code_line):
            changed.append(p)
    for p in changed:
        print("rewrote", os.path.relpath(p, ROOT))
    print("now regenerate every tier twice, then run `check` with the same pairs")
    return 0


def snapshot() -> int:
    shutil.rmtree(SNAPSHOT, ignore_errors=True)
    for t in TIERS:
        src = os.path.join(ROOT, t)
        if os.path.isdir(src):
            shutil.copytree(src, os.path.join(SNAPSHOT, os.path.basename(t)))
    print("snapshot in", os.path.relpath(SNAPSHOT, ROOT))
    return 0


def check(ren: list[tuple[str, str]]) -> int:
    bad_total = 0
    for t in TIERS:
        base = os.path.join(SNAPSHOT, os.path.basename(t))
        if not os.path.isdir(base):
            continue
        bad = 0
        for f in sorted(glob.glob(os.path.join(ROOT, t, "*.c"))):
            before = os.path.join(base, os.path.basename(f))
            if not os.path.exists(before):
                print(f"{t}: {os.path.basename(f)} is new")
                bad += 1
                continue
            a = open(before, encoding="utf-8").read()
            for old, new in ren:
                a = re.sub(r"\b%s(?=_M[01]X[01]\b|\b)" % old, new, a)
            b = open(f, encoding="utf-8").read()
            a = re.sub(r'"[0-9a-f]{64}"', "H", a)
            b = re.sub(r'"[0-9a-f]{64}"', "H", b)
            if sorted(a.splitlines()) != sorted(b.splitlines()):
                print(f"{t}: {os.path.basename(f)} differs beyond the names")
                bad += 1
        print(f"{t}: {bad}")
        bad_total += bad
    return 1 if bad_total else 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command", choices=("snapshot", "apply", "check"))
    ap.add_argument("pairs", nargs="*")
    args = ap.parse_args()
    if args.command == "snapshot":
        return snapshot()
    ren = pairs(args.pairs)
    if not ren:
        raise SystemExit("rename_routines: give Old=New pairs")
    return apply(ren) if args.command == "apply" else check(ren)


if __name__ == "__main__":
    sys.exit(main())
