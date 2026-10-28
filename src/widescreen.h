/* Widescreen policy, shared by both hosts.
 *
 * Phase 1 (src/main.c) and the hybrid host (src/aot_main.c) render through the
 * same PPU and want the same answer to "what belongs outside the authentic 256
 * columns". Keeping the policy here means a screen measured once is right in
 * both, which is not true of two copies that started identical.
 *
 * The hosts still own their own framebuffer: MmWsMaskMargins is handed the
 * finished picture rather than reaching for it.
 */
#pragma once

#include <stdint.h>
#include "snes/ppu.h"

/* Per side, in pixels. 0 = authentic 256, and every call below is then inert. */
int  MmWsExtra(void);

/* Once, after PpuBeginDrawing: sets the border budget and the layer policy. */
void MmWsInit(Ppu *ppu, int extra);

/* Once per frame, BEFORE the frame's scanlines render. Publishes the policy
 * that depends on what the game is doing this frame. */
void MmWsPerFrame(Ppu *ppu, const uint8_t *ram);

/* On the finished framebuffer, for screens whose margins hold nothing. */
void MmWsMaskMargins(uint8_t *pixels, int width, int height, const uint8_t *ram);
