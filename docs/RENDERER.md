# A native renderer for Metal Marines

The goal is what ActRaiser-class projects do: stop emulating the PPU
scanline-by-scanline into a 256x224 framebuffer, and instead draw the game's
*intent* — tilemaps, tiles, palettes, sprites, scroll — natively, at whatever
resolution and aspect the host wants.

This document is the groundwork: **what this ROM actually asks the PPU to do**,
measured rather than assumed, plus where to hook and what to build.

Everything below was produced by `MM_PPU_PROFILE` over **39,600 frames** — a
10,800-frame cold boot through the intro loop plus 3,600 frames from each of
the eight save states. Re-run it after capturing new states; the numbers are
a floor, not a ceiling.

## Why measure first

A renderer only has to implement the features the game uses. Guessing is how
you write a mode-7 path for a game that never leaves mode 1 — or, worse, skip
colour math because the intro happens not to use it.

The cold boot alone reports colour math and windowing at **0.0%**; across the
save states they run 37.6% and 18.1% of frames. Profile the game being
*played*, not the demo.

## The measured feature set

| Feature | Usage | What the renderer must do |
|---|---|---|
| BG mode 1 | **97.4%** of frames | the main path: BG1/BG2 4bpp, BG3 2bpp |
| BG mode 7 | 2.5% (989 frames) | a real rotate/scale path is needed, but it is not hot |
| BG mode 0 | 0.1% (22 frames) | 2bpp on all four layers; briefly, during boot |
| Colour math | **37.6%** | required — see the sub-screen note below |
| Windowing | **18.1%** | required; one window, `w1` only in every capture |
| Mosaic | 0.2% (60 frames) | rare, but present |
| Interlace | **never** | skip |
| Overscan | **never** | skip; 224 lines always |
| HDMA | **never active** | see "the HDMA path exists but never runs" |
| BG4 | **never enabled** | mode 1 has no BG4; nothing else uses it |

Main-screen layer masks seen, in full: `00`, `11` (BG1+OBJ), `13` (BG1+BG2+OBJ),
`15` (BG1+BG3+OBJ), `16` (BG2+BG3+OBJ), `17` (BG1+BG2+BG3+OBJ).

Sub-screen masks: `00` and `02` (BG2 only). So colour math has exactly one
shape in this game — **BG2 as the sub-screen, blended into the main screen** —
and `cgadsub` was only ever seen with the add/half bits for that one case. A
renderer can implement that single case and be correct for every frame
captured, rather than the full sub-screen model.

### Layers

| Layer | Tilemap bases (word addr) | Sizes | Tile bases | Scroll range |
|---|---|---|---|---|
| BG1 | `$0000 $6000 $6C00 $7000` | 32x32, 32x64, 64x32 | `$0000 $5000` | H 0..1023, V 0..1023 |
| BG2 | `$0000 $3000 $6400 $6800 $7800` | 32x32, 32x64, 64x32, **64x64** | `$0000 $2000` | H 0..1023, V 0..1023 |
| BG3 | `$0000 $6C00 $7C00` | 32x32 | `$0000 $6000 $7000` | **H always 0**, V 0..1023 |
| BG4 | — | — | — | never enabled |

**BG3's horizontal scroll is 0 in all 39,600 frames.** It is the HUD/status
layer. That is worth knowing for widescreen: BG3 is the layer you do *not* want
to extend sideways, which is exactly what `MM_WS_CLAMP_LAYERS` already handles
in the Phase-1 host.

### Sprites

`OBSEL` is `$62` in every frame that draws anything (`$00` during forced blank):

* name base `$4000` words, name select `+$0000`
* size selection 3 → **16x16 and 32x32** sprites, no 8x8
* up to **128 sprites on screen at once** — the full OAM, regularly

The OAM pipeline is fully mapped (see [SYMBOL_MAP.md](SYMBOL_MAP.md)):

```
$7E:0800  OAM shadow buffer, 544 bytes (128 x 4 + the 32-byte high table)
dp $34    OAM write cursor
dp $40    camera origin X      dp $42    camera origin Y
dp $44    accumulates the OAM high-table bit
$01:8000  sprite-list pointer table
```

