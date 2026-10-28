/* Variable widescreen: canvas geometry and the persisted choice.
 *
 * Ported from Urban Recomp's sc_video (SimCitySNESRecomp, MIT, Matthew Stanley
 * and blackerking), where it drives mstan's adaptive renderer. The geometry is
 * game-independent -- the canvas is the original 256x224 view plus whatever
 * the chosen aspect adds -- so it carries over unchanged apart from the names
 * and the config file.
 */
#pragma once
#include <stdbool.h>

typedef enum MmAspect {
  MM_FIT, MM_FIT_HEIGHT, MM_FIT_WIDTH, MM_4_3, MM_8_7,
  MM_16_10, MM_16_9, MM_21_9, MM_32_9, MM_ASPECT_COUNT
} MmAspect;

/* What the canvas shows beyond the game's own 256 x 224 window. One
 * treatment for every screen that has a margin, so the picture does not
 * carry two different blurs at once. */
typedef enum {
  MM_OUTSIDE_BLACK, MM_OUTSIDE_STRONG, MM_OUTSIDE_SOFT, MM_OUTSIDE_CLEAR,
  MM_OUTSIDE_COUNT
} MmOutside;

typedef struct MmVideoSettings {
  bool enabled;
  MmAspect aspect;
  bool blur;       /* beyond the map: a blurred continuation, not black */
  bool smooth_hud; /* the HUD's 50% dither blended instead of chequered */
  MmOutside outside;
} MmVideoSettings;

/* width x height is the canvas; (core_x, core_y) is where the original 256x224
 * view sits inside it -- always the top left now, (0, 0). pixel_aspect is the
 * width of one logical pixel. */
typedef struct MmViewport {
  int width, height, core_x, core_y;
  double pixel_aspect;
} MmViewport;

typedef struct MmVideoRect { int x, y, w, h; } MmVideoRect;

enum { MM_MAX_CANVAS = 2048 };

const char *MmAspectName(MmAspect aspect);
const char *MmOutsideName(MmOutside outside);
const char *MmOutsideLabel(MmOutside outside);
bool MmParseOutside(const char *value, MmOutside *out);
const char *MmAspectLabel(MmAspect aspect);
bool MmParseAspect(const char *value, MmAspect *out);
void MmVideoDefaults(MmVideoSettings *settings);
bool MmVideoLoad(MmVideoSettings *settings, const char *path);
bool MmVideoSave(const MmVideoSettings *settings, const char *path);
MmViewport MmVideoViewport(const MmVideoSettings *settings, int width, int height);
MmVideoRect MmVideoDestination(MmViewport view, int width, int height);
