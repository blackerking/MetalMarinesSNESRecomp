/* The battlefield's isometric terrain as whole graphics.
 *
 * The game composes its two terrain layers from shapes: 12 x 9 tilemap words
 * each, at $7F:0000 + id * 216, placed every 6 tile columns and 3 tile rows
 * by the id grid at $7F:8000, bit 7 of a cell choosing BG2 over BG1
 * (docs/RENDERER.md, "The model"). Its column builder ORs the words of
 * overlapping shapes into a line buffer. Within one layer, two shapes never
 * both put a non-zero word on the same tile anywhere in the buffer proper
 * ($7F:8000-$7F:FFEF), so that OR is the same as drawing whole shapes over
 * each other with their empty tiles transparent, in any order.
 *
 * So each shape is kept here as one 96 x 72 picture -- per pixel the CGRAM
 * index and the priority of the tile it came from -- built once from WRAM and
 * VRAM, and the terrain is drawn by copying rows of those pictures. A shape is
 * the unit a replacement graphic takes: a mountain, a forest, a base. A
 * replacement is a PNG of the same size, named as the export names the
 * shape; where a pixel keeps the colour the game gives it, it stays the
 * game's, so palette changes and colour cycles still reach it.
 *
 * Reads only. Never writes WRAM, VRAM or any PPU register.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct Ppu Ppu;

enum {
  MM_ISO_SHAPE_W = 96,        /* 12 tiles */
  MM_ISO_SHAPE_H = 72,        /* 9 tiles */
  MM_ISO_SHAPES = 128,        /* ids are 7 bits; 0 is empty */
  MM_ISO_PRIORITY = 0x80,     /* in a pixel: the tile's priority bit */
  MM_ISO_GAME_COLOUR = 0x8000,   /* in a colour row: the CGRAM colour applies */
  MM_ISO_CACHE = 2048,        /* keys looked up, file found or not */
  MM_ISO_HD_MAX = 4,          /* the largest scale a replacement may have */
};

/* Which shape pixel stands at a terrain layer's pixel: valid, the layer, the
 * shape's id and the position in its 96 x 72 picture -- a clear one too,
 * inside the shape's tiles. 0 where no shape has the tile;
 * MM_ISO_SRC_UNKNOWN where two do and the tile is their OR. */
#define MM_ISO_SRC(layer, id, x, y)                                       \
  (0x80000000u | (uint32_t)(layer) << 30 | (uint32_t)(id) << 23 |         \
   (uint32_t)(y) << 8 | (uint32_t)(x))
#define MM_ISO_SRC_LAYER(s) ((int)((s) >> 30) & 1)
#define MM_ISO_SRC_ID(s) ((unsigned)((s) >> 23) & 0x7f)
#define MM_ISO_SRC_Y(s) ((int)((s) >> 8) & 0x7f)
#define MM_ISO_SRC_X(s) ((int)(s) & 0x7f)
#define MM_ISO_SRC_UNKNOWN 1u
#define MM_ISO_SRC_VALID(s) (((s) >> 31) != 0)

/* A shape as its replacement draws it: per pixel the byte drawn (the same
 * form as MmIsoShape.px) and the pixel's own 15-bit colour, or
 * MM_ISO_GAME_COLOUR where it is the game's. */
typedef struct MmIsoRep {
  uint8_t px[MM_ISO_SHAPE_H][MM_ISO_SHAPE_W];
  uint16_t rgb[MM_ISO_SHAPE_H][MM_ISO_SHAPE_W];
} MmIsoRep;

/* A shape's replacement above the original resolution, at the session's
 * scale k: k x k pixels for each of the 96 x 72, in MmIsoRep's form -- 96k
 * per row, 72k rows, 0 where clear. `block` says of each of the 96 x 72 what
 * its k x k pixels hold: MM_ISO_HD_ANY, MM_ISO_HD_ALL, and MM_ISO_PRIORITY
 * when its tile is high. */
typedef struct MmIsoHd {
  int k;
  uint8_t *px;
  uint16_t *rgb;
  uint8_t *block;
} MmIsoHd;
enum { MM_ISO_HD_ANY = 1, MM_ISO_HD_ALL = 2 };   /* opaque: some, all */

