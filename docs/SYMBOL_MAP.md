# Metal Marines semantic symbol map

Hand-curated index of what each address *means*, with its confidence and the
evidence for it. The names are the ones in the bank cfgs (`func` lines), and
so the ones in the generated C: every compiled routine has one --
824 on stock, 842 on unified (`tools/decomp_status.py`). The cfg comment on
each `func` line carries the routine's detail; this map collects what is worth
having in one place.

Convention adopted from
[ar-recomp](https://github.com/DerrickGold/ar-recomp)'s
`docs/research-symbol-map.md` -- see
[HARMONIZATION_ar-recomp.md](HARMONIZATION_ar-recomp.md).

## How a routine gets into the cfgs

Every compiled routine starts at a `func` root, and every root's entry widths
are measured or proved, never assumed:

* entry points the game uses, with the widths they are entered at --
  `MM_MX_CENSUS` over a cold boot and every save state, folded into cfg roots
  by `tools/mx_census_merge.py` (a generated block between markers; it never
  touches hand-written lines). It follows the landings of indirect `JMP`s as
  well as `JSR`/`JSL` targets, because the per-screen code is entered through
  `JMP (table,X)` -- nothing pushed, nothing returned, no call to watch;
* the dispatch tables, `indirect_dispatch`, with extents read from the ROM by
  `tools/recover_dispatch.py`. An extent too long compiles the filler behind
  the table as code; too short leaves handlers out;
* the graphics pointer tables as `data_region`, so the decoder never wanders
  into them;
* exit widths proved by `tools/prove_exits.py` (`exit_mx_variant`), and proved
  again on every regeneration by `tools/check_exits.py`.

That gives 838 roots and 866 compiled variants on stock, all exact, none left
to the interpreter ([PHASE2_AOT.md](PHASE2_AOT.md)). `tools/mx_coverage.py`
checks the result against the captures: every (address, width) pair they
execute has a compiled variant.

Getting `entry_mx` wrong is a **throughput** mistake, not a correctness one:
the emitter wraps each entry in a `void <Name>(CpuState *)` alias that switches
on the runtime M/X flags and routes any width it has no compiled body for to
the interpreter. A wrong exit width is not so forgiving -- the decoder resumes
every caller at it.

## Confidence and promotion rules

| Status | Meaning | May rename a generated symbol? |
|---|---|---|
| **Observed** | A call pattern or effect was seen, but the full contract is not mapped. | No |
| **Mapped** | Inputs, outputs, major state, and callers are understood well enough for a provisional semantic name. | Not during active bring-up |
| **Verified** | Static disassembly and runtime evidence agree, including side effects. | Candidate for a stabilization pass |
| **Stable** | Verified, regression-tested, adopted as a public generated-code name. | Yes |

Rules:

1. The `bank:address` is the permanent identity; candidate names may improve.
2. Prefer a generic address over a confident-sounding but incomplete name.
3. Record a routine's *contract*, not just the bug that exposed it.
4. **Direct-page locations are often scratch with caller-specific meaning.
   Do not promote them to global variables unless the meaning is truly
   stable.** `dp $18` read under `D=$1300` means something unrelated, and
   `AttackMap_GlideTo` (`$03:AF60`) writes `dp $10`, the held-joypad mirror,
   to fake input.
5. Rename cfg symbols separately from behaviour changes, then regen and
   re-run regression (`--qualify` + the save-state sweep).

## Input

| Address | Candidate symbol | Status | Contract / observation | Evidence |
|---|---|---|---|---|
| `$00:8248` | `Input_MirrorRawJoypad` | Verified | Per-frame: reads `$4218`/`$4219`, stores held state to `dp $10`/`$11` and edge state to `dp $18`/`$19`. `$11`/`$19` mirror `$4219` — B, Y, Select, Start and the D-pad; `$4218`'s low nibble is the one that is always 0. | `MM_WATCH` on `$000010`/`$000018` |
| `$00:8C21` | `Input_ProcessEdgesAndRepeat` | Verified | Maintains `$7E1000/1` (held), `$7E1002` (press-only edge), `$7E1004/5` (effective trigger), `$7E1006` (repeat countdown). The high bytes `$1001`/`$1005` carry the directions. | `MM_WATCH`; frame-by-frame WRAM dumps |
| `$00:8C53` | inside `Input_ProcessEdgesAndRepeat` | Verified | Second write site for `$7E1004` only — re-pulses on the auto-repeat tick (16-frame initial delay, then every 12). `$1002` is *not* re-pulsed, making `$1002` a strict subset of `$1004`. | `MM_WATCH` write-site census |

## Screen / mode dispatch

| Address | Candidate symbol | Status | Contract / observation | Evidence |
|---|---|---|---|---|
| `$00:8683` | `ScreenMode_JumpTable` | Verified | **26** entries (modes 0-25), indexed by `dp $80` via `LDA $80; ASL; TAX; PER $867C; JMP ($8683,X)` at `00:8671`. `PER` makes it a call: handlers `RTS` to `$867D`. The table runs to `$86B7`, exactly its lowest forward target; entry 25 (`$80E6`) is mid main loop, decoded as code. Declared as `indirect_dispatch`. | Disassembly + table extent recovered from ROM + `MM_ADDR_TRACE` |
| `$00:894C` | `Mode06_BaseDeployment` | Verified | Mode 6 handler (base-deployment screen, `savestate_1`). | `MM_ADDR_TRACE` |
| `$00:8A28` | `Mode07_UnitDeployment` | Verified | Mode 7 entry; thin wrapper onto `00:B74A`. | `MM_ADDR_TRACE` |
| `$00:B74A` | `Mode07_SubModeDispatch` | Verified | Reads sub-mode `dp $84`, dispatches through its own table at `00:B77C`, sixteen sub-modes. | Disassembly |
| `$00:8955` / `$00:873C` | `Mode09_AttackMap` / `Mode22_UnitData` | Verified | Two different `dp $80` values that converge on the same bank-`$03` movement handler. Mode 9 delegates via `JSL $02DBC0`; mode 22 sets `dp $84=$18` then `JSL $00DBE2`. | `MM_WATCH` showing both read the same four bank-`$03` sites |
| `$00:89F0` | `Mode11_RobotControl` | Mapped | Mode 11 (robot on enemy territory, `savestate_8`); delegates to `JSL $028B54`. | `MM_ADDR_TRACE` |

### Which table entry is which screen

`tools/map_screens.py` cross-references the table against which save state
spends its frames in each entry. A save state is a known situation, so the
entry a run lives in is that situation's handler. Over the nine wide captures:

| idx | target | frames | reached by | reading |
|---|---|---|---|---|
| 2 | `$8A13` | 9723 | cold(9664), ss1(59) | `Mode02_Intro` — the cold boot spends 9664 of its 10800 frames here, looping with the title screen |
| 4 | `$A639` | 7706 | ss2(3600), ss1(3466), ss7(596), ss3(44) | `Mode04_OperationScreen` — the OPERATION screen and Bowman's briefing (see below) |
| 5 | `$87B5` | 7023 | ss4(3537), ss3(3486) | `Mode05_Communication` — the enemy's message before a stage |
| 7 | `$8A28` | 4610 | ss5(3536), ss8(1074) | `Mode07_UnitDeployment` (ss5 is "can't buy anymore") |
| 11 | `$89F0` | 1920 | ss8(1320), ss6(600) | `Mode11_RobotControl` (ss8 is the robot on enemy territory) |
| 16 | `$87E5` | 5734 | ss7(2870), ss6(2864) | `Mode16_StageClear` — the stage-clear interlude; ss6 runs from it into the ending |

A scripted cold boot renders modes 4 and 5 (see "Mode 4" below): Start leads
through `Stage_LoadAndInit` into mode 4, the OPERATION screen with ADVICE,
START and the password, with Bowman's briefing behind ADVICE; both end in mode
5, Sergeant Kraft relaying the enemy's message. ss1 and ss2 sit in mode 4, ss3
and ss4 in mode 5.

**12 of the 26 entries are reached by none of these captures.** An unreached
entry is a gap in the save states, not dead code; modes 6, 9, 13, 18 and 22
among them are driven to and rendered below. Re-run `map_screens.py` when new
captures arrive.

## Mode 7: the command menu and its sub-modes

The battlefield is mode 7, and everything the player does on it is one of the
sixteen sub-modes `Mode07_SubModeDispatch` (`$00:B74A`) jumps to through the
table at `$00:B77C` (the `JMP` is at `$00:B75E`), on `dp $84`, each named from
the menu itself.

### The twenty commands, by the game's own names

The icon column is a 2 x 5 grid on two pages. `UnitDeploy_MoveAndSelect`
(`$00:C484`) keeps the column in `$1DB2` (0-1), the row in `$1DB3` (0-4) and
the page in `$1DB0` (0 or 2), and the icon index is
`row * 4 + page + column`. Every frame it draws the hovered icon's label from
the pointer table at `$00:C606` to VRAM `$7D28`.

The labels were read off the screen rather than decoded: `MM_AOT_POKE` set the
cursor to each of the twenty positions on save state 1 (with `$84 = 1`, so the
label is redrawn), and the frame was rendered. Save state 1 itself sits on
icon 15 and shows "M.M'S ARM", which is how the index formula was confirmed
before the rest were read.

| | page 1: building | | page 2: commands | |
|---|---|---|---|---|
| row 0 | 0 MISSILE | 1 AA-RADAR | 2 DUMMYBASE | 3 ATTACK |
| row 1 | 4 AAMISSILE | 5 I.C.B.M | 6 DUMMYUNIT | 7 LEVELING |
| row 2 | 8 M.MARINE | 9 SUPPLY-HQ | 10 GRID-MODE | 11 RADIO SW. |
| row 3 | 12 GUN POD | 13 ENG-PLANT | 14 UNIT DATA | 15 M.M'S ARM |
| row 4 | 16 LND-MINE | 17 FACTORY | 18 UNIT DEL | 19 BUILD UP |

What A does with each, from `$00:C52F` on:

| icon | effect |
|---|---|
| everything on page 1, and 2 and 6 | sub-mode 3, `BaseDeploy_FrameStep` -- placing it |
| 3 ATTACK | sub-mode 5 (A only), leaving for mode 8 |
| 7 LEVELING | sub-mode 9 |
| 10 GRID-MODE | flips `$1DBA` and applies the register block at `$00:C6DF` or `$00:C6D6` |
| 11 RADIO SW. | sub-mode 15 |
| 14 UNIT DATA | `INC $1D64`, which `Mode08_ArbitratePending` takes into mode 22, the info map |
| 15 M.M'S ARM | sub-mode 6 |
| 18 UNIT DEL | sub-mode 11 |
| 19 BUILD UP | sub-mode 12 |
| Start, any icon | saves `$84` in `$86`, sub-mode 10 |

### The sub-modes

| # | address | symbol | |
|---|---|---|---|
| 0 | `$00:B7A8` | `Screen_SetupWithMetasprites` | |
| 1 | `$00:C484` | `UnitDeploy_MoveAndSelect` | the command menu above |
| 2, 4 | `$00:C1BC` | `Deploy_PlaceStructure` | A in sub-mode 3 INCs into 4: places the selected type at the cursor, or refuses with a message (the unit limit is here, `$00:C236`); DEC `$84` back to 3. Nothing sets 2 |
| 3 | `$00:C424` | `BaseDeploy_FrameStep` | placing a building |
| 5 | `$00:B79C` | `Mode07_LeaveForPending` | `INC $80` into mode 8 |
| 6 | `$00:BA1D` | `Mode07_ArmPickMarine` | M.M'S ARM: pick the marine |
| 7 | `$00:BAF0` | `Mode07_ArmChoose` | M.M'S ARM: choose its arm |
| 8 | `$00:B8D0` | `Mode07_AlertNotice` | alert for a pending event |
| 9 | `$00:C094` | `Mode07_Leveling` | LEVELING |
| 10 | `$00:B90D` | `Mode07_StartPage` | Start from the menu |
| 11 | `$00:BDD1` | `Mode07_UnitDelete` | UNIT DEL |
| 12 | `$00:BC4B` | `Mode07_BuildUp` | BUILD UP |
| 13 | `$00:B86C` | `Mode07_MosaicReturn` | mosaic back into the battlefield |
| 14 | `$00:B893` | `Mode07_RadioCallNotice` | an enemy call is coming in |
| 15 | `$00:B997` | `Mode07_RadioSwitch` | RADIO SW. |

The cfg comments carry each routine's detail. The parts worth having here:

**What leaves the battlefield.** `Sim_TickAll` ends with an event check:
`$1100 | $0FC0 | $1204` puts sub-mode 8 up, `$1D62` sub-mode 14, `$1D64`
sub-mode 5. Both notices hold 120 frames on `$86` and then go to 5, and 5 steps
into mode 8, which sends each flag where `Mode08_ArbitratePending` says. The
writers settle what the two new flags are:

| flag | raised by | means | mode 8 sends it to |
|---|---|---|---|
| `$1D62` | `INC` at `$02:DF16` in `Ai_EvaluateConditions` | the enemy is calling | mode 21, `Mode21_PlayScene1` |
| `$1D64` | `INC` at `$00:C588` in `UnitDeploy_MoveAndSelect` | UNIT DATA was chosen | mode 22, the info map |

Both are cleared only by `Mode08_ArbitratePending`, as it takes them.

**`$1D60` is the radio switch.** `Mode07_RadioSwitch` is a yes/no on it --
Select, Left or Right flips it, A or Start stores it, B drops it. Save state 1
has it at `$FFFF`.

**`$1DA0` is the war funds** and `$02:F9A6` the cost of levelling one cell:
`Mode07_Leveling` subtracts one from the other and refuses with `Sfx_Play0A`
when the result would go negative.

**Arming a Metal Marine changes its unit type.** `Mode07_ArmChoose` writes the
chosen arm to all four arm slots `+$14..+$17` of the record and replaces the
record's type `+$02` from the table at `$00:BB94`, three entries further on
for types `$79` and up -- so each armament is a type of its own, and the two
families of marine have separate rows.

**The sub-mode 13 mosaic** writes `$2106` directly: block size counts down from
`$F` as `$8E` counts up to `$40`, on BG1 and BG2 (`| 3`).

## The ending: mode 23 and its sub-modes

There is one way in. `Mode16_StageClear` (`$00:87E5`) plays the stage-clear
interlude through `SceneChain_Run`; when it is done it advances the stage
`$1D00`, and at `$00:8810`, when the stage after the twentieth would begin, it
writes `$80 = $17` instead of 3 and puts the stage back to 0. No other
`LDA #$17 / STA $80` exists in the ROM.

`Mode23_Ending` (`$00:87A1`) calls `Ending_Body` (`$00:AEB5`), which
dispatches `dp $84` through `JMP ($AECE,X)`, and writes `$80 = 1` as soon as
`$80` is no longer `$17`. Measured on the hybrid host's save state 6
(`aot_state_6.bin`, the interlude after the last stage) with
`MM_AOT_WATCH=0080,0084`:

| frame | `$80` | `$84` | |
|---|---|---|---|
| 0 | `$10` | `$0C` | the interlude's scene |
| 1353 | `$17` | 0 | `Ending_LoadScreen` |
| 1372 | | 8 | `Ending_ScrollCredits`, `$86` to `$08B0`: 2224 frames |
| 3596 | | 9 | `Ending_FadeOut`, `$8E` to `$A4`: 164 frames |
| 3760 | | 10 | `Ending_Leave`, `INC $80` |
| 3761 | 1 | 0 | `Mode01_ResetForIntro` |
| 3835 | 2 | | `Mode02_Intro` -- the attract loop again |

The sub-modes, the table at `$00:AECE`:

| # | address | symbol | |
|---|---|---|---|
| 0 | `$00:B1AD` | `Ending_LoadScreen` | graphics from `$2E:F000/F100/F400`, music 5, window HDMA on channel 7, then 8 |
| 1 | `$00:B116` | `Ending_WipeClose` | unused |
| 2 | `$00:B017` | `Vram_BuildRowsFrom7C00` | unused here: one page of eight rows |
| 3 | `$00:B158` | `Ending_WipeOpen` | unused |
| 4 | `$00:B002` | `Ending_NextPage` | unused: back to 1, or on to 5 at the end of the page table |
| 5 | `$00:AFE5` | `Ending_PrepareFadeIn` | unused: the last page, window full, screen black |
| 6 | `$00:AFC5` | `Ending_FadeIn` | unused |
| 7, 11 | `$00:AF0F` | `Ending_Idle` | a bare `RTS` |
| 8 | `$00:AF10` | `Ending_ScrollCredits` | the staff roll |
| 9 | `$00:AF9F` | `Ending_FadeOut` | |
| 10 | `$00:AEE6` | `Ending_Leave` | clears `$7F:0000-$11FF` and `$84-$8F`, HDMA off |

The game enters 0, 8, 9 and 10. Sub-modes 1 to 7 are a second presentation
of the same credits -- page by page behind a window wipe, ending on a page
that fades in and stays -- which sub-mode 0 does not lead to; see
[UNUSED.md](UNUSED.md). `Ending_FillWindowHdma` (`$00:B19A`, was
`Screen_SmallHelper`) writes the window table at `$7F:1000` that the wipes
animate.

Around the ending:

- **`Bowman_MouthBlip`** (`$00:AEA5`) sits right before `Ending_Body`. It
  sends A to APU port 3, one higher when
  the port already holds that value so the driver sees a new command --
  Bowman's talking blip, called only from `$00:AB06` in Bowman's text engine and
  by name from `src/mm_message.c`.
- **`Mode24_Nop`** (`$00:86B7`), a bare `RTS` right behind the mode table
  at `$00:8683`. The two bytes before it, `E6 80`, read either as a 26th
  entry, `$80E6` -- the middle of the main loop, and what the generated cfg
  declares -- or as an `INC $80` at `$86B5` that nothing calls. The bytes do
  not decide it, and nothing exercises either: `$80` is 24 only between
  `Ending_Leave`'s `INC` and the end of `Mode23_Ending`, which writes 1, so
  mode 24 never dispatches and 25 is never reached. Modes 0 to 24 all have
  names.
- The main loop, `$00:80D7-$80F4`, waits on `$01` for the NMI, calls
  `$00:8248`, then `ScreenMode_Dispatch` through `JSL $008665`. It never
  returns and is not a root; its back half from `$80E6` is compiled as the
  table's 26th entry and named by a `symbol` label,
  **`MainLoop_FromDispatch`**.

## Mode 4: the OPERATION screen and Bowman's briefing

Modes 4 and 5 are the screens between the title and a stage, read off a
scripted cold boot (`MM_AOT_INPUT`, Start every 150 frames; Down then Start
for the START path) with `MM_AOT_WATCH=0080,0084` and the frames rendered:

| frame | `$80` | `$84` | screen |
|---|---|---|---|
| 411 | 2 | | `Mode02_Intro`: the METAL MARINES logo and the attract loop |
| 783 | 3 | | `Stage_LoadAndInit` |
| 841 | 4 | 0, then 1 at 853 | OPERATION 01 GAEA, SELECT ADVICE / START, PASSWORD |
| 950 | | 2, 3 | fade out, take the choice |
| START: 1025 | | 4 | `Operation_Leave` |
| START: 1026 | 5 | | Sergeant Kraft: COMMUNICATION FROM THE ENEMY |
| ADVICE: 1015 | | 5, 6, 7 | Bowman's screen, the map, the text |
| ADVICE: 1092 | | 10 | a picture swapped into the panel |
| ADVICE: 1847 | | 8 | the prompt arrow, waiting for A |
| ADVICE: 5171 | | 11, 12 | fade out, leave |
| ADVICE: 5236 | 5 | | the enemy's communication, as on START |
| ADVICE: 6672 | 6 | | `Mode06_BaseDeployment` |

The sub-modes, the table at `$00:A64E` (dispatched at `$00:A649`):

| # | address | symbol | |
|---|---|---|---|
| 0 | `$00:A730` | `Operation_LoadScreen` | |
| 1 | `$00:A6D9` | `Operation_SelectAdviceOrStart` | Up/Down/Select flip `$8E`; A/B/Start take it |
| 2, 11 | `$00:A6A7` | `Operation_FadeOut` | `$0300` from 15 to 0 over 64 frames |
| 3 | `$00:A6C5` | `Operation_TakeChoice` | START to 4, ADVICE to 5 |
| 4 | `$00:A668` | `Operation_Leave` | `INC $80` |
| 5 | `$00:AD12` | `Briefing_LoadScreen` | |
| 6 | `$00:AA0F` | `Briefing_BeginText` | |
| 7 | `$00:AACA` | `Bowman_TextEngine` | in the unified ROM through `Bowman_TextTrampoline` at `$00:DF00` |
| 8 | `$00:A9AF` | `Briefing_WaitForButton` | code `$27` |
| 9 | `$00:A990` | `Briefing_ScrollBox` | code `$26`; not used by stage 1's briefing |
| 10 | `$00:A8D4` | `Briefing_ShowPicture` | codes `$2C-$2F`, one of forty pictures |
| 12 | `$00:A67B` | `Briefing_Leave` | `INC $80`, after code `$28` and the fade |

Sub-modes 7-11 are driven by Bowman's control codes, which
`src/mm_message.c` documents with its copy of the engine: `$26` re-homes the
box and sets 9, `$27` waits for the button with 8, `$28` ends the briefing
with 11, and `$2C-$2F` put an event number 0-39 in `$86` and set 10. Every
one of the thirteen entries is used by this table alone.

**Mode 5 is the communication.** `Mode05_Communication` (`$00:87B5`) sends
music 3 and plays scene 1 through `SceneChain_Run` with `$8E = 0`; it is the
enemy's message before every stage, relayed by Sergeant Kraft.
`Mode21_PlayScene1` plays the same scene with `$8E = 2`, for the calls that
`$1D62` brings in during play (see mode 7 above).

## The scenes, by what they show

The seven scenes of the `$00:DC07` chain (see ROM_MAP) are the game's
animated screens, and they are not all cinematics. Rendered where marked (R);
scenes 2 and 5 are read from their callers and phases:

| scene | `$84` | started by | shows |
|---|---|---|---|
| 0 | `$00` | `Intro_PlayScene`, mode 2 | (R) the attract intro: "The Earth was shattered." ... "Then, AD 2117" |
| 1 | `$04` | modes 5 and 21 | (R) Sergeant Kraft relaying the enemy's message |
| 2 | `$08` | `Mode09_Body` | the attack map |
| 3 | `$0C` | `Mode15_ArbitrateOrEndStage`, stage 19 won | (R) the epilogue: Kraft, "AD 2118 ... The Earth must be restored.", the station in Mode 7 |
| 4 | `$10` | the same, the player beaten | (R) GAME OVER: "OUR MAIN FORCE WAS DEFEATED." |
| 5 | `$14` | the same, any other stage won | the screen between stages |
| 6 | `$18` | `Mode22_UnitData` | (R) UNIT DATA: a unit's panel over the island's grid |

`$1D64`, which only the UNIT DATA command raises, is what sends the game to
mode 22. `tools/decomp_status.py` classes the scenes by this
table: 1 under comms, 2 under attack, 6 under build, 0 and 3-5 cinematics.

**Kraft in the epilogue.** Scene 3's phases 2-5 draw Sergeant Kraft through
`Scene3_DrawKraft` (`$03:BFD7`): `$1B08` is the
pose, an index into seven tiny routines at `$03:BFEE` that each return a
metasprite, `$1B0A` the frame counter they animate on. Poses 3, 4 and 6 swap
two frames every eight -- the mouth -- and pose 2 changes once, at frame 12.
Rendered by setting `$1B08` to each value in a state saved inside phase 4:

| pose | routine | metasprite |
|---|---|---|
| 0 | `Scene3_KraftPose0` `$03:BFFC` | `$0273` |
| 1 | `Scene3_KraftPose1` `$03:C000` | `$0281` |
| 2 | `Scene3_KraftPose2` `$03:C004` | `$027B`, then `$027C` |
| 3 | `Scene3_KraftPose3` `$03:C013` | `$0277` / `$0278` |
| 4 | `Scene3_KraftPose4` `$03:C018` | `$0279` / `$027A` |
| 5 | `Scene3_KraftPose5` `$03:C02B` | `$0275` |
| 6 | `Scene3_KraftPose6` `$03:C01D` | `$0275` / `$0276` |

**The picture beside Kraft.** Phase 4 types Kraft's message with the text
engine (`$1BF0-$1BFC`, script at `$4840`), and the codes it returns either
set Kraft's pose (bit 15) or pick a picture effect in `$1B00` for
`Scene3_PictureDispatch` (`$03:C02F`):
`Scene3_PictureNoisySlow` and `Scene3_PictureNoisyFast` cycle ten 16 x 12
frames out of `$7F` under a band of HDMA mosaic (`Scene3_PictureInterference`),
`Scene3_PictureClear` drops the interference, loads a palette and settles on
a two-frame loop. Read from the code: no capture reaches phase 4, and a
poked restart of the scene lacks the message block, so the phase waits.

## Mode 2: the title, the OPTIONS screen and the attract intro

`Mode02_Intro` is one `JSL` to `SubModeDispatch_dp82`, and the fourteen states
of `$82` (the table at `$00:9857`) are the whole front end. Traced on a cold
boot with `MM_AOT_WATCH=0080,0082` -- untouched, with Start, and with Down
then Start -- and rendered:

| `$82` | address | symbol | |
|---|---|---|---|
| 0 | `$00:A049` | `Title_LoadScreen` | |
| 1 | `$00:9FD4` | `Title_ParallaxEase` | |
| 2 | `$00:A02C` | `Title_HoldLogo` | 45 frames, or Start/Select |
| 3 | `$00:A1B7` | `Title_StartOrPassword` | START / PASSWORD, 600 frames to the intro |
| 4 | `$00:9890` | `Intro_PlayScene` | scene 0, the attract intro |
| 5 | `$00:9884` | `Title_Restart` | back to state 0 |
| 6 | `$00:9F4E` | `Title_FadeAndBranch` | START to 7, PASSWORD to 8 |
| 7 | `$00:9873` | `Title_StartGame` | `INC $80` into mode 3 |
| 8 | `$00:9DF8` | `Options_LoadScreen` | the OPTIONS screen |
| 9 | `$00:9AAB` | `Options_RowPassword` | |
| 10 | `$00:9BB6` | `Options_RowSound` | |
| 11 | `$00:9BF9` | `Options_RowExit` | |
| 12 | `$00:9ADA` | `Options_PasswordEdit` | |
| 13 | `$00:9C34` | `Options_Leave` | to the title, or into the game after a password |

| frame | `$80` | `$82` | |
|---|---|---|---|
| 411 | 2 | 0, 1 at 444 | the title fades in, the logo eases into place |
| 699 | | 2, 3 at 744 | START / PASSWORD |
| 1344 | | 4 | nothing chosen for 600 frames: the intro, scene 0 |
| 7259 | | 5, then 0 | the intro is over; the title again |
| Start | | 6, 7 | START: mode 3 at once |
| Down, Start | | 6, 8, 9 | PASSWORD: the OPTIONS screen -- FIELD MAP, PASSWORD, SOUND, EXIT |

The OPTIONS screen's helpers are named with it: `Options_DrawPassword`
(`$00:9C8D`) and `Options_DrawPasswordCursor` (`$00:9CC5`) queue the four
characters and the cursor row, `Password_Lookup` (`$00:9D2D`) matches them
against the 21 entries of `PasswordTable`, and `Options_PlaySfx` (`$00:A2B7`)
is a second copy of `Sfx_PlayInA` for the accept and refuse sounds. What a
match does -- a stage for 0-19, the bonus flag `$1D08` for the 21st -- is in
[AI_AND_ECONOMY.md](AI_AND_ECONOMY.md).

`$00:DD9B`, `INC $1BF0 / CLC / RTS`, is in the linear message engine
`tools/build_unified.py` assembles into the unified ROM: `MsgL_Step`, named in
`tools/linear_engine.py` (the cfg block is generated); `src/mm_message.c` calls
it by that name for `{08}`, `{09}` and `{0a}`.

## Mode 13: a missile's flight

Mode 13 is entered from mode 8 when `$1100` is pending, and every capture
that reaches it shows the same thing: the "ENEMY ATTACK" notice, then one
missile after another crossing the sea to the player's island -- four in
save state 2 -- each ending in an impact, some in the large blast of `$84 = 4`
that leaves a crater. `Mode13_StateDispatch` walks `$84`:

| `$84` | routine | |
|---|---|---|
| 0, 2 | `SubMode_Advance84` | |
| 1 | `Frame_PresentAndDrain2` `$02:CF5B` | the view built; `$86` = 0 or `$10` |
| 3 | `Attack_StepDispatch` `$02:C86A` | the flight, below |
| 4 | `Mode13_LargeBlast` `$02:C58A` | the large blast, `$86` 0-4 through `$02:C5A5` |
| 5 | `Icbm_StepAndCheck` `$02:CED9` | damage, then the next missile or mode 14 |
| 6 | `Mode13_Nop` `$02:C589` | `RTS`, never reached |

**Two flights, one table.** `Frame_PresentAndDrain2` starts `$86` at `$10`
when `$1106` -- a coordinate of the attack, copied from `$1202` by
`Frame_PresentAndDrain` -- is `$20` or more, and at 0 when it is below. Every
capture takes `$10`: the missile is first seen over open sea. Poking
`$1106 = 0` into save state 2 just before mode 13 shows what 0 adds -- the
launch:

| `$86` | routine | |
|---|---|---|
| 0 | `Attack_LoadLaunchView` `$02:CCB2` | the launch site, dark |
| 1 | `Attack_FadeInLaunch` `$02:CC88` | fades in, the missile on its silo |
| 2 | `Attack_Ignite` `$02:CC48` | ignition |
| 3 | `Attack_Climb` `$02:CBDD` | it climbs, the camera following |
| 4 | `Attack_LeaveLaunchSite` `$02:CB6D` | out over the coast, fade |
| 5 | `Attack_LoadTargetView` `$02:CADE` | the target island loaded |
| 6-9 | `Unit_DrawSprite`, `Unit_DrawSpriteC`, `Unit_DrawSpriteB`, `Unit_ResetAndAdvance` | over the sea, the coast, the target |
| 10 | `Unit_StepEntities` | the impact, and the flak |
| 11 | `Unit_ResetAndAdvance` | |
| 12-15 | `Attack_SkipStep` `$02:C8B7` | `INC $86`; nothing sets these |
| 16 | `Unit_RedrawScreen` | the short flight starts here |
| 17-20 | as 6-9 | |

The `Unit_*` routines in the flight draw the missile, a sprite with DP at
`$1120`. The flak is `Attack_SpawnAaFire` (`$02:C490`): every healthy AA
turret within reach of the missile's path gets an entry in the `$1180` list
that entry 10 steps.

**A table that runs one word long.** `Mode13_LargeBlast` dispatches `$86`
through `$02:C5A5`, declared with six targets. The sixth is `$86E6`: the
bytes `E6 86` right after the five real pointers, which are the instruction
`INC $86` (with its `RTS`) at `$02:C5AF`. It stays declared, since that is
where `$86 = 5` would jump, and is named `Mode13_BlastTableOverrun`; entry 4
clears `$86` before it could happen.

## Mode 9 and scene 2: the attack map

ATTACK (icon 3) leaves the battlefield through mode 8 into mode 9, which
plays scene 2. Driven from save state 0 with `MM_AOT_INPUT` and rendered --
A on the M.MARINE, R to scroll across, A on a cell of the enemy island, B to
scroll back, B for the prompt, A on OK -- it runs: mode 9 at frame 23, the
unit chosen at 200, the target at 330, OK at 640, mode 10 at 676 and mode 11
at 689, where the Metal Marine turns into a jet, crosses and lands.

Mode 9 is three `$82` states (`$02:DBD5`): `Mode09_StartAttackMap` (music, `$84 = 8`),
`Mode09_PlayAttackMap` (`SceneChain_Run`) and `Mode09_Leave` (`INC $80`). Scene 2's
phase 4, `AttackMap_StateDispatch` (`$03:AA58`), is the screen; it switches on `$88`:

| `$88` | routine | |
|---|---|---|
| 0 | `AttackMap_ChooseUnit` `$03:AA6D` | "SELECT THE ATTACKUNIT" |
| 2 | `AttackMap_GlideToTarget` `$03:AA8E` | across to the target side |
| 4 | `AttackMap_ChooseTarget` `$03:AAAB` | "SELECT THE TARGET"; A is `AttackMap_SetTarget` |
| 6 | `AttackMap_GlideBack` `$03:AACA` | back to the units |
| 8 | `AttackMap_Confirm` `$03:AAF7` | OK / ABORT |

B in state 0 opens the prompt only with the map scrolled home -- that is
`AttackMap_BOpensConfirm` (`$03:AAFA`). R scrolls toward the enemy, B and L back.
`AttackMap_GlideTo` (`$03:AF60`) does the two glides by faking held
directions until the cursor arrives, then sets `$88` to the state it was given.

**What the cursor is over.** `AttackMap_HoverInfo` (`$03:B025`) looks the cell's
type up in 34 six-byte entries at `$03:B3EA` -- type, label sprite, handler --
and jumps to the handler through `JMP ($0004,X)`. Eighteen handlers
(`$03:B07A-$B28A`, `AttackMap_Info*`) draw each type's line on the panel.
The site is declared as a value-matched `ptrtail` dispatch: the generated
code reads the pointer at `PB:$0004+X` as the CPU does and calls the
compiled handler, falling back to the interpreter only for a value outside
the list.

**What the panel says.** Read back from the panel buffer rather than
guessed: a save state at frame 280 of the attack run, the cursor on a Metal
Marine, and the buffer decoded with the game's text tiles (A-Z `$1E-$37`,
digits `$02-$0B`, colon `$A9`). Every handler starts from a six-row template
copied to `$7F:4000` (`AttackMap_LoadPanel`, `$03:B299`), fills it in, and
`$03:B3D5` sends it to VRAM `$6440`:

    GUNNER-I                    the name        AttackMap_PutName
    HP:  40   AP:   8           HP, attack      AttackMap_PrintHp, AttackMap_PrintAttackPower
    ENG: 20                     energy          AttackMap_PrintEnergy
    ARM:AT-MMR                  armament        AttackMap_PrintArmament

