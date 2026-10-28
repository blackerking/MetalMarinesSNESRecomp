/* See mm_native.h.
 *
 * The emulated PPU is this module's oracle, so its Mode 1 rules are
 * reproduced as they are, quirks included, and each step names the
 * snesrecomp ppu.c routine it follows. A pixel is a 16-bit z value as there:
 * priority in the top nibble, the layer in the next (0-2 the BGs, 4 sprites
 * with palettes 4-7, 6 sprites with 0-3, 5 the backdrop), the CGRAM index in
 * the low byte.
 */
#include "mm_native.h"
#include "mm_iso.h"
#include "snes/ppu.h"
#include <string.h>

enum { kW = 256, kBackdrop = 0x0500 };

/* ── frame state ─────────────────────────────────────────────────────────── */

/* ppu_runLine's brightness tables, built the same way, for each of the 16
 * brightnesses at once. */
static uint8_t s_bright[16][32 + 31], s_bright_half[16][32 * 2];
static bool s_bright_ready;

static void bright_init(void) {
  for (unsigned b = 0; b < 16; b++) {
    for (unsigned i = 0; i < 32; i++)
      s_bright_half[b][i * 2] = s_bright_half[b][i * 2 + 1] = s_bright[b][i] =
          (uint8_t)(((i << 3) | (i >> 2)) * b / 15);
    memset(&s_bright[b][32], s_bright[b][31], 31);
  }
  s_bright_ready = true;
}

const uint8_t *MmNativeBright(const Ppu *p) {
  if (!s_bright_ready) bright_init();
  return s_bright[PPU_brightness(p) & 15];
}

const uint8_t *MmNativeBrightHalf(const Ppu *p) {
  if (!s_bright_ready) bright_init();
  return s_bright_half[PPU_brightness(p) & 15];
}

static int s_mosaic = 1;     /* the mosaic size at the frame's start */

void MmNativeFrame(const Ppu *p) {
  if (!s_bright_ready) bright_init();
  s_mosaic = PPU_mosaicSize(p);
}

int MmNativeMosaicStart(int v) {
  return v >= 0 ? v - v % s_mosaic : -((-v + s_mosaic - 1) / s_mosaic) * s_mosaic;
}

typedef struct {
  int16_t edges[8];
  uint8_t nr, bits;
} Win;

/* PpuWindows_CalcWithExtra at authentic width: the line split into spans,
 * bit n of `bits` set where span n is inside the layer's window. */
static void win_calc(const Ppu *p, unsigned layer, Win *win) {
  const uint32_t winflags = GET_WINDOW_FLAGS(p, layer);
  unsigned nr = 1;
  const int window_right = 256;
  win->edges[0] = 0;
  win->edges[1] = (int16_t)window_right;
  const int w1l = p->window1left, w1r = p->window1right;
  const int w2l = p->window2left, w2r = p->window2right;
  const bool w1_ena = (winflags & kWindow1Enabled) && w1l <= w1r;
  if (w1_ena) {
    if (w1l > win->edges[0]) {
      win->edges[nr] = (int16_t)w1l;
      win->edges[++nr] = (int16_t)window_right;
    }
    if (w1r + 1 < window_right) {
      win->edges[nr] = (int16_t)(w1r + 1);
      win->edges[++nr] = (int16_t)window_right;
    }
  }
  const bool w2_ena = (winflags & kWindow2Enabled) && w2l <= w2r;
  unsigned i, j;
  int t;
  if (w2_ena) {
    for (i = 0; i <= nr && (t = w2l) != win->edges[i]; i++) {
      if (t < win->edges[i]) {
        for (j = nr++; j >= i; j--) win->edges[j + 1] = win->edges[j];
        win->edges[i] = (int16_t)t;
        break;
      }
    }
    for (; i <= nr && (t = w2r + 1) != win->edges[i]; i++) {
      if (t < win->edges[i]) {
        for (j = nr++; j >= i; j--) win->edges[j + 1] = win->edges[j];
        win->edges[i] = (int16_t)t;
        break;
      }
    }
  }
  win->nr = (uint8_t)nr;
  uint8_t w1_bits = 0, w2_bits = 0;
  if (w1_ena) {
    for (i = 0; win->edges[i] != w1l; i++) {}
    for (j = i; win->edges[j] != w1r + 1; j++) {}
    w1_bits = (uint8_t)(((1 << (j - i)) - 1) << i);
  }
  if ((winflags & (kWindow1Enabled | kWindow1Inversed)) == (kWindow1Enabled | kWindow1Inversed))
    w1_bits = (uint8_t)~w1_bits;
  if (w2_ena) {
    for (i = 0; win->edges[i] != w2l; i++) {}
    for (j = i; win->edges[j] != w2r + 1; j++) {}
    w2_bits = (uint8_t)(((1 << (j - i)) - 1) << i);
  }
  if ((winflags & (kWindow2Enabled | kWindow2Inversed)) == (kWindow2Enabled | kWindow2Inversed))
    w2_bits = (uint8_t)~w2_bits;
  if ((winflags & (kWindow1Enabled | kWindow2Enabled)) == (kWindow1Enabled | kWindow2Enabled)) {
    switch ((p->wbgobjlog >> (layer * 2)) & 3) {
      case 0: win->bits = w1_bits | w2_bits; break;
      case 1: win->bits = w1_bits & w2_bits; break;
      case 2: win->bits = w1_bits ^ w2_bits; break;
      default: win->bits = (uint8_t)~(w1_bits ^ w2_bits); break;
    }
  } else {
    win->bits = w1_bits | w2_bits;
  }
}

