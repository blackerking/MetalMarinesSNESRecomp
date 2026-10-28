# How the stage maps are stored

Answered end to end: where the map data lives in the ROM, how a stage picks
its map, what a cell contains, and what the game derives from it before play
starts.

## The short version

```
ROM                          WRAM
$04/$05/$06 (20 maps)  --->  $7E:7000-$7FFF   raw map, 2 bytes/cell
                             $7E:6800-$6FFF   derived terrain class, 1 byte/cell
                             $7E:8000-$BFFF   256 structure records x 64 bytes
```

A map is **4096 bytes**: two islands, each a **32 x 32 grid of 16-bit cells**.
Island 0 lands at `$7E:7000`, island 1 at `$7E:7800`.

## Which map a stage loads

`Stage_LoadAndInit` (`$00:8A8B`) computes the source with the hardware
multiplier:

```asm
LDA $1D00 / AND #$0007 / ORA #$1000 / STA $4202   ; (stage & 7) * 16
...  LDA $4216 / XBA                              ; << 8   -> (stage & 7) * $1000
CLC / ADC #$8000 / TAX                            ; X = $8000 + (stage & 7) * $1000
LDA $1D00 / CMP #$0008 / BCC -> MVN src=$04       ; stages 0-7
            CMP #$0010 / BCC -> MVN src=$05       ; stages 8-15
                              -> MVN src=$06      ; stages 16-19
```

so the banks divide cleanly, eight `$1000`-byte maps filling `$8000`-`$FFFF`
exactly:

| Stages | Source | Maps |
|---|---|---|
| 0–7 | `$04:8000 + stage * $1000` | 8 |
| 8–15 | `$05:8000 + (stage-8) * $1000` | 8 |
| 16–19 | `$06:8000 + (stage-16) * $1000` | 4 |

**Twenty maps, and they are all real** — every one decodes to two islands with
the expected water fraction. `MVN` copies `#$0FFF + 1 = 4096` bytes to `Y =
$7000` in every case.

### The branch for a stage 20 is dead code

Before that, `Stage_LoadAndInit` branches for a stage of 20 or more:

```asm
LDA $1D00 / CMP #$0014 / BCC (normal path)
LDX #$E000 / LDA #$0FFF / MVN $017E     ; $01:E000 -> $7E:7000
```

The 4096 bytes at `$01:E000` are **not in map format** (91 distinct values in
the byte-0 position against the 4 a real map uses, and no water cells at all),
and the formula would have sent stage 20 to `$06:C000`, which is not a map
either. Neither matters: `$1D00` never reaches 20 -- there are twenty stages,
0-19 (*Stage 20 does not exist* in [AI_AND_ECONOMY.md](AI_AND_ECONOMY.md)).

## What a cell contains

Two bytes, and the roles are unambiguous once measured across all 20 maps:

```
byte 0   elevation / terrace level   -- only 4 values ever: 0, 1, 2, 3
byte 1   terrain tile id             -- 7 bits used, 99 distinct values
```

**Byte 0 is a height field.** The proof is that it nests concentrically —
stage 9's first island contains this, which is a terraced plateau and nothing
else:

```
111111111
122222221
123333321
123333321
122222221
111111111
```

Level 0 is water and shoreline, 1 is ordinary ground, 2 and 3 are raised. The
counts fall off the way terrain does: 37927 cells at 0, 2558 at 1, 386 at 2,
89 at 3 across all twenty maps.

Byte 1 is the tile id used for drawing. `$16` is open water and accounts for
26941 of 40960 cells (66%).

Rendering stage 0's second island straight out of the ROM gives a recognisable
coastline, so the layout is confirmed visually and not only statistically:

```
~~~~~~~~~sdddwoiipxdddt~~~~~~~~~
~~~~~~~sdwoiiiybbziiipxdt~~~~~~~
~~~~~~~eoiybbbbbbbbbbzipf~~~~~~~
~~~~~~swlbbbngbgnbngbbbmxt~~~~~~
~~~~~~elbbbbFjjjjjjMbbbbmf~~~~~~
```

## What the game derives before play

Two routines run over the freshly copied map.

**`MapRecords_ClearAll` (`$03:80D4`)** zeroes `$7E:8000` then block-fills
`#$3FFF + 1 = 16384` bytes — exactly **256 records x 64 bytes**, the structure
layer, which is separate from terrain and starts empty.

