/* The message engine's script, taken over by the host.
 *
 * This project reached recomp status a while ago: the game runs as generated
 * C. Rewriting the message engine by hand-assembling 65816 into the ROM's
 * free space was the romhack answer to a question with a better one, so
 * patches/0005 added a seam -- `RecompSetNativeBody` registers a C function
 * at a routine's own address, and the probe that came with it proved the seam
 * reaches the call site that matters and is transparent when it delegates.
 *
 * **What this takes over, and what it deliberately does not.** The routine
 * is held in place: the body registered at `$00:DD37` is ours. What it does
 * is own the *script* -- where the bytes the engine reads come from -- and
 * then hand the frame to the generated body, which draws exactly as it
 * always did.
 *
 * Reimplementing the drawing too would mean reproducing two things the
 * emitter does and a hand-written body would have to match instruction for
 * instruction: the per-block cycle charges (38 blocks, from 3 to 39 cycles
 * each) and the JSL call framing for the three routines it calls. Getting
 * either slightly wrong does not show up as a wrong picture; it shows up as
 * a frame boundary falling somewhere else, and then as a port that drifts.
 * It buys nothing for free text, so the drawing stays where it is and is
 * still bit-exact.
 *
 * **What it buys.** The script is no longer something the ROM has to hold.
 * `MM_SCRIPT=<file>` is a stream of codes produced by
 * `tools/comm_editor.py stream`, written into the engine's buffer before the
 * screen reads it, so the text can be changed and seen without rebuilding a
 * ROM, without repacking anything, and without the packed block having to fit
 * the slot it came from.
 *
 * Inert unless MM_UNIFIED_TIER is defined: the symbol it delegates to exists
 * only in that tier's generated C, and only that tier's ROM has the engine.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu_state.h"
#include "common_rtl.h"   /* g_ram */

#include "mm_message.h"

#if MM_UNIFIED_TIER

/* Both derived headers live in src/gen-unified/, which only the unified host
 * has on its include path. Included above this guard they broke the stock
 * host's build -- unnoticed while only the unified tier was being built --
 * and nothing outside the guard uses them. */
void MmNativeUnknownBlock(unsigned pc);
#include "mm_native_cycles.h"   /* derived; see tools/gen_native_shell.py */
#include "mm_native_labels.h"   /* derived; see tools/linear_engine.py */

/* tools/linear_engine.py puts the entry here; the buffer is where every
 * conversation is decompressed to. */
#define MM_MSG_ENTRY 0x00DD37u
#define MM_MSG_BUFFER 0x0000u          /* in bank $7F */
#define MM_MSG_BUFFER_LEN 0x4000u

RecompReturn MsgL_Entry_M0X0(CpuState *cpu);
RecompReturn MsgL_Body_M0X0(CpuState *cpu);
RecompReturn MmMessageNativeEntry(CpuState *cpu);

/* The block the native step decided it does not handle yet gets handed back
 * to the 65816, which is still there and still exact. Growing the native
 * side one path at a time keeps the comparison green at every step, instead
 * of one large rewrite that is either right or unexplainably wrong. */
static unsigned long s_native_steps = 0, s_fallback_steps = 0;

void MmNativeUnknownBlock(unsigned pc) {
  static int said = 0;
  if (!said) {
    fprintf(stderr, "mm-message: no cycle cost derived for $%06X -- the "
                    "shell was not generated for that path\n", pc);
    said = 1;
  }
}

/* ── the engine, moving into C one path at a time ──────────────────────────
 *
 * `MmMessageStep` stands exactly where the compiled body stood: the shell
 * around it (tools/gen_native_shell.py) pushed the JSR frame before the call
 * and answers the RTL contract after it. So a path taken over here does not
 * return through any contract of its own -- it leaves the CPU as the 65816
 * would have and returns NORMAL. What the body's `RTS` did, it does by
 * popping the two bytes the shell pushed.
 *
 * A path not taken over is handed straight back to the compiled body, which
 * is still there and still exact, so the comparison stays green at every
 * step rather than after one large rewrite.
 */

/* An edge the block table cannot hold: the emitter charges a taken branch one
 * cycle more than the block it leaves. */
static void mm_branch_taken(CpuState *cpu) {
  cpu->cycles += 1;
  cpu->master_cycles += ((g_memsel && (cpu->PB & 0x80)) ? 6 : 8);
}

static void mm_set_z_n16(CpuState *cpu, uint16 v) {
  cpu->_flag_Z = (v == 0) ? 1 : 0;
  cpu->_flag_N = ((v & 0x8000) != 0) ? 1 : 0;
}

static void mm_clc(CpuState *cpu) {
  cpu->_flag_C = 0;
  cpu->P = (uint8)(cpu->P & ~0x01);
}

/* The body's `RTS`, as it reaches here: the shell continues where the return
 * would have landed, so all that is left of it is the frame it pushed. */
static void mm_rts(CpuState *cpu) {
  cpu->S = (uint16)(cpu->S + 2);
}

static void mm_set_p_z_n(CpuState *cpu) {
  cpu->P = (uint8)((cpu->P & ~0x82) | (cpu->_flag_Z ? 0x02 : 0) |
                   (cpu->_flag_N ? 0x80 : 0));
}

static void mm_set_nz(CpuState *cpu, uint16 v) {
  mm_set_z_n16(cpu, v);
  mm_set_p_z_n(cpu);
}

/* The engine's own reads: direct page is 0 here, and the script is long. */
static uint16 mm_dp(CpuState *cpu, uint16 off) {
  return cpu_read16(cpu, 0x00, (uint16)(cpu->D + off));
}

static uint16 mm_long(CpuState *cpu, uint32 addr) {
  return cpu_read16(cpu, (uint8)(addr >> 16), (uint16)addr);
}

/* A `JSL` into another compiled routine, framed the way the emitter frames
 * it: return address pushed with the bank, `host_return_valid = 3`, `PB` set
 * to the callee's and put back after. `ret_pc` is the address the `JSL`
 * returns to, which the labels header names so nothing counts it out. */
static RecompReturn s_last_callee_return = RECOMP_RETURN_NORMAL;

static int mm_jsl(CpuState *cpu, RecompReturn (*callee)(CpuState *),
                  uint32 ret_pc) {
  uint16 back = (uint16)((ret_pc & 0xFFFF) - 1);
  cpu_write8(cpu, 0x00, cpu->S, cpu->PB); cpu->S = (uint16)(cpu->S - 1);
  cpu_write8(cpu, 0x00, cpu->S, (uint8)(back >> 8)); cpu->S = (uint16)(cpu->S - 1);
  cpu_write8(cpu, 0x00, cpu->S, (uint8)(back & 0xFF)); cpu->S = (uint16)(cpu->S - 1);
  cpu->host_return_valid = 3;
  uint8 saved_pb = cpu->PB;
  cpu->PB = 0x00;
  RecompReturn r = callee(cpu);
  cpu->PB = saved_pb;
  s_last_callee_return = r;
  return r == RECOMP_RETURN_NORMAL;
}

/* A callee that returns something other than NORMAL is a non-local return
 * on its way out. The generated body turns it into `_r - 1` and lets its own
 * caller carry it; a path here does the same rather than swallowing it. */
static RecompReturn mm_propagate(CpuState *cpu) {
  (void)cpu;
  return (RecompReturn)((int)s_last_callee_return - 1);
}

/* A `JSR`, which differs from a `JSL` only in the frame: two bytes, no bank,
 * and `host_return_valid = 2`. */
