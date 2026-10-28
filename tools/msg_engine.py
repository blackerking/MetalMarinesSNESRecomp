#!/usr/bin/env python3
"""The message engine, modelled -- so a rewrite of it can be proved.

The engine at `$00:D8BF` draws one character per call and is driven a call per
frame. Rewriting it to read a *linear* stream instead of a tilemap is worth
four times the room (docs/UNIFIED.md), but a rewrite of a routine nobody can
single-step is a rewrite nobody can check. So both versions are modelled here,
instruction for instruction against the disassembly, and each is run over its
own encoding of the same script. What they emit is a sequence of events --
draw this tilemap entry at this VRAM address, break the line, scroll, wait,
put up picture 3 -- and **the two sequences have to be identical**. That is
the whole test, and it needs no save state and no running game.

    python tools/msg_engine.py --rom metalmarines_unified.sfc

What each engine does with the buffer, and nothing else, differs:

| | stock | linear |
|---|---|---|
| script byte | `$7F0040,X`, 16-bit, `AND #$03FF` | `$7F0000,X`, `AND #$00FF` |
| upper tile | `$7F0000,X` -- the blank row above | the constant `$2000` |
| the arrow | entry 3 of row 0 | a two-entry table in ROM |
| step | `+2`, and `+$40` again at the end of a row | `+1` |
| a character costs | 4 bytes | 1 byte |

Everything else -- the VRAM arithmetic, the eleven handlers, the carry the
caller reads as "scene over" -- is the same code, and is modelled once.
"""
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import comm_editor as ce

ATTR16 = 0x2000              # the attribute byte every script entry carries
ROWSTEP = 0x40               # one text line is two tilemap rows


class Engine(object):
    """Shared: the eleven handlers and the VRAM arithmetic (`$00:D931` on).

    The state is what the engine keeps in page $1B: `$1BF0` cursor, `$1BF2`
    VRAM, `$1BF4` column, `$1BFA` the line the box scrolls back to, `$1BFE`
    which portrait animates while it types.
    """

    def __init__(self, cursor, vram=0x7E85):
        self.cur = cursor
        self.vram = vram          # $1BF2, from $03:B90A
        self.col = 0              # $1BF4
        self.home = vram          # $1BFA
        self.face = 0             # $1BFE
        self.events = []

    # what a rewrite changes -----------------------------------------------
    def code(self):
        raise NotImplementedError

    def upper(self):
        raise NotImplementedError

    def step(self):
        raise NotImplementedError

    def arrow_tile(self):
        raise NotImplementedError

    def poke(self, value):
        raise NotImplementedError

    # what it does not -----------------------------------------------------
    def emit(self, *e):
        self.events.append(e)

    def run(self, limit=100000):
        """Characters until the engine returns with carry set, which is what
        `$03:BA83` reads as the end of the scene."""
        for _ in range(limit):
            code = self.code()
            if 1 <= code <= 11:
                if self.handle(code):
                    return self.events
            else:
                # $00:D8F1: the portrait ticks while it types, then the
                # character is drawn as two tiles, one above the other.
                if self.face:
                    self.emit("animate", self.face)
                self.emit("draw", self.upper(), self.vram)
                self.emit("draw", ATTR16 | code, (self.vram + 0x20) & 0xFFFF)
                self.vram = (self.vram + 1) & 0xFFFF
                self.col = (self.col + 1) & 0xFFFF
                self.step()
        raise RuntimeError("the script did not end within %d characters" % limit)

    def handle(self, code):
        """True when the engine returns with carry set. Codes 8 and 10 do
        that as well: they hand the caller a number and the phase machine
        takes it from there."""
        if code == 1:                                   # $00:D931
            self.vram = (self.vram - self.col + ROWSTEP) & 0xFFFF
            self.col = 0
            self.emit("newline", self.vram)
            self.step()
        elif code == 2:                                 # $00:D989
            self.vram = self.home
            self.col = 0
            self.emit("scroll", self.home)
            self.step()
        elif code == 3:                                 # $00:D944
            # The arrow blinks against a blank until the button comes; the
            # frame it comes, the {03} in the buffer is overwritten with a
            # {02} so the next call scrolls the box.
            self.emit("draw", self.arrow_tile(), (self.vram + 0x20) & 0xFFFF)
            self.emit("wait")
            self.poke(2)
        elif code == 4:                                 # $00:DA20
            self.emit("end")
            return True
        elif code in (5, 6, 7):                         # $00:D9AF / B4 / B9
            self.emit("speed", {5: 0x12, 6: 0x09, 7: 0x02}[code])
            self.step()
        elif code in (8, 10):                           # $00:D9C5 / $00:DA01
            self.step()
            n = (self.code() - 0x0C) & 0xFFFF
            self.emit("picture" if code == 8 else "event", n)
            self.step()
            return True
        elif code == 9:                                 # $00:D9DE
            self.step()
            n = (self.code() - 0x0C) & 0xFFFF
            self.face = (0x00, 0x12, 0x14, 0x16)[n] if n < 4 else 0
            self.emit("face", n)
            self.step()
        elif code == 11:                                # $00:DA1D
            self.emit("eos")
            self.step()
        return False


