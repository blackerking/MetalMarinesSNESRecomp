/* Phase 2, step 3: a headless host that runs Metal Marines on the hybrid tier.
 *
 * Phase 1 (src/main.c) drives the CPU with its own interp816 loop and its own
 * hand-written beam model, and never enters generated code. This host does the
 * opposite: it hands every frame to the shared runtime through RtlRunFrame, and
 * the runtime's LLE bridge interprets the game while *bouncing* into compiled
 * bodies wherever a JSR/JSL lands on an address that has one.
 *
 * The frame boundary needs no game-specific address. The bridge's
 * auto-quiescent mode (interp_bridge_run_until_quiescent) runs until the whole
 * architectural state repeats with no bus write -- a loop that can only make
 * progress through an interrupt, which is what a wait for vblank is. Metal
 * Marines' main loop waits on WRAM its NMI handler changes: Nmi_Handler
 * ($00:81D5) increments the frame counter at $0000 and clears the present flag
 * at $0001. So each frame is:
 *
 *   run until quiescent  ->  deliver NMI through its real RTI  ->  repeat
 *
 * The runtime's device model advances the beam and sets inVblank per
 * instruction, but nothing in it latches the NMI flag -- in the recompiled
 * model that is the host's job, so this file does it.
 *
 * It is a probe, not the shipping host: no window, no audio device, no input.
 * Its job is to produce per-frame WRAM that can be compared against Phase 1's,
 * so the first frame the two tiers disagree on is a number rather than a
 * guess.
 *
 *   MetalMarinesAOTHost <rom> [frames] [wram_dump_dir]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <stdint.h>

#include "types.h"
#include "common_rtl.h"
#include "common_cpu_infra.h"
#include "cpu_state.h"
#include "snes/snes.h"
#include "snes/apu.h"
#include "snes/dsp.h"
#include "snes/interp_bridge.h"
#include "snes/dma.h"
#include "cpu_trace.h"
#include "audio_trace.h"
#include "widescreen.h"
#include "mm_launcher.h"
#include "mm_video.h"
#include "mm_renderer.h"
#include "mm_native.h"
#include "mm_iso.h"
#include "mm_objects.h"
#include "mm_sampler.h"
#include "mm_message.h"

/* What the original ROM holds at those vectors. They are read from the ROM
 * rather than assumed, because a hack is a different ROM: RedMage77's
 * Enhanced puts its NMI handler at $81E7, and a host that jumps to $81D5
 * anyway delivers every vblank into the middle of someone else's code. The
 * game then waits forever on the flag at dp $01 that its handler would have
 * cleared, which is exactly how this was found. */
#define MM_RESET_PC24 0x008032u   /* emulation RESET vector, $00:FFFC */
#define MM_NMI_PC24   0x0081D5u   /* native NMI vector, $00:FFEA: Nmi_Handler */

static uint32_t s_reset_pc24 = MM_RESET_PC24;
static uint32_t s_nmi_pc24 = MM_NMI_PC24;

/* LoROM bank $00 is the first 32 KB of the file, so $00:FFxx is at 0x7Fxx. */
static void MmReadVectors(const uint8_t *rom, long size) {
  if (size < 0x8000) return;
  s_reset_pc24 = (uint32_t)(rom[0x7FFC] | (rom[0x7FFD] << 8));
  s_nmi_pc24 = (uint32_t)(rom[0x7FEA] | (rom[0x7FEB] << 8));
}

/* The main loop's wait for the NMI:
 *
 *     A9 FF     LDA #$FF
 *     85 01     STA $01        ; the NMI handler clears it
 *     A5 01     LDA $01        ; <- the poll
 *     D0 FC     BNE -4
 *
 * The bridge recognises a wait like this -- the same state coming round
 * again -- but only if the loop reads nothing live, and it counts every read
 * below $2000 as live, because decompressors poll direct page too. So this
 * one was interpreted to the frame's deadline: 6000 to 10000 instructions a
 * frame, over 80% of the headless frame time, all of it idle. Nothing but
 * the NMI handler writes $01 while the loop runs, so the poll is declared
 * idle (patches/0007), and the bridge then finishes the wait by replaying
 * the loop's measured costs to the deadline instead of interpreting it:
 * the same clock, refresh, APU time and stopping point as spinning.
 * MM_AOT_SPIN=1 restores the spin.
 *
 * Found by its bytes, as the unit limit is: $00:80DB in the original and the
 * unified ROM, $00:80ED in the Enhanced hack. */
static void MmIdleWaitInstall(const uint8_t *rom, long size) {
  static const uint8_t sig[] = { 0xA9, 0xFF, 0x85, 0x01,
                                 0xA5, 0x01, 0xD0, 0xFC };
  if (!rom || getenv("MM_AOT_SPIN")) return;
  for (long i = 0; i + (long)sizeof sig <= size && i < 0x8000; i++)
    if (memcmp(rom + i, sig, sizeof sig) == 0) {
      interp_bridge_set_idle_poll(0x008000u + (uint32_t)i + 4u);
      return;
    }
}

static uint32_t s_resume_pc24;
static int s_booted;
static uint64_t s_nmis_delivered;
static uint64_t s_quiescent_fail;

/* Host-owned runtime symbols. The MMX desktop host guards the APU with a mutex
 * shared with its SDL audio callback thread; this host has no audio thread, so
 * there is nothing to exclude and the lock is correctly empty. */
void RtlApuLock(void) {}
void RtlApuUnlock(void) {}
void NORETURN Die(const char *error) {
  fprintf(stderr, "FATAL: %s\n", error ? error : "(null)");
  exit(1);
}

static void MmInitialize(void) {}

static void MmDeliverNmi(void) {
  /* Latch RDNMI bit 7 the way hardware does at vblank, so the handler's
   * BIT $4210 acknowledge sees a real edge. */
  g_snes->inNmi = true;
  cpu_push_interrupt_frame_at(&g_cpu, s_resume_pc24);
  g_cpu.PB = 0x00;
  g_cpu.P = (uint8)((g_cpu.P | 0x04) & ~0x08);   /* I set, D clear */
  cpu_p_to_mirrors(&g_cpu);
  cpu_interrupt_context_enter();
  interp_bridge_run_interrupt(&g_cpu, s_nmi_pc24);
  cpu_interrupt_context_leave();
  s_nmis_delivered++;
}

static int s_trace;

/* ── Rendering ─────────────────────────────────────────────────────────────
 *
 * Phase 1 races the beam: ppu_runLine at the start of every line, one HDMA
 * transfer per visible line in hblank, ppu_handleVblank at line 225. The
 * runtime's beam model does none of that -- in the recompiled model the game
 * draws a whole frame in draw_ppu_frame.
 *
 * Drawing the frame at vblank is faithful for this ROM specifically because
 * its IRQ vector is $0000: there are no raster interrupts, so the only thing
 * that changes PPU state mid-frame is HDMA, and that is replayed here line by
 * line in the same order Phase 1 uses. It runs just before the NMI, when the
 * registers still hold what this frame was displayed with; the NMI handler's
 * Vblank_UpdateGraphics then prepares the next one.
 *
 * SimpleHdma is the runtime's own table walk (common_rtl.c). Phase 1 could not
 * use it -- linking common_rtl.c there collided with its own g_ram -- and
 * carries a port; this host is exactly the path it was written for. */
#include "common_rtl.h"
#define MM_VIDEO_H 224

/* ── widescreen ────────────────────────────────────────────────────────────────────
 *
 * MM_WIDESCREEN=<pixels per side> renders extra columns either side of the
 * authentic 256 instead of stretching them. The policy -- which layers extend,
 * how far the battlefield's terrain ring can be trusted, where the HUD sits --
 * lives in src/widescreen.c, shared with Phase 1, so a screen measured once is
 * right in both hosts.
 *
 * The hosts differ in when they draw, and it turns out not to matter: the extra
 * columns come out of the same ppu_runLine calls either way, because the width
 * belongs to the PPU rather than to its caller.
 *
 * 72 per side gives 400x224, 16:9 to within a pixel at this height. */
#define MM_WS_MAX 96                      /* == kPpuExtraLeftRight */
#define MM_VIDEO_MAX_W (256 + MM_WS_MAX * 2)

static int s_ws_extra;                    /* per side; 0 = authentic */
static int s_video_w = 256;
static uint8_t s_pixels[MM_VIDEO_MAX_W * 4 * 240];

/* ── variable widescreen ───────────────────────────────────────────────────
 *
 * The adaptive renderer (src/mm_renderer.c): the PPU keeps drawing the
 * authentic 256x224 view, and a canvas of whatever shape the window asks for
 * is built around it, with the battlefield outside the original view
 * reconstructed from the game's isometric buffer. It supersedes MM_WIDESCREEN
 * (the PPU-widened classic path) whenever it is on. */
static MmVideoSettings s_video;
static const char *s_video_config = "mm-video.ini";
static MmLauncherSettings s_launcher;

/* The F10 menu's state, declared here because the input reader consults it
 * before the menu's own code appears. */
static struct {
  int funds, energy, no_attack, no_limit;   /* the toggles */
  int open, sel, win_now, restart_now;      /* the window, and the one-shots */
} s_cheat;
static void MmApplyCheats(void);
static void MmWatchAddresses(void);
static void MmPublishPlayfield(void);

/* MM_AOT_LLEPROF=<file>: which routines the interpreter actually runs.
 *
 * The file lists routine addresses, one hex number a line -- the targets the
 * generated code sends to `interp_tier_run_call_frame`, which
 *     grep -ohE "interp_tier_run_call_frame\(cpu, 0x[0-9a-f]{6}u" src/gen-unified/*.c
 * lists. Each gets a pre-opcode hook, which the bridge fires when it enters
 * that routine's frame, so the count is the number of times the game ran it
 * interpreted. Printed at exit, most-entered first.
 *
 * `MM_AOT_LLESTAT` gives the total; this says where it goes. Addresses the
 * host already hooks for its own purposes ($00:9437, $00:9542) are left to
 * those hooks -- replacing them would take the sprites with it. */
enum { kLleProfMax = 180 };
static uint32_t s_lleprof_pc[kLleProfMax];
static unsigned long s_lleprof_n[kLleProfMax];
static int s_lleprof_count;

static void MmLleProfHook(CpuState *cpu, uint32_t pc24) {
  (void)cpu;
  for (int i = 0; i < s_lleprof_count; i++)
    if (s_lleprof_pc[i] == (pc24 & 0xFFFFFFu)) { s_lleprof_n[i]++; return; }
}

/* MM_AOT_FRAMETIME: one entry per frame, reported once at exit. */
enum { kFrameTimeMax = 65536 };
static float s_ft_ms[kFrameTimeMax];
static uint8_t s_ft_mode[kFrameTimeMax];
static int s_ft_n;

static void MmFrameTimeAdd(int frame, uint64_t ticks, uint64_t freq, uint8_t mode) {
  (void)frame;
  if (s_ft_n >= kFrameTimeMax) return;
  s_ft_ms[s_ft_n] = (float)(1000.0 * (double)ticks / (double)freq);
  s_ft_mode[s_ft_n] = mode;
  s_ft_n++;
}

static int MmFrameTimeCmp(const void *a, const void *b) {
  const float x = *(const float *)a, y = *(const float *)b;
  return x < y ? -1 : x > y;
}

static void MmFrameTimeReport(void) {
  if (!s_ft_n) return;
  static float sorted[kFrameTimeMax];
  double sum = 0;
  for (int i = 0; i < s_ft_n; i++) { sorted[i] = s_ft_ms[i]; sum += s_ft_ms[i]; }
  qsort(sorted, (size_t)s_ft_n, sizeof *sorted, MmFrameTimeCmp);
  int over = 0;
  for (int i = 0; i < s_ft_n; i++) over += s_ft_ms[i] > 16.64f;
  fprintf(stderr, "[ft] frames %d avg %.2f p50 %.2f p95 %.2f p99 %.2f max %.2f ms; over 16.6 ms: %d\n",
          s_ft_n, sum / s_ft_n, sorted[s_ft_n / 2], sorted[s_ft_n * 95 / 100],
          sorted[s_ft_n * 99 / 100], sorted[s_ft_n - 1], over);
  /* The slowest few, with the frame and mode they ran in. */
  for (int k = 0; k < 6; k++) {
    int best = -1;
    for (int i = 0; i < s_ft_n; i++)
      if (s_ft_ms[i] >= 0 && (best < 0 || s_ft_ms[i] > s_ft_ms[best])) best = i;
    if (best < 0) break;
    fprintf(stderr, "[ft]   frame %d mode %u: %.2f ms\n", best, s_ft_mode[best], s_ft_ms[best]);
    s_ft_ms[best] = -1;
  }
}

static void MmLleProfInstall(void) {
  const char *path = getenv("MM_AOT_LLEPROF");
  FILE *f = path && *path ? fopen(path, "r") : NULL;
  if (!f) return;
  char line[64];
  while (s_lleprof_count < kLleProfMax && fgets(line, sizeof line, f)) {
    const unsigned long pc = strtoul(line, NULL, 16);
    if (!pc || pc == 0x009437 || pc == 0x009542) continue;
    s_lleprof_pc[s_lleprof_count++] = (uint32_t)pc;
    interp_bridge_set_pre_opcode_hook((uint32_t)pc, MmLleProfHook);
  }
  fclose(f);
}

