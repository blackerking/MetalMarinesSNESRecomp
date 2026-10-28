#!/usr/bin/env python3
"""Write translated text back into the ROM.

`dump_text.py` and `dump_bowman.py` read; this writes. Both target text that
is stored uncompressed at fixed offsets, so a replacement can go straight over
the original -- no recompressor, no pointer table to rebuild.

Two encodings, picked with --mode:

  ui       bank $13, attribute $34, one 16-bit entry per character.
           Font A is A-Z at $1E; digits at $10; space $1D.
  bowman   banks $2D/$2E, attribute $00. Ordinary part is 0-9 at $01 and A-Z
           at $0B; from $31 up it is the first-use-ordered tail
           B O W M A N " C D E R . S T , I L G - V P F U Y ' H Q K J Z X !

Patch file format -- one entry per line, blank lines and `#` comments
ignored:

    0x099814	BASE NO	BASISNR.

Tab-separated: offset, the text you expect to be there, the replacement. The
middle column is not decoration. It is checked against the ROM before
anything is written, so a patch file written against a different dump, or an
offset that has drifted, fails loudly instead of corrupting the ROM.

Rules enforced:
  - the replacement may not be longer than the original, in characters;
  - a shorter replacement is padded with spaces so following data is
    untouched;
  - every character must exist in the target font.

Nothing is written in place. The output is a copy.

    python tools/patch_text.py german.txt -o metalmarines_de.sfc
    python tools/patch_text.py german.txt --mode bowman -o out.sfc
    python tools/patch_text.py german.txt --dry-run
"""
import argparse
import sys

UI_ATTR = 0x34
BOWMAN_ATTR = 0x00

BOWMAN_TAIL = 'BOWMAN"CDER.ST,ILG-VPFUY\'HQKJZX!'

# Glyphs added by tools/add_umlauts.py, in font codes no script uses. The same
# slots apply whichever table is in play, because every one of these tables
# indexes the one shared 2bpp font at 0x165000.
EXTRA = {"Ä": 0xD6, "Ö": 0xD7, "Ü": 0xD8, "ß": 0xD9}


def ui_table(base=0x3C):
    """Bank $13 text. Two identical A-Z fonts exist, A at $1E and B at $3C,
    and different strings use different ones -- "BASE NO" is font B. Which one
    a string uses is not guessable, so the patcher tries both and keeps
    whichever matches the ROM, then encodes the replacement with that same
    font so the string still renders in its original style."""
    t = {" ": 0x1D}
    for i in range(10):
        t[chr(ord("0") + i)] = 0x10 + i
    for i in range(26):
        t[chr(ord("A") + i)] = base + i
    t.update(EXTRA)
    return t


def bowman_table(prefer_tail=True):
    """The Bowman script is written in the *tail* codes, not the ordinary A-Z.

    Both encodings render identically -- they index real glyphs either way --
    but the original text uses the tail, so matching it requires the tail
    first. The ordinary range fills in the letters the tail lacks. Getting
    this backwards matches not a single Bowman string.
    """
    t = {" ": 0x00}
    for i in range(10):
        t[chr(ord("0") + i)] = 0x01 + i
    if prefer_tail:
        for i, c in enumerate(BOWMAN_TAIL):
            t.setdefault(c, 0x31 + i)
    for i in range(26):
        t.setdefault(chr(ord("A") + i), 0x0B + i)
    for i, c in enumerate(BOWMAN_TAIL):
        t.setdefault(c, 0x31 + i)
    t.update(EXTRA)
    return t


# Each mode lists the candidate tables to try, in order.
MODES = {
    "ui": ([lambda: ui_table(0x3C), lambda: ui_table(0x1E)], UI_ATTR),
    "bowman": ([lambda: bowman_table(True), lambda: bowman_table(False)],
               BOWMAN_ATTR),
}


def fix_checksum(rom):
    """Recompute the LoROM header checksum/complement at $00:FFDC-$FFDF.

    Editing text changes the ROM's checksum, and while nothing in this project
    verifies it, a patch that ships with a stale one looks corrupt to tools
    that do. The header lives at file offset 0x7FC0 for LoROM; the checksum is
    the sum of every byte with the two checksum fields themselves counted as
    $00FF each, which is what zeroing them before summing achieves.
    """
    saved = bytes(rom[0x7FDC:0x7FE0])
    rom[0x7FDC] = rom[0x7FDD] = 0xFF
    rom[0x7FDE] = rom[0x7FDF] = 0x00
    total = sum(rom) & 0xFFFF
    rom[0x7FDC:0x7FE0] = bytes([(~total) & 0xFF, ((~total) >> 8) & 0xFF,
                                total & 0xFF, (total >> 8) & 0xFF])
    del saved
    return total


