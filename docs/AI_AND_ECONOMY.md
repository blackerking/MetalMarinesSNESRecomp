# The AI opponents, and whether any of them cheats

Two questions, both answerable from the code rather than from play experience:
do the enemy commanders differ in strategy, and does any of them get an unfair
economy?

**Short answers: there are four profiles, not three, and they differ in 30 of
their 45 parameters. And no — the resource tick is provably symmetric, the same
instructions for both sides.**

## Does any of them cheat?

No, and this one is settled rather than argued. `$00:D14C`
(`Resource_TickBothSides`) runs both resources for both sides in one routine:

```
every $02:F8F0 (60) ticks:   count structures of type $3F -> X, Y
                             enemy  funds += X, capped at $2710 (10000)
                             player funds += Y, capped at $2710
every $02:F8F2 (60) ticks:   count structures of type $3E -> X, Y
                             enemy  energy += X, capped at $2710
                             player energy += Y, capped at $2710
```

The two halves are the same instruction sequence: the same `SEC`/`ADC` (so the
carry adds one on top of the structure count), the same `CMP #$2710` cap, the
same store. X and Y come out of a **single** `MapRecords_CountByType` call, so
the only thing that separates the sides is which structures each owns.

The build limit is symmetric too. `Factory_BuildRateMult` clamps **both** counts to
4 and indexes **the same** table at `$02:F8E6` — see
[SYMBOL_MAP.md](SYMBOL_MAP.md).

The AI also spends: `$02:DE88` does `CMP $1DAA` against its own energy and
`$02:EC62`/`$02:EC8B` read its funds. So it is subject to the same prices, not
handed free units.

### The asymmetry that does exist

The AI has something the player does not: a **scripted build budget**. Its
production decisions come from a per-stage table rather than from a player's
judgement — `Ai_AccumulateBuildBudget` adds five numbers per cycle into
`$7E:0F00`, and `Ai_BudgetToUnitCounts` turns each accumulated 8 into one unit,
carrying the remainder.

That is not extra money. It is what the AI *wants* to build and how fast it
decides to; the purchases still check its resources. Calling it a cheat would
be a stretch, but it is the one place the two sides genuinely differ in kind.

## Do the opponents differ in strategy?

Yes, substantially. `$02:DF1F` picks the profile:

```asm
LDA $1D00 / ASL A / ADC $1D00 / TAX     ; stage * 3
LDA $02F63A,X -> dp $B5                 ; a 24-bit pointer
LDY $4216                               ; A * 10 -- the row within the profile
5x:  LDA [$B5],Y / ADC $0F00,X / STA $0F00,X
```

Each profile is **9 rows of 5 words**, 90 bytes. The row is selected by the
value passed in; the five words accumulate into five category budgets.

The table at `$02:F63A` has **21 entries**, stages 0-20, and the word after
them is `$02:0001`, not a pointer. Only stages 0-19 exist (see *Stage 20 does
not exist* below), and their twenty entries name only **four** distinct
profiles:

| Commander | Profile | Stages |
|---|---|---|
| **Garland** | `$02:F679` | 0, 1, 3, 4 |
| **Joan** | `$02:F6D3` | 2, 5, 10, 11, 15 |
| **Schwaltz** | `$02:F72D` | 6, 7, 8, 9, 12, 13, 18 |
| **Zorguef the Great** | `$02:F787` | 14, 16, 17, 19 |

The names are the commanders' as the game presents them; the mapping is the
ROM's. Sorting the four profiles by the stage each first appears on gives 0, 2,
6, 14 — first, second, third, fourth, in exactly the order the commanders are
met. Four profiles, four commanders, one ordering.

The table's twenty-first entry also names Garland, but `$1D00` never reaches
20 — that row is unreachable filler. See *Stage 20 does not exist* below.

**30 of the 90 bytes differ between them** — every value is a small number
(0–8) in the low byte of a word, so 30 of the 45 parameters vary. These are not
difficulty multipliers on one axis; they are four different build plans.

### What the five categories are — they are activities, not unit types

`Ai_BudgetToUnitCounts` ends with `CPX #$000A` — five words — and
writes its counts to `dp $70`..`$78`. `Ai_EvaluateConditions` then walks a table
of **11-byte plain ASCII strings** at `$02:DFD3`, one per category:

```
$02:DFD3  "           "     <- blank, the default when nothing qualifies
$02:DFDE  "MANUFACTURE"     c0   dp $70    -> JSL Ai_FillBuildQueue  $02:F3BE
$02:DFE9  "ATTACK     "     c1   dp $72    -> JSL Ai_DoAttack       $02:E015
$02:DFF4  "LAND@SWEEP "     c2   dp $74    -> JSL Ai_DoLandSweep    $02:EC51
$02:DFFF  "CONTACT    "     c3   dp $76    -> inline counter bump
$02:E00A  "UNIT@SWEEP "     c4   dp $78    -> JSL Ai_DoUnitSweep    $02:E934
```

