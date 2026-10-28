# Contributing

Thank you for helping improve MetalMarinesSNESRecomp. The project keeps ROM
data and generated game code out of Git, so a working checkout has two
explicit inputs: the pinned `snesrecomp` submodule and your own legally
obtained ROM.

## Set up a checkout

```bash
git clone --recurse-submodules <this repo's URL>
cd metalmarines
bash tools/bootstrap.sh
```

`tools/bootstrap.sh` is safe to rerun. It synchronizes submodule URLs,
initializes nested submodules, verifies that `snesrecomp` matches the
gitlink committed by this repository, and applies `patches/` to it via
`tools/apply_runtime_patches.sh` (idempotent). If you need to fix something
*inside* the submodule, add a patch there rather than editing it in place —
`patches/README.md` explains when that's the right call and when the fix
belongs in `src/main.c` instead.

Stage a verified US ROM as `metalmarines.sfc` at the repository root and
generate the private C sources:

```bash
bash tools/regen.sh --no-tests
```

The ROM and `src/gen/` are ignored and must never be committed.

## Build and run

```bash
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DMETALMARINES_AOT=ON \
    -DCMAKE_TOOLCHAIN_FILE=<path-to-vcpkg>/scripts/buildsystems/vcpkg.cmake
cmake --build build --config RelWithDebInfo
build\RelWithDebInfo\MetalMarinesAOTHost.exe metalmarines.sfc --play            # the hybrid host
build\RelWithDebInfo\MetalMarinesAOTHost.exe metalmarines.sfc 600               # headless: 600 frames, last_wram=C9BB005D
build\RelWithDebInfo\MetalMarinesSNESRecomp.exe metalmarines.sfc --qualify 3600  # Phase 1: headless activity qualification
```

(Ninja works too, see SETUP.md.) Building everything builds every tier whose
generated C exists -- `MetalMarinesUnifiedAOTHost` and
`MetalMarinesEnhancedAOTHost` beside the stock one -- after a configure that
saw it; README.md's "Building" has the tier steps. A changed set of generated
files (a regen that adds or drops a bank part) also needs the configure run
again: the source list is globbed when CMake configures, not when it builds.

`--qualify N` runs N frames with no window and asserts the same generic bar
snesrecomp's own per-game status table uses for a new bring-up: logic state
must keep changing, audio must stay actively producing samples, and rendered
video must not freeze -- see `src/main.c`'s `run_qualification` and
`snesrecomp/cosim/ref_driver.c` (the framework's own game-neutral reference
driver, which this project's qualification check mirrors).

## Investigating a bug

`src/main.c`'s top-of-file comment documents the full set of env-gated
debugging tools (`MM_ADDR_TRACE`, `MM_PC_BITMAP_BANK`/`MM_PC_BITMAP_PATH`,
`MM_WATCH`, `MM_DUMP_AT`/`MM_DUMP_PATH`, `MM_GFX_TRACE`,
`MM_FRAME_BANK_TRACE`, `MM_AUDIO_DEBUG`, etc.), all carried over from
SimCitySNESRecomp's own bring-up (same shape, `MM_` prefix instead of
`SC_`). The proven workflow, in order of cost:

1. **Positive-control the input/hardware path first** -- e.g. `--input
   <frame>:<duration>:<hexmask>` plus `MM_IO_TRACE` to confirm a button
   press actually reaches `$4218`/`$4219` correctly before assuming a
   higher-level bug.
2. **PC-reachability bitmap-diff** (`MM_PC_BITMAP_BANK=all` +
   `MM_PC_BITMAP_PATH`, F1 resets the capture mid-session) to find what
   code executes differently between two runs (e.g. button held vs not) --
   always diff against a matched no-input baseline, not just eyeball one
   run.
3. **`MM_WATCH=<addr>[,<addr>...]`** to trace exactly which instruction
   reads/writes a WRAM address found via a diff -- note that the PC
   reported in this tool is the instruction *after* the one that performed
   the access (interp816 advances PC past the whole instruction before
   applying its effects), so back up one instruction's length when reading
   the disassembly at that address.
