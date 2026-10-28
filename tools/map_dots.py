#!/usr/bin/env python3
"""Draw a stage map as a cloud of points, one per cell, lifted by elevation.

`tools/map_dump.py` prints the same data as characters, which is what you
want when you are reading terrain ids. This is for seeing the *shape* of a
map: the island as it is laid out, at the angle the game draws it, with the
plateaus standing above the plain.

Two sources, because the map exists in two places:

    python tools/map_dots.py --stage 9 -o stage9.png
    python tools/map_dots.py --stage 9 --island 0 -o just_mine.png
    python tools/map_dots.py --rom metalmarines_enhanced.sfc --stage 22 -o hard.png
    python tools/map_dots.py --wram wram_0000000001.bin -o live.png

By default both islands are drawn, the player's and the enemy base it faces,
side by side. Stages 20 to 40 are RedMage77's Enhanced hack, whose twenty-one
extra maps need its ROM. `--atlas` puts every stage a ROM has in one sheet,
which is the quickest way to see a whole campaign at once:

    python tools/map_dots.py --rom metalmarines_enhanced.sfc --atlas -o all.png

The ROM's copy is the stage as it was shipped (see docs/MAP_FORMAT.md: 4096
bytes, two 32x32 grids of 16-bit cells, elevation then terrain id). The WRAM
one is what the running game has built from it -- the isometric projection
buffer at `$7F:8000`, 256 x 128 tile-shape ids, which is also what the
widescreen renderer reads. A dump of it comes out of the hybrid host:

    MetalMarinesAOTHost.exe metalmarines.sfc 2 <dir>     # wram_<frame>.bin

Nothing here is committed with the picture: the maps are the ROM's.
"""
import argparse
import struct
import zlib

WATER_ID = 0x16
SIDE = 32
ISO_BUFFER = 0x18000           # $7F:8000 in a 128 KB WRAM dump
ISO_W, ISO_H = 256, 128

# Water, then the three elevations above the plain.
INK = [(0x2d, 0x6e, 0xa8), (0x4b, 0x8f, 0x3f), (0x66, 0xa8, 0x4a),
       (0x8c, 0xc2, 0x5c), (0xbc, 0xdc, 0x8a)]
BACK = (0x0c, 0x10, 0x18)


def write_png(path, width, height, rgb):
    raw = b"".join(b"\x00" + rgb[y * width * 3:(y + 1) * width * 3]
                   for y in range(height))

    def chunk(tag, body):
        return (struct.pack(">I", len(body)) + tag + body +
                struct.pack(">I", zlib.crc32(tag + body) & 0xffffffff))

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)))
        f.write(chunk(b"IDAT", zlib.compress(raw, 9)))
        f.write(chunk(b"IEND", b""))


def stage_offset(stage):
    """Where a stage's 4096-byte map sits in the file (docs/MAP_FORMAT.md).

    Stages 20 and up are RedMage77's Enhanced hack, whose twenty-one extra
    maps sit in three banks the original leaves as `FF` filler: `$9E` and
    `$9F` hold eight each and `$A6` the last five, in the same layout as the
    original's -- 4096 bytes a stage, two islands each."""
    if stage < 20:
        bank = 0x04 if stage < 8 else (0x05 if stage < 16 else 0x06)
        return bank * 0x8000 + (stage & 7) * 0x1000
    extra = stage - 20
    bank = 0x1E if extra < 8 else (0x1F if extra < 16 else 0x26)
    return bank * 0x8000 + (extra & 7) * 0x1000


def is_map(rom, off):
    """Whether those 4096 bytes are a map at all: every elevation in range
    and a sea to put an island in. It is how the hack's banks were found, and
    it is what tells a plain ROM from a patched one at the offset asked for."""
    if off + 0x1000 > len(rom):
        return False
    water = sum(1 for i in range(2048) if rom[off + i * 2 + 1] == WATER_ID)
    high = sum(1 for i in range(2048) if rom[off + i * 2] > 3)
    return 200 < water < 1900 and high < 200


def rom_points(rom, stage, island, shift=0):
    """(column, row, ink) for one island's 32x32 grid.

    `shift` moves it sideways and nothing else. Screen x follows c - r and
    screen y follows c + r, so adding to the column and taking the same from
    the row slides the island horizontally while leaving its height alone --
    which is what puts a pair side by side rather than diagonally."""
    off = stage_offset(stage) + island * 0x800
    out = []
    for r in range(SIDE):
        for c in range(SIDE):
            i = (r * SIDE + c) * 2
            elevation, terrain = rom[off + i], rom[off + i + 1]
            out.append((c + shift, r - shift,
                        0 if terrain == WATER_ID else 1 + (elevation & 3)))
    return out


def wram_points(wram):
    """The projection buffer the running game builds: a tile-shape id per
    cell, zero where there is nothing. It carries no elevation of its own --
    the id is the shape, and the shape already encodes the slope -- so the
    ink here is simply "drawn" against "empty"."""
    out = []
    for y in range(ISO_H):
        row = ISO_BUFFER + y * ISO_W
        for x in range(ISO_W):
            if wram[row + x]:
                out.append((x, y, 1 + (wram[row + x] & 3)))
    return out