static void win_for(const Ppu *p, int sub, unsigned layer, Win *win) {
  if (IS_SCREEN_WINDOWED(p, sub, layer)) {
    win_calc(p, layer, win);
  } else {
    win->edges[0] = 0;
    win->edges[1] = kW;
    win->nr = 1;
    win->bits = 0;
  }
}

/* A background line as bytes, the same form mm_iso.c gives the terrain in:
 * the CGRAM index within the background's palettes (palette * 16 + index for
 * 4bpp, palette * 4 + index for 2bpp), 0 where clear, and MM_ISO_PRIORITY
 * when the pixel's tile is high priority. */

/* A tilemap layer's line at scrolled row y, screen columns 0-255, the way
 * PpuDrawBackground_4bpp and _2bpp walk the map: two 32-column pages, the
 * second only when the map is wide, and a second row of pages when it is
 * high. One decode per tile, not per pixel. */
static void tilemap_row(const Ppu *p, unsigned layer, bool bpp4, unsigned y, uint8_t out[kW]) {
  const uint16_t *vram = PpuRenderVram(p);
  unsigned sc = PPU_bgTilemapAdr(p, layer) + (((y >> 3) & 0x1f) << 5);
  if ((y & 0x100) && PPU_bgTilemapHigher(p, layer))
    sc += PPU_bgTilemapWider(p, layer) ? 0x800 : 0x400;
  const unsigned wide = PPU_bgTilemapWider(p, layer) ? 0x400 : 0;
  const unsigned base = PPU_bgTileAdr(p, layer), hs = p->hScroll[layer];
  for (int x = 0; x < kW;) {
    const unsigned xs = (unsigned)x + hs;
    const unsigned tile = vram[(sc + (((xs >> 8) & 1) ? wide : 0) + ((xs >> 3) & 0x1f)) & 0x7fff];
    const unsigned row = (tile & 0x8000) ? 7 - (y & 7) : (y & 7);
    const unsigned pri = (tile & 0x2000) ? MM_ISO_PRIORITY : 0;
    uint8_t px[8];
    if (bpp4) {
      const unsigned a = (base + row + (tile & 0x3ff) * 16) & 0x7fff;
      const unsigned lo = vram[a], hi = vram[(a + 8) & 0x7fff];
      const unsigned pal = (tile & 0x1c00) >> 6;
      for (int i = 0; i < 8; i++) {
        const int b = (tile & 0x4000) ? i : 7 - i;
        const unsigned ci = ((lo >> b) & 1) | ((lo >> (b + 8)) & 1) << 1 |
                            ((hi >> b) & 1) << 2 | ((hi >> (b + 8)) & 1) << 3;
        px[i] = (uint8_t)(ci ? (ci + pal) | pri : 0);
      }
    } else {
      const unsigned a = (base + row + (tile & 0x3ff) * 8) & 0x7fff;
      const unsigned bits = vram[a];
      const unsigned pal = (tile & 0x1c00) >> 8;
      for (int i = 0; i < 8; i++) {
        const int b = (tile & 0x4000) ? i : 7 - i;
        const unsigned ci = ((bits >> b) & 1) | ((bits >> (b + 8)) & 1) << 1;
        px[i] = (uint8_t)(ci ? (ci + pal) | pri : 0);
      }
    }
    const int off = (int)(xs & 7);
    int n = 8 - off;
    if (n > kW - x) n = kW - x;
    memcpy(out + x, px + off, (size_t)n);
    x += n;
  }
}