4. **Save states** (`savestate_<digit>.bin`, gitignored, Shift+1..0 to
   save / 1..0 to load) to reproduce a specific scenario instantly instead
   of re-navigating menus or guessing `--input` timing every run.
   `--load-state <path>` loads one headlessly before `--qualify` or the
   windowed loop starts.
5. **Live tracing against a cycle-accurate emulator (bsnes)** once static
   analysis stalls -- this is what actually found SimCitySNESRecomp's D-pad
   bug after its own PC-bitmap-diff and disassembly passes ran out of
   signal. Needs a human at the controls; there's no static substitute for
   it.

`tools/dis65816.py` (ported from SimCitySNESRecomp) is a minimal
disassembler for spot-checking a found address, but it assumes fixed
16-bit A/X/Y throughout and is missing several opcodes (`SEI`, `WDM`,
`MVN`/`MVP`, `WAI`/`STP`, `TRB`/`TSB`, ...) -- track `REP`/`SEP` manually
when reading its output, and expect to hand-patch the OPS table for
opcodes it doesn't recognize (shown as `.byte $xx`).

## Expanding AOT coverage

The recompiler only compiles addresses it has a root for, plus whatever it
reaches from those through call edges. Finding new roots is a measurement job,
not a reading job, and the loop is fully reproducible:

1. **Census.** `MM_MX_CENSUS` records every entry point the interpreter
   actually uses -- JSR/JSL targets *and* the landings of indirect JMPs, which
   is how this game reaches its per-screen handlers -- with the M/X widths each
   was entered at and, for calls, the widths in effect at the matching
   RTS/RTL. It is a pure observer; cycle counts are unchanged with it on.
   Collect one run per reachable situation:

   ```bash
   EXE=build/RelWithDebInfo/MetalMarinesSNESRecomp.exe
   MM_MX_CENSUS=1 $EXE metalmarines.sfc --qualify 3600 2> cold.txt
   for i in 1 2 3 4 5 6 7 8; do
     MM_MX_CENSUS=1 $EXE metalmarines.sfc --load-state savestate_$i.bin --qualify 600 2> ss$i.txt
   done
   ```

2. **Merge.** `tools/mx_census_merge.py cold.txt ss*.txt` reports; add
   `--emit` to write cfg roots. It only declares an address entered at exactly
   one width in *every* run, writes into a delimited block, and never touches
   hand-written declarations. Addresses entered at two widths are reported and
   left for a human -- a root carries one entry width, and picking the
   majority silently strands the other call site.

3. **Regen**, then **check what actually got compiled**:
   `tools/mx_coverage.py cold.txt ss*.txt`. Declared roots are not compiled
   variants -- `src/gen/dispatch_v2.c` has four slots per address and the
   decoder fills the ones it reaches through edges. The tool reports the share
   of *observed entries* -- weighted by how often each was entered -- that have
   a body at the width they were entered at, and splits each gap using
   `program_manifest.json`: `lle_only` means the decoder bailed and more roots
   will not help, absent means declaring a root at that exact width will close
   it. For each `lle_only` gap it also names the callee whose exit width
   blocked it and prints a candidate `exit_mx_at`. Treat those as a queue to
   review one at a time, not a patch to apply -- see the last paragraph.

4. **Prove any `exit_mx_at` before declaring it.** The suggestions from step 3
   are census observations, and an unexecuted path could `SEP` and return at
   another width. `tools/dis65816_mx.py --verify <addr>:<m>,<x> ...` answers
   the same question statically -- a width-tracking walk from the entry that
   follows both edges of every branch and models `PHP`/`PLP` -- and returns
   PROVEN, CONFLICT, or an UNKNOWN that says exactly what it hit. Declare only
   the PROVEN ones. It also works as a plain disassembler with the widths
   tracked, which is what you want for reading any routine that `SEP`s:

   ```bash
   python3 tools/dis65816_mx.py 00:8205 --mx 0,0
   ```

