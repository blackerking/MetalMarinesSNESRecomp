#!/usr/bin/env python3
"""Dump every editable string as a ready-to-fill patch file.

The reading tools print text; `patch_text.py` writes it back; this produces
the thing in between -- a file per text system with one line per string,
already in the `offset<TAB>original<TAB>replacement` format the patcher
expects, with the replacement pre-filled with the original so it applies
cleanly as a no-op until it's edited.

Two systems are covered, both stored raw and therefore patchable in place:

  ui       bank $13, attribute $34 -- menus, HUD labels, messages
  bowman   banks $2D/$2E, attribute $00 -- the advisor's script

The other three scripts (enemy chat `0C:974C`, victory `0C:AE14`, ending
`0E:D29C`) are LZ-compressed and get no patch file here, because one that
could not be applied would be a trap rather than a help. They have an editor
of their own instead -- `tools/comm_editor.py`, which packs with
`compress.py --lz` and puts each block back in its own slot.

    python tools/make_translation_kit.py
    python tools/make_translation_kit.py --out-dir extracted_assets/translation
"""
import argparse
import os

# The font's own A-Z/0-9 index tables live at the start of each text region
# and decode as perfectly good "strings". Skipping them by address is exact,
# where pattern-matching the decoded run is not: a harvest can begin partway
# in, leaving fragments as short as "VWXYZ".
UI = dict(attr=0x34, span=(0x098000, 0x0A0000), name="ui",
          skip=[(0x099040, 0x0990C0)])
BOWMAN = dict(attr=0x00, span=(0x168000, 0x178000), name="bowman",
              skip=[(0x16D000, 0x16D060)])

BOWMAN_TAIL = 'BOWMAN"CDER.ST,ILG-VPFUY\'HQKJZX!'


def ui_tables():
    out = []
    for base in (0x3C, 0x1E):
        t = {0x1D: " "}
        for i in range(10):
            t[0x10 + i] = chr(ord("0") + i)
        for i in range(26):
            t[base + i] = chr(ord("A") + i)
        out.append(t)
    return out


def bowman_tables():
    t = {0x00: " "}
    for i in range(10):
        t[0x01 + i] = chr(ord("0") + i)
    for i, c in enumerate(BOWMAN_TAIL):
        t.setdefault(0x31 + i, c)
    for i in range(26):
        t.setdefault(0x0B + i, chr(ord("A") + i))
    return [t]


def is_index_table(text):
    """The font's own A-Z / 0-9 listings are data, not text to translate.

    Matching a literal "ABCDEFGHIJ" is too brittle -- the harvest can start
    mid-alphabet, so the run reads "BCDEFGHIJ...". Detect any ascending stretch of six
    or more instead -- the tail of the table alone reads "TUVWXYZ".
    """
    squished = text.replace(" ", "")
    run = 1
    for a, b in zip(squished, squished[1:]):
        run = run + 1 if ord(b) == ord(a) + 1 else 1
        if run >= 6:
            return True
    return False


def harvest(rom, spec, tables, min_len=3):
    """Runs of decodable entries sharing the system's attribute byte."""
    lo, hi = spec["span"]
    attr = spec["attr"]
    found = []
    off = lo
    while off < hi - 1:
        if rom[off + 1] != attr:
            off += 2
            continue
        for t in tables:
            chars, k = [], off
            while k < hi - 1 and rom[k + 1] == attr and rom[k] in t:
                chars.append(t[rom[k]])
                k += 2
            text = "".join(chars)
            # Trim the padding a run picks up: space is a normal character in
            # both encodings, so a harvest walks straight through the blank
            # cells between strings and glues them together. Advance the
            # offset past the leading spaces so the entry still points at its
            # first real character.
            lead = len(text) - len(text.lstrip(" "))
            body = text.strip(" ")
            in_skip = any(a <= off < b for a, b in spec.get("skip", ()))
            if (len(body) >= min_len and any(c.isalpha() for c in body)
                    and not in_skip and not is_index_table(body)):
                found.append((off + lead * 2, body))
                off = k
                break
        else:
            off += 2
    return found


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--rom", default="metalmarines.sfc")
    ap.add_argument("--out-dir", default="extracted_assets/translation")
    args = ap.parse_args()

    with open(args.rom, "rb") as f:
        rom = f.read()
    os.makedirs(args.out_dir, exist_ok=True)

    total = 0
    for spec, tables in ((UI, ui_tables()), (BOWMAN, bowman_tables())):
        rows = harvest(rom, spec, tables)
        path = os.path.join(args.out_dir, "%s.tsv" % spec["name"])
        with open(path, "w", encoding="utf-8") as f:
            f.write("# %s strings -- edit the THIRD column, then:\n"
                    "#   python tools/patch_text.py %s.tsv --mode %s -o out.sfc\n"
                    "# A replacement may not be longer than the original; shorter is\n"
                    "# padded with spaces. Ä Ö Ü ß are available after running\n"
                    "# tools/add_umlauts.py. Lines starting with # are ignored.\n"
                    "#\n# offset\toriginal\treplacement\n"
                    % (spec["name"], spec["name"], spec["name"]))
            for off, text in rows:
                f.write("0x%06x\t%s\t%s\n" % (off, text, text))
        print("%-8s %4d strings -> %s" % (spec["name"], len(rows), path))
        total += len(rows)

    print("\n%d strings total. The three compressed scripts are dumped as text\n"
          "in extracted_assets/ but need compress.py + relocation to edit." % total)


if __name__ == "__main__":
    main()