The name ends in a roman numeral, a glyph of its own: tile `$38` is the I on
screen, and `$39`, the next one, II -- GUNNER-II for the armed Metal
Marines (`$79-$7B`), AAM-II for the second pair of AA turrets (`$54`, `$7F`).

The buildings carry a `CMT:` line instead (`AttackMap_PutComment`,
`AttackMap_PutCommentLine2`): NO-CAMFLG or CAMFLGED for a base by its record's
`+$14`, FOR CAMFLG for the dummies, AA HITRATE UP for the radar, WAR FUNDS ..
UP, ENERGY QTY .. UP and BUILDING PACE UP for the three support buildings;
the Gun Pod, the Land Mine and the ICBM have none (`AttackMap_ClearComment`).
The AA turrets show HITRATE nn% -- `AttackMap_PrintHitRate` calls
`Radar_AaHitChance`, the same 25-55 the flak rolls against. The names the
panel spells out are what gave the handlers theirs: `$3F` is the SUPPLY-HQ,
`$3E` the ENG-PLANT, `$40` the FACTORY, the `$46` group the ICBM, `$3C`/`$51`
MISSILE-1 and `$52`/`$53` MISSILE-2. `$4B`/`$4F` and `$4C`/`$50` show the
name MISSILE-1 or MISSILE-2 and nothing else -- no HP, nothing below it
(`AttackMap_InfoMissile1Label`, `AttackMap_InfoMissile2Label`).