static int mm_jsr(CpuState *cpu, RecompReturn (*callee)(CpuState *),
                  uint32 ret_pc) {
  uint16 back = (uint16)((ret_pc & 0xFFFF) - 1);
  cpu_write8(cpu, 0x00, cpu->S, (uint8)(back >> 8)); cpu->S = (uint16)(cpu->S - 1);
  cpu_write8(cpu, 0x00, cpu->S, (uint8)(back & 0xFF)); cpu->S = (uint16)(cpu->S - 1);
  cpu->host_return_valid = 2;
  RecompReturn r = callee(cpu);
  s_last_callee_return = r;
  return r == RECOMP_RETURN_NORMAL;
}

RecompReturn Msg_CursorStep4_M0X0(CpuState *cpu);
RecompReturn MsgL_Step_M0X0(CpuState *cpu);
RecompReturn VramListA_PushWord_M0X0(CpuState *cpu);
RecompReturn Sfx_PlayInA_M0X0(CpuState *cpu);

/* `DEC $1BF8 / BNE ret` -- the delay has not run out, so this frame types
 * nothing. By far the commonest call, and the whole of it. */
static int mm_path_waiting(CpuState *cpu) {
  uint16 delay = cpu_read16(cpu, cpu->DB, 0x1BF8);
  if ((uint16)(delay - 1) == 0) return 0;       /* it runs out: not this path */

  MmBlock(cpu, MML_BODY);
  delay = (uint16)(delay - 1);
  cpu_write16(cpu, cpu->DB, 0x1BF8, delay);
  mm_set_z_n16(cpu, delay);
  mm_branch_taken(cpu);                         /* BNE, taken */

  MmBlock(cpu, MML_RET);
  mm_clc(cpu);
  mm_rts(cpu);
  return 1;
}

/* The delay ran out and the next code is a character rather than one of the
 * eleven the engine dispatches: reload the delay, draw the character as two
 * tiles, step. The control codes stay with the compiled body, because the
 * dispatch that reaches them is a tail call and that contract is the
 * emitter's to keep. */
/* $00:DD64  ASL A / TAX / JMP (table,X), then the handler itself. The
 * dispatch is a *tail* call in the generated code -- the handler inherits the
 * body's return context and returns in its place -- but that contract only
 * arises when the generated handler is handed the frame. Doing its work here
 * instead, the call simply ends the way every other path does.
 *
 * Three of the eleven are not here: {04}, {08} and {0a} return with carry
 * set, and those come next. */
static int mm_control(CpuState *cpu, RecompReturn *out, int code);

/* `step` and `ret`, which nearly every handler ends with. */
static void mm_step_and_return(CpuState *cpu, RecompReturn *out) {
  MmBlock(cpu, MML_STEP);
  uint16 cursor = (uint16)(cpu_read16(cpu, cpu->DB, 0x1BF0) + 1);
  cpu_write16(cpu, cpu->DB, 0x1BF0, cursor);
  mm_set_nz(cpu, cursor);

  MmBlock(cpu, MML_RET);
  mm_clc(cpu);
  mm_rts(cpu);
  *out = RECOMP_RETURN_NORMAL;
}

static void mm_pha(CpuState *cpu) {
  uint16 a = cpu_read_a16(cpu);
  cpu_write8(cpu, 0x00, cpu->S, (uint8)(a >> 8)); cpu->S = (uint16)(cpu->S - 1);
  cpu_write8(cpu, 0x00, cpu->S, (uint8)(a & 0xFF)); cpu->S = (uint16)(cpu->S - 1);
}

static void mm_pla(CpuState *cpu) {
  cpu->S = (uint16)(cpu->S + 1);
  uint16 lo = cpu_read8(cpu, 0x00, cpu->S);
  cpu->S = (uint16)(cpu->S + 1);
  uint16 hi = cpu_read8(cpu, 0x00, cpu->S);
  uint16 v = (uint16)((hi << 8) | lo);
  cpu_write_a_m(cpu, v);
  mm_set_nz(cpu, v);
}

static void mm_sec(CpuState *cpu) {
  cpu->_flag_C = 1;
  cpu->P = (uint8)(cpu->P | 0x01);
}

static void mm_lda_abs(CpuState *cpu, uint16 addr) {
  uint16 v = cpu_read16(cpu, cpu->DB, addr);
  cpu_write_a_m(cpu, v);
  mm_set_nz(cpu, v);
}

/* Which of the eleven the engine dispatches are answered here. The rest are
 * handed back, and the decision is made before any of the work, because
 * halfway through is too late to change one's mind. */
static int mm_handles_code(uint16 code) {
  switch (code) {
    case 0x01:                            /* next line */
    case 0x02:                            /* clear the box */
    case 0x03:                            /* wait for the button */
    case 0x09:                            /* which portrait animates */
    case 0x05: case 0x06: case 0x07:      /* typing speed */
    case 0x04:                            /* nothing -- ends the scene */
    case 0x08: case 0x0A:                 /* a number for the screen */
    case 0x0B:                            /* end of script */
      return 1;
    default:
      return 0;                 /* nothing left: all eleven are here */
  }
}

