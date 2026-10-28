"""Render raw SNES tile-graphics bytes as a PNG sheet, for visually checking
whether decompressed data (see decompress.py) looks like real graphics.

Supports the common SNES bitplane depths: 2bpp (4 colors), 4bpp (16 colors),
8bpp (256 colors) -- all in the standard SNES "planar pairs" layout (bitplanes
0/1 interleaved per row, then 2/3, then 4/5, etc). Each tile is 8x8 pixels;
bytes per tile = 8 * bpp.

Usage: python tiles2png.py <bin_file> <bpp:2|4|8> [tiles_per_row] [palette]
  palette: optional comma-separated RRGGBB hex list (grayscale ramp if omitted)
"""
import sys
import struct
import zlib


def decode_tile(data, offset, bpp):
    """Return an 8x8 list of palette-index ints for one tile."""
    pixels = [[0] * 8 for _ in range(8)]
    bytes_per_tile = 8 * bpp
    tile = data[offset:offset + bytes_per_tile]
    if len(tile) < bytes_per_tile:
        tile = tile + b'\x00' * (bytes_per_tile - len(tile))
    if bpp == 1:
        # 1bpp: one byte per row, no plane pairing.
        for row in range(8):
            b0 = tile[row]
            for bit in range(8):
                pixels[row][bit] = (b0 >> (7 - bit)) & 1
        return pixels
    planes_per_row = bpp // 2
    for row in range(8):
        for plane_pair in range(planes_per_row):
            lo = tile[plane_pair * 16 + row * 2]
            hi = tile[plane_pair * 16 + row * 2 + 1]
            for bit in range(8):
                shift = 7 - bit
                b0 = (lo >> shift) & 1
                b1 = (hi >> shift) & 1
                pixels[row][bit] |= (b0 | (b1 << 1)) << (plane_pair * 2)
    return pixels


def load_cgram(path, sub=0, bpp=4):
    """Read a CGRAM dump (256 x 15-bit BGR555, little-endian) as written by
    the host's MM_CGRAM_DUMP_PATH / F9, and return one sub-palette expanded
    to 8-bit RGB.

    SNES colour is 0bbbbbgg gggrrrrr; the 5-bit channels are scaled to 8-bit
    with the standard (v << 3) | (v >> 2) so full-scale maps to 255.

    `sub` selects which block of (1 << bpp) entries to use -- SNES palettes
    are organised as 16 sub-palettes of 16 colours for 4bpp, or 8-colour
    groups for 2bpp, and a given tileset only ever uses one of them.
    """
    with open(path, 'rb') as f:
        raw = f.read()
    n = 1 << bpp
    base = sub * n
    pal = []
    for i in range(n):
        o = (base + i) * 2
        if o + 1 >= len(raw):
            pal.append((0, 0, 0))
            continue
        c = raw[o] | (raw[o + 1] << 8)
        r5, g5, b5 = c & 0x1f, (c >> 5) & 0x1f, (c >> 10) & 0x1f
        pal.append((((r5 << 3) | (r5 >> 2)),
                    ((g5 << 3) | (g5 >> 2)),
                    ((b5 << 3) | (b5 >> 2))))
    return pal


def make_palette(bpp, custom=None):
    n = 1 << bpp
    if custom:
        vals = custom.split(',')
        pal = []
        for v in vals:
            v = v.strip()
            r = int(v[0:2], 16)
            g = int(v[2:4], 16)
            b = int(v[4:6], 16)
            pal.append((r, g, b))
        while len(pal) < n:
            pal.append((0, 0, 0))
        return pal
    return [(i * 255 // (n - 1),) * 3 for i in range(n)]


def write_png(path, w, h, rgb):
    def chunk(tag, data):
        return (struct.pack('>I', len(data)) + tag + data +
                struct.pack('>I', zlib.crc32(tag + data) & 0xffffffff))
    sig = b'\x89PNG\r\n\x1a\n'
    ihdr = struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)
    raw = bytearray()
    stride = w * 3
    for y in range(h):
        raw.append(0)
        raw.extend(rgb[y * stride:(y + 1) * stride])
    idat = zlib.compress(bytes(raw), 9)
    with open(path, 'wb') as f:
        f.write(sig)
        f.write(chunk(b'IHDR', ihdr))
        f.write(chunk(b'IDAT', idat))
        f.write(chunk(b'IEND', b''))


if __name__ == '__main__':
    import argparse
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('bin')
    ap.add_argument('bpp', type=int, choices=(1, 2, 4, 8))
    ap.add_argument('tiles_per_row', nargs='?', type=int, default=16)
    ap.add_argument('--pal', help='CGRAM dump (MM_CGRAM_DUMP_PATH / F9) for real colour')
    ap.add_argument('--sub', type=int, default=0, help='sub-palette index within the CGRAM dump')
    ap.add_argument('--rgb', help='explicit RRGGBB,RRGGBB,... palette')
    ap.add_argument('-o', '--out', help='output PNG path')
    a = ap.parse_args()

    bin_path, bpp, tiles_per_row = a.bin, a.bpp, a.tiles_per_row
    custom_pal = a.rgb

    with open(bin_path, 'rb') as f:
        data = f.read()

    bytes_per_tile = 8 * bpp
    n_tiles = len(data) // bytes_per_tile
    if n_tiles == 0:
        print('not enough data for even one tile')
        sys.exit(1)
    rows = (n_tiles + tiles_per_row - 1) // tiles_per_row
    w = tiles_per_row * 8
    h = rows * 8
    pal = load_cgram(a.pal, a.sub, bpp) if a.pal else make_palette(bpp, custom_pal)

    rgb = bytearray(w * h * 3)
    for t in range(n_tiles):
        tx = (t % tiles_per_row) * 8
        ty = (t // tiles_per_row) * 8
        pixels = decode_tile(data, t * bytes_per_tile, bpp)
        for row in range(8):
            for col in range(8):
                idx = pixels[row][col]
                r, g, b = pal[idx]
                px = ty + row
                pxc = tx + col
                o = (px * w + pxc) * 3
                rgb[o] = r
                rgb[o + 1] = g
                rgb[o + 2] = b

    out_path = a.out or (bin_path.rsplit('.', 1)[0] +
                         f'_{bpp}bpp' + (f'_pal{a.sub}' if a.pal else '') + '.png')
    write_png(out_path, w, h, bytes(rgb))
    print(f'{n_tiles} tiles -> {out_path} ({w}x{h})')
