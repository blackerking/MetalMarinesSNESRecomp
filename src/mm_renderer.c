/* See mm_renderer.h.
 *
 * The pixel helpers (colour through the live brightness table, a 4bpp tile
 * sample from live VRAM) follow Urban Recomp's sc_renderer.c (MIT, Matthew
 * Stanley and blackerking). The terrain model is Metal Marines' own.
 */
#include "mm_renderer.h"
#include "mm_iso.h"
#include "mm_native.h"
#include "snes/ppu.h"
#include "snes/mode7_hd.h"
#include "mm_objects.h"
#include "mm_pool.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* The rows are drawn on several threads (mm_pool.c, `run_cols` below), each
 * taking pieces of a row's columns. Everything the per-pixel path remembers
 * between pixels -- the decode caches, the island it is reading, what the
 * last word was built from -- is therefore the thread's own. */
#if defined(_MSC_VER)
#define MM_TLS __declspec(thread)
#else
#define MM_TLS _Thread_local
#endif

/* WRAM offsets into g_ram, which starts at $7E:0000. */
enum {
  kIsoBuffer = 0x18000,   /* $7F:8000: 256 x 128 tile-shape ids */
  kTerrainMap = 0x7000,   /* $7E:7000: 32 x 64 cells, a word each */
  kShapes    = 0x10000,   /* $7F:0000: 216 bytes per shape */
  kShapeBytes = 216,      /* 9 rows x 12 tilemap words */
  kShapeRow  = 24,
  kModeBattle = 0x07,     /* dp $80 on the battlefield */
  kModeAttackOnEnemy = 0x0B,  /* the attack animations: same iso terrain, */
  kModeAttackOnPlayer = 0x0D, /* no HUD beyond a line of text */
  kModeDeploy = 0x06,         /* deploying the bases: battlefield HUD, empty field */
  kModeAttackDim = 0x0E,      /* the attack screen dimming out ... */
  kModeAttackOut = 0x0F,      /* ... and its last frame */
  kModeToMap = 0x08,          /* the battlefield fading to the attack map */
  kModeAttackOver = 0x0C,     /* the attack screen fading when the shot ends */
  kModeAttackMap = 0x09,      /* attack planning: the island as a grid map */
  kModeInfoMap = 0x16,        /* unit info over the same map */
  kModeIcbmLaunch = 0x12,     /* the ICBM leaving its silo: the same iso
                               * terrain, no HUD, the camera climbing */
  kModeIcbmFade = 0x13,       /* ... and the same picture fading out. The
                               * margins went black the frame this mode
                               * arrived while the view kept fading for
                               * another sixteen -- seen in play as
                               * the widescreen going black too early. */
};

static unsigned u16(const uint8_t *d, size_t o) { return d[o] | (unsigned)d[o + 1] << 8; }

/* ── the terrain model ─────────────────────────────────────────────────────
 *
 * IsoTile_OrColumn ($02:8688), read as a function of position instead of as a
 * column builder. A shape id at iso (xi, yi) -- bit 7 selects BG2 -- is a
 * 12 x 9 block of tilemap words whose top-left lands at tile
 * (6*xi - 6, 3*yi - 6). Blocks are spaced 6 across and 3 down, so they
 * overlap, and the game ORs them together: that OR is what lets a shape's
 * empty words show the shapes behind it. Any tile is therefore covered by at
 * most two blocks across and three down.
 *
 * Checked against the VRAM ring on save state 5: 896 of 896 visible tiles on
 * each of BG1 and BG2. */
/* Which ids MmTerrainWord reads: the game's live buffer, or the whole island
 * the canvas remembers. `margin_pixel` points this at the memory for the one
 * call it makes and puts it back afterwards, because the memory must not
 * reach the view: the model check compares the reconstruction against the
 * game's own picture there, and terrain the game is not drawing would read
 * as the model having come apart. */
static MM_TLS const uint8_t *s_iso;
/* ... and whether the view's own pixels may be drawn from it too. */
static MM_TLS bool s_iso_any;
/* Whether the word just built came only from cells the canvas filled in --
 * cells the game's own buffer has nothing at. Ground the game renders itself
 * stays sharp wherever it is, which is what the blur must not take, even
 * after scrolling moves the fight's own ground out of the window. A tile
 * that any live cell contributes to counts as the game's, so the sharp side
 * wins the boundary. */
static MM_TLS bool s_word_filled;
/* ... and, when set, which tiles count as the game's at all: only those its
 * own window has shown on this screen (`MmRenderer.tile_seen`). The game's
 * buffer holds a ring of about 512 pixels around the 256 it shows, and the
 * rest of that ring is ground the player never saw in the original: left
 * sharp, it came out as patches of map without the blur. Kept by tile rather
 * than by cell, so the line between the two follows the window -- a cell
 * only a corner of which the window showed would otherwise stand sharp in
 * the margin with the rest of its diamond. */
static MM_TLS const uint8_t *s_seen;

/* The sprites of the view's line being drawn, z values as the PPU keeps them
 * (low byte 0 where none): the PPU's own objBuffer, or the native renderer's
 * line when it drew the view instead. Set on the drawing thread before the
 * row's columns are handed out, read by all of them. */
static const uint16_t *s_obj_line;

static bool tile_seen(const uint8_t *seen, int col, int row) {
  if (col < 0 || row < 0 || col >= MM_SEEN_COLS || row >= MM_SEEN_ROWS)
    return false;
  const size_t bit = (size_t)row * MM_SEEN_COLS + (size_t)col;
  return (seen[bit >> 3] >> (bit & 7)) & 1;
}

uint16_t MmTerrainWord(const uint8_t *ram, int layer, int col, int row) {
  const uint8_t *iso = s_iso ? s_iso : ram + kIsoBuffer;
  const uint8_t *live = ram + kIsoBuffer;
  s_word_filled = false;
  if (col < -12 || row < -12) return 0;
  const int cx = col >= 0 ? col / 6 : -1, ry = row >= 0 ? row / 3 : -1;
  unsigned word = 0;
  bool any = false, live_seen = false;
  for (int xi = cx; xi <= cx + 1; xi++) {
    if (xi < 0 || xi >= 256) continue;
    const int dc = col - (6 * xi - 6);
    if (dc < 0 || dc >= 12) continue;
    for (int yi = ry; yi <= ry + 2; yi++) {
      if (yi < 0 || yi >= 128) continue;
      const int dr = row - (3 * yi - 6);
      if (dr < 0 || dr >= 9) continue;
      unsigned id = iso[yi * 256 + xi];
      if ((int)(id >> 7) != layer) continue;
      id &= 0x7f;
      if (!id) continue;
      const unsigned part = u16(ram, kShapes + id * kShapeBytes + dr * kShapeRow + dc * 2);
      any = true;
      /* A live cell makes the tile the game's only where its shape puts
       * something into it. A cell's shape is a diamond in a 12 x 9 box, and
       * counting the whole box handed every tile of the box's empty corners
       * to the game as well: along the edge of an attack's ground the filled
       * water came out sharp in a sawtooth of big teeth, seen in play as the
       * unreachable fields not being blurred cleanly. */
      if (part && (live[yi * 256 + xi] & 0x7f)) live_seen = true;
      word |= part;
    }
  }
  s_word_filled = any && !live_seen;
  return (uint16_t)word;
}

/* ── pixels ──────────────────────────────────────────────────────────────── */

/* Same convention as the PPUs own output: 0x00RRGGBB, alpha byte zero. */
static uint32_t color(const Ppu *p, unsigned index) {
  if (PPU_forcedBlank(p)) return 0;
  unsigned c = p->cgram[index & 255];
  const uint8_t *bright = MmNativeBright(p);
  return (uint32_t)bright[c & 31] << 16 | (uint32_t)bright[(c >> 5) & 31] << 8 |
         bright[(c >> 10) & 31];
}

/* Colour index 0 is transparent; otherwise palette * 16 + index. */
static unsigned tile_pixel4(const Ppu *p, unsigned word, unsigned base, int x, int y) {
  int row = (word & 0x8000) ? 7 - (y & 7) : (y & 7);
  int bit = (word & 0x4000) ? (x & 7) : 7 - (x & 7);
  base += (word & 1023) * 16 + row;
  unsigned ci = 0;
  for (int plane = 0; plane < 4; plane += 2) {
    unsigned bits = p->vram[(base + plane * 4) & 0x7fff];
    ci |= ((bits >> bit) & 1) << plane;
    ci |= ((bits >> (bit + 8)) & 1) << (plane + 1);
  }
  return ci ? ci + ((word >> 10) & 7) * 16 : 0;
}

/* A whole tile row at once: the two bitplane words a 4bpp tile row needs are
 * the same for all eight of its pixels, and `tile_pixel4` was re-reading them
 * -- sixteen VRAM reads and sixteen address computations where two and one
 * do. The word cache fills its eight indices through this. */
static void tile_row4(const Ppu *p, unsigned word, unsigned base, int y,
                      uint8_t out[8]) {
  const int row = (word & 0x8000) ? 7 - (y & 7) : (y & 7);
  const unsigned at = base + (word & 1023) * 16 + row;
  const unsigned lo = p->vram[at & 0x7fff], hi = p->vram[(at + 8) & 0x7fff];
  const unsigned pal = ((word >> 10) & 7) * 16;
  for (int x = 0; x < 8; x++) {
    const int bit = (word & 0x4000) ? x : 7 - x;
    unsigned ci = ((lo >> bit) & 1) | ((lo >> (bit + 8)) & 1) << 1 |
                  ((hi >> bit) & 1) << 2 | ((hi >> (bit + 8)) & 1) << 3;
    out[x] = (uint8_t)(ci ? ci + pal : 0);
  }
}

/* Mode 1 main screen, BG1 and BG2 only -- the terrain. Front to back the
 * order is BG1 high, BG2 high, BG1 low, BG2 low, then the backdrop. BG3 is
 * the HUD and is never extended, and the game culls its own sprites at the
 * native edge, so nothing else reaches a margin. */
/* A tilemap word covers eight pixels of a row, and a canvas row asks for them
 * left to right, so one remembered word per layer saves seven of every eight
 * model lookups. Reset per frame: the buffer can change between frames. */
/* One tilemap word per layer, and the eight colour indices it decodes to on
 * the tile row being drawn.
 *
 * The word alone already saved seven of every eight model lookups. The decode
 * repeated for all eight, though -- two VRAM reads and the bit shuffling, per
 * pixel -- and the margins are 428 pixels a row at 32:9. Keeping the row's
 * eight indices makes a hit one array read. The key has to carry the tile row
 * (`sub`) as well as the tilemap cell: a canvas row moves `wy` by one, and
 * `row = wy >> 3` only changes every eighth of them. */
typedef struct {
  int col, row, sub;
  unsigned base;
  const uint8_t *iso;       /* which ids the word was built from */
  uint16_t word;
  uint8_t filled;           /* ... and whether all of them were filled in */
  uint8_t ci[8];            /* the tile row's indices -- from the shapes, with
                             * the priority bit (mm_iso.h), when they draw */
  uint16_t rgb[8];          /* ... and a replacement's own colours */
  uint32_t src[8];          /* ... and where each came from (MM_ISO_SRC) */
} WordCache;
static MM_TLS WordCache s_word_cache[2];

/* 64 pixels of a layer's row as mm_iso draws them. A margin row is walked
 * left to right, and one call for 64 pixels costs about what one for a single
 * tile does: the shapes around it are looked up either way. */
typedef struct {
  int x0, wy;
  unsigned base;
  const uint8_t *iso;
  uint8_t px[64];
  uint16_t rgb[64];
  uint8_t tiles[8];         /* MmIsoRowCells' word on each of its tiles */
  uint32_t src[64];
} RepCache;
static MM_TLS RepCache s_shape_cache[2];

static void word_cache_reset(void) {
  for (int i = 0; i < 2; i++) {
    s_word_cache[i].col = s_word_cache[i].row = -0x7fffffff;
    s_word_cache[i].sub = -1;
    s_word_cache[i].iso = NULL;
    s_shape_cache[i].wy = -0x7fffffff;
  }
}

/* Mosaic, the PPU's way: vertically by the frame's blocks (MmNativeMosaicStart),
 * a line rounded down to the start of its block; horizontally in blocks aligned
 * to screen column 0, each showing the block's first column. Beyond the original
 * view the same alignment simply continues, so the margins pixelate in step with
 * the picture -- during the fade from attack planning back to the battlefield
 * they did not. */
static int mosaic_floor(int v, int size) {
  return v >= 0 ? v - v % size : -((-v + size - 1) / size) * size;
}

/* The PPU's colour windows, as Urban Recomp's sc_renderer.c evaluates them
 * (MIT): layer 5 is the colour window that clip and prevent-math consult. */
static bool window_contains(const Ppu *p, int layer, int x) {
  unsigned flags = (p->windowsel >> (layer * 4)) & 15;
  bool a = (x >= p->window1left && x <= p->window1right) != ((flags & 1) != 0);
  bool b = (x >= p->window2left && x <= p->window2right) != ((flags & 4) != 0);
  if (!(flags & 2)) return (flags & 8) ? b : false;
  if (!(flags & 8)) return a;
  switch ((p->wbgobjlog >> (layer * 2)) & 3) {
  case 0: return a || b;
  case 1: return a && b;
  case 2: return a != b;
  default: return a == b;
  }
}

/* Main-screen colour `main` from `layer` (5 = backdrop), with colour math
 * against the sub-screen colour `sub` from `sublayer` (5 = its backdrop, which
 * is the fixed colour). Also after sc_renderer.c's composite_color. */
/* Set by terrain_pixel: whether the pixel it just returned came from ground
 * the canvas filled in rather than from the game's own buffer. */
static MM_TLS bool s_terrain_filled;

/* The colour math, memoised for the frame.
 *
 * Everything it depends on is the frame's PPU state plus (main, layer, sub,
 * sublayer) and whether x is inside the colour window -- and the margins ask
 * for the same few combinations tens of thousands of times a frame, since
 * terrain is a handful of palette entries. Direct-mapped, key stored, reset
 * with the other caches when the frame starts. */
typedef struct { uint32_t key, val; } CompCache;
enum { kCompCache = 4096 };
static MM_TLS CompCache s_comp_cache[kCompCache];
static void comp_cache_reset(void) {
  for (int i = 0; i < kCompCache; i++) s_comp_cache[i].key = 0xffffffffu;
}

static uint32_t composite_uncached(const Ppu *p, unsigned main, int layer,
                                   unsigned sub, int sublayer, bool win);

/* The colour window at columns 0 and 255, where every margin pixel's x is
 * clamped to -- taken once a line by MmRendererLine, since the registers
 * cannot change while it runs, instead of once a pixel. */
static bool s_win_left, s_win_right;

static bool colour_window(const Ppu *p, int x) {
  return x <= 0 ? s_win_left : x >= 255 ? s_win_right : window_contains(p, 5, x);
}

static uint32_t composite(const Ppu *p, unsigned main, int layer,
                          unsigned sub, int sublayer, int x) {
  if (PPU_forcedBlank(p)) return 0;
  const bool win = colour_window(p, x);
  const uint32_t key = (main & 255) | (uint32_t)(layer & 7) << 8 |
                       (sub & 255) << 11 | (uint32_t)(sublayer & 7) << 19 |
                       (uint32_t)win << 22;
  CompCache *c = &s_comp_cache[key & (kCompCache - 1)];
  if (c->key == key) return c->val;
  const uint32_t v = composite_uncached(p, main, layer, sub, sublayer, win);
  c->key = key;
  c->val = v;
  return v;
}

/* The same from the two screens' colours rather than their CGRAM indices:
 * what a replacement shape's own colours go through. */
static uint32_t composite_colours(const Ppu *p, unsigned c, int layer,
                                  unsigned sub_colour, int sublayer, bool win) {
  const unsigned clip = PPU_clipMode(p), prevent = PPU_preventMathMode(p);
  if (clip == 3 || (clip == 2 && win) || (clip == 1 && !win)) c = 0;
  const bool math = (PPU_mathEnabled(p) & (1 << layer)) &&
                    !(prevent == 3 || (prevent == 2 && win) || (prevent == 1 && !win));
  const unsigned second = PPU_addSubscreen(p) && sublayer != 5 ? sub_colour
                                                                : p->fixedColor;
  uint32_t result = 0;
  const uint8_t *bright = MmNativeBright(p);
  for (int channel = 0; channel < 3; ++channel) {
    int value = (c >> (channel * 5)) & 31;
    if (math) {
      const int operand = (second >> (channel * 5)) & 31;
      value += PPU_subtractColor(p) ? -operand : operand;
      if (PPU_halfColor(p) && (sublayer != 5 || !PPU_addSubscreen(p))) value >>= 1;
      if (value < 0) value = 0;
      if (value > 31) value = 31;
    }
    result |= (uint32_t)bright[value] << (16 - channel * 8);
  }
  return result;
}

static uint32_t composite_uncached(const Ppu *p, unsigned main, int layer,
                                   unsigned sub, int sublayer, bool win) {
  return composite_colours(p, p->cgram[main & 255], layer, p->cgram[sub & 255],
                           sublayer, win);
}

/* The terrain's shapes, prepared this frame (mm_iso.h), when the native
 * renderer draws the view: the terrain's pixels come from them, in the view
 * and in the margins. NULL under the PPU, where the word model draws them --
 * the reference the native canvas is compared against. `s_iso_rep` is the
 * same when one of them is replaced this frame, NULL otherwise. Both are set
 * on the drawing thread before a row is handed out. */
static const MmIso *s_iso_shapes;
static const MmIso *s_iso_rep;

/* (sx, sy) is a screen position relative to the original view's top left;
 * the camera turns it into a world position once mosaic has had its say.
 *
 * Main and sub screen are composed separately and then through colour math,
 * because the game uses both: on the plain battlefield BG1 and BG2 are both
 * on the main screen, but grid mode and the attack animations put BG2 on the
 * sub screen and ADD it to BG1 and the backdrop (cgwsel $02, cgadsub $21).
 * Drawing the main screen alone leaves every BG1 gap black: shadows
 * everywhere in the widescreen area. */
/* The sub screen's layer and colour, and the main screen's best pixel that
 * is not terrain, as the native line's z-buffer would hold it: what a
 * terrain pixel is composed with besides the terrain (MmNativeNote). */
typedef struct {
  int sub_layer;
  unsigned sub_colour;
  uint16_t sprite, rest;      /* the main screen's sprite pixel (0 none), and
                               * what is under the sprite: the backdrop */
} TerrainPath;

static uint32_t terrain_compose(const Ppu *p, const unsigned ci[2], const int rank[2],
                                const uint16_t direct[2], uint32_t obj, int sx,
                                bool *empty, int *src, TerrainPath *path);

/* Whether this frame's terrain pixels are noted for the picture above the
 * original resolution; and the last terrain_pixel's note when they are. */
static bool s_hd_on;
static MM_TLS MmNativeNote s_hd_note;
/* The last sprite_at's sprite picture pixel (MM_NATIVE_OBJ), while s_hd_on. */
static MM_TLS uint32_t s_sprite_obj;

static uint32_t terrain_pixel(const Ppu *p, const uint8_t *ram,
                              int cam_x, int cam_y, int sx, int sy,
                              uint32_t obj, bool *empty) {
  unsigned ci[2] = {0, 0};
  int rank[2] = {0, 0};
  uint16_t direct[2] = {MM_ISO_GAME_COLOUR, MM_ISO_GAME_COLOUR};
  const int mosaic = PPU_mosaicSize(p);
  const unsigned used = (p->screenEnabled[0] | p->screenEnabled[1]) & 3;
  uint32_t srcs[2] = {0, 0};
  for (int layer = 0; layer < 2; layer++) {
    if (!(used & (1 << layer))) continue;
    int mx = sx, my = sy;
    const bool blocked = mosaic > 1 && PPU_mosaicEnabled(p, layer);
    if (blocked) {
      /* The PPU's blocks go by its line number, which is one more than the
       * picture row (line n fills row n-1); the camera already carries that
       * +1, so it comes off again here. Indexing by the row put every block
       * one line out -- a dithered ghost of the moved HUD edge during the
       * mosaic back to the battlefield. */
      mx = mosaic_floor(sx, mosaic);
      my = MmNativeMosaicStart(sy + 1) - 1;
    }
    const int wx = cam_x + mx, wy = cam_y + my;
    const int col = wx >> 3, row = wy >> 3;
    WordCache *c = &s_word_cache[layer];
    const unsigned base = PPU_bgTileAdr(p, layer);
    const int sub = wy & 7;
    /* `s_iso` belongs in the key. The margins are drawn from the island the
     * canvas remembers and the view from the game's live buffer, and the two
     * interleave along a row: a cell decoded from the live buffer -- empty,
     * because an attack has not built it -- was then handed straight back
     * for the margin, which is black tiles where the memory had the map. */
    /* When the shapes draw, the tile's pixels are theirs -- the same pictures
     * the view is drawn from, a replacement's own index, priority and colour
     * included -- and so is whether the tile is filled, from the same walk
     * over the cells MmTerrainWord makes. Otherwise both are the word
     * model's. */
    if (c->col != col || c->row != row || c->sub != sub || c->base != base ||
        c->iso != s_iso) {
      const bool moved = c->col != col || c->row != row || c->iso != s_iso;
      c->col = col; c->row = row; c->iso = s_iso;
      c->sub = sub; c->base = base;
      if (s_iso_shapes) {
        RepCache *rc = &s_shape_cache[layer];
        const int x0 = (wx >> 6) * 64, o = col * 8 - x0;
        if (rc->x0 != x0 || rc->wy != wy || rc->base != base || rc->iso != s_iso) {
          rc->x0 = x0; rc->wy = wy; rc->base = base; rc->iso = s_iso;
          MmIsoRowCells(s_iso_shapes, p, ram, s_iso ? s_iso : ram + kIsoBuffer,
                        ram + kIsoBuffer, layer, wy, x0, 64, rc->px,
                        s_iso_rep ? rc->rgb : NULL, rc->tiles, s_hd_on ? rc->src : NULL);
        }
        memcpy(c->ci, &rc->px[o], sizeof c->ci);
        if (s_iso_rep) memcpy(c->rgb, &rc->rgb[o], sizeof c->rgb);
        if (s_hd_on) memcpy(c->src, &rc->src[o], sizeof c->src);
        const unsigned mark = rc->tiles[o >> 3];
        c->filled = (mark & MM_ISO_TILE_COVERED) && !(mark & MM_ISO_TILE_OTHER);
        c->word = 0;
      } else {
        if (moved) {
          c->word = MmTerrainWord(ram, layer, col, row);
          c->filled = (uint8_t)s_word_filled;
        }
        tile_row4(p, c->word, base, wy, c->ci);
      }
    }
    if (s_iso_shapes) {
      const unsigned v = c->ci[wx & 7];
      ci[layer] = v & 0x7f;
      rank[layer] = ((v & MM_ISO_PRIORITY) ? 3 : 1) - layer + 1;
      if (s_iso_rep) direct[layer] = c->rgb[wx & 7];
      /* Under mosaic a pixel shows its block's first: not followed. */
      if (s_hd_on) srcs[layer] = blocked ? MM_ISO_SRC_UNKNOWN : c->src[wx & 7];
    } else {
      ci[layer] = c->ci[wx & 7];
      rank[layer] = ((c->word & 0x2000) ? 3 : 1) - layer + 1;   /* 4,3,2,1 */
    }
  }
  int src;
  TerrainPath path;
  const uint32_t out = terrain_compose(p, ci, rank, s_iso_rep ? direct : NULL, obj, sx,
                                       empty, &src, s_hd_on ? &path : NULL);
  if (s_hd_on) {
    for (int layer = 0; layer < 2; layer++)
      s_hd_note.src[layer] = (p->screenEnabled[0] & (1 << layer)) ? srcs[layer] : 0;
    s_hd_note.path = MM_NATIVE_PATH(path.sub_colour, path.sub_layer, 0, colour_window(p, sx));
    s_hd_note.sprite = path.sprite;
    s_hd_note.rest = path.rest;
    s_hd_note.obj = path.sprite ? s_sprite_obj : 0;
  }
  s_terrain_filled = src >= 0 && s_word_cache[src].filled != 0;
  if (src >= 0 && s_seen && !s_terrain_filled &&
      !tile_seen(s_seen, s_word_cache[src].col, s_word_cache[src].row))
    s_terrain_filled = true;
  return out;
}

/* The terrain's two layers and a sprite pixel composed the Mode 1 way, main
 * and sub screen and then colour math: `ci` per layer (0 clear), `rank` per
 * layer from its tile's priority. `*src` is the terrain layer the picture
 * came from, -1 when none did. */
static uint32_t terrain_compose(const Ppu *p, const unsigned ci[2], const int rank[2],
                                const uint16_t direct[2], uint32_t obj, int sx,
                                bool *empty, int *src, TerrainPath *path) {
  unsigned pick[2] = {0, 0};
  int from[2] = {5, 5};
  const unsigned obj_ci_main = (obj & 0xffff) && (p->screenEnabled[0] & 0x10) ? obj & 0xffff : 0;
  for (int screen = 0; screen < 2; screen++) {
    int best = 0;
    for (int layer = 0; layer < 2; layer++)
      if ((p->screenEnabled[screen] & (1 << layer)) && ci[layer] && rank[layer] > best) {
        best = rank[layer]; pick[screen] = ci[layer]; from[screen] = layer;
      }
    /* A sprite pixel from the recorded lists, ranked against the terrain the
     * Mode 1 way: OBJ3 over everything here, OBJ2 between the high and low
     * tiles, OBJ1 and OBJ0 under both. Palettes 4-7 take part in colour math
     * (layer 4); 0-3 never do (layer 6 is no math-enable bit). */
    const unsigned obj_ci = obj & 0xffff;
    if (obj_ci && (p->screenEnabled[screen] & 0x10)) {
      static const int kObjRank[4] = {1, 1, 25, 45};   /* BG ranks are 10..40 */
      if (!pick[screen] || kObjRank[(obj >> 16) & 3] > best * 10) {
        pick[screen] = obj_ci;
        from[screen] = obj_ci >= 192 ? 4 : 6;
      }
    }
  }
  if (empty) *empty = !pick[0] && !pick[1];
  *src = from[0] < 2 ? from[0] : from[1] < 2 ? from[1] : -1;
  if (path) {
    /* The main screen without the terrain: its sprite over the backdrop. */
    path->sprite = obj_ci_main ? (uint16_t)((SPRITE_PRIO_TO_PRIO((obj >> 16) & 3,
                                                                 obj_ci_main < 192) << 8) +
                                            obj_ci_main)
                               : 0;
    path->rest = 0x0500;
    path->sub_layer = pick[1] ? from[1] : 5;
    path->sub_colour = !pick[1] ? 0
                       : direct && from[1] < 2 && direct[from[1]] != MM_ISO_GAME_COLOUR
                           ? direct[from[1]]
                           : p->cgram[pick[1] & 255] & 0x7fff;
  }
  /* A replacement's own colour, on either screen, goes around the cache:
   * the cache is keyed by CGRAM index. */
  const bool own0 = direct && from[0] < 2 && direct[from[0]] != MM_ISO_GAME_COLOUR;
  const bool own1 = direct && from[1] < 2 && direct[from[1]] != MM_ISO_GAME_COLOUR;
  if (own0 || own1) {
    if (PPU_forcedBlank(p)) return 0;
    return composite_colours(p, own0 ? direct[from[0]] : p->cgram[pick[0] & 255], from[0],
                             own1 ? direct[from[1]] : p->cgram[pick[1] & 255], from[1],
                             colour_window(p, sx));
  }
  return composite(p, pick[0], from[0], pick[1], from[1], sx);
}

/* BG3, the HUD layer, at a native screen position: palette * 4 + colour index,
 * or 0 where it is transparent. 2bpp, Mode 1's palette base 0. */
/* The same trick the terrain's WordCache plays, for the same reason: the HUD
 * sampler is asked two to four times for every pixel of the view -- is this
 * pixel the panel, is it ink, does the margin stand on it -- and it was
 * decoding a tile from VRAM each time. One cell's eight indices cost one
 * decode and seven array reads. Worth 0.1 ms/frame of the battlefield's
 * 11.2 at 684 -- the calls interleave positions, so a single entry thrashes;
 * kept because it is strictly less work, not because it was the problem. */
typedef struct {
  int tx, ty, sub;
  unsigned adr, base;
  uint8_t ci[8];
} Bg3Cache;
static MM_TLS Bg3Cache s_bg3_cache;
static void bg3_cache_reset(void) {
  s_bg3_cache.tx = s_bg3_cache.ty = -0x7fffffff;
  s_bg3_cache.sub = -1;
}

/* The caches, per thread.
 *
 * The colour cache holds for as long as the colour state it was filled under
 * -- the frame, or less if a line changes CGRAM, the colour math or the
 * brightness, which `colour_state_check` watches. `s_cache_gen` moves when
 * either happens and each thread empties its own cache when it next sees it
 * moved. (One thread, reset once a frame, would hand out a colour from before
 * such a change. The game makes none: counted over the cold boot, the
 * battlefield, the landing, the robot, an attack, the ICBM and a
 * communication, every change of the colour state fell on line 0 -- so this
 * is the same picture.)
 *
 * The word and BG3 caches are emptied for every piece of a row. They read
 * WRAM and VRAM, which the CPU may write between lines, and within a row they
 * only ever served neighbouring pixels -- so a piece starting cold computes
 * exactly what a whole row walked by one thread would have. */
