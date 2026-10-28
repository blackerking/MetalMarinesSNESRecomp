/* main.c -- MetalMarinesSNESRecomp desktop host.
 *
 * Phase-1 bring-up: drives the ROM entirely through the shared runner's
 * standalone 65816 interpreter (interp816) over the real device models
 * (snes.c/ppu.c/apu.c/dma.c/cart.c), exactly the "LLE-first" correctness
 * baseline snesrecomp/docs/LLE_FIRST_ANALYSIS.md describes as authoritative
 * for every game before any AOT bank is layered on top -- the same milestone
 * SimCitySNESRecomp reached first on this framework, and this file follows
 * its shape closely. No Metal-Marines-specific addresses or scheduler
 * knowledge are required for this milestone: the host runs a fixed number of
 * accurate H/V master-clock ticks per video frame and pauses, the same
 * frame-boundary technique snesrecomp's own game-neutral reference driver
 * (snesrecomp/cosim/ref_driver.c) uses.
 *
 * Unlike SimCitySNESRecomp at the same stage, this file intentionally ships
 * *without* any Metal-Marines-specific ROM patches or WRAM-address debug
 * probes -- nothing about this ROM's own bugs or memory map has been
 * reverse-engineered yet. What's kept is the reusable, game-neutral tooling
 * that investigation is expected to need (env-gated address/PC tracing, a
 * PC-reachability bitmap dumper, frame/WRAM dumps, save states, synthetic
 * input injection, a headless --qualify activity harness) plus one real
 * shared-runtime fix ported over rather than re-discovered: this engine's
 * interpreter-mode execution tracks HDMA-enabled channels but never actually
 * walks their tables (see the hdma_do_line comment below), which will bite
 * any game that uses HDMA, not just SimCity.
 *
 * Wiring the AOT/CpuState hybrid tier (common_cpu_infra.c's SnesInit /
 * RtlRegisterGame contract, interp_bridge.c's compiled<->interpreted
 * bouncing) is the documented next step once Metal Marines's own scheduler
 * idiom is understood well enough to declare it safely -- see README.md.
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <ctype.h>

#include <SDL.h>

#include "snes/snes.h"
#include "snes/apu.h"
#include "snes/dsp.h"
#include "snes/dsp_shadow.h"
#include "snes/spc.h"
#include "snes/ppu.h"
#include "widescreen.h"
#include "mm_renderer.h"
#include "mm_native.h"
#include "snes/dma.h"
#include "snes/cart.h"
#include "snes/dsp1.h"
#include "snes/interp816.h"
#include "types.h"

/* ── globals the shared runner device sources reference ─────────────────── */
uint8_t    g_ram[0x20000];
Snes      *g_snes;
Ppu       *g_ppu;
static Interp816 *g_cpu;
static uint64_t   g_master_cycles;

/* ── RTL glue the device sources call. This host bypasses common_rtl.c (the
 * AOT/CpuState runtime) entirely for Phase 1, so these are the same
 * minimal no-op/direct implementations snesrecomp's own reference driver
 * uses (cosim/ref_driver.c) rather than a game-specific reinterpretation.
 *
 * Six of them are exactly what common_rtl.c, ppu_dma_trace.c and
 * interp_bridge.c define for real, so a build that links the AOT tier
 * (METALMARINES_AOT) gets them from there instead. Every one of those six
 * was a duplicate-symbol error the first time the two tiers met in one
 * binary, and they are the whole of what stood between them -- see
 * docs/PHASE2_AOT.md. */
#ifndef METALMARINES_AOT
#define METALMARINES_AOT 0
#endif
void RtlApuLock(void)   {}
void RtlApuUnlock(void) {}
#if !METALMARINES_AOT
void rtl_sync_apu_to_cpu_locked(void) {}
void RtlApuWrite(uint16 adr, uint8 val) { g_snes->apu->inPorts[adr & 3] = val; }
void rtl_accumulate_apu_catchup(void) {}
#endif
void NORETURN Die(const char *e) { fprintf(stderr, "FATAL: %s\n", e ? e : "(null)"); exit(1); }
void debug_on_wram_write_byte(uint32_t a, uint8_t o, uint8_t n) { (void)a; (void)o; (void)n; }
void debug_on_wram_write_word(uint32_t a, uint16_t o, uint16_t n) { (void)a; (void)o; (void)n; }
bool g_fail = false;
uint8 g_snesrecomp_last_hdmaen;
/* Referenced by snes.c/interp_bridge.c; only meaningful once the AOT/
 * CpuState hybrid tier (interp_bridge.c) is wired in. 0 = not driving. */
#if !METALMARINES_AOT
int g_interp_apu_driving = 0;
void ppudma_record_dma(int ch, int fromB, uint8_t aBank, uint16_t aAdr,
                       uint8_t bAdr, uint16_t size) {
  (void)ch; (void)fromB; (void)aBank; (void)aAdr; (void)bAdr; (void)size;
}
int interp816_opcode_hook(uint32_t addr) { (void)addr; return 0; }
#endif
DspShadow *dsp_shadow_create(void) { return NULL; }
void dsp_shadow_free(DspShadow *sh) { (void)sh; }
void dsp_shadow_process(DspShadow *sh, Dsp *dsp, int cL, int cR, int *oL, int *oR) {
  (void)sh; (void)dsp; *oL = cL; *oR = cR;
}
void dsp_shadow_verify_brr(const uint8_t *aram, uint16_t bs, int a, int b, const int16_t *c) {
  (void)aram; (void)bs; (void)a; (void)b; (void)c;
}
void dsp_shadow_verify_echo(const int16_t *l, const int16_t *r, const int8_t *co,
                            int idx, int sL, int sR) {
  (void)l; (void)r; (void)co; (void)idx; (void)sL; (void)sR;
}

static uint64_t s_frames;
static uint64_t s_nmi_requests;
static uint64_t s_nmi_serviced;

/* ── debugging tools (env-gated, zero cost when unset) ───────────────────
 * MM_IO_TRACE=<end-frame>   log every joypad-register read/write ($4016/17,
 *                           $4200, $4218-421b) up to that frame.
 * MM_ADDR_TRACE=<bank:addr>[,<bank:addr>...][@<start-frame>]
 *                           log (rate-limited, 200 hits per address) every
 *                           time execution reaches any of the given
 *                           bank:addr PCs, with full registers plus the last
 *                           128 executed PCs -- the general "is this code
 *                           path ever reached, and with what state" tool.
 *                           Optional @<start-frame> delays tracing until
 *                           that frame.
 * MM_MX_CENSUS[=@<start-frame>]
 *                           census every JSR/JSL target's entry and exit
 *                           M/X widths and print cfg-ready entry_mx lines at
 *                           exit, flagging targets entered at more than one
 *                           width and targets that exit at a width they
 *                           weren't entered at (exit_mx candidates). Also
 *                           follows indirect JMPs and reports where they
 *                           land -- the per-screen handlers are entered by
 *                           `JMP (table,X)`, so there is no call to watch
 *                           and static analysis can't follow them either.
 *                           Phase-2 tooling -- see docs/PHASE2_AOT.md.
 * MM_ROM_TOUCH=<path>      write a one-bit-per-ROM-byte coverage bitmap at
 *                           exit, fed by BOTH CPU reads and DMA sources.
 *                           Union the runs with tools/rom_unused.py to find
 *                           what nothing in the game ever reaches.
 * MM_FRAME_EXPORT=<dir>    dump one frame's complete draw state -- VRAM,
 *                           CGRAM, OAM, every picture-affecting register as
 *                           JSON, and the emulated PPU's own output as a
 *                           reference PPM. MM_FRAME_EXPORT_AT=<frame> picks
 *                           the frame (default 1). Input for renderer work;
 *                           see docs/RENDERER.md.
 * MM_PPU_PROFILE=1         sample the PPU once per frame and report, at
 *                           exit, exactly which PPU features this ROM uses:
 *                           BG modes, per-layer tilemap/tile bases and scroll
 *                           ranges, layer masks, sprite counts, and whether
 *                           colour math / windowing / mosaic / mode 7 are ever
 *                           touched at all. Groundwork for a native renderer
 *                           -- see docs/RENDERER.md.
 * MM_WATCH=<addr>[,<addr>...]  log (rate-limited, 200 hits per address)
 *                           every read/write to the given 24-bit WRAM
 *                           addresses (e.g. 7e0400), with the accessing
 *                           instruction's bank:PC.
 * MM_WIDESCREEN=<px per side>  render extra columns either side of the
 *                           authentic 256 instead of stretching. 72 gives
 *                           400x224, i.e. 16:9 at this height; 96 is the
 *                           PPU's compile-time ceiling. BG1/BG2 (terrain)
 *                           extend, BG3 (HUD) is clamped so its panels stay
 *                           where the game put them. Presentation only --
 *                           --qualify master cycle counts are byte-identical
 *                           with and without.
 * MM_SCROLL_TRACE=<from>[,<until>]
 *                           log every write to the BG scroll ports
 *                           ($210d-$2114) with the writing PC, a per-frame
 *                           write COUNT per register (those ports are
 *                           write-twice, so an odd count desynchronizes the
 *                           low/high latch and makes a layer's scroll
 *                           alternate every frame), plus each HDMA channel's
 *                           table pointer at its once-per-frame latch, the
 *                           first 8 table bytes, and every byte the channel
 *                           transfers. Frames are absolute, so with
 *                           --load-state they start from the state's own
 *                           frame counter, not 0.
 * MM_HDMA_MASK=<hex>        bitmask of HDMA channels allowed to run (default
 *                           ff). Bisecting a per-scanline effect down to one
 *                           channel is otherwise very hard: MM_HDMA_MASK=fe
 *                           is what proved channel 0 owned the flickering
 *                           HUD. Diagnostic only -- it suppresses real
 *                           hardware behaviour.
 * MM_GFX_TRACE=1            log (rate-limited, 300 hits) every write to
 *                           BGMODE ($2105), the Mode 7 matrix/center regs
 *                           ($211b-$2114), HDMAEN ($420c), and every HDMA
 *                           channel's control/dest/addr regs ($43x0-$43xa)
 *                           -- for finding whether/how a screen sets up
 *                           Mode 7 + HDMA.
 * MM_FRAME_BANK_TRACE=<start-frame>,<end-frame>
 *                           log the CPU's bank:PC at every frame boundary
 *                           in that range, unconditionally (not gated on
 *                           reaching any particular PC) -- for finding
 *                           what's actually executing during frames a
 *                           lower-priority per-frame task doesn't get a
 *                           turn on. PC-history alone can't answer this
 *                           kind of question: its ring buffer is far too
 *                           shallow (128 opcodes) to span multiple whole
 *                           frames of execution.
 * MM_PC_BITMAP_BANK=<bank hex>|all + MM_PC_BITMAP_PATH=<file>
 *                           [+ MM_PC_BITMAP_START=<frame>]
 *                           records a 1-bit-per-address "was this PC ever
 *                           executed" bitmap over the given bank's 32KB ROM
 *                           window ($8000-$ffff) -- or, with "all", over
 *                           every bank $00-$3F at once -- dumped to file at
 *                           exit. Meant to be diffed between two runs (e.g.
 *                           button held vs not) to find exactly which code
 *                           paths differ, instead of guessing candidate
 *                           addresses from static disassembly. F1 resets
 *                           the capture mid-session.
 * MM_DUMP_AT=<frame> + MM_DUMP_PATH=<file.ppm>   write that frame's
 *                           rendered framebuffer as a P6 PPM.
 * MM_WRAM_DUMP_PATH=<file> (with MM_DUMP_AT)     write WRAM at that frame.
 * MM_CGRAM_DUMP_PATH=<file> (with MM_DUMP_AT)    write CGRAM (256 x BGR555,
 *                           little-endian) at that frame -- the practical
 *                           source of real palettes for extracted graphics,
 *                           since the ROM builds them in a WRAM queue at
 *                           runtime rather than storing a static table.
 * MM_VRAM_DUMP_PATH=<file> (with MM_DUMP_AT)     write VRAM (0x8000 words,
 *                           little-endian) at that frame.
 * MM_DUMP_DIR + MM_DUMP_INTERVAL [+ MM_DUMP_START]
 *                           repeatedly dump video frames every <interval>
 *                           frames starting at <start> (default 0), one
 *                           .ppm per dump -- for capturing a whole
 *                           navigation sequence in a single --qualify run.
 * MM_WRAM_DUMP_DIR + MM_WRAM_DUMP_INTERVAL [+ MM_WRAM_DUMP_START]
 *                           same idea, for WRAM.
 * MM_DEBUG=<interval>       every <interval> frames (default 60) during
 *                           --qualify, log cpu.pc, input state, and the
 *                           logic-stall run length.
 * MM_FRAME_TIME=<ms threshold>  log (rate-limited, 500 hits) wall-clock
 *                           time for any run_one_frame() call slower than
 *                           the threshold, in the windowed loop.
 * MM_AUDIO_DEBUG=1         log (every 3s) the windowed audio drain loop's
 *                           queued/drained/nonsilent-call counters, for
 *                           diagnosing "no sound" reports independent of
 *                           --qualify's own (bus-level) DSP activity check.
 */
static bool s_gfx_trace;
static uint32_t s_gfx_trace_hits;
/* ── MM_ROM_TOUCH: which ROM bytes the game ever actually reads ───────────
 *
 * "Is this region of the ROM used?" is the question behind every hunt for
 * beta leftovers and cut content, and the bank-level census above is far too
 * coarse to answer it -- a bank with one live table reads as fully used.
 *
 * This keeps one bit per ROM byte and sets it from BOTH paths that can reach
 * cart data, which is the part that is easy to get wrong:
 *
 *   - CPU reads, through this file's bus_read. Code, tables, and everything
 *     the LZ decompressor pulls in as input.
 *   - DMA sources, through the runtime's VRAM notify hook. Most graphics
 *     never touch the CPU bus at all, so a bitmap built from bus_read alone
 *     would report every tile sheet in the game as unused.
 *
 * MM_ROM_TOUCH=<path> writes the bitmap at exit; tools/rom_unused.py unions
 * the runs and reports what nothing ever reached. A region unread across every
 * capture is *a candidate*, not a finding -- it may simply be a screen the
 * save states never visit. The tool says which, by cross-referencing the
 * dispatch tables.
 */
static uint8_t *s_rom_touch;          /* one bit per ROM byte */
static uint32_t s_rom_touch_size;     /* in bytes of ROM */
static const char *s_rom_touch_path;

static void rom_touch_mark(uint32_t file_off, uint32_t len) {
  if (!s_rom_touch) return;
  for (uint32_t i = 0; i < len; i++) {
    uint32_t o = file_off + i;
    if (o >= s_rom_touch_size) return;
    s_rom_touch[o >> 3] |= (uint8_t)(1u << (o & 7));
  }
}

/* LoROM: banks $00-$3F and their $80-$BF mirrors map $8000-$FFFF. */
static void rom_touch_addr(uint32_t adr24, uint32_t len) {
  uint32_t bank = (adr24 >> 16) & 0x7F, off = adr24 & 0xFFFF;
  if (off < 0x8000 || bank > 0x3F) return;
  rom_touch_mark(bank * 0x8000 + (off - 0x8000), len);
}

static void rom_touch_report(void) {
  if (!s_rom_touch || !s_rom_touch_path) return;
  FILE *f = fopen(s_rom_touch_path, "wb");
  if (!f) {
    fprintf(stderr, "rom touch: cannot write %s\n", s_rom_touch_path);
    return;
  }
  size_t n = (s_rom_touch_size + 7) / 8;
  size_t wrote = fwrite(s_rom_touch, 1, n, f);
  fclose(f);
  uint64_t hit = 0;
  for (uint32_t i = 0; i < s_rom_touch_size; i++)
    if (s_rom_touch[i >> 3] & (1u << (i & 7))) hit++;
  fprintf(stderr, "rom touch: %llu/%u bytes read (%.1f%%), bitmap -> %s%s\n",
          (unsigned long long)hit, s_rom_touch_size,
          100.0 * (double)hit / (double)s_rom_touch_size, s_rom_touch_path,
          wrote == n ? "" : "  [SHORT WRITE]");
}


/* MM_AUDIO_WAV=<path>: record the qualify run's audio to a 32040 Hz stereo
 * WAV, optionally bounded by MM_AUDIO_WAV_FROM / MM_AUDIO_WAV_TO (frames).
 *
 * The frame counters already answer "is anything playing at all" -- that is
 * what audio_active_frames is -- but they cannot tell one tune from another,
 * which is exactly what a sound test needs checking. This writes the samples
 * the DSP actually produced, so two runs can be compared without ears. It is
 * inert unless the variable is set, and it taps the buffer dsp_getSamples has
 * already filled rather than touching the DSP ring itself. */
static FILE *s_audio_wav;
static uint32_t s_audio_wav_bytes;
static uint64_t s_audio_wav_from, s_audio_wav_to = (uint64_t)-1;

static void audio_wav_open(const char *path) {
  s_audio_wav = fopen(path, "wb");
  if (!s_audio_wav) { fprintf(stderr, "MM_AUDIO_WAV: cannot write %s\n", path); return; }
  uint8_t hdr[44] = {0};
  fwrite(hdr, 1, sizeof(hdr), s_audio_wav);   /* patched on close */
}

static void audio_wav_write(uint64_t frame, const int16_t *buf, uint32_t samples) {
  if (!s_audio_wav || frame < s_audio_wav_from || frame > s_audio_wav_to) return;
  fwrite(buf, sizeof(int16_t) * 2, samples, s_audio_wav);
  s_audio_wav_bytes += samples * 2 * (uint32_t)sizeof(int16_t);
}

static void audio_wav_close(void) {
  if (!s_audio_wav) return;
  const uint32_t rate = 32040, channels = 2, bits = 16;
  uint8_t h[44];
  uint32_t byte_rate = rate * channels * bits / 8;
  memcpy(h, "RIFF", 4);
  uint32_t riff = 36 + s_audio_wav_bytes;
  memcpy(h + 4, &riff, 4);
  memcpy(h + 8, "WAVEfmt ", 8);
  uint32_t fmt_len = 16; uint16_t pcm = 1, ch = channels, bps = bits, align = channels * bits / 8;
  memcpy(h + 16, &fmt_len, 4); memcpy(h + 20, &pcm, 2); memcpy(h + 22, &ch, 2);
  memcpy(h + 24, &rate, 4); memcpy(h + 28, &byte_rate, 4);
  memcpy(h + 32, &align, 2); memcpy(h + 34, &bps, 2);
  memcpy(h + 36, "data", 4); memcpy(h + 40, &s_audio_wav_bytes, 4);
  fseek(s_audio_wav, 0, SEEK_SET);
  fwrite(h, 1, sizeof(h), s_audio_wav);
  fclose(s_audio_wav);
  fprintf(stderr, "MM_AUDIO_WAV: %u bytes of PCM (%.2fs)\n", s_audio_wav_bytes,
          (double)s_audio_wav_bytes / (double)(rate * channels * bits / 8));
  s_audio_wav = NULL;
}

