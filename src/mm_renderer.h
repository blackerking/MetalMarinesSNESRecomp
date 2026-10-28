/* The variable-widescreen renderer.
 *
 * Same shape as mstan's adaptive renderer for SimCity: the stock PPU draws the
 * authentic 256x224 view exactly as before, and this builds a canvas of any
 * size around it. The original view is copied into the canvas byte for byte;
 * everything outside it is reconstructed from the game's own data rather than
 * from the PPU's 512-pixel tilemap ring, whose off-screen columns hold
 * whatever the camera left behind -- the seam seen in play.
 *
 * On the battlefield that data is the isometric buffer the game builds at
 * stage start (docs/RENDERER.md, "Variable widescreen"): the composited
 * tilemap word at any world tile is a pure function of $7F:8000 and $7F:0000,
 * verified against the live VRAM ring tile for tile.
 *
 * Reads only. Never writes WRAM, VRAM, OAM, CGRAM or any PPU register.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "mm_video.h"

typedef struct Ppu Ppu;

/* One sprite from a recorded list, in view-relative screen pixels. */
typedef struct MmSprite { int16_t x, y; uint8_t size; uint16_t word; } MmSprite;
enum { MM_MAX_SPRITES = 512 };
/* A hit-point bar under a Metal Marine icon on the attack plan. */
typedef struct MmHpBar { int16_t x, y; uint8_t fill, ratio; } MmHpBar;

typedef struct MmRenderer {
  MmViewport view;          /* this frame's layout */
  MmViewport anchor;        /* the configured one; the battlefield uses it */
  uint32_t *pixels;
  size_t capacity;
  bool terrain;             /* this frame shows the isometric island */
  bool battle;              /* ... and is the battlefield, with its HUD */
  bool mapview;             /* the attack or info map: water beside the grid */
  bool mode7;               /* the world map: an affine plane, widened exactly */
  int32_t cam_shadow_x;     /* the game's own camera, WRAM $20/$22, per frame */
  int32_t cam_shadow_y;
  int32_t cam_shadow2_x;    /* the second player's, $220/$222 */
  int32_t cam_shadow2_y;
  unsigned row0_hscroll;    /* line 0's BG1 scroll: a split moves it mid-frame */
  bool split;               /* two players on one screen: two HUDs, so leave
                             * the view's own alone and only widen the map */
  bool split_seen;          /* a row of this frame took the second camera */
  double m7_box[4];         /* u0,u1,v0,v1: the plane the game has shown */
  bool m7_known;            /* ... once a line of the view has been drawn */
  int32_t cam_x, cam_y;     /* world pixel shown at native (0, 0) */
  /* Oracle counters, see MmRendererOracle. oracle_mode 1 checks the terrain
   * (host draws BG1+BG2 only), 2 the HUD sampler (host draws BG3 only). */
  const uint8_t *rom;       /* for the sprite lists at $01:8000 */
  size_t rom_size;
  MmSprite spr[MM_MAX_SPRITES];
  int nspr;
  MmHpBar bars[4];
  int nbars;
  /* Building sites: where they are on the canvas and how far along. */
  struct MmSiteBar { int16_t x, y; uint8_t fill; } sites[32];
  int nsites;
  /* Which canvas pixels of the row just drawn are the screen's own HUD, so
   * what this renderer puts on top can stay out of them. */
  uint8_t hud_row[MM_MAX_CANVAS];
  /* The view's own picture, kept whole as the PPU hands it over line by line.
   * The canvas draws its frame out of this: a piece of the frame on a wider
   * or taller canvas is then the view's own pixels, exactly, rather than a
   * guess at them from BG3's tiles. BG3 is not enough on its own -- the
   * frame's blue takes part in the screen's colour math, so its tiles are
   * drawn half transparent, and painting them solid gave the bands and the
   * right-hand strip a chequerboard the game does not have. A row this frame
   * has not reached yet still holds the last frame's, which is what the strip
   * beside the picture is drawn from; the frame does not move, so that is not
   * visible. */
  uint32_t native_frame[256 * 224];
  int32_t *ink;             /* where the HUD drew, for the blend's growth */
  int32_t *front;           /* the blend's rounds: this one's and the next */
  uint32_t *smooth_src;     /* the canvas as drawn, for that blend */
  uint8_t *hud_mask;        /* ... kept for the whole canvas, because the
                             * dither is blended once the frame is finished */
  MmHpBar pending;          /* the marine being picked, shown a frame later */
  bool pending_shown;
  bool blur;                /* fill beyond the map instead of leaving it black */
  bool smooth_hud;          /* blend the HUD's 50% dither instead of drawing it */
  bool filling;             /* ... and this frame has somewhere to fill */
  int mode;                 /* the screen this frame is, from $80 */
  bool fading;              /* ... and it is one of the fades between them */
  uint8_t *beyond;          /* one byte per canvas pixel: 1 = beyond the map */
  /* The whole island, kept from the screens that build all of it.
   *
   * During an attack the game fills the isometric buffer only as far as its
   * own window needs: save state 7 holds 1813 cells where the battlefield
   * before it held 2064, and the 251 missing ones are a band straight
   * through the middle of the island. They are what the canvas was painting
   * black and then fogging over. The memory is taken while the battlefield
   * is on the glass and cleared when a stage starts deploying. */
  uint8_t iso_full[256 * 128];
  /* The world's tiles that have been inside the game's own window on this
   * screen, a bit each: the fight's own ground. Cleared between screens. */
#define MM_SEEN_COLS 1552   /* 6 * 256 + 12 tile columns, rounded to bytes */
#define MM_SEEN_ROWS 400    /* 3 * 128 + 12 tile rows */
  uint8_t tile_seen[MM_SEEN_COLS / 8 * MM_SEEN_ROWS];
  unsigned own_map;         /* the terrain map the battlefield last showed */
  unsigned built_map, built_iso;   /* what iso_full was last built from */
  int outside;              /* MmOutside: what the margins are shown as */
  uint32_t *map_blur;       /* the margins as the blur last left them */
  int32_t blur_cam_x, blur_cam_y;  /* ... and the camera they were made at */
  int blur_age;             /* frames since, so the water does not shimmer */
  int blur_bright;          /* ... and the master brightness, -1 forced blank */
  bool blur_valid;
  uint32_t *frozen;         /* the canvas as the model last described it */
  int frozen_bright;        /* ... and the master brightness it was at */
  int model_samples, model_hits;   /* this frame's check against the picture */
  int view_void;            /* pixels of the original view the game left empty */
  int32_t last_cam_x, last_cam_y;  /* where the camera was the frame before */
  uint32_t iso_sum;         /* the isometric buffer as it was last frame */
  int iso_stable;           /* ... frames since it last changed */
  bool iso_changed, stale;  /* ... and whether the model still fits the picture */
  struct MmFieldCell *field, *field_swap;   /* the coarse colour it is filled from */
  struct MmFieldCell *field_hold;           /* ... held across frames */
  int field_held;           /* the screen field_hold was started on, or -1 */
  int field_bright;         /* ... and the master brightness it stands at */
  int field_w, field_h;
  int oracle_mode;
  uint64_t oracle_pixels, oracle_matches;
  uint64_t oracle_m7_pixels, oracle_m7_matches;   /* ... of them on Mode 7 lines */
  struct MmIso *iso_gfx;    /* the terrain's shapes as whole graphics (mm_iso.h) */
  char shape_dir[512];      /* where replacement shapes are looked for; "" none */
  bool iso_ready;           /* ... prepared for this frame */
  uint16_t native_obj[256]; /* the line's sprites when the view is drawn natively */
  /* The picture above the original resolution (docs/RENDERER.md, "Shapes
   * above the original resolution"). hd_k from 2 to MM_ISO_HD_MAX, set before
   * MmRendererResize; 0 or 1 for none. */
  int hd_k;
  struct MmNativeNote *hd_notes;  /* per canvas pixel: the native line's in the
                                   * view, terrain_pixel's where it draws */
  size_t hd_notes_capacity;
  uint16_t hd_frame;              /* the frame being noted; never 0 */
  uint32_t *hd_pixels;            /* the picture, hd_k times the canvas each way */
  size_t hd_capacity;
  struct Ppu *hd_ppu;             /* the PPU as the frame's last line found it */
  unsigned hd_drawn;              /* canvas pixels MmRendererHd drew finer */
  bool hd_used;                   /* this frame showed a shape with a finer picture */
} MmRenderer;