static unsigned s_cache_gen = 1;
static MM_TLS unsigned s_cache_seen;

static void caches_enter(void) {
  if (s_cache_seen != s_cache_gen) {
    comp_cache_reset();
    s_cache_seen = s_cache_gen;
  }
  word_cache_reset();
  bg3_cache_reset();
}

static struct {
  uint8_t cgwsel, cgadsub;
  uint16_t fixed;
  uint8_t brightness;
  uint16_t cgram[256];
} s_colour_state;

static void colour_state_check(const Ppu *p) {
  if (s_colour_state.cgwsel == p->cgwsel && s_colour_state.cgadsub == p->cgadsub &&
      s_colour_state.fixed == p->fixedColor &&
      s_colour_state.brightness == PPU_brightness(p) &&
      !memcmp(s_colour_state.cgram, p->cgram, sizeof s_colour_state.cgram))
    return;
  s_colour_state.cgwsel = p->cgwsel;
  s_colour_state.cgadsub = p->cgadsub;
  s_colour_state.fixed = p->fixedColor;
  s_colour_state.brightness = (uint8_t)PPU_brightness(p);
  memcpy(s_colour_state.cgram, p->cgram, sizeof s_colour_state.cgram);
  s_cache_gen++;
}

static unsigned bg3_index(const Ppu *p, int x, int y) {
  const int sx = (x + p->hScroll[2]) & 0x3ff;
  const int sy = (y + p->vScroll[2] + 1) & 0x3ff;
  const int tx = sx >> 3, ty = sy >> 3, sub = sy & 7;
  unsigned adr = PPU_bgTilemapAdr(p, 2);
  if ((tx & 32) && PPU_bgTilemapWider(p, 2)) adr += 0x400;
  if ((ty & 32) && PPU_bgTilemapHigher(p, 2))
    adr += PPU_bgTilemapWider(p, 2) ? 0x800 : 0x400;
  const unsigned base = PPU_bgTileAdr(p, 2);
  Bg3Cache *c = &s_bg3_cache;
  if (c->tx != tx || c->ty != ty || c->sub != sub || c->adr != adr ||
      c->base != base) {
    c->tx = tx; c->ty = ty; c->sub = sub; c->adr = adr; c->base = base;
    const unsigned word = p->vram[(adr + ((ty & 31) << 5) + (tx & 31)) & 0x7fff];
    const int row = (word & 0x8000) ? 7 - sub : sub;
    const unsigned bits = p->vram[(base + (word & 1023) * 8 + row) & 0x7fff];
    const unsigned pal = ((word >> 10) & 7) * 4;
    for (int k = 0; k < 8; k++) {
      const int bit = (word & 0x4000) ? k : 7 - k;
      const unsigned ci = ((bits >> bit) & 1) | (((bits >> (bit + 8)) & 1) << 1);
      c->ci[k] = (uint8_t)(ci ? ci + pal : 0);
    }
  }
  return c->ci[sx & 7];
}

/* A 4bpp background (BG1 or BG2 in Mode 1) at a native screen position,
 * through its own tilemap and scroll: palette * 16 + index, 0 = transparent. */
static unsigned bg_index4(const Ppu *p, int layer, int x, int y) {
  const int sx = (x + p->hScroll[layer]) & 0x3ff;
  const int sy = (y + p->vScroll[layer] + 1) & 0x3ff;
  const int tx = sx >> 3, ty = sy >> 3;
  unsigned adr = PPU_bgTilemapAdr(p, layer);
  if ((tx & 32) && PPU_bgTilemapWider(p, layer)) adr += 0x400;
  if ((ty & 32) && PPU_bgTilemapHigher(p, layer))
    adr += PPU_bgTilemapWider(p, layer) ? 0x800 : 0x400;
  const unsigned word = p->vram[(adr + ((ty & 31) << 5) + (tx & 31)) & 0x7fff];
  return tile_pixel4(p, word, PPU_bgTileAdr(p, layer), sx, sy);
}

/* ── the camera ────────────────────────────────────────────────────────────
 *
 * The PPU keeps ten bits of scroll, which is exact for the frame being drawn
 * but wraps every 1024 pixels; dp $20/$22 (the BG1 scroll shadows,
 * Ppu_FlushAllBgScroll) hold the full camera but are the game's value for the
 * NEXT frame by the time lines are drawn. So the low bits come from the PPU and
 * the high bits from the shadow, taking whichever wrap puts them closest. */
static void collect_sprites(MmRenderer *r, const Ppu *p);
static void plan_hp_bars(MmRenderer *r, const Ppu *p, const uint8_t *ram);
static void collect_sites(MmRenderer *r, const uint8_t *ram);
static void hud_map_once(const Ppu *p);
static void blur_beyond(MmRenderer *r, const Ppu *p);
static unsigned iso_checksum(const uint8_t *ram);
static void fill_from_field(MmRenderer *r, const struct MmFieldCell *field);

/* ── the camera, taken per row ──
 *
 * The coarse position is the game's own, from WRAM; the fine one is the
 * scroll register, and that one can move within a frame. The Enhanced hack's
 * two-player mode is exactly that: one BG plane, BG1/BG2 HOFS at 996 for the
 * top half of the screen and 868 from line 112 down, so the players see
 * different parts of it. Latched once at line 0 the margins of the lower half
 * continued the upper player's world -- seen in play as the widescreen not
 * working in versus mode.
 *
 * Reading it per row costs two joins a line and is what the hardware does. On
 * a screen that does not move its scroll mid-frame every row gets the same
 * answer as line 0, which is every screen in the original game: its WRAM hash
 * and every oracle number are unchanged. */
static int32_t join_scroll(unsigned shadow, unsigned ppu10) {
  int32_t x = (int32_t)((shadow & ~0x3ffu) | (ppu10 & 0x3ffu));
  if (x - (int32_t)shadow > 512) x -= 1024;
  if ((int32_t)shadow - x > 512) x += 1024;
  return x;
}

static void row_camera(MmRenderer *r, const Ppu *p) {
  /* Which player's camera this row belongs to. The game keeps one per player
   * -- $20/$22 and $220/$222 -- and the Enhanced hack's split screen switches
   * the scroll register between them at line 112, so the row's own register
   * says which. It may only answer "the second one" when that register has
   * actually moved since line 0, which on every screen of the original game
   * it never does: there the first camera stays the only one. */
  const unsigned h = (unsigned)p->hScroll[0] & 0x3ff;
  const bool second = h != r->row0_hscroll &&
                      ((unsigned)r->cam_shadow_x & 0x3ff) != h &&
                      ((unsigned)r->cam_shadow2_x & 0x3ff) == h;
  if (second) r->split_seen = true;
  const int32_t sx = second ? r->cam_shadow2_x : r->cam_shadow_x;
  const int32_t sy = second ? r->cam_shadow2_y : r->cam_shadow_y;
  r->cam_x = join_scroll((unsigned)sx, p->hScroll[0]);
  /* BGnVOFS is stored minus one (Ppu_SetBgScroll), and the first visible
   * line samples one below it -- the oracle settles which. */
  r->cam_y = join_scroll((unsigned)sy, (unsigned)(p->vScroll[0] + 1));
}

/* The whole island, built the way the game builds it.
 *
 * `IsoBuffer_BuildFromMap` ($02:8882) walks the 32 x 64 terrain at $7E:7000,
 * a 16-bit word per cell, and `IsoBuffer_PlotCell` ($02:88CD) places each one
 * -- the routine reads, in eight-bit A and X:
 *
 *     $61 |= $80 if ((col ^ row) & 1)        the checkerboard a diamond needs
 *     $62  = (col - row) ^ $80               the buffer column
 *     $63  = (col + row - $60) & $7F         the buffer row
 *     $7F:8000[$63 << 8 | $62] = $61
 *
 * so the cell word's high byte is the shape id, its low byte the cell's
 * height, and bit 7 of what is stored is the parity -- which is the layer
 * this renderer reads back.
 *
 * The game builds that once per stage. An attack keeps only the part its own
 * window needs, which is why the margins had black cells where the island
 * is: the buffer is incomplete, not the map. Building it here from the same
 * terrain gives the canvas the whole island without touching the game's own
 * buffer, and it is whosever island the game has loaded -- there is nothing
 * to remember and nothing to get wrong about which one it is.
 *
 * What the game's buffer *does* hold wins: the island takes damage during an
 * attack and the rubble is in the buffer, not in the terrain map. So this
 * fills in around it rather than replacing it. */
/* A sum over the whole projection buffer -- every byte, not `iso_checksum`'s
 * every sixteenth. The build test turns on it, and a building losing a cell
 * or two to a hit is exactly the change a sixteenth-sampled sum would miss,
 * which would leave the rubble out of the margins until something else moved.
 * 32 KB of reads is 0.03 ms; the rebuild it saves is 1.5. */
static unsigned iso_live_sum(const uint8_t *ram) {
  unsigned h = 2166136261u;
  for (size_t i = 0; i < 256u * 128u; i++) {
    h ^= ram[kIsoBuffer + i];
    h *= 16777619u;
  }
  return h;
}

/* A sum over the terrain map, to tell one island from another. */
static unsigned map_sum(const uint8_t *ram) {
  unsigned h = 2166136261u;
  for (size_t i = 0; i < 64u * 64u; i += 2) {
    h ^= (unsigned)u16(ram, kTerrainMap + i);
    h *= 16777619u;
  }
  return h;
}

/* Is the island on the glass the player's own?
 *
 * An attack on us may always show the whole map, whatever the ATTACK VIEW
 * row says, and an attack on the enemy's island may not -- their ground is
 * not ours to reveal. The mode byte does not say which: save states 4 and 7
 * are both $0B, one with the island complete in the buffer and one with 251
 * cells cleared out of it.
 *
 * The terrain map does say. The battlefield is the player's own island by
 * definition, so its map is remembered there, and an attack showing that
 * same map is an attack on us. */
static bool island_is_ours(const MmRenderer *r, const uint8_t *ram) {
  return r->own_map && map_sum(ram) == r->own_map;
}

static void iso_build(MmRenderer *r, const uint8_t *ram) {
  memset(r->iso_full, 0, sizeof r->iso_full);
  for (int row = 0; row < 64; row++) {
    const size_t base = kTerrainMap + (size_t)row * 64;
    /* The builder's own end of map: it stops when the next row starts with a
     * zero word. Row 0 is built whatever it holds. */
    if (row && !u16(ram, base)) break;
    for (int col = 0; col < 32; col++) {
      const unsigned word = u16(ram, base + (size_t)col * 2);
      const int idx = (((col + row - (int)(word & 0xff)) & 0x7f) << 8) |
                      ((col - row + 0x80) & 0xff);
      r->iso_full[idx] = (uint8_t)((word >> 8) | (((col ^ row) & 1) << 7));
    }
  }
  { const uint8_t *live = ram + kIsoBuffer;
    for (size_t i = 0; i < sizeof r->iso_full; i++)
      if (live[i] & 0x7f) r->iso_full[i] = live[i];
  }
}

static void begin_frame(MmRenderer *r, const Ppu *p, const uint8_t *ram) {
  const uint8_t mode = ram[0x80];
  /* The attack animations draw the same isometric island through the same
   * buffer, so they widen the same way -- seen in play as having no
   * widescreen. Only the battlefield has the HUD that needs laying out. */
  /* Which of the two island screens the canvas builds, and which layout.
   *
   * The mode byte turns over a frame or two before the picture does: choosing
   * the attack map from the menu sets $80 to $09 while the battlefield is
   * still on the glass, and the last frames of an attack run under $0C and
   * $08 while it fades. Following the byte alone cut the canvas to black for
   * those frames -- "the widescreen elements are faded out slightly too
   * early".
   *
   * So the mode says which screens are in play and BG2's tile base says which
   * one is actually being drawn: the isometric tile set sits at $0000 and the
   * map's at $2000, and the game moves it when it uploads the new screen's
   * graphics. The canvas then follows the picture, frame by frame. */
  const bool island = (mode == kModeBattle || mode == kModeDeploy ||
                       mode == kModeAttackOnEnemy || mode == kModeAttackOnPlayer ||
                       mode == kModeAttackDim || mode == kModeAttackOut ||
                       mode == kModeToMap || mode == kModeAttackOver ||
                       mode == kModeIcbmLaunch || mode == kModeIcbmFade);
  const bool grid = mode == kModeAttackMap || mode == kModeInfoMap;
  const bool iso_tiles = PPU_bgTileAdr(p, 1) == 0;
  r->terrain = (island || grid) && iso_tiles && PPU_mode(p) == 1;
  r->battle = r->terrain && (mode == kModeBattle || mode == kModeDeploy ||
                             mode == kModeToMap || grid);
  r->mapview = (island || grid) && !iso_tiles && PPU_mode(p) == 1;
  const bool mode7 = PPU_mode(p) == 7;
  if (mode7 && !r->mode7) r->m7_known = false;   /* a screen of its own */
  r->mode7 = mode7;
  r->mode = mode;
  r->fading = mode == kModeAttackOver || mode == kModeToMap ||
              mode == kModeAttackDim || mode == kModeAttackOut ||
              mode == kModeIcbmFade;
  r->filling = r->terrain && r->blur && r->beyond && r->field &&
               (r->view.width > 256 || r->view.height > 224);
  if (getenv("MM_AR_OAMINFO")) {
    fprintf(stderr, "[oam] cam=%d,%d:", r->cam_x, r->cam_y);
    for (int i = 0; i < 128; i++) {
      const int x = (p->oam[i * 2] & 255) | (((p->highOam[i >> 2] >> ((i & 3) * 2)) & 1) << 8);
      const int y = p->oam[i * 2] >> 8;
      if (y >= 224 && y < 240) continue;                /* parked below the picture */
      fprintf(stderr, " %d:(%d,%d,t%03x)", i, x >= 256 ? x - 512 : x, y, p->oam[i * 2 + 1] & 0x1ff);
    }
    fprintf(stderr, "\n");
  }
  if (getenv("MM_AR_PPUINFO"))
    fprintf(stderr, "[ppu] mode $80=%02x bgmode=%d main=%02x sub=%02x winM=%02x winS=%02x "
            "cgwsel=%02x cgadsub=%02x fixed=%04x h=%u,%u,%u v=%u,%u,%u sc=%02x,%02x "
            "tiles=%04x,%04x mosaic=%02x\n",
            mode, PPU_mode(p), p->screenEnabled[0], p->screenEnabled[1],
            p->screenWindowed[0], p->screenWindowed[1], p->cgwsel, p->cgadsub,
            p->fixedColor, p->hScroll[0], p->hScroll[1], p->hScroll[2],
            p->vScroll[0], p->vScroll[1], p->vScroll[2], p->bgXsc[0], p->bgXsc[1],
            PPU_bgTileAdr(p, 0), PPU_bgTileAdr(p, 1), p->mosaic);
  /* MM_AR_ISOINFO=1: once, how much of the world the isometric buffer
   * actually holds, as a coarse picture of it. The question the map blur
   * turns on is whether what the game paints black out there is a gap in the
   * buffer or a gap in what the canvas reads, and guessing it from a
   * screenshot is not an answer. */
  { static int iso_done = -1;
    if (iso_done < 0) {
      const char *e = getenv("MM_AR_ISOINFO");
      iso_done = (e && *e == '1') ? 0 : 1;
    }
    if (!iso_done) {
      iso_done = 1;
      int n = 0, x0 = 256, x1 = -1, y0 = 128, y1 = -1;
      for (int yy = 0; yy < 128; yy++)
        for (int xx = 0; xx < 256; xx++)
          if (ram[kIsoBuffer + yy * 256 + xx] & 0x7f) {
            n++;
            if (xx < x0) x0 = xx;
            if (xx > x1) x1 = xx;
            if (yy < y0) y0 = yy;
            if (yy > y1) y1 = yy;
          }
      fprintf(stderr, "[iso] cells=%d box x%d..%d y%d..%d cam=%d,%d\n",
              n, x0, x1, y0, y1, r->cam_x, r->cam_y);
      /* What the terrain map builds, against what the game's buffer holds:
       * every cell the game has must come out the same, or the mapping is
       * wrong somewhere. */
      { uint8_t built[256 * 128];
        memset(built, 0, sizeof built);
        for (int ry = 0; ry < 64; ry++) {
          const size_t base = kTerrainMap + (size_t)ry * 64;
          if (ry && !u16(ram, base)) break;
          for (int cx = 0; cx < 32; cx++) {
            const unsigned word = u16(ram, base + (size_t)cx * 2);
            const int idx = (((cx + ry - (int)(word & 0xff)) & 0x7f) << 8) |
                            ((cx - ry + 0x80) & 0xff);
            built[idx] = (uint8_t)((word >> 8) | (((cx ^ ry) & 1) << 7));
          }
        }
        int have = 0, same = 0, extra = 0;
        for (size_t i = 0; i < sizeof built; i++) {
          const uint8_t live = ram[kIsoBuffer + i];
          if (live & 0x7f) { have++; same += built[i] == live; }
          else if (built[i] & 0x7f) extra++;
        }
        fprintf(stderr, "[iso] rebuilt: %d of the game's %d agree, %d filled in\n",
                same, have, extra);
      }
      for (int yy = 0; yy < 128; yy += 4) {
        char line[80];
        int k = 0;
        for (int xx = 0; xx < 256 && k < 64; xx += 4) {
          int c = 0;
          for (int dy = 0; dy < 4; dy++)
            for (int dx = 0; dx < 4; dx++)
              if (ram[kIsoBuffer + (yy + dy) * 256 + xx + dx] & 0x7f) c++;
          line[k++] = c == 0 ? '.' : c < 8 ? '-' : '#';
        }
        line[k] = 0;
        fprintf(stderr, "[iso] %3d %s\n", yy, line);
      }
    } }
  r->model_samples = r->model_hits = 0;
  r->view_void = 0;
  {
    const uint32_t sum = iso_checksum(ram);
    r->iso_changed = r->iso_sum && sum != r->iso_sum;
    r->iso_sum = sum;
    r->iso_stable = r->iso_changed ? 0 : r->iso_stable + 1;
  }
  if (r->terrain) {
    /* Only the battlefield proper, not every screen r->battle covers: the
     * attack-planning map is one of them and it shows the *enemy's* island,
     * which would poison the answer for every attack after it. */
    const unsigned msum = map_sum(ram);
    if (mode == kModeBattle || mode == kModeDeploy) r->own_map = msum;
    /* Rebuilding is a 32 KB clear, 2048 cells plotted and a 32768-entry
     * merge, and none of it changes unless the terrain map or the game's own
     * buffer has. Both sums are already taken every frame for other reasons,
     * so the test is free and the work is not. */
    const unsigned lsum = iso_live_sum(ram);
    if (msum != r->built_map || lsum != r->built_iso) {
      iso_build(r, ram);
      r->built_map = msum;
      r->built_iso = lsum;
    }
  }
  s_cache_gen++;                     /* VRAM, CGRAM and brightness may have moved */
  caches_enter();
  hud_map_once(p);
  collect_sprites(r, p);
  plan_hp_bars(r, p, ram);
  collect_sites(r, ram);
  /* Only the battlefield has anything to show beside the original view; every
   * other screen -- title, menus, the communication screens, the stage map --
   * is a finished 256-wide picture, and those stand centred whatever the
   * battlefield's anchor is, as Urban Recomp's do. */
  r->view = r->anchor;
  if (!r->battle) {    /* only the battlefield has a menu to put at the edge */
    r->view.core_x = (r->view.width - 256) / 2;
    r->view.core_y = (r->view.height - 224) / 2;
  }
  r->cam_shadow_x = (int32_t)u16(ram, 0x20);
  r->cam_shadow_y = (int32_t)u16(ram, 0x22);
  /* The second player's, which versus mode uses below the split. In the
   * original nothing ever selects it. */
  r->cam_shadow2_x = (int32_t)u16(ram, 0x220);
  r->cam_shadow2_y = (int32_t)u16(ram, 0x222);
  r->row0_hscroll = (unsigned)p->hScroll[0] & 0x3ff;
  row_camera(r, p);
}

enum { kFieldCell = 16 };                /* canvas pixels per colour cell */
#define kFieldCreep 0.025f               /* how fast the held field follows */
typedef struct MmFieldCell { float r, g, b; int known; } MmFieldCell;

/* The renderer's shapes (mm_iso.h), made on first use and told where
 * replacements are. */
static MmIso *iso_gfx(MmRenderer *r) {
  if (!r->iso_gfx) {
    r->iso_gfx = calloc(1, sizeof *r->iso_gfx);
    if (r->iso_gfx) MmIsoSetReplacementDir(r->iso_gfx, r->shape_dir, r->rom, r->rom_size);
  }
  return r->iso_gfx;
}

void MmRendererInit(MmRenderer *r) { memset(r, 0, sizeof *r); r->blur = true; }

bool MmRendererResize(MmRenderer *r, MmViewport v) {
  const size_t need = (size_t)v.width * (size_t)v.height;
  if (need > r->capacity) {
    uint32_t *n = (uint32_t *)realloc(r->pixels, need * sizeof *n);
    if (!n) return false;
    r->pixels = n;
    r->capacity = need;
    uint8_t *m = (uint8_t *)realloc(r->hud_mask, need * 4);
    if (!m) return false;
    r->hud_mask = m;                 /* the row masks, the two fields, the done flags */
    memset(m, 0, need * 3);
    uint32_t *sc = (uint32_t *)realloc(r->smooth_src, need * sizeof *sc);
    if (!sc) return false;
    r->smooth_src = sc;
    uint8_t *b = (uint8_t *)realloc(r->beyond, need);
    if (!b) return false;
    r->beyond = b;
    uint32_t *fz = (uint32_t *)realloc(r->frozen, need * sizeof *fz);
    if (!fz) return false;
    r->frozen = fz;
    r->frozen_bright = 0;
    uint32_t *mb = (uint32_t *)realloc(r->map_blur, need * sizeof *mb);
    if (!mb) return false;
    r->map_blur = mb;
    int32_t *ik = (int32_t *)realloc(r->ink, need * sizeof *ik);
    if (!ik) return false;
    r->ink = ik;
    int32_t *fr = (int32_t *)realloc(r->front, need * 2 * sizeof *fr);
    if (!fr) return false;
    r->front = fr;
  }
  r->field_w = (v.width + kFieldCell - 1) / kFieldCell;
  r->field_h = (v.height + kFieldCell - 1) / kFieldCell;
  {
    const size_t cells = (size_t)r->field_w * (size_t)r->field_h;
    MmFieldCell *a = (MmFieldCell *)realloc(r->field, cells * sizeof *a);
    MmFieldCell *b = (MmFieldCell *)realloc(r->field_swap, cells * sizeof *b);
    MmFieldCell *c = (MmFieldCell *)realloc(r->field_hold, cells * sizeof *c);
    if (!a || !b || !c) return false;
    r->field = a;
    r->field_swap = b;
    r->field_hold = c;
    r->field_held = -1;                   /* a new canvas, a new field */
  }
  r->view = r->anchor = v;
  r->blur_valid = false;                  /* a new canvas, a new blur */
  memset(r->pixels, 0, need * sizeof *r->pixels);
  if (r->hd_k > 1) {
    const size_t hd_need = need * (size_t)r->hd_k * (size_t)r->hd_k;
    if (hd_need > r->hd_capacity) {
      uint32_t *h = (uint32_t *)realloc(r->hd_pixels, hd_need * sizeof *h);
      if (!h) return false;
      r->hd_pixels = h;
      r->hd_capacity = hd_need;
    }
    if (need > r->hd_notes_capacity) {
      MmNativeNote *n = (MmNativeNote *)realloc(r->hd_notes, need * sizeof *n);
      if (!n) return false;
      r->hd_notes = n;
      r->hd_notes_capacity = need;
    }
    if (!r->hd_ppu) r->hd_ppu = (Ppu *)calloc(1, sizeof *r->hd_ppu);
    if (!r->hd_ppu) return false;
    memset(r->hd_notes, 0, need * sizeof *r->hd_notes);
  }
  return true;
}

void MmRendererDestroy(MmRenderer *r) {
  free(r->hd_pixels);
  free(r->hd_notes);
  free(r->hd_ppu);
  free(r->ink);
  free(r->front);
  free(r->map_blur);
  free(r->pixels);
  free(r->beyond);
  free(r->hud_mask);
  free(r->smooth_src);
  free(r->frozen);
  free(r->field);
  free(r->field_swap);
  free(r->field_hold);
  if (r->iso_gfx) MmIsoRelease(r->iso_gfx);
  free(r->iso_gfx);
  memset(r, 0, sizeof *r);
}

/* ── sprites beyond the view ──
 *
 * The lists the game drew this frame (src/mm_objects.c), decoded exactly the
 * way Oam_EmitSprite ($00:9481) turns them into OAM: the pointer table at
 * $01:8000 gives a count and then eight-byte entries -- x offset, y offset
 * ($8000 in either leaves the slot empty), the tile/attribute word, and a flag
 * word whose bit 0 picks the large size. dp $36 modifies the word: its top
 * seven bits are XORed into palette, priority and flips, and when the flag
 * word is 2 or more it is also ADDED to the tile number, which is how one list
 * serves several palettes and animation banks.
 *
 * The canvas draws these only outside the original view, where the game's own
 * cull left nothing; inside it the PPU's sprites stand. Lower OAM slots win,
 * and slots are handed out in call and entry order, so the first opaque entry
 * found is the one on top. */
static unsigned rom_u16(const MmRenderer *r, uint32_t bank, uint32_t adr) {
  const size_t off = (size_t)bank * 0x8000 + (adr & 0x7fff);
  return off + 1 < r->rom_size ? (r->rom[off] | (unsigned)r->rom[off + 1] << 8) : 0;
}

/* Any sprite the PPU still has on the picture. Sprites the game is done with
 * are parked below the screen, at y 224 to 239. */
static bool oam_has_visible(const Ppu *p) {
  for (int i = 0; i < 128; i++) {
    const int y = p->oam[i * 2] >> 8;
    if (y < 224) return true;
  }
  return false;
}

/* Bumped whenever the sprite list may have changed; sprite_at keys its
 * per-row candidates on it. */
static unsigned s_spr_gen = 1;

static void collect_sprites(MmRenderer *r, const Ppu *p) {
  s_spr_gen++;
  static const int kSizes[8][2] = {{8,16},{8,32},{8,64},{16,32},{16,64},{32,64},{16,32},{16,32}};
  size_t ncalls = 0;
  const MmSpriteCall *calls = MmObjectsDisplayed(&ncalls);
  /* The game stops drawing lists for the whole fade at the end of an attack
   * and leaves OAM standing, so the view kept the marine while the margins
   * lost it a dozen frames early -- seen in play as the widescreen fading
   * out faster than the game itself. Through a fade, then, a frame that
   * draws nothing keeps the last set as long as the PPU still has sprites
   * up. Only through a fade: in ordinary play a frame without a list is a
   * frame whose sprites really are gone, and holding them there costs the
   * sprite oracle a tenth of a percent. */
  if (!ncalls && r->fading && oam_has_visible(p)) return;
  r->nspr = 0;
  if (!r->rom) return;
  const int *sizes = kSizes[PPU_objSize(p) & 7];
  for (size_t c = 0; c < ncalls; c++) {
    const unsigned list = rom_u16(r, 1, 0x8000 + (calls[c].list & 0x7fff) * 2);
    const unsigned count = rom_u16(r, 1, list);
    for (unsigned i = 0; i < count && r->nspr < MM_MAX_SPRITES; i++) {
      const unsigned e = list + 2 + i * 8;
      const unsigned dx = rom_u16(r, 1, e), dy = rom_u16(r, 1, e + 2);
      if (dx == 0x8000 || dy == 0x8000) continue;
      const unsigned attr = rom_u16(r, 1, e + 4), flags = rom_u16(r, 1, e + 6);
      const unsigned m = calls[c].mod36;
      unsigned word = (m & 0xfe00) ^ attr;
      if (flags >= 2) word = ((m + attr) & 0x1ff) | (word & 0xfe00);
      MmSprite *sp = &r->spr[r->nspr++];
      sp->x = (int16_t)(calls[c].ox + (int16_t)dx);
      sp->y = (int16_t)(calls[c].oy + (int16_t)dy);
      sp->size = (uint8_t)sizes[flags & 1];
      sp->word = (uint16_t)word;
    }
  }
  static int trace = -1;
  if (trace < 0) trace = getenv("MM_AR_SPRITE_TRACE") != NULL;
  if (trace) {
    fprintf(stderr, "[spr-c] objSize=%u adr1=%04x adr2=%04x nspr=%d\n",
            (unsigned)PPU_objSize(p), (unsigned)PPU_objTileAdr1(p),
            (unsigned)PPU_objTileAdr2(p), r->nspr);
    for (int i = 0; i < r->nspr; i++)
      fprintf(stderr, "[spr-c]   x=%4d y=%4d size=%2d word=%04x\n",
              r->spr[i].x, r->spr[i].y, r->spr[i].size, r->spr[i].word);
  }
}