/* MM_DMA_CENSUS: which ROM bytes actually reach VRAM.
 *
 * MM_GFX_TRACE answers "what did the last 300 register writes look like",
 * which is the wrong shape for "is this region of the ROM ever used" -- the
 * limit is reached in the first frame or two of any busy screen. This uses
 * the shared runtime's own dma_set_vram_notify_hook and just accumulates
 * distinct (bank, address, size, vram) tuples for the whole run, so a long
 * session with input can be reduced to a coverage list at exit. Deduplicated
 * because a per-frame sprite loader repeats the same handful of transfers
 * thousands of times. */
#define MM_DMA_CENSUS_MAX 4096
typedef struct { uint8_t bank; uint16_t adr, vram, size; uint32_t hits; } DmaCensusEntry;
static DmaCensusEntry s_dma_census[MM_DMA_CENSUS_MAX];
static int s_dma_census_count;
static bool s_dma_census_on;
static bool s_dma_census_overflow;

static void dma_census_hook(uint8_t bank, uint16_t adr, uint16_t vmadd, uint16_t size) {
  /* Most graphics reach VRAM without the CPU ever reading them, so this is
   * where the ROM-touch bitmap learns about tile data. */
  if (s_rom_touch) rom_touch_addr(((uint32_t)bank << 16) | adr, size);
  if (!s_dma_census_on) return;
  for (int i = 0; i < s_dma_census_count; i++) {
    DmaCensusEntry *e = &s_dma_census[i];
    if (e->bank == bank && e->adr == adr && e->vram == vmadd && e->size == size) {
      e->hits++;
      return;
    }
  }
  if (s_dma_census_count >= MM_DMA_CENSUS_MAX) { s_dma_census_overflow = true; return; }
  s_dma_census[s_dma_census_count++] =
      (DmaCensusEntry){ bank, adr, vmadd, size, 1 };
}

static int dma_census_cmp(const void *a, const void *b) {
  const DmaCensusEntry *x = a, *y = b;
  if (x->bank != y->bank) return x->bank < y->bank ? -1 : 1;
  if (x->adr != y->adr) return x->adr < y->adr ? -1 : 1;
  return 0;
}

static void dma_census_report(void) {
  if (!s_dma_census_on) return;
  qsort(s_dma_census, (size_t)s_dma_census_count, sizeof(s_dma_census[0]),
        dma_census_cmp);
  fprintf(stderr, "\n[dma census] %d distinct VRAM transfers%s\n",
          s_dma_census_count, s_dma_census_overflow ? " (TRUNCATED)" : "");
  for (int i = 0; i < s_dma_census_count; i++) {
    const DmaCensusEntry *e = &s_dma_census[i];
    /* LoROM: the file offset is what you paste into a tile viewer. */
    uint32_t file_off = (uint32_t)e->bank * 0x8000u + (e->adr - 0x8000u);
    fprintf(stderr, "  %02x:%04x  size %5u -> vram $%04x   x%-6u%s\n",
            e->bank, e->adr, e->size, e->vram, e->hits,
            e->adr >= 0x8000 ? "" : "  (not ROM)");
    if (e->adr >= 0x8000)
      fprintf(stderr, "            file 0x%06x-0x%06x\n",
              file_off, file_off + e->size);
  }
}

static uint32_t s_wram_watch_lo, s_wram_watch_hi;
static uint32_t s_wram_watch_hits;
static uint16_t s_vram_watch_lo, s_vram_watch_hi;
static uint32_t s_vram_watch_hits;
static bool s_scroll_trace;
static uint64_t s_scroll_trace_from, s_scroll_trace_until;
static unsigned s_scroll_writes[8];   /* $210D..$2114, reset each frame */
static uint64_t s_io_trace_until;
#define MM_ADDR_TRACE_MAX 64
static uint32_t s_addr_trace_pcs[MM_ADDR_TRACE_MAX];   /* (bank<<16)|addr */
static uint32_t s_addr_trace_hits[MM_ADDR_TRACE_MAX];
static int s_addr_trace_count;
static uint64_t s_addr_trace_start_frame;
#define MM_PC_HISTORY_SIZE 128
static uint32_t s_pc_history[MM_PC_HISTORY_SIZE]; /* ring buffer of (bank<<16)|pc, one entry per executed opcode */
static int s_pc_history_head;
static int s_pc_history_filled;
static int s_pc_bitmap_bank = -1; /* -1 = off, -2 = all banks, else single bank */
static uint64_t s_pc_bitmap_start_frame;
static uint8_t s_pc_bitmap[4096];
static uint8_t s_pc_bitmap_all[64][4096];
static uint64_t s_banks_seen; /* bit N set if bank N ever held cpu->k (diagnostic only) */

/* MM_WATCH=<addr>[,<addr>...]: log (rate-limited, 200 hits per address)
 * every read/write to the given 24-bit addresses (e.g. 7e0400), with the
 * accessing instruction's bank:PC -- the general "who touches this byte"
 * tool, for following a value found via WRAM diffing back to the code
 * that produces/consumes it without needing to guess at a disassembly. */
#define MM_WATCH_MAX 16
static uint32_t s_watch_addrs[MM_WATCH_MAX];
static uint32_t s_watch_hits[MM_WATCH_MAX];
static int s_watch_count;

static void parse_watch(const char *spec) {
  char buf[256];
  size_t len = strlen(spec);
  if (len >= sizeof(buf)) len = sizeof(buf) - 1;
  memcpy(buf, spec, len);
  buf[len] = '\0';
  char *tok = strtok(buf, ",");
  while (tok && s_watch_count < MM_WATCH_MAX) {
    s_watch_addrs[s_watch_count++] = (uint32_t)strtoul(tok, NULL, 16);
    tok = strtok(NULL, ",");
  }
}

static void watch_check(uint32_t adr, uint8_t v, const char *dir) {
  for (int i = 0; i < s_watch_count; i++) {
    if (s_watch_addrs[i] == adr && s_watch_hits[i] < 200) {
      fprintf(stderr, "[watch f=%llu v=%3d] pc=%02x:%04x %s $%06x = %02x\n",
              (unsigned long long)s_frames, g_snes ? g_snes->vPos : -1,
              g_cpu->k, g_cpu->pc, dir, adr, v);
      s_watch_hits[i]++;
    }
  }
}

/* MM_ROM_READ_CENSUS: which code reads which ROM bank.
 *
 * The DMA census attributes banks that reach VRAM and the decompressor
 * manifest attributes banks that feed 00:DA8B, but a bank can be live and
 * show up in neither -- audio uploaded byte-by-byte through $2140, tables
 * read as data, anything the CPU touches directly. This counts every ROM
 * read per bank and remembers which PCs did the reading, which is the
 * general form of the question "what is this bank for". */
typedef struct { uint64_t reads; uint32_t pcs[4]; uint32_t pc_hits[4]; } RomBankStat;
static RomBankStat s_rom_census[0x100];
static bool s_rom_census_on;

static void rom_census_note(uint8_t bank, uint32_t pc) {
  RomBankStat *b = &s_rom_census[bank];
  b->reads++;
  for (int i = 0; i < 4; i++) {
    if (b->pcs[i] == pc) { b->pc_hits[i]++; return; }
    if (!b->pc_hits[i]) { b->pcs[i] = pc; b->pc_hits[i] = 1; return; }
  }
  /* Keep the busiest four: evict the weakest if this one is a stranger. */
  int weak = 0;
  for (int i = 1; i < 4; i++) if (b->pc_hits[i] < b->pc_hits[weak]) weak = i;
  if (b->pc_hits[weak] < 2) { b->pcs[weak] = pc; b->pc_hits[weak] = 1; }
}

static void rom_census_report(void) {
  if (!s_rom_census_on) return;
  fprintf(stderr, "\n[rom read census] reads per ROM bank, with the busiest readers\n");
  for (int i = 0; i < 0x100; i++) {
    RomBankStat *b = &s_rom_census[i];
    if (!b->reads) continue;
    fprintf(stderr, "  bank $%02X  %12llu reads   ", i, (unsigned long long)b->reads);
    for (int k = 0; k < 4; k++)
      if (b->pc_hits[k])
        fprintf(stderr, "%02x:%04x(x%u) ", b->pcs[k] >> 16,
                (unsigned)(b->pcs[k] & 0xffff), b->pc_hits[k]);
    fprintf(stderr, "\n");
  }
}

static uint8_t bus_read(void *mem, uint32_t adr) {
  (void)mem;
  uint8_t v = snes_read(g_snes, adr);
  if (s_rom_touch) rom_touch_addr(adr, 1);
  if (s_rom_census_on) {
    uint8_t bk = (uint8_t)(adr >> 16);
    uint16_t off = (uint16_t)adr;
    /* LoROM: the upper half of every bank is ROM. Skip the CPU's own
     * instruction fetches -- otherwise the code banks drown everything. */
    if (off >= 0x8000 && bk != g_cpu->k)
      rom_census_note(bk, ((uint32_t)g_cpu->k << 16) | g_cpu->pc);
  }
  uint16_t reg = (uint16_t)adr;
  uint8_t bank = (uint8_t)(adr >> 16);
  bool hw = bank < 0x40 || (bank >= 0x80 && bank < 0xc0);
  if (s_io_trace_until && s_frames < s_io_trace_until && hw &&
      (reg == 0x4016 || reg == 0x4017 || reg == 0x4200 ||
       reg == 0x4218 || reg == 0x4219 || reg == 0x421a || reg == 0x421b))
    fprintf(stderr, "[io f=%llu] READ  %04x = %02x\n",
            (unsigned long long)s_frames, reg, v);
  if (s_watch_count) watch_check(adr, v, "READ ");
  return v;
}
static void bus_write(void *mem, uint32_t adr, uint8_t v) {
  (void)mem;
  uint16_t reg = (uint16_t)adr;
  uint8_t bank = (uint8_t)(adr >> 16);
  bool hw = bank < 0x40 || (bank >= 0x80 && bank < 0xc0);
  if (s_io_trace_until && s_frames < s_io_trace_until && hw &&
      (reg == 0x4016 || reg == 0x4017 || reg == 0x4200 ||
       reg == 0x4218 || reg == 0x4219 || reg == 0x421a || reg == 0x421b))
    fprintf(stderr, "[io f=%llu] WRITE %04x = %02x\n",
            (unsigned long long)s_frames, reg, v);
  if (s_watch_count) watch_check(adr, v, "WRITE");
  /* MM_WRAM_WATCH=<lo>-<hi>: log the PC of every write landing in that WRAM
   * range, given as a 17-bit offset ($00000-$1ffff, i.e. $7E0000-$7F1ffff).
   *
   * MM_WATCH matches single exact addresses, which is no use for finding who
   * *fills* a buffer, and it only sees the direct path. WRAM can be written
   * three ways and a search that misses one proves nothing:
   *   - directly, `STA $7F0040,X` and friends;
   *   - through the $2180 port, where the address is the $2181-$2183 pointer
   *     and the instruction itself names no address at all;
   *   - by DMA with $2180 as the B-bus destination.
   * The first two are caught here; DMA lands in the third case because each
   * transferred byte goes through snes_writeBBus -> this same port. */
  if (s_wram_watch_hi && s_wram_watch_hits < 80) {
    uint32_t wa = UINT32_MAX;
    if (bank == 0x7e || bank == 0x7f)
      wa = ((uint32_t)(bank - 0x7e) << 16) | reg;
    else if (hw && reg < 0x2000)
      wa = reg;                              /* bank $00-$3f mirror */
    else if (hw && reg == 0x2180)
      wa = g_snes->ramAdr & 0x1ffffu;        /* WMDATA port (incl. DMA) */
    if (wa >= s_wram_watch_lo && wa <= s_wram_watch_hi) {
      fprintf(stderr, "[wramwatch f=%llu] pc=%02x:%04x  $7%c%04x <- %02x%s\n",
              (unsigned long long)s_frames, g_cpu->k, g_cpu->pc,
              (wa & 0x10000) ? 'F' : 'E', (unsigned)(wa & 0xffff), v,
              reg == 0x2180 ? "   (via $2180)" : "");
      s_wram_watch_hits++;
    }
  }
  /* MM_VRAM_WATCH=<lo>[-<hi>]: log the PC of every CPU write landing in that
   * VRAM *word* range. Finding where a piece of text comes from is otherwise
   * circular -- it isn't in the ROM, it isn't in WRAM, so the only handle is
   * the code that puts it in VRAM. */
  if (s_vram_watch_hi && (reg == 0x2118 || reg == 0x2119)) {
    uint16_t p = g_ppu->vramPointer;
    if (p >= s_vram_watch_lo && p <= s_vram_watch_hi && s_vram_watch_hits < 60) {
      fprintf(stderr, "[vramwatch f=%llu] pc=%02x:%04x $%04x <- %02x  (vmadd $%04x)\n",
              (unsigned long long)s_frames, g_cpu->k, g_cpu->pc, reg, v, p);
      s_vram_watch_hits++;
    }
  }
  /* Scroll-register census. The BG scroll ports ($210D-$2114) are
   * write-TWICE: the PPU keeps a per-register latch, so the first byte
   * written after a read/reset is the low half and the second is the high
   * half. A frame that writes one of them an odd number of times leaves the
   * latch in the wrong phase, and every subsequent frame's low/high bytes
   * land swapped -- which shows up as a layer whose scroll alternates
   * between two values every frame. That is exactly the "jumping HUD"
   * symptom, so log write count per register per frame, not just values. */
  if (s_scroll_trace && hw && reg >= 0x210d && reg <= 0x2114) {
    s_scroll_writes[reg - 0x210d]++;
    if (s_frames >= s_scroll_trace_from && s_frames < s_scroll_trace_until)
      fprintf(stderr, "[scroll f=%llu] pc=%02x:%04x WRITE $%04x = %02x  (#%u this frame)\n",
              (unsigned long long)s_frames, g_cpu->k, g_cpu->pc, reg, v,
              s_scroll_writes[reg - 0x210d]);
  }
  if (s_gfx_trace && hw &&
      (reg == 0x2105 || (reg >= 0x2114 && reg <= 0x211b) || reg == 0x420c ||
       (reg >= 0x4300 && reg <= 0x437f && (reg & 0x0f) <= 0x0a))) {
    if (s_gfx_trace_hits < 300) {
      fprintf(stderr, "[gfxtrace f=%llu] pc=%02x:%04x WRITE $%04x = %02x\n",
              (unsigned long long)s_frames, g_cpu->k, g_cpu->pc, reg, v);
      s_gfx_trace_hits++;
    }
  }
  snes_write(g_snes, adr, v);
}

/* SPC cycles per master clock (LakeSnes: (32040*32)/(1364*262*60)). */
static const double kApuCyclesPerMaster = (32040.0 * 32.0) / (1364.0 * 262.0 * 60.0);

/* ── widescreen ──────────────────────────────────────────────────────────
 * MM_WIDESCREEN=<pixels per side> renders extra columns either side of the
 * authentic 256, instead of stretching them. The shared PPU already has the
 * machinery (kPpuExtraLeftRight, PpuSetExtraSpace and the per-layer policy
 * setters); this only has to choose a policy, size the framebuffer, and
 * re-apply it each frame, since ppu_reset clears the fields.
 *
 * The policy is what matters for this game. BG1/BG2 carry the scrolling
 * terrain and genuinely have more map to show, so they extend. BG3 carries
 * the HUD -- the MAP box, WAR FUNDS/ENERGY panel, the message boxes -- whose
 * tilemap positions are absolute, so extending it would leave those panels
 * floating in the middle of a wider screen instead of against its edge. BG3
 * is therefore clamped to the authentic 256 and the margins around it stay
 * backdrop, which is the honest presentation: more visible battlefield, HUD
 * where the game put it.
 *
 * 72 per side gives 400x224, which is 16:9 to within a pixel at this height. */
#define MM_WS_MAX 96                      /* == kPpuExtraLeftRight */
enum { kVideoHeight = 224,
       kVideoMaxWidth = 256 + MM_WS_MAX * 2,
       kVideoMaxPitch = kVideoMaxWidth * 4 };
static int s_ws_extra;                     /* per side; 0 = authentic */
static int s_video_width = 256;
static int s_video_pitch = 256 * 4;
static uint8_t s_video_pixels[kVideoMaxPitch * kVideoHeight];
/* Older code in this file predates the widescreen work and reads these as
 * constants; they now track the runtime width. */
#define kVideoWidth s_video_width
#define kVideoPitch s_video_pitch

/* The layer policy (BG3 is the HUD) moved to src/widescreen.c with the rest.
 *
 * What stays here is the reason PpuBeginDrawing below asks for
 * kPpuRenderFlags_NewRenderer: under the old renderer the per-layer widescreen
 * policy is inert, and clamping all four layers changes the picture not at all
 * -- which is what left a second copy of the timer in the right margin and
 * sent an earlier round of debugging after OAM instead. */

/* The policy itself now lives in src/widescreen.c, shared with the hybrid
 * host: a screen measured once should be right in both programs, which is not
 * what two copies of the same file give you. These two wrappers keep this
 * host's call sites and its `s_ws_extra` spelling. */
static void widescreen_apply(void) {
  MmWsInit(g_ppu, s_ws_extra);
}

static void widescreen_mask_margins(void) {
  MmWsMaskMargins(s_video_pixels, kVideoWidth, kVideoHeight, g_ram);
  /* Publishes the policy for the frame about to be drawn. Per-frame because
   * the battlefield screen's margins depend on where the camera has been. */
  MmWsPerFrame(g_ppu, g_ram);
}

/* ── cheat / mods menu ───────────────────────────────────────────────────
 * An overlay menu (F10) in the spirit of SimCitySNESRecomp's cheat hotkeys
 * and ar-recomp's in-game settings menu -- but drawn by this host into the
 * finished framebuffer rather than through the game's own dialog code, so
 * it needs no ROM knowledge and works on every screen.
 *
 * A "cheat" here is a WRAM address held at a value every frame (see
 * apply_cheats). That's the whole mechanism: no ROM patching, nothing
 * persisted, and toggling one off simply stops writing, handing the
 * address straight back to the game.
 *
 * The 5x7 font below covers only what the menu draws (A-Z, 0-9 and a few
 * symbols); each glyph is 7 rows of 5 bits, left-aligned in the low bits. */
