#!/usr/bin/env python3
"""The message engine rewritten to read a linear stream, as source.

A character costs four bytes in the stock format: two for its tilemap entry,
two for the blank upper half above it, and half of each of those is the
attribute `$20` repeated. The same script as one byte per character is a
quarter of the size, which turns 4064 characters of room into 16384 in the
same buffer (docs/UNIFIED.md).

This is that engine. It is the stock one at `$00:D8BF` with four differences
and no others -- `tools/msg_engine.py` models both and proves they draw the
same thing, event for event, over every scene of every conversation:

| | stock | here |
|---|---|---|
| the script byte | `$7F0040,X`, `AND #$03FF` | `$7F0000,X`, `AND #$00FF` |
| the upper tile | `$7F0000,X`, the blank row above | the constant `$2000` |
| the blinking arrow | entry 3 of the buffer's row 0 | `arrows`, four words here |
| the step | `+2`, and `+$40` again at a row's end | `+1` |

Two handlers are not copied at all, because they touch neither the buffer nor
the cursor: `$00:DA20` ("nothing", which ends a scene) and the face table at
`$00:D9FD`. The dispatch table points straight at them.

It goes at `$00:DD19`, the start of 8871 free bytes in the same bank as the
handlers, so every jump stays bank-local and the routine is reachable from the
screens with an ordinary `JSL`.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from asm65816 import assemble

ORG = 0x00DD19
ATTR = 0x2000

SOURCE = """
; ── the table the dispatcher jumps through ($00:DA25 is the stock one) ────
table:  WORD h_newline       ; {01} next line
        WORD h_scroll        ; {02} clear the box
        WORD h_wait          ; {03} wait for the button
        WORD $DA20           ; {04} nothing -- the stock handler, unchanged
        WORD h_slow          ; {05} typing speed
        WORD h_medium        ; {06}
        WORD h_fast          ; {07}
        WORD h_picture       ; {08} which picture the screen puts up
        WORD h_face          ; {09} which portrait animates while it types
        WORD h_event         ; {0a} another event
        WORD h_eos           ; {0b} end of script

; Row 0 of the stock buffer, as much of it as anything reads: the wait
; handler fetches entry 0 or entry 3 by the frame counter, and blinks the
; arrow against the blank. In a linear stream there is no row 0, so the two
; entries it wants live here.
arrows: WORD $2000
        WORD $2001
        WORD $2002
        WORD $2027           ; entry 3: the arrow. build_unified.py writes it.

; ── entry: called long, once a frame ──────────────────────────────────────
entry:  PHB
        PHK
        PLB
        JSR body
        PLB
        RTL

body:   DEC $1BF8           ; the per-character delay
        BNE ret
reload:                     ; a button held types at full speed
        LDX #$0001
        LDA $10
        BIT #$8080
        BNE armed
atspeed:
        LDX $1BF6
armed:  STX $1BF8
char:   LDX $1BF0
        LDA $7F0000,X
        AND #$00FF          ; one byte now, so the next character is not in A
        DEC A
        CMP #$000B
        BCS draw
decode:                     ; the emitter's block starts here, not at the JMP
        ASL A
        TAX
dispatch:
        JMP (table,X)

draw:   LDA $1BFE           ; the portrait moves while it talks
        BEQ upper
sfx:
        JSL $00DA3B
upper:  LDA #$2000          ; the row above a line of text is always blank
        LDY $1BF2
        JSL $00D6F3
after_upper:
        LDX $1BF0
        LDA $1BF2
        CLC
        ADC #$0020
        TAY
        LDA $7F0000,X
        AND #$00FF
        ORA #$2000          ; the attribute the tilemap entry used to carry
        JSL $00D6F3
after_lower:
        INC $1BF2
        INC $1BF4
step:   INC $1BF0
ret:    CLC
        RTS

; ── the handlers, as they stand at $00:D931 on ────────────────────────────
h_newline:                  ; $00:D931
        LDA $1BF2
        SEC
        SBC $1BF4
        CLC
        ADC #$0040
        STA $1BF2
        STZ $1BF4
        BRA step