/* One sprite pixel as OAM word + size would give it: colour index 128+, or 0. */
static unsigned sprite_pixel(const Ppu *p, unsigned word, int size, int x, int y) {
  if (x < 0 || y < 0 || x >= size || y >= size) return 0;
  if (word & 0x4000) x = size - 1 - x;
  if (word & 0x8000) y = size - 1 - y;
  const unsigned tile = (((word & 0xf0) + (y / 8) * 16) & 255) | (((word & 15) + x / 8) & 15);
  const unsigned base = (word & 0x100) ? PPU_objTileAdr2(p) : PPU_objTileAdr1(p);
  const unsigned ci = tile_pixel4(p, (tile & 0x3ff) | (((word >> 9) & 7) << 10), base, x, y);
  return ci ? 128 + ci : 0;
}

/* The sprites that cross one row, in list order.
 *
 * `sprite_at` is asked once for every canvas pixel; walking the whole
 * recorded list each time to find the few, if any, that cover it costs 7%
 * of a 1366-wide frame on the battlefield, by the sampler. A row's
 * candidates are the same for all of its pixels, so they are picked once
 * per row; the order is kept, so the first sprite that draws still wins. */
typedef struct {
  const MmRenderer *r;
  unsigned gen;
  int y, n;
  uint16_t idx[MM_MAX_SPRITES];
} SpriteRow;
static MM_TLS SpriteRow s_spr_row = {NULL, 0, -100000, 0, {0}};
/* ... and the row being drawn, picked once by the thread that hands its
 * columns out (`render_row_layers`), for every piece of it to read. Each
 * thread picking its own was a walk of the whole list per row per thread. */
static SpriteRow s_spr_shared = {NULL, 0, -100000, 0, {0}};

static bool sprite_row_is(const SpriteRow *s, const MmRenderer *r, int y) {
  return s->y == y && s->gen == s_spr_gen && s->r == r;
}

static void sprite_row_pick(SpriteRow *s, const MmRenderer *r, int y) {
  s->r = r;
  s->gen = s_spr_gen;
  s->y = y;
  s->n = 0;
  for (int i = 0; i < r->nspr; i++)
    if (y >= r->spr[i].y && y < r->spr[i].y + r->spr[i].size)
      s->idx[s->n++] = (uint16_t)i;
}

/* The top sprite pixel at screen (x, y), relative to the view: colour index
 * in the low 16 bits, OAM priority in bits 16-17, or 0. */
static uint32_t sprite_at(const MmRenderer *r, const Ppu *p, int x, int y) {
  const SpriteRow *row = &s_spr_shared;
  if (!sprite_row_is(row, r, y)) {
    if (!sprite_row_is(&s_spr_row, r, y)) sprite_row_pick(&s_spr_row, r, y);
    row = &s_spr_row;
  }
  if (s_hd_on) s_sprite_obj = 0;
  for (int k = 0; k < row->n; k++) {
    const MmSprite *sp = &r->spr[row->idx[k]];
    if (x < sp->x || x >= sp->x + sp->size) continue;
    const unsigned ci = sprite_pixel(p, sp->word, sp->size, x - sp->x, y - sp->y);
    if (!ci) continue;
    if (s_hd_on && r->iso_gfx) {
      /* Which picture pixel it is, for the picture above the original
       * resolution, and whether another sprite's pixel is under it. */
      const int slot = MmIsoSpriteFind(r->iso_gfx, sp->word & 0xfff, sp->size);
      const int dx = x - sp->x, dy = y - sp->y;
      bool over = false;
      for (int k2 = k + 1; k2 < row->n && !over; k2++) {
        const MmSprite *s2 = &r->spr[row->idx[k2]];
        over = x >= s2->x && x < s2->x + s2->size &&
               sprite_pixel(p, s2->word, s2->size, x - s2->x, y - s2->y) != 0;
      }
      s_sprite_obj = slot < 0 ? MM_NATIVE_OBJ_UNKNOWN
                              : MM_NATIVE_OBJ(slot,
                                              (sp->word & 0x4000) ? sp->size - 1 - dx : dx,
                                              (sp->word & 0x8000) ? sp->size - 1 - dy : dy,
                                              sp->word & 0x4000, sp->word & 0x8000, over);
    }
    return ci | ((uint32_t)((sp->word >> 12) & 3) << 16);
  }
  return 0;
}

/* ── the battlefield HUD on a wider canvas ─────────────────────────────────
 *
 * BG3 draws the playfield's frame and the panels around it. Left alone, the
 * frame would end where the original view ends, as a line through the middle
 * of the widened map. So on the battlefield the HUD is laid out again:
 *
 *   [0, kHudLeftEnd)          the menu column: stays put (at the top left it
 *                             already is the canvas edge; half of it is
 *                             sprites, which only stay right where they are)
 *   [kHudLeftEnd, split(y))   the playfield frame's body: unmoved
 *   [split(y), 256)           the right-hand group -- the frame's right edge,
 *                             the lower-right corner and the TIMER block --
 *                             moved out to the canvas's right edge
 *
 * The split is per row because the lower-right corner is a diagonal: BG3 on
 * save state 5 has its left edge at exactly x = 586 - 2y from row 170 to row
 * 216, with the dithered corner and the TIMER to its right. A fixed split cut
 * that diagonal in two, and the repeat below then copied a piece of it across
 * the gap as a sawtooth. Splitting each row just left of the diagonal moves
 * the corner as a whole.
 *
 * The gap the move opens is terrain, and only the thinnest elements are
 * continued across it: the dithered band on rows 0-8 at the top and, at the
 * bottom, the solid frame line and the dithered band from row 217 on. Those
 * are the same in every column, so repeating their eight columns left of the
 * split is exact, and the dither stays in phase because canvases are an even
 * number of pixels wide. Top and bottom do not line up with each other, which
 * is why both are named rows rather than found by probing one column.
 *
 * Only BG3 moves. Units and the cursor are sprites and keep their native
 * pixels; the columns the right-hand group vacated show those, or terrain
 * where the HUD stood in the view. */
/* What hud_row records about a canvas pixel. The two are not the same
 * question: what this renderer may draw over (anything the HUD occupies,
 * icons and the gaps between them alike) and what counts as the panel's own
 * ink when the dither is blended (only pixels the HUD actually drew).
 * Marking the whole menu column as ink stopped its edge being blended --
 * seen in play as the left HUD edge being pattern, not blur. */
/* kHudFilled is neither: it is a pixel the canvas put the map into where the
 * game's own window had nothing, so the blur may take it even though it is
 * inside the view. */
enum { kHudInk = 1, kHudArea = 2, kHudFilled = 3 };
/* The vertical layout, for a canvas taller than the view -- a portrait
 * window, or Fit on one. The TIMER always bottom right, the narrow bands at
 * the very bottom staying at the bottom, the right-hand edge repeated down
 * to the corner's diagonal, and on the left the icons and the map staying at
 * the top with fog below them and the thin edge carrying on down.
 *
 * `MM_AR_HUDMAP=1` printed where BG3 actually draws, row by row, which is
 * where these came from: the lower-right corner's diagonal starts at row
 * **169** -- `248-251` there, then two pixels further left each row, which is
 * the `586 - 2y` the horizontal split already knew -- and the bands run from
 * 217, so rows 169-223 are one block and move together to the canvas's
 * bottom. Taking 179 first, where that `586 - 2y` first falls inside the
 * frame, cut the diagonal in half and left the top of it stranded in the
 * middle of the picture: seen in play as the border on the right being wrong.
 * Row 119 carries the left column and the right edge and nothing else, so it
 * is what the stretch between them repeats. The menu column's outer dither is
 * x 0-7 and its inner border 59-62; between them are the icons, which do not
 * repeat -- that is the fog. */
/* kColEdge is 7, not 8: x 7 is already the panel's white border line, and
 * carrying it down the canvas drew a white line running up out of the taper.
 * The outer edge proper is the dither at 1, 3 and 5. */
enum { kVSplit = 169, kVStretchRow = 119, kColEdge = 7, kColBorder = 59 };

enum { kHudLeftEnd = 64, kHudSplit = 190, kBarPeriod = 8,
       kThinTopEnd = 9, kThinBottomStart = 217 };

static int hud_split(int y) {
  const int diagonal = 586 - 2 * y;          /* measured, rows 170-216 */
  return y >= 170 && diagonal < kHudSplit ? diagonal : kHudSplit;
}
static bool hud_thin_row(int y) { return y < kThinTopEnd || y >= kThinBottomStart; }

/* The row the vertical stretch repeats, matched to the parity of the row it
 * is repeated onto. The frame's right edge is a chequerboard -- row 119 inks
 * 249-251, 253 and 255, row 120 inks 249-250, 252 and 254 -- so repeating one
 * of them down the canvas draws solid vertical lines where the game has a
 * dither. Seen in play as the right edge not being clean. */
static int stretch_row(int y) { return kVStretchRow + ((y ^ kVStretchRow) & 1); }

/* HUD_Naviblur: the picture seen through the frame's own blue.
 *
 * `000073` is that blue -- the colour of the dither at x 1 and of the band
 * above WAR FUNDS -- and averaging the reconstruction with it is the half
 * transparency the HUD has over the map there. The whole frame has this
 * effect: wherever the canvas carries a piece of frame that the view does
 * not, the picture shows through it like this rather than being replaced by
 * fog, by flat navy, or by raw terrain. */
/* ── the playfield's frame, at the canvas's size ───────────────────────────
 *
 * With the plain 4:3 picture as the reference: no colour on the playfield,
 * the slight blue tone outside it, and a white outline that closes around it
 * as one element. The canvas has to draw that frame at its own size rather
 * than move pieces of the view's about.
 *
 * Measured off the view with the white outline as the guide (long runs of
 * `FFFFFF`): the left line is x 61, the top y 5, the right x 250 -- six in
 * from the view's edge -- the bottom y 218, likewise six, and the lower-right
 * corner is a diagonal from (250, 169) to (153, 218), ninety-seven across and
 * forty-nine down, two pixels a row. The blue outside it is `000073` dithered
 * over the map, which is why that border reads as a tint and not as a band.
 *
 * So the frame keeps its insets and its corner and only its straight runs
 * stretch. */
enum { kPfLeft = 61, kPfTop = 5, kPfRightInset = 6, kPfBottomInset = 6,
       kPfCornerRise = 49 };

typedef struct { int l, t, r, b; } MmFrame;

static MmFrame frame_of(const MmViewport *v) {
  MmFrame f;
  f.l = v->core_x + kPfLeft;
  f.t = v->core_y + kPfTop;
  f.r = v->width - kPfRightInset;
  f.b = v->height - kPfBottomInset;
  return f;
}

/* The outline's right-hand x on this row: the corner eats into it two pixels
 * a row over the last forty-nine. */
static int frame_right_at(const MmFrame *f, int y) {
  const int d = y - (f->b - kPfCornerRise);
  return d > 0 ? f->r - 2 * d : f->r;
}

/* And its left-hand x. Below the view the menu column has nothing left to
 * stand beside, so the outline tapers in at the same two pixels a row the
 * corner uses until it reaches the picture's own edge -- which is the slope,
 * now part of the frame rather than a thing drawn beside it. */
static int frame_left_at(const MmViewport *v, const MmFrame *f, int y) {
  const int d = y - (v->core_y + 224);
  if (d <= 0) return f->l;
  const int l = f->l - 2 * d;
  return l > kColEdge ? l : kColEdge;
}

/* Is this native position outside the playfield's frame?
 *
 * The frame's own geometry, from MM_AR_HUDMAP: the bands above row 9 and from
 * 217, the right-hand edge from x 249, and the lower-right corner's diagonal,
 * whose left edge is 586 - 2y from row 169 down. Everything past those is
 * backdrop in the view -- what the corner's hatching and the TIMER stand on. */
static bool beyond_frame(int nx, int ny) {
  if (ny < kThinTopEnd || ny >= kThinBottomStart) return true;
  if (ny >= kVSplit && nx > 586 - 2 * ny) return true;
  return nx >= 249;
}

static uint32_t naviblur(const Ppu *p, uint32_t px) {
  /* BG3's colour 3 is that blue wherever the HUD is drawn -- it is the dither
   * at x 1 and the band above WAR FUNDS -- and taking it from the palette is
   * what keeps the tint even across the canvas. Reading it from a *pixel* of
   * that dither, which is what this did, lands on one of the dither's own
   * gaps every other row: the index comes back 0 and the picture is mixed
   * with black there instead of with the blue. Seen in play as the colour
   * coming out different left and right. */
  return mix_half(px, color(p, 3));
}

/* MM_AR_HUDMAP=1: once, the runs of BG3 across every native row. The vertical
 * layout needs to know where the frame's edges are and which rows carry only
 * them, and guessing those from a screenshot is how the horizontal one got a
 * sawtooth the first time. */
static void hud_map_once(const Ppu *p) {
  static int done = -1;
  if (done < 0) { const char *e = getenv("MM_AR_HUDMAP"); done = (e && *e == '1') ? 0 : 1; }
  if (done) return;
  done = 1;
  { static const struct { int x, y; const char *what; } probe[] = {
      {100, 2, "top band"}, {100, 6, "top band 6"}, {70, 12, "WAR FUNDS box"},
      {20, 119, "menu panel"}, {1, 119, "menu dither"}, {250, 119, "right edge"},
      {210, 210, "TIMER block"}, {100, 219, "bottom band"},
    };
    for (size_t k = 0; k < sizeof probe / sizeof *probe; k++) {
      const unsigned ci = bg3_index(p, probe[k].x, probe[k].y);
      fprintf(stderr, "[hudcol] %-14s (%3d,%3d) index %3u -> %06X\n",
              probe[k].what, probe[k].x, probe[k].y, ci, (unsigned)color(p, ci));
    } }
  for (int y = 0; y < 224; y++) {
    char line[300];
    int n = snprintf(line, sizeof line, "[hudmap] %3d ", y);
    int run = -1;
    for (int x = 0; x <= 256; x++) {
      const int on = x < 256 && bg3_index(p, x, y) != 0;
      if (on && run < 0) run = x;
      if (!on && run >= 0) {
        n += snprintf(line + n, sizeof line - n, "%d-%d ", run, x - 1);
        run = -1;
        if (n > 240) break;
      }
    }
    fprintf(stderr, "%s\n", line);
  }
}

/* Which native x's BG3 belongs at canvas x on a row whose native row is ny,
 * or -1 for none. The same three cases the core rows use: the right-hand
 * group at the canvas's edge, the body where it was, and the thin bands
 * repeated across the gap. */
static int hud_native_x(const MmViewport *v, int x, int ny) {
  const int split = hud_split(ny);
  const int right_group = v->width - (256 - split);
  if (x >= right_group) return x - v->width + 256;
  const int local = x - v->core_x;
  if (local < 0) return -1;
  if (local < split) return local;
  return hud_thin_row(ny) ? split - kBarPeriod + (local - split) % kBarPeriod
                          : -1;
}

static bool native_is_hud(const Ppu *p, int nx, int y, uint32_t native) {
  const unsigned b = bg3_index(p, nx, y);
  return b && native == color(p, b);
}

/* ── hit points on the attack plan ──
 *
 * Requested from play: on the attack-planning map the Metal Marine icons in
 * the panel should show their hit points as a bar.
 *
 * The icons are BG1 tiles, not sprites. AttackMap_PlaceSlotIcon ($03:B4B6) writes
 * the next icon of a row at tilemap $604C + 2 * count, plus $40 for the
 * marine row, so marine slot k is the 16x16 cell at plane (96 + 16k, 32).
 * What fills the slots is the order list at $7E:1800, sixteen bytes per
 * order and $1B3A of them: word +$0A says which
 * row the order counts in (0 missile, 2 marine -- the recount at $03:AC4A
 * does INC $1B3C,X with exactly that X), +$00 is the attacking unit's type
 * and +$02/+$04 its cell. The order carries no record number, so the unit is
 * found by that type and cell among the structure records at $7E:8000, whose
 * +$10 and +$1E are current and maximum HP (docs/UNIT_TYPES.md).
 *
 * The bar sits along the bottom of the icon, follows BG1's scroll so it moves
 * with the panel, and dims with the screen's brightness. Presentation only. */
enum { kOrders = 0x1800, kOrderCount = 0x1B3A, kRecords = 0x8000 };

/* The bar for the marine of type `type` standing on cell (cx, cy), in slot
 * `slot` of the panel. No such record, no bar. */
static bool hp_bar(const Ppu *p, const uint8_t *ram, int slot, unsigned type,
                   unsigned cx, unsigned cy, MmHpBar *out) {
  unsigned hp = 0, max = 0;
  for (int k = 0; k < 256; k++) {
    const size_t rec = kRecords + (size_t)k * 64;
    if (!(u16(ram, rec) & 0x8000) || u16(ram, rec + 2) != type ||
        u16(ram, rec + 4) != cx || u16(ram, rec + 6) != cy) continue;
    hp = u16(ram, rec + 0x10);
    max = u16(ram, rec + 0x1E);
    break;
  }
  if (!max) return false;
  out->x = (int16_t)(96 + 16 * slot - (p->hScroll[0] & 0x3ff) + 1);
  int y = 32 + 13 - ((p->vScroll[0] + 1) & 0x3ff);
  if (y < -512) y += 1024;
  out->y = (int16_t)y;
  out->fill = (uint8_t)(hp >= max ? 14 : (hp * 14 + max - 1) / max);
  out->ratio = (uint8_t)(hp >= max ? 100 : hp * 100 / max);
  return true;
}

static void add_hp_bar(MmRenderer *r, const Ppu *p, const uint8_t *ram,
                       int slot, unsigned type, unsigned cx, unsigned cy) {
  MmHpBar b;
  if (r->nbars < (int)(sizeof r->bars / sizeof *r->bars) &&
      hp_bar(p, ram, slot, type, cx, cy, &b))
    r->bars[r->nbars++] = b;
}

/* The cell a source position names: x and y as $03:AECF and $03:B786 work
 * them out, sixteen bits wide and with the y axis flipped. */
static unsigned cell_x(const uint8_t *ram, size_t pos, size_t origin) {
  return ((u16(ram, pos) + u16(ram, origin)) & 0xffff) >> 3;
}
static unsigned cell_y(const uint8_t *ram, size_t pos, size_t origin) {
  return (((u16(ram, pos) + u16(ram, origin)) & 0xffff) >> 3) ^ 0x3f;
}

static void plan_hp_bars(MmRenderer *r, const Ppu *p, const uint8_t *ram) {
  r->nbars = 0;
  if (ram[0x80] != kModeAttackMap) return;
  const unsigned orders = u16(ram, kOrderCount);
  int slot = 0;
  for (unsigned i = 0; i < orders && i < 16 && slot < 3; i++) {
    const size_t o = kOrders + i * 16;
    if (!u16(ram, o + 0x0A)) continue;             /* a missile order */
    add_hp_bar(r, p, ram, slot++, u16(ram, o), u16(ram, o + 2), u16(ram, o + 4));
  }
  /* The marine being picked has no order yet, and its icon is already in the
   * next free slot: blinking while the cursor rests on it and the game has
   * chosen its icon ($1B36, $03:B5EA), then steady while the target is chosen.
   * The bar follows it, so the hit points are on screen during the choice. dp
   * $88 is the screen's sub-state ($03:AA58 jumps through a table by it): 0
   * picks the marine and takes the cell from the cursor, 2 picks the target
   * and takes it from the source the selection stored in $1B18-$1B1E. */
  /* The panel goes to VRAM in the next frame's vblank, so the icon reaches
   * the screen a frame after the game decides on it: what is drawn is the
   * previous frame's decision, or the bar blinks a frame out of step with the
   * icon it belongs to -- which is visible, at 16 frames on and 16 off. */
  if (r->pending_shown && r->nbars < (int)(sizeof r->bars / sizeof *r->bars))
    r->bars[r->nbars++] = r->pending;
  r->pending_shown = false;
  const unsigned phase = u16(ram, 0x88);
  if (slot >= 3 || u16(ram, 0x1B38) != 2) return;
  if (phase == 0 && u16(ram, 0x1B36) && !(u16(ram, 0x1B40) & 0x10))
    r->pending_shown = hp_bar(p, ram, slot, u16(ram, 0x1B28),
                              cell_x(ram, 0x1B04, 0x26), cell_y(ram, 0x1B02, 0x24),
                              &r->pending);
  else if (phase == 2)
    r->pending_shown = hp_bar(p, ram, slot, u16(ram, 0x1B28),
                              cell_x(ram, 0x1B1A, 0x1B1E), cell_y(ram, 0x1B18, 0x1B1C),
                              &r->pending);
}

/* ── building sites ──
 *
 * A structure under construction: something on it that says how far along it
 * is. The record says so -- `+$08` is the construction stage and `$10` means
 * finished (docs/RAM_MAP.md) -- and watching two sites from a save state
 * says what the stages are worth: they step 1, 2, 3 and then straight to 16
 * as the building completes and its hit points double.
 *
 * `+$08` is the stage being *worked on*, not one that is done: a site is
 * placed reading 1, and the buffer confirms it -- a record at stage 2 has the
 * stage-1 tile drawn on it, one at stage 1 the stage-0 tile. So there are
 * three waits, and a fresh site has none of them behind it: counting the
 * current stage as progress started every bar at half.
 *
 * The bar is the real time, not those three steps. `+$0A` is a deadline
 * against a clock after all, and the routines say which: Build_SetDeadline
 * ($03:8499) writes `build time + $7E:1D99`, or `$1D9D` when the record's y
 * is $20 or more -- one clock per island -- and the check at $03:8483 is that
 * subtraction back again. The clocks run at a tick a frame, measured over 870
 * frames of a save state.
 *
 * How long a wait is comes out of the ROM: `$02:FCA4` holds a build time per
 * type and the tick rearms with it times $0C, $10 and $20 for the three
 * stages, so a whole building is that time times $3C. Measured against a type
 * $3A site, whose table entry is 25: its waits came out 411 and 787 ticks
 * where the table says 400 and 800. So the bar shows elapsed over total to
 * the pixel, and what is left of a wait is (deadline - clock) / 60 seconds.
 *
 * A record carries its map cell, the projection buffer carries the drawn
 * world, and the step between them is this:
 *
 *     buffer_x = x - y + 128       buffer_y = x + y - 1
 *
 * which is the isometric form, x - y across and x + y down. Fitting it to two
 * sites alone gave `59 + y - x` and `130 - x - y`, which fits those two and
 * nothing else: they shared a row, so the y direction was never constrained,
 * and the bars landed somewhere else entirely. The fit that holds is over all
 * 51 records of that save state at once, required to be one-to-one and to put
 * both sites on the two stage tiles ($32 and $33) that stand in the buffer:
 * 46 of the 51 land on a drawn entry, against 23 for the wrong one, and
 * moving either constant by one drops the terrain agreement from 60% to 40%.
 * The cross-check is the cursor, which sits on the site it just placed: cell
 * (16,50) comes out at buffer (94,65), which is exactly where $1DC0/$1DC2
 * point.
 *
 * MmTerrainWord's own indexing gives the rest: buffer entry
 * (bx, by) covers tilemap columns 6*bx-6 and rows 3*by-6, which at eight
 * pixels a tile is 48*bx-48 and 24*by-48 in world pixels, minus the camera.
 * The check that settles it: the cursor's cell came out at screen x 108, and
 * 108 plus half a cell's 96 pixels is 156 -- the centring offset $9C that
 * Camera_StepTowardCursorX works to.
 *
 * Presentation only, and it follows the canvas: a site beyond the original
 * view carries its bar into the margin. */
enum { kSiteOriginU = 128, kSiteOriginV = -1, kSiteW = 21 };
enum { kClockA = 0x1D99, kClockB = 0x1D9D };      /* one per island */
static const uint8_t kStageWeight[4] = {0, 0x0C, 0x10, 0x20};   /* by stage */
/* An upgrade is not a three-stage build. Seen in play as the bar sitting
 * at 100% on a freshly started one, and a save state taken at that moment
 * says why: the record reads stage **14**, holds it, and finishes when the
 * deadline passes -- one phase, no stages. Stage 14 fell into site_fill's
 * "not 1 to 3" arm, which returned a full bar.
 *
 * The phase's length is not in hand. Measured on that state -- type $53,
 * build time 25, 693 ticks to go the moment it started -- it is 25 * $1C,
 * and that is one sample, so the estimate corrects itself: a remaining time
 * longer than the estimate becomes the length. The bar can therefore read
 * low on an upgrade that runs longer, and never reads finished while it
 * is not. */
enum { kUpgradeWeight = 0x1C };
/* The build-time table, found the same way and for the same reason.
 *
 * `$02:FCA4` in the original; the Enhanced hack moved it, like everything
 * else in bank `$02`, and reading the original offset there returns zeros --
 * so every site bar computed a zero build time. Its own run of values is
 * the signature: types `$3D` to `$4A` read 15, 25, 25, 25, 20, 0, 0, 0, 3,
 * 20, 26, 255, 12, 14, and the 255 is the ICBM's, the only one in the
 * table. The contents are identical in both ROMs; only the address moved
 * (by $55, as it happens, the same as the rate table). */
static size_t build_times_off(const MmRenderer *r) {
  static const uint8_t sig[] = {
    15,0, 25,0, 25,0, 25,0, 20,0, 0,0, 0,0, 0,0,
    3,0, 20,0, 26,0, 255,0, 12,0, 14,0 };
  static size_t found = (size_t)-2;
  if (found != (size_t)-2) return found;
  found = (size_t)-1;
  if (r->rom && r->rom_size > sizeof sig) {
    for (size_t i = 0; i + sizeof sig <= r->rom_size; i++) {
      if (memcmp(r->rom + i, sig, sizeof sig) != 0) continue;
      found = i - 0x3Du * 2u;              /* the signature starts at type $3D */
      if (i >= 0x010000u && i < 0x018000u) break;   /* bank $02 wins */
    }
  }
  return found;
}

static uint32_t dimmed(const Ppu *p, uint32_t rgb);

/* ── the HUD's dither ──
 *
 * The panels are drawn as a chequerboard of the panel colour and whatever is
 * behind them -- a 50% dither, which a CRT's phosphors and a composite signal
 * blend into half transparency. On anything sharper it stays a chequerboard,
 * and this canvas is as sharp as the window it is shown in.
 *
 * Averaging the two is what the monitor used to do, and the second colour is
 * already in the picture: in a chequerboard the pixel beside an inked one
 * holds the background. So nothing has to be reconstructed, only read.
 *
 * It happens as a pass over the finished row rather than while drawing, and
 * that was the second attempt. Per pixel there are three places that put HUD
 * on the canvas -- the panels in the view, the group moved to the canvas
 * edge, and the bar repeated across the margin -- each knowing a different
 * BG3 coordinate, and each got it a little wrong: a violet hem around the
 * letters, or the outer rows of a field left chequered. By the time the row
 * is finished all three have written their pixels and the chequerboard is
 * plainly what it is: colours that alternate.
 *
 * A pixel is blended when it differs from the pixels across and above it,
 * matches them diagonally, and at least one of the three is a pixel the row
 * gave to the HUD. That last condition keeps it off the game's own dithered
 * art, which is not HUD and is left alone. */
static uint32_t mix_half(uint32_t a, uint32_t b) {
  return (((((a >> 16) & 255) + ((b >> 16) & 255)) / 2) << 16) |
         (((((a >> 8) & 255) + ((b >> 8) & 255)) / 2) << 8) |
         ((((a & 255) + (b & 255)) / 2));
}

/* The screen's half-transparency, and where it actually is.
 *
 * It is not the panels: those are opaque, a solid $000073 with the text on
 * top. It is their *edges* -- one pixel line where the panel colour and the
 * terrain behind it alternate, which a CRT averages into a soft border and a
 * flat panel shows as a chequerboard:
 *
 *     000073 428c10 000073 529c21 000073 428c10 000073 529c21   (panel top)
 *     000073 000073 000073 000073 000073 000073 000073 000073   (panel body)
 *
 * So the thing to look for is a long alternation along a line, and the
 * length is what tells it from everything else that alternates by a pixel: a
 * letter's diagonal stroke, the strokes in BASE NO, the Y in ENERGY, the
 * icons of the build menu. Those break after two or three, panel edges run
 * for the panel's whole width. Seen in play as exactly that -- the text came
 * out fringed and the icons blurred -- when this was a test on single
 * pixels. */
enum { kRunMin = 6 };                   /* eleven pixels of alternation */

static void dither_line(const uint32_t *px, int n, ptrdiff_t step,
                        uint8_t *field, ptrdiff_t fstep) {
  for (int i = 1; i + 1 < n; i++) {
    const uint32_t c = px[i * step];
    if (c == px[(i - 1) * step] || c == px[(i + 1) * step]) continue;
    if (field[i * fstep]) continue;
    int end = i;
    while (end + 2 < n && px[(end + 2) * step] == c &&
           px[(end + 1) * step] != c)
      end += 2;
    if ((end - i) / 2 + 1 < kRunMin) continue;
    for (int k = i; k <= end; k += 2) field[k * fstep] = 1;
  }
}