static const unsigned char kFont5x7[59][7] = {
  {0,0,0,0,0,0,0},                          /* ' ' */
  {4,4,4,4,4,0,4},                          /* ! */
  {0,0,0,0,0,0,0},{0,0,0,0,0,0,0},{0,0,0,0,0,0,0},{0,0,0,0,0,0,0},{0,0,0,0,0,0,0},
  {0,0,0,0,0,0,0},{0,0,0,0,0,0,0},{0,0,0,0,0,0,0},{0,0,0,0,0,0,0},{0,0,0,0,0,0,0},
  {0,0,0,0,0,0,0},                          /* , */
  {0,0,0,31,0,0,0},                         /* - */
  {0,0,0,0,0,0,4},                          /* . */
  {1,2,2,4,8,8,16},                         /* / */
  {14,17,19,21,25,17,14},                   /* 0 */
  {4,12,4,4,4,4,14},                        /* 1 */
  {14,17,1,2,4,8,31},                       /* 2 */
  {31,2,4,2,1,17,14},                       /* 3 */
  {2,6,10,18,31,2,2},                       /* 4 */
  {31,16,30,1,1,17,14},                     /* 5 */
  {6,8,16,30,17,17,14},                     /* 6 */
  {31,1,2,4,8,8,8},                         /* 7 */
  {14,17,17,14,17,17,14},                   /* 8 */
  {14,17,17,15,1,2,12},                     /* 9 */
  {0,4,0,0,0,4,0},                          /* : */
  {0,0,0,0,0,0,0},{0,0,0,0,0,0,0},{0,0,0,0,0,0,0},{0,0,0,0,0,0,0},{0,0,0,0,0,0,0},
  {0,0,0,0,0,0,0},                          /* @ */
  {14,17,17,31,17,17,17},                   /* A */
  {30,17,17,30,17,17,30},                   /* B */
  {14,17,16,16,16,17,14},                   /* C */
  {28,18,17,17,17,18,28},                   /* D */
  {31,16,16,30,16,16,31},                   /* E */
  {31,16,16,30,16,16,16},                   /* F */
  {14,17,16,23,17,17,15},                   /* G */
  {17,17,17,31,17,17,17},                   /* H */
  {14,4,4,4,4,4,14},                        /* I */
  {7,2,2,2,2,18,12},                        /* J */
  {17,18,20,24,20,18,17},                   /* K */
  {16,16,16,16,16,16,31},                   /* L */
  {17,27,21,21,17,17,17},                   /* M */
  {17,25,21,19,17,17,17},                   /* N */
  {14,17,17,17,17,17,14},                   /* O */
  {30,17,17,30,16,16,16},                   /* P */
  {14,17,17,17,21,18,13},                   /* Q */
  {30,17,17,30,20,18,17},                   /* R */
  {15,16,16,14,1,1,30},                     /* S */
  {31,4,4,4,4,4,4},                         /* T */
  {17,17,17,17,17,17,14},                   /* U */
  {17,17,17,17,17,10,4},                    /* V */
  {17,17,17,21,21,27,17},                   /* W */
  {17,17,10,4,10,17,17},                    /* X */
  {17,17,10,4,4,4,4},                       /* Y */
  {31,1,2,4,8,16,31},                       /* Z */
};

static void px_set(int x, int y, uint32_t argb) {
  if (x < 0 || y < 0 || x >= kVideoWidth || y >= kVideoHeight) return;
  ((uint32_t *)s_video_pixels)[y * kVideoWidth + x] = argb;
}

static void draw_rect(int x, int y, int w, int h, uint32_t argb, int fill) {
  for (int j = 0; j < h; j++)
    for (int i = 0; i < w; i++)
      if (fill || i == 0 || j == 0 || i == w - 1 || j == h - 1)
        px_set(x + i, y + j, argb);
}

/* Very small: blends `argb` over what's already there, so the game stays
 * faintly visible behind the panel instead of being blanked out. */
static void draw_shade(int x, int y, int w, int h, int pct) {
  for (int j = 0; j < h; j++)
    for (int i = 0; i < w; i++) {
      if (x + i < 0 || y + j < 0 || x + i >= kVideoWidth || y + j >= kVideoHeight) continue;
      uint32_t *p = &((uint32_t *)s_video_pixels)[(y + j) * kVideoWidth + (x + i)];
      uint32_t r = ((*p >> 16) & 0xff) * pct / 100;
      uint32_t g = ((*p >> 8) & 0xff) * pct / 100;
      uint32_t b = (*p & 0xff) * pct / 100;
      *p = 0xff000000u | (r << 16) | (g << 8) | b;
    }
}

static void draw_text(int x, int y, const char *s, uint32_t argb) {
  for (; *s; s++) {
    int c = (unsigned char)*s;
    if (c >= 'a' && c <= 'z') c -= 32;
    int idx = c - 32;
    if (idx >= 0 && idx < (int)(sizeof(kFont5x7) / sizeof(kFont5x7[0]))) {
      for (int row = 0; row < 7; row++) {
        unsigned char bits = kFont5x7[idx][row];
        for (int col = 0; col < 5; col++)
          if (bits & (1 << (4 - col))) px_set(x + col, y + row, argb);
      }
    }
    x += 6;
  }
}

/* ── the cheat table ─────────────────────────────────────────────────────
 * Each entry holds one WRAM address at `value` every frame while enabled.
 * `width` is 1 or 2 bytes (little-endian, as the 65816 stores them).
 *
 * On confidence: the mission timer is the only address here found AND
 * verified against observed behaviour -- located by dumping WRAM across
 * frames 0/60/120/180/240 from a live mission and looking for a byte
 * decrementing by exactly 1 per 60 frames; $7E040A was the unique match,
 * counting 55,54,53,52,51 in lockstep with the on-screen "SEC" display.
 *
 * Endless energy and endless money are NOT here yet, and deliberately so
 * rather than guessed: neither value could be located. Searched every
 * captured save state for the on-screen figures (ENERGY 34k/60k/116k) as
 * 1/2/3/4-byte little-endian binary and BCD, as raw thousands, and with
 * display-truncation ranges, plus a proportionality search across the
 * three states and a two-digit display-buffer search -- no address holds
 * all three. The likely reason is simply that no captured save state is
 * on the base-management screen where WAR FUNDS is spent, so the value is
 * never seen changing; the decrement-search that pinned the timer needs a
 * value observed in motion. See docs/ROM_MAP.md.
 *
 * Meanwhile MM_FREEZE=<hexaddr>=<value>[:w][,...] adds user-defined
 * entries, so any address can be frozen without a rebuild -- which is
 * also how energy/money can be enabled the moment they're identified. */
typedef struct {
  const char *name;
  uint32_t addr;      /* WRAM offset into g_ram (i.e. $7Exxxx - $7E0000) */
  uint32_t value;
  int width;          /* 1 or 2 */
  bool enabled;
  bool user;          /* came from MM_FREEZE rather than being built in */
} Cheat;

#define MM_TIMER_FRAMES 0x124a  /* mission timer, in frames (16-bit) */

/* Resource addresses, recovered from published Game Genie codes rather than
 * guessed -- see docs/RAM_MAP.md and tools/gamegenie.py. Decoding
 * "instant maximum energy"/"war funds" and "enemy always has 0 ..." landed
 * on 00:D160, the resource-accrual routine:
 *
 *   TXA; SEC; ADC $1DA8; CMP #$2710; BCC +3; LDA #$2710; STA $1DA8
 *   TYA; SEC; ADC $1DA0; CMP #$2710; BCC +3; LDA #$2710; STA $1DA0
 *   ... same shape again for $1DAA / $1DA2 ...
 *
 * The "instant maximum" codes blank a BCC operand so the LDA #$2710 always
 * runs; the "enemy always has 0" codes turn a STA into STZ, and $2710
 * (10000) is the game's own cap.
 *
 * Which field is which does NOT come from those code names, though. Taking
 * them at face value got the player pair backwards: the published list calls
 * the code that targets the $1DA0 block "instant maximum energy", but $1DA0
 * is war funds. Settled by freezing each address to a distinctive 1777 and
 * seeing which HUD row moved -- $1DA0 rewrites "WAR FUNDS 1777$" (y 17-22)
 * and $1DA2 rewrites "ENERGY 1777K" (y 33-38). The enemy pair has no on-
 * screen readout, so it's assigned by the accrual routine's own pairing:
 * $1DA8 is stored in the same block as $1DA0, $1DAA with $1DA2. */
#define MM_FUNDS_PLAYER  0x1da0
#define MM_ENERGY_PLAYER 0x1da2
#define MM_FUNDS_ENEMY   0x1da8   /* inferred from pairing, not displayed */
#define MM_ENERGY_ENEMY  0x1daa   /* inferred from pairing, not displayed */
#define MM_RESOURCE_MAX  10000   /* $2710, the ROM's own clamp */

#define MM_MAX_CHEATS 16
static Cheat s_cheats[MM_MAX_CHEATS] = {
  { "ENDLESS WAR FUNDS",    MM_FUNDS_PLAYER,  MM_RESOURCE_MAX, 2, false, false },
  { "ENDLESS ENERGY",       MM_ENERGY_PLAYER, MM_RESOURCE_MAX, 2, false, false },
  { "ENEMY NO WAR FUNDS",   MM_FUNDS_ENEMY,   0,               2, false, false },
  { "ENEMY NO ENERGY",      MM_ENERGY_ENEMY,  0,               2, false, false },
  { "FREEZE MISSION TIMER", MM_TIMER_FRAMES,  0,               2, false, false },
};
static int s_cheat_count = 5;
static bool s_menu_open;
static int s_menu_sel;

/* Built-in freezes capture the CURRENT value when switched on rather than
 * using a hardcoded one -- for the timer that means keeping however long
 * the mission actually granted, instead of inventing a duration.
 *
 * $7E124A is the real timer (decrements exactly once per frame; 3399 at
 * the moment a save state showed "56 SEC", and 3399/60 = 56.6). $7E040A
 * is only the seconds figure derived for display, so freezing that alone
 * would stop the number on screen while the mission still ran out. */
static void cheat_on_enable(Cheat *c) {
  if (c->user) return;
  if (c->addr == MM_TIMER_FRAMES)
    c->value = (uint32_t)(g_ram[MM_TIMER_FRAMES] | (g_ram[MM_TIMER_FRAMES + 1] << 8));
}

/* MM_GG=<code>[,<code>...] -- apply arbitrary SNES Game Genie codes to the
 * ROM image at load time. Codes are 8 chars from "DF4709156BC8A23E"
 * (dashes optional): the top byte of the decoded 32 bits is the
 * replacement value, the low 24 are the target address under a fixed bit
 * permutation. tools/gamegenie.py is the same decoder in Python, for
 * inspecting a code's target before running it.
 *
 * This covers the published codes that patch CODE rather than hold a
 * value -- "can view entire enemy map", "enemy has no attack phase" and
 * so on -- which the WRAM-freeze cheat menu can't express. */
static const char kGgAlphabet[] = "DF4709156BC8A23E";

static bool gg_decode(const char *code, uint32_t *out_addr, uint8_t *out_val) {
  uint32_t v = 0;
  int n = 0;
  for (const char *p = code; *p && n < 8; p++) {
    if (*p == '-' || *p == ' ') continue;
    char c = (char)toupper((unsigned char)*p);
    const char *q = strchr(kGgAlphabet, c);
    if (!q) return false;
    v = (v << 4) | (uint32_t)(q - kGgAlphabet);
    n++;
  }
  if (n != 8) return false;
  *out_val = (uint8_t)((v >> 24) & 0xff);
  uint32_t a = v & 0xffffff;
  *out_addr = ((a & 0x003c00) << 10) | ((a & 0x00003c) << 14) |
              ((a & 0xf00000) >> 8)  | ((a & 0x000003) << 10) |
              ((a & 0x00c000) >> 6)  | ((a & 0x0f0000) >> 12) |
              ((a & 0x0003c0) >> 6);
  return true;
}

static void apply_gamegenie(const char *spec, uint8_t *rom, uint32_t rom_size) {
  char buf[512];
  size_t len = strlen(spec);
  if (len >= sizeof(buf)) len = sizeof(buf) - 1;
  memcpy(buf, spec, len);
  buf[len] = '\0';
  for (char *tok = strtok(buf, ","); tok; tok = strtok(NULL, ",")) {
    uint32_t addr; uint8_t val;
    if (!gg_decode(tok, &addr, &val)) {
      fprintf(stderr, "gamegenie: '%s' is not a valid code\n", tok);
      continue;
    }
    uint32_t bank = (addr >> 16) & 0x7f, off = addr & 0xffff;
    if (off < 0x8000) {
      fprintf(stderr, "gamegenie: %s -> $%06X not LoROM-mappable, skipped\n", tok, addr);
      continue;
    }
    uint32_t file = bank * 0x8000 + (off - 0x8000);
    if (file >= rom_size) {
      fprintf(stderr, "gamegenie: %s -> $%06X past end of ROM, skipped\n", tok, addr);
      continue;
    }
    fprintf(stderr, "gamegenie: %s -> $%06X (file 0x%06X) $%02X -> $%02X\n",
            tok, addr, file, rom[file], val);
    rom[file] = val;
  }
}

static void parse_freeze_env(const char *spec) {
  char buf[256];
  size_t len = strlen(spec);
  if (len >= sizeof(buf)) len = sizeof(buf) - 1;
  memcpy(buf, spec, len);
  buf[len] = '\0';
  char *tok = strtok(buf, ",");
  while (tok && s_cheat_count < MM_MAX_CHEATS) {
    unsigned addr = 0, val = 0, w = 1;
    if (sscanf(tok, "%x=%x:%u", &addr, &val, &w) >= 2) {
      if (w != 2) w = 1;
      Cheat *c = &s_cheats[s_cheat_count];
      static char names[MM_MAX_CHEATS][32];
      snprintf(names[s_cheat_count], sizeof(names[0]), "FREEZE %04X", addr & 0xffff);
      c->name = names[s_cheat_count];
      c->addr = addr & 0x1ffff;
      c->value = val;
      c->width = (int)w;
      c->enabled = true;   /* an explicitly requested freeze starts on */
      c->user = true;
      s_cheat_count++;
    }
    tok = strtok(NULL, ",");
  }
}

static void apply_cheats(void) {
  for (int i = 0; i < s_cheat_count; i++) {
    Cheat *c = &s_cheats[i];
    if (!c->enabled) continue;
    g_ram[c->addr] = (uint8_t)(c->value & 0xff);
    if (c->width == 2) g_ram[(c->addr + 1) & 0x1ffff] = (uint8_t)((c->value >> 8) & 0xff);
  }
}

static void draw_menu(void) {
  const int x = 24, y = 40, w = 208;
  int h = 34 + s_cheat_count * 12;
  draw_shade(x, y, w, h, 28);
  draw_rect(x, y, w, h, 0xff40c060u, 0);
  draw_text(x + 8, y + 7, "CHEATS / MODS", 0xff80ff80u);
  draw_rect(x + 8, y + 16, w - 16, 1, 0xff2a7a40u, 1);
  for (int i = 0; i < s_cheat_count; i++) {
    int ly = y + 22 + i * 12;
    bool sel = (i == s_menu_sel);
    if (sel) draw_rect(x + 5, ly - 2, w - 10, 11, 0xff1e5c30u, 1);
    draw_text(x + 9, ly, s_cheats[i].name, sel ? 0xffffffffu : 0xffb0d0b0u);
    draw_text(x + w - 34, ly, s_cheats[i].enabled ? "ON" : "OFF",
              s_cheats[i].enabled ? 0xff60ff60u : 0xff707070u);
  }
  draw_text(x + 8, y + h - 10, "F10 CLOSE  ARROWS  ENTER TOGGLE", 0xff70a070u);
}

/* `input1_currentState` is in SERIAL order -- the order the pad shifts bits
 * out of $4016, LSB first -- not the hardware register layout.
 *
 * snes.c reverses all 16 bits and splits the result, which lands the real
 * hardware layout with the runner **unmodified**:
 *   $4218 (JOY1L) = A, X, L, R in bits 7-4, then the pad-ID bits
 *   $4219 (JOY1H) = B, Y, Select, Start, Up, Down, Left, Right
 *
 * The way it fails is worth knowing: under a wrong order the D-pad still
 * half-works, so it reads as a game bug rather than a host bug, and the
 * tempting conclusion -- that snes.c has the halves reversed -- leads to
 * patching the shared runner for an error in this file. mstan/snesrecomp PR
 * #17 added a regression test.
 *
 * The check that settles it in ten seconds: hold one direction on a fixed
 * save state and watch a cursor variable move. */
enum {
  kPad_B      = 0x0001, kPad_Y    = 0x0002, kPad_Select = 0x0004,
  kPad_Start  = 0x0008, kPad_Up   = 0x0010, kPad_Down   = 0x0020,
  kPad_Left   = 0x0040, kPad_Right = 0x0080,
  kPad_A      = 0x0100, kPad_X    = 0x0200, kPad_L      = 0x0400,
  kPad_R      = 0x0800,
};

/* HDMA per-scanline execution. The shared engine's cycle-accurate DMA path
 * (snes/dma.c) tracks $420C-enabled channels via `hdmaActive` but never
 * actually walks their tables -- only plain DMA ($420B, dma_doDma) is wired
 * up. A per-line table-walk implementation exists in the shared runtime
 * (common_rtl.c's SimpleHdma_Init/DoLine), but it's written for the
 * AOT/decompiled recomp path (raw host pointers into its own g_ram, which
 * would collide with this file's g_ram if common_rtl.c were linked in) and
 * this interpreter-only project never calls it anyway, so every HDMA-driven
 * effect would silently never apply -- this was found and fixed the same
 * way in SimCitySNESRecomp (see its docs/INVESTIGATION_hdma.md); it's a
 * shared-runtime gap, not specific to that game's ROM, so it's ported here
 * proactively rather than waiting to rediscover it against this ROM. Uses
 * the same snes_read/snes_writeBBus bus primitives dma.c's own plain-DMA
 * path already uses (see dma_transferByte), so it works uniformly for
 * WRAM- or ROM-sourced tables without needing raw host pointers. */
typedef struct {
  bool active;
  uint8_t bank;       /* bank of the table pointer (and, in direct mode, the data) */
  uint16_t addr;       /* current table read pointer */
  uint8_t repCount;
  uint8_t mode;         /* dc->mode (bits 0-2) | 0x40 if indirect */
  uint8_t ppuAddr;      /* B-bus dest offset, $00-$3f */
  uint8_t indirBank;
  uint16_t indirAddr;    /* current indirect data pointer (mode & 0x40 only) */
} HdmaChanState;
static HdmaChanState s_hdma[8];

static unsigned s_hdma_mask = 0xff;   /* MM_HDMA_MASK: diagnostic channel gate */

static void hdma_init_channel(HdmaChanState *c, const DmaChannel *dc) {
  if (!dc->hdmaActive || !(s_hdma_mask & (1u << (unsigned)(c - s_hdma)))) {
    c->active = false; return;
  }
  c->active = true;
  c->bank = dc->aBank;
  c->addr = dc->aAdr;
  c->repCount = 0;
  c->mode = (uint8_t)(dc->mode | (dc->indirect ? 0x40 : 0));
  c->ppuAddr = dc->bAdr;
  c->indirBank = dc->indBank;
  if (s_scroll_trace && s_frames >= s_scroll_trace_from && s_frames < s_scroll_trace_until) {
    char t[64]; int n = 0;
    for (int i = 0; i < 8; i++)
      n += snprintf(t + n, sizeof(t) - (size_t)n, " %02x",
                    snes_read(g_snes, ((uint32_t)c->bank << 16) | (uint16_t)(c->addr + i)));
    fprintf(stderr, "[hdma f=%llu] ch latch: table=%02x:%04x mode=%02x%s dest=$21%02x indbank=%02x table:%s\n",
            (unsigned long long)s_frames, c->bank, c->addr, (unsigned)(c->mode & 7),
            (c->mode & 0x40) ? " indirect" : " direct", c->ppuAddr, c->indirBank, t);
  }
}