Two findings fall out. **`$02:FEA4` is the attack power**: the panel prints
it as AP, it is nonzero for exactly the armed types, and nothing else in the
ROM reads it ([UNIT_TYPES.md](UNIT_TYPES.md)). And **record `+$14` means
different things per type**: a base's camouflage, a Metal Marine's weapon
(0 NORMAL, 1 AT-MMR, 2 AT-POD, the six-tile names at `$7F:21C8`).

## Mode 18: the ICBM strike

`$0FC0` is not a flag but the head of a queue of eight-byte entries, at most
four at a time -- the launcher's record type, its record index, and the
target's two coordinates. `Sortie_CollectIcbm` fills it from the player's
orders (type `$48` only), `Ai_BuildAttackQueue` from the AI's ICBM choices
at `$0F20` -- the same routine fills the missile queue at `$1100`, mode 13's,
from `$0F28` -- both through the indexed `STA $0FC0,Y`. Mode 8 and mode 15 check it before anything else, and mode 18 plays
one strike per entry, popping the queue in `Icbm_NextInQueue`.

No capture contains one. Save state 0 has two ICBM silos (type `$48`, records
`$7E:8E40` and `$9080`), so poking one entry into the queue there --
`MM_AOT_POKE=0084:0001,0FC0:0048,0FC2:00E4,0FC4:0010,0FC6:000C` -- lets the
game take it the ordinary way: the "ENEMY ATTACK" notice, mode 8 at frame
123, mode 18 at 124, mode 19 at 1245 and back to mode 7.

