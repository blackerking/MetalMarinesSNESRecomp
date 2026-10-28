/* The view drawn natively: a Mode 1 picture line from the game's own data.
 *
 * Where the emulated PPU draws BG1 and BG2 from the tilemap ring, this draws
 * the battlefield's terrain from its shapes as whole graphics (mm_iso.h); the
 * HUD (BG3) comes from its tilemap and the sprites from OAM. Priorities,
 * windows, mosaic, colour math and brightness follow the PPU's Mode 1 rules
 * exactly, so the result can be checked against the PPU pixel for pixel
 * (MM_AR_ORACLE=5 and 6 in the hybrid host).
 *
 * Reads only: the PPU's registers and memories, never its render tables.
 * Writes nothing outside its own output, the PPU included.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct Ppu Ppu;
struct MmIso;

/* What the picture above the original resolution is drawn by
 * (mm_renderer.h): for a pixel of the main screen, all that takes part in it
 * besides the terrain's own pixels, and where those are. */
typedef struct MmNativeNote {
  uint32_t src[2];            /* BG1's and BG2's shape pixel here (MM_ISO_SRC):
                               * clear ones included; 0 where the layer cannot
                               * show, MM_ISO_SRC_UNKNOWN where it is not
                               * followed */
  uint32_t path;              /* the colour math: MM_NATIVE_PATH, layer 0 */
  uint32_t obj;               /* the sprite pixel's picture (MM_NATIVE_OBJ) */
  uint16_t sprite;            /* the sprite pixel as the PPU's z-buffer holds
                               * it, 0 for none */
  uint16_t rest;              /* ... and the best of BG3 and the backdrop */
  uint16_t frame;             /* the frame it was noted in; 0 never */
} MmNativeNote;

/* Which pixel of which sprite picture a sprite pixel is: its slot in
 * MmIso.sprite, the point in the picture before a flip, the flips, and
 * whether another sprite's pixel lies under it. MM_NATIVE_OBJ_UNKNOWN for a
 * sprite pixel whose picture is not in the table. */
#define MM_NATIVE_OBJ(slot, x, y, hflip, vflip, over)                          \
  (0x80000000u | (uint32_t)((over) != 0) << 30 | (uint32_t)((vflip) != 0) << 29 | \
   (uint32_t)((hflip) != 0) << 28 | (uint32_t)(slot) << 12 | (uint32_t)(y) << 6 |    \
   (uint32_t)(x))
#define MM_NATIVE_OBJ_UNKNOWN 1u
#define MM_NATIVE_OBJ_VALID(o) (((o) >> 31) != 0)
#define MM_NATIVE_OBJ_OVER(o) (((o) >> 30) & 1)
#define MM_NATIVE_OBJ_VFLIP(o) (((o) >> 29) & 1)
#define MM_NATIVE_OBJ_HFLIP(o) (((o) >> 28) & 1)
#define MM_NATIVE_OBJ_SLOT(o) ((int)((o) >> 12) & 0x3ff)
#define MM_NATIVE_OBJ_Y(o) ((int)((o) >> 6) & 63)
#define MM_NATIVE_OBJ_X(o) ((int)(o) & 63)

/* Where BG1 and BG2 come from on a terrain screen. */
typedef struct MmNativeTerrain {
  const struct MmIso *iso;    /* the shapes, prepared this frame */
  const uint8_t *ids;         /* the id grid they are placed by */
  int cam_x, cam_y;           /* world pixel shown at native (0, 0) */
  MmNativeNote *notes;        /* unless NULL, filled per pixel of the row */
  uint16_t frame;             /* ... with this frame number */
} MmNativeTerrain;

/* A main-screen pixel of BG1 (layer 0) or BG2 (1) as the PPU's z-buffer holds
 * it, from a shape pixel `v` (CGRAM index | MM_ISO_PRIORITY): the larger
 * wins against any other layer. */
static inline uint16_t MmNativeBgPixel(int layer, unsigned v) {
  const unsigned hi = layer ? 0xb100 : 0xc000, lo = layer ? 0x7100 : 0x8000;
  return (uint16_t)(((v & 0x80) ? hi : lo) + (v & 0x7f));
}

/* The colour math a main-screen pixel of `layer` went through: the
 * sub-screen colour and its layer (5 its backdrop, the fixed colour), and
 * whether the pixel is inside the colour window. With the frame's PPU state,
 * a main-screen colour run through it gives the pixel. */
#define MM_NATIVE_PATH(sub_colour, sublayer, layer, win)                       \
  (((uint32_t)(sub_colour) & 0x7fff) | (uint32_t)(sublayer) << 16 |            \
   (uint32_t)(layer) << 20 | (uint32_t)((win) != 0) << 24)
#define MM_NATIVE_PATH_SUB(t) ((unsigned)(t) & 0x7fff)
#define MM_NATIVE_PATH_SUBLAYER(t) ((int)((t) >> 16) & 7)
#define MM_NATIVE_PATH_LAYER(t) ((int)((t) >> 20) & 7)
#define MM_NATIVE_PATH_WIN(t) (((t) >> 24) & 1)

/* Whether the PPU's current state is a line MmNativeLine draws: Mode 1 with
 * 8x8 background tiles, Mode 7, or any line in forced blank. */
bool MmNativeDraws(const Ppu *p);

/* Picture row `row` (0-223; the PPU's line row + 1) of the 256-wide view, as
 * 0x00RRGGBB like the PPU's own output. `terrain` NULL draws BG1 and BG2 from
 * their tilemaps; Mode 7 lines sample the affine plane. `obj`, unless NULL,
 * receives the line's sprites as the PPU keeps them in its objBuffer (low
 * byte 0 where no sprite). Returns false, leaving both alone, for a line it
 * does not draw (see MmNativeDraws). */
bool MmNativeLine(const Ppu *p, const uint8_t *ram, const MmNativeTerrain *terrain,
                  int row, uint32_t out[256], uint16_t obj[256]);

/* The start of a frame, called by the host every frame right after the
 * PPU's own (ppu_runLine for line 0), whoever draws the lines. The PPU's
 * mosaic follows the size it had then for the whole frame, however the
 * register changes later; this records it. */
void MmNativeFrame(const Ppu *p);

/* The line or column a mosaic block containing `v` starts at: blocks of the
 * frame's size, aligned to 0 -- the PPU's mosaicModulo table, extended to
 * any v. */
int MmNativeMosaicStart(int v);

/* The PPU's brightness tables for its current brightness: 5-bit channel to
 * 8-bit, 63 entries so a sum of two channels needs no clamp; and the same
 * halved, 64 entries, for colour math's half. */
const uint8_t *MmNativeBright(const Ppu *p);
const uint8_t *MmNativeBrightHalf(const Ppu *p);