static void MmLleProfReport(void) {
  if (!s_lleprof_count) return;
  for (int pass = 0; pass < s_lleprof_count; pass++) {
    int best = -1;
    for (int i = 0; i < s_lleprof_count; i++)
      if (s_lleprof_n[i] && (best < 0 || s_lleprof_n[i] > s_lleprof_n[best]))
        best = i;
    if (best < 0) break;
    printf("[lleprof] $%02X:%04X %lu\n", (unsigned)(s_lleprof_pc[best] >> 16),
           (unsigned)(s_lleprof_pc[best] & 0xFFFF), s_lleprof_n[best]);
    s_lleprof_n[best] = 0;
  }
}
/* The window title's fixed part, so the frame rate can be appended to it. A
 * number in the title is the cheapest way to see whether a change helped,
 * and it separates the two halves that can be slow: the frame (emulation
 * plus the canvas) and putting it on the screen. */
static char s_title_base[160] = "Metal Marines";
static MmRenderer s_ar;
static int s_ar_on;

/* The view is drawn natively (mm_native.c): every Mode 1 and Mode 7 line
 * from the game's data, the battlefield's terrain from its shapes, pixel for
 * pixel what the PPU draws (MM_AR_ORACLE=5 and 6). The PPU still runs line
 * 0, which draws nothing: it is the PPU's frame start, with the field bit
 * $213F reports. MmNativeFrame then takes the frame's mosaic size; the native
 * renderer keeps its own tables and reads none of the PPU's.
 * The F10 menu's NATIVE RENDERER row switches it, to compare the two in
 * play; MM_PPU_DRAW=1 starts with it off. The oracles always use the PPU,
 * since its picture is what they compare against. */
static int s_native_view = -1;
static uint64_t s_lines_native, s_lines_ppu;   /* picture lines drawn by each */
/* The picture above the original resolution: frames made, and canvas pixels
 * in them drawn from finer shapes. */
static uint64_t s_hd_frames, s_hd_pixels;
static bool s_hd_this_frame;            /* hd_pixels holds this frame's picture */
static struct SDL_Texture *s_tex_hd;    /* ... and the texture it is shown by */
static bool MmNativeView(void) {
  if (s_native_view < 0) s_native_view = getenv("MM_PPU_DRAW") == NULL;
  return s_native_view && !s_ar.oracle_mode && s_video_w == 256;
}

static void MmDrawPpuFrame(void) {
  SimpleHdma hdma[8];
  ppu_runLine(g_ppu, 0);
  MmNativeFrame(g_ppu);
  for (int i = 0; i < 8; i++) SimpleHdma_Init(&hdma[i], &g_dma->channel[i]);
  const bool native = MmNativeView();
  for (int v = 0; v <= MM_VIDEO_H; v++) {
    if (v > 0) {
      /* Line v lands in row v-1, and the PPU state is still this line's. */
      uint32_t *row = (uint32_t *)(s_pixels + (size_t)(v - 1) * s_video_w * 4);
      if (native && MmNativeDraws(g_ppu)) {
        s_lines_native++;
        if (s_ar_on) MmRendererLineNative(&s_ar, g_ppu, g_ram, v - 1, row);
        else MmNativeLine(g_ppu, g_ram, NULL, v - 1, row, NULL);
      } else {
        s_lines_ppu++;
        ppu_runLine(g_ppu, v);
        if (s_ar_on) MmRendererLine(&s_ar, g_ppu, g_ram, v - 1, row);
      }
      if (s_ar.oracle_mode) MmRendererOracle(&s_ar, g_ppu, g_ram, v - 1, row);
    }
    for (int i = 0; i < 8; i++) SimpleHdma_DoLine(&hdma[i]);
  }
  ppu_handleVblank(g_ppu);
  s_hd_this_frame = s_ar_on && MmRendererHd(&s_ar);
  if (s_hd_this_frame) {
    s_hd_frames++;
    s_hd_pixels += s_ar.hd_drawn;
  }
  MmWsMaskMargins(s_pixels, s_video_w, MM_VIDEO_H, g_ram);
  /* Publishes the policy for the next frame's scanlines; per frame, because
   * the battlefield's margins depend on where the camera has been. */
  MmWsPerFrame(g_ppu, g_ram);
}