**`Terrain_BuildClassMap` (`$03:814B`)** walks all 2048 cells, reads *byte 1
only*, masks it to 7 bits, looks it up in a 128-entry table at `$03:8176`, and
writes one byte per cell to `$7E:6800`:

```asm
LDA $7E7001,X / AND #$7F      ; terrain id of cell
INX / INX / TAX
LDA $8176,X                   ; -> class
TYX / STA $7E6800,X
INY / CPY #$0800 / BCC loop   ; 2048 cells
```

So `$7E:6800`-`$6FFF` is a **per-cell terrain class map**, one byte per cell,
built once at stage start. Gameplay tests can read it without touching the
16-bit map or re-deriving anything.

### The class table is a canonicaliser, and it folds in the damage states

`$03:8176` is identity for ids `$00`-`$25`, folds `$26`-`$57` to class `$01`,
keeps `$59`-`$5C`, and maps `$5D`-`$75` back onto
classes `$01`-`$15` and `$59`-`$5C`:

```
50: 01 01 01 01 01 01 01 01 01 59 5A 5B 5C 01 02 03
60: 04 05 06 07 08 09 0A 0B 0C 0D 0E 0F 10 11 12 13
70: 14 15 59 5A 5B 5C 01 01 01 01 01 01 01 01 01 01
```

