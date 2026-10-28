#!/usr/bin/env python3
"""Produce a stream the game's LZ decompressor accepts.

`decompress.py` unpacks; this packs. Not to compete with the original
packer -- to make compressed data *editable*, which the enemy-chat script
needs and the other two text systems do not (those are stored raw).

The format has an escape hatch that makes this easy. A control byte's bits
select literal-or-backreference, consumed LSB first, and the decoder loops
`while ctrl > 1` -- so the highest set bit is a *sentinel* marking the end of
the group, not an operation. That makes $FF seven literals, not eight, which
is the one detail worth getting right: assuming eight produces a stream that
desynchronises on the very first group.

For n literals the control byte is therefore `2**(n+1) - 1`, and n maxes out
at 7. So a valid stream needs no match-finding at all: emit $FF, seven bytes,
repeat, terminate with $00. The result is 8/7 the size of the input and
decompresses byte for byte.

`--store` is that, and it is the honest floor: no compression, but correct
output, no match-finder to get subtly wrong, and the ROM has 320KB of free
space to absorb the growth (see docs/BANK_MAP.md).

`--lz` is the match-finder, and it is what makes an edited block fit where it
came from -- which matters more than the bytes, because a block that fits
needs no relocation and therefore no patched code. The format gives it a
256-byte window and lengths to 256, the copy is byte by byte so a
back-reference may overlap its own output (that is what makes the blank rows
of a text block almost free), and a match of three bytes already pays for
itself: two bytes against three. Greedy with a lazy step -- if the next
position matches longer, emit a literal and take that instead -- packs the
enemy-chat block to 5808 bytes, 24 below what the game's own packer managed.

    python tools/compress.py edited.bin -o packed.bin --lz
    python tools/compress.py edited.bin -o packed.bin --verify
"""
import argparse
import os
import sys

CHUNK = 7                # operations per control byte (bit 7 is the sentinel)
CTRL_ALL_LITERALS = 0xFF  # 2**(7+1) - 1
TERMINATOR = 0x00
WINDOW = 256             # the back-reference's reach, from the decoder
MAX_LEN = 256            # ... and its longest copy (length 0 means 256)
MIN_MATCH = 3            # two bytes for a match, one for a literal
CHAIN = 256              # candidate positions kept per three-byte key


def compress_store(data):
    """Literal-only stream: $FF + 7 bytes, repeated, then $00."""
    out = bytearray()
    for i in range(0, len(data), CHUNK):
        block = data[i:i + CHUNK]
        # A short final group gets its own sentinel rather than padding, so
        # the output is exactly the input with nothing appended.
        out.append(CTRL_ALL_LITERALS if len(block) == CHUNK
                   else (1 << (len(block) + 1)) - 1)
        out += block
    out.append(TERMINATOR)
    return bytes(out)


def emit(ops):
    """Operations into control-byte groups. Seven per byte, the bit above the
    last one is the sentinel the decoder's `while ctrl > 1` stops on."""
    out = bytearray()
    for start in range(0, len(ops), CHUNK):
        group = ops[start:start + CHUNK]
        ctrl = 1 << len(group)
        for i, (literal, a, _b) in enumerate(group):
            if literal:
                ctrl |= 1 << i
        out.append(ctrl)
        for literal, a, b in group:
            out += bytes((a,)) if literal else bytes((a & 0xFF,
                                                      (WINDOW - b) & 0xFF))
    out.append(TERMINATOR)
    return bytes(out)


def compress_lz(data, lazy=True):
    """Greedy match-finding with a lazy step, inside the format's 256-byte
    window. Matches may overlap their own output, which is how a run of
    identical bytes costs two bytes however long it is."""
    n = len(data)
    index = {}
    ops = []

    def longest_at(pos):
        best = (0, 0)
        if pos + MIN_MATCH > n:
            return best
        for src in reversed(index.get(bytes(data[pos:pos + MIN_MATCH]), ())):
            distance = pos - src
            if distance > WINDOW:
                break
            length = 0
            while (length < MAX_LEN and pos + length < n
                   and data[pos + length] == data[src + length]):
                length += 1
            if length > best[0]:
                best = (length, distance)
            if best[0] >= MAX_LEN:
                break
        return best

    def remember(pos):
        if pos + MIN_MATCH <= n:
            key = bytes(data[pos:pos + MIN_MATCH])
            bucket = index.setdefault(key, [])
            bucket.append(pos)
            if len(bucket) > CHAIN:
                del bucket[:-CHAIN]

    pos = 0
    while pos < n:
        length, distance = longest_at(pos)
        if length >= MIN_MATCH and lazy and pos + 1 < n:
            ahead, _ = longest_at(pos + 1)
            if ahead > length:
                ops.append((True, data[pos], 0))
                remember(pos)
                pos += 1
                continue
        if length >= MIN_MATCH:
            ops.append((False, length, distance))
            for k in range(pos, pos + length):
                remember(k)
            pos += length
        else:
            ops.append((True, data[pos], 0))
            remember(pos)
            pos += 1
    return emit(ops)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("infile")
    ap.add_argument("-o", "--out", required=True)
    ap.add_argument("--verify", action="store_true",
                    help="round-trip through decompress.py and compare")
    mode = ap.add_mutually_exclusive_group()
    mode.add_argument("--store", action="store_true",
                      help="literals only, 8/7 the size, the default")
    mode.add_argument("--lz", action="store_true",
                      help="find matches; smaller, and often small enough to "
                           "fit where the original came from")
    args = ap.parse_args()

    with open(args.infile, "rb") as f:
        data = f.read()
    packed = compress_lz(data) if args.lz else compress_store(data)
    with open(args.out, "wb") as f:
        f.write(packed)
    print("%d bytes -> %d (%.2fx)" % (len(data), len(packed),
                                      len(packed) / max(1, len(data))))

    if args.verify:
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        from decompress import decompress
        back, end = decompress(packed, 0, max_out=len(data) + CHUNK)
        ok = back[:len(data)] == data
        print("round-trip: %s  (consumed %d of %d bytes, produced %d)"
              % ("OK" if ok else "MISMATCH", end, len(packed), len(back)))
        if not ok:
            for i, (a, b) in enumerate(zip(data, back)):
                if a != b:
                    print("  first difference at 0x%x: %02x vs %02x" % (i, a, b))
                    break
            sys.exit(1)


if __name__ == "__main__":
    main()
