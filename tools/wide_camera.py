#!/usr/bin/env python3
"""The battlefield camera, told how wide the picture actually is.

`Camera_StepTowardCursorX` (`$00:CE0E`) eases the camera toward `cursor_x * 48
- $9C` and clamps the step to four pixels a frame. `$9C` is 156, and 156 is a
position in the **original 256-pixel view** -- so the map cursor is pinned
there and the world slides under it. On a 684-pixel canvas that leaves
everything right of 256 as scenery the cursor can never reach.

This turns the single anchor into a band. The camera `C` is left alone while

    T - right <= C <= T + left        T = cursor_x * 48 - 156

and eased to the nearer edge of that band when it is outside, so the cursor's
own screen position is free to move across `[156 - left, 156 + right]` -- the
whole canvas -- and the map only scrolls at the ends of it.

`right` and `left` are `$7E:1BE4` and `$7E:1BE6`, which the host writes once a
frame from the canvas it is actually drawing. **Both zero is the stock game
exactly**: the band collapses to the single value `T`, every path returns `T`,
and that is what a cold WRAM and a host without a canvas both give. Neither
word is addressed by any instruction in the stock ROM.

The patch replaces `SBC #$009C` with `JSR` to here, three bytes for three, and
returns the clamped target in A for the caller to carry on with. The caller's
"has the camera arrived" test keeps working, because inside the band the
answer is the camera itself and the difference it tests is zero.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from asm65816 import assemble

RIGHT = 0x1BE4      # room to the right of the original view, in pixels
LEFT = 0x1BE6       # and to its left
TICK = 0x1BE8       # the pacer's countdown, managed by the patch itself

SOURCE = """
camx:   SBC #$009C          ; the caller's own centring offset. Carry is set:
                            ; the caller does SEC before reading the product.
        PHA                 ; T, the camera the stock game would ease toward
        CLC
        ADC $1BE6           ; hi = T + left, the band's upper edge
        CMP $0020           ; against the camera itself
        BCC clamp_hi        ; hi < C: the camera is right of the band
        PLA
        PHA
        SEC
        SBC $1BE4           ; lo = T - right, the lower edge
        CMP $0020
        BCS clamp_lo        ; lo >= C: the camera is left of the band
inside: PLA                 ; neither: the camera stays where it is, and the
        LDA $0020           ; caller's arrival test then reads zero
        RTS
clamp_hi:
        PLA
        CLC
        ADC $1BE6
        RTS
clamp_lo:
        PLA
        SEC
        SBC $1BE4
        RTS

; -- pacing the cursor -----------------------------------------------------
;
; The cursor does not step from where it is: BaseDeploy_MovementDispatch
; ($00:CF9B) starts from $1DC4, the *latched* cursor, and the latch happens
; only on the frame the camera arrives. That is what sets the cursor's speed
; in the stock game -- the camera moves four pixels a frame and a cell is 48,
; so a cell takes twelve frames, and the player sees the world scroll smoothly
; rather than the cursor jump.
;
; A band of standing-still camera has no arrival to pace it. Left alone the
; latch fires every frame and the cursor runs twelve times too fast, which is
; what came back from play: "much too fast left or right; when it moves the
; camera it is normal speed."
;
; So inside a band the latch is paced. This replaces the five bytes that ask
; "has the camera arrived" and answers the same question with the same flag,
; plus the pacing for when the answer would otherwise be yes every frame.
; Outside a band -- every screen the host does not widen, and a cold WRAM --
; it answers exactly what those five bytes did.
pace:   SEC
        SBC $0062           ; the vertical difference, as the caller had it
        ORA $0060           ; ... or the horizontal: zero means arrived
        BEQ arrived
        STZ $1BE8           ; still travelling, so it is pacing itself: leave
        RTS                 ; the counter ready to pass on the frame it lands
arrived:
        LDA $1BE4
        ORA $1BE6
        BEQ out             ; no band: arrived means arrived, and A is zero
        DEC $1BE8
        BPL blocked
        LDA #$000B          ; twelve frames, the time a cell took at 4 px each
        STA $1BE8
        LDA #$0000          ; zero: let the cursor step this frame
        RTS
blocked:
        LDA #$0001          ; not zero: the caller skips the latch
out:    RTS
"""

CFG_BEGIN = "# --- BEGIN wide_camera generated roots ---"
CFG_END = "# --- END wide_camera generated roots ---"


def cfg_block(labels):
    """The cfg line for this routine, from the label the assembler resolved.

    It is reached by a `JSR` from inside a compiled routine, so the analyzer
    walks into it on its own; the root is here so that it is named in the
    census rather than appearing as an anonymous stretch of bank $00."""
    return "\n".join([
        CFG_BEGIN,
        "# Written by tools/wide_camera.py. Do NOT hand-edit: the address",
        "# moves whenever the engine ahead of it changes size.",
        "func %-29s %04x  entry_mx:0,0   # %s"
        % ("Camera_ClampToCanvas", labels["camx"] & 0xFFFF,
           "$00:CE2B JSRs here; returns the clamped camera target in A"),
        "func %-29s %04x  entry_mx:0,0   # %s"
        % ("Camera_PaceCursorLatch", labels["pace"] & 0xFFFF,
           "$00:CE8E JSRs here; zero in A means the cursor may step"),
        CFG_END]) + "\n"


def build(org):
    """(bytes, labels) for the patch assembled at `org`."""
    return assemble(SOURCE, org)


def main():
    code, labels = build(0x00DE98)
    print("wide camera: %d bytes" % len(code))
    for name, addr in sorted(labels.items(), key=lambda kv: kv[1]):
        print("  $%04X  %s" % (addr & 0xFFFF, name))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
