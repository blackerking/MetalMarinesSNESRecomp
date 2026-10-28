# Unused and unreachable data in the ROM

What in the ROM nothing reaches, separated into what is *cut* and what is
merely *not visited* by the captures -- the two look the same in a read
census, and only the code tells them apart.

## How it is measured

`MM_ROM_TOUCH=<path>` (Phase 1) and `MM_AOT_ROM_TOUCH=<path>` (the hybrid host)
write one bit per ROM byte, set from **both** paths that can reach cart data:

* CPU reads, through the host's `bus_read` -- code, tables, and everything the LZ
  decompressor pulls in as input
* DMA sources, through the runtime's VRAM notify hook -- most graphics never
  touch the CPU bus at all, so a bitmap built from CPU reads alone would report
  every tile sheet in the game as unused

`tools/rom_unused.py` unions the bitmaps and reports the gaps. Over the usual
nine captures (a 10,800-frame cold boot plus 3,600 frames from each of the eight
save states):

```
ROM 1572864 bytes; 418156 read across 9 runs (26.6%)
51 unread runs of >= 2048 bytes, 1095668 bytes total (69.7%)
```

The captures visit about a third of the game's screens, so an unread byte is a
candidate, not a finding.

## The banks

**Empty -- 160 KB.** Banks `$0F`, `$1E`, `$1F`, `$26`, `$27` are 100% `$FF`
filler: 163,840 bytes of free space in the cartridge.

**Referenced, but not visited by the captures:**

