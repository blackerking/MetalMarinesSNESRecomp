#!/usr/bin/env python3
"""Decode the communication (enemy chat) script out of a WRAM dump.

This one is not in the ROM in any directly readable form. The chain, worked
out by disassembling the text engine at 00:D8C7:

    DEC $1BF8            ; per-character typing delay
    BNE  ...
    LDA $10 ; BIT #$8080 ; B held -> fast forward
    LDX $1BF0            ; text cursor
    LDA $7F0040,X        ; <-- the script, in WRAM bank $7F
    AND #$03FF ; DEC ; CMP #$000B
    BCS  ...             ; codes 1-11 are control codes ->  JMP ($DA25,X)
    LDY $1BF2            ; VRAM destination
    JSL $00D6F3          ; queue one tilemap word
    ...                  ; repeat +$20 for the character's second row

So the script is expanded into WRAM at `$7F0040` when the conversation
starts, and the engine walks it one character at a time, queueing each into
the `$7E0400` redraw queue, which is then DMA'd to VRAM. That typewriter path
is why nothing turns up searching the ROM: what is in the ROM is compressed,
and only the expanded copy is ever plain.

Capture a dump while a conversation is on screen:

    MM_DUMP_AT=60 MM_WRAM_DUMP_PATH=w.bin \\
        ./MetalMarinesSNESRecomp metalmarines.sfc --load-state savestate_3.bin \\
        --qualify 61

then:

    python tools/dump_comm.py w.bin

The font is per-conversation and first-use ordered (see docs/ROM_MAP.md), so
`--font` picks which of the three tails to decode with. `0e_e652` is the one
`savestate_3` uses.
"""
import argparse
import os
import re
import sys

# Tails read off the decompressed font strips in extracted_assets/. Note there
# are no space glyphs in these -- an early reading of the tile sheet inserted
# phantom spaces where the ',' and '!' glyphs simply render narrow, which
# shifted every later letter by one and produced "TWE" for "THE".
TAILS = {
    "0e_e652": 'SERGANTKF"COMD,WHVUIY.LB!-\'PJXZ?Q',
    "0e_e404": 'COLNIAFRESDTHM,XP-GWK\'.BQUYVZ70%EJ',
    "08_fdca": 'ZORGUEF"HA.YMITVD-,B\'LNWS!PKC?',
}

# The script's home in the ROM: LZ-compressed at 0C:974C, expanded by the
# WRAM decompressor at 00:DA4B straight to $7F0000. Found by tracing 00:DA4B
# from a save state taken at the mission-select screen -- every state taken
# inside a mission already has it resident, which is why it stayed hidden.
# Two script blocks live in bank $0C, both LZ-compressed, both expanded by
# 00:DA4B. Each pairs with the font its screens load, and the font's first-use
# tail is a fingerprint: 0e_e404 starts "COLNIA", which is exactly the order
# the letters of "COLONIAL" first appear in the victory narration.
BLOCKS = {
    "chat":    (0x0C * 0x8000 + (0x974C - 0x8000), "0e_e652"),
    "victory": (0x0C * 0x8000 + (0xAE14 - 0x8000), "0e_e404"),
    "ending":  (0x0E * 0x8000 + (0xD29C - 0x8000), "08_fdca"),
}

ROW = 32                 # entries per row in the text buffer
WRAM_BANK_7F = 0x10000
TEXT_BASE = WRAM_BANK_7F + 0x0040


def build_table(tail):
    t = {0: " "}
    for i in range(10):
        t[12 + i] = chr(ord("0") + i)
    for i in range(10):
        t[22 + i] = chr(ord("A") + i)      # only A-J live in the ordinary part
    for i, c in enumerate(tail):
        t[32 + i] = c
    return t


def decode(wram, tail, limit, raw):
    t = build_table(tail)
    out = []
    for k in range(limit):
        o = TEXT_BASE + 2 * k
        if o + 1 >= len(wram):
            break
        lo, hi = wram[o], wram[o + 1]
        if hi not in (0x00, 0x20):
            out.append("|")
            continue
        ch = t.get(lo)
        out.append(ch if ch is not None else "{%02x}" % lo)
    # The buffer is a grid of 32 entries per row, and a line of dialogue runs
    # straight across a row boundary -- "COMMANDER G" ends one row and
    # "ARLAND" starts the next. Each row is space-padded to 32, so strip that
    # padding and concatenate with nothing between, or the word splits.
    rows = ["".join(out[i:i + ROW]) for i in range(0, len(out), ROW)]
    s = "".join(r.rstrip(" ") for r in rows)
    if raw:
        return s
    # {08} and {09} take one parameter character (a portrait / box index),
    # which has to be eaten with the code or it leaks out as a stray digit.
    s = re.sub(r"\{0[89]\}.", "", s)
    s = s.replace("{01}", "\n")              # line break inside a box
    s = re.sub(r"\{0[2-7a-f]\}", "\x00", s)  # box / speaker changes
    # Lines are padded out to a fixed stride, so runs of spaces are layout,
    # not sentence structure. Collapsing them (rather than treating them as
    # breaks, which splits words like "COMMANDER G" / "ARLAND") keeps the
    # game's own wrapping -- including its explicit hyphens, "THE-" / "ATER."
    s = re.sub(r"\x00+", "\n\n", s)
    s = re.sub(r"\n{3,}", "\n\n", s)
    return s.strip()


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("wram", nargs="?",
                    help="WRAM dump from MM_WRAM_DUMP_PATH (128KB)")
    ap.add_argument("--from-rom", action="store_true",
                    help="decode straight out of the ROM (no save state)")
    ap.add_argument("--block", default="chat", choices=sorted(BLOCKS),
                    help="which script block; picks its font automatically")
    ap.add_argument("--rom", default="metalmarines.sfc")
    ap.add_argument("--font", default="0e_e652", choices=sorted(TAILS))
    ap.add_argument("--limit", type=int, default=0x1800,
                    help="characters to decode (default 6144)")
    ap.add_argument("--raw", action="store_true",
                    help="keep control codes and spacing verbatim")
    ap.add_argument("-o", "--out")
    args = ap.parse_args()

    if args.from_rom:
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        from decompress import decompress
        with open(args.rom, "rb") as f:
            rom = f.read()
        rom_off, font = BLOCKS[args.block]
        args.font = font
        block, _ = decompress(rom, rom_off, max_out=0x10000)
        # The decompressed block *is* the buffer image, so line it up with
        # where the engine reads from: $7F0000 + $40.
        wram = bytes(WRAM_BANK_7F) + block
    else:
        if not args.wram:
            raise SystemExit("give a WRAM dump, or --from-rom")
        with open(args.wram, "rb") as f:
            wram = f.read()
        if len(wram) < WRAM_BANK_7F:
            raise SystemExit("dump is %d bytes; need the full 128KB "
                             "(banks $7E+$7F)" % len(wram))

    text = decode(wram, TAILS[args.font], args.limit, args.raw)
    if args.out:
        with open(args.out, "w", encoding="utf-8") as f:
            f.write(text + "\n")
        print("wrote %s" % args.out)
    else:
        print(text)


if __name__ == "__main__":
    main()