h_scroll:                   ; $00:D989
        LDA #$0001
        STA $1BF8
        LDA $30
        CMP #$033C
        BCS ret
scrollback:
        LDA $1BFA
        STA $1BF2
        INC $1BFC
        STZ $1BF4
        LDY $1BFA
        LDA #$00C0
        JSL $00D711
after_scroll:
        JMP step

h_wait:                     ; $00:D944
        LDA $18
        BIT #$8080
        BNE blank
blink:
        LDA $02
        AND #$003F
        LDX #$0006
        CMP #$0020
        BCS fetch
blink2:
        AND #$0004
        BEQ fetch
blank:  LDX #$0000
fetch:  LDA $1BF2
        CLC
        ADC #$0020
        TAY
        LDA arrows,X        ; here, not out of the buffer
        JSL $00D6F3
after_arrow:
        LDA #$0001
        STA $1BF8
        LDA $18
        BIT #$8080
        BEQ ret
poke:
        LDX $1BF0           ; the button came: turn this {03} into a {02}
        LDA $7F0000,X       ; A 16-bit store was right when an entry was two
        AND #$FF00          ; bytes wide. One byte is one character now, so
        ORA #$0002          ; the next one is read back and put straight down
        STA $7F0000,X       ; again -- only this character changes.
        CLC                 ; `ret` is CLC/RTS and is now out of BRA range;
        RTS                 ; writing it here beats jumping back, which cost
                            ; the analyzer the width proof for the whole entry

h_slow: LDA #$0012          ; $00:D9AF
        BRA speed
h_medium:
        LDA #$0009          ; $00:D9B4
        BRA speed
h_fast: LDA #$0002          ; $00:D9B9
speed:  STA $1BF6
        STA $1BF8
        JMP step

h_picture:                  ; $00:D9C5
        JSR step
picture_param:
        LDX $1BF0
        LDA $7F0000,X
        AND #$00FF
        SEC
        SBC #$000C
        ASL A
        PHA
        JSR step
picture_tail:
        PLA
        SEC                 ; carry set: the caller advances the phase
        RTS

h_face: JSR step            ; $00:D9DE
face_param:
        LDX $1BF0
        LDA $7F0000,X
        AND #$00FF
        SEC
        SBC #$000C
        TAX
        LDA $00D9FD,X       ; the stock table, reused where it stands
        AND #$00FF
        STA $1BFE
        JMP step

h_event:                    ; $00:DA01
        JSR step
event_param:
        LDX $1BF0
        LDA $7F0000,X
        AND #$00FF
        SEC
        SBC #$000C
        ASL A
        PHA
        JSR step
event_tail:
        PLA
        ORA #$8000
        SEC
        RTS