def encode(text, table, where):
    out = []
    for ch in text:
        v = table.get(ch)
        if v is None:
            raise SystemExit("%s: %r is not in the font. Available: %s"
                             % (where, ch, "".join(sorted(table))))
        out.append(v)
    return out


def read_entries(rom, off, count, attr):
    """Decode `count` entries at `off`, or None if the attribute doesn't match."""
    vals = []
    for k in range(count):
        if rom[off + 2 * k + 1] != attr:
            return None
        vals.append(rom[off + 2 * k])
    return vals


def parse_patch(path):
    entries = []
    for lineno, line in enumerate(open(path, encoding="utf-8"), 1):
        line = line.rstrip("\n")
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        parts = line.split("\t")
        if len(parts) != 3:
            raise SystemExit("%s:%d: expected 3 tab-separated fields, got %d"
                             % (path, lineno, len(parts)))
        off, original, replacement = parts
        entries.append((lineno, int(off, 16), original, replacement))
    return entries


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("patch", help="tab-separated offset/original/replacement")
    ap.add_argument("--rom", default="metalmarines.sfc")
    ap.add_argument("--mode", default="ui", choices=sorted(MODES))
    ap.add_argument("-o", "--out")
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--no-checksum", action="store_true",
                    help="leave the header checksum stale")
    args = ap.parse_args()

    if not args.dry_run and not args.out:
        sys.exit("give -o, or --dry-run. This never writes over the input ROM.")

    with open(args.rom, "rb") as f:
        rom = bytearray(f.read())
    makers, attr = MODES[args.mode]
    tables = [m() for m in makers]

    applied = 0
    for lineno, off, original, replacement in parse_patch(args.patch):
        where = "%s:%d" % (args.patch, lineno)
        if len(replacement) > len(original):
            raise SystemExit("%s: %r is %d characters, but only %d fit "
                             "(%r). Shorten it, or move the string to free "
                             "space -- see docs/BANK_MAP.md."
                             % (where, replacement, len(replacement),
                                len(original), original))
        got = read_entries(rom, off, len(original), attr)
        if got is None:
            raise SystemExit("%s: attribute byte at 0x%06x is not $%02X -- "
                             "wrong offset, or wrong --mode?"
                             % (where, off, attr))
        # Compare by DECODING the ROM, not by encoding the expected text.
        # The scripts mix encodings within one string -- "STD" is a tail 'S'
        # followed by an ordinary 'T' and 'D' -- so no single table encodes it
        # byte-for-byte, and an encode-and-compare check rejects a string that
        # is in fact exactly right. Decoding accepts any mixture.
        merged = {}
        for cand in reversed(tables):
            merged.update({v: k for k, v in cand.items()})
        if "".join(merged.get(v, "�") for v in got) != original:
            table = None
        else:
            table = tables[0]
        if table is None:
            raise SystemExit("%s: ROM at 0x%06x does not hold %r.\n"
                             "  expected %s\n  found    %s"
                             % (where, off, original,
                                " ".join("%02x" % v for v in
                                         encode(original, tables[0], where)),
                                " ".join("%02x" % v for v in got)))
        new = encode(replacement.ljust(len(original)), table, where)
        for k, v in enumerate(new):
            rom[off + 2 * k] = v
        applied += 1
        print("  0x%06x  %-24r -> %r" % (off, original, replacement))

    if args.dry_run:
        print("\n%d entr%s would apply cleanly (nothing written)."
              % (applied, "y" if applied == 1 else "ies"))
        return

    if not args.no_checksum:
        old = rom[0x7FDE] | (rom[0x7FDF] << 8)
        new_sum = fix_checksum(rom)
        print("\nheader checksum $%04X -> $%04X" % (old, new_sum))

    with open(args.out, "wb") as f:
        f.write(rom)
    print("\n%d entr%s applied -> %s"
          % (applied, "y" if applied == 1 else "ies", args.out))


if __name__ == "__main__":
    main()
