"""Find the compiled bodies that make the hybrid tier diverge.

The hybrid host runs the game in the LLE bridge and bounces JSR/JSL into
compiled bodies. SNESRECOMP_LLE_BOUNCE=0 turns every bounce off; the runtime
also reads SNESRECOMP_LLE_INTERP_TARGET_FILE, a list of call targets to keep
in the interpreter. Excluding every dispatch-table entry is equivalent to
bounce-off, excluding none is the full hybrid tier, and a scenario that works
one way and fails the other can therefore be bisected down to the bodies
responsible, without reading any of them.

A run "passes" when it ends waiting in the main loop at the given PC -- a
game that hangs somewhere else (a spin on an SPC handshake, say) reports a
different final_resume. The scenario is whatever MM_AOT_INPUT and the frame
count reproduce.

    python tools/bisect_aot.py --frames 4000 --input "400:6:8,..." --good 0080DD

The pass criterion can also be the WRAM hash the host prints, which is far
finer than the resume PC. Take it from a run of the SAME configuration -- the
hash before a change, say -- and not from SNESRECOMP_LLE_BOUNCE=0: switching
the bounces off changes what each stretch of code costs, so the frame
boundaries fall elsewhere and the game lands in a different state. Measured
on the original, which is known good: **C9BB005D** at 600 frames with the
bodies, on the `143de36` pin. (It was 0BE4742B before that pin; the
runtime's cycle work -- RDNMI latching, the indexed-read page-cross fix --
moved it, and a frame more fits in the same 600.) Bounce-off differs again
for the same reason, so it is a useful *shape* check (does it hang? does the
picture appear?) and not an equivalence test.

    python tools/bisect_aot.py --frames 30 --wram 3E2D1A44 \
        --host build-aot\\RelWithDebInfo\\MetalMarinesEnhancedAOTHost.exe \
        --gen-dir src/gen-enhanced --rom metalmarines_enhanced.sfc

The host path is spawned directly, so on Windows give it with backslashes.
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile

HOST = os.path.join("build-aot", "RelWithDebInfo", "MetalMarinesAOTHost.exe")
ENHANCED_HOST = os.path.join("build-aot", "RelWithDebInfo",
                             "MetalMarinesEnhancedAOTHost.exe")


def dispatch_targets(gen_dir):
    src = open(os.path.join(gen_dir, "dispatch_v2.c"), encoding="utf-8").read()
    return sorted({int(m.group(1), 16) for m in
                   re.finditer(r"\{\s*0x([0-9A-Fa-f]{6})u,\s*\{", src)})


def run(excluded, args, cache={}):
    key = frozenset(excluded)
    if key in cache:
        return cache[key]
    fd, path = tempfile.mkstemp(suffix=".txt")
    with os.fdopen(fd, "w") as f:
        f.write("\n".join("%06X" % pc for pc in sorted(excluded)) + "\n")
    env = dict(os.environ, SNESRECOMP_LLE_INTERP_TARGET_FILE=path,
               MM_AOT_INPUT=args.input)
    out = subprocess.run([args.host, args.rom, str(args.frames)], env=env,
                         capture_output=True, text=True, timeout=3600).stdout
    os.unlink(path)
    if args.wram:
        m = re.search(r"last_wram=([0-9A-F]+)", out)
        ok = bool(m) and m.group(1).upper() == args.wram.upper()
    else:
        m = re.search(r"final_resume=\$([0-9A-F]+)", out)
        ok = bool(m) and m.group(1).upper() == args.good.upper()
    cache[key] = ok
    print("  enabled %4d  excluded %4d  -> %s (%s)" % (
        len(ALL) - len(excluded), len(excluded), "pass" if ok else "FAIL",
        m.group(1) if m else "?"), flush=True)
    return ok


def enabled_breaks(enabled, args):
    return not run(set(ALL) - set(enabled), args)


def minimise(cands, base, args):
    """Smallest subset of cands that, together with base, still breaks."""
    while len(cands) > 1:
        half = len(cands) // 2
        a, b = cands[:half], cands[half:]
        if enabled_breaks(base + a, args):
            cands = a
        elif enabled_breaks(base + b, args):
            cands = b
        else:
            # needs something from each half: pin a minimal part of one
            # half while searching the other
            a_min = minimise(a, base + b, args)
            b_min = minimise(b, base + a_min, args)
            return a_min + b_min
    return cands


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--rom", default="metalmarines.sfc")
    ap.add_argument("--frames", type=int, required=True)
    ap.add_argument("--input", default="")
    ap.add_argument("--good", help="final_resume PC of a passing run")
    ap.add_argument("--wram", help="last_wram of a passing run -- a far finer "
                                   "test than the resume PC, and what the "
                                   "SNESRECOMP_LLE_BOUNCE=0 run prints")
    ap.add_argument("--host", default=HOST,
                    help="the hybrid host to bisect (the Enhanced tier has "
                         "its own, and its own src/gen-enhanced)")
    ap.add_argument("--gen-dir", default=os.path.join("src", "gen"),
                    help="where that host's dispatch_v2.c is")
    args = ap.parse_args()
    if not args.good and not args.wram:
        sys.exit("give --good or --wram: a bisection needs a pass criterion")

    global ALL
    ALL = dispatch_targets(args.gen_dir)
    print("%d dispatch targets" % len(ALL))
    if not run(set(ALL), args):
        sys.exit("all bodies interpreted still fails -- not a compiled-body problem")
    if run(set(), args):
        sys.exit("nothing excluded already passes -- nothing to bisect")
    culprits = minimise(ALL, [], args)
    print("\nbodies that break the scenario when compiled:")
    for pc in culprits:
        print("  $%02X:%04X" % (pc >> 16, pc & 0xFFFF))


if __name__ == "__main__":
    main()