/* Is this pixel a lattice place at all: the same colour as one already in
 * the field, and different from the pixels beside it in at least one
 * direction. The second half is what keeps the growth out of the panel's
 * solid interior, which is the same colour as the lattice. */
/* The blend counts only pixels the HUD actually drew. A pixel merely inside
 * a HUD region -- the gap between two icons of the menu column -- is
 * something the bars must not cover but is not the panel's own ink. */
static bool is_ink(const uint8_t *m, size_t i) { return m[i] == kHudInk; }

static bool lattice_like(const uint32_t *src, const uint8_t *m, size_t i,
                         int x, int y, int w, int h, uint32_t c) {
  if (src[i] != c || !is_ink(m, i)) return false;
  const bool hx = x > 0 && x + 1 < w && src[i - 1] != c && src[i + 1] != c;
  const bool vy = y > 0 && y + 1 < h &&
                  src[i - (size_t)w] != c && src[i + (size_t)w] != c;
  return hx || vy;
}

/* Grow the field along the lattice, so the stretch a word sits in is
 * carried by the stretches above and below it.
 *
 * A run stops at the first letter, so on a panel that has text on it the
 * open stretches came out blended and everything around a word did not --
 * the patchy DEPLOY THE BASES seen in play. Bridging the gap inside the
 * run would reach too far: the build menu's icons and the TIMER bar have
 * short regular patterns that would pass as dither.
 *
 * Growing from a run instead keeps the evidence where it was found. A pixel
 * joins when a neighbour two places away along the lattice, or one place
 * diagonally, is already in and carries the same colour. Icons have no run
 * to grow from, so nothing reaches them. One forward and one backward pass
 * spread it across the canvas in both directions. */
/* Only the HUD's own ink can grow, and it is a small part of a wide canvas:
 * the two sweeps were walking all 153k pixels of it to find the 15k or so
 * that qualify. `ink` is that list, built once by the caller in one
 * sequential scan, in row-major order so the forward sweep reads it forwards
 * and the backward one reads it backwards -- which is the order the sweeps
 * need, and why a list works here at all. */
static void grow_field(const uint32_t *src, const uint8_t *m, uint8_t *f,
                       int w, int h, const int32_t *ink, size_t nink) {
  for (int pass = 0; pass < 2; pass++) {
    /* The row is followed along the list rather than divided out of every
     * entry: the list is in row order, forwards or backwards. */
    int y = pass ? h - 1 : 0;
    size_t row0 = (size_t)y * w;
    for (size_t t = 0; t < nink; t++) {
      const size_t i = (size_t)ink[pass ? nink - 1 - t : t];
      if (pass) while (i < row0) { row0 -= (size_t)w; y--; }
      else while (i >= row0 + (size_t)w) { row0 += (size_t)w; y++; }
      const int x = (int)(i - row0);
      {
        if (f[i] || !is_ink(m, i)) continue;
        static const int dx[4] = {-2, 2, -1, 1};
        static const int dy[4] = {0, 0, -1, 1};
        for (int k = 0; k < 4; k++) {
          const int nx = x + dx[k], ny = y + (dy[k] ? dy[k] : 0);
          const int mx = dy[k] ? x + dx[k] : x, my = dy[k] ? y + dy[k] : y;
          const int ax = dy[k] ? mx : nx, ay = dy[k] ? my : ny;
          if (ax < 0 || ax >= w || ay < 0 || ay >= h) continue;
          const size_t j = (size_t)ay * w + ax;
          if (!f[j]) continue;
          if (lattice_like(src, m, i, x, y, w, h, src[j])) { f[i] = 1; break; }
        }
      }
    }
  }
}

/* ── where the HUD is ──
 *
 * Everything smooth_hud_canvas changes is a pixel of the HUD's own ink or one
 * beside it, and everything it reads to decide is at most two pixels from
 * ink: the blend looks one place across, the growth two along and one
 * diagonally, the rounds and the stroke search start from ink. But the passes
 * walked the whole canvas, and on a wide one the ink is a band or two in
 * 150k-350k pixels -- on the attack screens it is nothing at all, and the
 * passes still cost 2 ms a frame there.
 *
 * So the canvas is cut into 8x8 blocks, the blocks with ink are marked, and
 * the passes keep to those and the ring of blocks around them (`core`). The
 * one thing that is not local is the dither runs: whether a pixel is lattice
 * depends on the whole alternation it sits in, which can be the width of a
 * panel. A run counts once it has kRunMin places, though, so a segment that
 * reaches kRunReach pixels past the core on both sides decides every core
 * pixel exactly as the whole line would: a run cut short at the segment's
 * edge has still kept at least kRunMin places on the way to the core.
 * `wide`, kWideRings of blocks around the core, holds those segments and the
 * stroke search's reach; the canvas copy and the cleared fields cover it, so
 * every read lands on this frame's data.
 *
 * 16x16 blocks came first and took the attack screens' 2.3 ms to nothing,
 * but the battlefield's frame runs a white line across the whole canvas, and
 * three rows of 16 around it was half the canvas. */
enum { kInkBlock = 8, kInkBlocks = MM_MAX_CANVAS / kInkBlock,
       kRunReach = 2 * kRunMin };
typedef struct { int a, b; } InkSpan;                 /* pixels [a, b) */
typedef struct { int n; InkSpan s[kInkBlocks / 2 + 1]; } InkSpans;

/* The ink the canvas drew this frame, in row-major order, and the blocks it
 * is in. */
static size_t collect_ink(const uint8_t *m, int w, int h, int32_t *out,
                          uint8_t *blocks, int bw) {
  /* Eight mask bytes at a time: most of a wide canvas is not ink, and a word
   * with no byte equal to kHudInk is passed over whole. */
  const uint64_t ones = 0x0101010101010101ull, highs = 0x8080808080808080ull;
  size_t k = 0;
  for (int y = 0; y < h; y++) {
    const uint8_t *row = m + (size_t)y * w;
    uint8_t *brow = blocks + (size_t)(y / kInkBlock) * bw;
    for (int x = 0; x < w; x += 8) {
      const int end = x + 8 <= w ? x + 8 : w;
      if (end - x == 8) {
        uint64_t v;
        memcpy(&v, row + x, 8);
        v ^= ones * kHudInk;                     /* ink bytes become zero */
        if (!((v - ones) & ~v & highs)) continue;
      }
      for (int e = x; e < end; e++) {
        if (row[e] != kHudInk) continue;
        out[k++] = (int32_t)((size_t)y * w + e);
        brow[e / kInkBlock] = 1;
      }
    }
  }
  return k;
}

static int cmp_index(const void *a, const void *b) {
  const int32_t x = *(const int32_t *)a, y = *(const int32_t *)b;
  return x < y ? -1 : x > y;
}

/* A block and the eight around it. */
static void grow_blocks(const uint8_t *in, uint8_t *out, int bw, int bh) {
  for (int by = 0; by < bh; by++)
    for (int bx = 0; bx < bw; bx++) {
      uint8_t on = 0;
      for (int yy = by - 1; yy <= by + 1 && !on; yy++)
        for (int xx = bx - 1; xx <= bx + 1 && !on; xx++)
          if (yy >= 0 && yy < bh && xx >= 0 && xx < bw) on = in[yy * bw + xx];
      out[by * bw + bx] = on;
    }
}

/* The marked blocks of one line of blocks as pixel spans along it, each
 * widened by `pad` and clipped to [0, n), joined where they meet. */
static void block_spans(const uint8_t *on, ptrdiff_t step, int nb, int n,
                        int pad, InkSpans *out) {
  out->n = 0;
  for (int b = 0; b < nb; b++) {
    if (!on[b * step]) continue;
    int e = b;
    while (e + 1 < nb && on[(e + 1) * step]) e++;
    int a = b * kInkBlock - pad, z = (e + 1) * kInkBlock + pad;
    if (a < 0) a = 0;
    if (z > n) z = n;
    if (out->n && a <= out->s[out->n - 1].b) out->s[out->n - 1].b = z;
    else out->s[out->n++] = (InkSpan){a, z};
    b = e;
  }
}

/* ── the build pace, on the info screen ──
 *
 * The info window names a factory's effect as "BUILDING PACE UP" without
 * saying what the pace is. The number is exact. Factory_BuildRateMult
 * ($00:D0FF) counts type $40 on a side, clamps the count to four, and
 * indexes $02:F8E6 -- 256, 384, 512, 640, 768, which is 1.0x to 3.0x in
 * 8.8 fixed point -- into the per-island build clocks at $1D99 and $1D9D.
 * Measured against a save state with six factories: the player's clock
 * advances 2.94 ticks a frame against the enemy's 0.98, and the table says
 * 3.00x.
 *
 * A font of this renderer's own would look out of place and sit over the
 * lines of every other unit's window. So it is written the way the game
 * writes: the window's own tiles, in its own last line, and only when the
 * window is a factory's.
 *
 * The encoding is the game's (tools/dump_text.py, and the tilemap read
 * back here): A-Z are tiles $1E-$37, the digits $02-$0B, space $01, colon
 * $A9. The window's lines sit at tile rows 2 (the name), 4, 6 and 7, and
 * the attribute word is taken from the text already on the line so the
 * colour and priority are whatever the game chose.
 *
 * Presentation only: VRAM is read, never written. */
enum { kFactoryType = 0x40 };
/* Where the factory rate table is.
 *
 * `$02:F8E6` in the original. RedMage77's Enhanced hack rewrote bank `$02`
 * and moved it to `$02:F93B`, so reading the original offset there returned
 * other data -- seen in play as the info window quoting an absurd pace. The
 * contents are the same in both, so nothing about the hack changed the
 * rates; only the address moved.
 *
 * The table is its own signature -- 256, 384, 512, 640, 768 as
 * little-endian words -- so it is searched for once rather than written
 * down twice. Both ROMs also carry that byte sequence in bank `$00`; bank
 * `$02` is where each keeps the real one, so a match there wins. */
static size_t rate_table_off(const MmRenderer *r) {
  static const uint8_t sig[10] = {0x00, 0x01, 0x80, 0x01, 0x00, 0x02,
                                  0x80, 0x02, 0x00, 0x03};
  static size_t found = (size_t)-2;
  if (found != (size_t)-2) return found;
  found = (size_t)-1;
  if (r->rom && r->rom_size > sizeof sig) {
    for (size_t i = 0; i + sizeof sig <= r->rom_size; i++) {
      if (memcmp(r->rom + i, sig, sizeof sig) != 0) continue;
      found = i;
      if (i >= 0x010000u && i < 0x018000u) break;   /* bank $02 wins */
    }
  }
  return found;
}
enum { kGlyphSpace = 0x01, kGlyphColon = 0xA9, kGlyphDigit0 = 0x02,
       kGlyphA = 0x1E, kInfoNameRow = 2, kInfoLastRow = 7, kInfoTextCol = 13 };

/* The tilemap word a text layer shows at tile (tx, ty), scroll included. */
static unsigned text_word(const Ppu *p, int layer, int tx, int ty) {
  const int sx = (tx * 8 + p->hScroll[layer]) & 0x3ff;
  const int sy = (ty * 8 + p->vScroll[layer] + 1) & 0x3ff;
  unsigned adr = PPU_bgTilemapAdr(p, layer);
  if ((sx >> 3) & 32) adr += 0x400;
  if ((sy >> 3) & 32) adr += PPU_bgTilemapWider(p, layer) ? 0x800 : 0x400;
  return p->vram[(adr + (((sy >> 3) & 31) << 5) + ((sx >> 3) & 31)) & 0x7fff];
}

static char glyph_char(unsigned tile) {
  if (tile >= kGlyphA && tile < kGlyphA + 26) return (char)('A' + tile - kGlyphA);
  if (tile >= kGlyphDigit0 && tile < kGlyphDigit0 + 10)
    return (char)('0' + tile - kGlyphDigit0);
  return ' ';
}

static unsigned char_glyph(char c) {
  if (c >= 'A' && c <= 'Z') return (unsigned)(kGlyphA + (c - 'A'));
  if (c >= '0' && c <= '9') return (unsigned)(kGlyphDigit0 + (c - '0'));
  return c == ':' ? kGlyphColon : kGlyphSpace;
}

/* One 4bpp tile of the text layer, drawn where the layer would draw it.
 * Colour index 0 is the layer's transparency, so it is left alone. */
static void draw_text_tile(MmRenderer *r, const Ppu *p, int tx, int ty,
                           unsigned tile, unsigned attr) {
  const MmViewport *v = &r->view;
  const unsigned base = PPU_bgTileAdr(p, 0) + (tile & 0x3ff) * 16;
  const unsigned pal = ((attr >> 10) & 7) * 16;
  for (int row = 0; row < 8; row++) {
    const unsigned lo = p->vram[(base + row) & 0x7fff];
    const unsigned hi = p->vram[(base + 8 + row) & 0x7fff];
    for (int col = 0; col < 8; col++) {
      const int bit = 7 - col;
      const unsigned ci = ((lo >> bit) & 1) | (((lo >> (bit + 8)) & 1) << 1) |
                          (((hi >> bit) & 1) << 2) | (((hi >> (bit + 8)) & 1) << 3);
      if (!ci) continue;
      const int px = v->core_x + tx * 8 + col, py = v->core_y + ty * 8 + row;
      if (px < 0 || px >= v->width || py < 0 || py >= v->height) continue;
      r->pixels[(size_t)py * v->width + px] = color(p, pal + ci);
    }
  }
}

static void draw_build_pace(MmRenderer *r, const Ppu *p, const uint8_t *ram) {
  if (r->mode != kModeInfoMap || !r->rom) return;
  /* Only a factory's window: the pace belongs to what the player is
   * reading about, and every other unit's window has its own last line. */
  static const char kName[] = "FACTORY";
  for (int i = 0; kName[i]; i++)
    if (glyph_char(text_word(p, 0, 10 + i, kInfoNameRow) & 0x3ff) != kName[i])
      return;
  int n = 0;
  for (int k = 0; k < 256; k++) {
    const size_t rec = kRecords + (size_t)k * 64;
    if (!(u16(ram, rec) & 0x7fff)) continue;
    if (u16(ram, rec + 2) != kFactoryType) continue;
    if ((int)u16(ram, rec + 6) < 32) continue;     /* the player's island */
    n++;
  }
  const int clamped = n > 4 ? 4 : n;
  const size_t base = rate_table_off(r);
  if (base == (size_t)-1) return;
  const size_t e = base + (size_t)clamped * 2;
  if (e + 1 >= r->rom_size) return;
  const int mult = r->rom[e] | (r->rom[e + 1] << 8);   /* 8.8 fixed point */
  char text[24];
  snprintf(text, sizeof text, "PACE UP SUM: %d", mult * 100 / 256);
  const unsigned attr = text_word(p, 0, kInfoTextCol, kInfoLastRow) & ~0x3ffu;
  for (int i = 0; text[i] && kInfoTextCol + i < 32; i++)
    draw_text_tile(r, p, kInfoTextCol + i, kInfoLastRow, char_glyph(text[i]), attr);
}

enum { kReach = 8 };   /* how far the search below looks through a stroke */

/* ── the map blur ─────────────────────────────────────────────────────────
 *
 * For the attack screens: load the whole map, draw it, and blur what is
 * outside the window the game itself draws -- and run that blur at fewer
 * frames, so the water animating under it does not shimmer.
 *
 * It replaces the fog out there for those screens. The fog answers a
 * different question -- what colour is a place the reconstruction knows
 * nothing about -- and on the attack map it was answering it over an island
 * the canvas could draw perfectly well, which is what "the buildings on the
 * left are shown as meadow" was.
 *
 * A separable box blur, radius kMapBlurR, over the whole canvas, written
 * back only outside the view: the game's own picture is never touched, and
 * sampling across its edge is what keeps the two from showing a seam.
 *
 * Held for kMapBlurHold frames, and remade at once when the camera moves,
 * because then everything out there has shifted anyway. Water, explosions
 * and the marines walking through the margin are redrawn seven times a
 * second instead of sixty, which is the point. */
enum { kMapBlurHold = 8, kMapBlurSoft = 4, kMapBlurStrong = 14 };

/* The box's mean, `sum / d`, read from a table: three divisions by a number
 * only known at run time, for every pixel of both passes, were most of what
 * the blur cost. A sum is at most 255 * d, so the table is exact. */
static const uint8_t *box_divide(int d) {
  static uint8_t tab[255 * (2 * kMapBlurStrong + 1) + 1];
  static int built = 0;
  if (built != d) {
    for (int s = 0; s <= 255 * d; s++) tab[s] = (uint8_t)(s / d);
    built = d;
  }
  return tab;
}

/* Both passes are pieces for the threads: across, a row each; down, a band
 * of columns each, with its own running sums. */
typedef struct { const uint32_t *src; uint32_t *dst; int w, h, rad; } BoxJob;
enum { kBlurRows = 8, kBlurCols = 64 };   /* per piece, at least */

static void blur_across(void *job, int ya, int yb) {
  const BoxJob *bj = (const BoxJob *)job;
  const uint32_t *src = bj->src;
  uint32_t *dst = bj->dst;
  const int w = bj->w, rad = bj->rad;
  const uint8_t *div = box_divide(2 * rad + 1);
  for (int line = ya; line < yb; line++) {
    const uint32_t *s = src + (size_t)line * w;
    uint32_t *o = dst + (size_t)line * w;
    int sr = 0, sg = 0, sb = 0;
    for (int k = -rad; k <= rad; k++) {
      const uint32_t c = s[k < 0 ? 0 : k >= w ? w - 1 : k];
      sr += (c >> 16) & 255; sg += (c >> 8) & 255; sb += c & 255;
    }
    for (int i = 0; i < w; i++) {
      o[i] = (uint32_t)div[sr] << 16 | (uint32_t)div[sg] << 8 | div[sb];
      const int ai = i - rad, bi = i + rad + 1;
      const uint32_t a = s[ai < 0 ? 0 : ai];
      const uint32_t b = s[bi >= w ? w - 1 : bi];
      sr += (int)((b >> 16) & 255) - (int)((a >> 16) & 255);
      sg += (int)((b >> 8) & 255) - (int)((a >> 8) & 255);
      sb += (int)(b & 255) - (int)(a & 255);
    }
  }
}

/* The same box down the columns -- carried a row at a time, a running sum
 * per column, rather than a column at a time. Walking a column put the
 * canvas's pitch between every two reads; the sums are whole numbers, so the
 * order they are added in changes nothing. */
static void blur_down(void *job, int xa, int xb) {
  const BoxJob *bj = (const BoxJob *)job;
  const uint32_t *src = bj->src;
  uint32_t *dst = bj->dst;
  const int w = bj->w, h = bj->h, rad = bj->rad;
  const uint8_t *div = box_divide(2 * rad + 1);
  int sr[MM_MAX_CANVAS], sg[MM_MAX_CANVAS], sb[MM_MAX_CANVAS];
  for (int x = xa; x < xb; x++) sr[x] = sg[x] = sb[x] = 0;
  for (int k = -rad; k <= rad; k++) {
    const uint32_t *s = src + (size_t)(k < 0 ? 0 : k >= h ? h - 1 : k) * w;
    for (int x = xa; x < xb; x++) {
      sr[x] += (s[x] >> 16) & 255; sg[x] += (s[x] >> 8) & 255; sb[x] += s[x] & 255;
    }
  }
  for (int i = 0; i < h; i++) {
    uint32_t *o = dst + (size_t)i * w;
    const int ai = i - rad, bi = i + rad + 1;
    const uint32_t *a = src + (size_t)(ai < 0 ? 0 : ai) * w;
    const uint32_t *b = src + (size_t)(bi >= h ? h - 1 : bi) * w;
    for (int x = xa; x < xb; x++) {
      o[x] = (uint32_t)div[sr[x]] << 16 | (uint32_t)div[sg[x]] << 8 | div[sb[x]];
      sr[x] += (int)((b[x] >> 16) & 255) - (int)((a[x] >> 16) & 255);
      sg[x] += (int)((b[x] >> 8) & 255) - (int)((a[x] >> 8) & 255);
      sb[x] += (int)(b[x] & 255) - (int)(a[x] & 255);
    }
  }
}

/* The blurred map back into the canvas, rows as pieces for the threads. */
static void blur_back(void *job, int ya, int yb) {
  MmRenderer *r = (MmRenderer *)job;
  const int w = r->view.width;
  for (int y = ya; y < yb; y++) {
    for (int x = 0; x < w; x++) {
      const size_t i = (size_t)y * w + x;
      const uint8_t m = r->hud_mask ? r->hud_mask[i] : 0;
      /* Only what the canvas put there itself, wherever it is.
       *
       * Not the game's own picture, inside the view or out: ground it
       * renders is sharp, and scrolling it out of the window does not make
       * it ours -- seen in play, because the margin was blurring the
       * fight's own ground once the camera moved past it.
       *
       * Not the frame either. It is drawn at the canvas's size out here --
       * the bands, the edge strip, the corner and the TIMER -- and it is
       * furniture, not distance: blurring it took the TIMER away with it. */
      if (m != kHudFilled) continue;
      r->pixels[i] = r->map_blur[i];
    }
  }
}

/* Which tiles of the world the game's own window shows this frame: the
 * 256 x 224 view at the camera the margins are drawn with. Between screens
 * -- anything but an attack screen, or a frame the screen is black -- the
 * record starts again. */
static void mark_seen(MmRenderer *r, const Ppu *p) {
  if (!r->terrain || r->battle || r->split || PPU_forcedBlank(p) ||
      PPU_brightness(p) == 0) {
    memset(r->tile_seen, 0, sizeof r->tile_seen);
    return;
  }
  const int c0 = r->cam_x >> 3, c1 = (r->cam_x + 255) >> 3;
  const int r0 = r->cam_y >> 3, r1 = (r->cam_y + 223) >> 3;
  for (int row = r0 < 0 ? 0 : r0; row <= r1 && row < MM_SEEN_ROWS; row++)
    for (int col = c0 < 0 ? 0 : c0; col <= c1 && col < MM_SEEN_COLS; col++) {
      const size_t bit = (size_t)row * MM_SEEN_COLS + (size_t)col;
      r->tile_seen[bit >> 3] |= (uint8_t)(1u << (bit & 7));
    }
}

static void map_blur_margins(MmRenderer *r, const Ppu *p) {
  const MmViewport *v = &r->view;
  const int w = v->width, h = v->height;
  static int off = -1;                      /* MM_AR_MAPBLUR=0 turns it off */
  if (off < 0) { const char *e = getenv("MM_AR_MAPBLUR"); off = e && *e == '0'; }
  if (off) return;
  if (!r->map_blur || !r->smooth_src) return;
  if (w <= 256 && h <= 224) return;
  const int rad = r->outside == MM_OUTSIDE_STRONG ? kMapBlurStrong
                : r->outside == MM_OUTSIDE_SOFT   ? kMapBlurSoft : 0;
  /* Neither CLEAR nor BLACK has anything to do here. Blacking the whole
   * margin out would take the fight's own ground with it: what the game
   * shows out there may go on being shown. What it means is that nothing is
   * *added*: the margin is drawn from the game's own buffer and what the
   * model drew nothing at stays black. */
  if (!rad) { r->blur_valid = false; return; }
  const bool moved = r->cam_x != r->blur_cam_x || r->cam_y != r->blur_cam_y;
  /* The blur is taken from the canvas as drawn, at this frame's master
   * brightness, so a held one is a held brightness too. Through a fade the
   * margins lagged the picture by up to seven frames and caught up in steps
   * of eight, and on a cut to forced blank the held blur stood on in the
   * black for two frames -- seen in play on the robot's START? YES. A
   * change of brightness remakes it, as a moving camera does. */
  const int bright = PPU_forcedBlank(p) ? -1 : (int)PPU_brightness(p);
  const bool dimmed = bright != r->blur_bright;
  if (rad && (moved || dimmed || !r->blur_valid || ++r->blur_age >= kMapBlurHold)) {
    box_divide(2 * rad + 1);                /* built before the threads read it */
    BoxJob across = {r->pixels, r->smooth_src, w, h, rad};
    MmPoolRun(blur_across, &across, h, kBlurRows);
    BoxJob down = {r->smooth_src, r->map_blur, w, h, rad};
    MmPoolRun(blur_down, &down, w, kBlurCols);
    r->blur_cam_x = r->cam_x;
    r->blur_cam_y = r->cam_y;
    r->blur_bright = bright;
    r->blur_age = 0;
    r->blur_valid = true;
  }
  MmPoolRun(blur_back, r, h, kBlurRows);
}

/* The blend's passes that each row, or each column of blocks, does on its
 * own -- pieces for the threads. What crosses rows (the growth, the rounds,
 * the search through a stroke) stays on the caller, in order. */
typedef struct {
  MmRenderer *r;
  uint32_t *src;
  uint8_t *fh, *fv, *blended;
  int w, h;
  const InkSpans *core, *runs, *wide, *cols;
} SmoothJob;
/* Rows, and columns of blocks, per piece at least. */
enum { kSmoothRows = 8, kSmoothBlockCols = 4 };

/* The canvas as drawn and cleared fields over `wide`, then the runs along
 * each row. */
static void smooth_rows(void *ctx, int ya, int yb) {
  const SmoothJob *j = (const SmoothJob *)ctx;
  MmRenderer *r = j->r;
  const int w = j->w, h = j->h;
  uint32_t *src = j->src;
  uint8_t *fh = j->fh, *fv = j->fv, *blended = j->blended;
  const InkSpans *wide = j->wide, *runs = j->runs;
  (void)h;
  for (int y = ya; y < yb; y++) {
    const InkSpans *s = &wide[y / kInkBlock];
    for (int q = 0; q < s->n; q++) {
      const size_t i = (size_t)y * w + s->s[q].a, len = (size_t)(s->s[q].b - s->s[q].a);
      memcpy(src + i, r->pixels + i, len * sizeof *src);
      memset(fh + i, 0, len);
      memset(fv + i, 0, len);
      memset(blended + i, 0, len);
    }
  }
  for (int y = ya; y < yb; y++) {
    const InkSpans *s = &runs[y / kInkBlock];
    for (int q = 0; q < s->n; q++) {
      const size_t i = (size_t)y * w + s->s[q].a;
      dither_line(src + i, s->s[q].b - s->s[q].a, 1, fh + i, 1);
    }
  }
}

/* The column pass walks a column with the canvas's pitch between its
 * pixels and reads each of them three to five times, which is a cache
 * miss apiece and the whole of what the pass costs. Copying the column
 * into a contiguous buffer first makes that one strided pass instead of
 * five. A block's columns share their segments, so they are copied
 * together, a row of the segment being one read of kInkBlock neighbours;
 * the flags go to a contiguous line as well, and only the ones set are
 * written back, into the field cleared above. */
static void smooth_cols(void *ctx, int bxa, int bxb) {
  const SmoothJob *j = (const SmoothJob *)ctx;
  const int w = j->w;
  const uint32_t *src = j->src;
  uint8_t *fv = j->fv;
  const InkSpans *cols = j->cols;
  uint32_t col[kInkBlock][MM_MAX_CANVAS];
  uint8_t flag[MM_MAX_CANVAS];
  for (int bx = bxa; bx < bxb; bx++) {
    const int x0 = bx * kInkBlock, nx = w - x0 < kInkBlock ? w - x0 : kInkBlock;
    const InkSpans *s = &cols[bx];
    for (int q = 0; q < s->n; q++) {
      const int a = s->s[q].a, len = s->s[q].b - a;
      for (int y = 0; y < len; y++) {
        const uint32_t *row = src + (size_t)(a + y) * w + x0;
        for (int k = 0; k < nx; k++) col[k][y] = row[k];
      }
      for (int k = 0; k < nx; k++) {
        memset(flag, 0, (size_t)len);
        dither_line(col[k], len, 1, flag, 1);
        uint8_t *f = fv + (size_t)a * w + x0 + k;
        for (int y = 0; y < len; y++)
          if (flag[y]) f[(size_t)y * w] = 1;
      }
    }
  }
}

/* The canvas edge is blended too, with the neighbour it has on the other
 * side standing in for the one it has not. Left out, the outermost column
 * and the top row keep their raw chequerboard against a blended
 * surrounding, which reads as a missing line of pixels. */