`Oam_EmitSprite` (`$00:9481`) adds the camera origin to each sprite's position,
culls with `CMP #$0100` / `CMP #$FFE1`, and parks culled sprites at Y=`$E0`.
So OAM never holds a sprite outside the original view, however wide the
picture; the canvas draws those from the recorded list calls instead
([Sprites beyond the view](#sprites-beyond-the-view)).

### The HDMA path exists but never runs

`MM_PPU_PROFILE` reports no HDMA channel active in any of the 39,600 frames.
That is a real result, not a measurement gap — it was checked against the ROM.
There is exactly one site that *enables* HDMA, `$00:9071`, inside `$00:901C`:

```
LDA $035C / AND #$FE      ; $035C is the $420C shadow
BIT $E7
BPL $9071                 ; dp $E7 bit 7 clear -> store with the bit CLEARED
  ... set up channel 0 ...
  LDX #$1143 / STX $4300  ; mode $43 = indirect, 2 regs; B-bus $11 = $2111 BG3VOFS
  LDX #$00F0 / STX $4302  ; table at direct page $00F0
  LDA $035C / ORA #$01    ; store with the bit SET
$9071 STA $420C
```

So the capability is a **per-scanline BG3 vertical scroll** — a raster split on
the HUD layer — gated on **`dp $E7` bit 7**, which was never set in any capture.
Seven other sites clear the same bit before a DMA.

Two consequences. A renderer can treat per-scanline register writes as out of
scope for now, and must not treat that as permanent: if `dp $E7` bit 7 is ever
set, BG3 gains a mid-frame scroll the whole-frame model cannot express. This is
also the mechanism behind the flickering-HUD bug fixed in `patches/0001` — the
table lives in direct page, which is why a stack that had slipped into page 0
could corrupt it.

## Capturing input for the renderer

`MM_FRAME_EXPORT=<dir>` writes one frame's complete draw state:

```bash
MM_FRAME_EXPORT=capture MM_FRAME_EXPORT_AT=600 build/RelWithDebInfo/MetalMarinesSNESRecomp.exe metalmarines.sfc --load-state savestate_4.bin --qualify 900
```

| File | Contents |
|---|---|
| `vram.bin` | `$8000` words, little-endian — tiles and tilemaps both |
| `cgram.bin` | 256 BGR555 entries, little-endian |
| `oam.bin` | 512 bytes of low OAM, then the 32-byte high table |
| `frame.json` | every picture-affecting register, decoded |
| `frame.ppm` | what the emulated PPU produced — the reference image |

`MM_FRAME_EXPORT_AT` counts from where the run starts, so it means the same
thing with and without `--load-state`. `frame.ppm` is the point: it is the
ground truth to diff a native renderer against, pixel for pixel, at 1x.

Pick a frame with the picture actually up — `"forced_blank": true` in
`frame.json` means you caught a blanked frame and the capture is not useful.

## Is the capture actually sufficient? Yes — measured

`tools/render_frame.py` is a from-scratch software renderer that reads nothing
but a capture directory and reproduces the picture. It exists to answer one
question before anyone writes a real renderer: **does the export contain
everything needed?**

```bash
python3 tools/render_frame.py capture --diff
```

Against three mode-1 captures from different save states:

| capture | exact pixels | notes |
|---|---|---|
| savestate_4 | **57344/57344 (100.00%)** | BG1+BG3+OBJ, colour math enabled (but sub-screen empty, so a no-op) |
| savestate_5 | 57339/57344 (99.99%) | 5 pixels, bottom-right corner |
| savestate_6 | 57242/57344 (99.82%) | 102 pixels, sprites wrapping from the bottom of OAM Y space |

A pixel-exact reproduction of a real frame from the capture alone. The export
is sufficient, and the tile, tilemap and sprite formats are now documented by
working code rather than by prose.

### Four things a renderer must get right

Each cost a share of the match, and a real renderer will meet all four:

1. **The vertical scroll `+1`.** The first displayed line uses `BGnVOFS + 1`.
   Leaving it out shifts every layer up by one line: 41% exact. Putting it in:
   96%. This is the other half of the `-1` that `Ppu_SetBgScroll` writes — the
   two cancel, and implementing one without the other is worse than neither.
2. **The sprite line buffer is singular.** A pixel belongs to the
   *lowest-index* sprite that covers it, whatever its priority, and that
   sprite's priority is then what the pixel composites at. Resolving
   per-priority-level instead — letting a higher-index sprite at a higher level
   overwrite a lower-index one — looks right and is wrong. Worth 4%.
3. **OBJ name select is `(n + 1) << 12`, not `n << 12`.** Tiles `$100` and up
   come from a second page at that offset. With `n = 0` the wrong formula gives
   0, so every high-numbered sprite silently reads the wrong tile — and this
   game uses tile `$1C1` on the very first screen tested.
4. **Sprite tiles wrap inside a 16x16 grid.** A multi-tile sprite's column
   wraps in the low nibble rather than carrying into the row.

And one detail that matters only under load: the 34-tiles-per-line limit counts
**on-screen slivers only**. The hardware skips clipped columns before charging
for them, so a wide sprite hanging off the edge is cheaper than its full width.

### The residual, and what it is

The remaining pixels in captures 5 and 6 are sprites whose OAM Y places them
near the bottom of the 256-row Y space (`$F5`, `$FB`) so that they wrap onto
the first few screen lines. This reference renderer draws the wrapped part;
the emulated PPU does not. Real hardware does wrap, so the reference is
arguably the more correct of the two here — but the emulated PPU is what
`frame.ppm` contains, so the diff shows it.

Worth settling before trusting a native renderer at the top of the screen.
It is 0.18% of one frame and 0% of another, so it is a footnote, not a blocker.

## The map projection is isometric, and the transform is in one routine

`Iso_MapToScreen` (`$02:829E`) converts a map cell to screen space, and it is a
plain 45-degree rotation:

```asm
STX $68 / STY $6A            ; X = column, Y = row
TXA / CLC / ADC $6A / SEC / SBC #$0080 / STA $64    ; u =  X + Y - 128
TYA / SEC / SBC $68 / CLC / ADC #$0080 / STA $66    ; v =  Y - X + 128
...
LDA $64 / ADC $01,S / ROR A / BCS reject / TAX      ; halve, with a bounds check
LDA $66 / ADC $01,S / ROR A / BCS reject / TAY
```

So the game draws a **diamond**, not a grid: `u = x + y`, `v = y - x`, each
halved, with the `$80` bias centring the result and the `BCS` rejecting cells
that fall outside the view. A native renderer reproducing the map view needs
exactly this mapping and its rejection test — getting the bias or the halving
wrong shifts or shears the whole board rather than failing visibly.

This pairs with the map geometry in [MAP_FORMAT.md](MAP_FORMAT.md): two 32x32
islands, so `x` and `y` each run 0-31 within an island and the diamond is 63
cells wide at its equator.

### The tile is 48 x 24 pixels

`Cursor_DrawAtMapCell` (`$00:CEB8`) converts a map cell to a sprite position
with two hardware multiplies:

```asm
STX $4202 / LDX #$30 / STX $4203    ; x * 48
LDA $4216 / SEC / SBC $0020         ; minus the camera x
STY $4202 / LDY #$18 / STY $4203    ; y * 24
LDA $4216 / SEC / SBC $0022         ; minus the camera y
```

**48 wide by 24 tall — a 2:1 isometric diamond**, with the camera origin in
`$0020`/`$0022`. A native renderer needs both this and `Iso_MapToScreen`; they
are different projections used by different screens, and the `$0020`/`$0022`
pair is the scroll origin for this one.

The cursor blinks off `$1DB4 & $0F` compared against `$0C`, so it is visible
twelve frames in sixteen, and a per-id table at `$00:CF1B` (values 0 or 1 only)
picks between two sprite forms.

### The minimap

`Minimap_BuildTiles` (`$00:CA69`) turns the terrain into tile graphics:

```asm
LDA $7E7001,X / AND #$007F     ; the cell's terrain id
ASL A / TAX
LDA $02F7E1,X                  ; -> the cell's minimap bits
...
PLA / LSR A / ROL $7800,X      ; shift them into a bitplane pair
      LSR A / ROL $7801,X
      LSR A / ROL $7810,X
      LSR A / ROL $7811,X
```

The `$7800`/`$7801` and `$7810`/`$7811` pairs are the two bitplanes of two
adjacent 8x8 tiles, so each map cell contributes a few pixels to a tile buffer.

**`$02:F7E1` is a 128-entry word table indexed by terrain id**, running to
`$02:F8E1` — which is exactly where the radar hit-chance table begins. The same
self-terminating adjacency that pinned the cost and build-time tables.

> When a region looks unreferenced, search below its visible start: the
> boundary read off the bytes is a hypothesis. Here the repeating patterns
> start at `$02:F800`, and the one instruction that reads the table names
> `$02:F7E1`.

### The projection, end to end

They fit together:

| | |
|---|---|
| `Iso_MapToScreen` (`$02:829E`) | rotate: `u = x + y - $80`, `v = y - x + $80`, each halved, with a bounds reject |
| **`Iso_CellToPixels`** (`$02:8239`) | scale: `(x - y) * $30` and `(x + y - height) * $18`, each as a pair of 8x8 hardware multiplies summed into 16 bits |
| `Cursor_DrawAtMapCell` (`$00:CEB8`) | the cursor's own copy of the scale step, minus the camera at `dp $20`/`$22` |
| `Iso_GroundToPixels` (`$02:8105`) | the whole pipeline in one call: `Map_HeightAt` for the terrain's height at the point, then `X-$80`/`Y-$80`, then `Iso_CellToPixels` |
| `Iso_PosAtHeightToPixels` (`$02:D03D`) | the same at a height the caller gives in A |

Points are 8.8 map positions, and the terrain height under the point -- with
the slope inside the cell -- is what lifts a sprite up the screen.

Four of `Iso_CellToPixels`'s five callers pre-bias with `SEC / SBC #$0080` on
both axes before calling, which is the same `$80` centring `Iso_MapToScreen`
applies — so rotate-then-scale is one pipeline split across two routines.

**48 x 24 pixels, a 2:1 diamond**, is therefore confirmed from three
independent places.

### The Mode 7 registers are used as a multiplier, not for Mode 7

`$211B`/`$211C` are the Mode 7 matrix parameters, and the PPU exposes their
product at `$2134`-`$2136` as a signed 16x8 multiply. This game uses that as
general arithmetic:

```asm
JSL Trig_Sin                      ; sin(angle) * 8192
LSR A / LSR A / LSR A             ; -> * 1024
CMP #$1000 / BCC + / ORA #$E000   ; sign-extend to 16 bits
+ STA $211B / XBA / STA $211B     ; M7A = the sine, written twice
LDA $16 / STA $211C               ; M7B = the speed
LDA $2136 ...                     ; read the product back
```

`Motion_ComponentFromAngle` (`$02:AC0E`) is the caller — it computes one axis
of a unit's movement as `sin(angle) * speed`.

It is not the only user. A scan of banks `$00`, `$02` and `$03` for
`$211A`-`$2120`, long and absolute forms both, finds **29 accesses**:

| Site | Registers written |
|---|---|
| `Motion_ComponentFromAngle` `$02:AC1F` | M7A, M7A, M7B — the multiplier idiom |
| `Mode7_SetRotationMatrix` `$03:9507` | M7A, M7D, M7B, M7C — all four |
| `Mode7_ZoomStep` `$03:9E9F` | M7A, M7D — the scale straight in, then `$8C -= 3` |
| `Mode7_ZoomRampDown` `$03:A193` | M7A, M7D — `$8A` counting down to `$40` |
| `Mode7_SetCentreFromCamera` `$03:A555` | M7X, M7Y — the centre follows `$0020` |
| `Scene_RingAndZoom` `$03:C3A3` | M7A, M7D, twice |

M7C and M7D feed nothing in the multiplier — only M7A x M7B reaches
`$2134`-`$2136` — and the rotation centre feeds it even less, so every row
after the first is Mode 7 proper, all of it in bank `$03`.

`Mode7_SetRotationMatrix` is unmistakable:

```asm
LDA $8C / JSL Trig_Cos / STA $60      ; angle
LDA $8E / STA $62 / JSL Math_SignedMul16   ; times scale
CMP #$8000 / ROR A   (x4)             ; >> 4, sign preserved
SEP #$20 / STA $211B / XBA / STA $211B     ; M7A
             STA $211E / XBA / STA $211E   ; M7D
LDA $8C / JSL Trig_Sin / ... -> M7B, M7C
```

`cos` on the diagonal, `sin` off it, both scaled — the standard rotation
matrix, with `$8C` the angle and `$8E` the zoom. Bank `$03` is the scene
engine, which serves the title and intro sequences and the between-mission
screens, and that is where a player reports seeing Mode 7. The code and the
observation agree.

Two consequences:

* **A native renderer must implement `$211B`/`$211C`/`$2134`-`$2136` as a
  multiplier**, not as write-only graphics state. Treating them as Mode 7
  parameters to be ignored outside Mode 7 would silently zero every unit's
  movement.
* Mode 7 proper is set up only by bank `$03`'s scene engine -- scenes 0, 3
  and 5 ([ROM_MAP.md](ROM_MAP.md)): the intro and the between-mission
  screens, which matches the 989 measured frames at BGMODE 7. The multiplier
  writes in bank `$02` say nothing about which screen sets BGMODE.

### The DMA routines, and why HDMA channel 0 vanishes

Five routines set `DP = $4300`, so the DMA channel registers become
`dp $00`-`dp $0A`. Their DMAP/BBAD word says what each one is:

| Routine | DMAP/BBAD | |
|---|---|---|
| `Dma_VramFill` (`$00:8542`) | `$1809` | fixed source to VMDATA — a fill, source on the stack |
| `Dma_VramUpload` (`$00:8574`) | `$1801` | incrementing source to VMDATA |
| `Dma_CgramUpload` (`$00:85A4`) | `$2200` | to CGDATA, CGRAM address via `$2121` |
| `Dma_UploadOam` (`$00:85D4`) | | already named |
| `VramListB_Drain` (`$00:8435`) | | terminates the `$7E:0A20` list, sets VMAIN `$80`, DMAs it |

**All of them do `LDA $035C / AND #$FE / STA $420C`.** `$035C` is HDMAEN in the
register shadow at `$0350`, so each transfer re-enables HDMA with **channel 0
masked off**.

That is why HDMA has to be sampled per scanline: every DMA here masks channel
0 off, through one `AND #$FE` against the shadow -- not the OAM upload alone.

## Where to hook

The Phase-1 host calls `PpuBeginDrawing(g_ppu, s_video_pixels, kVideoPitch,
kPpuRenderFlags_NewRenderer)` once, then `ppu_runLine(g_ppu, vPos)` per
scanline from `handle_pos_stuff()`. A native renderer replaces the *consumer*
of PPU state, not the state itself:

1. Keep every write to VRAM/CGRAM/OAM and the PPU registers exactly as it is.
   The game's own code, the DMA paths and `Dma_UploadOam` all stay untouched —
   they are what produce the state the renderer reads.
2. Sample the same state `frame_export()` samples, once per frame at end of
   vblank, into a frame packet.
3. Draw from the packet at native resolution instead of calling `ppu_runLine`.
4. Keep `ppu_runLine` behind a flag. Being able to flip back to the emulated
   PPU and diff against `frame.ppm` is the whole test strategy.

The order matters: get step 4 working first, so every later step is checkable.

## The view drawn natively

`src/mm_native.c` draws a picture line of the 256-wide view from the game's
own data:

- **BG1 and BG2:** on a terrain screen, from the shapes as whole graphics
  ([below](#the-terrain-as-whole-graphics)); anywhere else, from their
  tilemaps.
- **BG3**, the HUD, from its tilemap.
- **Mode 7's BG1:** sampled from its affine plane.
- **Sprites** from OAM.

Since the emulated PPU is the oracle, its rules are reproduced as they are,
each step after the routine in snesrecomp's `ppu.c` it follows:
- every pixel a z value: priority, layer and CGRAM index;
- the sprites evaluated per line with the 32-sprite and 34-sliver limits,
  fetched in reverse so lower OAM indices win;
- in Mode 1:
  - the sprites copied in first;
  - BG1, BG2 and BG3 drawn against them, with the BG3 priority bit;
- in Mode 7 (`PpuDrawBackground_mode7`):
  - the plane written straight over the backdrop;
  - the 13-bit scroll and centre sign-extended;
  - each product of the start position losing its low six bits;
  - outside the plane nothing or tile 0;
  - the sprites merged afterwards by z;
- the windows of every layer and of colour;
- mosaic, whose blocks show their first pixel except where a window span
  starts mid-block (in Mode 1 the compare also leaves the palette out);
- main and sub screen, clip and prevent, add, subtract and half;
- the brightness tables;
- a forced-blank line is black in any mode.

Not drawn: Modes 0 and 2-6 and 16x16 background tiles, none of which the
game uses; `MmNativeLine` returns false for such a line.

**Checked** against the PPU with every layer on, every line it draws:

| run | `MM_AR_ORACLE=5` (shapes) | `=6` (tilemaps) |
|---|---|---|
| each of save states 1, 2, 3, 4, 6, 7 and 9, 300 frames | **100%** (17203200 of 17203200 pixels each) | **100%** |
| cold boot, 10800 frames: the whole intro, title, menus | -- | **100%** (619315200 of 619315200; 56655872 of them Mode 7) |
| the repo root's save state 6 on the stock ROM, 1500 frames: the stage clear and its globe | -- | **100%**, 77586432 Mode 7 pixels |
| cold boot, 3000 frames, on the stock and the Enhanced ROM | **100%** | -- |

The comparison catches what it should: drawing without the sprites scores
90.8% on save state 1, and without BG3 72.0%.

### In play

The hybrid host draws every picture line natively; the PPU draws none.
- **Counted:** over the 10800-frame cold boot, 2419200 lines native and 0
  by the PPU; the same over 600 frames of each of the repo root's ten save
  states.
- **Line 0** still goes through `ppu_runLine`, as the PPU's frame start. It
  draws nothing. It flips the frame's field bit, which the game reads through
  `$213F` at `$00:A37D`, and clears the sprite range and time flags in
  `$213E`, which no code of the three ROMs reads.

The native renderer reads the PPU's registers and memories, never its render
tables, and writes nothing into the PPU:
- **The mosaic** follows the size the register had at the frame's start, for
  the whole frame, as the PPU's `mosaicModulo` table does. `MmNativeFrame`,
  called by the host right after line 0, records that size, and
  `MmNativeMosaicStart` gives a block's first line or column from it.
- **The brightness tables** are its own (`MmNativeBright`), built once for
  all 16 brightnesses the way `ppu_runLine` builds one. The canvas uses them
  too, under the PPU as well.

The PPU's own tables stay as the PPU last left them. When the F10 row switches
back to the PPU, it rebuilds them as it always does.

The canvas takes the native line where it took the PPU's, and the native
line's sprites where it read the PPU's `objBuffer`.

The F10 menu's **NATIVE RENDERER** row switches back to the PPU, to compare
the two in play; `MM_PPU_DRAW=1` starts with it off. The oracles always use
the PPU.

**Checked**, native against PPU drawing, same executable, headless:

| run | frames | WRAM hash per frame | canvas pictures (every 10th frame) |
|---|---|---|---|
| save states 1, 2, 3, 4, 6, 7 and 9, canvas 684 wide | 300 each | identical | identical, 30 of 30 each |
| save states 1 and 7, canvas 1024 and 256 wide | 300 each | identical | identical, 30 of 30 each |
| save states 1 and 7, canvas 400 x 600 (the vertical HUD layout's) | 300 each | -- | identical, 30 of 30 each |
| save state 7 without a canvas | 300 | identical | identical |
| cold boot, canvas 684 wide and without one | 3000 | identical | identical, 300 of 300 |
| cold boot, canvas 684 wide | 10800 | identical | identical, 1080 of 1080 |
| the repo root's save state 6, stock ROM, canvas 684: the globe widened | 1500 | identical | identical, 150 of 150 |
| the mosaic back into the battlefield, canvas 684 wide and without one | 80 | identical | identical, 80 of 80 (every frame) |

Drawing with the sprites removed changes every picture, so the comparison
does see the native line.

**The mosaic case** is the game's own `Mode07_MosaicReturn` (sub-mode 13,
`$00:B86C`), started from save state 1 by
`MM_AOT_POKE=84:000D,86:0001,8E:0000`: 64 frames of BG1 and BG2 blocking up
from 16 pixels down, then back to sub-mode 1. None of the save states shows a
mosaic within 4200 frames. `MM_AR_ORACLE=5` and `6` score 100% on it, and
taking the block size as 1 instead makes 60 of the 80 pictures differ.

**Cost**, ms per frame, 600 frames, five runs alternating:

| | PPU | native |
|---|---|---|
| save state 1 without a canvas | 0.85-0.91 | 0.94-0.98 |
| save state 7 without a canvas | 0.89-0.90 | 0.99-1.02 |
| save state 1, canvas 684 | 4.53-4.59 | 4.63-4.77 |
| save state 7, canvas 684 | 4.11-4.17 | 4.26-4.31 |

So the native line costs a little more than the PPU's. Each background line
is decoded once per tile and shared by the main and the sub screen. The
shapes' prepare is three compares when nothing changed, and a few tiles
changing rebuilds only the shapes that use them
([Kept current](#the-terrain-as-whole-graphics)).

## Still to build

* **The HUD and Mode 7 above the original resolution.** BG3 and the Mode 7
  plane are only scaled
  ([Shapes above the original resolution](#shapes-above-the-original-resolution)).
* **Sprites beyond their outline, and off the terrain screens.** A finer
  sprite draws only inside the game's outline, and only where the native
  line notes the terrain
  ([Sprites above the original resolution](#sprites-above-the-original-resolution)).

## The terrain as whole graphics

The battlefield's terrain is not drawn tile by tile but shape by shape
(`src/mm_iso.c`). A shape is the game's own unit of the isometric map -- a
mountain, a forest, a base, a stretch of coast -- 12 x 9 tilemap words at
`$7F:0000 + id * 216`, placed by the id grid at `$7F:8000` every 48 pixels
across and 24 down ([the model](#the-model)). Each one is kept as a single
96 x 72 picture, per pixel the CGRAM index and the priority of the tile it came
from, and a terrain row is drawn by copying rows of those pictures. A shape is
also what a replacement graphic takes the place of
([Replacing a shape](#replacing-a-shape)).

**In the margins too.** Under the native renderer the canvas draws its
terrain margins from the same pictures as the view, a remembered island's
included. A tile's pixels come from 64 pixels of a row at a time
(`MmIsoRowCells`), kept per layer and thread.

The same walk over the cells says whether the tile is filled, as
`MmTerrainWord` does: whether a cell of the layer covers it, and whether a
cell of the game's live buffer puts a word into it. The map blur
([below](#the-map-blur-on-the-attack-screens)) goes by that.

Under the PPU (F10 off, `MM_PPU_DRAW=1`, the oracles) the margins come from
the word model, tile by tile. That makes the two
renderers' canvases a check of the shapes against the word model, margins and
all: [identical](#in-play) on every run there. Taking a shape pixel's index
one off makes all 10 pictures of save state 1 differ. Leaving the live buffer
out of "filled" makes 9 of save state 7's 10 differ.

**Why stacking the pictures is exact.** The game ORs the words of
overlapping shapes into its line buffer (`IsoTile_OrColumn`). Within one
layer, two shapes never both put a non-zero word on the same tile anywhere in
the buffer proper, `$7F:8000`-`$7F:FFEF`, on any screen that shows the
terrain. Measured over 21 WRAM dumps of the seven save states:
- battlefield, attack, operation and stage-clear screens: 0 such tiles inside
  the buffer;
- the 169 there are all lie in its last 16 bytes, `$7F:FFF0`-`$7F:FFFF`, which
  are not terrain but which the game reads as such too;
- the communication screen before a stage (`$80` = 5) holds a half-built
  buffer with thousands of them, and does not draw it.

So within the buffer the OR is the same as drawing whole shapes over each
other with their empty tiles transparent, in any order. Where a row does meet
two words on one tile, that tile is decoded from their OR, the way the game
composes it, so those 16 bytes come out as the game draws them as well.

**Kept current.**
- `MmIsoPrepare` runs once a frame: it compares each layer's 1024-tile area of
  VRAM with a copy, and rebuilds only a shape whose 216 bytes or whose tiles
  changed. A save state builds 103-108 pictures, the two layers counted apart,
  since the same id stands on both.
- The game animates its tiles: about 8 change at a time, on 264 of 600 frames
  of the battlefield, and under one shape in 50 uses one of them. So a change
  is compared tile by tile, and only those shapes are rebuilt -- 511 builds
  over 600 frames of save state 1 instead of 27192, and 0.05 ms a frame for
  the prepare instead of 0.48.
- After that, drawing a row only reads, so rows may be drawn on several
  threads.
- A shape the prepare has not seen is decoded from its words on the spot.

**Checked.**
- `MM_AR_ORACLE=4` composes the view from the pictures exactly as the word
  model composes it, against the PPU drawing BG1+BG2 only: 100% on save
  states 1, 2, 6 and 7 over 300 frames each (17203200 of 17203200 pixels), and
  over 540 frames with input. The word model (`MM_AR_ORACLE=1`) scores the
  same.
- `MM_ISO_SELFTEST=1` compares the two over the whole world rather than where
  a camera looked: every pixel of the id grid's extent plus a shape's margin,
  both layers, 80271360 pixels, 0 different on all four save states.

**Cost.** Over that whole world, the pictures take 12-20 ms and the word
model 185-194 ms.

### Exported as pictures

`MM_ISO_EXPORT=<dir>` writes every shape the game shows once, as
`shape_<key>.png`: 96 x 72, RGBA, the current colours at full brightness,
clear pixels transparent. With it come:
- `index.csv`: key, picture hash, shape id, layer, and the screen and frame
  it first appeared on;
- `sheet_<screen>_<frame>.png`, a sheet of all the shapes on the screen,
  written when eight or more appear at once -- a new screen, not an
  animation's next frame.

A file already on disk is left alone. The PNG writer is `src/mm_png.c`:
stored deflate, no compression. The sprites the game shows are written as
well ([Sprites above the original
resolution](#sprites-above-the-original-resolution)).

**The key** is a hash of:
- the picture's colour indices;
- what its tilemap words give a replacement besides: which tiles are
  filled, and their palette and priority;
- the colours the indices stand for.

Why each part is there:
- **Colours count** because the same hill on the green island and on the
  snow island is one picture in the game but two to whoever replaces it.
- **A cycled colour counts as its cycle, not its step.**
  `Palette_AnimateCycle` (`$03:84E7`) changes CGRAM:
  - `$2B`-`$2D` and `$5B`-`$5D`, the water, every 9 frames. It rotates each
    group through three colours the stage picks, so the key holds the three
    as a set. That set tells the green island's water from the snow
    island's.
  - `$6B` every 3 frames and `$7B` every 5. They pulse through the sixteen
    words at `$11:CD20` and `$11:CD00`, the same on every stage, so the key
    leaves them out.

  Counting the current steps instead would give one picture up to 116 names
  over 300 frames; this way it has at most 3.
- **An animated shape has a picture per frame.** 19 of the 74 ids on the
  battlefield change their picture, one through 10 frames, and each frame is
  a file of its own.

Over 300 frames each of save states 1, 2, 6 and 7 there are 135 pictures in
209 colourings: one sheet for the battlefield, one for the attack screen's
snow island.

### Replacing a shape

A folder of PNGs replaces shapes in the picture. The host looks in:
- the folder `MM_SHAPES=<dir>` names;
- otherwise, a folder `shapes` beside the ROM.

Without either, nothing is looked for. At start the host logs
`[shapes] replacements from <dir>`, and the first time it reads a file,
`[shapes] using <file>`.

To make one:
1. Export the shapes with `MM_ISO_EXPORT` ([above](#exported-as-pictures)).
   The sheets show which file is which.
2. Edit the file, keeping its name. Its size is 96 x 72, or two to four
   times that for a finer picture
   ([below](#shapes-above-the-original-resolution)). A file of any other
   size is ignored, with a message.
3. Put it in the folder. An unedited export may stay there: it draws exactly
   what the game draws.

A shape is looked up by its key whenever it appears. When the BG palettes or a
water cycle's colour set change -- another island, another screen -- each
shape on screen is named afresh. So the snow island's hill finds its own file,
not the green island's.

**Per pixel**, inside the tiles the shape fills:
- **Alpha below 128:** clear; the layer below shows.
- **The colour the game shows there:** the game's CGRAM index stays, so the
  pixel changes with the palette. For a cycled entry, any colour of its cycle
  counts as the game's, so water left as exported keeps flowing and lights
  keep pulsing.
- **Any other colour:** drawn as that colour, the top five bits of each
  channel, with the priority of the tile it lies in. This includes a pixel the
  game leaves clear.

Like any pixel of its layer, a file's own colour goes through:
- the colour math, main and sub screen;
- the windows;
- the screen brightness, which is how the game fades
  ([RAM_MAP.md](RAM_MAP.md), `$0300`).

Pixels outside the shape's tiles are not drawn: they would land on a
neighbour's.

**Where.**
- The replacement shows in the view and in the canvas's margins, including
  the island the canvas remembers beyond the game's buffer.
- It needs the native renderer and the canvas. Play always draws through the
  canvas: with the widescreen off it is 256 wide. Headless, `MM_AR_WIDTH`
  turns the canvas on; without it, the native line draws the terrain from
  its tilemaps. With the F10 menu's **NATIVE RENDERER** off, or with
  `MM_PPU_DRAW=1`, the game's own pictures show everywhere.
- The oracles compare the native view, replacements included, with the PPU,
  which knows none. An edit therefore shows up in them as a difference.

**Checked**, canvas 684 wide, 300 frames each:

| run | result |
|---|---|
| no folder: `MM_AR_ORACLE=5` on save states 1, 2, 3, 4, 6, 7 and 9 | **100%** each |
| the game's own exports from states 1 and 7 as the folder: `MM_AR_ORACLE=5` on all seven | **100%** each; state 6 draws 92 shapes from states 1 and 7 |
| each of states 1, 6 and 7 with its own exports | 83, 92 and 92 shapes replaced; WRAM hash per frame and every 10th canvas picture identical |
| exports from states 1 and 7 used in states 2 and 6, the cycles at other steps | 50 and 92 shapes replaced, pictures identical |
| state 1, the grass recoloured in 67 of its 83 shapes | 80559 pixels change on frame 200: 24729 in the left margin, 32967 in the view, 22863 in the right margin. All 1375 pixels the colour cycles move still move. |

**Cost**, ms per frame including the emulation, 600 frames, five runs
alternating:

| | no folder | the game's own exports | the grass recoloured |
|---|---|---|---|
| save state 1, canvas 256 | 2.90-2.96 | 2.95-3.01 | 2.98-3.08 |
| save state 1, canvas 684 | 4.62-4.73 | 4.78-4.88 | 4.93-5.13 |
| save state 7, canvas 684 | 4.30-4.36 | 4.45-4.52 | -- (none of it on screen) |

Three things keep it there:
- **Mapped once per key.** A file is mapped onto its shape once per key and
  kept with the key in the cache, shared by every shape and frame that has
  it. The key covers everything the mapping reads, so the result cannot go
  stale. Mapping an animated shape afresh each time its next frame comes
  round would cost 0.8 ms a frame in the prepare.
- **Indices recorded at build.** `build` records which CGRAM indices a
  picture uses, so naming a shape does not scan its 6912 pixels.
- **The margins draw from the shapes anyway**
  ([In the margins too](#the-terrain-as-whole-graphics)). A replacement only
  adds its own colours to the 64-pixel pieces they are fetched in.

A pixel in its own colour skips the composition cache; that is the
recoloured grass's extra 0.15 ms.

### Shapes above the original resolution

A replacement may be two, three or four times the original size: 192 x 144,
288 x 216 or 384 x 288. The host then makes the whole picture that many
times finer. Each canvas pixel becomes K x K pixels, and wherever a terrain
pixel of such a shape stands unchanged, the shape's own finer pixels are drawn
there instead.

- **The scale** is the largest any file in the folder asks for. It is read
  from the files' headers at start, which logs
  `[shapes] the picture at Kx the canvas`. A file at a smaller multiple is
  scaled up to it, nearest pixel.
- **The canvas does not change.** It is still drawn at the game's
  resolution, replacements at the original size included. A finer file
  leaves the shape there as the game draws it, so every check on the canvas
  keeps its meaning.
- **In the window** a frame that shows such a shape goes out as the finer
  picture, on a texture K times the canvas each way. Any other frame goes out
  as the canvas, which the window scales up itself. Headless,
  `MM_AOT_PPM_DIR` writes the finer picture, or the canvas scaled up;
  `MM_AOT_PPM_HD=0` writes the canvas instead. The run ends with how many
  canvas pixels a frame were drawn finer.

**How.** While a frame is drawn, each pixel of the main screen keeps a note
(`MmNativeNote`):
- for BG1 and BG2, the shape pixel at that point (`MM_ISO_SRC`), clear ones
  included, wherever the layer can show there;
- the best of the rest: the sprite, BG3 or the backdrop, as the native
  line's z-buffer would hold it;
- the colour math: the sub screen's colour and layer, and the colour window
  (`MM_NATIVE_PATH`).

The native line notes the view, `terrain_pixel` the margins, into one array
the size of the canvas. A note carries its frame's number, so the last
frame's need no clearing. After the frame, `MmRendererHd` goes over the
canvas:
- **The check.** From its note the pixel is composed at the canvas's
  resolution: the winner by the PPU's priorities, through its colour math,
  under the PPU state of the frame's last line. The result must be the canvas
  pixel. Whatever was drawn over it or done to it since fails the check, and
  that pixel is only scaled: a sprite, the HUD, the map blur, a fade the
  canvas draws itself.
- **The finer pixels.** Where the check holds, each of the K x K pixels is
  composed again the same way, from the shapes' finer pixels. Where the
  winner's finer pixels are all opaque and the other layer cannot rise above
  it, they are simply the winner's.
- **Not the bare backdrop.** Terrain gives way to what lies behind it: the
  other layer, a sprite. It does not give way to the bare backdrop, which the
  canvas fills with ground of its own at its resolution; the canvas pixel
  stays there.

Each canvas row is first scaled up and copied K times, and the finer pixels
are drawn over it.

**Per pixel of a finer file**, against the game's pixel underneath:
- **Inside the shape's tiles the outline is the file's.** A clear pixel is
  clear, and an opaque one is drawn even where the game's picture is clear.
  Outside them nothing is drawn: they are a neighbour's.
- **A colour the game shows at an index the shape uses**, in the palette of
  the game's pixel, or of its tile where the game draws nothing, keeps that
  index. The water keeps flowing and the lights keep pulsing.
- **Any other colour** is drawn as it is.

**Not finer:** sprites, the HUD and Mode 7; lines under mosaic; tiles that two
shapes OR together; any pixel a later pass of the canvas changed.

**Checked** with the game's own shapes, scaled up K times to the nearest
pixel, as the finer files. The picture must then be the canvas scaled up K
times, pixel for pixel, and the canvas itself must not change. 300 frames
each, every 10th picture:

| run | canvas pixels a frame drawn finer | result |
|---|---|---|
| save state 1, 2x, 4x, canvas 684 | 134639 of 153216 | identical, 30 of 30; canvas and WRAM hashes unchanged |
| save states 2, 6 and 7, 2x, canvas 684 | 34741, 27555, 20798 | the same |
| save state 7, 4x, canvas 1024 | 25561 | the same |
| save state 1, 3x, canvas 256 | 45643 | the same |
| the mosaic back into the battlefield, 2x, every frame | 33660 | identical, 80 of 80 |
| save states 3, 4 and 9 with save state 1's finer files: no terrain on screen | 0 | the canvas scaled up, 10 of 10 each |

On the attack screen of save state 7 the map blur changes the margins, and
the check keeps them scaled. `MM_AR_ORACLE=5` with a folder of finer files
scores 100% on all seven save states.

**Outlines** are checked against replacements at the original size, which
draw the same thing at the canvas's resolution. One set of files:
- cuts a 2-pixel rim off every BG2 shape;
- fills every clear pixel of the BG1 ones with magenta.

It is used once at 96 x 72 and once scaled up K times as finer files. The
second run's finer picture must be the first run's canvas scaled up. On save
state 1, at 2x and at 4x, it is identical except for 2566 canvas pixels:
- the HUD's half-transparent frame band and panels, which mix terrain of the
  canvas's resolution into the HUD;
- 8 corner points on each of the two BG2 diamonds that stand on nothing,
  where the cut reaches the backdrop and the finer picture keeps the canvas
  pixel.

A visible test: the shapes of save state 1 run twice through Scale2x (EPX,
which makes new pixels only from the old colours) and used at 4x. The tile
edges, the diagonals inside the shapes and the BG2 diamonds' outlines come
out smooth, and the palette effects run on.

**Cost**, save state 1, canvas 684, every shape and sprite from a finer
picture, ms per frame including the emulation, 600 frames, five runs
alternating, the window's texture upload not counted:

| | no folder | finer files |
|---|---|---|
| 2x | 4.63-4.91 | 6.65-7.21 |
| 4x | 4.72-4.97 | 7.86-8.39 |

The pass runs on the canvas's threads, a few rows each; the notes cost the
rest. A canvas pixel's finer
pixels mostly repeat a colour or two, the canvas pixel's own above all, and
the colour math runs only for the others. A frame without a finer shape on
screen skips the pass.

### Sprites above the original resolution

A sprite picture is replaced the same way, above the original resolution
only.

- **The picture** is one OAM entry's tiles as one picture, size x size, the
  way the game shows it before a flip. `MM_ISO_EXPORT` writes each one the
  game shows as `sprite<size>_<key>.png`, with a line in `sprites.csv`: key,
  size, and the OAM word's tile and palette. Save state 1 shows 29 -- 26 at
  16 x 16 and 3 at 32 x 32: the menu icons, the minimap, the cursor --
  and save state 7 40.
- **The key** is a hash of the picture's colour indices and of the colours
  they stand for. `$EB`, in a sprite palette, takes `$6B`'s colours step for
  step (`Palette_AnimateCycle` writes both from `$11:CD20`), so it counts by
  its pulse.
- **A finer file** is the picture at two to four times its size; the size in
  its name tells the scale at start. A file at the original size is ignored:
  sprites are not replaced on the canvas.
- **Per pixel** as for shapes: a clear pixel is clear, a colour the game
  shows at an index the picture uses keeps the index, any other is drawn as
  it is.
- **The outline is the game's at most.** Where the game's sprite is clear,
  no sprite is noted, so nothing of the finer one is drawn there; a clear
  finer pixel inside it shows what lies under it.

**How.** Beside the terrain, a pixel's note keeps the main screen's sprite
pixel (`MmNativeNote.sprite`, `.obj`):
- which picture -- its slot in the table of the pictures shown;
- which pixel of it, before a flip, and the flips;
- whether another sprite's pixel lies under it.

BG3 and the backdrop under it are noted apart (`.rest`). The table is filled
on the main thread before the frame's first line, from OAM and from the
sprites the canvas draws in the margins (`hd_sprite_table`); rows only look
pictures up. It is kept until the sprite tiles or palettes change.

Each finer pixel is composed with the sprite as a third candidate. A clear
finer sprite pixel shows what lies under it: the terrain's finer pixels, or
BG3. Where another sprite lies under it, whose picture is not noted, the
canvas pixel stays, and so it does where only the bare backdrop would show.

**Only on terrain screens.** The notes are kept where the native line draws
the terrain, so sprites elsewhere -- the title, the menus, the maps -- are
only scaled.

**Checked:**
- The game's own sprite pictures and shapes, scaled up K times as finer
  files: the picture is the canvas scaled up, pixel for pixel, on every run
  in [the table above](#shapes-above-the-original-resolution).
- Every sprite file solid magenta, save state 1 at 2x: the menu icons, the
  minimap and the cursor come out magenta, each within its own outline, and
  nothing else changes.
- Scale4x run over shapes and sprites: the icons, the minimap and the cursor
  come out smooth beside the terrain.

## Widescreen, and why the renderer helps

The Phase-1 host already renders wider than 256 and masks the margins to black
(`MM_WIDESCREEN`, `widescreen_mask_margins`). The masking exists because the
emulated PPU fills those columns with whatever the tilemap wraps to, which is
garbage for layers that were authored 256 wide.

A native renderer removes that constraint for backgrounds — it can decide what
a layer does outside 256 rather than inheriting a hardware wrap. It does not
remove the sprite problem: `Oam_EmitSprite`'s cull is in the game's code, so a
sprite outside the original view never reaches OAM. The canvas intercepts the
list calls instead ([Sprites beyond the view](#sprites-beyond-the-view)).

## Variable widescreen: the battlefield from the game's own data

`src/mm_renderer.c`, built on the model of mstan's adaptive renderer for
SimCity (Urban Recomp), with its canvas geometry ported as `src/mm_video.c`.
The stock PPU keeps drawing the authentic 256x224 view; a canvas of any shape
is built around it, the original view is copied in byte for byte, and
everything outside it is **reconstructed from WRAM** rather than taken from the
PPU's tilemap ring.

### Why the ring cannot be used

The terrain tilemap is 64x32 tiles, a 512-pixel ring, and the camera runs far
past it (`$210D` = 4836 on save state 5). The game writes one column as it
enters the screen -- `Camera_DrawColumnRight` (`$02:8416`) builds column
`$1DE4 + 34`, just past the right edge -- and leaves the rest of the ring
holding whatever was there. Measured: the left margin at rest matches the map
that later scrolls into that spot in only 4 to 16% of pixels. Widening the PPU
shows that stale part, which is the seam seen in play; the classic path
(`src/widescreen.c`) can only hide it.

### The model

`IsoTile_OrColumn` (`$02:8688`) read as a function of position rather than as
a column builder:

```
word(layer, col, row) = OR over the <= 2 x 3 shapes covering (col, row) of
    shape[id & 0x7f].word[row - (3*yi - 6)][col - (6*xi - 6)]
  where id = $7F:8000[yi * 256 + xi], (id >> 7) == layer, id & 0x7f != 0
```

A shape is 12 x 9 tilemap words at `$7F:0000 + id * 216`, placed every 6
columns and 3 rows, so shapes overlap and the OR is the transparency. The iso
buffer itself is built once at stage start by `IsoBuffer_BuildFromMap`
(`$02:8882`) and updated in place when terrain changes, so the model is always
current.

Measured, not assumed:

| check | result |
|---|---|
| model vs the VRAM ring, visible window of save state 5 | **896 / 896** tiles on BG1, **896 / 896** on BG2 |
| `MM_AR_ORACLE=1`: BG1+BG2-only PPU vs the model, every battlefield pixel, 300 frames scrolling three ways | **99.99%** (17202042 / 17203200) |
| `MM_AR_ORACLE=2`: BG3-only PPU vs the HUD sampler | **100%** (11468800 / 11468800) |

The 0.01% sits in two frames, each a triangle at the bottom left during a
camera change: the iso buffer already holds the new row and the PPU's VRAM
does not yet. The model is a frame ahead there, not wrong.

The camera comes from two places. The PPU's scroll is exact for the frame
being drawn but keeps ten bits; dp `$20`/`$22` (the BG1 scroll shadows) keep the
full value but already hold the next frame's. The renderer takes the low ten
bits from the PPU and the high bits from the shadow, whichever wrap is closer.

### The HUD on a wider canvas

On the battlefield the original view is anchored at the top left, so the menu
column is the canvas's left edge and the added map grows to the right. BG3,
which draws the playfield's frame and panels, is then laid out again rather
than left to end in the middle of the map:

* native `[0, 64)`, the menu column: unmoved.
* native `[64, 190)`, the frame's body and the message boxes: unmoved.
* the right-hand group -- the frame's right edge, the lower-right corner and
  the TIMER block -- moved to the canvas's right edge. The split is per row:
  190, except where the corner's diagonal runs, whose left edge is exactly
  `x = 586 - 2y` from row 170 to 216; there each row splits just left of it,
  so the corner moves whole. A fixed split would cut the diagonal into a
  sawtooth.
* the gap the move opens is battlefield, and only the thinnest elements are
  continued across it: the dithered band on rows 0-8, and the solid frame line
  plus the dithered band from row 217. They are the same in every column, so
  repeating eight columns is exact, and top and bottom are named rows because
  they do not line up with each other.

Only BG3 moves. Units and the cursor are sprites and keep their native pixels.
Every other screen -- title, menus, communication, the stage map -- is a
finished 256-wide picture and stands centred with black bars.

### The other screens that show the island

Each is measured on save states by the oracle, which the hybrid host runs
too (`MM_AR_ORACLE=1` with `MM_AOT_LOAD_STATE`):

| screen | `$80` | what it needed | oracle |
|---|---|---|---|
| grid mode on the battlefield | `$07` | BG2 moves to the sub screen and is *added* (`cgwsel $02`, `cgadsub $21`); main and sub are now composed separately and through colour math, after sc_renderer.c | 50% -> **100%** |
| attack on the player | `$0D` | widened like the battlefield, view centred, no HUD layout | 48% -> **100%** |
| attack on the enemy | `$0B` | the same | 60% -> **100%** |
| deploying the bases | `$06` | the battlefield's HUD and layout | **100%** |
| attack screen dimming out | `$0E`, `$0F` | widened like the attack screens, so the margins fade with the picture instead of going black first | **100%** |
| the mosaic back to the battlefield | `$07` | mosaicModulo is indexed by PPU *line*, one more than the row; indexing by row put every block a line out and left a dithered ghost of the moved HUD edge | 86.8% -> **100%** |
| attack map, info map | `$09`, `$16` | see below | -- |
| the fade into an attack map or out of an attack | `$08`, `$0C` | the same treatment as the screen being faded, so the margins fade with the picture | -- |

**The mode byte turns over before the picture does.** Choosing the attack map
from the menu sets `$80` to `$09` while the battlefield is still on the glass,
and the last frames of an attack run under `$0C` and `$08` while it fades --
in both cases a mode test cuts the canvas to black too early. So the mode
says only which screens are in play; **BG2's tile base says which one is
being drawn**, since the isometric tile set sits at `$0000` and the map's at
`$2000`, and the game moves it when it uploads the new screen's graphics. The
canvas follows the picture, frame by frame, in both directions.

The attack and info maps are not the iso buffer. BG2 there is a 512-pixel
plane holding both islands side by side, and confirming pans it from one to
the other. The margins show the plane at its true, unwrapped position, so the
other island slides in from the side it really lies on; beyond the plane's
edges, where the hardware would wrap and show an island a second time, there
is open water in step with the eight-pixel grid. Only rows where the map
reaches the view's edge are continued; the panel rows above stay black.

The map fades in under a mosaic, and the margins block up with it: same
convention as the battlefield's, the PPU's blocks counted by line and the
horizontal blocks aligned to screen column 0, which the margins continue.

### The world map: Mode 7, widened exactly

The end of a mission zooms out to the globe, and that screen is not tilemap
at all: BG1 is Mode 7, an affine transform of a 128x128 tile plane. Which
makes it the easiest screen in the game to widen -- the transform is a
function of the screen position, so a pixel outside the original view is the
same arithmetic at a different x, and the margins show exactly what the
camera would have seen. Nothing is reconstructed.

The sampler is the runtime's own (`snes/mode7_hd.h`), so the matrix, the
centre, the flips and the overflow modes are read the way the PPU reads them,
per line, which is what lets an HDMA-driven zoom work. The oracle checks it
like any other screen: **100%** over the first twenty frames of save state 5,
99.50% over sixty -- the misses begin where the zoom does, which is where the
matrix changes within a line and a per-line sample cannot follow.

One thing has to be clipped. The map is about
230 texels across, the plane is 1024, and the game has filled the rest of the
tilemap with copies of it -- which costs it nothing, since 256 pixels of the
plane never reach them. A 684-pixel canvas reaches them, and the world stood
three times side by side; stopping at the plane's edge did not help, because
the repetition is in the plane's own content.

So the margins are held to the part of the plane the game has shown: the
union of the view's own footprint, line by line, for as long as the screen
has been up — and "the screen" has to be taken strictly. The victory sequence
runs three Mode 7 scenes without ever leaving mode 7: one at u -322..-90,
then the map at 12..243, then 0..255. Unioning those spans 577 texels of a
plane whose map is about 230 wide, which put a second copy of the world in
the left margin. A footprint that does not overlap the box is therefore a new
screen and starts it again; an overlapping one is the same screen zooming or
panning, and extends it.

**It cannot honestly be made wider.** The plane holds that map about 230 texels across and then repeats it,
so a wider canvas reaches a second copy of the same world rather than more of it — which is what the
repetition was. Scaling the picture up to fill the window would blow up the game's own text and frame with
the map, so the map stays the size the game draws it, with the canvas dark around it. The screen zooms in, so
the widest moment is the first one and the map's extent is known from it; as the zoom closes in the margins
keep showing the map around the view, and never a second copy of it. Outside that the canvas is the backdrop
-- more room, not more world. `MM_AR_M7INFO=1` prints the transform and that box, once a frame.

### Sprites beyond the view

`Oam_EmitSprite` (`$00:9481`) culls in the game's own code: only x from -31 to
255 and y from -31 to 223 reach OAM, so a unit outside the original view is
not a sprite anywhere, and the margins cannot show it by reading OAM. Seen in
play for the attacking Metal Marine.

The call that would have drawn it still happens, though, and the call is all
that is needed. Every unit, explosion and marker goes through
`Oam_DrawSpriteList` (`$00:9437`) with the list in A and the screen origin in
X/Y, and the list data is in ROM. So `src/mm_objects.c` records the calls, and
the canvas decodes the lists itself
and draws them outside the original view.

* **The list format**, from the routine: the pointer table at `$01:8000`
  gives a count, then eight-byte entries -- x offset, y offset (`$8000` in
  either leaves the slot empty), the OAM tile/attribute word, and a flag word
  whose bit 0 is the large size. `dp $36` is XORed into the word's top seven
  bits (palette, priority, flips) and, when the flag word is 2 or more, also
  added to the tile number.
* **How the calls are seen.** Compiled callers call a compiled body
  directly and never pass the bridge's hook, so `recomp/bank00.cfg` declares
  `entry_hook 9437 MmSpriteListHook` (patches/0006): the compiled body calls
  the same recorder with the caller's registers before its first
  instruction, and an entry that yields to the interpreter right there is
  recorded by the interpreter's hook instead. The recorded calls are
  byte-identical to the interpreted routine's -- 826, 8655 and 300 calls over
  300 frames of save states 1, 6 and 9, return addresses and frame
  boundaries included.
* **Timing.** The NMI uploads OAM built by the previous window's logic, so the
  lists recorded in one window are shown in the next; the host swaps its two
  buffers at the frame boundary, just before the NMI.

Measured with `MM_AR_ORACLE=3`, which draws only sprites on the PPU and
compares the recorded lists at native positions:

| state | match |
|---|---|
| SS1, attack on the enemy | 99.96% |
| SS5, attack on the enemy | 99.99% |
| SS6, attack on the player | 99.999% |

What is left is the first frames after a load, before anything has been
recorded -- and nothing else. Every sprite goes through a list: the targeting
reticle is list `$00C0`, four 16x16 corners at the camera origin, and
`$00:9481` has exactly **one** caller in the whole ROM -- the loop inside
`Oam_DrawSpriteList`. The load looks like this:

    MM_AOT_LOAD_STATE=aot_state_4.bin MM_AR_WIDTH=684       MM_AR_ORACLE=3 MM_AR_ORACLE_MISS=1 ... 200

misses 88 pixels a frame for frames 0 to 22, exactly the reticle's box
(`line 94-141, x 110-145`), and after that at most a few dozen edge pixels.
`MM_AR_SPRITE_TRACE=1` says why in one line: list `$00C0` is absent from the
recorded calls for frames 0-22 and present on **every one** of the next 98.
A save state restores OAM with the picture already in it; the draw calls that
built it happened before the state was taken, so until the game re-emits each
list the canvas has nothing to show. It is an artefact of starting from a
state, not something play can reach from the frame the screen is built.

So a sprite-oracle number taken from a loaded state is a floor, not the
figure: over 200 frames of save state 4 it reads 99.978%, and all but about
700 of those 2472 missed pixels are the first 23 frames.

`MM_AR_ORACLE_MISS=1` prints `want=` (the reconstruction) beside `got=` (what
the PPU drew): `want=00000000 got=00ff5200` is the canvas having no sprite
there at all, not a sprite drawn wrongly.

### The cursor may use the whole picture

Left as it is, the map cursor never reaches the widescreen areas: the
picture scrolls only within the original view. That is one constant.

`Camera_StepTowardCursorX` (`$00:CE0E`) eases the camera toward
`cursor_x * 48 - $9C` every frame, four pixels at a time. `$9C` is 156, and
156 is a position **in the original 256-pixel view**, so the map cursor is
pinned there and the world slides under it. Everything the canvas adds is then
scenery the cursor cannot reach, however wide the window is.

`tools/wide_camera.py` turns that single anchor into a band. The camera `C` is
left where it is while

    T - right <= C <= T + left        T = cursor_x * 48 - 156

and eased to the nearer edge when it is outside, so the cursor's own screen
position is free across `[156 - left, 156 + right]` and the map scrolls only at
the ends of it. The patch replaces `SBC #$009C` at `$00:CE2B` with a `JSR` --
three bytes for three -- to 41 bytes in bank `$00`'s free space, which returns
the clamped target in A. The caller carries on unchanged, including its "has
the camera arrived" test: inside the band the answer is the camera itself, so
the difference it tests is zero, which is what that test means.

`right` and `left` are `$7E:1BE4` and `$7E:1BE6`, written once a frame by
`MmPublishPlayfield` from the canvas actually being drawn -- the room to the
right of the native view inside it, and the room to its left. **Both zero is
the stock game exactly**: every path through the patch then returns `T`. That
is what a cold WRAM gives, what a host with no canvas gives, what any screen
that is not the battlefield gives, and what `MM_WIDE_CURSOR=0` gives. Neither
word is addressed by a single instruction anywhere in the stock ROM.

The screen test is the renderer's own `battle` -- the same flag that decides to
lay the HUD out for a wider canvas -- so the band exists on exactly the screens
whose picture was widened for it.

**Measured.** At 32:9 the canvas is 684 wide and the view is anchored left, so
`right` is 428 and `left` is 0. Holding Right from save state 1: the cursor's
drawn origin leaves 156 and settles at **584**, which is 156 + 428, and the
camera's first step comes at frame 28 instead of frame 20 -- the frame at which
`cursor_x * 48 - 156` first exceeds the camera by more than 428. With
`MM_WIDE_CURSOR=0` the same run reproduces the stock trace. The boot hash is
still `C9BB005D` and the three message fixtures are bit-identical, since none
of them has a canvas.

#### And pacing it

Widening the band alone makes the cursor cross the widescreen areas much
too fast, while it moves at normal speed wherever it pushes the camera.

The cursor does not step from where it is. `BaseDeploy_MovementDispatch`
(`$00:CF9B`) starts from **`$1DC4`**, the *latched* cursor, and the latch
happens only on the frame `Camera_StepTowardCursorX` finds the camera has
arrived. That is what sets the cursor's speed in the stock game: the camera
moves four pixels a frame, a cell is 48, so a cell takes twelve frames. The
player sees the world scroll smoothly and the cursor stand still.

A band of standing-still camera has no arrival to pace anything. The latch
then fires every frame and the cursor runs twelve times too fast -- the same
five bytes' doing.

So those five bytes, `SEC / SBC $62 / ORA $60` at `$00:CE8E`, become a `JSR`
that answers the same question with the same flag and paces the answer when it
would otherwise be yes every frame: a countdown in `$7E:1BE8`, reloaded with
eleven, so one cell per twelve frames. While the camera *is* travelling the
countdown is zeroed rather than run, because travelling already paces itself --
without that the two delays add and the cursor crawls at 23 frames a cell,
measured, which is the opposite complaint.

Outside a band, `$1BE4 | $1BE6` is zero and the routine returns exactly what
those five bytes returned.

**Measured.** Holding Right from save state 1, the cursor steps at frames 26,
38, 50, 62 ... every twelve, all the way through, inside the band and after
the camera starts moving. With `MM_WIDE_CURSOR=0`: 32, 44, 56, 68 -- also
every twelve. The cadence is the stock one in both.

One honest limit: the camera eases four pixels a frame and the cursor hops a
whole cell, so at the band's edge the cursor's drawn position oscillates --
it hops out to 628 and is carried back to 584 over the next eleven frames.
The *rate* is the stock rate; the texture is a hop where the stock game had a
scroll, which is what a cell-quantised cursor can do once it is the thing that
moves.

### Why a marine in the margins glided instead of walking

The walk cycle is not in the tile number: `Oam_EmitSprite` (`$00:9481`)
uploads a sprite's **graphics** to VRAM once a frame, through `$00:9542`,
called from `$00:950F`. Every cull branch in that routine -- `$9487`, `$9494`,
`$94B1`, `$94BE` -- lands at the tail `$00:951B` long before it. So a culled
sprite, which is what a marine in the margins is, never gets an animation
frame uploaded, and the tile slot in VRAM keeps the last pose written into it.
The canvas reads VRAM, and draws that pose for ever.

The cull is right about OAM. A 9-bit x of 312 wraps to -200 and would put the
sprite back on the left of the real screen, so widening it is out. Only the
upload is wanted, and the upload touches nothing the PPU shows except the
sprite's own tiles.

`tools/sprite_stream.py` gives the tail a second chance at it: `$00:951B`
becomes a `JMP` to 104 bytes in bank `$00` that end with the tail's own
`TYA / CLC / ADC #$0008 / TAY / RTS`. The call at `$00:950F` is left exactly
where it was, so an uncelled sprite streams as it always did; the stub repeats
the routine's own cull test, from the same entry and the same origin in
`dp $40`/`$42`, and only streams for the ones that failed it.

**Two rules this rests on.**

*The switch is a WRAM word, not the original bytes.* `Oam_EmitSprite`'s body
is compiled, so bytes written into the ROM image at `$00:951B` never run. The
switch is `$7E:1BEA`, a word the host writes, and zero -- a cold WRAM, or
`MM_WIDE_SPRITES=0` -- is the stock game.

*A hook on an inner address counts nothing.* The bridge consults the hook
where it hands a call to the interpreter, not per opcode, so an address
inside compiled code is never seen by it, and a count of zero there proves
nothing.

**Measured.** With the switch live, over 400 frames of save states 2 and 4 at
`MM_AR_WIDTH=256` -- the canvas exactly the authentic view, so any change the
extra uploads cause would show -- **80 of 80 sampled frames are
pixel-identical**. The boot hash is still `C9BB005D`, and the three message
fixtures are unchanged. The VRAM queue's 28-unit budget, which was the whole
risk, is not being starved by this.

And it does what it was for: at 684 wide, 19 of 20 sampled frames differ, all
of it in the margins, and the marine out there now changes pose from frame to
frame instead of sliding in one.

### Where the marines are, outside the drawing

Asked from play, after the marines went missing from the margins: is there a
place the canvas could read their positions from, instead of waiting for the
game to draw them?

For two kinds of unit, yes, and both are already written down:

* **Units on the map** are the record array at `$7E:8000` -- 256 records of 64
  bytes, `+$02` the type (`$41` and `$77`-`$7B` are the six Metal Marine
  types), `+$04` and `+$06` the cell, `+$00` the live test. `collect_sites`
  and `plan_hp_bars` already read it.
* **Moving units on the battlefield** are `$7E:17C0`, sixteen slots of four
  bytes whose first byte is `$FF` when free and otherwise an entity index into
  `$7E:1500`, eight bytes each: `+$00` flags, `+$04` x, `+$06` y, and `+$02`
  is what the game itself tests against `$0080` to pick the sprite's y offset.

**For the marine walking around an attack screen, no.** Measured, not assumed:
130 frames of save state 4 dumped whole, and the drawn origin of lists `$57`,
`$58` and `$59` -- one marine, three animation frames -- compared against every
16-bit word at every byte offset of all 128 KB, at scale 1, 2, 4, 8 and 16, and
against every byte. **Zero matches**, and zero words that even change on the
same frames it moves on. Whatever holds that position is not a word that
tracks what gets drawn: a struct behind a register-loaded `DP` would look
exactly like this, and `RAM_MAP.md` counts 37 sites that set `DP` that way.

What the trace can say is who draws it. `MM_AR_SPRITE_TRACE` now reads the
return address off the guest stack -- the hook runs before the routine's first
opcode, so it is still on top -- and prints it beside the list:

| drawn from | lists |
|---|---|
| `$02:A7B6` | `$57`-`$59`, `$7B`-`$7E` -- the marines themselves |
| `$02:A7D1` | `$E1`-`$E6` -- their effects |
| `$02:9B42` | `$C0` -- the targeting reticle |
| `$02:A63C` | `$0E` -- the explosion |
| `$02:938E`, `$02:8D81` | `$0104`/`$0105`, `$0143`-`$015D` |

So the canvas does not need the position: the call hands it the exact origin.
It needs the call to happen, which is the whole of the difference between a
marine that appears in the margins and one that does not.

**Through a fade the last set stands.** The game stops drawing lists for the
whole of `$0C`, `$08`, `$0E` and `$0F` and leaves OAM alone, so the view kept
the marine while the margins lost it a dozen frames early -- seen in play as
the widescreen fading out faster than the game itself. A frame that draws no
list therefore keeps the previous one as long as the PPU still has a sprite
on the picture, and only through those fades: in ordinary play a frame
without a list is a frame whose sprites really are gone, and holding them
there costs about a tenth of a percent of the oracle. On the fade out of an
enemy attack it buys 99.41% -> **99.69%**.

Sprites rank against the terrain the Mode 1 way (OBJ3 over everything, OBJ2
between the high and low tiles, OBJ1 and OBJ0 below both), and palettes 4-7
take part in colour math. About 2 ms per frame at 32:9 on the attack screen.

### Hit points on the attack plan

On the attack-planning map (`$80 = $09`) each Metal Marine icon in the
panel carries a bar with that marine's hit points, green above half, yellow
above a quarter, red below.

* **Where the icons are.** They are BG1 tiles, not sprites.
  `AttackMap_PlaceSlotIcon` (`$03:B4B6`) writes the next icon of a row at tilemap
  `$604C + 2 * count`, plus `$40` for the marine row, so marine slot k is the
  16x16 cell at (96 + 16k, 32) of BG1's plane.
* **What fills them.** The order list at `$7E:1800`, sixteen bytes per order,
  `$1B3A` of them. The recount at `$03:AC29` copies word +`$0A` to `$1B38` and
  does `INC $1B3C,X` with it: 0 is the missile row, 2 the marine row. +`$00` is
  the attacking unit's type and +`$02`/+`$04` its cell.
* **Whose hit points.** The order has no record number, so the unit is the
  structure record at `$7E:8000` (64 bytes each, bit 15 of +`$00` = in use)
  with that type and cell; +`$10` and +`$1E` are current and maximum HP.

The bar is two rows along the bottom of the icon, 14 pixels wide, follows
BG1's scroll and dims with the master brightness. It is drawn into the canvas
only, so it shows with the variable widescreen on or off, and the game is not
touched.

**The marine being picked has no order yet**, and its icon is already in the
next free slot: the game blinks it there while the cursor rests on a marine it
can send, and holds it steady while the target is chosen. The bar follows it,
which needs two things the order list cannot give.

* **Whether an icon is there at all.** `$03:B5EA` looks the unit under the
  cursor up in the table at `$03:B72E` -- six bytes each: type, icon offset,
  row -- and puts the icon offset in `$1B36`, zero where the unit cannot be
  sent. The blink is `$1B40`, drawn while bit 4 is clear. dp `$88` is the
  screen's sub-state, the index `$03:AA58` jumps through: 0 picks the marine,
  2 picks the target and no longer touches the icon.
* **Which marine it is.** In state 0 the cell is the cursor's, worked out as
  `$03:B786` does it -- `($1B04 + $26) >> 3` and `(($1B02 + $24) >> 3) ^ $3F`,
  sixteen bits wide. In state 2 the cursor has moved to the enemy island, so
  the cell is the source the selection stored, `$1B1A + $1B1E` and
  `$1B18 + $1B1C`, which is what `$03:AECF` writes into the order.

The panel reaches the screen in the next frame's vblank, so the bar draws the
*previous* frame's decision; at 16 frames on and 16 off, being one frame early
was visible against the icon.

### The world beyond the map

Seen in play at 32:9: past the island's ocean the canvas turns black, and
further out the reconstruction picks up the far side of the world -- the
other island -- sharply enough to read as a second map. The canvas shows
the map there instead, with a blur over it.

A row therefore keeps its reconstruction only as far as it runs unbroken from
the view's edge outward; from the first gap on, the row is beyond the map.

**But a row cannot see the island.** Its top edge is a diagonal, so a row that
leaves the view in the sky above it meets the green again further out with
nothing but sky in between -- and the row rule alone, stopping at the sky,
would throw that green away.

So a cut-off pixel the model *did* draw is held back rather than fogged, and
decided once the rows are all in: it keeps its reconstruction when it can be
reached from a pixel the rows kept, through other held-back and kept pixels.
The island is one connected thing and is reached; the far side of the world,
which is what the cut-off exists to hide, lies behind the void it shows
through and is never reached. On save state 5 that is 4900 pixels of 20156
given back, all of them the island, and the wrapped copy at the far left stays
hidden. On the battlefield it moves 369.

Four alternating sweeps rather than a queue, and **two in a row doing nothing
is the stopping rule, not one**: the forward sweep looks left and up, and the
cut-off green lies right of and above what the rows kept, so that sweep
legitimately finds nothing and the backward one does all the work.
`MM_AR_JOININFO=1` prints the counts. It costs nothing measurable -- 9.07
ms/frame at 684 against 9.02 without it.

#### What is left over is kept too

After a side-by-side with `MM_AR_BLUR=0`: on the attack map the fog was
covering a road and the island's own edges that the model had drawn perfectly
well, because they lie beyond a black wedge the rows cannot see past and so
are reached from nothing. On save state 8 that is the whole left half of a
wide canvas:

    [join] cut 24207  kept-in-margin x470..683  fog 17447  kept 60049

So the pass keeps what it cannot reach as well, and the fog is for pixels the
model drew *nothing* at and for nothing else. The risk is stated and accepted:
the isometric buffer holds the whole world, so what is kept can include the
far side of it showing through beside the island.
`MM_AR_KEEP_CUT=0` goes back to dropping it.

### Where the battlefield's frame time goes

Measured headless over 600 frames of save state 1, best of three runs.

**How these are taken.** The headless host runs the number of frames given as
its second argument, 600 when there is none. `MM_AOT_LIMIT` is not a frame
count but the MORE UNITS cheat's ceiling (`kLimitCeiling`), which is why a run
with it set prints `[cheat] MM_AOT_LIMIT=... ignored`. Single runs on this
machine vary by half a millisecond, hence best of three. The first tables are
the state before the idle-poll replay (patches/0007) and the thread pool; the
figures that hold now close the section.

| | ms/frame |
|---|---|
| emulation and the PPU, no canvas | 2.4 |
| + the canvas at 256 x 224 | 4.8 |
| + the canvas at 684 x 224 | 8.3 |

The renderer is most of the frame -- 5.9 ms of 8.3 -- and the game is 2.4.

Before the optimisations below the same frame was 11.2 ms, 8 of it the
renderer. Taken one at a time then, the margins'
terrain reconstruction 2.3, the HUD's dither blend 0.9, the fog 0.3, the
sprites beyond the view 0.3, and the remaining four or so spread across the
per-pixel margin path itself.

The margin is 428 pixels a row at 684, 96k a frame, and every one of them
goes through `frame_pixel`, `margin_pixel` and the field read on its own.

Taking the tile-level route at it, each step measured and each one verified
byte for byte against the frame before it:

| | ms/frame |
|---|---|
| where it started | 11.2 |
| BG3 decoded per cell rather than per pixel | 11.1 |
| the colour math memoised for the frame | 10.5 |
| a 4bpp tile row decoded in one go (`tile_row4`) | 9.9 |
| **MSVC `/Ob2` instead of `/Ob1`** | **8.8** |

`tile_row4` is the one that earned its place by reasoning: a tile row's two
bitplane words are the same for all eight of its pixels, and the word cache
was re-reading them eight times -- sixteen VRAM reads where two do.

The last line is the one worth remembering. MSVC's RelWithDebInfo ships
`/Ob1`, which inlines only what is marked `inline`; the renderer is a few
dozen small static helpers called once per canvas pixel, and at 684 x 224
that is 153k calls a frame left as calls. One flag in `CMakeLists.txt` beat
every hand optimisation above it put together.

#### Rendering the water once and copying it: measured, and a loss

The water is a short loop of a few tiles, so render it once and duplicate
it. Built -- a table keyed on both layers' tile words, the row within each
tile, which layers are on and the side of the colour window, holding the
eight finished colours, with a single-entry position gate in front of it so
a tile is looked up once rather than eight times.

**10.1 ms/frame on the battlefield against 8.9 without it.** Tried at 1024 entries and at 128, cleared by walking the
table and by a generation counter; the position gate was worth 0.65 of
those ms and still did not get back to even.

The saving had already been taken. `tile_row4` decodes a tile row once for
its eight pixels, the word cache hands it back on a compare, and `composite`
is memoised for the frame -- so a repeated tile already costs a handful of
compares and a table read per pixel. What the run added on top, its own key
and hash and an entry too big for L1, cost more than the composing it
skipped. Splitting `terrain_pixel` to build it cost a further 1 ms on its
own (0.5 ms), through the array out-parameters, and was put
back.

The note is in the source at `margin_pixel`, because the next person will
have the same idea.

#### Then the passes around the rows, at 600 frames

| | ms/frame |
|---|---|
| after the table above | 9.2 |
| the island rebuilt only when it changes | 8.6 |
| the HUD blend's column pass through a contiguous buffer | 8.6 |
| its growth driven by a list of the ink | **8.3** |

The last two are both the same lesson as `tile_row4`: the work was not the
arithmetic, it was how the memory was walked. The blend's column pass read
each pixel of a column three to five times with the canvas's pitch between
them -- a cache miss apiece -- and copying the column into a contiguous
buffer first made it one strided pass instead of five. Its growth step then
swept all 153k pixels of the canvas to find the 15k the HUD actually drew;
`collect_ink` lists those once, in row-major order so the forward sweep can
read it forwards and the backward one backwards.

What is left of the per-pixel path does not yield to this kind of
micro-optimisation: it is spread thin across the cache compares, the pick
loops and the branch chain in the callers. The remaining lever is not
redrawing the margins at all while nothing out there has moved -- which
costs the water its animation unless the VRAM is watched too.

#### What still runs interpreted

**0 LLE variants** on every tier: `exit_mx_variant` states the exits the
analyzer cannot prove (`$00:8665` at M1X0 returns M1X0, by induction through
`$80E6`, `tools/dis65816_mx.py --verify-variant`), the unit-limit immediate is
read live (`live_operand`, patches/0006), and the sprite hook is an
`entry_hook` on the compiled body. What the interpreter still runs -- from the
runtime's own capture, `SNESRECOMP_TIER2_CAPTURE=1
SNESRECOMP_TIER2_MANIFEST=<file>`, every fallback with its site, target, width
and reason and every interpreted instruction by address -- is not a missing
compiled body:

- `Input_MirrorRawJoypad`'s wait for the auto-joypad read (`$4212` bit 0),
  about 75 instructions a frame -- a hardware poll the emitter hands to the
  interpreter on purpose so the scheduler can advance time;
- the NMI handler's own, 26, which the host starts through the interpreter
  (`interp_bridge_run_interrupt`; its calls run compiled);
- the main loop from where the scheduler resumes it to its first call, 14;
- on the ending, about 750 a frame of scene loads -- `DecompressToVram`,
  `Decompress_ToRam`, `Vram_CopyLarge`, `Vram_ClearRegion` -- entered
  compiled, interrupted by the NMI inside their loops (`$00:D843`,
  `$00:DA51`, `$00:DAA1`) and finished by the interpreter.

**The vblank wait is replayed, not interpreted** (patches/0007). The main
loop's `LDA $01 / BNE` at `$00:80DB` waits for the NMI; interpreted to the
deadline it cost 6000 to 10000 instructions a frame, each paying the bridge's
quiescent detector -- a 64-entry ring compare -- which never fired, because the
bridge counts every read below `$2000` as live. The host declares the poll
idle (`interp_bridge_set_idle_poll`, found by its bytes: `$00:80DB`, Enhanced
`$00:80ED`), and the bridge replays the wait: the loop's two steps recur at
their measured costs (24 and 22 master clocks), charged in order with the DRAM
refresh and the APU's time, until the deadline check would stop it, and it
leaves at that step. Leaving the wait early and carrying the clock to vblank
in the host is not equivalent: the next frame starts a few clocks off, and at
684 an attack scene took one lag frame fewer at frame 832. `MM_AOT_SPIN=1`
puts the interpreted spin back.

| per frame, save state 1, 600 frames | spinning | replayed |
|---|---|---|
| interpreted instructions | 9872 | **187** |
| ms, headless | 2.89 | **0.66** |
| ms, canvas at 342 | 5.74 | **3.45** |
| ms, canvas at 684 | 6.51 | **4.29** |

(Best of three, same executable.) Over 600 frames of save states 0, 1 and 2,
every frame's WRAM hash, resume PC and stack pointer are the spin's, and so
are the final master clock, to the clock, and the SPC's PC and port clock;
boot hash `C9BB005D`.

#### Ultra-wide: the loop's pacing first, then the canvas

Seen in play: ultra-widescreen makes the game slow. Measured in the real
loop rather than headless -- `MM_AOT_PLAYSTAT=<seconds>` prints the
once-a-second numbers the window title shows and quits, with
`MM_AOT_LOAD_STATE` honoured in play -- the frame itself was not the
problem: 8.4 ms at 684, 11.8 at 1024. The game still ran at 54-57 fps at 684
and 50 at 1024, and the audio device starved 20-25 times a second.

The play loop waits the audio backlog down to a target before it starts the
next frame. The target was two device buffers, 2048 bytes, and a frame
queues 533 samples, 2132 bytes, so the backlog stood above the target after
*every* frame and every frame waited for the device's next pull -- which
comes every ~10 ms in 1024 or 2048 bytes (`MM_AOT_PULLINFO=1`). While a
frame's work fitted in those 10 ms that cost nothing; past it the loop
locked to every second pull, 20 ms a frame, 50 fps. The target is one frame
of sound plus two buffers: 59 fps at 342, 684 and 1024, no starving. The
price is latency, about 40 ms of average delay becoming 59; a smaller ring
target does not bring it down and loses samples.

That left the canvas itself at the widest settings. Two tools for it:
`MM_AR_PROFILE=1` times the canvas phase by phase (rows, join+fog, freeze,
fade, map blur, HUD blend, build pace) and prints the per-frame average at
exit; `MM_AOT_SAMPLE=1` (`src/mm_sampler.c`, Windows) samples the main
thread's program counter every 250 us and resolves the heaviest functions
*and source lines* through the PDB (`MM_AOT_SAMPLE_TOP=n`). Source lines
survive `/Ob2` inlining where function names do not, so a pass's share is
the sum of its line range. `MM_AOT_FRAMETIME=1` gives the slow tail and the
slowest frames with their mode, which is what a player feels.

Every step below was verified byte for byte: 789 frames over nine scenes
(scrolling battlefield, landing, robot, attack plan, an attack run, the ICBM,
a communication, a cold boot) on three canvases (684 SOFT, 1366 STRONG,
300 x 420), against the renderer before the first step.

- **The HUD blend only where the HUD is.** Everything it changes is ink or
  beside ink, everything it decides from is at most two pixels from ink, but
  its passes walked the whole canvas -- 2.3 ms a frame on the attack
  screens, which have no HUD at all. The canvas is now cut into 8 x 8 blocks;
  the passes keep to the blocks with ink and the ring around them. The dither
  runs are the one thing that is not local -- a pixel is lattice by the whole
  alternation it sits in -- but a run counts from six places, so a segment
  reaching twelve pixels past the core decides every core pixel exactly as
  the whole line would. No ink, no work.
- **Its rounds from the front.** A pixel filled in an earlier round has
  already offered its colour to all eight neighbours, which took it or are
  ink of another colour and refuse it for good. Only the newest can reach
  anything, so each round starts from the last one's ink, kept in row order
  (a pixel two of them can reach takes the first one's colour). Before, four
  rounds and a clean-up sweep each walked the whole box.
- **Smaller ones in the same pass:** a block's columns are copied together
  for the column runs, the growth follows the row along the ink list instead
  of dividing it out of every entry, and the ink is found eight mask bytes at
  a time.
- **The map blur's mean from a table**, and its vertical pass carried a row
  at a time with a running sum per column instead of walking columns. Three
  divisions by a number known only at run time, per pixel and pass, were
  most of what it cost, and the ICBM's moving camera remakes it every frame.
- **The fog's horizontal step once per pair of cell rows.** The bilinear
  read's top and bottom values depend only on the column and the pair of
  cells, which serves sixteen canvas rows. Same expressions on the same
  floats, so the same pixels (no `/arch`, so no FMA contraction either).
- **Sprites per row**: `sprite_at` walked the whole recorded list for every
  canvas pixel; a row's candidates are now picked once, in list order.
- **The colour window at columns 0 and 255** -- where every margin pixel's x
  is clamped to -- taken once a line instead of once a pixel, and `getenv`
  for two debug switches once instead of once a row.

Headless, 600 frames, best of three, ms/frame:

| | 684 before | 684 now | 1366 before | 1366 now |
|---|---|---|---|---|
| battlefield, save state 1 | 9.09 | 7.09 | 15.63 | 11.84 |
| landing, save state 6 | 9.02 | 7.44 | 14.11 | 11.18 |
| the robot, save state 2 | 8.74 | 6.78 | 14.19 | 10.71 |

The ICBM, the one screen that went over budget, over 1300 frames:

| | max | p99 | frames over 16.6 ms |
|---|---|---|---|
| 796 before | 17.9 | 16.7 | 14 |
| 796 now | 12.5 | 11.9 | 0 |
| 1366 before | 26.7 | 24.9 | 305 |
| 1366 now | 17.9 | 15.5 | 1 |

By phase at 1366 (`MM_AR_PROFILE`): on the battlefield the rows went from
9.0 to 7.6 ms and the HUD blend from 3.5 to 1.9; on the landing the blend
from 2.3 to 0.03 and the map blur from 0.57 to 0.32; on the ICBM the fog
from 1.5 to 0.7 and the map blur from 1.2 to 0.5.

What is left is the rows -- 3.4 ms at 684, 7.6 at 1366, the per-pixel
margin path spread across `terrain_pixel`, `composite`, `MmTerrainWord`
and the frame's own tests as described above -- and, in the HUD blend, the
search through a letter's stroke: some 26k pixels a frame visited, 240k
probes, a few hundred hits. The lever for the rows is no longer a single
pass but running a row's columns on several threads, which needs the
renderer's per-frame caches made per-thread -- which is the next section.

#### On several threads

A row comes from the PPU one line at a time, with the emulated CPU running
the next line in between, so a row cannot wait for the end of the frame:
its own columns are what can be shared out. `src/mm_pool.c` is a small pool
for that -- four threads by default, the caller among them
(`MM_AR_THREADS=n`, 1 for none; `MM_AR_SPIN_US` for how long a worker spins
before it sleeps; `MM_AR_POOLSTAT=1` reports who ran what and how long a
piece took). `render_row_layers` hands each path's column loop to it
(`run_cols`, the `cols_*` functions) and keeps for itself everything a row
does across its columns.

**What had to become the thread's own.** Everything the per-pixel path
remembers from one pixel to the next: the word, BG3 and colour-math caches,
the island being read, what the last word was built from, the sprite
candidates -- eight variables, made thread-local (`MM_TLS`). The word and BG3
caches are emptied for every piece; they read WRAM and VRAM, which the CPU
may write between lines, and within a row they only served neighbours, so a
cold piece computes exactly what one thread walking the row would have. The
colour cache lives for the frame, and is emptied for every thread whenever a
line's colour state (CGRAM, the colour math, the brightness) differs from
the one it was filled under -- which in this game never happens mid-frame:
counted over a cold boot, the battlefield, the landing, the robot, an attack,
the ICBM and a communication, every change fell on line 0.

**What stays on the row's thread.** The model samples (counted into the
frame's totals, so the pieces only mark the column and the row's thread
takes them afterwards in column order), the beyond marks, the walk into the
view's own void, the HP and site bars.

**Why the output is the same.** Every frame of the 789 is byte-identical to
the renderer before any of this, at one, three, four and six threads --
different pieces, different owners, and one being the pool switched off.

What it took, each measured:

- **Pieces of at least 64 columns.** At 32 a piece took twice as long in
  company as alone: the byte-wide marks (`beyond`, `hud_row`) put two pieces
  on one cache line, and handing a piece out costs a fixed amount.
- **The sprite candidates picked once per row**, by the row's thread, and
  read by all. Each thread picking its own walked the whole list per row per
  thread.
- **The same columns for the same thread, row after row.** Each thread owns
  a stretch and takes its own pieces first, then the others' from their far
  end. A row reads the tiles the row above read; first-come pieces scattered
  them over the threads' caches. At 684 the columns went from 1.70 to 1.44 ms.
- **The walk into the view's void split in two.** It filled as it went, so it
  could not be shared, and on an attack screen -- most of the window void --
  it was a reconstruction per pixel for half the view, every row, on one
  thread: with four threads the landing came out *slower* than with one.
  Where each walk stops depends only on the game's picture, so the stops are
  found first and the pixels between them filled on the threads.
- **Four threads, spinning 50 us**, measured with the machine in two moods.
  Quiet, more threads keep paying -- six is best, four within a few
  percent. Under load from elsewhere the emulation between the rows, which
  runs on the caller alone, suffers from every worker spinning beside it:
  at 684 two or three threads were best and four a little behind, at 1366
  three and four even. Four gives up little in the second mood and most of
  the first. Not spinning at all is far worse -- a wake-up for every row
  made the landing 12.3 ms a frame against 8.7 on one thread.

The passes at the end of the frame that each row or column does on its own
went the same way: the fog's fill (rows), the map blur (rows, then bands of
columns, then the write-back), and in the HUD blend the runs along rows, the
runs down columns and the blend itself (rows; what it blended is then taken
in row order for the rounds, as the loop took it). What depends on order
stays on one thread: the blend's growth, its rounds and the search through a
stroke, and the fog's colour field, whose float sums would change with the
order they were added in.

**Measuring this on this machine**: its speed drifted by 20 to 40 % within a
session -- the unchanged reference build went from 9.1 to 10.7 ms a frame on
the battlefield at 684 between two runs an hour apart, and later back to
8.3. Single comparisons
taken at different times are worthless; every number below comes from one
run that takes each configuration once per round, best of three rounds.

Whole frames, emulation included (600 frames; the ICBM 1300), ms/frame.
"Before" is the play build from before any of the work in these two
sections; "one thread" is everything here with the pool switched off:

| | 684 before | one thread | four | 1366 before | one thread | four |
|---|---|---|---|---|---|---|
| battlefield, save state 1 | 8.61 | 7.01 | **4.67** | 14.77 | 11.68 | **6.44** |
| landing, save state 6 | 8.50 | 7.39 | **5.50** | 13.31 | 11.34 | **6.96** |
| the ICBM | 8.41 | 6.79 | **4.99** | 13.45 | 10.76 | **6.42** |

At 1366 a frame now costs less than one at 684 did before.

### The map blur, on the attack screens

On the attack screens the canvas loads the whole map, draws it, and blurs
what is outside the window the game itself draws -- and runs that blur at
fewer frames, so the water animating under it does not shimmer.

**The whole map, because an attack does not build it.** `MM_AR_ISOINFO=1`
prints the isometric buffer's occupancy as a coarse picture of it. The
battlefield holds 2064 cells of the island; save state 7, an attack on the
same island, holds 1813, and the 251 missing ones are a band straight through
the middle of it:

    [iso]  40 .....................-###############-..........      battlefield
    [iso]  40 .....................-#-----#########-...........     attacking

The game fills only as far as its own 256-pixel window needs. So the canvas
keeps the whole island in `iso_full`, built every frame from the terrain map
([below](#the-map-complete-during-a-fight)).

`s_iso` points the terrain lookup -- the shapes' rows under the native
renderer, `MmTerrainWord` under the PPU -- at that memory for the one call
`margin_pixel` makes and puts it back afterwards. **The memory must not reach the view**: the
model check compares the reconstruction against the game's own picture there,
and terrain the game is not drawing would read as the model having come apart
-- which freezes the canvas.

**The blur** is separable, radius 4, over the whole canvas, written back only
outside the view. Sampling across the view's edge is what keeps the two from
showing a seam; never writing inside it is what keeps the game's own picture
untouched.

**At fewer frames**: held for 8 of them, and remade at once when the camera
moves, because then everything out there has shifted anyway -- and when the
master brightness changes. The blur is taken from the canvas as drawn, so a
held one holds its brightness too: through a fade the margins otherwise lag
the picture by up to seven frames and catch up in steps of eight, and on a
cut to forced blank the held blur stands on in the black. Measured on the
robot's START? YES, the margins now follow the view frame for frame. Water, explosions
and the marines walking through the margin are redrawn seven times a second
instead of sixty. It costs nothing measurable -- 300 frames of save state 7 in
5.973 s against 5.967 s with `MM_AR_MAPBLUR=0`.

#### One treatment, chosen in the F10 menu

Two blurs at once -- the fog's own smoothness beside a lightly blurred
island -- meet at a hard vertical edge. So there is one treatment for the
attack screens' margins, and the F10 menu's **ATTACK VIEW** row picks it:

| | |
|---|---|
| `BLACK` | nothing beyond the game's window |
| `STRONG BLUR` | the map, radius 14 |
| `SOFT BLUR` | the map, radius 4 -- the default |
| `CLEAR` | the map as it is |

It is saved with the other display settings (`Outside=` in the config) and
`MM_AR_OUTSIDE=0..3` picks it for one headless run.

**The fog near the view is part of it.** It is a blur too, and it was being
left to look however it looked while the rest of the margin followed the
setting. `CLEAR` means no fog out there either: what the model drew is what
is shown, and where it drew nothing the picture stays as empty as the game
leaves it. `BLACK` blacks the margin out anyway, and the two blurs keep it
and blur it with everything else. The view's own empty pixels are not this
row's business and keep their fill -- that is the case where the camera sits
against the top of the world and the view itself is empty.

#### The map, complete during a fight

The data is there. `RAM_MAP.md` has it: `IsoBuffer_BuildFromMap` ($02:8882)
walks the 32 x 64 terrain at `$7E:7000`, a word per cell, and
`IsoBuffer_PlotCell` ($02:88CD) places each one. The routine, in eight-bit A
and X:

    $61 |= $80 if ((col ^ row) & 1)      the checkerboard a diamond needs
    $62  = (col - row) ^ $80             the buffer column
    $63  = (col + row - $60) & $7F       the buffer row
    $7F:8000[$63 << 8 | $62] = $61

So the cell word's high byte is the shape id, its low byte the cell's
height, and bit 7 of what is stored is the parity -- which is the layer this
renderer reads back. `iso_build` does the same in C, every frame, and lets
whatever the game's own buffer holds win on top: the island takes damage
during an attack and the rubble is in the buffer, not in the terrain map.

It is checked against the game's own work by `MM_AR_ISOINFO=1`:

| | the game has | agree | filled in |
|---|---|---|---|
| battlefield (state 1) | 2064 | 2048 | 0 |
| attack (states 7, 8) | 1813 | 1797 | **251** |

The battlefield builds the whole island, so there is nothing to fill in there. An attack clears the part it
is not fighting over -- those 251 cells -- and that is what the margins had black. It clears it from its own
window too, so the fill runs inside the view as well -- but **only as far as the backdrop reaches in from
the view's two edges**, which is the walk `mark_view_void` does. Testing each pixel for the backdrop colour
on its own made every black pixel in the game's picture transparent: the shadow under a building, the
outline of a letter, the dark side of a marine. A black pixel *inside* what the game drew is the game's own.
Not while the screen is fading or blanked: the game draws the picture black on its way out, and filling that
would hold the island on the glass through the fade.

`BLACK` is the setting that says no to the filling: what the game's buffer
holds is what is drawn, the island outside the fight stays black, and the
widescreen stays on. It adds nothing and takes nothing away: the fight's own
ground stays.

**Except on our own island.** An attack on us always shows the whole map,
whatever the row says. The mode byte does not say which attack this is --
save states 4 and 7 are both `$0B`, one with the island complete in the
buffer and one with 251 cells cleared out of it. The terrain map does: the
battlefield is the player's own island by definition, so `map_sum` of it is
remembered there (on `$07` and `$06` only -- the attack-planning map is
`r->battle` too and shows the *enemy's* island, which would poison the
answer for every attack after it), and an attack showing that same map is an
attack on us.

It can only be exercised in play: a save state starts mid-attack with no
battlefield frame behind it, so `own_map` is unset and the test answers
"not ours" every time.

**The word cache has to carry the id source.** The margins are drawn from
the island the canvas remembers and the view from the game's live buffer,
and the two interleave along a row: a cell decoded from the live buffer --
empty, because an attack has not built it -- was handed straight back for
the margin, so the memory did nothing at all where it was most needed. That
was black tiles where the memory had the map. The terrain oracle is
100.0000% with the key fixed.

`MM_AR_ISOSAVE` and `MM_AR_ISOLOAD` write and read the built island, which
is how the mapping above was checked end to end before it was believed.

**The battlefield is not this row's business.** Its margins are the
widescreen itself -- that is where the game is played in it -- and they stay
exactly as they are drawn. Save state 1 renders byte for byte as without the
pass.

**The blur takes what the game has not shown.** Not the frame, and not the
fight's own ground: scrolling a piece of the fight out of the window does not
make it map. But the game's buffer is more than it shows -- a ring of about
512 pixels around its 256-pixel window -- and left sharp, the rest of that
ring came out as patches of map without the blur. So a margin pixel stays
sharp only where both hold:

* a live cell put it there: the terrain lookup (`MmIsoRowCells` or
  `MmTerrainWord`) reports whether the tile came only from cells the canvas
  filled in, a tile counting as the game's where a live cell's shape writes a
  word into it (the word cache carries the answer);
* its tile has been inside the game's window on this screen: `tile_seen`, a
  bit per world tile, set every frame for the 256 x 224 view and cleared
  between screens -- anything but an attack screen, or a black frame.

Kept by tile, not by cell: a cell only a corner of which the window showed
would stand sharp in the margin with the rest of its diamond, so the line
follows the windows the game has shown. On save state 7 at 684 the margin
pixels the blur leaves unchanged fall from 66301 to 2886 of 95872, the rest
flat colour a blur cannot change. The line that decides is one test,
`m != kHudFilled`; the battlefield and every other screen render byte for
byte as before.

**What that reaches, wherever it is.** An attack
clears the island out of its own window as well, so the ground that fills
that black is inside the view -- and the player asked to be able to hide it
again. Those pixels are marked `kHudFilled` as they are drawn, and the pass
takes them along with the margins; without that the filled ground above and
below what the game renders stayed sharp while the margins blurred. The
game's own picture is still never touched.

**Not the frame.** The HUD is drawn at the canvas's size out there -- the
bands, the edge strip, the corner and the TIMER -- and it is furniture, not
distance, so the pass skips every pixel the row gave to the HUD. Blurring it
took the TIMER away with it. The mask is kept now whatever the HUD blend is
set to, because this pass reads it too.

**The void inside the original view is filled too**, as far as it reaches in
from its edges: the sky above the island and the ground below it are the same
nothing as the space beyond them. Whatever the game leaves at the backdrop is
fog, however much of it there is: a threshold on how empty the view may be
would leave the canvas black wherever the camera runs off the map, which is
where there is least to look at. `MM_AR_VOIDINFO=1` prints how empty the
view is and whether the frame is holding its margins.

**Near the map's corner it is most of the picture.** On an attack screen there
the game draws almost nothing -- 17221 pixels of 57344 on one such frame -- so
the fill is most of the picture, and the view looks smaller near the edges
with the blur covering more than it should.

The measurement says the fill is not taking anything: of those 17221 drawn
pixels, **0 differ** between the canvas and the game's own view. It only ever
replaces backdrop. So this is a choice between two true pictures, and
`MM_AR_VIEW_VOID=0` is the other one -- the view's own void left black as the
game drew it, only the margins filled. That reads as a black rectangle in the
middle of a blue canvas, which is why it is not the default; but on a screen
this empty it may be the lesser evil, and `F6` (or `Blur=0`) is the third
answer, with nothing filled anywhere.

**When there is no colour left to build a field from** -- the camera off the
map altogether, nothing drawn anywhere on the canvas -- the field the last
frames built stands, dimmed with the master brightness like everything else.
Only a change of screen clears it. Without that the canvas went black out
there even with the fill on, since a field of no samples is a field of
nothing. The first frame after loading a save state into such a place is
still black: there is no history to stand on yet.

What fills it is the canvas itself: every pixel that is neither backdrop nor
HUD is averaged into cells of sixteen canvas pixels, the empty cells take
their colour from their settled neighbours in a forward and a backward sweep
until the field is closed, three box blurs soften it, and each pixel beyond
the map reads it back bilinearly. Ocean fades outward into out-of-focus water,
land into a green haze, and the far island is gone. On a frame with nothing
drawn at all -- a fade to black -- there is no colour to spread and the canvas
stays black.

The cells are coarse on purpose, and **what is already beyond the map counts
as colour too**, both from play. Finer cells left shapes in the fog that slid
about while the camera scrolled; and with only the kept pixels as sources
there was nothing to build a field from when the camera sits against the top
of the world, where the game's own view is empty and the reconstruction has
one strip of water left -- the whole canvas went black there instead of
becoming that water, out of focus.

**The field is held from frame to frame** and creeps towards each new one by a
fortieth *while the camera is still*, so the water's own animation, the
explosions and everything else moving on the island no longer flicker through
the fog. A new screen starts it afresh, or the last screen's colours bleed
into the first frames of the next.

Two things are not creeped through. The master brightness is applied to the
held field at once, because a fade is not a change of content and creeping
through one left a bright blue sky hanging in a screen that had already gone
dark. And a moving camera takes a third of the way each frame instead of a
fortieth: the world under the fog is moving with it, and creeping through a
scroll left the colours of where the camera had been -- water hanging over
land.

**What the game draws over the map -- BG3 and every sprite -- is neither
colour for the field nor something to fill**, and it does not stop the void at
its edges either. All three matter, each found by looking at what came out:

* The white seconds counter above the island, averaged in, bleached a hole
  around itself, and on the battlefield the HUD group moved to the canvas edge
  would have been painted over.
* The targeting reticle crosses the fog constantly: it dragged an orange cloud
  along with it, and left a black bar behind it where the void stopped dead at
  its edge.
* The sprite test is the PPU's own line buffer (`objBuffer`) -- what this
  frame drew -- not the recorded lists, which are shown a frame later.

### When the model no longer describes the picture

The game rebuilds the isometric buffer for the screen it is fading to while
the old one is still on the glass. Re-reading the model then swaps the margins
to the next screen's map behind a picture that is still the last one's -- the
fog dissolves too early -- and it starts a frame before `$80` turns over, so
no mode test catches it. Worse, the rewrite can land entirely outside the
view, where the picture has nothing to disagree with.

Three signals decide it, and all three are needed:

* **The isometric buffer is summed every frame** (every sixteenth byte of the
  32 KB). Any change means the game is rewriting the world, which is the
  earliest sign there is, and the only one when the rewrite lands off-view.
* **The mode**: while `$80` is one of the fades, nothing is rebuilt.
* **The picture**: a few hundred points of the view are reconstructed and
  compared with what the PPU drew there, the same test the oracle uses. It
  says when the picture has caught up with the buffer again.

Between the first change and all three agreeing, the canvas is not rebuilt:
the margins, **and the fog inside the view**, are the last photograph of it at
the current master brightness,
which is the same fade the PPU is applying to the view, so the two go out
together to the frame. The view's own void is part of the photograph, or the
black bands come back for the length of every fade. Building a base changes the buffer too and holds the
margins for four frames; at 60 Hz that is not visible, and they are four
frames stale at worst.

`F6` switches the fog off, and `Blur=0` in `mm-video.ini` keeps it off. It costs
nothing measurable: 600 frames of save state 5 at 768 pixels wide run in 4.2 s
with it and 4.3 s without.

### Cost

The emulation is the smaller part of a frame and the canvas the rest, near
enough linear in its width; the figures that hold now are in
[the frame time](#where-the-battlefields-frame-time-goes). One tilemap word
covers eight pixels, so a per-layer cache of the last word saves seven of
every eight model lookups, and the emulation is untouched: the hybrid host's
WRAM hash over 2000 frames is identical with and without the canvas.

**One measurement trap.** `MM_AOT_NO_DEADLINE=1` makes a headless run **145
times slower** -- 439 ms a frame against 3 -- because without the deadline
`interp_bridge_run_until_quiescent` runs to its step cap instead of stopping
at vblank. It is a debugging switch, not a neutral one, and a timing taken
with it says nothing about the game.

### The HUD's dither, blended

The panels' edges, and the bands that frame the battlefield, are a chequerboard
of the panel colour and whatever lies behind them -- a 50% dither, which a
CRT's phosphors and a composite signal blend into half transparency and a
sharp canvas shows as a chequerboard. `HUD BLEND` in the F10 menu
(`SmoothHud=1` in mm-video.ini) averages it: in a chequerboard the pixel
beside an inked one already holds the background as the PPU drew it,
brightness and colour math included, so a dithered pixel becomes the mean of
itself and its neighbour -- `000073` against `428c10` comes out a flat
`214641`. Which pixels count as dither is in
[The HUD's half-transparency](#the-huds-half-transparency). It applies to the
moved HUD group as well, where the background is the terrain the renderer
would have drawn there.

#### The pixels beside a letter

A lattice pixel hard against a glyph has only one free side. Blending it
against that side gives it a mix of its own -- a **soft rim** a pixel wide
around every letter -- so the first pass blends a lattice pixel only when both
its sides are the picture. Left at that, the **raw chequerboard** stays beside
the letters: on a label crop, 870 pixels of blended field and 152 of untouched
blue and green, every one of the 152 against a glyph or the panel's border.

Neither mix is the answer, because the field around them already holds it --
the mean of the panel colour and what is behind it. So a second pass hands it
to them rather than computing a second, slightly different one. A pixel takes
a neighbour's blended value when:

* the neighbour is panel and was blended in the first pass, and
* if this pixel is panel too, it **started from the same colour** the
  neighbour's blend started from (`src[j] == src[i]`).

That last test is what keeps the panel's own artwork sharp -- the bars in WAR
FUNDS and TIMER, the MAP frame, the build menu's icons. It never fires there,
because artwork has no blended neighbour to copy from: every side of it is
HUD. Measured on save state 0, the whole left-hand column moves 32 pixels and
looks identical.

A picture-phase pixel is not asked for that, since its own colour is the
picture.

**Neither is asked to have been detected as lattice**, because the detector
cannot see all of the field: the hole in a C, an O, a P, an A is a pixel or two with ink all round
it, so no alternation reaches it and no field ever claims it -- yet it is the
field: **C O H U P A S**, the letters with a hole in them.

What qualifies a pixel instead is *reaching* a blended panel pixel, and only
a dither field produces one of those. A solid panel has none anywhere in it,
nothing in it being lattice, so the digits in PRICE and the icons on the menu
column keep the flat colour they are drawn on -- measured, that whole column
moves 116 pixels of 15680 and is indistinguishable at four times zoom.

Reaching one takes two shapes, because the two cases are different:

* **Beside a letter**, the field is a neighbour. Eight neighbours, four
  rounds so the colour can be carried a step at a time, stopping early when a
  round changes nothing.
* **Inside a letter**, every neighbour *is* the letter and the field is on
  the far side of a stroke. So the search goes through it: along an axis
  whose two immediate neighbours are both ink, outward up to eight pixels a
  side, nearer side first. A stroke of this font is one to three pixels wide.

That both-neighbours-ink test is what keeps the second search inside the box.
Terrain outside a label has the border on one side and more terrain on the
other, so no axis qualifies and nothing reaches across; without it every box
would wear a halo of its own field colour.

**What it costs.** Gathered -- every pixel asking which of its eight
neighbours was blended, four rounds over -- it would cost **4.3 ms a frame**
at 684 x 224. It is scattered instead: the first pass records what it blended, and the rounds run outward
from those few thousand pixels rather than inward from all 153600. **1.8 ms**,
for a result the measurements below show is identical.

**Measured**, with `MM_AR_NO_GLYPH_EDGE=1` rendering the same frame without
the pass:

| label | raw chequer inside the box |
|---|---|
| `I.C.B.M`, save state 0, over bright grass | 69 -> **13** |
| `UNIT DATA`, save state 4 | 59 -> **11** |

The letters themselves are untouched in both.

### Building sites carry a progress bar

A structure under construction shows how far along it is. The record says
so — `+$08` is the construction stage, `$10` means finished
(docs/RAM_MAP.md) — and watching two sites forward from a save state says
what the stages are worth: they step 1, 2, 3 and then straight to 16 as the
building completes and its hit points double.

`+$08` is the stage being *worked on*, not one that is finished. A site is
placed reading 1, and the projection buffer confirms it: a record at stage 2
has the stage-1 tile drawn on it and one at stage 1 the stage-0 tile. So
there are three waits and a fresh site has none of them behind it.

The bar is the real time rather than those three steps: the actual seconds
left. `+$0A` is a deadline against a clock, and the routines name it:
`Build_SetDeadline` (`$03:8499`) writes `build time + $7E:1D99`, or `$1D9D`
when the record's y is `$20` or more — one clock per island — and the check
at `$03:8483` is that subtraction back again. The clocks tick once a frame,
measured over 870 frames.

How long a wait lasts is in the ROM: `$02:FCA4` holds a build time per type,
and the tick rearms with it times `$0C`, `$10` and `$20` for the three
stages, so a whole building is that time times `$3C`. A type `$3A` site, table
entry 25, had waits of 411 and 787 ticks where the table says 400 and 800.
The bar therefore fills with elapsed over total: measured from the save
state, 0%, 9%, 19%, 28%, 38%, 47% at 150-frame intervals, which is 25 seconds
for that building end to end.

Where the bar goes: a record carries its map cell and the projection buffer
the drawn world, and the step between them is

    buffer_x = x - y + 128       buffer_y = x + y - 1

which is the isometric form: `x - y` across, `x + y` down. It is fitted to
all 51 of a save state's records at once -- two points that share a row leave
the y direction unconstrained -- with the map one-to-one and both sites on the
two stage tiles standing in the buffer: 46 of 51 records land on a drawn
entry, and moving either constant by one drops the terrain agreement from 60%
to 40%. Two independent checks confirm it:
drawing a cross at every record's computed position puts one on every visible
building, and the cursor — which is still sitting on the site it just placed —
comes out at the cell the record names. From there
`MmTerrainWord`'s own indexing gives the rest: entry (bx, by) covers tilemap
columns `6*bx-6` and rows `3*by-6`, which at eight pixels a tile is
`48*bx-48` and `24*by-48` in world pixels, minus the camera. The check that
settles it is the cursor: its cell comes out at screen x 108, and 108 plus
half a cell's 96 pixels is 156 — the centring offset `$9C` that
`Camera_StepTowardCursorX` works to.

The screen's own HUD wins. BG3 inside the original view is not enough to say
where it is -- some panels' background is not BG3, and this renderer moves a
HUD group out to the canvas edge -- so each row keeps a mask of the pixels it
gave to the HUD, filled as the row is drawn, and the bar skips those. It
still follows the canvas, so a site out in the margin carries its bar with
it.

Bars are drawn on the battlefield and while deploying, and nowhere else. The
attack animations run over the same terrain and the same records, but a
progress bar over a missile strike is noise.

### The F10 menu

F10 opens the cheats, and the display settings with them. Up and down
move, Enter toggles or fires, F10 or Escape closes, and while it is open
the keyboard does not reach the pad.

| row | what it writes |
|---|---|
| MAX WAR FUNDS | `$7E:1DA0` = 10000, the game's own cap |
| MAX ENERGY | `$7E:1DA2` = 10000 |
| NO ENEMY ATTACK | `$1DA8`, `$1DAA` and the AI's build budget at `$0F00` to zero |
| MORE UNITS | see below — not a WRAM write, the one that is not |
| WIN THIS STAGE | what a real victory does: the records cleared, mode `$10` and the victory scene ([OPEN_BUGS.md](OPEN_BUGS.md)) |
| RESTART GAME | resets the console (`RtlReset`, patches/0004) |
| ASPECT | the same cycle as F7, saved to mm-video.ini |
| HUD BLEND | the panels' 50% dither blended instead of chequered |
| ATTACK VIEW | the attack screens' margins: BLACK, STRONG BLUR, SOFT BLUR or CLEAR |
| FULLSCREEN | the same as F11 |

Everything a cheat does is a write into WRAM, and that is not a style
choice: the AOT tier has the ROM's immediates compiled into it, so patching
the image the host loaded would change only what the interpreter sees. Cheats
that need a different constant cannot be done this way at all -- except where
the cfg asks the emitter to read that constant live, which is one place, the
unit limit below.

`MM_AOT_CHEATS=funds,energy,noattack,nolimit,win,restart,menu` turns the same switches on
headlessly, which is how they were tested: the resources pin at 10000 and the
enemy's sit at zero from the first frame. `MM_AOT_POKE=124A:003C` writes WRAM
once on the first frame, for probing a variable before building anything on
it.

**The build limit is the exception to the WRAM rule.** Placing a structure
counts what the island already carries and refuses at 64. Two save states
settled that: the one taken with LIMIT OF UNITS on screen held 64 player
records, the one just before it held 49, and no WRAM word anywhere holds
either number — the count is made on the spot, so there is nothing to poke.
The code is at `$00:C236`:

```asm
JSL $02:E785      ; list this island's records, count in Y
TYA               ; ... plus eight in one case
CMP #$0040        ; 64
BCS refuse
```

That immediate is the whole limit, and the cheat is that one byte in the
loaded image: `$40` normally, `$50` with the cheat on. The host finds the
byte by the count-and-compare around it, which is identical in the original
(`$00:C237`) and the Enhanced hack (`$00:C78F`).

The compiled code has the `#$40` built in, so `recomp/bank00.cfg` declares
`live_operand C236` for `Deploy_PlaceStructure`, and the emitter puts a ROM
read where the constant was,

```c
uint16 _v34 = cpu_read16(cpu, 0x00, (uint16)(0xc237));   /* was: = 0x40 */
```

with the cycle charge of the immediate form, which the opcode still is
(patches/0006). Tested from save state 0, which stands in sub-mode 3 with an
ICBM selected and 10000 funds, pressing A: with the cheat off the ICBM is
placed (funds 9749); with the cheat on and `MM_AOT_LIMIT=1` it is refused
(funds stay 10000); with the cheat at 80 it is placed.

**80 and no further.** The record array holds 256 for both sides and the
count alone breaks nothing -- save states carrying 81 and 93 live records
run, and a doctored one with 123 runs 4000 frames with input; the derail once
seen past 64 was the runtime's nested deadline yields, fixed upstream
([OPEN_BUGS.md](OPEN_BUGS.md)). 80 is the number RedMage77's hack ships -- it
changes exactly this check -- so it is a number the engine is known to be
played at. `MM_AOT_LIMIT=<n>` can lower it, never raise it.

**WIN THIS STAGE** does what a real victory does. The victory test is "the
enemy has no base" -- `Bases_CountPerSide` (`$00:CD4C`) counting the type `$3D`
records with y < `$20` -- and how the cheat reaches it is in
[OPEN_BUGS.md](OPEN_BUGS.md).

### Two players on one screen

The camera is read per row, not once a frame, which is what the hardware
does: the fine position comes from the scroll register and that register can
move within a frame. RedMage77's Enhanced hack does exactly that in its
two-player mode -- one BG plane, BG1/BG2 HOFS at one value for the top half
of the screen and another from line 112 down, so the players see different
parts of it. `MM_AR_ROWINFO=1` prints the registers per line, which is how
that showed itself.

Reading the register is only half of it. `join_scroll` resolves *which* wrap
of the plane a register means from the game's own camera in WRAM, and `$20`/
`$22` is the first player's; the second's is at `$220`/`$222`. So a row picks
the shadow its register agrees with, and may pick the second one only when
that register has actually moved since line 0. No screen in the original game
moves it, so there the first camera stays the only one.

The HUD is laid out only where its layout is known. A split screen has two of
them, one per half, and the single-screen rule -- menu column at the canvas's
left edge, the right group moved to its right edge -- smeared a stripe of BG3
across the top of the canvas and another down its right side. So a split
screen keeps the view exactly as the game drew it, menus and all, and only
the map beside it is continued, which is what the attack animations already
do. Centred, the two menu columns would float in the middle of the picture.

Measured on the hack's versus screen with both halves scrolling: 100.0000% of
51,609,600 pixels. On the original, nothing changed -- boot WRAM hash
`0BE4742B`, and 100.0000% over a 12,000-frame cold boot.

### The HUD on a taller canvas

On a portrait window the HUD takes this shape: the TIMER always bottom right,
the narrow bands at the very bottom staying at the bottom, the right-hand edge
repeated down to the corner's diagonal, and on the left the icons and the map
staying at the top with fog below them and the thin edge carrying on down.

`MM_AR_HUDMAP=1` prints where BG3 actually draws, row by row, and that is
where the constants came from rather than from a screenshot: the lower-right
corner's diagonal starts at row **169** -- `248-251` there, then two pixels
further left each row, which is the `586 - 2y` the horizontal split already
knew -- and the bands run from **217**, so rows 169-223 are one block that
moves together to the canvas's bottom. The block starts where the diagonal
begins, not at 179, where `586 - 2y` first falls inside the frame; starting
there cuts it in half. Row
**119** carries the left column and the right edge and nothing else, so it is
what the stretch between them repeats. The menu column's outer dither is
x 0-7 and its inner border 59-62; the icons between them do not repeat, and
that gap is fog.

**It is on for any canvas taller than the view, 256 across included** -- a
portrait window at Fit is exactly 256 across. At 256 there is no room to move the
right-hand group sideways, so it keeps its own columns and only goes down;
that is the right answer there and the mapping gives it for free, since the
group's canvas x works out to its native x when the canvas is 256 wide.

**Both paths follow the same rules**: the narrow one -- a canvas 256 across --
suppresses exactly what the wide one does.

**What goes down is the corner, the TIMER and the bands -- not the body**, or
the message boxes split in two. Above the bands only the right-hand group is
taken; from 217 the bands run the whole width and go as they are.

**And the frame's right edge carries on straight** where the corner used to
be. The edge comes from row 119, which is
above the diagonal, so it is the straight piece and it reaches the corner in
its new place.

Two halves, and the second is the one that is easy to forget: the block is
drawn at the bottom, **and** suppressed where it was, or there are two TIMERs.
The menu column is not part of the move: its icons and the map stay at the
top.

**The fog reaches above and below it.** `margin_pixel` writes its map-or-void
mark on every margin pixel, and the callers that know better overwrite it
straight after; a test on the pixel's native column would never write it on a
tall, narrow canvas, where every pixel above and below the view has a column
inside the view's.

**The column tapers below the icons**: ending it in a slope rather than in
two parallel edges gives the map back the space it was standing on, and it is
the shape the frame already uses at its lower-right corner. The inner border
slides left at the same two pixels a row that corner's diagonal runs at,
until it meets the outer edge -- which carries on down whatever happens,
since that is the picture's own edge. What lies between them while they are
apart is fog; past them it is map -- and once they have met, only the outer
edge carries on.

The strip -- the outer edge and the wedge the sliding border still pens in --
is **the picture seen through the panel**: the terrain as it is reconstructed,
averaged with `000073`, the frame's own blue -- the colour of the dither at
x 1 and of the band above WAR FUNDS, which is where the blue cast in that
milky area comes from. The panel's fill at x 20 is `000000`, so mixing with
that gives a milky grey and no cast at all.

**And inside the moved block, what lies beyond the frame gets the same
treatment**: the corner's hatching stands on the backdrop in the view and the
band rows are below the playfield altogether, so neither is more map. Drawing
terrain there put the sea behind the TIMER instead of the navy it sits on.

#### The frame at the canvas's size

The plain 4:3 picture is the reference: no colour on the playfield, the slight
blue tone outside it, and a white outline that closes around it as one
element. So the canvas draws the frame at its own size rather than moving
pieces of the view's about.

The geometry is measured off the view, with the white outline as the guide --
long runs of `FFFFFF`, which `MM_AR_HUDMAP` and a scan for them give
directly:

| | |
|---|---|
| left line | x 61 |
| top | y 5 |
| right | x 250, six in from the view's edge |
| bottom | y 218, likewise six |
| lower-right corner | a diagonal from (250, 169) to (153, 218): two pixels a row |
| the blue outside | `000073` dithered over the map, which is why it reads as a tint |

`frame_of` keeps those insets and that corner and stretches only the straight
runs, so a wider canvas moves the right-hand edge and a taller one the bottom.
Below the view the left-hand line tapers in at the same two pixels a row until
it reaches the picture's edge.

`frame_pixel` is the one place that decides what a pixel outside the playfield
is:

* **Inside the view, nothing** -- except where the canvas has taken that piece
  of the frame elsewhere (`native_moved`), which is the right-hand strip and
  the corner on a wider canvas and the bottom bands on a taller one. The view
  already carries its own frame, and drawing a second one over it put a white
  line across the panels.
* **On the outline**, white -- over the view as well, where what stood there
  has moved: the bottom line runs through the corner the TIMER was cut out
  of, and the top line past the edge strip.
* **Inside the outline**, playfield: the picture widened into what the moved
  piece was standing on.
* **Outside it**, `naviblur` over the canvas's own reconstruction -- *except*
  the lower-right corner, which is the one piece of the frame that is artwork
  rather than a tint.

That exception is `frame_corner`, and it is a 1:1 copy from the view at the
same distance from the corner, so the hatching along the diagonal and the
TIMER travel together. Only its ink is taken; between it the canvas mixes its
own picture, so the corner stands on the sea the rest of the canvas has
instead of on a copy of the view's.

#### Why the rest of the frame is not drawn from BG3

Measured off the view, pixel by pixel: the bands above and below are the
terrain under them mixed half with the blue -- `214641` where the grass is
`428C10`, `565662` where the road is `ACAC52` -- and so are the strip beside
the picture (`4E4E87` over the grey platforms there) and the one down the left
of the menu column. BG3 *does* have tiles in all three, a one-pixel
chequerboard across the full width, but the screen's colour math leaves no
trace of them: `MM_AR_HUDMAP` shows the lattice, and not one pixel of it is
its own palette colour on screen.

Drawing that lattice as furniture is what put a red-and-blue chequerboard down
the right of the canvas and a seam across the bottom band, where one side was
the game's tint of the map and the other the tint of a tint. Mixing the
canvas's own reconstruction instead continues the real map under the frame and
meets the view exactly where it ends: at the seam both sides measure `214641`.

The view's picture is kept whole for this (`native_frame`, filled line by line
as the PPU hands each row over), because the corner's copy needs rows the
canvas has not reached yet. A row this frame has not drawn still holds the
last frame's, and the frame does not move, so that is not visible.

#### HUD_Naviblur

That effect has a name now, given from play, and it is the target for the
**whole** frame rather than for the left-hand strip alone: wherever the canvas
carries a piece of frame that the view does not, the picture shows through it
like this -- not fog, not flat navy, not raw terrain.

    naviblur(px) = mean(px, colour 3)

Colour 3 is the frame's own blue, `000073`: the colour of the dither at x 1 and
of the band above WAR FUNDS, which is where that area's blue cast comes from.
It is taken from the palette, not from a pixel of that dither: the dither is
a chequerboard, so sampling it lands on one of its own gaps every other row.

Where it applies is decided by `beyond_frame(nx, ny)`, the frame's own
geometry read off `MM_AR_HUDMAP`: the bands above row 9 and from row 217, the
right-hand edge from x 249, and the lower-right corner's diagonal, whose left
edge is `586 - 2y` from row 169 down.

* the tapered column's strip and wedge, in a taller canvas,
* the moved block's area beyond the frame, likewise,
* in a wider one, **the corner's wedge and the edge strip inside the moved
  right-hand group**, which were coming out as fog,
* and **the bands, the whole width of the canvas**. In the gap the group was
  moved out of, their ink had been drawn straight onto raw terrain, so the
  bar's colour jumped about with the map instead of carrying across.

**Not the moved group's whole column**: most of that column is playfield the
group was only moved across, so `beyond_frame` decides (4072 pixels of save
state 0 change there). It runs to the bands at the very
bottom, which are the picture's own bottom edge and the full width themselves.

It is computed, not drawn as the border's own dither: a dither disappears only
when something averages it, and at seven pixels wide the HUD blend cannot see
the lattice from both sides. The strip stops short of x 7, the panel's white
border line, and the frame's bottom line, which stops at x 63 in the view
because the menu column stood there, carries on to the picture's edge below
it, where the column has tapered away.

`MM_AR_HEIGHT` goes with `MM_AR_WIDTH` so a portrait canvas can be rendered
headless and looked at. Landscape is untouched by all of this: at height 224
the test that turns it on is false, and save states 0 and 5 at 684 x 224 come
out byte-identical.

### What it does not do yet

* Rows above the view (a window taller than the view with the picture
  centred) show terrain but no HUD; only the rows below it are laid out.
* Only the hybrid host has the window; Phase 1 builds the canvas headless
  (`MM_AR_WIDTH`, `MM_AR_DUMP_DIR`) for measurement.

## Open questions

* Is `dp $E7` bit 7 ever set in real play? If so, which screen? That decides
  whether the BG3 raster split matters.
* `cgadsub` was only ever observed with BG2-as-sub. Confirm no screen uses
  subtract or the fixed-colour path before hard-coding the single case.

## Tile geometry: 216 bytes, nine rows of twenty-four

`IsoTile_OrColumn` (`$02:8688`) gives the number directly. It reads a tile id
from the `$7F:8000` projection buffer, masks off bit 7, skips id 0, and then:

```asm
STA $4202 / LDA #$D8 / STA $4203        ; id * 216 -> the tile base
...
LDA $01,S / CLC / ADC $4216 / TAX
LDY #$0009
loop: LDA $7F0000,X
      LDX $64 / ORA $001E00,X / STA $001E00,X / INX / INX / STX $64
      PLA / CLC / ADC #$0018 / TAX      ; next source row
      DEY / BNE loop
```

`216 = 9 * 24`, and the source steps by `$18` nine times, so a tile is **nine
rows of twenty-four bytes**. The routine takes one word from each row — a
column — and writes nine consecutive words into `$7E:1E00`.

`Terrain_DrawColumn` (`$02:8458`) is what runs before it: `Math_DivYBy3`
(`$02:86FA`) divides the row by three through the hardware divider,
`Scratch1E00_Clear` (`$02:8652`) wipes the 512-byte buffer with the same MVN
propagation the other two scratch clears use, and then `(y & $1F) * 32` goes
into `$60` with `y` tested against `$0020` for the island. So each line is
cleared before compositing, which is what makes the `ORA` safe.

The composite is an `ORA`, not a store. That is how the isometric overlay gets
its transparency: a zero bit in the tile leaves whatever was already in the
line buffer, so tiles drawn later show through the gaps in tiles drawn earlier
without any mask being tested.

### Bit 7 of the id: the layer

Bit 7 is stripped before the multiply, and three routines branch on it:
`$02:869F` (this one), `$02:877E` and `$02:8A08`. The first two do the same
thing, and it is subtler than it looks:

```asm
LDA $7F8000,X / BPL +
INC $63 / LDY $62 / DEC $63      ; $63 is the high byte of $62
+ AND #$7F
```

`INC $63` adds `$0100` to `$62`, `LDY` reads the raised value, `DEC $63` puts it
back. So bit 7 moves the composite destination on by `$0100`. `$02:8A08` uses it
differently, forcing `$70` to zero.

**The bit is set about half the time**: on save state 5, **1024 of the 2064
non-zero entries have bit 7 set**. What it does is the `$0100` step above. The line
buffer is 512 bytes, and its second half is what `Terrain_DrawColumn` queues to the
second tilemap at `$6800` -- so bit 7 sends a shape to **BG2** instead of BG1.
That is how the terrain is split across the two layers, and the variable
widescreen renderer reproduces BG2 tile for tile only by honouring it.
`IsoBuffer_PlotCell` (`$02:88CD`) sets it: it is the parity of the map cell,
`(col ^ row) & 1` -- the checkerboard a diamond needs
([above](#the-map-complete-during-a-fight)).

## The HUD's half-transparency

The panels are opaque -- a solid `$000073` with the text on top. What is
half-transparent is their **edges**: one pixel line where the panel colour
and the terrain behind it alternate, which a CRT averages into a soft border
and a flat panel shows as a chequerboard. The same pattern frames the
battlefield along the top and bottom of the screen.

    000073 428c10 000073 529c21 000073 428c10 000073 529c21   <- panel edge
    000073 000073 000073 000073 000073 000073 000073 000073   <- panel body

`SmoothHud=1` in `mm-video.ini`, and `HUD BLEND` in the F10 menu, averages
those edges in the renderer. Four things have to be right:

* **Look for a run, not a pixel.** A letter's diagonal stroke alternates by
  a pixel exactly like a dither does, so a per-pixel test would blur the
  text and the build menu's icons. An edge runs for the
  panel's whole width; six lattice pixels, eleven pixels of alternation, is
  the threshold, and it is checked along the row and down the column, because
  panels have vertical edges too.

* **Only where the panel meets something else.** A pattern with HUD on both
  sides is the panel's own artwork -- the MAP frame, the bars in WAR FUNDS
  and TIMER -- and stays sharp. Half-transparency has HUD on one lattice
  and the picture behind it on the other, which the per-pixel HUD mask the
  row already carries says exactly.

* **After the frame is finished, not per row.** What the reconstruction
  leaves empty beyond the map is filled at the end of the frame, and over a
  dithered edge that fill lands on exactly one of the two lattices, so a
  blend per row would be half overwritten again. Blended at the end, the
  canvas's right edge reads `3a4c55` across.

* **Grow the field, do not widen the test.** A message panel has its text on
  the dither, and a run stops at the first letter; bridging gaps inside the
  run would reach too far -- the build menu's icons and the TIMER bar have
  short regular patterns that would pass as dither. So the strict run is
  the *seed*, and the field grows from it along the lattice: a pixel joins
  when a neighbour two places away, or one place diagonally, is already in
  and carries the same colour, and only when it differs from the pixels
  beside it, which is what keeps the growth out of the panel's solid
  interior of the same colour. Icons have no run to grow from, so nothing
  reaches them. Two passes, forward and backward, spread it both ways.

Measured on the AA-RADAR panel: 586 of its 1404 pixels change, the
chequerboard behind the text is gone and the glyphs are untouched, while the
icon grid, the MAP box and PRICE stay at zero changed pixels.

The canvas edge is blended too, with the neighbour on the other side
standing in for the one it does not have, so the outermost column and the top
row do not keep a raw chequerboard against a blended surrounding.

Boot WRAM hash `0BE4742B`, unchanged.

## 8:7 has no margin

At 8:7 the canvas is exactly the native 256x224, and the fitted modes can
land there too. With no margin to widen into there is nothing to lay out, so
the view is passed through unchanged; laying the HUD out there would move the
right group onto itself and draw the tiled bar over the view.

## The ICBM launch is a terrain screen too

Seen in play: the missile leaving its silo plays at 256 pixels with black
either side. It is mode `$12`, and what it draws is the same isometric
island the battlefield draws -- same tile set at BG2 base `$0000`, same
buffer, same camera, with the camera climbing as the missile rises (`v` runs
208, 207, 206 …). So it counts as terrain.

Adding it widens the launch, and the reconstruction is exact where it
matters: `MM_AR_ORACLE=1` over 200 frames of it reads **100.0000% of
11,468,800 pixels**. The site bars stay out of it on their own -- they are
restricted to the battlefield and deploy modes.

The launch then ends in a fade, and that is a mode of its own: `$12` runs
to frame 448 of the save state, `$13` fades from there, `$0F` and `$07`
follow. `$13` counts too: without it the margins go black the frame it
arrives while the view fades for another sixteen. Measured across the
transition without it, margin against view:

| frame | margin | view |
|---|---|---|
| 446 | 246 | 263 |
| 448 | **0** | 263 |
| 456 | 0 | 168 |
| 464 | 0 | 0 |

With `$13` on the list they fall together -- 238/242, 201/205, 57/57, 0/0.
The oracle over the whole 470 frames including the fade reads 99.9915% of
26,951,680 pixels; the 2291 that differ are in the fade itself, where the
model and the PPU round the dimming slightly differently.

(`MM_AOT_MODES` prints mode numbers in decimal: the fade prints as `19`.)

## The site bars and the menu column

The bars skip pixels the row gave to the HUD, which the per-row mask says.
In the wide layout the whole menu column is marked, because the layout puts
it there deliberately. The native-width path for 8:7 marks the column as a
region too, not just the pixels BG3 draws, because the column's icons are
sprites: on a save state with twelve building sites, no bar pixel lands
inside the column.

## The build pace, on the info screen

The info window tells you a factory raises the building pace, but not
what the pace is. The number is exact and costs nothing to recompute.

`Factory_BuildRateMult` (`$00:D0FF`) counts type `$40` on a side, clamps the
count to four, and indexes `$02:F8E6` -- `256 384 512 640 768`, which is
1.0x to 3.0x in 8.8 fixed point -- into the per-island build clocks at
`$1D99` and `$1D9D` (docs/UNIT_TYPES.md). More factories do not shorten a
deadline; they make the clock it is compared against run faster.

Checked against a save state with six factories on the player's island:
clamped to four, the table says **3.00x**, and the clocks measured over 100
frames advance 2.94 ticks a frame for the player against 0.98 for the enemy.

It is written the way the game writes -- the window's own tiles, in its own last line, and only when
the window is a factory's.

The encoding is the game's, read back from the tilemap here and matching
`tools/dump_text.py`: `A`-`Z` are tiles `$1E`-`$37`, the digits `$02`-`$0B`,
space `$01`, colon `$A9`. The window's lines are tile rows 2 (the name), 4,
6 and 7, and the attribute word is taken from the text already on the line,
so the colour and priority are whatever the game chose. Which window it is
comes from reading row 2 back as characters and comparing it to `FACTORY`.

VRAM is read, never written.

## The win screen's Mode 7 runs its registers off the end

Seen in play, on the Enhanced hack: the picture zooms in correctly and
then, where it should drift slowly, it flips. `MM_AR_M7INFO=1` with
`MM_AR_M7RAW=1` catches it on a save state, frame by frame at line 112:

```
[m7raw] A=67 B=0 C=0 D=67 X=2534 Y=2710 hofs=1804 vofs=2015
[m7raw] A=67 B=0 C=0 D=67 X=3136 Y=3340 hofs=2406 vofs=2645
[m7raw] A=67 B=0 C=0 D=67 X=3737 Y=3969 hofs=3008 vofs=3275   <- origin flips
[m7raw] A=67 B=0 C=0 D=67 X=4339 Y=4599 hofs=3609 vofs=3904
[m7raw] A=67 B=0 C=0 D=67 X=4941 Y=5229 hofs=4211 vofs=4534
```

The zoom is the matrix: `A`/`D` hold 67 while the step falls 0.703 to 0.250,
which is correct and looks right. The drift is `X`, `Y`, `hofs` and `vofs`,
and they do not drift -- they climb by about 600 a frame and never stop.
`M7X`, `M7Y`, `M7HOFS` and `M7VOFS` are **13-bit signed**, so past 4095 they
wrap to negative, which is the flip: the computed origin goes from 94.5 to
-1406.8 to -2749.8 and the plane is gone.

**What is ruled out.** It is not this renderer: the same frames at native
256 pixels look identical, and `MM_AR_ORACLE=3` over 400 frames of that
state reads **100.0000% of 22,937,600 pixels** -- the reconstruction
reproduces the PPU exactly. Whatever is wrong is upstream of the canvas.

**What is not known.** Why the guest drives those registers past their
range. Either the game is fed a wrong value and computes a runaway scroll,
or it genuinely writes them and real hardware wraps the same way. The
obvious suspect -- `$2134`-`$2136`, the multiply the Mode 7 matrix doubles
as (see "The Mode 7 registers are used as a multiplier") -- reads
`m7matrix[0] * (m7matrix[1] >> 8)`, which is the documented 16x8 signed
product, so it is not obviously wrong.

**The hack does not do this.** Asked from play, and answerable without a
capture: every routine that writes `M7X`, `M7Y`, `M7A`, `M7B` or `M7VOFS`
exists in both ROMs the same number of times, and the code around each is
byte-identical apart from jump targets -- `JSL $00D8BF` becomes
`JSL $80E158`, `JMP $A213` becomes `JMP $A227`, and so on. Same
instructions, same constants, only the FastROM mirror and the shift that
moved everything in banks `$80`-`$83`. Whatever this is, it is not the
hack's doing.

**Where the runaway starts.** `$03:A582` is the setter, and it reads the
game's own camera:

```
$03:A582  LDA $22 / ADC $19FA / STA $22      ; $22 += the step, every frame
$03:A58E  LDA $0020 / ADC #$0080  -> M7X
$03:A5A0  (Y from $22 + $40)      -> M7Y
```

So the registers climb because `$20`/`$22` climb, and those climb because
`$19FA` is the per-frame step. Dumped across the same save state:

| frame | `$20` | `$22` | `$19FA` |
|---|---|---|---|
| 0-300 | 0 | 128 | 0 |
| 330 | 11200 | 11468 | **-23947** |

Nothing moves for three hundred frames, and then the step becomes garbage
in one go. `$19FA` is written in exactly one place, `$03:A2EB`, by an
animation script reader: it takes a duration and four step values from a
table through the pointer in `$8A`, with a zero duration ending the script.
At the frame it breaks, `$8A` reads `$A257` and the duration it loads is
**24705**, which no script entry holds -- so the reader is walking
somewhere it should not be.

**What is not known yet:** who sets `$8A`, and why it ends up there. That is
the next thread, and it is upstream of everything above.
