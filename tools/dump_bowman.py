#!/usr/bin/env python3
"""Decode the Bowman advisor dialogue out of banks $2D/$2E.

The dialogue is uncompressed 16-bit tilemap entries: low byte = character
code, high byte = attribute (always $00 here). What made it look undecodable
for so long is the font -- it is a per-first-use subset appended after an
ordinary alphabet, so the codes for the letters the script actually uses are
scrambled relative to A-Z.

The character table below is cross-checked against the font strip at 0x165010
(see docs/ROM_MAP.md): code = glyph index + 1, and the first 36 glyphs really
are `0123456789` then `A-Z`, which is where the $01-$24 range comes from. $31
onward is the scrambled tail, which begins `BOWMAN` because that is the first
word of the script.

The communication / enemy-chat text is a *different* font and is compressed;
this tool does not decode that.

Usage:
    python tools/dump_bowman.py
    python tools/dump_bowman.py -o extracted_assets/bowman_script.txt
    python tools/dump_bowman.py --raw        # keep control codes inline
"""
import argparse
import re

# $01-$24: the ordinary part of the font, read off the strip at 0x165010.
TABLE = {0x00: " "}
for _i in range(10):
    TABLE[0x01 + _i] = chr(ord("0") + _i)
for _i in range(26):
    TABLE[0x0B + _i] = chr(ord("A") + _i)

# $25 onward: symbols, then the scrambled first-use tail.
TABLE.update({
    0x25: "\x01", 0x26: ">", 0x27: "\x02", 0x28: "ed",
    0x29: "S1", 0x2A: "S2", 0x2B: "S3",
    0x2C: "m0", 0x2D: "m1", 0x2E: "M2", 0x2F: "M3",
    0x30: "x",
    0x31: "B", 0x32: "O", 0x33: "W", 0x34: "M", 0x35: "A", 0x36: "N",
    0x37: '"', 0x38: "C", 0x39: "D", 0x3A: "E", 0x3B: "R", 0x3C: ".",
    0x3D: "S", 0x3E: "T", 0x3F: ",", 0x40: "I", 0x41: "L", 0x42: "G",
    0x43: "-", 0x44: "V", 0x45: "P", 0x46: "F", 0x47: "U", 0x48: "Y",
    0x49: "'", 0x4A: "H", 0x4B: "Q", 0x4C: "K", 0x4D: "J", 0x4E: "Z",
    0x4F: "X", 0x50: "!",
})
CONTROL = {"\x01": "[r]", "\x02": "[->]"}

REGION = (0x168000, 0x178000)      # banks $2D and $2E
SCREEN_MARK = bytes([0x31, 0, 0x32, 0, 0x33, 0, 0x34, 0, 0x35, 0, 0x36, 0])


def decode(rom, start, end, raw):
    out = []
    for off in range(start, min(end, len(rom)) - 1, 2):
        lo, hi = rom[off], rom[off + 1]
        if hi != 0:
            out.append("{%02x%02x}" % (lo, hi))
            continue
        ch = TABLE.get(lo)
        out.append(ch if ch is not None else "{%02x}" % lo)
    text = "".join(out)
    if raw:
        return text
    for k, v in CONTROL.items():
        text = text.replace(k, v)
    return text


def tidy(text):
    """Collapse the layout padding so the prose is readable."""
    text = re.sub(r"\[r\]", " ", text)
    text = re.sub(r"\[->\]", " ", text)
    text = re.sub(r"\s{2,}", " ", text)
    return text.strip()


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--rom", default="metalmarines.sfc")
    ap.add_argument("--raw", action="store_true",
                    help="keep control codes and padding as-is")
    ap.add_argument("-o", "--out")
    args = ap.parse_args()

    with open(args.rom, "rb") as f:
        rom = f.read()

    marks = []
    pos = REGION[0]
    while True:
        q = rom.find(SCREEN_MARK, pos, REGION[1])
        if q < 0:
            break
        marks.append(q)
        pos = q + 1

    lines = ["Metal Marines -- Bowman advisor script",
             "decoded from banks $2D/$2E by tools/dump_bowman.py",
             "%d screens" % len(marks), ""]
    for i, m in enumerate(marks):
        end = marks[i + 1] if i + 1 < len(marks) else REGION[1]
        start = max(REGION[0], m - 0x80)
        text = decode(rom, start, end, args.raw)
        if not args.raw:
            text = tidy(text)
        bank, addr = m // 0x8000, 0x8000 + (m % 0x8000)
        lines.append("--- screen %2d  0x%06x = %02X:%04X ---" % (i + 1, m, bank, addr))
        lines.append(text)
        lines.append("")

    body = "\n".join(lines) + "\n"
    if args.out:
        with open(args.out, "w", encoding="utf-8") as f:
            f.write(body)
        print("wrote %d screens to %s" % (len(marks), args.out))
    else:
        print(body, end="")


if __name__ == "__main__":
    main()
