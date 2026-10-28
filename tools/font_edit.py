#!/usr/bin/env python3
"""Take a font out of the ROM as a PNG, put it back after you have drawn in it.

`tools/font_sheet.py` renders a font to look at. This one round-trips it, so
new glyphs can be drawn in an image editor and written back:

    python tools/font_edit.py export --off 165000 --count 256 -o font.png
    # draw in font.png, keeping the grid and the four colours
    python tools/font_edit.py import --off 165000 --sheet font.png -o out.sfc

Export and import are exact inverses -- `--check` proves it on the file you
are about to edit, and refuses to go on if they are not, which is the only
useful guarantee a tool like this can offer.

**The font this is for** is the dialogue font at `0x165000` (`$2C:D000`):
2bpp, 8x8, 256 glyphs of 16 bytes, stored uncompressed and DMA'd raw to VRAM
`$E000`, so glyph N is simply the 16 bytes at `0x165000 + N*16`. Nothing is
compressed and no pointer table needs touching (see tools/add_umlauts.py,
which writes four glyphs this way).

**Where there is room.** Glyphs `$51` and up are `FF` filler in the stock
ROM -- 175 of them -- which `--free` lists. That is room in *this* font;
whether a given code is free to *use* is a different question, because a
screen's tilemap indexes whichever font its own VRAM holds. The UI font
lives at VRAM `$7000` and this one at `$E000`, so code `$52` is this font's
filler and font B's `W` at the same time. Codes that must work everywhere
are far scarcer: `add_umlauts.py` censused every script in the game and
found only `$79`-`$7C` and `$D6`-`$DC`, of which it took four.

The colours are the 2bpp indices 0-3, drawn as four greys. Import matches
each pixel to the nearest of them, so anti-aliasing an edge will round to
whichever grey is closer rather than fail.
"""
import argparse
import os
import struct
import sys
import zlib

GLYPH_BYTES = 16
GLYPH = 8
# Index 0 is the transparent/background entry; the rest are the palette's
# three inks. Chosen far apart so a nearest match cannot be ambiguous.
PALETTE = [(24, 24, 32), (120, 120, 140), (210, 210, 225), (255, 255, 255)]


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


