# ROM_MAP.md — Metal Marines (SNES)

Everything known about the ROM's data -- compression, graphics, text, the
scene and mode machinery, sound -- following the convention of
SimCitySNESRecomp's own `docs/ROM_MAP.md`. Code addresses are named in the
bank cfgs; WRAM is in [RAM_MAP.md](RAM_MAP.md).

ROM identity (checksum + complement XOR to `0xffff`):

| | |
|---|---|
| Title (header) | `METAL MARINES` |
| Map mode | `$20` (LoROM) |
| Size | 1,572,864 bytes (0x180000, no copier header -- file offset == `bank*0x8000 + (addr-0x8000)` for banks $00+) |
| Checksum / complement | `$6618` / `$99E7` |
| RESET vector (emulation) | `$00:8032` |
| NMI vector (native) | `$00:81D5` |
| SHA-256 | `0a9609a505dd1555006b16f53d961b3ce50c518aa1597a77dcd46e55ecc716f` |

## Compression scheme

A Nintendo LC_LZ-style scheme, structurally close to the one
SimCitySNESRecomp found and documented in its own ROM, with one
Metal-Marines-specific special case. Control-byte bitmask stream: LSB=1
copies one literal byte from the input; LSB=0 is an LZ77-style
back-reference (next two bytes are `length,
negative-offset-from-current-output-position`, **with `length==0` meaning
256** -- credited "thanks to ManakoAT" in the source this was handed off
with). `ctrl==0x00` terminates the whole stream; `ctrl==0x01` ends the
current control-byte group and the next byte starts a new one.

**The ROM implements this twice.** `Decompress_ToRam` (`$00:DA4B`) unpacks into
a RAM buffer at `X` and is the routine the description above matches
instruction for instruction — control byte in `$B3`, `LSR` to test the low bit,
`BCC` to the back-reference path, `BEQ` out on `$00`. `DecompressToVram`
(`$00:DA8B`) is a separate implementation of the same format that sets `$2115`
and `$2116` first and writes its output straight to `$2118`, never touching
WRAM. Bank `$03`'s scene engine calls the VRAM form 62 times and the RAM form
27; bank `$00` calls the RAM form 10 more.

The C reference implementation handed off at project creation is preserved
verbatim at [`tools/decompress.cpp`](../tools/decompress.cpp).
[`tools/decompress.py`](../tools/decompress.py) is a byte-for-byte Python
port of it (same offsets in, same bytes out) that the tooling below builds
on.

Decompressed output renders as readable text and recognizable sprite/tile
graphics (see `tools/tiles2png.py`). The handed-off note "`00a0e4 ->
00da8b`" names a *caller*: `00:A0E4`'s first instruction is `JSL $00DA8B`,
and **`$00:DA8B` is the decompressor**, writing straight to VRAM through
`$2116`/`$2118`/`$2119`. That single entry point is the key to everything
below.

## Where the graphics tables are

Rather than a single master table, this ROM drives decompression from
**74 `JSL $00DA8B` call sites**, which fall into two groups:

- **56 sites use plain immediate setup** -- the idiom
  `PEA #$NNNN; PLB [;PLB]; LDX #$SSSS; LDY #$DDDD; JSL $00DA8B`, where
  `PEA` sets the source data bank, `X` is the source address in that bank,
  and `Y` is the destination VRAM word address.
- **18 sites are fed from indexed pointer tables** (below). These reach ROM
  regions the immediate sites never touch.

[`tools/extract_graphics.py`](../tools/extract_graphics.py) automates all of
it: it finds every call site, parses the setup by walking backwards from
each `JSL`, decodes the three indexed tables, decompresses everything, and
writes a `manifest.tsv` plus per-asset `.bin` (and, with `--png`, tile
sheets at 2bpp and 4bpp):

```
74 JSL $00DA8B call sites
112 unique assets, 364,316 compressed -> 677,209 decompressed bytes
banks covered: 08 09 0a 0b 0c 0d 0e 14 15 16 17 28 29
```

### The three indexed pointer tables

| Table | Reached from | Layout | Yields |
|---|---|---|---|
| `03:A690` | `03:A5FF` (`AND #$00FE; ASL;ASL;ASL` -> 16-byte stride) | 10 rows x 16 bytes; 4 entries/row of `addr_lo, addr_hi, bank, bank_dup` | **40 assets in banks `$14`-`$17`**, loaded to VRAM `$0000`/`$6000`/`$2000`/`$6400` |
| `02:D94E` | `02:D932` (`ASL; TAX; LDA $02D94E,X; CPX #$000C`) | 13 addr-only entries; the compare's carry picks the bank | **13 assets in banks `$28`-`$29`** (mostly 8192-byte 4bpp tilesets) |
| `03:BA11` | `03:B9BA` (`LDX $1D00; LDA $B9FD,X` stage remap) | 4 pairs at remapped `Y` in {0,4,8,$C}; second half at `+$10` | **8 assets**, to VRAM `$0000` and `$3000` |

Banks `$14`-`$17` and `$28`-`$29` are reachable **only** through those
tables -- no immediate-operand call site references them, which is why a
hand-collected offset list wouldn't surface them.

### Cross-validation against `decompress.cpp`

Every hardcoded offset in `tools/decompress.cpp`'s own comments is
rediscovered by walking the code:

| decompress.cpp comment | rediscovered as | call site |
|---|---|---|
| `0x072755` (default) | `0e:a755` | `03:86d5` |
| `0x072D88` | `0e:ad88` | `03:8a12` |
| `0x0738b5` | `0e:b8b5` | `03:c29f` |
| `0x070d7c` | `0e:8d7c` | `03:982e` |
| `0x07211f` | `0e:a11f` | `03:c290` |
| `0x060000` (Gameover Screen) | `0c:8000` | `03:c685` |
| `0x06FE05` | `0d:fe05` | `03:a9d9` |
| `0x047DCA` | `08:fdca` | `03:bf0e` |
| `0x068FAA` (Planet Intro) | `0d:8faa` | `03:9173` |
| `0x06D6E3` (The earth) | `0d:d6e3` | `03:91a0` |
| `0x074E9D` (Graphics Intro) | `0e:ce9d` | `03:9164` |
| `0x077BEB` (intro) | `0e:fbeb` | `03:9182` |

### Reading the manifest

The `dest` (VRAM) column is a strong hint at bit depth, since the ROM's own
VRAM layout is consistent:

- `dest=$4000`/`$5000` with `out_bytes=8192` (x19) -- 4bpp background
  tilesets (256 tiles).
- `dest=$6C00`/`$7000`/`$7800` with `out_bytes<=2048` (x13) -- 2bpp fonts
  and HUD tiles. These match the handed-off list's "Erstes Alphabet",
  "HUD Oberfläche und Alphabet" and "Bowman Alphabet 2-bit" labels.
- `dest=$0000`/`$2000` with large sizes -- main sprite/scene graphics.

`tools/tiles2png.py` renders any extracted `.bin` at 1/2/4/8bpp
(`python tools/tiles2png.py <file> <bpp> [tiles_per_row]`) for eyeballing.
Output goes to `extracted_assets/` (gitignored -- derived from the
copyrighted ROM, never committed).

### Palettes: captured live

There is **no static ROM palette table to pair with an asset**. Palettes are
assembled into a WRAM queue at `$0B00` at runtime and DMA'd to CGRAM from
there. The queue-flush routine is `00:83D9`:

```
00:83F0  LDX #$0B00        ; queue base
00:83F3  LDA $0000,X       ; entry; $FFFF terminates
00:83FB  AND #$00FF; ASL A ; low byte * 2 = DMA byte count -> $4305
00:8402  LDA #$2200        ; -> $4300/1: ctrl $00, B-bus $22 (CGDATA)
00:8409  LDA $0001,X       ; entry+1 = CGRAM start index
00:840C  STA $2121         ; CGADD
00:8411  STX $02           ; -> $4302/3: source = the queue itself, inline
         ...               ; STA $420B triggers the DMA, then X advances
```

so the colour data is stored **inline in the queue**, and only exists once
a screen has already built it. (`$2121` has just two write sites in the
whole ROM, and `$2122` none -- everything goes through this one DMA.)

The practical answer is therefore to capture CGRAM from the running game.
The interpreter host (`src/main.c`) supports this:

- `MM_CGRAM_DUMP_PATH=<file>` with `MM_DUMP_AT=<frame>` -- 256 x BGR555,
  little-endian, byte-identical to what the ROM DMAs.
- `MM_VRAM_DUMP_PATH=<file>` -- 0x8000 words, likewise.
- **F9** dumps both on the spot
  (`cgram_snapshot.pal` / `vram_snapshot.bin`), which is the easy way to
  grab the palette for whatever screen you're looking at.

