# Phase 2: the AOT hybrid host

> Findings meant for `snesrecomp` upstream are collected separately in
> [UPSTREAM_REPORTS.md](UPSTREAM_REPORTS.md).

Phase 1 (`src/main.c`, `MetalMarinesSNESRecomp`) runs the game entirely on
`interp816` and stays the interpreter reference: `--qualify`, the `MM_*` debug
surface, the CGRAM/VRAM dumps. Phase 2 is the hybrid host, `src/aot_main.c`: a
separate executable that does **not** contain `src/main.c`, registers a
`RtlGameInfo`, calls `SnesInit`, and hands every frame to the shared runtime
through `RtlRunFrame`. The runtime's LLE bridge enters the compiled bodies and
interprets only what it keeps interpreted by design.

```bash
cmake -S . -B build-aot -DMETALMARINES_AOT=ON
cmake --build build-aot --config RelWithDebInfo
build-aot/RelWithDebInfo/MetalMarinesAOTHost.exe metalmarines.sfc 600     # headless, 600 frames
build-aot/RelWithDebInfo/MetalMarinesAOTHost.exe metalmarines.sfc --play  # the game
```

Three hosts, one per tier: `MetalMarinesAOTHost` (the original, `recomp/`),
`MetalMarinesUnifiedAOTHost` ([UNIFIED.md](UNIFIED.md)) and
`MetalMarinesEnhancedAOTHost` ([ENHANCED.md](ENHANCED.md)). Every tier emits
**0 LLE variants** -- every variant the analyzer emits is compiled -- against
the `snesrecomp` pin `143de36` with the patches in
[`patches/`](../patches/README.md). The headless frame count is the second
argument; the 600-frame boot hashes are `C9BB005D` for the original and
unified tiers and `22F191A6` for Enhanced.

## Why a new host rather than `src/main.c`

- `src/main.c` drives the CPU with `interp816_runOpcode(cpu)` in a hand-written
  loop. AOT functions do not run on `interp816`'s state -- they take
  `CpuState *` and are reached through `interp_tier_dispatch()` -- so there is
  no point in that loop where a compiled body can be entered.
- `interp816_opcode_hook(uint32_t addr)` looks like the seam for "if this PC
  has an AOT body, call it instead", but the bridge defines it as an empty
  stub and `interp816.c` never calls it; adding a call means patching the
  core interpreter.
- Blocking input loops need a scheduler that can yield mid-loop. The
  synchronous message boxes use the canonical auto-joypad wait (`LDA $4212` /
  `BIT #$01` / `BNE`, then `$4218`/`$4219`); the bridge recognises that shape
  and yields to the owning scheduler, and marks `$4016`/`$4017`/`$4212`
  continuous so a repeating read of them is never taken for a quiescent wait.

The two hosts disagree about the runtime in exactly six symbols `src/main.c`
defines for itself -- `RtlApuWrite`, `rtl_sync_apu_to_cpu_locked`,
`rtl_accumulate_apu_catchup`, `g_interp_apu_driving`, `ppudma_record_dma`,
`interp816_opcode_hook` -- which are real functions in the runtime; they sit
under `#ifndef METALMARINES_AOT`.

## What the host supplies

The frame contract is small: `title`, `initialize`, `run_frame`,
`draw_ppu_frame`, then `RtlRegisterGame` before `SnesInit`. The rest:

- **`g_cpu` is initialised by the host.** `SnesInit`'s native-mode switch
  touches the device CPU, not the `CpuState` the bridge runs on;
  `cpu_state_init(&g_cpu, g_ram)` after it gives the power-on state the RESET
  handler at `$00:8032` expects: emulation mode, `P=$34`, `S=$01FF`.
- **The frame boundary needs no game address.**
  `interp_bridge_run_until_quiescent` runs until the architectural state
  repeats with no bus write -- a loop only an interrupt can break, which is
  what the main loop is: it waits on WRAM that `Nmi_Handler` (`$00:81D5`)
  changes.
- **The host delivers NMI.** Nothing in the runtime latches it: the host
  pushes a real interrupt frame with `cpu_push_interrupt_frame_at` and runs the
  handler through its `RTI` with `interp_bridge_run_interrupt`.
