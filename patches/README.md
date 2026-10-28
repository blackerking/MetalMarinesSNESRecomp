# Patches against the pinned `snesrecomp` submodule

`snesrecomp` is a third-party upstream (mstan/snesrecomp) pinned as a
submodule, so fixes to the shared runtime can't simply be committed here.
Where a fix has to live inside the submodule, it is carried as a patch in
this directory and applied by `tools/apply_runtime_patches.sh` (which
`tools/bootstrap.sh` runs for you).

The script is idempotent: it skips any patch that already applies cleanly in
reverse, so re-running bootstrap on an already-patched checkout is a no-op.

Not every shared-runtime gap belongs here. The preferred fix is still the one
this project already uses for HDMA: reimplement the missing piece in
`src/main.c` and leave the submodule pristine (see the `hdma_do_line` comment
there). A patch is only appropriate when the defect is inside the 65816 core
itself, where the host has no seam to work through.

## 0001 — interp816: emulation-mode stack page

`TXS` and `TCS` wrote the stack pointer without applying the 65816's
emulation-mode rule that the stack is locked to page 1 (`SH` forced to `$01`,
only `SL` loaded). Every other write to `sp` in the interpreter already
applied it — `interp816_pushByte`/`pullByte` re-apply it after each
increment/decrement, and `interp816_setFlags` applies it on entry to
emulation mode — so these two opcodes were the only way out.

The consequence is quiet rather than fatal, which is why it survived: the
canonical SNES reset preamble is

```
LDX #$ff
TXS          ; emulation mode -> S must become $01ff
CLC
XCE          ; native mode, S stays where TXS put it
```

so the stack came up at `$00ff` instead of `$01ff` and stayed there for the
entire run — nothing moves it again after reset. Both pages are WRAM, so the
game still runs; it just runs with its whole stack sitting on top of direct
page `$00xx`, silently overwriting whatever the game keeps there.

In Metal Marines that surfaced as the flickering HUD: the ROM points HDMA
channel 0's table at direct page `$f0` and relies on the header byte being
zero (channel terminates immediately, no effect). Stack pushes landed on that
byte, so on frames where the residue happened to be nonzero the channel
chased an indirect pointer into unmapped bank `$00`, read open bus, and
scrolled BG3 — the HUD layer — by a scanline. Whether a given frame flickered
came down to what the last push left behind. See `docs/ROM_MAP.md`.

This is a general 65816 correctness fix, not a Metal Marines workaround, and
is worth sending upstream.

## 0002 — MSVC: align the pixel priority buffers portably

`snesrecomp` `4dc1d9f` (2026-09-02) aligned `PpuPixelPrioBufs` to 8 bytes with
`} __attribute__((aligned(8))) PpuPixelPrioBufs;`. MSVC's C compiler has no
`__attribute__`, so `ppu.h` -- and with it every file that includes it -- stops
compiling: C2143 at the closing brace, then a cascade through `struct Ppu`.
Nothing else in the runner uses the GCC spelling unguarded.