static void hdma_do_line(HdmaChanState *c) {
  static const uint8_t kBAdrOffsets[8][4] = {
    {0, 0, 0, 0}, {0, 1, 0, 1}, {0, 0, 0, 0}, {0, 0, 1, 1},
    {0, 1, 2, 3}, {0, 1, 0, 1}, {0, 0, 0, 0}, {0, 0, 1, 1},
  };
  static const uint8_t kTransferLength[8] = { 1, 2, 2, 4, 4, 4, 2, 4 };

  if (!c->active) return;
  bool do_transfer = false;
  if ((c->repCount & 0x7f) == 0) {
    c->repCount = snes_read(g_snes, ((uint32_t)c->bank << 16) | c->addr);
    c->addr++;
    if (c->repCount == 0) { c->active = false; return; }
    if (c->mode & 0x40) {
      uint8_t lo = snes_read(g_snes, ((uint32_t)c->bank << 16) | c->addr); c->addr++;
      uint8_t hi = snes_read(g_snes, ((uint32_t)c->bank << 16) | c->addr); c->addr++;
      c->indirAddr = (uint16_t)(lo | (hi << 8));
    }
    do_transfer = true;
  }
  if (do_transfer || (c->repCount & 0x80)) {
    int len = kTransferLength[c->mode & 7];
    for (int j = 0; j < len; j++) {
      uint8_t val;
      if (c->mode & 0x40) {
        val = snes_read(g_snes, ((uint32_t)c->indirBank << 16) | c->indirAddr);
        c->indirAddr++;
      } else {
        val = snes_read(g_snes, ((uint32_t)c->bank << 16) | c->addr);
        c->addr++;
      }
      uint8_t reg = (uint8_t)(c->ppuAddr + kBAdrOffsets[c->mode & 7][j]);
      if (s_scroll_trace && s_frames >= s_scroll_trace_from && s_frames < s_scroll_trace_until)
        fprintf(stderr, "[hdma f=%llu v=%3d] $21%02x <- %02x  (hdr=%02x ind=%02x:%04x)\n",
                (unsigned long long)s_frames, g_snes->vPos, reg, val,
                c->repCount, c->indirBank, (unsigned)(c->indirAddr - 1));
      snes_writeBBus(g_snes, reg, val);
    }
  }
  c->repCount--;
}

/* ── accurate H/V position driver, ported from snesrecomp/cosim/ref_driver.c
 * (the framework's own game-neutral reference frame loop) ──────────────── */
/* ── MM_PPU_PROFILE: what this game actually asks the PPU to do ───────────
 *
 * Groundwork for a native renderer (see docs/RENDERER.md). A renderer that
 * draws the game's *intent* -- tilemaps, tiles, palettes, sprites, scroll --
 * instead of emulating scanlines only has to implement the PPU features this
 * particular ROM uses. That is a measurable question, and guessing at it is
 * how you end up writing a mode-7 path for a game that never leaves mode 1.
 *
 * So this samples the PPU once per frame, at the end of the frame when the
 * registers hold what was used to draw it, and accumulates:
 *
 *   - every distinct BG mode, with how many frames used it
 *   - per BG layer: tilemap base and size, tile base, big-tile flag, and the
 *     observed scroll range
 *   - main/sub screen layer enables, seen as a set
 *   - sprite size selection and base, plus how many OAM slots are actually
 *     on-screen (a parked sprite sits at Y=$E0)
 *   - colour-math, window, mosaic and mode-7 usage -- each as a yes/no with a
 *     frame count, because "never used" is the most valuable answer a
 *     renderer can get
 *   - which HDMA channels ran and which B-bus register each targeted, since
 *     per-scanline register writes are the one thing a naive
 *     draw-the-whole-frame renderer cannot express
 *
 * Zero cost when the variable is unset.
 */
#define MM_PROF_MAX_HDMA 8
typedef struct {
  uint64_t frames;
  uint32_t bgmode_frames[8];
  uint8_t  bgmode_bg3prio[8];
  /* per layer, per observed config: a small set is enough for one game */
  uint16_t tilemap_adr[4][8];
  uint8_t  tilemap_size[4][8];
  int      tilemap_n[4];
  uint16_t tile_adr[4][8];
  int      tile_n[4];
  uint16_t hscroll_min[4], hscroll_max[4];
  uint16_t vscroll_min[4], vscroll_max[4];
  uint8_t  main_masks[16], sub_masks[16];
  int      main_n, sub_n;
  uint8_t  obsel_vals[8];
  int      obsel_n;
  uint32_t sprites_visible_max;
  uint64_t sprites_visible_sum;
  uint32_t frames_colormath, frames_window, frames_mosaic, frames_mode7;
  uint32_t frames_interlace, frames_overscan, frames_bigtiles[4];
  uint32_t hdma_chan_frames[8];
  uint8_t  hdma_bbus[8][MM_PROF_MAX_HDMA];
  int      hdma_bbus_n[8];
  uint32_t cgram_writes, vram_writes;
} MmPpuProfile;
static MmPpuProfile s_prof;
static bool s_prof_on;
static const char *s_frame_export_dir;
static uint64_t s_frame_export_at;
static uint8_t s_prof_hdma_seen[8];

static void prof_add_u16(uint16_t *set, int *n, int cap, uint16_t v) {
  for (int i = 0; i < *n; i++) if (set[i] == v) return;
  if (*n < cap) set[(*n)++] = v;
}
static void prof_add_u8(uint8_t *set, int *n, int cap, uint8_t v) {
  for (int i = 0; i < *n; i++) if (set[i] == v) return;
  if (*n < cap) set[(*n)++] = v;
}

static void ppu_profile_sample(void) {
  Ppu *p = g_ppu;
  Snes *sn = g_snes;
  if (!p || !sn) return;
  s_prof.frames++;

  const uint8_t mode = (uint8_t)(p->bgmode & 7);
  s_prof.bgmode_frames[mode]++;
  if (p->bgmode & 0x08) s_prof.bgmode_bg3prio[mode] = 1;

  for (int i = 0; i < 4; i++) {
    /* bgXsc: bits 7..2 = tilemap base in 1K words, bits 1..0 = size */
    prof_add_u16(s_prof.tilemap_adr[i], &s_prof.tilemap_n[i], 8,
                 (uint16_t)((p->bgXsc[i] & 0xFC) << 8));
    s_prof.tilemap_size[i][0] |= (uint8_t)(1u << (p->bgXsc[i] & 3));
    /* bgTileAdr packs two nibbles per pair of layers */
    prof_add_u16(s_prof.tile_adr[i], &s_prof.tile_n[i], 8,
                 (uint16_t)(((p->bgTileAdr >> (i * 4)) & 0xF) << 12));
    uint16_t h = p->hScroll[i], v = p->vScroll[i];
    if (s_prof.frames == 1) {
      s_prof.hscroll_min[i] = s_prof.hscroll_max[i] = h;
      s_prof.vscroll_min[i] = s_prof.vscroll_max[i] = v;
    } else {
      if (h < s_prof.hscroll_min[i]) s_prof.hscroll_min[i] = h;
      if (h > s_prof.hscroll_max[i]) s_prof.hscroll_max[i] = h;
      if (v < s_prof.vscroll_min[i]) s_prof.vscroll_min[i] = v;
      if (v > s_prof.vscroll_max[i]) s_prof.vscroll_max[i] = v;
    }
    if (PPU_bigTiles(p, i)) s_prof.frames_bigtiles[i]++;
  }

  prof_add_u8(s_prof.main_masks, &s_prof.main_n, 16, p->screenEnabled[0]);
  prof_add_u8(s_prof.sub_masks,  &s_prof.sub_n,  16, p->screenEnabled[1]);
  prof_add_u8(s_prof.obsel_vals, &s_prof.obsel_n, 8, p->obsel);

  /* $2106: low nibble enables per layer, high nibble is the size. A size of
   * 0 is no mosaic at all, however many enable bits are set. */
  if ((p->mosaic & 0x0F) && (p->mosaic >> 4)) s_prof.frames_mosaic++;
  if (p->cgadsub & 0x3F) s_prof.frames_colormath++;
  if (p->screenWindowed[0] || p->screenWindowed[1]) s_prof.frames_window++;
  if (mode == 7) s_prof.frames_mode7++;
  if (p->frameInterlace) s_prof.frames_interlace++;
  if (p->frameOverscan) s_prof.frames_overscan++;

  /* How many OAM slots are actually on screen. Oam_ParkEntries writes
   * $E000 to a slot to retire it, so Y == $E0 is "not drawn". */
  uint32_t visible = 0;
  for (int i = 0; i < 128; i++) {
    uint16_t xy = p->oam[i];
    if (((xy >> 8) & 0xFF) != 0xE0) visible++;
  }
  if (visible > s_prof.sprites_visible_max) s_prof.sprites_visible_max = visible;
  s_prof.sprites_visible_sum += visible;

  for (int c = 0; c < 8; c++) {
    if (!s_prof_hdma_seen[c]) continue;
    s_prof.hdma_chan_frames[c]++;
    s_prof_hdma_seen[c] = 0;
  }
}

/* Called once per scanline. Channel enables come and go within a frame, so a
 * single end-of-frame look misses them -- see ppu_profile_sample. */
static void ppu_profile_scanline(void) {
  Snes *sn = g_snes;
  if (!sn || !sn->dma) return;
  for (int c = 0; c < 8; c++) {
    if (!sn->dma->channel[c].hdmaActive) continue;
    s_prof_hdma_seen[c] = 1;
    prof_add_u8(s_prof.hdma_bbus[c], &s_prof.hdma_bbus_n[c], MM_PROF_MAX_HDMA,
                sn->dma->channel[c].bAdr);
  }
}

static const char *prof_bbus_name(uint8_t b) {
  switch (b) {
    case 0x00: return "$2100 INIDISP";
    case 0x01: return "$2101 OBSEL";
    case 0x02: return "$2102 OAMADD";
    case 0x04: return "$2104 OAMDATA";
    case 0x05: return "$2105 BGMODE";
    case 0x06: return "$2106 MOSAIC";
    case 0x07: case 0x08: case 0x09: case 0x0A: return "$210x BGnSC";
    case 0x0B: case 0x0C: return "$210x BGnNBA";
    case 0x0D: case 0x0F: case 0x11: case 0x13: return "$21xx BGnHOFS";
    case 0x0E: case 0x10: case 0x12: case 0x14: return "$21xx BGnVOFS";
    case 0x15: return "$2115 VMAIN";
    case 0x16: return "$2116 VMADD";
    case 0x18: return "$2118 VMDATA";
    case 0x1A: return "$211A M7SEL";
    case 0x1B: case 0x1C: case 0x1D: case 0x1E: return "$211x M7 matrix";
    case 0x21: return "$2121 CGADD";
    case 0x22: return "$2122 CGDATA";
    case 0x23: case 0x24: case 0x25: return "$212x window mask";
    case 0x26: case 0x27: case 0x28: case 0x29: return "$212x window pos";
    case 0x2A: return "$212A WBGLOG";
    case 0x2C: return "$212C TM";
    case 0x2D: return "$212D TS";
    case 0x2E: return "$212E TMW";
    case 0x2F: return "$212F TSW";
    case 0x30: return "$2130 CGWSEL";
    case 0x31: return "$2131 CGADSUB";
    case 0x32: return "$2132 COLDATA";
    default:   return "?";
  }
}

static void ppu_profile_report(void) {
  if (!s_prof_on || !s_prof.frames) return;
  const double f = (double)s_prof.frames;
  fprintf(stderr, "\n=== MM_PPU_PROFILE over %llu frame(s) ===\n",
          (unsigned long long)s_prof.frames);

  fprintf(stderr, "BG modes used:");
  for (int m = 0; m < 8; m++)
    if (s_prof.bgmode_frames[m])
      fprintf(stderr, "  mode %d x%u%s", m, s_prof.bgmode_frames[m],
              s_prof.bgmode_bg3prio[m] ? " (BG3 prio seen)" : "");
  fprintf(stderr, "\n\n");

  for (int i = 0; i < 4; i++) {
    fprintf(stderr, "BG%d  tilemap:", i + 1);
    for (int k = 0; k < s_prof.tilemap_n[i]; k++)
      fprintf(stderr, " $%04X", s_prof.tilemap_adr[i][k]);
    fprintf(stderr, "   size:");
    for (int b = 0; b < 4; b++)
      if (s_prof.tilemap_size[i][0] & (1u << b))
        fprintf(stderr, " %s", (const char *[]){"32x32","64x32","32x64","64x64"}[b]);
    fprintf(stderr, "   tiles:");
    for (int k = 0; k < s_prof.tile_n[i]; k++)
      fprintf(stderr, " $%04X", s_prof.tile_adr[i][k]);
    fprintf(stderr, "   scroll H %u..%u V %u..%u%s\n",
            s_prof.hscroll_min[i], s_prof.hscroll_max[i],
            s_prof.vscroll_min[i], s_prof.vscroll_max[i],
            s_prof.frames_bigtiles[i] ? "   16x16 tiles" : "");
  }

  fprintf(stderr, "\nmain screen layer masks:");
  for (int k = 0; k < s_prof.main_n; k++) fprintf(stderr, " %02X", s_prof.main_masks[k]);
  fprintf(stderr, "\nsub  screen layer masks:");
  for (int k = 0; k < s_prof.sub_n; k++) fprintf(stderr, " %02X", s_prof.sub_masks[k]);
  fprintf(stderr, "\nOBSEL values:");
  for (int k = 0; k < s_prof.obsel_n; k++) fprintf(stderr, " %02X", s_prof.obsel_vals[k]);
  fprintf(stderr, "   sprites on screen: max %u, mean %.1f\n",
          s_prof.sprites_visible_max, (double)s_prof.sprites_visible_sum / f);

  fprintf(stderr, "\nfeature usage (frames, %% of total):\n");
  struct { const char *n; uint32_t v; } feats[] = {
    {"colour math", s_prof.frames_colormath},
    {"windowing",   s_prof.frames_window},
    {"mosaic",      s_prof.frames_mosaic},
    {"mode 7",      s_prof.frames_mode7},
    {"interlace",   s_prof.frames_interlace},
    {"overscan",    s_prof.frames_overscan},
  };
  for (unsigned i = 0; i < sizeof(feats) / sizeof(feats[0]); i++)
    fprintf(stderr, "  %-12s %8u  %5.1f%%%s\n", feats[i].n, feats[i].v,
            100.0 * feats[i].v / f, feats[i].v ? "" : "   <- never used");

  fprintf(stderr, "\nHDMA channels:\n");
  int any_hdma = 0;
  for (int c = 0; c < 8; c++) {
    if (!s_prof.hdma_chan_frames[c]) continue;
    any_hdma = 1;
    fprintf(stderr, "  ch%d  %u frame(s)  targets:", c, s_prof.hdma_chan_frames[c]);
    for (int k = 0; k < s_prof.hdma_bbus_n[c]; k++)
      fprintf(stderr, " %s", prof_bbus_name(s_prof.hdma_bbus[c][k]));
    fprintf(stderr, "\n");
  }
  if (!any_hdma) fprintf(stderr, "  none -- no per-scanline register writes at all\n");
}


/* ── MM_FRAME_EXPORT: a whole frame's draw state, for renderer work ───────
 *
 * A native renderer (docs/RENDERER.md) is developed against captures, not
 * against a running emulator: you want to iterate on the drawing code without
 * a ROM in the loop, and you want a fixed input you can diff against.
 *
 * MM_FRAME_EXPORT=<dir> [MM_FRAME_EXPORT_AT=<frame>] writes, for that frame:
 *
 *   vram.bin    0x8000 words, little-endian -- tiles and tilemaps both
 *   cgram.bin   256 BGR555 entries, little-endian
 *   oam.bin     512 bytes of low OAM followed by the 32-byte high table
 *   frame.json  every PPU register that affects the picture, decoded
 *   frame.ppm   what the emulated PPU produced, as the reference image
 *
 * frame.json is the interesting one: it is the renderer's actual input. The
 * binaries are raw because any renderer will want to slice them its own way.
 */
static bool write_ppm(const char *path);   /* defined below; the reference image */

static bool export_bin(const char *dir, const char *name, const void *data, size_t n) {
  char path[512];
  snprintf(path, sizeof(path), "%s/%s", dir, name);
  FILE *f = fopen(path, "wb");
  if (!f) { fprintf(stderr, "frame export: cannot write %s\n", path); return false; }
  bool ok = fwrite(data, 1, n, f) == n;
  return (fclose(f) == 0) && ok;
}

static void frame_export(const char *dir) {
  Ppu *p = g_ppu;
  if (!p) return;

  export_bin(dir, "vram.bin", p->vram, sizeof(p->vram));
  export_bin(dir, "cgram.bin", p->cgram, sizeof(p->cgram));
  { /* low OAM is 128 x 4 bytes held as 256 words; high table is separate */
    uint8_t oam[512 + 32];
    for (int i = 0; i < 256; i++) {
      oam[i * 2 + 0] = (uint8_t)(p->oam[i] & 0xFF);
      oam[i * 2 + 1] = (uint8_t)(p->oam[i] >> 8);
    }
    memcpy(oam + 512, p->highOam, 32);
    export_bin(dir, "oam.bin", oam, sizeof(oam));
  }
  { char path[512];
    snprintf(path, sizeof(path), "%s/frame.ppm", dir);
    write_ppm(path); }

  char path[512];
  snprintf(path, sizeof(path), "%s/frame.json", dir);
  FILE *f = fopen(path, "w");
  if (!f) { fprintf(stderr, "frame export: cannot write %s\n", path); return; }
  const uint8_t mode = (uint8_t)(p->bgmode & 7);
  fprintf(f, "{\n");
  fprintf(f, "  \"frame\": %llu,\n", (unsigned long long)s_frames);
  fprintf(f, "  \"screen\": { \"width\": %d, \"height\": %d, \"extra_per_side\": %d },\n",
          kVideoWidth, kVideoHeight, s_ws_extra);
  fprintf(f, "  \"inidisp\": { \"brightness\": %d, \"forced_blank\": %s },\n",
          p->inidisp & 0x0F, (p->inidisp & 0x80) ? "true" : "false");
  fprintf(f, "  \"bgmode\": %d,\n  \"bg3_priority\": %s,\n",
          mode, (p->bgmode & 0x08) ? "true" : "false");
  fprintf(f, "  \"mosaic\": { \"layers\": %d, \"size\": %d },\n",
          p->mosaic & 0x0F, (p->mosaic >> 4) + 1);
  fprintf(f, "  \"layers\": [\n");
  for (int i = 0; i < 4; i++) {
    fprintf(f,
            "    { \"bg\": %d, \"tilemap_word_addr\": %u, \"tilemap_wide\": %s, "
            "\"tilemap_tall\": %s, \"tile_word_addr\": %u, \"big_tiles\": %s, "
            "\"h_scroll\": %u, \"v_scroll\": %u, \"on_main\": %s, \"on_sub\": %s }%s\n",
            i + 1,
            (unsigned)((p->bgXsc[i] & 0xFC) << 8),
            (p->bgXsc[i] & 1) ? "true" : "false",
            (p->bgXsc[i] & 2) ? "true" : "false",
            (unsigned)(((p->bgTileAdr >> (i * 4)) & 0xF) << 12),
            PPU_bigTiles(p, i) ? "true" : "false",
            p->hScroll[i], p->vScroll[i],
            (p->screenEnabled[0] & (1 << i)) ? "true" : "false",
            (p->screenEnabled[1] & (1 << i)) ? "true" : "false",
            i == 3 ? "" : ",");
  }
  fprintf(f, "  ],\n");
  fprintf(f, "  \"obj\": { \"obsel\": %u, \"name_base_word\": %u, "
             "\"name_select_word\": %u, \"size_sel\": %u, \"on_main\": %s, "
             "\"on_sub\": %s },\n",
          p->obsel, (unsigned)((p->obsel & 7) << 13),
          /* $2101 bits 4-3 select where the SECOND 256-tile page lives, as
           * (n + 1) << 12 words past the base -- not n << 12. Tiles $100 and
           * up are fetched from there. */
          (unsigned)(((((p->obsel >> 3) & 3) + 1)) << 12), (unsigned)(p->obsel >> 5),
          (p->screenEnabled[0] & 0x10) ? "true" : "false",
          (p->screenEnabled[1] & 0x10) ? "true" : "false");
  fprintf(f, "  \"color_math\": { \"cgwsel\": %u, \"cgadsub\": %u, "
             "\"fixed_color_bgr555\": %u, \"enabled\": %s },\n",
          p->cgwsel, p->cgadsub, p->fixedColor,
          (p->cgadsub & 0x3F) ? "true" : "false");
  fprintf(f, "  \"window\": { \"w1_left\": %u, \"w1_right\": %u, \"w2_left\": %u, "
             "\"w2_right\": %u, \"logic\": %u, \"main_windowed\": %u, "
             "\"sub_windowed\": %u },\n",
          p->window1left, p->window1right, p->window2left, p->window2right,
          p->wbgobjlog, p->screenWindowed[0], p->screenWindowed[1]);
  fprintf(f, "  \"interlace\": %s,\n  \"overscan\": %s\n",
          p->frameInterlace ? "true" : "false",
          p->frameOverscan ? "true" : "false");
  fprintf(f, "}\n");
  fclose(f);
  fprintf(stderr, "frame export: wrote frame %llu to %s\n",
          (unsigned long long)s_frames, dir);
}


