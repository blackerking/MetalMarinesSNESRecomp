# Restoring the three cut OPTIONS rows

`SOUND TEST`, `VISUAL TEST` and `FUNDS-ENG MAX` are the three rows the OPTIONS
menu still draws and can no longer reach. [UNUSED.md](UNUSED.md) has how they were found
and how they were cut. This is the hack that puts them back.

`tools/hack_optionsrows.py` writes a patched copy of the ROM; nothing in the
repository holds ROM data.

```bash
python tools/hack_optionsrows.py metalmarines.sfc -o metalmarines_hack.sfc
./MetalMarinesSNESRecomp metalmarines_hack.sfc
```

`--ips` writes the changed bytes on their own instead:

```bash
python tools/hack_optionsrows.py metalmarines.sfc --ips optionsrows.ips
```

That comes to 561 bytes in five records, 528 of them payload, and 518 of those
are the new code. An IPS carries no game data, so it travels where a ROM
cannot. Applying it to a clean ROM reproduces the patched ROM byte for byte,
which is the tool's own round-trip check.

| row | what it does |
|---|---|
| `SOUND TEST` | left/right audition song ids 0-15 on the music port as you scroll; A or B re-sends the current one |
| `VISUAL TEST` | left/right hold the mech animation on one of its 16 frames |
| `FUNDS-ENG MAX` | toggles `ON`/`OFF`; on, the player starts every stage with 10000 funds and 10000 energy |

All three are reached the ordinary way: the cursor cycles `PASSWORD`, `SOUND`,
`SOUND TEST`, `VISUAL TEST`, `FUNDS-ENG MAX`, `EXIT` in both directions.

`FUNDS-ENG MAX` is the odd one out, and the most interesting. **Its feature was
never cut — only its row.** `Stage_LoadAndInit` still ends with

```asm
LDA $02F8FC,X / STA $1DA0        ; the stage's opening balance
...
LDA $1D08 / DEC A / BNE +        ; the bonus flag
  LDA #$2710 / STA $1DA0 / STA $1DA2   ; player only, both to the 10000 cap
```

and `$1D08` has exactly one writer in the shipped ROM: the password screen,
when the entered password decodes to 20 or higher. So the cheat is reachable
today, but only by typing a password that is not a stage. Restoring the row
means writing a toggle for a flag the game already honours.

That is why the toggle is an honest `EOR #$0001` and not the shipped
`CMP #$0001 / SBC` idiom the `SOUND` row uses: that one yields `$FFFF` rather
than 1, and `DEC A / BNE` accepts only an exact 1.

## Why this needs three bytes and not thirty

The obstacle is that the state table cannot grow. `SubModeDispatch_dp82`
(`$00:9840`) ends with

```asm
LDA $82 / ASL A / TAX / SEP #$20 / PER / JMP ($9857,X)
```

and its 14 entries at `$00:9857` run to `$00:9872`, with the state-7 handler
starting at `$00:9873`. There is no room on either side.

So the table moves. `$00:DD19`-`$00:FFBF` is 8871 bytes of `$FF` in the same
bank — and the same bank matters, because `JMP (abs,X)` takes both its pointer
and its target from the program bank. The relocated table has 17 entries.

The interesting part is the numbering. Every shipped handler moves the cursor
with a hardcoded constant, so the new indices were chosen to keep as many of
those correct as possible:

| index | handler | why this slot |
|---|---|---|
| 9 | `$9AAB` PASSWORD | its `INC $82` already means "down to 10" |
| 10 | `$9BB6` SOUND | its `INC $82` now means "down to SOUND TEST" — free |
| 11 | **new** SOUND TEST | |
| 12 | `$9ADA` password edit | PASSWORD's `LDA #$000C` still points here |
| 13 | `$9C34` start | EXIT's `LDA #$000D` still points here |
| 14 | **new** VISUAL TEST | |
| 15 | `$9BF9` EXIT | its `LDA #$0009` for "down to PASSWORD" still holds |
| 16 | **new** FUNDS-ENG MAX | nothing shipped refers to 16, so it is free |

That leaves two transitions wrong, both of them "cursor up", and each is a
single immediate byte:

| file offset | was | now | |
|---|---|---|---|
| `$00:9853` | `57 98` | table pointer | the two-byte operand of the `JMP` |
| `$00:9AC8` | `0B` | `0F` | PASSWORD, up, now reaches EXIT |
| `$00:9C2E` | `0A` | `10` | EXIT, up, now reaches FUNDS-ENG MAX |

The patcher also restores the eight palette bytes at `$06:C020` from the
`$06:C018` values the 512-byte upload already delivers, so the patched ROM
needs no Game Genie codes to show the rows.

## The three handlers

518 bytes at `$00:DD20`, including the table. All three begin the way every
shipped row does, by calling `MechAnim_StepDispatch` (`$00:9895`) so the mech
keeps animating, and each draws its cursor cell through `Options_HighlightRow`
(`$00:9C55`) — cell 4 for row 17, cell 6 for row 19, cell 8 for row 21.