static int write_ppm(const char *path) {
  FILE *f = fopen(path, "wb");
  if (!f) return 0;
  /* With the adaptive renderer on, the canvas is the picture -- above the
   * original resolution when there is one, unless MM_AOT_PPM_HD=0 asks for
   * the canvas itself. */
  static int want_hd = -1;
  if (want_hd < 0) { const char *e = getenv("MM_AOT_PPM_HD"); want_hd = !(e && *e == '0'); }
  const bool hd = s_ar_on && want_hd && s_ar.hd_k > 1 && s_ar.hd_pixels;
  const int k = hd ? s_ar.hd_k : 1;
  const int w = (s_ar_on ? s_ar.view.width : s_video_w) * k;
  const int h = (s_ar_on ? s_ar.view.height : MM_VIDEO_H) * k;
  fprintf(f, "P6\n%d %d\n255\n", w, h);
  if (hd && !s_hd_this_frame) {
    /* No finer shape on this frame: the canvas, scaled up. */
    for (int y = 0; y < h; y++)
      for (int x = 0; x < w; x++) {
        const uint32_t c = s_ar.pixels[(size_t)(y / k) * s_ar.view.width + x / k];
        uint8_t rgb[3] = { (uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c };
        fwrite(rgb, 1, 3, f);
      }
    fclose(f);
    return 1;
  }
  const uint32_t *px = hd ? s_ar.hd_pixels : s_ar_on ? s_ar.pixels : (const uint32_t *)s_pixels;
  for (int i = 0; i < w * h; i++) {
    uint8_t rgb[3] = { (uint8_t)(px[i] >> 16), (uint8_t)(px[i] >> 8), (uint8_t)px[i] };
    fwrite(rgb, 1, 3, f);
  }
  fclose(f);
  return 1;
}

/* NTSC timing: 262 lines of 1364 master cycles; vblank (and the NMI edge)
 * begins at line 225. */
#define MM_MASTER_PER_LINE  1364u
#define MM_MASTER_PER_FRAME (262u * MM_MASTER_PER_LINE)
#define MM_VBLANK_OFFSET    (225u * MM_MASTER_PER_LINE)


/* Advance emulated time with the CPU idle, the way the bridge itself does
 * per instruction: move the master clock and let the device model's beam
 * catch up to it. */
static void MmAdvanceTo(uint64_t target) {
  if (g_cpu.master_cycles >= target) return;
  g_cpu.master_cycles = target;
  g_cpu.coprocessor_master_cycles = target;
  snes_sync_master_clock(g_snes, target);
}

static uint64_t s_next_vblank;   /* master clock of the next line-225 edge */
static int s_nmi_pending;         /* NMI edge latched at the last vblank */

static void MmRunFrame(void) {
  const uint64_t span_start = g_cpu.master_cycles;
  if (s_trace) fprintf(stderr, "[aot]   run_frame entered\n");
  /* Each call is one window from vblank to vblank.
   *
   * The runtime timestamps every CPU->APU port write with frame * 17088 +
   * (master since this RtlRunFrame began) * 17088 / 357368 and clamps the
   * within-frame part at one frame, so it expects each RtlRunFrame call to
   * span one frame of master time. Ending each call after the NMI handler,
   * whose length varies, lets 570 of 3700 windows run long; pinning the
   * window to vblank brings that to 214, the rest being a few cycles of
   * deadline overshoot at the very end.
   *
   * This is not the cause of the stage-load hang: the runtime's
   * audio_trace counts CPU port commands overwritten before the SPC reads
   * them, and that count is zero either way. The hang is a recompiler
   * false positive in inline-argument detection -- see patches/0004. The
   * alignment is kept because it matches the runtime's model, not because
   * it fixes anything.
   *
   * With the window pinned to vblank, the NMI edge is latched at the end of
   * one window and delivered at the start of the next, with no time between. */
  /* The NMI below uploads the OAM that the previous window's logic built, so
   * the sprite lists recorded in that window are the ones about to be shown. */
  MmObjectsFrameBoundary();
  if (!s_booted) {
    s_booted = 1;
    s_resume_pc24 = s_reset_pc24;
    s_next_vblank = g_cpu.master_cycles + MM_VBLANK_OFFSET;
  } else if (s_nmi_pending) {
    MmDeliverNmi();
  }
  s_nmi_pending = 0;

  /* Quiescence means "nothing to do until the next interrupt", not "the frame
   * is over": the clock is carried to vblank before the NMI. The deadline
   * stops a long productive stretch (a decompression, an SPC upload) at
   * vblank rather than letting it run across. */
  static int s_no_deadline = -1;
  if (s_no_deadline < 0) s_no_deadline = getenv("MM_AOT_NO_DEADLINE") != NULL;
  if (!s_no_deadline) interp_bridge_set_master_deadline(s_next_vblank);
  int ok = interp_bridge_run_until_quiescent(&g_cpu, s_resume_pc24);
  interp_bridge_set_master_deadline(0);
  if (!ok) s_quiescent_fail++;
  s_resume_pc24 = interp_bridge_lle_resume_pc();
  MmAdvanceTo(s_next_vblank);
  MmDrawPpuFrame();
  s_nmi_pending = g_snes->nmiEnabled;
  if (s_trace) {
    static uint64_t s_last_master;
    fprintf(stderr, "[aot]   quiescent ok=%d resume=$%06X nmiEnabled=%d "
            "master_delta=%llu vPos=%u cpu_cycles=%llu master=%llu\n",
            ok, (unsigned)s_resume_pc24, g_snes->nmiEnabled,
            (unsigned long long)(g_cpu.master_cycles - s_last_master),
            (unsigned)g_snes->vPos, (unsigned long long)g_cpu.cycles,
            (unsigned long long)g_cpu.master_cycles);
    s_last_master = g_cpu.master_cycles;
  }
  MmApplyCheats();
  MmPublishPlayfield();
  MmWatchAddresses();
  s_next_vblank += MM_MASTER_PER_FRAME;
  if (getenv("MM_AOT_SPAN")) {
    extern int snes_frame_counter;
    uint64_t span = g_cpu.master_cycles - span_start;
    if (span > MM_MASTER_PER_FRAME)
      fprintf(stderr, "[span] frame %d  span=%llu (+%llu over one frame)\n",
              snes_frame_counter, (unsigned long long)span,
              (unsigned long long)(span - MM_MASTER_PER_FRAME));
  }
  if (s_trace) fprintf(stderr, "[aot]   run_frame done\n");
}

/* ── save states ───────────────────────────────────────────────────────────
 *
 * RtlSaveSnapshot writes the machine -- snes_saveload's devices, WRAM, VRAM,
 * the SPC -- but not the CPU this host actually runs on. The frame model keeps
 * the guest's CPU in g_cpu (the CpuState the LLE bridge interprets), and the
 * device CPU the snapshot saves is not it. So the registers, the CpuState
 * master clock, and this host's own frame bookkeeping travel in the
 * game-specific chunk the runtime appends after the guest blob.
 *
 * States are only taken between RtlRunFrame calls, where the bridge has gone
 * quiescent: the whole call chain has unwound and s_resume_pc24 is where the
 * main loop waits for the next NMI, so nothing else is live. */
#define MM_STATE_MAGIC 0x484d4d4du   /* "MMMH" */
#define MM_STATE_VERSION 1u

static void MmStateSaveExtra(struct SaveLoadInfo *sli) {
  uint32_t head[2] = { MM_STATE_MAGIC, MM_STATE_VERSION };
  uint16_t regs[5] = { g_cpu.A, g_cpu.X, g_cpu.Y, g_cpu.S, g_cpu.D };
  uint8_t bytes[4] = { g_cpu.DB, g_cpu.PB, g_cpu.P, g_cpu.emulation };
  uint64_t clock[2] = { g_cpu.master_cycles, s_next_vblank };
  uint32_t host[3] = { s_resume_pc24, (uint32_t)s_booted, (uint32_t)s_nmi_pending };
  sli->func(sli, head, sizeof head);
  sli->func(sli, regs, sizeof regs);
  sli->func(sli, bytes, sizeof bytes);
  sli->func(sli, clock, sizeof clock);
  sli->func(sli, host, sizeof host);
}

static void MmStateLoadExtra(struct SaveLoadInfo *sli, uint32_t version) {
  (void)version;
  uint32_t head[2] = {0};
  sli->func(sli, head, sizeof head);
  if (head[0] != MM_STATE_MAGIC || head[1] != MM_STATE_VERSION) {
    fprintf(stderr, "state: no Metal Marines host chunk; CPU left as it was\n");
    return;
  }
  uint16_t regs[5];
  uint8_t bytes[4];
  uint64_t clock[2];
  uint32_t host[3];
  sli->func(sli, regs, sizeof regs);
  sli->func(sli, bytes, sizeof bytes);
  sli->func(sli, clock, sizeof clock);
  sli->func(sli, host, sizeof host);
  g_cpu.A = regs[0]; g_cpu.X = regs[1]; g_cpu.Y = regs[2];
  g_cpu.S = regs[3]; g_cpu.D = regs[4];
  g_cpu.DB = bytes[0]; g_cpu.PB = bytes[1]; g_cpu.P = bytes[2];
  g_cpu.emulation = bytes[3];
  cpu_p_to_mirrors(&g_cpu);
  /* The runtime re-anchors the beam to g_cpu.master_cycles right after this
   * returns, so restoring the clock here keeps beam, APU and vblank in step. */
  g_cpu.master_cycles = clock[0];
  g_cpu.coprocessor_master_cycles = clock[0];
  s_next_vblank = clock[1];
  s_resume_pc24 = host[0];
  s_booted = (int)host[1];
  s_nmi_pending = (int)host[2];
}

static const RtlGameInfo kMmGameInfo = {
  .title = "Metal Marines",
  .initialize = MmInitialize,
  .run_frame = MmRunFrame,
  .draw_ppu_frame = MmDrawPpuFrame,
  .save_name_prefix = "metalmarines",
  .state_save_extra = MmStateSaveExtra,
  .state_load_extra = MmStateLoadExtra,
};

/* Host save-state files: aot_state_<digit>.bin beside the ROM. A different
 * name from Phase 1's savestate_<digit>.bin on purpose -- the two formats are
 * not interchangeable, and a Phase 1 state loaded here would restore devices
 * without the CPU chunk. */
static void MmStatePath(int digit, char *buf, size_t n) {
  snprintf(buf, n, "aot_state_%d.bin", digit);
}

static uint32_t fnv1a(const uint8_t *p, size_t n) {
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
  return h;
}

static uint8_t *read_file(const char *path, long *out_size) {
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  uint8_t *buf = malloc((size_t)n);
  if (buf && fread(buf, 1, (size_t)n, f) != (size_t)n) { free(buf); buf = NULL; }
  fclose(f);
  *out_size = n;
  return buf;
}

/* ── Interactive play (--play) ─────────────────────────────────────────────
 *
 * Window, keyboard and sound on top of the same frame loop the headless probe
 * measures. The key map is Phase 1's, so both programs play the same way.
 * The input word is handed to RtlRunFrame as-is: its 12-bit layout is the
 * serial order (B, Y, Select, Start, Up, Down, Left, Right, A, X, L, R) that
 * src/main.c's kPad_* enum already uses.
 *
 * Audio uses the runtime's RtlRenderAudio, which runs the SPC only for the
 * shortfall and then drains a block -- the consumer sets the rate. It is
 * queued with SDL_QueueAudio rather than an SDL callback, so no second thread
 * ever touches the APU and RtlApuLock above can stay empty. */
#include <SDL.h>

enum {
  kPad_B = 0x0001, kPad_Y = 0x0002, kPad_Select = 0x0004, kPad_Start = 0x0008,
  kPad_Up = 0x0010, kPad_Down = 0x0020, kPad_Left = 0x0040, kPad_Right = 0x0080,
  kPad_A = 0x0100, kPad_X = 0x0200, kPad_L = 0x0400, kPad_R = 0x0800,
};

static uint32_t MmReadPad(const Uint8 *k) {
  uint32_t in = 0;
  if (s_cheat.open) return 0;          /* the menu has the keyboard */
  if (k[SDL_SCANCODE_UP] || k[SDL_SCANCODE_U]) in |= kPad_Up;
  if (k[SDL_SCANCODE_DOWN] || k[SDL_SCANCODE_J]) in |= kPad_Down;
  if (k[SDL_SCANCODE_LEFT] || k[SDL_SCANCODE_H]) in |= kPad_Left;
  if (k[SDL_SCANCODE_RIGHT] || k[SDL_SCANCODE_K]) in |= kPad_Right;
  /* Y and Z both map to B: SDL scancodes are positional, and the two keys
   * swap places on a QWERTZ keyboard. */
  if (k[SDL_SCANCODE_Z] || k[SDL_SCANCODE_Y]) in |= kPad_B;
  if (k[SDL_SCANCODE_X]) in |= kPad_A;
  if (k[SDL_SCANCODE_A]) in |= kPad_Y;
  if (k[SDL_SCANCODE_S]) in |= kPad_X;
  if (k[SDL_SCANCODE_Q]) in |= kPad_L;
  if (k[SDL_SCANCODE_E]) in |= kPad_R;
  if (k[SDL_SCANCODE_RETURN]) in |= kPad_Start;
  if (k[SDL_SCANCODE_B]) in |= kPad_Select;
  return in;
}

/* MM_AOT_ROM_TOUCH=<path>: which ROM bytes reach VRAM, as one bit per byte.
 *
 * The same census src/main.c carries, ported here because the interesting
 * captures are this host's save states and Phase 1 cannot read them. Most
 * graphics never pass through the CPU -- they are DMA'd straight from ROM --
 * so this hook is where a coverage question about tile data gets answered.
 * tools/rom_unused.py reads the bitmaps; several merged is the useful form. */
static uint8_t *s_rom_touch;
static uint32_t s_rom_touch_size;
static const char *s_rom_touch_path;

static void mm_rom_touch_mark(uint32_t file_off, uint32_t len) {
  if (!s_rom_touch) return;
  for (uint32_t i = 0; i < len; i++) {
    uint32_t o = file_off + i;
    if (o >= s_rom_touch_size) return;
    s_rom_touch[o >> 3] |= (uint8_t)(1u << (o & 7));
  }
}

/* LoROM: banks $00-$3F and their $80-$BF mirrors map $8000-$FFFF. */
static void mm_rom_touch_dma(uint8_t bank, uint16_t adr, uint16_t vmadd,
                             uint16_t size) {
  (void)vmadd;
  const uint32_t b = bank & 0x7Fu;
  if (adr < 0x8000u || b > 0x3Fu) return;
  mm_rom_touch_mark(b * 0x8000u + (adr - 0x8000u), size);
}

static void mm_rom_touch_report(void) {
  if (!s_rom_touch || !s_rom_touch_path) return;
  FILE *f = fopen(s_rom_touch_path, "wb");
  if (!f) { fprintf(stderr, "rom touch: cannot write %s\n", s_rom_touch_path); return; }
  const size_t n = (s_rom_touch_size + 7) / 8;
  const size_t wrote = fwrite(s_rom_touch, 1, n, f);
  fclose(f);
  uint64_t hit = 0;
  for (uint32_t i = 0; i < s_rom_touch_size; i++)
    if (s_rom_touch[i >> 3] & (1u << (i & 7))) hit++;
  fprintf(stderr, "rom touch: %llu/%u bytes read (%.1f%%) -> %s%s\n",
          (unsigned long long)hit, s_rom_touch_size,
          100.0 * (double)hit / (double)s_rom_touch_size, s_rom_touch_path,
          wrote == n ? "" : "  [SHORT WRITE]");
}

/* Window geometry for play mode; --window-size and --fullscreen set these. */
static int s_win_w, s_win_h, s_fullscreen;

/* The canvas follows the window: its shape picks the viewport, the texture is
 * the canvas, and the destination rectangle keeps the 7:6 SNES pixel aspect
 * with bars wherever the chosen aspect and the window disagree. */
static MmVideoRect s_dest;
static int MmLayout(SDL_Window *win, SDL_Renderer *ren, SDL_Texture **tex) {
  int dw = 0, dh = 0;
  SDL_GetRendererOutputSize(ren, &dw, &dh);
  if (dw <= 0 || dh <= 0) SDL_GetWindowSize(win, &dw, &dh);
  MmViewport v = MmVideoViewport(&s_video, dw, dh);
  /* MM_AR_BLUR=0 forces the fog off for one run, without touching the
   * saved setting -- which is how the margins are looked at raw, wrap
   * artefacts and all, to see how far the reconstruction really reaches. */
  { static int force = -1;
    if (force < 0) { const char *e = getenv("MM_AR_BLUR"); force = e && *e == '0' ? 0 : -2; }
    s_ar.blur = force == 0 ? false : s_video.blur; }
  s_ar.smooth_hud = s_video.smooth_hud;
  s_ar.outside = (int)s_video.outside;
  if (!s_ar_on) v = (MmViewport){s_video_w, MM_VIDEO_H, 0, 0, 7.0 / 6.0};
  else if (!MmRendererResize(&s_ar, v)) return 0;
  if (*tex) SDL_DestroyTexture(*tex);
  *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888,
                           SDL_TEXTUREACCESS_STREAMING, v.width, v.height);
  /* Above the original resolution a second texture shows the finer
   * picture, on the frames that have one. */
  if (s_tex_hd) SDL_DestroyTexture(s_tex_hd);
  s_tex_hd = s_ar_on && s_ar.hd_k > 1
                 ? SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
                                     v.width * s_ar.hd_k, v.height * s_ar.hd_k)
                 : NULL;
  s_dest = MmVideoDestination(v, dw, dh);
  {
    int ww = 0, wh = 0;
    SDL_GetWindowSize(win, &ww, &wh);
    fprintf(stderr, "[video] window %dx%d, output %dx%d, canvas %dx%d (%s)\n",
            ww, wh, dw, dh, v.width, v.height,
            s_ar_on && s_video.enabled ? MmAspectLabel(s_video.aspect) : "native");
  }
  snprintf(s_title_base, sizeof s_title_base, "Metal Marines -- %dx%d %s",
           v.width, v.height,
           s_ar_on ? MmAspectLabel(s_video.aspect) : "native");
  SDL_SetWindowTitle(win, s_title_base);
  return *tex != NULL;
}


/* ── the cheat menu ──
 *
 * F10, as in Urban Recomp. Everything it does is a write into WRAM, because a
 * write into the ROM would not reach the compiled bodies: the AOT tier has
 * the immediates baked in, so patching the image the host loaded would change
 * only what the interpreter sees. That rules some cheats in and others out,
 * and the ones here are all addresses the RAM map already has.
 *
 * A five-by-five font, drawn with filled rectangles -- the same approach
 * Urban Recomp's settings menu takes, and for the same reason: the game's own
 * glyphs are 2bpp tiles in VRAM that would have to be decoded and would carry
 * the game's palette with them. */
typedef struct { char ch; uint8_t rows[5]; } MmGlyph;
static const MmGlyph kFont[] = {
  {' ', {0, 0, 0, 0, 0}},
  {'A', {0x0E, 0x11, 0x1F, 0x11, 0x11}},
  {'B', {0x1E, 0x11, 0x1E, 0x11, 0x1E}},
  {'C', {0x0F, 0x10, 0x10, 0x10, 0x0F}},
  {'D', {0x1E, 0x11, 0x11, 0x11, 0x1E}},
  {'E', {0x1F, 0x10, 0x1E, 0x10, 0x1F}},
  {'F', {0x1F, 0x10, 0x1E, 0x10, 0x10}},
  {'G', {0x0F, 0x10, 0x13, 0x11, 0x0F}},
  {'H', {0x11, 0x11, 0x1F, 0x11, 0x11}},
  {'I', {0x0E, 0x04, 0x04, 0x04, 0x0E}},
  {'J', {0x01, 0x01, 0x01, 0x11, 0x0E}},
  {'K', {0x11, 0x12, 0x1C, 0x12, 0x11}},
  {'L', {0x10, 0x10, 0x10, 0x10, 0x1F}},
  {'M', {0x11, 0x1B, 0x15, 0x11, 0x11}},
  {'N', {0x11, 0x19, 0x15, 0x13, 0x11}},
  {'O', {0x0E, 0x11, 0x11, 0x11, 0x0E}},
  {'P', {0x1E, 0x11, 0x1E, 0x10, 0x10}},
  {'Q', {0x0E, 0x11, 0x15, 0x12, 0x0D}},
  {'R', {0x1E, 0x11, 0x1E, 0x12, 0x11}},
  {'S', {0x0F, 0x10, 0x0E, 0x01, 0x1E}},
  {'T', {0x1F, 0x04, 0x04, 0x04, 0x04}},
  {'U', {0x11, 0x11, 0x11, 0x11, 0x0E}},
  {'V', {0x11, 0x11, 0x11, 0x0A, 0x04}},
  {'W', {0x11, 0x11, 0x15, 0x1B, 0x11}},
  {'X', {0x11, 0x0A, 0x04, 0x0A, 0x11}},
  {'Y', {0x11, 0x0A, 0x04, 0x04, 0x04}},
  {'Z', {0x1F, 0x02, 0x04, 0x08, 0x1F}},
  {'0', {0x0E, 0x13, 0x15, 0x19, 0x0E}},
  {'1', {0x04, 0x0C, 0x04, 0x04, 0x0E}},
  {'2', {0x0E, 0x11, 0x02, 0x04, 0x1F}},
  {'3', {0x1E, 0x01, 0x06, 0x01, 0x1E}},
  {'4', {0x02, 0x06, 0x0A, 0x1F, 0x02}},
  {'5', {0x1F, 0x10, 0x1E, 0x01, 0x1E}},
  {'6', {0x06, 0x08, 0x1E, 0x11, 0x0E}},
  {'7', {0x1F, 0x01, 0x02, 0x04, 0x04}},
  {'8', {0x0E, 0x11, 0x0E, 0x11, 0x0E}},
  {'9', {0x0E, 0x11, 0x0F, 0x02, 0x0C}},
  {'-', {0x00, 0x00, 0x1F, 0x00, 0x00}},
  {':', {0x00, 0x04, 0x00, 0x04, 0x00}},
  {'.', {0x00, 0x00, 0x00, 0x00, 0x04}},
};

