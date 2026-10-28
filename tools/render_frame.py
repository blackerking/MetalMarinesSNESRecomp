#!/usr/bin/env python3
"""Reference software renderer for an MM_FRAME_EXPORT capture.

This exists to answer one question before anyone writes a real renderer: **is
the exported frame state actually sufficient to reproduce the picture?** If a
few hundred lines of Python can turn `vram.bin` + `cgram.bin` + `oam.bin` +
`frame.json` back into `frame.ppm`, then the capture is complete and the tile,
tilemap and sprite formats are documented by working code rather than by prose.

It is deliberately slow and literal -- per pixel, no caching, no cleverness.
A production renderer wants a tile cache keyed by (address, palette, flip) and
should draw on the GPU; none of that changes the decode, which is what this
pins down.

Covers BG mode 1 (BG1/BG2 4bpp, BG3 2bpp) and 16x16/32x32 sprites, which is
97.4% of frames in this game -- see docs/RENDERER.md for the measured feature
usage and what is deliberately not here (mode 7, mosaic, colour math, windows).

Usage:
    python3 tools/render_frame.py <capture-dir>              # write out.ppm
    python3 tools/render_frame.py <capture-dir> --diff       # compare to frame.ppm
    python3 tools/render_frame.py <capture-dir> --layers 1,3 # only these BGs
"""

from __future__ import annotations

import argparse
import json
import os
import struct
import sys

WIDTH, HEIGHT = 256, 224

# Mode 1 priority, back to front. The BG3-priority bit ($2105 bit 3) lifts
# BG3's high-priority tiles to the very front, which this game does set.
MODE1_BACK_TO_FRONT = [
    ("BG3", 0), ("BG3", 1), ("OBJ", 0),
    ("BG2", 0), ("BG1", 0), ("OBJ", 1),
    ("BG2", 1), ("BG1", 1), ("OBJ", 2),
    ("OBJ", 3),
]
MODE1_BG3_HIGH = ("BG3", 1)   # moved to the front when bg3_priority is set

# (width, height) per OBSEL size selection, small and large.
OBJ_SIZES = [
    ((8, 8), (16, 16)), ((8, 8), (32, 32)), ((8, 8), (64, 64)),
    ((16, 16), (32, 32)), ((16, 16), (64, 64)), ((32, 32), (64, 64)),
    ((16, 32), (32, 64)), ((16, 32), (32, 32)),
]


def load(path: str) -> bytes:
    with open(path, "rb") as fh:
        return fh.read()


