#!/usr/bin/env python3
"""Dump Metal Marines' in-game text out of its tilemaps.

The game has no conventional string table, which is why an early pass at this
concluded the text wasn't practically reachable. It is -- it's just stored one
layer down, as SNES tilemap entries:

  * Entries are 16-bit: low byte = tile index, high byte = attributes
    (palette / priority / flip). In the text blocks the attribute byte is
    constant, usually $34.
  * The tiles are a real per-letter font, not a packed subset. Two copies of
    A-Z sit contiguously in VRAM: font A at $1E-$37 and font B at $3C-$55.
    Read them straight off the tile sheet -- row $2 spells "CDEFGHIJKLMNOPQR",
    which puts 'A' at $1E, and row $4 spells "EFGHIJKLMNOPQRST", which puts
    the second 'A' at $3C.
  * $1D is the space, $10-$19 are the digits 0-9.
  * $AE ends a line. It is always followed by $3A, and it is what a hex
    editor with the right table file shows as "(nl)".

Screen *labels* -- MAP, WAR FUNDS, ENERGY, PRICE, TIME -- are different: each
is pre-composed multi-tile artwork, so "PRICE" is the five tiles $94-$98
rather than five letters. Those can't be retyped, only redrawn.

What is verified: **bank $13 with attribute $34**, which is the game's UI and
message text -- 212 runs, every one a real string (BASE NO, DEPLOY THE BASES,
WAR FUNDS SHORTAGE, CAN NOT SELECT, AAMISSILE, DUMMYBASE...). Use `--attr 34`
to see only that.

Banks $2D/$2E produce runs too, at attribute $00, and they decode to letter
soup here (`VECO`, `WEBBEF`, `XFFEH`). That region is **Bowman's briefings**,
and it is solved -- by `tools/comm_editor.py`, not by this script. It is the
same tilemap-as-storage idea with three differences this script does not
know about: the glyphs are the game's main font indexed straight by code
rather than the UI font's $1E-$37, the control codes are offset by $24, and
every cell is two entries -- a glyph row with its control row 64 bytes
above. Read with the wrong alphabet, that comes out as soup.

    python tools/comm_editor.py dump -o script.txt     # 64 texts, readable

The runs are left in the default output because knowing where the region is
has value -- but do not read them here.

Usage:
    python tools/dump_text.py                        # whole ROM
    python tools/dump_text.py --min-len 5
    python tools/dump_text.py --start 99000 --end 9a000
    python tools/dump_text.py -o extracted_assets/strings.txt
"""
import argparse

FONT_A = 0x1E          # 'A'; A-Z contiguous to $37
FONT_B = 0x3C          # 'A'; A-Z contiguous to $55
SPACE = 0x1D
DIGIT0 = 0x10          # '0'; 0-9 contiguous to $19
NEWLINE = 0xAE


def decode_tile(t):
    if FONT_A <= t < FONT_A + 26:
        return chr(ord("A") + t - FONT_A)
    if FONT_B <= t < FONT_B + 26:
        return chr(ord("A") + t - FONT_B)
    if DIGIT0 <= t < DIGIT0 + 10:
        return chr(ord("0") + t - DIGIT0)
    if t == SPACE:
        return " "
    if t == NEWLINE:
        return "\n"
    return None


def lorom(off):
    return off // 0x8000, 0x8000 + (off % 0x8000)


def looks_like_text(text):
    """Reject graphics data that happens to decode.

    Compressed tilesets produce long constant-attribute runs too, but their
    tile indices repeat -- `BBBBBBBB`, `IIIII`, `VVVVVVVV`. Real text uses
    many distinct letters. Requiring at least three distinct letters and a
    reasonable variety ratio removes essentially all of it without touching
    genuine strings, the shortest of which ("YES", "STOP", "POD") still clear
    the bar comfortably.
    """
    letters = [c for c in text if c.isalpha()]
    if len(letters) < 3:
        return False
    distinct = len(set(letters))
    if distinct < 3:
        return False
    return distinct / len(letters) >= 0.34


def scan(rom, start, end, min_len):
    """Yield (offset, attr, text) for each decodable tilemap text run.

    A run is a stretch of 16-bit entries that all decode and all share one
    attribute byte. Requiring a constant attribute is what keeps this from
    firing on arbitrary code -- real text blocks are laid out in one pass with
    one palette, whereas 65816 opcodes that happen to land in the font range
    have no reason to alternate with a fixed second byte.
    """
    off = start
    while off < end - 1:
        attr = rom[off + 1]
        chars, run_start, letters = [], off, 0
        while off < end - 1 and rom[off + 1] == attr:
            c = decode_tile(rom[off])
            if c is None:
                break
            if c.isalnum():
                letters += 1
            chars.append(c)
            off += 2
        text = "".join(chars).strip()
        if letters >= min_len and looks_like_text(text):
            yield run_start, attr, text
        if off == run_start:
            off += 2


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--rom", default="metalmarines.sfc")
    ap.add_argument("--start", default="0", help="hex file offset")
    ap.add_argument("--end", default=None, help="hex file offset")
    ap.add_argument("--min-len", type=int, default=4,
                    help="minimum alphanumeric characters in a run (default 4)")
    ap.add_argument("--attr", help="only runs with this attribute byte, hex "
                                   "(34 is the verified in-game text block)")
    ap.add_argument("-o", "--out")
    args = ap.parse_args()

    with open(args.rom, "rb") as f:
        rom = f.read()
    start = int(args.start, 16)
    end = int(args.end, 16) if args.end else len(rom)

    want_attr = int(args.attr, 16) if args.attr else None
    lines, banks = [], {}
    for off, attr, text in scan(rom, start, end, args.min_len):
        if want_attr is not None and attr != want_attr:
            continue
        bank, addr = lorom(off)
        banks[bank] = banks.get(bank, 0) + 1
        shown = text.replace("\n", " / ")
        lines.append("0x%06x  %02x:%04x  attr %02x  %s"
                     % (off, bank, addr, attr, shown))

    header = ["Metal Marines text, decoded from tilemaps by tools/dump_text.py",
              "%d runs, min %d alphanumeric characters" % (len(lines), args.min_len),
              "banks: " + ", ".join("$%02X (%d)" % (b, n)
                                    for b, n in sorted(banks.items())),
              ""]
    body = "\n".join(header + lines) + "\n"
    if args.out:
        with open(args.out, "w", encoding="utf-8") as f:
            f.write(body)
        print("wrote %d runs to %s" % (len(lines), args.out))
        print("banks: " + ", ".join("$%02X (%d)" % (b, n)
                                    for b, n in sorted(banks.items())))
    else:
        print(body, end="")


if __name__ == "__main__":
    main()