| `$84` | routine | frames | |
|---|---|---|---|
| 0 | `Icbm_Begin` `$02:D281` | 1 | |
| 1 | `Icbm_LoadLaunchView` `$02:D7A7` | 150 | |
| 2 | `Icbm_FadeInLaunch` `$02:D887` | 64 | |
| 3 | `Icbm_HoldOnSilo` `$02:D77B` | 75 | the missile on its pad |
| 4 | `Icbm_LiftOff` `$02:D705` | 110 | ignition, the flame |
| 5 | `Icbm_Ascend` `$02:D68F` | 150 | up and out, fade |
| 6 | `Icbm_LoadTargetView` `$02:D607` | 72 | |
| 7 | `Icbm_FadeInTarget` `$02:D5E5` | 64 | |
| 8 | `Icbm_Descend` `$02:D59E` | 45 | the warhead falling |
| 9 | `Icbm_FlashUp` `$02:D55D` | 16 | to white |
| 10 | `Icbm_Devastate` `$02:D30F` | 57 | `Record_DemolishAt` around the target |
| 11 | `Icbm_FlashFade` `$02:D2E6` | 256 | the glare fading over scorched ground |
| 12 | `Icbm_Linger` `$02:D2CA` | 60 | |
| 13 | `Icbm_NextInQueue` `$02:D288` | 1 | pop; mode 19 when empty |
| 14 | `Mode18_Nop` `$02:D287` | -- | the `RTS` of `Icbm_Begin` |

The mode itself is `Mode18_IcbmStrike` and its body `Icbm_StateDispatch`.

## The stock message engine, by its control codes

`Msg_Step` (`$00:D8BF`) and `Msg_StepAndDispatch` (`$00:D8C7`): a delay in
`$1BF8` that runs faster while a button is held, the script cursor `$1BF0`, a
character fetched from `$7F:0040`, and the eleven-entry table at `$00:DA25` of
control codes. `tools/linear_engine.py` reimplements this engine for the
unified tier and lists the codes; the stock handlers match them one for one:

| code | address | symbol |
|---|---|---|
| `{01}` | `$00:D931` | `Msg_NextLine` |
| `{02}` | `$00:D989` | `Msg_ClearBox` |
| `{03}` | `$00:D944` | `Msg_WaitButton` |
| `{04}` | `$00:DA20` | `Msg_Nothing` |
| `{05}` | `$00:D9AF` | `Msg_SpeedSlow` |
| `{06}` | `$00:D9B4` | `Msg_SpeedMedium` |
| `{07}` | `$00:D9B9` | `Msg_SpeedFast` |
| `{08}n` | `$00:D9C5` | `Msg_Picture` |
| `{09}n` | `$00:D9DE` | `Msg_Face` |
| `{0a}n` | `$00:DA01` | `Msg_Event` |
| `{0b}` | `$00:DA1D` | `Msg_EndOfScript` |

`Msg_AdvanceCursor` (`$00:D91E`) is the step they
end on. The engine is entered by `JSL $00D8BF` from four places: the victory
text (`$03:A183`), the communication (`$03:BA7F`, `$03:BBB0`) and Kraft's
epilogue (`$03:BFA4`).

## Mode 6: placing the three bases

Between the enemy's message (mode 5) and the battlefield (mode 7) the player
places three bases. Driven from a cold boot (START, the message clicked
through) and from a state saved at its frame 2600, rendered:

