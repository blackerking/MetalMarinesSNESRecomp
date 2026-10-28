/* Widescreen policy. See widescreen.h for why it is shared.
 *
 * The policy has three parts, and only the first was ever measured before the
 * game was played in widescreen:
 *
 *  1. Which layers extend. BG1/BG2 carry the terrain, BG3 carries the HUD
 *     whose tilemap positions are absolute, so BG3 is clamped to 256.
 * 2. How far they may extend on the battlefield screen ($80 = $07). The
 * terrain tilemap is a 512-pixel ring the game writes columns into as the
 * camera moves, so only part of it holds map at any moment; the rest is
 * whatever was there before. That stale part is the seam seen in play,
 * sliding in from one side and back as the camera turns around.
 *  3. Where the HUD sits once the screen is wider than the HUD.
 */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "widescreen.h"

static int s_extra;

int MmWsExtra(void) { return s_extra; }

/* Bit L == BG(L+1). BG3 is the HUD layer. */
#define MM_WS_CLAMP_LAYERS 0x04
#define MM_WS_BG3_LAYER    2

/* The battlefield screen, the one the game is played on. */
#define MM_MODE_BATTLE 0x07

/* Battlefield HUD geometry in authentic 256-wide coordinates, measured off a
 * native frame: the menu column (MAP box, PRICE, the icon grid) ends at x=57,
 * and the right-hand block (the TIMER readout) starts at x=190. Everything
 * between is the playfield and its message boxes, which stay centred.
 * Overridable while the numbers are being tuned against a real screen. */
static int s_hud_left_end = 64;
static int s_hud_right_start = 190;

static int env_int(const char *name, int fallback) {
  const char *e = getenv(name);
  return (e && *e) ? atoi(e) : fallback;
}

void MmWsInit(Ppu *ppu, int extra) {
  s_extra = extra;
  if (!s_extra) return;
  s_hud_left_end = env_int("MM_WS_HUD_LEFT_END", s_hud_left_end);
  s_hud_right_start = env_int("MM_WS_HUD_RIGHT_START", s_hud_right_start);
  PpuSetExtraSpace(ppu, (uint16_t)s_extra);
  PpuSetWidescreenLayerClamp(ppu, MM_WS_CLAMP_LAYERS);
}

/* ── the terrain ring ──────────────────────────────────────────────────────
 *
 * $210D carries a camera position in map pixels -- 4836 on the save state this
 * was measured from, far past any 512-pixel tilemap -- so the tilemap is a
 * ring: the game writes the column entering the screen and leaves the rest of
 * the ring holding older columns. Those older columns are real map, which is
 * why the margins mostly look right, until the write head comes round and the
 * margin beyond it turns into map from the other side of the ring.
 *
 * The host cannot see the write head, but it does not need to: the columns the
 * game has written are exactly the ones it has displayed since the ring last
 * wrapped. Tracking the union of camera windows gives that span directly, and
 * the margins are clamped to it. Scrolling right therefore grows the left
 * margin (map just walked past) and keeps the right margin at nothing (map not
 * written yet), which is the honest answer and has no seam in it.
 */
#define MM_RING_PIXELS 512
#define MM_VIEW_PIXELS 256

static int s_ring_valid;
static int32_t s_ring_lo, s_ring_hi, s_ring_last_h, s_ring_last_raw;

