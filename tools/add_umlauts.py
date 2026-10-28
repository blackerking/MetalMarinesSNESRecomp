#!/usr/bin/env python3
"""Draw Ä, Ö, Ü and ß into the game's font so German text can be typed.

The font is 2bpp, 8x8, 256 glyphs, stored **uncompressed** at `0x165000`
(`2C:D000`) and DMA'd raw to VRAM `$E000`. Character code N is simply the
glyph at `0x165000 + N*16`, which makes adding letters a matter of writing
16 bytes -- no recompression, no pointer table.

Where they go: codes **`$D6`-`$D9`**. Chosen by censusing every script in the
game -- the bank `$13` UI text, the Bowman script, and all three compressed
blocks -- for codes nothing uses. Only two runs of four survive that, `$79`-
`$7C` and `$D6`-`$DC`, and both hold solid-filler tiles rather than glyphs.

`$52`-`$55` look free to a census that leaves out bank `$13`, but they are
font B's `W X Y Z`, and using them would corrupt every UI string containing
one: the free-code census is only as good as the list of scripts it covers.

How they're drawn: dots on row 0, one blank row, then the letter in rows 2-7.
The blank row matters -- without it the dots touch the letter's top edge and
Ü in particular reads as a solid block rather than an accented U. Six rows for
the letter comes from dropping one *duplicated* row, which every one of A, O
and U has (their vertical stems repeat), so the letterform is shortened
without distorting it.

ß is drawn from scratch, since there is no base letter to borrow.

    python tools/add_umlauts.py -o metalmarines_de.sfc
    python tools/add_umlauts.py --preview
"""
import argparse
import sys

FONT_BASE = 0x165000
GLYPH = 16

# Base letters to accent, and the free code each accented form takes.
UMLAUTS = {
    "A": (0x0B, 0xD6),
    "O": (0x19, 0xD7),
    "U": (0x1F, 0xD8),
}
ESZETT_CODE = 0xD9

DOTS = 0b01100110          # .##..##.  -- the diaeresis, row 0

# ß, drawn to match the face's 2px stems and 7-row body.
ESZETT_ROWS = [
    0b00111100,   # ..####..
    0b01100110,   # .##..##.
    0b01100110,   # .##..##.
    0b01111100,   # .#####..
    0b01100110,   # .##..##.
    0b01100110,   # .##..##.
    0b01011100,   # .#.###..
    0b00000000,
]


def read_glyph(rom, code):
    off = FONT_BASE + code * GLYPH
    return [rom[off + 2 * y] for y in range(8)]


def squash(rows):
    """Drop one repeated row so a 7-row letter becomes 6, undistorted."""
    body = rows[:7]
    for i in range(len(body) - 1):
        if body[i] == body[i + 1]:
            return body[:i] + body[i + 1:]
    raise SystemExit("no duplicated row to drop; would have to distort")


def make_umlaut(rows):
    """Dots, a blank separator, then the shortened letter."""
    if rows[7] != 0:
        raise SystemExit("base glyph has ink on row 7; no room to shift down")
    return [DOTS, 0] + squash(rows)


def write_glyph(rom, code, rows):
    off = FONT_BASE + code * GLYPH
    for y in range(8):
        rom[off + 2 * y] = rows[y]      # plane 0
        rom[off + 2 * y + 1] = 0        # plane 1 -- this face is 1 colour
    return off


def show(name, rows):
    print("  %s" % name)
    for r in rows:
        print("    " + "".join("#" if (r >> (7 - x)) & 1 else "." for x in range(8)))


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--rom", default="metalmarines.sfc")
    ap.add_argument("-o", "--out")
    ap.add_argument("--preview", action="store_true",
                    help="draw them as ASCII art and write nothing")
    args = ap.parse_args()

    if not args.preview and not args.out:
        sys.exit("give -o, or --preview. This never writes over the input ROM.")

    with open(args.rom, "rb") as f:
        rom = bytearray(f.read())

    made = []
    for letter, (base_code, new_code) in sorted(UMLAUTS.items()):
        rows = make_umlaut(read_glyph(rom, base_code))
        made.append(("%s-umlaut -> code $%02X" % (letter, new_code), rows, new_code))
    made.append(("eszett -> code $%02X" % ESZETT_CODE, ESZETT_ROWS, ESZETT_CODE))

    for name, rows, _ in made:
        show(name, rows)

    if args.preview:
        return

    for name, rows, code in made:
        off = write_glyph(rom, code, rows)
        print("  wrote %-22s at 0x%06x" % (name, off))

    with open(args.out, "wb") as f:
        f.write(rom)
    print("\n%d glyphs added -> %s" % (len(made), args.out))


if __name__ == "__main__":
    main()