The `ADC #$000B` runs *before* the count is tested, so category 0 pairs with
`MANUFACTURE` rather than with the blank row. Each category whose count reached
1 fires its own action routine, and the **last** qualifying category's string is
the one kept in Y — the announcement the player sees. `$02:E00A + 11` lands
exactly on `$02:E015`, where `Ai_DoAttack` begins, so the table is six rows and
ends where the code starts.

This is a **fourth text encoding in this ROM** — plain uppercase ASCII, no
offset, `@` standing in for the space inside a word. The other three are the
Bowman set, the communication set, and the two-run tilemap encoding of the
build menu.

Note that `CONTACT` has no action routine. It tests `$1D60` and bumps `$1D62`,
which is bookkeeping rather than a move — consistent with contact being a
report rather than an act.

### What each commander actually does

Summing each profile's nine rows per category:

| Commander | MANUFACTURE | ATTACK | LAND SWEEP | CONTACT | UNIT SWEEP | total |
|---|---|---|---|---|---|---|
| Garland | **13** | 20 | **9** | 12 | **4** | **58** |
| Joan | **26** | **15** | 19 | **13** | 6 | 79 |
| Schwaltz | 26 | 20 | **21** | 10 | **8** | **85** |
| Zorguef the Great | 25 | **23** | 15 | **7** | 8 | 78 |

With names attached these stop being abstract weights and read as four
recognisable temperaments:

* **Garland is the tutorial opponent.** Half the manufacturing budget of anyone
  else (13 vs 25–26) and the lowest sweep budgets, yet 20 into attack — a third
  of his entire allocation. He comes at you without building an economy first,
  which is exactly the shape of a first opponent you are meant to beat.
* **Joan is the defensive economist.** The most manufacturing, the **least**
  attack of all four, the most contact, and heavy land sweep. She builds and
  watches.
* **Schwaltz is the biggest and the most thorough.** The largest total (85) and
  the top sweep budgets in both categories, with attack only at Garland's level.
* **Zorguef the Great is the aggressor.** The **highest attack budget of any
  commander** and the **lowest contact** — he commits to attacking and reacts
  least.

Schwaltz spends more in total, but Zorguef spends more *on attacking* than
anyone: the final commander is the most aggressive rather than the most
expensive. These are budget weights; how threatening a commander actually is
still depends on what the action routines do with them.

### The rows are reactions, not escalation steps

The nine rows are not an escalation curve over game phase or time. The two
callers of `$02:DF1F` show that the row is a **situation**, and several fire
in the same cycle — the budget for a tick is the *sum* of whichever rows
apply.

`$02:DDF4`, the AI tick, handles event flags. Each is zeroed once consumed, so
these are "something happened, respond to it" reactions:

```asm
LDA $1D20 / BEQ +      ; row 0   $0F16 += $1D20 first, so the event carries a magnitude
LDA $1D22 / BEQ +      ; row 1
LDA $0F16 / SEC / SBC #$0003 / BCC +   ; row 5, and spend 3 from the accumulator
LDA $1D24 / BEQ +      ; row 7
```

`$02:DE7B` handles standing conditions, re-evaluated every cycle:

```asm
                             ; row 3  -- unconditional, the baseline build
JSL $02E6DD / CMP $1DAA      ; row 2  -- when its energy is short
LDA #$8006 / JSL $02E785     ; row 6  -- when the Y count reaches the X count
LDA #$C003 / JSL $02E785     ; row 4  -- when it holds fewer than 2
LDA #$80FF / JSL $02E785     ; row 8  -- when a count reaches $40 (64)
JSL $02E6B7                  ; convert the accumulated budget into units
```

So row 3 is each commander's default posture; the other eight are
contingencies. So the totals in the table above
overstate the difference between commanders — a commander only spends a row's
budget when that row's situation arises, and Garland's low total partly
reflects rows he may rarely trigger.

It also explains row 8, the one containing nothing but c4: it fires at a count
of 64, deep into a stage. c4 is the late-game response, gated by board state
rather than by a clock.

`$02:E785` is the query behind three of those tests — it sets `DB=$7E`, `DP=0`,
takes a coded filter in A (`$8006`, `$C003`, `$80FF` — high bits look like
side/ownership flags, low byte a type id) and scans the map, returning counts
in X and Y.

### Two tables agree

There is a second, independent per-stage selector: the byte table at
`$03:B9FD`, values `$00`/`$04`/`$08`/`$0C`, 20 entries before unrelated data.