/* ── variable widescreen, headless ──────────────────────────────────────────
 * MM_AR_ORACLE=1       only BG1 and BG2 are drawn, and every battlefield pixel
 *                      of the native view is compared against src/mm_renderer.c's
 *                      reconstruction at the same world position; the count
 *                      is printed at exit. The reconstruction is only trusted
 *                      for the margins because it is pixel-exact where it can
 *                      be checked.
 * MM_AR_WIDTH=<px>     build a canvas that wide around the native view (top
 *                      left) and write it with MM_AR_DUMP_DIR/_INTERVAL. */
static MmRenderer s_ar;
static int s_ar_oracle, s_ar_on;
static void ar_report(void) {
  if (s_ar_oracle)
    fprintf(stderr, "[ar-oracle] %llu of %llu battlefield pixels match (%.4f%%)\n",
            (unsigned long long)s_ar.oracle_matches, (unsigned long long)s_ar.oracle_pixels,
            s_ar.oracle_pixels ? 100.0 * s_ar.oracle_matches / s_ar.oracle_pixels : 0.0);
}
static void ar_line(int line) {
  const uint32_t *row = (const uint32_t *)(s_video_pixels + (size_t)line * kVideoPitch);
  if (s_ar_oracle) MmRendererOracle(&s_ar, g_ppu, g_ram, line, row);
  if (s_ar_on) MmRendererLine(&s_ar, g_ppu, g_ram, line, row);
}

static void handle_pos_stuff(void) {
  Snes *snes = g_snes;
  Interp816 *cpu = g_cpu;
  if (snes->autoJoyTimer)
    snes->autoJoyTimer = snes->autoJoyTimer <= 2 ? 0 : (uint16_t)(snes->autoJoyTimer - 2);

  if (snes->vIrqEnabled && snes->hIrqEnabled) {
    if (snes->vPos == (snes->vTimer + 1) && snes->hPos == (4 * snes->hTimer)) {
      snes->inIrq = true; cpu->irqWanted = true;
    }
  } else if (snes->vIrqEnabled && !snes->hIrqEnabled) {
    if (snes->vPos == (snes->vTimer + 1) && snes->hPos == 1024) {
      snes->inIrq = true; cpu->irqWanted = true;
    }
  } else if (!snes->vIrqEnabled && snes->hIrqEnabled) {
    if (snes->hPos == (4 * snes->hTimer)) { snes->inIrq = true; cpu->irqWanted = true; }
  }

  if (snes->hPos == 0) {
    bool startingVblank = false;
    if (snes->vPos <= kVideoHeight) {
      ppu_runLine(g_ppu, snes->vPos);
      if (snes->vPos == 0) MmNativeFrame(g_ppu);
      if (snes->vPos >= 1 && (s_ar_on || s_ar_oracle)) ar_line(snes->vPos - 1);
    }
    if (snes->vPos == 0) {
      snes->inVblank = false; snes->inNmi = false;
      /* Real "HDMA init": (re)latch each currently-enabled channel's table
       * pointer once per frame, from whatever the game's own $420C write
       * last set. */
      for (int i = 0; i < 8; i++)
        hdma_init_channel(&s_hdma[i], &snes->dma->channel[i]);
    } else if (snes->vPos == 225) {
      startingVblank = !ppu_checkOverscan(g_ppu);
    } else if (snes->vPos == 240) {
      if (!snes->inVblank) startingVblank = true;
    }
    if (startingVblank) {
      ppu_handleVblank(g_ppu);
      snes->inVblank = true;
      snes->inNmi = true;
      if (snes->nmiEnabled) { cpu->nmiWanted = true; s_nmi_requests++; }
      if (snes->autoJoyRead) snes->autoJoyTimer = 4224;
    }
  } else if (snes->hPos == 1024) {
    if (!snes->inVblank) {
      dma_cycle(snes->dma);
      /* Per-line HDMA transfer, same timing as plain-DMA continuation
       * above: this fires during the current line's hblank, so the values
       * it writes take effect starting with the *next* line's render, at
       * this loop's hPos==0 branch. */
      for (int i = 0; i < 8; i++) hdma_do_line(&s_hdma[i]);
    }
  }

  snes->hPos += 2;
  if (snes->hPos == 1364) {
    snes->hPos = 0;
    snes->vPos++;
    if (s_prof_on) ppu_profile_scanline();
    if (snes->vPos == 262) {
      snes->vPos = 0;
      s_frames++;
      if (s_prof_on) ppu_profile_sample();
      if (s_frame_export_dir && s_frames == s_frame_export_at) {
        frame_export(s_frame_export_dir);
        s_frame_export_dir = NULL;   /* one frame is the point */
      }
      if (s_scroll_trace) {
        if (s_frames > s_scroll_trace_from && s_frames <= s_scroll_trace_until) {
          char sum[128]; int n = 0;
          for (int i = 0; i < 8; i++)
            n += snprintf(sum + n, sizeof(sum) - (size_t)n, " %04x:%u",
                          0x210d + i, s_scroll_writes[i]);
          fprintf(stderr, "[scroll f=%llu] writes/frame:%s\n",
                  (unsigned long long)(s_frames - 1), sum);
        }
        memset(s_scroll_writes, 0, sizeof(s_scroll_writes));
      }
      { const char *fbt = getenv("MM_FRAME_BANK_TRACE");
        if (fbt && *fbt) {
          static uint64_t s_fbt_start, s_fbt_end;
          static bool s_fbt_parsed;
          if (!s_fbt_parsed) {
            sscanf(fbt, "%llu,%llu", (unsigned long long *)&s_fbt_start, (unsigned long long *)&s_fbt_end);
            s_fbt_parsed = true;
          }
          if (s_frames >= s_fbt_start && s_frames <= s_fbt_end)
            fprintf(stderr, "[framebank f=%llu] k=%02x pc=%04x\n",
                    (unsigned long long)s_frames, g_cpu->k, g_cpu->pc);
        }
      }
    }
  }
}

/* ── MM_MX_CENSUS: entry/exit register widths per subroutine ──────────────
 *
 * The recompiler needs two width facts per function, and gets both from the
 * bank cfgs rather than from the bytes:
 *
 *   entry_mx:M,X  which of the four M/X variants to AOT-compile. Declaring
 *                 this wrong is a throughput mistake -- the emitted alias
 *                 switches on the runtime flags and routes any width it has
 *                 no body for to interp_tier_dispatch -- so a wrong guess
 *                 just means that address always runs interpreted.
 *   exit_mx:M,X   for a callee that SEP/REPs without restoring. Without the
 *                 annotation the decoder resumes the *caller* at the wrong
 *                 width, mis-decodes operand sizes from there, and
 *                 synthesises phantom branch targets at mid-instruction
 *                 bytes. That one is a correctness bug in generated code.
 *
 * Both are observable here, because this host steps one opcode at a time and
 * can see the full interpreter state either side of a call. The census
 * auto-discovers targets from JSR/JSL rather than taking an address list, so
 * it also reports functions not yet declared in any cfg -- which is how you
 * find the next batch of AOT roots.
 *
 * Matching a return to its call uses SP rather than a PC list: JSR pushes 2
 * bytes and JSL 3, so at the callee's first opcode SP already sits below the
 * pushed return address, and the matching RTS/RTL is the one that executes
 * with SP back at that exact value. Anything that leaves with SP above it
 * (a tail JMP through a dispatcher, a stack-fixup exit) is counted
 * separately as an abnormal exit instead of being silently attributed to
 * the wrong frame.
 *
 * SimCity's equivalent tooling learned two things worth repeating: rank by
 * how long a site was live rather than by raw hit count, and check an
 * address is reachable from an available save state before concluding
 * anything from a zero. See docs/PHASE2_AOT.md.
 */
#define MM_MX_MAX_SITES 2048
#define MM_MX_STACK_MAX 64
typedef struct {
  uint32_t pc24;
  uint32_t entry_mx_hits[4];  /* indexed (m<<1)|x */
  uint32_t pair_hits[16];     /* indexed (entry_mx<<2)|exit_mx */
  uint32_t abnormal_hits[4];  /* by entry_mx: left without a matching RTS/RTL */
  uint32_t calls_jsl;
  uint32_t calls_jsr;
} MxSite;
static MxSite s_mx_sites[MM_MX_MAX_SITES];
static int s_mx_site_count;
static uint32_t s_mx_overflow;
static bool s_mx_census_on;
static uint64_t s_mx_start_frame;
static struct { int site; uint16_t entry_sp; uint8_t entry_mx; } s_mx_stack[MM_MX_STACK_MAX];
static int s_mx_depth;
static uint32_t s_mx_depth_overflow;
static int s_mx_pending_call;   /* 2 after a JSR, 3 after a JSL, 0 otherwise */

/* Indirect-JMP landings. The call census above cannot see the per-screen
 * handlers at all: this game reaches them through `JMP (table,X)`, which
 * pushes nothing and returns nothing, so there is no call to observe. They
 * are exactly the entries static analysis also can't follow, which is why
 * recomp/bank00.cfg has to declare them by hand -- so watch the landings
 * directly and let the census find them too.
 *
 * Recorded separately from calls because they are a different fact: an entry
 * width with no return contract. A cfg root still wants the width. */
#define MM_MX_MAX_DISPATCH 512
typedef struct {
  uint32_t pc24;          /* where execution landed */
  uint32_t site_pc24;     /* the JMP that sent it there (last one seen) */
  uint32_t mx_hits[4];
  uint8_t  kind;          /* opcode: 6c / 7c / dc */
} MxDispatch;
static MxDispatch s_mx_disp[MM_MX_MAX_DISPATCH];
static int s_mx_disp_count;
static uint32_t s_mx_disp_overflow;
static uint8_t s_mx_pending_jmp;      /* opcode of an indirect JMP just seen */
static uint32_t s_mx_pending_jmp_site;
static const uint8_t *s_rom_image;
static uint32_t s_rom_image_size;

/* Side-effect-free opcode peek. Restricted to the LoROM ROM window so it can
 * read the image directly and never touch a device register (snes_read on
 * $4212/$4016 advances state -- see interp_bridge.c's bridge_continuous_read
 * for why that matters). Returns 0 for anything outside it; 0 is BRK, which
 * is neither a call nor a return, so an unmapped PC just doesn't participate. */
static uint8_t rom_peek_opcode(uint8_t bank, uint16_t pc) {
  if (!s_rom_image || pc < 0x8000 || (bank & 0x7f) > 0x3f) return 0;
  uint32_t file = (uint32_t)(bank & 0x7f) * 0x8000u + (uint32_t)(pc - 0x8000u);
  return file < s_rom_image_size ? s_rom_image[file] : 0;
}

static int mx_site_find(uint32_t pc24) {
  int lo = 0, hi = s_mx_site_count;
  while (lo < hi) {
    int mid = (lo + hi) / 2;
    if (s_mx_sites[mid].pc24 < pc24) lo = mid + 1; else hi = mid;
  }
  if (lo < s_mx_site_count && s_mx_sites[lo].pc24 == pc24) return lo;
  if (s_mx_site_count >= MM_MX_MAX_SITES) { s_mx_overflow++; return -1; }
  memmove(&s_mx_sites[lo + 1], &s_mx_sites[lo],
          (size_t)(s_mx_site_count - lo) * sizeof(s_mx_sites[0]));
  memset(&s_mx_sites[lo], 0, sizeof(s_mx_sites[0]));
  s_mx_sites[lo].pc24 = pc24;
  s_mx_site_count++;
  for (int i = 0; i < s_mx_depth; i++) if (s_mx_stack[i].site >= lo) s_mx_stack[i].site++;
  return lo;
}

static int mx_disp_find(uint32_t pc24) {
  for (int i = 0; i < s_mx_disp_count; i++)
    if (s_mx_disp[i].pc24 == pc24) return i;
  if (s_mx_disp_count >= MM_MX_MAX_DISPATCH) { s_mx_disp_overflow++; return -1; }
  memset(&s_mx_disp[s_mx_disp_count], 0, sizeof(s_mx_disp[0]));
  s_mx_disp[s_mx_disp_count].pc24 = pc24;
  return s_mx_disp_count++;
}

/* Called once per opcode, before it executes. */
static void mx_census_step(const Interp816 *cpu) {
  const uint32_t pc24 = ((uint32_t)cpu->k << 16) | cpu->pc;
  const uint8_t mx = (uint8_t)(((cpu->mf & 1) << 1) | (cpu->xf & 1));
  const uint8_t op = rom_peek_opcode(cpu->k, cpu->pc);

  /* A return whose SP matches an open frame closes it, and the widths in
   * effect right now are that function's exit widths. Loop, because a
   * single RTL can close a frame that a tail-called sibling opened at the
   * same SP. */
  if (op == 0x60 || op == 0x6b) {  /* RTS / RTL */
    while (s_mx_depth > 0 && s_mx_stack[s_mx_depth - 1].entry_sp == cpu->sp) {
      const int site = s_mx_stack[s_mx_depth - 1].site;
      const uint8_t emx = s_mx_stack[s_mx_depth - 1].entry_mx;
      s_mx_depth--;
      if (site >= 0) s_mx_sites[site].pair_hits[(emx << 2) | mx]++;
      break;  /* one return closes one frame */
    }
  }
  /* Frames whose SP the program has already unwound past never returned
   * normally. Retire them so they can't absorb an unrelated later return. */
  while (s_mx_depth > 0 && (uint16_t)cpu->sp > s_mx_stack[s_mx_depth - 1].entry_sp) {
    const int site = s_mx_stack[s_mx_depth - 1].site;
    const uint8_t emx = s_mx_stack[s_mx_depth - 1].entry_mx;
    s_mx_depth--;
    if (site >= 0) s_mx_sites[site].abnormal_hits[emx]++;
  }

  /* Retire pending landings BEFORE looking at this opcode. Getting that order
   * wrong silently loses entries whose very first instruction is itself a
   * call or an indirect jump -- the pending flag would be overwritten and the
   * landing never recorded. */
  if (s_mx_pending_call) {
    const int width = s_mx_pending_call;
    s_mx_pending_call = 0;
    const int site = mx_site_find(pc24);
    if (site >= 0) {
      s_mx_sites[site].entry_mx_hits[mx]++;
      if (width == 3) s_mx_sites[site].calls_jsl++; else s_mx_sites[site].calls_jsr++;
    }
    if (s_mx_depth < MM_MX_STACK_MAX) {
      s_mx_stack[s_mx_depth].site = site;
      s_mx_stack[s_mx_depth].entry_sp = (uint16_t)cpu->sp;
      s_mx_stack[s_mx_depth].entry_mx = mx;
      s_mx_depth++;
    } else {
      s_mx_depth_overflow++;
    }
  }
  if (s_mx_pending_jmp) {
    const uint8_t kind = s_mx_pending_jmp;
    s_mx_pending_jmp = 0;
    const int d = mx_disp_find(pc24);
    if (d >= 0) {
      s_mx_disp[d].mx_hits[mx]++;
      s_mx_disp[d].site_pc24 = s_mx_pending_jmp_site;
      s_mx_disp[d].kind = kind;
    }
  }

  /* JSR abs / JSL long / JSR (abs,X) push a return address; JMP (abs),
   * JMP (abs,X) and JML [abs] don't. Either way the next opcode executed is
   * the target's entry. */
  if (op == 0x20 || op == 0x22 || op == 0xfc) {
    s_mx_pending_call = (op == 0x22) ? 3 : 2;
  } else if (op == 0x6c || op == 0x7c || op == 0xdc) {
    s_mx_pending_jmp = op;
    s_mx_pending_jmp_site = pc24;
  }
}

static const char *mx_str(uint8_t mx) {
  static const char *n[4] = { "M0X0", "M0X1", "M1X0", "M1X1" };
  return n[mx & 3];
}