static const uint8_t *mm_glyph(char c) {
  if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
  for (size_t i = 0; i < sizeof kFont / sizeof *kFont; i++)
    if (kFont[i].ch == c) return kFont[i].rows;
  return kFont[0].rows;
}

static void mm_text(SDL_Renderer *ren, int x, int y, int px, const char *text) {
  for (const char *p = text; *p; p++) {
    const uint8_t *rows = mm_glyph(*p);
    for (int row = 0; row < 5; row++)
      for (int col = 0; col < 5; col++)
        if (rows[row] & (1 << (4 - col))) {
          const SDL_Rect r = {x + col * px, y + row * px, px, px};
          SDL_RenderFillRect(ren, &r);
        }
    x += 6 * px;
  }
}

/* WRAM, as the RAM map has it. */
enum {
  kFundsPlayer = 0x1DA0, kEnergyPlayer = 0x1DA2,
  kFundsEnemy = 0x1DA8, kEnergyEnemy = 0x1DAA,
  kAiBudget = 0x0F00,            /* Ai_AccumulateBuildBudget's five numbers */
  kRecords = 0x8000, kResourceCap = 0x2710,   /* the game's own cap, 10000 */
};

/* ── the build limit, which is not in WRAM ──
 *
 * Placing a structure counts what the island already carries and refuses at
 * 64. Two save states settled that -- one taken with LIMIT OF UNITS on screen
 * held 64 player records, one taken before it held 49 -- and no WRAM word
 * holds either number, so the count is made on the spot and there is nothing
 * to poke. The code is at $00:C236:
 *
 *     JSL $02:E785      ; list this island's records, count in Y
 *     TYA               ; ... and eight more in one case
 *     CMP #$0040        ; 64
 *     BCS refuse
 *
 * That immediate is the whole limit, so the cheat is one byte -- but a byte
 * in the ROM, which a compiled body does not read: it has the immediate built
 * in. Keeping that body out of the AOT tier at runtime was not enough either,
 * and the generated code says why: its caller reaches it as a direct C call,
 *
 *     case 2: _r = bank_00_C1BC_M1X0(cpu); break;
 *
 * which consults no gate, and the chain above it is compiled for four levels.
 * So the routine is excluded where the decision belongs, in recomp/bank00.cfg
 * (`exclude_range C1BC C2C2`): the emitter then routes every call to it
 * through interp_tier_run_call_frame, the interpreter runs it, and the byte
 * decides again. One routine interpreted, entered when the player places
 * something, and the boot WRAM hash unchanged either way. */
/* How far to raise it: 80, and no further.
 *
 * The record array holds 256 for both sides, and the count on its own breaks
 * nothing: save states carrying 81 and 93 live records run, and a doctored
 * one with 123 runs 4000 frames with input. (A derail seen when building
 * past 64 was the runtime's nested deadline yields, fixed upstream --
 * docs/OPEN_BUGS.md.)
 *
 * So the ceiling is not a guess about what the engine survives, it is the
 * number RedMage77's Enhanced hack ships. That hack changes exactly this
 * check -- `CMP #$0040` to `CMP #$0050` -- and adds no guard behind it,
 * because none is needed there: the free-slot search still stops at 256
 * slots and the island lists still hold 256 entries each
 * (docs/ENHANCED.md). 80 is therefore a number the engine is known to be
 * played at; anything above it is not.
 *
 * MM_AOT_LIMIT=<n> can lower it for testing. It cannot raise it. */
enum { kLimitCeiling = 0x50 };

/* Where the unit-limit immediate is.
 *
 * `$00:C237` in the original. The Enhanced hack rewrote 97% of bank `$80`
 * and its check sits at `$00:C78F` instead -- and at the original offset
 * that ROM has an `ADC` opcode, which this cheat was overwriting with $50.
 * Patching an opcode does not raise a limit; it changes what the program
 * does, and play saw exactly that: a scene that ran clean without the mod
 * running away with it.
 *
 * So the site is found rather than written down. The count-and-compare
 * around it is identical in both ROMs and distinctive enough to match on:
 *
 *     98           TYA                 ; the island's record count
 *     AE B8 1D     LDX $1DB8           ; the selected build type
 *     E0 48 00     CPX #$0048          ; the ICBM, which counts as nine
 *     D0 04        BNE +4
 *     18 69 08 00  CLC : ADC #$0008
 *
 * The immediate sits $11 past the start of that run, past the `LDX #addr`
 * of the error message and the `CMP #` opcode -- 0x004237 in the original,
 * 0x004790 in the hack, both confirmed against the disassembly. */
static size_t mm_limit_byte(const uint8_t *rom, long size) {
  static const uint8_t sig[] = { 0x98, 0xAE, 0xB8, 0x1D, 0xE0, 0x48, 0x00,
                                 0xD0, 0x04, 0x18, 0x69, 0x08, 0x00 };
  if (!rom || size < (long)sizeof sig) return (size_t)-1;
  for (long i = 0; i + (long)sizeof sig + 0x11 < size; i++)
    if (memcmp(rom + i, sig, sizeof sig) == 0) return (size_t)i + 0x11;
  return (size_t)-1;
}

static size_t s_limit_byte = (size_t)-1;
static uint8_t s_limit_original = 0x40;
static unsigned s_limit_raised = kLimitCeiling;

static uint8_t *mm_rom_image(void) {
  return g_snes && g_snes->cart ? g_snes->cart->rom : NULL;
}

static void MmApplyBuildLimit(void) {
  uint8_t *rom = mm_rom_image();
  if (!rom || s_limit_byte == (size_t)-1 ||
      s_limit_byte >= (size_t)g_snes->cart->romSize) return;
  const uint8_t want =
      s_cheat.no_limit ? (uint8_t)s_limit_raised : s_limit_original;
  if (rom[s_limit_byte] == want) return;
  rom[s_limit_byte] = want;
  fprintf(stderr, "[cheat] build limit now %u\n", (unsigned)want);
}

static void mm_poke16(unsigned addr, unsigned value) {
  g_ram[addr] = (uint8_t)(value & 0xff);
  g_ram[addr + 1] = (uint8_t)(value >> 8);
}

/* MM_AOT_CHEATS=funds,energy,noattack,win turns the same switches on without
 * the window, which is how they are tested headlessly. */
static void MmCheatsFromEnv(void) {
  { const char *n = getenv("MM_AOT_LIMIT");
    if (n && *n) {
      const long v = strtol(n, NULL, 0);
      if (v <= 0) { /* nothing */ }
      else if (v > kLimitCeiling)
        fprintf(stderr, "[cheat] MM_AOT_LIMIT=%ld ignored, the ceiling is %d\n",
                v, kLimitCeiling);
      else s_limit_raised = (unsigned)v;
    } }
  const char *e = getenv("MM_AOT_CHEATS");
  if (!e) return;
  if (strstr(e, "funds")) s_cheat.funds = 1;
  if (strstr(e, "energy")) s_cheat.energy = 1;
  if (strstr(e, "noattack")) s_cheat.no_attack = 1;
  if (strstr(e, "nolimit")) s_cheat.no_limit = 1;
  if (strstr(e, "win")) s_cheat.win_now = 1;
  if (strstr(e, "restart")) s_cheat.restart_now = 1;
  if (strstr(e, "menu")) s_cheat.open = 1;
}

/* MM_AOT_POKE=1DA0:2710,124A:003C -- WRAM writes applied once, on the first
 * frame, for probing what a variable does before building a cheat on it. */
static void MmPokeFromEnv(void) {
  static int done;
  if (done) return;
  done = 1;
  const char *e = getenv("MM_AOT_POKE");
  while (e && *e) {
    unsigned addr = 0, value = 0;
    if (sscanf(e, "%x:%x", &addr, &value) == 2 && addr + 1 < sizeof g_ram) {
      mm_poke16(addr, value);
      fprintf(stderr, "[poke] $7E:%04X = %u\n", addr, value);
    }
    const char *comma = strchr(e, ',');
    e = comma ? comma + 1 : NULL;
  }
}

/* MM_AOT_WATCH=addr[,addr...]: the 16-bit word at each WRAM address, printed
 * once a frame and only when it changes. Phase 1 had MM_WATCH and this host
 * did not, which left questions like "does any message engine run on this
 * screen" answerable only by a rebuild. $1BF0, the script cursor, settles
 * that one in a line. */
#define MM_WATCH_MAX 8
static void MmWatchAddresses(void) {
  static int n = -1;
  static unsigned addr[MM_WATCH_MAX];
  static unsigned last[MM_WATCH_MAX];
  static int seen[MM_WATCH_MAX];
  extern int snes_frame_counter;
  if (n < 0) {
    n = 0;
    const char *e = getenv("MM_AOT_WATCH");
    while (e && *e && n < MM_WATCH_MAX) {
      unsigned a = 0;
      if (sscanf(e, "%x", &a) == 1 && a + 1 < 0x20000u) addr[n++] = a;
      const char *comma = strchr(e, ',');
      e = comma ? comma + 1 : NULL;
    }
  }
  for (int i = 0; i < n; i++) {
    const unsigned v = (unsigned)(g_ram[addr[i]] | g_ram[addr[i] + 1] << 8);
    if (seen[i] && v == last[i]) continue;
    fprintf(stderr, "[watch] frame %d  $%05X = $%04X\n", snes_frame_counter,
            addr[i], v);
    last[i] = v;
    seen[i] = 1;
  }
}

/* ── how much picture there is, told to the game ───────────────────────────
 *
 * `Camera_StepTowardCursorX` ($00:CE0E) eases the camera toward `cursor_x *
 * 48 - 156` every frame, so the map cursor is pinned at screen x 156 and the
 * world slides under it. 156 is a position in the original 256-pixel view,
 * which is why the cursor never reaches anything the canvas adds: the
 * picture scrolls only within the original view.
 *
 * tools/wide_camera.py patches that single anchor into a band and reads its
 * two edges out of WRAM. This is what puts them there: the room to the right
 * of the original view inside the canvas, and the room to its left. Both zero
 * collapses the band back to the anchor and is the stock game exactly, which
 * is what a host without a canvas, a screen that is not the battlefield, and
 * MM_WIDE_CURSOR=0 all give.
 *
 * The test is the renderer's own `battle` -- the same one that decides to lay
 * the HUD out for a wider canvas -- so the band exists on exactly the screens
 * whose picture was widened for it, and nowhere else. */
enum { kNativeWidth = 256, kWideCursorRight = 0x1BE4,
       kWideCursorLeft = 0x1BE6, kSpriteStream = 0x1BEA };

static void MmPublishPlayfield(void) {
  static int off = -1;
  unsigned right = 0, left = 0;
  if (off < 0) {
    const char *e = getenv("MM_WIDE_CURSOR");
    off = e && *e == '0';
  }
  if (!off && s_ar_on && s_ar.battle && s_ar.view.width > kNativeWidth) {
    const int r = s_ar.view.width - s_ar.view.core_x - kNativeWidth;
    const int l = s_ar.view.core_x;
    if (r > 0) right = (unsigned)r;
    if (l > 0) left = (unsigned)l;
  }
  mm_poke16(kWideCursorRight, right);
  mm_poke16(kWideCursorLeft, left);

  /* And $7E:1BEA, the sprite-stream switch (tools/sprite_stream.py).
   *
   * A sprite the game culls -- one in the widescreen margins -- never reaches
   * the call that uploads its animation frame to VRAM, so the canvas, which
   * reads VRAM, draws a frozen pose. Seen in play: a Metal Marine out there
   * glides instead of walking. The patch gives the routine's tail a second
   * chance at it; this says whether to take it.
   *
   * It has to be a word in WRAM and not the original bytes put back, because
   * Oam_EmitSprite's body is **compiled**, not interpreted. The entry is
   * handed to the interpreter -- which is why the sprite-list hook at
   * $00:9437 works -- but the body is not: a marker instruction written into
   * the ROM image at $00:951B never ran once. Writing bytes back the way
   * Bowman's engine is hooked back up would have changed nothing, silently.
   *
   * Zero is the stock game, and that is what MM_WIDE_SPRITES=0 and a cold
   * WRAM both give. */
  { static int off = -1;
    if (off < 0) {
      const char *e = getenv("MM_WIDE_SPRITES");
      off = e && *e == '0';
    }
    mm_poke16(kSpriteStream, (!off && s_ar_on) ? 1 : 0); }
}