The patch spells the same alignment as `__declspec(align(8))` before the
`struct` keyword under MSVC and keeps `__attribute__` everywhere else. The
layout is unchanged; the reason for the alignment (a `uint64` fill in
`ClearBackdrop`, fatal on ARM) is upstream's and still holds. Filed upstream
as [#164](https://github.com/RetroPortingToolKit/snesrecomp/issues/164) on
2026-10-12; with it, upstream's `tests/interp816/bridge_test.c` builds under
MSVC (`cl /std:c11`) and passes.

## 0004-rtlreset-null-spc-player.patch

Filed upstream as
[#132](https://github.com/RetroPortingToolKit/snesrecomp/issues/132).
`RtlReset` dereferences `g_spc_player` unguarded, though `host_main.h`
documents NULL as supported and the creation site checks it.

## 0005-native-body-override.patch

`RecompSetNativeBody(pc24, fn)` -- let a port take one routine over entirely,
at its own address, so every caller keeps working unchanged.

A static recompilation does not have to stay inside the machine it came from.
Once a routine is understood, reimplementing it in C is both clearer than
patching 65816 into a ROM's free space and free of that machine's limits: a
text engine rewritten this way could read a script of any length from a file
instead of a 16 KB buffer addressed by a 16-bit cursor.

The override is a linear scan of at most eight entries in front of the
binary search in `_cpu_dispatch_find`, which is the one choke point all four
lookup paths go through -- so no lookup site had to be touched. Registering
NULL removes an override.

Filed upstream as
[#133](https://github.com/RetroPortingToolKit/snesrecomp/issues/133).

## 0006-emitter-host-seams.patch

Three cfg directives for code the recompiler should compile although a host
edits it, watches it, or a hack bent it. Without the first two, a routine a
host edits or watches can only be kept honest by leaving it to the
interpreter.

**`live_operand <pc16>`** -- the immediate operand of the instruction at that
site is read from the ROM image at run time instead of being folded into the
generated C. `CMP #$0040` becomes `cpu_read16(cpu, 0x00, (uint16)(pc + 1))`
where `0x40` was, at the instruction's own width. The cycle charge comes from
the opcode, which is still the immediate form, so timing does not move. A
site that is not an immediate is rejected at emit time.

This project's MORE UNITS cheat raises the build limit by writing that
immediate (`$00:C236`) in the loaded ROM; without `live_operand` the whole
placement routine, and the sub-mode dispatcher above it, would have to stay
interpreted.

**`entry_hook <pc16> <c_function>`** -- the compiled routine at that address
calls `void c_function(CpuState *cpu, uint32 pc24)` once per entry, with the
caller's registers, before its first instruction runs: the compiled
counterpart of `interp_bridge_set_pre_opcode_hook`. The call sits after the
entry block's deadline check, so an entry that yields to the interpreter at
that point is seen by the interpreter's hook instead; a flag keeps a branch
back to the entry block from reporting the call again.

This project records every call of the sprite-list routine `$00:9437` for the
widescreen renderer; without `entry_hook` the routine would have to run under
`force_lle` for the pre-opcode hook to see every call.

Both come with tests (`tests/v2/test_live_operand.py`,
`tests/v2/test_entry_hook.py`). The native analyzer ignores both directives,
as it ignores every directive it does not know: neither changes control flow
or widths.

**`brk_rti <pc16>`** -- the BRK at that site is a two-byte no-op: the native
BRK vector points at a bare `RTI`, so on hardware the interrupt pushes PB,
the address past the signature byte and P, and the RTI pulls them straight
back. Both decoders (Python and the native analyzer) fall through it with
the widths and PHP stack unchanged, the analyzer does not count it as
poison, and the emitter writes the four stack bytes and charges the RTI's
seven cycles. The emitter checks the vector and the opcode, so a BRK that
goes anywhere else is rejected. Explicit per site, not inferred from the
vector: zero-filled data decodes as `BRK #$00` too, and the decoder should
keep stopping there. The Enhanced hack inserts `00 00` into its own code in
two places and relies on exactly this (docs/ENHANCED.md). Tests:
`tests/v2/test_brk_rti.py`, and two in `recompiler-rs` (`brk_rti_parse`,
`brk_rti_site_falls_through`). It lives in this patch rather than its own
because its plumbing sits beside the other two directives' -- separate
patches whose hunks touch each other cannot each be reverse-checked by
`apply_runtime_patches.sh`.

`live_operand` and `entry_hook` are proposed upstream as
[#166](https://github.com/RetroPortingToolKit/snesrecomp/issues/166) (the
patch applies to `main`, `e54427b`, unchanged), `brk_rti` on its own as
[#167](https://github.com/RetroPortingToolKit/snesrecomp/issues/167).

## 0007-idle-poll.patch

`interp_bridge_set_idle_poll(pc24)` -- declare one instruction the poll of a
pure interrupt wait: what it reads changes only when an interrupt handler
runs.

The bridge already recognises a cooperative wait: when the CPU state and
memory stop changing across iterations it yields "quiescent". But it counts
every read below `$2000` as live, so that a decompressor polling direct page
is not mistaken for a wait -- and a game whose vblank wait polls a
direct-page flag set by its NMI handler is then never quiescent. It is
interpreted until the master deadline instead, every frame.

The declaration exempts only the reads the declared instruction makes, and
only from the epoch the detector compares: their values are still tracked, so
the progress checkpoints and their APU flushes stay where interpreting puts
them. The detector still requires a stable CPU state and no memory writes
across the iterations, so a loop that does make progress is still not taken
for a wait.
When it then fires on a cycle containing a declared poll, with a master
deadline set, the bridge does not leave early -- that would end the frame at
a different clock than spinning, and in a frame that only just fits, that
decides a lag frame. It **replays** the cycle instead: the steps it has just
executed recur with the costs they were measured at (cycles, master clock,
open bus), each charged in order with the DRAM refresh, the APU's pending
time and its flushes, until the deadline check would stop -- and it leaves
there, at that step's registers. Without a deadline, or with an IRQ able to
fire mid-wait (the beam is synced once, at the end), it yields as before.
Up to eight PCs, LoROM FastROM bit 7 masked, like the pre-opcode hooks.

In Metal Marines the main loop's `LDA $01 / BNE` (`$00:80DB`) was 6000 to 10000
interpreted instructions a frame and, with the detector's own ring compare per
instruction, about 80% of the headless frame time: 2.89 ms a frame spinning,
0.66 replayed. Frame hashes, resume PC, master clock and APU state are
identical to spinning, frame for frame.

Filed upstream as
[#165](https://github.com/RetroPortingToolKit/snesrecomp/issues/165), ported
to `main` with a `tests/interp816/bridge_test.c` scenario (S18) that runs the
same wait interpreted and declared and requires the same master clock, cycle
count, resume PC, registers and APU flush count: 193/193 pass.