def read_png(path):
    """Minimal reader for what write_png produces: 8-bit truecolour, no
    interlace. Enough to read back a sheet an editor has re-saved, and it
    says so plainly when it meets anything else."""
    data = open(path, "rb").read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise SystemExit("%s: not a PNG" % path)
    pos, idat, width, height = 8, b"", 0, 0
    while pos < len(data):
        ln = struct.unpack(">I", data[pos:pos + 4])[0]
        tag = data[pos + 4:pos + 8]
        body = data[pos + 8:pos + 8 + ln]
        if tag == b"IHDR":
            width, height, depth, colour = struct.unpack(">IIBB", body[:10])
            if depth != 8 or colour not in (2, 6):
                raise SystemExit(
                    "%s: need 8-bit RGB or RGBA, got depth %d colour type %d"
                    % (path, depth, colour))
            stride_px = 4 if colour == 6 else 3
        elif tag == b"IDAT":
            idat += body
        elif tag == b"IEND":
            break
        pos += 12 + ln
    raw = zlib.decompress(idat)
    bpp, out, prev = stride_px, bytearray(), bytearray(width * stride_px)
    row_len = width * stride_px
    p = 0
    for _ in range(height):
        filt = raw[p]; p += 1
        line = bytearray(raw[p:p + row_len]); p += row_len
        for i in range(row_len):
            a = line[i - bpp] if i >= bpp else 0
            b = prev[i]
            c = prev[i - bpp] if i >= bpp else 0
            if filt == 1: line[i] = (line[i] + a) & 0xff
            elif filt == 2: line[i] = (line[i] + b) & 0xff
            elif filt == 3: line[i] = (line[i] + (a + b) // 2) & 0xff
            elif filt == 4:
                pp = a + b - c
                pa, pb, pc = abs(pp - a), abs(pp - b), abs(pp - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[i] = (line[i] + pr) & 0xff
        out += bytes(line[i] for i in range(row_len))
        prev = line
    return width, height, bytes(out), stride_px


def decode(tile):
    """One 2bpp glyph as 8 rows of colour indices."""
    rows = []
    for y in range(GLYPH):
        lo, hi = tile[y * 2], tile[y * 2 + 1]
        rows.append([((lo >> (7 - x)) & 1) | (((hi >> (7 - x)) & 1) << 1)
                     for x in range(GLYPH)])
    return rows


def encode(rows):
    """The inverse: 8 rows of indices back to 16 bytes."""
    out = bytearray()
    for y in range(GLYPH):
        lo = hi = 0
        for x in range(GLYPH):
            c = rows[y][x] & 3
            lo |= (c & 1) << (7 - x)
            hi |= ((c >> 1) & 1) << (7 - x)
        out += bytes((lo, hi))
    return bytes(out)


def nearest(rgb):
    best, bi = None, 0
    for i, p in enumerate(PALETTE):
        d = sum((a - b) ** 2 for a, b in zip(rgb, p))
        if best is None or d < best:
            best, bi = d, i
    return bi


def sheet_geometry(count, cols, scale):
    rows = (count + cols - 1) // cols
    cell = GLYPH * scale + scale            # glyph plus a one-pixel-scaled gap
    return rows, cell, cols * cell, rows * cell


def do_export(rom, off, count, cols, scale, path):
    rows, cell, W, H = sheet_geometry(count, cols, scale)
    px = bytearray()
    for _ in range(W * H):
        px += bytes((60, 60, 70))           # the grid, so cells are countable
    for n in range(count):
        tile = rom[off + n * GLYPH_BYTES:off + (n + 1) * GLYPH_BYTES]
        gx, gy = (n % cols) * cell, (n // cols) * cell
        for y, line in enumerate(decode(tile)):
            for x, c in enumerate(line):
                for dy in range(scale):
                    for dx in range(scale):
                        o = (((gy + y * scale + dy) * W) + gx + x * scale + dx) * 3
                        px[o:o + 3] = bytes(PALETTE[c])
    write_png(path, W, H, bytes(px))
    return W, H


def do_import(path, count, cols, scale):
    W, H, px, stride = read_png(path)
    rows, cell, eW, eH = sheet_geometry(count, cols, scale)
    if (W, H) != (eW, eH):
        raise SystemExit("%s is %dx%d; this layout wants %dx%d "
                         "(--count/--cols/--scale must match the export)"
                         % (path, W, H, eW, eH))
    out = bytearray()
    for n in range(count):
        gx, gy = (n % cols) * cell, (n // cols) * cell
        lines = []
        for y in range(GLYPH):
            line = []
            for x in range(GLYPH):
                o = (((gy + y * scale) * W) + gx + x * scale) * stride
                line.append(nearest((px[o], px[o + 1], px[o + 2])))
            lines.append(line)
        out += encode(lines)
    return bytes(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("action", choices=("export", "import", "free"))
    ap.add_argument("--rom", default="metalmarines.sfc")
    ap.add_argument("--off", default="165000",
                    help="file offset of glyph 0, hex (default the dialogue "
                         "font at 165000)")
    ap.add_argument("--count", type=int, default=256)
    ap.add_argument("--cols", type=int, default=16)
    ap.add_argument("--scale", type=int, default=4)
    ap.add_argument("--sheet", help="the PNG, for import")
    ap.add_argument("-o", "--out", help="output PNG (export) or ROM (import)")
    ap.add_argument("--check", action="store_true",
                    help="export, re-import, and require the bytes back")
    args = ap.parse_args()

    off = int(args.off, 16)
    rom = bytearray(open(args.rom, "rb").read())
    if off + args.count * GLYPH_BYTES > len(rom):
        raise SystemExit("offset %06X + %d glyphs runs past the ROM"
                         % (off, args.count))
    span = bytes(rom[off:off + args.count * GLYPH_BYTES])

    if args.action == "free":
        runs, start = [], None
        for n in range(args.count):
            g = span[n * GLYPH_BYTES:(n + 1) * GLYPH_BYTES]
            empty = all(b == 0xFF for b in g) or all(b == 0 for b in g)
            if empty and start is None: start = n
            elif not empty and start is not None:
                runs.append((start, n - 1)); start = None
        if start is not None: runs.append((start, args.count - 1))
        total = sum(b - a + 1 for a, b in runs)
        print("%s at %06X: %d of %d glyphs are filler"
              % (os.path.basename(args.rom), off, total, args.count))
        for a, b in runs:
            print("   $%02X-$%02X  (%d)" % (a, b, b - a + 1))
        print("\nFiller here is not the same as free to use: a screen indexes "
              "whichever\nfont its own VRAM holds. See this file's header.")
        return 0

    if args.action == "export":
        out = args.out or "font.png"
        W, H = do_export(rom, off, args.count, args.cols, args.scale, out)
        print("%d glyphs from %06X -> %s (%dx%d)"
              % (args.count, off, out, W, H))
        if args.check:
            back = do_import(out, args.count, args.cols, args.scale)
            if back != span:
                bad = [i for i in range(len(span)) if span[i] != back[i]]
                raise SystemExit("round trip lost %d byte(s), first at glyph "
                                 "$%02X -- do not edit this sheet"
                                 % (len(bad), bad[0] // GLYPH_BYTES))
            print("round trip exact: %d bytes back byte for byte" % len(span))
        return 0

    if not args.sheet or not args.out:
        raise SystemExit("import needs --sheet and -o")
    new = do_import(args.sheet, args.count, args.cols, args.scale)
    changed = [n for n in range(args.count)
               if new[n * GLYPH_BYTES:(n + 1) * GLYPH_BYTES] !=
                  span[n * GLYPH_BYTES:(n + 1) * GLYPH_BYTES]]
    rom[off:off + len(new)] = new
    open(args.out, "wb").write(bytes(rom))
    print("%s -> %s: %d glyph(s) changed%s"
          % (args.sheet, args.out, len(changed),
             (": " + ", ".join("$%02X" % n for n in changed[:12]) +
              (" ..." if len(changed) > 12 else "")) if changed else ""))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
