/* Sprite lists the game draws, recorded so the widescreen canvas can draw
 * them where the game's own cull stopped them.
 *
 * Every unit, explosion and marker goes through Oam_DrawSpriteList
 * ($00:9437): A is the list, X/Y the screen origin (world minus camera). Its
 * emitter, Oam_EmitSprite ($00:9481), then drops every sprite outside x -31..
 * 255 and y -31..223, so a unit beside the original view never reaches OAM.
 * The call itself still happens, and the call is all that is needed: the list
 * data is in ROM. Every call reaches MmSpriteListHook: from the compiled
 * routine through `entry_hook` (recomp/bank00.cfg, patches/0006), and through
 * the bridge's pre-opcode hook when the interpreter runs it -- an entry that
 * yields to the interpreter is seen there, not twice.
 *
 * Read only: recording a call changes nothing the game does. */
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct MmSpriteCall {
  uint16_t list;        /* A: index into the pointer table at $01:8000 */
  int16_t ox, oy;       /* X, Y: screen origin of the list */
  uint16_t mod36;       /* dp $36 at the call: tile/attribute modifier */
  uint16_t mod3a;       /* dp $3A: non-zero takes the secondary path */
} MmSpriteCall;

enum { MM_SPRITE_CALLS_MAX = 256 };

/* Arm the hook. Call once, after the bridge exists. */
void MmObjectsInstall(void);

/* Records one call: the entry hook of the compiled Oam_DrawSpriteList and the
 * interpreter's pre-opcode hook both land here. */
struct CpuState;
void MmSpriteListHook(struct CpuState *cpu, uint32_t pc24);

/* The frame boundary, where the NMI is about to upload OAM: the calls recorded
 * since the last boundary become the displayed set. */
void MmObjectsFrameBoundary(void);

/* The calls behind the OAM on screen now. */
const MmSpriteCall *MmObjectsDisplayed(size_t *count);
unsigned long MmObjectsUploadCount(void);

