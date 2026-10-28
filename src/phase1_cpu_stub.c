/* The two CpuState-runtime symbols the device sources reach for, for a
 * Phase-1 build that does not link that runtime.
 *
 * snes.c charges every general DMA to `g_cpu.master_cycles` and then syncs
 * the beam from it, and routes `$2140-$2143` reads through the runtime's APU
 * port observers. Phase 1 has neither: its interpreter keeps its own clock and
 * walks the beam itself, and src/main.c calls `snes_beam_hold(1)` so that
 * sync is a no-op. This `g_cpu` is only ever written, never read back.
 *
 * It lives apart from src/main.c because main.c already has a file-scope
 * `g_cpu` of its own -- the Interp816 core -- and the two cannot share a
 * translation unit. A build that links the AOT tier gets the real ones. */
#ifndef METALMARINES_AOT
#define METALMARINES_AOT 0
#endif

#if !METALMARINES_AOT
#include "cpu_state.h"
#include "snes/interp_bridge.h"

CpuState g_cpu;

uint8 rtl_apu_port_observers_read(uint16 reg, uint8 value) {
  (void)reg;
  return value;
}

/* src/mm_objects.c arms a pre-opcode hook on Oam_DrawSpriteList to record the
 * sprite lists the canvas draws from. That hook lives in the AOT runtime's LLE
 * bridge, which Phase 1 does not link -- so here it does nothing and the
 * canvas simply draws no sprites beyond the view. The hybrid host is where
 * the sprite reconstruction runs and is measured (docs/RENDERER.md). */
void interp_bridge_set_pre_opcode_hook(uint32_t pc24, InterpPreOpcodeHook hook) {
  (void)pc24;
  (void)hook;
}
#endif