typedef struct {
  const Ppu *p;
  unsigned line;                    /* the PPU's line, row + 1 */
  uint8_t rows[3][kW];              /* BG1, BG2, BG3 on this line */
  /* A replaced shape's own colours on BG1 and BG2 (mm_iso.h), or
   * MM_ISO_GAME_COLOUR; `own` false when no shape is replaced. */
  uint16_t rgb[2][kW];
  bool own;
  uint32_t src[2][kW];              /* BG1's and BG2's sources (MM_ISO_SRC) */
  bool src_ok[2];
} Ctx;

/* PpuDrawBackground_4bpp / _2bpp and their _mosaic forms, from the line's
 * bytes. */
/* `colour`, unless NULL, follows `dst`: the colour of each pixel's winner
 * where a replacement gives it one, MM_ISO_GAME_COLOUR where CGRAM does. */
static void draw_bg(const Ctx *c, uint16_t *dst, uint16_t *colour, int sub, unsigned layer,
                    uint16_t zhi, uint16_t zlo) {
  const Ppu *p = c->p;
  if (!IS_SCREEN_ENABLED(p, sub, layer)) return;
  Win win;
  win_for(p, sub, layer, &win);
  const bool mosaic = PPU_mosaicSize(p) > 1 && PPU_mosaicEnabled(p, layer);
  const uint8_t *row = c->rows[layer];
  const uint16_t *own = colour && layer < 2 ? c->rgb[layer] : NULL;
  const unsigned ci_mask = layer < 2 ? 0x0f : 0x03;
  for (unsigned w = 0; w < win.nr; w++) {
    if (win.bits & (1 << w)) continue;
    const int sx = win.edges[w], ex = win.edges[w + 1];
    if (!mosaic) {
      for (int x = sx; x < ex; x++) {
        const unsigned v = row[x], ci = v & ci_mask;
        if (!ci) continue;
        const uint16_t z = (uint16_t)(((v & MM_ISO_PRIORITY) ? zhi : zlo) + ((v & 0x7f) - ci));
        if (z > dst[x]) {
          dst[x] = (uint16_t)(z + ci);
          if (colour) colour[x] = own ? own[x] : MM_ISO_GAME_COLOUR;
        }
      }
      continue;
    }
    /* Blocks aligned to column 0, each showing its first pixel -- except
     * that a span starting mid-block shows the span's first pixel. Unlike
     * the plain path, the compare leaves the palette out of z. */
    const int size = PPU_mosaicSize(p);
    int x = sx, n = size - (sx - MmNativeMosaicStart(sx));
    do {
      if (n > ex - x) n = ex - x;
      const unsigned v = row[x];
      if (v & ci_mask) {
        const uint16_t z = (v & MM_ISO_PRIORITY) ? zhi : zlo;
        for (int i = 0; i < n; i++)
          if (z > dst[x + i]) {
            dst[x + i] = (uint16_t)(z + (v & 0x7f));
            if (colour) colour[x + i] = own ? own[x] : MM_ISO_GAME_COLOUR;
          }
      }
      x += n;
      n = size;
    } while (x < ex);
  }
}

/* ppu_evaluateSprites at authentic width, into a line of z values. */
/* ... and, unless `src` is NULL, each sprite pixel's picture
 * (MM_NATIVE_OBJ), looked up in `iso`. */
