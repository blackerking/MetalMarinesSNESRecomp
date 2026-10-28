#!/usr/bin/env python3
"""Which parts of the game are decompiled, and which routines are not yet.

"Decompiled" in this project means understood and named: a routine carries a
semantic name in the bank cfgs (`func` / `name`), with its evidence in
docs/SYMBOL_MAP.md. The recompiler also compiles routines nobody has named --
callees and dispatch-table targets its decoder reached on its own -- and emits
them as `bank_BB_AAAA`. Those are the ones still to do.

This places every one of them in a part of the game, the way the game is
built rather than the way the ROM is laid out:

    cinematics    the intro, the title loop, the scenes and the ending
    menus         title menu, options, password, mission select and advice
    comms         Bowman's briefings and the enemy communications
    build         base and unit deployment, the battlefield, the economy
    attack        the attack map, sorties, weapons, ICBMs, the robot
    system        shared machinery: DMA, VRAM lists, OAM, input, maths, APU

The method, all static and all from files in the repo:

  1. every routine's start address -- named ones from the cfgs, unnamed ones
     from the generated C -- so any address can be placed inside a routine;
  2. the declared `indirect_dispatch` tables: a table's site lies inside one
     routine, and every target of the table belongs where that routine does.
     Most of the unnamed routines are reached only this way;
  3. the call graph of the generated C, for everything else;
  4. a part for each *named* routine, from its name -- the names are the
     project's own decompilation, so they are the ground truth here.

Usage:
    python3 tools/decomp_status.py                 # the summary per part
    python3 tools/decomp_status.py --list          # every unnamed routine
    python3 tools/decomp_status.py --part build    # one part's unnamed ones
"""

from __future__ import annotations

import argparse
import collections
import glob
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# Name prefixes -> part. Checked in order; the first match wins. These follow
# the names the project has given its routines, and the mode handlers'
# documented purpose in recomp-unified/bank00.cfg.
PARTS = [
    # The seven scenes of the $00:DC07 chain are not all cinematics: 1 is the
    # communication, 2 the attack map, 6 UNIT DATA; 3, 4 and 5 are the epilogue,
    # GAME OVER and the screen between stages; 0 is the attract intro.
    ('comms', r'^(MsgL|Msg|Message|Briefing|Bowman|Comm|Text|Font|Mode05|Mode21|Scene1|Face)(_|$)'),
    # Mode 0 is the boot sequence before the intro: its sub-modes load a
    # screen, hold a timer, reset the audio and step into mode 1.
    ('cinematics', r'^(Scene[0345]?|SceneChain|Ending|Intro|Mode7|'
                   r'Mode0[0-2]|Mode17|Mode2[03])(_|$)'),
    ('menus', r'^(Options|Menu|Password|Advice|Operation|Title|Mode00|Mode04)(_|$)'),
    ('attack', r'^(AttackMap|Sortie|Icbm|Missile|MechAnim|Robot|RobotMove|Radar|Marines?|'
               r'Mode09|Mode1[0-6]|Mode18|Mode19|Scene2|Effects|Weapon)(_|$)'),
    ('build', r'^(Hud|Place|Unit|UnitDeploy|Build|BaseDeploy|Factory|Bases|Cursor|Cursor1BF0|'
              r'MapCursor|Camera|Iso|IsoLine|IsoTile|IsoBuffer|MapRecords?|MapObject|MapView|'
              r'Map|Minimap|Records?|RecordAnim|Ai|Resource|Stage|Terrain|Cells|Status|Timer|'
              r'Entities|Entity|EntitySeg|Entities1180|Marker|Mode0[678]|Mode22|Scene6|SubMode07|'
              r'SubMode|SubModeDispatch|Anim|Object|Type|Num)(_|$)'),
    ('system', r'.'),
]

# Names that say how a routine dispatches, not what for -- `Dispatch_dp84_*`,
# `Frame_SetupAndDispatch`, the `SubMode_*` helpers every mode shares. They
# take their part from whoever reaches them, the way unnamed routines do;
# classed by their own name they put a whole mode's handlers under 'system'.
TRANSPARENT = re.compile(r'^(Dispatch|Frame_SetupAndDispatch|SubModeDispatch|SubMode|Thunk|'
                         r'ScreenMode|Screen)(_|$)')

FUNC_RE = re.compile(r'^\s*func\s+(\S+)\s+([0-9A-Fa-f]{1,4})\b', re.M)
NAME_RE = re.compile(r'^\s*name\s+([0-9A-Fa-f]{6})\s+(\S+)', re.M)
DISP_RE = re.compile(r'^\s*indirect_dispatch\s+([0-9A-Fa-f]{1,4})\s+\d+\s+\S+\s+targets:([0-9A-Fa-f,]+)',
                     re.M)
GEN_DEF = re.compile(r'^(?:static\s+)?RecompReturn\s+([A-Za-z0-9_]+)\s*\(CpuState\s*\*\s*cpu\)\s*\{')
CALL_RE = re.compile(r'\b([A-Za-z][A-Za-z0-9_]*)\s*\(\s*cpu\b')
VARIANT = re.compile(r'_M[01]X[01]$')
UNNAMED = re.compile(r'^bank_([0-9A-Fa-f]{2})_([0-9A-Fa-f]{4})$')