```
stage:  0  1  2  3  4  5  6  7  8  9 10 11 12 13 14 15 16 17 18 19
F63A:  79 79 D3 79 79 D3 2D 2D 2D 2D D3 D3 2D 2D 87 D3 87 87 2D 87
B9FD:  00 00 08 00 00 08 04 04 04 04 08 08 04 04 0C 08 0C 0C 04 0C
```

Perfect correspondence — `79`↔`00`, `D3`↔`08`, `2D`↔`04`, `87`↔`0C`. Two
tables written independently, agreeing on every stage, is about as much
confirmation as ROM data offers.

## Starting resources, and the bonus-password cheat

Each stage's opening balance comes from a table at `$02:F8FC`, eight bytes per
stage — player funds, player energy, enemy funds, enemy energy — read in
`Stage_LoadAndInit`:

```asm
LDA $1D00 / ASL A / ASL A / ASL A / TAX      ; stage * 8
LDA $02F8FC,X / STA $1DA0                    ; player funds
LDA $02F8FE,X / STA $1DA2                    ; player energy
LDA $02F900,X / STA $1DA8                    ; enemy funds
LDA $02F902,X / STA $1DAA                    ; enemy energy
LDA $1D08 / DEC A / BNE +                    ; the bonus flag
  LDA #$2710 / STA $1DA0 / STA $1DA2         ; player only, both to 10000
```

Selected rows:

| Stage | player $ | player E | enemy $ | enemy E |
|---|---|---|---|---|
| 0 | 100 | 50 | 50 | 100 |
| 3 | 200 | 20 | 100 | 15 |
| 6 | 300 | 30 | 300 | 15 |
| 19 | 200 | 50 | 200 | **1550** |

Stage 19's enemy energy of 1550 is an order of magnitude above every other row
(the rest are ≤ 100) — the last real stage stocks its opponent heavily.

### The cheat

`$1D08` is set on the password screen, and the shape of that code is the whole
story:

```asm
JSR $9D2D / TAY / INY / BEQ (invalid)   ; decode the entered password
CMP #$0014
BCC $9B79                               ; < 20 -> a normal stage
  LDA #$0001 / STA $1D08                ; >= 20 -> set the bonus flag
  BRA $9B85                             ; and never write $1D00
$9B79:
  STA $1D00                             ; the normal path stores the stage
```

A password decoding to 20 or higher does **not** select a stage. It sets the
bonus flag and deliberately leaves `$1D00` alone, so play begins on whatever
stage was already selected — stage 0 on a fresh boot. The result is **level 1
with the player's funds and energy both forced to 10000, the cap**, while the
enemy keeps its table values. Player only: the boost writes `$1DA0` and
`$1DA2` and never touches `$1DA8`/`$1DAA`.

That is a cheat in the ordinary sense, and it is the only asymmetry in this
game's economy that actually favours one side — the resource tick itself is
provably even (see above).

### Stage 20 does not exist, and that explains three loose ends

`$1D00` has exactly two writers in the ROM, and neither can produce 20:

```asm
$00:8810  LDA $1D00 / INC A / CMP #$14 / BCC store
            LDA #$17 / STA $80      ; reaching 20 means the ending screen
            LDA #$00                ; and the stage wraps to 0
          store: STA $1D00
$00:9B79  STA $1D00                 ; password path, only reached when < 20
```

The `BCC +6` skips exactly `A9 17 85 80 A9 00` and lands on the `STA`, so the
value stored is either stage+1 or 0. **There are twenty levels, indices 0-19**,
and finishing the last one goes to the ending.

So row 20 of every per-stage table is unreachable filler, which explains three
oddities:

| Where | What is there |
|---|---|
| `$02:F8FC` row 20 | `111 / 111 / 111 / 111` — a placeholder, never read |
| `$02:DA49` row 20 | slot 5 points at bank `$30`, past the end of a 48-bank ROM |
| `$00:8AF9` | `CMP #$0014` sends stage ≥ 20's map to `$01:E000`, which is not map data |

All three are the same fact: nothing indexes row 20. The map branch is dead
code, and the profile table's twenty-first entry, which names Garland, is
filler too.

## ATTACK decoded — a six-stage pipeline

`Ai_DoAttack` (`$02:E015`) is nine instructions: six `JSR`s in order. Each
stage is one step of an attack pipeline, and the filter constants read exactly
as the encoding in [UNIT_TYPES.md](UNIT_TYPES.md) predicts.