static void eval_sprites(const Ppu *p, int line, uint16_t obj[kW], const MmIso *iso,
                         uint32_t *src) {
  static const uint8_t kSizes[8][2] = {
    {8, 16}, {8, 32}, {8, 64}, {16, 32}, {16, 64}, {32, 64}, {16, 32}, {16, 32}
  };
  for (int i = 0; i < kW; i++) obj[i] = kBackdrop;
  if (src) memset(src, 0, kW * sizeof *src);
  if (PPU_forcedBlank(p)) return;
  const bool limits = !(p->renderFlags & kPpuRenderFlags_NoSpriteLimits);
  uint8_t index = PPU_objPriority(p) ? (p->oamaddl & 0xfe) : 0;
  int found = 0, tiles = 0;
  uint8_t list[128];
  for (int i = 0; i < 128; i++) {
    const uint8_t y = (uint8_t)(p->oam[index] >> 8);
    const uint8_t row = (uint8_t)(line - y);
    const int size = kSizes[PPU_objSize(p)][(p->highOam[index >> 3] >> ((index & 7) + 1)) & 1];
    const int height = PPU_objInterlace(p) ? size / 2 : size;
    if (row < height) {
      int x = (p->oam[index] & 0xff) | ((p->highOam[index >> 3] >> (index & 7)) & 1) << 8;
      if (x >= 256) x -= 512;
      if (x + size > 0) {
        if (++found > 32 && limits) { found = 32; break; }
        list[found - 1] = index;
      }
    }
    index = (uint8_t)(index + 2);
  }
  /* Accepted forward, fetched backward: lower OAM indices are drawn later
   * and win, and the 34-sliver limit cuts from the back. */
  for (int i = found; i > 0; i--) {
    index = list[i - 1];
    uint8_t row = (uint8_t)(line - (p->oam[index] >> 8));    /* 8-bit, as there */
    const int size = kSizes[PPU_objSize(p)][(p->highOam[index >> 3] >> ((index & 7) + 1)) & 1];
    int x = (p->oam[index] & 0xff) | ((p->highOam[index >> 3] >> (index & 7)) & 1) << 8;
    if (x >= 256) x -= 512;
    if (PPU_objInterlace(p)) row = (uint8_t)(row * 2 + (p->evenFrame ? 0 : 1));
    const unsigned oam1 = p->oam[index + 1];
    const unsigned adr = (oam1 & 0x100) ? PPU_objTileAdr2(p) : PPU_objTileAdr1(p);
    if (oam1 & 0x8000) row = (uint8_t)(size - 1 - row);
    const unsigned palette = 0x80 + 16 * ((oam1 & 0xe00) >> 9);
    const unsigned prio = SPRITE_PRIO_TO_PRIO((oam1 & 0x3000) >> 12, (oam1 & 0x800) == 0);
    const uint16_t z = (uint16_t)(palette + (prio << 8));
    const int slot = src && iso ? MmIsoSpriteFind(iso, oam1 & 0xfff, size) : -1;
    for (int col = 0; col < size; col += 8) {
      if (col + x <= -8 || col + x >= 256) continue;
      if (++tiles > 34 && limits) break;
      const int used = (oam1 & 0x4000) ? size - 1 - col : col;
      const unsigned tile = ((((oam1 & 0xff) >> 4) + (row >> 3)) << 4) |
                            (((oam1 & 0xf) + (used >> 3)) & 0xf);
      const uint16_t *vram = PpuRenderVram(p);
      const unsigned a = (adr + tile * 16 + (row & 7)) & 0x7fff;
      const uint32_t plane = vram[a] | (uint32_t)vram[(a + 8) & 0x7fff] << 16;
      for (int px = 0; px < 8; px++) {
        const int sx = col + x + px;
        if (sx < 0 || sx >= kW) continue;
        const int shift = (oam1 & 0x4000) ? px : 7 - px;
        const uint32_t bits = plane >> shift;
        const unsigned pixel = (bits & 1) | ((bits >> 7) & 2) | ((bits >> 14) & 4) | ((bits >> 21) & 8);
        if (!pixel) continue;
        if (src) {
          const int pic_x = (oam1 & 0x4000) ? size - 1 - (col + px) : col + px;
          src[sx] = slot < 0 ? MM_NATIVE_OBJ_UNKNOWN
                             : MM_NATIVE_OBJ(slot, pic_x, row, oam1 & 0x4000, oam1 & 0x8000,
                                             obj[sx] != kBackdrop);
        }
        obj[sx] = (uint16_t)(z + pixel);
      }
    }
    if (tiles > 34 && limits) break;
  }
}