5. **Run the proof loop to a fixpoint.** `tools/prove_exits.py --emit` reads
   every callee the decoder gave up on out of `program_manifest.json`, proves
   what it can, regens, and repeats until a round proves nothing new. No
   runtime observation is involved, which is why this one is safe to automate;
   pass the census candidates from step 3 with `--also` to widen the search
   (they still have to pass the prover). Judge the result by the weighted
   coverage from step 3, **not** by the AOT/LLE ratio -- proving more exits
   lets the decoder reach more cold code, so the raw ratio can get worse while
   nothing real has regressed.

6. Repeat from step 1 whenever a new save state reaches new code.

Two traps worth knowing before editing a cfg by hand, both verified against
the current pin and written up in [docs/PHASE2_AOT.md](docs/PHASE2_AOT.md):

- `entry_mx_at` is applied as a post-pass and silently outranks an inline
  `entry_mx:` on the same address, whatever the line order.
- `exit_mx_at` is **broadcast over all four entry variants**, so it asserts a
  routine returns at that width *however it was called*. That is false for any
  `PHP`/`PLP` routine, which is most of them here; only the two routines with
  a constant exit width carry one. Every other exit is declared per variant
  with `exit_mx_variant`, which `tools/prove_exits.py` writes and
  `tools/check_exits.py` proves again on every regeneration.
  `tools/dis65816_mx.py --verify` proves the broadcast claim, not the
  per-entry one.

The common thread in both: a directive that parses is not a directive
that means what you assumed. Read what the *analyzer* does with it, not what
the cfg grammar accepts.

A wrong `entry_mx` costs throughput, not correctness: the emitted alias
switches on the runtime flags and routes any width it has no body for to the
interpreter. A wrong `exit_mx_at` is not so forgiving -- it makes the decoder
resume callers at the wrong width. Only declare exits you have observed.

## Naming and renaming routines

A routine's name lives in its tier's bank cfg (`func` or `symbol`), in the
generated C, in the docs and sometimes in host code that calls a variant by
name. `tools/rename_routines.py` keeps them together and proves the rename
changed nothing else:

```bash
python tools/rename_routines.py snapshot
python tools/rename_routines.py apply Old_Name=New_Name ...
bash tools/regen.sh --tier unified --no-tests   # twice, and the same for stock and enhanced
python tools/rename_routines.py check Old_Name=New_Name ...
```

A rename needs two regenerations per tier (funcs.h's aliases claim the old
name the first time). `check` must print 0 for every tier, and the boot hash
(`last_wram=C9BB005D`) stays the same. `tools/decomp_status.py` counts what is
still unnamed, `tools/ram_xref.py` the WRAM the docs do not explain yet.

Names are claims: check one against the code -- its callers, what it reads
and writes -- before trusting it.

## Change the framework dependency

The `snesrecomp` gitlink is the single source of truth for the framework
revision. Normal game-only changes should leave it untouched. If you find a
genuine framework bug (not specific to Metal Marines), report or fix it
upstream in `snesrecomp`, and bump this repo's gitlink once upstream has it.
Until then the fix is carried as a patch in [`patches/`](patches/README.md),
applied by `tools/bootstrap.sh` -- never as an edit inside the submodule.

## Before opening a pull request

- Rerun `bash tools/bootstrap.sh` and confirm `git submodule status --recursive`
  has no `-`, `+`, or `U` prefix.
- Build the target and run
  `build\RelWithDebInfo\MetalMarinesSNESRecomp.exe metalmarines.sfc --qualify 3600`.
- Run `git status --short` and check for ROMs, generated sources, build
  trees, save states, or unrelated files before staging.
- Keep game-specific addresses and behavior (bank cfgs, `src/variables.h`,
  any future HLE overlays) in this repository. Reusable CPU, mapper,
  coprocessor, diagnostics, and presentation mechanisms belong in
  `snesrecomp` -- see its README's Contributing section.
