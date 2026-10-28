/* See mm_objects.h. */
#include "mm_objects.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cpu_state.h"
#include "snes/interp_bridge.h"

extern uint8_t g_ram[];

static MmSpriteCall s_building[MM_SPRITE_CALLS_MAX];
static size_t s_building_count;
static MmSpriteCall s_displayed[MM_SPRITE_CALLS_MAX];
static size_t s_displayed_count;
static int s_trace = -1;

/* Runs before the first opcode of Oam_DrawSpriteList, with the registers the
 * caller passed. D is not zero yet -- the routine sets it itself -- so the two
 * direct-page modifiers are read from bank $7E directly. */
void MmSpriteListHook(CpuState *cpu, uint32_t pc24) {
  (void)pc24;
  if (s_building_count >= MM_SPRITE_CALLS_MAX) return;
  MmSpriteCall *c = &s_building[s_building_count++];
  c->list = cpu->A;
  c->ox = (int16_t)cpu->X;
  c->oy = (int16_t)cpu->Y;
  c->mod36 = (uint16_t)(g_ram[0x36] | g_ram[0x37] << 8);
  c->mod3a = (uint16_t)(g_ram[0x3A] | g_ram[0x3B] << 8);
  if (s_trace) {
    /* Who asked. The hook runs before the routine's first opcode, so the
     * return address is still on top of the stack: three bytes, for the JSL
     * every caller uses. Without it a list is an anonymous number, and the
     * question "which code draws the attacking marine" has no cheap answer,
     * because its position is in no WRAM word that tracks what is drawn. */
    const unsigned sp = (unsigned)cpu->S;
    const unsigned lo = g_ram[(sp + 1) & 0xffff], hi = g_ram[(sp + 2) & 0xffff];
    const unsigned bank = g_ram[(sp + 3) & 0xffff];
    fprintf(stderr, "[spr] list=%04x origin=%d,%d mod36=%04x mod3a=%04x "
            "from $%02X:%04X\n",
            c->list, c->ox, c->oy, c->mod36, c->mod3a,
            bank, (unsigned)((lo | (hi << 8)) - 2));
  }
}

/* MM_AR_UPLOAD_COUNT=<hex pc>: count how often a given address is entered.
 *
 * **It only sees a call frame's entry.** Pointed at $00:9437 it counts 983
 * in two hundred frames; pointed at $00:9481, which that routine calls on
 * every list entry, it counts **zero**. The bridge consults the hook where
 * it hands a call to the interpreter, not for each opcode inside one.
 *
 * That cost an hour: "$00:9542 ran 0 times" read as proof that the game
 * never streams a sprite's graphics, which would have made the whole
 * sprite-stream patch pointless. It was proof of nothing. The measurement
 * that settled it instead was a marker instruction written into the ROM
 * image and watched in WRAM -- which incidentally also showed that this
 * routine's body runs compiled, not interpreted. */
static unsigned long s_uploads;
static void MmUploadHook(CpuState *cpu, uint32_t pc24) {
  (void)cpu; (void)pc24;
  s_uploads++;
}

unsigned long MmObjectsUploadCount(void) { return s_uploads; }

void MmObjectsInstall(void) {
  if (s_trace < 0) s_trace = getenv("MM_AR_SPRITE_TRACE") != NULL;
  interp_bridge_set_pre_opcode_hook(0x009437, MmSpriteListHook);
  { const char *e = getenv("MM_AR_UPLOAD_COUNT");
    unsigned a = 0;
    if (e && *e && sscanf(e, "%x", &a) == 1 && a > 1)
      interp_bridge_set_pre_opcode_hook(a, MmUploadHook);
    else if (e && *e == '1')
      interp_bridge_set_pre_opcode_hook(0x009542, MmUploadHook); }
}

void MmObjectsFrameBoundary(void) {
  memcpy(s_displayed, s_building, s_building_count * sizeof *s_building);
  s_displayed_count = s_building_count;
  s_building_count = 0;
  if (s_trace) fprintf(stderr, "[spr] --- frame: %zu lists\n", s_displayed_count);
}

const MmSpriteCall *MmObjectsDisplayed(size_t *count) {
  *count = s_displayed_count;
  return s_displayed;
}