/* PpuDrawBackgrounds, Mode 1: the sprites copied in first, then BG1, BG2
 * and BG3 against them. */
/* PpuDrawBackground_mode7: BG1 as an affine plane, written over the backdrop
 * without a compare (it is the first thing drawn on a Mode 7 line). The
 * 13-bit scroll and centre are sign-extended, each product of the start
 * position loses its low six bits, a line outside the plane shows nothing or
 * tile 0 (`char_fill`), and mosaic steps the position a block at a time. */
static void draw_mode7(const Ctx *c, uint16_t *dst, int sub) {
  const Ppu *p = c->p;
  if (!IS_SCREEN_ENABLED(p, sub, 0)) return;
  Win win;
  win_for(p, sub, 0, &win);
  const uint16_t z = 0x5000;
  const int hscroll = ((int16_t)(p->m7matrix[6] << 3)) >> 3;
  const int vscroll = ((int16_t)(p->m7matrix[7] << 3)) >> 3;
  const int xcenter = ((int16_t)(p->m7matrix[4] << 3)) >> 3;
  const int ycenter = ((int16_t)(p->m7matrix[5] << 3)) >> 3;
  int clipped_h = hscroll - xcenter, clipped_v = vscroll - ycenter;
  clipped_h = (clipped_h & 0x2000) ? (clipped_h | ~1023) : (clipped_h & 1023);
  clipped_v = (clipped_v & 0x2000) ? (clipped_v | ~1023) : (clipped_v & 1023);
  const bool mosaic = PPU_mosaicEnabled(p, 0) != 0;
  const unsigned y = mosaic ? (unsigned)MmNativeMosaicStart((int)c->line) : c->line;
  const uint32_t ry = PPU_m7yFlip(p) ? 255 - y : y;
  const uint32_t start_x = (uint32_t)((p->m7matrix[0] * clipped_h & ~63) +
                                      (p->m7matrix[1] * (int)ry & ~63) +
                                      (p->m7matrix[1] * clipped_v & ~63) + (xcenter << 8));
  const uint32_t start_y = (uint32_t)((p->m7matrix[2] * clipped_h & ~63) +
                                      (p->m7matrix[3] * (int)ry & ~63) +
                                      (p->m7matrix[3] * clipped_v & ~63) + (ycenter << 8));
  const uint16_t *vram = PpuRenderVram(p);
  const uint32_t outside = PPU_m7largeField(p) ? 0x3ffff : 0xffffffffu;
  const bool char_fill = PPU_m7charFill(p) != 0;
  for (unsigned w = 0; w < win.nr; w++) {
    if (win.bits & (1 << w)) continue;
    int x = win.edges[w];
    const int ex = win.edges[w + 1];
    const uint32_t rx = PPU_m7xFlip(p) ? 255u - (uint32_t)x : (uint32_t)x;
    uint32_t xpos = start_x + (uint32_t)(p->m7matrix[0] * (int)rx);
    uint32_t ypos = start_y + (uint32_t)(p->m7matrix[2] * (int)rx);
    const uint32_t dx = PPU_m7xFlip(p) ? (uint32_t)-p->m7matrix[0] : (uint32_t)p->m7matrix[0];
    const uint32_t dy = PPU_m7xFlip(p) ? (uint32_t)-p->m7matrix[2] : (uint32_t)p->m7matrix[2];
    int n = mosaic ? PPU_mosaicSize(p) - (x - MmNativeMosaicStart(x)) : 1;
    do {
      if (n > ex - x) n = ex - x;
      unsigned tile;
      bool draw = true;
      if ((xpos | ypos) > outside) {
        tile = 0;
        draw = char_fill;
      } else {
        tile = vram[(ypos >> 11 & 0x7f) * 128 + (xpos >> 11 & 0x7f)] & 0xff;
      }
      if (draw) {
        const unsigned pixel = vram[tile * 64 + (ypos >> 8 & 7) * 8 + (xpos >> 8 & 7)] >> 8;
        if (pixel)
          for (int i = 0; i < n; i++) dst[x + i] = (uint16_t)(pixel + z);
      }
      xpos += dx * (uint32_t)n;
      ypos += dy * (uint32_t)n;
      x += n;
      n = mosaic ? PPU_mosaicSize(p) : 1;
    } while (x < ex);
  }
}