typedef struct MmIsoShape {
  uint16_t words[9][12];      /* the definition the picture was built from */
  uint16_t word_mask[9];      /* bit dc: the word at (dr, dc) is non-zero */
  uint16_t base;              /* the BG tile base it was decoded against */
  uint32_t vram_gen;          /* ... and that tile area's contents */
  bool valid;
  /* Of `px`, and of what each word gives a replacement besides: whether it is
   * filled, its palette and priority. The picture's identity across stages. */
  uint64_t hash;
  uint64_t colours[2];        /* bit i: CGRAM index i appears in `px` */
  /* CGRAM index | MM_ISO_PRIORITY when the tile is high; 0 is clear. */
  uint8_t px[MM_ISO_SHAPE_H][MM_ISO_SHAPE_W];
  uint64_t key;               /* its name on disk under the colours it was mapped by */
  uint32_t mapped;            /* MmIso.colour_gen it was last looked up under; 0 never */
  const MmIsoRep *rep;        /* the replacement drawn instead (the cache's), or NULL */
  const MmIsoHd *hd;          /* ... and above the original resolution, or NULL */
} MmIsoShape;

/* A key looked up. The file decides nothing but the key does: the picture,
 * its words and its colours. So the replacement mapped for one shape serves
 * every shape and every frame under the same key -- an animation's frames
 * are mapped once each, not each time they come round. */
/* A sprite picture: one OAM entry's tiles as one picture, the way the game
 * shows it before a flip -- `size` x `size` CGRAM indices, 0 clear. Its key
 * names it on disk, sprite<size>_<key>.png, where a picture above the
 * original resolution replaces it (docs/RENDERER.md, "Sprites above the
 * original resolution"). */
enum { MM_ISO_SPRITES = 512, MM_ISO_SPRITE_MAX = 64 };
typedef struct MmIsoSprite {
  uint16_t attr;              /* the OAM word's tile (bits 0-8) and palette (9-11) */
  uint8_t size;
  uint16_t used;              /* bit n: palette entry n appears */
  uint64_t key;
  uint8_t *px;                /* size x size */
  const struct MmIsoHd *hd;   /* the finer picture, or NULL */
} MmIsoSprite;

typedef struct MmIsoCacheEntry {
  uint64_t key;
  uint8_t *rgba;              /* 96 x 72 x 4, or NULL: no usable file */
  MmIsoRep *rep;              /* the file as drawn, once a shape needed it */
  uint8_t *hd_rgba;           /* a file at 96k x 72k instead, k from 2 to 4 */
  int hd_file_k;
  MmIsoHd *hd;                /* ... as drawn at the session's scale */
} MmIsoCacheEntry;

typedef struct MmIso {
  /* One set per layer: the two layers may name different tile bases, and the
   * same id stands on both (bit 7 belongs to the cell, not to the shape). */
  MmIsoShape shape[2][MM_ISO_SHAPES];
  uint16_t base[2];           /* each layer's tile base, as of the last prepare */
  uint32_t vram_gen[2];       /* bumped when that tile area's contents change */
  uint16_t vram_copy[2][0x4000];   /* 1024 tiles of 16 words */
  bool copied[2];
  /* What the last prepare saw of WRAM: when neither these nor the tile areas
   * changed, nothing can have, and the prepare is a few compares. */
  uint8_t shapes_copy[MM_ISO_SHAPES * 216];
  uint8_t ids_copy[256 * 128];
  uint8_t ids2_copy[256 * 128];
  bool has_ids2;
  bool seen;
  bool used[2][MM_ISO_SHAPES];     /* the shapes the id grids used last prepare */
  unsigned builds;            /* shapes (re)built so far, for measurement */
  /* Replacements. `dir` empty: none are looked for, and nothing below runs. */
  char dir[512];
  uint16_t cgram_copy[128];   /* the BG palettes the mapping was made under */
  uint16_t water_copy[2][3];  /* the two water cycles' colour sets, sorted */
  uint16_t pulse[2][16];      /* the colours $6B and $7B go through, from ROM */
  uint32_t colour_gen;        /* bumped when either copy changes */
  MmIsoCacheEntry cache[MM_ISO_CACHE];
  int ncache;
  unsigned replaced;          /* shapes in use drawn from a replacement */
  unsigned replaced_hd;       /* ... from one above the original resolution */
  int hd_k;                   /* the session's scale: MmIsoHdScale of `dir` */
  /* The sprite pictures shown since the sprite tiles or palettes last
   * changed, and where each (attr, size) is among them. */
  MmIsoSprite sprite[MM_ISO_SPRITES];
  int nsprite;
  int16_t sprite_slot[4 << 12];
  uint16_t sprite_vram[2][256 * 16];
  uint16_t sprite_base[2];
  uint16_t sprite_cgram[128];
  bool sprite_copied;
  unsigned sprites_hd;        /* of them, with a finer picture */
} MmIso;

