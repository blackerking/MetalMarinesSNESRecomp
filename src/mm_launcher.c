/* The pre-boot launcher -- see mm_launcher.h.
 *
 * Modelled on Urban Recomp's sc_launcher (SimCitySNESRecomp, MIT), which
 * drives the same shared recomp-ui window. What is game-specific here is the
 * mapping onto this host's settings: the launcher knows 4:3, 16:9 and 21:9,
 * while this renderer has nine canvases including 32:9 and the two fits. So
 * the three it knows are offered and only written back when the player has
 * actually moved that control -- picking 32:9 with F7 and then opening the
 * launcher must not quietly become 16:9.
 */
#include "mm_launcher.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

#ifdef RECOMP_LAUNCHER
#include <SDL.h>

#include "launcher_profile.h"
#include "recomp_launcher.h"
#endif

const char *const kMmLauncherPath = "mm-launcher.ini";

void MmLauncherDefaults(MmLauncherSettings *s) {
  memset(s, 0, sizeof(*s));
  s->rom[0] = 0;               /* chosen in the launcher */
  s->window_scale = 0;         /* the host's own 1280-wide default */
  s->enable_audio = 1;
}

bool MmLauncherLoad(MmLauncherSettings *s, const char *path) {
  MmLauncherDefaults(s);
  FILE *f = fopen(path, "r");
  if (!f) return errno == ENOENT;
  MmLauncherSettings parsed = *s;
  char line[1280], key[64], value[1152];
  bool valid = true;
  while (fgets(line, sizeof(line), f)) {
    if (sscanf(line, " %63[^= \t] = %1151[^\r\n]", key, value) != 2) continue;
    if (!strcmp(key, "Rom")) {
      snprintf(parsed.rom, sizeof(parsed.rom), "%s", value);
      continue;
    }
    char *end = NULL;
    const long n = strtol(value, &end, 10);
    if (end == value) { valid = false; continue; }
    if (!strcmp(key, "SkipLauncher")) parsed.skip_launcher = n != 0;
    else if (!strcmp(key, "WindowScale")) parsed.window_scale = (int)n;
    else if (!strcmp(key, "Fullscreen")) parsed.fullscreen = (int)n;
    else if (!strcmp(key, "LinearFilter")) parsed.linear_filter = n != 0;
    else if (!strcmp(key, "Audio")) parsed.enable_audio = n != 0;
  }
  valid &= !ferror(f);
  fclose(f);
  if (valid) *s = parsed;
  return valid;
}

