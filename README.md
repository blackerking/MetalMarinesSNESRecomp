# MetalMarinesSNESRecomp

Static recompilation of *Metal Marines* (SNES) onto [snesrecomp](https://github.com/mstan/snesrecomp),
the same general-purpose 65816-to-C framework used by
[MegaManXSNESRecomp](https://github.com/mstan/megamanxsnesrecomp),
[SimCitySNESRecomp](https://github.com/blackerking/SimCitySNESRecomp), and
the other snesrecomp game repositories -- this project follows
SimCitySNESRecomp's project layout and Phase-1 bring-up approach directly.
This repository is ROM-free: you must supply your own legally obtained copy.

**The project is complete; v1.0.0 is its final release.** The release is
source only. It holds no ROM, no C generated from one, no executable built
from that C, and none of the game's graphics, sound or text: all of that is
made locally from your own copy ([Building](#building)), into files and
folders the repository ignores.

**Metal Marines is the property of Namco** (today Bandai Namco
Entertainment). This is an unofficial fan project; it is neither affiliated
with nor endorsed by Namco. See [License](#license).

## Why this project exists

Metal Marines is a project of the heart. Until now, a translation of this
game was impossible: there is no string table, every screen carries its own
packed font, and the text sits inside compressed assets that nothing could
write back. I have spent years of my life trying to translate it.

The goal is an **authentic reinterpretation** -- the original game,
decompiled, understood and extended for today, without turning it into
something it never was.

Every way of changing the ROM directly is included as a Python application
in `tools/`: the text and translation editor, the compressor, the graphics
extraction, the font tools and the ROM hacks. Much of what is documented
here I already knew long before this repository existed; only with today's
AI tools could that knowledge finally be put into practice.

**This project is not AI slop.** It is the end of a long, long journey.

**Just want to build and play it?** See [SETUP.md](SETUP.md) for a
Windows/Linux quick-start. Contributors should read
[CONTRIBUTING.md](CONTRIBUTING.md) instead. What is known about the ROM
itself -- memory map, compression, text, AI, map format -- is in `docs/`,
listed under [Documentation](#documentation) below.

## Status

The game is playable start to finish on the **hybrid host**
(`MetalMarinesAOTHost --play`): the shared snesrecomp runtime, with every
routine the game executes compiled to C. The interpreter runs only what the
runtime keeps interpreted by design -- the joypad poll, the NMI handler's entry
and some main-loop glue; no routine of the game falls back to it
(`MM_AOT_LLESTAT` counts 0).

| tier | ROM | compiled variants | left to the interpreter | routines named |
|---|---|---|---|---|
| stock | `metalmarines.sfc`, the US release | 866 | 0 | 824 of 824 |
| unified | the release with the message engine rebuilt ([UNIFIED.md](docs/UNIFIED.md)) | 885 | 0 | 842 of 842 |
| Enhanced | RedMage77's hack ([ENHANCED.md](docs/ENHANCED.md)) | 916 | 0 | 889 of 889 |

Each tier is its own executable over its own generated C; the host, the
renderer and the launcher are shared. "Named" is this project's measure of
decompiled: a semantic name in the bank cfgs, with its evidence in
[SYMBOL_MAP.md](docs/SYMBOL_MAP.md) (`tools/decomp_status.py` counts them).
Variables are measured the same way (`tools/ram_xref.py`): every WRAM address
the compiled original names -- 464 on unified, 456 on stock -- is explained in
[RAM_MAP.md](docs/RAM_MAP.md).

On top of the game the host adds a [variable widescreen](#widescreen) at any
window shape, with the battlefield beyond the original view rebuilt from the
game's own map data; an [F10 menu](#cheats--mods-menu) of cheats and display
settings; a launcher before boot; save states; and
[editable text](#text-and-translation) written back into the ROM.

How a change is checked: a 600-frame headless cold boot ends on the WRAM hash
`C9BB005D` on stock and unified alike, frame hashes are compared bit for bit
before and after anything that touches timing, and every regeneration proves
each exit width the generated code relies on (`tools/check_exits.py`).

## How the game is compiled

`MetalMarinesSNESRecomp` is the reference: the whole game on the shared
interpreter tier (`interp816` over the real PPU/APU/DMA/cart device models),
driven by an accurate H/V master-clock frame loop -- the technique of
snesrecomp's game-neutral reference driver (`snesrecomp/cosim/ref_driver.c`),
so it needs no Metal-Marines-specific scheduler. It follows snesrecomp's
documented approach (`snesrecomp/docs/LLE_FIRST_ANALYSIS.md`): the interpreter
is the correctness baseline, and compiled code is layered on top once proven.

`bash tools/regen.sh` runs the recompiler against the ROM: for the original,
**866 compiled variants from 838 roots in banks `$00`, `$02` and `$03`, every
one exact, none left to the interpreter**.

The roots are what make that possible. From the architectural vectors alone
the analyzer sees only half the game: every screen mode is entered through an
indirect `JMP (table,X)` dispatcher, which static analysis cannot follow. The
bank cfgs declare those tables (`indirect_dispatch`, extents read from the ROM
by `tools/recover_dispatch.py`), the graphics pointer tables as
`data_region` so they are never decoded as code, and the entry points measured
at runtime: `MM_MX_CENSUS` watches the interpreter and records, for every
`JSR`/`JSL` target and every landing of an indirect `JMP`, the M/X widths it
was entered and left at, and `tools/mx_census_merge.py` unions a cold boot
with all eight save states into cfg roots. No entry ABI is assumed.
`tools/mx_coverage.py` checks the result against the same runs: **every
(address, width) pair the game executes there -- 1850986 entries -- has a
compiled variant.**

Getting a table's extent wrong is not harmless in either direction: too short
leaves handlers uncompiled, too long compiles the `$FF` filler behind the
table as code.

Exit widths are proved, not assumed. `tools/dis65816_mx.py` is a
width-tracking disassembler: it walks (pc, m, x) states from an entry, follows
both edges of every branch, models `PHP`/`PLP`, and refuses to answer when it
meets something it cannot track. `tools/prove_exits.py` runs it over the
manifest, with no runtime observation in the loop, and writes per-variant
`exit_mx_variant` declarations; `tools/check_exits.py` proves every exit
again on each regeneration. Only two routines in this ROM return at one width
however they are called, so only they carry the broadcast `exit_mx_at` --
asserting that of a `PHP`/`PLP` routine would be false, and the decoder would
resume its callers at the wrong width. See
[`docs/PHASE2_AOT.md`](docs/PHASE2_AOT.md).

Findings that belong to the framework rather than to this game are collected
in [`docs/UPSTREAM_REPORTS.md`](docs/UPSTREAM_REPORTS.md); the promotion rules
for names are in [`docs/SYMBOL_MAP.md`](docs/SYMBOL_MAP.md).

### Towards a native renderer

[`docs/RENDERER.md`](docs/RENDERER.md) is the groundwork for drawing this game
natively -- tilemaps, tiles, palettes and sprites at whatever resolution the
host wants -- instead of emulating the PPU into a 256x224 framebuffer.

It starts from measurement. `MM_PPU_PROFILE` samples the PPU once per frame and
reports which features this ROM uses: over 39,600 frames **mode 1 covers
97.4%**, BG4 is never enabled, interlace and overscan never happen, HDMA is
never active, and colour math has exactly one shape (BG2 as the sub-screen).
Profiled on the cold boot alone, colour math and windowing read 0.0%; across
the save states they are 37.6% and 18.1% -- the game has to be profiled being
played, not in its attract demo.

The game is drawn natively in play now: every picture line, Mode 1 and
Mode 7, comes from the game's data instead of the emulated PPU.
- The battlefield's terrain comes from the game's isometric shapes as whole
  graphics rather than from 8x8 tiles. Each shape can be exported as a PNG
  (`MM_ISO_EXPORT`). An edited PNG in a `shapes` folder beside the ROM
  replaces the shape in the view and in the widescreen margins
  ([RENDERER.md](docs/RENDERER.md#replacing-a-shape)). At two to four times
  the size, it makes the whole picture that much finer
  ([RENDERER.md](docs/RENDERER.md#shapes-above-the-original-resolution)),
  and the sprites can be replaced finer the same way
  ([RENDERER.md](docs/RENDERER.md#sprites-above-the-original-resolution)).
- The HUD comes from its tilemap, the sprites from OAM.
- Mode 7 is sampled from its affine plane.

Checked against the PPU pixel for pixel (`MM_AR_ORACLE=5`/`6`): 100% of
every line over a 10800-frame cold boot, the whole intro included, and over
every save state. The PPU draws no line any more. The F10 menu's NATIVE
RENDERER row switches back to the PPU for comparison.

`MM_FRAME_EXPORT=<dir>` dumps one frame's complete draw state -- VRAM, CGRAM,
OAM, every picture-affecting register as JSON, and the emulated PPU's own
output as a reference PPM. `tools/render_frame.py` reads only that capture and
reproduces the frame **pixel for pixel, 57344/57344**, which documents the
tile, tilemap and sprite formats by working code.

### Attract-demo qualification

`build/MetalMarinesSNESRecomp.exe metalmarines.sfc --qualify N` runs N
frames headless and checks the same generic bar snesrecomp's own per-game
status entries use for a new bring-up: logic state keeps changing, audio
stays actively producing non-silent samples, and rendered video keeps
changing -- i.e. "goes through the attract demo without logic, video, or
audio errors," made concrete and re-runnable.

Verified result (3 minutes of simulated game time, 10800 frames):

```
qualify: PASS frames=10800 master=3858941064 logic_changes=10780
audio_samples=5766254 audio_active_frames=8912 video_changes=4912
nmi_requests=10778 nmi_serviced=10778
```

All three axes pass: 10780/10800 frames changed logic state, 8912/10800
frames had active (non-silent) audio, and 4912/10800 frames changed the
rendered framebuffer, with every single requested NMI actually serviced and
no opcode-guard trip (hang/runaway) at any point. The rendered title screen
(`METAL MARINES` logo, Namco/Hometek copyright text) was confirmed visually
correct via `MM_DUMP_AT`/`MM_DUMP_PATH` (see below) -- this is real game
video output, not a garbled framebuffer that merely happens to change.

### Carried over from SimCitySNESRecomp

This project shares SimCitySNESRecomp's framework baseline and carries over the
fixes that belong to the *shared runner* rather than to SimCity's ROM: the
per-line HDMA implementation and the DSP sample-quantum gating (see
`src/main.c`'s header comment). WRAM is addressed by raw offset in the
generated code and documented in `docs/RAM_MAP.md`.

Things seen in play that are understood but not yet fixed are in
[`docs/OPEN_BUGS.md`](docs/OPEN_BUGS.md), with what would settle each one.

### Bugs found and fixed in this port

- **Audio froze within the first seconds of a boot.** The windowed
  audio-drain loop's pacing accumulator (`audio_acc`) had no ceiling; one
  transient gap in DSP sample production pushed it past the point where the
  loop's own `wantN <= 1024` gate could pass again. The accumulator is capped.
- **Audio drifted into an ever-growing delay.** DSP production runs about 5%
  faster than the 32040 Hz playback rate on this ROM, so SDL's output queue
  grew without bound. It is trimmed once its backlog exceeds ~93 ms -- at the
  SDL layer, a plain byte buffer SDL owns, because discarding backlog at the
  DSP layer freezes the game permanently (SimCitySNESRecomp's README records
  it).
- **The D-pad did nothing on several screens.** The host's joypad bit order
  was wrong. `input1_currentState` is in **serial** order -- the order the pad
  shifts bits out of `$4016`, LSB first -- and `snes.c` reverses all 16 bits
  and splits the result, which lands the hardware layout unmodified:

  ```
  $4219 (JOY1H) = B Y Select Start Up Down Left Right
  $4218 (JOY1L) = A X L R
  ```

  Verified by holding each of the twelve buttons in turn and reading both
  registers. A wrong bit order leaves the D-pad *half*-working, which reads as
  a game bug; the ROM itself is correct on every screen.
- **The whole stack was in direct page.** `interp816`'s `TXS`/`TCS` did not
  apply the 65816 rule that emulation-mode stack accesses are locked to page 1,
  so the reset preamble `LDX #$ff; TXS; CLC; XCE` left `S = $00ff` instead of
  `$01ff` for the entire run. It showed as a flickering HUD: the ROM points
  HDMA channel 0's table at direct page `$f0` and relies on the header byte
  being zero, and stack pushes landed there. Fixed in `patches/0001`; save
  states captured without it are repaired on load.

## Widescreen

**Variable widescreen** is the default in the hybrid host's play mode: any
window shape, resizable, with the battlefield outside the original view rebuilt
from the game's own isometric map data instead of the PPU's tilemap ring, so
there is no seam at any width. See [RENDERER.md](docs/RENDERER.md).

```bash
build-aot/RelWithDebInfo/MetalMarinesAOTHost.exe metalmarines.sfc --play
build-aot/RelWithDebInfo/MetalMarinesAOTHost.exe metalmarines.sfc --play --aspect 21:9 --window-size 1680x720
build-aot/RelWithDebInfo/MetalMarinesAOTHost.exe metalmarines.sfc --play --no-widescreen
```

| key | |
|---|---|
| F11 | fullscreen |
| F7 | next aspect: Fit, Fit height, Fit width, 4:3, 8:7, 16:10, 16:9, 21:9, 32:9 |
| F9 | variable widescreen on/off |
| F6 | beyond the map: blurred continuation or black |
| Shift+0-9 / 0-9 | save / load state `aot_state_<n>.bin` |

Save states hold the machine plus the CPU the frame model runs on and the
host's frame bookkeeping. A load replays bit for bit up to the next screen
change that uploads music to the SPC; the handshake there then takes a few
cycles longer or shorter, because ordinary snapshots leave the runtime's APU
timing anchors out by design. The game carries on identically -- same screens
on the same frames -- it is only no longer the same bits. Phase 1's
`savestate_<n>.bin` files are a different format and do not load here.

Beyond the island's ocean, where the reconstruction has nothing left to draw,
the canvas fades into an out-of-focus continuation of the map instead of going
black (`F6`, `--blur` / `--no-blur`, `Blur=` in the file).

On the attack-planning map each Metal Marine icon in the panel shows the
marine's hit points as a bar, including the one being picked, before its order
exists (drawn by the canvas; the game is unchanged).

The choice persists in `mm-video.ini`. `--aspect`, `--widescreen`,
`--no-widescreen`, `--blur`, `--no-blur`, `--window-size WxH` and
`--fullscreen` override it for one launch.

The **classic widescreen** widens the PPU itself and remains available; an
explicit `MM_WIDESCREEN` selects it:

```bash
MM_WIDESCREEN=72 ./MetalMarinesSNESRecomp metalmarines.sfc
MM_WIDESCREEN=72 build-aot/RelWithDebInfo/MetalMarinesAOTHost.exe metalmarines.sfc --play
```

Both hosts, same variable and same policy. Sampled frames of the hybrid host's
widescreen output are pixel-identical to Phase 1's.

Renders **400x224** -- 16:9 at this height -- by drawing columns the SNES
never draws. The runner's PPU already carries the machinery
(`PpuSetExtraSpace` and the per-layer setters); the work here was the policy.

**Menus, the communication screens and the Bowman briefing stay native**,
pillarboxed inside the wider frame. That isn't a taste call. A BG whose
tilemap is 32 tiles wide is exactly 256 pixels, so anything past the native
edge is that tilemap wrapping rather than more scene, and the geometry says
which screens those are:

| mode | screen | BG1 wide | BG2 wide |
|---|---|---|---|
| `$10` | Bowman | 0 | 0 |
| `$05` | communication | 0 | 1 |
| `$04` | view | 1 | 1 |
| `$06` | stage map | -- | -- |
| `$0B` | gameplay | 1 | 1 |

Mode `$10` has no wide layer at all -- there is provably nothing out there.

On the battlefield (`$07`) the margins are not fixed. The terrain tilemap is a
512-pixel ring the game writes columns into as the camera moves, so only part
of it holds map at any moment and the rest is whatever was there before -- the
seam that slid in from one side and back while scrolling. The host tracks the
span of camera positions since the ring last wrapped and lets the margins reach
exactly that far, which is all the map the game has actually drawn. Scrolling
right therefore opens the left margin and keeps the right one shut.

The HUD follows the margins: the menu column rides the left edge, the TIMER
block the right, and the gap between menu and playfield stays transparent so
the battlefield shows through. That takes an explicit elastic band on BG3 plus
`PpuSetWidescreenBg3Widen`, and an OAM shift for the half of the menu that is
sprites -- the runtime's anchor band is 4bpp-only and its HUD split tops out at
127 scanlines, neither of which fits a 2bpp 224-line menu column.

Mode `$06`, the stage map, is masked for a blunter reason than a wrap: a wrapping margin repeats the picture 256 px over, and on
`$06` only 12% of margin pixels do, against 60-100% on the wrapping modes.
What is out there instead is scrambled tile data -- VRAM the game never fills,
because its map is only ever 256 px wide.

The margins are blacked out in the finished framebuffer rather than by
changing the render width per screen, because switching the width at runtime
destabilises the PPU (a cold boot dies silently). Masking is pure
presentation, so nothing in the emulation is touched -- `--qualify` master
cycle counts are byte-identical with and without, on all eight save states
and a 3600-frame cold boot.

The HUD stays put because BG3 is clamped to the authentic 256 -- but that
clamp only works on the **new renderer**, so `PpuBeginDrawing` is called with
`kPpuRenderFlags_NewRenderer`. Under the old one the whole per-layer
widescreen policy is inert: clamping all four layers changes the picture not
at all, and the HUD repeats in the margin -- a second `39 SEC` timer ~256 px
from the first.

## Controls

| SNES button | Key(s) |
|---|---|
| D-pad | Arrow keys, or U/H/J/K (up/left/down/right) |
| A | X |
| B | Y or Z (either physical key position, for QWERTZ keyboards) |
| X | S |
| Y | A |
| L | Q |
| R | E |
| Start | Enter |
| Select | B |

The hybrid host (`MetalMarinesAOTHost --play` and its tier siblings):

| | Key(s) |
|---|---|
| Fast-forward (hold) | Tab |
| Cheats and display menu | F10 (arrows, Enter or Space; Esc closes it) |
| Fullscreen | F11 |
| Widescreen: aspect, on/off, beyond the map | F7, F9, F6 -- see [Widescreen](#widescreen) |
| Save state to slot 1-9/0 (`aot_state_<n>.bin`) | Shift+1 .. Shift+9, Shift+0 |
| Load state from slot 1-9/0 | 1 .. 9, 0 |
| Quit | Esc |

Phase 1's `MetalMarinesSNESRecomp` has the same pad keys and its own
debugging keys:

| | Key(s) |
|---|---|
| Fast-forward (hold) | Tab |
| Dump WRAM snapshot now (`wram_snapshot.bin`) | F4 |
| Dump palette + VRAM now (`cgram_snapshot.pal`, `vram_snapshot.bin`) | F9 |
| Cheats / mods menu (Phase 1's own, below) | F10 (arrows + Enter) |
| Reset PC-reachability bitmap / gfx-trace capture | F1 |
| Save state to slot 1-9/0 | Shift+1 .. Shift+9, Shift+0 |
| Load state from slot 1-9/0 | 1 .. 9, 0 |

Phase 1's save states (`savestate_<digit>.bin`, gitignored) capture the full emulator
state -- WRAM, CPU registers, and every device model -- so a specific
scenario can be set up once by hand and then reloaded instantly and
deterministically for repeated testing, instead of re-navigating menus or
guessing `--input` timing on every run. `--load-state <path>` loads one
headlessly at startup (before `--qualify` or the windowed loop begins).

See `src/main.c`'s top-of-file comment for the full list of env-gated
debugging tools carried over from SimCitySNESRecomp (`MM_ADDR_TRACE`,
`MM_PC_BITMAP_BANK`/`MM_PC_BITMAP_PATH`, `MM_DUMP_AT`/`MM_DUMP_PATH`,
`MM_GFX_TRACE`, `MM_FRAME_BANK_TRACE`, etc.) -- same shape, `MM_` prefix
instead of `SC_`.

## The hybrid host (Phase 2)

`src/aot_main.c` is a separate executable that does not contain Phase 1's
frame loop. It hands each frame to the shared runtime (`RtlRunFrame`), whose
bridge enters the compiled bodies and interprets only what the runtime keeps
interpreted by design. Run without `--play` it is headless:

```bash
build/RelWithDebInfo/MetalMarinesAOTHost.exe metalmarines.sfc 600
# aot-host: frames=600 ... last_wram=C9BB005D
```

-- 600 frames of cold boot and the WRAM hash at the end, the quickest check
that a change did nothing it should not. `MM_AOT_LOAD_STATE`,
`MM_AOT_INPUT`, `MM_AOT_FRAME_HASH` and the other `MM_AOT_*` switches it reads
are described where they are used, in `src/aot_main.c`.

[`docs/PHASE2_AOT.md`](docs/PHASE2_AOT.md) describes the hybrid tier: why it is
its own host on the runtime's frame contract (`RtlGameInfo`, `RtlRunFrame`)
rather than Phase 1's frame loop (which has no seam a compiled function can be
entered through), the cfg
directives and what the analyzer does with them, exit widths, the MSVC link
traps, and how the NMI wait is replayed instead of interpreted. What it needs from the framework that
upstream does not have yet is carried as patches in
[`patches/`](patches/README.md) and reported in
[`docs/UPSTREAM_REPORTS.md`](docs/UPSTREAM_REPORTS.md).

## Documentation

| Doc | What's in it |
|---|---|
| [`docs/ROM_MAP.md`](docs/ROM_MAP.md) | Compression scheme, the graphics/asset pointer tables, the palette DMA path, text, passwords and the scene engine |
| [`docs/AI_AND_ECONOMY.md`](docs/AI_AND_ECONOMY.md) | The four AI profiles and what each commander builds, the per-stage starting balances, the bonus-password cheat, and why the resource tick is provably even |
| [`docs/MAP_FORMAT.md`](docs/MAP_FORMAT.md) | How stage maps are stored: two 32x32 islands per stage, the cell format, and the five map themes |
| [`docs/UNIT_TYPES.md`](docs/UNIT_TYPES.md) | Record types, the attribute table, the filter encoding behind every board query, and one computation whose result is discarded |
| [`docs/UNUSED.md`](docs/UNUSED.md) | What in the ROM nothing reaches -- measured, and split into empty, not visited, and cut |
| [`docs/RENDERER.md`](docs/RENDERER.md) | Measured PPU feature usage, the variable-widescreen canvas built on it, the HUD layout and the F10 menu |
| [`docs/PHASE2_AOT.md`](docs/PHASE2_AOT.md) | The hybrid tier: route, cfg directives, exit widths, MSVC link traps, the NMI wait |
| [`docs/UNIFIED.md`](docs/UNIFIED.md) | The unified tier: the message engine taken apart, in C, and its scripts read from files |
| [`docs/ENHANCED.md`](docs/ENHANCED.md) | RedMage77's Enhanced hack as a tier of its own: the headered ROM it needs, what it changes, its versus mode, how it is compiled and named |
| [`docs/BANK_MAP.md`](docs/BANK_MAP.md) | What each ROM bank holds |
| [`docs/HACK_OPTIONS_ROWS.md`](docs/HACK_OPTIONS_ROWS.md) | Restoring the three cut OPTIONS rows as working menu entries |
| [`docs/OPEN_BUGS.md`](docs/OPEN_BUGS.md) | Bugs seen in play and what is known about each |
| [`docs/UPSTREAM_REPORTS.md`](docs/UPSTREAM_REPORTS.md) | Findings that belong to the framework, and where each stands |
| [`docs/SYMBOL_MAP.md`](docs/SYMBOL_MAP.md) | What each identified routine *does*, with an explicit confidence ladder (Observed → Mapped → Verified → Stable) |
| [`docs/RAM_MAP.md`](docs/RAM_MAP.md) | Identified WRAM/direct-page locations |
| [`docs/HARMONIZATION_ar-recomp.md`](docs/HARMONIZATION_ar-recomp.md) | Comparison against [ar-recomp](https://github.com/DerrickGold/ar-recomp): the conventions adopted from it, and the differences that are deliberate |

## Graphics extraction

`tools/extract_graphics.py` decompresses and exports the game's graphics
assets. It doesn't work from a hand-collected offset list -- it walks the
ROM's own code, finding every call to the decompressor at `$00:DA8B` (74 of
them), parsing the register setup before each, and decoding the three
indexed pointer tables that feed the rest:

```bash
python tools/extract_graphics.py --png
```

Current coverage: **112 unique assets, 364KB compressed -> 677KB
decompressed, across banks `$08`-`$0E`, `$14`-`$17` and `$28`-`$29`**
(the latter two ranges are reachable only through the indexed tables). This
independently rediscovered every hardcoded offset in the reference
decompressor's own comments, which is the cross-check that the algorithm
and the call-site parsing are both right. Output goes to
`extracted_assets/` (gitignored -- derived from the copyrighted ROM) as
per-asset `.bin` files, tile-sheet PNGs, and a `manifest.tsv` listing each
asset's source bank/address, destination VRAM address, and compression
ratio.

**Colour** works too. There's no static palette table in the ROM -- palettes
are built in a WRAM queue at runtime and DMA'd to CGRAM -- so the palette
comes from the running game instead: press **F9** to dump the current
screen's CGRAM and VRAM, then

```bash
python tools/extract_graphics.py --png --pal cgram_snapshot.pal
```

A palette is only correct for assets that were on *that* screen, so grab one
per screen you care about.

**The extraction is verified against the real machine**, not just eyeballed:

```bash
python tools/extract_graphics.py --verify-vram 'dumps/*.vram'
```

checks each asset against VRAM captured from the running game at exactly
the address its call site predicted. Five assets currently match
byte-for-byte across four independent savestates -- simultaneous proof that
the decompressor, the call-site parsing, and the LoROM offset mapping are
all correct.

## Cheats / mods menu

In the hybrid host **F10** opens a menu over the running game: MAX WAR FUNDS,
MAX ENERGY, NO ENEMY ATTACK, MORE UNITS, WIN THIS STAGE and RESTART GAME, then
the display settings (ASPECT, HUD BLEND, ATTACK VIEW, FULLSCREEN). What each
row writes, and why MORE UNITS is the one that is not a WRAM write, is in
[RENDERER.md, "The F10 menu"](docs/RENDERER.md#the-f10-menu).

### Phase 1's menu

In `MetalMarinesSNESRecomp`, **F10** opens an overlay menu (arrows to move,
Enter to toggle), in the spirit of SimCitySNESRecomp's cheat hotkeys and
ar-recomp's in-game settings menu. It's drawn by the host into the finished framebuffer, so it
needs no ROM knowledge and works on every screen; the game keeps running
underneath rather than pausing, so a cheat can be watched taking effect.

A cheat is just "hold this WRAM address at this value every frame" — no ROM
patching, nothing persisted, and toggling one off hands the address
straight back to the game.

| Cheat | Address | How it was found |
|---|---|---|
| Endless war funds | `$7E1DA0` | Game Genie `DD25-04AD` (published as energy) |
| Endless energy | `$7E1DA2` | Game Genie `DD28-0D0D` (published as war funds) |
| Enemy no war funds | `$7E1DA8` | Game Genie `BA21-07AD` |
| Enemy no energy | `$7E1DAA` | Game Genie `BA2C-0F0D` |
| Freeze mission timer | `$7E124A` | monotonic WRAM search |

The four resource addresses come from **decoding published SNES Game Genie
codes** -- whose published names have funds and energy the wrong way round; a
freeze test settles which is which
([RAM_MAP.md](docs/RAM_MAP.md#resources-from-published-game-genie-codes)). A code encodes the ROM
address and byte it patches, so decoding one points straight at the
instruction — and the surrounding disassembly names the field. All four
land in `00:D160`, the resource-accrual routine, whose `CMP #$2710`
clamp is also where the 10000 cap comes from. Full derivation in
`docs/RAM_MAP.md`.

Searching memory for the number on screen does not find them: the
`ENERGY 60k` figure on the attack screen is *not* this variable.

The menu freezes values rather than patching ROM, which matters here: the
accrual routine only runs on the strategic screen, so the Game Genie codes
themselves do nothing mid-mission, whereas a freeze works everywhere.

Two escape hatches, both usable headlessly so a change can be *verified*
with `--qualify` rather than judged by eye:

```bash
MM_FREEZE=1da0=2710:2,1da2=2710:2    # hold addr=value[:width] every frame
MM_GG=6DCE-DD03,1D25-64A8            # apply any SNES Game Genie code at load
MM_AUDIO_WAV=out.wav                 # record --qualify audio to a 32040 Hz stereo WAV
MM_AUDIO_WAV_FROM=1400               # bound it to a frame range
MM_AUDIO_WAV_TO=1600
```

`MM_GG` covers the published codes that patch *code* rather than hold a
value — "can view entire enemy map", "enemy has no attack phase",
"building an ICBM only takes up one space" — which a WRAM freeze can't
express.

`MM_GG` also carries codes this project derived. Five of them undo the black
palette that hides the three cut rows of the OPTIONS menu, so `SOUND TEST`,
`VISUAL TEST` and `FUNDS-ENG MAX` become readable — see
[UNUSED.md](docs/UNUSED.md):

```bash
MM_GG=EEA4-DDB6,5EA4-DD26,A3A4-DFF6,7BA4-DF96,56A4-DF26
```

`tools/gamegenie.py` decodes a code and shows its ROM context without running
anything, and `encode()` in the same file turns an address and a byte into a
code.

Making those rows *work* needs new code rather than a cheat.
`tools/hack_optionsrows.py` writes a patched copy of the ROM that restores all
three — `SOUND TEST`, `VISUAL TEST` and `FUNDS-ENG MAX` — as working menu rows,
changing three bytes of shipped code. `FUNDS-ENG MAX` is a UI for a cheat the
game still honours: `Stage_LoadAndInit` reads `$1D08` and opens
every stage at 10000 funds and energy. See
[HACK_OPTIONS_ROWS.md](docs/HACK_OPTIONS_ROWS.md).

```bash
python tools/hack_optionsrows.py metalmarines.sfc -o metalmarines_hack.sfc
```

`tools/song_census.py` builds on its SOUND TEST to measure what every song id
of the five music sets plays; nothing in the ROM's music goes unused
([ROM_MAP.md](docs/ROM_MAP.md#what-each-song-id-plays)).

## Text and translation

Everything the game says to the player -- the enemy's communications, the
victory narration, the ending and Bowman's briefings -- **can be edited and
written back into a ROM**:

```bash
python tools/comm_editor.py gui   --rom metalmarines.sfc     # a window
python tools/comm_editor.py dump  --rom metalmarines.sfc -o script.txt
python tools/comm_editor.py build --rom metalmarines.sfc -i script.txt \
                                  -o metalmarines_edited.sfc
```

The window lists each conversation's texts beside the editor, draws the open
one **in the game's own font** as it would be typed into the box -- anything
past the box's 23 characters in red, since nothing wraps at runtime -- and
opens and saves the script itself as text or Markdown, separately from
writing a ROM. On the command line the extension picks the dialect.

It never writes over its input, checks every character against the font of
the screen it belongs to before it writes anything, and reads the result back
through the path the game itself takes -- each loader's own immediates, the
decompressor, the font -- so a ROM it accepts is one whose scripts really do
decode to what was typed. A script that was not edited comes out byte for
byte as it went in.

Each script is separated into its own texts, cut where the game stops for
the player -- 44 in the chat, 19 in the victory narration, 1 in the ending, 64 in
Bowman's briefings -- and any of them may be made longer or shorter, since
what has to fit is the script as a whole: 4064, 4064, 992 and 5088
characters, of which 4, 88, 456 and 27 are free in the stock ROM.
`tools/add_umlauts.py` first, and `Ä Ö Ü ß` can be typed in Bowman's.

The conversations are LZ-compressed, and `tools/compress.py --lz` is what
makes editing them practical: it packs the blocks to 5808, 5544 and 848 bytes
against the original packer's 5832, 5581 and 850, so an edit goes back into
its own slot and nothing else in the ROM moves. That matters beyond tidiness,
because the loaders are compiled into this port: a block that had to be
relocated would need `tools/regen.sh` run again before this port showed it,
though an emulator would show it at once.

The rest of the text is more awkward than a normal string table:

- There is **no string table**. Text is stored as SNES *tilemaps* — one
  16-bit word per character cell holding a tile index into whatever font
  that screen loaded. Only five short system messages (`LOCATE ERROR`,
  `SYSTEM ERROR`, …) use ASCII-ordered codes.
- Fonts are **packed subsets**: each screen loads only the glyphs it needs,
  interleaved with that screen's border/UI graphics, in arbitrary order.
  No asset contains a full A-Z.
- So translating isn't character substitution: a word needing a glyph the
  screen's font lacks requires **rebuilding the font**, which shifts tile
  indices and forces renumbering every tilemap that uses it -- and fonts live
  inside LZ-compressed assets, which `tools/compress.py` packs back into the
  game's format.

`tools/make_translation_kit.py` dumps the UI strings (bank `$13`) and
Bowman's script as `offset<TAB>original<TAB>replacement` files for
`tools/patch_text.py`, which writes them back in place.
`tools/extract_strings.py` finds the ASCII-ordered strings;
`tools/font_sheet.py` renders any asset or ROM range as an indexed glyph
grid so a packed font's order can be read off. `docs/ROM_MAP.md` has the
full write-up, a confirmed glyph table for one screen's font, and a
suggested route.

Supporting tools: `tools/decompress.py` (single asset, byte-for-byte port
of the reference `tools/decompress.cpp`), `tools/tiles2png.py` (render raw
tile data at 1/2/4/8bpp, with `--pal`/`--sub` for real colour). See
`docs/ROM_MAP.md` for the full write-up, including the three pointer tables
and the palette DMA path.

## Building

Prerequisites: a `snesrecomp` checkout (pinned submodule, see
CONTRIBUTING.md), Python 3.9+, Rust (for the native analyzer), CMake +
Ninja or Visual Studio, and SDL2 (e.g. via
[vcpkg](https://github.com/microsoft/vcpkg): `vcpkg install sdl2:x64-windows`).

```bash
git clone --recurse-submodules <this repo>
cd metalmarines
bash tools/bootstrap.sh   # both submodules, snesrecomp and recomp-ui, plus patches/
# stage your own legally obtained ROM as metalmarines.sfc, then:
bash tools/regen.sh --no-tests
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DMETALMARINES_AOT=ON \
    -DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake
cmake --build build --config RelWithDebInfo --target MetalMarinesAOTHost
build/RelWithDebInfo/MetalMarinesAOTHost.exe metalmarines.sfc --play
```

`-DMETALMARINES_AOT=ON` is what builds the hybrid host; without it only
Phase 1's `MetalMarinesSNESRecomp` is configured (`--qualify 3600` runs its
headless qualification). The other two tiers are generated the same way and
picked up by configuring again once their C exists:

```bash
python tools/build_unified.py -o metalmarines_unified.sfc
bash tools/regen.sh --tier unified --no-tests
cmake -S . -B build
cmake --build build --config RelWithDebInfo --target MetalMarinesUnifiedAOTHost
```

The Enhanced tier needs the hack's IPS applied to a *headered* copy of the ROM
first ([ENHANCED.md](docs/ENHANCED.md)), then `--tier enhanced` and
`--target MetalMarinesEnhancedAOTHost`. Windows with Visual Studio is what the
hybrid host is built and tested on.

See CONTRIBUTING.md for the full checkout/build/PR workflow and how this
repository's framework dependency is managed.

## License

This repository's own code is licensed under the
[PolyForm Noncommercial License 1.0.0](LICENSE), the same licence as
snesrecomp. Copyright (c) 2026 blackerking; commercial licensing inquiries
go to <https://github.com/blackerking>. Code ported from Urban Recomp keeps
its MIT licence, and the submodules carry their own
([THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)). A program built from this
repository includes snesrecomp, so it may only be used and passed on for
noncommercial purposes.

Metal Marines itself is not covered. **All rights to Metal Marines -- the
game, its code, text, artwork, music and trademarks -- belong to Namco**
(today Bandai Namco Entertainment) and the respective rights holders. This
is an unofficial, noncommercial fan project, not affiliated with or endorsed
by Namco, and nothing of the game is in this repository.
