#!/usr/bin/env python3
"""Compare two runs frame by frame, pixel by pixel.

Most of this project is checked against a WRAM hash: a change that is meant to
be a reimplementation has to leave the machine in exactly the state the code
it replaced left it in, and `last_wram` says so in one number.

That bar does not apply to everything. Where a routine is *replaced* rather
than reimplemented -- Bowman's text engine, drawn by the host instead of by
his own code -- the internal state legitimately differs and the hash is
meaningless. What still has to hold is the thing anyone can see: the same
picture, at the same frame, from the same input.

So: run the two configurations with `MM_AOT_PPM_DIR` and compare what came
out. It is weaker evidence than a hash, and worth having anyway, because
"nine of nine frames pixel-identical over 900 frames" is a different claim
from "it looked right to me".

    MM_AOT_PPM_DIR=a MM_AOT_PPM_EVERY=100 ... host rom 900
    MM_BOWMAN=1 MM_AOT_PPM_DIR=b MM_AOT_PPM_EVERY=100 ... host rom 900
    python tools/frame_diff.py a b

Frames present in only one of the two are reported rather than skipped: a run
that stopped early is exactly the kind of difference this is looking for.
"""
import argparse
import glob
import os
import sys


def frames(d):
    out = {}
    for p in glob.glob(os.path.join(d, "*.ppm")):
        name = os.path.basename(p)
        digits = "".join(c for c in name if c.isdigit())
        if digits:
            out[int(digits)] = p
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("a")
    ap.add_argument("b")
    ap.add_argument("--quiet", action="store_true",
                    help="only the verdict, for a script")
    args = ap.parse_args()

    A, B = frames(args.a), frames(args.b)
    only_a = sorted(set(A) - set(B))
    only_b = sorted(set(B) - set(A))
    shared = sorted(set(A) & set(B))
    if not shared:
        print("no frame numbers in common -- was MM_AOT_PPM_EVERY the same?")
        return 2

    same, worst = 0, (0, -1)
    for f in shared:
        x, y = open(A[f], "rb").read(), open(B[f], "rb").read()
        n = sum(1 for p, q in zip(x, y) if p != q) + abs(len(x) - len(y))
        if n == 0:
            same += 1
        elif n > worst[0]:
            worst = (n, f)
        if not args.quiet:
            print("frame %6d  %8d byte(s) differ of %d%s"
                  % (f, n, min(len(x), len(y)), "" if n else "   identical"))

    if not args.quiet:
        print()
    for f in only_a:
        print("frame %6d is only in %s" % (f, args.a))
    for f in only_b:
        print("frame %6d is only in %s" % (f, args.b))

    print("%d of %d shared frame(s) pixel-identical" % (same, len(shared)))
    if same != len(shared):
        print("worst: frame %d, %d byte(s)" % (worst[1], worst[0]))
    return 0 if (same == len(shared) and not only_a and not only_b) else 1


if __name__ == "__main__":
    sys.exit(main())