static void mx_census_report(void) {
  if (!s_mx_census_on) return;
  fprintf(stderr,
          "\n=== MM_MX_CENSUS: %d call targets discovered "
          "(overflow %u sites, %u frames) ===\n",
          s_mx_site_count, s_mx_overflow, s_mx_depth_overflow);
  fprintf(stderr,
          "cfg lines to paste, plus the evidence. 'exit_mx' is only worth\n"
          "declaring where a callee exits at a width it wasn't entered at.\n\n");
  int need_exit = 0, multi_entry = 0;
  for (int i = 0; i < s_mx_site_count; i++) {
    const MxSite *s = &s_mx_sites[i];
    int entries = 0, first_entry = -1;
    for (int e = 0; e < 4; e++)
      if (s->entry_mx_hits[e]) { entries++; if (first_entry < 0) first_entry = e; }
    if (entries > 1) multi_entry++;
    fprintf(stderr, "$%02X:%04X  calls=%u(jsl=%u,jsr=%u)  entry:",
            (unsigned)(s->pc24 >> 16), (unsigned)(s->pc24 & 0xffff),
            s->calls_jsl + s->calls_jsr, s->calls_jsl, s->calls_jsr);
    for (int e = 0; e < 4; e++)
      if (s->entry_mx_hits[e]) fprintf(stderr, " %s=%u", mx_str((uint8_t)e), s->entry_mx_hits[e]);
    /* Always print the exit distribution, not just the mismatching half. An
     * exit that matches its entry is a positive observation too -- it is the
     * evidence behind any exit_mx_at declaration, and inferring it from the
     * absence of a warning is exactly the kind of reading-between-the-lines
     * that produces confident wrong answers. */
    int mismatch = 0, any_exit = 0;
    for (int e = 0; e < 4; e++) for (int x = 0; x < 4; x++) {
      uint32_t h = s->pair_hits[(e << 2) | x];
      if (!h) continue;
      any_exit = 1;
      if (e != x) mismatch = 1;
    }
    if (any_exit) {
      need_exit += mismatch;
      fprintf(stderr, mismatch ? "  EXIT-DIFFERS:" : "  exit:");
      for (int e = 0; e < 4; e++) for (int x = 0; x < 4; x++) {
        uint32_t h = s->pair_hits[(e << 2) | x];
        if (h) fprintf(stderr, " %s->%s=%u", mx_str((uint8_t)e), mx_str((uint8_t)x), h);
      }
    }
    uint32_t abn = 0;
    for (int e = 0; e < 4; e++) abn += s->abnormal_hits[e];
    if (abn) fprintf(stderr, "  no-rts-exit=%u", abn);
    if (entries == 1 && !mismatch)
      fprintf(stderr, "   -> func fn_%02x%04x %04x  entry_mx:%d,%d",
              (unsigned)(s->pc24 >> 16), (unsigned)(s->pc24 & 0xffff),
              (unsigned)(s->pc24 & 0xffff), (first_entry >> 1) & 1, first_entry & 1);
    fprintf(stderr, "\n");
  }
  fprintf(stderr,
          "\nsummary: %d targets, %d entered at more than one width "
          "(each needs its own AOT variant or stays LLE), "
          "%d exit at a width they weren't entered at (candidates for "
          "exit_mx -- see docs/PHASE2_AOT.md)\n",
          s_mx_site_count, multi_entry, need_exit);

  /* Indirect-JMP landings, reported under their own prefix so the merge tool
   * can tell them apart from calls. These are the per-screen handlers, which
   * neither call-watching nor static analysis can find. */
  fprintf(stderr,
          "\n=== MM_MX_CENSUS dispatch: %d indirect-JMP landing(s) "
          "(overflow %u) ===\n", s_mx_disp_count, s_mx_disp_overflow);
  int disp_multi = 0;
  for (int i = 0; i < s_mx_disp_count; i++) {
    const MxDispatch *d = &s_mx_disp[i];
    int widths = 0, first = -1;
    uint32_t total = 0;
    for (int e = 0; e < 4; e++) {
      if (d->mx_hits[e]) { widths++; if (first < 0) first = e; }
      total += d->mx_hits[e];
    }
    if (widths > 1) disp_multi++;
    fprintf(stderr, "dispatch $%02X:%04X  via=$%02X:%04X(%02x)  lands=%u  entry:",
            (unsigned)(d->pc24 >> 16), (unsigned)(d->pc24 & 0xffff),
            (unsigned)(d->site_pc24 >> 16), (unsigned)(d->site_pc24 & 0xffff),
            d->kind, total);
    for (int e = 0; e < 4; e++)
      if (d->mx_hits[e]) fprintf(stderr, " %s=%u", mx_str((uint8_t)e), d->mx_hits[e]);
    if (widths == 1)
      fprintf(stderr, "   -> func fn_%02x%04x %04x  entry_mx:%d,%d",
              (unsigned)(d->pc24 >> 16), (unsigned)(d->pc24 & 0xffff),
              (unsigned)(d->pc24 & 0xffff), (first >> 1) & 1, first & 1);
    fprintf(stderr, "\n");
  }
  fprintf(stderr,
          "\ndispatch summary: %d landing(s), %d entered at more than one "
          "width\n", s_mx_disp_count, disp_multi);
}


static void parse_addr_trace(const char *spec) {
  const char *at = strchr(spec, '@');
  char buf[256];
  size_t len = at ? (size_t)(at - spec) : strlen(spec);
  if (len >= sizeof(buf)) len = sizeof(buf) - 1;
  memcpy(buf, spec, len);
  buf[len] = '\0';
  if (at) s_addr_trace_start_frame = strtoull(at + 1, NULL, 0);
  char *tok = strtok(buf, ",");
  while (tok && s_addr_trace_count < MM_ADDR_TRACE_MAX) {
    unsigned bank = 0, addr = 0;
    if (sscanf(tok, "%x:%x", &bank, &addr) == 2)
      s_addr_trace_pcs[s_addr_trace_count++] = (bank << 16) | addr;
    tok = strtok(NULL, ",");
  }
}

static bool run_one_frame(void) {
  Snes *snes = g_snes;
  Interp816 *cpu = g_cpu;
  uint64_t target = s_frames + 1;
  long guard = 20000000; /* runaway guard: caps opcodes/frame, mirrors ref_driver.c */
  while (s_frames < target && guard-- > 0) {
    if (s_addr_trace_count && s_frames >= s_addr_trace_start_frame) {
      uint32_t pc = ((uint32_t)cpu->k << 16) | cpu->pc;
      for (int i = 0; i < s_addr_trace_count; i++) {
        if (s_addr_trace_pcs[i] == pc && s_addr_trace_hits[i] < 200) {
          fprintf(stderr, "[addrtrace f=%llu] pc=%02x:%04x a=%04x x=%04x y=%04x "
                  "s=%04x d=%04x db=%02x m%s x%s hit#%u\n",
                  (unsigned long long)s_frames, cpu->k, cpu->pc, cpu->a, cpu->x,
                  cpu->y, cpu->sp, cpu->dp, cpu->db, cpu->mf ? "8" : "16",
                  cpu->xf ? "8" : "16", s_addr_trace_hits[i]);
          if (s_addr_trace_hits[i] < 40) {
            fprintf(stderr, "  pc history (oldest..newest, this pc last):\n");
            int n = s_pc_history_filled;
            for (int h = n - 1; h >= 0; h--) {
              int pos = ((s_pc_history_head - 1 - h) % MM_PC_HISTORY_SIZE + MM_PC_HISTORY_SIZE) % MM_PC_HISTORY_SIZE;
              uint32_t hpc = s_pc_history[pos];
              fprintf(stderr, "    %02x:%04x\n", (unsigned)(hpc >> 16) & 0xff, (unsigned)(hpc & 0xffff));
            }
          }
          s_addr_trace_hits[i]++;
        }
      }
      s_pc_history[s_pc_history_head] = pc;
      s_pc_history_head = (s_pc_history_head + 1) % MM_PC_HISTORY_SIZE;
      if (s_pc_history_filled < MM_PC_HISTORY_SIZE) s_pc_history_filled++;
    }
    if (s_pc_bitmap_bank >= 0 && cpu->k == s_pc_bitmap_bank && cpu->pc >= 0x8000 &&
        s_frames >= s_pc_bitmap_start_frame) {
      uint32_t idx = cpu->pc - 0x8000;
      s_pc_bitmap[idx >> 3] |= (uint8_t)(1u << (idx & 7));
    }
    if (s_pc_bitmap_bank == -2 && cpu->pc >= 0x8000 && cpu->k < 64 &&
        s_frames >= s_pc_bitmap_start_frame) {
      uint32_t idx = cpu->pc - 0x8000;
      s_pc_bitmap_all[cpu->k][idx >> 3] |= (uint8_t)(1u << (idx & 7));
    }
    if (cpu->k < 64) s_banks_seen |= (1ULL << cpu->k);
    if (s_mx_census_on && s_frames >= s_mx_start_frame) mx_census_step(cpu);
    /* Generic (not ROM-address-specific) "was the pending NMI actually
     * serviced" check: interp816_runOpcode() clears nmiWanted the instant
     * it dispatches to the NMI vector (see interp816.c), so a true->false
     * transition observed right here means this opcode step was that
     * dispatch -- no knowledge of this ROM's own handler address needed. */
    bool nmi_was_wanted = cpu->nmiWanted;
    int cyc = interp816_runOpcode(cpu);
    if (nmi_was_wanted && !cpu->nmiWanted) s_nmi_serviced++;
    if (cyc <= 0) cyc = 1;
    int master = cyc * 8;
    g_master_cycles += (uint64_t)master;
    for (int i = 0; i < master; i += 2) handle_pos_stuff();
    snes->apuCatchupCycles += (double)master * kApuCyclesPerMaster;
    snes_catchupApu(snes);
  }
  return guard > 0;
}

static bool write_ppm(const char *path) {
  FILE *f = fopen(path, "wb");
  if (!f) return false;
  fprintf(f, "P6\n%d %d\n255\n", kVideoWidth, kVideoHeight);
  const uint32_t *pixels = (const uint32_t *)s_video_pixels;
  for (size_t i = 0; i < (size_t)kVideoWidth * kVideoHeight; i++) {
    uint8_t rgb[3] = { (uint8_t)(pixels[i] >> 16), (uint8_t)(pixels[i] >> 8), (uint8_t)pixels[i] };
    if (fwrite(rgb, 1, 3, f) != 3) { fclose(f); return false; }
  }
  return fclose(f) == 0;
}

static bool write_wram_dump(const char *path) {
  FILE *f = fopen(path, "wb");
  if (!f) return false;
  bool ok = fwrite(g_ram, 1, sizeof(g_ram), f) == sizeof(g_ram);
  return fclose(f) == 0 && ok;
}

/* CGRAM (palette) dump: 256 entries x 15-bit BGR555, written little-endian
 * so the file is byte-identical to what the ROM DMAs to $2122. This is the
 * practical way to get real palettes for the extracted graphics: they're
 * built in a WRAM queue at $0B00 at runtime and DMA'd from there (see
 * 00:83D9, docs/ROM_MAP.md), so there's no static ROM palette table to
 * pair with an asset -- but there IS a live CGRAM on any screen that has
 * the asset on it. Pair with tools/tiles2png.py's --pal flag. */
static bool write_cgram_dump(const char *path) {
  FILE *f = fopen(path, "wb");
  if (!f) return false;
  bool ok = true;
  for (int i = 0; i < 0x100; i++) {
    uint16_t c = g_ppu->cgram[i];
    uint8_t b[2] = { (uint8_t)(c & 0xff), (uint8_t)(c >> 8) };
    if (fwrite(b, 1, 2, f) != 2) { ok = false; break; }
  }
  return fclose(f) == 0 && ok;
}

/* VRAM dump: 0x8000 words = 64KB, little-endian, matching the SNES's own
 * word-addressed VRAM. Lets an extracted asset be checked against what
 * actually landed in VRAM at the destination the manifest claims. */
static bool write_vram_dump(const char *path) {
  FILE *f = fopen(path, "wb");
  if (!f) return false;
  bool ok = true;
  for (int i = 0; i < 0x8000; i++) {
    uint16_t v = g_ppu->vram[i];
    uint8_t b[2] = { (uint8_t)(v & 0xff), (uint8_t)(v >> 8) };
    if (fwrite(b, 1, 2, f) != 2) { ok = false; break; }
  }
  return fclose(f) == 0 && ok;
}

/* ── save states -- for reproducing a specific screen/input scenario
 * instantly and deterministically, instead of re-navigating menus by hand
 * or by guessed --input timing every single test run. snes_saveload()
 * already covers the full device model (cpu/apu/dma/ppu/cart + WRAM, since
 * g_ram is snes->ram); interp816_saveload() separately covers the actual
 * CPU registers this Phase-1 host runs on (snes->cpu is an unused legacy
 * AOT-tier struct, not what interp816 drives). s_frames is saved too so
 * frame-numbered tooling (MM_ADDR_TRACE's @start-frame, --input's
 * start:duration) stays meaningful across a load instead of resetting to 0. */
typedef struct { SaveLoadInfo base; FILE *f; bool ok; } FileSli;
static void file_sli_write(SaveLoadInfo *sli, void *data, size_t n) {
  FileSli *fs = (FileSli *)sli;
  if (fs->ok && fwrite(data, 1, n, fs->f) != n) fs->ok = false;
}
static void file_sli_read(SaveLoadInfo *sli, void *data, size_t n) {
  FileSli *fs = (FileSli *)sli;
  if (fs->ok && fread(data, 1, n, fs->f) != n) fs->ok = false;
}
/* Non-consuming lookahead. snes_saveload uses it to tell the older DMA block
 * layout from the current one by reading the PPU header that follows, and a
 * stream without it gets the current layout by default -- which is how every
 * state written before the submodule moved to bb37c87 came to segfault on
 * load: this struct is a stack local, its `peek` was never assigned, and the
 * runtime called whatever was in that slot. Zero-initialised below, so a
 * missing peek is at worst a refusal rather than a jump into nothing. */
static bool file_sli_peek(SaveLoadInfo *sli, size_t offset, void *data, size_t n) {
  FileSli *fs = (FileSli *)sli;
  long pos = ftell(fs->f);
  if (pos < 0) return false;
  bool ok = fseek(fs->f, pos + (long)offset, SEEK_SET) == 0 &&
            fread(data, 1, n, fs->f) == n;
  fseek(fs->f, pos, SEEK_SET);
  return ok;
}

static bool save_state(const char *path) {
  FILE *f = fopen(path, "wb");
  if (!f) return false;
  FileSli fs = {0};
  fs.base.func = file_sli_write;
  fs.base.peek = NULL;            /* saves never look ahead */
  fs.f = f;
  fs.ok = true;
  snes_saveload(g_snes, &fs.base);
  interp816_saveload(g_cpu, &fs.base);
  fs.base.func(&fs.base, &s_frames, sizeof(s_frames));
  bool ok = fs.ok;
  return fclose(f) == 0 && ok;
}

/* Save states captured before the interp816 emulation-mode TXS fix (see
 * patches/) hold a native-mode stack pointer down in page 0, because the
 * ROM's reset `LDX #$ff; TXS; CLC; XCE` used to land on $00ff instead of
 * $01ff. Nothing moves the stack again after reset, so simply loading such a
 * state reintroduces the whole bug class -- most visibly the flickering HUD,
 * where pushes land on the HDMA table the game keeps at direct page $f0.
 *
 * Relocating on load keeps the existing states usable: the live stack is
 * [sp+1 .. $00ff], so copy that span up one page and add $100 to sp. It's a
 * copy, not a move, so any direct-page byte the game legitimately owns down
 * there keeps its value; the game overwrites its own scratch within a frame
 * anyway. States that already have a page-1 stack are left untouched.
 *
 * Moving the stack stops the *ongoing* corruption but not the damage already
 * baked into the state, so the HDMA table gets repaired explicitly. That
 * repair is exact rather than a guess, on two measured facts:
 *
 *   - the misplaced stack started at $00ff and only ever grew downward, so
 *     every byte in $00f0-$00ff was written by it;
 *   - the only writer of $00f0-$00f3 in the whole game is the reset routine's
 *     `STZ $0000,X` clear loop at 00:804c -- verified with MM_WATCH over a
 *     3600-frame cold boot and 400 frames on each of the eight save states.
 *
 * So the correct content of that span is the reset-time zero, permanently:
 * the ROM points HDMA ch0's table at direct page $f0 and leaves the header
 * byte 0, which terminates the channel immediately and makes it a no-op. A
 * stale nonzero header instead sends it chasing an indirect pointer into
 * unmapped bank $00, scrolling BG3 (the HUD layer) by a line. */
static void migrate_legacy_stack(void) {
  if (g_cpu->e || (g_cpu->sp & 0xff00) != 0) return;
  uint16_t sp = g_cpu->sp;
  for (uint32_t a = (uint32_t)sp + 1; a <= 0xff; a++) g_ram[0x100 + a] = g_ram[a];
  g_cpu->sp = (uint16_t)(sp + 0x100);
  memset(g_ram + 0xf0, 0, 0x10);
  fprintf(stderr,
          "save state predates the emulation-mode TXS fix: relocated stack "
          "$%04x -> $%04x and cleared the HDMA table at dp $f0\n",
          sp, g_cpu->sp);
}

static bool load_state(const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f) return false;
  FileSli fs = {0};
  fs.base.func = file_sli_read;
  fs.base.peek = file_sli_peek;
  fs.f = f;
  fs.ok = true;
  snes_saveload(g_snes, &fs.base);
  interp816_saveload(g_cpu, &fs.base);
  fs.base.func(&fs.base, &s_frames, sizeof(s_frames));
  bool ok = fs.ok;
  fclose(f);
  if (ok) migrate_legacy_stack();
  return ok;
}

static uint8_t *read_file(const char *path, uint32_t *size_out) {
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
  if (n <= 0) { fclose(f); return NULL; }
  uint8_t *b = (uint8_t *)malloc((size_t)n);
  if (b && fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); b = NULL; }
  fclose(f);
  if (b) *size_out = (uint32_t)n;
  return b;
}

/* ── synthetic input injection for headless repro (mirrors the --input
 * flag in snesrecomp/cosim/ref_driver.c) -- lets a specific controller
 * press be reproduced deterministically at an exact frame, instead of
 * guessing from an interactive session. Player 2 gets its own identical
 * array/parser (--input2). ──────────────────────────────────────────── */
typedef struct InputEvent { uint64_t start, duration; uint16_t mask; } InputEvent;
static InputEvent s_input_events[64];
static uint32_t s_input_event_count;
static InputEvent s_input2_events[64];
static uint32_t s_input2_event_count;

static bool add_input_event_to(InputEvent *arr, uint32_t *count, uint32_t cap, const char *text) {
  unsigned long long start = 0, duration = 0;
  unsigned mask = 0;
  char trailing = '\0';
  if (*count >= cap ||
      sscanf(text, "%llu:%llu:%x%c", &start, &duration, &mask, &trailing) != 3 ||
      !duration || mask > 0xffffu)
    return false;
  arr[(*count)++] = (InputEvent){start, duration, (uint16_t)mask};
  return true;
}

static bool add_input_event(const char *text) {
  return add_input_event_to(s_input_events, &s_input_event_count, 64, text);
}

static bool add_input2_event(const char *text) {
  return add_input_event_to(s_input2_events, &s_input2_event_count, 64, text);
}

static void apply_frame_input(uint64_t frame) {
  uint16_t input = 0;
  for (uint32_t i = 0; i < s_input_event_count; i++) {
    InputEvent *e = &s_input_events[i];
    if (frame >= e->start && frame - e->start < e->duration) input |= e->mask;
  }
  g_snes->input1_currentState = input;

  uint16_t input2 = 0;
  for (uint32_t i = 0; i < s_input2_event_count; i++) {
    InputEvent *e = &s_input2_events[i];
    if (frame >= e->start && frame - e->start < e->duration) input2 |= e->mask;
  }
  g_snes->input2_currentState = input2;
}

/* ── generic activity qualification (--qualify N): the same pass/fail bar
 * as snesrecomp/cosim/ref_driver.c's standalone mode -- "goes through the
 * attract demo without logic, video, or audio errors" made concrete and
 * automatable, with zero Metal-Marines-specific WRAM knowledge required. ── */