bool MmLauncherSave(const MmLauncherSettings *s, const char *path) {
  if (!path) return false;
  char temp[1152];
  if (snprintf(temp, sizeof(temp), "%s.tmp", path) >= (int)sizeof(temp))
    return false;
  FILE *f = fopen(temp, "w");
  if (!f) return false;
  bool ok = fprintf(f,
                    "[Launcher]\nRom=%s\nSkipLauncher=%d\nWindowScale=%d\n"
                    "Fullscreen=%d\nLinearFilter=%d\nAudio=%d\n",
                    s->rom, s->skip_launcher, s->window_scale, s->fullscreen,
                    s->linear_filter, s->enable_audio) > 0;
  if (fclose(f)) ok = false;
  if (ok) {
#ifdef _WIN32
    ok = MoveFileExA(temp, path,
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    ok = rename(temp, path) == 0;
#endif
  }
  if (!ok) remove(temp);
  return ok;
}

#ifndef RECOMP_LAUNCHER

int MmLauncherRun(MmLauncherSettings *s, const char *path,
                  MmVideoSettings *video, const char *video_path) {
  (void)s; (void)path; (void)video; (void)video_path;
  return -1;                   /* built without the recomp-ui checkout */
}

#else

/* The three canvases the launcher's aspect control can name, in its order. */
static const MmAspect kLauncherAspects[3] = {MM_4_3, MM_16_9, MM_21_9};

static int aspect_index_of(MmAspect aspect) {
  for (int i = 0; i < 3; i++)
    if (kLauncherAspects[i] == aspect) return i;
  return -1;                   /* 32:9, 8:7, the fits: not on that control */
}

static int clamp(int v, int lo, int hi) {
  return v < lo ? lo : v > hi ? hi : v;
}

/* The launcher draws with OpenGL 3.3, and not every host has one: a Windows
 * install without graphics drivers answers with Microsoft's GDI software
 * renderer, which is OpenGL 1.1 and has no vertex arrays at all. Asking for
 * 3.3 still returns a context there, and SDL_GL_GetAttribute only echoes the
 * request back, so the context itself has to be asked -- otherwise the first
 * thing the player sees is the game exiting without a word, which is what
 * this host did on exactly such a machine. */
static bool gl3_available(void) {
  SDL_GL_ResetAttributes();
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
  SDL_Window *w = SDL_CreateWindow("Metal Marines", SDL_WINDOWPOS_CENTERED,
                                   SDL_WINDOWPOS_CENTERED, 16, 16,
                                   SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
  bool ok = false;
  if (w) {
    SDL_GLContext ctx = SDL_GL_CreateContext(w);
    if (ctx) {
      typedef const unsigned char *(*GetStringFn)(unsigned int);
      GetStringFn get_string = (GetStringFn)SDL_GL_GetProcAddress("glGetString");
      const char *version = NULL, *renderer = NULL;
      if (get_string && SDL_GL_MakeCurrent(w, ctx) == 0) {
        version = (const char *)get_string(0x1F02);    /* GL_VERSION */
        renderer = (const char *)get_string(0x1F01);   /* GL_RENDERER */
      }
      int major = 0, minor = 0;
      ok = version && sscanf(version, "%d.%d", &major, &minor) == 2 &&
           (major > 3 || (major == 3 && minor >= 3));
      fprintf(stderr, "launcher: OpenGL %s (%s)\n", version ? version : "?",
              renderer ? renderer : "?");
      SDL_GL_MakeCurrent(w, NULL);
      SDL_GL_DeleteContext(ctx);
    }
    SDL_DestroyWindow(w);
  }
  SDL_GL_ResetAttributes();
  return ok;
}

int MmLauncherRun(MmLauncherSettings *s, const char *path,
                  MmVideoSettings *video, const char *video_path) {
  if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) {
    fprintf(stderr, "launcher: no video (%s); starting the game\n",
            SDL_GetError());
    return -1;
  }
  if (!gl3_available()) {
    fprintf(stderr, "launcher: this system has no OpenGL 3.3, which the "
                    "launcher draws with; starting the game with the saved "
                    "settings (%s)\n", path);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    return -1;
  }

  RecompLauncherCGameInfo game;
  memset(&game, 0, sizeof game);
  launcher_profile_apply("snes", &game);
  game.name = "Metal Marines";
  game.region = "USA";
  game.platform = "SUPER NINTENDO";
  game.num_players = 1;
  game.lock_device = 0;
  game.widescreen_supported = 1;
  /* bit0 4:3, bit1 16:9, bit2 21:9 -- the rest of this renderer's canvases
   * stay on the hotkeys and mm-video.ini, which is where they came from. */
  game.aspect_mask = 1 | 2 | 4;

  RecompLauncherCSettings io;
  memset(&io, 0, sizeof io);
  io.window_scale = s->window_scale > 0 ? s->window_scale : 3;
  io.fullscreen = s->fullscreen;
  io.linear_filter = s->linear_filter;
  io.widescreen = video->enabled;
  io.enable_audio = s->enable_audio;
  io.audio_freq = 32040;
  io.volume = 100;
  io.skip_launcher = s->skip_launcher;
  io.player_src[0] = 1;        /* keyboard */
  const int seeded_aspect = aspect_index_of(video->aspect);
  io.aspect_index = seeded_aspect < 0 ? 1 : seeded_aspect;

  char *base = SDL_GetBasePath();
  char out_rom[sizeof s->rom];
  out_rom[0] = 0;
  const int rc = recomp_launcher_run_window("Metal Marines", &io, &game,
                                            base ? base : ".", s->rom,
                                            out_rom, sizeof out_rom);
  SDL_free(base);

  if (rc == RECOMP_LAUNCHER_RESULT_QUIT) return 0;
  if (rc != RECOMP_LAUNCHER_RESULT_LAUNCH || !out_rom[0]) {
    fprintf(stderr, "launcher: unavailable (%d); starting the game\n", rc);
    return -1;
  }

  snprintf(s->rom, sizeof s->rom, "%s", out_rom);
  s->window_scale = clamp(io.window_scale, 1, 8);
  s->fullscreen = clamp(io.fullscreen, 0, 2);
  s->linear_filter = io.linear_filter != 0;
  s->enable_audio = io.enable_audio != 0;
  s->skip_launcher = io.skip_launcher != 0;
  if (!MmLauncherSave(s, path))
    fprintf(stderr, "launcher: could not save %s\n", path);

  video->enabled = io.widescreen != 0;
  /* Only when the player moved that control: an aspect the launcher cannot
   * name is not a reason to change the one they chose with F7. */
  if (io.aspect_index != seeded_aspect &&
      io.aspect_index >= 0 && io.aspect_index < 3)
    video->aspect = kLauncherAspects[io.aspect_index];
  if (!MmVideoSave(video, video_path))
    fprintf(stderr, "launcher: could not save %s\n", video_path);
  return 1;
}

#endif /* RECOMP_LAUNCHER */
