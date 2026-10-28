# Metal Marines Enhanced, as a second tier

RedMage77's *Metal Marines Enhanced* (credited in the ROM as Michael Carter)
adds a split-screen two-player mode, twenty new levels under Hard Mode, and a
handful of quality-of-life changes. This is where those enhancements stand in
this recomp.

## The patch wants a headered ROM

The download called `Metal Marines Enhanced Patch.sfc` is not a ROM at all.
It begins with `PATCH`: it is the IPS, renamed. Its highest offset is
`0x180200`, which is 1572864 + 512 — the size of the ROM **with** a copier
header. Applied to a headerless image every offset lands 512 bytes early:
tiles in the wrong places, wrong colours.

    python - <<'PY'
    rom   = open("metalmarines.sfc", "rb").read()
    patch = open("Metal Marines Enhanced Patch.sfc", "rb").read()
    # prepend 512 bytes, apply, strip them again
    PY

The result is 1572864 bytes and boots clean: the title screen reads HARDMODE
/ PASSWORD and credits the enhancement mod. Its own header checksum is stale
(stored `A2A2`, computed `BD09`); nothing checks it.

`metalmarines_enhanced.sfc` is not committed — it is derived from the
copyrighted ROM, like everything else under `.gitignore`'s ROM rules.

## What the hack changes

15.2% of the ROM's bytes, but not evenly. The program banks are rewritten
wholesale and three empty banks are filled:

| bank | changed | |
|---|---|---|
| `80` | 97.2% | the main program |
| `81` | 37.9% | |
| `82` | 82.5% | |
| `83` | 93.0% | |
| `8B` `8C` `8E` `93` | under 15% | tables |
| `9E` `9F` `A6` | 100% | were `FF` filler; now the new maps |
| `AF` | 3.4% | |