static void ws_battlefield(Ppu *ppu) {
  /* BG3 carries the HUD and is clamped everywhere else; here it is deliberately
   * let out, because the band below is what decides where its pixels land. */
  PpuSetWidescreenLayerClamp(ppu, 0);
  /* The PPU keeps 10 bits of scroll, so the camera runs 0..1023 and wraps.
   * Tracking it as a continuous position keeps a wrap from looking like a
   * teleport -- which it did, and which threw the span away every 1024 px. */
  const int32_t raw = (int32_t)(ppu->hScroll[0] & 0x3FF);
  int32_t step = ((raw - (s_ring_last_raw & 0x3FF)) + 1536) % 1024 - 512;
  const int32_t h = s_ring_valid ? s_ring_last_h + step : raw;
  s_ring_last_raw = raw;

  /* A jump no camera makes in one frame is a new scene, not a scroll. */
  if (!s_ring_valid || abs(step) > MM_VIEW_PIXELS) {
    s_ring_lo = h;
    s_ring_hi = h + MM_VIEW_PIXELS;
    s_ring_valid = 1;
  } else {
    if (h < s_ring_lo) s_ring_lo = h;
    if (h + MM_VIEW_PIXELS > s_ring_hi) s_ring_hi = h + MM_VIEW_PIXELS;
    /* The ring holds 512 pixels; the side the camera is moving away from is
     * the side being overwritten. */
    if (s_ring_hi - s_ring_lo > MM_RING_PIXELS) {
      if (h >= s_ring_last_h) s_ring_lo = s_ring_hi - MM_RING_PIXELS;
      else                    s_ring_hi = s_ring_lo + MM_RING_PIXELS;
    }
  }
  s_ring_last_h = h;

  int left = (int)(h - s_ring_lo);
  int right = (int)(s_ring_hi - (h + MM_VIEW_PIXELS));
  if (left < 0) left = 0;
  if (right < 0) right = 0;
  if (left > s_extra) left = s_extra;
  if (right > s_extra) right = s_extra;
  if (!env_int("MM_WS_RING", 1)) { left = s_extra; right = s_extra; }
  PpuSetExtraSideSpace(ppu, left, right, 0);
  if (getenv("MM_WS_TRACE"))
    fprintf(stderr, "[ws] h=%5d span=[%5d,%5d] margins l=%3d r=%3d "
            "mode=%d main=%02x sub=%02x winmain=%02x winsub=%02x\n",
            (int)h, (int)s_ring_lo, (int)s_ring_hi, left, right,
            PPU_mode(ppu), ppu->screenEnabled[0], ppu->screenEnabled[1],
            ppu->screenWindowed[0], ppu->screenWindowed[1]);

  if (!env_int("MM_WS_HUD", 1)) return;

  /* ── the HUD on a wider screen ───────────────────────────────────────────
   *
   * The menu column belongs against the left edge and the TIMER block against
   * the right, with the battlefield between them. Three of the runtime's four
   * ways to say that do not work here, and each failure is worth recording:
   *
   *   PpuSetWidescreenLayerAnchorBand  is wired into the 4bpp draw paths only,
   *     and BG3 in Mode 1 is 2bpp. Installs, never fires.
   *   PpuSetWidescreenHudSplit         shares its height byte with the
   *     always-visible flag, so it tops out at 127 scanlines. The menu is 224
   *     tall: its top half moved and the icon grid stayed behind.
   *   PpuSetWidescreenLayerElasticSplitBandSlot  installs and merges, but its
   *     output is dropped unless BG3 is also allowed into the margins.
   *
   * What works is an explicit elastic band plus PpuSetWidescreenBg3Widen, and
   * explicit segments are the better statement anyway: columns no segment
   * covers stay transparent, so the gap the menu leaves behind shows the
   * battlefield rather than a stretched strip of chrome.
   *
   * The segments follow the LIVE margin, not the full budget. Anchoring to the
   * budget reads better standing still and then loses the HUD: the composite
   * only carries HUD pixels where a margin is actually live, so the TIMER
   * block vanished outright on whichever side the ring had closed. */
  const int16_t le = (int16_t)s_hud_left_end;
  const int16_t rs = (int16_t)s_hud_right_start;
  const PpuWsElasticSeg segs[3] = {
    { 0,  le,  (int16_t)(-left),       (int16_t)(-left + le) },
    { le, rs,  le,                     rs                    },
    { rs, 256, (int16_t)(rs + right),  (int16_t)(256 + right) },
  };
  PpuSetWidescreenLayerElasticBandSlot(ppu, 0, MM_WS_BG3_LAYER, 0, 224,
                                       segs, 3);
  PpuSetWidescreenBg3Widen(ppu, 1);
  PpuSetWidescreenHudAlwaysVisible(ppu, true);
  /* Half the menu is sprites -- the island thumbnail, the icon grid, the
   * PRICE digits -- and a background band moves none of them. The OAM shifter
   * moves every sprite inside the same left band with the margin. */
  PpuSetWsHudOamBand(ppu, 224, (uint8_t)s_hud_left_end,
                     (uint8_t)s_hud_right_start);
  PpuSetWsHudOamShiftRange(ppu, 0, 128);
}

/* Screen modes (dp $80) whose margins hold no scene at all, so they are
 * blacked out. $00-$03, $05 comms and $10 Bowman are Phase 1's measurement;
 * $06, the stage map, was measured on the hybrid host. */
static const uint8_t kWsNativeModes[] = { 0x00, 0x01, 0x02, 0x03, 0x05, 0x06,
                                          0x10 };

static int ws_mode_is_native(uint8_t mode) {
  for (size_t i = 0; i < sizeof kWsNativeModes; i++)
    if (kWsNativeModes[i] == mode) return 1;
  return 0;
}

void MmWsPerFrame(Ppu *ppu, const uint8_t *ram) {
  /* MM_WS_LAYERS=<hex> renders only the selected layers (bit0 BG1 .. bit4
   * OBJ). Measuring which layer actually carries a panel beats assuming. */
  { const char *e = getenv("MM_WS_LAYERS");
    if (e && *e) g_snes_ppu_dbg_layer_mask = (uint8_t)strtoul(e, NULL, 16); }
  if (!s_extra) return;
  const uint8_t mode = ram[0x80];
  if (mode == MM_MODE_BATTLE) {
    ws_battlefield(ppu);
    return;
  }
  /* Every other screen keeps the fixed symmetric border and the plain BG3
   * clamp it always had. The battlefield's bands are cleared rather than left
   * standing, and the ring tracker restarts so the next battlefield frame does
   * not inherit a span from before the screen changed. */
  s_ring_valid = 0;
  PpuSetExtraSideSpace(ppu, s_extra, s_extra, 0);
  PpuSetWidescreenLayerElasticBandSlot(ppu, 0, MM_WS_BG3_LAYER, 0, 0, NULL, 0);
  PpuSetWidescreenBg3Widen(ppu, 0);
  PpuSetWidescreenHudAlwaysVisible(ppu, false);
  PpuSetWsHudOamShiftRange(ppu, 0, 0);
  PpuSetWidescreenLayerClamp(ppu, MM_WS_CLAMP_LAYERS);
}

void MmWsMaskMargins(uint8_t *pixels, int width, int height,
                     const uint8_t *ram) {
  if (!s_extra || !ws_mode_is_native(ram[0x80])) return;
  uint32_t *px = (uint32_t *)pixels;
  for (int y = 0; y < height; y++) {
    uint32_t *row = px + (size_t)y * width;
    for (int x = 0; x < s_extra; x++) {
      row[x] = 0xff000000u;
      row[width - 1 - x] = 0xff000000u;
    }
  }
}