/* Once a frame, before any line: forget the sprite pictures if the sprite
 * tiles or palettes changed. */
void MmIsoSpritesPrepare(MmIso *m, const Ppu *p);

/* The sprite picture for an OAM word's tile and palette (`attr`, the word's
 * low 12 bits) at `size`: its index in m->sprite, made now if it is new.
 * -1 when the table is full. Not for several threads at once. */
int MmIsoSpriteSlot(MmIso *m, const Ppu *p, unsigned attr, int size);

/* The same, only looked up: -1 for one not made. Rows on several threads
 * may ask. */
int MmIsoSpriteFind(const MmIso *m, unsigned attr, int size);

/* Writes every sprite picture made that has not been written before, as
 * <dir>/sprite<size>_<key>.png with a line in <dir>/sprites.csv. Returns how
 * many it wrote. */
int MmIsoExportSprites(MmIso *m, const Ppu *p, const char *dir);

/* The scale the replacements in `dir` ask for: the largest k from 2 to 4 of
 * any shape_*.png there at 96k x 72k or sprite<s>_*.png at sk x sk, or 1
 * when there is none. */
int MmIsoHdScale(const char *dir);

/* Look for replacements in `dir` (NULL or "" for none). The ROM gives the
 * colours two of the colour cycles go through. */
void MmIsoSetReplacementDir(MmIso *m, const char *dir, const uint8_t *rom, size_t rom_size);

/* Frees what the replacements took. The MmIso itself stays the caller's. */
void MmIsoRelease(MmIso *m);

/* Once a frame, before any row: bring every shape the id grid `iso` -- and
 * `iso2`, a second grid such as a remembered island, unless NULL -- uses on
 * either layer up to date with WRAM and VRAM, and with its replacement. */
void MmIsoPrepare(MmIso *m, const Ppu *p, const uint8_t *ram, const uint8_t *iso,
                  const uint8_t *iso2);

/* One row of one terrain layer, out[i] for world pixel (wx0 + i, wy):
 * CGRAM index | MM_ISO_PRIORITY, or 0 where the layer is clear. Read-only
 * after MmIsoPrepare, so rows may be drawn on several threads. A shape the
 * prepare did not see is decoded from its words on the spot. */
void MmIsoRow(const MmIso *m, const Ppu *p, const uint8_t *ram, const uint8_t *iso,
              int layer, int wy, int wx0, int n, uint8_t *out);

/* The same, with each pixel's own colour in rgb[i] where a replacement gives
 * one, MM_ISO_GAME_COLOUR where the CGRAM colour of out[i] applies. */
void MmIsoRowRgb(const MmIso *m, const Ppu *p, const uint8_t *ram, const uint8_t *iso,
                 int layer, int wy, int wx0, int n, uint8_t *out, uint16_t *rgb);

/* What MmIsoRowCells says of a tile. */
enum {
  MM_ISO_TILE_COVERED = 1,    /* a cell of the layer covers it */
  MM_ISO_TILE_OTHER = 2,      /* ... one also set in `other` putting a word there */
};

/* MmIsoRowRgb, and per tile column of the row -- tiles[k] for the tile at
 * floor(wx0 / 8) + k -- MM_ISO_TILE_COVERED where a cell of this layer in
 * `iso` covers the tile, with or without a word for it, and MM_ISO_TILE_OTHER
 * where such a cell, non-zero in the grid `other` as well, puts a non-zero
 * word there. The canvas tells by it the island it remembers from the game's
 * live buffer, as MmTerrainWord does. `rgb` may be NULL. */
void MmIsoRowCells(const MmIso *m, const Ppu *p, const uint8_t *ram, const uint8_t *iso,
                   const uint8_t *other, int layer, int wy, int wx0, int n, uint8_t *out,
                   uint16_t *rgb, uint8_t *tiles, uint32_t *src);

/* Writes every shape the last prepare used that has not been written before
 * as <dir>/shape_<key>.png: 96 x 72 RGBA in the current CGRAM's colours at
 * full brightness, clear pixels transparent. The key is a hash of the
 * picture's colour indices and of the colours they stand for, a cycle by the
 * set of colours it goes through (see shape_key in mm_iso.c); each frame of
 * an animated shape is a
 * picture of its own. It appends a line per new shape to <dir>/index.csv, and
 * when eight or more are new -- a new screen, not an animation's next frame --
 * writes all the shapes in use as one sheet, <dir>/sheet_<tag>.png. Returns
 * the number of shapes written. The game's own pictures are written, never a
 * replacement. */
int MmIsoExport(MmIso *m, const Ppu *p, const char *dir, const char *tag);