static int mm_path_typing(CpuState *cpu, RecompReturn *out) {
  uint16 delay = cpu_read16(cpu, cpu->DB, 0x1BF8);
  if ((uint16)(delay - 1) != 0) return 0;       /* still waiting: not this one */
  uint16 cursor = cpu_read16(cpu, cpu->DB, 0x1BF0);
  uint16 code = (uint16)(mm_long(cpu, 0x7F0000u + cursor) & 0x00FF);
  const int ctrl = ((uint16)(code - 1) < 0x000B) ? (int)code : 0;
  if (ctrl && !mm_handles_code(code)) return 0;

  MmBlock(cpu, MML_BODY);
  cpu_write16(cpu, cpu->DB, 0x1BF8, 0);
  mm_set_z_n16(cpu, 0);

  MmBlock(cpu, MML_RELOAD);
  uint16 x = 1;
  cpu_write_x_x(cpu, x);
  mm_set_nz(cpu, x);
  uint16 held = mm_dp(cpu, 0x0010);
  cpu_write_a_m(cpu, held);
  mm_set_nz(cpu, held);
  cpu->_flag_Z = (((cpu->A & 0xFFFF) & 0x8080) == 0) ? 1 : 0;   /* BIT #$8080 */
  if (cpu->_flag_Z == 0) {
    mm_branch_taken(cpu);                       /* BNE armed: held down */
  } else {
    MmBlock(cpu, MML_ATSPEED);
    x = cpu_read16(cpu, cpu->DB, 0x1BF6);
    cpu_write_x_x(cpu, x);
    mm_set_nz(cpu, x);
  }

  MmBlock(cpu, MML_ARMED);
  cpu_write16(cpu, cpu->DB, 0x1BF8, cpu_read_x16(cpu));
  cursor = cpu_read16(cpu, cpu->DB, 0x1BF0);
  cpu_write_x_x(cpu, cursor);
  mm_set_nz(cpu, cursor);
  uint16 entry = mm_long(cpu, 0x7F0000u + cpu_read_x16(cpu));
  cpu_write_a_m(cpu, entry);
  mm_set_nz(cpu, entry);
  uint16 masked = (uint16)(cpu_read_a16(cpu) & 0x00FF);        /* AND #$00FF */
  mm_set_z_n16(cpu, masked);
  cpu_write_a_m(cpu, masked);
  cpu->A = (uint16)(cpu->A - 1);                               /* DEC A */
  mm_set_z_n16(cpu, cpu->A);
  {                                                            /* CMP #$000B */
    uint16 a = cpu_read_a16(cpu);
    uint16 d = (uint16)(a - 0x000B);
    cpu->_flag_C = (a >= 0x000B) ? 1 : 0;
    mm_set_z_n16(cpu, d);
  }
  mm_set_p_z_n(cpu);
  if (ctrl) return mm_control(cpu, out, ctrl);  /* BCS not taken: dispatch */
  mm_branch_taken(cpu);                         /* BCS draw, taken */

  MmBlock(cpu, MML_DRAW);
  uint16 face = cpu_read16(cpu, cpu->DB, 0x1BFE);
  cpu_write_a_m(cpu, face);
  mm_set_nz(cpu, face);
  if (face == 0) {
    mm_branch_taken(cpu);                       /* BEQ upper */
  } else {
    MmBlock(cpu, MML_SFX);
      if (!mm_jsl(cpu, Sfx_PlayInA_M0X0, MML_UPPER)) {
      *out = mm_propagate(cpu);
      return 1;
    }
  }

  MmBlock(cpu, MML_UPPER);                      /* the blank row above */
  cpu_write_a_m(cpu, 0x2000);
  mm_set_nz(cpu, 0x2000);
  uint16 vram = cpu_read16(cpu, cpu->DB, 0x1BF2);
  cpu_write_y_x(cpu, vram);
  mm_set_nz(cpu, vram);
  if (!mm_jsl(cpu, VramListA_PushWord_M0X0, MML_AFTER_UPPER)) {
    *out = mm_propagate(cpu);
    return 1;
  }

  MmBlock(cpu, MML_AFTER_UPPER);                /* the character itself */
  cursor = cpu_read16(cpu, cpu->DB, 0x1BF0);
  cpu_write_x_x(cpu, cursor);
  mm_set_nz(cpu, cursor);
  vram = cpu_read16(cpu, cpu->DB, 0x1BF2);
  cpu_write_a_m(cpu, vram);
  mm_set_nz(cpu, vram);
  mm_clc(cpu);
  {                                                            /* ADC #$0020 */
    uint16 a = cpu_read_a16(cpu);
    uint32 sum = (uint32)a + 0x0020u + cpu->_flag_C;
    uint16 v = (uint16)sum;
    cpu->_flag_C = (sum & 0x10000) ? 1 : 0;
    cpu->_flag_V = (((a ^ v) & (0x0020 ^ v) & 0x8000) != 0) ? 1 : 0;
    cpu_write_a_m(cpu, v);
    mm_set_nz(cpu, v);
  }
  cpu_write_y_x(cpu, cpu_read_a16(cpu));
  mm_set_nz(cpu, cpu_read_a16(cpu));
  entry = mm_long(cpu, 0x7F0000u + cpu_read_x16(cpu));
  cpu_write_a_m(cpu, entry);
  mm_set_nz(cpu, entry);
  masked = (uint16)(cpu_read_a16(cpu) & 0x00FF);
  mm_set_z_n16(cpu, masked);
  cpu_write_a_m(cpu, masked);
  {                                                            /* ORA #$2000 */
    uint16 v = (uint16)(cpu_read_a16(cpu) | 0x2000);
    cpu_write_a_m(cpu, v);
    mm_set_nz(cpu, v);
  }
  if (!mm_jsl(cpu, VramListA_PushWord_M0X0, MML_AFTER_LOWER)) {
    *out = mm_propagate(cpu);
    return 1;
  }

  MmBlock(cpu, MML_AFTER_LOWER);
  vram = (uint16)(cpu_read16(cpu, cpu->DB, 0x1BF2) + 1);
  cpu_write16(cpu, cpu->DB, 0x1BF2, vram);
  mm_set_nz(cpu, vram);
  uint16 col = (uint16)(cpu_read16(cpu, cpu->DB, 0x1BF4) + 1);
  cpu_write16(cpu, cpu->DB, 0x1BF4, col);
  mm_set_nz(cpu, col);

  MmBlock(cpu, MML_STEP);
  cursor = (uint16)(cpu_read16(cpu, cpu->DB, 0x1BF0) + 1);
  cpu_write16(cpu, cpu->DB, 0x1BF0, cursor);
  mm_set_nz(cpu, cursor);

  MmBlock(cpu, MML_RET);
  mm_clc(cpu);
  mm_rts(cpu);
  *out = RECOMP_RETURN_NORMAL;
  return 1;
}


