"""Render a tile blob as an indexed font sheet, for reading off glyph order.

Metal Marines draws text as SNES tilemaps whose entries are tile indices into
a font tileset -- and those tilesets are *packed subsets*: they contain only
the glyphs a given screen needs, in the order that screen needs them, not
A-Z. So the only way to know what tile index N means is to look at it.

This renders a tile blob with a visible grid and a fixed tiles-per-row, so
index arithmetic is easy: with `--cols 8`, row R holds tiles 8R..8R+7.

Input can be an extracted asset (tools/extract_graphics.py output) or a raw
ROM range (`--rom-off`/`--count`), since some fonts are stored uncompressed.

Usage:
    python tools/font_sheet.py extracted_assets/0d_fe05.bin --bpp 2 --cols 8
    python tools/font_sheet.py --rom metalmarines.sfc --rom-off 165200 \
                               --count 64 --bpp 2
"""
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from tiles2png import decode_tile, write_png  # noqa: E402

# 2bpp text tiles in this ROM tend to be light-on-dark; index 0 is usually
# the transparent/background entry. Rendering all four levels distinctly is
# what makes the glyphs legible -- a plain black/white threshold hides them.
DEFAULT_PAL = {0: (255, 255, 255), 1: (200, 200, 200), 2: (70, 70, 70), 3: (0, 0, 0)}


def render(data, bpp, cols, scale, out, gap=2, invert=False):
    bpt = 8 * bpp
    n = len(data) // bpt
    if n == 0:
        raise SystemExit('not enough data for one tile')
    rows = (n + cols - 1) // cols
    cell = 8 * scale + gap
    w, h = cols * cell, rows * cell
    pal = dict(DEFAULT_PAL)
    if invert:
        pal = {k: tuple(255 - c for c in v) for k, v in pal.items()}
    if bpp != 2:  # grayscale ramp for other depths
        levels = 1 << bpp
        pal = {i: ((255 - i * 255 // (levels - 1)),) * 3 for i in range(levels)}
    rgb = bytearray(b'\x40' * (w * h * 3))  # grid colour shows through the gap
    for t in range(n):
        px = decode_tile(data, t * bpt, bpp)
        tx, ty = (t % cols) * cell, (t // cols) * cell
        for r in range(8):
            for c in range(8):
                col = pal.get(px[r][c], (255, 0, 255))
                for dy in range(scale):
                    for dx in range(scale):
                        q = ((ty + r * scale + dy) * w + (tx + c * scale + dx)) * 3
                        rgb[q], rgb[q + 1], rgb[q + 2] = col
    write_png(out, w, h, bytes(rgb))
    print(f'{n} tiles, {cols} per row -> row R holds tiles {cols}R..{cols}R+{cols - 1}')
    print(f'-> {out} ({w}x{h})')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('blob', nargs='?', help='extracted asset .bin')
    ap.add_argument('--rom', help='read raw tiles from a ROM instead')
    ap.add_argument('--rom-off', type=lambda s: int(s, 16), help='hex ROM offset')
    ap.add_argument('--count', type=int, default=64, help='tiles to read from ROM')
    ap.add_argument('--bpp', type=int, default=2, choices=(1, 2, 4, 8))
    ap.add_argument('--cols', type=int, default=8)
    ap.add_argument('--scale', type=int, default=9)
    ap.add_argument('--invert', action='store_true')
    ap.add_argument('-o', '--out')
    a = ap.parse_args()

    if a.rom is not None and a.rom_off is not None:
        with open(a.rom, 'rb') as f:
            rom = f.read()
        data = rom[a.rom_off:a.rom_off + 8 * a.bpp * a.count]
        default_out = f'font_{a.rom_off:06x}.png'
    elif a.blob:
        with open(a.blob, 'rb') as f:
            data = f.read()
        default_out = os.path.splitext(a.blob)[0] + '_font.png'
    else:
        raise SystemExit('give a blob, or --rom with --rom-off')

    render(data, a.bpp, a.cols, a.scale, a.out or default_out, invert=a.invert)


if __name__ == '__main__':
    main()
