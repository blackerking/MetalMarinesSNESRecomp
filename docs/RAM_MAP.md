# Metal Marines RAM Map

SNES WRAM: 128KB at banks `$7E`-`$7F`. Direct page and stack live in the
first 8KB (`$7E:0000`-`$7E:1FFF`), mirrored at `$00`-`$3F:0000-1FFF` — so
`$000010`, `$7E0010` and `dp $10` (with `D=0`) are the same byte, and this
document uses whichever form the accessing code uses.

Routine addresses live in [SYMBOL_MAP.md](SYMBOL_MAP.md).

**How much of WRAM this covers** is measured, the way
`tools/decomp_status.py` measures routines: `tools/ram_xref.py` walks every
compiled routine and lists each WRAM address an absolute or long operand
names, who reads and writes it, and whether a doc explains it -- undocumented
ones first, by how many routines use them, with the nearest documented base
when one is a few bytes below. **Every address the compiled original names is
explained here**: 464 of 464 on the unified tier, 456 of 456 on stock, and
538 of 538 on the Enhanced tier, whose own variables have a section below. With
direct page counted as well (`--dp`, with the caveat below): 516 of 516, 511 of
511 and 588 of 588.
`--addr 0fc4` lists every site of one address. Direct-page operands are left
out unless asked for (`--dp`), for the reason in the warning below, and so is
an indexed absolute below `$0100` (`--fields`): with X holding a struct's
address, such an operand is the struct's field offset, not page 0.

> **Warning about direct page.** `D` is not always 0. `dp $18` under
> `D=$1300` is `$1318`, something entirely unrelated. Always confirm `D` (it's in
> `MM_ADDR_TRACE` output) before trusting a direct-page reading. Routines
> called with a struct in D -- the record code under `D = $1C00`, the unit
> code under `PHX / PLD` -- read `dp $00`-`$3F` as that struct's fields, which
> is why `ram_xref.py --dp` shows `dp $04` and `dp $06` in `Build_SetDeadline`
> and `Flak_Hit`: x and y of whatever D points at.

## Input

| Address | Size | Status | Description |
|---|---|---|---|
| `dp $10` | 1 | Verified | Raw held-state mirror of `$4218` = **JOY1L**: A, X, L, R in bits 7-4, and a **low nibble that is unconnected on real hardware and reads 0 forever**. Written every frame by `00:8248`. |
| `dp $11` | 1 | Verified | Raw mirror of `$4219` = **JOY1H**: B, Y, Select, Start, Up, Down, Left, Right in bits 7-0. `$08` = Up. |
| `dp $18` | 1 | Verified | Edge-detected ("just pressed") mirror of `$10`. True single-shot: does *not* repeat while held. |
| `dp $19` | 1 | Verified | Edge mirror of `$11`, same layout. |
| `dp $12` | 1 | Verified | Pad 2's JOY2L, `$421A`, held -- the same copy loop. The original never reads pad 2; the Enhanced hack's versus mode does (`Vs_P2InputAsP1`). |
| `dp $13` | 1 | Verified | Pad 2's JOY2H, `$421B`, held: player 2's D-pad for `Vs_P2BaseDeploy_MovementDispatch`. |
| `dp $1A` | 1 | Verified | Pad 2's edge mirror of `$12`. |
| `dp $1B` | 1 | Verified | Pad 2's edge mirror of `$13`: player 2's D-pad steps in `Vs_P2UnitDeploy_MoveAndSelect`. |
| `dp $1F` | 1 | Note | Edge mirror of `$421F` — a controller port that **does not exist** on real hardware (only ports 1-2 are wired), so it is unused scratch. |

`00:8248` settles the layout, because it is a plain eight-byte copy of the
hardware block:

```asm
LDA #$01 / BIT $4212 / BNE -          ; wait for auto-joypad
LDX #$0007
loop: LDA $4218,X / PHA
      EOR $10,X / AND $01,S / STA $18,X    ; newly pressed
      PLA / STA $10,X                       ; held
      DEX / BPL loop
```

`$10,X` takes `$4218,X` for X = 7 down to 0, so `dp $10` is `$4218` and
`dp $11` is `$4219`, in hardware order. **A 16-bit `LDA $18` therefore has
JOY1L in its low byte and JOY1H in its high byte** — the reverse of the word a
16-bit read of `$4218` would give:

| 15 | 14 | 13 | 12 | 11 | 10 | 9 | 8 | 7 | 6 | 5 | 4 | 3-0 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| B | Y | Select | Start | Up | Down | Left | Right | A | X | L | R | dead |

Every single-bit branch in the ROM reads sensibly against this and only this
arrangement: `BIT #$1000` is Start (the cutscene skip), `#$0080` is A and
`#$8000` is B (advance and back), `#$8080` is "A or B held" (fast cursor
repeat), and `$00:A1FB`'s `#$2C00` is Select, Up and Down.
`AttackMap_DirTest_{R,L,D,U}` read `LDA $10` (16-bit) with
`BIT #$0100/0200/0400/0800` for Right, Left, Down and Up -- bits 8 to 11, the
high byte, `$11` mirroring `$4219`.

| `$7E1000/1001` | 2 | Verified | **Held** state: `Input_ProcessEdgesAndRepeat` (`00:8C21`) copies `dp $10`/`$11` as a word, so `$1000` is JOY1L and `$1001` JOY1H -- the 16-bit layout above. `$1001` holds the D-pad (its low nibble is Right, Left, Down, Up) and B, Y, Select, Start; `BaseDeploy_MovementDispatch`, `Camera_ScrollFromDpad` and `Input_DpadToDirection` read it. Only the low nibble of `$1000` is dead. |
| `$7E1002/1003` | 2 | Verified | Rising edge of that word, `current AND (current XOR previous)`. Fires **once on press only** — never re-pulses on auto-repeat. |
| `$7E1004/1005` | 2 | Verified | The *effective* trigger: the same edge, and on every auto-repeat tick (`00:8C4D`) every button still held, again. `$1005` is its D-pad byte, which `UnitDeploy_MoveAndSelect` and `Robot_MovementFromInput` read; `$1004` is A/X/L/R. |
| `$7E1006` | 1 | Verified | Auto-repeat countdown: 16-frame initial delay, then every 12 frames. |

`00:8C21` is a plain 16-bit copy of `dp $10`; `tools/ram_xref.py --addr 1001
1005` lists the readers of the D-pad bytes.

## Screen / mode state

| Address | Size | Status | Description |
|---|---|---|---|
| `dp $80` | 1 | Verified | Top-level screen mode, dispatched each frame by `ScreenMode_Dispatch` through the table at `00:8683` -- 26 entries, modes 0 to 24 named in [SYMBOL_MAP.md](SYMBOL_MAP.md). Among them **6** base deployment, **7** the battlefield, **9** the attack map, **11** the Metal Marines' operation, **13** a missile, **18** an ICBM. |
| `dp $84` | 1 | Verified | Sub-mode, the next level: mode 7's `00:B77C` table (sub-mode 1 unit placement), mode 11's 13-entry table at `02:8B97` (entry 6 the operation itself) and so on per mode. |
| `dp $89` | 1 | Verified | `$88`'s high byte as a counter of its own: on Bowman's briefing screen `$88` picks his sprite and `$89` counts the 20 frames to the next (`Briefing_AnimateSprite`); `Scene2_CoordWrap` reads it too |
| `dp $8A` | 2 | Verified | the running state's pointer or value: scene 5's camera-script pointer, and whatever the other states keep there -- `Script_Step`, `Sortie_TakeOff`, `Mode7_ZoomRampDown` and `Robot_LandingAskStart` among its users |
| `dp $8C` / `dp $8E` | 2 + 2 | Verified | the running state's counters -- frames held, timeouts, a choice. `$8E` alone is touched by 74 routines: the title's 600-frame timeout, OPERATION's ADVICE/START choice, the ending's 164-frame fade, scene 1's script pick; `$8C` counts down scene 5's script entries |
| `dp $8D`, `dp $8F` | 1 + 1 | Verified | their high bytes, read alone: `Briefing_ShowPicture` waits for `$8F` to reach `$20` |

