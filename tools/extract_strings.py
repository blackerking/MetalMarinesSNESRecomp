"""Find every text string in the Metal Marines ROM, for translation.

Strings in this ROM are not plain text: they're stored as SNES **tilemap
entries**, one 16-bit word per character --

    char_code, attribute      e.g. 'L' -> 4c 21, 'O' -> 4f 21

-- terminated by a `0000` word. The character codes are plain ASCII, which
means the font tileset is laid out so tile index == ASCII code; that's what
makes re-inserting Latin-script translations tractable at all. The
attribute byte carries palette/priority/flip bits and is usually `$21`,
but the scanner accepts whatever is consistent within a run rather than
hardcoding it.

Some text also lives inside LZ-compressed blocks (see tools/decompress.py);
`--include-compressed` decompresses every asset the graphics walker knows
about and scans those too, reporting them separately since re-inserting
into compressed data needs a recompressor that doesn't exist yet.

Usage:
    python tools/extract_strings.py [--rom FILE] [--min N] [--out FILE]
                                    [--include-compressed]

Writes a TSV: offset, attr, length, byte-budget, text. The budget matters
for translation -- a replacement string must fit the original's word count
unless the pointer/terminator layout is also rewritten.
"""
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

PRINTABLE = set(range(0x20, 0x7f))


def scan_tilemap_strings(data, min_len=3, base_label=''):
    """Yield (offset, attr, text) for runs of (printable, attr) word pairs."""
    out = []
    i = 0
    n = len(data)
    while i + 1 < n:
        if data[i] in PRINTABLE:
            attr = data[i + 1]
            j = i
            chars = []
            while (j + 1 < n and data[j] in PRINTABLE and data[j + 1] == attr):
                chars.append(chr(data[j]))
                j += 2
            if len(chars) >= min_len:
                text = ''.join(chars)
                # Skip runs that are obviously not language (e.g. a font
                # order table 'abcdef...' or a run of one repeated letter).
                if not _looks_like_filler(text):
                    out.append((i, attr, text))
                i = j
                continue
        i += 1
    return out


def _looks_like_filler(s):
    if len(set(s)) <= 2:
        return True
    # strictly ascending byte sequence => index/order table, not prose
    if len(s) >= 6 and all(ord(s[k + 1]) == ord(s[k]) + 1 for k in range(len(s) - 1)):
        return True
    return False


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--rom', default='metalmarines.sfc')
    ap.add_argument('--min', type=int, default=3)
    ap.add_argument('--out', default='extracted_assets/strings.tsv')
    ap.add_argument('--include-compressed', action='store_true')
    args = ap.parse_args()

    with open(args.rom, 'rb') as f:
        rom = f.read()

    rows = []
    for off, attr, text in scan_tilemap_strings(rom, args.min):
        rows.append(('rom', f'{off:06x}', f'{attr:02x}', len(text),
                     len(text) * 2, text))

    n_plain = len(rows)
    if args.include_compressed:
        from decompress import decompress
        from extract_graphics import (find_call_sites, parse_setup, file_off,
                                      INDEXED_TABLES)
        srcs = {}
        for call in find_call_sites(rom):
            bank, src, _ = parse_setup(rom, call)
            if bank is not None and src is not None:
                o = file_off(bank, src)
                if o is not None and o < len(rom):
                    srcs[o] = (bank, src)
        for tf in INDEXED_TABLES:
            for bank, src, _, _ in tf(rom):
                o = file_off(bank, src)
                if o is not None and o < len(rom):
                    srcs[o] = (bank, src)
        for o, (bank, src) in sorted(srcs.items()):
            data, _ = decompress(rom, o, max_out=0x20000)
            for off, attr, text in scan_tilemap_strings(data, args.min):
                rows.append((f'lz:{bank:02x}:{src:04x}', f'+{off:04x}',
                             f'{attr:02x}', len(text), len(text) * 2, text))

    os.makedirs(os.path.dirname(args.out) or '.', exist_ok=True)
    with open(args.out, 'w', encoding='utf-8') as f:
        f.write('source\toffset\tattr\tchars\tbytes\ttext\n')
        for r in rows:
            f.write('\t'.join(str(x) for x in r) + '\n')

    print(f'{n_plain} uncompressed string(s) found in {args.rom}')
    if args.include_compressed:
        print(f'{len(rows) - n_plain} more inside LZ-compressed assets '
              f'(not re-insertable yet -- no recompressor)')
    print(f'-> {args.out}')
    for r in rows[:15]:
        print(f'  {r[0]:>14} {r[1]}  {r[5][:52]!r}')


if __name__ == '__main__':
    main()