static void smooth_blend(void *ctx, int ya, int yb) {
  const SmoothJob *j = (const SmoothJob *)ctx;
  MmRenderer *r = j->r;
  const int w = j->w, h = j->h;
  uint32_t *src = j->src;
  uint8_t *fh = j->fh, *fv = j->fv, *blended = j->blended;
  const uint8_t *m = r->hud_mask;
  const InkSpans *core = j->core;
  for (int y = ya; y < yb; y++) {
    const size_t up = (size_t)(y ? y - 1 : y + 1) * w;
    const size_t dn = (size_t)(y + 1 < h ? y + 1 : y - 1) * w;
    const InkSpans *s = &core[y / kInkBlock];
    for (int q = 0; q < s->n; q++)
    for (int x = s->s[q].a; x < s->s[q].b; x++) {
      const size_t i = (size_t)y * w + x;
      const size_t l = (size_t)y * w + (x ? x - 1 : x + 1);
      const size_t rr = (size_t)y * w + (x + 1 < w ? x + 1 : x - 1);
      const size_t u = up + x, d = dn + x;
      /* A lattice pixel blends with whichever side is not the panel. Both
       * sides are checked separately because a letter next to it is HUD
       * too: requiring both would leave an unblended pixel hard against
       * every glyph, which reads as a fringe. */
      uint32_t other;
      const bool ii = is_ink(m, i), il = is_ink(m, l), ir = is_ink(m, rr);
      const bool iu = is_ink(m, u), id = is_ink(m, d);
      /* Both sides must be the picture. A letter beside a lattice pixel is
       * HUD too, and blending against the one free side gives a slightly
       * different colour from its neighbours -- a soft rim a pixel wide
       * around every glyph, seen in play as the font not being clean. Left
       * alone the rim keeps the panel's colour and the letters stay crisp.
 */
      if (fh[i] && ii && !il && !ir) other = mix_half(src[l], src[rr]);
      else if (fv[i] && ii && !iu && !id) other = mix_half(src[u], src[d]);
      else if (fh[l] && fh[rr] && !ii && il && ir && src[l] == src[rr])
        other = src[l];
      else if (fv[u] && fv[d] && !ii && iu && id && src[u] == src[d])
        other = src[u];
      else continue;
      r->pixels[i] = mix_half(src[i], other);
      blended[i] = 1;
    }
  }
}

static void smooth_hud_canvas(MmRenderer *r) {
  const MmViewport *v = &r->view;
  const int w = v->width, h = v->height;
  if (!r->smooth_hud || !r->hud_mask || !r->smooth_src || w < 3 || h < 3)
    return;
  const size_t n = (size_t)w * h;
  uint32_t *src = r->smooth_src;            /* the canvas as it was drawn */
  uint8_t *fh = r->hud_mask + n, *fv = fh + n;
  uint8_t *blended = fv + n;
  /* The blocks with ink, the core around them, and the rings around that
   * which the run segments and the stroke search reach into. No ink, nothing
   * to blend: the attack screens end here. */
  enum { kWideRings = kRunReach / kInkBlock + 1 };  /* 12 px; the search's kReach is 8 */
  const int bw = (w + kInkBlock - 1) / kInkBlock, bh = (h + kInkBlock - 1) / kInkBlock;
  static uint8_t near[4][kInkBlocks * kInkBlocks];
  memset(near[0], 0, (size_t)bw * bh);
  const size_t nink = collect_ink(r->hud_mask, w, h, r->ink, near[0], bw);
  if (!nink) return;
  grow_blocks(near[0], near[1], bw, bh);
  memcpy(near[2], near[1], (size_t)bw * bh);
  for (int ring = 0; ring < kWideRings; ring++) {
    grow_blocks(near[2], near[3], bw, bh);
    memcpy(near[2], near[3], (size_t)bw * bh);
  }
  static InkSpans core[kInkBlocks], runs[kInkBlocks], wide[kInkBlocks], cols[kInkBlocks];
  for (int by = 0; by < bh; by++) {
    block_spans(near[1] + by * bw, 1, bw, w, 0, &core[by]);
    block_spans(near[1] + by * bw, 1, bw, w, kRunReach, &runs[by]);
    block_spans(near[2] + by * bw, 1, bw, w, 0, &wide[by]);
  }
  for (int bx = 0; bx < bw; bx++)
    block_spans(near[1] + bx, bw, bh, h, kRunReach, &cols[bx]);
  SmoothJob job = {r, src, fh, fv, blended, w, h, core, runs, wide, cols};
  MmPoolRun(smooth_rows, &job, h, kSmoothRows);
  MmPoolRun(smooth_cols, &job, bw, kSmoothBlockCols);
  for (int y = 0; y < h; y++) {
    const InkSpans *s = &core[y / kInkBlock];
    for (int q = 0; q < s->n; q++)
      for (size_t i = (size_t)y * w + s->s[q].a; i < (size_t)y * w + s->s[q].b; i++)
        fh[i] |= fv[i];
  }
  grow_field(src, r->hud_mask, fh, w, h, r->ink, nink);
  for (int y = 0; y < h; y++) {
    const InkSpans *s = &core[y / kInkBlock];
    for (int q = 0; q < s->n; q++) {
      const size_t i = (size_t)y * w + s->s[q].a;
      memcpy(fv + i, fh + i, (size_t)(s->s[q].b - s->s[q].a));
    }
  }
  /* Blend only where the panel stands against something that is not the
   * panel. Half-transparency is HUD against the picture behind it, so one
   * lattice is a pixel the row gave to the HUD and the other is not. A
   * pattern with HUD on both sides is the panel's own artwork -- the bars in
   * WAR FUNDS and TIMER, the MAP frame, the build menu's icons -- and
   * blending those blurs things that should stay sharp. */
  const uint8_t *m = r->hud_mask;
  /* What the first pass blends, and the box it blends in. The second pass
   * works outward from these, and taking them here costs nothing: deriving
   * them afterwards meant another sweep of the whole canvas. */
  int bx0 = w, by0 = h, bx1 = -1, by1 = -1;
  /* ... and of those, the ink, in row order: where the rounds start. */
  int32_t *front = r->front, *next = r->front + n;
  size_t nfront = 0;
  /* Blended on the threads, a row at a time (`smooth_blend`); what it
   * blended is then taken in row order, as the loop took it. */
  MmPoolRun(smooth_blend, &job, h, kSmoothRows);
  for (int y = 0; y < h; y++) {
    const InkSpans *s = &core[y / kInkBlock];
    for (int q = 0; q < s->n; q++)
      for (int x = s->s[q].a; x < s->s[q].b; x++) {
        const size_t i = (size_t)y * w + x;
        if (!blended[i]) continue;
        if (is_ink(m, i)) front[nfront++] = (int32_t)i;
        if (x < bx0) bx0 = x;
        if (x > bx1) bx1 = x;
        if (y < by0) by0 = y;
        if (y > by1) by1 = y;
      }
  }

  /* ── and the lattice pixels that stand hard against a letter ──
   *
   * Those are skipped above, on purpose: blending one against the single
   * free side gives it a mix of its own and leaves a soft rim a pixel wide
   * around every glyph, which was seen in play as the font not being clean.
   * Leaving them alone keeps the letters crisp -- and leaves the raw
   * chequerboard beside them, which was then reported as the text still not
   * being clean. Both are true; the label crop that came back has 870 pixels
   * of blended field and 152 of untouched blue and green, and all 152 are
   * against a glyph or the panel's border.
   *
   * Neither mix is what they should carry. The field around them already
   * holds the right colour -- the mean of the panel and what is behind it --
   * so they take it from a neighbour that got one rather than computing a
   * second, slightly different answer. The rim and the chequerboard both go,
   * and the letters are untouched either way.
   *
   * Only pixels the first pass found to be lattice (`fh`/`fv`) and that have
   * the picture on one side and ink on the other. A pattern with ink on both
   * sides is the panel's own artwork -- the bars in WAR FUNDS and TIMER, the
   * MAP frame, the build menu's icons -- and stays exactly as sharp as it
   * was. `done` is taken before the pass so nothing cascades: a pixel copies
   * from the first pass's work, never from this one's. */
  /* MM_AR_NO_GLYPH_EDGE=1 leaves them chequered, which is how the same frame
   * is differenced with this pass and without it. */
  { static int off = -1;
    if (off < 0) { const char *e = getenv("MM_AR_NO_GLYPH_EDGE"); off = e && *e == '1'; }
    if (off) return; }
  uint8_t *done = blended;
  if (bx1 < 0) return;                    /* nothing was blended at all */
  /* The box, with room for the reach of the search below. */
  int x0 = bx0 - kReach, y0 = by0 - kReach;
  int x1 = bx1 + kReach, y1 = by1 + kReach;
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 >= w) x1 = w - 1;
  if (y1 >= h) y1 = h - 1;

  /* Beside a letter: the eight neighbours, four rounds so the colour can be
   * carried a step at a time, stopping early when a round changes nothing.
   *
   * Scattered from the blended pixels rather than gathered at every pixel.
   * Gathering asked all 153600 pixels of a 32:9 canvas which of their eight
   * neighbours was blended, four times over, and cost 4.3 ms a frame --
   * more than the terrain reconstruction and the first blend together.
   * Blended pixels are a few thousand, so the same work runs from them
   * outward and the cost goes with them. `done` carries a 2 for a pixel this
   * round filled, so nothing cascades inside one round. */
  /* And each round starts from what the round before it filled, not from
   * everything filled so far. A pixel from an earlier round has already
   * offered its colour to all eight neighbours: each took it, or is ink of
   * another colour and refuses it for good. So only the newest can still
   * reach anything, and walking the box for the rest -- four rounds and a
   * clean-up sweep each -- was most of what the rounds cost. The front is
   * kept in row order, the order the sweep met it in, because a pixel two
   * of them can reach takes the first one's colour. */
  for (int round = 0; round < 4; round++) {
    size_t nnext = 0;
    for (size_t t = 0; t < nfront; t++) {
      const size_t j = (size_t)front[t];
      const int y = (int)(j / (size_t)w), x = (int)(j % (size_t)w);
      {
        const int uy = y ? y - 1 : y + 1, dy = y + 1 < h ? y + 1 : y - 1;
        const int lx = x ? x - 1 : x + 1, rx = x + 1 < w ? x + 1 : x - 1;
        const size_t around[8] = {
          (size_t)y * w + lx,  (size_t)y * w + rx,
          (size_t)uy * w + x,  (size_t)dy * w + x,
          (size_t)uy * w + lx, (size_t)uy * w + rx,
          (size_t)dy * w + lx, (size_t)dy * w + rx,
        };
        for (int k = 0; k < 8; k++) {
          const size_t i = around[k];
          if (done[i]) continue;
          if (is_ink(m, i) && src[i] != src[j]) continue;
          r->pixels[i] = r->pixels[j];
          done[i] = 2;
          next[nnext++] = (int32_t)i;
        }
      }
    }
    if (!nnext) break;
    /* Settled, and the ink among them is the next front. */
    nfront = 0;
    for (size_t t = 0; t < nnext; t++) {
      done[next[t]] = 1;
      if (is_ink(m, (size_t)next[t])) front[nfront++] = next[t];
    }
    qsort(front, nfront, sizeof *front, cmp_index);
  }

  /* Inside a letter: look for the field *through* the stroke. Only along an
   * axis whose two immediate neighbours are both ink, outward up to eight
   * pixels a side, nearer side first. A stroke of this font is one to three
   * pixels wide, so that crosses it and lands in the field outside.
   *
   * The both-neighbours-ink test is what keeps the search inside the box.
   * Terrain outside a label has the border on one side and more terrain on
   * the other, so no axis qualifies and nothing reaches across -- without
   * it, every box would wear a halo of its own field colour. */
  for (int y = y0; y <= y1; y++) {
    const InkSpans *s = &core[y / kInkBlock];
    for (int q = 0; q < s->n; q++)
    for (int x = s->s[q].a > x0 ? s->s[q].a : x0; x < s->s[q].b && x <= x1; x++) {
      const size_t i = (size_t)y * w + x;
      if (done[i]) continue;
      const bool ii = is_ink(m, i);
      static const int dxs[2] = {1, 0}, dys[2] = {0, 1};
      for (int axis = 0; axis < 2 && !done[i]; axis++) {
        const int ax = dxs[axis], ay = dys[axis];
        if (x - ax < 0 || y - ay < 0 || x + ax >= w || y + ay >= h) continue;
        if (!is_ink(m, (size_t)(y - ay) * w + (x - ax)) ||
            !is_ink(m, (size_t)(y + ay) * w + (x + ax))) continue;
        for (int k = 1; k <= kReach && !done[i]; k++) {
          for (int side = -1; side <= 1; side += 2) {
            const int sx = x + ax * k * side, sy = y + ay * k * side;
            if (sx < 0 || sy < 0 || sx >= w || sy >= h) continue;
            const size_t j = (size_t)sy * w + sx;
            if (!done[j] || !is_ink(m, j)) continue;
            if (ii && src[j] != src[i]) continue;
            r->pixels[i] = r->pixels[j];
            done[i] = 1;
            break;
          }
        }
      }
    }
  }
}

static uint8_t site_fill(const MmRenderer *r, const uint8_t *ram, size_t rec,
                         unsigned stage, int cy) {
  const unsigned type = u16(ram, rec + 2);
  const int steps = stage < 1 ? 0 : stage > 3 ? 3 : (int)stage - 1;
  const size_t table = build_times_off(r);
  const size_t entry = table + (size_t)type * 2;
  if (!r->rom || table == (size_t)-1 || entry + 1 >= r->rom_size || stage < 1)
    return (uint8_t)(steps * kSiteW / 3);
  const int build = r->rom[entry] | (r->rom[entry + 1] << 8);
  if (build <= 0) return (uint8_t)(steps * kSiteW / 3);
  const int clock = (int)u16(ram, cy >= 32 ? kClockB : kClockA);
  const int left = (int16_t)(u16(ram, rec + 0x0A) - clock);   /* ticks to go */
  if (stage > 3) {                       /* an upgrade: one phase, no stages */
    int total = build * kUpgradeWeight;
    if (left > total) total = left;
    if (total <= 0) return 0;
    const int gone = total - (left < 0 ? 0 : left);
    const int px = gone * kSiteW / total;
    return (uint8_t)(px < 0 ? 0 : px > kSiteW ? kSiteW : px);
  }
  int done = 0;
  for (int k = 1; k < (int)stage; k++) done += build * kStageWeight[k];
  const int wait = build * kStageWeight[stage];
  int here = wait - left;
  if (here < 0) here = 0;
  if (here > wait) here = wait;
  const int px = (done + here) * kSiteW / (build * 0x3C);
  return (uint8_t)(px < 0 ? 0 : px > kSiteW ? kSiteW : px);
}

static void collect_sites(MmRenderer *r, const uint8_t *ram) {
  r->nsites = 0;
  /* MM_AR_NO_SITE_BARS=1: draw the frame without them, which is how a
   * report of bars landing where they should not is checked -- the same
   * frame with and without, differenced. */
  { static int off = -1;
    if (off < 0) { const char *e = getenv("MM_AR_NO_SITE_BARS"); off = e && *e == '1'; }
    if (off) return; }
  /* Only where the player is looking at their own island and can act on it.
   * The attack animations draw the same terrain and the same records, but a
   * progress bar over a missile strike is noise. */
  if (!r->terrain) return;
  if (r->mode != kModeBattle && r->mode != kModeDeploy) return;
  for (int k = 0; k < 256 && r->nsites < (int)(sizeof r->sites / sizeof *r->sites); k++) {
    const size_t rec = kRecords + (size_t)k * 64;
    /* Live is "any of bits 0-14", which is the game's own ASL A / BEQ: a site
     * under construction reads $4002, a finished building $8001, and testing
     * bit 15 alone would see only the finished ones. */
    if (!(u16(ram, rec) & 0x7fff)) continue;
    if (u16(ram, rec + 2) >= 0x80) continue;          /* not a placeable type */
    const unsigned stage = u16(ram, rec + 8);
    if (stage >= 0x10) continue;                      /* finished */
    const int cx = (int)u16(ram, rec + 4), cy = (int)u16(ram, rec + 6);
    const int bx = cx - cy + kSiteOriginU, by = cx + cy + kSiteOriginV;
    if (bx < 0 || bx >= 256 || by < 0 || by >= 128) continue;
    const int sx = 48 * bx - 48 - r->cam_x, sy = 24 * by - 48 - r->cam_y;
    struct MmSiteBar *b = &r->sites[r->nsites++];
    b->x = (int16_t)(sx + 48 - kSiteW / 2);           /* centred on the cell */
    b->y = (int16_t)(sy + 20);                        /* above its middle */
    b->fill = site_fill(r, ram, rec, stage, cy);
  }
}

/* A dark track with the elapsed part of the build over it.
 *
 * The screen's own HUD wins. Testing BG3 inside the original view would leave
 * two holes: the panels whose background is not BG3, and the HUD group this
 * renderer moves out to the canvas edge. The row's own mask says it instead,
 * filled where the row was drawn, so it covers the moved group as well as the
 * fixed one. */
static void draw_site_bars(const MmRenderer *r, const Ppu *p, int y, uint32_t *row,
                           int width, int core_x) {
  for (int i = 0; i < r->nsites; i++) {
    const struct MmSiteBar *b = &r->sites[i];
    if (y < b->y || y >= b->y + 4) continue;
    const bool edge = y == b->y || y == b->y + 3;
    for (int x = 0; x < kSiteW; x++) {
      const int cx = core_x + b->x + x;
      if (cx < 0 || cx >= width) continue;
      if (r->hud_row[cx]) continue;       /* the screen's own HUD wins */
      const uint32_t ink = edge ? 0x101010u
                           : x < b->fill ? 0xf0b020u : 0x483828u;
      row[cx] = dimmed(p, ink);
    }
  }
}

static uint32_t dimmed(const Ppu *p, uint32_t rgb) {
  if (PPU_forcedBlank(p)) return 0;
  const unsigned k = PPU_brightness(p);
  const unsigned rr = ((rgb >> 16) & 255) * k / 15, gg = ((rgb >> 8) & 255) * k / 15,
                 bb = (rgb & 255) * k / 15;
  return rr << 16 | gg << 8 | bb;
}

/* Two rows: a dark track with the filled part over it. */
static void draw_hp_bars(const MmRenderer *r, const Ppu *p, int y, uint32_t *core) {
  for (int i = 0; i < r->nbars; i++) {
    const MmHpBar *b = &r->bars[i];
    if (y != b->y && y != b->y + 1) continue;
    const uint32_t full = b->ratio > 50 ? 0x38d838u : b->ratio > 25 ? 0xe8c820u : 0xe83020u;
    for (int x = 0; x < 14; x++) {
      const int sx = b->x + x;
      if (sx < 0 || sx > 255) continue;
      core[sx] = dimmed(p, x < b->fill ? full : 0x202020u);
    }
  }
}

/* ── the world map, in Mode 7 ──
 *
 * The end of a mission zooms out to the globe, and that one is not tilemap at
 * all: BG1 is Mode 7, an affine transform of a 128x128 tile plane. Which
 * makes it the easiest screen in the game to widen -- the transform is a
 * function of the screen position, so a pixel outside the original view is
 * the same arithmetic at a different x. The margins therefore show what the
 * camera would have seen, exactly, with no reconstruction of anything.
 *
 * The sampler is the runtime's own (`snes/mode7_hd.h`), so the matrix, the
 * centre, the flips and the three overflow modes are read the way the PPU
 * reads them, per line, which is what lets an HDMA-driven zoom work.
 *
 * What the margins may not do is repeat the world. The map is about 230
 * texels across and the plane is 1024, and the game has filled the rest of
 * the tilemap with copies of it -- which costs it nothing, since 256 pixels
 * of the plane never reach them. A 684-pixel canvas does reach them, and the
 * world stood three times side by side.
 *
 * So the margins are held to the part of the plane the game has shown: the
 * union of the view's own footprint, line by line, for as long as this screen
 * has been up. The screen zooms in, so the widest moment is the first one and
 * the map's extent is known from it; as the zoom closes in, the margins keep
 * showing the map around the view, and never a second copy of it. Outside
 * that the canvas is the backdrop -- more room, not more world. */
static void m7_shown(MmRenderer *r, const SnesMode7HdTransform *t) {
  const double u0 = t->origin_x, u1 = t->origin_x + 255 * t->step_x;
  const double v0 = t->origin_y, v1 = t->origin_y + 255 * t->step_y;
  const double box[4] = {u0 < u1 ? u0 : u1, u0 < u1 ? u1 : u0,
                         v0 < v1 ? v0 : v1, v0 < v1 ? v1 : v0};
  /* A jump means a different screen, not a wider view of this one. The
   * victory sequence runs three Mode 7 scenes without ever leaving mode 7 --
   * one at u -322..-90, then the map at 12..243, then 0..255 -- and taking
   * the union of those spans 577 texels of a plane whose map is about 230
   * wide, which put a second copy of the world in the left margin.
   * Overlapping footprints are the same screen zooming or panning; disjoint
   * ones start again. */
  if (r->m7_known &&
      (box[1] < r->m7_box[0] || box[0] > r->m7_box[1] ||
       box[3] < r->m7_box[2] || box[2] > r->m7_box[3]))
    r->m7_known = false;
  if (!r->m7_known) {
    memcpy(r->m7_box, box, sizeof box);
    r->m7_known = true;
    return;
  }
  if (box[0] < r->m7_box[0]) r->m7_box[0] = box[0];
  if (box[1] > r->m7_box[1]) r->m7_box[1] = box[1];
  if (box[2] < r->m7_box[2]) r->m7_box[2] = box[2];
  if (box[3] > r->m7_box[3]) r->m7_box[3] = box[3];
}

static uint32_t mode7_pixel(const Ppu *p, const SnesMode7HdTransform *t,
                            int sx, uint32_t obj, const double *box) {
  if (box) {
    const double u = t->origin_x + sx * t->step_x;
    const double v = t->origin_y + sx * t->step_y;
    if (u < box[0] || u > box[1] || v < box[2] || v > box[3])
      return composite(p, 0, 5, 0, 5, sx);
  }
  const unsigned ci = (p->screenEnabled[0] & 1)
                          ? SnesMode7HdSample(t, p->vram, (double)sx, 0.0)
                          : 0;
  unsigned pick[2] = {0, 0};
  int from[2] = {5, 5};
  for (int screen = 0; screen < 2; screen++) {
    if (ci && (p->screenEnabled[screen] & 1)) {
      pick[screen] = ci;
      from[screen] = 0;
    }
    const unsigned obj_ci = obj & 0xffff;
    if (obj_ci && (p->screenEnabled[screen] & 0x10)) {
      pick[screen] = obj_ci;              /* sprites are over Mode 7's plane */
      from[screen] = obj_ci >= 192 ? 4 : 6;
    }
  }
  return composite(p, pick[0], from[0], pick[1], from[1], sx);
}

/* ── the attack and info maps ──────────────────────────────────────────────
 *
 * BG2 is a 512-pixel plane holding both islands side by side, and confirming
 * with B pans it from one to the other. The margins show that plane at its
 * true, unwrapped position: during the pan the other island slides in from the
 * side it really lies on, and at rest a margin shows what is really beside the
 * view. Beyond the plane's two edges -- where the hardware would wrap round to
 * the far side and show an island a second time -- there is open water, taken
 * from the plane's first sixteen columns so it stays in step with the
 * eight-pixel water grid.
 *
 * Repeating the view's own edge columns instead would hold still, but during
 * the pan the edge columns cross the islands, and the repeat would smear
 * slices of them across the margins.
 *
 * Only rows where the map itself reaches the view's edge are continued. The
 * panel at the top covers the edge with BG1 and BG3, and those rows stay
 * black. The test is the picture itself: a row is map where its left-edge
 * pixel is exactly BG2's. */
static unsigned bg_plane_index4(const Ppu *p, int layer, int px, int py) {
  const int wide = PPU_bgTilemapWider(p, layer) ? 512 : 256;
  if (px < 0 || px >= wide) px &= 15;             /* open water beyond the plane */
  const int tx = px >> 3, ty = (py & 0x3ff) >> 3;
  unsigned adr = PPU_bgTilemapAdr(p, layer);
  if (tx & 32) adr += 0x400;
  if ((ty & 32) && PPU_bgTilemapHigher(p, layer))
    adr += PPU_bgTilemapWider(p, layer) ? 0x800 : 0x400;
  const unsigned word = p->vram[(adr + ((ty & 31) << 5) + (tx & 31)) & 0x7fff];
  return tile_pixel4(p, word, PPU_bgTileAdr(p, layer), px, py);
}

static void map_row(MmRenderer *r, const Ppu *p, int y, const uint32_t *native_row) {
  const MmViewport *v = &r->view;
  uint32_t *out = r->pixels + (size_t)(y + v->core_y) * v->width;
  const bool in_core_rows = y >= 0 && y < 224;
  /* The map fades in under a mosaic, and the margins have to block up with
   * it: they were still sharp beside a blocked-up view. Same convention as
   * the battlefield's -- the PPU's blocks go by line, one more than the row,
   * and the horizontal blocks are aligned to screen column 0, which the
   * margins simply continue. */
  const int mosaic = PPU_mosaicSize(p);
  const bool blocked = mosaic > 1 && PPU_mosaicEnabled(p, 1);
  const int row = !blocked ? y : MmNativeMosaicStart(y + 1) - 1;
  const bool map = in_core_rows && (p->screenEnabled[0] & 2) &&
                   native_row[0] == color(p, bg_index4(p, 1, 0, row));
  const int plane_x0 = p->hScroll[1] & 0x1ff;    /* the view's left edge in the plane */
  const int plane_y = row + p->vScroll[1] + 1;
  for (int x = 0; x < v->width; x++) {
    const int local = x - v->core_x;
    if (in_core_rows && local >= 0 && local < 256) { out[x] = native_row[local]; continue; }
    const int col = blocked ? mosaic_floor(local, mosaic) : local;
    out[x] = map ? color(p, bg_plane_index4(p, 1, plane_x0 + col, plane_y)) : 0;
  }
  if (in_core_rows && r->nbars) draw_hp_bars(r, p, y, out + v->core_x);
}

/* ── the world beyond the map ──
 *
 * Seen in play at 32:9: past the island's ocean the canvas turns black, and
 * further out the reconstruction picks up the far side of the world -- the
 * other island -- sharply enough to read as a second map. The map there
 * instead of the black and that stray data, with a blur over it.
 *
 * A row therefore keeps its reconstruction only as far as it runs unbroken
 * from the view's edge outward; from the first gap on, the row is beyond the
 * map. Rows with no view in them (above and below a tall canvas) count outward
 * from where the view's middle would be.
 *
 * The void inside the original view is filled too, as far as it reaches in
 * from the view's edges: the sky above the island and the ground below it are
 * the same nothing as the space beyond them. Whatever the game leaves at the
 * backdrop is fog, however much of it there is -- black bands across a fogged
 * canvas were seen in play three times, once for a picture that had gone
 * almost entirely empty, so there is no threshold on it any more.
 *
 * What fills it is the canvas itself. The kept pixels are averaged into cells
 * of kFieldCell pixels -- coarse on purpose, so that scrolling does not drag
 * recognisable shapes through the fog -- the cells with nothing in them take
 * their colour from
 * their settled neighbours in a forward and a backward sweep until the field
 * is closed, three box blurs soften it, and each pixel beyond the map reads it
 * back bilinearly. Ocean fades outward into out-of-focus water, land into a
 * green haze, and the far island is gone.
 *
 * The field is held from frame to frame and creeps towards each new one by
 * kFieldCreep, so the water's own animation, the explosions and everything
 * else moving on the island no longer flicker through the fog. A new screen
 * starts it afresh, or the last screen's colours would bleed into the first
 * frames of the next.
 *
 * Presentation only; the game's own 256x224 picture is never touched. */
enum { kMapPixel = 0, kVoidPixel = 1, kDrawnPixel = 3 };

/* The water, and everything else that repeats, is already paid for once.
 *
 * The water is a short loop of a few tiles, so render it once and copy it.
 * Built and measured -- a table keyed on both layers' tile words, the row
 * within each tile and the side of the colour window, holding the eight
 * finished colours -- and it is a **loss**: 10.1 ms/frame on the
 * battlefield against 8.9 without it.
 *
 * The reason is that the saving was already taken. `tile_row4` decodes a
 * tile row once for its eight pixels and the word cache hands it back on a
 * compare, and `composite` is memoised for the frame, so a repeated tile
 * costs a handful of compares and a table read per pixel either way. What
 * the run added on top -- its own key, its hash, an entry that does not fit
 * in L1 -- cost more than the composing it skipped. Tried at 1024 entries
 * and at 128, cleared by walking it and by a generation counter.
 *
 * Kept here because the idea is a good one and the next person will have it
 * too; the measurement is the answer, not the reasoning. */

/* The last terrain_pixel's note, for the canvas pixel it is drawn at:
 * native (local, y). */
static void hd_note(MmRenderer *r, int local, int y) {
  const MmViewport *v = &r->view;
  const int x = local + v->core_x, cy = y + v->core_y;
  if (x < 0 || x >= v->width || cy < 0 || cy >= v->height) return;
  MmNativeNote *n = &r->hd_notes[(size_t)cy * v->width + x];
  *n = s_hd_note;
  n->frame = r->hd_frame;
}