def draw(points, width, height, lift, radius):
    """Isometric, back to front, so a near point covers a far one. The scale
    comes from the points themselves, so one island, a pair of them and the
    256 x 128 projection buffer all fill the picture."""
    px = bytearray()
    for _ in range(width * height):
        px += bytes(BACK)
    us = [p[0] - p[1] for p in points]
    vs = [p[0] + p[1] for p in points]
    u0, u1, v0, v1 = min(us), max(us), min(vs), max(vs)
    margin = radius * 2 + 4
    scale_x = (width - 2 * margin) / max(1, u1 - u0)
    scale_y = (height - 2 * margin - lift * 4) / max(1, v1 - v0)
    scale_y = min(scale_y, scale_x / 2)        # keep the 2:1 isometric shape
    for c, r, ink in sorted(points, key=lambda p: p[0] + p[1]):
        sx = margin + (c - r - u0) * scale_x
        sy = margin + lift * 4 + (c + r - v0) * scale_y
        if ink:
            sy -= lift * ink
        rr = radius if ink else max(1, radius - 1)
        for dy in range(-rr, rr + 1):
            for dx in range(-rr, rr + 1):
                if dx * dx + dy * dy > rr * rr:
                    continue
                x, y = int(sx) + dx, int(sy) + dy
                if 0 <= x < width and 0 <= y < height:
                    i = (y * width + x) * 3
                    px[i:i + 3] = bytes(INK[ink])
    return bytes(px)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--rom", default="metalmarines.sfc")
    ap.add_argument("--stage", type=int, default=0,
                    help="0-19; 20-40 are the Enhanced hack's, which need "
                         "its ROM")
    ap.add_argument("--island", type=int, choices=(0, 1),
                    help="just one of them; the default draws both, the "
                         "player's island and the enemy base it faces")
    ap.add_argument("--wram", help="a 128 KB WRAM dump: draw $7F:8000 instead")
    ap.add_argument("-o", "--out", default="map_dots.png")
    ap.add_argument("--width", type=int, default=900)
    ap.add_argument("--height", type=int, default=420)
    ap.add_argument("--lift", type=int, default=7, help="pixels per elevation")
    ap.add_argument("--radius", type=int, default=2)
    ap.add_argument("--atlas", action="store_true",
                    help="every stage of the ROM in one sheet, pairs and all")
    args = ap.parse_args()

    if args.atlas:
        with open(args.rom, "rb") as f:
            rom = f.read()
        tiles, tw, th, gap, cols = [], 250, 96, 8, 4
        for stage in range(41):
            off = stage_offset(stage)
            if not is_map(rom, off):
                continue
            pts = (rom_points(rom, stage, 0) +
                   rom_points(rom, stage, 1, SIDE + 4))
            tiles.append(draw(pts, tw, th, 3, 1))
        rows_n = (len(tiles) + cols - 1) // cols
        w = cols * tw + (cols + 1) * gap
        h = rows_n * th + (rows_n + 1) * gap
        sheet = bytearray()
        for _ in range(w * h):
            sheet += bytes(BACK)
        for k, px in enumerate(tiles):
            ox = gap + (k % cols) * (tw + gap)
            oy = gap + (k // cols) * (th + gap)
            for y in range(th):
                dst = ((oy + y) * w + ox) * 3
                sheet[dst:dst + tw * 3] = px[y * tw * 3:(y + 1) * tw * 3]
        write_png(args.out, w, h, bytes(sheet))
        print("%d stages -> %s" % (len(tiles), args.out))
        return 0

    if args.wram:
        with open(args.wram, "rb") as f:
            points = wram_points(f.read())
        what = "%s, the projection buffer at $7F:8000" % args.wram
    else:
        if not 0 <= args.stage <= 40:
            raise SystemExit("stage 0-19, or 20-40 in the Enhanced hack")
        with open(args.rom, "rb") as f:
            rom = f.read()
        off = stage_offset(args.stage)
        if not is_map(rom, off):
            raise SystemExit(
                "no map at $%06X -- stage %d is %s" %
                (off, args.stage,
                 "the Enhanced hack's, so pass --rom metalmarines_enhanced.sfc"
                 if args.stage >= 20 else "not in map format"))
        if args.island is None:          # the pair, facing each other
            points = (rom_points(rom, args.stage, 0) +
                      rom_points(rom, args.stage, 1, SIDE + 4))
            what = "stage %d, both islands" % args.stage
        else:
            points = rom_points(rom, args.stage, args.island)
            what = "stage %d, island %d" % (args.stage, args.island)

    px = draw(points, args.width, args.height, args.lift, args.radius)
    write_png(args.out, args.width, args.height, px)
    land = sum(1 for p in points if p[2])
    print("%s: %d points, %d of them land -> %s"
          % (what, len(points), land, args.out))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