/* The handlers, each as the emitter has it. */
static int mm_control(CpuState *cpu, RecompReturn *out, int code) {
  MmBlock(cpu, MML_DECODE);                     /* ASL A / TAX / JMP (tbl,X) */
  {
    uint16 a = cpu_read_a16(cpu);
    uint16 v = (uint16)(a << 1);
    cpu->_flag_C = (a & 0x8000) ? 1 : 0;
    cpu_write_a_m(cpu, v);
    mm_set_z_n16(cpu, v);
    cpu_write_x_x(cpu, v);
    mm_set_z_n16(cpu, cpu_read_x16(cpu));
    mm_set_p_z_n(cpu);
  }

  switch (code) {
    case 0x01: {                                /* next line */
      MmBlock(cpu, MML_H_NEWLINE);
      mm_lda_abs(cpu, 0x1BF2);
      cpu->_flag_C = 1; cpu->P = (uint8)(cpu->P | 0x01);          /* SEC */
      {                                                          /* SBC $1BF4 */
        uint16 a = cpu_read_a16(cpu), m = cpu_read16(cpu, cpu->DB, 0x1BF4);
        uint32 d = (uint32)a - (uint32)m - (1u - cpu->_flag_C);
        uint16 v = (uint16)d;
        cpu->_flag_C = (d & 0x10000) ? 0 : 1;
        cpu->_flag_V = ((((a ^ m) & (a ^ v)) & 0x8000) != 0) ? 1 : 0;
        cpu_write_a_m(cpu, v);
        mm_set_nz(cpu, v);
      }
      mm_clc(cpu);
      {                                                          /* ADC #$0040 */
        uint16 a = cpu_read_a16(cpu);
        uint32 s = (uint32)a + 0x0040u + cpu->_flag_C;
        uint16 v = (uint16)s;
        cpu->_flag_C = (s & 0x10000) ? 1 : 0;
        cpu->_flag_V = (((a ^ v) & (0x0040 ^ v) & 0x8000) != 0) ? 1 : 0;
        cpu_write_a_m(cpu, v);
        mm_set_nz(cpu, v);
      }
      cpu_write16(cpu, cpu->DB, 0x1BF2, cpu_read_a16(cpu));
      cpu_write16(cpu, cpu->DB, 0x1BF4, 0);                      /* STZ */
      mm_branch_taken(cpu);                                      /* BRA step */
      mm_step_and_return(cpu, out);
      return 1;
    }

    case 0x05: case 0x06: case 0x07: {          /* typing speed */
      const uint16 imm = (code == 0x05) ? 0x0012 :
                         (code == 0x06) ? 0x0009 : 0x0002;
      MmBlock(cpu, (code == 0x05) ? MML_H_SLOW :
                   (code == 0x06) ? MML_H_MEDIUM : MML_H_FAST);
      cpu_write_a_m(cpu, imm);
      mm_set_nz(cpu, imm);
      if (code != 0x07) {
        mm_branch_taken(cpu);                                    /* BRA speed */
        MmBlock(cpu, MML_SPEED);
      }
      cpu_write16(cpu, cpu->DB, 0x1BF6, imm);
      cpu_write16(cpu, cpu->DB, 0x1BF8, imm);
      mm_step_and_return(cpu, out);
      return 1;
    }

    case 0x03: {                                /* wait for the button */
      MmBlock(cpu, MML_H_WAIT);
      uint16 held = mm_dp(cpu, 0x0018);
      cpu_write_a_m(cpu, held);
      mm_set_z_n16(cpu, held);
      cpu->_flag_Z = (((cpu->A & 0xFFFF) & 0x8080) == 0) ? 1 : 0;  /* BIT */
      int blank = (cpu->_flag_Z == 0);
      if (blank) {
        mm_branch_taken(cpu);                                      /* BNE */
      } else {
        MmBlock(cpu, MML_BLINK);                  /* blink off the frame count */
        uint16 fc = mm_dp(cpu, 0x0002);
        cpu_write_a_m(cpu, fc);
        mm_set_z_n16(cpu, fc);
        uint16 v = (uint16)(cpu_read_a16(cpu) & 0x003F);
        mm_set_z_n16(cpu, v);
        cpu_write_a_m(cpu, v);
        cpu_write_x_x(cpu, 0x0006);                /* entry 3: the arrow */
        mm_set_z_n16(cpu, 0x0006);
        {                                                          /* CMP #$0020 */
          uint16 a = cpu_read_a16(cpu);
          cpu->_flag_C = (a >= 0x0020) ? 1 : 0;
          mm_set_z_n16(cpu, (uint16)(a - 0x0020));
        }
        if (cpu->_flag_C) {
          mm_branch_taken(cpu);                                    /* BCS fetch */
        } else {
          MmBlock(cpu, MML_BLINK2);
          uint16 w = (uint16)(cpu_read_a16(cpu) & 0x0004);
          mm_set_z_n16(cpu, w);
          cpu_write_a_m(cpu, w);
          if (cpu->_flag_Z) {
            mm_branch_taken(cpu);                                  /* BEQ fetch */
          } else {
            MmBlock(cpu, MML_BLANK);
            cpu_write_x_x(cpu, 0x0000);            /* entry 0: the blank */
            mm_set_z_n16(cpu, 0x0000);
          }
        }
      }
      if (blank) {
        MmBlock(cpu, MML_BLANK);
        cpu_write_x_x(cpu, 0x0000);
        mm_set_z_n16(cpu, 0x0000);
      }

      MmBlock(cpu, MML_FETCH);
      uint16 vram = cpu_read16(cpu, cpu->DB, 0x1BF2);
      cpu_write_a_m(cpu, vram);
      mm_set_nz(cpu, vram);
      mm_clc(cpu);
      {                                                            /* ADC #$0020 */
        uint16 a = cpu_read_a16(cpu);
        uint32 s = (uint32)a + 0x0020u + cpu->_flag_C;
        uint16 v = (uint16)s;
        cpu->_flag_C = (s & 0x10000) ? 1 : 0;
        cpu->_flag_V = (((a ^ v) & (0x0020 ^ v) & 0x8000) != 0) ? 1 : 0;
        cpu_write_a_m(cpu, v);
        mm_set_nz(cpu, v);
      }
      cpu_write_y_x(cpu, cpu_read_a16(cpu));
      mm_set_nz(cpu, cpu_read_a16(cpu));
      {                                         /* LDA arrows,X -- in ROM */
        uint32 at = ((uint32)cpu->DB << 16) + (MML_ARROWS & 0xFFFF) +
                    cpu_read_x16(cpu);
        uint16 tile = cpu_read16(cpu, (uint8)(at >> 16), (uint16)at);
        cpu_write_a_m(cpu, tile);
        mm_set_nz(cpu, tile);
      }
      if (!mm_jsl(cpu, VramListA_PushWord_M0X0, MML_AFTER_ARROW)) {
        *out = mm_propagate(cpu);
        return 1;
      }

      MmBlock(cpu, MML_AFTER_ARROW);
      cpu_write_a_m(cpu, 0x0001);
      mm_set_nz(cpu, 0x0001);
      cpu_write16(cpu, cpu->DB, 0x1BF8, 0x0001);
      held = mm_dp(cpu, 0x0018);
      cpu_write_a_m(cpu, held);
      mm_set_nz(cpu, held);
      cpu->_flag_Z = (((cpu->A & 0xFFFF) & 0x8080) == 0) ? 1 : 0;
      if (cpu->_flag_Z) {                       /* BEQ ret: still waiting */
        mm_branch_taken(cpu);
        MmBlock(cpu, MML_RET);
        mm_clc(cpu);
        mm_rts(cpu);
        *out = RECOMP_RETURN_NORMAL;
        return 1;
      }

      MmBlock(cpu, MML_POKE);                   /* the button came */
      uint16 cursor = cpu_read16(cpu, cpu->DB, 0x1BF0);
      cpu_write_x_x(cpu, cursor);
      mm_set_nz(cpu, cursor);
      {
        uint32 at = 0x7F0000u + cpu_read_x16(cpu);
        uint16 pair = mm_long(cpu, at);
        cpu_write_a_m(cpu, pair);
        mm_set_nz(cpu, pair);
        uint16 kept = (uint16)(cpu_read_a16(cpu) & 0xFF00);
        mm_set_z_n16(cpu, kept);
        cpu_write_a_m(cpu, kept);
        uint16 now = (uint16)(cpu_read_a16(cpu) | 0x0002);
        cpu_write_a_m(cpu, now);
        mm_set_nz(cpu, now);
        cpu_write16(cpu, (uint8)(at >> 16), (uint16)at, cpu_read_a16(cpu));
      }
      mm_clc(cpu);
      mm_rts(cpu);
      *out = RECOMP_RETURN_NORMAL;
      return 1;
    }

    case 0x02: {                                /* clear the box, and scroll */
      MmBlock(cpu, MML_H_SCROLL);
      cpu_write_a_m(cpu, 0x0001);
      mm_set_nz(cpu, 0x0001);
      cpu_write16(cpu, cpu->DB, 0x1BF8, cpu_read_a16(cpu));
      uint16 busy = mm_dp(cpu, 0x0030);
      cpu_write_a_m(cpu, busy);
      mm_set_nz(cpu, busy);
      {                                                          /* CMP #$033C */
        uint16 a = cpu_read_a16(cpu);
        cpu->_flag_C = (a >= 0x033C) ? 1 : 0;
        mm_set_nz(cpu, (uint16)(a - 0x033C));
      }
      if (cpu->_flag_C) {                       /* BCS ret: the queue is full */
        mm_branch_taken(cpu);
        MmBlock(cpu, MML_RET);
        mm_clc(cpu);
        mm_rts(cpu);
        *out = RECOMP_RETURN_NORMAL;
        return 1;
      }

      MmBlock(cpu, MML_SCROLLBACK);
      uint16 home = cpu_read16(cpu, cpu->DB, 0x1BFA);
      cpu_write_a_m(cpu, home);
      mm_set_nz(cpu, home);
      cpu_write16(cpu, cpu->DB, 0x1BF2, cpu_read_a16(cpu));
      uint16 boxes = (uint16)(cpu_read16(cpu, cpu->DB, 0x1BFC) + 1);
      cpu_write16(cpu, cpu->DB, 0x1BFC, boxes);
      mm_set_nz(cpu, boxes);
      cpu_write16(cpu, cpu->DB, 0x1BF4, 0);
      home = cpu_read16(cpu, cpu->DB, 0x1BFA);
      cpu_write_y_x(cpu, home);
      mm_set_nz(cpu, home);
      cpu_write_a_m(cpu, 0x00C0);
      mm_set_nz(cpu, 0x00C0);
      if (!mm_jsl(cpu, Msg_CursorStep4_M0X0, MML_AFTER_SCROLL)) {
        *out = mm_propagate(cpu);
        return 1;
      }

      MmBlock(cpu, MML_AFTER_SCROLL);
      mm_step_and_return(cpu, out);
      return 1;
    }

    case 0x09: {                                /* which portrait animates */
      MmBlock(cpu, MML_H_FACE);
      if (!mm_jsr(cpu, MsgL_Step_M0X0, MML_FACE_PARAM)) {
        *out = mm_propagate(cpu);
        return 1;
      }

      MmBlock(cpu, MML_FACE_PARAM);
      uint16 cursor = cpu_read16(cpu, cpu->DB, 0x1BF0);
      cpu_write_x_x(cpu, cursor);
      mm_set_nz(cpu, cursor);
      uint16 param = mm_long(cpu, 0x7F0000u + cpu_read_x16(cpu));
      cpu_write_a_m(cpu, param);
      mm_set_nz(cpu, param);
      uint16 masked = (uint16)(cpu_read_a16(cpu) & 0x00FF);
      cpu_write_a_m(cpu, masked);
      mm_set_nz(cpu, masked);
      cpu->_flag_C = 1; cpu->P = (uint8)(cpu->P | 0x01);          /* SEC */
      {                                                          /* SBC #$000C */
        uint16 a = cpu_read_a16(cpu);
        uint32 d = (uint32)a - 0x000Cu - (1u - cpu->_flag_C);
        uint16 v = (uint16)d;
        cpu->_flag_C = (d & 0x10000) ? 0 : 1;
        cpu->_flag_V = ((((a ^ 0x000C) & (a ^ v)) & 0x8000) != 0) ? 1 : 0;
        cpu_write_a_m(cpu, v);
        mm_set_nz(cpu, v);
      }
      cpu_write_x_x(cpu, cpu_read_a16(cpu));                     /* TAX */
      mm_set_nz(cpu, cpu_read_x16(cpu));
      {                                         /* LDA $00D9FD,X -- in ROM */
        uint32 at = 0x00D9FDu + cpu_read_x16(cpu);
        uint16 v = cpu_read16(cpu, (uint8)(at >> 16), (uint16)at);
        cpu_write_a_m(cpu, v);
        mm_set_nz(cpu, v);
      }
      masked = (uint16)(cpu_read_a16(cpu) & 0x00FF);
      cpu_write_a_m(cpu, masked);
      mm_set_nz(cpu, masked);
      cpu_write16(cpu, cpu->DB, 0x1BFE, cpu_read_a16(cpu));
      mm_step_and_return(cpu, out);
      return 1;
    }

    case 0x04: {                                /* nothing -- ends the scene */
      MmBlock(cpu, MML_NOTHING);                /* the stock $00:DA20 */
      cpu_write_a_m(cpu, 0xFFFF);
      mm_set_nz(cpu, 0xFFFF);
      mm_sec(cpu);
      mm_rts(cpu);
      *out = RECOMP_RETURN_NORMAL;
      return 1;
    }

    case 0x08: case 0x0A: {                     /* a number for the screen */
      MmBlock(cpu, (code == 0x08) ? MML_H_PICTURE : MML_H_EVENT);
      const uint32 back = (code == 0x08) ? MML_PICTURE_PARAM : MML_EVENT_PARAM;
      if (!mm_jsr(cpu, MsgL_Step_M0X0, back)) {
        *out = mm_propagate(cpu);
        return 1;
      }

      MmBlock(cpu, back);
      uint16 cursor = cpu_read16(cpu, cpu->DB, 0x1BF0);
      cpu_write_x_x(cpu, cursor);
      mm_set_nz(cpu, cursor);
      uint16 param = mm_long(cpu, 0x7F0000u + cpu_read_x16(cpu));
      cpu_write_a_m(cpu, param);
      mm_set_nz(cpu, param);
      uint16 masked = (uint16)(cpu_read_a16(cpu) & 0x00FF);
      cpu_write_a_m(cpu, masked);
      mm_set_nz(cpu, masked);
      mm_sec(cpu);
      {                                                          /* SBC #$000C */
        uint16 a = cpu_read_a16(cpu);
        uint32 d = (uint32)a - 0x000Cu - (1u - cpu->_flag_C);
        uint16 v = (uint16)d;
        cpu->_flag_C = (d & 0x10000) ? 0 : 1;
        cpu->_flag_V = ((((a ^ 0x000C) & (a ^ v)) & 0x8000) != 0) ? 1 : 0;
        cpu_write_a_m(cpu, v);
        mm_set_nz(cpu, v);
      }
      {                                                          /* ASL A */
        uint16 a = cpu_read_a16(cpu);
        uint16 v = (uint16)(a << 1);
        cpu->_flag_C = (a & 0x8000) ? 1 : 0;
        cpu_write_a_m(cpu, v);
        mm_set_nz(cpu, v);
      }
      mm_pha(cpu);
      const uint32 tail = (code == 0x08) ? MML_PICTURE_TAIL : MML_EVENT_TAIL;
      if (!mm_jsr(cpu, MsgL_Step_M0X0, tail)) {
        *out = mm_propagate(cpu);
        return 1;
      }

      MmBlock(cpu, tail);
      mm_pla(cpu);
      if (code == 0x0A) {                                        /* ORA #$8000 */
        uint16 v = (uint16)(cpu_read_a16(cpu) | 0x8000);
        cpu_write_a_m(cpu, v);
        mm_set_nz(cpu, v);
      }
      mm_sec(cpu);                              /* the caller reads the carry */
      mm_rts(cpu);
      *out = RECOMP_RETURN_NORMAL;
      return 1;
    }

    case 0x0B: {                                /* end of script: just step */
      MmBlock(cpu, MML_H_EOS);
      mm_step_and_return(cpu, out);
      return 1;
    }

    default:
      break;
  }
  /* mm_handles_code let nothing else through. */
  MmNativeUnknownBlock((unsigned)code);
  *out = RECOMP_RETURN_NORMAL;
  return 1;
}

