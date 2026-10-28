/* The pre-boot launcher (recomp-ui) and the settings it edits.
 *
 * What a player chooses before the game starts and the host cannot read off
 * mm-video.ini: which ROM, how big the window, full screen, audio, and
 * whether to show this window again at all. It lives in mm-launcher.ini
 * beside the executable, because mm-video.ini belongs to the canvas and is
 * rewritten by the hotkeys while the game runs.
 *
 * The launcher is optional in the strongest sense: a build without the
 * recomp-ui checkout has no launcher code in it, and a host without OpenGL
 * 3.3 gets none at runtime. Both start the game with the settings on disk,
 * which is what every headless measurement run does anyway.
 */
#ifndef MM_LAUNCHER_H_INCLUDED
#define MM_LAUNCHER_H_INCLUDED

#include <stdbool.h>
#include <stddef.h>

#include "mm_video.h"

typedef struct MmLauncherSettings {
  char rom[1024];
  int skip_launcher;
  int window_scale;        /* 1..8; 0 = let the host pick */
  int fullscreen;          /* 0 window, 1 borderless, 2 exclusive */
  int linear_filter;
  int enable_audio;
} MmLauncherSettings;

extern const char *const kMmLauncherPath;

void MmLauncherDefaults(MmLauncherSettings *s);
/* A missing file is defaults, and true. A malformed line is skipped. */
bool MmLauncherLoad(MmLauncherSettings *s, const char *path);
bool MmLauncherSave(const MmLauncherSettings *s, const char *path);

/* Returns 1 to start the game (s->rom holds the ROM), 0 to quit, -1 when no
 * launcher could be shown -- the caller then starts as if it had been
 * skipped. `video` is edited in place and saved to `video_path`. */
int MmLauncherRun(MmLauncherSettings *s, const char *path,
                  MmVideoSettings *video, const char *video_path);

#endif /* MM_LAUNCHER_H_INCLUDED */
