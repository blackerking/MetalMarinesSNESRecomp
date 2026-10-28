#!/usr/bin/env python3
"""Stream a sprite's graphics even when the game has culled it.

Seen in play: a Metal Marine standing in the widescreen margins does not walk,
it glides. The animation is the reason, and it is not in the tile number.

`Oam_EmitSprite` (`$00:9481`) queues the sprite's *graphics* into the VRAM list
once a frame, through `$00:9542`, which is called from `$00:950F`. A sprite the
game culls -- x outside -31..255, y outside -31..223 -- branches to the tail at
`$00:951B` long before that, so nothing is uploaded and the tile slot in VRAM
keeps whatever pose was last written into it. The canvas reads VRAM, so the
marine in the margin is frozen mid-stride.

The cull is right about OAM: a 9-bit x of 312 would wrap to -200 and put the
sprite back on the left of the real screen. It is only the upload that the
margins need, and the upload touches nothing the PPU shows except the sprite's
own tiles.

So the tail gets a second chance at it:

    $00:951B  TYA / CLC / ADC #$0008 / TAY/RTS  -> JMP here, and the tail is
                                                   done here instead

The call at `$00:950F` is left alone, so a sprite that was not culled streams
exactly as it always did. This only catches the ones the cull sent past it,
and it works out which those are by repeating the routine's own test on the
same entry and the same origin.

**What this costs.** `VramQueue_Drain` spends at most 28 units a frame, so
uploads for sprites nobody can see compete with uploads for sprites the player
is looking at. That is the whole risk, and `MM_WIDE_SPRITES=0` is how it is
measured rather than argued: the host leaves `$7E:1BEA` at zero and the same
save state is differenced frame by frame with the patch and without.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from asm65816 import assemble

SOURCE = """
; Reached by JMP from $00:951B, where the normal path falls through and every
; cull branch lands. Y is the list entry either way, and the stack is level.
;
; The original call at $00:950F stays where it is, so an uncelled sprite is
; streamed exactly as it always was. This only has to catch the ones the cull
; sent past it -- and it works out which those are by doing the same test the
; routine did, from the same entry and the same origin in dp $40/$42.
stream: LDA $1BEA           ; the host's switch; zero is the stock game
        BEQ tail
        LDA $0000,Y         ; dx
        CMP #$8000
        BEQ tail            ; the empty-slot sentinel: nothing was drawn
        CLC
        ADC $0040
        CMP #$0100
        BCC checky          ; x < 256: on screen
        CMP #$FFE1
        BCS checky          ; x >= -31: on screen
        BRA culled
checky: LDA $0002,Y         ; dy
        CMP #$8000
        BEQ tail
        CLC
        ADC $0042
        CMP #$00E0
        BCC tail            ; y < 224: on screen, so $00:950F already streamed
        CMP #$FFE1
        BCS tail
culled: LDA $0006,Y         ; the entry's flag word
        CMP #$0002
        BCC tail            ; under 2 the stock path streams nothing either
        LDA $003A
        BEQ tail            ; and dp $3A off means the caller wants none
        PHX                 ; $00:9542 takes X for the queue cursor
        LDA $0036
        AND #$FE00
        EOR $0004,Y
        AND #$FE00
        STA $0046
        LDA $0036
        CLC
        ADC $0004,Y
        AND #$01FF
        ORA $0046           ; the OAM word, as $00:94EB..$9509 builds it
        JSR $9542
        PLX
tail:   TYA                 ; and the tail this replaced, unchanged
        CLC
        ADC #$0008
        TAY
        RTS
"""

# $00:951B, the seven bytes of the tail this replaces with a JMP.
TAIL_AT = 0x00951B
TAIL_WAS = bytes((0x98, 0x18, 0x69, 0x08, 0x00, 0xA8, 0x60))

# $7E:1BEA, written by the host once a frame. Zero is the stock game, and
# that is what a cold WRAM gives. The switch is inside the patch rather than
# in the ROM image because this routine does **not** run interpreted: the
# emitter compiles its body, so writing the original bytes back at load time
# -- the way Bowman's engine is hooked back up -- changes nothing at all.
# Measured: a marker instruction at $00:951B in the ROM image never once ran.
SWITCH = 0x1BEA

CFG_BEGIN = "# --- BEGIN sprite_stream generated roots ---"
CFG_END = "# --- END sprite_stream generated roots ---"


def cfg_block(labels):
    return "\n".join([
        CFG_BEGIN,
        "# Written by tools/sprite_stream.py. Do NOT hand-edit: the address",
        "# moves whenever anything ahead of it in bank $00 changes size.",
        "func %-29s %04x  entry_mx:0,0   # %s"
        % ("Oam_StreamAndAdvance", labels["stream"] & 0xFFFF,
           "$00:951B JMPs here; ends with the RTS that tail did"),
        CFG_END]) + "\n"


def build(org):
    return assemble(SOURCE, org)


def main():
    code, labels = build(0x00DEE2)
    print("sprite stream: %d bytes" % len(code))
    for name, addr in sorted(labels.items(), key=lambda kv: kv[1]):
        print("  $%04X  %s" % (addr & 0xFFFF, name))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