The levels below `$80` are the running mode's own: leaving a mode clears them,
`Ending_Leave`, `Briefing_Leave` and `Operation_Leave` all zero `$84`-`$8F`
before `INC $80`, and `Icbm_NextInQueue` zeroes `$84`-`$8A`. `dp $82`, `$86`
and `$88` are listed [below](#explained-in-other-documents).

| Address | Size | Status | Description |
|---|---|---|---|
| `$7E1D00` | 1 | Mapped | Stage/mission number. Indexes the remap table `03:B9FD`, which selects which asset pair `03:BA11` loads. |
| `$7E1D68` | 2 | Verified | The title menu's choice: 0 START, `$FFFF` PASSWORD. `Title_StartOrPassword` flips it on Up, Down or Select with `LDA $1D68 / CMP #1 / SBC $1D68` -- the carry makes that C - 1, so 0 becomes `$FFFF` and `$FFFF` becomes 0, not 1 - x. `Title_FadeAndBranch` branches on zero or not, and `Options_RowExit` clears it on the way back. |

## Mission state

| Address | Size | Status | Description |
|---|---|---|---|
| `$7E124A` | 2 | Verified | **Mission timer, in frames.** Decrements exactly once per frame; read 3399 on a save state whose HUD showed `56 SEC` (3399/60 = 56.6). Found by dumping WRAM across frames 0/200/400/600 and looking for a strictly-monotonic value. Freezing this stops the mission clock — it's the cheat menu's "freeze mission timer". |
| `$7E040A` | 1 | Verified | Seconds figure **derived** from `$124A` for display (counted 55,54,53,52,51 across frames 0/60/120/180/240). Freezing this alone stops the on-screen number while the mission still runs out, so it's the wrong target for a cheat. |

## Resources (from published Game Genie codes)

They come from **decoding published Game Genie codes**, which is stronger
evidence than a memory search — the code tells you which instruction the
cheat alters, and the surrounding disassembly then names the field.

`00:D160` is the resource-accrual routine, run on the strategic screen:

```
00:D162  TXA; SEC; ADC $1DA8; CMP #$2710; BCC +3; LDA #$2710; STA $1DA8
00:D172  TYA; SEC; ADC $1DA0; CMP #$2710; BCC +3; LDA #$2710; STA $1DA0
00:D198  TXA; SEC; ADC $1DAA; CMP #$2710; BCC +3; LDA #$2710; STA $1DAA
00:D1A8  TYA; SEC; ADC $1DA2; CMP #$2710; BCC +3; LDA #$2710; STA $1DA2
```

The "instant maximum" codes blank a `BCC` operand so `LDA #$2710` always
runs; the "enemy always has 0" codes rewrite a `STA` (`$8D`) as `STZ`
(`$9C`). That identifies the four *stores*, which is all the codes can tell
you:

| Address | Size | Status | Field |
|---|---|---|---|
| `$7E1DA0` | 2 | Verified | **Player war funds** — HUD row 1; `DD25-04AD` blanks the `BCC` at `00:D17A` |
| `$7E1DA2` | 2 | Verified | **Player energy** — HUD row 2; `DD28-0D0D` blanks the `BCC` at `00:D1B0` |
| `$7E1DA8` | 2 | Mapped | **Enemy war funds** — `BA21-07AD` turns `STA $1DA8` into `STZ`; paired with `$1DA0` by the routine |
| `$7E1DAA` | 2 | Mapped | **Enemy energy** — `BA2C-0F0D` does the same to `STA $1DAA`; paired with `$1DA2` |

`$2710` (10000) is the game's own cap on all four.

The same routine, `Resource_TickBothSides` (`$00:D14C`), keeps a clock beside
them: `$1DA4` counts its calls to 60 and `$1DA6` counts the sixties, which
`Hud_DrawResources` prints after the two resources, at tilemap `$7F59` --
row 26, column 25, the bottom right of the screen.

| Address | Size | Status | Field |
|---|---|---|---|
| `$7E1D90` / `$7E1D92` | 2 + 2 | Verified | the two income clocks: calls since the last war-funds payout (`$3F` structures counted) and the last energy one (`$3E`), each up to the 60 at `$02:F8F0`/`$F8F2` |
| `$7E1DA4` | 2 | Verified | calls of `Resource_TickBothSides`, 0 to 59 |
| `$7E1DA6` | 2 | Verified | its sixties, the number `Hud_DrawResources` prints third | Confirmed live: freezing
`$1DA0`/`$1DA2` at 10000 holds them there across frames.

**The published code *names* are wrong**: the list calls the code that targets
the `$1DA0` block "instant maximum energy", but `$1DA0` is war funds. Freezing
each address to a distinctive 1777 (`MM_FREEZE`) shows which HUD row redraws:

| Freeze | Pixels that changed | Reads |
|---|---|---|
| `$1DA0` = 1777 | x 75-108, **y 17-22** | `WAR FUNDS 1777$` |
| `$1DA2` = 1777 | x 75-108, **y 33-38** | `ENERGY 1777K` |

The enemy pair has no on-screen readout to test the same way; it's assigned by the accrual routine's own pairing (`$1DA8` is stored
in the same block as `$1DA0`, `$1DAA` with `$1DA2`) and is marked Mapped
rather than Verified for that reason.

Two practical notes on reproducing this: the freeze has to be done on a save
state where the game is actually redrawing the readout (`savestate_5`/`_6`
work; on `savestate_4` the accrual routine doesn't run at all during base
positioning, so the HUD is static and a freeze changes nothing on screen),
and the crop has to be tall enough to include *both* rows.

Note the accrual routine only runs on the strategic screen — applying the
Game Genie codes themselves does nothing during a robot mission, which is
why the cheat menu *freezes the values* instead of patching the ROM: a
freeze works on every screen.

Decoder: `tools/gamegenie.py`, and `MM_GG=<code>[,...]` applies codes at
load time.

**The attack screen's ENERGY figure is not this field.** Save states reading
`$1DA0` = 114/79/104 show 60k/116k/34k there, and no encoding of those figures
(1-4-byte binary or BCD, raw thousands, truncation ranges, proportional or
digit buffers) is in memory: it is some other per-mission value.

## Password entry (OPTIONS screen)

| Address | Size | Status | Field |
|---|---|---|---|
| `$7E1DF6` | 2 | Verified | Edit-cursor auto-repeat counter — `$10` on a fresh press, `$08` on each repeat tick (`00:9D00`) |
| `$7E1DF8`-`$7E1DFB` | 4 | Verified | The four password characters, one **alphabet index** per byte |
| `$7E1D00` | — | Verified | Current stage; the password generator's input |

The alphabet is 21 letters and they are exactly the **consonants** — vowels
are excluded, which is why every password reads like a word with its vowels
stripped (`NWTN`, `JPTR`, `NBLR`, `PHTN`):

```
 1=B  2=C  3=D  4=F  5=G  6=H  7=J  8=K  9=L 10=M 11=N
12=P 13=Q 14=R 15=S 16=T 17=V 18=W 19=X 20=Y 21=Z
```

Index 0 is a blank cell that no real password uses; the edit cursor cycles
`$00`-`$15` and wraps.

**There is no checksum.** `00:9E85` is a straight table lookup:

```
LDA $1D00 ; STA $4202 ; LDA #$04 ; STA $4203   ; hardware multiply
LDX $4216                                       ; X = stage * 4
LDA $02F5E6,X ; SEC ; SBC #$40 ; STA $1DF8,Y    ; x4
```

so `password[i] = ROM[$02:F5E6 + stage*4 + i] - $40`. The table has 21
entries: stages 0-19 are levels 1-20, and stage 20 is the bonus code `CSDV`
("start every level with extra war funds and energy"). Stage 21 onward is
unrelated data.

`tools/password.py` decodes the table straight out of the ROM and converts
either direction. Verified against a community password list: all 21 entries
match, including the bonus.

## Graphics / display

| Address | Size | Status | Description |
|---|---|---|---|
| `$7E0400,X` | — | Verified | VRAM list A -- see [the three upload lists](#the-three-upload-lists) for its entry format. (Read here once as an "icon redraw request" queue: `00:84FE` is where `VramListA_Drain` writes the terminating zero at the cursor.) |
| `$7E0B00` | var | Verified | **Palette DMA queue.** Entries are `[count, cgram_index, <colour data inline...>]`, terminated by `$FFFF`. Flushed by `00:83D9`, which DMAs the inline data to CGRAM via B-bus `$22`. Because the colour data is built here at runtime, **there is no static palette table in the ROM** — capture CGRAM from the running game instead (`MM_CGRAM_DUMP_PATH` / F9). |
| `$7E0425` | 1 | Observed | Touched around scene setup; role not established. |
| `dp $24` / `dp $26` | 2 words | Verified | BG2 scroll, H and V, the shadows `Ppu_FlushAllBgScroll` (`$00:8263`) writes to `$210F`/`$2110` every vblank -- like BG1's at `dp $20`/`$22` (the camera, below), BG3's at `dp $28`/`dp $2A` and BG4's at `dp $2C`/`dp $2E`. The V value is written less 1, the PPU's own one-line offset |
| `$7E0800`-`$0A1F` | 544 | Verified | **The OAM shadow**: 128 entries of 4 bytes, then the 32-byte high table at `$0A00`; `Oam_FlushToPpu` DMAs all of it each frame. `Oam_EmitSprite` (`$00:9481`) writes x at `+$00`, y at `+$01` and the tile word at `+$02`, and sets the entry's two high-table bits through the masks at `$00:9522`/`$9532` |
| `dp $36` | word | Verified | the tile base every emitted sprite is offset by: its low 9 bits are added to the sprite's tile number, its top 7 bits (palette, priority, flips) EORed into its attributes |
| `dp $3A` | word | Verified | not 0: each sprite `Oam_EmitSprite` places also has its tiles queued for upload through `VramListB_AppendEntry` -- sprites whose graphics are not resident. `Record_SelectVramBase` and `Work1120_DrawSprite` set it around the units they draw |
| `dp $3C` | word | Verified | where those uploads read from: `$2000` or `$2100`, whose high byte `VramListB_AppendEntry` adds into the source bank -- ROM bank `$20` for a record on the player's island, `$21` on the AI's (`Record_SelectVramBase`, by the record's y against `$20`, saving and restoring the old value). `Stage_LoadAndInit` sets its starting value |
| `$7E0300`-`$033F` | 64 | Verified | **PPU register shadow**: `$0300 + n` holds what was last written to `$2100 + n`, for the write-only registers the game wants to change one field of. `$0300` is INIDISP -- the brightness every fade steps, bit 7 forced blank. `Ppu_ApplyRegisterBlock` (`$00:8604`) writes a `$FF`-terminated list into both at once: a byte of register index (0-`$3F`) and two flag bits, then one or two values -- bit 7 clear, one value (bit 6 set: written to the next register too); bit 7 set, two values, either the two writes of a double-write register (bit 6 clear, only the second shadowed) or two consecutive registers (bit 6 set) |

## Bank-$03 attack-map working state

Accessed as absolute addresses with `DB=$03`, i.e. `$031Bxx`.

| Address | Size | Status | Description |
|---|---|---|---|
| `$031B10` | 1 | Observed | A per-object "pending action" gate read by several bank-`$03` sites (`00:AF65`, `AC6E`, `AD51`, `AAA0`); 0 in every state examined. |
| `$031B04` | 2 | Observed | Adjusted by the attack-map direction handlers (e.g. `-= 8` per step) — part of the target reticle position. |
| `$031B14`/`$031B16` | 2 ea | Observed | Written by `03:AD86`/`B85F`'s direction tests; likely latched direction state. |

## Watching WRAM

What the compiled code names is all explained in this file (see the top);
what is reached only through an index or a struct pointer in D is documented
as the block it belongs to. `MM_WRAM_DUMP_DIR` + `MM_WRAM_DUMP_INTERVAL`
(Phase 1) and `MM_AOT_WRAM_EVERY` (the hybrid host) produce frame-by-frame
dumps for diffing, and `MM_AOT_WATCH=addr[,...]` prints a word each frame it
changes.

## `$7E:0F20` — the AI's attack plan, and the two strike queues

`Ai_DoAttack` (`$02:E015`) plans an attack in six steps
([AI_AND_ECONOMY.md](AI_AND_ECONOMY.md#attack-decoded--a-six-stage-pipeline));
this is what each step writes, read off the code and listed by
`tools/ram_xref.py --addr`.

| Address | Size | Status | Description |
|---|---|---|---|
| `$0F20`-`$0F27` | 4 words | Verified | **ICBM launchers** chosen by `Ai_SelectIcbmLaunchers`: record indices, `$FFFF` empty. Each is paid for as it is taken -- 950 energy (`$02:FC34`) from `$1DAA`, the enemy's, and only while that is at least 1500. A record whose `+$18` is set is passed over. |
| `$0F28`-`$0F2F` | 4 words | Verified | **missile launchers**, `Ai_SelectMissileLaunchers`, the same way: the type's cost from `$02:FBA4`, while `$1DAA` is at least 20 |
| `$0F30`-`$0F35` | 3 words | Verified | **Metal Marines**, `Ai_SelectMarines`: cost from `$02:FBA4`, while `$1DAA` is at least 30. Three slots, not four -- the loop ends at `CPY #$0006` |
| `$0F36` / `$0F37` | 2 bytes | Verified | **the marines' target**, x and y. `Ai_SelectMarines` clears it with its slots; `Ai_SelectTargets` sets it to a random neighbour of the first marked record on the player's island (the `$1400` list, rows `$20` up) whose neighbour is standable, or failing that to one of three random cells in those rows |
| `$0F38`-`$0F3D` | 3 words | Verified | **landing cells**, one `(x, y)` byte pair per marine: `Ai_PickLandingCells` draws from the 6 x 6 block around `$0F36` (-2 to +3 on each axis, `$4204` / 6) and keeps the standable ones. `$0F3E` is cleared with them and never filled |
| `$0F40`-`$0F4F` | 8 byte pairs | Verified | **strike targets**, `(x, y)`: `Ai_AssignTargets` fills all eight, from `Ai_PickTargetsFilterC008`, `Ai_PickTargetsFilter80F7`, then random standable cells |

`Ai_BuildAttackQueue` then turns the plan into work for the attack modes.
Strikes take the targets in order, **ICBMs first and missiles only while fewer
than four targets are used** (`LDA $60 / CMP #$0008`), so the two together are
at most four. A missile launcher the cap leaves out was still paid for in
step 2; nothing refunds it.

| Address | Size | Status | Description |
|---|---|---|---|
| `$0FC0`-`$0FDF` | 4 x 8 bytes | Verified | **The ICBM queue.** `+$00` the launcher's record type (`$7E:8002` of the record), `+$02` its record index, `+$04` target x, `+$06` target y. Filled by `Ai_BuildAttackQueue` and, from the player's orders, `Sortie_CollectIcbm`, both as `STA $0FC0,Y`; `+$00` non-zero is what modes 8 and 15 test before anything else, mode 18 plays one strike per entry and `Icbm_NextInQueue` pops it -- entries move up, the last is cleared |
| `$0FE0` / `$0FE2` | 2 words | Verified | the scroll centre, x and y, both ICBM views (`Icbm_LoadLaunchView`, `Icbm_LoadTargetView`) hand `Scroll_SetFromCentre` |
| `$1100`-`$111F` | 4 x 8 bytes | Verified | **The missile queue**, the same layout, mode 13's: `Ai_BuildAttackQueue` for the AI, `Sortie_CollectFrom1800` for the player. It ends where the fixed work struct at `$1120` begins |
| `$1240` | word | Verified | **landing spots left**: `Robot_LandingLoadView` sets it to `Landing_CountLandableAround` of the target at `$1200`/`$1202` -- the landable cells of the 6 x 6 block around it -- and `Robot_LandingCheckSpot` counts it down; at 0, `Robot_LandingAim` moves on to entry 9 |
| `$1242`-`$1247` | 3 words | Verified | **the chosen spots**, cursor positions packed `y << 8 | x`, `$FFFF` free. `Robot_LandingAim` stores A's spot in the first free one, and `Landing_SpotFree` refuses a spot already in the list. The landing table it checks, `$02:B561`, holds exactly the terrain ids of `$02:E25A`, `Ai_SelectTargets`' standable set |
| `$1200`-`$121F` | | Mapped | the marines' sortie: `$1200`/`$1202` the target from `$0F36`/`$0F37`, `$1204` the pending flag mode 8 sends to mode 11 (`INC`), `$1206` = 1, then marine record indices at `$1210` and landing cells at `$1218`, `$FFFF`-terminated. Outside an attack the page is scratch: the selectors deal their random draw order into it (`Rand_PickDistinctIndices`) and clear it again (`Scratch1200_ClearShort`) |

The launcher selectors draw from the AI's own island, the `$1300` list, and
`Ai_SelectTargets` from the player's, `$1400` -- though the code says `$12FF,X`
and `$13FF,X`, read one byte low for the same reason as below.

The reads at `$1101`, `$1103` and `$1105` are not fields of their own. They are
[the house's off-by-one word read](#the-off-by-one-word-read-is-a-house-idiom):
`LDA $1101 / AND #$FF00` puts `+$02`, the record index, in the high byte,
ready to become `index * $40` after two `LSR`s, and `$1103`/`$1105` do the
same with the target's x and y on the way to pixels.

## `$7E:0F80` — the ICBM registry

| Address | Size | Status | Description |
|---|---|---|---|
| `$0F80`-`$0FBF` | 32 x 2 bytes | Verified | One slot per ICBM on the board: `+$00` its centre x, `+$01` its centre y; `$0000` is free. `Icbm_Register` claims the first free slot (carry set when all 32 are taken), `MapRecord_PlaceAtCursor` fills one for a placed silo, `Icbm_CheckIntegrity` sweeps them and `Icbm_DemolishBlock` zeroes a slot whose nine cells no longer hold -- [UNIT_TYPES.md](UNIT_TYPES.md#one-gets-shot-all-are-broken) has the mechanism |

## `$7E:19F0` — the mode-7 scene's camera script

`Scene5_P6_Trig` picks a script by stage (`$1D00 & $FE` into the table at
`$03:A239`), points `dp $8A` at it, clears `dp $8C` and the two fractions.
`Scene5_P7_Main` then loads one 12-byte entry whenever `dp $8C` runs out --
a frame count, four step words, a sprite list; a zero count ends the script --
and every frame `Mode7_SetCentreFromCamera` moves the camera by the step in
16.16 fixed point and centres mode 7 on it (M7X = `$20 + $80`, M7Y =
`$22 + $40`). [RENDERER.md](RENDERER.md) follows what happens when `dp $8A`
walks off the end.

`Scene5_P0_Setup` (`$03:9F00`) splits the screen for it with two HDMA tables
of line counts and values, which the register block it applies at `$03:9FD3`
starts at the same values:

| Address | Size | Status | Description |
|---|---|---|---|
| `$7E:1900` | 5 bytes | Verified | BGMODE: 127 lines of 7, then 97 of 1, then the 0 that ends the table -- mode 7 above, mode 1 below |
| `$7E:1940` | 5 bytes | Verified | TM, the same way: `$11` (BG1 and sprites) above, `$16` (BG2, BG3, sprites) below |

| Address | Size | Status | Description |
|---|---|---|---|
| `$19F0` / `$19F2` | 2 words | Verified | the camera's fractions, x and y: `$19F0 + $19F4` carries into `dp $20 + $19F6`, `$19F2 + $19F8` into `dp $22 + $19FA` |
| `$19F4` / `$19F6` | 2 words | Verified | the per-frame x step, fraction and whole pixels (entry `+$02`, `+$04`) |
| `$19F8` / `$19FA` | 2 words | Verified | the per-frame y step, fraction and whole pixels (entry `+$06`, `+$08`) |
| `$19FC` | word | Verified | a sprite list drawn at (0, 0) every frame while it is not negative (entry `+$0A`) |

## `$7E:1D30` — base deployment

Mode 6 places the player's three bases. `BaseDeploy_TryPlace` is itself a
small machine on `$1D30`, run once per frame while a base drops in.

| Address | Size | Status | Description |
|---|---|---|---|
| `$1D30` | word | Verified | the drop's phase: 0 waiting for A; then 1 to 4 for the animation -- a 75-frame count, 33 steps of 4 frames, 6 steps of 6 frames with sound, and the cell written `$76` at the end, after which it returns to 0 and the sub-mode moves on. In the START? prompt, 0 means the prompt still has to be drawn |
| `$1D32` / `$1D34` | 2 words | Verified | the phase's step and sub-step counters. In the START? prompt `$1D32` is the choice instead, 0 YES |
| `$1D36` / `$1D38` | 2 words | Verified | the map cell under the cursor, from `Iso_MapToScreen` -- where `$3D` is written on placement and `$76` when the drop ends |
| `$1D3A` | word | Verified | the terrain id under the cursor (`$7F:8000`, low 7 bits), which must have bit 0 in `$00:C942` to be buildable |
| `$1D3E` | word | Verified | **bases left to place**: 3 from `BaseDeploy_LoadScreen`, one less per base; `BaseDeploy_NextOrAsk` goes back for the next while it is not 0 |
| `$1D40`-`$1D57` | 3 x 8 bytes | Verified | the placed bases, first at `$1D40`: `+$00` map x, `+$02` map y, `+$04` the terrain the base replaced. On YES `BaseDeploy_AskStart` writes `$3D` to all three cells; on NO it writes each `+$04` back and starts over |

## Moving units — `$7E:17C0` and `$7E:1500`

Two arrays, one indexing the other.

**`$7E:17C0` — 16 slots of 4 bytes** (`CPX #$0040` stepping by 4, in both the
allocator and the reset). A slot's first byte is `$FF` when free; `$02:9E43`
initialises all sixteen that way. Otherwise it holds an **entity index**, and
`index * 8` reaches the entity itself. The other three bytes are an animation
played on that entity, which `Oam_SetCursorClearRest` steps and draws: `+$01`
the animation (times 4 into the descriptor table at `$02:8DC3` -- the frame
period, the frame count, and from `+$02` the sprite lists), `+$02` the frame,
`+$03` the tick. A slot is drawn on every other frame by its parity, at the
entity's position raised 7 or 16 pixels by its `+$02`, and freed (`$FF`) after
the last frame or when the entity has died.

**`$7E:1500` — the entities, 8 bytes each.** Fields in use:

| Offset | Notes |
|---|---|
| `+$00` | flags/type — the most written field |
| `+$02` | compared against `$0080` to pick a sprite Y offset (`-7` or `-16`) |
| `+$04` | X |
| `+$06` | Y |
| `+$05`, `+$07` | the high bytes of X and Y -- the cell -- which `Entities_UpdateTargets`, `Entities_UpdateTargetRange` and `Mode11_LandMineBlast` read and write as bytes |

`Unit_AllocSlot` (`$02:8CBA`) scans for a free slot, stores the entity index,
clears `+$2`/`+$3` and returns the slot offset, or `$FFFF` when all sixteen are
taken. Sixteen is therefore the hard cap on simultaneous moving units — worth
noting against `Ai_DoAttack`, which commits at most four strikes (ICBMs and
missiles together) and three marines in one go -- see
[the AI's attack plan](#7e0f20--the-ais-attack-plan-and-the-two-strike-queues).

### `$7E:1800` is shared by the attack map and the scenes

Every writer of `$7E:1800` is in bank `$03`. The attack map keeps its orders
there, 16-byte entries (below). The scenes reuse the same page for their
**effect list**, 8-byte entries: `Scene0_P3_Setup` populates it with random
values (`$03:90FE`, results of `JSL $00D7B4` masked with `AND #$00FF` and
`AND #$0003`), `Effects_Fill1800With18` and `Effects_Fill1800With18And30` fill
it byte-wise from a literal `$18` and the BG2 scroll `dp $24`/`dp $25`, and
`Effects_TickAndDraw` / `Effects_TickPolar` step it, counting each entry's first
byte up to `$80`. That `$18` is such a counter, not a type id.

### The attack chain, end to end

```
$7E:1800   the sortie list, 16-byte entries, written by bank $03
   |
   |  Marines_CollectSortie ($02:AC3F)
   |    accepts $41 / $77-$7B, sums $02:FBA4 energy into dp $60,
   |    stops at three (CPY #$0006)
   v
$7E:1210   accepted indices, $FFFF-terminated; count/2 in $7E:1204
   |
   |  Sortie_LaunchAll ($02:AE0F)
   |    ORs #$7D00 into each index, counts up from 4 in $1252
   v
Sortie_LaunchOne ($02:AE35)
     index*$40 -> record offset, then cell = +$04 + (+$06 * 32)
```

The cell formula in `Sortie_LaunchOne` is the same `X + Y*32` used by
`IsoBuffer_BuildFromMap` and `Icbm_DemolishBlock`, computed the same way with
the hardware multiplier — so the 32-wide row stride holds across the map
loader, the projection buffer, the ICBM demolition and the attack launcher.

## The unit struct, addressed through DP

Several bank-`$02` routines open with `PHX / PLD`, so **`DP` is the unit's own
struct** and its fields appear as `dp $00`-`dp $3F`. That is the same technique
the map-record code uses with `DP = $1C00`, and it hides the fields from any
search for absolute addresses.

Fields seen so far, from `Unit_AcquireTarget` (`$02:9A26`) and `Unit_StepState`
(`$02:96DF`):

| Offset | |
|---|---|
| `+$00` | a small state or kind, tested against 1 and 2 |
| `+$04`, `+$06` | tested against small constants alongside `+$00` |
| `+$0A`, `+$0E` | X and Y, passed to `Math_ApproxDistance` |
| `+$1C` | **the acquired target**, negative when none |
| `+$1E` | **distance to that target** |
| `+$2A` | the state the step routine branches on |
| `+$3A` | read during the step |

`Unit_AcquireTarget` picks a target into `+$1C` — via `Entities_ScanFromCursor`
below a threshold and `$02:A422` above it — then measures the distance into
`+$1E`. `Unit_StepState` then branches on `+$2A` using both.

The distinct DP bases this ROM sets are catalogued above; note that a
struct-pointer DP like this one does **not** appear there, because it is loaded
from X at run time rather than from a constant. Any future search for "who
touches field N" has to cover both.

## Direct-page bases set from registers

Scanning `PEA nnnn / PLD` and `LDA #nnnn / TCD` immediates yields eleven DP
bases (`$0000 $000C $0380 $1120 $1170 $1178 $1C00 $2100 $2140 $4200 $4300`).
**That scan cannot see a DP loaded from a register**, and there are 37 such
sites:

| Form | Sites |
|---|---|
| `TCD` with A from something other than an immediate | 27 |
| `PHX / PLD` | 7 |
| `PHA / PLD` | 2 |
| `PHY / PLD` | 1 |

`Draw_MetaspriteAtRow` (`$00:CD95`) shows a third use of the technique: it sets
DP to **$4200**, so `dp $02`/`dp $03` are WRMPYA/WRMPYB and `dp $16` is the
product register. A multiply becomes two direct-page stores and one load.

`Unit_AcquireTarget` and `Unit_StepState` are two of the `PHX / PLD` cases:
`DP` becomes a pointer to the unit being processed, so its fields are `dp $00`
onward and no absolute address for them exists anywhere in the ROM.

A search for who touches a direct-page field has to cover both forms; a
complete-looking list of DP bases from immediates is not complete.

## The three upload lists

All three are appended through a direct-page cursor and drained in vblank.

| List | Cursor | Appender |
|---|---|---|
| VRAM list A, `$7E:0400`-`$07FF` | `dp $30` | `VramListA_AppendEntry` ($00:A24C) |
| VRAM list B, `$7E:0A20`-`$0AFF` | `dp $32` | `VramListB_AppendEntry` ($00:9542) |
| Palette list, $7E:0B00 | `dp $38` | `PaletteList_AppendColours` ($00:D6C6), `PaletteList_Append` ($00:D768) |

**`$7E:0400`, list A.** Its entries are what `VramListA_Drain` (`$00:84E3`) uploads, one DMA each:

| Offset | |
|---|---|
| `+$00` | word count; bit 15 sets VMAIN to step 32, a column instead of a row. A zero count ends the list -- the drain writes it at the cursor first |
| `+$02` | VRAM word address |
| `+$04` | the words, as many as the count says |

That is why `$7E:0402`, `$0404` and `$0406` turn up in eleven routines --
`Briefing_ShowPicture`, `VramListA_PushWords`, `Timer_FramesToSeconds`, the message
engine's `Msg_CursorStep4` among them -- always as `STA $0402,X` and the
like: X is the cursor from `dp $30`, and these are the address and first
words of whichever entry is being built, never the head of the list.
`VramListA_AppendEntry` (`$00:A24C`) appends two 8-word rows, to VRAM
`$7E4C` and `$7E8C`, from `$7F:0700`/`$0710` or `$0740`/`$0750`.

**`$7E:0A20`, list B.** Its entries are 6 bytes, uploaded by `VramListB_Drain` (`$00:8435`) one
row of tiles per DMA:

| Offset | |
|---|---|
| `+$00` | low byte: low nibble the rows, high nibble the tiles per row (0 means 16 for either); high byte: the source bank. A zero word ends the list |
| `+$02` | source address |
| `+$04` | VRAM word address |

Each row is one DMA of tiles x 32 bytes; then the VRAM address steps `$100`
words and the source `$200` bytes -- one row of a 16-tile 4bpp sheet --
carrying into the next LoROM bank. `VramListB_AppendEntry` (`$00:9542`) builds
a sprite's upload this way: 2 x 2 or 4 x 4 tiles (`$22`/`$44` by bit 0 of the
sprite's `+$06`) from the sheet offset in `+$06`, to OBJ tiles at VRAM `$4000`.

**The VRAM queue** feeds list B with a per-frame budget:

| Address | Size | Status | Description |
|---|---|---|---|
| `$1010` | word | Verified | the ring's write offset, in steps of 6, wrapping at `$C0` |
| `$1012` | word | Verified | its read offset |
| `$1014` | word | Verified | the depth after the last push, in bytes |
| `$1016` | word | Verified | the deepest `$1014` has been |
| `$1020`-`$10DF` | 32 x 6 bytes | Verified | the ring, entries in list B's format. `VramQueue_Push` (`$00:97EB`) takes them in A (`+$00`), X (`+$02`) and Y (`+$04`) and refuses, carry set, once the depth reaches `$B6` -- one entry kept spare. `VramQueue_Drain` (`$00:9776`) moves them to list B and stops before the entry that would bring the running sum of 4 + rows x tiles to 28: the frame's VRAM budget |

**`$7E:0B00`, the palette list.** Entries follow one another: a three-colour
entry is `+$00` count, `+$01` CGRAM index, `+$02`/`+$04`/`+$06` the colours, and
the next entry starts at `+$08`, as `Palette_AnimateCycle` writes them.
`PaletteList_AppendColours` writes the entry format this project recorded from
the drain side long ago -- `+$00` count, `+$01` CGRAM index, `+$02` onward the
colours -- copying the colour words from `$0000,Y`. `PaletteList_Append` is the
throttled variant, running only every fourth frame.

### The entity list is segmented into four ranges

`$7E:1260` through `$7E:1268` are **five ascending boundaries**, so the 8-byte
entity records at `$7E:1500` fall into four consecutive segments. Each is filled
by its own routine, which sets the next boundary as it finishes:

```
$1260 --EntitySeg_FillA--> $1262 --FillB--> $1264 --FillC--> $1266 --FillD--> $1268
```

`EntitySeg_FillA` (`$02:A096`) shows the pattern: start at the index in `$1260`,
write `$FFFF` to `+$00` and a word from the table at `$02:A0C1` to `+$02`, step
by 8, and `STX $1262` at the end.

That table is **four entries — `$1300`, `$1340`, `$1380`, `$13C0`** — pointers
to four consecutive 64-byte blocks, and it ends exactly at `$02:A0C9`, which is
`EntitySeg_FillB`. So segment A holds four entities, each carrying a pointer to
its own 64-byte buffer in `+$02`.

Note `$7E:1300` is also where `MapRecords_ListByFilter` writes its island-0
match list — and `$7E:1400` is where it writes the island-1 list, one byte of
record index per match, so the pair is 512 bytes. `Scratch1300_Clear`
(`$02:E886`) zeroes exactly that range:

```asm
LDX #$1300 / TXY / INY          ; source $1300, destination $1301
LDA #$0000 / STA $001300        ; seed one zero
LDA #$01FE / PHB / MVN $0000 / PLB   ; propagate it across 511 more
```

It pushes and pops A, X and Y, so a caller can hold results in registers across
it — which is what `Ai_PickGroundDefence` does with the counts
`MapRecords_ListByFilter` leaves in X and Y. All 17 of its call sites sit
beside a routine that collects into this area. The extent settles it: the clear
covers `$1300`-`$14FF` precisely, which is the two 256-entry island lists and
nothing more, so it is sized for `MapRecords_ListByFilter` rather than for the
four 64-byte entity blocks that also live at `$1300`. One shared scratch area,
cleared between uses.

Consumers work on one segment each. `Entities_UpdateTargetRange` walks
`$1264`..`$1266`; `Entities_CollectCoarseCoords` walks `$1266`..`$1268` — the
two windows are adjacent and do not overlap.

> **The scan that found these had to be redone.** The first pass listed
> `STA`/`LDA`/`CMP`/`STZ`/`INC`/`DEC` and reported *zero* accesses to
> `$1260`-`$1268`, minutes after `LDY $1264 / CPY $1266` had been read by hand
> in `Entities_UpdateTargetRange`. Boundaries are held in index registers, so
> every access uses `LDY`/`STY`/`CPY` or the X equivalents — precisely the
> opcodes the list omitted. Same failure as the DP-base catalogue: an
> enumeration whose gaps are invisible in its own output.

## `$7E:1250` — mode 11's working block

Mode 11 is the Metal Marines' operation on enemy ground. Around the segment
boundaries above (`$1260`-`$1268`) its dispatcher and handlers keep these:

| Address | Size | Status | Description |
|---|---|---|---|
| `$1250` | word | Verified | a frame phase, 0, 1, 2, stepped every frame by `Frame_SetupAndDispatch`; `Mode11_Operation` takes the phase-th unit of segment B (`$1262 + phase * 8`) and compares unit fields against it, spreading its work over three frames |
| `$1258` / `$125A` | 2 words | Verified | live entities in segments A and B: `Entities_CountLive` counts the `$7E:1500` slots whose first word is not negative, up to `$1262` and then up to `$1264` |
| `$126E` | word | Verified | the length in bytes of a list of 4-byte entries at `$1280`, appended by `Entities_RebuildAll` (`+$00` a kind below 4, `+$02` the entity's `+$02`) and worked off by entry 11, `Mode11_ReselectSortie` |
| `$1270` | word | Verified | the length in bytes of a list of 6-byte entries at `$1290` -- `+$00` the value in A (0 stored as `$FFFF`), `+$02` X, `+$04` Y -- appended by `Coords_GuardedTransform`, which then sends the mode to entry 7 |
| `$1272` | word | Verified | the length in bytes (so `$12DC,Y` with Y = `$1272` is the last entry) of a list of 4-byte entries at `$12E0`, two coordinates divided by 8, appended by `Entities_CollectCoarseCoords`, which then sends the mode to entry 8: `Mode11_LandMineBlast` works through it |
| `$1220` / `$1222` | 2 words | Verified | the map cursor (`$1DC0`/`$1DC2`), saved by `Mode11_LoadLandingView` while the landing borrows the cursor and put back by `Mode11_LoadOperationView` |
| `$125C` / `$125E` | 2 words | Verified | `Record_OnDestroyed`'s scratch |
| `$1280`-`$128F` | 4 x 4 bytes | Verified | the list `$126E` measures, up to the next one |
| `$1290`-`$12DF` | 6-byte entries | Verified | the list `$1270` measures |
| `$12E0`-`$12FF` | 4-byte entries | Verified | the list `$1272` measures, up to the scratch at `$1300` |
| `$1278` / `$127A` | 2 words | Verified | **the camera's centre**, in pixels: the camera is `$1278 - $80`, `$127A - $82` (`Mode11_LoadOperationView` writes `dp $20`/`$24` and `$22`/`$26` from them). `Camera_ScrollFromDpad` steps it by 4 pixels across and 2 up or down -- Right +4, Left -4, Up -2, Down +2, from the tables at `$02:9C58` and `$9C60` |
| `$127C` / `$127E` | 2 words | Verified | **the camera's lower bounds**: it is kept within `$127C` to `$127C + $1E0` across and `$127E` to `$127E + $120` down, a 480 x 288-pixel range. `Mode11_LoadLandingView` places `$1278`/`$127A` on the target cell (`Iso_CellToPixels`) and the bounds `$170` and `$132` below it, so the camera can range 240 pixels either side of the target and from 176 above to 112 below; `Sortie_ToggleSelection` clamps the scroll registers' shadows to the same range |

## `$7E:1120` — a fixed work struct in the unit layout

**Thirteen routines in bank `$02` set `DP = $1120`**, the largest of the
constant DP bases. What they read shows what it is: `Work1120_DrawAloft`
(`$02:CDB1`) takes `dp $0A` and `dp $0E` straight to `Map_HeightAt` —
the same two fields that are X and Y in the unit structs reached through
`PHX / PLD`.

So `$7E:1120` carries the **unit field layout at a fixed address**, the way
`$7E:1C00` carries the map-record layout. Routines that operate on "the current
one" use the fixed copy; routines that iterate use a struct pointer in DP.

That also means a field offset seen in one of these routines can be read
against the unit layout already documented above — `+$0A`/`+$0E` coordinates,
`+$1C` target, `+$1E` distance, `+$2A` state — rather than being treated as a
fresh structure.

### What the attack scene keeps in it

Mode 13 flies the player's or the AI's missile -- the queue entry at `$1100` --
from its launcher to the target, and this struct is the missile. Read off
`Attack_LoadLaunchView`, `Attack_Climb`, `Unit_DrawSprite`,
`Work1120_FlyStep`, `Work1120_DrawAloft` and `Work1120_DrawSpritePair`, which
reach it with `DP = $1120`:

| Address | Field | Status | Description |
|---|---|---|---|
| `$1122` | `+$02` | Verified | bit 15: the side, which sets the sprite base (`$0174` or `$01A9`) and the direction of flight |
| `$1124` | `+$04` | Verified | the animation tick, 0 to 2 |
| `$1126` | `+$06` | Verified | the animation frame, 0 to 3, added to the sprite list |
| `$1128`-`$112B` | `+$08`/`+$0A` | Verified | x: `+$08` is cleared, `+$0A` an 8.8 map position -- the cell in `$112B`, `$80` its centre |
| `$112C`-`$112F` | `+$0C`/`+$0E` | Verified | y, the same way; `Work1120_FlyStep` moves `+$0E` by `$10`, a sixteenth of a cell, per call |
| `$1130` / `$1132` | `+$10`/`+$12` | Verified | the launcher's position in pixels (`Iso_GroundToPixels`), which the launch view centres on |
| `$1134` | `+$14` | Verified | **the altitude**: the remaining y distance to the target (`$1105`), capped at `$200`, so the missile comes down as it closes; `Work1120_DrawAloft` adds it to `Map_HeightAt` and draws the shadow, list `$194`, on the ground |
| `$1138` / `$113A` | `+$18`/`+$1A` | Verified | half the spacing of a pair: `Work1120_DrawSpritePair` draws at plus and minus this when `$116A` is set |
| `$116A` | | Verified | **two missiles**: set when the launcher is `$52` or above, the upgraded launchers the attack panel calls MISSILE-2 |
| `$116E` | | Verified | the missiles in flight, 1 or 2 by the same test |
| `$1170`-`$117F` | 2 x 8 bytes | Verified | **two explosion slots**, `$1170` and `$1178` (constant DP bases): `+$00` the frame, 1 to 6 while it runs, `$FFFF` when done; `+$02` the tick; `+$04`/`+$06` the position in pixels. `Missile_Downed` starts one in the first slot whose `+$00` is 0, `Explosion_Step` animates it (sprite `$017F` + frame) and `Explosions_StepBoth` runs both. `Attack_LoadLaunchView` presets `$1170` to `$8000` -- taken -- for a single missile and 0 for a pair, so a single missile's explosion goes to `$1178` |

### The flak lists

| Address | Size | Status | Description |
|---|---|---|---|
| `$1140`-`$117F` | 8-byte entries | Verified | **the turrets on the approach**: `Screen_DrawAfterSetup` lists each AA turret on the target island near the missile's path -- `+$00` `$8000` for an upgraded one (`$54`, `$7F`) else 0, `+$02` its state, from 0, `+$04`/`+$06` its x and y as 8.8 cell centres. `Sortie_StepFlak` steps them, `Flak_Hit` and `Work1120_DrawSprite` read them |
| `$1140`, `$116C` | 4-byte entries | Verified | the same place, reused in the large blast: `LargeBlast_RowYPlus1` and then `LargeBlast_RowYMinus1` have `LargeBlast_DestroyCell` append the three cells of the rows after and before the target's (`$1104`/`$1106`; x and y as 8.8), `$116C` the byte cursor, and the second ends the list with `$FFFF`; `SubMode_StartSound` clears the cursor and `Work1120_DrawSprite` draws the blast at each cell |
| `$1180`-`$11FF` | 8-byte entries, up to 16 | Verified | **the flak the missile flies through**, the same entry layout: `Attack_SpawnAaFire` adds every AA turret within 4 columns of the target and on the near side of its row; `MissileFlak_StepAll` walks them with DP on each entry |
| `$1168` | word | Verified | the byte length of the `$1180` list |

`Attack_LoadLaunchView` also rewrites the launcher's own cell for the launch,
to `$4B` or `$4C` by the same test -- the two ids
[UNIT_TYPES.md](UNIT_TYPES.md) found zero in every table but named MISSILE-1
and MISSILE-2 by the attack panel: the launchers caught in the act.

## `$7E:8000` — the map records

`Records_MarkBoxAt` iterates `LDX #$0000` .. `CPX #$4000` in steps of
`$40`, so the array is **256 records of 64 bytes, `$7E:8000`-`$7E:BFFF`**. Most
routines reach a record with the index-times-64 idiom that shows up everywhere
in bank `$02`:

```asm
ORA #$4000 / STA $4202 / NOP NOP NOP / LDX $4216    ; index * $40
```

Fields, collected from every long-addressed access in the ROM:

| Offset | |
|---|---|
| `+$00` | state; the live test is `ASL A / BEQ`, which skips only when bits 0-14 are *all* clear. `Record_Init` sets it to 2 and `Record_TickConstruction` later ORs in `$4000` |
| `+$02` | type id; `CMP #$0080 / BCS` skips, so `$80`+ is not a placeable type |
| `+$04` | x |
| `+$06` | y |
| `+$08` | **construction stage**, 0 to `$10`; `$10` means finished |
| `+$0A` | construction deadline, from `Build_SetDeadline` |
| `+$10` | HP — the value `$02:FAA4` supplies at build time |
| `+$14` | type-dependent: the decoy link flag, or the first of four tier bytes on a Metal Marine |
| `+$16` | type-dependent: the linked record's index, or the third tier byte |
| `+$18` | busy flag: all three `Ai_Select*` routines skip a record whose `+$18` is non-zero, which is how a launcher with something already in flight is passed over |
| `+$1C` | set to `$FFFF` in a box; `Ai_SelectTargets` skips a record whose value is zero |
| `+$1E` | maximum HP: `MapRecords_TickRepair` raises `+$10` by one per tick until it reaches this |

`+$01`, `+$03`, `+$05`, `+$15` and `+$17` are read as words too — the off-by-one
idiom below, not extra fields.

`Sortie_LaunchOne`'s cell formula `+$04 + (+$06 * 32)` fixes which of the two
coordinates is which, and agrees with `IsoBuffer_BuildFromMap` and
`Icbm_DemolishBlock`.

### `+$14` and `+$16` are a two-way link, and it is the decoy mechanism

Every access to the pair sits behind `CMP #$0038` or `CMP #$0076` — Dummy Unit
or Dummy Base — and `+$16` is always fed into the `ORA #$4000 / STA $4202`
index-times-64 idiom, so it holds a record index. `Record_LinkCoverToBase`
(`$02:EF38`) ties the knot:

```asm
LDX $1C04 / LDY $1C06 / JSL $02A5E3     ; what record is at my own cell?
TAY / BMI done
ORA #$4000 / STA $4202 / ... / LDX $4216
LDA $7E8000,X / ASL A / BEQ done        ; is it live?
LDA $7E8002,X / CMP #$003D / BEQ +      ; a Base
             / CMP #$0076 / BNE done    ; or a Dummy Base
+ LDA #$FFFF / STA $7E8014,X / STA $1C14
  LDA $60 / STA $7E8016,X / STY $1C16
```

Both records end up with `$FFFF` in `+$14` and the other's index in `+$16`. So
for these types this is the *covering* the game lets you put on a base: the cover and the base
know about each other, `Ai_PickDecoyForBase` reads a base's `+$14` to see
whether it is already covered, and `Record_OnDestroyed` reads `+$16` to find
what a destroyed decoy was hiding and then zeroes both fields on both records.

**But the offsets are reused.** `Record_Init` (`$02:EF81`) writes a *byte* from
`$02:EFC3` into all four of `+$14`, `+$15`, `+$16` and `+$17`, and only for the
six Metal Marine ids:

```
$41 -> 0    $77 -> 1    $78 -> 2
$79 -> 0    $7A -> 1    $7B -> 2
```

which is the upgrade tier, the same three levels appearing once per island. So
a Metal Marine starts with four bytes at its tier where a base or a decoy keeps
a link. Every site seen reaches these offsets only after a type check, so the
two uses never meet, but nothing here reads the four bytes back and this
document does not claim what they count.

### `+$08` is the construction stage

`Record_TickConstruction` (`$03:8364`) runs with `DP = $1C00`, so its `dp $08`
is this field, and it is a small state machine:

| `+$08` | draws | rearms with `$02:FCA4` x |
|---|---|---|
| 0 | tile `$32` — or `$42` for a `$45` Land Mine | `$0C`, or `$3C` for the mine |
| 1 | tile `$33` | `$10` |
| 2 | tile `$43` | `$20` |
| 3-15 | nothing more; `CPX #$0010 / BCS` ends it | |

Stage 0 also sets the live bit with `LDA #$4000 / TSB $00`, which is what
`ASL A / BEQ` tests everywhere else. Each stage rearms `Build_SetDeadline`
with a larger multiple of the type's build time, so a building visibly puts
down foundations, then a frame, then its finished form, at an increasing pace.

A Land Mine is the exception: it is written as tile `$42` and its `+$08` is
**set to 3**, skipping the visible stages entirely — which is why
`Record_OnDestroyed` leaves plain `$5D` rubble for anything below stage 3 and a
mine never qualifies.

So `MapRecords_ListByFilter`'s bit 14, which demands `+$08 >= $10`, means **count
only completed buildings**; and the Land Mine exemption in
`Records_MarkBoxAt` applies exactly to a mine that has finished arming.

### `+$1C`: the AI's marks

`Records_MarkBoxAt` (`$02:A641`) is its clearest site and still does not
decide it. It builds a 6x6 box around the point in
`$7E:1200`/`$1202`, clamped at zero:

```asm
LDA $1200 / PHA / SEC / SBC #$0002 / BCS + / LDA #$0000
+ STA $60 / PLA / CLC / ADC #$0004 / STA $62      ; and the same for y
```

then walks all 256 records and, for each live one with a type below `$80` whose
x and y fall inside that box, stores `$FFFF` into `+$1C`. Land Mines are the one
exception: a mine is skipped entirely when its `+$08` is `$10` or more.

Its single caller runs it in a maintenance chain right after
`Icbm_CheckIntegrity`, and clears `$7E:1200`-`$17FF` with an MVN immediately
afterwards — so the point it reads is scratch that an earlier pass in the chain
left behind. The same 6x6-box loop is inlined three more times, at `$02:BF2E`,
`$02:CEC7` and `$02:DF7E`, byte for byte.

The one reader gives the polarity. `Ai_SelectTargets` (`$02:E18C`) lists every
island-1 record — filter `$80FF`, class mode with every class bit set — and
then:

```asm
LDX $62 / LDA $13FF,X / AND #$FF00 / LSR / LSR / TAX   ; index * $40
LDA $7E801C,X / BEQ next                                ; zero -> not a target
```

So `$FFFF` makes a record eligible and zero excludes it: the box loop **marks**,
it does not clear.

### The mark has a clear side, and it is proximity to a unit

`Records_ClearMarksIsland1` (`$02:DF5C`) is the counterpart.
It walks all 256 records and writes **`0`** to `+$1C` for every live one with a
type below `$80` and `y >= $20` — one island's marks, wiped.

Two more routines set marks, and they say what the mark tracks:

```asm
LDA $112B / AND #$00FF / PHA / SEC / SBC #$0002 / BCS + / LDA #$0000
+ STA $60 / PLA / CLC / ADC #$0003 / STA $62        ; x-2 .. x+2
LDA $112F / AND #$00FF / PHA / SEC / SBC #$0002 / BCS +
  LDA #$0000 / BIT $1122 / BPL + / LDA #$0020       ; clamp to 0 or to $20
+ STA $64 / ...                                     ; y-2 .. y+2
```

`$7E:112B` and `$7E:112F` are the current unit's coordinates read one byte high,
the house idiom again, and `$7E:1122` bit 15 says which island the unit is on —
so the lower y bound clamps to `0` or to `$20` and a 5x5 box around a unit near
the seam cannot spill onto the other island. That clamp is independent
confirmation that the 64 rows are two 32-row islands stacked.

`Records_MarkNearUnit` (`$02:BEA8`) and `Records_MarkNearUnitCopy` (`$02:CE41`)
are byte-for-byte identical over all `$9B` bytes, with different callers — the
same duplication habit that put the box loop inline four times.

So the cycle is: clear one island's marks, mark every structure within two
cells of a unit, and let `Ai_SelectTargets` consider only marked records. The
best-supported reading is that `+$1C` is what the AI has **spotted** — it
attacks what its units have come near, not everything on the board. That is
consistent with every site seen, though nothing yet shows a player-side
equivalent or a visible effect, so it is not called settled here.

## The off-by-one word read is a house idiom

This game repeatedly reads a 16-bit value **one byte away from where it was
written**, to get a shift for free:

| Written at | Read at | Effect |
|---|---|---|
| `$1D98` (32-bit accumulator) | `$1D99` | **÷ 256** — the 8.8 factory multiplier as whole units |
| `$1166` (radar hit chance) | `$1165` | **x 256** — lands it in the high byte for the roll |
| `$17C0` (slot free flag) | `$17BF,X` | puts the byte in the high half so **`BMI` tests bit 7** |

The `$17BF` case is the clearest illustration because there is no arithmetic
involved at all — the offset exists purely so a 16-bit load can branch on an
8-bit flag without a `SEP`.

**Consequence for searching:** who reads an address includes who reads its
neighbouring bytes.

## `$7F:8000` — the isometric projection buffer

**32752 bytes, 256-byte rows, built from the terrain map.**
`IsoBuffer_BuildFromMap` (`$02:8882`) zeroes `$7F:8000`-`$7F:FFEF`, then walks
the 32x64 terrain at `$7E:7000` — `LDY #$0020` inner, `CPY #$0040` outer — and
calls `IsoBuffer_PlotCell` (`$02:88CD`) once per cell with the column in X and
the row in Y. It is JSL'd from `Stage_LoadAndInit` at `$00:8B46`, immediately
after the stage map is copied into `$7E:7000` — so the buffer is rebuilt once
per stage from the terrain that was just loaded.

`IsoBuffer_PlotCell` branches on `TXA / EOR $63 / LSR A`, the **parity of
X EOR Y**, which is the checkerboard a diamond layout needs. That, plus
`Iso_MapToScreen`'s `u = x+y`, `v = y-x`, makes this the rotated view of the
board rather than an unrelated buffer.

The shape agrees: 256 x 128 cells against a 32 x 64 map is exactly 8x
horizontally and 2x vertically, enough to hold a diamond whose `u` spans 0..95
and `v` spans -31..63.

Its row stride is `$100`:
`Cells_ColumnClearAt` (`$00:C7F5`) walks a column by adding `#$0100` twice and
testing each cell with `AND #$007F`, so cells are 7-bit ids in 256-wide rows.

Two routines index it from the map cursor at `$1DC0`/`$1DC2`:

* `Cells_ColumnClearAt` tests three cells down one column — a clearance check,
  which fits placing something that occupies more than one cell
* `Cursor_DrawAtMapCell` (`$00:CEB8`) reads the same array to pick between two
  cursor sprite forms via the table at `$00:CF1B`

The 7-bit mask is the same width the terrain ids use, which now reads as the
projected cell carrying the terrain id it came from.

## Camera

`dp $20` / `dp $22` are the camera origin in pixels, subtracted in both
`Cursor_DrawAtMapCell` and `Camera_StepTowardCursorX` (`$00:CE0E`). The latter
computes `cursor_x * 48 - $9C`, subtracts the camera, and clamps the result to
**4 pixels per frame** — so the view eases toward the cursor rather than
snapping. `$9C` (156) is the horizontal centring offset.

The rest of the camera's state is a block at `$7E:1DC0`:

| Address | Size | Status | Description |
|---|---|---|---|
| `$1DC0` / `$1DC2` | 2 words | Verified | the map cursor, x and y |
| `$1DC4` / `$1DC6` | 2 words | Verified | **the latched cursor**: `Camera_StepTowardCursorX` copies `$1DC0`/`$1DC2` here only on the frame the camera has arrived, and `BaseDeploy_MovementDispatch` steps from the latch, not from the cursor -- which is what paces the cursor at one cell per camera move ([RENDERER.md](RENDERER.md)) |
| `$1DD0`-`$1DD6` | 4 words | Verified | **the cursor's box**: x at least `$1DD0` and below `$1DD2`, y at least `$1DD4` and below `$1DD6`. A step outside any limit is refused |
| `$1DD8`-`$1DDE` | 4 words | Verified | **the cursor's diamond**: x + y at least `$1DD8` and below `$1DDA`, x - y at least `$1DDC` and below `$1DDE` -- the island's shape on an isometric map. `Stage_LoadScreenAssets` loads all eight from `$00:C932` for base deployment (box `0`-`$100` by `0`-`$80`, diamond `$88`-`$B9` by `$08`-`$39`); `Robot_LandingLoadView` sets them around the landing target |
| `$1DBC` / `$1DBE` | 2 words | Verified | the cell under the cursor, as `Cells_ColumnClearAt` marks it on the minimap: sprite `$1E9` at x = (64 - y) * 2, y = x * 2 + 12 |
| `$1DE0` / `$1DE2` | 2 words | Verified | the camera in tiles: `dp $20`/`$22` divided by 8, written by `Camera_StepTowardTarget` each call -- where the terrain tilemap should be |
| `$1DE4` / `$1DE6` | 2 words | Verified | **where the terrain tilemap is**, column and row in tiles. `Camera_StepTowardTarget` moves it one line toward `$1DE0`/`$1DE2` per call, the larger axis first (`Direction_ToTarget`, ties to the vertical): moving right it draws the column 34 tiles on (`Camera_DrawColumnRight`), left the one 2 before, up the row before (`Camera_DrawRowUp`), down the row 30 on, and steps the counter. `Terrain_DrawView` sets both and draws all 36 columns at once, with the screen blanked |

## `$7E:1800` — the unit list, 16-byte entries

`Marines_CollectSortie` (`$02:AC3F`) walks it with `ADC #$0010`, so entries
are **16 bytes**, and a zero at `+$00` ends the list.

| Offset | |
|---|---|
| `+$00` | **type id** (0 terminates) |
| `+$02` | X — passed to `$02:A5E3` in X |
| `+$04` | Y — passed in Y |
| `+$06`, `+$08` | the target, copied to `$7E:1200` / `$7E:1202` |
| `+$0A`, `+$0C` | the attack map's `$1B38` and `$1B36` when the order was given, put back from the head entry when the list closes up |

`AttackMap_SetTarget` (`$03:AEE9`) writes an entry, and `Scene2_SubRedraw`
takes the head off by moving every later entry down a slot (`LDA $1810,X /
STA $1800,X`) and counting `$1B3A` down -- so this is the list of attack
orders the player gives on the map.

The routine accepts only `$41` and `$77`-`$7B` — the six Metal Marine types,
i.e. attribute group `$02` — sums their energy cost from the `$02:FBA4` table
into `dp $60`, and writes accepted indices to `$7E:1210`, `$FFFF`-terminated,
with the count halved into `$7E:1204`.

**Its cap is `CPY #$0006`, and `Y` advances by 2 per accepted unit — so at most
three.** That is the limit on **how many Metal Marines you can send in one
attack**.

The manual also says "up to three at a time will activate" of the marines
defending a base; this constant is the attack's, not that one:

* the routine lives in bank `$02` but every one of the 44 writers of `$7E:1800`
  is in bank `$03`, **the attack-map bank**
* it sums the units' **energy cost** from `$02:FBA4`, which is what launching
  costs — defenders activating in place would not be paid for
* its output goes to `$7E:1210` with a count, i.e. a list being assembled for
  something, not a reaction being counted

## The intro sequence

Mode 2 is the **intro**, and the title screen loops with it: the cold-boot
capture spends **9664 of its 10800 frames** there, cycling between the two.

The game has no demo mode: the 9664 frames are the intro looping. Save state 4
sits in that loop.

`Script_Step` (`$03:8C93`) runs a variable-length timeline at `$03:8CE6`:

```
$FFFF <n>                    delay n frames, advance 4
<state> <y> <x> <arg>        spawn a map record, advance 8
```

The whole script is **516 bytes — 45 spawns and 553 frames of delay, about 9.2
seconds at 60 Hz**, then it ends. Coordinates run 48..160 by 32..112, which fits
the 256x128 projection buffer rather than 32x64 map cells.

Every state it spawns resolves through the `$00:D362` animation table:

| State | Count | `ASL A` | Handler |
|---|---|---|---|
| `$8007` | 34 | index 7 | `MapObject_AnimateAndDraw` |
| `$8008` | 6 | index 8 | `Record_StepAndDraw` |
| `$8009`-`$800C` | 5 | 9-12 | `RecordAnim_State09_12` |

The `ASL A` in the dispatcher shifts bit 15 out into the carry, so `$8007` and
a bare `$0007` reach the same handler.

### `MapRecords_ListByState` is a different path

`MapRecords_ListByState` (`$03:8023`) selects records whose `+$00` has bits
14-15 clear, while the intro's records carry `$8007` -- bit 15 *set* -- and
reach this dispatcher because its `ASL` discards that bit. The two consume
different sets of records.

## Timers and colour cycles

Clocks counted in calls of the routine that keeps them.

| Address | Size | Status | Description |
|---|---|---|---|
| `$1D94` | word | Verified | the repair clock: every 60 (`$02:F8F4`) `Resource_TickBothSides` runs `MapRecords_TickRepair` |
| `$1DAC` | word | Verified | the AI's clock: every 1560 (`$02:F8F6`) `Ai_TickAndReact` runs `Ai_EvaluateConditions` |
| `$1D28` | word | Verified | those evaluations, counted to 10 (`$02:F8F8`): then `Records_ClearMarksIsland1` forgets the AI's marked targets |
| `$1D80` / `$1D81` | 2 bytes | Verified | `Palette_AnimateCycle`'s first cycle: a count to 9, then the next step of the sequence at `$03:85C2`; three colours of the stage's set at CGRAM `$2B` and `$5B` |
| `$1D82` / `$1D83` | 2 bytes | Verified | its second: a count to 3, a step through `$03:85CA`; one colour from `$11:CD20` at CGRAM `$6B` and `$EB` |
| `$1D84` / `$1D85` | 2 bytes | Verified | its third: a count to 5, a step through `$03:85CA`; one colour from `$11:CD00` at CGRAM `$7B` |

## The Enhanced hack's own variables

RedMage77's hack puts its new state in WRAM the original leaves unused, most of
it at `$7E:0200`-`$02FF`. Player 2's copies follow player 1's layout
([ENHANCED.md](ENHANCED.md), "Versus mode's code"); the routine names are the
Enhanced tier's.

| Address | Size | Status | Description |
|---|---|---|---|
| `$0210` | word | Verified | **versus mode**: 48 routines branch on it. The OPERATION screen's third choice sets it (`Operation_TakeChoice`); `Stage_LoadAndInit` clears it |
| `$0212` | word | Verified | **lag frames**: `Nmi_Handler` counts every NMI that finds the main loop still at work (`dp $01` bit 7 clear). No compiled routine reads it |
| `$0214` | word | Verified | OPTIONS' REMOVE VS UNITS (`Options_RowRemoveVsUnits`) |
| `$0216` | word | Verified | player 1's icon page has changed: `UnitDeploy_MoveAndSelect` counts it up on a page turn and `Screen_SetupWithMetasprites` to force a redraw; while it is set `CommandMenu_DrawTopIcons` redraws the column, and clears it |
| `$0218` | word | Verified | the same for player 2 (`Vs_P2UnitDeploy_MoveAndSelect`, `Vs_P2CommandMenu_DrawTopIcons`) |
| `$021A` | word | Verified | **the new maps**: `Title_StartOrPassword` sets it when the title menu's `$1D68` is 1, the hack's third title choice. `Stage_LoadAndInit` then copies the stage's islands from banks `$9E`, `$9F` and `$A6` instead of `$84`-`$86`, and `Operation_Leave` skips mode 5, the communication, as in versus mode |
| `$021C` | word | Verified | island 0 turned to face player 2 (`Vs_SetIsland0Turned`) |
| `$0220` | word | Verified | player 2's camera x, the lower half's BG1 scroll (HDMA channel 3 from `$83:C953`) |
| `$0222` | word | Verified | player 2's camera y |
| `$0224` | word | Verified | the lower half's BG2 x scroll (HDMA channel 4), kept equal to `$0220` by `Vs_P2Camera_StepTowardCursor` and `Stage_LoadScreenAssets` |
| `$0226` | word | Verified | the lower half's BG2 y scroll, kept equal to `$0222` |
| `$0228` | word | Verified | player 1's camera anchor in y, the line the cursor is centred on: the original's constant `$82` (`$00:CE69`) made a variable. `$42` for versus mode's upper half (`Vs_Begin`), `$82` again for the full-screen robot and ICBM views (`Mode11_CheckPending`, `Icbm_Begin`); read by `Camera_StepTowardCursorX` and `Stage_LoadScreenAssets` |
| `$022A` | word | Verified | player 2's anchor in y, `$B2`: the lower half's `$42` plus its 112 lines (`Vs_Begin`) |
| `$022C` | word | Verified | player 2's cursor blink, player 1's `$1DB4` |
| `$0230`-`$023A` | 6 words | Verified | player 2's base drop (`Vs_P2BaseDeploy_TryPlace`): `$0230` the animation's phase (0 none, 3 once the base is written, counting up), `$0232` its frame, `$0234` a delay, `$0236`/`$0238` the cell placed, `$023A` the shape id under the cursor, tested against `$80:D0DD` bit 0 |
| `$023E` | word | Verified | player 2's bases left to place, 3 from `Vs_P2BaseDeploy_Begin` |
| `$0240`-`$0247` | 4 words | Verified | copies of `dp $20`-`dp $27`, the BG1 and BG2 scroll shadows, made by `Ppu_FlushAllBgScroll` every frame: HDMA channels 3 and 4 take the upper half's scroll from `$0240` (`$83:C953`, `$83:C95D`) |
| `$0284` | word | Verified | player 2's state, player 1's `dp $84` |
| `$0286`-`$028E` | 5 words | Verified | player 2's copies of `dp $86`-`dp $8C` for `Vs_P2Mode07_UnitDelete` and `Vs_P2Icbm_WriteFootprint`; `Operation_LoadScreen` and `Scene0_Exit` clear the five |
| `$0290`-`$0296` | 7 bytes | Verified | player 1's armed slots in versus mode: four launchers `$0290`-`$0293`, three marines `$0294`-`$0296` (`Vs_ArmToggle`, `Vs_P1ArmLists_Clear`) |
| `$0297`-`$029D` | 7 bytes | Verified | player 2's: launchers `$0297`-`$029A`, marines `$029B`-`$029D` (`Vs_P2ArmToggle`, `Vs_P2ArmLists_Clear`) |
| `$029E` | word | Verified | which side attacks |
| `$02A0` | word | Verified | the armed slot being launched (`Vs_ArmLists_NextSlot`) |
| `$02A2`-`$02A8` | 4 words | Verified | pad 2's input, player 1's `$1000`-`$1006` (`Input_ProcessEdgesAndRepeat`): `$02A2` the effective trigger, `$02A4` the repeat countdown, `$02A6` held last frame, `$02A8` newly pressed. `Vs_P2InputAsP1` copies them over player 1's when player 2 attacks |
| `$02B0`-`$02B3` | 4 bytes | Verified | player 2's icon menu: `$02B0` the page (0 or 2), `$02B2` the column, `$02B3` the row (0-3) -- player 1's `$1DB0`/`$1DB2`/`$1DB3` |
| `$02B8` | word | Verified | player 2's selected build type, from the table at `$8F:8010` -- player 1's `$1DB8` |
| `$02C0`-`$02C6` | 4 words | Verified | player 2's cursor x and y (`$02C0`/`$02C2`) and its last cell (`$02C4`/`$02C6`) |
| `$02D8`-`$02DE` | 4 words | Verified | player 2's base cursor on the diagonals: x + y at least `$02D8` and below `$02DA`, x - y at least `$02DC` and below `$02DE` -- `$88`, `$B9`, `$48`, `$79` from `Stage_LoadScreenAssets`, the island's diamond -- on top of the box `$1DD0`-`$1DD6` |
| `$02E0` | word | Verified | player 1's message line, the VRAM address of the prompts: `$7EAA`, `$7C15` in versus mode (`Vs_Begin`). 22 routines put their text there, where the original has the constant |
| `$1DE8`-`$1DEE` | 4 words | Verified | player 2's tilemap position (`$1DEC`/`$1DEE`) and its target (`$1DE8`/`$1DEA`) |
| `$00C8` | word | Verified | scratch: `VramListA_AppendEntry` leaves its word here for `VramListA_AppendEntry_RowTest`; `Vs_ArmAtCursor` uses it too |
| `$00CA` | word | Verified | `VramListA_AppendEntry_RowTest`'s argument, compared with `$1D68` |
| `$00CC` | word | Verified | scratch. In `SweepQueue_Step` it says the cell is on island 0 while versus mode has it turned, so the cell's y and terrain go through the mirror tables `$8F:9978` and `$8F:9998`; `Vs_ArmToggle`, `Vs_P2ArmToggle` and `Vs_SetIsland0Turned` keep their own values in it |

## Explained in other documents

Where another document already works an address out, the map points there
instead of repeating it. One line each, so a search of this file finds them.

| Address | What | Where |
|---|---|---|
| `dp $01` | the vblank flag: the main loop sets it to `$FF` and spins until the NMI clears it | [SYMBOL_MAP.md](SYMBOL_MAP.md) (the main loop) |
| `dp $3E` | `Rand_Lcg8`'s seed, `seed * 5 + 1` | (code, `$00:8339`) |
| `dp $43`, `dp $44` | `$44` is shared scratch: `Oam_EmitSprite` collects a sprite's OAM high-table bits in it, and `VramListB_AppendEntry` the four bits the source address shifts out, read back through a 16-bit `LDA $43` so they land in the high byte, plus the sheet's bank in `dp $3C` | [RENDERER.md](RENDERER.md), (code, `$00:9542`) |
| `dp $94` | the furthest the OAM cursor `dp $34` has reached at the end of `Entities_UpdateTargetRange`'s pass, kept as a maximum; nothing else compiled reads it | (code, `$02:8FBB`) |
| `dp $C0` | in the original not a variable: `Scene3_PictureTableAsCode`'s `ROL $C0,X` is a table's bytes read as code. The Enhanced hack's split-screen switch: `Vs_SplitScreenOn` sets it to 1, `Vs_SplitScreenOff` back to 0 | [ROM_MAP.md](ROM_MAP.md), [ENHANCED.md](ENHANCED.md) |
| `dp $E7` | bit 7 turns HDMA channel 0, BG3's per-line scroll, on in `Vblank_SetupBg3Hdma`; never set in any capture | [RENDERER.md](RENDERER.md) |
| `dp $46`, `dp $48`, `dp $5E`-`dp $7F` | scratch, set before use by whichever routine borrows it (`Scratch_InitSlots` fills `$60`-`$7F` with `$FFFF`, the effect tickers keep their per-entry values in `$7A`-`$7E`): `$46` the attribute bits `Oam_EmitSprite` merges, `$60`-`$6A` the counts and coordinates of the AI, iso and record routines (`Entities_ScanAll` and `Entities_ScanFromCursor` hand `Entities_ScanByDistance` the entity range to search in `$68`/`$6A`, from `$1262`/`$1264`) | (code) |
| `dp $A0` / `dp $A2` / `dp $A4` | cleared by `MapRecords_ClearAll` along with the records; nothing compiled reads them by address | (code, `$03:80D4`) |
| `dp $B0`-`dp $B4` | `Decompress_ToRam`'s scratch: the source pointer and the LZ length | [ROM_MAP.md](ROM_MAP.md) |
| `dp $BB`, `dp $BC` | not variables: the bytes of the `Face_Set*` tables, which the decoder reaches as code (`Face_Set0TableAsCode` and on) | (cfg, bank `$03`) |
| `dp $90`, `dp $98`, `dp $9A` | written once each -- by `Place_Unsupported`, `Ai_EvaluateConditions`, `Ai_SelectTargets` -- and read by nothing compiled at that address | (code) |
| `dp $40` / `dp $42` | the camera origin sprites are drawn against | [RENDERER.md](RENDERER.md) |
| `dp $82`, `dp $86`, `dp $88` | sub-mode dispatch levels (OPTIONS; the scenes; the sortie's level under `$86`, `$88 entry n`), `$88` also a frame count in states that do not dispatch on it | [SYMBOL_MAP.md](SYMBOL_MAP.md) |
| `$0F00`-`$0F09` | the AI's five category build budgets | [AI_AND_ECONOMY.md](AI_AND_ECONOMY.md#the-ai-work-area-7e0f00-and-its-build-queue) |
| `$0F10` | `Ai_FillBuildQueue`'s dispatch index | same |
| `$0F12` | the AI build queue's length | same |
| `$0F16` | the accumulator `Ai_TickAndReact` spends 3 at a time from | same |
| `$0F18`-`$0F1F` | the AI build queue, four slots, first in first out | same |
| `$1136` | the hits the attacker can still take: `Flak_Hit` counts it down and marks the attacker's `$1120` `$FFFF` at zero | [SYMBOL_MAP.md](SYMBOL_MAP.md) |
| `$1140` | the list of AA turrets that get a state on a sortie | [SYMBOL_MAP.md](SYMBOL_MAP.md) |
| `$1180` | the list of turrets within reach of the missile's path | [SYMBOL_MAP.md](SYMBOL_MAP.md) |
| `$1248` | `Apu_SendCommandRoundRobin`'s port, 0 to 2: each sound goes to `$2141 + n`, bumped by one when the port already holds the same value | (code, `$02:9F7E`) |
| `$1BE0` | the note Bowman's text trampoline leaves for the host (unified tier) | [UNIFIED.md](UNIFIED.md) |
| `$1BE4` / `$1BE6` | the room right and left of the native view in the canvas being drawn, written by the host (`MmPublishPlayfield`); both 0 is the stock game | [RENDERER.md](RENDERER.md) |
| `$1BE8` | the countdown that paces the cursor latch inside a band | [RENDERER.md](RENDERER.md) |
| `$1BEA` | the host's switch for its wide-sprite path behind `Oam_EmitSprite`; 0 is the stock game | [RENDERER.md](RENDERER.md) |
| `$7E:1C00`-`$1C3F` | the working copy of one map record, in the layout of [`$7E:8000`](#7e8000--the-map-records) -- `$1C02` type, `$1C04`/`$1C06` x and y, `$1C10` HP; the record code runs with DP = `$1C00` | [UNIT_TYPES.md](UNIT_TYPES.md) |
| `$1C08` / `$1C0A` / `$1C0C` / `$1C30` | a map record's animation: period, tick, frame offset, wrap limit | [SYMBOL_MAP.md](SYMBOL_MAP.md) |
| `$1C80` | the per-frame draw list of map records | [SYMBOL_MAP.md](SYMBOL_MAP.md) |
| `$1D02` | the music track loaded; `Music_LoadTrack` returns at once when asked for the same one | [OPEN_BUGS.md](OPEN_BUGS.md), [PHASE2_AOT.md](PHASE2_AOT.md) |
| `$1D06` | `Options_SoundMode`, stereo or mono | [SYMBOL_MAP.md](SYMBOL_MAP.md) |
| `$1D08` | the bonus flag a 20-plus password sets: every stage opens at 10000 | [AI_AND_ECONOMY.md](AI_AND_ECONOMY.md) |
| `$1D20` / `$1D22` / `$1D24` | the AI's reaction counters: the player launched an attack, the AI lost a structure, and it was a base | [AI_AND_ECONOMY.md](AI_AND_ECONOMY.md) |
| `$1D60` | the radio switch | [SYMBOL_MAP.md](SYMBOL_MAP.md) |
| `$1D62` / `$1D64` | pending flags for modes 21 and 22 | [ROM_MAP.md](ROM_MAP.md) |
| `$1D6A` | "a valid password has been entered" | [UNUSED.md](UNUSED.md) |
| `$1D70` / `$1D71` (`,X`) | an entity's animation tick and frame | [SYMBOL_MAP.md](SYMBOL_MAP.md) |
| `$1D80` / `$1D81` | the palette cycle's frame count and step | [SYMBOL_MAP.md](SYMBOL_MAP.md) |
| `$1D98`-`$1D9F` | the factories' 32-bit build counters, one per island, read one byte high at `$1D99`/`$1D9D` | [UNIT_TYPES.md](UNIT_TYPES.md) |
| `$1DB0` / `$1DB2` / `$1DB3` | the unit-deploy menu's page, column and row | [SYMBOL_MAP.md](SYMBOL_MAP.md) |
| `$1DB4` | the frame count the cursor blinks by | [RENDERER.md](RENDERER.md) |
| `$1DB6` | the attack screen's error code, 2 when the energy does not cover the launch | [AI_AND_ECONOMY.md](AI_AND_ECONOMY.md) |
| `$1DB8` | the selected build type | [OPEN_BUGS.md](OPEN_BUGS.md) |
| `$1DBA` | GRID-MODE, which register block is applied | [SYMBOL_MAP.md](SYMBOL_MAP.md) |
| `$1DC8` / `$1DCA` / `$1DCC` / `$1DCE` | the upgrade screen (`$1DCA` cleared with them): the record stored back, and the message parameters (`$1DCC` also the chosen tier) | [UNIT_TYPES.md](UNIT_TYPES.md) |
| `$1DF0` / `$1DF2` / `$1DF4` | the walking Metal Marine on OPTIONS: tilemap half, frame, step | [SYMBOL_MAP.md](SYMBOL_MAP.md), [UNUSED.md](UNUSED.md) |
| `$7E:1E00` | the nine-word column `IsoTile_OrColumn` composites | [RENDERER.md](RENDERER.md) |
| `$7E:1F00` | a second column beside it: `Map_WriteCellXY` copies a shape from `$7F:0000` there and tests the two ORed for overlap | (code, `$02:8A2E`, `$02:8AC7`) |
| `$7E:1300`-`$7E:14FF` | scratch: `MapRecords_ListByFilter`'s two island lists, a record index per byte (`$1300` the AI's island, `$1400` the player's), and the four 64-byte entity blocks; `Scratch1300_Clear` zeroes it between uses | [the upload lists](#the-entity-list-is-segmented-into-four-ranges) |
| `$7E:2010` | where the boot's clear of `$7E:2010`-`$FFFF` begins | [PHASE2_AOT.md](PHASE2_AOT.md) |
| `$7E:3000` | the tile words the island's shapes are made of, decompressed from `$10:E800`: `IsoShapes_Build` copies them into the shapes at `$7F:0000`, `Anim_StepAndUpload` and `Tilemap_RowBase` read them too | [ROM_MAP.md](ROM_MAP.md#the-wram-decompressor-00da4b) |
| `$7E:6000`-`$7E:60FF` | the AI's sweep queue, 128 slots of two bytes: `+$00` a cell's x, `+$01` its y, a zero word free. `SweepQueue_Step` takes the head each call, writes that cell back to its terrain from `$7E:6800`, and moves the rest up | [AI_AND_ECONOMY.md](AI_AND_ECONOMY.md), (code, `$02:EBDB`) |
| `$7E:6800`-`$7E:6FFF` | the derived terrain class, a byte per cell | [MAP_FORMAT.md](MAP_FORMAT.md) |
| `$7E:7000`-`$7E:7FFF` | the map, a word per cell, the terrain id in the high byte (`$7001,X`); `Ai_PickGunPodFromList` reads it at fixed offsets around a cell (`$7E:6FBE,X` and on) | [MAP_FORMAT.md](MAP_FORMAT.md) |
| `$7F:0000` | the isometric shapes, and the decompression target of many screens | [RENDERER.md](RENDERER.md), [ROM_MAP.md](ROM_MAP.md) |
| `$7F:0002`, `$7F:0004`, `$7F:006C`, `$7F:0498` | OPTIONS' tile tables: cursor, digits, sound mode, the password's edit cursor | [SYMBOL_MAP.md](SYMBOL_MAP.md) |
| `$7F:0200` | the namco logo's animation frames, decompressed there (`$2F:FBA0`): `Boot_AnimateLogo` queues two 16-tile rows of one frame each boot frame; `$7F:0040`, the logo's colours, is what `Boot_FadeLogoPalette` fades | [ROM_MAP.md](ROM_MAP.md) (the decompression targets) |
| `$7F:7000`-`$7F:71BF` | the briefing screen's line table: cleared by `Briefing_LoadScreen` and `Briefing_Leave`; from `$7F:7020` a word per line: `$0100` or 0, which `Briefing_ShowPicture` rewrites to close the picture panel and open it again around a new picture, and otherwise all 0 but the one line `Briefing_SweepScanline` sets to 1, which moves up the picture a line a frame | (code, `$00:A8D4`) |
| `$7F:3000` | the attack map's cell grid: `Scene6_P1_Hold` copies cells' classes into it from `$7E:6800`, and `Hud_TileIndexFromCoord` reads the cell under the cursor (`$1B02`/`$1B04` plus the BG2 scroll), plus one, into `$1B28` | (code, `$03:A902`, `$03:B59B`) |
| `dp $92` | where `Record_SelectVramBase` leaves the `dp $3C` it replaces, when that was not `$2000`; nothing compiled reads it by address | (code, `$02:A7E0`) |
| `$1256` | set to 6 by `Mode11_LoadLandingView`; nothing compiled reads it by address | (code, `$02:9E79`) |
| `$7E:18FF` | `Scene5_P6_Trig` clears the effect list, then writes `$FF` to its first byte and 0 to this, its last | (code, `$03:A1F8`) |
| `$7E:5F26`, `$7E:5F3A` | two words of a tilemap kept in WRAM, whose tile numbers say where `Gfx_UploadPanelStrip` puts its two rows of tiles | (code, `$00:958F`) |
| `$7F:0040` | the conversation script, expanded | [ROM_MAP.md](ROM_MAP.md), [UNIFIED.md](UNIFIED.md) |
| `$7F:2000`-`$7F:21FF` | the HUD's tile table, decompressed from `$0D:8000` for the battlefield: the digit tiles from `$7F:2004` (the decimal pushers), single tiles at `$2002`/`$2024`, runs from `$2178` | [ROM_MAP.md](ROM_MAP.md) (the decompression targets) |
| `$7F:0800`, `$7F:1000` | the walking Metal Marine's frames; `$7F:1000` is also the wipes' window table | [UNUSED.md](UNUSED.md), [SYMBOL_MAP.md](SYMBOL_MAP.md) |

## `$7E:0350` — the CPU register shadow

`Registers_InitShadowed` (`$00:82A1`) copies 14 bytes from `$00:82B6` into
**both** `$4200`-`$420D` and `$0350`-`$035D`, so the RAM block mirrors the CPU
registers one for one:

| Shadow | Register | Init |
|---|---|---|
| `$0350` | NMITIMEN | `$00` |
| `$0351` | WRIO | `$FF` |
| `$0352`-`$0356` | WRMPYA/B, WRDIV | `$00` |
| `$0357`-`$035A` | HTIME, VTIME | `$00` |
| `$035B`-`$035D` | MDMAEN, HDMAEN, MEMSEL | `$00` |

That names a value already in use elsewhere: `Frame_SetupAndDispatch`
(`$02:8B54`) writes `$0350 & $7F` to NMITIMEN each frame, i.e. it re-applies the
shadowed setting with the joypad-enable bit masked off. The shadow exists so
code can modify one field without reading back a write-only register.

## The metasprite table at `$01:8000`

`Oam_ParkMetaspriteSlots` (`$00:9408`) takes a metasprite id in A, doubles it,
and reads a pointer from `$01:8000`. The definition's first word is its **entry
count**; the routine then parks that many OAM slots (writing `$E000`, i.e.
off-screen) from the `dp $34` cursor and advances it.

### The two OAM bounds are region edges, not competing limits

`Oam_ParkMetaspriteSlots` bounds the cursor at `$0200` — 512 bytes, all 128
entries — while `Oam_SetCursorClearRest` computes `($A0 - cursor) / 4`. Both
treat `dp $34` as a byte offset, so the second looked like a contradiction.

Following `$1274` resolves it. That word is a **saved cursor mark**:

| Site | |
|---|---|
| `$02:8B6C` | `LDA #$0020 / STA $1274` — `Frame_SetupAndDispatch` seeds it at `$20` |
| `$02:8DBA`, `$02:915D` | save the live `dp $34` into it |
| `$02:8CE8`, `$02:912D` | read it back |

So `$20`..`$A0` is a **reserved OAM band** — 32 entries — that
`Oam_SetCursorClearRest` rewinds and blanks each frame, while `$0200` is the
hard end of OAM for everything else. Two edges of different regions, both
correct.

## `$7E:1800` — the effect list

Two tickers walk this list and they agree on its shape. `Effects_TickAndDraw`
(`$03:9901`) increments `+$00` and, while it stays under `$80`, draws sprite
`$0253 + counter/8` at the coordinates in `+$02` and `+$04`.
`Effects_TickPolar` (`$03:958C`) increments the same field, stops at `$0040`,
and instead reads `+$02` as an **angle** and `+$04` as a **radius**:

```asm
LDA $1802,X / JSL Trig_Cos / STA $60
LDA $1804,X / STA $62 / JSL Math_SignedMul16
LDA $66 / ASL $64 / ROL A / ASL $64 / ROL A     ; times 4
CLC / ADC #$0080
```

So the two fields are read as a coordinate pair by one ticker and as polar
components by the other, and `+$00` is a shared frame counter that retires the
entry. The stride is 8 bytes and `+$06` is read by the polar one.

Scene 0 starts it from ROM: `Scene0_P0_Hold32` (`$03:8844`) zeroes the list,
then copies `$C0` bytes from `$08:8080` to `$7E:1840`, its entries from the
ninth on. (The same page is the attack map's order list above at another
time.)

## `$7E:1B00` — the attack-map state block, and the tilemap cursor

Collecting every absolute access to `$1Bxx` in banks `$00`, `$02` and `$03`
gives 49 word-aligned offsets in two distinct clusters, with a 160-byte hole
between them.

### `+$00`-`+$4E` — the attack map

Forty consecutive words, and the routines that touch them are almost entirely
the attack-map and scene 2/6 family. Sub-groups are visible from who uses what:

| range | used mainly by |
|---|---|
| `+$00`-`+$08` | `Scene3_PictureDispatch`, `AttackMap_DirTest*`, `Scene2_Sub*` |
| `+$0E`-`+$32` | `AttackMap_ScrollKeys` and `Scene2_SubRedraw`, together — a viewport block |
| `+$36`-`+$4C` | `Hud_DrawStatusPanel`, `AttackMap_PlaceSlotIcon`, `AttackMap_MarkFreeSlots` |
| `+$4E` | `AttackMap_ChooseUnit`, `AttackMap_DirTest_Up`, `AttackMap_DirTest2_Up` |

The panel's order slots, two words further on, read off `AttackMap_PlaceSlotIcon` and `AttackMap_MarkFreeSlots`:

| Address | Size | Status | Description |
|---|---|---|---|
| `$1B36` | word | Verified | the chosen unit's icon, an offset into the tile table at `$7F:2000` (four words, 2 x 2) |
| `$1B38` | word | Verified | which row of slots: 0 MISSILE, 2 M. MARINE |
| `$1B3C` | word | Verified | missiles placed, 0 to 4 |
| `$1B3E` | word | Verified | Metal Marines placed, 0 to 3 -- the same three the AI is held to |

`+$00` is what `Scene3_PictureDispatch` (`$03:C02F`) dispatches on, and `+$04`
is the counter it increments on the way in. That makes this the fourth
dispatch level in the game after `$80`, `$82`/`$84` and `$86`/`$88` — and the
only one whose state does not live in direct page.

`AttackMap_DirTest_{R,L,D,U}` and their byte-for-byte duplicates
`AttackMap_DirTest2_*` both work on this block, which is consistent with them
being one screen's two sub-states.

### `+$F0`-`+$FE` — the tilemap cursor

Eight words at the top of the page, and a different cast entirely:
the stock message engine -- `Msg_StepAndDispatch` and its control-code
handlers.
`$1BF0` is the script cursor — step by 2, and
when bit 6 comes out clear add `$40` to jump a tilemap row.

`+$BD` is the one access outside both clusters, written twice by
`Scene0_P3_DrawAndLoad` and `Scene0_P3_Advance`. It is not word-aligned with
either block and nothing else touches it.
