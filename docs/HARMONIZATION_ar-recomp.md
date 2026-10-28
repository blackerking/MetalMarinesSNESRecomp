# Harmonising with ar-recomp

[ar-recomp](https://github.com/DerrickGold/ar-recomp) is a static
recompilation of *ActRaiser* (SNES) -- the same problem shape as this project.
This page records which of its conventions this project adopted and where the
two differ by choice.

## Side by side

| | ar-recomp | MetalMarinesSNESRecomp |
|---|---|---|
| Game | ActRaiser (USA, 1990) | Metal Marines (USA), plus two derived ROMs |
| Runtime | hand-written, SDL3 | the shared `snesrecomp` runner, SDL2 |
| Recompiler | `snesrecomp-go`, vendored in the repository | upstream `snesrecomp`, a pinned submodule, with the fixes upstream lacks carried in [`patches/`](../patches/README.md) |
| Execution | AOT-compiled C | AOT-compiled C for every routine the game runs; the hybrid host interprets only what the runtime keeps interpreted by design |
| Bank cfgs | 29 | three per tier (`$00`, `$02`, `$03`; the Enhanced tier a fourth, `$8F`) |
| Build | CMake with its own `snesbuild` driver | CMake |
| Assets | `game-assets/`, drop-in replacements | `extracted_assets/`, extraction only, gitignored |
| Extras | widescreen, 3D diorama, GPU shaders, settings menu, save states | variable widescreen, an F10 menu, a launcher, save states, editable text |

## Adopted

### A confidence-graded symbol map (`docs/SYMBOL_MAP.md`)

ar-recomp's `docs/research-symbol-map.md` is a hand-curated index of what each
address *means*, with a status ladder and rules about when a name may be
promoted into generated code:

> | Status | Meaning |
> |---|---|
> | **Observed** | A call pattern or effect was seen, but the full contract is not mapped. |
> | **Mapped** | Inputs, outputs, major state, and callers are understood well enough for a provisional semantic name. |
> | **Verified** | Static disassembly and runtime evidence agree, including important side effects and return behavior. |
> | **Stable** | Verified, regression-tested, and intentionally adopted as a public generated-code name. |

Adopted with its rules, among them:

> Direct-page locations are often scratch with caller-specific meaning. Do
> not promote them to global variables unless their meaning is truly stable.

This game shows why: `D` is moved to bases such as `$1300` and `$1120`, which
gives `LDA $18` a meaning unrelated to `dp $18`, and `AttackMap_GlideTo` writes
`dp $10`, the held-joypad mirror, itself to fake input
([SYMBOL_MAP.md](SYMBOL_MAP.md)).

### The RAM map as a document (`docs/RAM_MAP.md`)

What is known about WRAM is a table with per-entry evidence in `docs/`, not a
comment block in code; the generated C addresses WRAM by raw offset.
`tools/ram_xref.py` checks the map against every address the compiled code
touches.

## Different by choice

- **SDL2** -- the runtime is `snesrecomp`'s, not this project's; changing it
  is an upstream decision.
- **An upstream submodule, not a vendored recompiler** -- framework fixes go
  upstream ([UPSTREAM_REPORTS.md](UPSTREAM_REPORTS.md)); until they land they
  are patches against the pin, so the divergence stays small and visible.
- **No bug ledger, no style guide** -- open bugs are in
  [OPEN_BUGS.md](OPEN_BUGS.md); the code follows the `snesrecomp` game
  repositories' style.
- **Extraction, not replacement, of assets** -- `extracted_assets/` is
  derived from the copyrighted ROM and gitignored. Replacing assets is
  possible on top of the verified extraction (`tools/extract_graphics.py
  --verify-vram`) and the LZ packer (`tools/compress.py --lz`), but not built.