class Frame:
    def __init__(self, d: str):
        self.meta = json.load(open(os.path.join(d, "frame.json"), encoding="utf-8"))
        raw = load(os.path.join(d, "vram.bin"))
        self.vram = struct.unpack("<%dH" % (len(raw) // 2), raw)
        raw = load(os.path.join(d, "cgram.bin"))
        self.cgram = struct.unpack("<%dH" % (len(raw) // 2), raw)
        self.oam = load(os.path.join(d, "oam.bin"))
        b = self.meta["inidisp"]["brightness"]
        # Matches the runner: ((i << 3) | (i >> 2)) * brightness / 15 per channel.
        self.lut = [(((i << 3) | (i >> 2)) * b) // 15 for i in range(32)]

    def rgb(self, idx: int) -> tuple[int, int, int]:
        c = self.cgram[idx & 0xFF]
        return (self.lut[c & 0x1F], self.lut[(c >> 5) & 0x1F], self.lut[(c >> 10) & 0x1F])

    def tile_pixel(self, base_word: int, tile: int, bpp: int, tx: int, ty: int) -> int:
        """Colour index within the tile's palette, 0 = transparent."""
        words_per_tile = 8 if bpp == 2 else 16
        addr = (base_word + tile * words_per_tile) & 0x7FFF
        bit = 7 - tx
        p01 = self.vram[(addr + ty) & 0x7FFF]
        val = ((p01 >> bit) & 1) | (((p01 >> (bit + 8)) & 1) << 1)
        if bpp == 4:
            p23 = self.vram[(addr + 8 + ty) & 0x7FFF]
            val |= (((p23 >> bit) & 1) << 2) | (((p23 >> (bit + 8)) & 1) << 3)
        return val

    # ---------------------------------------------------------------- layers
    def bg_pixel(self, layer: int, x: int, y: int) -> tuple[int, int] | None:
        """(cgram index, priority) or None where the layer is transparent."""
        L = self.meta["layers"][layer]
        bpp = 2 if layer == 2 else 4        # mode 1: BG1/BG2 4bpp, BG3 2bpp
        size = 16 if L["big_tiles"] else 8
        fx = (x + L["h_scroll"]) & 0x3FF
        # The first displayed line uses BGnVOFS + 1. That +1 is the other half
        # of the -1 Ppu_SetBgScroll writes (see SYMBOL_MAP.md); the two cancel,
        # and leaving it out shifts every layer up by one line.
        fy = (y + L["v_scroll"] + 1) & 0x3FF

        col, row = fx // size, fy // size
        # Screens are always 32x32 entries; wide/tall add further screens at
        # +$400 words each, ordered TL, TR, BL, BR.
        screen = 0
        if L["tilemap_wide"] and (col & 32):
            screen += 1
        if L["tilemap_tall"] and (row & 32):
            screen += 2 if L["tilemap_wide"] else 1
        entry = (self.meta["layers"][layer]["tilemap_word_addr"]
                 + screen * 0x400 + (row & 31) * 32 + (col & 31)) & 0x7FFF
        e = self.vram[entry]
        tile = e & 0x3FF
        pal = (e >> 10) & 7
        prio = (e >> 13) & 1
        hflip = (e >> 14) & 1
        vflip = (e >> 15) & 1

        tx, ty = fx % size, fy % size
        if hflip:
            tx = size - 1 - tx
        if vflip:
            ty = size - 1 - ty
        if size == 16:                      # 16x16 is 2x2 8x8 tiles: +1, +16
            tile += (ty // 8) * 16 + (tx // 8)
            tx, ty = tx % 8, ty % 8

        val = self.tile_pixel(L["tile_word_addr"], tile, bpp, tx, ty)
        if val == 0:
            return None
        return (pal * (4 if bpp == 2 else 16) + val, prio)

    # --------------------------------------------------------------- sprites
    def sprites(self) -> list[dict]:
        obj = self.meta["obj"]
        small, large = OBJ_SIZES[obj["size_sel"] & 7]
        out = []
        for i in range(128):
            b = self.oam[i * 4: i * 4 + 4]
            hi = self.oam[512 + (i >> 2)]
            bits = (hi >> ((i & 3) * 2)) & 3
            x = b[0] | (0x100 if (bits & 1) else 0)
            if x >= 256:
                x -= 512
            w, h = large if (bits & 2) else small
            out.append({
                "x": x, "y": b[1],
                "tile": b[2] | ((b[3] & 1) << 8),
                "pal": (b[3] >> 1) & 7,
                "prio": (b[3] >> 4) & 3,
                "hflip": (b[3] >> 6) & 1,
                "vflip": (b[3] >> 7) & 1,
                "w": w, "h": h, "index": i,
            })
        return out

    def obj_pixel(self, sp: dict, x: int, y: int) -> int | None:
        sx, sy = x - sp["x"], (y - sp["y"]) & 0xFF
        if not (0 <= sx < sp["w"] and sy < sp["h"]):
            return None
        if sp["hflip"]:
            sx = sp["w"] - 1 - sx
        if sp["vflip"]:
            sy = sp["h"] - 1 - sy
        obj = self.meta["obj"]
        base = obj["name_base_word"]
        tile = sp["tile"]
        if tile >= 0x100:
            # Tiles $100+ come from the second page, which sits
            # (name_select + 1) << 12 words past the base -- see frame.json.
            base += obj["name_select_word"]
            tile &= 0xFF
        # The sheet is a 16x16 grid of tiles and a multi-tile sprite wraps
        # *within* it: the column wraps in the low nibble rather than carrying
        # into the row, and the row wraps at 16.
        col = ((tile & 0x0F) + sx // 8) & 0x0F
        row = ((tile >> 4) + sy // 8) & 0x0F
        val = self.tile_pixel(base, (row << 4) | col, 4, sx % 8, sy % 8)
        if val == 0:
            return None
        return 128 + sp["pal"] * 16 + val


# Per-scanline sprite limits. Exceeding either drops the remaining sprites for
# that line -- the "range over" and "time over" flags on real hardware. This
# game regularly has all 128 sprites on screen, so the limits are not a corner
# case here: ignoring them draws sprite pixels the console would not.
MAX_SPRITES_PER_LINE = 32
MAX_TILES_PER_LINE = 34


def sprite_line(fr: Frame, sprites: list[dict], y: int):
    """One scanline of the sprite layer: (colour index or None, priority) per x.

    The SNES has a *single* sprite line buffer. A pixel belongs to the
    lowest-index sprite that covers it, whatever its priority, and that
    sprite's priority is then what the pixel is composited at. Resolving
    per-priority-level instead -- letting a higher-index sprite at a higher
    level overwrite a lower-index one -- is wrong, and costs 4% of the
    picture.
    """
    colour: list[int | None] = [None] * WIDTH
    prio = [0] * WIDTH
    if not sprites:
        return colour, prio

    used_sprites = used_tiles = 0
    for sp in sprites:
        if ((y - sp["y"]) & 0xFF) >= sp["h"]:
            continue
        if sp["x"] >= WIDTH or sp["x"] + sp["w"] <= 0:
            continue
        used_sprites += 1
        if used_sprites > MAX_SPRITES_PER_LINE:
            break
        stop = False
        for col in range(0, sp["w"], 8):
            # Only slivers that are actually on screen count towards the tile
            # limit -- the hardware skips clipped columns before charging for
            # them, so a wide sprite hanging off the edge is cheaper than its
            # full width suggests.
            if col + sp["x"] <= -8 or col + sp["x"] >= WIDTH:
                continue
            used_tiles += 1
            if used_tiles > MAX_TILES_PER_LINE:
                stop = True
                break
            for x in range(max(0, sp["x"] + col), min(WIDTH, sp["x"] + col + 8)):
                if colour[x] is not None:
                    continue                 # first sprite to cover it keeps it
                v = fr.obj_pixel(sp, x, y)
                if v is not None:
                    colour[x] = v
                    prio[x] = sp["prio"]
        if stop:
            break
    return colour, prio


def render(fr: Frame, only: set[int] | None) -> bytearray:
    meta = fr.meta
    order = list(MODE1_BACK_TO_FRONT)
    if meta["bg3_priority"]:
        order.remove(MODE1_BG3_HIGH)
        order.append(MODE1_BG3_HIGH)

    main = {f"BG{i+1}": meta["layers"][i]["on_main"] for i in range(4)}
    main["OBJ"] = meta["obj"]["on_main"]
    if only is not None:
        for i in range(4):
            if (i + 1) not in only:
                main[f"BG{i+1}"] = False

    sprites = fr.sprites() if main["OBJ"] else []
    out = bytearray(WIDTH * HEIGHT * 3)
    backdrop = fr.rgb(0)

    for y in range(HEIGHT):
        obj_colour, obj_prio = sprite_line(fr, sprites, y)
        for x in range(WIDTH):
            colour = backdrop
            for what, prio in order:
                if not main.get(what):
                    continue
                if what == "OBJ":
                    if obj_colour[x] is not None and obj_prio[x] == prio:
                        colour = fr.rgb(obj_colour[x])
                else:
                    layer = int(what[2]) - 1
                    px = fr.bg_pixel(layer, x, y)
                    if px is not None and px[1] == prio:
                        colour = fr.rgb(px[0])
            o = (y * WIDTH + x) * 3
            out[o], out[o + 1], out[o + 2] = colour
    return out


def read_ppm(path: str) -> tuple[int, int, bytes]:
    with open(path, "rb") as fh:
        data = fh.read()
    parts, i = [], 0
    while len(parts) < 4:
        while data[i:i + 1].isspace():
            i += 1
        if data[i:i + 1] == b"#":
            while data[i:i + 1] not in (b"\n", b""):
                i += 1
            continue
        j = i
        while not data[j:j + 1].isspace():
            j += 1
        parts.append(data[i:j])
        i = j
    return int(parts[1]), int(parts[2]), data[i + 1:]


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("capture")
    ap.add_argument("--out", default=None)
    ap.add_argument("--diff", action="store_true")
    ap.add_argument("--layers", help="comma-separated BG numbers to draw")
    args = ap.parse_args()

    fr = Frame(args.capture)
    if fr.meta["bgmode"] != 1:
        print(f"capture is BG mode {fr.meta['bgmode']}; this renderer covers "
              f"mode 1 only (see docs/RENDERER.md)", file=sys.stderr)
        return 1
    only = {int(v) for v in args.layers.split(",")} if args.layers else None

    pix = render(fr, only)
    out = args.out or os.path.join(args.capture, "out.ppm")
    with open(out, "wb") as fh:
        fh.write(b"P6\n%d %d\n255\n" % (WIDTH, HEIGHT))
        fh.write(pix)
    print(f"wrote {out}")

    if not args.diff:
        return 0
    ref_path = os.path.join(args.capture, "frame.ppm")
    if not os.path.exists(ref_path):
        print("no frame.ppm to diff against", file=sys.stderr)
        return 1
    w, h, ref = read_ppm(ref_path)
    if (w, h) != (WIDTH, HEIGHT):
        print(f"reference is {w}x{h}, expected {WIDTH}x{HEIGHT} "
              f"(widescreen capture?)", file=sys.stderr)
        return 1
    exact = near = 0
    worst = 0
    for i in range(0, WIDTH * HEIGHT * 3, 3):
        d = max(abs(pix[i] - ref[i]), abs(pix[i+1] - ref[i+1]), abs(pix[i+2] - ref[i+2]))
        worst = max(worst, d)
        if d == 0:
            exact += 1
        elif d <= 2:
            near += 1
    total = WIDTH * HEIGHT
    print(f"diff vs frame.ppm: {exact}/{total} exact ({100.0*exact/total:.2f}%), "
          f"{near} within 2, worst channel delta {worst}")
    return 0 if exact == total else 2


if __name__ == "__main__":
    raise SystemExit(main())