| `$84` | routine | |
|---|---|---|
| 0 | `BaseDeploy_LoadScreen` `$00:B373` | "BASE NO", "DEPLOY THE BASES", three to place |
| 1 | `BaseDeploy_MoveCursor` `$00:B70F` | A tries the cell |
| 2 | `BaseDeploy_TryPlace` `$00:B551` | "CAN'T BE DEPLOYED", or the base is built (~245 frames) |
| 3 | `BaseDeploy_NextOrAsk` `$00:B508` | another base, or the question |
| 4 | `BaseDeploy_AskStart` `$00:B41C` | "START ? YES NO" -- NO starts over |
| 5 | `BaseDeploy_FadeOut` `$00:B35B` | |
| 6 | `BaseDeploy_Finish` `$00:B34B` | records placed, mode 7 |
| 7 | `Mode07_MosaicReturn` `$00:B86C` | shared with mode 7; not seen from mode 6 |

A cell takes a base when its terrain code has bit 0 in the attribute table
at `$00:C942` -- codes `$01` and `$17-$21` -- and is on screen; terrain `$07`
was refused in the run. The dispatcher is `BaseDeploy_StateDispatch`
(`$00:B316`).

## Mode 11, state 0: the sortie flying out

After OK on the attack map, mode 10 queues the sortie and mode 11 begins
with `Sortie_FlightDispatch` (`$02:BAA8`, entry 0 of `Frame_SetupAndDispatch`'s
table). It has the same
shape as mode 13's missile flight: `Frame_PresentAndDrain` starts `$88` at 0
or at `$10` by `$1106`, and `Sortie_FlightStepDispatch` (`$02:BAD0`) walks a twenty-entry table. The attack run from save
state 0 takes the full flight, entries 0-6, rendered:

| `$88` | routine | frames | |
|---|---|---|---|
| 0 | `Sortie_LoadLaunchView` | 13 | |
| 1 | `Sortie_FadeInLaunch` | 60 | the Metal Marine on its base |
| 2 | `Sortie_TakeOff` | 119 | it turns into a jet and leaves over the coast |
| 3 | `Sortie_LoadTargetView` | 71 | |
| 4 | `Sortie_Approach` | 248 | over the sea and the enemy's land |
| 5 | `Sortie_Arrive` | 60 | |
| 6 | `Sortie_FlightDone` | 1 | on to `Sortie_FlightEnd`, then mode 11's next state |

Entries 16-19 are the short flight (`Screen_OffAndSetup`, then 17-19 as 4-6);
7 and 10-15 are `Sortie_SkipStep` and 8 `Sortie_FlakOnly`, which nothing
reaches.

**The flak.** `Sortie_StepFlak` (`$02:B644`, the largest routine in bank `$02`)
runs during the approach. It
walks the AA turrets in the `$1140` list and gives each a state:
`Flak_Spot` waits for the attacker to come within `$380`, `Flak_Fire` rolls
twice against the hit chance `$111B` from `Radar_AaHitChance`, `Flak_Aim`
turns the turret (`Flak_DrawTurret`), `Flak_Idle` is out of range and
`Flak_DrawBurst` draws the shell bursting. A hit is `Flak_Hit`, which counts
`$1136` down and marks the attacker's block `$1120 = $FFFF` at zero.

## Mode 0: the boot, and a lockout screen

`Mode00_Boot` runs `Boot_StateDispatch` over nine states. A cold boot
goes 0, 3, 4, 5, 6, 7, 8 -- "PRODUCED BY NAMCO LTD.", the namco logo fading
in and out -- and on into mode 1 at frame 339. States 1 and 2 are never
visited on this console, and state 0 decides it: `Boot_RegionCheck`
(`$00:A378`) reads STAT78 `$213F` bit 4, which a
50 Hz PAL console sets. There the boot goes to `Boot_LockoutScreen`
(`$00:A307`) -- "THIS GAME PAK IS NOT DESIGNED FOR YOUR SUPER FAMICOM OR
SUPER NES. NAMCO LTD.", rendered by poking `$84 = 1` at boot -- and then to
`Boot_Halt` (`$00:A306`), the `RTS` at the end of the routine before it,
where it stays.

| `$84` | routine | |
|---|---|---|
| 0 | `Boot_RegionCheck` `$00:A378` | STAT78 bit 4: to 1 on a PAL console, else to 3 |
| 1 | `Boot_LockoutScreen` `$00:A307` | the lockout text |
| 2 | `Boot_Halt` `$00:A306` | stays |
| 3 | `Boot_LoadLogoScreen` `$00:A505` | the logo screen loaded under forced blank |
| 4 | `Boot_AnimateLogo` `$00:A43B` | 136 frames of the logo's tile animation, the jingle at the 96th |
| 5 | `Boot_Hold25` `$00:A427` | 25 frames |
| 6 | `Boot_FadeLogoPalette` `$00:A38A` | 42 frames, the logo's colours toward black |
| 7 | `Boot_FadeOut` `$00:A40A` | 32 frames of falling brightness |
| 8 | `SubMode_ResetAudioAndAdvance` `$00:A2EC` | APU ports cleared, `INC $80` into mode 1 |

## Mode 11: landing the Metal Marine, and its sixty seconds

`Frame_SetupAndDispatch` (`$02:8B54`) is mode 11's dispatcher. Its table at
`$02:8B97` has thirteen entries: right after it come the bytes of `PHP / REP #$30 / INC $84 / PLP / RTS` at `$02:8BB1`,
which nothing calls -- entry 12 points at that `RTS`, and "entries" 13 and 14
are its first four bytes read as pointers (`Mode11_TableOverrunA`/`B`). The
same layout -- a tiny "advance" helper behind a table, the last entry on its
`RTS` -- is behind the mode table (`$00:86B5`) and mode 13's blast table
(`$02:C5AF`).

From the attack run (save state 0, ATTACK with the M.MARINE) and a state saved
after the landing, rendered:

| `$84` | routine | |
|---|---|---|
| 0 | `Sortie_FlightDispatch` | the flight over |
| 1 | `Mode11_CheckPending` | nothing pending: mode 12 |
| 2 | `Mode11_LoadLandingView` | |
| 3 | `Mode11_LandingDispatch` | a crosshair on the enemy island; A, then "START ? YES NO" |
| 4 | `Mode11_LoadOperationView` | |
| 5 | `Mode11_FadeIn` | |
| 6 | `Mode11_Operation` | the operation, a 60-second count |
| 7 | `Screen_DrawWithPalette` | alternates with 6 in every capture |
| 8 | `Mode11_LandMineBlast` | a mine under a unit goes off |
| 9 | `Screen_DrawUnitsAndCursor` | the end: mode 12 |
| 10 | `Mode11_DestroyAllUnits` | every live entity destroyed, then 9 |
| 11 | `Mode11_ReselectSortie` | not reached here |
| 12 | `Mode11_Nop` | |

The landing (`$84 = 3`) has ten steps of its own on `$86`: `Robot_LandingPrepare`,
`Step`, `LoadView`, `FadeIn`, `Aim`, `DrawGroup`, `CheckSpot`, `AskStart`, `Done`,
and `Robot_LandingLaunchList`, which the run did not reach.

## Scene 1: the message, and the enemy's face

Scene 1 is the communication (modes 5 and 21). Phase 4,
`Scene1_P4_StartMessage`, picks the script by `$8E`: `Scene1_StageScript`
(the word for the stage at `$03:BB0D`) before a stage, `Scene1_CallScript`
for a call during play -- from `$03:BB35`, by the stage's entry in
`$03:B9FD`, the frame parity, and two entries on when `$00:CD4C` reports the
enemy behind. Phase 6, `Scene1_P6_Talk`, runs the stock text engine
(`Msg_Step`) a frame at a time while Kraft blinks.