/* Applied after each frame's logic, so the HUD draws what the cheat set. */
enum { kModeBattlefield = 0x07 };   /* dp $80 on the battlefield */

static void MmApplyCheats(void) {
  MmMessageDrive();
  MmPokeFromEnv();
  if (s_cheat.funds) mm_poke16(kFundsPlayer, kResourceCap);
  if (s_cheat.energy) mm_poke16(kEnergyPlayer, kResourceCap);
  MmApplyBuildLimit();
  if (s_cheat.no_attack) {
    /* Take its means, not its code: no funds, no energy, and no accumulated
     * build budget, so Ai_BudgetToUnitCounts has nothing to turn into units.
     * docs/AI_AND_ECONOMY.md -- the resource tick is symmetric, so this is
     * the same lever the game itself works with. */
    mm_poke16(kFundsEnemy, 0);
    mm_poke16(kEnergyEnemy, 0);
    for (unsigned a = kAiBudget; a < kAiBudget + 0x20; a += 2) mm_poke16(a, 0);
  }
  if (s_cheat.restart_now) {
    s_cheat.restart_now = 0;
    /* The reset button, from the menu.
     *
     * RtlReset(1) is the runtime's soft reset -- the machine, the PPU, the
     * APU and the host's own pacing anchors, with SRAM kept, which is what
     * the console's button does. What it does not know about is this host's
     * frame model, so `s_booted` is cleared too: the next frame then takes
     * the boot path, reads the reset vector and starts the ROM over.
     *
     * The window closes with it, because the game behind it is gone. What
     * the player set stays set -- the cheats are the host's, not the
     * guest's, and MmApplyBuildLimit re-patches the loaded ROM image on its
     * own next pass. */
    RtlReset(1);
    /* Nothing in the runner initialises g_cpu -- the same reason this host
     * calls cpu_state_init at startup. Without it the reset vector is
     * entered with the previous game's registers and the guest walks off
     * almost immediately. */
    cpu_state_init(&g_cpu, g_ram);
  MmMessageInstall();
    s_booted = 0;
    s_nmi_pending = 0;
    s_cheat.open = 0;
    fprintf(stderr, "[cheat] restart\n");
    return;
  }

  /* Only from the battlefield, and the request waits until the game is
   * back on it.
   *
   * Seen in play: fired during the fade out of an attack, the game hung --
   * the CPU ended up outside the program with the stack standing still. The
   * animation running at that moment walks the record array, and this
   * clears the whole array, so it was reading records that were no longer
   * there. The game's own victory test runs in the battlefield's dispatcher
   * for the same reason, so waiting for mode $07 is both safe and what the
   * engine does. */
  /* And not while the screen is still fading. Seen in play: the mosaic that
   * carries an attack back to the map was still running, the cheat fired,
   * and the picture stopped -- the mode had already moved on to the victory
   * screen, which then never drew. `$80` is $07 for the whole of that fade,
   * so the mode alone does not say the screen has arrived; the mosaic
   * register does. `$03:AA2F` writes it from X and counts `$8A` down, and
   * the fade is over when it is off again. */
  if (s_cheat.win_now && g_snes && g_snes->ppu &&
      (g_snes->ppu->mosaic & 0x0F) != 0 && (g_snes->ppu->mosaic >> 4) != 0) {
    static int said = 0;
    if (!said) {
      fprintf(stderr, "[cheat] win: waiting for the fade to finish "
                      "(mosaic $%02X)\n", g_snes->ppu->mosaic);
      said = 1;
    }
    return;                              /* still fading: ask again next frame */
  }
  if (s_cheat.win_now && g_ram[0x80] == kModeBattlefield) {
    s_cheat.win_now = 0;
    /* The phase counter has to be even.
     *
     * Phases advance two at a time -- `INC $86` twice -- and the screen
     * dispatcher reads `JMP ($xxxx,X)` with X taken from it, so an odd value
     * loads a pointer straddling two table entries and jumps to an address
     * that is half of one and half of the next.
     *
     * A save state taken at the freeze has `$86 = $0001`. Every victory
     * screen that works has an even one: `$001E` on a stage won by playing,
     * and `$001E` again when this cheat fires from a settled battlefield.
     * Clearing it costs nothing when it is already right -- the working
     * case leaves it at zero here anyway, and the screen drives it up from
     * there. */
    mm_poke16(0x0086, 0);
    /* Win the stage, the way the game wins it.
     *
     * A save state taken at a real victory settled what the test is. The
     * screen dispatcher runs `JSL $00:CD4C` at `$00:88A1`; that routine
     * walks the 256 records, counts the ones of type **$3D** -- the base --
     * with `y < $20` into X and the player's into Y, and `BNE` past the
     * victory when X is not zero. So the test is "the enemy has no base",
     * not "the enemy has no structures", which is why clearing every enemy
     * record and waiting did nothing: the dispatcher only reaches that line
     * on a screen change, and until one came the game played on.
     *
     * What the game then does, and what this repeats: `JSL $03:80D4`
     * clears `$A0`/`$A2`/`$A4` and the whole record array, then `$80 = $10`,
     * `$82 = 0`, and `$84 = $14` for the stage-cleared screen. Should the
     * dispatcher recompute the mode before the screen comes up it reaches
     * the same answer, because by then no record is left to count.
     *
     * The stage counter at `$7E:1D02` advances the same frame in the
     * captured victory, so it is advanced here too. */
    mm_poke16(0x00A0, 0);
    mm_poke16(0x00A2, 0);
    mm_poke16(0x00A4, 0);
    memset(g_ram + kRecords, 0, 256u * 64u);
    if (g_ram[0x1D02] < 2) g_ram[0x1D02] = 2;
    mm_poke16(0x0080, 0x0010);
    mm_poke16(0x0082, 0x0000);
    mm_poke16(0x0084, 0x0014);
  }
}

/* Four kinds of row: a flag to flip, a one-shot to fire, and the two display
 * settings, which have to be acted on where the window is in scope. */
typedef enum { kRowToggle, kRowAction, kRowAspect, kRowHudBlend,
               kRowOutside, kRowFullscreen } MmRowKind;
typedef struct { const char *label; int *flag; MmRowKind kind; } MmCheatRow;
static MmCheatRow s_rows[] = {
  {"MAX WAR FUNDS", &s_cheat.funds, kRowToggle},
  {"MAX ENERGY", &s_cheat.energy, kRowToggle},
  {"NO ENEMY ATTACK", &s_cheat.no_attack, kRowToggle},
  {"MORE UNITS", &s_cheat.no_limit, kRowToggle},
  {"WIN THIS STAGE", &s_cheat.win_now, kRowAction},
  {"RESTART GAME", &s_cheat.restart_now, kRowAction},
  {"ASPECT", NULL, kRowAspect},
  {"HUD BLEND", NULL, kRowHudBlend},
  {"ATTACK VIEW", NULL, kRowOutside},
  {"NATIVE RENDERER", &s_native_view, kRowToggle},
  {"FULLSCREEN", &s_fullscreen, kRowFullscreen},
};

/* What a row shows on its right, or NULL for the ones that only act. */
static const char *mm_row_value(const MmCheatRow *row) {
  switch (row->kind) {
    case kRowAspect: return MmAspectLabel(s_video.aspect);
    /* The panels are drawn as a chequerboard the CRT used to blend away. */
    case kRowHudBlend: return s_video.smooth_hud ? "ON" : "OFF";
    /* What an attack shows beyond the game's own window: nothing, the map
     * blurred hard, blurred softly, or as it is. The battlefield is not
     * this row's business -- its margins are the widescreen itself. */
    case kRowOutside: return MmOutsideLabel(s_video.outside);
    case kRowAction: return NULL;
    default: return *row->flag ? "ON" : "OFF";
  }
}

static void MmDrawCheatMenu(SDL_Renderer *ren, int out_w, int out_h) {
  const int rows = (int)(sizeof s_rows / sizeof *s_rows);
  const int px = out_h / 200 < 2 ? 2 : out_h / 200;
  const int line = 9 * px, pad = 8 * px;
  const int w = 24 * 6 * px + 2 * pad, h = (rows + 4) * line + 2 * pad;
  const int x = (out_w - w) / 2, y = (out_h - h) / 2;
  SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
  SDL_SetRenderDrawColor(ren, 0, 0, 0, 205);
  const SDL_Rect bg = {x, y, w, h};
  SDL_RenderFillRect(ren, &bg);
  SDL_SetRenderDrawColor(ren, 240, 176, 32, 255);
  SDL_RenderDrawRect(ren, &bg);
  int ty = y + pad;
  mm_text(ren, x + pad, ty, px, "CHEATS");
  ty += line * 2;
  for (int i = 0; i < rows; i++) {
    if (i == s_cheat.sel) SDL_SetRenderDrawColor(ren, 240, 176, 32, 255);
    else SDL_SetRenderDrawColor(ren, 255, 255, 255, 255);
    mm_text(ren, x + pad, ty, px, s_rows[i].label);
    const char *value = mm_row_value(&s_rows[i]);
    if (value)
      mm_text(ren, x + w - pad - (int)strlen(value) * 6 * px, ty, px, value);
    ty += line;
  }
  ty += line / 2;
  SDL_SetRenderDrawColor(ren, 170, 170, 170, 255);
  mm_text(ren, x + pad, ty, px, "UP DOWN ENTER F10");
  SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_NONE);
}

