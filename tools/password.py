#!/usr/bin/env python3
"""Decode, list and convert Metal Marines passwords.

The password system is a plain table lookup, not a checksum. The generator
lives at 00:9E85 and is short enough to quote in full:

    SEP #$20
    LDA $1D00        ; current stage
    STA $4202        ; hardware multiply...
    LDA #$04
    STA $4203        ; ...by 4
    LDY #$0000
    NOP
    LDX $4216        ; X = stage * 4
  loop:
    LDA $02F5E6,X    ; table byte
    SEC
    SBC #$40         ; -> alphabet index
    STA $1DF8,Y      ; -> password character
    INX
    INY
    CPY #$0004
    BCC loop

So `password[i] = ROM[$02:F5E6 + stage*4 + i] - $40`, and the four resulting
indices select from a 21-letter alphabet that is exactly the **consonants**:
vowels are excluded, presumably so a password can't accidentally spell
something. That's why every real password reads like a word with its vowels
stripped -- NWTN, JPTR, NBLR, PHTN.

Index 0 is a blank cell that no table entry uses; the letters run 1..21.

The live password being edited sits at WRAM $7E1DF8-$7E1DFB, one index per
byte, with $7E1DF6 as the edit cursor's auto-repeat counter.

Usage:
    python tools/password.py                    # list every password
    python tools/password.py --rom other.sfc
    python tools/password.py CSDV               # password -> stage
    python tools/password.py --stage 12         # stage -> password
"""
import argparse
import sys

# Index 0 is the blank cell; 1..21 are the consonants, in order.
ALPHABET = "?BCDFGHJKLMNPQRSTVWXYZ"

TABLE_ADDR = (0x02, 0xF5E6)   # bank, address -- the table read by 00:9E85
TABLE_BIAS = 0x40             # the `SBC #$40`
PASSWORD_LEN = 4
STAGE_COUNT = 21              # entries 0..20; 21+ is unrelated data


def lorom_offset(bank, addr):
    return bank * 0x8000 + (addr - 0x8000)


def read_table(rom):
    """Return [(stage, password)] for every valid entry."""
    base = lorom_offset(*TABLE_ADDR)
    out = []
    for stage in range(STAGE_COUNT):
        raw = rom[base + stage * PASSWORD_LEN:base + (stage + 1) * PASSWORD_LEN]
        idx = [(b - TABLE_BIAS) & 0xFF for b in raw]
        if any(i >= len(ALPHABET) for i in idx):
            break
        out.append((stage, "".join(ALPHABET[i] for i in idx)))
    return out


def encode(password):
    """Password text -> the four WRAM bytes at $7E1DF8."""
    password = password.strip().upper()
    if len(password) != PASSWORD_LEN:
        raise ValueError("a password is exactly %d characters" % PASSWORD_LEN)
    idx = []
    for ch in password:
        if ch not in ALPHABET[1:]:
            raise ValueError(
                "%r is not in the password alphabet (consonants only: %s)"
                % (ch, ALPHABET[1:]))
        idx.append(ALPHABET.index(ch))
    return idx


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("password", nargs="?", help="password to look up")
    ap.add_argument("--rom", default="metalmarines.sfc")
    ap.add_argument("--stage", type=int, help="stage number to look up")
    args = ap.parse_args()

    with open(args.rom, "rb") as f:
        rom = f.read()
    table = read_table(rom)
    if not table:
        sys.exit("no password table at $%02X:%04X -- wrong ROM?" % TABLE_ADDR)

    if args.password:
        want = args.password.strip().upper()
        idx = encode(want)
        for stage, pw in table:
            if pw == want:
                what = ("the bonus code (extra war funds and energy)"
                        if stage == len(table) - 1 else "level %d" % (stage + 1))
                print("%s = stage %d, %s" % (pw, stage, what))
                print("  WRAM $7E1DF8: %s" % " ".join("%02x" % i for i in idx))
                return
        print("%s is not in the table." % want)
        print("  it would encode to $7E1DF8: %s"
              % " ".join("%02x" % i for i in idx))
        return

    if args.stage is not None:
        for stage, pw in table:
            if stage == args.stage:
                print("stage %d (level %d) = %s" % (stage, stage + 1, pw))
                return
        sys.exit("stage %d is outside the table (0..%d)"
                 % (args.stage, table[-1][0]))

    print("Metal Marines passwords -- table at $%02X:%04X, %d entries\n"
          % (TABLE_ADDR[0], TABLE_ADDR[1], len(table)))
    for stage, pw in table:
        if stage == len(table) - 1:
            # The 21st entry is not a 21st level -- the game has 20. It is the
            # bonus code the manual/community lists as "start every level with
            # more war funds and energy".
            print("  stage %2d   bonus     %s   (extra war funds and energy"
                  " on every level)" % (stage, pw))
        else:
            print("  stage %2d   level %2d   %s" % (stage, stage + 1, pw))


if __name__ == "__main__":
    main()