static uint32_t margin_pixel(MmRenderer *r, const Ppu *p, const uint8_t *ram,
                             int local, int y, uint8_t *beyond) {
  bool empty = false;
  /* Outside the view the whole island is drawn, including the part an attack
   * clears out of its buffer. Inside it the live buffer only -- except where
   * the caller has asked for the island there as well, which is the game's
   * own black during a fight. See `s_iso`.
   *
   * BLACK takes none of it: what the game's buffer holds is what is drawn,
   * so the part of the island the fight is not in stays black, which is what
   * that setting is for. */
  const bool outside = local < 0 || local >= 256 || y < r->view.core_y ||
                       y >= r->view.core_y + 224;
  s_iso = (outside || s_iso_any) &&
                  (r->outside != MM_OUTSIDE_BLACK || island_is_ours(r, ram))
              ? r->iso_full : NULL;
  /* The attack screens only, where the map blur runs: everywhere else the
   * record is empty, and every margin pixel would count as filled -- which
   * the site bars, for one, read as HUD and keep off. */
  s_seen = s_iso && r->terrain && !r->battle && !r->split ? r->tile_seen : NULL;
  const uint32_t c = terrain_pixel(p, ram, r->cam_x, r->cam_y, local, y,
                                   sprite_at(r, p, local, y), &empty);
  if (s_hd_on) hd_note(r, local, y);
  /* Nothing drawn out here is the game's either, so the blur may have it. */
  if (empty) s_terrain_filled = true;
  s_iso = NULL;
  s_seen = NULL;
  /* Always, not only outside the view's columns.
   *
   * A test of `local < 0 || local >= 256` would hold for every margin pixel
   * on a *wide* canvas and for none on a tall, narrow one -- a portrait
   * window at Fit is 256 across, so every pixel of the rows above and below
   * the view has a local inside the view's columns and the mark would never
   * be written. Whatever the previous row left would stand, and the fog
   * would read it as map: the blur missing above and below. The callers
   * that know better overwrite it straight after. */
  *beyond = empty ? kVoidPixel : kMapPixel;
  return c;
}

/* The frame at the canvas's size: the one place that decides what a pixel
 * outside the playfield is. Returns false for anything it does not own.
 *
 * Outside the outline the view's own content is anchored to the nearest edge
 * -- the bands to top and bottom, the border to the right, the corner's
 * hatching and the TIMER to the bottom right -- so the frame's furniture
 * travels with the corner it belongs to. Whatever that leaves bare is the
 * blue over the picture, which is what the view's own border is.
 *
 * Inside the outline nothing of the frame is drawn at all: the playfield gets
 * no colour. */
/* Which of the view's own frame the canvas has taken elsewhere, and so must
 * not leave standing where the game drew it: the right-hand edge strip and
 * the lower-right corner once there is width to move them into, the bottom
 * bands and the corner once there is height. Everything else of the view is
 * the view's own to draw. */
static bool native_moved(const MmViewport *v, int local, int localy) {
  const bool wedge = localy >= kVSplit && local > 586 - 2 * localy;
  if (v->width > 256 && (wedge || local >= 249)) return true;
  if (v->height > 224 && (localy >= kThinBottomStart || wedge)) return true;
  return false;
}

/* The lower-right corner, the one piece of the frame that is artwork rather
 * than a tint: the hatching along the diagonal and the TIMER standing on it.
 * It moves as a whole to the canvas's own bottom right corner, so the native
 * position it is drawn from is simply the same distance from that corner.
 *
 * Everything else outside the outline is the picture through the frame's
 * blue, and that is all it is. Measured off the view, pixel by pixel: the
 * bands above and below are the terrain under them mixed half with the blue
 * (`214641` where the grass is `428C10`, `565662` where the road is
 * `ACAC52`), and so is the strip beside the picture (`4E4E87` over the grey
 * platforms there) and the one down the left of the menu column. BG3 does
 * have tiles in all three -- a one-pixel chequerboard -- but the screen's
 * colour math leaves no trace of them.
 *
 * Which is why those three are not drawn from the view at all: the canvas
 * mixes its *own* reconstruction with the blue there, so the map carries on
 * under them instead of a strip of the view's being repeated, and the two
 * meet exactly where the view ends. Drawing the chequerboard out of BG3 and
 * calling it furniture is what put a red-and-blue lattice down the right of
 * the canvas and a seam across the bottom band. */
static bool frame_corner(const MmViewport *v, const MmFrame *f, int x, int y,
                         int *nxp, int *nyp) {
  if (y <= f->b - kPfCornerRise || y > f->b) return false;
  if (x <= frame_right_at(f, y)) return false;
  const int nx = x - v->width + 256, ny = y - v->height + 224;
  if (nx < 0 || nx >= 256 || ny < 0 || ny >= 224) return false;
  *nxp = nx;
  *nyp = ny;
  return true;
}

static bool frame_pixel(MmRenderer *r, const Ppu *p, const uint8_t *ram,
                        int x, int y, uint32_t *out, uint8_t *beyond,
                        uint8_t *hud) {
  const MmViewport *v = &r->view;
  if (v->width <= 256 && v->height <= 224) return false;
  /* Worked out per pixel, and measured: hoisting all three to once a row
   * moved nothing (8.5 ms/frame against 8.6), so the state it needed is
   * not worth keeping. */
  const MmFrame f = frame_of(v);
  const int rl = frame_right_at(&f, y);
  const int fl = frame_left_at(v, &f, y);
  const int local = x - v->core_x, localy = y - v->core_y;

  /* The menu column keeps its own place and its own drawing. */
  if (local >= 0 && local < kPfLeft && localy >= 0 && localy < 224) return false;

  /* Inside the view nothing is drawn over the game's own picture except where
   * the canvas has taken that piece of the frame elsewhere. The view already
   * carries its frame, and drawing a second one over it is how a white line
   * appeared across the panels. */
  const bool in_view = local >= 0 && local < 256 && localy >= 0 && localy < 224;
  if (in_view && !native_moved(v, local, localy)) return false;

  const bool outside = y < f.t || y > f.b || x < fl || x > rl;
  const bool on_line =
      ((x == fl || (fl > kColEdge && x == fl + 1)) && y >= f.t && y <= f.b) ||
      ((y == f.t || y == f.b) && x >= fl && x <= rl) ||
      ((x == rl || x == rl - 1) && y >= f.b - kPfCornerRise && y <= f.b) ||
      (x == f.r && y >= f.t && y <= f.b - kPfCornerRise);
  /* The outline closes over the view as well, wherever what stood there has
   * moved. Otherwise the bottom line stops dead at the corner the TIMER was
   * cut out of and starts again outside the view, and the top line at the
   * edge strip: pieces of the frame missing. */
  if (on_line) {
    *out = color(p, 1);                      /* the outline's white */
    *hud = kHudInk;
    if (r->filling) *beyond = kDrawnPixel;
    return true;
  }
  if (!outside) {
    /* Inside the outline: the playfield, widened into what the piece that
     * moved was standing on. Outside the view that is the loop's business. */
    if (!in_view) return false;
    *out = margin_pixel(r, p, ram, local, y, beyond);
    *hud = 0;
    return true;
  }

  /* Outside it: the corner as it stands, and the blue over the picture
   * everywhere else. */
  { int nx = 0, ny = 0;
    if (frame_corner(v, &f, x, y, &nx, &ny)) {
      /* Its artwork travels; what that artwork stands on does not.
       *
       * BG3's colour 3 is the frame's blue, and in the open part of the
       * corner that is all BG3 has: the same one-pixel chequerboard the
       * bands carry, which the screen's colour math leaves no trace of. So
       * an ink of 3 is the tint, and the canvas puts its own picture under
       * it like everywhere else along the frame -- the corner then lines up
       * with the playfield it adjoins instead of showing a second copy of
       * the view's own ground, seen in play as elements from somewhere
       * else. Every other ink is the hatching, the TIMER's box and its
       * text, and that is taken from the view as it stands. */
      const unsigned ink = bg3_index(p, nx, ny);
      if (!ink || ink == 3) goto frame_tint;
      *out = r->native_frame[(size_t)ny * 256 + nx];
      /* Marked the way the view's own rows mark it: ink where BG3 drew it,
       * and the panel's area where the picture shows between. The end-of-
       * frame blend only smooths a lattice pixel that has picture on both
       * sides, so calling all of a copied piece ink leaves its dither raw
       * where the view's own is smooth. */
      *hud = kHudInk;
      if (r->filling) *beyond = kDrawnPixel;
      return true;
    } }
frame_tint:
  *out = naviblur(p, margin_pixel(r, p, ram, local, y, beyond));
  *hud = kHudArea;
  if (r->filling) *beyond = kDrawnPixel;
  return true;
}


/* The HUD and the sprites are neither map nor void: they stand whatever
 * surrounds them, they do not stop the void at their edges, and they keep out
 * of the colour field. The seconds counter above the island, averaged into the
 * fog, bleached a hole around itself; the targeting reticle, which crosses the
 * fog all the time, dragged an orange cloud along with it and left a black bar
 * behind it where the void stopped dead at its edge. Both were seen in play.
 */

/* Every pixel of the original view the game drew over the map: BG3, whatever
 * the screen's colour math then does to it -- the counter is drawn white and
 * comes out of the PPU as something else entirely -- and the PPU's own sprite
 * line, which it has just finished, colour 0 being nothing. That line covers
 * the sprites the recorded lists miss, the ones written straight to OAM. */
static uint8_t native_mark(const Ppu *p, int local, int y) {
  return bg3_index(p, local, y) ||
                 (s_obj_line[local] & 0xff)
             ? kDrawnPixel
             : kMapPixel;
}

/* The void inside the view, as far as it reaches in from its two edges.
 * Marked apart from the margins' own, because whether it is filled is decided
 * once for the whole frame, after the rows have been counted. */
static void mark_view_void(MmRenderer *r, const Ppu *p, uint8_t *beyond,
                           const uint32_t *native_row) {
  /* MM_AR_VIEW_VOID=0 leaves the original view's own void alone, so it stays
   * the black the game drew and only the margins are filled.
   *
   * Without the fill the canvas goes black wherever the camera runs off the
   * map. But on an attack screen near the map's corner the game draws almost
   * nothing, and then the fill is most of the picture: seen in play as the
   * view looking smaller near the edges and the blur covering more than it
   * should. Measured on that frame, every one of the 17221 pixels the game
   * actually drew is reproduced exactly -- the fill takes only backdrop -- so
   * this is a choice between two true pictures and not a correction. */
  { static int off = -1;
    if (off < 0) { const char *e = getenv("MM_AR_VIEW_VOID"); off = e && *e == '0'; }
    if (off) return; }
  const MmViewport *v = &r->view;
  for (int local = 0; local < 256; local++) {
    const int x = local + v->core_x;
    if (x < 0 || x >= v->width) break;
    if (beyond[x] == 2) continue;          /* drawn: it stands in the void */
    if (native_row[local] != composite(p, 0, 5, 0, 5, local)) break;
    beyond[x] = 3;
    r->view_void++;
  }
  for (int local = 255; local >= 0; local--) {
    const int x = local + v->core_x;
    if (x < 0 || x >= v->width) break;
    if (beyond[x] == 2) continue;
    if (beyond[x] == 3) break;             /* the other walk got here first */
    if (native_row[local] != composite(p, 0, 5, 0, 5, local)) break;
    beyond[x] = 3;
    r->view_void++;
  }
}

/* The row's marks so far are kVoidPixel where the reconstruction drew nothing
 * and kDrawnPixel where the HUD stands. Beyond the map is everything from the
 * first void outward; the void inside the view is mark_view_void's. */
static void mark_beyond(uint8_t *row, int width, int core_x, bool has_view) {
  int left = has_view ? core_x - 1 : core_x + 128;
  int right = has_view ? core_x + 256 : left;
  if (left >= width) left = width - 1;
  if (right < 0) right = 0;
  if (right >= width) right = width - 1;
  /* Past the first gap the row is cut off -- but a pixel the model *did* draw
   * out there is marked 4 rather than 2, because it may yet be part of the
   * island. The rows cannot tell: the island's top edge is a diagonal, so a
   * row that leaves the view in the sky above it meets the green again
   * further out, with nothing but sky in between. Seen in play as the
   * widescreen area on the green being smaller than it could be. Which of
   * those 4s are the island and which are the far side of the world showing
   * through is a question about the whole canvas, and `join_to_map` answers
   * it once the rows are all in. */
  while (left >= 0 && !row[left]) left--;
  while (left >= 0) {
    if (row[left] != kDrawnPixel) row[left] = row[left] == kMapPixel ? 4 : 2;
    left--;
  }
  while (right < width && !row[right]) right++;
  while (right < width) {
    if (row[right] != kDrawnPixel) row[right] = row[right] == kMapPixel ? 4 : 2;
    right++;
  }
  /* 1 is filled from the field, 2 is left alone and keeps out of it, 0 fills
   * the field, 4 is still to be decided. */
  for (int x = 0; x < width; x++)
    row[x] = row[x] == 2 ? 1 : row[x] == kDrawnPixel ? 2 : row[x] == 4 ? 4 : 0;
}

static void field_blur(MmRenderer *r) {
  const int gw = r->field_w, gh = r->field_h;
  for (int gy = 0; gy < gh; gy++)
    for (int gx = 0; gx < gw; gx++) {
      float rr = 0, gg = 0, bb = 0;
      int n = 0;
      for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++) {
          const int sx = gx + dx, sy = gy + dy;
          if (sx < 0 || sy < 0 || sx >= gw || sy >= gh) continue;
          const MmFieldCell *c = &r->field[sy * gw + sx];
          rr += c->r; gg += c->g; bb += c->b; n++;
        }
      r->field_swap[gy * gw + gx] = (MmFieldCell){rr / n, gg / n, bb / n, 1};
    }
  MmFieldCell *t = r->field;
  r->field = r->field_swap;
  r->field_swap = t;
}

/* ── when the model no longer describes the picture ──
 *
 * The game rebuilds the isometric buffer for the screen it is fading to while
 * the old one is still on the glass. Re-reading the model then swaps the
 * margins to the next screen's map behind a picture that is still the last
 * one's -- the fog dissolves too early -- and it starts a frame before $80
 * turns over, so no mode test catches it.
 *
 * Two things say when it has happened. The isometric buffer is summed every
 * frame, and any change to it means the game is rewriting the world -- which
 * is the first sign, a frame before $80 turns over, and the only one when the
 * rewrite lands outside the view. And a few hundred points of the view are
 * reconstructed and compared with what the PPU drew there, the same test the
 * oracle uses, which says when the picture has caught up with the buffer
 * again.
 *
 * Between those two the canvas is not rebuilt: the margins are the last
 * photograph of it at the current master brightness, which is the same fade
 * the PPU is applying to the view, so the two go out together to the frame.
 * Building a base changes the buffer too and holds the margins for a frame;
 * at 60 Hz that is not visible, and they are a frame stale at worst. */
static uint32_t dim_to(uint32_t px, int num, int den) {
  const unsigned rr = ((px >> 16) & 255) * (unsigned)num / (unsigned)den;
  const unsigned gg = ((px >> 8) & 255) * (unsigned)num / (unsigned)den;
  const unsigned bb = (px & 255) * (unsigned)num / (unsigned)den;
  return rr << 16 | gg << 8 | bb;
}

/* One sample of "does the model still describe the picture": a pixel of the
 * view with nothing of the game's own drawn over it. */
static void model_sample(MmRenderer *r, const Ppu *p, const uint8_t *ram,
                         int local, int y, uint32_t native) {
  if (bg3_index(p, local, y)) return;
  if (s_obj_line[local] & 0xff) return;
  r->model_samples++;
  if (terrain_pixel(p, ram, r->cam_x, r->cam_y, local, y,
                    sprite_at(r, p, local, y), NULL) == native)
    r->model_hits++;
}

/* Enough of them agreeing that the reconstruction is still this picture's. */
static bool model_describes_picture(const MmRenderer *r) {
  return r->model_samples < 32 || r->model_hits * 4 >= r->model_samples * 3;
}

/* A cheap sum over the isometric buffer: every sixteenth byte is enough to
 * catch a rewrite, and the buffer is 32 KB. */
static unsigned iso_checksum(const uint8_t *ram) {
  unsigned h = 2166136261u;
  for (size_t i = 0; i < 256u * 128u; i += 16) {
    h ^= ram[kIsoBuffer + i];
    h *= 16777619u;
  }
  return h;
}

static void fade_margins(MmRenderer *r, const Ppu *p) {
  const MmViewport *v = &r->view;
  const int w = v->width, h = v->height;
  const int bright = PPU_forcedBlank(p) ? 0 : (int)PPU_brightness(p);
  if (!r->frozen || r->frozen_bright <= 0) return;
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++) {
      const size_t i = (size_t)y * w + x;
      /* The view is the PPU's, as always -- except where the game draws
       * nothing, which is fog on every other frame and would otherwise turn
       * back into a black band for the length of the fade. */
      if (y >= v->core_y && y < v->core_y + 224 && x >= v->core_x &&
          x < v->core_x + 256 && r->beyond[i] != 3)
        continue;
      r->pixels[i] = dim_to(r->frozen[i], bright, r->frozen_bright);
    }
}

/* The canvas as it stands, to be dimmed through the fade that is starting. */
static void freeze_canvas(MmRenderer *r, const Ppu *p) {
  const size_t n = (size_t)r->view.width * (size_t)r->view.height;
  if (!r->frozen) return;
  memcpy(r->frozen, r->pixels, n * sizeof *r->frozen);
  r->frozen_bright = PPU_forcedBlank(p) ? 0 : (int)PPU_brightness(p);
}

/* Which of the cut-off pixels are still the island.
 *
 * A 4 keeps its reconstruction when it can be reached from a 0 -- a pixel the
 * row walk kept -- through other 4s and 0s. The island is one connected
 * thing, so its green beyond a stretch of sky is reached and stays; the far
 * side of the world, which is what the cut-off exists to hide, is separated
 * from it by the void it lies behind and is never reached. Whatever is left
 * becomes 1 and is filled like the rest of the fog.
 *
 * Four alternating sweeps rather than a queue: the shapes here are the
 * island's own edges, which are monotone, so the first pair settles them and
 * the second finds nothing. It stops as soon as a sweep changes nothing. */
static void join_to_map(MmRenderer *r) {
  const int w = r->view.width, h = r->view.height;
  uint8_t *b = r->beyond;
  const int info = getenv("MM_AR_JOININFO") != NULL;
  int before = 0, fx0 = w, fx1 = -1, fy0 = h, fy1 = -1, zx0 = w, zx1 = -1;
  if (info) {
    for (int y = 0; y < h; y++)
      for (int x = 0; x < w; x++) {
        const uint8_t v = b[(size_t)y * w + x];
        if (v == 4) {
          before++;
          if (x < fx0) fx0 = x;
          if (x > fx1) fx1 = x;
          if (y < fy0) fy0 = y;
          if (y > fy1) fy1 = y;
        } else if (v == 0 && (x < r->view.core_x || x >= r->view.core_x + 256)) {
          if (x < zx0) zx0 = x;
          if (x > zx1) zx1 = x;
        }
      }
  }
  int prev = 1;
  for (int pass = 0; pass < 8; pass++) {
    int moved = 0;
    if ((pass & 1) == 0) {
      for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
          const size_t i = (size_t)y * w + x;
          if (b[i] != 4) continue;
          if ((x && b[i - 1] == 0) || (y && b[i - w] == 0)) { b[i] = 0; moved = 1; }
        }
    } else {
      for (int y = h - 1; y >= 0; y--)
        for (int x = w - 1; x >= 0; x--) {
          const size_t i = (size_t)y * w + x;
          if (b[i] != 4) continue;
          if ((x + 1 < w && b[i + 1] == 0) || (y + 1 < h && b[i + w] == 0)) {
            b[i] = 0; moved = 1;
          }
        }
    }
    /* Two in a row doing nothing, not one: the first sweep looks left and
     * up, and the island's cut-off green lies right of and above what the
     * rows kept, so that sweep legitimately finds nothing and the backward
     * one does all the work. Breaking on the first was why this promoted
     * zero pixels of 20156 the first time it ran. */
    if (!moved && !prev) break;
    prev = moved;
  }
  /* What is left is cut off from everything the rows kept, and it is kept
   * all the same: a side-by-side with MM_AR_BLUR=0 showed the fog covering a
   * road and the island's own edges that the model had drawn perfectly well.
   * On the attack map that is most of the left half of a wide canvas --
   * 17447 pixels of save state 8, every one of them beyond a black wedge the
   * rows could not see past.
   *
   * The risk is stated and accepted: the isometric buffer holds the whole
   * world, so what the fog covered may include the far side of it showing
   * through beside the island. The fog is for pixels the model drew nothing
   * at, now, and for nothing else. MM_AR_KEEP_CUT=0 goes back to dropping
   * them. */
  static int keep = -1;
  if (keep < 0) {
    const char *e = getenv("MM_AR_KEEP_CUT");
    keep = (e && *e == '0') ? 0 : 1;
  }
  int kept = 0, dropped = 0;
  for (size_t i = 0, n = (size_t)w * h; i < n; i++) {
    if (b[i] == 4) { b[i] = keep ? kMapPixel : 1; dropped++; }
  }
  if (info) {
    for (size_t i = 0, n = (size_t)w * h; i < n; i++) if (b[i] == 0) kept++;
    fprintf(stderr, "[join] cut %d box x%d..%d y%d..%d; kept-in-margin x%d..%d; %s %d kept %d\n",
            before, fx0, fx1, fy0, fy1, zx0, zx1,
            keep ? "cut-kept" : "fog", dropped, kept);
  }
}

static void blur_beyond(MmRenderer *r, const Ppu *p) {
  join_to_map(r);
  const int w = r->view.width, h = r->view.height, gw = r->field_w, gh = r->field_h;
  if (!r->filling) return;
  const int cells = gw * gh;
  for (int i = 0; i < cells; i++) r->field[i] = (MmFieldCell){0, 0, 0, 0};
  /* Every second pixel is enough to colour a cell. Anything drawn counts,
   * including what is beyond the map and about to be covered: that is the
   * only colour there is when the camera sits against the top of the world,
   * where the view itself is empty and the reconstruction has nothing but a
   * strip of water left -- the canvas went black there. The backdrop is not
   * a colour, and the HUD is not the map's. */
  if (getenv("MM_AR_VOIDINFO"))
    fprintf(stderr, "[void] view empty=%.3f stale=%d mode=%02x\n",
            (float)r->view_void / (256.0f * 224.0f), r->stale, r->mode);
  const uint32_t backdrop = color(p, 0);
  int kept = 0;
  for (int y = 0; y < h; y += 2)
    for (int x = 0; x < w; x += 2) {
      const uint8_t mark = r->beyond[(size_t)y * w + x];
      if (mark == 2 || mark == 3) continue;
      const uint32_t px = r->pixels[(size_t)y * w + x];
      if (px == backdrop) continue;
      MmFieldCell *c = &r->field[(y / kFieldCell) * gw + x / kFieldCell];
      c->r += (px >> 16) & 255; c->g += (px >> 8) & 255; c->b += px & 255;
      c->known++;
      kept++;
    }
  /* Nothing drawn anywhere on the canvas: the camera has run off the map
   * altogether, and there is no colour in this frame to build a field from.
   * The one the last frames built is still the colour of that part of the
   * world, so it stands, and only a change of screen clears it. Without this
   * the canvas went black out there. */
  if (!kept) {
    if (r->field_held != r->mode) return;
    const int bright = PPU_forcedBlank(p) ? 0 : (int)PPU_brightness(p);
    if (bright != r->field_bright && r->field_bright > 0) {
      const float dim = (float)bright / (float)r->field_bright;
      for (int i = 0; i < cells; i++) {
        r->field_hold[i].r *= dim;
        r->field_hold[i].g *= dim;
        r->field_hold[i].b *= dim;
      }
    }
    r->field_bright = bright;
    fill_from_field(r, r->field_hold);
    return;
  }
  for (int i = 0; i < cells; i++)
    if (r->field[i].known) {
      const float n = (float)r->field[i].known;
      r->field[i].r /= n; r->field[i].g /= n; r->field[i].b /= n;
      r->field[i].known = 1;
    }
  /* close the field: in place, so one sweep carries a colour as far as it has
   * to go in that sweep's two directions, and the pair covers all four. */
  static const int kStep[2][2][2] = {{{-1, 0}, {0, -1}}, {{1, 0}, {0, 1}}};
  for (int pass = 0; pass < 2; pass++)
    for (int k = 0; k < cells; k++) {
      const int i = pass ? cells - 1 - k : k;
      if (r->field[i].known) continue;
      const int gx = i % gw, gy = i / gw;
      float rr = 0, gg = 0, bb = 0;
      int n = 0;
      for (int d = 0; d < 2; d++) {
        const int sx = gx + kStep[pass][d][0], sy = gy + kStep[pass][d][1];
        if (sx < 0 || sy < 0 || sx >= gw || sy >= gh) continue;
        const MmFieldCell *c = &r->field[sy * gw + sx];
        if (!c->known) continue;
        rr += c->r; gg += c->g; bb += c->b; n++;
      }
      if (n) r->field[i] = (MmFieldCell){rr / n, gg / n, bb / n, 1};
    }
  for (int pass = 0; pass < 3; pass++) field_blur(r);
  /* Hold it: a new screen takes the field as it is, every other frame creeps
   * towards it -- except for the master brightness, which the held field
   * follows at once. A fade is not a change of content, and creeping through
   * one left a bright blue sky hanging in a screen that had already gone
   * dark. */
  const int bright = PPU_forcedBlank(p) ? 0 : (int)PPU_brightness(p);
  /* A still camera creeps, so that the water's own animation and the
   * explosions do not flicker through the fog. A moving one does not: the
   * world under the fog is moving with it, and creeping through a scroll left
   * the colours of where the camera had been -- water over land. */
  const bool moved = r->cam_x != r->last_cam_x || r->cam_y != r->last_cam_y;
  const float creep = moved ? 0.35f : kFieldCreep;
  r->last_cam_x = r->cam_x;
  r->last_cam_y = r->cam_y;
  if (r->field_held != r->mode || r->field_bright <= 0) {
    memcpy(r->field_hold, r->field, (size_t)cells * sizeof *r->field_hold);
    r->field_held = r->mode;
  } else {
    const float dim = (float)bright / (float)r->field_bright;
    for (int i = 0; i < cells; i++) {
      MmFieldCell *o = &r->field_hold[i];
      const MmFieldCell *n = &r->field[i];
      if (bright != r->field_bright) { o->r *= dim; o->g *= dim; o->b *= dim; }
      o->r += (n->r - o->r) * creep;
      o->g += (n->g - o->g) * creep;
      o->b += (n->b - o->b) * creep;
    }
  }
  r->field_bright = bright;
  fill_from_field(r, r->field_hold);
}

/* The horizontal half of the bilinear read depends only on the column and
 * the pair of cell rows, and a pair serves sixteen canvas rows: it is worked
 * out once per pair, the first time the pair has fog to fill, and each pixel
 * is left with the vertical step. Same expressions, same floats, so the same
 * pixels. The rows are independent of each other and go to the threads; each
 * keeps its own pair. */
typedef struct { MmRenderer *r; const MmFieldCell *field; } FogJob;
static int s_fog_x0[MM_MAX_CANVAS], s_fog_x1[MM_MAX_CANVAS];
static float s_fog_tx[MM_MAX_CANVAS];

static void fog_rows(void *job, int ya, int yb) {
  MmRenderer *r = ((const FogJob *)job)->r;
  const MmFieldCell *field = ((const FogJob *)job)->field;
  const int w = r->view.width, gw = r->field_w, gh = r->field_h;
  const int *cx0 = s_fog_x0, *cx1 = s_fog_x1;
  const float *ctx = s_fog_tx;
  static MM_TLS float top[3][MM_MAX_CANVAS], bot[3][MM_MAX_CANVAS];
  int pair = -1;
  for (int y = ya; y < yb; y++) {
    const float fy = (y + 0.5f) / kFieldCell - 0.5f;
    int y0 = (int)(fy < 0 ? 0 : fy), y1 = y0 + 1 < gh ? y0 + 1 : gh - 1;
    const float ty = fy < 0 ? 0 : fy - y0;
    for (int x = 0; x < w; x++) {
      const uint8_t mark = r->beyond[(size_t)y * w + x];
      if (mark != 1 && mark != 3) continue;      /* 2 is the game's own */
      if (pair != y0) {
        for (int k = 0; k < w; k++) {
          const float tx = ctx[k];
          const MmFieldCell *a = &field[y0 * gw + cx0[k]], *b = &field[y0 * gw + cx1[k]];
          const MmFieldCell *c = &field[y1 * gw + cx0[k]], *d = &field[y1 * gw + cx1[k]];
          top[0][k] = a->r + (b->r - a->r) * tx; bot[0][k] = c->r + (d->r - c->r) * tx;
          top[1][k] = a->g + (b->g - a->g) * tx; bot[1][k] = c->g + (d->g - c->g) * tx;
          top[2][k] = a->b + (b->b - a->b) * tx; bot[2][k] = c->b + (d->b - c->b) * tx;
        }
        pair = y0;
      }
      const unsigned rr = (unsigned)(top[0][x] + (bot[0][x] - top[0][x]) * ty + 0.5f);
      const unsigned gg = (unsigned)(top[1][x] + (bot[1][x] - top[1][x]) * ty + 0.5f);
      const unsigned bb = (unsigned)(top[2][x] + (bot[2][x] - top[2][x]) * ty + 0.5f);
      r->pixels[(size_t)y * w + x] = rr << 16 | gg << 8 | bb;
    }
  }
}