Uint64 g_mm_acc_wait;
static int MmPlay(int scale) {
  if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) != 0) {
    fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
    return 1;
  }
  if (!s_win_w || !s_win_h) {
    s_win_w = s_ar_on ? 1280 : s_video_w * scale;
    s_win_h = s_ar_on ? 720 : MM_VIDEO_H * scale;
    /* A 1280x720 window does not fit every desktop: at 150% scaling on a
     * 1707x1067 desktop its right third hung off the screen, which is exactly
     * where the widescreen part is. Shrink the first window to 90% of the
     * usable area, keeping its shape; --window-size still sets it exactly. */
    SDL_Rect usable;
    if (SDL_GetDisplayUsableBounds(0, &usable) == 0 && usable.w > 0 && usable.h > 0) {
      const double fit_w = usable.w * 0.9 / s_win_w, fit_h = usable.h * 0.9 / s_win_h;
      const double k = fit_w < fit_h ? fit_w : fit_h;
      if (k < 1.0) {
        s_win_w = (int)(s_win_w * k);
        s_win_h = (int)(s_win_h * k);
      }
    }
  }
  SDL_Window *win = SDL_CreateWindow("Metal Marines",
      SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, s_win_w, s_win_h,
      SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI |
      (s_fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0));
  SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED);
  SDL_Texture *tex = NULL;
  if (!MmLayout(win, ren, &tex)) {
    fprintf(stderr, "widescreen: cannot build the canvas\n");
    return 1;
  }

  SDL_AudioSpec want = {0}, have = {0};
  want.freq = 32040; want.format = AUDIO_S16SYS; want.channels = 2;
  /* The device buffer is the floor under every other number here: the loop
   * below holds two of them in the queue, and the device holds one more. 256
   * frames is 8 ms, and measured against 512 it halves the total delay --
   * 25 ms rather than 48 -- with no change in gaps or drops.
   * MM_AOT_DEVBUF raises it again if some device cannot keep up. */
  {
    const char *e = getenv("MM_AOT_DEVBUF");
    want.samples = (Uint16)(e ? atoi(e) : 256);
  }
  SDL_AudioDeviceID dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
  if (dev) SDL_PauseAudioDevice(dev, 0);
  else fprintf(stderr, "audio: %s (continuing silent)\n", SDL_GetError());
  if (dev && getenv("MM_AOT_SYNC"))
    printf("[audio] want %d Hz %d ch buf %d | have %d Hz %d ch buf %d size %d\n",
           want.freq, want.channels, want.samples,
           have.freq, have.channels, have.samples, (int)have.size);

  /* MM_AOT_LOAD_STATE in play as well, and MM_AOT_PLAYSTAT=<seconds>: the
   * once-a-second numbers the title shows, to stderr, and quit after that
   * long -- so a scene can be timed in the real loop, window, texture, sound
   * and all, rather than only headless. */
  { const char *e = getenv("MM_AOT_LOAD_STATE");
    if (e && *e)
      fprintf(stderr, "[play] load %s: %s\n", e, RtlLoadSnapshot(e) ? "ok" : "FAILED"); }
  const char *playstat_env = getenv("MM_AOT_PLAYSTAT");
  const double playstat_secs = playstat_env ? atof(playstat_env) : 0.0;
  const double frame_s = 1.0 / 60.0988;
  const Uint64 freq = SDL_GetPerformanceFrequency();
  Uint64 next = SDL_GetPerformanceCounter();
  const Uint64 play_start = next;
  double audio_acc = 0.0;
  /* Pacing. The guest's frame rate and the sound device's sample clock are
   * two different clocks, and the loop can only be driven by one of them.
   *
   * Driven by the wall clock, as this loop first was, the backlog walks:
   * measured here it climbed to the 100 ms ceiling, lost a whole frame of
   * samples to the drop that ceiling implied, and climbed again -- a sawtooth
   * between 46 and 97 ms with a discontinuity at every tooth. That is what is
   * heard as sound and picture being out of step, and trimming the ceiling
   * does not fix it, because the two clocks still run at different speeds.
   *
   * So the device clock drives instead: every frame's samples are queued,
   * none are ever dropped, and the loop waits until the backlog is back under
   * kAudioTargetBytes before running the next frame. The consumer sets the
   * pace, the backlog stays put, and the picture follows the sound. The wall
   * clock remains for a run with no audio device, and for fast-forward, where
   * there is nothing to stay in step with. */
  /* The level the loop waits the backlog down to, which has to hold a whole
   * frame of sound on top of what the device takes at once.
   *
   * It was two device buffers -- 2048 bytes at 256 samples -- and a frame
   * queues 533 samples, 2132 bytes. So the backlog stood above the target
   * after *every* frame, and every frame waited for the device's next pull,
   * which on this machine comes every ~10 ms in 1024 or 2048 bytes. While a
   * frame's work fitted in the first 10 ms that cost nothing; once a wide
   * canvas pushed it past (8.4 ms at 684, 11.8 at 1024) the loop locked to
   * every second pull -- 20 ms a frame, 50 fps -- the game ran slower than
   * real time and the device starved between frames, 20 to 25 times a
   * second. Seen in play as ultra-widescreen making the game slow.
   *
   * One frame plus two buffers: the backlog then swings between two buffers
   * and two buffers plus a frame, the device always finds a pull's worth,
   * and the loop waits only when there genuinely is a backlog. */
  const char *queue_env = getenv("MM_AOT_QUEUE");
  const Uint32 kFrameBytes = (Uint32)(32040.0 / 60.0988 + 1.0) * 4;
  const Uint32 kAudioTargetBytes = queue_env ? (Uint32)atoi(queue_env)
                                             : kFrameBytes + (Uint32)(have.samples * 4 * 2);
  static int16_t audio_buf[2048 * 2];
  int quit = 0;
  /* MM_AOT_SYNC=<seconds>: report the audio backlog once a second and exit.
   * The backlog is what picture and sound being in step comes down to -- a
   * queue that walks off is a clock mismatch, a queue that empties is a
   * starved device. */
  /* MM_AOT_SYNC_PCM=<path>: everything this loop queues, as raw 32040 Hz
   * stereo S16, so a run can be judged on content and not only on latency. */
  const char *sync_pcm_path = getenv("MM_AOT_SYNC_PCM");
  FILE *sync_pcm = sync_pcm_path ? fopen(sync_pcm_path, "wb") : NULL;
  const char *sync_env = getenv("MM_AOT_SYNC");
  const double sync_secs = sync_env ? atof(sync_env) : 0.0;
  const Uint64 sync_start = SDL_GetPerformanceCounter();
  Uint64 sync_next_report = sync_start;
  int sync_empty = 0;
  double sync_tot_sum = 0.0, sync_tot_max = 0.0;
  int sync_tot_n = 0;

  while (!quit) {
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
      if (ev.type == SDL_QUIT) quit = 1;
      if (ev.type == SDL_WINDOWEVENT &&
          ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED)
        MmLayout(win, ren, &tex);
      if (ev.type != SDL_KEYDOWN || ev.key.repeat) continue;
      switch (ev.key.keysym.sym) {
      case SDLK_F10:
        s_cheat.open = !s_cheat.open;
        break;
      case SDLK_UP:
        if (s_cheat.open && --s_cheat.sel < 0)
          s_cheat.sel = (int)(sizeof s_rows / sizeof *s_rows) - 1;
        break;
      case SDLK_DOWN:
        if (s_cheat.open)
          s_cheat.sel = (s_cheat.sel + 1) % (int)(sizeof s_rows / sizeof *s_rows);
        break;
      case SDLK_RETURN:
      case SDLK_SPACE:
        if (s_cheat.open) {
          MmCheatRow *row = &s_rows[s_cheat.sel];
          switch (row->kind) {
            case kRowToggle: *row->flag = !*row->flag; break;
            case kRowAction: *row->flag = 1; break;
            case kRowAspect:
              s_video.aspect = (MmAspect)((s_video.aspect + 1) % MM_ASPECT_COUNT);
              MmVideoSave(&s_video, s_video_config);
              MmLayout(win, ren, &tex);
              break;
            case kRowHudBlend:
              s_video.smooth_hud = !s_video.smooth_hud;
              MmVideoSave(&s_video, s_video_config);
              MmLayout(win, ren, &tex);
              break;
            case kRowOutside:
              s_video.outside =
                  (MmOutside)((s_video.outside + 1) % MM_OUTSIDE_COUNT);
              s_ar.outside = (int)s_video.outside;
              MmVideoSave(&s_video, s_video_config);
              break;
            case kRowFullscreen:
              s_fullscreen = !s_fullscreen;
              SDL_SetWindowFullscreen(
                  win, s_fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
              MmLayout(win, ren, &tex);
              break;
          }
        }
        break;
      case SDLK_ESCAPE:
        if (s_cheat.open) s_cheat.open = 0; else quit = 1;
        break;
      case SDLK_F11:      /* fullscreen */
        s_fullscreen = !s_fullscreen;
        SDL_SetWindowFullscreen(win, s_fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
        MmLayout(win, ren, &tex);
        break;
      case SDLK_F6:       /* beyond the map: blurred continuation or black */
      case SDLK_F7:       /* next aspect: Fit, Height, Width, 4:3 ... 32:9 */
      case SDLK_F9:       /* variable widescreen on/off */
        if (ev.key.keysym.sym == SDLK_F6)
          s_video.blur = !s_video.blur;
        else if (ev.key.keysym.sym == SDLK_F7)
          s_video.aspect = (MmAspect)((s_video.aspect + 1) % MM_ASPECT_COUNT);
        else
          s_video.enabled = !s_video.enabled;
        MmVideoSave(&s_video, s_video_config);
        MmLayout(win, ren, &tex);
        break;
      default:
        /* Save states, Phase 1's keys: digit loads, Shift+digit saves. */
        if (ev.key.keysym.sym >= SDLK_0 && ev.key.keysym.sym <= SDLK_9) {
          char path[64];
          const int digit = ev.key.keysym.sym - SDLK_0;
          MmStatePath(digit, path, sizeof path);
          if (ev.key.keysym.mod & KMOD_SHIFT) {
            fprintf(stderr, "[state] %s slot %d -> %s\n",
                    RtlSaveSnapshot(path) ? "saved" : "FAILED to save", digit, path);
          } else if (RtlLoadSnapshot(path)) {
            fprintf(stderr, "[state] loaded slot %d <- %s\n", digit, path);
            if (dev) SDL_ClearQueuedAudio(dev);
          } else {
            fprintf(stderr, "[state] slot %d is empty (%s)\n", digit, path);
          }
        }
        break;
      }
    }
    const Uint8 *keys = SDL_GetKeyboardState(NULL);
    /* Hold Tab to run several guest frames per displayed one. */
    const int steps = keys[SDL_SCANCODE_TAB] ? 4 : 1;
    const uint32_t pad = MmReadPad(keys);
    const Uint64 t_frame0 = SDL_GetPerformanceCounter();
    for (int i = 0; i < steps; i++) RtlRunFrame(pad);
    const Uint64 t_frame1 = SDL_GetPerformanceCounter();

    if (dev && steps == 1) {
      audio_acc += 32040.0 / 60.0988;
      /* Drain the runtime's own ring down to kRingTargetNatives.
       *
       * `common_rtl.c` holds a cushion of RTL_AUDIO_TARGET_NATIVES (2136, or
       * 67 ms) inside the DSP ring, and its servo only trims consumption by
       * +/-0.5%, so an overshoot takes tens of seconds to come back. Measured
       * in play, the ring sat at 140-160 ms on top of this loop's own 20-30 ms
       * backlog: about 175 ms of sound arriving after its picture, constant
       * from the start. That cushion is sized for a host paced by a wall clock
       * that can stall; this loop is paced by the device itself and does not
       * need it.
       *
       * So ask for a few samples more than a frame's worth while the ring is
       * over target. The extra output lands in the queue, the queue makes the
       * wait below longer, the guest runs a shade slower, and the ring drains.
       * The clamp keeps that shade under 4%, and the target stays well above
       * one request so the runtime's starvation fade never arms. */
      {
        const uint32_t ring = dsp_available(g_snes->apu->dsp);
        /* MM_AOT_RING=<natives> overrides the target; 0 turns the drain off
         * and leaves the runtime's own 2136-sample cushion in place. */
        const char *ring_env = getenv("MM_AOT_RING");
        const double kRingTargetNatives = ring_env ? atof(ring_env) : 1200.0;
        double trim = kRingTargetNatives <= 0.0 ? 0.0 :
                      ((double)ring - kRingTargetNatives) * 0.05;
        if (trim > 20.0) trim = 20.0;
        if (trim < -10.0) trim = -10.0;
        audio_acc += trim;
      }
      int n = (int)audio_acc;
      if (n < 0) n = 0;
      audio_acc -= n;
      if (SDL_GetQueuedAudioSize(dev) == 0) sync_empty++;
      while (n > 0) {
        int chunk = n > 2048 ? 2048 : n;
        RtlRenderAudio(audio_buf, chunk, 2);
        if (sync_pcm) fwrite(audio_buf, 4, (size_t)chunk, sync_pcm);
        SDL_QueueAudio(dev, audio_buf, (Uint32)(chunk * 2 * sizeof(int16_t)));
        n -= chunk;
      }
    }

    SDL_Texture *shown = tex;
    if (s_ar_on && s_hd_this_frame && s_tex_hd) {
      SDL_UpdateTexture(s_tex_hd, NULL, s_ar.hd_pixels, s_ar.view.width * s_ar.hd_k * 4);
      shown = s_tex_hd;
    } else if (s_ar_on) {
      SDL_UpdateTexture(tex, NULL, s_ar.pixels, s_ar.view.width * 4);
    } else {
      SDL_UpdateTexture(tex, NULL, s_pixels, s_video_w * 4);
    }
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
    SDL_RenderClear(ren);
    const SDL_Rect dst = {s_dest.x, s_dest.y, s_dest.w, s_dest.h};
    SDL_RenderCopy(ren, shown, NULL, &dst);
    if (s_cheat.open) {
      int out_w = 0, out_h = 0;
      SDL_GetRendererOutputSize(ren, &out_w, &out_h);
      MmDrawCheatMenu(ren, out_w, out_h);
    }
    SDL_RenderPresent(ren);
    { /* Once a second, in the title: how many frames went out, and where the
       * time in each of them went. */
      static Uint64 win_start = 0, acc_frame = 0, acc_show = 0;
      static int win_frames = 0;
      extern Uint64 g_mm_acc_wait;
      const Uint64 now = SDL_GetPerformanceCounter();
      acc_frame += t_frame1 - t_frame0;
      acc_show += now - t_frame1;
      win_frames++;
      if (!win_start) win_start = now;
      if (now - win_start >= freq) {
        const double secs = (double)(now - win_start) / (double)freq;
        char title[224];
        snprintf(title, sizeof title, "%s -- %.0f fps (frame %.1f, show %.1f, wait %.1f ms)",
                 s_title_base, win_frames / secs,
                 1000.0 * (double)acc_frame / (double)freq / win_frames,
                 1000.0 * (double)acc_show / (double)freq / win_frames,
                 1000.0 * (double)g_mm_acc_wait / (double)freq / win_frames);
        g_mm_acc_wait = 0;
        SDL_SetWindowTitle(win, title);
        if (playstat_secs > 0.0) {
          fprintf(stderr, "[playstat] %s\n", title);
          if ((double)(now - play_start) / (double)freq >= playstat_secs) quit = 1;
        }
        win_start = now; acc_frame = acc_show = 0; win_frames = 0;
      }
    }

    if (dev && steps == 1) {
      /* Wait the backlog down, but never longer than a few frames: if the
       * device stalls, the game keeps running rather than freezing with it. */
      int guard = 0;
      const Uint64 w0 = SDL_GetPerformanceCounter();
      static int pullinfo = -1;
      if (pullinfo < 0) pullinfo = getenv("MM_AOT_PULLINFO") != NULL;
      Uint32 qprev = SDL_GetQueuedAudioSize(dev);
      while (SDL_GetQueuedAudioSize(dev) > kAudioTargetBytes && guard++ < 50) {
        SDL_Delay(1);
        if (pullinfo) {
          const Uint32 q = SDL_GetQueuedAudioSize(dev);
          if (q < qprev) fprintf(stderr, "[pull] %u bytes at %.2f ms\n", qprev - q,
                                 1000.0 * (double)(SDL_GetPerformanceCounter() - play_start) / (double)freq);
          qprev = q;
        }
      }
      next = SDL_GetPerformanceCounter();
      g_mm_acc_wait += next - w0;
    } else {
      next += (Uint64)(frame_s * (double)freq);
      Uint64 now = SDL_GetPerformanceCounter();
      if (now < next) SDL_Delay((Uint32)((next - now) * 1000 / freq));
      else next = now;   /* fell behind: resynchronise instead of racing */
    }

    if (sync_secs > 0.0) {
      Uint64 t = SDL_GetPerformanceCounter();
      {
        double ms = (SDL_GetQueuedAudioSize(dev) / 4.0 +
                     dsp_available(g_snes->apu->dsp)) * 1000.0 / 32040.0;
        sync_tot_sum += ms; sync_tot_n++;
        if (ms > sync_tot_max) sync_tot_max = ms;
      }
      if (t >= sync_next_report) {
        double el = (double)(t - sync_start) / (double)freq;
        Uint32 q = dev ? SDL_GetQueuedAudioSize(dev) : 0;
        uint32_t ring = g_snes ? dsp_available(g_snes->apu->dsp) : 0;
        printf("[sync] t=%5.1fs backlog=%6u bytes (%5.1f ms) ring=%5u (%5.1f ms) "
               "total=%5.1f ms target=%u empty=%d\n",
               el, q, q / 4.0 * 1000.0 / 32040.0,
               ring, ring * 1000.0 / 32040.0,
               (q / 4.0 + ring) * 1000.0 / 32040.0, kAudioTargetBytes, sync_empty);
        fflush(stdout);
        sync_next_report = t + freq;
        if (el >= sync_secs) quit = 1;
      }
    }
  }

  if (sync_pcm) fclose(sync_pcm);
  if (sync_secs > 0.0) {
    AudioTraceStats st;
    audio_trace_get_stats(&st);
    printf("[sync] delay avg %.1f ms, max %.1f ms over %d frames\n",
           sync_tot_n ? sync_tot_sum / sync_tot_n : 0.0, sync_tot_max, sync_tot_n);
    printf("[sync] underflows=%llu priming=%llu missing_frames=%llu "
           "dropped_audible=%llu\n",
           (unsigned long long)st.output_underflows,
           (unsigned long long)st.output_priming,
           (unsigned long long)st.output_missing_frames,
           (unsigned long long)st.dropped_audible);
  }
  if (dev) SDL_CloseAudioDevice(dev);
  SDL_DestroyTexture(tex);
  SDL_DestroyRenderer(ren);
  SDL_DestroyWindow(win);
  SDL_Quit();
  return 0;
}