static void write_pc_bitmap_dump(void) {
  if (s_pc_bitmap_bank == -1) return;
  const char *path = getenv("MM_PC_BITMAP_PATH");
  if (!path) return;
  FILE *f = fopen(path, "wb");
  if (!f) return;
  if (s_pc_bitmap_bank == -2) {
    for (int b = 0; b < 64; b++) {
      if (!(s_banks_seen & (1ULL << b))) continue;
      fprintf(f, "bank %02x:\n", b);
      fwrite(s_pc_bitmap_all[b], 1, sizeof(s_pc_bitmap_all[b]), f);
    }
  } else {
    fwrite(s_pc_bitmap, 1, sizeof(s_pc_bitmap), f);
  }
  fclose(f);
  fprintf(stderr, "wrote PC-reachability bitmap to %s\n", path);
}

static int run_qualification(uint64_t frames) {
  uint64_t logic_changes = 0, video_changes = 0, audio_active_frames = 0;
  uint64_t last_ram_hash = 0, last_video_hash = 0;
  uint32_t last_sample_write = 0;
  int16_t audio_buf[1024 * 2];

  uint64_t stall_run = 0, stall_max = 0;
  for (uint64_t f = 0; f < frames; f++) {
    apply_frame_input(f);
    if (!run_one_frame()) {
      fprintf(stderr, "qualify: opcode guard tripped at frame %llu (hang/runaway)\n",
              (unsigned long long)f);
      return 1;
    }
    /* Cheats apply headlessly too -- MM_FREEZE has no menu to toggle it
     * from, and being able to verify a freeze in --qualify (rather than by
     * eye in the window) is what makes the mechanism testable at all. */
    apply_cheats();
    widescreen_mask_margins();

    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < sizeof(g_ram); i++) { h ^= g_ram[i]; h *= 1099511628211ULL; }
    if (f > 1 && h != last_ram_hash) { logic_changes++; stall_run = 0; }
    else if (f > 1) { stall_run++; if (stall_run > stall_max) stall_max = stall_run; }
    last_ram_hash = h;
    static int s_dbg_interval = -1;
    if (s_dbg_interval < 0) {
      const char *e = getenv("MM_DEBUG");
      s_dbg_interval = e ? (atoi(e) > 0 ? atoi(e) : 60) : 0;
    }
    if (s_dbg_interval > 0 && (f % (uint64_t)s_dbg_interval) == 0) {
      fprintf(stderr, "[dbg f=%llu] cpu.pc=%02x:%04x ram_stall_run=%llu input=%04x\n",
              (unsigned long long)f, g_cpu->k, g_cpu->pc,
              (unsigned long long)stall_run, g_snes->input1_currentState);
    }

    uint64_t vh = 1469598103934665603ULL;
    for (size_t i = 0; i < (size_t)kVideoPitch * kVideoHeight; i++) { vh ^= s_video_pixels[i]; vh *= 1099511628211ULL; }
    if (f > 1 && vh != last_video_hash) video_changes++;
    last_video_hash = vh;

    {
      const char *dump_at = getenv("MM_DUMP_AT");
      const char *dump_path = getenv("MM_DUMP_PATH");
      if (dump_at && dump_path && f == strtoull(dump_at, NULL, 0)) {
        if (write_ppm(dump_path))
          fprintf(stderr, "dumped frame %llu to %s\n", (unsigned long long)f, dump_path);
        else
          fprintf(stderr, "failed to write frame dump to %s\n", dump_path);
      }
      const char *wram_path = getenv("MM_WRAM_DUMP_PATH");
      if (dump_at && wram_path && f == strtoull(dump_at, NULL, 0)) {
        if (write_wram_dump(wram_path))
          fprintf(stderr, "dumped WRAM at frame %llu to %s\n", (unsigned long long)f, wram_path);
        else
          fprintf(stderr, "failed to write WRAM dump to %s\n", wram_path);
      }
      const char *cgram_path = getenv("MM_CGRAM_DUMP_PATH");
      if (dump_at && cgram_path && f == strtoull(dump_at, NULL, 0)) {
        if (write_cgram_dump(cgram_path))
          fprintf(stderr, "dumped CGRAM at frame %llu to %s\n", (unsigned long long)f, cgram_path);
        else
          fprintf(stderr, "failed to write CGRAM dump to %s\n", cgram_path);
      }
      const char *vram_path = getenv("MM_VRAM_DUMP_PATH");
      if (dump_at && vram_path && f == strtoull(dump_at, NULL, 0)) {
        if (write_vram_dump(vram_path))
          fprintf(stderr, "dumped VRAM at frame %llu to %s\n", (unsigned long long)f, vram_path);
        else
          fprintf(stderr, "failed to write VRAM dump to %s\n", vram_path);
      }
      const char *dump_dir = getenv("MM_DUMP_DIR");
      const char *dump_interval_s = getenv("MM_DUMP_INTERVAL");
      if (dump_dir && dump_interval_s) {
        uint64_t interval = strtoull(dump_interval_s, NULL, 0);
        const char *start_s = getenv("MM_DUMP_START");
        uint64_t start = start_s ? strtoull(start_s, NULL, 0) : 0;
        if (interval > 0 && f >= start && (f - start) % interval == 0) {
          char path[512];
          snprintf(path, sizeof(path), "%s/frame_%010llu.ppm", dump_dir, (unsigned long long)f);
          if (!write_ppm(path))
            fprintf(stderr, "failed to write frame dump to %s\n", path);
        }
      }
      const char *ar_dir = getenv("MM_AR_DUMP_DIR");
      const char *ar_every = getenv("MM_AR_DUMP_INTERVAL");
      if (s_ar_on && ar_dir && ar_every && strtoull(ar_every, NULL, 0) &&
          f % strtoull(ar_every, NULL, 0) == 0) {
        char path[512];
        snprintf(path, sizeof(path), "%s/canvas_%010llu.ppm", ar_dir, (unsigned long long)f);
        FILE *o = fopen(path, "wb");
        if (o) {
          fprintf(o, "P6\n%d %d\n255\n", s_ar.view.width, s_ar.view.height);
          for (size_t i = 0; i < (size_t)s_ar.view.width * s_ar.view.height; i++) {
            uint32_t c = s_ar.pixels[i];
            uint8_t rgb[3] = {(uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c};
            fwrite(rgb, 1, 3, o);
          }
          fclose(o);
        }
      }
      const char *wram_dir = getenv("MM_WRAM_DUMP_DIR");
      const char *wram_interval_s = getenv("MM_WRAM_DUMP_INTERVAL");
      if (wram_dir && wram_interval_s) {
        uint64_t interval = strtoull(wram_interval_s, NULL, 0);
        const char *start_s = getenv("MM_WRAM_DUMP_START");
        uint64_t start = start_s ? strtoull(start_s, NULL, 0) : 0;
        if (interval > 0 && f >= start && (f - start) % interval == 0) {
          char path[512];
          snprintf(path, sizeof(path), "%s/wram_%010llu.bin", wram_dir, (unsigned long long)f);
          if (!write_wram_dump(path))
            fprintf(stderr, "failed to write WRAM dump to %s\n", path);
        }
      }
    }

    Dsp *dsp = g_snes->apu->dsp;
    uint32_t available = dsp->sampleWrite - dsp->sampleRead;
    bool active = false;
    uint32_t inspect = available < DSP_SAMPLE_RING ? available : DSP_SAMPLE_RING;
    for (uint32_t i = 0; i < inspect; i++) {
      uint32_t idx = (dsp->sampleRead + i) & (DSP_SAMPLE_RING - 1);
      if (dsp->sampleBuffer[idx * 2] || dsp->sampleBuffer[idx * 2 + 1]) { active = true; break; }
    }
    if (active) audio_active_frames++;
    /* dsp_getSamples() (runner/src/snes/dsp.c) always consumes a fixed 534
     * native samples per call and resamples them to the `samplesPerFrame`
     * argument -- it does NOT consume `samplesPerFrame` samples. Gating the
     * call on "available >= (a ~533 target output count)" therefore lets it
     * fire when fewer than 534 raw samples truly exist, pushing sampleRead
     * past sampleWrite; the unsigned wraparound then reads as "ring
     * completely full" to the DSP's own backpressure check in dsp_cycle and
     * freezes sample production forever (found in SimCitySNESRecomp on the
     * same framework revision). Gate on the real fixed quantum instead. */
    if (available >= 534) {
      dsp_getSamples(dsp, audio_buf, 534);
      audio_wav_write(f, audio_buf, 534);
    }
    last_sample_write = dsp->sampleWrite;
  }

  audio_wav_close();

  int rc = 0;
  if (frames >= 120) {
    if (!logic_changes) {
      fprintf(stderr, "qualify: FAIL -- logic did not progress across %llu frames\n",
              (unsigned long long)frames);
      rc = 1;
    }
    if (last_sample_write < frames * 500 || !audio_active_frames) {
      fprintf(stderr, "qualify: FAIL -- audio did not produce active continuous output "
              "(samples=%u active_frames=%llu)\n",
              last_sample_write, (unsigned long long)audio_active_frames);
      rc = 1;
    }
    if (!video_changes) {
      fprintf(stderr, "qualify: FAIL -- rendered video stayed frozen\n");
      rc = 1;
    }
  }
  fprintf(stderr,
          "qualify: %s frames=%llu master=%llu logic_changes=%llu "
          "logic_stall_max=%llu audio_samples=%u audio_active_frames=%llu "
          "video_changes=%llu nmi_requests=%llu nmi_serviced=%llu "
          "final_pc=%02x:%04x\n",
          rc == 0 ? "PASS" : "FAIL",
          (unsigned long long)frames, (unsigned long long)g_master_cycles,
          (unsigned long long)logic_changes, (unsigned long long)stall_max,
          last_sample_write, (unsigned long long)audio_active_frames,
          (unsigned long long)video_changes,
          (unsigned long long)s_nmi_requests, (unsigned long long)s_nmi_serviced,
          g_cpu->k, g_cpu->pc);
  fprintf(stderr, "banks_seen=%016llx\n", (unsigned long long)s_banks_seen);
  write_pc_bitmap_dump();
  return rc;
}

