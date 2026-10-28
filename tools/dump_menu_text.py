#!/usr/bin/env python3
"""Extract the uncompressed menu/label text at `$13:9C34`.

This game stores several kinds of text in several encodings — see
`docs/ROM_MAP.md` for the Bowman and communication ones. This is a third:
**16-bit tilemap entries with the character in the low byte and the tile
attribute in the high byte**, holding the in-game build and command menu.

There are two Latin runs sharing the block — `'A'` at `$3C` for the entries and
`'A'` at `$1E` for the section headers — plus the font's Japanese tail at
`$B1`-`$C5`, in which the cut loadout screen's option names are still written.
See the notes on the constants below.

Finding it was a search rather than a deduction. Scanning the ROM for the word
`NORMAL` under every constant byte offset, in three layouts (contiguous, low
byte of 16-bit entries, high byte), produced exactly one hit: low byte, delta
+5, at `$13:9C50`. Everything else followed from there.

Punctuation is what the tile sheet has room for, not ASCII:

    "   space        `   hyphen        \\   full stop        ]   apostrophe

Entries are 22 bytes — 11 characters — laid out end to end, which is what makes
the block readable as a fixed-width table rather than a string list.

Usage:
    python3 tools/dump_menu_text.py
    python3 tools/dump_menu_text.py --start 099C34 --count 22
    python3 tools/dump_menu_text.py --scan          # look for other blocks
"""

from __future__ import annotations

import argparse
import sys
import unicodedata

DELTA = 5
SUBS = {'"': " ", "`": "-", "\\": ".", "]": "'"}
DEFAULT_START = 0x099C34
DEFAULT_COUNT = 22
ENTRY_CHARS = 11


def loc(off: int) -> str:
    return f"${off // 0x8000:02X}:{0x8000 + off % 0x8000:04X}"


# There are TWO Latin runs in this encoding, not one, and missing the second is
# what made rows 4, 8 and 12 look like garbage:
#
#     run A   'A' at $3C, character = byte + 5      -- most of the block
#     run B   'A' at $1E, character = byte + 0x23   -- the section headers
#
# Run B was found by assuming row 4 was a word and solving for the offset that
# made it one: $30 $1D $34 $22 $1E $2D $2C $2B -> "S WEAPON". The same offset
# turns row 8 into SHIELD and row 12 into ARMOR, and it also resolves the $1E
# $1E that opens rows 18 and 20 -- that is "AA", so those are AAMISSILE and
# AA-RADAR.
#
# The rest of the codes index the same 4096-byte font, the HUD font at $13:8000
# that sits at VRAM word $7000 when the menus are up, and were read off its
# glyphs: $B1-$B3 are N G L ($B3 is the L of SHIELD), $B4-$C5 katakana in order
# of first use, with $BE the kanji 対 ("against", the anti- of the armor
# rows). $59 and $5A are the voicing marks, a cell of their own after the kana
# they voice; decode() joins them. The equipment names are the Japanese
# release's and were never translated: the loadout screen was cut, and no
# Text_QueueString descriptor points at rows 4-15.
LATIN_LO, LATIN_HI = 0x1D, 0x5B      # run A: space through the punctuation tail
RUN_B_LO, RUN_B_HI = 0x1E, 0x37      # run B: 'A'..'Z'
RUN_B_DELTA = 0x23
KANA = {0xB1: "N", 0xB2: "G", 0xB3: "L",
        0xB4: "サ", 0xB5: "ヘ", 0xB6: "ル", 0xB7: "ア", 0xB8: "ッ", 0xB9: "ク",
        0xBA: "ス", 0xBB: "ウ", 0xBC: "イ", 0xBD: "フ", 0xBE: "対", 0xBF: "ラ",
        0xC0: "ハ", 0xC1: "カ", 0xC2: "ン", 0xC3: "キ", 0xC4: "ャ", 0xC5: "ノ"}
VOICING = {0x59: "\u3099", 0x5A: "\u309A"}   # ゛ and ゜, combining
MARKER_START, MARKER_END = 0x3A, 0xAE


def decode(rom: bytes, off: int, chars: int, raw: bool = False) -> str:
    out = []
    for k in range(chars):
        i = off + 2 * k
        if i + 1 >= len(rom):
            break
        b = rom[i]
        if b in (MARKER_START, MARKER_END):
            continue                     # row start / row end, not characters
        if b in KANA and not raw:
            out.append(KANA[b])
        elif b == 0x5B and not raw and out and out[-1] in KANA.values():
            out.append("ー")                # the hyphen, after kana the long vowel
        elif b in VOICING and not raw and out and out[-1] in KANA.values():
            out[-1] = unicodedata.normalize("NFC", out[-1] + VOICING[b])
        elif b == 0x1D:
            out.append(" ")
        elif RUN_B_LO <= b <= RUN_B_HI:
            out.append(chr(b + RUN_B_DELTA))
        elif LATIN_LO <= b <= LATIN_HI:
            c = (b + DELTA) & 0xFF
            ch = chr(c) if 32 <= c < 127 else "?"
            out.append(SUBS.get(ch, ch))
        else:
            out.append("<%02X>" % b if raw else "#")
    return "".join(out).rstrip()


def scan(rom: bytes, min_len: int = 4):
    """Runs of decodable characters, anywhere in the ROM."""
    run, start = 0, 0
    for i in range(0, len(rom) - 1, 2):
        c = (rom[i] + DELTA) & 0xFF
        ok = 32 <= c < 127 and chr(c) not in "{|}~"
        if ok:
            if run == 0:
                start = i
            run += 1
        else:
            if run >= min_len:
                yield start, decode(rom, start, run)
            run = 0
    if run >= min_len:
        yield start, decode(rom, start, run)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--rom", default="metalmarines.sfc")
    ap.add_argument("--start", default=f"{DEFAULT_START:06X}")
    ap.add_argument("--count", type=int, default=DEFAULT_COUNT)
    ap.add_argument("--chars", type=int, default=ENTRY_CHARS)
    ap.add_argument("--scan", action="store_true",
                    help="search the whole ROM for text in this encoding")
    ap.add_argument("--min", type=int, default=5, help="shortest run to report when scanning")
    ap.add_argument("--raw", action="store_true",
                    help="show non-Latin codes as <XX> instead of #")
    args = ap.parse_args()
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8")

    with open(args.rom, "rb") as fh:
        rom = fh.read()

    if args.scan:
        seen = 0
        for off, text in scan(rom, args.min):
            if len(text.strip()) < args.min:
                continue
            print(f"0x{off:06X}  {loc(off):<10} {text!r}")
            seen += 1
        print(f"\n{seen} run(s) of >= {args.min} decodable characters")
        return 0

    start = int(args.start, 16)
    stride = args.chars * 2
    print(f"{'idx':<5}{'offset':<10}{'address':<10}text")
    for i in range(args.count):
        off = start + i * stride
        print(f"{i:<5}0x{off:06X}  {loc(off):<10}{decode(rom, off, args.chars, args.raw)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
