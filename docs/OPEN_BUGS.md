# Open bugs

Things seen in play: what is open, what is known about it and what would close
it; and, briefly, the causes of the ones that are fixed, because each says
something about the code that still holds.

## Open: the Enhanced win screen's Mode 7 runs off the end

**Seen in play, on the Enhanced hack.** The victory sequence's Mode 7 picture
zooms in correctly and then, where it should drift, flips: `M7X`, `M7Y` and the
Mode 7 scroll climb about 600 a frame past their 13-bit range. They climb because
the camera `$20`/`$22` does, by a per-frame step `$19FA` that `$03:A2EB`'s
animation script reader takes from the table behind `$8A` -- and at the frame it
breaks `$8A` points where no script entry is. The canvas is not involved (the
oracle reads 100%), and the hack's Mode 7 code is the original's. **What would
close it:** who sets `$8A` to that value, traced from the save state. Details in
[RENDERER.md](RENDERER.md#the-win-screens-mode-7-runs-its-registers-off-the-end).

## Fixed

**`WIN THIS STAGE` during the attack-to-map fade stopped the picture.** The
save state taken then had `$80 = $10` and `$84 = $14` -- the victory screen --
with the map still on the glass and `$86`, the screen's phase counter, at
`$0001`. Phases advance two at a time and the dispatcher jumps through
`JMP ($xxxx,X)` with X taken from `$86`, so an odd value jumps to half of one
table entry and half of the next; a working victory screen has `$001E`. The
cheat now clears `$86`, waits for mode `$07`, where the game runs its own
victory test, and waits while the mosaic register is on: `$03:AA2F` writes it
and counts `$8A` down, and the fade is over when it is off again.

Tested on the failure itself: save states taken inside the mosaic that brings
the battlefield back after an attack (from save state 5, at seven points
across it, the register going `$F3` down to `$23`). From every one the cheat
defers for 5 to 57 frames, fires as the mosaic ends, and the victory screen
types its narration; from states before the mosaic (the screen black, already
mode `$07`) and after it, it fires at once with the same result.

**A third ICBM derailed the game.** A deadline yield deep in a call chain
returned the unwind sentinel, the interpreter consuming it returned to its
caller, and that caller yielded again with its own block's PC -- one resume PC
for two yields, the outer one winning, so the inner `RTL` resumed a frame too
high and the stack ran a byte adrift. The record count was never the cause;
it only made a mid-chain deadline more likely. Fixed upstream in the runtime
(`5ae0541`, "Propagate nested deadline unwinds to the scheduler owner",
reported as #109), which the pin includes.

**How `WIN THIS STAGE` wins.** The victory test is at `$00:88A1`: the screen
dispatcher calls `Bases_CountPerSide` (`$00:CD4C`), which counts the type
**`$3D`** records -- the bases -- with `y < $20` into X and the player's into
Y, and branches past the victory on `X != 0`; `$00:8901` uses Y for the losing
side. So it is "the enemy has no base", and the dispatcher reaches that line
only on a screen change. The cheat does what a real victory does: clears the
record array (`$03:80D4`), sets `$80 = $10`, `$82 = 0`, `$84 = $14`, and
advances `$7E:1D02`. Clearing the records also keeps it there: if the
dispatcher recomputes the mode, it counts no bases and reaches `$10` again.
Mode `$10` is the victory screen.

**`RESTART GAME` crashed.** `RtlReset` dereferences `g_spc_player`, which a host
driving the guest's own APU upload leaves NULL -- a state `host_main.h`
documents as supported (`patches/0004`). The reset also calls
`cpu_state_init`, because nothing in the runner initialises `g_cpu`.

**`MORE UNITS` in the Enhanced tier.** The cheat raises the build limit by
writing the immediate of the check in the loaded ROM image, and finds it by
the count-and-compare run around it, which is identical in both ROMs:

```
98           TYA            ; the island's record count
AE B8 1D     LDX $1DB8      ; the selected build type
E0 48 00     CPX #$0048     ; the ICBM, which counts as nine
D0 04        BNE +4
18 69 08 00  CLC : ADC #$0008
```

The immediate sits `$11` past the start of that run: file `0x004237` in the
original, `0x004790` in the hack. At the original's offset the Enhanced ROM
holds the `ADC` of `$00:C237` (`LDA $88 / ADC #$0000 / AND #$0001 / STA $88`),
and the hack ships 80 at its own site, so there the cheat changes nothing. A
save state taken while an image is patched carries the patch's effects with
it.