/* Every pixel beyond the map, read back from the field bilinearly. */
static void fill_from_field(MmRenderer *r, const MmFieldCell *field) {
  const int w = r->view.width, h = r->view.height, gw = r->field_w;
  /* The fog near the view is a blur too, and on an attack it is part of what
   * the ATTACK VIEW row sets, like the rest of the margin. CLEAR means no
   * fog on one of these screens at all -- what the model drew is what is
   * shown, and where it drew nothing the picture stays as empty as the game
   * leaves it -- and BLACK blacks the margin out anyway. Sparing the view's
   * own empty pixels was not enough: on an attack the game's picture is
   * black wherever the island ends, and filling that from the field is a
   * gradient right through the middle of it, seen in play as CLEAR still
   * having a blur in it. */
  const bool bare = r->terrain && !r->battle && !r->split &&
                    (r->outside == MM_OUTSIDE_CLEAR ||
                     r->outside == MM_OUTSIDE_BLACK);
  if (bare) return;
  for (int x = 0; x < w; x++) {
    const float fx = (x + 0.5f) / kFieldCell - 0.5f;
    s_fog_x0[x] = (int)(fx < 0 ? 0 : fx);
    s_fog_x1[x] = s_fog_x0[x] + 1 < gw ? s_fog_x0[x] + 1 : gw - 1;
    s_fog_tx[x] = fx < 0 ? 0 : fx - s_fog_x0[x];
  }
  FogJob job = {r, field};
  MmPoolRun(fog_rows, &job, h, kFieldCell);
}

/* MM_AR_PROFILE=1: where the canvas's time goes, phase by phase, averaged
 * per frame and printed at exit. The rows are timed where the PPU hands them
 * over, so the per-pixel margin work and the passes at the end of the frame
 * can be told apart; the columns are the part of the rows the threads share,
 * and what is left of the rows is what each row does on its own thread. */
enum { kProfBegin, kProfRows, kProfBeyond, kProfFreeze, kProfFade, kProfMapBlur,
       kProfSmooth, kProfPace, kProfCols, kProfCount };
static const char *const kProfName[kProfCount] = {
  "begin_frame", "rows", "join+fog", "freeze", "fade", "map_blur", "smooth_hud", "build_pace",
  "(of the rows, the columns)"};
static double s_prof_ms[kProfCount];
static long s_prof_frames;
static int s_prof_on = -1;
static double prof_now(void) {
  struct timespec ts;
  timespec_get(&ts, TIME_UTC);
  return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}
static void prof_report(void) {
  if (!s_prof_frames) return;
  double total = 0;
  for (int i = 0; i < kProfCols; i++) total += s_prof_ms[i];   /* the columns are in the rows */
  fprintf(stderr, "[prof] %ld frames, %.3f ms/frame in the canvas:", s_prof_frames,
          total / s_prof_frames);
  for (int i = 0; i < kProfCount; i++)
    if (s_prof_ms[i] > 0)
      fprintf(stderr, " %s %.3f", kProfName[i], s_prof_ms[i] / s_prof_frames);
  fprintf(stderr, "\n");
}
#define PROF(phase, stmt)                                        \
  do {                                                           \
    if (s_prof_on) {                                             \
      const double t0_ = prof_now();                             \
      stmt;                                                      \
      s_prof_ms[phase] += prof_now() - t0_;                      \
    } else {                                                     \
      stmt;                                                      \
    }                                                            \
  } while (0)

/* One row's work, as the pieces `run_cols` hands to the threads see it: the
 * row, where it goes, and the constants its path worked out first. */
typedef struct RowJob RowJob;
typedef void (*RowCols)(const RowJob *j, int x0, int x1);
struct RowJob {
  MmRenderer *r;
  const Ppu *p;
  const uint8_t *ram;
  const uint32_t *native_row;
  int y;
  bool in_core_rows;
  uint32_t *out;
  uint8_t *beyond;
  RowCols cols;
  SnesMode7HdTransform m7;          /* Mode 7 */
  bool stretch;                     /* below a taller view */
  int ny, taper, inner;
  int split, right_group;           /* the battlefield's own rows */
  bool thin, moved_down;
  int stop_l, stop_r;               /* where the walks into the view's void stop */
};

/* Where a model sample fell due. The samples add up into the frame's
 * totals, so a piece only marks the column and the row's own thread takes
 * them afterwards, in column order, as the single loop did. */
static uint8_t s_sample_at[MM_MAX_CANVAS];

/* The smallest piece of a row. A piece costs a fixed amount to hand out and
 * start, and two pieces writing the same cache line of the byte-wide marks
 * fight over it: at 32 columns a piece took twice as long in company as
 * alone. */
enum { kColGrain = 64 };

static void cols_piece(void *ctx, int x0, int x1) {
  const RowJob *j = (const RowJob *)ctx;
  caches_enter();
  j->cols(j, x0, x1);
}

/* A row's columns, on as many threads as the pool has, back when all are
 * drawn. Every column here stands on its own -- what a row does across its
 * columns, the walks into the view's void and the beyond marks, comes after,
 * on this thread. */
static void run_cols(RowJob *j, RowCols cols) {
  j->cols = cols;
  PROF(kProfCols, MmPoolRun(cols_piece, j, j->r->view.width, kColGrain));
  caches_enter();
}

static void take_samples(const RowJob *j) {
  if (j->y & 7) return;
  for (int x = 0; x < j->r->view.width; x++) {
    if (!s_sample_at[x]) continue;
    s_sample_at[x] = 0;
    const int local = x - j->r->view.core_x;
    model_sample(j->r, j->p, j->ram, local, j->y, j->native_row[local]);
  }
}

static void cols_mode7(const RowJob *j, int x0, int x1) {
  MmRenderer *r = j->r;
  const MmViewport *v = &r->view;
  for (int x = x0; x < x1; x++) {
    const int local = x - v->core_x;
    j->out[x] = j->in_core_rows && local >= 0 && local < 256
                    ? j->native_row[local]
                    : mode7_pixel(j->p, &j->m7, local, sprite_at(r, j->p, local, j->y),
                                  r->m7_known ? r->m7_box : NULL);
  }
}

static void cols_island(const RowJob *j, int x0, int x1) {
  MmRenderer *r = j->r;
  const Ppu *p = j->p;
  const uint8_t *ram = j->ram;
  const uint32_t *native_row = j->native_row;
  const int y = j->y;
  uint32_t *out = j->out;
  uint8_t *beyond = j->beyond;
  const MmViewport *v = &r->view;
  const bool in_core_rows = j->in_core_rows;
  for (int x = x0; x < x1; x++) {
    const int local = x - v->core_x;
    if (in_core_rows && local >= 0 && local < 256) {
      out[x] = native_row[local];
      if (r->filling) beyond[x] = native_mark(p, local, y);
      if ((y & 7) == 0 && (local & 15) == 8) s_sample_at[x] = 1;
      continue;
    }
    out[x] = margin_pixel(r, p, ram, local, y, &beyond[x]);
    if (s_terrain_filled) r->hud_row[x] = kHudFilled;
  }
}

static void cols_below(const RowJob *j, int x0, int x1) {
  MmRenderer *r = j->r;
  const Ppu *p = j->p;
  const uint8_t *ram = j->ram;
  const uint32_t *native_row = j->native_row;
  const int y = j->y;
  uint32_t *out = j->out;
  uint8_t *beyond = j->beyond;
  const MmViewport *v = &r->view;
  const bool stretch = j->stretch;
  const int ny = j->ny, taper = j->taper, inner = j->inner;
  for (int x = x0; x < x1; x++) {
    { uint8_t h = 0;
      if (frame_pixel(r, p, ram, x, y, &out[x], &beyond[x], &h)) {
        r->hud_row[x] = h;
        continue;
    } }
    const int local = x - v->core_x;
    int nx = hud_native_x(v, x, ny);
    bool fog = false;
    if (!stretch && local >= 0 && local < kColEdge &&
        ny < kThinBottomStart) {
      /* The block's own rows carry the strip on; without this it stopped
       * where the block begins. */
      out[x] = margin_pixel(r, p, ram, local, y, &beyond[x]);
      r->hud_row[x] = kHudArea;
      if (r->filling) beyond[x] = kVoidPixel;
      continue;
    }
    if (local >= 0 && local < kHudLeftEnd && ny < kThinBottomStart) {
      /* The column: its outer edge stays, its inner border slides left,
       * and what is between them is fog until they meet. */
      if (local < inner || local < kColEdge) {
        /* The picture seen through the panel, the way the HUD's own
         * half-transparency shows it above WAR FUNDS: the terrain as it
         * is reconstructed, averaged with the panel's colour: milky, with
         * the blue in it, and not a blur at all.
         *
         * It is not the fog. The fog replaces what is behind it; this
         * keeps it and lays the panel over it, so the map still reads
         * through the strip. */
        /* The frame's own blue, `000073` -- the colour of the dither at
         * x 1 and of the band above WAR FUNDS, which is where the blue
         * cast in that milky area comes from. The panel's fill at x 20
         * is `000000`, so mixing with that gave a milky grey and no
         * cast at all. */
        out[x] = naviblur(p, margin_pixel(r, p, ram, local, y, &beyond[x]));
        r->hud_row[x] = kHudArea;
        if (r->filling) beyond[x] = kDrawnPixel;
        continue;
      }
      else if (taper > kColEdge && local >= inner && local < inner + 4)
        nx = kColBorder + (local - inner);   /* the border, while apart */

      else nx = -1;                          /* past them both: the map */
    } else if (nx >= kColEdge && nx < kColBorder && ny < kThinBottomStart) {
      nx = -1;
    } else if (!stretch && ny >= kThinBottomStart - 1 &&
               local >= 0 && local < kHudLeftEnd &&
               bg3_index(p, kHudLeftEnd, ny)) {
      /* The frame's bottom line stops at x 63 because the menu column
       * stood there. Down here the column has tapered away, so the line
       * carries on to the picture's edge -- seen in play as it not being
       * complete. */
      nx = kHudLeftEnd;
    }
    /* And the body does not come down at all. Above the bands the block
     * is the lower-right corner and the TIMER, nothing else: the message
     * boxes live in the body, and taking rows 179 on wholesale split
     * "SELECT THE UNITS" in two and put half of it down here. */
    if (!stretch && ny < kThinBottomStart &&
        nx >= kHudLeftEnd && nx < hud_split(ny))
      nx = -1;
    const unsigned hud = nx >= 0 ? bg3_index(p, nx, ny) : 0;
    if (hud) {
      out[x] = color(p, hud);
      r->hud_row[x] = kHudInk;
      beyond[x] = kDrawnPixel;
      continue;
    }
    /* Inside the moved block, what lies beyond the frame is the
     * backdrop, not more map: the corner's hatching stands on it in the
     * view and the band rows are below the playfield altogether. Drawing
     * terrain there put the sea behind the TIMER instead of the navy it
     * sits on. */
    if (!stretch && beyond_frame(local, ny)) {
      out[x] = naviblur(p, margin_pixel(r, p, ram, local, y, &beyond[x]));
      r->hud_row[x] = kHudArea;
      if (r->filling) beyond[x] = kDrawnPixel;
      continue;
    }
    out[x] = margin_pixel(r, p, ram, local, y, &beyond[x]);
    if (fog) {
      r->hud_row[x] = kHudArea;
      beyond[x] = kVoidPixel;          /* fog, not battlefield */
    }
  }
}

static void cols_outside(const RowJob *j, int x0, int x1) {
  MmRenderer *r = j->r;
  const Ppu *p = j->p;
  const uint8_t *ram = j->ram;
  const uint32_t *native_row = j->native_row;
  const int y = j->y;
  uint32_t *out = j->out;
  uint8_t *beyond = j->beyond;
  const MmViewport *v = &r->view;
  for (int x = x0; x < x1; x++) {
    uint8_t h = 0;
    if (frame_pixel(r, p, ram, x, y, &out[x], &beyond[x], &h)) {
      r->hud_row[x] = h;
      continue;
    }
    out[x] = margin_pixel(r, p, ram, x - v->core_x, y, &beyond[x]);
  }
}

static void cols_narrow(const RowJob *j, int x0, int x1) {
  MmRenderer *r = j->r;
  const Ppu *p = j->p;
  const uint8_t *ram = j->ram;
  const uint32_t *native_row = j->native_row;
  const int y = j->y;
  uint32_t *out = j->out;
  uint8_t *beyond = j->beyond;
  const MmViewport *v = &r->view;
  for (int x = x0; x < x1; x++) {
    const int local = x - v->core_x;
    { uint8_t h = 0;
      if (frame_pixel(r, p, ram, x, y, &out[x], &beyond[x], &h)) {
        r->hud_row[x] = h;
        continue;
      } }
    /* A canvas taller than the view has taken the lower-right corner, the
     * TIMER and the bottom bands down to its own bottom, so they must not
     * stand here as well -- but only those. The body carries the message
     * boxes and stays; suppressing it here as well is what left "SELECT
     * THE UNITS" half missing. The menu column is not part of the move
     * either. */
    if (v->height > 224 && y >= kVSplit && local >= kHudLeftEnd &&
        local < 256 &&
        (y >= kThinBottomStart || local >= hud_split(y))) {
      /* The frame's right edge carries on straight where the corner was. */
      const unsigned edge =
          y < kThinBottomStart ? bg3_index(p, local, stretch_row(y)) : 0;
      if (edge) {
        out[x] = color(p, edge);
        r->hud_row[x] = kHudInk;
        if (r->filling) beyond[x] = kDrawnPixel;
        continue;
      }
      if (native_is_hud(p, local, y, native_row[local])) {
        out[x] = margin_pixel(r, p, ram, local, y, &beyond[x]);
        continue;
      }
    }
    if (local >= 0 && local < 256) {
      out[x] = native_row[local];
      /* The menu column is the HUD whether or not BG3 is what draws a
       * given pixel of it -- its icons are sprites. Marking only the BG3
       * ones let the site bars through between them, seen in play as the
       * bars coming through the HUD. The wide layout has always marked
       * the whole column; this path has to as well. */
      r->hud_row[x] = native_is_hud(p, local, y, native_row[local])
                          ? kHudInk
                          : (local < kHudLeftEnd ? kHudArea : 0);
      if (r->filling) beyond[x] = native_mark(p, local, y);
    } else {
      out[x] = margin_pixel(r, p, ram, local, y, &beyond[x]);
    }
  }
}

static void cols_battle(const RowJob *j, int x0, int x1) {
  MmRenderer *r = j->r;
  const Ppu *p = j->p;
  const uint8_t *ram = j->ram;
  const uint32_t *native_row = j->native_row;
  const int y = j->y;
  uint32_t *out = j->out;
  uint8_t *beyond = j->beyond;
  const MmViewport *v = &r->view;
  const int split = j->split, right_group = j->right_group;
  const bool thin = j->thin, moved_down = j->moved_down;
  for (int x = x0; x < x1; x++) {
    const int local = x - v->core_x;
    { uint8_t h = 0;
      if (frame_pixel(r, p, ram, x, y, &out[x], &beyond[x], &h)) {
        r->hud_row[x] = h;
        continue;
      } }
    unsigned hud = 0;
    if (moved_down && local >= kHudLeftEnd) {
      /* What went down is the corner, the TIMER and the bands -- not the
       * body, which carries the message boxes. Above the bands only the
       * right-hand group is taken, and in its place the frame's *straight*
       * right edge carries on, from a row above the diagonal: the corner is
       * at the bottom now, so leaving its rows blank left the frame open on
       * the right. */
      const bool bands = y >= kThinBottomStart;
      if (!bands && local < split) {
        /* the body: unmoved, as on any other row */
      } else {
        unsigned edge = (!bands && local < 256)
                            ? bg3_index(p, local, stretch_row(y)) : 0;
        if (edge) {
          out[x] = color(p, edge);
          r->hud_row[x] = kHudInk;
          beyond[x] = kDrawnPixel;
          continue;
        }
        const bool native_hud =
            local >= 0 && local < 256 && native_is_hud(p, local, y, native_row[local]);
        if (local >= 0 && local < 256 && !native_hud) {
          out[x] = native_row[local];
          if (r->filling) beyond[x] = native_mark(p, local, y);
        } else {
          out[x] = margin_pixel(r, p, ram, local, y, &beyond[x]);
        }
        continue;
      }
    }
    if (local >= kHudLeftEnd && local < split) {
      out[x] = native_row[local];                   /* the body, unmoved */
      r->hud_row[x] = native_is_hud(p, local, y, native_row[local]);
      if (r->filling) beyond[x] = native_mark(p, local, y);
      if ((y & 7) == 0 && (local & 15) == 8) s_sample_at[x] = 1;
      continue;
    }
    if (x >= right_group) {
      hud = bg3_index(p, x - v->width + 256, y);    /* moved to the edge */
    } else if (local >= split) {
      if (thin)
        hud = bg3_index(p, split - kBarPeriod + (local - split) % kBarPeriod, y);
    } else if (local < 0) {
      /* left of the menu, centred layouts only: plain battlefield */
    } else {
      out[x] = native_row[local];                   /* the menu column */
      r->hud_row[x] = native_is_hud(p, local, y, native_row[local]) ? kHudInk
                                                                   : kHudArea;
      if (r->filling) beyond[x] = native_mark(p, local, y);
      continue;
    }
    if (hud) {
      out[x] = color(p, hud);                       /* the moved HUD group */
      r->hud_row[x] = 1;
      beyond[x] = kDrawnPixel;
      continue;
    }
    /* The moved group's own column is NOT veiled wholesale -- doing that made
     * a sixty-six pixel band of blue down the right of the canvas, seen in
     * play at once, because most of that column is playfield the group was
     * only moved across. Only what is beyond the frame there is: the corner's
     * wedge and the edge strip, which in the view are backdrop and were
     * coming out as fog. */
    /* The margins belong to `frame_pixel`, which ran at the top of this
     * loop. */
    if (local >= 0 && local < 256 && !native_is_hud(p, local, y, native_row[local])) {
      out[x] = native_row[local];
      if (r->filling) beyond[x] = native_mark(p, local, y);
      continue;
    }
    out[x] = margin_pixel(r, p, ram, local, y, &beyond[x]);
    /* Reached inside the view only when the native pixel is the HUD, which
     * stands whatever surrounds it and keeps out of the field. */
    if (r->filling && local >= 0 && local < 256) beyond[x] = kDrawnPixel;
  }
}

/* Whether a walk into the view's void stops at `local`: the canvas's edge,
 * or a pixel that is neither drawn over (HUD, sprite) nor the backdrop. */
static bool void_walk_stops(const RowJob *j, int local) {
  const MmRenderer *r = j->r;
  const int x = local + r->view.core_x;
  if (x < 0 || x >= r->view.width) return true;
  if (native_mark(j->p, local, j->y) == kDrawnPixel) return false;
  return j->native_row[local] != composite(j->p, 0, 5, 0, 5, local);
}

enum { kVoidGrain = 32 };           /* view pixels per piece, at least */

/* The void between the stops, filled from the map: index t runs over
 * [0, stop_l) and then (stop_r, 255]. */
static void void_piece(void *ctx, int ta, int tb) {
  const RowJob *j = (const RowJob *)ctx;
  MmRenderer *r = j->r;
  const Ppu *p = j->p;
  const int y = j->y;
  caches_enter();
  for (int t = ta; t < tb; t++) {
    const int local = t < j->stop_l ? t : j->stop_r + 1 + (t - j->stop_l);
    const int x = local + r->view.core_x;
    if (native_mark(p, local, y) == kDrawnPixel) continue;  /* HUD, sprite */
    bool empty = false;
    s_iso_any = true;
    s_iso = r->iso_full;
    s_seen = r->terrain && !r->battle && !r->split ? r->tile_seen : NULL;
    const uint32_t c = terrain_pixel(p, j->ram, r->cam_x, r->cam_y, local, y,
                                     sprite_at(r, p, local, y), &empty);
    if (s_hd_on) hd_note(r, local, y);
    s_iso = NULL;
    s_seen = NULL;
    s_iso_any = false;
    if (empty) continue;
    j->out[x] = c;
    /* Ours, not the game's: the blur is allowed to hide it again, which is
     * what the setting is for. Without this the filled ground above and
     * below what the game renders stays sharp while the margins blur. */
    r->hud_row[x] = kHudFilled;
    if (r->filling) j->beyond[x] = kDrawnPixel;
  }
}

static void render_row_layers(MmRenderer *r, const Ppu *p, const uint8_t *ram,
                              int y, const uint32_t *native_row) {
  { static int off = -1;
    if (off < 0) off = getenv("MM_AR_NOROWS") != NULL;
    if (off) return; }
  const MmViewport *v = &r->view;
  row_camera(r, p);
  const size_t row = (size_t)(y + v->core_y) * v->width;
  uint32_t *out = r->pixels + row;
  uint8_t *beyond = r->beyond + row;
  const bool in_core_rows = y >= 0 && y < 224;
  memset(r->hud_row, 0, (size_t)v->width);
  /* MM_AR_ROWINFO=1: the scroll registers as they stand for this line, which
   * is how a split screen shows itself -- the camera is latched once a frame
   * from line 0, and HDMA can move it under us. Looked up once: getenv on
   * every row was 3% of a wide frame. */
  static int rowinfo = -1;
  if (rowinfo < 0) rowinfo = getenv("MM_AR_ROWINFO") != NULL;
  if (rowinfo && in_core_rows && (y % 8) == 0)
    fprintf(stderr, "[row] y=%3d h=%u,%u,%u v=%u,%u,%u main=%02x\n", y,
            p->hScroll[0], p->hScroll[1], p->hScroll[2],
            p->vScroll[0], p->vScroll[1], p->vScroll[2], p->screenEnabled[0]);
  if (r->filling) memset(beyond, 0, (size_t)v->width);
  caches_enter();
  if (!sprite_row_is(&s_spr_shared, r, y)) sprite_row_pick(&s_spr_shared, r, y);
  RowJob j = {r, p, ram, native_row, y, in_core_rows, out, beyond};
  if (r->mode7) {
    const SnesMode7HdTransform t =
        SnesMode7HdMakeTransform(p->m7matrix, p->m7sel, (unsigned)(y + 1));
    if (in_core_rows) m7_shown(r, &t);
    if (y == 112 && getenv("MM_AR_M7INFO"))
      fprintf(stderr,
              "[m7] sel=%02x origin=%.1f,%.1f step=%.3f,%.3f shown=%.0f..%.0f"
              " canvas=%.0f..%.0f\n",
              p->m7sel, t.origin_x, t.origin_y, t.step_x, t.step_y,
              r->m7_box[0], r->m7_box[1],
              t.origin_x - v->core_x * t.step_x,
              t.origin_x + (v->width - v->core_x) * t.step_x);
    if (y == 112 && getenv("MM_AR_M7RAW"))
      fprintf(stderr,
              "[m7raw] A=%d B=%d C=%d D=%d X=%d Y=%d hofs=%d vofs=%d\n",
              (int)(int16_t)p->m7matrix[0], (int)(int16_t)p->m7matrix[1],
              (int)(int16_t)p->m7matrix[2], (int)(int16_t)p->m7matrix[3],
              (int)(int16_t)p->m7matrix[4], (int)(int16_t)p->m7matrix[5],
              (int)(int16_t)p->m7matrix[6], (int)(int16_t)p->m7matrix[7]);
    j.m7 = t;
    run_cols(&j, cols_mode7);
    return;
  }
  if (r->mapview) {
    map_row(r, p, y, native_row);
    return;
  }
  if (!r->terrain) {
    for (int x = 0; x < v->width; x++) {
      const int local = x - v->core_x;
      out[x] = in_core_rows && local >= 0 && local < 256 ? native_row[local] : 0;
    }
    return;
  }
  /* The HUD is laid out only where its layout is known. Versus mode puts two
   * of them on one screen, one per half, and the single-screen rule -- menu
   * column at the canvas's left edge, the right group moved to its right
   * edge -- then smears a stripe of BG3 across the top and right of the
   * canvas. There the view is left exactly as the game drew it and only the
   * terrain is continued, which is what the attack animations already do. */
  if (!r->battle || r->split) {
    /* An attack clears the part of the island it is not fighting over, so
     * its own window is black there as well -- not only the margins. The
     * map complete during a fight. So where the picture is the backdrop
     * and the map has something, the map is drawn; the model check is not
     * affected, because it reads the game's live buffer and compares
     * against pixels the game actually drew.
     *
     * BLACK is the setting that says no: there the island outside the fight
     * stays black, inside the window and out. */
    /* Not while the screen is fading or blanked: the game draws the picture
     * black on its way out, and filling that from the map would hold the
     * island on the glass through the fade. */
    const bool whole = r->terrain && !r->battle && !r->split && !r->fading &&
                       !PPU_forcedBlank(p) && PPU_brightness(p) == 15 &&
                       (r->outside != MM_OUTSIDE_BLACK ||
                        island_is_ours(r, ram));
    run_cols(&j, cols_island);
    take_samples(&j);
    /* And then the map into the window's own void -- **only as far as the
     * backdrop reaches in from the view's two edges**, which is the walk
     * `mark_view_void` does.
     *
     * Testing each pixel for the backdrop colour on its own would make every
     * black pixel in the game's picture transparent: the shadow under a
     * building, the outline of a letter, the dark side of a marine. A black
     * pixel *inside* what the game drew is the game's own. */
    /* Filling as the two walks go would keep the whole of it on one thread
     * -- on an attack, where most of the window is void, a reconstruction
     * per pixel for half the view, every row. Where each walk stops depends
     * only on the game's picture, though: the first pixel from that side
     * that is neither drawn over nor backdrop, or the canvas's edge. The
     * right-hand walk could also stop where the left one had filled, but it
     * only gets that far when nothing stopped the left one at all, and then
     * everything it passes on the way the left one already found empty. So
     * the stops are found first and the pixels between them filled on the
     * threads, each on its own. */
    if (whole && in_core_rows) {
      int stop_l = 0, stop_r = 255;
      while (stop_l < 256 && !void_walk_stops(&j, stop_l)) stop_l++;
      if (stop_l < 256)
        while (!void_walk_stops(&j, stop_r)) stop_r--;
      j.stop_l = stop_l;
      j.stop_r = stop_r;
      MmPoolRun(void_piece, &j, stop_l + (255 - stop_r), kVoidGrain);
      caches_enter();
    }
    if (r->filling) {
      mark_beyond(beyond, v->width, v->core_x, in_core_rows);
      if (in_core_rows) mark_view_void(r, p, beyond, native_row);
    }
    return;
  }
  if (!in_core_rows) {
    const int H = v->height;
    const int bottom_h = 224 - kVSplit;
    if (H > 224 && y >= v->core_y + 224) {
      j.stretch = y < H - bottom_h;
      j.ny = j.stretch ? stretch_row(y) : y - (H - 224);
      /* The menu column tapers away below the icons, at the same two pixels
       * a row the lower-right corner's diagonal runs at. The column ending
       * in a slope rather than in two parallel edges gives the map back the
       * space it was standing on. Its outer edge carries on down whatever
       * happens; it is the inner border that slides left until the two
       * meet. */
      j.taper = kColBorder - 2 * (y - (v->core_y + 224));
      j.inner = j.taper > kColEdge ? j.taper : kColEdge;
      /* Once the two have met, only the outer edge carries on: leaving the
       * border drawn at its floor left a second line running the whole way
       * down with a grey strip between them. */
      run_cols(&j, cols_below);
      if (r->filling) mark_beyond(beyond, v->width, v->core_x, false);
      return;
    }
    run_cols(&j, cols_outside);
    if (r->filling) mark_beyond(beyond, v->width, v->core_x, false);
    return;
  }
  if (v->width <= 256) {
    /* No margin to move the HUD into: 8:7 is exactly the native 256x224, and
     * the fitted modes can land there too. Relocating the right group then
     * moves it onto itself and the tiled bar is drawn over the view, which
     * is the text bleeding into the picture at 8:7. Pass it through instead
     * -- there is nothing to widen. */
    run_cols(&j, cols_narrow);
    if (r->filling) {
      mark_beyond(beyond, v->width, v->core_x, true);
      mark_view_void(r, p, beyond, native_row);
    }
    return;
  }
  j.split = hud_split(y);
  j.right_group = v->width - (256 - j.split);                  /* canvas x */
  j.thin = hud_thin_row(y);
  /* On a taller canvas the lower-right corner, the TIMER and the bottom
   * bands have gone to the canvas's own bottom, so they must not also be
   * drawn where they were -- two TIMERs, one of them halfway up the picture.
   * The menu column is not part of that: its icons and the map stay at the
   * top. */
  j.moved_down = v->height > 224 && y >= kVSplit;
  run_cols(&j, cols_battle);
  take_samples(&j);
  if (r->filling) {
    mark_beyond(beyond, v->width, v->core_x, true);
    mark_view_void(r, p, beyond, native_row);
  }
}