RecompReturn MmMessageStep(CpuState *cpu) {
  RecompReturn out = RECOMP_RETURN_NORMAL;
  if (mm_path_waiting(cpu) || mm_path_typing(cpu, &out)) {
    s_native_steps++;
    return out;
  }
  s_fallback_steps++;
  return MsgL_Body_M0X0(cpu);
}

static uint8_t *s_script = NULL;
static size_t s_script_len = 0;
static const char *s_script_path = NULL;
static int s_installed = 0;
static int s_written = 0;
static unsigned long s_calls = 0;
/* Bowman is drawn by the host only when asked for: MM_BOWMAN=1. */
static int s_bowman_on = 0;
/* The victory text, when the host has been given one. */
static uint8_t *s_victory_script = NULL;
static size_t s_victory_len = 0;
static int s_victory_written = 0;
/* His script, when the host has been given one. NULL means the ROM's, which
 * is what makes his own engine and the host's comparable. */
static uint8_t *s_bowman_script = NULL;
static size_t s_bowman_len = 0;

/* The buffer is written once per visit to the screen. "A visit" is detected
 * the way the screen itself would be: the engine only ever runs while a
 * conversation is up, and the cursor is set to 0 when one opens
 * ($03:B916). Re-writing on every call would fight the engine, which pokes
 * the buffer itself when the player presses the button on a {03}. */
static uint16 s_last_cursor = 0xFFFF;
static int s_damage_said = 0;