Then render with real colour:

```bash
python tools/tiles2png.py <asset>.bin 4 16 --pal screen.pal --sub 2
python tools/extract_graphics.py --png --pal screen.pal   # bulk
```

**Caveat that matters:** a palette is only correct for the assets that were
on *that* screen. Rendering an unrelated asset with it produces plausible
but wrong colours. `--sub` picks which of the 16 sub-palettes to use;
`extract_graphics.py` guesses it with a documented heuristic (maximise
distinct colours among the indices the tile data actually uses) which is
right often but not always -- override it when it looks wrong.

### Verification: byte-exact match against live VRAM

`extract_graphics.py --verify-vram '<glob of .vram dumps>'` checks each
extracted asset against real VRAM captured from the running game, at
exactly the address its call site predicted. Current result:

```
verify: MATCH 0a_f0b4.bin (5440 bytes) at VRAM $0000 in ss3.vram
verify: MATCH 0d_f6fb.bin (3936 bytes) at VRAM $2000 in ss3.vram
verify: MATCH 0d_fe05.bin  (864 bytes) at VRAM $7000 in ss3.vram
verify: MATCH 0b_bc20.bin (8192 bytes) at VRAM $4000 in ss3.vram
verify: MATCH 0d_9f50.bin (8192 bytes) at VRAM $5000 in ss3.vram
```

Five assets, byte-for-byte, at the predicted addresses, and the same five in
every other dump of that screen: end-to-end proof of the decompression
algorithm, the call-site parsing and the LoROM file-offset mapping. Only
assets whose screen was captured can match, so 5 of 112 reflects how many
dumps exist, not extraction quality.

### Open

- **The 18 table-fed call sites** are covered by the three tables above, but
  the manifest lists their entries under `table:<label>` rather than tying
  each back to the call site that consumes it.
- **Naming the assets.** The code-walk gives exact offsets but no labels; the
  finder's table below gives labels but approximate regions. Rendering each
  asset and matching it to a screen would merge the two.
- **Tilemaps aren't extracted.** Assets of 32-64 bytes are tilemap or
  attribute fragments rather than tiles; extracting the tilemaps would
  assemble whole screens and take the `--sub` guesswork out of the palettes.

## The finder's labelled regions

A list handed over at project creation: two parallel tables (`Adresse`/`Text`
and `Adresse`/`Tiles`) of flat file offsets, with the finder's German labels
translated. They decompress directly with
`python tools/decompress.py <hex_offset>`. Many are bank-aligned round
numbers *near* real asset starts rather than on them -- the code-walk above
gives exact starts, this list gives labels. The three "Bowman text" regions
point into banks `$2D`/`$2E`, where his script and pictures are; his font is
at `0x165000`, which the list does not name.

| Address | Text-table label | Tiles-table label |
|---|---|---|
| `00000000` | | |
| `00001FA2` | Stereo-Mono | |
| `00001FAD` | Stereo-Mono | |
| `000013E9` | | First alphabet |
| `000015D9` | | First alphabet |
| `00010000` | | |
| `000121D4` | System messages | |
| `000161DE` | Odd/garbled strings | |
| `00020000`-`00070000` | | |
| `0005AFD7` | Odd/garbled strings | |
| `00080000` | | |
| `00088000` | | Game graphics (radar) |
| `0008AB60` | | Game graphics (radar) |
| `00090000` | | |
| `00098200` | | HUD interface + alphabet |
| `00098E50` | | HUD interface + alphabet |
| `00099300` | Graphics pointer HUD | |
| `000999B0` | Graphics pointer HUD | |
| `000A0000`-`00140000` | | |
| `00150000` | | |
| `00150200` | | Combat animations |
| `00160000` | | Combat animations |
| `001601F0` | | Combat animations |
| `00165200` | | Bowman alphabet (2-bit) |
| `001658E0` | | Bowman alphabet |
| `0016D2C0` | Bowman text | |
| `00170000` | Bowman text | |
| `001721D0` | Bowman text | |
| `001801FF` | | |

## The uncompressed graphics, and whether they are used

Most of this ROM's art is LZ-compressed and expanded by `$00:DA8B` a word at a
time, so it never appears in a DMA census. The rest is DMA'd straight from ROM
to VRAM, and that *is* measurable. Running the recompiled binary with
`MM_DMA_CENSUS=1` over a cold boot at 10800 frames plus all eight save states
at 3600 frames, then merging the reported ROM ranges:

| bank | raw-DMA'd | share of bank | where it goes |
|---|---|---|---|
| `$2A` | 16384 B | 50% | 128-byte blocks to VRAM `$4000`-`$4840`, streamed per frame |
| `$11` | 7936 B | 24% | 384-byte blocks to VRAM `$3B40`/`$3BD0`, hundreds of repeats |
| `$2B` | 7040 B | 21% | 128-byte blocks to VRAM `$4400`-`$4700`, same shape as `$2A` |
| `$13` | 5888 B | 18% | the 4096-byte HUD font at `$13:8000` to VRAM word `$7000`, plus a tilemap at `$13:9100` |
| `$2F` | 1792 B | 5% | one block to VRAM `$6000` |

**39040 bytes of ROM reach VRAM with no decompression at all.** The small
repeated transfers are the answer to "why is so little of `$2A` and `$2B`
touched": these are not whole tilesets uploaded once, they are animation
frames swapped in and out of a fixed VRAM window, so a run only touches the
frames of the units it happens to show.

### The one uncompressed set the census does not see

Bank `$2C`, the 2bpp dialogue font, records **zero** DMA in all nine runs and
is used anyway. `Briefing_LoadScreen` (`$00:AD12`) DMAs 4096 bytes from
`$2C:D000` to VRAM word `$7000`, and switches to bank `$2D` once the stage
number at `$1D00` reaches 10. None of the nine captures sits in that screen,
so nothing was there to count. A census answers "was this read in *these*
runs", never "is this used" -- see [UNUSED.md](UNUSED.md).

## Text and translation

The game's text lives in five places, and no two are stored alike:

| text | where | stored as | font | drawn by |
|---|---|---|---|---|
| UI and messages | bank `$13` | raw tilemap words, attribute `$34` | fonts A and B (below) | the screens' own code |
| Bowman's briefings | `$2D:D0C0` on (`0x16D0C0`) | raw, two tilemap entries a cell | the main font, `0x165000` | `Bowman_TextEngine` (`$00:AACA`) |
| enemy chat | `0C:974C` | LZ, expanded to `$7F:0000` | `0e_e652` | `Msg_StepAndDispatch` (`$00:D8C7`) |
| victory narration | `0C:AE14` | LZ, expanded to `$7F:4000` | `0e_e404` | the same |
| the ending | `0E:D29C` | LZ, 4 KB expanded | `08_fdca` | the same |

