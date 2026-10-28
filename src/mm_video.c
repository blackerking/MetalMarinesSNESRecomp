/* See mm_video.h. Ported from Urban Recomp's sc_video.c (MIT). */
#include "mm_video.h"
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif

static const char *const kNames[] = {"Fit", "Height", "Width", "4:3", "8:7",
                                     "16:10", "16:9", "21:9", "32:9"};
static const char *const kLabels[] = {"Fit to window", "Fit height", "Fit width",
                                      "4:3", "8:7 (square pixels)", "16:10",
                                      "16:9", "21:9", "32:9"};

const char *MmAspectName(MmAspect a) {
  return kNames[a >= 0 && a < MM_ASPECT_COUNT ? a : 0];
}
const char *MmAspectLabel(MmAspect a) {
  return kLabels[a >= 0 && a < MM_ASPECT_COUNT ? a : 0];
}
static const char *const kOutNames[MM_OUTSIDE_COUNT] = {
  "Black", "Strong", "Soft", "Clear"
};
static const char *const kOutLabels[MM_OUTSIDE_COUNT] = {
  "BLACK", "STRONG BLUR", "SOFT BLUR", "CLEAR"
};
const char *MmOutsideName(MmOutside o) {
  return kOutNames[o >= 0 && o < MM_OUTSIDE_COUNT ? o : 0];
}
const char *MmOutsideLabel(MmOutside o) {
  return kOutLabels[o >= 0 && o < MM_OUTSIDE_COUNT ? o : 0];
}
bool MmParseOutside(const char *value, MmOutside *out) {
  if (!value || !out) return false;
  for (int i = 0; i < MM_OUTSIDE_COUNT; ++i)
    if (!strcmp(value, kOutNames[i])) { *out = (MmOutside)i; return true; }
  return false;
}

bool MmParseAspect(const char *value, MmAspect *out) {
  if (!value || !out) return false;
  for (int i = 0; i < MM_ASPECT_COUNT; ++i)
    if (!strcmp(value, kNames[i])) { *out = (MmAspect)i; return true; }
  return false;
}

/* Fit follows the window, so the width is whatever the window's shape asks
 * for; the original view sits at the top left, which puts the battlefield
 * menu against the left edge and lets the added map grow to the right. */
void MmVideoDefaults(MmVideoSettings *s) {
  *s = (MmVideoSettings){true, MM_FIT, true, true, MM_OUTSIDE_SOFT};
}

bool MmVideoLoad(MmVideoSettings *s, const char *path) {
  MmVideoDefaults(s);
  FILE *f = fopen(path, "r");
  if (!f) return errno == ENOENT;
  MmVideoSettings parsed = *s;
  char line[256], key[64], value[64];
  bool valid = true;
  while (fgets(line, sizeof(line), f)) {
    if (sscanf(line, " %63[^= \t] = %63s", key, value) != 2) continue;
    if (!strcmp(key, "Aspect")) {
      valid &= MmParseAspect(value, &parsed.aspect);
    } else if (!strcmp(key, "Outside")) {
      valid &= MmParseOutside(value, &parsed.outside);
    } else if (!strcmp(key, "Enabled") || !strcmp(key, "Blur") ||
               !strcmp(key, "SmoothHud")) {
      if (strcmp(value, "0") && strcmp(value, "1")) { valid = false; continue; }
      if (!strcmp(key, "Enabled")) parsed.enabled = value[0] == '1';
      else if (!strcmp(key, "Blur")) parsed.blur = value[0] == '1';
      else parsed.smooth_hud = value[0] == '1';
    }
    /* Any other key -- Centered= from when the view could also sit in the
     * middle -- is passed over, and the next save drops it. */
  }
  valid &= !ferror(f);
  fclose(f);
  if (valid) *s = parsed;
  return valid;
}

bool MmVideoSave(const MmVideoSettings *s, const char *path) {
  if (!path || s->aspect < 0 || s->aspect >= MM_ASPECT_COUNT) return false;
  char temp[1024];
  if (snprintf(temp, sizeof(temp), "%s.tmp", path) >= (int)sizeof(temp)) return false;
  FILE *f = fopen(temp, "w");
  if (!f) return false;
  bool ok = fprintf(f, "[Widescreen]\nEnabled=%d\nAspect=%s\nBlur=%d\nSmoothHud=%d\n"
                       "Outside=%s\n",
                    s->enabled, MmAspectName(s->aspect), s->blur, s->smooth_hud,
                    MmOutsideName(s->outside)) > 0;
  if (fclose(f)) ok = false;
  if (ok) {
#ifdef _WIN32
    ok = MoveFileExA(temp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    ok = rename(temp, path) == 0;
#endif
  }
  if (!ok) remove(temp);
  return ok;
}

static int extent(double value, int minimum) {
  if (value > MM_MAX_CANVAS) return MM_MAX_CANVAS;
  /* Round outward to even pixels; tolerate binary noise at exact ratios. */
  int result = (int)ceil(value / 2 - 1e-9) * 2;
  return result < minimum ? minimum : result;
}

MmViewport MmVideoViewport(const MmVideoSettings *s, int w, int h) {
  MmViewport v = {256, 224, 0, 0, 7.0 / 6.0};
  if (!s->enabled) return v;
  double aspect = w > 0 && h > 0 ? (double)w / h : 4.0 / 3.0;
  switch (s->aspect) {
  case MM_4_3: aspect = 4.0 / 3.0; break;
  case MM_8_7: aspect = 8.0 / 7.0; v.pixel_aspect = 1; break;
  case MM_16_10: aspect = 16.0 / 10.0; break;
  case MM_16_9: aspect = 16.0 / 9.0; break;
  case MM_21_9: aspect = 21.0 / 9.0; break;
  case MM_32_9: aspect = 32.0 / 9.0; break;
  default: break;
  }
  if (s->aspect != MM_FIT_WIDTH)
    v.width = extent(224 * aspect / v.pixel_aspect, 256);
  if (s->aspect != MM_FIT_HEIGHT)
    v.height = extent(256 * v.pixel_aspect / aspect, 224);
  return v;
}

MmVideoRect MmVideoDestination(MmViewport v, int w, int h) {
  if (w <= 0 || h <= 0) return (MmVideoRect){0, 0, 0, 0};
  double aspect = v.width * v.pixel_aspect / v.height;
  int dw = w, dh = (int)floor(w / aspect + .5);
  if (dh > h) { dh = h; dw = (int)floor(h * aspect + .5); }
  if (dw < 1) dw = 1;
  if (dh < 1) dh = 1;
  return (MmVideoRect){(w - dw) / 2, (h - dh) / 2, dw, dh};
}