def part_of_name(name: str) -> str:
    for part, pat in PARTS:
        if re.search(pat, name):
            return part
    return 'system'


def load(cfg_dir: str, gen_dir: str):
    addr_name: dict[int, str] = {}
    tables: list[tuple[int, list[int]]] = []
    for path in sorted(glob.glob(os.path.join(cfg_dir, 'bank*.cfg'))):
        bank = int(re.search(r'bank([0-9A-Fa-f]{2})', path).group(1), 16)
        text = open(path, encoding='utf-8', errors='replace').read()
        for name, a in FUNC_RE.findall(text):
            addr_name[(bank << 16) | int(a, 16)] = name
        for a, name in NAME_RE.findall(text):
            addr_name.setdefault(int(a, 16), name)
        for site, targets in DISP_RE.findall(text):
            tables.append(((bank << 16) | int(site, 16),
                           [int(t, 16) for t in targets.split(',') if t]))

    defined: set[str] = set()
    calls: dict[str, set[str]] = collections.defaultdict(set)
    for path in sorted(glob.glob(os.path.join(gen_dir, '*.c'))):
        cur, depth = None, 0
        for line in open(path, encoding='utf-8', errors='replace'):
            if cur is None:
                m = GEN_DEF.match(line)
                if m:
                    cur = VARIANT.sub('', m.group(1))
                    defined.add(cur)
                    depth = line.count('{') - line.count('}')
                continue
            depth += line.count('{') - line.count('}')
            for c in CALL_RE.findall(line):
                c = VARIANT.sub('', c)
                if c != cur:
                    calls[cur].add(c)
            if depth <= 0:
                cur = None
    for n in defined:
        m = UNNAMED.match(n)
        if m:
            addr_name.setdefault((int(m.group(1), 16) << 16) | int(m.group(2), 16), n)
    return addr_name, tables, defined, calls


def containing(addr_name: dict[int, str], addr: int) -> str | None:
    best = None
    for a in addr_name:
        if a >> 16 == addr >> 16 and a <= addr and (best is None or a > best):
            best = a
    return addr_name.get(best) if best is not None else None


def attribute(addr_name, tables, defined, calls):
    name_addr = {v: k for k, v in addr_name.items()}
    part: dict[str, set[str]] = collections.defaultdict(set)
    def inherits(n):
        return bool(UNNAMED.match(n) or TRANSPARENT.match(n))
    for n in defined | set(addr_name.values()):
        if not inherits(n):
            part[n].add(part_of_name(n))
    # Parents of each routine: dispatch tables and calls.
    parents: dict[str, set[str]] = collections.defaultdict(set)
    for site, targets in tables:
        owner = containing(addr_name, site)
        if owner is None:
            continue
        for t in targets:
            tn = addr_name.get(t)
            if tn and tn != owner:
                parents[tn].add(owner)
    for a, bs in calls.items():
        for b in bs:
            if b in defined and b != a:
                parents[b].add(a)
    # Unnamed and mechanism-named routines take the parts of their nearest
    # named ancestors.
    for _ in range(16):
        changed = False
        for n in defined:
            if not inherits(n):
                continue
            got = set()
            for p in parents.get(n, ()):
                got |= part.get(p, set())
            if got - part[n]:
                part[n] |= got
                changed = True
        if not changed:
            break
    for n in defined:
        if inherits(n) and not part.get(n):
            part[n].add('system')
    return part, parents, name_addr


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--cfg', default=os.path.join(ROOT, 'recomp-unified'))
    ap.add_argument('--gen', default=os.path.join(ROOT, 'src', 'gen-unified'))
    ap.add_argument('--list', action='store_true')
    ap.add_argument('--part')
    args = ap.parse_args()

    addr_name, tables, defined, calls = load(args.cfg, args.gen)
    part, parents, name_addr = attribute(addr_name, tables, defined, calls)

    named = collections.Counter()
    unnamed = collections.defaultdict(list)
    for n in sorted(defined):
        ps = sorted(part.get(n) or {'unplaced'})
        if UNNAMED.match(n):
            for p in ps:
                unnamed[p].append(n)
        else:
            for p in ps:
                named[p] += 1

    order = ['cinematics', 'menus', 'comms', 'build', 'attack', 'system', 'unplaced']
    if args.part or args.list:
        for p in order:
            if args.part and p != args.part:
                continue
            for n in unnamed.get(p, []):
                ps = ','.join(sorted(parents.get(n, ())))
                print(f'{p:<11} {n:<14} from {ps or "-"}')
        return 0

    print(f'{"part":<11} {"named":>6} {"unnamed":>8}  done')
    for p in order:
        nn, uu = named.get(p, 0), len(unnamed.get(p, []))
        if not nn and not uu:
            continue
        pct = 100.0 * nn / (nn + uu) if nn + uu else 0.0
        print(f'{p:<11} {nn:>6} {uu:>8}  {pct:5.1f}%')
    total_u = len({n for n in defined if UNNAMED.match(n)})
    print(f'\n{len(defined)} routines compiled, {total_u} not yet named '
          f'(a routine shared by two parts is counted in both)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