Screen *labels* -- MAP, WAR FUNDS, ENERGY, PRICE, TIME -- are none of these:
each is pre-composed artwork (`PRICE` is the five tiles `$94`-`$98`), and the
scene engine's screens carry their wording as pixels
([below](#the-scenes-carry-their-text-as-pixels)). Those can be redrawn, not
retyped.

### The bank `$13` text block

The base-deployment screen's VRAM holds **two complete A-Z fonts** side by
side: row `$2` of its tile sheet reads `CDEFGHIJKLMNOPQR`, which puts `A` at
`$1E`, and row `$4` reads `EFGHIJKLMNOPQRST`, a second `A` at `$3C`. The same
sheet carries a Japanese tail at `$B1`-`$C5` -- katakana and the kanji 対 --
that this US release never displays: it spells the option names of the cut
loadout screen ([UNUSED.md](UNUSED.md#the-menu-text-block-at-139c34-the-build-menu-and-the-loadout-screen)).

| bytes | meaning |
|---|---|
| 16-bit entries | low = tile index, high = attribute (`$34` throughout the text block) |
| `$1E`-`$37` | font A, `A`-`Z` |
| `$3C`-`$55` | font B, `A`-`Z` |
| `$10`-`$19` | digits `0`-`9` |
| `$1D` | space |
| `$AE` | end of line (always followed by `$3A`) — this is the `(nl)` a hex editor with a table file shows |

`$13:9040` and `$13:9080` hold `ABCDEFGHIJKLMNOPQRSTUVWXYZ` twice over, which
is the mapping stated in the ROM itself.

The strings at attribute `$34` cover the UI end to end: `BASE NO`, `DEPLOY THE
BASES`, `DEPLOY THE UNITS`, `DEPLOYED`, `WAR FUNDS SHORTAGE`, `SELECT THE
UNITS`, `SELECT A POINT`, `CAN NOT SELECT`, `ENEMY ATTACK`, `LIMIT OF UNITS`,
`YES  NO`, `STOP`, `NORMAL`, `ARMOR`, `MARINE`, `MISSILE`, `AAMISSILE`, `GUN
POD`, `RADAR`, `MINE`, `SUPPLY`, `PLANT`, `FACTORY`, `DUMMYBASE`, `DUMMYUNIT`,
`UNIT DEL`, `LEVELING`, `UNIT DATA`, `BUILD UP`, `RADIO SW`, `PAUSE`, `GRID`,
`MODE`. `tools/dump_text.py` dumps them.

**Translating them.** The entries are plain tilemap words in an uncompressed
bank, so a translated string of the same length or shorter is written straight
over the original (`tools/patch_text.py --mode ui`). The replacement must fit
the original cell count and use characters the font has -- `A`-`Z`, `0`-`9`,
space; no lower case and no accented letters.

### Bowman's font and script

His font is the game's **main font**: 2bpp, 8x8, 256 glyphs, uncompressed at
`0x165000` (`$2C:D000`), glyph N at `0x165000 + N*16`. `Briefing_LoadScreen`
(`$00:AD12`) DMAs it raw to VRAM word `$7000`. His script is uncompressed
16-bit tilemap entries in banks `$2D`/`$2E`, attribute `$00`, low byte the
glyph:

| codes | |
|---|---|
| `$00` | space |
| `$01`-`$0A` | the font's digits `0`-`9` -- but the engine reads any code below `$0B` as a control code, so they are never printed: they are the presentation steps (switch the display on, run the animation) |
| `$0B`-`$24` | `A`-`Z`, the ordinary (bold) part |
| `$25`-`$30` | the symbols behind his control codes -- the prompt arrow at `$27` among them |
| `$31`+ | the first-use tail: `B O W M A N " C D E R . S T , I L G - V P F U Y ' H Q K J Z X !` |

The tail begins `BOWMAN` because that is the first word of the script: it is
the letters in order of first use, not encryption, and the script is written
in it wherever a letter exists in both parts. Searching for `31 00 32 00 33 00
34 00 35 00 36 00` -- "BOWMAN" -- finds **16 hits**, one per briefing, from
`0x16D0C2` to `0x171ACE`. Screen 1 is Bowman introducing himself to the
commander as the intelligence advisor sent by headquarters.

**Every cell is two entries**: a control row 64 bytes above the glyph row, 159
rows of 32 cells. `Bowman_ControlCode` (`$00:AA19`) reads the control row
against the words at `$2D:D060`:

| code | |
|---|---|
| `$25` | new line (`Briefing_NewLine`) |
| `$26` | re-home the box: six rows cleared, the box scrolled to it |
| `$27` | wait for A or B |
| `$28` | end of the briefing |
| `$29` `$2A` `$2B` | typing speed: delay `$12`, `$09`, `$02` |
| `$2C`-`$2F` | a picture event: (code - `$2C`) x 10 plus the glyph row's digit, one of forty |

They are the conversations' codes 1-11 (below) offset by `$24`, except that
`$28` ends the briefing; glyph `$27` and glyph `$03` are the same arrow.
`tools/comm_editor.py` reads and writes all of it, and
`tools/patch_text.py --mode bowman` patches a string in place. Bank `$2D` and
`$2E` also decode to letter soup (`VECO`, `WEBBEF`) under the bank-`$13`
table, which is what `dump_text.py` shows for them.

### The conversations: chat, victory, ending

Three LZ-compressed blocks, one font each. The fonts are loaded to VRAM word
`$7000` by their own calls in bank `$03`:

| asset | call | source | file | in | out |
|---|---|---|---|---|---|
| `08_fdca.bin` | `03:BF0E` | `08:FDCA` | `0x047DCA` | 565 | 992 |
| `0e_e404.bin` | `03:A067` | `0E:E404` | `0x076404` | 590 | 1056 |
| `0e_e652.bin` | `03:B998` | `0E:E652` | `0x076652` | 579 | 1040 |

Same layout in all three: 12 control glyphs, then `0`-`9` and `A`-`J` in
ordinary order (codes 12-31), then a first-use-ordered tail from code 32:

```
0e_e652   SERGANTKF"COMD,WHVUIY.LB!-'PJXZ?Q      the chat
0e_e404   COLNIAFRESDTHM,XP-GWK'.BQUYVZ70%EJ    the victory
08_fdca   ZORGUEF"HA.YMITVD-,B'LNWS!PKC?        the ending
```

Each tail is its script's opening: `SERGEANT` KRAFT, `COLONIAL`, `ZORGUEF`.

| block | font | in | out | contents |
|---|---|---|---|---|
| `0C:974C` | `0e_e652` | 5832 | 16384 | the enemy chat |
| `0C:AE14` | `0e_e404` | 5581 | 16384 | the victory narration |
| `0E:D29C` | `08_fdca` | 850 | 4096 | the ending |

All three are expanded by `Decompress_ToRam` (`$00:DA4B`). The chat block is
loaded when a mission starts, so a save state taken inside a mission already
has it resident; only a state from before START sees the load.

What each holds, in outline:
- **The chat:** Sergeant Kraft announces a call from the enemy, and the enemy
  commander of the theatre taunts the player.
- **The victory narration:** the campaign's connective tissue, shown over the
  victory artwork between missions -- where the colonial forces have landed
  and where they go next.
- **The ending:** Zorguef's last words, and Kraft reporting the enemy base
  destroyed.

The text itself stays in the ROM.

`tools/dump_comm.py --from-rom --block chat|victory|ending` decodes them.

**Finding blocks like these.** A script block decompresses to 16-bit entries
whose attribute byte is `$20`, so its first two operations are literals and
the second output byte is `$20`: `(rom[i] & 3) == 3 and rom[i+2] == 0x20`.
That drops 1.5M offsets to a few thousand; decompressing the survivors and
requiring ≥97% `$20` attributes leaves ~30, and scoring those by common
English words under each of the three fonts leaves exactly the three above.
`tools/extract_wram_blocks.py` walks the 38 `JSL $00DA4B` sites statically,
but most callers take the source from tables, so the sweep is what finds
them.

**The engine.** `Msg_StepAndDispatch` (`$00:D8C7`):

```
DEC $1BF8            ; per-character typing delay
LDA $10 ; BIT #$8080 ; A or B held -> fast forward
LDX $1BF0            ; text cursor
LDA $7F0040,X        ; the script, in WRAM bank $7F
AND #$03FF ; DEC ; CMP #$000B
BCS  ...             ; codes 1-11 are control codes -> JMP ($DA25,X)
LDY $1BF2            ; VRAM destination
JSL $00D6F3          ; queue one tilemap word
...                  ; again at +$20 for the glyph's second row
```

It walks the expanded script one character per frame into the `$7E:0400`
redraw queue, which is DMA'd to VRAM. The buffer is a grid of 32 entries per
row, space-padded, and a line runs straight across a row boundary
(`COMMANDER G` ends one row, `ARLAND` starts the next), so the rows are
storage and the line breaks are the control codes.

### Text control codes

Codes 1-11 are dispatched by `JMP ($DA25,X)` from `00:D8EE`; anything higher
is a printable character.

| code | handler | meaning |
|---|---|---|
| 1 | `00:D931` | **next line** — `$1BF2 += $40`, i.e. down two tile rows (glyphs are 2 tiles tall) |
| 2 | `00:D989` | **clear box / new page** — resets `$1BF2` to `$1BFA` and calls `00:D711` to blank it |
| 3 | `00:D944` | **wait for A or B**, drawing a blinking prompt; then overwrites its own code with 2 so it can't re-fire |
| 4 | `00:DA20` | no-op; the scripts use it to separate scenes |
| 5 | `00:D9AF` | typing speed **slow** (`$1BF6 = 18`) |
| 6 | `00:D9B4` | typing speed **medium** (`$1BF6 = 9`) |
| 7 | `00:D9B9` | typing speed **fast** (`$1BF6 = 2`) |
| 8 | `00:D9C5` | takes **one parameter** character; `SBC #$000C` turns it into a digit 0-9 -- the picture the screen puts up |
| 9 | `00:D9DE` | takes one parameter; indexes a 4-entry table at `00:D9FD` (`00 12 14 16`) into `$1BFE` — which portrait animates |
| 10 | `00:DA01` | takes one parameter, `ORA #$8000` -- another event for the screen |
| 11 | `00:DA1D` | **end of script** (`LDA #$FFFF`) |

The parameter-taking codes are why a naive dump leaks stray digits: `$08`,
`$09` and `$0A` each consume the character after them. `$1BF6` is the typing
delay, `$1BF8` the countdown, `$1BFA` the box origin, `$1BFE` the portrait.

### Packing: `tools/compress.py`

A control byte's bits are consumed LSB-first and the decoder loops
`while ctrl > 1`, so the top set bit is a *sentinel*, not an operation. `$FF`
is therefore seven literals, not eight — assume eight and the stream
desynchronises on the first group. A literal-only stream needs no
match-finding at all and costs 8/7 the raw size (16384 → 18726 → 16384,
round-tripped); `compress.py --lz` packs the untouched script blocks smaller
than the original packer did (below).

### Editing them: `tools/comm_editor.py`

Every script the player is spoken to by is editable, and the editor reads its
own work back through the game's path before it writes a ROM.

| | chat | victory | ending | Bowman |
|---|---|---|---|---|
| where | `0C:974C` | `0C:AE14` | `0E:D29C` | `0x16D0C0`, raw |
| packed | 5832 | 5581 | 850 | -- |
| expanded | 16 KB at `$7F0000` | 16 KB at `$7F4000` | 4 KB | read in place |
| room | 4064 characters | 4064 | 992 | 5088 cells |
| box | 23 columns | 23 | 23 | 24 |
| font | `0e_e652` | `0e_e404` | `08_fdca` | the main font |
| loaded from | `03:B8EC` | `03:9F8E` **and** `03:A5CC` | `03:BE69` | -- |

**Every cell is two tilemap entries.** The engine queues the entry at its
cursor as the upper tile and the one `$40` further on as the lower
(`00:D8FA`), and steps the cursor by two, adding another `$40` whenever bit 6
comes up clear (`00:D91E`). In the conversations the upper row is blank and
only the lower carries the script. In Bowman's briefings the upper row is the
control row of [his codes](#bowmans-font-and-script); thirty cells carry a
code in both rows, which the editor writes with a colon, `{2c:02}`.

**The texts are separate entries.** Within a script's total, each one may be
made longer or shorter freely -- the stream is laid out again from scratch on
every build, so a sentence that grows pushes the rest along. An entry begins
where the game opens a box (`{05}`, `{06}`, `{07}`, with the portrait and box
numbers in front of it) and ends where it closes one (`{03}`) or the scene
(`{04}`): 44 texts in the chat, 19 in the victory, 1 in the ending, and 64
of Bowman's. What is left of the budget is 4, 88, 456 and 27 characters, and
the editor reports it.

**The pictures belong to a scene, not to a number.** The script only ever
says `{08}4`, and what that draws comes from the stage's own pair of LZ
assets (`03:BA11`, through the stage remap at `03:B9FD`) arranged by the
tilemap the screen writes as it runs. So `{08}4` is one Garland in the first
mission and another in the second, and reading a picture out of the ROM means
reproducing the screen. `tools/capture_screens.py` lets the game do it
instead: it runs the hybrid host from a save state, presses the button every
so often, and keeps the settled frames -- the pictures of one scene, written
as `chat_s3_1.png`, `bowman_s2_1.png`. The editor shows them beside every
text of that scene.

**The room cannot be enlarged.** Half of each block is blank odd rows, but
the engine steps over them by construction: it advances its cursor by two and
then, whenever bit 6 comes up clear, by another `$40` (`00:D91E`), which is
exactly one row. They are not addressable text.

**They are streams, not lines.** A line of dialogue crosses a row boundary
mid-word, so the rows are storage and the line breaks are the control codes
`{01}` and `{02}` inside the text. The editor lays the stream back out itself,
which is why its file can be wrapped for reading.

**They go back into their own slots.** `compress.py --lz` packs the untouched
blocks to 5808, 5544 and 848 bytes against the original packer's 5832, 5581
and 850, so an edit has room to spare and the ROM changes nowhere else.
Relocation is the fallback, into the 74.6 KB free run at `0x0ED59C` -- the
ending to `$1D:E000`, the chat to `$1E:8000`, the victory to `$1F:8000`,
none of them across a bank boundary, because the decompressor only ever
increments Y. Each loader holds the source bank in A and the offset in Y
before its `JSL $00DA4B`, and those immediates are what a relocation patches;
the victory has two and both are patched. **This port compiles all three
loaders in** (`bank03_part07_v2.c` has the `0x974c` as a constant), so a
relocated block needs `tools/regen.sh` over the edited ROM before the
recompilation shows it; an emulator does not care.

**An untouched script comes out byte for byte.** These fonts have some
letters twice, once in the ordinary part and once in the first-use tail, so
re-encoding text that has not changed would silently rewrite it in the other
encoding -- same glyphs, different bytes, and a repack of the whole block on
top. The editor keeps the code that was there wherever the character is
unchanged, and leaves a block alone entirely when nothing in it changed.

### Adding letters the font doesn't have (Ä Ö Ü ß)

The main font is uncompressed, so adding a letter is writing 16 bytes.
`tools/add_umlauts.py` draws `Ä Ö Ü ß` at codes **`$D6`-`$D9`**, chosen by
censusing every script in the game -- the bank-`$13` UI text, the Bowman
script and all three compressed blocks -- for codes nothing uses. Only two
runs of four survive that, `$79`-`$7C` and `$D6`-`$DC`, and both are solid
filler in the main font.

**How they're drawn.** Dots on row 0, one blank row, then the letter in rows
2-7. The blank row is not cosmetic: without it the dots touch the letter's top
edge and Ü reads as a solid block. The six rows come from dropping one
*duplicated* row -- A, O and U all repeat their vertical stems -- so the
letterform is shortened rather than distorted. ß is drawn from scratch.

`tools/comm_editor.py` and `tools/patch_text.py` take `Ä Ö Ü ß` at those
codes. Only the main font gets them -- Bowman's; the HUD font at `$13:8000`,
a different 4096-byte set (59 of its 256 glyphs match the main font), has
filler at `$D6`-`$D9` too, and the three conversation fonts are 65-glyph sets
with no room.

### Drawing new glyphs into the main font

`tools/font_edit.py` round-trips the font at `0x165000` (`$2C:D000`) through
a PNG, so glyphs can be drawn in an image editor and written back:

```bash
python tools/font_edit.py free --count 256          # what is filler
python tools/font_edit.py export --count 256 -o font.png --check
# draw in font.png, keeping the grid and the four greys
python tools/font_edit.py import --sheet font.png -o out.sfc
```

`--check` exports and re-imports before you edit anything and refuses to go
on unless the bytes come back identical -- on the stock ROM that is 4096
bytes byte for byte. An import reports which glyphs changed, and touches
only those: writing one glyph moves exactly the 16 bytes at
`0x165000 + N*16` and nothing else. **Glyphs `$51`-`$FF` are `FF` filler** --
175 of them.

Filler is not the same as free to use. Fonts share VRAM word `$7000`: the HUD
font from `$13:8000` on the play screens, this one on the briefing, the
conversation fonts on theirs. A screen's tilemap indexes whichever font is
there, so code `$52` is filler here and font B's `W` in a UI string. Codes
that must work in *every* screen are the two runs above; for a glyph only
the briefing uses, the whole `$51`-`$FF` range is open.

### The two dialogue screens load different fonts to the same address

Measured from save states taken mid-sentence in each (`MM_AOT_PPU_DUMP`
against the ROM's fonts, glyph for glyph):

| screen | mode | font at VRAM `$E000` (word `$7000`) | resident |
|---|---|---|---|
| Bowman's briefing | `$04` | the **main font**, `0x165000`, uncompressed | **256 of 256 glyphs** |
| Enemy communication | `$05` | the **chat font**, LZ-compressed | 65 of 65 glyphs |

They are two engines. The conversations are decompressed into WRAM
`$7F:0000` and walked by `Msg_StepAndDispatch` with the cursor at `$1BF0`
(`$1BF2` the VRAM target, `$1BF4` the column); Bowman's script is read from
ROM by `Bowman_TextEngine`, and those variables stay zero on his screen. Each
conversation block is a packed subset in the order its screen needs, so the
same code means different letters in each. The unified tier moves the chat
onto the main font and one engine: [UNIFIED.md](UNIFIED.md).

### The WRAM decompressor: `$00:DA4B`

`Decompress_ToRam` sits directly before the VRAM decompressor at `00:DA8B`
and is the same LC_LZ scheme with the output stage swapped:

```
00:DA4B  STZ $B0 ; STZ $B1 ; STA $B2   ; [dp $B0] = A<<16, so A is the SOURCE BANK
00:DA51  LDA [$B0],Y                   ; control byte
00:DA53  BEQ  exit
00:DA56  STA $B3 ; LSR $B3             ; walk the control bits
00:DA5C  BCC  lz
00:DA5E  LDA [$B0],Y ; INY
00:DA61  STA $0000,X ; INX             ; literal -> WRAM, DB = dest bank
00:DA67  LDA [$B0],Y ; INY ; STA $B4   ; LZ length
00:DA71  ADC [$B0],Y                   ; + negative offset
00:DA7B  LDA $0000,Y ; STA $0000,X     ; back-reference copy
```

**ABI:** `A` = source bank, `Y` = source address, `X` = destination offset,
`DB` = destination bank. `dp $B0`-`$B4` are its scratch. **38 call sites**,
mostly in bank `$03`.

Source → destination pairs over a 10800-frame cold boot
(`MM_ADDR_TRACE=00:da4b`):

```
0d:df59 -> 7F:0000    0e:b39b -> 7F:0000    2f:f000 -> 7F:0000
2e:fe00 -> 7F:0000    0e:fa48 -> 7F:0000    2f:fba0 -> 7F:0200
2f:b800 -> 7F:1000    0a:ff12 -> 7F:1000    0d:8000 -> 7F:2000
0e:d90e -> 7F:5000    0e:d5ee -> 7F:6000    0a:cede -> 7F:A000
0b:9f42 -> 7F:A000    0b:fdd7 -> 7F:8000    0e:e895 -> 7F:8000
```

One more source is not text although it sits beside the text engine's
traffic: `$10:E800` (6064 bytes in, 12288 out) expands to `$7E:3000` and is
the tile words of the island's isometric shapes, attribute `$28`.
`IsoShapes_Build` (`$02:8812`) copies them into the 216-byte shapes at
`$7F:0000`, laid out by the shape list at `$13:B000`, on every screen that
draws the island; [RENDERER.md](RENDERER.md) draws from those shapes.

## The stack page (`patches/0001`)

The ROM's reset preamble at `00:8032` is the canonical
`LDX #$00; DEX; TXS; CLC; XCE`, which on a 65816 leaves `S = $01FF`, because
in emulation mode the stack is locked to page 1. The pinned interpreter's
`TXS` (and `TCS`) wrote `sp` without that rule, so the machine came up with
`S = $00FF` and ran its whole stack on top of direct page `$00xx`. The visible
symptom was a flickering HUD: HDMA channel 0, set up every frame by `00:9058`,
takes its table from **direct page `$F0`** (indirect mode 3 to `$2111`/`$2112`,
BG3's scroll -- the HUD layer), and a push that left a nonzero byte there
became a header pointing into open bus.

`patches/0001-interp816-emulation-mode-stack-page.patch` applies the rule;
with it `S = $01FD` from cold boot. Save states captured without it carry the
damage in their own WRAM, so `load_state()` repairs them
(`migrate_legacy_stack` in `src/main.c`): the stack moves up a page and
`$00F0`-`$00FF` is cleared -- dead stack residue, since the only writer of
`$00F0`-`$00F3` in the game is the reset routine's own `STZ $0000,X` clear at
`00:804C`.

## The sine table — `$02:DD72`

**65 words** — 64 entries plus a guard — and every entry is exact:

```
entry[i] == round(8192 * sin((i+1) * 90/64 degrees))     for all i in 0..63
```

64 of 64 match with no rounding drift, which fixes all three parameters at
once: a **quarter turn in 64 steps** (1.40625 degrees each) at **amplitude
8192**, indexed from 1 rather than 0 so `entry[63]` is exactly `8192`.

The 65th word at `$02:DDF2` is also `$2000` — a **guard entry** duplicating
`sin 90°`. Linear interpolation reads `entry[i]` and `entry[i+1]`, so the top
index needs one word past the real end, and this is it.

That fixes the extent twice over. `$DD72 + 65*2 = $DDF4`, which is exactly
where `Ai_TickAndReact` begins — the same self-terminating adjacency that
bounded the cost, build-time and dispatch tables. A 64-word reading would have
left two stray bytes unexplained between the table and the next routine.

`Trig_Sin` (`$02:DD2C`) reads it. It takes the absolute value first with the
`BIT #$4000 / EOR #$7FFF / INC A` idiom — negate-if-bit-14 rather than bit 15,
so the input is a 15-bit signed angle — then **interpolates linearly** between
adjacent entries:

```asm
LDA $DD72,X / SEC / SBC $DD70,X    ; delta to the previous entry
STA $4203                          ; times the fractional part
LDA #$C0 / CLC / ADC $4216
LDA $4217 / ... / ADC $DD70,X / ADC $DD70,X
```

`$DD70,X` and `$DD72,X` are adjacent entries — the table base is offset by two
so one index reaches both — which is the same one-byte-offset addressing trick
catalogued in [RAM_MAP.md](RAM_MAP.md), used here for a pair rather than a
shift.

### Cosine shares the table

`Trig_Cos` (`$02:DD22`) is three instructions: `CLC / ADC #$4000 / BRA $DD30`,
falling into `Trig_Sin`'s body. `$4000` is a quarter of the `$10000` full turn,
so this is `cos(x) = sin(x + 90 deg)`.

That independently confirms the angle unit. The 8-direction table at
`$02:ABFE` steps by `$2000` after its `ASL`, i.e. 45 degrees, and `$4000` being
90 degrees agrees.

## The direction table — `$02:ABFE`

Eight words, descending by `$1000`:

```
$7000 $6000 $5000 $4000 $3000 $2000 $1000 $0000
```

`Unit_MoveByDirection` (`$02:AB48`) indexes it with the unit's `dp $02`, then
`ASL A` — so the eight entries become `$E000` down to `$0000`, **45 degrees
apart across a full circle**, which fixes the angle unit at `$10000` per turn
and matches `Trig_Sin` treating bit 14 as the sign of a 15-bit angle.

The result goes through `$02:AC0E`, which calls `Trig_Sin`. So unit movement is
*direction index → angle → sine*, and `dp $02` in the unit struct is a compass
direction 0-7.

The table is exactly eight entries: the next two words are `$2C22` and `$02DD`,
which are not angles.

## The interrupt vectors — and why `brk`/`cop` reasons are never real

Native-mode vectors at `$00:FFE4`:

| Vector | Target | |
|---|---|---|
| COP | `$00:829E` | **`RTI`** — one byte |
| BRK | `$00:829F` | **`RTI`** |
| ABORT | `$00:82A0` | **`RTI`** |
| **NMI** | `$00:81D5` | `Nmi_Handler` |
| IRQ | `$00:0000` | unused |

Emulation-mode: RESET → `$00:8032`, everything else `$0000`.

`$00:829E`-`$00:82A0` are three consecutive `$40` bytes. COP, BRK and ABORT are
each a bare `RTI` that returns immediately — **the game never uses any of
them.**

So in this ROM a `brk_at_*` or `cop_at_*` reason in the manifest is never game
behaviour: a game whose BRK handler is one `RTI` does not execute BRK
deliberately, and such a reason is the decoder walking off the rails (the
sampled sites land mid-instruction).

`Nmi_Handler` (`$00:81D5`) reads `$4210` to acknowledge, increments the frame
counter at `$0000` — the same counter `Unit_BlinkTargetMarker` masks against —
and tests bit 7 of `$0001`.

## Talking to the SPC700 at run time — `$2143` and the toggle protocol

Once `Spc_UploadBlocks` has handed the driver over, the game asks for sounds by
writing one byte to `$2143`. Five identical routines sit consecutively at
`$00:C743`, `$10` bytes apart, one per sound id:

```asm
PHP / SEP #$20
LDA #$08 / CMP $2143 / BNE + / INC A     ; already there? send id+1 instead
+ STA $2143 / PLP / RTS
```

| Routine | id |
|---|---|
| `Sfx_Play18` `$00:C743` | `$18` |
| `Sfx_Play0E` `$00:C753` | `$0E` |
| `Sfx_Play08` `$00:C763` | `$08` |
| `Sfx_Play0A` `$00:C773` | `$0A` |
| `Sfx_Play04` `$00:C783` | `$04` |

The `CMP / INC A` is the interesting part. The SPC700 driver polls the port and
reacts to a **change**, not to a value, so asking for the same sound twice in a
row would go unheard. Writing `id + 1` when `id` is already sitting there
guarantees a transition, and the driver evidently treats the two as the same
cue. That is why the ids in the table are all even and spaced apart — each one
owns its successor as a spare.

Two more sites use the same protocol inline with their own ids: `$00:B5AE`
sends `$0A` and `$00:B5DE` sends `$08`, and `$00:B610` sends `$03` when `X` has
reached `$4B`. `Mode05_Communication` sends `3` and
`Mode15_ArbitrateOrEndStage` sends `$85` to `$2140`, the music port.

### The port the game actually uses in play

The five fixed routines are the menu sounds. During a stage the sender is
`Apu_SendCommandRoundRobin` (`$02:9F7E`), and it spreads its writes across
three ports:

```asm
LDA $001248 / INC A / CMP #$03 / BCC + / LDA #$00
+ STA $001248 / TAX
PLA / CMP $002141,X / BNE + / INC A      ; the same toggle, per port
+ STA $002141,X
```

`$00:1248` cycles 0, 1, 2 so consecutive requests land on `$2141`, `$2142` and
`$2143` in turn — several sounds asked for in one frame do not overwrite each
other, and each port still carries the "increment when unchanged" rule.

Its six callers are all in the unit update path: `Entities_UpdateTargets`,
`Unit_StepState` and `Unit_AcquireTarget`. So this is the sound of things
happening on the board.

## The SPC700 upload — `$00:D305`

`Spc_UploadBlocks` sets `DP = $2140`, so the four APU ports become `dp $00`-
`dp $03`, and then runs the standard Nintendo IPL handshake:

```asm
LDA #$BBAA / CMP $00 / BNE -      ; wait for the IPL to say it is ready
LDY $0002,X / STY $02             ; destination address -> ports 2/3
LDA #$CC ...  STA $01 / STA $00   ; kickoff
CMP $00 / BNE -                   ; wait for the echo
loop:
  LDA $0000,X / STA $01           ; data byte -> port 1
  XBA / STA $00                   ; counter -> port 0
  ...                             ; wait for the echo, repeat
```

Blocks carry a length and a destination in their header, so one call uploads a
whole sequence of them.

### The five music sets — `Music_LoadTrack` (`$02:D8C3`)

`Music_LoadTrack` takes a set number in A, 1 to 5 (0 does nothing), and
returns at once when that set is already in (`$1D02`). Otherwise it uploads the
set through `Spc_UploadBlocks`, starts the driver with the set's own command
byte, and sends `$81` or `$82` for the SOUND option's stereo or mono (`$1D06`).
Its table at `$02:D91C` is four bytes an entry -- source address, bank,
command:

| set | source | command | loaded by |
|---|---|---|---|
| 1 | `$18:8000` | `$84` | the attack and ICBM screens: `Frame_PresentAndDrain`, `Frame_PresentAndDrain2`, `Icbm_LoadLaunchView` |
| 2 | `$19:A000` | `$85` | the reset before the intro, the title, the OPERATION screen, stages 1-5 (`BaseDeploy_LoadScreen`); the attack map and the between-stage screen load it unless set 2 or 4 is in |
| 3 | `$1A:C000` | `$83` | GAME OVER (`Mode15_ArbitrateOrEndStage` with `$80 = $11`), and `Title_StartOrPassword` when it sets `$82` to 4 |
| 4 | `$1B:E000`, running on into `$1C` | `$85` | stages 6-20 (`BaseDeploy_LoadScreen`) |
| 5 | `$1D:8000` | `$83` | the last stage won (`Mode15_ArbitrateOrEndStage`, `$00:88BE`) and `Ending_LoadScreen` (`$00:B24E`) |

So every set has a loader, and banks `$18`-`$1D` are all music; a capture that
never wins the last stage never reads `$1D`. The boot uploads set 2 itself,
straight from `$19:A000` (`Boot_LoadLogoScreen`), before anything calls
`Music_LoadTrack`.

### What each song id plays

Inside a set a song is one byte to `$2140`. `tools/song_census.py` sends every
id of every set from silence and records the DSP's output (the method is in
its docstring). Ids 0 and 6-47 are silent in all five sets; the rest:

| set | id | what it is | sent by |
|---|---|---|---|
| 1 | 1 | a song, looping | `Frame_PresentAndDrain` |
| 1 | 2 | a song, looping | `Frame_PresentAndDrain2`, `Icbm_LoadLaunchView` |
| 2 | 1 | a jingle, 0.6 s; over music it ends the music | `Boot_AnimateLogo` (the namco logo), `Mode11_LoadLandingView` (a robot landing, stages 1-5) |
| 2 | 2 | a song, looping | the stages 1-5 (`BaseDeploy_LoadScreen`, `Mode07_StartPage`) |
| 2 | 3 | a song, looping | OPTIONS, the briefing, the communication, the attack map, between stages |
| 2 | 4 | fades the playing song out over 1.6 s; from silence nothing | `Title_ParallaxEase` |
| 3 | 1 | a song, looping | the intro, after 600 frames on the title without a choice (`Title_StartOrPassword`) |
| 3 | 2 | a song, 8.4 s, not looping | GAME OVER (`Mode15_ArbitrateOrEndStage`) |
| 4 | 1 | a jingle, 0.7 s, not set 2's | `Mode11_LoadLandingView` (a robot landing, stages 6-20) |
| 4 | 2 | a song, looping | stages 6-13 |
| 4 | 3 | set 2's song 3 again | as in set 2 |
| 4 | 4 | id 1's jingle, byte for byte | nothing -- the title's fade is set 2's |
| 4 | 5 | a song, looping | stages 14-20 |
| 5 | 1 | a song, looping | the last stage won (`Mode15_ArbitrateOrEndStage`, after `$85`) |
| 5 | 2 | a song, looping | the epilogue (`Scene3_P7_Load`) and the ending (`Ending_LoadScreen`) |

**No music in the ROM is unused.** Every song of every set is sent somewhere
in its own set; the only id never sent where it sounds is set 4's 4, which is
a copy of the jingle at set 4's 1. Bytes of `$80` and up on `$2140` are driver
commands, not songs: each set's start command from the table, `$81`/`$82` for
stereo and mono, `$85` after set 5 is loaded, `$8F` in `Ending_FadeOut`.

## Bank `$03` is a two-level scene engine

`Scene0_StepDispatch` (`$03:85EA`) is the head, and it starts by offering a way
out:

```asm
PHP / LDA $18 / BIT #$1000 / BEQ +      ; Start, newly pressed
INC $84 / INC $84 / BRA done            ; one entry on: this scene's own exit
+ PHK / PLB / LDX $86 / PER / JMP ($8604,X)
```

The eight entries at `$03:8604` are handlers, and **every one of them is itself
a dispatcher on `$88`**:

| `$86` | handler | steps on `$88` |
|---|---|---|
| 0 | `$03:8614` | 12 |
| 1 | `$03:88EE` | 6 |
| 2 | `$03:8AC6` | 9 |
| 3 | `$03:90A4` | 8 |
| 4 | `$03:932A` | 8 |
| 5 | `$03:973B` | 9 |
| 6 | `$03:9AB7` | 9 |
| 7 | `$03:9CB3` | 8 |

Sixty-nine steps in eight groups, plus a skip key.

Every level of the machine has the same shape, which reading scene 0's phase 0
makes plain. Its twelve steps run setup, load, hold, three animation frames at
`$0C:F8A7`, `$0C:F9A7` and `$0C:FAA7` -- consecutive `$100`-byte blocks, held
200, 300 and 192 frames -- more holds, an overlay, and then:

```asm
Scene0_P0_End   STZ $88 / STZ $8A / STZ $8C / STZ $8E / INC $86 / INC $86 / RTS
```

which is exactly what a scene exit does one level up with `$86` through `$8E`
and `$84`. **Each level ends by clearing the level below it and advancing
itself**, so the same six-register file serves all three nesting depths.

Six of scene 0's eight phases were read step by step, and every one of
them ends on that exact instruction sequence. Phase 4 also calls
`MapRecords_ClearAll` before it.

The phases divide by technique rather than by content:

| Phase | What its steps do |
|---|---|
| 0 | a slideshow — three `$100`-byte frames held 200, 300 and 192 frames |
| 1 | one decompress, then three steps drawing the same sprite pair |
| 2 | two steps that call `Script_Step` and drive a horizontal scroll |
| 3 | a table walk at `$03:921B`, uploading `$0180` words per entry |
| 4 | **Mode 7** — two steps calling `Mode7_SetRotationMatrix` with a ramping scale |
| 5 | a two-frame sprite alternation, `$0251` and `$0252` |
| 6 | a three-frame sequence, `$0263` to `$0265`, over a `$026C` backdrop |
| 7 | a four-frame cycle, `$026F` to `$0272`, selected by `EOR #$0003` |

### The whole machine in four lines

With all eight phases read, the advance rule is the same instruction shape at
every depth, and only the register moves:

```asm
end of a step    INC $88 / INC $88                              ; next step
end of a phase   STZ $88..$8E / INC $86 / INC $86               ; next phase
end of a scene   STZ $86..$8E / INC $84 / INC $84               ; next chain entry
a chain exit     STZ $86..$8E / then INC $82, or INC $84 twice,
                                or $84 = $FFFF to stop
```

`Scene0_P7_End` is the third line — the last step of the last phase, which
clears everything below the scene and moves `$84` on to scene 0's exit. Nothing
in this machine ever jumps; each level only clears the level under it and adds
two. What the region calls says
what the steps are made of — over `$03:8600`-`$9D00` there are 29 calls to
`DecompressToVram`, 20 to `Oam_DrawSpriteList`, nine to `Palette_Enqueue`, and
a handful each of `Dma_VramUpload`, `Dma_CgramUpload`, `Dma_VramFill`,
`Trig_Sin`, `Trig_Cos` and `Math_SignedMul16`. Each step loads its own graphics
from banks `$0B`-`$0E` into VRAM `$0000`, `$2000` or `$7000`, sets a palette
and draws sprites; the trig and the signed multiply are rotation.

That is the shape of an animated cutscene, and the skip key supports it.

### Seven of these, chained by `$84`

`$03:85EA` is not alone. The 14-entry dispatch on `$84` at `$00:DC07` alternates
between **seven scene runners** and **seven scene exits**, and each runner is a
five-byte stub that jumps into one of bank `$03`'s seven `$86` dispatchers —
one for one, with none left over:

| `$84` | runner | engine | groups | plays |
|---|---|---|---|---|
| 0 | `Scene0_Run` | `$03:85EA` | 8 | the attract intro, mode 2 |
| 2 | `Scene1_Run` | `$03:B8A7` | 10 | the communication: modes 5 and 21 |
| 4 | `Scene2_Run` | `$03:A766` | 7 | the attack map, from `Mode09_Body` |
| 6 | `Scene3_Run` | `$03:BE08` | 15 | the epilogue after the last stage, mode 16 |
| 8 | `Scene4_Run` | `$03:C60F` | 6 | GAME OVER, mode 17 |
| 10 | `Scene5_Run` | `$03:9EC3` | 19 | between stages, mode 16 |
| 12 | `Scene6_Run` | `$03:C718` | 7 | UNIT DATA, mode 22 |

**A scene's phase list is a sequence, not a set.** Scene 5 has nineteen
entries and only fifteen distinct handlers: `$03:A183` is its phases 4 and 15,
`$A2C9` its 7 and 9, `$A52B` its 10 and 17, `$A534` its 11 and 18. The scene
runs a sub-sequence, comes back, and runs it again.

**Three of the seven scenes use Mode 7.** Scene 0 in its phase 4, scene 3 in
phases 10 to 12 — which zero `$211B` and `$211E` first, then call
`Mode7_SetRotationMatrix` twice with a scale ramping to `$00C0` — and scene 5
through `Mode7_ZoomRampDown`. Scene 3's phase 14 also turns colour maths off
with `STZ $212D` on the way out.

**Scene 5 is the between-mission screen.** Its phases are
`VictoryText_MsgStep`, `Mode7_ZoomRampDown`, a `Trig_Cos` step, and — at
phase 13 — `Stage_LoadAssetsForStage`. A map, a Mode 7 zoom onto it, and then
the next stage's assets being loaded is exactly the screen a player sees
between missions.

**Scenes share phase handlers.** Scene 2 and scene 6 point at the same four
addresses — `$03:A839`, `$A963`, `$AA24` and `$B874` — as their phases 1, 2, 3
and 5. Only the setup and the end differ. That is why those four sit far from
the rest of either scene's code and interleaved with other scenes': the
dispatch table is what groups a scene, not adjacency in the ROM, and a handler
can belong to more than one.

The odd entries are the exits, and they share a shape:

```asm
SEP #$20 / LDA #$8F / STA $0300      ; forced blank through the INIDISP shadow
STZ $035C / REP #$20
STZ $86 / STZ $88 / STZ $8A / STZ $8C / STZ $8E
```

then each decides where to go. `Scene0_Exit` also clears `$84` and calls
`MapRecords_ClearAll`, which makes it the hard cut between phases; `Scene2_Exit`
through `Scene4_Exit` do `INC $82` and two `INC $84`, stepping the outer mode
and landing on the next runner; `Scene5_Exit` steps `$82` alone; `Scene1_Exit`
and `Scene6_Exit` write `$FFFF` to `$84` to end the chain.

So `$82` is an outer mode counter and `$84` `$86` `$88` `$8A` `$8C` `$8E` are a
nested state register file that every exit clears together. All six have a
role:

| | |
|---|---|
| `$84` | which entry of the `$00:DC07` chain — runner or exit |
| `$86` | which phase inside the scene |
| `$88` | which step inside the phase |
| `$8A` | a scene counter; `Script_Step` uses it as the cursor into its 4-byte table, but steps such as `Scene0_P0_Hold32` count it down as a plain delay |
| `$8C` | a scene counter; `Script_Step`'s frame countdown |
| `$8E` | the scene parameter two modes use to tell one scene from another |

**In the scene chain every one of these registers is a byte offset, not an
index.** Each is used as `LDX $8x / JMP (table,X)`, so advancing one table entry
costs two `INC`s, and the ROM does exactly that — bank `$03` has 116 `INC $86` sites against a
single `STA $86`, and 122 `INC $88`, almost all in adjacent pairs.

That fixes the reading of the skip key. `INC $84 / INC $84` moves **one entry**,
and from a runner the next entry is that scene's own exit — so Start ends the
current scene early rather than jumping past it. The exits then advance one
entry of their own, which lands on the next runner. The chain is
run, exit, run, exit. `Mode22_UnitData` setting `$84 = $18` for entry 12 is
the check that `$84` is a byte offset here.

The distinction is per-dispatcher, not per-address. `Mode13_StateDispatch`
(`$02:C560`), under mode 13, reads **the same `$84`** with `LDA $84 / ASL A /
TAX` — as an index. Whether `$84` holds an index or an offset depends on which
screen is running, so the shift in the dispatcher is the only thing that says
which.

### Who plays them

The chain's head is `SceneChain_Run` (`$00:DBE2`):

```asm
PHP / PHD / PHB / REP #$30 / PHK / PLB
LDA #$0000 / TCD                  ; DP = 0, so $84.. are the WRAM state file
LDX #$0000 / STX $34 / STX $36
LDA #$0080 / JSL Oam_ParkEntries
LDX $84 / PER / JMP ($DC07,X)
```

and its callers settle what this engine is — **not** the intro in particular:

| Caller | |
|---|---|
| `Mode05_Communication` `$00:87CF` | the enemy's message before a stage |
| `Mode22_UnitData` `$00:874B`, `$00:8780` | twice, UNIT DATA |
| `Mode16_StageClear` `$00:87E6`, `$00:8839` | twice |
| `ScreenMode_Dispatch` `$00:8715` | |
| `Intro_PlayScene` `$00:9890` | the attract intro, scene 0 |

So the seven scenes are a **shared animated-sequence player**, and `$84` picks
which sequence a screen wants. That the attack map and the weapon menu draw on
the same seven engines as the title screen explains why the group counts vary
so widely — 6 steps for one, 19 for another — and why the exits differ in
whether they end the chain, step the outer mode, or jump to the next scene:
each screen uses a different path through the same table.

`Mode02_Intro` is *not* among the callers. It reaches bank `$03` only through
`MapRecords_ClearAll` (`$03:80D4`).

### `$84` is a byte offset, and the callers say which scene is which

Each caller writes `$84` before running the chain, and `$84` indexes
`$00:DC07` **in bytes**, so the value is twice the entry number:

```asm
Mode05_Communication  LDA #$0003 / STA $2140     ; music command, APU port 0
                      LDA #$0004 / STA $84       ; entry 2 -> scene 1, $03:B8A7
                      LDA #$0000 / STA $8E
Mode21_PlayScene1     LDA #$0004 / STA $84       ; the same scene
                      LDA #$0002 / STA $8E       ; but $8E = 2
Mode22_UnitData       LDA #$0018 / STA $84       ; entry 12 -> scene 6, $03:C718
```

Two modes running scene 1 and differing only in `$8E` make `$8E` a parameter to
the scene rather than more state. All three latch on `$B8` — `LDA $B8 / BNE
skip / DEC $B8` sets up on the first frame only and skips thereafter — and all
three then test the result the same way:

```asm
LDA $84 / INC A / BNE not_done      ; $FFFF means the chain ended
```

which confirms from the caller side the `$84 = $FFFF` sentinel that
`Scene1_Exit` and `Scene6_Exit` write.

## The screen-mode state machine — `$80` and its table

`ScreenMode_Dispatch` (`$00:8665`) is the whole of it:

```asm
PHP / REP #$30 / PEA $0000 / PLD / PHK / PLB
JSR $8C21                    ; read the controller
LDA $80 / ASL A / TAX        ; $80 is the mode register
SEP #$20 / PER / JMP ($8683,X)
JSL $009776
```

So `$80` holds the current mode and every handler switches by writing a new
value into it — `STA $80` for a jump, `INC $80` for the next one in sequence.
`SEP #$20` before the `JMP` is why every handler enters at `m1x0`.

### Two arbiters share one priority chain

Modes 8 and 15 both choose the next mode from the same pending flags, in the
same order, and differ only in what they fall back to:

```asm
LDA #$0012 / LDX $0FC0 / BNE take     ; -> mode 18
LDA #$000D / LDX $1100 / BNE take     ; -> mode 13
LDA #$000B / LDX $1204 / BNE take     ; -> mode 11
```

`Mode08_ArbitratePending` then adds two more, each cleared as it is taken:

```asm
LDA #$0015 / LDX $1D62 / STZ $1D62 / BNE take    ; -> mode 21
LDA #$0016 / LDX $1D64 / STZ $1D64 / BNE take    ; -> mode 22
LDA #$0009                                        ; fallback
take: STA $80 / STZ $88
```

`Mode15_ArbitrateOrEndStage` stops after the first three and falls back to mode
7. When nothing is pending it asks `$00:CD4C`, which answers in X and Y, and
picks the scene that ends the stage:

| `$00:CD4C` | stage `$1D00` | next | scene | |
|---|---|---|---|---|
| X = 0 | below 19 | mode 16 | 5 (`$84 = $14`) | between stages, then the next one |
| X = 0 | 19, the last | mode 16 | 3 (`$84 = $0C`) | music 5; the epilogue, then the ending |
| X != 0, Y = 0 | | mode 17 | 4 (`$84 = $10`) | GAME OVER, then mode 1 |

Each of the three first calls `$03:80D4` and clears `$82`, which the scene's
exit sets again to tell mode 16 or 17 it is done. Scene 3 was read off save
state 6, which sits in it; scene 4 by poking mode 17 and `$84 = $10` into
save state 1.

So `$0FC0`, `$1100`, `$1204`, `$1D62` and `$1D64` are pending-work flags, each
with a mode that services it, and the arbiters are the scheduler. The two
that are cleared on being taken are one-shots; the three that are not are
presumably cleared by the mode that services them.

### What sets the pending flags

| Flag | Mode | Written by |
|---|---|---|
| `$1204` | 11 `Mode11_RobotControl` | `Marines_CollectSortie` (`$02:ACB9`) and `Ai_BuildAttackQueue` (`$02:E0F6`) |
| `$1D62` | 21 `Mode21_PlayScene1` | `Ai_EvaluateConditions` (`$02:DF16`) |
| `$1D64` | 22 `Mode22_UnitData` | `UnitDeploy_MoveAndSelect` (`$00:C588`) |
| `$1100` | 13 `Mode13_SubDispatch` | `Mode10_ComputeSortie`, `Records_MarkNearUnit`, `Frame_PresentAndDrain` |
| `$0FC0` | 18 `Mode18_IcbmStrike` | `Sortie_CollectIcbm` (`$02:D1FA`) and `Ai_BuildAttackQueue` (`$02:E04B`), both `STA $0FC0,Y` |

`$1204` is the one worth pausing on: the player's sortie and the AI's attack
queue increment **the same counter**, so both sides' attacks go into one queue
that mode 11 drains. And `$1D62` being set by `Ai_EvaluateConditions` means the
AI's reactions are what queue scene 1 — the same scene the title screen plays,
distinguished only by `$8E`.

`$0FC0` sits inside the AI work area at `$7E:0F00`, which several routines
address through `DP`, so the absence of an absolute writer is not evidence that
nothing writes it.

### The scenes carry their text as pixels

A player comparing language versions reports that every one of these screens
has text on it and that the text differs between them. The code agrees, and
says how: **bank `$03` calls `Text_QueueString` exactly zero times** across all
`$8000` bytes, while calling `DecompressToVram` 62 times. The scene engine
never composes a string. Whatever wording appears on these screens is drawn
into the compressed graphics in banks `$0B`-`$0E`, which is why localising them
meant redrawing images rather than swapping a string table.

### What can and cannot be concluded about reachability

Every write to `$80` in the ROM goes through direct-page addressing — there is
no `STA $0080`, `STA $000080` or `STA $7E0080` anywhere. Collecting the
`LDA #imm / STA $80` pairs across all 48 banks, plus the arbiters' computed
stores, gives modes **1, 3, 7, 9, 11, 13, 15, 16, 17, 18, 21, 22 and 23** as
directly targeted.

That is *not* the set of reachable modes, and it would be a mistake to read it
as one — mode 5 is the title screen and is not in it. The rest are reached by
`INC $80`, and the eight sites that do it are mostly **shared helpers** rather
than the mode handlers themselves:

```
$00:86B5   $00:87E1 Mode05   $00:8948 mode 14   $00:8A87 Mode01
$00:9882 fn_009873   $00:A303 fn_00a2ec   $00:A677 fn_00a668   $00:8BA4 mode 3
```

A mode that ends by calling one of those advances to its successor without ever
naming it. So the transition graph cannot be closed from the writes alone, and
no mode is called unreachable here on that basis.

### The loop closes through the ending

`Mode15_ArbitrateOrEndStage` has one more branch:

```asm
LDA $1D00 / CMP #$0013 / BCC +        ; the last of the twenty stages
LDA #$0005 / JSL $02D8C3
LDA #$0085 / STA $2140                ; music command $85
```

and `$00:8810`, inside `Mode16_StageClear`, is what advances the stage and
sends the game to mode 23 when stage + 1 reaches 20. `Mode23_Ending`
(`$00:87A1`) runs `$00:AEB5` and then writes `$80 = 1`, and
`Mode01_ResetForIntro` clears the records and does `INC $80` into
`Mode02_Intro`. That is the attract loop: ending, reset, intro, title.

### The modes

| | | |
|---|---|---|
| 0 | `Mode00_Boot` | one `JSL` to `Boot_StateDispatch` |
| 1 | `Mode01_ResetForIntro` | clears records, then mode 2 |
| 2 | `Mode02_Intro` | |
| 3 | `Stage_LoadAndInit` | |
| 4 | `Mode04_OperationScreen` | OPERATION screen, Bowman's briefing |
| 5 | `Mode05_Communication` | the enemy's message; plays scene 1 |
| 6, 7 | `Mode06_BaseDeployment`, `Mode07_UnitDeployment` | |
| 8 | `Mode08_ArbitratePending` | scheduler, falls back to 9 |
| 9 | `Mode09_AttackMap` | |
| 10 | `Mode10_ComputeSortie` | runs `Marines_CollectSortie`, returns to 7 |
| 11 | `Mode11_RobotControl` | serviced from `$1204` |
| 12 | `Mode12_AnimateIdle` | |
| 13 | `Mode13_SubDispatch` | serviced from `$1100` |
| 14 | `Mode14_AnimateThenAdvance` | |
| 15 | `Mode15_ArbitrateOrEndStage` | scheduler, falls back to 7 |
| 16 | `Mode16_StageClear` | scene 5, or scene 3 after the last stage; advances the stage |
| 17 | `Mode17_SceneAndSetup` | scene 4, GAME OVER, then mode 1 |
| 18 | `Mode18_IcbmStrike` | the ICBM strike, serviced from `$0FC0` |
| 19 | `Mode19_AnimateIdle` | |
| 20, 21 | `Mode20_PlayScene`, `Mode21_PlayScene1` | scene users; 21 is an enemy call |
| 22 | `Mode22_UnitData` | UNIT DATA, scene 6 |
| 23 | `Mode23_Ending` | back to mode 1 |
| 24 | `Mode24_Nop` | an `RTS`; never dispatched |

Modes 0 to 24 are all named. Whether there is a 26th entry is not decided by
the bytes -- `E6 80` is `$80E6` as a word and `INC $80` as code -- and
nothing reaches mode 24 or 25 to find out. The ending's own sub-modes are in
[SYMBOL_MAP.md](SYMBOL_MAP.md#the-ending-mode-23-and-its-sub-modes).

## Which joypad bit is which button — `$00:8248`

See [RAM_MAP](RAM_MAP.md#input). The mirror pair is stored in hardware order,
so a 16-bit `LDA $18` gives B, Y, Select, Start and the D-pad in bits 15-8 and
A, X, L, R in bits 7-4. Under that reading the scene head's `BIT #$1000` is
**Start** — the conventional skip key — `BaseDeploy_FrameStep` uses A to
advance and B to go back, and `$00:A1FB`'s `BIT #$2C00` is Select, Up and Down.