/* PpuDrawSprites with clear_backdrop false, as Mode 7 merges them: a sprite
 * pixel stands where its z beats what is there. */
static void merge_sprites(const Ppu *p, const uint16_t obj[kW], uint16_t *dst, int sub) {
  if (!IS_SCREEN_ENABLED(p, sub, 4)) return;
  Win win;
  win_for(p, sub, 4, &win);
  for (unsigned w = 0; w < win.nr; w++) {
    if (win.bits & (1 << w)) continue;
    for (int x = win.edges[w]; x < win.edges[w + 1]; x++)
      if (obj[x] > dst[x]) dst[x] = obj[x];
  }
}

static void draw_screen(const Ctx *c, const uint16_t obj[kW], uint16_t *dst,
                        uint16_t *colour, int sub) {
  const Ppu *p = c->p;
  if (PPU_mode(p) == 7) {
    draw_mode7(c, dst, sub);
    merge_sprites(p, obj, dst, sub);
    return;
  }
  if (IS_SCREEN_ENABLED(p, sub, 4)) {
    Win win;
    win_for(p, sub, 4, &win);
    for (unsigned w = 0; w < win.nr; w++)
      if (!(win.bits & (1 << w)))
        memcpy(dst + win.edges[w], obj + win.edges[w],
               (size_t)(win.edges[w + 1] - win.edges[w]) * sizeof *dst);
  }
  draw_bg(c, dst, colour, sub, 0, 0xc000, 0x8000);
  draw_bg(c, dst, colour, sub, 1, 0xb100, 0x7100);
  draw_bg(c, dst, colour, sub, 2, PPU_bg3priority(p) ? 0xf200 : 0x3200, 0x1200);
}

/* The line's notes for the picture above the original resolution
 * (MmNativeNote). Each terrain layer's shape pixel wherever the layer can
 * show on the main screen -- enabled there and outside its window -- and the
 * main screen as it is without BG1 and BG2: the sprites and BG3 over the
 * backdrop. The sub screen counts only where it was drawn; anywhere else it
 * is its backdrop. */
static void note_line(const Ctx *c, const MmNativeTerrain *terrain, const uint16_t obj[kW],
                      const uint32_t obj_src[kW], const uint16_t sub_buf[kW],
                      const uint16_t *scol, const Win *cwin) {
  const Ppu *p = c->p;
  uint16_t rest[kW];
  bool sprite_shows[kW];
  for (int i = 0; i < kW; i++) rest[i] = kBackdrop;
  memset(sprite_shows, 0, sizeof sprite_shows);
  if (IS_SCREEN_ENABLED(p, 0, 4)) {
    Win win;
    win_for(p, 0, 4, &win);
    for (unsigned w = 0; w < win.nr; w++)
      if (!(win.bits & (1 << w)))
        memset(sprite_shows + win.edges[w], 1, (size_t)(win.edges[w + 1] - win.edges[w]));
  }
  draw_bg(c, rest, NULL, 0, 2, PPU_bg3priority(p) ? 0xf200 : 0x3200, 0x1200);
  bool shows[2][kW];
  for (unsigned layer = 0; layer < 2; layer++) {
    memset(shows[layer], 0, sizeof shows[layer]);
    if (!IS_SCREEN_ENABLED(p, 0, layer)) continue;
    Win win;
    win_for(p, 0, layer, &win);
    for (unsigned w = 0; w < win.nr; w++)
      if (!(win.bits & (1 << w)))
        memset(shows[layer] + win.edges[w], 1, (size_t)(win.edges[w + 1] - win.edges[w]));
  }
  const bool sub_drawn = PPU_preventMathMode(p) != 3 && PPU_addSubscreen(p) &&
                         PPU_mathEnabled(p);
  for (unsigned w = 0; w < cwin->nr; w++) {
    const bool win = (cwin->bits >> w) & 1;
    for (int i = cwin->edges[w]; i < cwin->edges[w + 1]; i++) {
      MmNativeNote *n = &terrain->notes[i];
      for (int layer = 0; layer < 2; layer++)
        n->src[layer] = !shows[layer][i]     ? 0
                        : c->src_ok[layer] ? c->src[layer][i]
                                           : MM_ISO_SRC_UNKNOWN;
      const uint16_t sb = sub_drawn ? sub_buf[i] : kBackdrop;
      const bool sub_opaque = (sb & 0xff) != 0;
      const unsigned sub_colour =
          !sub_opaque ? 0
          : scol && scol[i] != MM_ISO_GAME_COLOUR ? scol[i]
                                                  : p->cgram[sb & 0xff] & 0x7fff;
      n->path = MM_NATIVE_PATH(sub_colour, sub_opaque ? (sb >> 8) & 0xf : 5, 0, win);
      const bool sprite = sprite_shows[i] && obj[i] != kBackdrop;
      n->sprite = sprite ? obj[i] : 0;
      n->obj = sprite ? obj_src[i] : 0;
      n->rest = rest[i];
      n->frame = terrain->frame;
    }
  }
}