static void mm_script_write(CpuState *cpu) {
  size_t n = s_script_len;
  if (n > MM_MSG_BUFFER_LEN) n = MM_MSG_BUFFER_LEN;
  for (size_t i = 0; i < n; ++i) {
    cpu_write8(cpu, 0x7F, (uint16)(MM_MSG_BUFFER + i), s_script[i]);
  }
  /* Everything past the script is the padding the packer would have left. */
  for (size_t i = n; i < MM_MSG_BUFFER_LEN; ++i) {
    cpu_write8(cpu, 0x7F, (uint16)(MM_MSG_BUFFER + i), 0x00);
  }
  if (!s_written) {
    fprintf(stderr, "mm-message: %s, %u byte(s) into $7F:0000\n",
            s_script_path, (unsigned)n);
    if (s_script_len > MM_MSG_BUFFER_LEN) {
      fprintf(stderr, "mm-message: the script is %u bytes and the buffer "
                      "holds %u -- the rest is not reachable yet\n",
              (unsigned)s_script_len, (unsigned)MM_MSG_BUFFER_LEN);
    }
  }
  s_written++;
}

/* The engine is allowed to write into its own buffer in exactly one way: the
 * `{03}` it is waiting on becomes a `{02}` when the button comes, so the next
 * call scrolls the box. Anything else in there is damage.
 *
 * That invariant is worth checking, because breaking it is quiet. A 16-bit
 * store where one byte is now one character overwrote the byte *after* each
 * poke, and the symptoms were a stray letter, a portrait that stopped moving,
 * text from a later mission and eventually a black screen -- four different
 * complaints from one cause, none of which points at the buffer. */
static void mm_script_check(CpuState *cpu) {
  unsigned bad = 0, first = 0;
  uint8_t was = 0, now = 0;
  for (unsigned i = 0; i < s_script_len && i < MM_MSG_BUFFER_LEN; ++i) {
    uint8_t live = cpu_read8(cpu, 0x7F, (uint16)(MM_MSG_BUFFER + i));
    if (live == s_script[i]) continue;
    if (s_script[i] == 0x03 && live == 0x02) continue;  /* the one poke */
    if (!bad) { first = i; was = s_script[i]; now = live; }
    bad++;
  }
  if (bad && !s_damage_said) {
    fprintf(stderr, "mm-message: the buffer differs from the script in %u "
                    "place(s) the engine is not allowed to write -- first at "
                    "character %u, $%02X became $%02X\n", bad, first, was, now);
    s_damage_said = 1;
  }
}

static RecompReturn mm_message_body(CpuState *cpu) {
  s_calls++;
  if (s_script && (s_calls % 60) == 0) mm_script_check(cpu);
  if (s_script) {
    uint16 cursor = cpu_read16(cpu, 0x00, 0x1BF0);
    /* A conversation opening puts the cursor back to 0. That is the one
     * moment the buffer may be replaced: at any other the engine owns it. */
    if (cursor == 0 && s_last_cursor != 0) mm_script_write(cpu);
    s_last_cursor = cursor;
  }
  /* The shell is the emitter's own prologue and return epilogue, with the
   * callee replaced by MmMessageStep (tools/gen_native_shell.py). */
  return MmMessageNativeEntry(cpu);
}

/* ── who calls the stock engine, and from which screen ────────────────────
 *
 * The interlude, the ending and the briefing all still call $00:D8BF, and
 * which screen is on at the time is the thing that decides what a descriptor
 * for them would have to say. Guessing it from save states got two different
 * answers, so the host is asked instead: MM_MSG_PROBE=1 counts the calls and
 * remembers every mode $80 they came from. */
RecompReturn Msg_Step_M0X0(CpuState *cpu);

static unsigned long s_stock_calls = 0;
static uint8_t s_stock_modes[16];
static unsigned s_stock_mode_count = 0;

/* Bowman's own engine cannot be watched here: it is entry 7 of a `ptrcall`
 * dispatch, every target named in the cfg becomes a direct call to its
 * compiled body, and a native override never sees one. A probe there counts
 * zero while $8A advances, and a trampoline does not help, because the
 * emitter inlines a three-byte JMP into the calling body and calls that
 * directly too.
 *
 * So his engine is switched off at the table instead (tools/build_unified.py,
 * the `bowman` step) and the host draws the briefing itself. With it off,
 * bank_00_AACA is no longer reachable and no longer emitted, which is why
 * nothing here refers to it. */

static RecompReturn mm_stock_probe(CpuState *cpu) {
  uint8_t mode = (uint8_t)cpu_read8(cpu, 0x00, 0x0080);
  unsigned i;
  for (i = 0; i < s_stock_mode_count; ++i) {
    if (s_stock_modes[i] == mode) break;
  }
  if (i == s_stock_mode_count && s_stock_mode_count < 16) {
    s_stock_modes[s_stock_mode_count++] = mode;
  }
  s_stock_calls++;
  return Msg_Step_M0X0(cpu);
}

void MmMessageInstall(void) {
  /* Bowman first: he is drawn from the frame loop rather than through the
   * seam, so he does not depend on the seam being installed at all. */
  { const char *b = getenv("MM_BOWMAN");
    if (b && *b && *b != '0' && !s_bowman_on) {
      s_bowman_on = 1;
      /* A file is his script -- `comm_editor.py stream --block bowman`.
       * Anything else just turns the drawing on and leaves the script where
       * it has always been, in ROM, which is what makes the two comparable. */
      int is_flag = (b[0] == '1' && b[1] == 0);
      FILE *f = is_flag ? NULL : fopen(b, "rb");
      if (f) {
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (n > 0) {
          s_bowman_script = (uint8_t *)malloc((size_t)n);
          if (s_bowman_script) {
            s_bowman_len = fread(s_bowman_script, 1, (size_t)n, f);
          }
        }
        fclose(f);
      } else if (!is_flag) {
        fprintf(stderr, "mm-message: cannot read %s, using the ROM's\n", b);
      }
      if (s_bowman_script) {
        fprintf(stderr, "mm-message: drawing Bowman's briefing, %u byte(s) "
                        "from %s\n", (unsigned)s_bowman_len, b);
      } else {
        fprintf(stderr, "mm-message: drawing Bowman's briefing from ROM\n");
      }
    } }

  { const char *v = getenv("MM_VICTORY");
    if (v && *v && !s_victory_script) {
      FILE *f = fopen(v, "rb");
      if (!f) {
        fprintf(stderr, "mm-message: cannot read %s\n", v);
      } else {
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (n > 0) {
          s_victory_script = (uint8_t *)malloc((size_t)n);
          if (s_victory_script) {
            s_victory_len = fread(s_victory_script, 1, (size_t)n, f);
            fprintf(stderr, "mm-message: victory script %s, %u byte(s)\n",
                    v, (unsigned)s_victory_len);
          }
        }
        fclose(f);
      }
    } }

  const char *path = getenv("MM_SCRIPT");
  const char *probe = getenv("MM_MSG_NATIVE");
  if (!s_installed) {
    if (!(path && *path) && !(probe && *probe && *probe != '0')) return;
    if (!RecompSetNativeBody(MM_MSG_ENTRY, mm_message_body)) {
      fprintf(stderr, "mm-message: no room to register the native body\n");
      return;
    }
    s_installed = 1;
    fprintf(stderr, "mm-message: the message routine is ours, at $%06X\n",
            MM_MSG_ENTRY);
  }
  { const char *probe2 = getenv("MM_MSG_PROBE");
    static int done = 0;
    if (!done && probe2 && *probe2 && *probe2 != '0') {
      done = 1;
      if (RecompSetNativeBody(0x00D8BFu, mm_stock_probe)) {
        fprintf(stderr, "mm-message: watching the stock engine at $00D8BF\n");
      }
    } }
  if (!path || !*path || s_script) return;

  FILE *f = fopen(path, "rb");
  if (!f) {
    fprintf(stderr, "mm-message: cannot read %s\n", path);
    return;
  }
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  if (n <= 0) { fclose(f); fprintf(stderr, "mm-message: %s is empty\n", path); return; }
  s_script = (uint8_t *)malloc((size_t)n);
  if (!s_script) { fclose(f); return; }
  s_script_len = fread(s_script, 1, (size_t)n, f);
  fclose(f);
  s_script_path = path;
  fprintf(stderr, "mm-message: script %s, %u byte(s)\n", path,
          (unsigned)s_script_len);
}