/* The layers, and then what this renderer puts on top of them. */
static void render_row(MmRenderer *r, const Ppu *p, const uint8_t *ram,
                       int y, const uint32_t *native_row) {
  render_row_layers(r, p, ram, y, native_row);
  /* Kept whatever the blend setting is: the margin blur reads it too, to
   * leave the frame alone, and switching the blend off is no reason to
   * blur the TIMER away. */
  if (r->hud_mask) {
    const int row_y = y + r->view.core_y;
    if (row_y >= 0 && row_y < r->view.height)
      memcpy(r->hud_mask + (size_t)row_y * r->view.width, r->hud_row,
             (size_t)r->view.width);
  }
  if (r->nsites)
    draw_site_bars(r, p, y, r->pixels + (size_t)(y + r->view.core_y) * r->view.width,
                   r->view.width, r->view.core_x);
}

static void renderer_line(MmRenderer *r, const Ppu *p, const uint8_t *ram,
                          int line, const uint32_t *native_row, bool begun);

/* ── above the original resolution ────────────────────────────────────── */

static bool hd_ready(const MmRenderer *r) {
  return r->hd_k > 1 && r->hd_notes && r->hd_ppu && r->hd_pixels;
}

/* A frame's notes carry its number, so the last frame's need no clearing --
 * until the number comes round again. Its PPU state is taken at its last
 * line. */
static void hd_line(MmRenderer *r, const Ppu *p, int line) {
  if (!hd_ready(r)) return;
  if (line == 0 && ++r->hd_frame == 0) {
    r->hd_frame = 1;
    memset(r->hd_notes, 0, (size_t)r->view.width * r->view.height * sizeof *r->hd_notes);
  }
  if (line == 223) memcpy(r->hd_ppu, p, sizeof *r->hd_ppu);
}

/* The frame's sprite pictures, made on this thread before any row: every
 * OAM entry's and every one the canvas draws in the margins. Rows only look
 * them up. MM_ISO_EXPORT writes them out as well. */
static void hd_sprite_table(MmRenderer *r, const Ppu *p) {
  static int export_on = -1;
  static const char *export_dir;
  if (export_on < 0) {
    export_dir = getenv("MM_ISO_EXPORT");
    export_on = export_dir && *export_dir;
  }
  MmIso *m = r->iso_gfx;
  if (!m || !(export_on || (hd_ready(r) && m->dir[0]))) return;
  static const int kSizes[8][2] = {{8, 16}, {8, 32}, {8, 64}, {16, 32},
                                   {16, 64}, {32, 64}, {16, 32}, {16, 32}};
  MmIsoSpritesPrepare(m, p);
  for (int i = 0; i < 128; i++) {
    const int index = i * 2;
    const int size =
        kSizes[PPU_objSize(p) & 7][(p->highOam[index >> 3] >> ((index & 7) + 1)) & 1];
    MmIsoSpriteSlot(m, p, p->oam[index + 1] & 0xfff, size);
  }
  for (int i = 0; i < r->nspr; i++) MmIsoSpriteSlot(m, p, r->spr[i].word & 0xfff, r->spr[i].size);
  if (export_on) MmIsoExportSprites(m, p, export_dir);
}

/* The note of canvas pixel (x, y), if this frame made one. The native line
 * notes the view where it lies on the canvas, and a margin pixel drawn
 * there afterwards -- where the view shows the HUD -- notes over it. */
static const MmNativeNote *hd_note_at(const MmRenderer *r, int x, int y) {
  const MmNativeNote *n = &r->hd_notes[(size_t)y * r->view.width + x];
  return n->frame == r->hd_frame ? n : NULL;
}

/* One terrain layer at a canvas pixel: its shape pixel, at the canvas's
 * resolution and, where the shape has them, finer. */
typedef struct {
  const MmIsoShape *s;
  const MmIsoHd *hd;          /* NULL: the canvas's pixel stands for all K x K */
  unsigned v1;                /* the pixel at the canvas's resolution, 0 clear */
  uint16_t own1;
  unsigned block;             /* MM_ISO_HD_ANY | MM_ISO_HD_ALL | priority */
  size_t at;                  /* the finer block's first pixel */
} HdLayer;

/* The sprite at a canvas pixel: its pixel as noted, and its picture's finer
 * pixels where it has them. */
typedef struct {
  uint16_t z;                 /* as the z-buffer holds it; 0 none */
  unsigned col1;              /* its colour at the canvas's resolution */
  const MmIsoHd *hd;          /* NULL: col1 stands for all K x K */
  size_t at;                  /* the finer block's first pixel, before a flip */
  int stride;
  bool hflip, vflip, over;
} HdSprite;

enum { kHdNone = 0x8000 };    /* no colour: the pixel is clear */

/* The sprite's colour at finer pixel (dx, dy) of the canvas pixel. A clear
 * one shows what is under the sprite -- unless that is another sprite,
 * whose picture is not noted: then the canvas's pixel stays. */
static unsigned hd_sprite_col(const Ppu *p, const HdSprite *s, int K, int dx, int dy) {
  if (!s->z) return kHdNone;
  if (!s->hd) return s->col1;
  const size_t i = s->at + (size_t)(s->vflip ? K - 1 - dy : dy) * s->stride +
                   (size_t)(s->hflip ? K - 1 - dx : dx);
  const unsigned v = s->hd->px[i];
  if (!v) return s->over ? s->col1 : kHdNone;
  const uint16_t own = s->hd->rgb[i];
  return own != MM_ISO_GAME_COLOUR ? own : p->cgram[v] & 0x7fff;
}

/* The winner among BG3 or the backdrop (`rest`), the sprite (`sprite`,
 * opaque where its colour is not kHdNone) and the two terrain layers' pixels
 * v[0], v[1] (0 clear), the PPU's way: its colour and layer. */
static void hd_pick(const Ppu *p, uint16_t rest, uint16_t sprite, unsigned sprite_col,
                    const unsigned v[2], const uint16_t own[2], unsigned *col, int *layer) {
  uint16_t best = rest;
  *layer = (rest >> 8) & 0xf;
  *col = p->cgram[rest & 0xff] & 0x7fff;
  if (sprite && sprite_col != kHdNone && sprite > best) {
    best = sprite;
    *layer = (sprite >> 8) & 0xf;
    *col = sprite_col;
  }
  for (int l = 0; l < 2; l++) {
    if (!v[l]) continue;
    const uint16_t z = MmNativeBgPixel(l, v[l]);
    if (z > best) {
      best = z;
      *layer = l;
      *col = own[l] != MM_ISO_GAME_COLOUR ? own[l] : p->cgram[v[l] & 0x7f] & 0x7fff;
    }
  }
}

/* A main-screen colour of `layer` through a pixel's colour math, under the
 * frame's PPU state: what composite_colours made of it. */
static uint32_t hd_colour(const Ppu *p, unsigned c, int layer, uint32_t path) {
  if (PPU_forcedBlank(p)) return 0;
  return composite_colours(p, c & 0x7fff, layer, MM_NATIVE_PATH_SUB(path),
                           MM_NATIVE_PATH_SUBLAYER(path), MM_NATIVE_PATH_WIN(path) != 0);
}

typedef struct {
  MmRenderer *r;
  unsigned drawn[64];
} HdJob;

/* A canvas row k times as wide, each pixel k times over. */
static void hd_scale_row(const uint32_t *in, uint32_t *out, int w, int k) {
  switch (k) {
  case 2:
    for (int x = 0; x < w; x++) out[2 * x] = out[2 * x + 1] = in[x];
    break;
  case 3:
    for (int x = 0; x < w; x++) out[3 * x] = out[3 * x + 1] = out[3 * x + 2] = in[x];
    break;
  case 4:
    for (int x = 0; x < w; x++)
      out[4 * x] = out[4 * x + 1] = out[4 * x + 2] = out[4 * x + 3] = in[x];
    break;
  default:
    for (int x = 0; x < w; x++)
      for (int i = 0; i < k; i++) out[k * x + i] = in[x];
  }
}

static void hd_rows(void *ctx, int y0, int y1) {
  HdJob *j = (HdJob *)ctx;
  MmRenderer *r = j->r;
  const MmViewport *v = &r->view;
  const Ppu *p = r->hd_ppu;
  const MmIso *m = r->iso_gfx;
  const int K = r->hd_k, W = v->width, OW = W * K, SW = MM_ISO_SHAPE_W * K;
  unsigned drawn = 0;
  /* The check's last colour math, kept across pixels: neighbours share it. */
  uint32_t check_path = 0;
  unsigned check_col = 0x8000;
  int check_layer = -1;
  uint32_t check_out = 0;
  for (int y = y0; y < y1; y++) {
    const uint32_t *in = r->pixels + (size_t)y * W;
    uint32_t *o0 = r->hd_pixels + (size_t)y * K * OW;
    /* The row scaled up first, and the finer pixels over it. */
    hd_scale_row(in, o0, W, K);
    for (int dy = 1; dy < K; dy++) memcpy(o0 + (size_t)dy * OW, o0, (size_t)OW * sizeof *o0);
    for (int x = 0; x < W; x++) {
      const uint32_t c = in[x];
      uint32_t *o = o0 + (size_t)x * K;
      const MmNativeNote *n = m ? hd_note_at(r, x, y) : NULL;
      HdLayer L[2];
      bool finer = false, plain = !n;
      for (int l = 0; l < 2 && !plain; l++) {
        const uint32_t sv = n->src[l];
        L[l].s = NULL;
        L[l].hd = NULL;
        L[l].v1 = 0;
        L[l].own1 = MM_ISO_GAME_COLOUR;
        L[l].block = 0;
        if (sv == MM_ISO_SRC_UNKNOWN) { plain = true; break; }
        if (!MM_ISO_SRC_VALID(sv)) continue;
        const MmIsoShape *s = &m->shape[l][MM_ISO_SRC_ID(sv)];
        if (!s->valid) { plain = true; break; }
        const int sx = MM_ISO_SRC_X(sv), sy = MM_ISO_SRC_Y(sv);
        L[l].s = s;
        L[l].v1 = s->rep ? s->rep->px[sy][sx] : s->px[sy][sx];
        L[l].own1 = s->rep ? s->rep->rgb[sy][sx] : MM_ISO_GAME_COLOUR;
        if (s->hd && s->hd->k == K) {
          L[l].hd = s->hd;
          L[l].block = s->hd->block[sy * MM_ISO_SHAPE_W + sx];
          L[l].at = (size_t)sy * K * SW + (size_t)sx * K;
          finer = true;
        } else if (L[l].v1) {
          L[l].block = MM_ISO_HD_ANY | MM_ISO_HD_ALL | (L[l].v1 & MM_ISO_PRIORITY);
        }
      }
      HdSprite sp;
      memset(&sp, 0, sizeof sp);
      if (!plain && n->sprite) {
        sp.z = n->sprite;
        sp.col1 = p->cgram[n->sprite & 0xff] & 0x7fff;
        const uint32_t ob = n->obj;
        const int slot = MM_NATIVE_OBJ_VALID(ob) ? MM_NATIVE_OBJ_SLOT(ob) : -1;
        if (slot >= 0 && slot < m->nsprite && m->sprite[slot].hd &&
            m->sprite[slot].hd->k == K) {
          const MmIsoSprite *s = &m->sprite[slot];
          sp.hd = s->hd;
          sp.stride = s->size * K;
          sp.at = (size_t)MM_NATIVE_OBJ_Y(ob) * K * sp.stride + (size_t)MM_NATIVE_OBJ_X(ob) * K;
          sp.hflip = MM_NATIVE_OBJ_HFLIP(ob);
          sp.vflip = MM_NATIVE_OBJ_VFLIP(ob);
          sp.over = MM_NATIVE_OBJ_OVER(ob);
          finer = true;
        }
      }
      if (plain || !finer) continue;
      /* Only where the pixel is still what these note it as: the same
       * composition at the canvas's resolution must give it. Anything drawn
       * over it or done to it since keeps it as it is. */
      const unsigned v1[2] = {L[0].v1, L[1].v1};
      const uint16_t own1[2] = {L[0].own1, L[1].own1};
      unsigned col1;
      int layer1;
      hd_pick(p, n->rest, sp.z, sp.z ? sp.col1 : kHdNone, v1, own1, &col1, &layer1);
      if (n->path != check_path || col1 != check_col || layer1 != check_layer) {
        check_path = n->path;
        check_col = col1;
        check_layer = layer1;
        check_out = hd_colour(p, col1, layer1, n->path);
      }
      if (check_out != c) continue;
      /* The finer pixels. Where the winner's are all opaque and the other
       * layer cannot rise above it, they are all the winner's; otherwise
       * each is composed again. A pixel's finer ones mostly repeat a colour
       * or two, the canvas's own above all. */
      const int w = layer1, other_l = 1 - layer1;
      const bool alone =
          w >= 0 && w < 2 && (L[w].block & MM_ISO_HD_ALL) &&
          (!(L[other_l].block & MM_ISO_HD_ANY) ||
           MmNativeBgPixel(other_l, L[other_l].block & MM_ISO_PRIORITY) <
               MmNativeBgPixel(w, L[w].v1)) &&
          (!sp.z || sp.z < MmNativeBgPixel(w, L[w].v1));
      unsigned memo_col = col1;
      int memo_layer = layer1;
      uint32_t memo_out = c;
      for (int dy = 0; dy < K; dy++)
        for (int dx = 0; dx < K; dx++) {
          unsigned col;
          int layer;
          if (alone) {
            layer = w;
            if (L[w].hd) {
              const size_t i = L[w].at + (size_t)dy * SW + dx;
              const uint16_t own = L[w].hd->rgb[i];
              col = own != MM_ISO_GAME_COLOUR ? own : p->cgram[L[w].hd->px[i] & 0x7f] & 0x7fff;
            } else {
              col = col1;
            }
          } else {
            unsigned v[2];
            uint16_t own[2];
            for (int l = 0; l < 2; l++) {
              if (L[l].hd) {
                const size_t i = L[l].at + (size_t)dy * SW + dx;
                v[l] = L[l].hd->px[i];
                own[l] = L[l].hd->rgb[i];
              } else {
                v[l] = L[l].v1;
                own[l] = L[l].own1;
              }
            }
            hd_pick(p, n->rest, sp.z, hd_sprite_col(p, &sp, K, dx, dy), v, own, &col, &layer);
            /* Terrain and sprites give way to what lies behind them, but not
             * to the bare backdrop: the canvas fills that with ground of its
             * own at its resolution, which the finer picture does not know. */
            if (layer == 5 && layer1 != 5) {
              col = col1;
              layer = layer1;
            }
          }
          if (col != memo_col || layer != memo_layer) {
            memo_col = col;
            memo_layer = layer;
            memo_out = col == col1 && layer == layer1 ? c : hd_colour(p, col, layer, n->path);
          }
          o[(size_t)dy * OW + dx] = memo_out;
        }
      drawn++;
    }
  }
  j->drawn[(unsigned)y0 * 64u / (unsigned)(v->height ? v->height : 1) % 64] += drawn;
}

bool MmRendererHd(MmRenderer *r) {
  r->hd_drawn = 0;
  if (!hd_ready(r) || !r->pixels || !r->hd_used) return false;
  HdJob job;
  memset(&job, 0, sizeof job);
  job.r = r;
  MmPoolRun(hd_rows, &job, r->view.height, 8);
  r->hd_drawn = 0;
  for (int i = 0; i < 64; i++) r->hd_drawn += job.drawn[i];
  return true;
}

void MmRendererLine(MmRenderer *r, const Ppu *p, const uint8_t *ram,
                    int line, const uint32_t *native_row) {
  if (!r->pixels || !p || !ram || !native_row || line < 0 || line >= 224) return;
  s_obj_line = p->objBuffer.data + kPpuExtraLeftRight;
  s_iso_shapes = s_iso_rep = NULL;
  s_hd_on = false;
  hd_line(r, p, line);
  renderer_line(r, p, ram, line, native_row, false);
}

void MmRendererLineNative(MmRenderer *r, const Ppu *p, const uint8_t *ram,
                          int line, uint32_t *row) {
  if (!r->pixels || !p || !ram || !row || line < 0 || line >= 224) return;
  hd_line(r, p, line);
  if (line == 0) r->hd_used = false;
  /* The frame begins before its first line is drawn: which screen this is,
   * and so whether BG1 and BG2 are the terrain, is what the line needs. It
   * begins with the colour state checked, as it does after a PPU line. */
  if (line == 0) {
    s_win_left = window_contains(p, 5, 0);
    s_win_right = window_contains(p, 5, 255);
    colour_state_check(p);
    begin_frame(r, p, ram);
  }
  row_camera(r, p);
  MmNativeTerrain t, *tp = NULL;
  if (r->terrain) {
    if (iso_gfx(r)) {
      /* The view is the game's live buffer; the margins are drawn from the
       * island the canvas remembers as well, so both are prepared. */
      if (line == 0 || !r->iso_ready)
        MmIsoPrepare(r->iso_gfx, p, ram, ram + kIsoBuffer, r->iso_full);
      r->iso_ready = true;
      /* MM_ISO_EXPORT=<dir>: every shape the game shows, written once as a
       * picture, and a sheet of each screen's shapes when one is new. */
      if (line == 0) {
        static int export_on = -1;
        static const char *export_dir;
        static unsigned export_frame;
        if (export_on < 0) {
          export_dir = getenv("MM_ISO_EXPORT");
          export_on = export_dir && *export_dir;
        }
        if (export_on) {
          char tag[32];
          snprintf(tag, sizeof tag, "m%02x_f%06u", r->mode, export_frame++);
          MmIsoExport(r->iso_gfx, p, export_dir, tag);
        }
      }
      t.iso = r->iso_gfx;
      t.ids = ram + kIsoBuffer;
      t.cam_x = r->cam_x;
      t.cam_y = r->cam_y;
      t.notes = hd_ready(r) ? r->hd_notes + (size_t)(line + r->view.core_y) * r->view.width +
                                  r->view.core_x
                            : NULL;
      if (line == 0) hd_sprite_table(r, p);
      t.frame = r->hd_frame;
      tp = &t;
    }
  } else {
    r->iso_ready = false;
  }
  if (!MmNativeLine(p, ram, tp, line, row, r->native_obj)) {
    for (int i = 0; i < 256; i++) r->native_obj[i] = 0x0500;
  }
  s_obj_line = r->native_obj;
  s_iso_shapes = r->terrain && r->iso_ready ? r->iso_gfx : NULL;
  s_iso_rep = s_iso_shapes && s_iso_shapes->replaced ? s_iso_shapes : NULL;
  s_hd_on = s_iso_shapes && hd_ready(r) &&
            (s_iso_shapes->replaced_hd || s_iso_shapes->sprites_hd);
  r->hd_used |= s_hd_on;
  renderer_line(r, p, ram, line, row, line == 0);
}

static void renderer_line(MmRenderer *r, const Ppu *p, const uint8_t *ram,
                          int line, const uint32_t *native_row, bool begun) {
  if (s_prof_on < 0) {
    s_prof_on = getenv("MM_AR_PROFILE") != NULL;
    if (s_prof_on) atexit(prof_report);
  }
  s_win_left = window_contains(p, 5, 0);
  s_win_right = window_contains(p, 5, 255);
  colour_state_check(p);
  memcpy(r->native_frame + (size_t)line * 256, native_row, 256 * sizeof *native_row);
  if (line == 0) {
    if (s_prof_on) s_prof_frames++;
    if (!begun) PROF(kProfBegin, begin_frame(r, p, ram));
    /* Rows above the original view use line 0's PPU state. */
    PROF(kProfRows, for (int y = -r->view.core_y; y < 0; y++) render_row(r, p, ram, y, native_row));
  }
  PROF(kProfRows, render_row(r, p, ram, line, native_row));
  if (line == 223) {
    PROF(kProfRows, for (int y = 224; y < r->view.height - r->view.core_y; y++)
                      render_row(r, p, ram, y, native_row));
    /* Back to the model only when the world has stopped being rewritten, the
     * screen is not one of the fades, and the picture agrees again. Any one
     * of the three alone lets the next screen's map through behind the old
     * one: the rewrite can land entirely outside the view, where the picture
     * has nothing to disagree with. */
    /* Whether this screen is split, for the next frame's HUD layout: a row
     * picking the second camera is what says so, and by then the frame's
     * upper rows are already drawn. The layout does not change within a
     * frame, and one frame of lag entering versus mode is not visible. */
    r->split = r->split_seen;
    r->split_seen = false;
    if (r->iso_changed) r->stale = true;
    else if (r->stale && r->iso_stable >= 4 && !r->fading &&
             model_describes_picture(r))
      r->stale = false;
    if (r->stale && r->terrain) {
      PROF(kProfFade, fade_margins(r, p));
    } else {
      PROF(kProfBeyond, blur_beyond(r, p));
      PROF(kProfFreeze, freeze_canvas(r, p));
    }
    /* The attack screens, and only those. The battlefield's margins are
     * where the widescreen is played in and they stay as they are drawn.
     * The setting governs the ground an attack makes visible that the game
     * itself does not show, and nothing else. */
    mark_seen(r, p);
    if (r->terrain && !r->battle && !r->split) PROF(kProfMapBlur, map_blur_margins(r, p));
    else r->blur_valid = false;
    PROF(kProfSmooth, smooth_hud_canvas(r));
    PROF(kProfPace, draw_build_pace(r, p, ram));
  }
}

/* The view's two terrain rows at `line`, from the shapes as whole graphics
 * (mm_iso.c), each at the world row its mosaic puts it on. */
static void iso_view_rows(MmRenderer *r, const Ppu *p, const uint8_t *ram, int line,
                          uint8_t rows[2][256]) {
  const uint8_t *iso = s_iso ? s_iso : ram + kIsoBuffer;
  const int mosaic = PPU_mosaicSize(p);
  for (int layer = 0; layer < 2; layer++) {
    int my = line;
    if (mosaic > 1 && PPU_mosaicEnabled(p, layer))
      my = MmNativeMosaicStart(line + 1) - 1;
    MmIsoRow(r->iso_gfx, p, ram, iso, layer, r->cam_y + my, r->cam_x, 256, rows[layer]);
  }
}

/* MM_ISO_SELFTEST=1: on the first terrain frame, every pixel of the whole id
 * grid's world, on both layers, from the shape pictures and from the word
 * model the PPU oracle verifies -- they must agree everywhere, not just where
 * a camera happened to look. Prints the count and both timings. */
static void iso_selftest(MmRenderer *r, const Ppu *p, const uint8_t *ram) {
  const uint8_t *iso = s_iso ? s_iso : ram + kIsoBuffer;
  enum { kX0 = -96, kX1 = 256 * 48 + 96, kY0 = -72, kY1 = 128 * 24 + 72 };
  static uint8_t row[kX1 - kX0];
  uint64_t px = 0, miss = 0;
  double t_iso = 0, t_word = 0;
  for (int layer = 0; layer < 2; layer++) {
    const unsigned base = PPU_bgTileAdr(p, layer);
    for (int wy = kY0; wy < kY1; wy++) {
      clock_t t0 = clock();
      MmIsoRow(r->iso_gfx, p, ram, iso, layer, wy, kX0, kX1 - kX0, row);
      clock_t t1 = clock();
      for (int wx = kX0; wx < kX1; wx += 8) {
        const unsigned word = MmTerrainWord(ram, layer, wx >> 3, wy >> 3);
        uint8_t ci[8];
        tile_row4(p, word, base, wy, ci);
        for (int i = 0; i < 8; i++) {
          const unsigned want = ci[i] ? ci[i] | ((word & 0x2000) ? MM_ISO_PRIORITY : 0) : 0;
          px++;
          if (row[wx + i - kX0] != want && ++miss <= 8)
            fprintf(stderr, "[iso-selftest] layer %d (%d,%d): shapes %02x, words %02x\n",
                    layer, wx + i, wy, row[wx + i - kX0], want);
        }
      }
      t_iso += (double)(t1 - t0);
      t_word += (double)(clock() - t1);
    }
  }
  fprintf(stderr, "[iso-selftest] %llu pixels, %llu differ; shapes %.1f ms, words %.1f ms "
          "(%u shape builds)\n", (unsigned long long)px, (unsigned long long)miss,
          1000.0 * t_iso / CLOCKS_PER_SEC, 1000.0 * t_word / CLOCKS_PER_SEC,
          r->iso_gfx->builds);
}

/* A view pixel from those rows, composed exactly as terrain_pixel composes. */
static uint32_t iso_view_pixel(const Ppu *p, const uint8_t rows[2][256], int sx) {
  unsigned ci[2] = {0, 0};
  int rank[2] = {0, 0};
  const int mosaic = PPU_mosaicSize(p);
  const unsigned used = (p->screenEnabled[0] | p->screenEnabled[1]) & 3;
  for (int layer = 0; layer < 2; layer++) {
    if (!(used & (1 << layer))) continue;
    const int mx = mosaic > 1 && PPU_mosaicEnabled(p, layer) ? mosaic_floor(sx, mosaic) : sx;
    const unsigned v = rows[layer][mx];
    ci[layer] = v & 0x7f;
    rank[layer] = ((v & MM_ISO_PRIORITY) ? 3 : 1) - layer + 1;
  }
  int src;
  return terrain_compose(p, ci, rank, NULL, 0, sx, NULL, &src, NULL);
}

/* MM_AR_ORACLE=5 and 6: the whole view drawn natively (mm_native.c) against
 * the PPU with every layer on, every Mode 1 line. 5 takes BG1 and BG2 from
 * the shapes on a terrain screen, 6 from their tilemaps everywhere. */
static void oracle_native(MmRenderer *r, const Ppu *p, const uint8_t *ram, int line,
                          const uint32_t *native_row) {
  MmNativeTerrain t, *tp = NULL;
  if (r->oracle_mode == 5 && r->terrain) {
    if (iso_gfx(r)) {
      /* The view is the game's live buffer; the canvas's remembered island
       * belongs to the margins. */
      if (line == 0) MmIsoPrepare(r->iso_gfx, p, ram, ram + kIsoBuffer, NULL);
      t.iso = r->iso_gfx;
      t.ids = ram + kIsoBuffer;
      t.cam_x = r->cam_x;
      t.cam_y = r->cam_y;
      t.notes = NULL;
      t.frame = 0;
      tp = &t;
    }
  }
  uint32_t mine[256];
  if (!MmNativeLine(p, ram, tp, line, mine, NULL)) return;
  const bool m7 = PPU_mode(p) == 7;
  for (int x = 0; x < 256; x++) {
    r->oracle_pixels++;
    r->oracle_m7_pixels += m7;
    if (mine[x] == native_row[x]) {
      r->oracle_matches++;
      r->oracle_m7_matches += m7;
    }
    else if (getenv("MM_AR_ORACLE_MISS"))
      fprintf(stderr, "[ar-miss] line=%3d x=%3d terrain=%d want=%08x got=%08x\n", line, x,
              tp != NULL, (unsigned)mine[x], (unsigned)native_row[x]);
  }
}

void MmRendererOracle(MmRenderer *r, const Ppu *p, const uint8_t *ram,
                      int line, const uint32_t *native_row) {
  if (line == 0) begin_frame(r, p, ram);
  row_camera(r, p);
  if (r->oracle_mode == 5 || r->oracle_mode == 6) {
    oracle_native(r, p, ram, line, native_row);
    return;
  }
  if (!r->terrain && !r->mode7 && r->oracle_mode != 3) return;
  uint8_t iso_rows[2][256];
  if (r->oracle_mode == 4) {             /* terrain from whole shape graphics */
    if (!r->terrain) return;
    if (!iso_gfx(r)) return;
    if (line == 0) {
      MmIsoPrepare(r->iso_gfx, p, ram, s_iso ? s_iso : ram + kIsoBuffer, NULL);
      static bool tested;
      if (!tested && getenv("MM_ISO_SELFTEST")) { tested = true; iso_selftest(r, p, ram); }
    }
    iso_view_rows(r, p, ram, line, iso_rows);
  }
  for (int x = 0; x < 256; x++) {
    r->oracle_pixels++;
    uint32_t want;
    if (r->oracle_mode == 4) {
      want = iso_view_pixel(p, iso_rows, x);
    } else if (r->oracle_mode == 3) {    /* sprites only: recorded lists vs OAM */
      const uint32_t sp = sprite_at(r, p, x, line);
      want = color(p, sp ? (sp & 0xffff) : 0);
    } else if (r->oracle_mode == 2) {
      want = color(p, bg3_index(p, x, line));
    } else if (r->mode7) {
      const SnesMode7HdTransform t =
          SnesMode7HdMakeTransform(p->m7matrix, p->m7sel, (unsigned)(line + 1));
      want = mode7_pixel(p, &t, x, 0, NULL);
    } else {
      want = terrain_pixel(p, ram, r->cam_x, r->cam_y, x, line, 0, NULL);
    }
    if (want == native_row[x])
      r->oracle_matches++;
    else if (getenv("MM_AR_ORACLE_MISS"))
      fprintf(stderr, "[ar-miss] line=%3d x=%3d cam=%d,%d h=%u v=%u want=%08x got=%08x\n", line, x,
              r->cam_x, r->cam_y, p->hScroll[0], p->vScroll[0], (unsigned)want, (unsigned)native_row[x]);
  }
}