**SOUND TEST** keeps a song id in `$1D6C`, a free word beside the screen's own
variables, wrapping over 0-15. Left and right **send as they scroll**, so the
row auditions; A or B re-sends the current one. The send is as plain as it
gets:

```asm
SEP #$20
LDA $1D6C / STA $2140
```

### The music port takes the song id

**`Music_LoadTrack` (`$02:D8C3`) is not "play track N".** It swaps the whole
music *set* -- re-uploads the SPC image through `Spc_UploadBlocks` and spins on
three `$2140` handshakes -- which is why its callers are all screen
transitions. Called from a menu handler it freezes the game for about a second
and leaves the driver silent. Switching a song inside the loaded set is a
one-byte write to `$2140`, what the options screen does for its own music with
`LDA #$03 / STA $2140` at the end of `$00:9DF8`.

**The `id + 1` rule belongs to the effects port.** The five `Sfx_Play`
routines at `$00:C743` send `id + 1` when `id` is already sitting in `$2143`,
because the driver reacts to a change; there the effect ids are even and each
owns its successor as a spare. On `$2140` an id is a **song**, and `id + 1` is
another song. Sending the id already playing does nothing -- correct, not a
defect -- which is why the row sends as it scrolls rather than waiting for a
button.

### What the ids actually play

The row offers 0-15 and most of them are silence. That is the measurement, not
a guess: `MM_AUDIO_WAV` records the run's DSP output, and `MM_FREEZE` holding
`$1D6C` at an id while A is pressed once sends exactly that id
(`tools/song_census.py`). With the options tune playing, as the screen has it:

| id | what it does |
|---|---|
| 0 | nothing |
| 1 | ends the music. From silence it is a 0.6 s jingle, the namco logo's |
| 2 | **music**, not the options tune: the stages 1-5 |
| 3 | the options tune itself, so re-sending it is correctly a no-op |
| 4 | fades the music out over 1.6 s, as the title does |
| 5-15 | nothing |

So the set loaded on this screen holds two songs, a jingle and a fade. That is
not all the music in the game: `Music_LoadTrack`'s table at `$02:D91C` has
**five** sets, in banks `$18`, `$19`, `$1A`, `$1B` and `$1D`
([ROM_MAP.md](ROM_MAP.md#the-five-music-sets--music_loadtrack-02d8c3)), and the
options screen has set 2 loaded because `Title_LoadScreen` asked for it.
Reaching the others needs the slow `Music_LoadTrack` path, which belongs in a
setup state with the screen blanked, not in a handler that runs every
frame.

The range stays at 0-15 rather than being trimmed to what sounds. This is a
test screen; that twelve ids are silent in this set is a result it should be
able to show.

**VISUAL TEST** keeps a frame number in `$1D6E` and holds the animation on it:

```asm
JSR $9895                ; run the six-step loader as usual
LDA $1D6E / STA $1DF2    ; then undo whatever advance step 5 just made
```

The loader spends one frame per step and advances `$1DF2` on step 5, so writing
the chosen frame back immediately after each call parks it. Left and right wrap
`$1D6E` over 0-15 and `STZ $1DF4` restarts the loader so the change shows at
once rather than up to six frames later.

**FUNDS-ENG MAX** toggles `$1D08` with the same button mask the shipped `SOUND`
row uses, and draws `ON` or `OFF` from a six-word table in the new code.

Every value is queued onto the ordinary `$7E:0400` upload list. The digits come
from the same ten-word table at `$7F:0004` that `Options_DrawFieldMapRow` uses;
the letters come from the value font, which turns out to be the **password
alphabet** — `0`-`9`, then `B C D F G H J K L M N P Q R S T V X Y Z`, with `E`
and `O` appended at `$20` and `$21` for `STEREO` and `MONO`. There is no `A`,
`I` or `U` in it, which is why passwords never spell words. `ON` and `OFF` are
spellable; a great many other words are not.

## Verified

Driven headlessly with `--input`, cold boot to the menu, no save state:

| | |
|---|---|
| cursor ring | pressing up walks PASSWORD, EXIT, FUNDS-ENG MAX, VISUAL TEST, SOUND TEST, SOUND, PASSWORD; down is the reverse |
| SOUND TEST | scrolling right three times writes 1, then 2, then 3 to `$2140`, traced at `$00:DDAA`; A re-sends 3; scrolling back writes 2, then 1. `audio_active_frames` stays at 1810 instead of collapsing to 355 |
| VISUAL TEST | right three times gives `$1D6E` = 3 and `$1DF2` holds at 3 instead of cycling |
| FUNDS-ENG MAX | end to end: two runs with identical input but for one button. Off, stage 1 opens at 100 funds and 50 energy, the table values. On, it opens at 10000 and 10000, with the enemy's 50 and 100 untouched. |
| EXIT | Start still falls through state 13 to the title, unchanged |
| the rest of the screen | the `$7C00` tilemap's palette assignments are byte-identical to an unpatched run |

The project's own ROM is untouched, so `tools/regen.sh` and the qualify masters
are unaffected by any of this.