| Bank | Referenced by | Why the captures miss it |
|---|---|---|
| `$15` | the per-stage graphics tables at `$03:A690`+ | a stage no save state reaches |
| `$1D` | music set 5 (`$02:D91C`): the last stage won and the ending ([ROM_MAP.md](ROM_MAP.md#the-five-music-sets--music_loadtrack-02d8c3)) | no capture wins the last stage |
| `$1C` | the tail of music set 4 at `$1B:E000`, stages 6-20 | SPC uploads are streams that run past the end of a bank |

Every song of the five music sets is played somewhere; the only id never sent
where it sounds is a byte-identical copy of a jingle
([ROM_MAP.md](ROM_MAP.md#what-each-song-id-plays)).

**Unreferenced: none.** Every bank that holds data is reached by the game. Several
are reached without any instruction naming the bank, which is what a search
for references has to allow for:

* **through a table entry** -- the bank byte of a 24-bit pointer in a table:
  `$06`/`$07` through `$00:9A27` and `$00:9A7B` (the walking Metal Marine,
  below), and `$12`, `$20`-`$25` through the per-stage theme descriptor at
  `$02:DA49` (the map theme graphics, [MAP_FORMAT.md](MAP_FORMAT.md));
* **through an `MVN` operand** -- the source bank of a block move is an operand
  byte, not an address: the stage maps in `$04`-`$06`;
* **through `DB` set by dataflow** -- `Briefing_LoadScreen` (`$00:AD12`, step 5
  of the `Mode04_OperationScreen` sub-dispatch at `$00:A649`) chooses `$2C` or
  `$2D` by stage and sets `DB` from it, and later from the low byte of
  `PEA $2E2C`:

  ```asm
  LDA $001D00 / CMP #$000A / LDA #$002C / BCC + / INC A
  + PHA / PLB                      ; DB = $2C, or $2D from stage 10 on
    LDX #$8000 / LDY #$0000 / JSL $00DA8B      ; LZ  $2C:8000 -> $7F:0000
    PLB / PEA $2E2C / PLB                      ; DB = $2C again
    LDX #$C800 / LDY #$0000 / LDA #$0200 / JSL $0085A4   ; 512 B -> CGRAM
    LDX #$D000 / LDY #$7000 / LDA #$1000 / JSL $008574   ; 4096 B raw -> VRAM
    LDX #$E000 / LDY #$4000 / JSL $00DA8B      ; LZ  $2C:E000 -> VRAM $4000
  ```

  The raw 4 KB at `$2C:D000` is the uncompressed 8x8 font that lands at VRAM
  byte `$E000` -- the one `ROM_MAP.md` finds on screen in the word "BOWMAN"
  (ROM `0x165310`). `Briefing_WaitForButton` (`$00:A9AF`) reads `$2D:D000` and
  `$2D:D064` for an animated tilemap cell, alternating on `$8F & $24`;
* **from a routine entered only through a dispatch table** -- `$00:A9AF` is
  reached through the `indirect_dispatch` at `$00:A649`, so a walk that starts
  only from `func` roots never sees its reads.

A byte-pattern scan for long-addressed operations finds mostly operand bytes
(`CMP #$FFFF / BCS +$2C` reads as `SBC $2CB0FF,X` undecoded). References have
to come from decoded instructions, started from every root and every declared
dispatch target, and followed through dataflow, `MVN` operands and tables.

## Bank `$07`: the walking Metal Marine on OPTIONS

`$00:99FE`, inside `Assets_DecompressTo7F1000` (`$00:99E3`), is the only reader
of bank `$07` -- 189,440 reads in the census. It takes a block index in A,
multiplies it by three and takes a 24-bit source pointer from a table at
`$00:9A27`:

```asm
STA $60 / ASL A / ADC $60 / TAX
LDY $9A27,X / SEP #$20 / LDA $9A29,X / PHA / PLB
```

The table has 16 entries, `$0A00` bytes apart, running unbroken from
`$06:E000` through the end of `$07`: **the whole of bank `$07` is the second
half of one 40 KB asset array**. A second table at `$00:9A7B`, same 3-byte
stride, pairs each block with a 384-byte block from `$06:C800`-`$06:DFFF`,
decompressed to `$7F:0800` by `Assets_DecompressTo7F0800` (`$00:9A57`):

| | per block | decompressed | what it is |
|---|---|---|---|
| `$00:9A7B` table | 384 B | exactly 2048 B | a 32x32 BG tilemap |
| `$00:9A27` table | 2560 B | ~2700 B | 85-86 4bpp tiles |

A pair renders as a **Metal Marine**, and the sixteen pairs are sixteen frames
of it walking -- on the OPTIONS screen. Of the fourteen `$82` states in
`SubModeDispatch_dp82` (`$00:9840`), exactly the four that make up that screen
run the animation: the PASSWORD row, the SOUND row, the EXIT row and password
editing.

`MechAnim_StepDispatch` (`$00:9895`) is a third dispatch level under `$82`, and
`$1DF4` selects one of six steps -- one per frame, so a new picture every six
frames:

| `$1DF4` | routine | |
|---|---|---|
| 0 | `MechAnim_Step0_Decompress` | both halves of frame `$1DF2` into `$7F:0800` and `$7F:1000` |
| 1-4 | `MechAnim_Step1..4_UploadTiles` | the tile data in four equal slices |
| 5 | `MechAnim_Step5_MapAndFlip` | the tilemap to VRAM `$6154` or `$6954`, then the flip |

Step 5 closes the loop:

```asm
LDA $1DF0 / INC A / AND #$0001 / STA $1DF0      ; swap the two tilemaps
LDA $1DF2 / INC A / CMP #$0010 / BCC + / LDA #$0000
+ STA $1DF2 / STZ $1DF4                          ; 16 frames, then start over
```

`$1DF4` is the pipeline stage, `$1DF2` the frame index, and `$1DF0` picks
between two VRAM tilemap bases, so a frame is assembled in the half nobody is
looking at. `$212C`, written back in step 0, is the matching main-screen
designation.

## The menu text block at `$13:9C34`: the build menu and the loadout screen

Entries are 22 bytes -- 11 characters -- laid end to end, `$3A` opening and
`$AE` closing every row (`tools/dump_menu_text.py`). Two Latin runs encode
them:

```
run A    'A' at $3C,  character = byte + 5       -- the entries
run B    'A' at $1E,  character = byte + 0x23    -- the section headers
```

Run B turns row 4 into `S WEAPON`, row 8 into `SHIELD` and row 12 into `ARMOR`,
and `$1E $1E` at the start of two entries into `AA`. The remaining codes,
`$B1`-`$C5`, are the tail of the same font -- the HUD font at `$13:8000`, which
the menus have at VRAM word `$7000` -- read off its glyphs: `N G L`, then
katakana, with `$BE` the kanji 対 ("against"). `$59` and `$5A` are the voicing
marks ゛ and ゜, each a cell of its own after the kana it voices, and the hyphen
after a kana is the long vowel ー. The block is four headed sections followed by
the build menu:

```
 0  M.M'S ARM        <- header      12  ARMOR            <- header
 1    NORMAL                        13    対Bサーベル
 2    AT-M.M.                       14    対Hアックス
 3    AT-POD                        15    対Bウイップ
 4  S WEAPON         <- header
 5    Bサーベル                      16  M.MARINE     22  I.C.B.M
 6    Hアックス                      17  MISSILE      23  SUPPLY-HQ
 7    Bウイップ                      18  AAMISSILE    24  ENG-PLANT
 8  SHIELD           <- header      19  GUN POD      25  FACTORY
 9    対Bライフル                    20  AA-RADAR     26  DUMMYBASE
10    対バルカン                     21  LND-MINE     27  DUMMYUNIT
11    対Mキャノン
                                    28  UNIT DEL     31  UNIT DATA
                                    29  ATTACK       32  BUILD UP
                                    30  LEVELING     33  RADIO SW
```

Entries 16-25 are the ten buildings the game builds, 26-27 the two decoys (the
Dummy Base and the Dummy Unit), 28-33 the commands. `AAMISSILE` is the AA
defence and `AA-RADAR` the radar that improves its accuracy.

The sections above are the **Metal Marine loadout**: arm, secondary weapon,
shield and armor, three options each.

| section | options | in English |
|---|---|---|
| `M.M'S ARM` | `NORMAL`, `AT-M.M.`, `AT-POD` | in the game |
| `S WEAPON` | Bサーベル, Hアックス, Bウイップ | beam saber, heat axe, beam whip |
| `SHIELD` | 対Bライフル, 対バルカン, 対Mキャノン | against beam rifle, vulcan, M cannon |
| `ARMOR` | 対Bサーベル, 対Hアックス, 対Bウイップ | against the three secondary weapons |

So the shields guard against ranged weapons and the armors against the melee
ones, each named for what it stops -- the relationship `AT-M.M.` and `AT-POD`
have. The headers were translated for the US release and the options were not:
they are the Japanese release's words, in the font's katakana tail.

**Only `M.M'S ARM` is reachable.** Menu text is drawn by `Text_QueueString`
(`$00:D000`) from a descriptor -- width, height, then one glyph index per row,
read through `$13:9000 + 2 * index`, so row R of this block is index
`$061A + 11 * R`. `Mode07_ArmChoose`'s descriptor at `$00:BB9A` names rows 0-3;
no word in banks `$00`-`$03` equals the index of rows 4-8 or 14, and a
descriptor for a section would have to name its header row, so none reaches
the other three. The loadout screen was cut and its text left behind.

Only 22 of the block's 844 bytes are read across 39,600 captured frames
(`ATTACK`): the captures rarely open menus.

## Three cut rows on the OPTIONS menu

The options menu draws seven rows and lets the cursor reach three:

| row | label | reachable |
|---|---|---|
| 9 | `FIELD MAP 01` | no, and it is visible -- a readout, not a menu row |
| 13 | `PASSWORD` | yes |
| 15 | `SOUND` | yes |
| 17 | `SOUND TEST` | **no, and it is invisible** |
| 19 | `VISUAL TEST` | **no, and it is invisible** |
| 21 | `FUNDS-ENG MAX` | **no, and it is invisible** |
| 23 | `EXIT` | yes |

The three invisible rows are written into the `$7C00` tilemap like every other
row and drawn with **palette 3, whose four colours are all black**:

| 2bpp palette | CGRAM | colours |
|---|---|---|
| 0 | 0-3 | transparent, white, grey, blue |
| 1 | 4-7 | transparent, white, grey, red |
| 2 | 8-11 | transparent, white, grey, yellow |
| 3 | 12-15 | transparent, **black, black, black** |

`Options_HighlightRow` (`$00:9C55`) queues eleven words to VRAM `$7DA1` and puts
the cursor tile at the cell its argument names, so the menu is an eleven-cell
column, and the three reachable rows are cells 0, 2 and 10. Cells 4, 6 and 8 are
the cut ones; `Options_Row{Password,Sound,Exit}` move only between the states
`$09`, `$0A` and `$0B`. The feature was cut twice -- no cursor stop, and a black
palette -- and either alone would hide it.

### The black is painted on afterwards

`$00:9DF8` uploads the screen's 512-byte palette from `$06:C000` to CGRAM, and
that upload delivers an ordinary palette 3 (`0000 7FFF 39CE 7800` at `$06:C018`:
transparent, white, grey, blue). A second, eight-byte upload follows:

```asm
LDX #$C000 / LDY #$0000 / LDA #$0200 / JSL $0085A4   ; 512 bytes -> CGRAM 0
LDX #$C020 / LDY #$000C / LDA #$0008 / JSL $0085A4   ; 8 bytes  -> CGRAM 12
```

`$06:C020` is eight zero bytes. Restoring them to what `$06:C018` holds makes
the rows visible, in five Game Genie codes (three of the eight bytes are `$00`
in both):

```
MM_GG=EEA4-DDB6,5EA4-DD26,A3A4-DFF6,7BA4-DF96,56A4-DF26
```

| code | address | | |
|---|---|---|---|
| `EEA4-DDB6` | `$06:C022` | `$00` -> `$FF` | white, low byte |
| `5EA4-DD26` | `$06:C023` | `$00` -> `$7F` | white, high byte |
| `A3A4-DFF6` | `$06:C024` | `$00` -> `$CE` | grey, low byte |
| `7BA4-DF96` | `$06:C025` | `$00` -> `$39` | grey, high byte |
| `56A4-DF26` | `$06:C027` | `$00` -> `$78` | blue, high byte |

The rows then appear in the same blue as `FIELD MAP`. The label is all there
is: the mark to their right is the left edge of the mech's frame box, and the
tilemap has nothing between label and edge.

### No code is left behind them

Reaching a row needs a `$82` state whose handler calls `Options_HighlightRow`
with cell 4, 6 or 8, and there is none: all fourteen entries decode cleanly at
m1x0 and all fourteen are in use -- 0-8 setup and title, 9-11 the three rows, 12
password editing, 13 start. Nothing writes to the rows either: the live `$7C00`
tilemap differs from the static one `$06:C600` decompresses into in thirteen
entries, all of them the FIELD MAP number, the cursor, the password and
`STEREO`. A label, a black palette over it, no cursor stop, no handler, no
writer.

[HACK_OPTIONS_ROWS.md](HACK_OPTIONS_ROWS.md) brings the three back as a ROM
hack: it relocates the state table into the free run at `$00:DD19`, extends it
to seventeen entries and adds handlers for all three, changing **three bytes**
of shipped code. `FUNDS-ENG MAX` needed the least, because **only its row was
cut, not its feature**: `Stage_LoadAndInit` still ends with
`LDA $1D08 / DEC A / BNE` over `LDA #$2710 / STA $1DA0 / STA $1DA2`, and the one
writer of `$1D08` is the password screen, when a password decodes to 20 or
higher.

### `FIELD MAP` is output, not input

`Options_DrawFieldMapRow` (`$00:9DAE`) puts `$1D00 + 1` at VRAM `$7D2D` -- row 9,
column 13 -- split into tens and ones by the hardware divider. Its callers are
the screen setup and `$00:9B7C`, right after the password path stores the
stage:

```asm
$9B79  STA $1D00
$9B7C  JSR $9DAE          ; redraw the FIELD MAP number
$9B7F  LDA #$FFFF / STA $1D6A
```

So the row is the live readout of the stage the entered password unlocks.
`$1D6A` is the "a valid password was entered" flag, and `$00:9C34` reads it when
the screen exits: set, `$82` goes to 7 and the game starts on that stage;
clear, `$82` goes back to 0, the title. The two writers of `$1D00` in the game
are this one and stage progression after a win (`$00:8816`); neither is a
selector, and the cursor's eleven-cell column starts at row 13, below it.

The screen is reached headless with Phase 1's `--input` -- Start twice to the
title, Down to PASSWORD, Start, and `$82` reaches `$09` at frame 720 -- and the
rows read back from `MM_VRAM_DUMP_PATH`/`MM_CGRAM_DUMP_PATH` against the 2bpp
font `$00:A049` decompresses from `$2E:FA00` to VRAM word `$7000`. The frame
buffer alone shows an empty gap: the pixels really are black.

## `MAP0 ERROR` -- a debug display with its gate cut

`$00:86B8` sits immediately after mode 24 of the screen-mode table, which is a
bare `RTS`, and nothing calls it:

```asm
PHP / REP #$30
LDX #$86DF                  ; "M!A!P!0!..." in the 2-byte tilemap format
LDA $10 / CMP #$0030 / BNE $86C5
LDA $02 / AND #$0008 / BEQ +
LDX #$86F9                  ; twelve spaces
+ LDY #$7D0A / JSL $00839E
SEP #$20 / LDA #$0F / STA $0300     ; screen back to full brightness
PLP / RTS
```

The second string is blank and bit 3 of the frame counter picks between them,
so the message would **flash** every eight frames. The input test is dead:
`BNE $86C5` has a displacement of zero, so it branches to the instruction that
follows it either way.

`Input_DpadToDirection` (`$02:9FA8`) has no caller either and is no dispatch
target. It maps the four D-pad bits through a 16-byte table at `$02:9FBC` to a
direction numbered 1-8 clockwise from Right, with `U+D`, `L+R` and all four
folding to 0:

```
none 0 | R 1 | UR 2 | U 3 | UL 4 | L 5 | DL 6 | D 7 | DR 8
```

## Namco's signature in the code

`$00:80F6` holds the ASCII string **`Chunoi Programme`**, immediately after the
`BRA` that closes the main loop at `$00:80F4` -- inside executable bank space,
not in the header. The header carries `METAL MARINES` at `$00:FFC0` and
`$00:8000` opens with `(c) Copyright 1993 namco Ltd. All Rights Reserved.`; this
third string is a programmer credit in the instruction stream.

## `Scene3_PictureDispatch` and a table that is its own first entry

`$03:C02F` picks a picture effect for the panel beside Sergeant Kraft while his
message is typed in scene 3, the epilogue after the last stage:

```asm
$03:C02F  ee 04 1b     INC $1B04
$03:C032  ae 00 1b     LDX $1B00
$03:C035  7c 36 c0     JMP ($C036,X)
```

The table is at `$C036`, **the `JMP`'s own operand**. Its four words are
`$C036`, `$C03E`, `$C063`, `$C089`: entry 0 points back at the operand bytes,
entries 1 to 3 are real code. Index 0 would execute the table:

```asm
$03:C036  ROL $C0,X
$03:C038  ROL $63C0,X
$03:C03B  CPY #$C089
$03:C03E  JSR $C173        <- entry 1
```

three junk instructions, two of which write memory, falling into entry 1. The
index comes from `$03:BFBF` in `Scene3_P4_Advance`, which stores a value from
Kraft's message script -- the text engine returns it from a control code -- so
whether 0 occurs is a question about that script. None of the four targets is
read in the nine captures; the only capture inside scene 3 starts at phase 7,
after Kraft's message.

The dispatch is declared with all four entries, entry 0 included, because
`$C036` is what the CPU executes if the index is ever 0, and an undeclared
self-operand table is bounded by the emitter at its one self-referencing entry,
abandoning every real index ([PHASE2_AOT.md](PHASE2_AOT.md)).

## The ending's page sequence: the credits as pages, never shown

The ending's sub-mode table at `$00:AECE` has twelve entries and the game uses
four: `Ending_LoadScreen` goes straight to sub-mode 8, the scrolling staff roll.
Sub-modes 1 to 7 are a complete second presentation that nothing sets `$84` to:

| # | | |
|---|---|---|
| 1 | `Ending_WipeClose` | closes the window in eight bands from line 160 up |
| 2 | `Vram_BuildRowsFrom7C00` | queues the next page |
| 3 | `Ending_WipeOpen` | opens it again from the centre |
| 4 | `Ending_NextPage` | back to 1, or on to 5 at the end of the table |
| 5 | `Ending_PrepareFadeIn` | the last page, window full width, screen black |
| 6 | `Ending_FadeIn` | brightness 0 to 15 |
| 7 | `Ending_Idle` | `RTS` -- the last page stays up |

The page table at `$00:B072` holds eight pages of nine words -- a VRAM row (plus
`$7C00`) and eight source rows of sixteen words in `$7F:0000` -- then `$FFFF`,
then a ninth page for sub-mode 5. This ending never leaves: sub-mode 7 is a bare
`RTS` and nothing goes on to 10, so there is no way back to the attract loop.

**It runs.** From the moment `Ending_LoadScreen` hands over (frame 1372 of save
state 6), `MM_AOT_POKE=0084:0001,0086:0000,008E:0000` starts it instead of the
scroll. Each page takes 439 frames -- 184 closing, one building, 253 opening,
one turning -- the eight pages come up at frames 184 to 3257, sub-mode 5 at
3512, and the fade ends in sub-mode 7 at 3677.

**It shows the wrong text.** The pages hold the right kind of thing --
`·STORY·`, `·SUPERVISED·`, and names from the shipped roll such as
`WAKU OOBA`, `GUTCHI`, `OCEAN`, `NORIRIN`, `NAKA G`, `M·MIURA`, `IMAI CHAN`,
`ENO ENO` and `SHIBANON` -- but every row that should be blank reads
`·GRAPHICS·`, so headings pile up. `Ending_ScrollCredits` treats `$7F:0000` as
a map 32 tiles wide in four blocks (`$0000`, `$0010`, `$0400`, `$0410`), while
the page table indexes it as a plain run of sixteen-word rows; the filler index
`$0010` is meant as a blank row, and in the layout the game ships it lands on a
heading. The pages were left behind when the credits became a scroll.

```bash
# from build-aot/RelWithDebInfo
MM_AOT_LOAD_STATE=../../aot_state_6.bin MM_AOT_SAVE_AT=1372:end1372.bin ./MetalMarinesUnifiedAOTHost.exe ../../metalmarines.sfc 1373
MM_AOT_LOAD_STATE=end1372.bin MM_AOT_POKE=0084:0001,0086:0000,008E:0000 MM_AOT_PPM_DIR=pages MM_AOT_PPM_EVERY=40 ./MetalMarinesUnifiedAOTHost.exe ../../metalmarines.sfc 4200
```

(From Git Bash, keep the path in `MM_AOT_SAVE_AT` relative: MSYS rewrites
`1372:/c/...` as a path list.)

## Advance helpers behind tables

Mode 13's large blast dispatches `$86` through five pointers at `$02:C5A5`. The
three bytes after them, `E6 86 60`, are `INC $86 / RTS` -- a complete little
routine nothing calls -- and then `SubMode_SilenceAndAdvance` begins at `$C5B2`.
Read as a sixth pointer, the first two bytes give `$02:86E6`, the middle of an
instruction in `IsoTile_OrColumn`; the cfg keeps that entry as
`Mode13_BlastTableOverrun` because it is what an index of 5 would run.

The same shape sits behind two more tables. After mode 11's thirteen-entry table
at `$02:8B97` comes `PHP / REP #$30 / INC $84 / PLP / RTS` at `$02:8BB1`; entry 12
points at its `RTS`, and the cfg's "entries" 13 and 14 are its first four bytes
(`Mode11_TableOverrunA`/`B`). After the mode table at `$00:8683` comes `INC $80`
at `$86B5`, with mode 24 on the `RTS` behind it. Each is an "advance" routine
assembled directly after its table, with the table's last entry borrowing its
`RTS` as a do-nothing state.

Mode 13's launch sequence (`$86` entries 0-5, `Attack_LoadLaunchView` to
`Attack_LoadTargetView`) is not unused: `Frame_PresentAndDrain2` chooses it when
`$1106` is below `$20`, and the captures never had such an attack
([SYMBOL_MAP.md](SYMBOL_MAP.md), "Mode 13").

## Bank `$2B`: the Metal Marine's launch poses, never loaded

Bank `$2B` (file `0x158000`), read as 4bpp, is 1024 tiles of the big robot in
many poses, a vehicle it is built up from, and the words `ABORT`, `YES` / `NO`,
`ALL CLEAR`, `WITHOUT` and `SAVING`.

The bank is live -- DMA'd to VRAM `$4400`-`$4700` in 128-byte blocks, the
animation-frame window bank `$2A` also feeds -- but only from tile 388 on.
Measured with `MM_AOT_ROM_TOUCH` over a 10800-frame cold boot, all eight save
states at 3600 and a capture during an enemy attack (which loads 144 tiles of
`$2B` nothing else does, all above tile 500), 364 of the 1024 tiles are read.
Never touched:

| tiles | file | in-bank | |
|---|---|---|---|
| 0-387 | `0x158000`-`0x15B07F` | `$2B:8000`-`$B07F` | the launch poses and every word |
| 444-519 | `0x15B780`-`0x15C0FF` | `$B780`-`$C0FF` | |
| 628-643 | `0x15CE80`-`0x15D07F` | `$CE80`-`$D07F` | |
| 884-899 | `0x15EE80`-`0x15F07F` | `$EE80`-`$F07F` | |

No 24-bit pointer into the bank exists anywhere in the ROM (searched for `$2B`
and its `$AB` FastROM mirror against the touched block addresses), so its loader
computes the address from an index, and which indices it can reach is not
decidable from the data alone. 118 dispatch-table entries are reached by no
save state (`tools/map_screens.py`), the endings among them. The game's own
`ALL CLEAR`, shown when an attack ends, is not this one: over the 500 frames
of save state 5 that end an attack with it on screen, `MM_AOT_ROM_TOUCH`
reads none of tiles 0-387.

```bash
python tools/tiles2png.py bank2b.bin 4 16 -o bank2b.png
```

## Reproducing the census

```bash
MM_ROM_TOUCH=touch/cold.bin build/RelWithDebInfo/MetalMarinesSNESRecomp.exe metalmarines.sfc --qualify 10800
# then --load-state savestate_N.bin --qualify 3600 for N = 1..8
python3 tools/rom_unused.py touch/*.bin --min 2048 --tiles
python3 tools/tiles2png.py bank2C.bin 4 32 -o bank2C.png
```

`--tiles` flags gaps whose byte spread and run lengths look like tile data rather
than filler or a table. It is a hint, not a classifier: bank `$2C` passes and is
a font; banks `$20`-`$25` also pass and are compressed.