- **Quiescence is not the end of a frame.** While the CPU spins, time passes:
  the host carries the master clock to line 225 before the NMI, and
  `interp_bridge_set_master_deadline` stops a long productive stretch at
  vblank rather than letting it run across it. Firing NMI on quiescence alone
  makes a frame 13,000-31,000 master cycles against a real 357,368.
- **The vblank wait is replayed** (patches/0007): the main loop's poll at
  `$00:80DB` is declared idle, and the bridge charges the loop's two steps at
  their measured costs until the deadline instead of interpreting them
  ([RENDERER.md](RENDERER.md#what-still-runs-interpreted)).
- `Die`, `RtlApuLock` and `RtlApuUnlock` are host-defined; with no audio
  thread the lock is empty. `dsp_shadow.c` and `audio_shadow.c` belong to the
  host. `g_spc_player` is the host's pointer and is `NULL` for a game driving
  the real SPC core (`RtlReset` with it NULL is patches/0004).

## Timing against Phase 1

Frames 0-18 of a cold boot are byte-identical between the two hosts; the
hybrid host then runs 6-9 frames ahead through the boot, and the difference is
Phase 1's. The boot is two `MVN` block clears, some 123,000 bytes, so the time
to reach `$80CD` (NMI enabled) is per-instruction cycle cost, which the two
count differently:

| host | cost model | one `MVN` byte |
|---|---|---|
| Phase 1 | `master = cyc * 8`, the SlowROM approximation | 7 x 8 = **56** |
| hybrid | each bus access at its real speed, internal cycles at 6 | 3 x 8 + 8 + 8 + 2 x 6 = **52** |

Measured over the busy boot frames, master cycles per CPU cycle settle at
**7.427** -- the predicted 52/7 to three places. Phase 1 is about 7.7% slow on
busy code; idle waits, where both advance to vblank, add nothing. The hybrid
host is the more faithful of the two. Phase 1's qualify masters are
1286319696, 3858941064 and 7717877696 at 3600, 10800 and 21600 frames.

The state machine walks the same transitions on both, a few frames apart, and
`SNESRECOMP_LLE_BOUNCE=0` (everything interpreted) against `=1` differs by at
most a frame during boot and not after it -- the recompiler's own
differential, with no persistent split.

## Rendering

The runtime's beam model does not race the beam the way Phase 1 does, so the
host draws a whole frame at vblank, just before the NMI, in Phase 1's order,
with the runtime's `SimpleHdma_Init`/`DoLine` replaying HDMA line by line.
That is faithful for this ROM: its IRQ vector is `$0000`, so there are no
raster interrupts, and the only mid-frame PPU change is HDMA. Every frame of a
1120-frame boot has a pixel-identical Phase 1 frame (189 distinct images);
the match is by content, a few frames apart, because of the timing above.

The frame's lines are drawn natively, from the game's data, Mode 7
included; the PPU draws none of them ([RENDERER.md](RENDERER.md#in-play)).
The two give identical pictures.

The canvas, the variable widescreen and the F10 menu are in
[RENDERER.md](RENDERER.md).

## Sound

The device clock sets the pace: every frame's samples are queued, none
dropped, and the loop waits while the backlog is above one frame of sound plus
two device buffers -- so the backlog swings between two buffers and two plus a
frame, and the device always finds a pull's worth. Pacing on the wall clock
instead runs the guest at 60.0988 Hz against the device's own sample clock,
and the backlog drifts. Fast-forward and a run with no audio device keep the
wall clock.

The runtime holds its own cushion in the DSP ring (`RTL_AUDIO_TARGET_NATIVES`,
2136 samples, 67 ms) with a servo of only +/-0.5%, so the host drains it:
while the ring is over target the loop asks for a few samples more than a
frame's worth. `MM_AOT_RING=<natives>` sets the target (default 1200; 0 leaves
the cushion alone).

| `MM_AOT_RING` | queue + ring | device frames without PCM, per 20 s |
|---|---|---|
| 0 (off) | 145 ms | 325 |
| 900 | 43 ms | 77 |
| **1200 (default)** | **45-55 ms** | **59** |
| 1800 | 58 ms | 2 |

measured at a 512-frame device buffer; the default of 256 (8 ms) halves the
total to about 25 ms with no change in gaps or drops. `MM_AOT_DEVBUF` and
`MM_AOT_QUEUE` set the two by hand, `MM_AOT_SYNC=<seconds>` reports the
backlog once a second and exits, and `MM_AOT_SYNC_PCM=<path>` writes what the
loop queued -- two runs of one setting produce byte-identical audio, and a
drained run matches an undrained one's loudness envelope.

## Build traps (MSVC)

- **A root's name must not end in `_M<0|1>X<0|1>`.** The emitter appends that
  suffix to every variant and also emits a `void` alias under the bare root
  name, so a root named after a width collides with its own variant (C2371 in
  every file that includes `funcs.h`). `verify_roots.py` rejects the suffix.
- **One address, one name.** A `name` line at an address that also has a
  `func` leaves one of the two aliases calling symbols nobody defines, and
  which one wins is not predictable.
- **Regenerate twice after a rename.** The emitter's bank cache can keep the
  old symbol in `src/gen*` while `funcs.h` has the new one; `tools/regen.sh`
  run twice puts them back in step.
- `SNESRECOMP_REVERSE_DEBUG` defaults to 1, which compiles a call into
  `cpu_trace.c` that only `debug_server.c` defines; `CMakeLists.txt` sets it
  to 0.
- `common_rtl.c` includes `config.h` from `runner/src/desktop`, which is not
  in `SNESRECOMP_RUNNER_INCLUDE_DIRS`; `CMakeLists.txt` adds it.
- `METALMARINES_AOT_WHOLE` forces every AOT object into the link: a static
  library contributes only what something references.
- `ppu.h` under MSVC needs `__declspec(align(8))` (patches/0002, upstream
  #164).

## The cfg, and what the analyzer does with it

A directive that parses is not a directive that means what it looks like.
Read what the analyzer does with it.

**`entry_mx`** decides which variant gets compiled, not how code runs: the
emitter's alias dispatches on the runtime flags, so a wrong width sends calls
to the interpreter rather than running code at the wrong width. It is not a
formality either -- a guessed width compiles a variant nobody enters and can
cost exact variants elsewhere. `entry_mx_at` lines are applied as a post-pass
and outrank inline `entry_mx:` tokens, so use one spelling. Two `func` lines at
one address are a request for two entry variants, and right only when the
second width is observed or proved (`Sfx_Play0E`, `$00:C753`, is entered at
M0X0 once in 1.85 million calls and has both).

**`name` without `func` roots the address at the M1X1 reset default.** An
address after a `REP #$30` decoded at 8-bit widths misaligns and lands on
`BRK`/`COP`, which reads exactly like a real blocker. A real entry gets a
`func` with its real width; a label inside a routine -- "`PLP`/`PLB` with
nothing pushed" at every width is the signature -- is a comment.

**`exit_mx_at <addr24> <m> <x>` broadcasts** one exit across all four entry
variants. Put through the prover at every entry width, the routines of this
ROM split two ways: **2** have a constant exit (`$00:817E` and `$00:82A1`,
which force a width at entry and never restore), and **387** end at the width
they were entered with -- `PHP` at the top, `PLP` at the bottom. For those the
directive is `exit_mx_variant <addr24> <entry m> <entry x> <exit m> <exit x>`,
one line per entered variant, proved by `tools/dis65816_mx.py
--verify-variant`. The cfgs carry the two broadcasts and per-variant lines for
the rest that need one; `$00:8665` at M1X0 returns M1X0, proved by induction
through `$80E6`, which calls it again. Inline `exit_mx:` on a `func` line is
honoured at the pin (upstream #126).

**`indirect_dispatch`** declares a recovered target list. This ROM's
dispatchers are calls, not jumps:

```asm
LDA $80 / ASL A / TAX
PER $867C          ; pushes site + 2
JMP ($8683,X)      ; at `site`
<resumes here>     ; site + 3, which the handler's RTS reaches
```

so they are `ptrcall` with `return:` at **site + 3** -- `PER` pushes site + 2
because `RTS` increments what it pops. A `return` one byte early lands
mid-instruction: no wrong behaviour, since the emitter cannot prove a
continuation from there and falls back to the interpreter, but variants lost
for nothing. `$00:D8EE` has no `PER` and is a `ptrtail`; `$00:D3FF` is
`JSR ($D362,X)` (`$FC`), a 14-entry table compiled to its list since upstream
#126 and the only `$FC` site in the decoded code.
`verify_roots.py` checks every declaration: the site holds `$7C` or `$FC`, the
`return` is site + 3, the count matches the list.

**Bounding a table.** The ROM range-checks one of its tables (`$00:D8EE`,
`CMP #$000B`); for the rest the extent read from the data is all that keeps the
generated dispatch in bounds. An unlisted index goes to a `default:` that logs
and skips the handler, so a short table drops work silently, and a long one
compiles whatever follows the table as code. The rules
(`tools/recover_dispatch.py`):

- A table ends where its first target *after* it begins; targets below the
  table are legal and occur. The recovery asserts `table_end == min(target)`
  and skips the site when it does not hold (`$02:B670`, `$03:C728` have
  targets before the table; `$02:ED54` is one repeated pointer).
- A target whose first bytes are all `$00` or all `$FF` is filler, and the
  table ended before it. `$00:D8EE` sits after its handlers and has 11
  entries; read on, it took `$E208` (filler) and `$CF20` (zeros) as more, and
  the decoder compiled filler.
- A length heuristic is a starting point: `$03:9358`'s eight pointers are
  followed by data that looks like pointers.
- The four second-level dispatchers under `$03:BBC4`, and `$03:C035`, begin
  their table on their own `JMP`'s operand -- `JMP ($BBDD,X)` at `$03:BBDC` -- so
  entry 0 points back into the `JMP` and the real targets start at entry 1.
  They are declared at full length; undeclared, the emitter bounded each at
  that one self-referencing entry and abandoned every real index.
- Validating targets by disassembly has to run at a width the game uses: at
  M0X1, which this ROM never enters, 32 good handlers "fail".

`$03:AA5E` (5 targets) is left undeclared: one target chains to
`$03:B059 LDX $8A / JMP ($0004,X)`, whose table is in RAM, filled at run time.

**A name is not worth an exact variant.** Declaring a dispatch target as a
`func` root is usually free and sometimes is not -- analysing a target as an
independent root can make shared code unprovable. Measure each addition, and
split a mixed group.

**`BRK` and `COP` reasons are never facts about the game.** The game's COP,
BRK and ABORT vectors are each a bare `RTI` ([ROM_MAP.md](ROM_MAP.md)); every
such landing checked was mid-instruction or in data, an analyzer width desync.

## Roots

A root declared one byte off still disassembles into plausible code: it skips
the opening `PHP`, and the closing `PLP` pops the caller's stack.
`tools/verify_roots.py` checks that **every root is the target of a decoded
call, a dispatch-table entry, or a recorded `JMP` landing**:

```bash
python tools/verify_roots.py            # roots with no decoded reference
python tools/verify_roots.py --missing  # call targets with no root
```

- **It decodes rather than pattern-matching.** Searching the ROM for
  `20 <lo> <hi>` finds `REP #$20` followed by an address-like operand; only
  decoded instructions count.
- **`--missing` is a fixpoint**: each added root exposes more calls.
- **The start set includes every declared dispatch target**, because the
  disassembler stops at a dispatch site, so a routine reached only through
  one is otherwise never decoded, nor anything it calls.
- **A missing prologue is not evidence of misplacement**, and neither is a
  missing caller: `PaletteList_Append` (`$00:D768`) starts with `STA $60` and
  saves state five instructions later. The two together on a named root are
  worth one look each.
- A repeated `(address, entry_mx)` pair fails; differing widths at one
  address are reported.

## The tools

| tool | what it does |
|---|---|
| `tools/dis65816_mx.py` | width-tracking disassembler and prover (below) |
| `tools/check_exits.py --tier T` | proves every single exit in the manifest per entry variant; `regen.sh` runs it after every regeneration and warns on a disagreement |
| `tools/prove_exits.py` | runs the manifest's `unproven_call_at_*` questions through the prover to a fixpoint and writes `exit_mx_variant` lines, regenerating the tier it was given; scores each round and rolls back one that does not improve |
| `tools/verify_roots.py` | the root and dispatch checks above |
| `tools/recover_dispatch.py` | reads table extents from the ROM; `--check-bounds` looks for the range check |
| `tools/mx_coverage.py` | weighted coverage: of the observed entries, how many had a compiled body for the width they were entered at |
| `tools/bisect_aot.py` | keeps call targets in the interpreter through `SNESRECOMP_LLE_INTERP_TARGET_FILE` and narrows a misbehaviour to one compiled body |
| `tools/owner_of.py` | which declared root's decoded stream an address belongs to |

**The prover.** `dis65816_mx.py` walks `(pc, m, x)` states from an entry over
a complete 256-entry opcode map -- instruction length depends on M and X -- and
follows both edges of every branch. It answers PROVEN (every reachable return
agrees), CONFLICT, or UNKNOWN (something untrackable, named). What makes it
sound:

- the stack is modelled byte-accurately (`PHA` pushes one byte at m=1 and two
  at m=0, and routines here push at one width and pull at another), so a
  `PLP` restores exactly what its `PHP` pushed;
- it is interprocedural: each `JSR`/`JSL` takes the callee's exit from the
  cfgs or proves it, and taints when neither answers; a callee's exit *set*
  is a fork over its members; a callee that never returns continues nothing;
- a ptrcall dispatch is followed per target exit width, popping the two `PER`
  bytes the handler's `RTS` consumes, and a tail `JML` at the target's exits;
- an `RTS`/`RTL` with bytes still pushed is unproven.

`--verify` proves the claim `exit_mx_at` makes (the same exit from all four
entries); `--verify-variant ADDR:M,X` one entry variant's, printing the
`exit_mx_variant` line; `--manifest` takes the exits the generated code
already relies on as known. Current cross-check: stock 853 agree / 11 unknown
/ 0 disagree, unified 872 / 11 / 0, Enhanced 900 / 9 / 0.

**The census.** `MM_MX_CENSUS` in Phase 1 records, for every `JSR`/`JSL`
target, the widths it was entered at and the widths at the matching return --
matched by SP, so a tail `JMP` through a dispatcher counts as an abnormal exit
rather than as whatever returns next -- and every `JMP (abs)`/`JMP (abs,X)`/
`JML [abs]` landing with its widths. The pending call/jump flag is retired
before the current opcode is examined, or a routine whose first instruction is
itself a call is never recorded. `tools/mx_census_merge.py` unions runs. Over a
10800-frame cold boot plus eight save states at 3600 frames each (401 observed
entry points), `mx_coverage.py` reports **1850986 of 1850986 observed entries
with a compiled body for their width, 100.0%**.

Census evidence alone is not a basis for an exit declaration: a wrong exit
makes callers resume at the wrong width. It goes through the prover.

## Defects found by playing it

Two defects seen in play reproduced headless (`MM_AOT_INPUT`) and in
neither host's code:

- **The communication screen's face split in two** -- the self-referencing
  dispatch tables above, which the emitter had bounded at one entry.
- **A hang when the stage map loaded**, in `Spc_UploadBlocks`.
  `tools/bisect_aot.py` named `Text_QueueString` (`$00:D000`): its
  dispatch entry claimed 32 bytes of inline arguments, because the
  recompiler's detector read `LDA $01,S / ADC #$0020 / STA $01,S` -- after five
  pushes, the routine advancing its own pushed VRAM destination -- as a
  return-address adjustment. A bounce then resumed 32 bytes past the call and
  `Music_LoadTrack` got a set that does not exist. Fixed upstream
  (`99d1ceb`, `c6d0ca8`): the detector tracks pushes. No entry in this game has
  inline arguments.

## Measuring

`SNESRECOMP_DBTRACE` logs compiled-body entries only in a `SNESRECOMP_TRACE`
build. In a playable build the honest proof that compiled code runs is the
differential: flip `SNESRECOMP_LLE_BOUNCE` and see whether guest state moves.
`MM_AOT_PROBE=1` checks the dispatch side, `MM_AOT_LLESTAT=1` prints the
interpreter fallbacks at exit and `MM_AOT_LLEPROF` where they go, and the
runtime's `SNESRECOMP_TIER2_CAPTURE=1 SNESRECOMP_TIER2_MANIFEST=<file>` records
every fallback with its site, target, width and reason and every interpreted
instruction by address. `MM_AOT_NO_DEADLINE=1` is a debugging switch: without
the deadline a headless run is 145 times slower.

Two cautions carried over from SimCity's experience: measure run length
against idle gaps rather than raw hit counts, and check that an address is
reachable from an available save state before hunting its coverage. Pinning
state to force a code path -- a cheat freeze -- contaminates the measurement
it is meant to enable.