bool MmNativeDraws(const Ppu *p) {
  /* A forced-blank line is black in any mode, as PpuDrawWholeLine draws it. */
  return PPU_forcedBlank(p) || (PPU_mode(p) == 1 && !(p->bgmode & 0x70)) ||
         PPU_mode(p) == 7;
}

bool MmNativeLine(const Ppu *p, const uint8_t *ram, const MmNativeTerrain *terrain,
                  int row, uint32_t out[256], uint16_t obj_out[256]) {
  if (!MmNativeDraws(p)) return false;
  if (PPU_forcedBlank(p)) {
    memset(out, 0, kW * sizeof *out);
    if (obj_out)
      for (int i = 0; i < kW; i++) obj_out[i] = kBackdrop;
    return true;
  }
  Ctx c;
  c.p = p;
  c.line = (unsigned)row + 1;
  c.own = PPU_mode(p) == 1 && terrain && terrain->iso && terrain->iso->replaced;
  c.src_ok[0] = c.src_ok[1] = false;
  /* Each background's line once, for the main and the sub screen alike.
   * (Mode 7 samples its plane as it draws.) */
  for (unsigned layer = 0; layer < 3 && PPU_mode(p) == 1; layer++) {
    if (!IS_SCREEN_ENABLED(p, 0, layer) && !IS_SCREEN_ENABLED(p, 1, layer)) continue;
    const bool mosaic = PPU_mosaicSize(p) > 1 && PPU_mosaicEnabled(p, layer);
    if (layer < 2 && terrain && terrain->iso) {
      const int my = mosaic ? MmNativeMosaicStart((int)c.line) - 1 : row;
      /* Under mosaic a pixel shows its block's first, and the sources are
       * not followed there: those lines go without. */
      c.src_ok[layer] = terrain->notes && !mosaic;
      MmIsoRowCells(terrain->iso, p, ram, terrain->ids, NULL, (int)layer, terrain->cam_y + my,
                    terrain->cam_x, kW, c.rows[layer], c.own ? c.rgb[layer] : NULL, NULL,
                    c.src_ok[layer] ? c.src[layer] : NULL);
    } else {
      const unsigned y = (mosaic ? (unsigned)MmNativeMosaicStart((int)c.line) : c.line) +
                         p->vScroll[layer];
      tilemap_row(p, layer, layer < 2, y, c.rows[layer]);
    }
  }
  uint16_t obj[kW], main_buf[kW], sub_buf[kW];
  uint16_t main_col[kW], sub_col[kW];
  uint16_t *const mcol = c.own ? main_col : NULL, *const scol = c.own ? sub_col : NULL;
  uint32_t obj_src[kW];
  const bool noting = terrain && terrain->notes;
  eval_sprites(p, row, obj, noting ? terrain->iso : NULL, noting ? obj_src : NULL);
  if (obj_out) memcpy(obj_out, obj, sizeof obj);
  for (int i = 0; i < kW; i++) main_buf[i] = kBackdrop;
  if (mcol)
    for (int i = 0; i < kW; i++) main_col[i] = sub_col[i] = MM_ISO_GAME_COLOUR;
  draw_screen(&c, obj, main_buf, mcol, 0);
  bool rendered_sub = false;
  if (PPU_preventMathMode(p) != 3 && PPU_addSubscreen(p) && PPU_mathEnabled(p)) {
    for (int i = 0; i < kW; i++) sub_buf[i] = kBackdrop;
    if (p->screenEnabled[1] != 0) {
      draw_screen(&c, obj, sub_buf, scol, 1);
      rendered_sub = true;
    }
  }
  /* PpuDrawWholeLine's composition, region by region of the colour window. */
  Win cwin;
  win_calc(p, 5, &cwin);
  static const uint8_t kCwBitsMod[8] = {0x00, 0xff, 0xff, 0x00, 0xff, 0x00, 0xff, 0x00};
  const uint8_t *const bright = MmNativeBright(p);
  uint32_t cw = ((cwin.bits & kCwBitsMod[PPU_clipMode(p)]) ^ kCwBitsMod[PPU_clipMode(p) + 4]) |
                ((cwin.bits & kCwBitsMod[PPU_preventMathMode(p)]) ^
                 kCwBitsMod[PPU_preventMathMode(p) + 4]) << 8;
  for (unsigned w = 0; w < cwin.nr; w++, cw >>= 1) {
    const int left = cwin.edges[w], right = cwin.edges[w + 1];
    const uint32_t clip = (cw & 1) ? 0x1f : 0;
    uint32_t math = PPU_mathEnabled(p) & ((cw & 0x100) ? 0xffffffffu : 0);
    const uint32_t fixed = p->fixedColor;
    if (math == 0 || (fixed == 0 && !PPU_halfColor(p) && !rendered_sub)) {
      for (int i = left; i < right; i++) {
        const uint32_t color = mcol && mcol[i] != MM_ISO_GAME_COLOUR ? mcol[i]
                                                                     : p->cgram[main_buf[i] & 0xff];
        out[i] = (uint32_t)bright[color & clip] << 16 |
                 (uint32_t)bright[(color >> 5) & clip] << 8 | bright[(color >> 10) & clip];
      }
      continue;
    }
    const uint8_t *half = PPU_halfColor(p) ? MmNativeBrightHalf(p) : bright;
    math |= (uint32_t)PPU_addSubscreen(p) << 8 | (uint32_t)PPU_subtractColor(p) << 9;
    for (int i = left; i < right; i++) {
      const uint16_t pixel = main_buf[i];
      const unsigned layer = (pixel >> 8) & 0xf;
      const uint32_t color = mcol && mcol[i] != MM_ISO_GAME_COLOUR ? mcol[i]
                                                                   : p->cgram[pixel & 0xff];
      uint32_t r = color & clip, g = (color >> 5) & clip, b = (color >> 10) & clip;
      const uint8_t *map = bright;
      if (math & (1u << layer)) {
        uint32_t color2;
        if (math & 0x100) {
          if ((sub_buf[i] & 0xff) != 0) {
            color2 = scol && scol[i] != MM_ISO_GAME_COLOUR ? scol[i]
                                                           : p->cgram[sub_buf[i] & 0xff];
            map = half;
          } else {
            color2 = fixed;            /* the sub screen's backdrop: not halved */
          }
        } else {
          color2 = fixed;
          map = half;
        }
        const uint32_t r2 = color2 & 0x1f, g2 = (color2 >> 5) & 0x1f, b2 = (color2 >> 10) & 0x1f;
        if (math & 0x200) {
          r = r >= r2 ? r - r2 : 0;
          g = g >= g2 ? g - g2 : 0;
          b = b >= b2 ? b - b2 : 0;
        } else {
          r += r2;
          g += g2;
          b += b2;
        }
      }
      out[i] = map[b] | (uint32_t)map[g] << 8 | (uint32_t)map[r] << 16;
    }
  }
  if (noting) note_line(&c, terrain, obj, obj_src, sub_buf, scol, &cwin);
  return true;
}
