#!/usr/bin/env python3
"""Give the enemy communication the main font instead of its own.

Measured from save states taken mid-sentence in each screen: Bowman's
briefing and the enemy communication put their font at the *same* VRAM
address and run the same drawing engine. Only the font differs --

    Bowman        the main font at $2C:D000, uncompressed, all 256 glyphs
    enemy com     the chat font at $0E:E652, LZ-packed, 65 glyphs

-- and the main font is the one with 175 filler slots to draw new glyphs
into (tools/font_edit.py). Pointing the communication at it is therefore
the step that buys a shared alphabet and the room in one go.

**What this changes.** The loader at `$03:B98D` reads

    PEA #$0E0E : PLB : PLB      the chat font's bank
    LDX #$E652                  its address
    LDY #$7000                  VRAM word $7000, which is byte $E000
    JSL $00DA8B                 decompress into VRAM

and Bowman's, at `$00:AD61`, reads

    LDX #$D000 : LDY #$7000 : LDA #$1000 : JSL $008574

-- the same destination, a raw 4096-byte transfer instead of a decompress.
The replacement will not fit in the 15 bytes it has to sit in, so it goes
into the 2048 free bytes at the end of the same bank and the site gets a
`JSR` to it. Same bank, so three bytes, and the rest is padded with `NOP`.

**What it does not change.** The script is still encoded for the chat
font's alphabet, where each code is a different letter -- so the text comes
out as the wrong letters until it is re-encoded. That is the next step, and
seeing the wrong letters is the proof that the font swap took effect.

    python tools/unify_font.py --check                # read-only survey
    python tools/unify_font.py -o metalmarines_uf.sfc

Nothing here is committed with a ROM: the output is yours, from your own
copy.
"""
import argparse

SITE = 0x01B98D          # $03:B98D, the chat font's loader
SITE_LEN = 15
FREE = 0x01F800          # $03:F800, 2048 bytes of FF at the end of bank $03

# What has to be there before anything is written. A patch that assumes and
# does not check is a patch that corrupts a ROM it does not recognise.
EXPECT = bytes((0xF4, 0x0E, 0x0E,        # PEA #$0E0E
                0xAB, 0xAB,              # PLB : PLB
                0xA2, 0x52, 0xE6,        # LDX #$E652
                0xA0, 0x00, 0x70,        # LDY #$7000
                0x22, 0x8B, 0xDA, 0x00)) # JSL $00DA8B

# The loader, written where there is room. Bowman's sequence, with the bank
# set the way every other block in this routine sets it -- PEA pushes two
# equal bytes and two PLBs take both, which leaves the stack level.
ROUTINE = bytes((0xF4, 0x2C, 0x2C,        # PEA #$2C2C   the main font's bank
                 0xAB, 0xAB,              # PLB : PLB
                 0xA2, 0x00, 0xD0,        # LDX #$D000   $2C:D000
                 0xA0, 0x00, 0x70,        # LDY #$7000   VRAM byte $E000
                 0xA9, 0x00, 0x10,        # LDA #$1000   4096 bytes
                 0x22, 0x74, 0x85, 0x00,  # JSL $008574  raw VRAM transfer
                 0x60))                   # RTS


def apply(rom):
    """Write the patch into `rom` (a bytearray). Raises if the site is not
    what EXPECT describes, so a ROM this does not recognise is never
    corrupted. tools/build_unified.py calls this as its first step."""
    if bytes(rom[SITE:SITE + SITE_LEN]) != EXPECT:
        raise SystemExit("unify_font: $03:B98D is not the chat font's loader")
    if any(rom[FREE + i] != 0xFF for i in range(len(ROUTINE))):
        raise SystemExit("unify_font: $03:F800 is not free")
    rom[FREE:FREE + len(ROUTINE)] = ROUTINE
    # JSR $F800, then NOP out the rest of the old sequence.
    rom[SITE:SITE + SITE_LEN] = (bytes((0x20, 0x00, 0xF8)) +
                                 b"\xEA" * (SITE_LEN - 3))
    return "$03:B98D JSR $F800 + %d NOP; $03:F800 %d-byte main-font loader" % (
        SITE_LEN - 3, len(ROUTINE))


def survey(rom):
    here = bytes(rom[SITE:SITE + SITE_LEN])
    print("site $03:B98D (%06X): %s" % (SITE, " ".join("%02X" % b for b in here)))
    print("  expected            : %s" % " ".join("%02X" % b for b in EXPECT))
    print("  match: %s" % ("yes" if here == EXPECT else "NO"))
    free = 0
    while free < 0x800 and rom[FREE + free] == 0xFF:
        free += 1
    print("free at $03:F800     : %d bytes of FF, routine needs %d"
          % (free, len(ROUTINE)))
    return here == EXPECT and free >= len(ROUTINE)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--rom", default="metalmarines.sfc")
    ap.add_argument("-o", "--out")
    ap.add_argument("--check", action="store_true",
                    help="survey the site and the free space, write nothing")
    args = ap.parse_args()

    rom = bytearray(open(args.rom, "rb").read())
    ok = survey(rom)
    if args.check:
        return 0 if ok else 1
    if not ok:
        raise SystemExit("refusing to patch: the site is not what this "
                         "expects, or there is no room for the routine")
    if not args.out:
        raise SystemExit("-o is required (this never writes over its input)")

    apply(rom)
    open(args.out, "wb").write(bytes(rom))
    print("\n%s -> %s" % (args.rom, args.out))
    print("  $03:B98D  JSR $F800 + %d NOP" % (SITE_LEN - 3))
    print("  $03:F800  %d-byte loader: main font $2C:D000 -> VRAM $E000"
          % len(ROUTINE))
    print("\nThe script is still in the chat font's alphabet, so the text "
          "will read as\nthe wrong letters until it is re-encoded. That is "
          "the swap working, not failing.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