class Stock(Engine):
    """`$00:D8BF` as it stands: the script is a tilemap, and the cursor walks
    the blank rows and reads the text from the row `$40` below."""

    def __init__(self, buf, cursor=0x0040, **kw):
        Engine.__init__(self, cursor, **kw)
        self.buf = buf

    def code(self):
        return self.buf[(self.cur + 0x40) & 0xFFFF] & 0xFF

    def upper(self):
        c = self.cur & 0xFFFF               # 16-bit: the attribute comes too
        return self.buf[c] | (self.buf[c + 1] << 8)

    def arrow_tile(self):
        return self.buf[6] | (self.buf[7] << 8)   # $00:D968 with LDX #$0006

    def poke(self, value):
        self.buf[(self.cur + 0x40) & 0xFFFF] = value

    def step(self):
        c = (self.cur + 2) & 0xFFFF
        if not (c & 0x40):
            c = (c + 0x40) & 0xFFFF
        self.cur = c


class Linear(Engine):
    """The rewrite: one byte per character, read where it stands."""

    def __init__(self, stream, cursor=0x0000, arrow=0x27, **kw):
        Engine.__init__(self, cursor, **kw)
        self.buf = bytearray(stream)
        self.arrow = arrow

    def code(self):
        return self.buf[self.cur & 0xFFFF] & 0xFF

    def upper(self):
        return ATTR16                      # the row above is always blank

    def arrow_tile(self):
        return ATTR16 | self.arrow         # from a table in ROM, not the buffer

    def poke(self, value):
        self.buf[self.cur & 0xFFFF] = value

    def step(self):
        self.cur = (self.cur + 1) & 0xFFFF


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--rom", default="metalmarines_unified.sfc")
    ap.add_argument("--block", default="chat")
    ap.add_argument("--scenes", type=int, default=0,
                    help="how many scenes to compare (default: all of them)")
    args = ap.parse_args()

    rom = bytearray(open(args.rom, "rb").read())
    block = ce.BY_NAME[args.block]
    # The codes are the script; the two layouts are built from them here, so
    # this compares the same script either way round and works on a ROM that
    # has already been converted as well as on one that has not.
    stream = bytearray(ce.block_codes(rom, block))
    arrow = ce.index_row(rom, block)[3]
    buf = bytearray()
    for _ in range(block["size"] // 2):
        buf += bytes((0x00, 0x20))
    for k, code in enumerate(ce.index_row(rom, block)):
        buf[k * 2] = code
    src = iter(stream)
    for r in ce.script_rows(block):
        for k in range(ce.ROW):
            buf[(r * ce.ROW + k) * 2] = next(src, 0)

    # Walk the whole script: each run ends where the engine hands control
    # back, and the next starts where its own cursor stood. Past the last
    # text the block is padding -- spaces the engine would go on typing --
    # so the walk stops where the script does.
    used = len(stream)
    while used and not stream[used - 1]:
        used -= 1
    a_cur, b_cur, n, total, mismatch = 0x0040, 0x0000, 0, 0, None
    while b_cur < used:
        a, b = Stock(buf, a_cur), Linear(stream, b_cur, arrow)
        try:
            ea, eb = a.run(), b.run()
        except RuntimeError:
            break
        total += len(ea)
        if ea != eb:
            i = next((i for i, (x, y) in enumerate(zip(ea, eb)) if x != y),
                     min(len(ea), len(eb)))
            mismatch = (n, i, ea[max(0, i - 2):i + 3], eb[max(0, i - 2):i + 3])
            break
        # {04} ends a scene where it stands: the handler returns without
        # stepping, and the phase machine sets the cursor again ($03:BAA2)
        # for the next one. Stepping past it here is that, modelled.
        if ea and ea[-1][0] == "end":
            a.step()
            b.step()
        if b.cur <= b_cur:
            break                       # nothing advanced: the script is done
        a_cur, b_cur, n = a.cur, b.cur, n + 1
        if args.scenes and n >= args.scenes:
            break

    print("%s: %d scene(s), %d event(s) compared" % (block["name"], n, total))
    if mismatch:
        sn, i, ea, eb = mismatch
        print("MISMATCH in scene %d at event %d" % (sn, i))
        print("  stock : %s" % (ea,))
        print("  linear: %s" % (eb,))
        return 1
    print("the linear engine draws exactly what the stock engine draws.")
    print("  %d characters of script" % used)
    print("  as a tilemap: %5d bytes, %5d of them free" % (len(buf), len(buf) - used * 4))
    print("  linear      : %5d bytes, %5d of them free" % (len(buf), len(buf) - used))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
