/* See mm_iso.h. */
#include "mm_iso.h"
#include "snes/ppu.h"
#include "mm_png.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#else
#include <dirent.h>
#endif

/* WRAM offsets into g_ram, which starts at $7E:0000. */
enum {
  kShapes = 0x10000,          /* $7F:0000: 216 bytes per shape */
  kShapeBytes = 216,          /* 9 rows x 12 tilemap words */
  kShapeRow = 24,
  kIsoW = 256,                /* the id grid at $7F:8000 */
  kIsoH = 128,
  kTileWords = 0x4000,        /* 1024 4bpp tiles of 16 words */
  kChunk = 1024,              /* pixels per MmIsoRow pass */
};

static unsigned u16(const uint8_t *d, size_t o) { return d[o] | (unsigned)d[o + 1] << 8; }

static int floordiv(int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

/* One row of a 4bpp tile: CGRAM index | MM_ISO_PRIORITY, 0 where clear. The
 * decode is mm_renderer.c's tile_row4 with the tile's priority added. */
static void tile_row(const Ppu *p, unsigned word, unsigned base, int y, uint8_t out[8]) {
  const int row = (word & 0x8000) ? 7 - (y & 7) : (y & 7);
  const unsigned at = base + (word & 1023) * 16 + row;
  const unsigned lo = p->vram[at & 0x7fff], hi = p->vram[(at + 8) & 0x7fff];
  const unsigned pal = ((word >> 10) & 7) * 16;
  const unsigned pri = (word & 0x2000) ? MM_ISO_PRIORITY : 0;
  for (int x = 0; x < 8; x++) {
    const int bit = (word & 0x4000) ? x : 7 - x;
    const unsigned ci = ((lo >> bit) & 1) | ((lo >> (bit + 8)) & 1) << 1 |
                        ((hi >> bit) & 1) << 2 | ((hi >> (bit + 8)) & 1) << 3;
    out[x] = (uint8_t)(ci ? (ci + pal) | pri : 0);
  }
}

static void build(MmIso *m, const Ppu *p, const uint8_t *ram, int layer, unsigned id) {
  MmIsoShape *s = &m->shape[layer][id];
  const uint8_t *def = ram + kShapes + id * kShapeBytes;
  const unsigned base = m->base[layer];
  for (int dr = 0; dr < 9; dr++) {
    s->word_mask[dr] = 0;
    for (int dc = 0; dc < 12; dc++) {
      const unsigned w = u16(def, (size_t)(dr * kShapeRow + dc * 2));
      s->words[dr][dc] = (uint16_t)w;
      if (w) s->word_mask[dr] |= (uint16_t)(1u << dc);
      for (int y = 0; y < 8; y++) {
        uint8_t *dst = &s->px[dr * 8 + y][dc * 8];
        if (w) tile_row(p, w, base, y, dst);
        else memset(dst, 0, 8);
      }
    }
  }
  s->base = (uint16_t)base;
  s->vram_gen = m->vram_gen[layer];
  s->valid = true;
  uint64_t h = 0xcbf29ce484222325ull;            /* FNV-1a over the picture */
  s->colours[0] = s->colours[1] = 0;
  for (int y = 0; y < MM_ISO_SHAPE_H; y++)
    for (int x = 0; x < MM_ISO_SHAPE_W; x++) {
      const unsigned v = s->px[y][x];
      h = (h ^ v) * 0x100000001b3ull;
      if (v) s->colours[(v >> 6) & 1] |= 1ull << (v & 63);
    }
  s->colours[0] &= ~1ull;                        /* index 0 is clear, not a colour */
  for (int dr = 0; dr < 9; dr++)
    for (int dc = 0; dc < 12; dc++) {
      const unsigned w = s->words[dr][dc];
      h = (h ^ (w ? (w & 0x3c00u) | 1u : 0u)) * 0x100000001b3ull;
    }
  s->hash = h;
  s->mapped = 0;                                 /* look its replacement up again */
  m->builds++;
}

static bool current(const MmIso *m, int layer, unsigned id, const uint8_t *ram) {
  const MmIsoShape *s = &m->shape[layer][id];
  if (!s->valid || s->base != m->base[layer] || s->vram_gen != m->vram_gen[layer])
    return false;
  const uint8_t *def = ram + kShapes + id * kShapeBytes;
  for (int dr = 0; dr < 9; dr++)
    for (int dc = 0; dc < 12; dc++)
      if (s->words[dr][dc] != u16(def, (size_t)(dr * kShapeRow + dc * 2))) return false;
  return true;
}

/* The tile area a layer decodes from is one run of words, except that VRAM
 * is 32K words and a base near the top wraps: compared, and copied, in its
 * one or two pieces. */
static bool tile_area_same(const Ppu *p, unsigned base, const uint16_t copy[kTileWords]) {
  const unsigned start = base & 0x7fff;
  const unsigned first = start + kTileWords <= 0x8000 ? kTileWords : 0x8000 - start;
  return memcmp(copy, &p->vram[start], first * sizeof copy[0]) == 0 &&
         (first == kTileWords ||
          memcmp(copy + first, &p->vram[0], (kTileWords - first) * sizeof copy[0]) == 0);
}

/* After tile_area_same said no: which of the 1024 tiles differ from the copy,
 * the copy brought up to date with them. Returns how many. */
static int tile_area_update(const Ppu *p, unsigned base, uint16_t copy[kTileWords],
                            uint8_t moved[kTileWords / 16]) {
  int n = 0;
  for (unsigned tile = 0; tile < kTileWords / 16; tile++) {
    const unsigned at = ((base & 0x7fff) + tile * 16) & 0x7fff;
    uint16_t *c = &copy[tile * 16];
    bool same = true;
    if (at + 16 <= 0x8000) {
      same = memcmp(c, &p->vram[at], 16 * sizeof *c) == 0;
      if (!same) memcpy(c, &p->vram[at], 16 * sizeof *c);
    } else {
      for (unsigned k = 0; k < 16; k++) {
        const uint16_t v = p->vram[(at + k) & 0x7fff];
        if (c[k] != v) { c[k] = v; same = false; }
      }
    }
    moved[tile] = !same;
    n += !same;
  }
  return n;
}

/* Whether a shape's picture uses any of the tiles marked in `moved`. */
static bool uses_moved(const MmIsoShape *s, const uint8_t moved[kTileWords / 16]) {
  for (int dr = 0; dr < 9; dr++)
    for (int dc = 0; dc < 12; dc++) {
      const unsigned w = s->words[dr][dc];
      if (w && moved[w & 0x3ff]) return true;
    }
  return false;
}

static void tile_area_copy(const Ppu *p, unsigned base, uint16_t out[kTileWords]) {
  const unsigned start = base & 0x7fff;
  const unsigned first = start + kTileWords <= 0x8000 ? kTileWords : 0x8000 - start;
  memcpy(out, &p->vram[start], first * sizeof out[0]);
  if (first < kTileWords) memcpy(out + first, &p->vram[0], (kTileWords - first) * sizeof out[0]);
}

/* ── colours and names ───────────────────────────────────────────────────── */

/* The colours Palette_AnimateCycle ($03:84E7) cycles (docs/RAM_MAP.md,
 * "Timers and colour cycles"). Every 9 frames it rotates the water, CGRAM
 * $2B-$2D and $5B-$5D, through three colours the stage picks: each entry
 * shows each of them in turn, so the three as a set stay put while the cycle
 * runs and tell the islands' waters apart. $6B steps every 3 frames and $7B
 * every 5 through the sixteen words of a table, $11:CD20 and $11:CD00, the
 * same on every stage: a pulse up to a bright colour and back. */
static int water_cycle(unsigned i) {
  return i >= 0x2b && i <= 0x2d ? 0 : i >= 0x5b && i <= 0x5d ? 1 : -1;
}

/* $EB, in a sprite palette, takes $6B's colours step for step. */
static int pulse_cycle(unsigned i) {
  return i == 0x6b || i == 0xeb ? 0 : i == 0x7b ? 1 : -1;
}

static void water_set(const Ppu *p, int w, uint16_t set[3]) {
  const unsigned base = w ? 0x5b : 0x2b;
  for (int k = 0; k < 3; k++) set[k] = (uint16_t)(p->cgram[base + k] & 0x7fff);
  for (int a = 0; a < 2; a++)
    for (int b = a + 1; b < 3; b++)
      if (set[b] < set[a]) { const uint16_t t = set[a]; set[a] = set[b]; set[b] = t; }
}

/* A shape's name on disk: its colour indices and the colours they stand for.
 * The same hill on the green island and on the snow island is one picture in
 * the game but two to whoever replaces it. A cycled entry stands for the
 * cycle, not for the step it is at, or a shape would take a new name at every
 * step: the water by its set of three colours, $6B and $7B not at all. */
static uint64_t shape_key(const MmIsoShape *s, const Ppu *p) {
  uint64_t h = s->hash;
  bool water[2] = {false};
  for (unsigned i = 1; i < 128; i++) {
    if (!(s->colours[i >> 6] >> (i & 63) & 1) || pulse_cycle(i) >= 0) continue;
    const int w = water_cycle(i);
    if (w >= 0) {
      water[w] = true;
      h = (h ^ i << 16) * 0x100000001b3ull;
    } else {
      h = (h ^ (i << 16 | p->cgram[i])) * 0x100000001b3ull;
    }
  }
  for (int w = 0; w < 2; w++)
    if (water[w]) {
      uint16_t set[3];
      water_set(p, w, set);
      for (int k = 0; k < 3; k++) h = (h ^ (0x800000u | (unsigned)w << 16 | set[k])) * 0x100000001b3ull;
    }
  return h;
}

/* ── replacements ────────────────────────────────────────────────────────── */

void MmIsoSetReplacementDir(MmIso *m, const char *dir, const uint8_t *rom, size_t rom_size) {
  snprintf(m->dir, sizeof m->dir, "%s", dir ? dir : "");
  m->hd_k = MmIsoHdScale(m->dir);
  static const uint16_t table[2] = {0xcd20, 0xcd00};   /* in bank $11 */
  for (int c = 0; c < 2; c++)
    for (int k = 0; k < 16; k++) {
      const size_t off = 0x11u * 0x8000u + (table[c] & 0x7fffu) + 2u * (unsigned)k;
      m->pulse[c][k] = rom && off + 1 < rom_size
                           ? (uint16_t)((rom[off] | rom[off + 1] << 8) & 0x7fff) : 0;
    }
  for (int layer = 0; layer < 2; layer++)
    for (int id = 0; id < MM_ISO_SHAPES; id++) m->shape[layer][id].mapped = 0;
}

void MmIsoRelease(MmIso *m) {
  for (int layer = 0; layer < 2; layer++)
    for (int id = 0; id < MM_ISO_SHAPES; id++) {
      m->shape[layer][id].rep = NULL;
      m->shape[layer][id].hd = NULL;
      m->shape[layer][id].mapped = 0;
    }
  for (int i = 0; i < m->nsprite; i++) free(m->sprite[i].px);
  m->nsprite = 0;
  memset(m->sprite_slot, 0, sizeof m->sprite_slot);
  for (int i = 0; i < m->ncache; i++) {
    MmIsoCacheEntry *e = &m->cache[i];
    free(e->rgba);
    free(e->rep);
    free(e->hd_rgba);
    if (e->hd) {
      free(e->hd->px);
      free(e->hd->rgb);
      free(e->hd->block);
      free(e->hd);
    }
  }
  m->ncache = 0;
}

/* A PNG's size from its header, without decoding it. */
static bool png_size(const char *path, int *w, int *h) {
  FILE *f = fopen(path, "rb");
  if (!f) return false;
  uint8_t b[24];
  const bool ok = fread(b, 1, sizeof b, f) == sizeof b && b[1] == 'P' && b[2] == 'N' &&
                  b[3] == 'G' && memcmp(b + 12, "IHDR", 4) == 0;
  fclose(f);
  if (!ok) return false;
  *w = b[16] << 24 | b[17] << 16 | b[18] << 8 | b[19];
  *h = b[20] << 24 | b[21] << 16 | b[22] << 8 | b[23];
  return true;
}

/* The scale of a replacement w x h for a picture bw x bh: 1 at the original
 * size, 2 to MM_ISO_HD_MAX at a multiple of it, 0 for anything else. */
static int file_scale_of(int w, int h, int bw, int bh) {
  if (w % bw || h % bh) return 0;
  const int k = w / bw;
  return k >= 1 && k <= MM_ISO_HD_MAX && h == k * bh ? k : 0;
}

static int file_scale(int w, int h) {
  return file_scale_of(w, h, MM_ISO_SHAPE_W, MM_ISO_SHAPE_H);
}

/* The scale a file in the folder asks for, by its name and its size: a
 * shape_*.png against 96 x 72, a sprite<s>_*.png against s x s. */
static int named_scale(const char *dir, const char *name) {
  int size = 0;
  const size_t n = strlen(name);
  if (n < 4 || strcmp(name + n - 4, ".png")) return 0;
  if (strncmp(name, "shape_", 6) == 0) size = -1;
  else if (sscanf(name, "sprite%d_", &size) != 1 || size < 8 || size > MM_ISO_SPRITE_MAX) return 0;
  char path[640];
  snprintf(path, sizeof path, "%s/%s", dir, name);
  int w = 0, h = 0;
  if (!png_size(path, &w, &h)) return 0;
  return size < 0 ? file_scale(w, h) : file_scale_of(w, h, size, size);
}

int MmIsoHdScale(const char *dir) {
  int best = 1;
  if (!dir || !*dir) return best;
#ifdef _WIN32
  char path[640];
  snprintf(path, sizeof path, "%s/*.png", dir);
  struct _finddata_t fd;
  const intptr_t h = _findfirst(path, &fd);
  if (h == -1) return best;
  do {
    const int k = named_scale(dir, fd.name);
    if (k > best) best = k;
  } while (_findnext(h, &fd) == 0);
  _findclose(h);
#else
  DIR *d = opendir(dir);
  if (!d) return best;
  for (struct dirent *e; (e = readdir(d)) != NULL;) {
    const int k = named_scale(dir, e->d_name);
    if (k > best) best = k;
  }
  closedir(d);
#endif
  return best;
}

/* The cache entry for `key`, its file read once: later lookups, found or
 * not, are the cache. NULL once the cache is full: keys beyond it are drawn
 * as the game draws them. `sprite` is the sprite picture's size, 0 for a
 * shape: it names the file and gives the size it is a multiple of. A sprite's
 * file counts only above the original resolution. */
static MmIsoCacheEntry *replacement_entry(MmIso *m, uint64_t key, int sprite) {
  for (int i = 0; i < m->ncache; i++)
    if (m->cache[i].key == key) return &m->cache[i];
  if (m->ncache == MM_ISO_CACHE) {
    static bool told;
    if (!told) fprintf(stderr, "[shapes] %d keys looked up: no more are\n", MM_ISO_CACHE);
    told = true;
    return NULL;
  }
  char path[640];
  if (sprite)
    snprintf(path, sizeof path, "%s/sprite%d_%016llx.png", m->dir, sprite,
             (unsigned long long)key);
  else
    snprintf(path, sizeof path, "%s/shape_%016llx.png", m->dir, (unsigned long long)key);
  int w = 0, h = 0;
  uint8_t *rgba = MmPngLoadRgba(path, &w, &h);
  const int bw = sprite ? sprite : MM_ISO_SHAPE_W, bh = sprite ? sprite : MM_ISO_SHAPE_H;
  int k = rgba ? file_scale_of(w, h, bw, bh) : 0;
  if (rgba && (!k || (sprite && k == 1))) {
    fprintf(stderr, "[shapes] %s is %dx%d, not %dx%d%s or a multiple up to %d: ignored\n",
            path, w, h, bw, bh, sprite ? " times 2" : "", MM_ISO_HD_MAX);
    free(rgba);
    rgba = NULL;
    k = 0;
  }
  if (rgba) fprintf(stderr, "[shapes] using %s (%dx)\n", path, k);
  MmIsoCacheEntry *e = &m->cache[m->ncache++];
  memset(e, 0, sizeof *e);
  e->key = key;
  if (k == 1) {
    e->rgba = rgba;
  } else if (k > 1) {
    e->hd_rgba = rgba;
    e->hd_file_k = k;
  }
  return e;
}

/* Does `c` -- a 15-bit colour from a replacement -- equal what the game shows
 * at CGRAM index `i`? For a cycled entry, any colour of its cycle counts: the
 * exported picture caught the cycle at one of its steps. */
static bool game_colour(const MmIso *m, const Ppu *p, unsigned i, unsigned c) {
  const int w = water_cycle(i), pc = pulse_cycle(i);
  if (w >= 0) {
    uint16_t set[3];
    water_set(p, w, set);
    return set[0] == c || set[1] == c || set[2] == c;
  }
  if (pc < 0) return (p->cgram[i] & 0x7fff) == c;
  for (int k = 0; k < 16; k++)
    if (m->pulse[pc][k] == c) return true;
  return false;
}

/* The replacement's pixels as the renderer draws them. A pixel inside one of
 * the shape's tiles that is opaque in the file is drawn; one transparent there
 * is clear. Where the file keeps the colour the game gives the pixel, the
 * game's index stays and with it fades and colour cycles; anywhere else the
 * file's colour stands, keeping the tile's priority. Pixels outside the
 * shape's tiles are not drawn -- they would land on a neighbour's. */
static void rep_map(const MmIso *m, const Ppu *p, const MmIsoShape *s, const uint8_t *rgba,
                    MmIsoRep *r) {
  for (int y = 0; y < MM_ISO_SHAPE_H; y++)
    for (int x = 0; x < MM_ISO_SHAPE_W; x++) {
      const unsigned w = s->words[y >> 3][x >> 3];
      const uint8_t *q = rgba + ((size_t)y * MM_ISO_SHAPE_W + x) * 4;
      r->rgb[y][x] = MM_ISO_GAME_COLOUR;
      if (!w || q[3] < 128) {
        r->px[y][x] = 0;
        continue;
      }
      const unsigned c = (unsigned)(q[0] >> 3) | (unsigned)(q[1] >> 3) << 5 |
                         (unsigned)(q[2] >> 3) << 10;
      const unsigned orig = s->px[y][x];
      if (orig && game_colour(m, p, orig & 0x7f, c)) {
        r->px[y][x] = (uint8_t)orig;
        continue;
      }
      r->px[y][x] = (uint8_t)(orig ? orig
                                   : (((w >> 10) & 7) * 16 + 1) |
                                         ((w & 0x2000) ? MM_ISO_PRIORITY : 0));
      r->rgb[y][x] = (uint16_t)c;
    }
}

/* A file above the original resolution, drawn at the session's scale K:
 * each of the shape's 96 x 72 pixels becomes K x K, from the file's nearest
 * pixel. Inside the shape's tiles the file has its own outline: a pixel
 * clear in it is clear, and an opaque one is drawn even where the game's
 * picture is clear. A colour the game shows at one of the indices the
 * picture uses, in the palette of the game's pixel -- or of its tile, where
 * the game draws nothing -- keeps that index, so palettes and colour cycles
 * still reach it; any other colour is drawn as it is. Each pixel keeps the
 * priority of its tile. Outside the shape's tiles nothing is drawn: they
 * are a neighbour's. */
static MmIsoHd *hd_map(const MmIso *m, const Ppu *p, const MmIsoShape *s,
                       const MmIsoCacheEntry *e) {
  const int K = m->hd_k, kf = e->hd_file_k;
  const int W = MM_ISO_SHAPE_W * K, H = MM_ISO_SHAPE_H * K;
  MmIsoHd *hd = calloc(1, sizeof *hd);
  if (!hd) return NULL;
  hd->k = K;
  hd->px = malloc((size_t)W * H);
  hd->rgb = malloc((size_t)W * H * sizeof *hd->rgb);
  hd->block = calloc((size_t)MM_ISO_SHAPE_W * MM_ISO_SHAPE_H, 1);
  if (!hd->px || !hd->rgb || !hd->block) {
    free(hd->px);
    free(hd->rgb);
    free(hd->block);
    free(hd);
    return NULL;
  }
  for (int Y = 0; Y < H; Y++)
    for (int X = 0; X < W; X++) {
      const size_t i = (size_t)Y * W + X;
      const int x = X / K, y = Y / K;
      const unsigned orig = s->px[y][x], w = s->words[y >> 3][x >> 3];
      const unsigned pri = (w & 0x2000) ? MM_ISO_PRIORITY : 0;
      hd->px[i] = 0;
      hd->rgb[i] = MM_ISO_GAME_COLOUR;
      if (!w) continue;
      const int fx = X * kf / K, fy = Y * kf / K;
      const uint8_t *q = e->hd_rgba + ((size_t)fy * MM_ISO_SHAPE_W * kf + fx) * 4;
      if (q[3] < 128) continue;
      const unsigned c = (unsigned)(q[0] >> 3) | (unsigned)(q[1] >> 3) << 5 |
                         (unsigned)(q[2] >> 3) << 10;
      const unsigned pal = orig ? orig & 0x70 : ((w >> 10) & 7) * 16;
      int found = orig && game_colour(m, p, orig & 0x7f, c) ? (int)(orig & 0x7f) : -1;
      for (unsigned n = 1; n < 16 && found < 0; n++) {
        const unsigned idx = pal | n;
        if ((s->colours[idx >> 6] >> (idx & 63) & 1) && game_colour(m, p, idx, c))
          found = (int)idx;
      }
      if (found >= 0) {
        hd->px[i] = (uint8_t)(found | pri);
      } else {
        hd->px[i] = (uint8_t)((orig ? orig & 0x7f : pal | 1) | pri);
        hd->rgb[i] = (uint16_t)c;
      }
    }
  for (int y = 0; y < MM_ISO_SHAPE_H; y++)
    for (int x = 0; x < MM_ISO_SHAPE_W; x++) {
      unsigned opaque = 0;
      for (int dy = 0; dy < K; dy++)
        for (int dx = 0; dx < K; dx++)
          opaque += hd->px[(size_t)(y * K + dy) * W + x * K + dx] != 0;
      const unsigned w = s->words[y >> 3][x >> 3];
      hd->block[y * MM_ISO_SHAPE_W + x] =
          (uint8_t)((opaque ? MM_ISO_HD_ANY : 0) | (opaque == (unsigned)(K * K) ? MM_ISO_HD_ALL : 0) |
                    ((w & 0x2000) ? MM_ISO_PRIORITY : 0));
    }
  return hd;
}

/* Whether the colours a mapping depends on moved: the BG palettes outside the
 * cycles, or a water cycle's set of colours. */
static void track_colours(MmIso *m, const Ppu *p) {
  bool moved = false;
  for (unsigned i = 0; i < 128; i++) {
    const uint16_t c = (uint16_t)(p->cgram[i] & 0x7fff);
    if (water_cycle(i) >= 0 || pulse_cycle(i) >= 0) continue;
    if (m->cgram_copy[i] != c) { m->cgram_copy[i] = c; moved = true; }
  }
  for (int w = 0; w < 2; w++) {
    uint16_t set[3];
    water_set(p, w, set);
    if (memcmp(set, m->water_copy[w], sizeof set) != 0) {
      memcpy(m->water_copy[w], set, sizeof set);
      moved = true;
    }
  }
  if (moved || !m->colour_gen) m->colour_gen++;
}

static void map_replacements(MmIso *m, const Ppu *p) {
  m->replaced = m->replaced_hd = 0;
  for (int layer = 0; layer < 2; layer++)
    for (unsigned id = 1; id < MM_ISO_SHAPES; id++) {
      MmIsoShape *s = &m->shape[layer][id];
      if (!m->used[layer][id] || !s->valid) continue;
      if (s->mapped != m->colour_gen) {
        s->mapped = m->colour_gen;
        s->key = shape_key(s, p);
        MmIsoCacheEntry *e = replacement_entry(m, s->key, 0);
        if (e && e->rgba && !e->rep && (e->rep = malloc(sizeof *e->rep)) != NULL)
          rep_map(m, p, s, e->rgba, e->rep);
        if (e && e->hd_rgba && m->hd_k > 1 && !e->hd) e->hd = hd_map(m, p, s, e);
        s->rep = e ? e->rep : NULL;
        s->hd = e && m->hd_k > 1 ? e->hd : NULL;
      }
      if (s->rep) m->replaced++;
      if (s->hd) m->replaced_hd++;
    }
}

/* ── sprites ─────────────────────────────────────────────────────────────── */

static int size_code(int size) { return size <= 8 ? 0 : size <= 16 ? 1 : size <= 32 ? 2 : 3; }

/* The two sprite tile tables -- 256 tiles each, at the PPU's two bases -- and
 * the sprite palettes, compared with what the pictures were made from. */
void MmIsoSpritesPrepare(MmIso *m, const Ppu *p) {
  const uint16_t base[2] = {(uint16_t)PPU_objTileAdr1(p), (uint16_t)PPU_objTileAdr2(p)};
  bool same = m->sprite_copied && base[0] == m->sprite_base[0] && base[1] == m->sprite_base[1];
  for (int t = 0; t < 2 && same; t++)
    for (unsigned i = 0; i < 256 * 16 && same; i++)
      same = m->sprite_vram[t][i] == p->vram[(base[t] + i) & 0x7fff];
  for (unsigned i = 0; i < 128 && same; i++)
    same = pulse_cycle(128 + i) >= 0 ||
           m->sprite_cgram[i] == (p->cgram[128 + i] & 0x7fff);
  if (same) return;
  for (int t = 0; t < 2; t++) {
    m->sprite_base[t] = base[t];
    for (unsigned i = 0; i < 256 * 16; i++)
      m->sprite_vram[t][i] = p->vram[(base[t] + i) & 0x7fff];
  }
  for (unsigned i = 0; i < 128; i++) m->sprite_cgram[i] = (uint16_t)(p->cgram[128 + i] & 0x7fff);
  m->sprite_copied = true;
  for (int i = 0; i < m->nsprite; i++) free(m->sprite[i].px);
  m->nsprite = 0;
  m->sprites_hd = 0;
  memset(m->sprite_slot, 0, sizeof m->sprite_slot);
}

/* A file above the original resolution for a sprite picture, at the
 * session's scale: the picture's outline is the file's, inside the
 * sprite's own square; a colour the game shows at an index the picture uses
 * keeps that index; any other is drawn as it is. */
static MmIsoHd *sprite_hd_map(const MmIso *m, const Ppu *p, const MmIsoSprite *s,
                              const MmIsoCacheEntry *e) {
  const int K = m->hd_k, kf = e->hd_file_k, W = s->size * K;
  const unsigned pal = 128 + ((s->attr >> 9) & 7) * 16;
  MmIsoHd *hd = calloc(1, sizeof *hd);
  if (!hd) return NULL;
  hd->k = K;
  hd->px = malloc((size_t)W * W);
  hd->rgb = malloc((size_t)W * W * sizeof *hd->rgb);
  if (!hd->px || !hd->rgb) {
    free(hd->px);
    free(hd->rgb);
    free(hd);
    return NULL;
  }
  for (int Y = 0; Y < W; Y++)
    for (int X = 0; X < W; X++) {
      const size_t i = (size_t)Y * W + X;
      const unsigned orig = s->px[(Y / K) * s->size + X / K];
      const uint8_t *q = e->hd_rgba + ((size_t)(Y * kf / K) * s->size * kf + X * kf / K) * 4;
      hd->px[i] = 0;
      hd->rgb[i] = MM_ISO_GAME_COLOUR;
      if (q[3] < 128) continue;
      const unsigned c = (unsigned)(q[0] >> 3) | (unsigned)(q[1] >> 3) << 5 |
                         (unsigned)(q[2] >> 3) << 10;
      int found = orig && game_colour(m, p, orig, c) ? (int)orig : -1;
      for (unsigned n = 1; n < 16 && found < 0; n++)
        if ((s->used >> n & 1) && game_colour(m, p, pal + n, c)) found = (int)(pal + n);
      if (found >= 0) {
        hd->px[i] = (uint8_t)found;
      } else {
        hd->px[i] = (uint8_t)(orig ? orig : pal + 1);
        hd->rgb[i] = (uint16_t)c;
      }
    }
  return hd;
}

int MmIsoSpriteFind(const MmIso *m, unsigned attr, int size) {
  return m->sprite_slot[(attr & 0xfff) | size_code(size) << 12] - 1;
}

int MmIsoSpriteSlot(MmIso *m, const Ppu *p, unsigned attr, int size) {
  attr &= 0xfff;
  const int at = (int)attr | size_code(size) << 12;
  if (m->sprite_slot[at]) return m->sprite_slot[at] - 1;
  if (m->nsprite == MM_ISO_SPRITES || size < 8 || size > MM_ISO_SPRITE_MAX) return -1;
  MmIsoSprite *s = &m->sprite[m->nsprite];
  s->px = malloc((size_t)size * size);
  if (!s->px) return -1;
  s->attr = (uint16_t)attr;
  s->size = (uint8_t)size;
  s->used = 0;
  s->hd = NULL;
  /* As the PPU fetches a sprite's rows: tiles 16 to a row, the column
   * wrapping within it. */
  const unsigned adr = (attr & 0x100) ? PPU_objTileAdr2(p) : PPU_objTileAdr1(p);
  const unsigned pal = 128 + ((attr >> 9) & 7) * 16;
  for (int y = 0; y < size; y++)
    for (int x = 0; x < size; x++) {
      const unsigned tile = ((((attr & 0xff) >> 4) + (unsigned)(y >> 3)) << 4) |
                            (((attr & 0xf) + (unsigned)(x >> 3)) & 0xf);
      const unsigned a = (adr + tile * 16 + (y & 7)) & 0x7fff;
      const unsigned lo = p->vram[a], hi = p->vram[(a + 8) & 0x7fff];
      const int bit = 7 - (x & 7);
      const unsigned v = ((lo >> bit) & 1) | ((lo >> (bit + 8)) & 1) << 1 |
                         ((hi >> bit) & 1) << 2 | ((hi >> (bit + 8)) & 1) << 3;
      s->px[y * size + x] = (uint8_t)(v ? pal + v : 0);
      s->used |= (uint16_t)(1u << v);
    }
  s->used &= (uint16_t)~1u;
  /* Named by its picture and the colours it shows; a pulsing entry by its
   * pulse. */
  uint64_t h = 0x9e3779b97f4a7c15ull ^ (uint64_t)size;
  for (int i = 0; i < size * size; i++) h = (h ^ s->px[i]) * 0x100000001b3ull;
  for (unsigned n = 1; n < 16; n++)
    if ((s->used >> n & 1) && pulse_cycle(pal + n) < 0)
      h = (h ^ (n << 16 | (p->cgram[pal + n] & 0x7fff))) * 0x100000001b3ull;
  s->key = h;
  if (m->dir[0] && m->hd_k > 1) {
    MmIsoCacheEntry *e = replacement_entry(m, s->key, size);
    if (e && e->hd_rgba && !e->hd) e->hd = sprite_hd_map(m, p, s, e);
    s->hd = e ? e->hd : NULL;
    if (s->hd) m->sprites_hd++;
  }
  m->sprite_slot[at] = (int16_t)(++m->nsprite);
  return m->nsprite - 1;
}

int MmIsoExportSprites(MmIso *m, const Ppu *p, const char *dir) {
  enum { kMaxWritten = 8192 };
  static uint64_t written[kMaxWritten];
  static int nwritten;
  int fresh = 0;
  char path[1024];
  for (int i = 0; i < m->nsprite; i++) {
    const MmIsoSprite *s = &m->sprite[i];
    bool known = false;
    for (int j = 0; j < nwritten && !known; j++) known = written[j] == s->key;
    if (known) continue;
    if (nwritten < kMaxWritten) written[nwritten++] = s->key;
    snprintf(path, sizeof path, "%s/sprite%d_%016llx.png", dir, s->size,
             (unsigned long long)s->key);
    FILE *old = fopen(path, "rb");
    if (old) {
      fclose(old);
      continue;
    }
    uint8_t rgba[MM_ISO_SPRITE_MAX * MM_ISO_SPRITE_MAX * 4];
    for (int k = 0; k < s->size * s->size; k++) {
      const unsigned v = s->px[k];
      uint8_t *o = rgba + (size_t)k * 4;
      if (!v) { o[0] = o[1] = o[2] = o[3] = 0; continue; }
      const unsigned c = p->cgram[v];
      const unsigned r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
      o[0] = (uint8_t)(r << 3 | r >> 2);
      o[1] = (uint8_t)(g << 3 | g >> 2);
      o[2] = (uint8_t)(b << 3 | b >> 2);
      o[3] = 255;
    }
    if (!MmPngWriteRgba(path, s->size, s->size, rgba)) continue;
    fresh++;
    snprintf(path, sizeof path, "%s/sprites.csv", dir);
    FILE *f = fopen(path, "ab");
    if (f) {
      fprintf(f, "%016llx,%d,%03x\n", (unsigned long long)s->key, s->size, s->attr);
      fclose(f);
    }
  }
  return fresh;
}

/* ── prepare ─────────────────────────────────────────────────────────────── */

void MmIsoPrepare(MmIso *m, const Ppu *p, const uint8_t *ram, const uint8_t *iso,
                  const uint8_t *iso2) {
  bool changed = !m->seen;
  for (int layer = 0; layer < 2; layer++) {
    const unsigned base = PPU_bgTileAdr(p, layer);
    if (!m->copied[layer] || base != m->base[layer]) {
      tile_area_copy(p, base, m->vram_copy[layer]);
      m->copied[layer] = true;
      m->base[layer] = (uint16_t)base;
      m->vram_gen[layer]++;
      changed = true;
    } else if (!tile_area_same(p, base, m->vram_copy[layer])) {
      /* The game animates a few tiles -- about 8 at a time, on 264 of 600
       * frames of the battlefield -- and only a shape that uses one of them
       * has a new picture: under one in 50. The others move on to the new
       * contents as they are. */
      uint8_t moved[kTileWords / 16];
      tile_area_update(p, base, m->vram_copy[layer], moved);
      const uint32_t gen = ++m->vram_gen[layer];
      for (int id = 0; id < MM_ISO_SHAPES; id++) {
        MmIsoShape *s = &m->shape[layer][id];
        if (s->valid && s->base == base && s->vram_gen == gen - 1 && !uses_moved(s, moved))
          s->vram_gen = gen;
      }
      changed = true;
    }
  }
  const uint32_t colour_gen = m->colour_gen;
  if (m->dir[0]) track_colours(m, p);
  if (!changed && colour_gen == m->colour_gen &&
      memcmp(m->shapes_copy, ram + kShapes, sizeof m->shapes_copy) == 0 &&
      memcmp(m->ids_copy, iso, sizeof m->ids_copy) == 0 &&
      (iso2 != NULL) == m->has_ids2 &&
      (!iso2 || memcmp(m->ids2_copy, iso2, sizeof m->ids2_copy) == 0))
    return;
  memcpy(m->shapes_copy, ram + kShapes, sizeof m->shapes_copy);
  memcpy(m->ids_copy, iso, sizeof m->ids_copy);
  m->has_ids2 = iso2 != NULL;
  if (iso2) memcpy(m->ids2_copy, iso2, sizeof m->ids2_copy);
  m->seen = true;
  memset(m->used, 0, sizeof m->used);
  for (int i = 0; i < kIsoW * kIsoH; i++) {
    if (iso[i] & 0x7f) m->used[iso[i] >> 7][iso[i] & 0x7f] = true;
    if (iso2 && (iso2[i] & 0x7f)) m->used[iso2[i] >> 7][iso2[i] & 0x7f] = true;
  }
  for (int layer = 0; layer < 2; layer++)
    for (unsigned id = 1; id < MM_ISO_SHAPES; id++)
      if (m->used[layer][id] && !current(m, layer, id, ram)) build(m, p, ram, layer, id);
  if (m->dir[0]) map_replacements(m, p);
}

/* ── rows ────────────────────────────────────────────────────────────────── */

static void row_chunk(const MmIso *m, const Ppu *p, const uint8_t *ram, const uint8_t *iso,
                      const uint8_t *other, int layer, int wy, int wx0, int n, uint8_t *out,
                      uint16_t *rgb, uint8_t *tiles, uint32_t *src) {
  /* Per tile column of the row: how many shapes put a non-zero word there,
   * and those words ORed. Where two do, the pictures cannot be stacked, and
   * the tile is decoded from the OR the way the game composes it. Inside the
   * buffer proper that never happens; it does in its last 16 bytes, which
   * are not terrain but are read as such by the game as well. */
  uint8_t occ[kChunk / 8 + 2];
  uint16_t orw[kChunk / 8 + 2];
  const int t0 = floordiv(wx0, 8), nt = floordiv(wx0 + n - 1, 8) - t0 + 1;
  memset(occ, 0, (size_t)nt);
  int yi0 = floordiv(wy - 24, 24) + 1, yi1 = floordiv(wy + 48, 24);
  int xi0 = floordiv(wx0 - 48, 48) + 1, xi1 = floordiv(wx0 + n - 1 + 48, 48);
  if (yi0 < 0) yi0 = 0;
  if (yi1 > kIsoH - 1) yi1 = kIsoH - 1;
  if (xi0 < 0) xi0 = 0;
  if (xi1 > kIsoW - 1) xi1 = kIsoW - 1;
  for (int yi = yi0; yi <= yi1; yi++) {
    const int ry = wy - (24 * yi - 48);          /* row within the shape */
    const int dr = ry >> 3;
    for (int xi = xi0; xi <= xi1; xi++) {
      const unsigned v = iso[yi * kIsoW + xi];
      if ((int)(v >> 7) != layer || !(v & 0x7f)) continue;
      const unsigned id = v & 0x7f;
      const MmIsoShape *s = &m->shape[layer][id];
      const bool ok = s->valid && s->base == m->base[layer] &&
                      s->vram_gen == m->vram_gen[layer];
      const uint8_t *def = ram + kShapes + id * kShapeBytes;
      const int left = 48 * xi - 48;
      const uint8_t *pic = ok && s->rep ? s->rep->px[ry] : s->px[ry];
      /* Only the shape's tile columns the chunk covers: a margin pixel asks
       * for one tile, and a shape is twelve wide. */
      const int tl = 6 * xi - 6 - t0;
      const int dc0 = tl < 0 ? -tl : 0, dc1 = nt - 1 - tl < 11 ? nt - 1 - tl : 11;
      const uint8_t mark = other && (other[yi * kIsoW + xi] & 0x7f) ? MM_ISO_TILE_OTHER : 0;
      for (int dc = dc0; dc <= dc1; dc++) {
        const unsigned w = ok ? s->words[dr][dc]
                              : u16(def, (size_t)(dr * kShapeRow + dc * 2));
        const int t = tl + dc;
        if (tiles) tiles[t] |= (uint8_t)(MM_ISO_TILE_COVERED | (w ? mark : 0));
        if (!w) continue;
        if (occ[t] || !ok) {
          orw[t] = (uint16_t)(occ[t] ? orw[t] | w : w);
          occ[t] = 2;
          continue;
        }
        occ[t] = 1;
        orw[t] = (uint16_t)w;
        int x0 = left + dc * 8, x1 = x0 + 8;
        if (x0 < wx0) x0 = wx0;
        if (x1 > wx0 + n) x1 = wx0 + n;
        memcpy(out + (x0 - wx0), &pic[x0 - left], (size_t)(x1 - x0));
        if (src)
          for (int x = x0; x < x1; x++)
            src[x - wx0] = MM_ISO_SRC(layer, id, x - left, ry);
        if (rgb && s->rep)
          memcpy(rgb + (x0 - wx0), &s->rep->rgb[ry][x0 - left],
                 (size_t)(x1 - x0) * sizeof *rgb);
      }
    }
  }
  const unsigned base = PPU_bgTileAdr(p, layer);
  for (int t = 0; t < nt; t++) {
    if (occ[t] != 2) continue;
    uint8_t px[8];
    tile_row(p, orw[t], base, wy, px);
    int x0 = (t0 + t) * 8, x1 = x0 + 8;
    const int tx = x0;
    if (x0 < wx0) x0 = wx0;
    if (x1 > wx0 + n) x1 = wx0 + n;
    memcpy(out + (x0 - wx0), px + (x0 - tx), (size_t)(x1 - x0));
    if (rgb)
      for (int x = x0; x < x1; x++) rgb[x - wx0] = MM_ISO_GAME_COLOUR;
    if (src)
      for (int x = x0; x < x1; x++) src[x - wx0] = MM_ISO_SRC_UNKNOWN;
  }
}

void MmIsoRowCells(const MmIso *m, const Ppu *p, const uint8_t *ram, const uint8_t *iso,
                   const uint8_t *other, int layer, int wy, int wx0, int n, uint8_t *out,
                   uint16_t *rgb, uint8_t *tiles, uint32_t *src) {
  if (n <= 0) return;
  memset(out, 0, (size_t)n);
  if (src) memset(src, 0, (size_t)n * sizeof *src);
  if (rgb)
    for (int i = 0; i < n; i++) rgb[i] = MM_ISO_GAME_COLOUR;
  const int t0 = floordiv(wx0, 8);
  if (tiles) memset(tiles, 0, (size_t)(floordiv(wx0 + n - 1, 8) - t0 + 1));
  for (int c = 0; c < n; c += kChunk)
    row_chunk(m, p, ram, iso, other, layer, wy, wx0 + c, n - c < kChunk ? n - c : kChunk,
              out + c, rgb ? rgb + c : NULL,
              tiles ? tiles + (floordiv(wx0 + c, 8) - t0) : NULL, src ? src + c : NULL);
}

void MmIsoRowRgb(const MmIso *m, const Ppu *p, const uint8_t *ram, const uint8_t *iso,
                 int layer, int wy, int wx0, int n, uint8_t *out, uint16_t *rgb) {
  MmIsoRowCells(m, p, ram, iso, NULL, layer, wy, wx0, n, out, rgb, NULL, NULL);
}

void MmIsoRow(const MmIso *m, const Ppu *p, const uint8_t *ram, const uint8_t *iso,
              int layer, int wy, int wx0, int n, uint8_t *out) {
  MmIsoRowRgb(m, p, ram, iso, layer, wy, wx0, n, out, NULL);
}

/* ── export ──────────────────────────────────────────────────────────────── */

/* A shape in RGBA: the CGRAM colour at full brightness, clear transparent. */
static void shape_rgba(const MmIsoShape *s, const Ppu *p, uint8_t *out, int stride) {
  for (int y = 0; y < MM_ISO_SHAPE_H; y++)
    for (int x = 0; x < MM_ISO_SHAPE_W; x++) {
      uint8_t *o = out + (size_t)y * stride + (size_t)x * 4;
      const unsigned v = s->px[y][x];
      if (!v) { o[0] = o[1] = o[2] = o[3] = 0; continue; }
      const unsigned c = p->cgram[v & 0x7f];
      const unsigned r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
      o[0] = (uint8_t)(r << 3 | r >> 2);
      o[1] = (uint8_t)(g << 3 | g >> 2);
      o[2] = (uint8_t)(b << 3 | b >> 2);
      o[3] = 255;
    }
}

int MmIsoExport(MmIso *m, const Ppu *p, const char *dir, const char *tag) {
  enum { kMaxWritten = 8192, kCols = 8, kGap = 4 };
  static uint64_t written[kMaxWritten];
  static int nwritten;
  const MmIsoShape *list[2 * MM_ISO_SHAPES];
  int n = 0, fresh = 0;
  char path[1024];
  for (int layer = 0; layer < 2; layer++)
    for (unsigned id = 1; id < MM_ISO_SHAPES; id++) {
      const MmIsoShape *s = &m->shape[layer][id];
      if (!m->used[layer][id] || !s->valid) continue;
      const uint64_t key = shape_key(s, p);
      bool dup = false;
      for (int i = 0; i < n && !dup; i++) dup = list[i]->hash == s->hash;
      if (dup) continue;
      list[n++] = s;
      bool known = false;
      for (int i = 0; i < nwritten && !known; i++) known = written[i] == key;
      if (known) continue;
      snprintf(path, sizeof path, "%s/shape_%016llx.png", dir, (unsigned long long)key);
      /* A file an earlier run wrote -- or a person has since edited -- stays. */
      FILE *old = fopen(path, "rb");
      if (old) {
        fclose(old);
        if (nwritten < kMaxWritten) written[nwritten++] = key;
        continue;
      }
      uint8_t rgba[MM_ISO_SHAPE_W * MM_ISO_SHAPE_H * 4];
      shape_rgba(s, p, rgba, MM_ISO_SHAPE_W * 4);
      if (!MmPngWriteRgba(path, MM_ISO_SHAPE_W, MM_ISO_SHAPE_H, rgba)) continue;
      if (nwritten < kMaxWritten) written[nwritten++] = key;
      fresh++;
      snprintf(path, sizeof path, "%s/index.csv", dir);
      FILE *f = fopen(path, "ab");
      if (f) {
        fprintf(f, "%016llx,%016llx,%u,%d,%s\n", (unsigned long long)key,
                (unsigned long long)s->hash, id, layer, tag);
        fclose(f);
      }
    }
  /* A sheet only for a screen's worth of new shapes, not for each frame of
   * an animated one (19 of 74 ids on the battlefield change their picture). */
  if (fresh < 8 || !n) return fresh;
  /* The sheet: every shape in use, eight to a row, on dark grey. */
  const int rows = (n + kCols - 1) / kCols;
  const int w = kCols * (MM_ISO_SHAPE_W + kGap) + kGap;
  const int h = rows * (MM_ISO_SHAPE_H + kGap) + kGap;
  uint8_t *sheet = malloc((size_t)w * h * 4);
  if (!sheet) return fresh;
  for (size_t i = 0; i < (size_t)w * h; i++) {
    sheet[i * 4] = 40; sheet[i * 4 + 1] = 40; sheet[i * 4 + 2] = 48; sheet[i * 4 + 3] = 255;
  }
  for (int i = 0; i < n; i++) {
    uint8_t rgba[MM_ISO_SHAPE_W * MM_ISO_SHAPE_H * 4];
    shape_rgba(list[i], p, rgba, MM_ISO_SHAPE_W * 4);
    const int ox = kGap + (i % kCols) * (MM_ISO_SHAPE_W + kGap);
    const int oy = kGap + (i / kCols) * (MM_ISO_SHAPE_H + kGap);
    for (int y = 0; y < MM_ISO_SHAPE_H; y++)
      for (int x = 0; x < MM_ISO_SHAPE_W; x++) {
        const uint8_t *s = rgba + ((size_t)y * MM_ISO_SHAPE_W + x) * 4;
        if (!s[3]) continue;
        memcpy(sheet + ((size_t)(oy + y) * w + ox + x) * 4, s, 4);
      }
  }
  snprintf(path, sizeof path, "%s/sheet_%s.png", dir, tag);
  MmPngWriteRgba(path, w, h, sheet);
  free(sheet);
  return fresh;
}