int main(int argc, char **argv) {
  const char *rom_path = "metalmarines.sfc";
  const char *load_state_path = NULL;
  uint64_t qualify_frames = 0;
  int scale = 3;
  { const char *e = getenv("MM_IO_TRACE"); if (e && *e) s_io_trace_until = strtoull(e, NULL, 0); }
  { const char *e = getenv("MM_ADDR_TRACE"); if (e && *e) parse_addr_trace(e); }
  { const char *e = getenv("MM_MX_CENSUS");
    if (e && *e) {
      s_mx_census_on = true;
      const char *at = strchr(e, '@');
      if (at) s_mx_start_frame = strtoull(at + 1, NULL, 0);
      atexit(mx_census_report);
    } }
  { const char *e = getenv("MM_FRAME_EXPORT");
    if (e && *e) {
      s_frame_export_dir = e;
      const char *at = getenv("MM_FRAME_EXPORT_AT");
      s_frame_export_at = at && *at ? strtoull(at, NULL, 0) : 1;
    } }
  { const char *e = getenv("MM_PPU_PROFILE");
    if (e && *e) { s_prof_on = true; atexit(ppu_profile_report); } }
  { const char *e = getenv("MM_WATCH"); if (e && *e) parse_watch(e); }
  { const char *e = getenv("MM_GFX_TRACE"); if (e && *e) s_gfx_trace = true; }
  { const char *e = getenv("MM_HDMA_MASK");
    if (e && *e) s_hdma_mask = (unsigned)strtoul(e, NULL, 16); }
  { const char *e = getenv("MM_WIDESCREEN");
    if (e && *e) {
      long v = strtol(e, NULL, 0);
      if (v < 0) v = 0;
      if (v > MM_WS_MAX) v = MM_WS_MAX;
      s_ws_extra = (int)v;
      s_video_width = 256 + s_ws_extra * 2;
      s_video_pitch = s_video_width * 4;
      if (s_ws_extra)
        fprintf(stderr, "widescreen: %d px per side -> %dx%d "
                        "(BG3/HUD clamped to 256)\n",
                s_ws_extra, s_video_width, kVideoHeight);
    } }
  { const char *e = getenv("MM_ROM_READ_CENSUS");
    if (e && *e) { s_rom_census_on = true; atexit(rom_census_report); } }
  { const char *e = getenv("MM_WRAM_WATCH");
    if (e && *e) {
      unsigned lo = 0, hi = 0;
      int n = sscanf(e, "%x-%x", &lo, &hi);
      s_wram_watch_lo = lo;
      s_wram_watch_hi = (n == 2 ? hi : lo);
    } }
  { const char *e = getenv("MM_VRAM_WATCH");
    if (e && *e) {
      unsigned lo = 0, hi = 0;
      int n = sscanf(e, "%x-%x", &lo, &hi);
      s_vram_watch_lo = (uint16_t)lo;
      s_vram_watch_hi = (uint16_t)(n == 2 ? hi : lo);
    } }
  { const char *e = getenv("MM_AUDIO_WAV_FROM"); if (e && *e) s_audio_wav_from = strtoull(e, NULL, 0); }
  { const char *e = getenv("MM_AUDIO_WAV_TO");   if (e && *e) s_audio_wav_to   = strtoull(e, NULL, 0); }
  { const char *e = getenv("MM_AUDIO_WAV");      if (e && *e) audio_wav_open(e); }
  { const char *e = getenv("MM_DMA_CENSUS");
    if (e && *e) {
      s_dma_census_on = true;
      dma_set_vram_notify_hook(dma_census_hook);
      atexit(dma_census_report);
    } }
  { const char *e = getenv("MM_ROM_TOUCH");
    if (e && *e) s_rom_touch_path = e;   /* allocated once rom_size is known */ }
  { const char *e = getenv("MM_SCROLL_TRACE");
    if (e && *e) {
      s_scroll_trace = true;
      s_scroll_trace_until = ~0ull;
      if (sscanf(e, "%llu,%llu", (unsigned long long *)&s_scroll_trace_from,
                 (unsigned long long *)&s_scroll_trace_until) < 2)
        s_scroll_trace_until = s_scroll_trace_from + 4;
    } }
  { const char *e = getenv("MM_PC_BITMAP_BANK");
    if (e && *e) s_pc_bitmap_bank = !strcmp(e, "all") ? -2 : (int)strtol(e, NULL, 16); }
  { const char *e = getenv("MM_PC_BITMAP_START"); if (e && *e) s_pc_bitmap_start_frame = strtoull(e, NULL, 0); }
  { const char *e = getenv("MM_FREEZE"); if (e && *e) parse_freeze_env(e); }
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--qualify") && i + 1 < argc) {
      qualify_frames = strtoull(argv[++i], NULL, 0);
    } else if (!strcmp(argv[i], "--scale") && i + 1 < argc) {
      scale = atoi(argv[++i]);
    } else if (!strcmp(argv[i], "--input") && i + 1 < argc) {
      if (!add_input_event(argv[++i])) {
        fprintf(stderr, "invalid --input event; expected start:duration:hexmask\n");
        return 2;
      }
    } else if (!strcmp(argv[i], "--input2") && i + 1 < argc) {
      if (!add_input2_event(argv[++i])) {
        fprintf(stderr, "invalid --input2 event; expected start:duration:hexmask\n");
        return 2;
      }
    } else if (!strcmp(argv[i], "--load-state") && i + 1 < argc) {
      load_state_path = argv[++i];
    } else if (argv[i][0] != '-') {
      rom_path = argv[i];
    }
  }

  uint32_t rom_size = 0;
  uint8_t *rom_data = read_file(rom_path, &rom_size);
  if (!rom_data) {
    fprintf(stderr, "cannot read ROM '%s'\n", rom_path);
    return 1;
  }

  /* No D-pad ROM patches here, on purpose.
   *
   * Five groups of the game's input code -- base deployment, unit
   * deployment, the attack map, robot control, and the password/OPTIONS
   * screen -- read like a "D-pad bug family" shipped in the ROM: a 16-bit
   * `LDA $1001`/`LDA $1005`/`LDA $10` and a `BIT/AND #$xx00` test a high
   * byte that looks structurally always zero.
   *
   * It is not, and the ROM is right -- and so is the runner. With this file's
   * kPad_* bit order wrong (see the enum's comment), the D-pad lands in JOY1L
   * instead of JOY1H, leaving exactly the nibble these instructions test
   * permanently zero. `LDA $1001` reading the direction bits and `BIT #$0100`
   * testing Right are simply the ordinary way to read a SNES joypad.
   *
   * Patching the ROM for it, or snes.c, compensates for a host-side error.
   * Measured on all eight save states with the enum right and the submodule
   * untouched: all four directions respond on every screen that has a cursor.
   * Two unrelated commercial games (this and SimCity) appearing to ship the
   * identical input bug is the tell -- it points at what they share, the
   * host. See docs/ROM_MAP.md.
   *
   * There are no game fixes to gate, and the eight "unreachable candidate"
   * sites are not bugs. tools/scan_dpad_bugs.py is a pattern scanner; what
   * it finds is normal joypad code. */

  /* Arbitrary Game Genie codes, applied last so they can deliberately
   * override any of the fixes above, and before the ROM is handed to the
   * cart model. */
  { const char *e = getenv("MM_GG"); if (e && *e) apply_gamegenie(e, rom_data, rom_size); }

  /* Published for rom_peek_opcode (MM_MX_CENSUS). Deliberately after MM_GG so
   * a census run sees the same bytes the interpreter executes. */
  s_rom_image = rom_data;
  s_rom_image_size = rom_size;

  if (s_rom_touch_path) {
    s_rom_touch_size = rom_size;
    s_rom_touch = (uint8_t *)calloc((rom_size + 7) / 8, 1);
    /* The same hook serves the DMA census and this; dma_census_hook returns
     * early when the census itself is off. */
    dma_set_vram_notify_hook(dma_census_hook);
    atexit(rom_touch_report);
  }

  g_snes = snes_init(g_ram);
  cart_set_master_clock_source(g_snes->cart, &g_master_cycles);
  g_ppu = g_snes->ppu;
  if (!snes_loadRom(g_snes, rom_data, (int)rom_size)) {
    fprintf(stderr, "loadRom failed for '%s'\n", rom_path);
    return 1;
  }
  snes_reset(g_snes, true);
  /* This host walks hPos/vPos itself (handle_pos_stuff). Since
   * the pin moved past snesrecomp's general-DMA charge, a $420B write also
   * calls snes_sync_master_clock with the CpuState clock -- the AOT tier's
   * beam walker. Holding it keeps the two walkers from both moving one beam;
   * DMA stays free here, as it always was, and the qualify masters hold. */
  snes_beam_hold(1);
  widescreen_apply();
  { const char *e = getenv("MM_AR_ORACLE");
    if (e && (*e == '1' || *e == '2')) {
      s_ar_oracle = 1;
      s_ar.oracle_mode = *e - '0';
      g_snes_ppu_dbg_layer_mask = *e == '1' ? 0x03 : 0x04;
      atexit(ar_report);
    }
    e = getenv("MM_AR_WIDTH");
    if (e && *e) {
      MmRendererInit(&s_ar);
      MmViewport v = {atoi(e), 224, 0, 0, 7.0 / 6.0};
      if (v.width < 256) v.width = 256;
      s_ar_on = MmRendererResize(&s_ar, v);
    }
  }
  PpuBeginDrawing(g_ppu, s_video_pixels, kVideoPitch, kPpuRenderFlags_NewRenderer);

  g_cpu = interp816_init(NULL, bus_read, bus_write);
  interp816_reset(g_cpu);

  /* --load-state <path>: overwrite the just-reset boot state with a
   * previously captured save state. Applied after reset/loadRom so it fully
   * supersedes them rather than racing anything. */
  if (load_state_path) {
    if (!load_state(load_state_path)) {
      fprintf(stderr, "cannot load state '%s'\n", load_state_path);
      return 1;
    }
    fprintf(stderr, "loaded state '%s', now at frame %llu\n",
            load_state_path, (unsigned long long)s_frames);
    /* MM_FRAME_EXPORT_AT counts from where this run starts, not from the
     * absolute frame counter the state was captured at -- a save state
     * resumes at frame 1555 or 28216, and "export frame 60" should still
     * mean sixty frames in. */
    if (s_frame_export_dir) s_frame_export_at += s_frames;
  }

  if (qualify_frames) {
    return run_qualification(qualify_frames);
  }

  if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) != 0) {
    fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
    return 1;
  }
  SDL_Window *window = SDL_CreateWindow(
      "MetalMarinesSNESRecomp", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
      kVideoWidth * scale, kVideoHeight * scale, SDL_WINDOW_SHOWN);
  if (!window) { fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError()); return 1; }
  /* No SDL_RENDERER_PRESENTVSYNC: on some hosts (observed under a VM, see
   * SimCitySNESRecomp) the driver's vsync wait blocks for longer than one
   * real display refresh, silently halving the whole loop's rate. Pace
   * manually against the wall clock instead below. */
  SDL_Renderer *renderer = SDL_CreateRenderer(
      window, -1, SDL_RENDERER_ACCELERATED);
  if (!renderer) { fprintf(stderr, "SDL_CreateRenderer failed: %s\n", SDL_GetError()); return 1; }
  SDL_Texture *texture = SDL_CreateTexture(
      renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
      kVideoWidth, kVideoHeight);

  SDL_AudioSpec want, have;
  SDL_memset(&want, 0, sizeof(want));
  want.freq = 32040;
  want.format = AUDIO_S16SYS;
  want.channels = 2;
  want.samples = 1024;
  SDL_AudioDeviceID audio_dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
  if (audio_dev) {
    SDL_PauseAudioDevice(audio_dev, 0);
    fprintf(stderr, "audio: opened freq=%d format=%04x channels=%d samples=%d\n",
            have.freq, have.format, have.channels, have.samples);
  } else {
    fprintf(stderr, "audio: SDL_OpenAudioDevice failed: %s\n", SDL_GetError());
  }

  double audio_acc = 0.0;
  int16_t audio_buf[1024 * 2];
  bool quit = false;
  uint64_t fps_window_start = SDL_GetPerformanceCounter();
  uint64_t fps_window_frames = 0;
  const double kTargetFrameSeconds = 1.0 / 60.0988;
  uint64_t next_frame_deadline = SDL_GetPerformanceCounter();
  while (!quit) {
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
      if (ev.type == SDL_QUIT) quit = true;
      if (ev.type == SDL_KEYDOWN && ev.key.keysym.sym == SDLK_ESCAPE) quit = true;
      if (ev.type == SDL_KEYDOWN && ev.key.keysym.scancode == SDL_SCANCODE_F1) {
        if (s_pc_bitmap_bank != -1) {
          if (s_pc_bitmap_bank == -2) memset(s_pc_bitmap_all, 0, sizeof(s_pc_bitmap_all));
          else memset(s_pc_bitmap, 0, sizeof(s_pc_bitmap));
        }
        s_gfx_trace_hits = 0;
        fprintf(stderr, "[F1] PC bitmap capture / gfx trace reset at frame %llu\n",
                (unsigned long long)s_frames);
      }
      /* F4: dump WRAM to a fixed path right now, on demand. */
      if (ev.type == SDL_KEYDOWN && ev.key.keysym.scancode == SDL_SCANCODE_F4 && !ev.key.repeat) {
        const char *path = "wram_snapshot.bin";
        if (write_wram_dump(path))
          fprintf(stderr, "[F4] dumped WRAM to %s at frame %llu\n", path, (unsigned long long)s_frames);
        else
          fprintf(stderr, "[F4] failed to write WRAM dump to %s\n", path);
      }
      /* F9: dump the live palette (and VRAM) right now. Capturing CGRAM on
       * the screen you're actually looking at is the only practical way to
       * get real colours for the extracted graphics -- see
       * write_cgram_dump's comment and docs/ROM_MAP.md. */
      if (ev.type == SDL_KEYDOWN && ev.key.keysym.scancode == SDL_SCANCODE_F9 && !ev.key.repeat) {
        bool a = write_cgram_dump("cgram_snapshot.pal");
        bool b = write_vram_dump("vram_snapshot.bin");
        fprintf(stderr, "[F9] frame %llu: cgram_snapshot.pal %s, vram_snapshot.bin %s\n",
                (unsigned long long)s_frames, a ? "ok" : "FAILED", b ? "ok" : "FAILED");
      }
      /* F10: cheats/mods menu. While it's open the arrow keys and Enter
       * drive the menu instead of the game -- see the keys[] block below,
       * which skips feeding the pad when s_menu_open. The game keeps
       * running underneath rather than pausing, so a held cheat can be
       * watched taking effect live. */
      if (ev.type == SDL_KEYDOWN && ev.key.keysym.scancode == SDL_SCANCODE_F10 && !ev.key.repeat) {
        s_menu_open = !s_menu_open;
        if (s_menu_open && s_menu_sel >= s_cheat_count) s_menu_sel = 0;
      }
      if (s_menu_open && ev.type == SDL_KEYDOWN && !ev.key.repeat) {
        SDL_Scancode sc = ev.key.keysym.scancode;
        if (sc == SDL_SCANCODE_UP)
          s_menu_sel = (s_menu_sel + s_cheat_count - 1) % s_cheat_count;
        else if (sc == SDL_SCANCODE_DOWN)
          s_menu_sel = (s_menu_sel + 1) % s_cheat_count;
        else if (sc == SDL_SCANCODE_RETURN || sc == SDL_SCANCODE_SPACE ||
                 sc == SDL_SCANCODE_LEFT || sc == SDL_SCANCODE_RIGHT) {
          Cheat *c = &s_cheats[s_menu_sel];
          c->enabled = !c->enabled;
          if (c->enabled) cheat_on_enable(c);
          fprintf(stderr, "[cheat] %s %s (addr $7E%04x, value %u, %d-byte)\n",
                  c->name, c->enabled ? "ON" : "OFF", c->addr, c->value, c->width);
        }
      }
      /* Numbered save-state slots: Shift+1..Shift+0 saves slot 1-9/0,
       * plain 1..0 loads it. Select is bound to B (not Shift) below
       * specifically so holding Shift for a save/load never also feeds a
       * Select press into the game at that exact moment. */
      if (ev.type == SDL_KEYDOWN && !ev.key.repeat) {
        static const struct { SDL_Scancode sc; char digit; } kSlotKeys[] = {
          { SDL_SCANCODE_1, '1' }, { SDL_SCANCODE_2, '2' }, { SDL_SCANCODE_3, '3' },
          { SDL_SCANCODE_4, '4' }, { SDL_SCANCODE_5, '5' }, { SDL_SCANCODE_6, '6' },
          { SDL_SCANCODE_7, '7' }, { SDL_SCANCODE_8, '8' }, { SDL_SCANCODE_9, '9' },
          { SDL_SCANCODE_0, '0' },
        };
        for (size_t i = 0; i < sizeof(kSlotKeys) / sizeof(kSlotKeys[0]); i++) {
          if (ev.key.keysym.scancode != kSlotKeys[i].sc) continue;
          char path[32];
          snprintf(path, sizeof(path), "savestate_%c.bin", kSlotKeys[i].digit);
          if (ev.key.keysym.mod & KMOD_SHIFT) {
            if (save_state(path))
              fprintf(stderr, "[state] saved slot %c -> %s at frame %llu\n",
                      kSlotKeys[i].digit, path, (unsigned long long)s_frames);
            else
              fprintf(stderr, "[state] failed to save slot %c -> %s\n", kSlotKeys[i].digit, path);
          } else {
            if (load_state(path))
              fprintf(stderr, "[state] loaded slot %c <- %s, now at frame %llu\n",
                      kSlotKeys[i].digit, path, (unsigned long long)s_frames);
            else
              fprintf(stderr, "[state] failed to load slot %c <- %s (not saved yet?)\n",
                      kSlotKeys[i].digit, path);
          }
          break;
        }
      }
    }
    const uint8_t *keys = SDL_GetKeyboardState(NULL);
    uint16_t input = 0;
    /* With the cheats menu open, the arrow keys and Enter belong to the
     * menu, so don't also feed them to the game -- otherwise navigating
     * the menu would move the cursor underneath it. */
    static const uint8_t kNoKeys[SDL_NUM_SCANCODES];
    if (s_menu_open) keys = kNoKeys;
    /* Diamond cluster U/H/J/K as an alternate D-pad, alongside arrow keys,
     * for testing (U=up, H=left, J=down, K=right). */
    if (keys[SDL_SCANCODE_UP] || keys[SDL_SCANCODE_U]) input |= kPad_Up;
    if (keys[SDL_SCANCODE_DOWN] || keys[SDL_SCANCODE_J]) input |= kPad_Down;
    if (keys[SDL_SCANCODE_LEFT] || keys[SDL_SCANCODE_H]) input |= kPad_Left;
    if (keys[SDL_SCANCODE_RIGHT] || keys[SDL_SCANCODE_K]) input |= kPad_Right;
    /* SDL scancodes are physical/positional (QWERTY-based); on a QWERTZ
     * (e.g. German) keyboard the Y/Z key positions are swapped, so accept
     * either scancode here regardless of active keyboard layout. */
    if (keys[SDL_SCANCODE_Z] || keys[SDL_SCANCODE_Y]) input |= kPad_B;
    if (keys[SDL_SCANCODE_X]) input |= kPad_A;
    if (keys[SDL_SCANCODE_A]) input |= kPad_Y;
    if (keys[SDL_SCANCODE_S]) input |= kPad_X;
    if (keys[SDL_SCANCODE_Q]) input |= kPad_L;
    if (keys[SDL_SCANCODE_E]) input |= kPad_R;
    if (keys[SDL_SCANCODE_RETURN]) input |= kPad_Start;
    if (keys[SDL_SCANCODE_B]) input |= kPad_Select;
    apply_frame_input(s_frames);
    g_snes->input1_currentState |= input;

    /* Fast-forward: hold Tab to simulate several SNES frames per rendered/
     * presented frame instead of just one. Only the last of the batch's
     * video is presented; the frame pacer below still targets normal
     * 60fps, so this is a real Nx speed-up in game-time per real second. */
    bool fast_forward = keys[SDL_SCANCODE_TAB];
    int frames_this_iter = fast_forward ? 6 : 1;

    const char *frame_time_thresh_env = getenv("MM_FRAME_TIME");
    uint64_t frame_t0 = frame_time_thresh_env ? SDL_GetPerformanceCounter() : 0;

    bool guard_tripped = false;
    for (int ffi = 0; ffi < frames_this_iter; ffi++) {
      if (!run_one_frame()) {
        fprintf(stderr, "frame %llu: opcode guard tripped (hang/runaway) -- stopping\n",
                (unsigned long long)s_frames);
        guard_tripped = true;
        break;
      }
      /* Re-hold cheated values after every simulated frame, not just once
       * per presented frame -- during fast-forward the game gets 6 frames
       * per iteration and would otherwise spend 5 of them free to
       * decrement whatever is being frozen. */
      apply_cheats();
      if (ffi + 1 < frames_this_iter) {
        apply_frame_input(s_frames);
        g_snes->input1_currentState |= input;
      }
    }
    if (guard_tripped) break;

    if (frame_time_thresh_env) {
      static uint32_t s_frame_time_hits;
      double ms = (double)(SDL_GetPerformanceCounter() - frame_t0) * 1000.0 /
                  (double)SDL_GetPerformanceFrequency();
      double thresh = atof(frame_time_thresh_env);
      if (ms >= thresh && s_frame_time_hits < 500) {
        fprintf(stderr, "[frametime f=%llu] %.2fms\n", (unsigned long long)s_frames, ms);
        s_frame_time_hits++;
      }
    }

    /* Audio: drain one frame's worth of DSP output at the native SNES rate,
     * same pacing model as snesrecomp/cosim/ref_driver.c's deterministic
     * consumer, queued to the SDL audio device instead of discarded. */
    if (audio_dev) {
      audio_acc += (double)have.freq / 60.0988;
      /* Ceiling audio_acc at one drain call's max (1024, audio_buf's size)
       * -- without this, any transient gap where DSP production
       * momentarily falls behind (available < 534, e.g. while a bank of
       * SPC code the interpreter hasn't warmed up to yet runs slower than
       * real time) lets audio_acc grow past 1024 in as little as two
       * un-drained iterations. Once past 1024 the `wantN <= 1024` gate
       * below can never pass again -- audio_acc only grows when un-drained,
       * so this becomes a PERMANENT lockout for the rest of the process,
       * not a transient stutter. Found live: a fresh boot's audio drained
       * fine for the first ~111 calls, then silently stopped forever
       * (confirmed via MM_AUDIO_DEBUG=1 -- calls/drained_total froze while
       * spc.pc kept moving, so the APU itself was never actually stuck).
       * Loading a savestate captured *after* the lockout stayed silent too
       * -- audio_acc is host-only, not part of any saved device state, so
       * only a process restart cleared it, which is exactly what made this
       * look intermittent. */
      if (audio_acc > 1024.0) audio_acc = 1024.0;
      int wantN = (int)audio_acc;
      Dsp *dsp = g_snes->apu->dsp;
      uint32_t available = dsp->sampleWrite - dsp->sampleRead;
      /* dsp_getSamples() always consumes a fixed 534 native samples per
       * call and resamples them to `wantN` -- gate on that real fixed
       * quantum, not on `wantN`, or the DSP's own ring-full backpressure
       * permanently freezes production (see run_qualification()). */
      static uint64_t s_audio_dbg_queued, s_audio_dbg_calls, s_audio_dbg_nonsilent;
      if (available >= 534 && wantN > 0 && wantN <= 1024) {
        audio_acc -= (double)wantN;
        dsp_getSamples(dsp, audio_buf, wantN);
        bool nonsilent = false;
        for (int i = 0; i < wantN * 2; i++) if (audio_buf[i]) { nonsilent = true; break; }
        if (nonsilent) s_audio_dbg_nonsilent++;
        int qrc = SDL_QueueAudio(audio_dev, audio_buf, (Uint32)(wantN * 2 * sizeof(int16_t)));
        s_audio_dbg_calls++;
        if (qrc == 0) s_audio_dbg_queued += (uint64_t)wantN;
        else fprintf(stderr, "audio: SDL_QueueAudio failed: %s\n", SDL_GetError());
      }
      /* Bound the SDL-side queue so audio can't drift into an ever-growing
       * delay: this host's real-time production rate runs a little ahead
       * of the 32040Hz playback rate (found live: ~5% over, most likely
       * this frame pacer not holding exactly to 60.0988fps on every host),
       * so with no cap the backlog grows without limit for the entire
       * session -- confirmed live ("sound works, but it is delayed").
       * Trimming here (SDL's own already-resampled output queue) rather
       * than touching the DSP ring or dsp_getSamples's consumption is
       * deliberate: SimCitySNESRecomp tried discarding backlog at the DSP
       * layer twice and both attempts caused a complete, permanent audio
       * freeze instead of just fixing the delay (see that project's
       * README "REVERTED" note) -- root cause never found there. This
       * queue is a plain byte buffer SDL manages for us with no
       * interpreter/DSP state behind it, so clearing part of it can only
       * cost one audible skip, never a hang. 12000 bytes = ~93ms at this
       * format (32040Hz, 2ch, 2 bytes/sample). */
      if (SDL_GetQueuedAudioSize(audio_dev) > 12000) {
        SDL_ClearQueuedAudio(audio_dev);
      }
      /* MM_AUDIO_DEBUG: periodic drain-loop status, for diagnosing
       * windowed-only "no sound" reports -- headless --qualify already
       * shows healthy DSP production independent of this loop, so if this
       * never fires, or queued/nonsilent stay at 0, the bug is specifically
       * in this drain loop or the SDL device, not the underlying audio
       * synthesis. */
      if (getenv("MM_AUDIO_DEBUG") && (s_frames % 180) == 0) {
        fprintf(stderr, "audio: f=%llu queued_dev=%u drained_total=%llu calls=%llu nonsilent_calls=%llu "
                "spc.pc=%04x apuCatchup=%.1f\n",
                (unsigned long long)s_frames, SDL_GetQueuedAudioSize(audio_dev),
                (unsigned long long)s_audio_dbg_queued, (unsigned long long)s_audio_dbg_calls,
                (unsigned long long)s_audio_dbg_nonsilent,
                g_snes->apu->spc->pc, g_snes->apuCatchupCycles);
      }
    }

    /* Overlay is drawn into the finished framebuffer, after the PPU has
     * rendered and before the texture upload, so it needs no extra
     * surface and scales with the window like everything else. */
    widescreen_mask_margins();
    if (s_menu_open) draw_menu();

    void *pixels; int pitch;
    SDL_LockTexture(texture, NULL, &pixels, &pitch);
    for (int row = 0; row < kVideoHeight; row++)
      memcpy((uint8_t *)pixels + (size_t)row * pitch,
             s_video_pixels + (size_t)row * kVideoPitch, (size_t)kVideoPitch);
    SDL_UnlockTexture(texture);
    SDL_RenderClear(renderer);
    SDL_RenderCopy(renderer, texture, NULL, NULL);

    next_frame_deadline += (uint64_t)(kTargetFrameSeconds * (double)SDL_GetPerformanceFrequency());
    uint64_t now = SDL_GetPerformanceCounter();
    if (now < next_frame_deadline) {
      double remaining_ms = (double)(next_frame_deadline - now) * 1000.0 /
                             (double)SDL_GetPerformanceFrequency();
      if (remaining_ms > 1.0) SDL_Delay((Uint32)(remaining_ms - 1.0));
      while (SDL_GetPerformanceCounter() < next_frame_deadline) { /* spin for the last <1ms */ }
    } else {
      next_frame_deadline = now;
    }
    SDL_RenderPresent(renderer);

    fps_window_frames++;
    double fps_window_elapsed = (double)(SDL_GetPerformanceCounter() - fps_window_start) /
                                 (double)SDL_GetPerformanceFrequency();
    if (fps_window_elapsed >= 1.0) {
      char title[128];
      snprintf(title, sizeof(title), "MetalMarinesSNESRecomp -- %.1f fps",
               (double)fps_window_frames / fps_window_elapsed);
      SDL_SetWindowTitle(window, title);
      fps_window_frames = 0;
      fps_window_start = SDL_GetPerformanceCounter();
    }
  }

  if (audio_dev) SDL_CloseAudioDevice(audio_dev);
  SDL_DestroyTexture(texture);
  SDL_DestroyRenderer(renderer);
  SDL_DestroyWindow(window);
  SDL_Quit();
  write_pc_bitmap_dump();
  return 0;
}