An island map is 32×32 cells of two bytes = 2 KB, and they sit end to end.
The original has **40** of them from `84:8000` through `86:B800` — twenty
stages, two islands each. The Enhanced ROM has **82**: the original forty
byte-for-byte where they were, and forty-two more in `9E`, `9F` and `A6`.
That is the bulk of the new data, 84 KB of it. They are played after the title menu's third choice
(`$1D68` = 1): `Title_StartOrPassword` sets `$021A`, and `Stage_LoadAndInit`
copies the stage's islands from `$9E`, `$9F` and `$A6` instead of `$84`-`$86`
([RAM_MAP.md](RAM_MAP.md#the-enhanced-hacks-own-variables)).

## The renderer transfers unchanged

The widescreen work reconstructs the isometric battlefield from game state
and is checked against the PPU pixel by pixel. Driven from a cold boot with
the same scripted input through the Phase-1 interpreter, which runs any ROM:

| | terrain (`MM_AR_ORACLE=1`) |
|---|---|
| original | 100.0000% of 241,246,208 pixels |
| Enhanced | 100.0000% of 507,895,808 pixels |

Half a billion pixels, exact. The engine under the new code is the same one,
so the iso buffer, the camera variables and the tile lookups all still hold.

(`MM_AR_ORACLE=2`, the BG3 oracle, reads 2.47% on the original and 1.25% on
the Enhanced ROM over the same runs. That is the measurement, not the ROMs:
it compares a BG3-only reconstruction against a picture the game is fading
and colouring, and over a long cold boot it means nothing on either.)

## Recompiling it

Its own cfg directory, its own generated C, its own executable -- the tier for
the original is untouched, because the generated code names its functions
after the addresses it found and two ROMs cannot share one binary.

    bash tools/regen.sh --tier enhanced
    cmake --build build-aot --config RelWithDebInfo \
        --target MetalMarinesEnhancedAOTHost

`recomp-enhanced/*.cfg` declares no `func` roots: the original's are addresses
traced in *that* ROM and would point at different code here. Its five roots
are the architectural vectors; the rest is reached through what the cfgs
declare about the hack's own code, and gives **916 compiled variants, every
one exact, none left to the interpreter**:

* **52 dispatch sites**, `indirect_dispatch`. The hack rewrote the original's
  `PER ret-1 / JMP (table,X)` call into `NOP / NOP / NOP / JSR (table,X)` --
  six bytes for six bytes, the same call, and just as invisible to static
  analysis. The tables are read from the ROM by the extent rule of
  `tools/recover_dispatch.py` and checked against the decoded instructions,
  because a table followed directly by code is invisible to that rule:
  `$80:DC98`'s table at `$DBFB` is fourteen entries, not the sixteen the rule
  reads, and `$83:BD19`'s ends at `$BD28`. Each matches its counterpart in the
  original where there is one -- the screen-mode table `$80:86B6` has the same
  26 entries as `$00:8683`, the sub-mode table one more than the original's
  16. `$80:E187`'s table reads as 13 under the rule (the original's `$00:D8EE`
  trap exactly, filler and zeros past its end) while the ROM bounds the index
  to 11 (`DEC A / CMP #$000B`).
* **Among them, five self-operand `JMP (table,X)`** (`$83:BCDF`, `$BCF1`, `$BD05`, `$BD19`,
  `$C138`), whose table starts at their own operand, as `ptrtail` target
  lists. Entry 0 decodes the operand as code and is left out; the `ptrtail`
  switch sends any unlisted pointer to the interpreter, which runs it as the
  CPU would. `$83:B153`, `JMP ($0004,X)`, the original's hover panel
  `$03:B05B`, has its 18 handlers from the 34 six-byte entries at `$83:B4E2`.
* **Two BRKs that are no-ops.** The hack inserted `00 00` at `$80:B577` and
  `$82:D07F` (at the second it widened the `BNE` before from +8 to +10 to step
  over them). The native BRK vector points at a bare `RTI`, so each is an
  interrupt round trip and nothing else; `brk_rti <pc16>` (patches/0006)
  decodes it as a fall-through and compiles the round trip.
* **`$8F:870D` is `JSR $B8B1` into 2 KB of zeros** -- never taken, or a bug in
  the hack -- and is declared `noreturn_jsr`; `$8F:9C03` to the end of the bank
  is 25 KB of zeros, declared `data_region`.
* **The main loop**: `exit_mx_variant 808698 1 0 1 0`, proven by induction as
  the original's `$8665` is.

## Versus mode in the widescreen

The screen is split at line 112, and the split is one HDMA write: BG1 and BG2
HOFS read, in one capture, 996 for lines 0-111 and 868 from 112 down, while
the vertical scroll stays 590 for both (`MM_AR_ROWINFO=1` prints that per
line). The two halves are two views of the world, and the scroll register
alone does not say which: `join_scroll` takes the fine position from it and
resolves which wrap of the plane it means from a camera in WRAM -- `$20`/`$22`
for the upper player, **`$0220`/`$0222` for the lower one**. In that capture
the second camera reads 5988 and 590, whose low ten bits are 868 and 590,
the lower half's scroll registers exactly.

The camera is read per row, as the hardware does: a row's scroll register
says which of the two shadows it agrees with, and the second may only be
chosen when that register has actually moved since line 0. No screen in the
original game moves it, so there the first camera stays the only one.

There are two HUDs, one per half, so the single-screen layout (menu column at
the canvas's left edge, the right group at its right edge) does not apply: a
split screen keeps the view exactly as the game drew it, menus and all,
against the canvas's left edge, and only the map beside it is continued.

## Where it stands, measured

Driven headlessly from a cold boot with the same scripted input through each
ROM's own hybrid host, 12,000 frames, canvas 684 wide:

| | terrain oracle |
|---|---|
| original | 100.0000% of 240,156,672 pixels |
| Enhanced | 100.0000% of 515,407,872 pixels |

And versus mode with the camera moving — the pad walked right, left, down
and up for 900 frames from the save state — 100.0000% of 51,609,600 pixels.
A standing camera would prove little; this is the second camera holding while
both halves scroll.

## Vectors and FastROM

The host reads the reset and NMI vectors from the ROM (`MmReadVectors`): the
Enhanced ROM's NMI handler is at `$81E7`, the original's at `$81D5`, and its
reset vector at `$8032` is `JML $808036` into the `$80` mirror.

The hack's first act is `STA $420D` -- FastROM, which makes an access in banks
`$80`-`$FF` cost six master clocks instead of eight -- and it then runs from
`$80`. The hybrid host weighs that: `g_memsel` in `common_rtl.c` tracks the
register and the emitted blocks charge accordingly. Phase 1's device CPU does
not model `$420D` and paces the whole ROM as SlowROM, so the guest gets less
done per frame there: the hybrid host runs ahead of Phase 1 by about 3% (six
frames by frame 300, eighteen by 600) with the same pictures. For this ROM
the check against Phase 1 is the picture, not the frame number; the original
never sets the register, and there the two agree frame for frame.

## The unit limit: the hack raises it to 80 and guards nothing

The hack adds no check to keep the extra units in bounds, and needs none for
the number it picked. The hack
changes one constant and leaves the routine around it byte for byte:

| | | |
|---|---|---|
| original | `$00:C236` | `C9 40 00` `CMP #$0040` -- 64 |
| Enhanced | `$00:C78F` | `C9 50 00` `CMP #$0050` -- **80** |

The same routine, moved by the rewrite of bank `$80`: count the island's
records, add eight when the selected type is `$48`, compare, and branch to
the `LIMIT OF UNITS` message. Nothing else about it changed.

Neither did anything behind it:

* `$03:8000`, the free-slot search, still walks the record array and stops
  at `CPY #$0100`, returning carry set when all 256 slots are taken. The
  caller branches straight out on that.
* `$02:E8B6`, the list clear, is still an `MVN` of a fixed `$01FE`+1 bytes
  over `$1300` -- 256 index bytes per island.

So the structures were already sized well past 80: 256 records of 64 bytes
at `$7E:8000` is 16 KB, and the island lists hold 256 entries each. Raising
the constant to 80 stays inside all of them, which is presumably why no
further guard was added.

Save states carrying **81** and **93** live records run, and a fabricated one
with 123 runs 4000 frames. The index list `MapRecords_ListByState` builds at
`$1C80` would reach `$7E:1D00`, the stage number, at its 65th entry, but it is
not records-proportional: it holds 16 to 18 entries whether 0 or 93 records
are alive.

The cheat in the F10 menu raises the same byte, to the same 80, which is its
hard ceiling: `MM_AOT_LIMIT=<n>` can lower it for testing and is refused above
it.

## Bank `$02` moved, and two renderer tables with it

The renderer reads two tables of bank `$02`, which the hack rewrote by 82.5%
and moved:

| table | original | Enhanced |
|---|---|---|
| factory rate (`$00:D0FF`'s index) | `$02:F8E6` | `$02:F93B` |
| build times, a word a type | `$02:FCA4` | `$02:FCF9` |

Both moved by `$55`, and **the contents are identical** -- the hack changed
neither the rates nor the build times, only where they sit. At the original
offsets the Enhanced ROM holds other data (the build times read as zeros), so
each table is found by its own contents: the rates are the run `256 384 512 640 768` as little-endian
words, and the build times the run `15 25 25 25 20 0 0 0 3 20 26 255 12 14`
for types `$3D`-`$4A`, whose 255 is the ICBM's and the only one in the
table. Both ROMs also carry the rate signature once in bank `$00`, so a
match in bank `$02` wins. With them the hack's info window reads
`PACE UP SUM: 300` for four factories, and an upgrade in progress runs 25%,
50%, 75%.

## Names

All 889 routines carry a name (`tools/decomp_status.py --cfg recomp-enhanced
--gen src/gen-enhanced`). Most come from the original: the hack's banks are
mostly the original's code, moved and changed in places, and
`tools/name_from_original.py` names each routine the hack still shares with
the original after it, as a `symbol` line -- a name only, no root, nothing the
analysis sees. A match is one of:

* **exact** -- the same instruction sequence as one named original routine,
  comparing opcodes and the operands relocation cannot move (direct page,
  immediates below $8000, WRAM and register addresses), with the hack's
  `NOP x3 / JSR (table,X)` counted as the original's `PER / JMP (table,X)`;
* **calls** -- a matched pair calls equally many routines in the same order,
  so the unnamed callees correspond;
* **fuzzy** -- at least 0.8 similar and 0.1 clear of the runner-up;
* **callers** -- the one free original routine that calls every named callee
  of an unnamed one, still at least 0.6 similar;
* **aligned** -- where the hack added or dropped calls, the two call lists
  aligned on their named callees pair the unnamed runs between anchors
  (0.6 similar);
* **table** -- in a matched pair, the n-th dispatch table of each pairs entry
  by entry, while every entry named on both sides agrees. This names the
  26 screen-mode handlers (`Mode00_Boot` ... `Mode24_Nop`, the same modes in
  the same order), the `SceneChain_Run` runners and exits, the steps of scene
  0, the ICBM and mode-13 states, and the four `JMP ($xxxx,X)` routines
  behind `$83:BCC7` (`Face_Set0`-`3`).

A fingerprint is the walk of `tools/dis65816_mx.py`, and the tool matches with
two: one with the cfg's exit widths alone, which stops at the first call it
cannot prove -- the right length for routines the hack changed only past such
a call -- and one with the exit widths the generated code relies on (the
manifests), which goes on. Where the results disagree, the call graph decides:
a contested name whose named caller's original does not call it is dropped.
Every match is also dropped if it names a callee the original routine does not
call, and a pseudo-routine of the original -- a cfg `func` whose comment says
*not a routine*, a table's overrun word landing inside a real routine -- is
paired only by table position, never by likeness to the routine it lands in.

`symbol` lines outside the generated block are the hand section: the tool reads
them, never rewrites or reuses them, and starts its matching from those whose
name the original has. The hand names are the versus mode's code (below), the
bank-`$8F` copies, routines the hack changed past the rules, and twins the
rules cannot tell apart: `Scene2_Dispatch` and `Scene6_Dispatch` are the same
seven-phase `LDX $86 / JMP (table,X)` -- the scene-2 runner `$80:E52A` calls
`$83:A77A`, whose phases are the attack map -- and `MapRecords_BuildDrawList`
and `MapRecords_ListByState` are two walks over the records much alike, told
apart by their state tables (`RecordAnim_*` at `$80:DC17`, `Record_Tick*` at
`$83:8023`, the original's own address for it).

| | |
|---|---|
| routine entries | 889 |
| named by the tool | 789: 576 exact, 48 calls, 84 fuzzy, 3 callers, 5 aligned, 73 table |
| named by hand | the rest, 98 `symbol` lines |
| not yet named | **0** |

Low similarity scores on a few table pairs are entry-width artefacts of the
fingerprint: `Mode23_Ending` and `Icbm_NextInQueue` are the original
instruction for instruction. `$82:C208` is `Mode11_TableOverrunA` here too:
the hack kept the bytes `08 C2` after mode 11's table, and the pointer lands
inside the flak stepper. `$80:B4E2`, the routine with the inserted `BRK`, is
`Ending_LoadScreen`, which in the original contains the clearing loop at
`$00:B242` the BRK sits in front of.

Two the hack extended rather than replaced: `Operation_SelectAdviceOrStart`
and `Operation_TakeChoice` have a **third** choice on the OPERATION screen --
`$8E` cycles 0, 1, 2 with a third lamp at VRAM `$6269`; choice 2 sets `$0210`.

## Versus mode's code

VS is the third choice on OPERATION (ADVICE / START / VS): driven headless,
`MM_AOT_INPUT='1000:6:8,1300:6:20,1360:6:100'` (Start on the title, Down,
A) reaches the split-screen base deployment in mode 6 at frame 1439. The
input masks are the runtime's button order -- B 1, Y 2, Select 4, Start 8,
Up 10, Down 20, Left 40, Right 80, A 100, X 200, L 400, R 800, pad 2 the same
shifted 12 bits -- not the joypad register's.

`$0210` is the switch: 48 routines read it. Player 1 keeps the original's
variables; player 2 gets copies of player 1's routines over a set of his
own, most of the new WRAM at `$7E:0200`-`$02FF`:

| | player 1 | player 2 |
|---|---|---|
| cursor (last) | `$1DC0`/`$1DC2` (`$1DC4`/`$1DC6`) | `$02C0`/`$02C2` (`$02C4`/`$02C6`) |
| camera | `dp $20`/`$22` | `$0220`/`$0222` |
| tilemap position (target) | `$1DE4`/`$1DE6` (`$1DE0`/`$1DE2`) | `$1DEC`/`$1DEE` (`$1DE8`/`$1DEA`) |
| terrain tilemaps | VRAM `$6000`/`$6800` | VRAM `$5000`/`$5800` |
| state | `dp $84` | `$0284` |
| cursor blink | `$1DB4` | `$022C` |
| price line | VRAM `$7D42` | VRAM `$7DE1` |

The bank-`$8F` routines that are player 2's version of an original one are
named `Vs_P2` + the original's name; the ones that are plain copies, kept in
bank `$8F` for its own `JSR`s, the original's name + `_8F`. Base placement
is `Vs_P2BaseDeploy_StateDispatch` (`$8F:859A`) through five states on
`$0284`, beside player 1's eight on `$84`. In the hack the money cost table
is at `$82:F9F9` and the energy table at `$82:FBF9`, both moved `$55` with
the rest of bank `$02`.

**Mode 7 for player 2** is `Vs_P2UnitDeploy_SubModeDispatch` (`$8F:87F2`):
`$0284` through a table in the original's sub-mode numbering, where the
sub-modes player 2 does not have -- the attack map, arming by menu, the
radio, the start page -- are one bare `RTS`. He levels with Y and changes a
marine's arm with X instead (`Vs_P2LevelAtCursor`, `Vs_P2CycleMarineArm`).

**ATTACK in versus mode is armed on the map.** The menu's ATTACK (icon 3)
goes to a sub-mode the hack added, 16 (`Vs_Mode07_ArmOnMap`, and
`Vs_P2Mode07_ArmOnMap` for player 2), instead of 5 and the attack map's
panel. The cursor picks the side's own launchers, ICBM silos and marines;
each one armed costs its energy at once ($82:FBF9) and goes into a list --
`$0290`-`$0293` and `$0294`-`$0296` for player 1, four launchers and three
marines, `$0297`-`$029D` for player 2 -- with its cell redrawn as armed. A
again disarms it and returns the energy; B disarms all. Start launches:
`$029E` says which side attacks, `$02A0` steps through its armed slots
(`Vs_ArmLists_NextSlot`), and when the targets are given
`Vs_AttackMap_EndOrders` disarms the side again -- the energy goes back,
because the launch itself pays, as in the original. Player 2's launchers
are the enemy's types, `$51` and `$52`, and he spends the AI's resources,
`$1DA8` and `$1DAA`.

**Player 2's island is turned to face him.** `Vs_SetIsland0Turned`
(`$8F:9A18`) mirrors island 0 -- the AI's in the original, player 2's here
-- in y: rows y and 31 - y swap, the records' y and the ICBM queue's targets
go through `31 - y` (`$8F:9978`), and every terrain id through its mirror
image (`$8F:9998`, pairs of slopes and shapes); `$021C` holds whether it is
turned. Through `$8F:9291` his units are drawn as the player side's types
(`$51` -> `$3C`, `$52` -> `$53` and so on) and, for the attack map, written
back as their own (`Vs_Island0_ShowPlayerTypes`, `Vs_Island0_ShowOwnTypes`).
The split itself is HDMA: channels 3 and 4 to BG1HOFS/BG2HOFS and 5 to BG1SC
(`Vs_SetupSplitScreenHdma`), switched with the HDMAEN shadow
(`Vs_SplitScreenOn`/`Off`). When player 2 attacks, `Vs_P2InputAsP1` copies
pad 2 over pad 1's variables, so the single-screen attack map and operation
need no versions of their own.

**OPTIONS** has a new row, REMOVE VS UNITS (`$0214`, `$82` state 14,
`Options_RowRemoveVsUnits`): YES removes the stage's bases so each player
places his own (`Vs_RemoveStageBases`); NO keeps the stage's units, maps
the terrain through `$8F:9311` and gives player 2 player 1's funds
(`Vs_KeepStageUnits`, in `Vs_Begin`). The PASSWORD row also takes R/L for
the FIELD MAP (`$1D00`, 0-19), X for versus mode and Y for that switch.

**Every game, not only versus:** the hack's mode 7 takes Y to level the cell
under the cursor and X to change a marine's arm (`Deploy_LevelAtCursor`,
`Deploy_CycleMarineArm`), and its reset vector is `JML $808036` into the
FastROM mirror (`Reset_InMirror`).