/* ── Bowman ───────────────────────────────────────────────────────────────
 *
 * His engine is not reimplemented here, it is *replaced*, and that is a
 * different promise from the one the communication got. The communication's
 * C is bit-for-bit the 65816 it stands in for; his cannot be, because his
 * engine has different semantics -- it dispatches on the control byte's
 * range where the conversations dispatch on codes 1 to 11, its script is
 * read straight out of ROM instead of a buffer, and it keeps its cursor in
 * $8A and its delay in $8F. Running his briefing through one routine means
 * changing how it runs. That is deliberate; it is written down here so
 * nobody later mistakes this for a refactor.
 *
 * The screen still asks at its own rate: the trampoline sets $7E:1BE0 when
 * it wants a character, and this answers exactly those requests. A host that
 * simply typed every frame would type at the wrong speed and in the wrong
 * phases. */
#define MM_BOWMAN_FLAG 0x1BE0u

/* His engine's own state, all in direct page (D is 0 on his screen). */
#define MM_BOW_CURSOR 0x8Au
#define MM_BOW_POS    0x8Cu      /* where in the box, based at VRAM $7C00 */
#define MM_BOW_SPEED  0x8Eu
#define MM_BOW_DELAY  0x8Fu
#define MM_BOW_QUEUE  0x30u      /* the VRAM queue tail, shared with everyone */

/* His script: two rows a cell, in banks $2D and $2E. */
#define MM_BOW_UPPER  0xD000u
#define MM_BOW_LOWER  0xD040u
#define MM_BOW_BANK   0x2Du

RecompReturn Briefing_NewLine_M0X0(CpuState *cpu);  /* $00:AC61 */
RecompReturn Bowman_MouthBlip_M0X0(CpuState *cpu);          /* $00:AEA5, the mouth */
RecompReturn Briefing_ClearTextRow_M0X0(CpuState *cpu);         /* $00:AC2D */
RecompReturn Vram_RowAlign_M0X0(CpuState *cpu);            /* $00:ABB4 */
RecompReturn Briefing_AnimateSprite_M0X0(CpuState *cpu);           /* $00:ACCB */
RecompReturn Briefing_SweepScanline_M0X0(CpuState *cpu);       /* $00:ABCB */

/* His screen's own state, which every one of his codes writes. This is what
 * makes his engine inseparable from his screen: a descriptor for him has to
 * carry effects, not just addresses, or the screen is never told that the
 * text is waiting, or scrolling, or done. */
#define MM_BOW_STATE  0x84u      /* which state his phase machine is in */
#define MM_BOW_SUB    0x88u
#define MM_BOW_EVENT  0x86u      /* the forty-value event number */

/* $00:ABF0 -- his cursor walks the same +2, +$40-at-a-row-end shape the
 * conversations do, and wraps from $3000 to $B000 because his script runs on
 * into the next bank. */
static void mm_bow_step(CpuState *cpu) {
  uint16 c = (uint16)(mm_dp(cpu, MM_BOW_CURSOR) + 2);
  if ((c & 0x003E) == 0) c = (uint16)(c + 0x0040);
  if (c == 0x3000) c = 0xB000;
  cpu_write16(cpu, 0x00, (uint16)(cpu->D + MM_BOW_CURSOR), c);
}

static uint16 mm_bow_read(CpuState *cpu, uint16 row) {
  uint32 at = ((uint32)MM_BOW_BANK << 16) + row + mm_dp(cpu, MM_BOW_CURSOR);
  return cpu_read16(cpu, (uint8)(at >> 16), (uint16)at);
}

/* $00:AB65 -- three helpers every call ends with, drawing or not. */
static void mm_bow_tail(CpuState *cpu) {
  mm_jsr(cpu, Vram_RowAlign_M0X0, 0x00AB6Au);
  mm_jsr(cpu, Briefing_AnimateSprite_M0X0, 0x00AB6Du);
  mm_jsr(cpu, Briefing_SweepScanline_M0X0, 0x00AB70u);
}

static void mm_bow_write(CpuState *cpu, uint16 dp, uint16 v) {
  cpu_write16(cpu, 0x00, (uint16)(cpu->D + dp), v);
}

/* $00:AA19 -- his nine codes, and what each one tells his screen.
 *
 * The line break and the three speeds are exactly the conversations' {01}
 * and {05}/{06}/{07}, down to the same $12/$09/$02. The rest are his: they
 * set the state his phase machine reads, and the last four are not four
 * codes but four banks of one forty-value event number. */
static void mm_bowman_control(CpuState *cpu, uint16 code) {
  if (code == 0x25) {                          /* next line */
    mm_jsr(cpu, Briefing_NewLine_M0X0, 0x00AA25u);
  } else if (code == 0x26) {                   /* re-home the box */
    mm_bow_write(cpu, MM_BOW_POS,
                 (uint16)((mm_dp(cpu, MM_BOW_POS) & 0xFFE0) + 0x0044));
    for (int i = 0; i < 6; ++i) {
      mm_jsr(cpu, Briefing_ClearTextRow_M0X0, 0x00AA4Bu);
    }
    mm_bow_write(cpu, MM_BOW_STATE, 0x0009);
  } else if (code == 0x27) {                   /* wait for the button */
    mm_bow_write(cpu, MM_BOW_SUB, 0x0002);
    mm_bow_write(cpu, MM_BOW_STATE, 0x0008);
  } else if (code == 0x28) {                   /* the briefing ends */
    mm_bow_write(cpu, MM_BOW_STATE, 0x000B);
  } else if (code >= 0x29 && code <= 0x2B) {   /* typing speed */
    static const uint16 speed[3] = { 0x0012, 0x0009, 0x0002 };
    mm_bow_write(cpu, MM_BOW_SPEED, speed[code - 0x29]);
  } else if (code >= 0x2C && code <= 0x2F) {   /* one of forty events */
    uint16 glyph = mm_bow_read(cpu, MM_BOW_LOWER) & 0x000F;
    mm_bow_write(cpu, MM_BOW_EVENT,
                 (uint16)(((glyph - 1) & 0x000F) + (code - 0x2C) * 10));
    mm_bow_write(cpu, MM_BOW_STATE, 0x000A);
  }
  mm_bow_step(cpu);                            /* $00:AAC5 JSR $ABF0 */
}