int main(int argc, char **argv) {
  const char *rom_path = argc > 1 ? argv[1] : "metalmarines.sfc";
  const int play = argc > 2 && strcmp(argv[2], "--play") == 0;
  int frames = (argc > 2 && !play) ? atoi(argv[2]) : 600;
  const char *dump_dir = argc > 3 ? argv[3] : NULL;

  /* Variable widescreen: mm-video.ini, then the command line for this launch.
   * In play mode it is on unless switched off; headless runs keep the native
   * picture unless MM_AR_WIDTH asks for a canvas, so every existing
   * measurement is untouched. An explicit MM_WIDESCREEN selects the classic
   * PPU-widened path instead. */
  MmVideoLoad(&s_video, s_video_config);
  for (int i = 3; i < argc; i++) {
    MmAspect a;
    if (!strcmp(argv[i], "--aspect") && i + 1 < argc && MmParseAspect(argv[i + 1], &a)) {
      s_video.aspect = a; s_video.enabled = true; i++;
    } else if (!strcmp(argv[i], "--widescreen")) s_video.enabled = true;
    else if (!strcmp(argv[i], "--no-widescreen")) s_video.enabled = false;
    else if (!strcmp(argv[i], "--blur")) s_video.blur = true;
    else if (!strcmp(argv[i], "--no-blur")) s_video.blur = false;
    else if (!strcmp(argv[i], "--fullscreen")) s_fullscreen = 1;
    else if (!strcmp(argv[i], "--window-size") && i + 1 < argc)
      sscanf(argv[++i], "%dx%d", &s_win_w, &s_win_h);
  }

  /* The pre-boot launcher, and only in play mode: it is what picks the ROM,
   * so it runs before the file is read. A build without the recomp-ui
   * checkout, a host without OpenGL 3.3, and a player who has ticked "skip"
   * all start the game with what is already on disk -- as does every headless
   * run, which is why no measurement changes. */
  MmLauncherLoad(&s_launcher, kMmLauncherPath);
  if (play && !s_launcher.skip_launcher && !getenv("MM_AOT_NO_LAUNCHER")) {
    if (!s_launcher.rom[0])
      snprintf(s_launcher.rom, sizeof s_launcher.rom, "%s", rom_path);
    const int go = MmLauncherRun(&s_launcher, kMmLauncherPath, &s_video,
                                 s_video_config);
    if (go == 0) return 0;                       /* the player closed it */
    if (go > 0) {
      rom_path = s_launcher.rom;
      if (s_launcher.fullscreen) s_fullscreen = 1;
    }
  }

  long rom_size = 0;
  uint8_t *rom = read_file(rom_path, &rom_size);
  if (!rom) { fprintf(stderr, "cannot read %s\n", rom_path); return 2; }

  MmReadVectors(rom, rom_size);
  { const char *e = getenv("MM_AOT_ROM_TOUCH");
    if (e && *e) {
      s_rom_touch_size = (uint32_t)rom_size;
      s_rom_touch = (uint8_t *)calloc((s_rom_touch_size + 7) / 8, 1);
      s_rom_touch_path = e;
      if (s_rom_touch) dma_set_vram_notify_hook(mm_rom_touch_dma);
    } }
  MmMessageInstall();
  MmMessageRestoreBowman(rom, rom_size);
  MmCheatsFromEnv();
  const int trace = getenv("MM_AOT_TRACE") != NULL;
  s_trace = trace;
  if (s_nmi_pc24 != MM_NMI_PC24 || s_reset_pc24 != MM_RESET_PC24)
    fprintf(stderr, "[aot] vectors from this ROM: reset $%04X nmi $%04X\n",
            (unsigned)s_reset_pc24, (unsigned)s_nmi_pc24);
  RtlRegisterGame(&kMmGameInfo);
  if (trace) fprintf(stderr, "[aot] registered\n");
  if (!SnesInit(rom, (int)rom_size)) { fprintf(stderr, "SnesInit failed\n"); return 2; }
  /* Nothing in the runner initialises g_cpu -- SnesInit's native-mode switch
   * touches the *device* CPU (g_snes_cpu), not the CpuState the bridge runs
   * on. Left zeroed, g_cpu.ram is NULL and the first guest memory access
   * faults, which is how this was found. cpu_state_init gives the real
   * power-on state: emulation mode, P=$34, S=$01FF -- what the RESET handler
   * at $00:8032 expects before its own CLC / XCE. */
  cpu_state_init(&g_cpu, g_ram);
  MmMessageInstall();
  MmObjectsInstall();
  MmLleProfInstall();
  MmIdleWaitInstall(rom, rom_size);
  {
    const uint8_t *image = mm_rom_image();
    s_limit_byte = mm_limit_byte(rom, rom_size);
    if (image && s_limit_byte != (size_t)-1 &&
        s_limit_byte < (size_t)g_snes->cart->romSize)
      s_limit_original = image[s_limit_byte];
  }
  /* The per-layer widescreen policy exists only on the new renderer, which is
   * why this host asks for it. PpuSetExtraSpace has to follow PpuBeginDrawing,
   * and the pitch handed to PpuBeginDrawing has to be the widened one. */
  const char *classic = getenv("MM_WIDESCREEN");
  const char *ar_width = getenv("MM_AR_WIDTH");
  MmRendererInit(&s_ar);
  s_ar.rom = rom;
  s_ar.rom_size = (size_t)rom_size;
  /* Replacement shapes (docs/RENDERER.md, "Replacing a shape"): the folder
   * MM_SHAPES names, or `shapes` beside the ROM when there is one. Without
   * either, nothing is looked for. */
  { const char *e = getenv("MM_SHAPES");
    char dir[512];
    if (e && *e) {
      snprintf(dir, sizeof dir, "%s", e);
    } else {
      const char *slash = strrchr(rom_path, '/'), *bslash = strrchr(rom_path, '\\');
      const char *sep = !slash ? bslash : !bslash || slash > bslash ? slash : bslash;
      snprintf(dir, sizeof dir, "%.*sshapes", sep ? (int)(sep - rom_path + 1) : 0, rom_path);
    }
    struct stat st;
    if (stat(dir, &st) == 0 && (st.st_mode & S_IFDIR)) {
      snprintf(s_ar.shape_dir, sizeof s_ar.shape_dir, "%s", dir);
      fprintf(stderr, "[shapes] replacements from %s\n", dir);
      /* Files at a multiple of the original size make the picture that
       * many times finer (docs/RENDERER.md, "Shapes above the original
       * resolution"). */
      s_ar.hd_k = MmIsoHdScale(dir);
      if (s_ar.hd_k > 1)
        fprintf(stderr, "[shapes] the picture at %dx the canvas\n", s_ar.hd_k);
    } }
  /* MM_AR_ORACLE=1|2|3|4, as in Phase 1: draw only BG1+BG2 (or only BG3, or
   * only sprites) and count how many pixels the reconstruction reproduces;
   * 4 checks the terrain drawn from whole shape graphics (mm_iso.c). 5 and 6
   * draw the whole view natively (mm_native.c) against every layer: 5 with
   * the terrain from the shapes, 6 from the tilemaps. */
  { const char *e = getenv("MM_AR_ORACLE");
    if (e && *e >= '1' && *e <= '6') {
      s_ar.oracle_mode = *e - '0';
      g_snes_ppu_dbg_layer_mask = (*e == '1' || *e == '4') ? 0x03
                                : *e == '2' ? 0x04 : *e == '3' ? 0x10 : 0xff;
    } }
  if (classic && *classic) {
    int px = atoi(classic);
    if (px < 0) px = 0;
    if (px > MM_WS_MAX) px = MM_WS_MAX;
    s_ws_extra = px;
    s_video_w = 256 + px * 2;
  } else if (play) {
    /* The scheduler's AOT bounce is on here, as everywhere else.
     *
     * It was switched off in play for a while: building a third ICBM killed
     * the game, and the placement ran correctly with the bounce off. The
     * cause is fixed now, in patches/0003 -- a deadline yield deep in a call
     * chain had its resume PC overwritten by an outer level, so the PC and
     * the guest stack stopped describing the same machine (docs/OPEN_BUGS.md).
     *
     * MM_AOT_BOUNCE=0 still turns it off, which is how that fix is checked
     * against the interpreter. */
    { const char *e = getenv("MM_AOT_BOUNCE");
      if (e && e[0] == '0') {
        interp_bridge_set_scheduler_aot_policy(0);
        fprintf(stderr, "[aot] scheduler bounce OFF (MM_AOT_BOUNCE=0)\n");
      }
    }
    /* Always through the canvas in play mode, so F9 can switch the variable
     * widescreen on and off live; switched off, the canvas is just 256x224.
     * Lost once while this branch was being rewritten, which took the
     * widescreen and the HUD blend with it -- both live on the canvas. */
    s_ar_on = 1;                      /* canvas sized by MmLayout */
  } else if (ar_width && *ar_width) {
    /* MM_AR_HEIGHT goes with it, so a portrait canvas -- the one the
     * vertical HUD layout is for -- can be rendered headless and looked at. */
    const char *ar_height = getenv("MM_AR_HEIGHT");
    MmViewport v = {atoi(ar_width),
                    ar_height && *ar_height ? atoi(ar_height) : MM_VIDEO_H,
                    0, 0, 7.0 / 6.0};
    if (v.height < MM_VIDEO_H) v.height = MM_VIDEO_H;
    { static int force2 = -1;
      if (force2 < 0) { const char *e = getenv("MM_AR_BLUR"); force2 = e && *e == '0' ? 0 : -2; }
      s_ar.blur = force2 == 0 ? false : s_video.blur; }
    s_ar.smooth_hud = s_video.smooth_hud;
    /* MM_AR_OUTSIDE=0..3 picks it for one headless run, so the four looks
     * can be rendered and compared without touching the saved setting. */
    s_ar.outside = (int)s_video.outside;
    { const char *e = getenv("MM_AR_OUTSIDE");
      if (e && *e >= '0' && *e <= '3') s_ar.outside = *e - '0'; }
    /* MM_AR_ISOLOAD=<path>: start with an island already remembered. */
    { const char *e = getenv("MM_AR_ISOLOAD");
      FILE *i = e && *e ? fopen(e, "rb") : NULL;
      if (i) {
        const size_t n = fread(s_ar.iso_full, 1, sizeof s_ar.iso_full, i);
        fclose(i);
        fprintf(stderr, "[iso] loaded %zu bytes of remembered island\n", n);
      } }
    if (v.width < 256) v.width = 256;
    s_ar_on = MmRendererResize(&s_ar, v);
  }
  PpuBeginDrawing(g_ppu, s_pixels, (size_t)s_video_w * 4,
                  kPpuRenderFlags_NewRenderer);
  if (s_ws_extra) {
    MmWsInit(g_ppu, s_ws_extra);
    fprintf(stderr, "widescreen: %d px per side -> %dx%d\n",
            s_ws_extra, s_video_w, MM_VIDEO_H);
  }
  const char *ppm_dir = getenv("MM_AOT_PPM_DIR");
  const int ppm_every = getenv("MM_AOT_PPM_EVERY") ? atoi(getenv("MM_AOT_PPM_EVERY")) : 60;
  /* WRAM is 128 KB a frame, so a long run wants the same spacing the pictures
   * have rather than every frame of it. */
  const int wram_every = getenv("MM_AOT_WRAM_EVERY")
                             ? atoi(getenv("MM_AOT_WRAM_EVERY")) : 1;
  if (getenv("MM_AOT_PROBE")) {
    extern const unsigned g_dispatch_table_count;
    fprintf(stderr, "[aot] g_dispatch_table_count=%u\n", g_dispatch_table_count);
    static const struct { uint32_t pc; int m, x; const char *n; } probes[] = {
      { 0x0081D5, 1, 1, "Nmi_Handler" }, { 0x009C55, 0, 0, "Options_HighlightRow" },
      { 0x00DBE2, 0, 0, "SceneChain_Run" }, { 0x008665, 1, 0, "ScreenMode_Dispatch" },
    };
    for (size_t i = 0; i < sizeof probes / sizeof probes[0]; i++) {
      g_cpu.m_flag = (uint8)probes[i].m; g_cpu.x_flag = (uint8)probes[i].x;
      fprintf(stderr, "[aot]   has_entry($%06X m%dx%d %s) = %d\n",
              (unsigned)probes[i].pc, probes[i].m, probes[i].x, probes[i].n,
              cpu_dispatch_has_entry(&g_cpu, probes[i].pc));
    }
    cpu_state_init(&g_cpu, g_ram);
  MmMessageInstall();
  }
  if (trace) fprintf(stderr, "[aot] SnesInit ok, PB=%02X S=%04X E=%d\n",
                     g_cpu.PB, g_cpu.S, g_cpu.emulation);
  if (play) {
    const char *sc = getenv("MM_AOT_SCALE");
    return MmPlay(sc                            ? atoi(sc)
                  : s_launcher.window_scale > 0 ? s_launcher.window_scale
                                                : 3);
  }

  /* MM_AOT_INPUT="start:duration:mask,...": the same scripted-press format as
   * Phase 1's --input, with the mask in the same serial bit order, so a
   * sequence that reaches a screen there reaches it here too. */
  struct { int start, dur; uint32_t mask; } script[512];
  int nscript = 0;
  if (getenv("MM_AOT_INPUT")) {
    char buf[16384];
    snprintf(buf, sizeof buf, "%s", getenv("MM_AOT_INPUT"));
    for (char *t = strtok(buf, ","); t && nscript < 512; t = strtok(NULL, ",")) {
      unsigned m = 0;
      if (sscanf(t, "%d:%d:%x", &script[nscript].start, &script[nscript].dur, &m) == 3)
        script[nscript++].mask = m;
    }
  }

  uint32_t last = 0;
  int changes = 0;
  /* MM_AOT_LOAD_STATE=<path>: start from a save state instead of a cold boot;
   * frame numbers (MM_AOT_INPUT, dumps) then count from the load.
   * MM_AOT_SAVE_AT=<frame>:<path>: write one after that frame. */
  { const char *e = getenv("MM_AOT_LOAD_STATE");
    if (e && *e) {
      if (!RtlLoadSnapshot(e)) { fprintf(stderr, "cannot load state %s\n", e); return 2; }
      fprintf(stderr, "loaded state %s, resume $%06X\n", e, (unsigned)s_resume_pc24);
      /* The registers a derailed state carries. The stack pointer is the
       * one that matters: without it there is no telling which frames on
       * the stack page are the live call chain and which are older ones
       * the pointer has already moved back past (docs/OPEN_BUGS.md). */
      fprintf(stderr, "  S=$%04X D=$%04X DB=$%02X A=$%04X X=$%04X Y=$%04X\n",
              (unsigned)g_cpu.S, (unsigned)g_cpu.D, (unsigned)g_cpu.DB,
              (unsigned)g_cpu.A, (unsigned)g_cpu.X, (unsigned)g_cpu.Y);
    } }
  int save_at = -1;
  char save_path[512] = "";
  { const char *e = getenv("MM_AOT_SAVE_AT");
    if (e && *e) sscanf(e, "%d:%511s", &save_at, save_path); }
  MmSamplerStart();
  for (int f = 0; f < frames; f++) {
    if (trace) fprintf(stderr, "[aot] frame %d from $%06X\n", f, (unsigned)s_resume_pc24);
    uint32_t pad = 0;
    for (int i = 0; i < nscript; i++)
      if (f >= script[i].start && f < script[i].start + script[i].dur) pad |= script[i].mask;
    /* MM_AOT_FRAMETIME=1: what each frame cost, emulation and canvas
     * together, and at the end the average, the slow tail and the slowest
     * frames with the mode they ran in. An average hides the frames a
     * player feels as a stutter. */
    static int s_ft = -1;
    if (s_ft < 0) s_ft = getenv("MM_AOT_FRAMETIME") != NULL;
    const uint64_t ft0 = s_ft ? SDL_GetPerformanceCounter() : 0;
    RtlRunFrame(pad);
    if (s_ft) MmFrameTimeAdd(f, SDL_GetPerformanceCounter() - ft0,
                             SDL_GetPerformanceFrequency(), g_ram[0x80]);
    /* MM_AOT_TRACE_STACK=1: the stack pointer after every frame. A healthy
     * one sits in page 1; the failure in docs/OPEN_BUGS.md is it walking
     * below $0100 into the direct page, and this is what says which frame
     * that happens in. */
    if (getenv("MM_AOT_TRACE_STACK"))
      fprintf(stderr, "[stack] frame %d S=$%04X pc=$%06X%s\n", f,
              (unsigned)g_cpu.S, (unsigned)s_resume_pc24,
              g_cpu.S < 0x0100 || g_cpu.S > 0x01FF ? "  <-- OFF PAGE 1" : "");
    if (f == save_at)
      fprintf(stderr, "saved state after frame %d -> %s: %s\n", f, save_path,
              RtlSaveSnapshot(save_path) ? "ok" : "FAILED");
    if (getenv("MM_AOT_MODES")) {
      static uint32_t s_mode = 0xFFFFFFFFu;
      uint32_t m = (uint32_t)(g_ram[0x80] | g_ram[0x81] << 8) << 16 |
                   (uint32_t)(g_ram[0x82] | g_ram[0x83] << 8);
      if (m != s_mode) {
        fprintf(stderr, "[mode] frame %d  $80=%u $82=%u\n", f, m >> 16, m & 0xFFFF);
        s_mode = m;
      }
    }
    uint32_t h = fnv1a(g_ram, sizeof(g_ram));
    if (h != last) changes++;
    last = h;
    /* MM_AOT_FRAME_HASH=1: WRAM's hash after every frame. Comparing the two
     * runs of SNESRECOMP_LLE_BOUNCE brackets where compiled and interpreted
     * execution part company, which the runtime's own contract says must
     * never happen (docs/UPSTREAM_REPORTS.md). */
    /* MM_AOT_DERAIL_DUMP=1: the moment the guest leaves the program, print
     * the runtime's recent-event ring. A PC below $8000 in a program bank,
     * or in a bank this 1.5 MB ROM does not have, is off the rails, and the
     * ring's stack ops say which push or pull put it there. */
    if (getenv("MM_AOT_DERAIL_DUMP")) {
      static int fired;
      const unsigned pc = (unsigned)s_resume_pc24;
      const unsigned bank = (pc >> 16) & 0x7f, off = pc & 0xffff;
      if (!fired && (bank > 0x2f || off < 0x8000)) {
        fired = 1;
        fprintf(stderr, "[derail] frame %d pc=$%06X S=$%04X\n", f, pc, (unsigned)g_cpu.S);
        cpu_trace_dump_recent("derail", 220);
      }
    }
    if (getenv("MM_AOT_FRAME_HASH"))
      fprintf(stderr, "[hash] %d %08X pc=$%06X S=$%04X\n", f, h,
              (unsigned)s_resume_pc24, (unsigned)g_cpu.S);
    if (ppm_dir && ppm_every > 0 && (f % ppm_every) == 0) {
      char path[512];
      snprintf(path, sizeof path, "%s/frame_%010d.ppm", ppm_dir, f);
      write_ppm(path);
    }
    if (dump_dir && wram_every > 0 && (f % wram_every) == 0) {
      char path[512];
      snprintf(path, sizeof path, "%s/wram_%010d.bin", dump_dir, f);
      FILE *o = fopen(path, "wb");
      if (o) { fwrite(g_ram, 1, sizeof(g_ram), o); fclose(o); }
    }
  }

  if (getenv("MM_AOT_APU")) {
    AudioTraceStats st;
    audio_trace_get_stats(&st);
    fprintf(stderr, "[apu] cpu_port_writes=%llu lost_commands(overwrites)=%llu %llu %llu %llu\n",
            (unsigned long long)st.cpu_port_writes,
            (unsigned long long)st.cpu_port_overwrites[0], (unsigned long long)st.cpu_port_overwrites[1],
            (unsigned long long)st.cpu_port_overwrites[2], (unsigned long long)st.cpu_port_overwrites[3]);
    Apu *apu = g_snes->apu;
    fprintf(stderr, "[apu] spc_pc=$%04X portClock=%llu cpu_master=%llu "
            "in=%02X %02X %02X %02X out=%02X %02X %02X %02X romReadable=%d\n",
            apu->spc->pc, (unsigned long long)apu->portClock,
            (unsigned long long)g_cpu.master_cycles,
            apu->inPorts[0], apu->inPorts[1], apu->inPorts[2], apu->inPorts[3],
            apu->outPorts[0], apu->outPorts[1], apu->outPorts[2], apu->outPorts[3],
            apu->romReadable);
  }
  MmSamplerReport();
  MmMessageReport();
  MmFrameTimeReport();
  printf("aot-host: frames=%d wram_changes=%d nmis=%llu quiescent_fail=%llu "
         "final_resume=$%06X last_wram=%08X\n",
         frames, changes, (unsigned long long)s_nmis_delivered,
         (unsigned long long)s_quiescent_fail, (unsigned)s_resume_pc24,
         (unsigned)last);
  printf("aot-host: picture lines drawn natively %llu, by the PPU %llu\n",
         (unsigned long long)s_lines_native, (unsigned long long)s_lines_ppu);
  if (s_hd_frames)
    printf("aot-host: %dx picture in %llu frames, %.1f canvas pixels a frame drawn finer\n",
           s_ar.hd_k, (unsigned long long)s_hd_frames,
           (double)s_hd_pixels / (double)s_hd_frames);
  mm_rom_touch_report();
  /* MM_AR_ISOSAVE=<path>: the island the canvas remembers, at exit. With
   * MM_AR_ISOLOAD it is how the memory is checked end to end -- save it on
   * the battlefield, load it into an attack, and see whether what the attack
   * left out of its buffer comes back. A save state cannot show that on its
   * own: it starts mid-attack, with nothing remembered yet. */
  { const char *e = getenv("MM_AR_ISOSAVE");
    FILE *o = e && *e ? fopen(e, "wb") : NULL;
    if (o) { fwrite(s_ar.iso_full, 1, sizeof s_ar.iso_full, o); fclose(o); } }
  /* MM_AOT_PPU_DUMP=<path>: VRAM (64 KB) then CGRAM (512 bytes) at exit. */
  { const char *e = getenv("MM_AOT_PPU_DUMP");
    FILE *o = e && *e ? fopen(e, "wb") : NULL;
    if (o) {
      fwrite(g_ppu->vram, 1, sizeof g_ppu->vram, o);
      fwrite(g_ppu->cgram, 1, sizeof g_ppu->cgram, o);
      fclose(o);
    } }
  if (getenv("MM_AR_UPLOAD_COUNT"))
    printf("[uploads] $00:9542 ran %lu time(s)\n",
           MmObjectsUploadCount());
  /* MM_AOT_LLESTAT: how often the run fell back from compiled code to the
   * interpreter at a dispatch site. Whether converting the rest of LLE to AOT
   * is worth it starts with whether LLE runs at all. */
  if (getenv("MM_AOT_LLESTAT")) {
    extern long interp_tier_hit_count(void);
    printf("[lle] %ld dispatch fallback(s) to the interpreter\n",
           interp_tier_hit_count());
  }
  MmLleProfReport();
  if (s_ar.oracle_mode)
    printf("[ar-oracle] %llu of %llu terrain-screen pixels match (%.4f%%)\n",
           (unsigned long long)s_ar.oracle_matches, (unsigned long long)s_ar.oracle_pixels,
           s_ar.oracle_pixels ? 100.0 * s_ar.oracle_matches / s_ar.oracle_pixels : 0.0);
  if (s_ar.oracle_m7_pixels)
    printf("[ar-oracle] ... of them on Mode 7 lines: %llu of %llu\n",
           (unsigned long long)s_ar.oracle_m7_matches, (unsigned long long)s_ar.oracle_m7_pixels);
  return 0;
}