h_eos:  JMP step            ; $00:DA1D
"""


# What each label is, for the cfg the recompiler reads. Hand-written
# addresses in that file go wrong with the first edit of the engine -- roots
# point short, into the middle of instructions, and the tier quietly loses
# compiled variants including the entry's own body. The assembler knows
# where everything is; nothing else should be guessing.
ROOTS = [
    ("entry",     "MsgL_Entry",       "JSL here, once a frame; carry set on return means the scene is over"),
    ("body",      "MsgL_Body",        "the entry's bank-setting wrapper calls this"),
    ("h_newline", "MsgL_NextLine",    "{01} next line: $1BF2 back by the column $1BF4 and on by $40, the column 0"),
    ("h_scroll",  "MsgL_ClearBox",    "{02} clear the box, and scroll to it"),
    ("h_wait",    "MsgL_WaitButton",  "{03} wait, blinking the arrow from the table at $DD2F"),
    ("h_slow",    "MsgL_SpeedSlow",   "{05} typing speed: $1BF6/$1BF8 = $12 frames a character"),
    ("h_medium",  "MsgL_SpeedMedium", "{06} typing speed: 9 frames a character"),
    ("h_fast",    "MsgL_SpeedFast",   "{07} typing speed: 2 frames a character"),
    ("h_picture", "MsgL_Picture",     "{08}n -- returns carry set with the number in A"),
    ("h_face",    "MsgL_Face",        "{09}n -- which portrait animates"),
    ("h_event",   "MsgL_Event",       "{0a}n -- returns carry set with bit 15 on"),
    ("h_eos",     "MsgL_EndOfScript", "{0b}, the stock engine's end of script: here it only "
                                      "steps past the byte, through MsgL_Step"),
    ("step",      "MsgL_Step",        "INC $1BF0 / CLC / RTS: the script one byte on, carry clear -- the "
                                      "tail the byte-taking handlers share, and what src/mm_message.c "
                                      "calls for {08}, {09} and {0a}"),
]

# The eleven the dispatcher jumps through, in code order. Entry 4 is the stock
# handler at $00:DA20, reused where it stands.
DISPATCH = ["h_newline", "h_scroll", "h_wait", None, "h_slow", "h_medium",
            "h_fast", "h_picture", "h_face", "h_event", "h_eos"]

CFG_BEGIN = "# --- BEGIN linear_engine generated roots ---"
CFG_END = "# --- END linear_engine generated roots ---"


def cfg_block(labels):
    """The cfg lines for this engine, from the labels the assembler resolved."""
    out = [CFG_BEGIN,
           "# Written by tools/linear_engine.py. Do NOT hand-edit: every",
           "# address here moves whenever the engine does, and a root that is",
           "# a few bytes stale points into the middle of an instruction --",
           "# which costs the tier the bodies it cannot then prove.",
           "#",
           "# The handlers are reached only through the dispatch below, so",
           "# each needs a root of its own: an indirect jump is where the",
           "# analyzer stops."]
    for lab, name, note in ROOTS:
        out.append("func %-29s %04x  entry_mx:0,0   # %s"
                   % (name, labels[lab] & 0xFFFF, note))
    targets = ",".join("00da20" if d is None else "00%04x" % (labels[d] & 0xFFFF)
                       for d in DISPATCH)
    jmp = labels["dispatch"]           # labelled, not counted out by hand
    out += ["",
            "# $00:%04X JMP (table,X), the same eleven codes the stock"
            % (jmp & 0xFFFF),
            "# dispatcher takes.",
            "indirect_dispatch %04x 11 ptrtail targets:%s" % (jmp & 0xFFFF, targets),
            CFG_END]
    return "\n".join(out) + "\n"


def labels_header(labels, bank=0x00):
    """Every label as a 24-bit constant, for the native paths.

    A path taken over in C has to name the blocks it walks and the address
    each `JSL` returns to. Those move whenever the engine does -- which is
    exactly how seven cfg roots came to point into the middle of
    instructions -- so nothing names them by hand."""
    out = ["/* Generated by tools/build_unified.py from tools/linear_engine.py.",
           " * Do NOT hand-edit, and do not commit: it is derived output.",
           " *",
           " * Every label in the engine, as the address the recompiler knows",
           " * it by. The native paths in src/mm_message.c name blocks and JSL",
           " * return points through these, so an edit to the engine moves",
           " * them together instead of leaving one behind.",
           " */",
           "#ifndef MM_NATIVE_LABELS_H",
           "#define MM_NATIVE_LABELS_H",
           ""]
    for name in sorted(labels, key=lambda k: labels[k]):
        out.append("#define MML_%-16s 0x%06Xu"
                   % (name.upper(), (bank << 16) | (labels[name] & 0xFFFF)))
    out += ["",
            "/* Not one of ours: the stock handler the dispatch table points",
            " * straight at rather than copying (entry 4, {04}). */",
            "#define MML_NOTHING          0x00DA20u",
            "", "#endif", ""]
    return "\n".join(out)


def build(org=ORG, arrow=0x27):
    """(bytes, labels). `arrow` is the main font's arrow tile, which the
    unified ROM moves -- it is written into the four-word table."""
    src = SOURCE
    if arrow != 0x27:
        src = src.replace("WORD $2027", "WORD $%04X" % (ATTR | arrow))
    return assemble(src, org)


def main():
    code, labels = build()
    print("linear engine: %d bytes at $%02X:%04X"
          % (len(code), ORG >> 16, ORG & 0xFFFF))
    for name, addr in sorted(labels.items(), key=lambda kv: kv[1]):
        print("  $%04X  %s" % (addr & 0xFFFF, name))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