The enemy on the monitor is a background layer showing one frame of a face
sheet at a time: the routines set the BG scroll shadows `$24`/`$26` to one of
eight positions, four across (`$40`, `$C0`, `$140`, `$1C0`) and two down
(0, `$100`) -- `Face_Frame00` to `Face_Frame31`. `$1B00` picks the face set,
0-3 (`Face_Set0`..`Face_Set3`, from the stage's entry in `$03:B9FD`), and
`$1B02` -- written by the text engine's `{09}n` code -- the expression within
it: a single frame, a pair swapped every eight frames (`Face_Alternate*`) or
a four-frame run (`Face_Sequence4`).

Each set's table sits right behind its `JMP` and starts with its own address,
so expression 0 would run the tables as code (`Face_Set*TableAsCode`), each
falling into the next set's dispatch -- and set 1's bytes include a `BVC` and
a `TCS` that loads the stack pointer from A. It is the shape UNUSED.md
describes for `Scene3_PictureDispatch`; here `$1B02` is already 2 when phase 6
starts, in every run, so it does not happen.

## Cursor / movement handlers

| Address | Candidate symbol | Status | Contract / observation | Evidence |
|---|---|---|---|---|
| `$00:CF9B` | `BaseDeploy_MovementDispatch` | Verified | 4x `LSR`/`BCC` direction ladder over the held-state high byte at `$001001`. | PPM diff, all 4 directions |
| `$00:C484` | `UnitDeploy_MoveAndSelect` | Verified | `00:C48E` reads `$1005`, the effective-trigger high byte. Also drives unit-type selection (`MISSILE`→`AAMISSILE`). | Rendered |
| `$03:AC7C`/`ACA9`/`ACD6`/`AD12` | `AttackMap_DirTest_{R,L,D,U}` | Verified | `LDA $10` (16-bit) + `BIT #$0100/0200/0400/0800` — the ordinary Right/Left/Down/Up tests against `$11`, which mirrors `$4219`. | PPM diff, all 4 directions |
| `$03:AF60` | `AttackMap_GlideTo` | Verified | Writes the held directions into `dp $10` itself (`$0100`/`$0200` ...) so the cursor code walks the cursor to its target; see Mode 9. | Disassembly |
| `$03:ADA7`/`ADC6`/`ADE1`/`AE03` | `AttackMap_DirTest2_{R,L,D,U}` | Observed | Byte-for-byte duplicate of the `AC7C` block ~`$120` later; almost certainly the same screen's other sub-state. Unreachable from every captured state. | `tools/scan_dpad_bugs.py` (byte pattern) |

## Sprite / OAM pipeline

Found by ranking the census by hit count (`tools/classify_routines.py`) and
reading the top of the list. These are the hottest routines in the game — the
first two run tens of thousands of times across the captures — so they are also
the ones a native renderer has to understand first.

| Address | Candidate symbol | Status | Contract / observation | Evidence |
|---|---|---|---|---|
| `$00:8236` | `Oam_FlushToPpu` | Verified | Once per frame. `LDX #$0800 / LDY #$0000 / LDA #$0220 / JSL $85D4`. `$220` = 544 = 128 sprites x 4 bytes plus the 32-byte high table, i.e. all of OAM. | Disassembly; call count equals the frame count exactly |
| `$00:85D4` | `Dma_UploadOam` | Verified | A = byte count, X = source, Y = OAM word address. Points DP at `$4300`, loads `$4301` with `$04` (B-bus dest `$2104`, the OAM data port), writes Y to `$2102/3`, triggers channel 0 via `$420B`. Masks HDMA channel 0 off for the transfer through the `$420C` shadow at `$00:035C`. | Disassembly |
| `$00:9437` | `Oam_DrawSpriteList` | Verified | X/Y in = camera origin, stored straight to `dp $40`/`$42`. A indexes a pointer table at `$01:8000`. `dp $34` is the OAM write cursor, bounded against `$0200`. | Disassembly; 93924 calls |
| `$00:9481` | `Oam_EmitSprite` | Verified | Emits one sprite. Reads X at struct+0, Y at +2, flags at +6; adds `dp $40`/`$42`; culls with `CMP #$0100` / `CMP #$FFE1`; parks culled sprites at Y=`$E0`. `$8000` in the X field is the empty-slot sentinel. `dp $44` accumulates the OAM high-table bit. | Disassembly; 188550 calls, the hottest routine in the game |
| `$00:93E9` | `Oam_ParkEntries` | Verified | Writes `$E000` to successive 4-byte slots from `$000800,X`. A=0 returns at once; `A & $7F == 0` means 128. | Disassembly |
| `$00:8284` | `Ppu_SetBgScroll` | Verified | X points at a 4-byte (H, V) record, Y is the `BGnHOFS` register. Each value goes out as **two 8-bit writes to the same address** — the write-twice latch those ports use — and the vertical is stored **minus one**, the SNES `BGnVOFS` convention. That -1 is what makes the identification certain. | Disassembly; 112599 calls |

**`$7E:0800` is the OAM shadow buffer, 544 bytes.** Pinned by the transfer size
and destination port in `Oam_FlushToPpu`/`Dma_UploadOam`, and independently by
`Oam_EmitSprite` and `Oam_ParkEntries` both writing to `$000800,X`.

## Per-frame graphics pipeline

Read top-down from the census. `$00:8205` runs once per frame and is the whole
vblank path; everything else here is either on that chain or feeding it.

| Address | Candidate symbol | Status | Contract / observation | Evidence |
|---|---|---|---|---|
| `$00:8205` | `Vblank_UpdateGraphics` | Verified | `SEP #$20`, then in order: `Oam_FlushToPpu`, `Ppu_FlushAllBgScroll`, `Palette_FlushDmaQueue`, `VramListB_Drain`, `VramListA_Drain`, `$00:901C`. Exits at M1X0 having been entered at M0X0. | Disassembly; 37533 calls = one per frame |
| `$00:8263` | `Ppu_FlushAllBgScroll` | Verified | Writes all four BG scroll pairs via `Ppu_SetBgScroll` from the direct-page shadows: `dp $20`→`$210D`, `$24`→`$210F`, `$28`→`$2111`, `$2C`→`$2113`. Falls through into `Ppu_SetBgScroll` for BG4 rather than calling it. | Disassembly |
| `$00:8665` | `ScreenMode_Dispatch` | Verified | The main-loop tick: `DP=0`, `DB=PB`, run `Input_ProcessEdgesAndRepeat` (`$8C21`), then `PER`+`JMP ($8683,X)` on `dp $80`. | Disassembly |
| `$00:97EB` | `VramQueue_Push` | Verified | Pushes a 6-byte entry into the ring at `$7E:1020`. Refuses once `$1010 - $1012` reaches `$B6` — it keeps one entry spare. Maintains depth at `$1014` and a high-water mark at `$1016`. | Disassembly |
| `$00:9776` | `VramQueue_Drain` | Verified | Once per frame: ring → the DMA list at `$7E:0A20` (cursor `dp $32`). The first word of each entry packs width and height as nibbles, **0 meaning 16**; `$4202`/`$4203`/`$4216` give `w*h`, and it stops once the running total of `(4 + w*h)` reaches 28. That is a per-frame **VRAM bandwidth budget**. | Disassembly; 37536 calls |
| `$00:8435` | `VramListB_Drain` | Verified | Null-terminates the `$7E:0A20` list at `dp $32`, walks it writing `$2115`/`$2116` and triggering `$420B`, then zeroes the cursor. Entered at two widths. | Disassembly |
| `$00:84E3` | `VramListA_Drain` | Verified | The same for the second list at `$7E:0400`, cursor `dp $30`: each entry DMA'd to VRAM, then the cursor cleared. Entered at two widths. | Disassembly |
| `$00:971E` | `Anim_StepAndUpload` | Verified | Per-entity animation. `$1D70,X` is the tick counter, `$1D71,X` the frame index; the delay and frame count come from a descriptor at Y. On advance it pushes new tiles through `VramQueue_Push`. Two bytes per entity (`INX INX`). | Disassembly; 41604 calls |
| `$00:D739` | `Palette_Enqueue` | Verified | Producer for the palette queue at `$7E:0B00` that `Palette_FlushDmaQueue` drains. | Disassembly |

Two structural facts worth pulling out:

**The BG scroll shadows are at direct page `$20`, `$24`, `$28`, `$2C`** — four
bytes each, H word then V word, one per layer. Anything touching widescreen
scroll hooks here.

**VRAM uploads are budgeted, not unbounded.** The ring at `$7E:1020` holds 32
six-byte entries; the drain stops at 28 units of `(4 + w*h)` per frame and
leaves the rest for next frame. A native renderer does not need this, but
anything that changes upload volume — higher-resolution tiles, say — has to
respect it or the queue backs up and animation visibly stalls.

## The sub-mode selector hierarchy

Screen state is four nested selectors in direct page, each with its own
dispatch table, all entered by the same `PER` + `JMP (table,X)` idiom:

| Selector | Table | Dispatcher | |
|---|---|---|---|
| `dp $80` | `$8683` | `$00:8665` | `ScreenMode_Dispatch` |
| `dp $82` | `$9857` | `$00:9840` | `SubModeDispatch_dp82` |
| `dp $84` | `$DC07` | `$00:DBE2` | `SceneChain_Run` (also `$A2DA` at `$00:A2C5`, `$B77C` at `$00:B74A`) |
| `dp $86` | `$B8BE` | `$03:B8A7` | `Scene1_PhaseDispatch` |

`$00:DBE2` does more than dispatch. It zeroes the OAM cursors `dp $34`/`$36`
and calls `Oam_ParkEntries` with `A=$80` to retire all 128 sprites before
handing off — so **the sprite list is rebuilt from scratch every time that
level runs**, which is what makes `Oam_EmitSprite`'s 188,550 calls make sense.

## Geometry

| Address | Candidate symbol | Status | Contract / observation | Evidence |
|---|---|---|---|---|
| `$02:A47E` | `Math_ApproxDistance` | Verified | A = entity index (×8 into an 8-byte record at `$7E:1500`, `+4` = X, `+6` = Y), X/Y = the point to measure from. Takes `|dx|` and `|dy|`, then returns **max + min/2** — the standard octagonal distance approximation. | Disassembly: the `ASL A / ADC $01,S / ROR A` tail computes `(2·max + min)/2`, decoded rather than guessed. 15094 calls |

That one routine pins two things: the entity table layout (8 bytes per entity
at `$7E:1500`, X at `+4`, Y at `+6`) and the fact that the whole targeting
system runs on an approximation rather than a real distance — worth knowing
before anyone "fixes" range behaviour that looks slightly off.

## HUD numbers, the message engine, record animation

| Address | Candidate symbol | Status | Contract / observation | Evidence |
|---|---|---|---|---|
| `$00:901C` | `Vblank_SetupBg3Hdma` | Verified | Last link in the vblank chain. A 64-byte VRAM DMA to `$7FE0`, then HDMA channel 0 configured as an indirect per-scanline write to `$2111` (BG3VOFS) from a table at `dp $00F0` — enabled only when `dp $E7` bit 7 is set. | Disassembly; see [RENDERER.md](RENDERER.md) |
| `$00:D21F` | `Hud_QueueDecimal` | Verified | A → five decimal digits through the hardware divider (`$4204`/`$4206`, remainder `$4216`, quotient `$4214`), each digit mapped to a tile via the table at `$13:9004` and staged in `dp $62`. Up to four leading zeros become the blank tile at `$13:9002`. Result is queued into the `$7E:0400` VRAM list at cursor `dp $30`. | Disassembly; 13275 calls |
| `$00:D62F` | `Record_StepAnimation` | Verified | Tick/frame stepper over fields of the map-record working copy: `$1C08` period, `$1C0A` tick, `$1C0C` frame offset (steps by 2), `$1C30` wrap limit. | Disassembly |
| `$00:D8C7` | `Msg_StepAndDispatch` | Verified | The stock text engine's step: `dp $10` (the held joypad mirror) selects the fast interval, `$1BF6` the slow one, `$1BF8` counts down, `$1BF0` is the script cursor. Reads the character from `$7F:0040,X`, masks to 10 bits, decrements, and dispatches control codes through the table at `$DA25`. | Disassembly; 12264 calls |
| `$00:D8BF` | `Msg_Step` | Verified | Bank-setting wrapper around the above -- the engine's entry, called by the victory text, the communication and the epilogue. | Disassembly |

Three things worth pulling out.

**`Hud_QueueDecimal` closes a loop.** It does not touch VRAM itself — it appends
to the `$7E:0400` list that `VramListA_Drain` drains during vblank. Every HUD
number in the game goes through the budgeted queue like everything else.

**The digit tiles live at `$13:9004`, with `$13:9002` as blank.** Bank `$13` is
the font bank identified in the text work, so the HUD numbers and the text
system share it.

**The map record has an animation state.** `$1C08`/`$1C0A`/`$1C0C`/`$1C30` are
fields inside the 64-byte working copy at `$7E:1C00` — period, tick, frame
offset, wrap. Together with `MapRecord_Load`/`Store` that gives the shape of the
record rather than just its size.

### The ROM confirms a table extent

`Msg_StepAndDispatch` bounds its dispatch index with `CMP #$000B / BCS`,
skipping anything ≥ 11. So the table at `$DA25` has **exactly 11 entries** — a
completely independent confirmation of the extent `tools/recover_dispatch.py`
derives, arrived at from the code rather than from the data. The two agreeing is the strongest evidence
available for a recovered table, and worth looking for on the others.

## One pattern, three times: producer, list, vblank flush

Every bulk transfer in this game has the same shape — game code appends to a
WRAM list during the frame, and a routine on the vblank chain walks the list
and DMAs it. Recognising that once makes all three readable:

| List | Cursor | Producers | Flusher |
|---|---|---|---|
| VRAM list A, `$7E:0400` | `dp $30` | `Hud_QueueDecimal`, `VramListA_PushWord` | `VramListA_Drain` (`$00:84E3`) |
| VRAM list B, `$7E:0A20` | `dp $32` | `VramQueue_Drain` (`$00:9776`) | `VramListB_Drain` (`$00:8435`) |
| Palette queue, `$7E:0B00` | `dp $38` | `Palette_Enqueue` (`$00:D739`), `Palette_AnimateCycle` (`$03:84E7`) | `Palette_FlushDmaQueue` (`$00:83D9`) |

The entry formats differ only in what the header addresses:

```
VRAM:     [0] word count   [2] VRAM word address   [4..] data words
Palette:  [0] word count   [1] CGRAM index         [2..] colour words
```

Each flusher null-terminates at the cursor, walks from the list's start until a
zero count, and resets the cursor to zero. Confirmed on the palette side by
reading `Palette_FlushDmaQueue`: it stores at `$0B00,X` to terminate, then
`LDX #$0B00`, reads the count at `+0`, writes `+1` to `$2121` (CGADD), and DMAs
to `$2122`.

| Address | Candidate symbol | Status | Contract / observation | Evidence |
|---|---|---|---|---|
| `$03:84E7` | `Palette_AnimateCycle` | Verified | A 9-frame cycle (`$1D80` counts to 9) stepping a sequence index (`$1D81`) through the table at `$03:85C2`, wrapping in 0..6 by 2. Enqueues 3 colours at CGRAM `$2B` and `$5B`, then 1 at `$6B` and `$EB`. | Disassembly; 7034 calls |

## The economy, and the build limit

The question this answers: **is the limit on producing structures a difficulty
value or a technical one?** It is technical — a constant in code plus a
five-entry table, with nothing stage- or difficulty-dependent anywhere near it.

| Address | Candidate symbol | Status | Contract / observation | Evidence |
|---|---|---|---|---|
| `$00:D291` | `MapRecords_CountByType` | Verified | Counts records whose type field (`+$02`) equals A, returning **two** counts — X and Y — split by whether `+$06` is below `$20`. Walks all 256 records. | Disassembly; 3654 calls |
| `$00:D0A0` | `MapRecords_TickRepair` | Verified | For every active record with `+$02` under `$80`: if `+$10 < +$1E`, increment `+$10`. `+$10` is HP and `+$1E` its maximum: the repair, run every 60 calls of `Resource_TickBothSides` (`$1D94`). | Disassembly |
| `$00:D0D2` | `Radar_AaHitChance` | Verified | Counts type `$3A` (Radar), clamps to 4, indexes the **byte** table at `$02:F8E1` -- the AA hit chance. | Disassembly |
| `$00:D0FF` | `Factory_BuildRateMult` | Verified | Counts type `$40`, clamps to 4, indexes the **word** table at `$02:F8E6`, accumulating into the 32-bit total at `$7E:1D98`. | Disassembly; 3536 calls |

### The two income curves

```
type $3A   $02:F8E1 (bytes)   25   35   45   50   55      +10 +10 +5 +5
type $40   $02:F8E6 (words)  256  384  512  640  768      +128 each, linear
```

Indexed by the structure count **clamped to 4** — `CMP #$0004 / BCC keep /
LDX #$0004`, applied separately to each of the two counts `MapRecords_CountByType`
returns, so each side is capped independently.

**The fifth producing structure and every one after it contributes nothing.**

Two things make the reading solid rather than inferred. The clamp and the table
length agree: `$02:F8E1`–`$F8E5` is five bytes followed immediately by the word
table, and `$02:F8E6`–`$F8EF` is five words followed by unrelated data
(`$003C`, which is where a sixth entry would sit). And neither routine reads a
stage number, a difficulty byte, or anything from the save — the count comes
from the map, the cap is an immediate, and the table is fixed.

### The other limit, which really is technical

Separately from the income cap, `MapRecords_BuildDrawList` establishes the
table's size from its own loop bound: **256 records of 64 bytes** at
`$7E:8000`–`$7E:BFFF`. That is the hard ceiling on how many objects can exist
on a map at all, and it is a data-structure limit rather than a designed one.

So there are two different "limits" and they are not the same thing: a designed
cap of 4 on how many producers pay out, and a structural cap of 256 on how many
objects exist.

## Map objects, and the VRAM list entry format

| Address | Candidate symbol | Status | Contract / observation | Evidence |
|---|---|---|---|---|
| `$00:D4CE` | `MapObject_AnimateAndDraw` | Verified | Advances one object's animation via `Record_StepAnimation` (wrap `$14`), picks a sprite-list index from the table at `$D502`, then `LDX $1C04 / LDY $1C06 / JSL Oam_DrawSpriteList`. | Disassembly; 15844 calls |
| `$00:D6F3` | `VramListA_PushWord` | Verified | Appends a single-word entry to VRAM list A: count `1` at `+0`, Y (the VRAM word address) at `+2`, A at `+4`, then advances `dp $30` by 6. | Disassembly |

**The VRAM list entry format**, which the whole graphics path shares:

```
[0]  word count
[2]  VRAM word address
[4]  count data words, packed
```

Entries follow each other with no separator; the cursor is `dp $30` for list A
(`$7E:0400`) and `dp $32` for list B (`$7E:0A20`), and
`VramListA_Drain`/`VramListB_Drain` walk from the start until a zero count. `Hud_QueueDecimal`
writes a count of 6 followed by six words; `VramListA_PushWord` writes a count
of 1 and one word. Both advance by 6 bytes, which is what makes the one-word
case the natural unit.

### The record table: 256 x 64 bytes at `$7E:8000`

`MapRecords_BuildDrawList` (`$00:D37E`, 7860 calls) gives the table's size for
free: X steps by `$40` and the loop runs while `CMP #$4000`, so there are
**256 records of 64 bytes**, filling `$7E:8000`-`$7E:BFFF`.

It builds the per-frame draw list at `$7E:1C80` in two passes, both appending
record numbers: first every record whose first word has **bit 15 set**, then —
indexed through the hardware multiplier — sixteen more that are neither zero
nor bit-15-set, in rotation from the cursor `dp $A6`; `$FFFF` ends the list,
and each listed record then runs its `+$00` handler from the table at
`$00:D362`. So bit 15 of the first word splits the two categories, and the list
is ordered by category and then by index.

### The 64-byte map record

`MapRecord_Load` copies `$7E:8000 + n*64` into the working copy at `$7E:1C00`.
Fields, from the routines that use them (the full layout is in
[UNIT_TYPES.md](UNIT_TYPES.md)):

| Offset | Field | Established by |
|---|---|---|
| `$1C00` | type/flag — `STZ` clears it to retire the object | `MapObject_AnimateAndDraw` |
| `$1C04` | X position | passed as the camera origin to `Oam_DrawSpriteList` |
| `$1C06` | Y position | same |
| `$1C08` | animation period | `Record_StepAnimation` |
| `$1C0A` | animation tick | `Record_StepAnimation` |
| `$1C0C` | frame offset, steps by 2 | `Record_StepAnimation` |
| `$1C30` | frame wrap limit | `Record_StepAnimation`, set by callers |

## Map record storage

| Address | Candidate symbol | Status | Contract / observation | Evidence |
|---|---|---|---|---|
| `$03:8144` | `IndexToRecordOffset` | Verified | Six `ASL A` and an `RTL`: index -> index * 64. | Disassembly; 66926 calls |
| `$03:8112` | `MapRecord_Load` | Verified | `MVN` of 64 bytes (`LDA #$003F`) from `$7E:8000 + n*64` to `$7E:1C00`. | Disassembly; raw `54 00 7E` confirms dest bank `$00`, source `$7E` |
| `$03:812B` | `MapRecord_Store` | Verified | The inverse: `$7E:1C00` back to `$7E:8000 + n*64`. Raw `54 7E 00`. | Disassembly; call count within 0.5% of the load's across every run, which is what a working-copy idiom looks like |

So there is a table of 64-byte records at `$7E:8000` with a single working copy
at `$7E:1C00`. `MVN`'s operand order is `54 <dest bank> <src bank>` and X is the
source, Y the destination — worth checking against the raw bytes rather than a
disassembler's rendering, which is why the raw bytes are quoted above.

## Password system

| Address | Candidate symbol | Status | Contract / observation | Evidence |
|---|---|---|---|---|
| `$00:9E85` | inside `Options_LoadScreen` | Verified | `password[i] = ROM[$02:F5E6 + $1D00*4 + i] - $40`, using the hardware multiplier (`$4202`/`$4203`/`$4216`) for the `*4`. No checksum. | Disassembly; reproduces all 21 published passwords |
| `$02:F5E6` | `PasswordTable` | Verified | 21 x 4 bytes, each byte an alphabet index biased by `$40`. Stages 0-19 = levels 1-20; stage 20 = the `CSDV` bonus. Stage 21+ is unrelated data. | `tools/password.py` |
| `$00:9CA4` | inside `Options_DrawPassword` | Verified | Maps each index through a tile table at `$7F:0040` and pushes the result into the `$0400` redraw queue. | `MM_WATCH` on `$1DF8` |
| `$00:9D00` | `Password_EditInput` | Verified | `LDA $18; AND #$0F00` for a fresh press, `LDA $10; AND #$0F00` plus the `$1DF6` countdown for auto-repeat -- ordinary direction tests. | Disassembly |
| `$00:9B07` | inside `Options_PasswordEdit` | Verified | Increments/decrements the selected index and wraps it to `$00`-`$15` (`CPX #$16` / `LDX #$15`). | `MM_WATCH`; frame-stepped Up hold |

## OPTIONS screen (mode `dp $82`)

| Address | Candidate symbol | Status | Contract / observation | Evidence |
|---|---|---|---|---|
| `$00:9849` | inside `SubModeDispatch_dp82` | Verified | `LDA $82; ASL; TAX; JMP ($9857,X)`; 14 states, `$00`-`$0D`. | Disassembly |
| `$00:9857` | `Options_StateTable` | Verified | 14 x 2 bytes. `$09`/`$0A`/`$0B` are the three reachable cursor rows, `$0C` password edit, `$0D` start. | Disassembly |
| `$00:9AAB` / `$00:9BB6` / `$00:9BF9` | `Options_Row{Password,Sound,Exit}` | Verified | Cursor transitions are hardcoded `$09`⇄`$0A`⇄`$0B` with wrap — which is why the three drawn-but-hidden rows are skipped. | Disassembly + frame-stepped Up |
| `$00:9C55` | `Options_HighlightRow` | Verified | Takes the row number in A and queues 11 words to VRAM `$7DA1`, all the tile at `$7F:0000` except position A, which gets `$7F:0002` -- an 11-cell cursor column. PASSWORD=0, SOUND=2, EXIT=**10**; 4, 6 and 8 are the cut rows. | Disassembly |
| `$00:98B3`-`$00:9935` | `MechAnim_Step0..5` | Verified | The walking Metal Marine on this screen. Six steps under `$1DF4`, one per frame; `$1DF2` is the frame index and wraps at `$0010`; `$1DF0` picks between VRAM tilemaps `$6154` and `$6954`. Frames live in banks `$06`/`$07`. | Disassembly + rendered; screen identified in play |
| `$00:9DAE` | `Options_DrawFieldMapRow` | Verified | Writes two tiles to VRAM `$7D2D` (row 9, column 13): `$1D00 + 1` split by the hardware divider, tens from `$4214` and ones from `$4216`, each looked up in `$7F:0004`. | Disassembly + live VRAM |
| `$00:9D67` | `Options_DrawSoundValue` | Verified | Six tiles to VRAM `$7DEC` (row 15, column 12) from `$7F:006C` or `$7F:0078` on `$1D06`. | Disassembly + live VRAM |
| `$7E1D06` | `Options_SoundMode` | Verified | Stereo/mono; toggled by B on the SOUND row, then announced to the APU via `$2140`. | Disassembly |

> **Rows 4, 6 and 8 read SOUND TEST, VISUAL TEST and FUNDS-ENG MAX**, and they
> are on screen in every frame of this menu. They are invisible because they are
> drawn in an **all-black palette**.
>
> Their labels are 2bpp tiles in a graphic, not tilemap text, so a tilemap-text
> dump does not see them; VRAM does. The `$7C00` tilemap, rows 9 to 23:
>
> ```
> row  9  |FIELD MAP|   01        palette 0
> row 13  |PASSWORD|    PNTM      palette 0/1/2
> row 15  |SOUND|       STEREO    palette 0
> row 17  |SOUND TEST|            palette 3
> row 19  |VISUAL TEST|           palette 3
> row 21  |FUNDS-ENG MAX|         palette 3
> row 23  |EXIT|                  palette 0/1
> ```
>
> This is a 2bpp layer, so a tilemap word's palette field picks four CGRAM
> entries. In the live dump:
>
> | palette | CGRAM | colours |
> |---|---|---|
> | 0 | 0-3 | transparent, white, grey, **blue** |
> | 1 | 4-7 | transparent, white, grey, **red** |
> | 2 | 8-11 | transparent, white, grey, **yellow** |
> | 3 | 12-15 | transparent, **black, black, black** |
>
> So the cut is done **twice over**, and either half alone would have been
> enough: the labels are painted black on black, and the cursor cannot reach
> them because the transitions are hardcoded `$09`/`$0A`/`$0B`. Reading them
> back needs nothing but the tile ids and the font at VRAM `$7000`.
>
> `FIELD MAP 01` is a fourth row that *is* visible and has no cursor stop
> either, so the reachable set is three of five drawn rows.

## Robot behaviour (mode 11)

| Address | Candidate symbol | Status | Contract / observation | Evidence |
|---|---|---|---|---|
| `$02:8B97` | `Robot_StateJumpTable` | Verified | mode 11's table, `Frame_SetupAndDispatch`'s: 13 entries, indexed by `dp $84` (`LDA $84; ASL; TAX; JMP ($8B97,X)` at `02:8B76`). | Disassembly |
| `$02:9438` | `Mode11_Operation` | Verified | State 6, the operation itself, running in `savestate_8`: parks OAM, steps the eight marine structs at `$7E:1300` (`$40` each, `Unit_AcquireTarget`), steps two entities picked by `$1250`/`$1260`/`$1262` (`Unit_MoveByDirection`, `Unit_StepTowardTarget`), draws, animates the palette and tiles while VRAM list A has room, and counts `$124A` down. | `MM_ADDR_TRACE`; disassembly |

**Manual control is the Y button.** On `savestate_8`, Y toggles manual control,
and Up/Left/Right then drive thrust and angle ([ROM_MAP.md](ROM_MAP.md)).

## Graphics: decompression and asset tables

| Address | Candidate symbol | Status | Contract / observation | Evidence |
|---|---|---|---|---|
| `$00:DA8B` | `DecompressToVram` | Verified | The LZ-style decompressor. Entry: `DB`=source bank, `X`=source address, `Y`=destination VRAM word address. Writes via `$2116`/`$2118`/`$2119`. 74 call sites. | **Byte-exact match of 5 decompressed assets against live VRAM** |
| `$03:A690` | `AssetTable_SceneQuads` | Verified | 10 rows x 16 bytes, 4 assets per row (`addr, bank, bank_dup`); 16-byte stride from `AND #$00FE; ASL;ASL;ASL`. Yields 40 assets in banks `$14`-`$17` → VRAM `$0000`/`$6000`/`$2000`/`$6400`. | Decompresses cleanly; disassembly |
| `$02:D94E` | `AssetTable_Tilesets` | Verified | 13 addr-only entries; bank `$28`, or `$29` once index ≥ 6 (`CPX #$000C` carry). Mostly 8192-byte 4bpp tilesets. | Decompresses cleanly; disassembly |
| `$03:BA11` | `AssetTable_StagePairs` | Verified | 4 pairs, remapped through `03:B9FD` by stage (`$1D00`); second half at `+$10` → VRAM `$0000` and `$3000`. | Disassembly |
| `$00:83D9` | `Palette_FlushDmaQueue` | Verified | Walks the WRAM queue at `$0B00` (terminated `$FFFF`), DMAing each entry inline to CGRAM: entry+0 low byte x2 = byte count, entry+1 = CGRAM start index, data follows inline. Sets `$4300/1 = $2200` (B-bus `$22`). | Disassembly; only 2 `$2121` writes exist ROM-wide |
| `$00:8574` | `Dma_VramUpload` | Verified | A bytes from `DB:X` to VRAM word address Y by DMA (`Briefing_LoadScreen`: 4096 raw bytes of the font from `$2C:D000`). | Disassembly |
| `$00:85A4` | `Dma_CgramUpload` | Verified | A bytes from `DB:X` to CGRAM from index Y by DMA (the 512-byte screen palettes). | Disassembly |
| `$00:DA4B` | `Decompress_ToRam` | Verified | The **second** decompressor. Same LC_LZ scheme as `00:DA8B`, but literals and back-references go to `STA $0000,X` in WRAM instead of the VRAM ports. Entry: `A` = source bank, `Y` = source address, `X` = destination offset, `DB` = destination bank; `dp $B0`-`$B4` scratch. 38 call sites, mostly bank `$03`. | `MM_WRAM_WATCH`; disassembly; 15 live source→dest pairs |
| `$00:D305` | `Spc_UploadBlocks` | Verified | SPC-700 upload. Sets `D = $2140` so `dp $00`-`$03` are the APU ports, waits for the `$BBAA` handshake, sends `$CC`, then streams bytes from `$0000,X`. `00:D33C` is the byte-fetch inside its loop and is what identifies a bank as audio. | `MM_ROM_READ_CENSUS`: banks `$19`-`$1B` are read almost exclusively from `00:D33C` |
| `$00:9058` | inside `Vblank_SetupBg3Hdma` | Verified | Per-frame: arms HDMA ch0 as `$4300=$43` (indirect, mode 3) → `$2111`/`$2112` (BG3 H/V scroll), table at direct page `$f0`, both banks `$00`, then `$420C |= 1`. The table is normally a single `$00` header, so the channel arms and terminates immediately — the effect is opt-in via the table, not via the enable. | Disassembly + `MM_SCROLL_TRACE` latch dump |

## Direct page

| Address | Candidate symbol | Status | Contract / observation | Evidence |
|---|---|---|---|---|
| `$00:00F0` | `Hdma_Bg3ScrollTable` | Verified | HDMA ch0's table (see `00:9058`). Its correct content is the reset-time zero: the only writer anywhere in the game is the reset clear loop at `00:804c`. A nonzero header sends the channel at an indirect pointer in unmapped bank `$00`, which reads open bus and displaces BG3 by a scanline. | `MM_WATCH` census: 3600-frame cold boot + 400 frames × 8 save states |
| `$0001:00-$0001:FF` | `Stack` | Verified | Native-mode stack, `S = $01FD` in steady state. The reset's emulation-mode `TXS` must lock it to page 1 (`patches/0001`); in page 0 it lands on `Hdma_Bg3ScrollTable`. | `MM_ADDR_TRACE` `s=` field |

## Tooling that produced this

- `tools/extract_graphics.py` — walks every `JSL $00DA8B`, decodes the three
  asset tables, `--verify-vram` proves it against the real machine.
- `tools/find_uncalled_roots.py` — call targets that no declared root decodes
  onto, taken from decoded instructions rather than byte matches. Run to a
  fixpoint after adding roots.
- `tools/owner_of.py` — which declared routine actually contains an address.
  Decodes each root and reports the ones whose instruction stream reaches the
  query, instead of taking the nearest preceding symbol. **Use it before
  attributing a hit to a routine**: this ROM is full of routines that end in
  `RTS` a few bytes after their entry -- the Mode 7 writes at `$03:A199` lie
  past `VictoryText_MsgStep`, which ends at `$A192`.
- `MM_ADDR_TRACE`, `MM_WATCH`, `MM_PC_BITMAP_BANK`, `MM_CGRAM_DUMP_PATH`,
  `MM_VRAM_DUMP_PATH` — see `src/main.c`'s header comment.