/* One character of his briefing, as $00:AAE9-$00:AB64 draws it. */
static void mm_bowman_character(CpuState *cpu) {
  uint16 glyph = mm_bow_read(cpu, MM_BOW_LOWER) & 0x00FF;

  if (glyph) {                             /* the mouth moves while it types */
    cpu_write_a_m(cpu, 0x0016);
    mm_jsr(cpu, Bowman_MouthBlip_M0X0, 0x00AB09u);
  }

  uint16 pos = mm_dp(cpu, MM_BOW_POS);
  if ((pos & 0x001F) >= 0x001C) {          /* past the box: next row */
    mm_jsr(cpu, Briefing_NewLine_M0X0, 0x00AB16u);
    pos = mm_dp(cpu, MM_BOW_POS);
  }

  /* Two queue records, upper half and lower, six bytes each. */
  uint16 q = mm_dp(cpu, MM_BOW_QUEUE);
  uint16 upper = mm_bow_read(cpu, MM_BOW_UPPER);
  cpu_write16(cpu, 0x00, (uint16)(0x0400 + q), 0x0001);
  cpu_write16(cpu, 0x00, (uint16)(0x0406 + q), 0x0001);
  cpu_write16(cpu, 0x00, (uint16)(0x0402 + q),
              (uint16)((pos & 0x03FF) | 0x7C00));
  cpu_write16(cpu, 0x00, (uint16)(0x0408 + q),
              (uint16)(((pos + 0x0020) & 0x03FF) | 0x7C00));
  cpu_write16(cpu, 0x00, (uint16)(0x0404 + q), upper);
  cpu_write16(cpu, 0x00, (uint16)(0x040A + q), glyph);
  cpu_write16(cpu, 0x00, (uint16)(cpu->D + MM_BOW_QUEUE), (uint16)(q + 0x000C));

  cpu_write16(cpu, 0x00, (uint16)(cpu->D + MM_BOW_POS), (uint16)(pos + 1));
  mm_bow_step(cpu);
  cpu_write8(cpu, 0x00, (uint16)(cpu->D + MM_BOW_DELAY),
             (uint8)mm_dp(cpu, MM_BOW_SPEED));
}

static unsigned long s_bowman_requests = 0;

/* $00:A65C, entry 7 of the ptrcall table at $00:A649: the slot the `bowman`
 * step in tools/build_unified.py points at a trampoline.
 *
 * Unhooking it is unconditional in the ROM, so with the host not drawing him
 * the briefing box is empty -- which is not a fallback, it is a missing
 * screen. Putting $AACA back gives a real one, and a real A/B: his own
 * engine against the host's, without rebuilding anything. It runs
 * interpreted, because with the cfg naming the trampoline his body is no
 * longer emitted, and once a frame that costs nothing worth measuring. */
#define MM_BOW_SLOT_OFF 0x265Cu      /* file offset of $00:A65C */
#define MM_BOW_OWN_ENGINE 0xAACAu

void MmMessageRestoreBowman(unsigned char *rom, long size) {
  if (s_bowman_on || !rom || size <= (long)MM_BOW_SLOT_OFF + 1) return;
  uint16 have = (uint16)(rom[MM_BOW_SLOT_OFF] |
                         (rom[MM_BOW_SLOT_OFF + 1] << 8));
  if (have == MM_BOW_OWN_ENGINE) return;       /* an unpatched ROM */
  rom[MM_BOW_SLOT_OFF] = (unsigned char)(MM_BOW_OWN_ENGINE & 0xFF);
  rom[MM_BOW_SLOT_OFF + 1] = (unsigned char)(MM_BOW_OWN_ENGINE >> 8);
  fprintf(stderr, "mm-message: MM_BOWMAN is off, so his own engine is hooked "
                  "back up at $00:A65C\n");
}

/* ── the victory text ─────────────────────────────────────────────────────
 *
 * One per level, under the picture when a stage is won. Its block sits at
 * $7F:4000 and its screen calls the same engine the communication does, so
 * nothing about the drawing differs -- only where the host has to put the
 * script, and when.
 *
 * It cannot go in through the seam the way the chat's does: $03:A183 is a
 * direct call to the compiled body, so the override is never consulted there
 * (the same thing that put Bowman out of reach). The frame loop can still
 * reach the buffer, though, and the test for "the screen has just loaded it"
 * is simply that what is there is not what the host has: the loader
 * decompresses the ROM's copy, and the host puts its own over it.
 *
 * That is safe here in a way it would not be for the chat, because the
 * victory script never uses {03} -- so the engine never writes into its own
 * buffer, and nothing the host overwrites could have been the engine's. */
#define MM_VICTORY_BUFFER 0x4000u
#define MM_VICTORY_CHECK 16u


static void mm_victory_service(void) {
  if (!s_victory_script) return;
  unsigned i;
  for (i = 0; i < MM_VICTORY_CHECK && i < s_victory_len; ++i) {
    if (g_ram[0x10000 + MM_VICTORY_BUFFER + i] != s_victory_script[i]) break;
  }
  if (i >= MM_VICTORY_CHECK || i >= s_victory_len) return;   /* already ours */
  /* Only once the screen has put *something* there: before that the buffer
   * holds the last screen's and writing would be premature. */
  if (!g_ram[0x10000 + MM_VICTORY_BUFFER]) return;
  size_t n = s_victory_len;
  if (n > 0x4000u) n = 0x4000u;
  for (size_t j = 0; j < n; ++j) {
    g_ram[0x10000 + MM_VICTORY_BUFFER + j] = s_victory_script[j];
  }
  if (!s_victory_written) {
    fprintf(stderr, "mm-message: victory text, %u byte(s) into $7F:4000\n",
            (unsigned)n);
  }
  s_victory_written++;
}

void MmMessageDrive(void) {
  mm_victory_service();
  if (!g_ram[MM_BOWMAN_FLAG]) return;
  g_ram[MM_BOWMAN_FLAG] = 0;
  s_bowman_requests++;
  if (!s_bowman_on) return;

  CpuState *cpu = &g_cpu;

  /* $00:AACD -- the control byte decides first, before any of the typing.
   * A cell carrying one is never drawn. */
  uint16 control = mm_bow_read(cpu, MM_BOW_UPPER) & 0x00FF;
  if (control >= 0x25 && control <= 0x2F) {
    mm_bowman_control(cpu, control);
    mm_bow_tail(cpu);
    return;
  }
  if (control == 0x30) {                       /* $00:AADF -- nothing to do */
    mm_bow_tail(cpu);
    return;
  }

  /* $00:AAE9 -- a held button types at full speed, otherwise the delay has
   * to run out first. */
  uint16 held = cpu_read16(cpu, 0x00, 0x1000);
  if (!(held & 0x8080)) {
    uint8 d = (uint8)mm_dp(cpu, MM_BOW_DELAY);
    if (d) {
      cpu_write8(cpu, 0x00, (uint16)(cpu->D + MM_BOW_DELAY), (uint8)(d - 1));
      mm_bow_tail(cpu);
      return;
    }
  }
  mm_bowman_character(cpu);
  mm_bow_tail(cpu);
}

void MmMessageReport(void) {
  if (!s_installed) return;
  if (s_stock_calls) {
    fprintf(stderr, "mm-message: the stock engine ran %lu time(s), from mode",
            s_stock_calls);
    for (unsigned i = 0; i < s_stock_mode_count; ++i) {
      fprintf(stderr, " $%02X", s_stock_modes[i]);
    }
    fprintf(stderr, "\n");
  }
  if (s_victory_written) {
    fprintf(stderr, "mm-message: the victory buffer was written %d time(s)\n",
            s_victory_written);
  }
  if (s_bowman_requests) {
    fprintf(stderr, "mm-message: Bowman's screen asked for %lu character(s)\n",
            s_bowman_requests);
  }
  fprintf(stderr, "mm-message: %lu call(s), buffer written %d time(s), "
                  "%lu step(s) native / %lu handed back\n",
          s_calls, s_written, s_native_steps, s_fallback_steps);
}

#else

void MmMessageInstall(void) {}
void MmMessageReport(void) {}
void MmMessageDrive(void) {}
void MmMessageRestoreBowman(unsigned char *rom, long size) { (void)rom; (void)size; }

#endif