| Stage | Routine | What it does |
|---|---|---|
| 1 | `Ai_SelectIcbmLaunchers` | filter **`$4048`** — bit 15 clear so an *exact* type match on `$48`, bit 14 set so finished only |
| 2 | `Ai_SelectMissileLaunchers` | filter **`$C004`** — attribute `$04`, finished |
| 3 | `Ai_SelectMarines` | filter **`$C002`** — attribute `$02`, finished |
| 4 | `Ai_SelectTargets` | the player's structures |
| 5 | `Ai_AssignTargets` | pairs launchers with targets |
| 6 | `Ai_BuildAttackQueue` | flattens into `(type, index)` pairs |

Stages 1–3 are the same routine three times over: fill a **four-word slot
array** with `$FFFF`, count the type, and if any exist draw from them, paying
each one's launch cost in enemy energy (`$1DAA`) as it is taken.

The limits are not three fours, though. The marines' loop ends at `CPY #$0006` -- **three** Metal Marines; the
fourth word it clears, `$0F36`, is their target cell. And stage 6 caps the
strikes: it queues ICBMs first, then missiles only while fewer than four
targets are used, so **ICBMs and missiles together are at most four**. A
missile launcher stage 2 picked and paid for that the cap leaves out is not
refunded. The slots, the targets and both queues are laid out in
[RAM_MAP.md](RAM_MAP.md#7e0f20--the-ais-attack-plan-and-the-two-strike-queues).

### How a target is picked — a marked structure and a cell beside it

`Ai_SelectTargets` (`$02:E18C`) lists every island-1 record with filter
`$80FF` — class mode with every class bit set, so "anything at all" — and then
for each one:

```asm
LDX $62 / LDA $13FF,X / AND #$FF00 / LSR / LSR / TAX   ; the list byte, times $40
LDA $7E801C,X / BEQ next                               ; must be marked
JSL Rand_Lcg8 / AND #$001C / TAY                       ; one of eight, stride 4
LDA $7E8006,X / CLC / ADC $E2DA,Y / PHA                ; y + dy
LDA $7E8004,X / CLC / ADC $E2DC,Y / TAX                ; x + dx
JSL Map_ReadTerrainAt / AND #$007F / TAX
LDA $E25A,X / AND #$00FF / CMP #$0001                  ; is that cell standable?
```

The eight entries at `$02:E2DA` are every `(dx, dy)` in `{-1, 0, +1}` except
`(0, 0)` — the target's eight neighbours, in a fixed order, chosen at random:

```
[-1,-1] [-1, 0] [-1,+1] [ 0,-1] [ 0,+1] [+1,-1] [+1, 0] [+1,+1]
```

`$02:E25A` is a 128-byte boolean over terrain ids that ends at `$02:E2DA`, its
own successor, the way the other tables in this bank do. It passes `$01` and
`$17`-`$21` — the same land the placement flag table calls buildable — plus
`$30`-`$37`, `$44`-`$47`, `$49`, `$4A`, `$4D`, `$4E`, `$5D` and `$7D`.

So an attack needs two things: a structure the AI has marked, and a cell beside
it something can stand on. Rubble (`$5D`) qualifies, and so do the ICBM group
ids — an ICBM's own cells are approachable.

The AI does not search for the best neighbour; it tries one at random and moves
on if that cell will not do. Over repeated calls that converges on the reachable
targets without ever ranking them.

### Own units versus enemy units, in one register

Stages 1–3 use `TXA` after the count; stage 4 uses **`TYA`**. Given X is always
the `Y < $20` island and Y the other, that single register choice is the whole
distinction between *my launchers* and *your buildings* — and stage 4 goes on
to read `$7E:1400`, the island-1 output list, where stages 1–3 draw from
`$7E:1300`.

### The selection is a real shuffle

`Rand_PickDistinctIndices` (`$02:E5F6`) fills `$7E:1200` with `0, 1, 2, ...
n-1` and then draws from it with `Rand_Lcg8`, swapping as it goes. That is a
partial Fisher-Yates, which matters: the four launchers chosen are **distinct**,
not four independent rolls that might repeat. The same `$7E:1200` scratch array
is what `Ai_PickGunPodFromList` uses.

## LAND SWEEP decoded — the AI bulldozes its own wreckage

`Ai_DoLandSweep` (`$02:EC51`) is exactly what the announcement says:

```asm
LDY #$001F / LDX #$001F        ; start at (31,31) and scan the AI's island
LDA $1DA8 / CMP #$0046 / BCC done   ; needs 70 banked before it starts
loop:
  JSL $028000 / AND #$007F     ; the map cell's id
  CMP #$0044 / BEQ clear       ; rubble
  CMP #$007D / BEQ clear
  CMP #$005D / BNE next        ; scorched ground
clear:
  JSL SweepQueue_Alloc
  LDA $1DA8 / SEC / SBC $02F9A6   ; pay 5
```

Three constants meet here:

* **`$44` is rubble** and **`$5D` is scorched ground** — both derived from the
  demolition table in [UNIT_TYPES.md](UNIT_TYPES.md), and both appear here as
  the things worth clearing. That is independent confirmation of the
  demolition table's two rules.
* **`$02:F9A6` = 5** is the price of clearing one cell.

Cleared cells go through `SweepQueue_Alloc` (`$02:EC20`), which claims one of
128 slots at `$7E:6000` and returns `$FFFF` when full — so the sweep is queued
work rather than instant.

## MANUFACTURE — a seven-way dispatch

`Ai_FillBuildQueue` (`$02:F3BE`) jumps through a table at `$02:F3FD` indexed by
`$0F10`:

```asm
LDA $0F10 / ASL A / TAX
PER $F3DB / JMP ($F3FD,X)
```

The table is **7 entries**, and it self-terminates the same way the
announcement table does: `$02:F3FD + 7*2 = $02:F40B`, which is its own first
target. Entry 7 would read `$C208`, which is `REP #$08` — code, not a pointer.

`$0F10` sits just past the five-word budget array at `$7E:0F00`, but it is not
an index into it -- it is an independent cursor that walks the seven entries in
order. What each of the seven returns is decoded under *Choosing what to build*
below.

## UNIT SWEEP decoded — the AI demolishes its own surplus

`Ai_DoUnitSweep` (`$02:E934`) runs only when c4 fires, at a board count of 64,
which no capture reaches; the code says what the category means: **the AI
tears down its own buildings to make room.**

```asm
LDA #$80FF / JSL MapRecords_ListByFilter   ; every live type, both islands
CPX #$0040 / BCC done                       ; its own board must hold 64+
  LDA $1DA8 / CMP #$07D0 / BCS -> Ai_PickRandomSupplyHq      ; money >= 2000
  LDA $1DAA / CMP #$07D0 / BCS -> Ai_PickRandomEnergyPlant   ; energy >= 2000
  LDA #$8004 / JSL ...                                       ; missile launchers
  STX $60 / INY / INY / CPY $60 / BCC -> Ai_PickRandomMissile ; more than player+2
  LDA #$0039 / JSL ...  -> Ai_PickGunPodFromList             ; otherwise a Gun Pod
```

The `CPX #$0040` here is the **same constant** that gates row 8 in
`Ai_EvaluateConditions`, which is the independent confirmation that c4 and this
routine are the same mechanic.

Each picker chooses uniformly among that type — count it, roll `Rand_Lcg8`,
multiply, take the high byte — and hands the record to
`Record_MarkAndWriteBack`, which calls `Map_WriteCellXY` with **`A = 1`**.
Terrain id `$01` is plain ground, so the structure is replaced by empty land.

The priority order is the interesting part. It sheds whatever it least needs:
a Supply HQ first if it is already sitting on 2000+ money, an Energy Plant if
energy-rich, a missile launcher only when it has more than the player plus two,
and a Gun Pod as the fallback.

### Which island is which

Both
`MapRecords_CountByType` (`$00:D291`) and `MapRecords_ListByFilter`
(`$02:E785`) accumulate `Y < $20` into `dp $62` and `Y >= $20` into `dp $64`,
and both return `LDX $62 / LDY $64`. Identical. So **X is always the `Y < $20`
island**.

`Resource_TickBothSides` routes `TXA` to `$1DA8` and `TYA` to `$1DA0`, and the
bonus password forces `$1DA0`/`$1DA2` to 10000 for the player. Therefore:

| | |
|---|---|
| **island 0** (`Y < $20`, X, `$1DA8`/`$1DAA`) | the **AI** |
| **island 1** (`Y >= $20`, Y, `$1DA0`/`$1DA2`) | the **player** |

Which is why `MapRecords_NthOfType` searching only `Y < $20` is correct rather
than a bug: these pickers are meant to find the AI's *own* structures.

## The event flags — rows 0, 1 and 7, all three identified

### Row 0 — the player launched an attack

`$1D20` is bumped inside **`Mode09_AttackMap`** (`$00:8955`), the screen where
the player spends energy to launch:

```asm
LDA $1DA2 / SEC / SBC $66     ; player energy minus the cost
BCS success                   ; enough?
  LDA #$0002 / STA $1DB6      ; no -- error code, clear $1100/$1200, bail
success:
  STA $1DA2                   ; commit the debit
  INC $1D20                   ; row 0
```

So row 0 counts **successful player launches**, and only successful ones — the
insufficient-energy path branches away before the `INC`. `Ai_TickAndReact` adds
`$1D20` into `$0F16` before firing the row, so repeated attacks accumulate and
the response scales with how hard the player has been pressing.

### Rows 1 and 7 — the AI lost something

`Record_OnDestroyed` (`$02:9830`) sets both, and the nesting is the point:

```asm
LDA $7E8006,X / CMP #$0020 / BCS skip   ; is the destroyed record on island 0?
  INC $1D22                             ; row 1  -- the AI lost a structure
  LDA $7E8002,X / CMP #$003D / BNE skip
    INC $1D24                           ; row 7  -- and it was a type $3D
skip:
LDA $7E8002,X / CMP #$0038 / BNE ...    ; a Dummy Unit? read +$14/+$16
```

**Row 7 fires only inside row 1.** Every loss on the AI's island bumps row 1;
losing a `$3D` bumps both. Since row 7 carries the **largest budget of any row
for all four commanders**, the design reads plainly: routine losses get a
routine response, losing a `$3D` gets the maximum one.

### The reactive model, complete

| Row | Fires when | Set by |
|---|---|---|
| **0** | the player successfully launches an attack | `Mode09_AttackMap` |
| **1** | the AI loses any structure | `Record_OnDestroyed` |
| **7** | the AI loses a type `$3D` | `Record_OnDestroyed`, nested in row 1 |
| **3** | unconditionally, every cycle | `Ai_EvaluateConditions` |
| 2, 4, 6, 8 | standing conditions — energy short, counts compared, board full | `Ai_EvaluateConditions` |

All three event flags carry a **magnitude** rather than a bit, and all three are
zeroed once consumed. So the AI's budget in any cycle is the sum of a constant
baseline, whatever standing conditions hold, and how much has happened to it
since it last looked.

The same routine confirms the Dummy Unit identification independently — type
`$38` is singled out on destruction to read `+$14`/`+$16`, which is the
concealed structure being revealed, exactly as the manual describes.

### `$3D` is the Base

Type `$3D` has 180 HP, the highest in the game, costs nothing, and shares
attribute group `$08` with the Dummy Base. A routine exists solely to count it
per side, and losing all of the AI's ends the stage. The player's are written at run time rather than stored in
the map, which is what made the map data look asymmetric. See
[UNIT_TYPES.md](UNIT_TYPES.md).

So row 7 — the largest budget row for every commander — fires when the AI
**loses a base**, which is the most consequential thing that can happen to it.

### The two islands use different type ids for the same building

Dumping each island's contents separately explains the duplicate pairs:

```
stage 0  island 0 (AI)      GunPod x3, Radar x1, $3D x1, MetalMarine x2, $51 x3, $7E x4
         island 1 (player)  GunPod x12, Radar x2, $3B x8, $3C x4, EnergyPlant, SupplyHQ, ...
```

`$3C` and `$51` both cost 10; `$3B` and `$7E` both cost 15; `$52`/`$53` both 40;
`$54`/`$7F` both 50. They are **the same buildings on opposite islands**, which
is why each attribute group holds twice as many types as there are distinct
buildings. Gun Pod, Radar, Energy Plant and Supply HQ are shared ids, so the
duplication is not uniform.

## The AI work area `$7E:0F00`, and its build queue

| Address | |
|---|---|
| `$0F00`-`$0F09` | the five category budgets (`Ai_AccumulateBuildBudget` adds, `Ai_BudgetToUnitCounts` drains) |
| `$0F10` | the `Ai_FillBuildQueue` dispatch index |
| `$0F12` | **build-queue length** |
| `$0F16` | the row-5 accumulator `Ai_TickAndReact` spends 3 at a time from |
| `$0F18` `$0F1A` `$0F1C` `$0F1E` | **the build queue — four slots, FIFO** |

`Ai_ProcessBuildQueue` (`$02:ECFE`) is the whole cycle:

```asm
LDA $0F12 / BNE + / JMP done       ; nothing queued
+ LDA #$80FF / JSL CountFiltered   ; how full is the board
  LDY $0F18 / CPY #$0048 / BNE +
    CLC / ADC #$0008               ; head is an ICBM: it needs 9 cells
+ CMP #$0040
  ...
  LDA $0F1A / STA $0F18            ; shift the queue down
  LDA $0F1C / STA $0F1A
  LDA $0F1E / STA $0F1C
  STZ $0F1E
  DEC $0F12
```

So the AI plans up to four builds ahead, and `$0F18` is the head; the board
check is one step of draining the queue.

### Who fills it

`Ai_FillBuildQueue` (`$02:F3BE`); the loop is quoted in full under *Choosing
what to build* below.

## Choosing what to build

`Ai_FillBuildQueue` ($02:F3BE) does not decide anything itself. It runs a
round-robin over seven build categories, and each category is a routine that
returns a type in A:

```
LDY $0F10                    the category cursor, kept across calls
loop:  LDA $0F10 / ASL A / TAX
       PER $F3DB / JMP ($F3FD,X)     -> chosen type in A
       STA $0F18,X                   into the queue slot
       INY / CPY #$0007 / BCC ..     cursor advances mod 7
       INX / INX / CPX #$0008 / BCC loop      four slots
       STY $0F10                     cursor saved for next time
       TXA / LSR A / STA $0F12       length = 4
```

So `$0F10` is a cursor over seven categories, not an index into the five
budget categories -- the two are unrelated. Four consecutive slots take four
consecutive categories, and the next call resumes where this one stopped, so
over two calls the AI touches all seven.

| # | Routine | Returns |
|---|---------|---------|
| 0 | `Ai_PickRandomType` `$02:F40B` | a uniform pick from all 19 buildable types |
| 1 | `Ai_PickSupplyHq` `$02:F44C` | `$3F` if money >= 50 and fewer than 4 stand, else random |
| 2 | `Ai_PickEnergyPlant` `$02:F46D` | `$3E` if money >= 50 and none stands, else random |
| 3 | `Ai_PickGroundDefence` `$02:F48C` | `$45` Land Mine while poor, else `$39` Gun Pod or a combat-only random |
| 4 | `Ai_PickAirDefence` `$02:F4E5` | `$3C`/`$53` missile or `$3B`/`$54` AA turret; `$3A` Radar when the board is full |
| 5 | `Ai_PickDecoyForBase` `$02:F530` | `$38` Dummy Unit for an uncovered base, and only above 250 money |
| 6 | `Ai_PickIcbm` `$02:F57A` | `$48` if money **and** energy are both >= 1500, else random |

Categories 3 and 4 split the defences the way the game presents them: mines and
gun pods against ground attacks, missile launchers and AA turrets against the
air, with the Radar that sharpens the latter drawn from the same category.
Category 5 is the only one that can return 0, meaning "queue nothing".

### The type table at $02:F438

`Ai_PickRandomType` indexes a 19-byte table:

```
41 77 78 79 7a 7b 3c 53 3b 54 38 39 3a 3e 3f 40 45 48 76
```

Those are exactly the 19 buildable types and nothing else -- `$3D` Base is
absent, because bases are placed by the stage, not built. The first twelve are
the combat types, which is why `Ai_PickGroundDefence` multiplies by 12 instead
of 19 when it wants a combat-only pick.

The pick itself is worth reading, because it is how the game turns an 8-bit LCG
into a uniform value over a non-power-of-two range:

```
JSL Rand_Lcg8
CMP #$80 : ROL A   (x4)      rotate A left by 4 -- swap the nibbles
STA $4202 / LDA #$13 / STA $4203      multiply by 19
NOP / NOP / NOP                       the multiplier needs 8 cycles
LDX $4217                             the high byte of the product is 0..18
LDA $F438,X
```

`CMP #$80` sets carry from bit 7 and `ROL A` shifts it back in at bit 0, so the
pair is a one-byte circular rotate; four of them swap the nibbles. The nibble
swap matters because `Rand_Lcg8` is `seed = seed*5 + 1`, whose low bits cycle
much more regularly than its high ones -- the swap moves the good bits down
before the multiply throws away everything but the top byte.

`CPY #$0007` is the seven-entry dispatch table at `$02:F3FD`, and `$0F10` is
saved so the next call resumes where this one stopped — **round-robin across
the builders**, so no category starves.

That completes the AI build system end to end:

```
Ai_AccumulateBuildBudget  ->  $0F00  five category budgets
Ai_BudgetToUnitCounts     ->  dp $70..$78, one unit per 8 accumulated
Ai_FillBuildQueue          ->  fills 4 queue slots round-robin from $0F10
Ai_ProcessBuildQueue      ->  drains one per call, ICBM counted as 9 cells
```

Before committing to the head of the queue, the AI asks whether the board has
room for it, and an ICBM needs nine cells rather than one.

## Placing what was chosen — a 128-way dispatch on the type id

`Ai_ProcessBuildQueue` takes the queue head, and the gate before the placement
shows that `$02:F9A4` is indexed by the same 7-bit type id everything else
uses:

```asm
LDA $0F18 / AND #$007F / BEQ skip     ; type 0 means "build nothing"
ASL A / TAX
LDA $1DA8 / CMP $F9A4,X / BCC skip    ; money against the cost table
JSL $0380F9
LDA $0F18 / AND #$007F / PHA / ASL A / TAX / PLA
PER $ED58 / JMP ($EDC2,X)             ; A = type, X = type*2
TXA / BMI failed                      ; the handler returns a negative index on failure
```

`Ai_PickDecoyForBase` is the routine that can return 0, and `BEQ skip` is where
that 0 is honoured.

The table at `$02:EDC2` is 128 entries and ends at `$02:EEC2`, which is
`Place_Unsupported`, its own default target — the self-terminating idiom again.
Only eight distinct handlers appear in it:

| Handler | Types |
|---------|-------|
| `Place_AaOrMarine` `$02:F1D8` | `$3B` `$54` `$7E` `$7F` AA turrets, `$41` `$77` `$78` `$79` `$7A` `$7B` Metal Marines |
| `Place_MissileOrEconomy` `$02:F0D8` | `$3C` `$51` `$52` `$53` missiles, `$3E` Energy Plant, `$3F` Supply HQ |
| `Place_RadarOrFactory` `$02:F151` | `$3A` Radar, `$40` Factory |
| `Place_MineOrDummyBase` `$02:F076` | `$45` Land Mine, `$76` Dummy Base |
| `Place_GunPod` `$02:F241` | `$39` |
| `Place_DummyUnit` `$02:F305` | `$38` |
| `Place_Icbm` `$02:F35B` | `$48` |
| `Place_Unsupported` `$02:EEC2` | everything else, `$3D` Base included |

That `$3D` falls through to the default agrees with bases being placed by the
stage, never built.

### How a site is chosen — every handler has a different policy

Reading all eight shows the placement rules are where the AI's actual
personality lives, and they fall into three groups.

**Adjacent to something.** `Place_RadarOrFactory`, `Place_GunPod` and
`Place_DummyUnit` each count `$3D` Bases, then walk them looking for a free
cell orthogonally adjacent to one:

```asm
LDA #$003D / JSL MapRecords_ListByFilter / TXA / BEQ fallback
STA $64 / STZ $66 / JSR IndexList_BuildShuffled   ; visit them in random order
loop: LDX $66 / LDA $1200,X / AND #$00FF / TAX    ; the shuffled index
      LDA #$003D / JSR MapRecords_NthOfType / TAX / BMI fallback
      ORA #$4000 / STA $4202 / NOP NOP NOP        ; record index * 64
      LDX $4216 / LDA $7E8006,X / TAY / LDA $7E8004,X / TAX
      DEY / JSR Map_CellActionFlags / BCS done    ; (x, y-1)
      INY / DEX / ... / BCS done                  ; (x-1, y)
      INX / INY / ... / BCS done                  ; (x,   y+1)
      DEY / INX / ... / BCS done                  ; (x+1, y)
      INC $66 / DEC $64 / BNE loop
```

`Place_AaOrMarine` is the same routine with one constant changed — it counts
`$3A` **Radar** instead of `$3D` Base. So the AI deliberately rings its radars
with AA turrets and Metal Marines, which is exactly the clustering the radar's
accuracy bonus rewards. Nothing else in the game keys off the radar this way.

The shuffle matters: without `IndexList_BuildShuffled` the AI would pack
everything around whichever base happens to be first in the record list.

**Anywhere.** `Place_MissileOrEconomy` scans the whole grid forward from
`(0,0)`, stepping along each row by a random 1 to 16 and wrapping into the
next row. `Place_ScanBackward` (`$02:F0B1`) is its mirror — from `(31,31)`,
subtracting the same stride — and it is what every adjacency handler falls back
to when no neighbour cell is free. The two differ by `SEC / ADC` versus
`CLC / SBC`, which is the same stride in opposite directions.

**Random anchor.** `Place_MineOrDummyBase` and `Place_Icbm` pick an anchor from
one LCG byte instead of scanning:

```asm
JSL Rand_Lcg8 / PHA
ASL A / AND #$001E / TAX      ; column = (rnd & $0F) * 2
PLA / LSR A / LSR A / LSR A
AND #$001E / TAY              ; row    = ((rnd >> 3) & $0F) * 2
```

Both coordinates are a nibble doubled, so these two anchor on an even lattice
and reach only half the columns and half the rows on any single try — with 8
and 20 tries respectively, and neighbour probes around the anchor, that is
enough coverage in practice.

From there the two differ exactly as their footprints differ.
`Place_MineOrDummyBase` probes the anchor and three neighbours and branches
**on success**, so the first placeable cell of the four wins.  `Place_Icbm`
steps back to `(x-1, y-1)` and walks nine cells branching **on failure**, so
every one of the nine must be placeable. That is the ICBM's 3x3 footprint
arriving from a third independent direction, after the cost tables and the
queue accounting that charges it as nine cells.

Note that only `Place_Icbm` requires more than one cell. `Place_MissileOrEconomy`
tests single cells and accepts the first free one, which settles that ordinary
buildings occupy exactly one map cell; the four probes in
`Place_MineOrDummyBase` are four candidates, not a footprint.

## What is not established

`$02:DF1F` was called 4 times and `$02:E6B7` twice across all nine captures, so
the save states barely exercise this path. A capture from deeper in a stage
would say much more.