That second run is the **damage state** of each terrain type, not a cosmetic
variant. The demolition table at `$02:D4DD` maps `$01`-`$15` to `$5D`-`$71`, a
clean `+$5C` shift, so a destroyed tile becomes the scorched version of itself
and the class table keeps it in the same class — same passability, same
buildability, different graphics. See
[UNIT_TYPES.md](UNIT_TYPES.md#destruction-the-demolition-table-02d4dd).

Themes are not in the map data at all; they are handled at the graphics level,
by the per-stage descriptor table below.

Bit 7 of the terrain id is masked off but is **never set in any of the twenty
maps** (0 of 40960 cells), so it is either defensive or a flag the game sets at
runtime after the copy.

## The five map themes

The terrain data above carries no theme information — the same cell format is
used by every stage. The look comes from a **per-stage graphics descriptor
table at `$02:DA49`**, reached from `Stage_LoadAndInit`:

```asm
LDA $1D00 / ASL A / JSL $02D9B4     ; stage * 2
   ...  ORA #$0900 / STA $4202      ; * 9  -> stage * 18
   LDY $DA49,X / LDA $DA4B,X        ; 24-bit pointer at entry + 0
```

Eighteen bytes per stage — **six 24-bit pointers**, which decompress to:

| Slot | Contents | Size |
|---|---|---|
| 0 | tilemap, island 0 | 12288 |
| 1 | palette (stored **raw**, not compressed) | 512 |
| 2 | tile graphics, island 0 | ~32000 |
| 3 | tilemap, island 1 | 12288 |
| 4 | palette again — same pointer as slot 1 | 512 |
| 5 | tile graphics, island 1 | ~32000 |

Grouping the 21 stages by that signature gives **exactly five distinct
combinations**, which matches the five themes exactly:

| Theme | Tiles | Palette | Banks | Stages |
|---|---|---|---|---|
| **GREEN** | `$10:E800` | `$11:C000` | `$10 $11 $12` | 0, 1, 6, 9, 15 |
| **DARK** | `$10:E800` | `$13:A000` | `$10 $12 $13` | 2, 3, 10, 16 |
| **SNOW** | `$22:E800` | `$11:E000` | `$11 $22 $23` | 4, 5 |
| **GREENISH** | `$24:E800` | `$11:F000` | `$11 $24 $25` | 7, 8, 11, 14, 17, 18, 19 |
| **DESERT** | `$20:E800` | `$11:D000` | `$11 $20 $21` | 12, 13 |

**GREEN and DARK share the same tile graphics and differ only in palette** —
DARK is a recoloured GREEN, not a separate tileset.

### Naming them from the palette

The names are not guesses. Palette row 2 is the ground ramp, and reading it as
RGB separates the five without ambiguity:

| Theme | Ground ramp (first four) | Reading |
|---|---|---|
| GREEN | `509820 408810 286810 105010` | green dominant, warm |
| DARK | `185050 103840 082030 001018` | same ramp at a third the brightness |
| SNOW | `C8C8C8 B8B8B8 9898A8 707088` | grey-white, blue-tinted shadows |
| GREENISH | `509858 408840 286828 105020` | green with more blue — a cooler green |
| DESERT | `B8B888 A8A870 888860 707060` | sandy tan, red≈green, blue low |

DARK averages 9.7/31 brightness against 12–14 for the rest, and row 5's rock
ramp agrees: SNOW `604000` brown under white, DESERT `987000` sand.

Which of the two greens is "GREEN" and which "GREENISH" is the one judgement
call here — theme 1 is the purer green and theme 4 the cooler, bluer one, so
they are assigned that way.

### The class vocabulary tracks map complexity, not theme

SNOW uses fourteen terrain classes DESERT never does (`$18`-`$25`), but those
fourteen are used by **four** of the five themes; only DESERT skips them. DESERT
has just two stages, and both use exactly 22 distinct classes -- the same 22 as
GREEN stages 6 and 15, DARK stages 10 and 16, and GREENISH stages 7 and 11.
Twenty-two is the simple-map baseline across every theme, and both DESERT
stages are simple maps. So the class vocabulary tracks **map complexity**, and
all thirteen slope classes appear under every theme.

### Stage 11 ships with scorched ground

One map contains terrain ids from the damage range `$5D`-`$71` — the scorched
states the demolition table at `$02:D4DD` produces:

```
stage 11   island 0:  0 cells
           island 1: 87 cells, using $5D $5E $5F $60 $61 $62 $63 $64
                                     $67 $69 $6A $6B $6C $6F $71
```

No other stage has a single one. Island 1 is the player's half in every stage
(see above), so stage 11 starts with 87 cells of the player's own ground
already burnt — placed in the map data, not produced in play.

### The theme banks are reached through this table

Banks `$20`–`$25` are the SNOW, GREENISH and DESERT graphics, and `$12` is
GREEN's. No instruction names these banks; they are reached only through this
table ([UNUSED.md](UNUSED.md)).

### A second reader of the same table

`Stage_PaletteAddrPlusY` (`$02:D966`) computes `stage * 18` with the same
`ORA #$0900` trick and then reads **$02:DA4C / $02:DA4E** — three bytes past
the base, i.e. **slot 1**, the raw palette pointer. It adds that to Y, so it
returns an address inside the stage's palette data rather than the pointer
itself.

Worth noting because $02:DA4C looks like a table base in isolation: 18-byte
rows of plausible 24-bit graphics pointers, which is exactly what it is — just
offset into rows that start three bytes earlier.

### Row 20 is filler

Its slot 5 pointer is **`$30:C208`**, and the ROM is 48 banks, `$00`–`$2F`, so
bank `$30` does not exist. That is not a puzzle: **`$1D00` never reaches 20**,
so nothing ever indexes row 20 of this table. There are twenty levels, 0-19.
The same is true of the starting-resource table and of the `CMP #$0014` map
branch, which is dead code. See *Stage 20 does not exist* in
[AI_AND_ECONOMY.md](AI_AND_ECONOMY.md).

## Reproducing it

```bash
python3 tools/map_dump.py --stage 0
```

Characters are what you want for reading terrain ids. For the *shape* of a
map — the island as it is laid out, at the angle the game draws it, the
plateaus standing above the plain — there is a second view of the same data:

```bash
python3 tools/map_dots.py --stage 9 -o stage9.png
python3 tools/map_dots.py --rom metalmarines_enhanced.sfc --stage 22 -o hard.png
python3 tools/map_dots.py --wram wram_0000000001.bin -o live.png
```

One point per cell, coloured by water and elevation, lifted by elevation, and
by default both islands at once: the player's and the enemy base it faces,
side by side. The last form reads a WRAM dump instead and draws `$7F:8000`,
the isometric projection buffer the running game builds from the map — which
is also what the widescreen renderer reads, so it is a way of looking at what
that reconstruction is working from.

### The hack's maps are in the same format

RedMage77's Enhanced hack adds twenty-one maps, and it did not invent a
format for them: 4096 bytes a stage, two 32x32 grids, elevation then terrain
id, exactly as above. They sit in three banks the original leaves as `FF`
filler — `$9E` and `$9F` hold eight stages each, `$A6` the last five, at the
same `(stage & 7) * $1000` spacing — and `tools/map_dots.py` addresses them as
stages 20 to 40. Which is also why the original's forty island maps are
byte-for-byte where they were: the hack appends, it does not rearrange.

`--atlas` draws a whole ROM's campaign in one sheet, which is how the two
sets can be compared at a glance. Counting land cells across them:

| | maps | own island | enemy island | enemy has more land in |
|---|---|---|---|---|
| original | 20 | 359 | 342 | 8 of 20 |
| Hard Mode | 21 | 374 | 392 | 10 of 21 |

Both sets give the player a little more land on average than the enemy in the
original and a little less in Hard Mode, but the per-map counts say that is
not a design rule — it is a handful of maps moving the average, not a side
that is systematically favoured. Point-mirror symmetry between the two
islands is 59.5% of cells in the original and 53.1% in Hard Mode, most of
which is sea agreeing with sea: neither set is built as a symmetric arena.

## Which island is which

The two 32x32 halves are the same way round in every stage. Three AI routines
split on `y >= $20` and every one of them takes the same half, with no branch
on the stage:

| routine | what it does with `y >= $20` |
|---|---|
| `MapRecords_ListByFilter` (`$02:E785`) | lists that half into `$7E:1400`, count returned in Y |
| `Records_ClearMarksIsland1` (`$02:DF5C`) | clears `+$1C` on that half only |
| `Ai_SelectTargets` (`$02:E18C`) | takes Y and walks the `$7E:1400` list |

`Records_MarkNearUnit` marks records within a 5x5 box of a unit, and those
marks are what `Ai_SelectTargets` requires. So the AI marks, clears and selects
exclusively on that half -- the half it attacks. With the stage-0 dump in
[AI_AND_ECONOMY](AI_AND_ECONOMY.md) reading island 0 as the AI's, **`y >= $20`
is the player's island in every stage**, because nothing in these three
routines is stage-dependent.

## What is not established

* What separates the flat classes `$0E`-`$16` and `$59`-`$5C`, which sit at sea
  level; `$01`-`$0D` are the complete slope vocabulary (below).

## Reading a cell, and the two things you may do to it

`Map_ReadTerrainAt` (`$02:8000`) is the hot path — 680 call sites — and it is
four instructions of arithmetic around one load:

```asm
TYA / AND #$3F / STA $4202      ; row, 0..63
LDA #$20 / STA $4203            ; times 32
TXA / REP #$30 / AND #$001F     ; column, 0..31
ORA $4216                       ; row*32 has its low 5 bits clear, so ORA works
ASL A / TAX / LDA $7E7000,X     ; 2 bytes per cell
SEP #$20 / XBA                  ; return the high byte
```

Sixty-four rows of thirty-two columns is both islands stacked in one array, and
the high byte is the terrain id — the same byte the off-by-one `LDA $7E7001,X`
idiom reaches from the other direction.

### The action-flag table at `$02:EFF6`

`Map_CellActionFlags` (`$02:EFE0`) reads a cell, masks the id to 7 bits and
indexes a 128-byte table at `$02:EFF6`. The table holds only three values, and
they are a **bit pair**:

```
bit 0   a building may be placed on this cell
bit 1   LAND SWEEP may level this cell into buildable ground
```

```
bit 0 set:  $01, $17-$21
bit 1 set:  $26-$31, $34-$37, $55-$58
```

The two sets are disjoint, which is the whole point: ground is either already
flat enough to build on or rough enough to be worth bulldozing, never both.
`Map_CellActionFlags` ends with `LSR A`, so it hands bit 0 back in the carry;
`Ai_DoLandSweep` reads the same table directly and tests bit 1 with
`AND #$0002`, charging `$02:F9A6` — the cost-table entry for terrain class
`$01` — for each cell it levels.

The table runs `$02:EFF6`-`$02:F075` and `$02:F076` is the first placement
handler, so it self-terminates at its own successor, the same way the
announcement and dispatch tables do.

Everything from `$38` up is zero in both bits. Those ids are buildings, not
terrain, so a cell holding one is neither placeable nor sweepable — which is
how "occupied" is represented without a separate occupancy map.

## Classes `$03`-`$0D` are slopes: which side rises

The classes encode terrain inclination -- which side of a cell sits high,
level or low. Measured against the height field:

For every cell in all twenty maps, both islands, taking the class from
`$03:8176` and asking how often each orthogonal neighbour is **strictly
higher**:

| class | n | East | West | South | North | |
|---|---|---|---|---|---|---|
| `$03` | 605 | 0.0% | **85.1%** | 0.0% | 0.0% | rises to the west |
| `$05` | 664 | 0.0% | 0.0% | **85.5%** | 0.0% | rises to the south |
| `$07` | 625 | **86.1%** | 0.0% | 0.0% | 0.0% | rises to the east |
| `$09` | 643 | 0.0% | 0.0% | 0.0% | **84.9%** | rises to the north |
| `$0A` | 120 | 0.0% | **87.5%** | 0.0% | **85.8%** | west + north corner |
| `$0B` | 121 | 0.0% | **76.9%** | **78.5%** | 0.0% | west + south corner |
| `$0C` | 105 | **80.0%** | 0.0% | **81.0%** | 0.0% | east + south corner |
| `$0D` | 122 | **79.5%** | 0.0% | 0.0% | **77.0%** | east + north corner |
| every other class | — | 0.0% | 0.0% | 0.0% | 0.0% | flat |

**The zeros carry the result, not the percentages.** For class `$03`, the east,
south and north neighbours are higher in *no* cell — 0 of 605, across twenty
maps. That is a rule, not a correlation. The ~85% on the rising side is short
of 100% because a slope tile also appears where the neighbour is level, at the
end of a terrace run.

Four edges and four corners, and the corners are only ever **adjacent** pairs.
There is no east+west or north+south class, which is what you would expect: two
opposite sides rising is a valley, not a corner.

### The even classes are the other kind of corner

`$02`, `$04`, `$06` and `$08` show as flat in the table above because no
neighbour is ever *higher*. Asking the opposite question separates them — how
often is each neighbour strictly **lower**:

| class | n | East | West | South | North | never differs on |
|---|---|---|---|---|---|---|
| `$02` | 386 | 10.6% | **0.0%** | 14.0% | **0.0%** | west, north |
| `$04` | 387 | 12.4% | **0.0%** | **0.0%** | 11.9% | west, south |
| `$06` | 371 | **0.0%** | 13.5% | **0.0%** | 13.5% | east, south |
| `$08` | 388 | **0.0%** | 13.7% | 13.4% | **0.0%** | east, north |

Two adjacent sides that are never higher and never lower are **level**; the
other two fall away. These are the **convex** corners — the outside of a
plateau — where `$0A`-`$0D` are the **concave** ones. `$01` is the general
flat, with all four sides dropping at about 10% each and no direction
privileged.

So classes `$01` to `$0D` are one complete set of terrace shapes:

```
$01            flat
$02 $04 $06 $08   convex corner   (two adjacent sides fall away)
$03 $05 $07 $09   edge            (one side rises)
$0A $0B $0C $0D   concave corner  (two adjacent sides rise)
```

Thirteen classes, and every arrangement a 4-connected terrace can take. The
numbering interleaves them: each odd edge sits between the two convex corners
that share its direction.

### Elevation does not distinguish the flat variants

`$02`, `$04`, `$06` and `$08` do not encode one of the four height levels:
their elevation distributions are near-identical to each other and to `$01`: roughly 78% at
level 0, 18% at 1, 3% at 2. Level is the *other* byte and is not duplicated in
the class.

What the elevation split does separate is `$0E`-`$16` and `$59`-`$5C`, which
sit at level 0 in essentially every cell -- `$16`, water, in 26937 of its
26941; the other four are a 2x2 pool at level 3 on stage 3's player island.
Those are the sea-level set.

### The build rule falls out of it

`Map_CellActionFlags` reads bit 0 of `$02:EFF6` for "a building may be placed
here", and the ids it passes are `$01` and `$17`-`$21` — every one of them a
class this measurement shows flat. **Not one of the eight slope classes is
buildable.** Two tables that were derived independently, and never compared,
agree that you can only build on level ground.

Class `$16`, water, has no higher neighbour in any of its 26941 cells.
