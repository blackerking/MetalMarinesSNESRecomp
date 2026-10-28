# Reports for `snesrecomp` upstream

Findings that belong in the framework rather than in this game. They are filed
at [RetroPortingToolKit/snesrecomp](https://github.com/RetroPortingToolKit/snesrecomp),
where the `mstan/snesrecomp` remote this repository pins redirects. Each
report carries its own evidence -- ROM-free reductions, a test, or a patch
against upstream `main` -- since the Metal Marines ROM cannot be shared. The
upstream maintainer has access to this repository as a collaborator.

Until upstream has a fix, it is carried in [`patches/`](../patches/README.md)
against the pin, `143de36`.

## Status

| upstream | finding | status |
|---|---|---|
| [#109](https://github.com/RetroPortingToolKit/snesrecomp/issues/109) | a deadline yield's resume PC is overwritten by an outer level | fixed upstream (`5ae0541`), in the pin |
| [#110](https://github.com/RetroPortingToolKit/snesrecomp/issues/110) | the native analyzer proves fewer callee exits than the retired Python one | closed upstream; this project's last unproven variants are closed in its own cfg (below) |
| [#111](https://github.com/RetroPortingToolKit/snesrecomp/issues/111) | per-variant exits had no cfg directive | fixed upstream (#126, `28807eb`): `exit_mx_variant`, in the pin and used here |
| [#112](https://github.com/RetroPortingToolKit/snesrecomp/issues/112) | inline `exit_mx:` and `indirect_dispatch` on `JSR (abs,X)` parsed and did nothing | fixed upstream (#126, `28807eb`), in the pin: both are honoured -- `$00:D3FF`'s `JSR ($D362,X)` compiles to its cfg target list |
| [#113](https://github.com/RetroPortingToolKit/snesrecomp/issues/113) | indexed reads: the page-cross rule misses the 16-bit-index case | closed upstream |
| [#114](https://github.com/RetroPortingToolKit/snesrecomp/issues/114) | the native analyzer dropped `--profile-manifest` roots | fixed upstream (`cd5875c`) |
| [#115](https://github.com/RetroPortingToolKit/snesrecomp/issues/115) | the framework tests assume a POSIX host | closed upstream; `tools/regen.sh` skips the four host-tool modules on Windows |
| [#132](https://github.com/RetroPortingToolKit/snesrecomp/issues/132) | `RtlReset` dereferences `g_spc_player`, which may be NULL | fixed upstream (`b39da56`), newer than the pin: carried as `patches/0004` |
| [#133](https://github.com/RetroPortingToolKit/snesrecomp/issues/133) | no seam for reimplementing a compiled routine in C | closed upstream: `hle_func <pc16> <c_function>` (`docs/HLE_FUNC.md`, `097a355`) is that seam, newer than the pin; `patches/0005` is this project's |
| [#162](https://github.com/RetroPortingToolKit/snesrecomp/issues/162) | a ptrcall continuation drops the PHP stack | closed upstream |
| [#163](https://github.com/RetroPortingToolKit/snesrecomp/issues/163) | the quiescent detector costs half the interpreter's time | fixed upstream by PR [#181](https://github.com/RetroPortingToolKit/snesrecomp/pull/181), newer than the pin |
| [#164](https://github.com/RetroPortingToolKit/snesrecomp/issues/164) | Windows: `ppu.h` under MSVC; `python3` resolves to the Store stub | closed upstream; `patches/0002` against the pin |
| [#165](https://github.com/RetroPortingToolKit/snesrecomp/issues/165) | a direct-page vblank wait is interpreted to the deadline every frame | fixed upstream by PR [#180](https://github.com/RetroPortingToolKit/snesrecomp/pull/180), newer than the pin: carried as `patches/0007` |
| [#166](https://github.com/RetroPortingToolKit/snesrecomp/issues/166) | proposal: `live_operand` and `entry_hook` | in upstream by PRs [#177](https://github.com/RetroPortingToolKit/snesrecomp/pull/177) and [#178](https://github.com/RetroPortingToolKit/snesrecomp/pull/178), newer than the pin: carried as `patches/0006` |
| [#167](https://github.com/RetroPortingToolKit/snesrecomp/issues/167) | proposal: `brk_rti` | in upstream by PR [#179](https://github.com/RetroPortingToolKit/snesrecomp/pull/179), newer than the pin: carried as `patches/0006` |
| [#168](https://github.com/RetroPortingToolKit/snesrecomp/issues/168) | proposal: a WRAM cross-reference from the program manifest (`tools/ram_xref.py`) | in upstream as `tools/wram_xref.py` by PR [#176](https://github.com/RetroPortingToolKit/snesrecomp/pull/176) |

The inline-argument detector's stack-depth bug (`$nn,S` matched without
tracking pushes) is fixed upstream by `99d1ceb` and `c6d0ca8`, in the pin.

## #110 -- fewer callee exits proved by the native analyzer

The native analyzer leaves some `PHP ... PER/JMP (table,X) ptrcall ... PLP`
dispatchers unproven, in two shapes:

* **Handlers that change width** make the dispatcher's exit a set rather than
  the saved width (`$00:8665`, and the main loop through it).
* **A ptrcall target that is not a `func`** keeps the dispatcher `lle_only`
  with stale `unproven_call` reasons (`$00:B74A` with its target `$00:C1BC`).

This project closes both in its cfg: `exit_mx_variant 008665 1 0 1 0`, the exit
of that one entry variant proven by `tools/dis65816_mx.py --verify-variant`
(by induction through `$80E6`), and a `func` at `$00:C1BC`. The report stands
because the analyzer is unchanged.

## #113 -- the page-cross rule for 16-bit index reads

`cbcd323` gave `interp816`'s `(dp),Y`, `abs,X` and `abs,Y` reads their extra
cycle as `if(write ? (!cpu->xf || crossed) : crossed)`. The 65816 datasheet's
note for these modes is "add 1 cycle for indexing across page boundaries, or
write, or X=0": with 16-bit index registers the read pays the cycle whether or
not a page is crossed, so the read branch should be `!cpu->xf || crossed`. That
commit is the only thing at the pin that moves this project's interpreter-only
qualify masters (1286319696 / 3858941064 / 7717877696 at 3600 / 10800 / 21600
frames, all passing); the `X=0` case is from the datasheet, not measured here.

## #162 -- a ptrcall continuation drops the PHP stack

A ptrcall continuation starts with an empty PHP stack, so a `PLP` after the
return keeps the dispatch width: a **single wrong exit**, and callers compiled
at it. The fix is three lines in both decoders (the continuation key keeps the
PHP stack); with it the exit is the sound set of #110. A ptrcall continuation
is also compiled at the dispatch width even after a handler that changes it,
with no dynamic post-call switch there. Neither produces wrong code in Metal
Marines -- an exhaustive check of all 19 width-changing ptrcall sites finds
none -- and the cfg declares the four affected exits.

## #163 -- the cost of the quiescent detector

The whole-program quiescent detector scans 64 ring entries per interpreted
instruction: about 100 ns each, half the interpreter's time, measured against a
one-lookup variant.

## #164 -- Windows

`4dc1d9f` closes `PpuPixelPrioBufs` with `} __attribute__((aligned(8)))`, which
MSVC's C compiler rejects (C2143, then a cascade through every file including
`ppu.h`). `patches/0002` spells the same alignment `__declspec(align(8))` under
MSVC. Four shell scripts upstream, including the `regen.sh` template, run
`python3`, which on Windows resolves to the Microsoft Store stub;
`tools/regen.sh` here skips it.

## #165 -- the vblank wait

`interp_bridge_set_idle_poll(pc24)` declares one instruction the poll of a pure
interrupt wait, so the quiescent detector can recognise a direct-page flag set
by the NMI handler; on a deadline the bridge replays the wait's cycle instead
of interpreting it. Details in [`patches/README.md`](../patches/README.md)
(0007); ported to `main` with a `bridge_test.c` scenario, 193/193 under MSVC.

## #166 and #167 -- `live_operand`, `entry_hook`, `brk_rti`

Three cfg directives for code the recompiler should compile although a host
edits it, watches it, or a hack bent it -- described in
[`patches/README.md`](../patches/README.md) (0006). `live_operand` and
`entry_hook` apply to `main` (`e54427b`) unchanged; `brk_rti` is ported to
`main` on its own, with tests in both decoders, the analyzer and the emitter.

## #168 -- a WRAM cross-reference

`tools/ram_xref.py`, offered as a framework tool: which compiled routines read
and write which WRAM address, from the program manifest, with `[[var]]` entries
in `symbols.toml` as what counts as named -- the WRAM counterpart of naming
functions.