void MmRendererInit(MmRenderer *r);
bool MmRendererResize(MmRenderer *r, MmViewport view);
void MmRendererDestroy(MmRenderer *r);

/* After the stock PPU has drawn `line` into native_row (256 pixels, ARGB), and
 * before the guest advances. */
void MmRendererLine(MmRenderer *r, const Ppu *ppu, const uint8_t *ram,
                    int line, const uint32_t *native_row);

/* The same, with the view's line drawn natively into `row` (mm_native.h)
 * instead of by the PPU: the terrain from its shapes on a terrain screen.
 * The host calls it in place of ppu_runLine + MmRendererLine for a line
 * MmNativeDraws accepts. */
/* The canvas at hd_k times its size, into hd_pixels: each canvas pixel
 * hd_k x hd_k, except where a terrain pixel of a shape replaced above the
 * original resolution stands unchanged -- there the shape's finer pixels go
 * through the same colour math. After the frame's last line. False, leaving
 * hd_pixels alone, when hd_k is below 2 or the frame showed no such shape:
 * the canvas scaled up is then all there is, which the window's scaling
 * does for nothing. */
bool MmRendererHd(MmRenderer *r);

void MmRendererLineNative(MmRenderer *r, const Ppu *ppu, const uint8_t *ram,
                          int line, uint32_t *row);

/* The composited BG1/BG2 terrain word at a world tile: bit 13 priority,
 * bits 10-12 palette, low 10 bits tile. layer 0 = BG1, 1 = BG2. */
uint16_t MmTerrainWord(const uint8_t *ram, int layer, int col, int row);

/* MM_AR_ORACLE: with only BG1 and BG2 enabled on the PPU, every native pixel
 * of a battlefield frame must equal the reconstruction at the same world
 * position. The host sets the layer mask; this counts. */
void MmRendererOracle(MmRenderer *r, const Ppu *ppu, const uint8_t *ram,
                      int line, const uint32_t *native_row);
