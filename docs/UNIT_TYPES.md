# Record types, the attribute table, and how the game counts things

Map records carry a **type** at `+$02`. This is what that field means, how the
game queries it, and what is still unknown about it.

## `MapRecords_ListByFilter` — `$02:E785`

Nearly every gameplay question the code asks about the board goes through this
routine. It takes a coded filter in `A` and scans the 256 records:

```asm
STA $66                        ; the filter
LDA $8000,Y / ASL A / BEQ skip ; record must be live
LDX $8002,Y                    ; its type
CPX #$0080 / BCS skip          ; types are 7-bit

LDA $66 / BMI mask             ; bit 15 selects the matching mode
  AND #$00FF / CMP $8002,Y     ; exact: low byte IS the type id
  BEQ match / BRA skip
mask:
  LDA $02E806,X / AND $66      ; attribute of this type AND the filter
  AND #$00FF / BEQ skip

match:
BIT $66 / BVC +                ; bit 14: an extra condition
  LDA $8008,Y / CMP #$0010 / BCC skip
+
LDA $8006,Y / CMP #$0020       ; the record's Y coordinate
  BCC  -> index $62, append to $7E:1300
  BCS  -> index $64, append to $7E:1400
```

So the filter word is:

| Bits | Meaning |
|---|---|
| 15 | 0 = match the type id exactly; 1 = match against the attribute table |
| 14 | also require field `+$08` ≥ `$10` |
| 7–0 | the type id, or the attribute mask |

### The island split is the two sides

The last step is the important one. Records with **Y < `$20`** go to one list
and **Y ≥ `$20`** to the other, and the two counts come back in `X` and `Y`.
Since a map is two 32×32 islands stacked (see [MAP_FORMAT.md](MAP_FORMAT.md)),
**the Y coordinate is the side**, and one scan answers for both players at once.

That is the mechanism behind the symmetric economy documented in
[AI_AND_ECONOMY.md](AI_AND_ECONOMY.md): `Resource_TickBothSides` does not run
two queries and trust them to match — there is only ever one query.

## The attribute table — `$02:E806`

128 bytes, indexed by type id. Thirty-one types are live; the rest are zero.
Each live type gets exactly one bit, so the table sorts types into seven
disjoint categories:

| Attribute | Type ids |
|---|---|
| `$01` | `$3B $54 $7E $7F` |
| `$02` | `$41 $77 $78 $79 $7A $7B` |
| `$04` | `$3C $51 $52 $53` |
| `$08` | `$3D $76` |
| `$10` | `$45` |
| `$20` | `$46 $47 $48 $49 $4A $4D $4E` |
| `$80` | `$38 $39 $3A $3E $3F $40 $43` |

The filters the AI actually uses read straightforwardly against it:

| Filter | Meaning |
|---|---|
| `$003F` / `$003E` | exact type — the two resource buildings |
| `$0040` | exact type — see the dead-accumulator note below |
| `$80FF` | any live type at all |
| `$8006` | attributes `$02` + `$04` |
| `$C003` | attributes `$01` + `$02`, and `+$08` ≥ `$10` |

## The AI's build-priority list — `$02:F438`

Twenty type ids, and they are **grouped by attribute**, which is what makes it
readable as a priority list rather than an arbitrary set:

```
$41 $77 $78 $79 $7A $7B    attr $02
$3C $53                    attr $04
$3B $54                    attr $01
$38 $39 $3A $3E $3F $40    attr $80
$45                        attr $10
$48                        attr $20
$76 $3D                    attr $08
```

The routine immediately after it is the AI's economy-first rule:

```asm
LDA $1DA8 / CMP #$0032        ; if it has at least 50
LDA #$003F / JSL $02E785      ; how many type $3F do I have?
CPX #$0004 / BCS +            ; fewer than four?
LDA #$003F                    ; then build another one
```

## `Factory_BuildRateMult` writes an 8.8 fixed-point clock

`$00:D0FF` counts type `$40`, clamps each side to 4, indexes `$02:F8E6`
(`256 384 512 640 768` — 1.0x to 3.0x in 8.8 fixed point) and accumulates into
32-bit counters at `$1D98`/`$1D9A` and `$1D9C`/`$1D9E`, one per island.

Consumers read them at **`$1D99`** and **`$1D9D`** — one byte high, which is a
free divide by 256 — in `Build_SetDeadline`. See *Radar and Factory* below.

## The record layout

Records are **64 bytes** — `MapRecords_TickRepair` walks them with `ADC #$0040`,
which settles the stride independently of the 16384-byte clear.

Two access paths reach the same fields and each hides the other. Long and
absolute accesses index `$7E:8000` directly; the record-management code instead
copies one record into a working buffer and sets **`DP = $1C00`**, so the same
fields appear as `dp $00`-`dp $3F`. A table built from the long and absolute
accesses alone misses `+$0A` and sees `+$1E` as never written.

| Offset | What it is |
|---|---|
| `+$00` | state flags — **`$8001` complete**, **`$4002` under construction** |
| `+$02` | **type id**, must be < `$80` |
| `+$04` | X (column) |
| `+$06` | **Y (row)** — `< $20` or `>= $20` is the side, everywhere |
| `+$08` | **build stage**; `>= $10` means finished |
| `+$0A` | **build deadline** on the factory-scaled clock |
| `+$10` | **current HP** |
| `+$14`–`+$17` | four bytes written together; the Dummy Unit's concealed payload |
| `+$18` | set to `$FFFF` on a new build |
| `+$1C`/`+$1D` | |
| `+$1E` | **max HP** |
| `+$22`, `+$38` | single-bit flags (`TSB` / `TRB`) |

### The build state machine

Construction is a deadline race, not a progress bar:

1. **Placed.** `$03:84B1` writes `+$00 = $4002`, `+$08 = $000E`, `+$18 = $FFFF`,
   and calls `Build_SetDeadline` with `build_time * 30`, which stores
   `+$0A = that + the side's factory clock`.
2. **Waiting.** Each tick a caller runs `Build_TimeRemaining` (`$03:8483`),
   which returns `+$0A - $1D99` (or `$1D9D`). Every call site follows it with
   **`BPL`** — still positive, still building.
3. **Advancing.** When it goes negative the stage advances with `INC dp $08`
   and a fresh deadline is set.
4. **Complete.** `CPX #$0010 / BCS` at `$03:843B` ends it, and `+$08 >= $10` is
   exactly the condition `MapRecords_ListByFilter`'s **bit 14** tests. So the
   AI filter `$C003` reads as *"count only finished structures"*.

Map-placed structures skip all of it: `$03:826C` writes `+$08 = $0010` and
`+$10` = `+$1E` = max HP outright, so they begin the stage complete and at full
health.

Because the deadline is compared against a clock that advances **1.0x to 3.0x
faster depending on factory count**, more factories means the same
`build_time * 30` is reached sooner. That is the whole mechanism.

## Costs — `$02:F9A4`

One word per type, indexed by `type * 2`, debited in
`LDA $1DA0 / SEC / SBC $02F9A4,X` at `$00:BCAB` (the affordability check) and
`$00:C28F` (the commit), with the enemy's mirror at `$02:ED97` on `$1DA8`.

The table's start is confirmed by adjacency: the starting-resource table at
`$02:F8FC` is 21 rows x 8 bytes = 168 bytes -- stages 0-19 and the unreachable
row 20 -- and ends at exactly `$02:F9A4`.

| Type | Cost | | Type | Cost | | Type | Cost |
|---|---|---|---|---|---|---|---|
| `$38` | 10 | | `$3E` | 50 | | `$52` `$53` | 40 |
| `$39` | 10 | | `$3F` | 75 | | `$54` | 50 |
| `$3A` | 50 | | `$40` | 100 | | `$76` | 30 |
| `$3B` | 15 | | `$41` | 20 | | `$77` `$78` | 20 |
| `$3C` | 10 | | `$45` | 10 | | `$79` `$7A` `$7B` | 45 |
| `$3D` | **0** | | `$48` | 255 | | `$7E` | 15 |

Distinct costs are **5, 10, 15, 20, 30, 40, 45, 50, 75, 100, 255**; the Base
`$3D` costs nothing and the ICBM `$48` 255.

### Money buys, energy operates

`$1DA0`/`$1DA8` (money, resource A) is the only one debited through this table.
`$1DA2`/`$1DAA` (energy, resource B) is debited through the energy table
`$02:FBA4` when something fires -- the AI's `LDA $1DAA / SBC $02FBA4,X` at
`$02:E545` and `$02:E5C4` -- and, for the player's attacks, as the totals the
attack map adds up in `$1B42`/`$1B44` (`$03:AF1D`, `$03:B6E0`, `$03:B71D`).
The energy column is nonzero only for things that fire: missile launchers (4,
8 upgraded), Metal Marines (20) and the ICBM (950).

With `Resource_TickBothSides`, where type `$3F` feeds money and type `$3E`
energy, that is a clean two-resource model:

* **money buys structures**, and type `$3F` produces it
* **energy powers operations**, and type `$3E` produces it

which is why `$3F` is also the type the AI's economy-first rule rushes to four
of.

## Two income routines, two different calling conventions

`Radar_AaHitChance` (`$00:D0D2`) and `Factory_BuildRateMult` (`$00:D0FF`) are
the same shape — count a type, clamp each side to 4, index a five-entry table —
but they hand their answers back differently:

| | `Radar_AaHitChance` | `Factory_BuildRateMult` |
|---|---|---|
| Type counted | `$3A` | `$40` |
| Table | `$02:F8E1` = 25 35 45 50 55 | `$02:F8E6` = 256 384 512 640 768 |
| Result | **returned in X and Y** | accumulated into `$1D98`/`$1D9C` |
| Consumer | callers at `$02:BFFC`, `$02:CFC4`, `$03:B380` | `Build_SetDeadline`, via `$1D99`/`$1D9D` |

The `$3A` version is a pure function: it returns a per-side rate and its
callers re-run the `CMP #$0020` side test to pick the right one, then stash it
at `$1166`, where the hit roll reads it as `$1165` to get it scaled by 256. The
`$40` version accumulates a fixed-point clock read back at `$1D99`.

Both are live. The `$3A` version returns its answer in registers; the `$40`
version accumulates into memory that is read at a one-byte offset. Two
different calling conventions for two different mechanics, not a reworked
feature with a dead half.

## The type table, named

Matching the in-game price list against the cost column identifies almost
every type. The decisive detail is that the attribute groups are **base +
upgrade pairs**, which is why several types share a cost.

| Building | Price / upgrade | Types |
|---|---|---|
| **Missile launcher** | 10 → 40 | `$3C` `$51` → `$52` `$53` |
| **AA-Turret** | 15 → 50 | `$3B` `$7E` → `$54` `$7F` |
| **Base / HQ** | — | `$3D` |
| **Metal Marine** | 20 → 45 | `$41` `$77` `$78` → `$79` `$7A` `$7B` |
| **Radar** | 50 | `$3A` |
| **Energy Plant** | 50 | `$3E` |
| **Supply HQ** | 75 | `$3F` |
| **Factory** | 100 | `$40` |
| **ICBM** | 255 | `$48` |
| **Dummy Base** | 30 | `$76` |
| **Dummy Unit** | 10 | `$38` |
| **Gun Pod** | 10 | `$39` |
| **Land Mine** | 10 | `$45` |

Full per-type numbers — money, HP, energy and build time — are in the table
further down.

Three independent checks land on this and not on anything else:

* **Metal Marines have exactly six types, three at each price.** That is the
  three selectable weapons — Normal, AT-POD, AT-MMR — times two upgrade levels,
  and it matches the `M.M'S ARM` menu section decoded in
  [UNUSED.md](UNUSED.md), which lists exactly those three arms.
* **`$3F` and `$3E` were already pinned** to the two resource counters by
  `Resource_TickBothSides`, independently of any price. Supply HQ at 75
  produces resource A, Energy Plant at 50 produces resource B — matching "each
  one increases your cash flow" and "increases your energy production".
* **`$48` at 255** is the only 255 in the table, and the placement routine
  singles it out with `CMP #$0048 / JSR $8340` — special handling for a
  structure that occupies nine squares.

The three cost-10 items were separated by the demolition table plus what each
type's code actually reads:

* **`$39` is the Gun Pod.** It is the only one of the three that leaves
  **rubble** (`$44`) when destroyed; the other two leave bare ground. It also
  has **70 HP**, by far the highest of the three, which fits the manual's
  "marines will lose most of their HP but win" against a Metal Marine's 40.
* **`$45` is the Land Mine.** Its code at `$02:A111` reads the **entity list**
  at `$7E:1500` — the moving units — which is a contact trigger and nothing
  else in the type table does it. It is alone in attribute group `$10`, and its
  build time of **3** is the shortest in the game.
* **`$38` is the Dummy Unit.** Five sites test `CMP #$0038` and then read
  `+$14`/`+$16`, so a `$38` record carries a payload in those fields —
  including `Record_OnDestroyed`, which reads it at the moment the record dies.
  That is the concealed structure being revealed — "a little building and a lawn are put over a base,
  hiding it from the enemy's view" — and it explains why `$38` sits in
  attribute group `$80` with the real structures: a cover has to read as one.

## Six parallel tables

There are **six** 128-entry word tables at `$100` strides, each a different
property of a type:

| Table | Property | Where it goes |
|---|---|---|
| `$02:F9A4` | **money cost** | `$1DA0` / `$1DA8` (resource A) |
| `$02:FAA4` | **max HP** | record `+$10` and `+$1E` |
| `$02:FBA4` | **energy cost** to launch or operate | `$1DAA` at `$02:E545`, `$02:E5C4` |
| `$02:FCA4` | **build time** | `Build_SetDeadline`, x30 or x60 into frames |
| `$02:FDA4` | a second duration | `$02:CEEC`, x60, with build stage `$0F` |
| `$02:FEA4` | **attack power** | only the attack map's panel, as "AP" |

The sixth has one reader, the attack map's panel: hovering a unit prints `AP:` from it (`AttackMap_PrintAttackPower`,
`$03:B2F7`); nothing else in the ROM reads it. It is
nonzero for exactly the armed types -- Metal Marine 8, AA turret 5, Gun Pod
10, Land Mine 32, missile launcher `$3C`/`$51` 35, `$52`/`$53` 70, the ICBM
255 -- so it reads as the number the player is told, whatever the damage
code itself does. See [SYMBOL_MAP.md](SYMBOL_MAP.md), mode 9.

Record word `+$14` is per type: a base's camouflage (nonzero is CAMFLGED on
the panel), and in its low byte a Metal Marine's weapon -- 0 NORMAL,
1 AT-MMR, 2 AT-POD, names from the six-tile table at `$7F:21C8`.

The fifth table is nonzero for **only five types** — `$3C`, `$51`, `$52`, `$53`
(the missile launcher and its variants) at 20, and `$48` (the ICBM) at 120.
Those are exactly the types that launch something, and exactly the types with a
nonzero energy cost apart from the Metal Marine.

### `$02:FDA4` is the reload time

Its reader at `$02:CEEC`, inside `Icbm_StepAndCheck`, multiplies the table
value by `$3C` = 60 and hands it to `Build_RearmDeadline` (`$03:84B1`) with
`LDY #$000F`. That routine, read with `DP = $1C00`:

```asm
JSL MapRecord_Load
LDA $00 / ASL A / CMP #$0001 / BCC done   ; live?
JSR Build_SetDeadline                      ; +$0A = value*60 + the factory clock
LDA #$4002 / STA $00                       ; live bit | state 2
TYA / STA $08                              ; +$08 = Y
LDA #$FFFF / STA $18                       ; +$18 = the busy flag
JSL MapRecord_Store
```

Three of those writes decide it. `+$00 = $4002` puts the record back into **state 2**,
which is the construction dispatcher's entry for `Record_TickConstruction`.
`+$08` is the construction stage, which runs 0 to `$10` with `$10` meaning
complete — so `Y = $0F` is **one tick short of finished**. And `+$18` is the
busy flag that all three `Ai_Select*` routines skip a record on.

So firing does not start a new kind of timer. It drops the launcher back into
the ordinary build machine near the end, with a fresh deadline and the busy
flag raised; when the deadline expires it ticks once to `$10` and is ready
again. `$02:FDA4` is the **reload time**, not a flight time and not a second
construction phase.

The other caller confirms the shape: `UnitDeploy_MenuKeys` (`$00:BD14`) uses
the same routine with `LDY #$000E`, two ticks from complete rather than one. Y
is simply how far back into the machine the caller wants to go.

### `$02:FAA4` is max HP

The ICBM takes far longer to build than anything else, yet `$02:FAA4` gives it
20, the same as a missile launcher -- the column is not a build time. Read as
HP, it makes three of the manual's own statements come out exact:

| Manual says | Table says |
|---|---|
| Supply HQ has "double the health of missiles and AA-turrets" | Supply HQ **40**, Missile **20**, AA-Turret **20** |
| Metal Marine upgrades to "a more heavily armored version" | base **40** → upgraded **80** |
| The ICBM "will probably get destroyed before you use it" | **20**, the lowest tier |

`MapRecords_TickRepair` heals 1 HP per second, and a structure placed from the
map gets `+$10` and `+$1E` set to the same value because it starts at **full
health**.

### Build time is `$02:FCA4`, and the ICBM is the outlier

| Building | money | HP | energy | build |
|---|---|---|---|---|
| Missile launcher | 10 | 20 | 4 | 15 |
| — upgraded | 40 | 20 | 8 | 25 |
| AA-Turret | 15 | 20 | 0 | 25 |
| Metal Marine | 20 | 40 | 20 | 20 |
| — upgraded | 45 | **80** | 20 | 25 |
| Radar | 50 | 20 | 0 | 25 |
| Energy Plant | 50 | 40 | 0 | 25 |
| Supply HQ | 75 | **40** | 0 | 25 |
| Factory | 100 | 40 | 0 | 25 |
| **ICBM** | **255** | 20 | **950** | **255** |
| Dummy Base | 30 | 40 | 0 | 15 |

The ICBM is the most expensive thing in the game on **three** of the four axes
at once — 255 money, 950 energy, 255 build time — while having the HP of a
missile launcher. That is the manual's "they cost too much, take too much
energy to launch, and will probably get destroyed before you get a chance to
use them", stated as four numbers.

All five readers of `$02:FCA4` feed it straight to the hardware multiplier
(`ORA #$3C00 / STA $4202` and friends), so the stored value is in seconds and
×60 converts to frames. 255 × 60 = 15300 frames, about four and a quarter
minutes.

The ICBM also gets its own position registry: `$03:8340`, called only for type
`$48`, claims one of 32 slots at `$7E:0F80` and returns carry set when full.

### Both resources are on screen

`Hud_DrawResources` (`$00:D1E6`), called every tick from `Sim_TickAll`, draws
**`$1DA0` and `$1DA2`** through `Hud_QueueDecimal` at tilemap positions `$7C49`
and `$7C89`. So the two values the player watches in the HUD are exactly the
two the cost tables debit — which is a useful independent check that resource A
and resource B are the game's money and energy rather than internal
bookkeeping.

## The ICBM occupies 3x3, and the block is all-or-nothing

In play it is nine tiles, connected, with the middle one taking longest to
build and one hit destroying the lot. All four parts are in the ROM, and the
tables and the code agree with each other.

### Nine positions, seven types, one of them special

Attribute group `$20` holds `$46 $47 $48 $49 $4A $4D $4E` — seven consecutive
types with a gap, since `$4B` and `$4C` are entirely zero in all four tables and
are not placeable. Across the four columns the centre stands alone:

| Type | money | HP | energy | build |
|---|---|---|---|---|
| `$46` | 0 | 20 | 0 | 20 |
| `$47` | 0 | 20 | 0 | 26 |
| **`$48`** | **255** | 20 | **950** | **255** |
| `$49` | 0 | 20 | 0 | 12 |
| `$4A` | 0 | 20 | 0 | 14 |
| `$4D` | 0 | 20 | 0 | 13 |
| `$4E` | 0 | 20 | 0 | 15 |

`$48` is the only tile in the group that costs money, the only one that costs
energy, and its build time is **255 against 12–26** for every other tile. That
is "the tile in the middle takes the longest", stated as a table. Seven types
covering nine positions means two mirrored pairs, which is what an isometric
diamond needs — see `Iso_MapToScreen` in [RENDERER.md](RENDERER.md).

### The AI counts an ICBM as nine cells

`Ai_ProcessBuildQueue` (`$02:ECFE`) counts every live type on the board, then:

```asm
LDY $0F18 / CPY #$0048 / BNE +
  CLC / ADC #$0008          ; the pending build is an ICBM: count 9, not 1
+ CMP #$0040                ; the 64-cell board-full threshold
```

`$48` is the ICBM and `1 + 8 = 9`. So the AI's own occupancy arithmetic treats
an ICBM as nine cells — the 3x3 footprint, arrived at from the AI's build
planning rather than from the demolition code, and agreeing with it exactly.

The `$0040` threshold is the same one `Ai_DoUnitSweep` gates on.

### The footprint is literally a 3x3 offset table

`Icbm_CheckIntegrity` (`$02:D055`) walks the registry and, for each entry,
loops `CPY #$0024` — 36 bytes, **nine entries of four** — over an offset table
at `$02:D0B1`:

```
(-1,-1) ( 0,-1) ( 1,-1)
(-1, 0) ( 0, 0) ( 1, 0)
(-1, 1) ( 0, 1) ( 1, 1)
```

A full 3x3 neighbourhood around the stored centre. Nothing had to be inferred
here; the offsets are in the ROM as signed bytes.

### "One gets shot, all are broken"

The mechanism is an integrity sweep rather than any kind of linkage between
records:

1. **`Icbm_Register` (`$03:8340`)** claims one of **32 slots** at `$7E:0F80`
   (`CPX #$0040`, two bytes per slot) and stores the centre's X and Y. It
   returns carry set when the table is full, so 32 is a hard cap on
   simultaneous ICBMs.
2. **`Icbm_CheckIntegrity` (`$02:D055`)** reads each of the nine cells through
   `$03:8000` and looks the resulting type up in a validity table at
   `$02:D0D5`. Ten types pass: the seven ICBM tiles plus `$32`, `$33` and `$43`
   -- `$43` being zero in all six type tables.
3. If **any one** of the nine fails, **`Icbm_DemolishBlock` (`$02:D155`)** runs
   over all nine offsets again, and for each computes the cell index with the
   hardware multiplier (`ORA #$2000` — row stride 32, matching the map
   geometry), reads `$7E:7001,X`, maps it through a demolition table at
   `$02:D4DD`, and writes the rubble id back. The registry slot is then zeroed.

So the tiles are not "connected" by pointers; the game re-derives the whole
block from one stored coordinate every sweep, and the moment a single cell
stops reading as an ICBM tile the other eight are rewritten to rubble. The
effect the player sees is exactly the implementation.

This also explains why the ICBM's HP is a mere 20, the same as a missile
launcher: **any** of the nine tiles losing its identity takes the whole
structure, so its effective durability is far worse than the number suggests.
The manual's "will probably get destroyed before you get a chance to use them"
is a consequence of the footprint, not of the HP column.

### Why each attribute group holds twice as many types as buildings

The two islands use **different type ids for the same building**. Dumping a
stage's halves separately shows it directly: island 0 places `$51` and `$7E`
where island 1 places `$3C` and `$3B`, and the costs match pairwise — `$3C`/`$51`
both 10, `$3B`/`$7E` both 15, `$52`/`$53` both 40, `$54`/`$7F` both 50.

So attribute group `$04` is *missile launcher, two islands, two upgrade levels*
rather than four distinct things. The duplication is not uniform: Gun Pod,
Radar, Energy Plant and Supply HQ use one id on both sides.

## Type `$3D` is the Base, and it is the win condition

**The code treats `$3D` and `$76` as one category.** Six separate sites share
the idiom `CMP #$003D / BEQ + / CMP #$0076 / BNE ...` — a real base or a Dummy
Base, handled identically. That is the manual's description as an
implementation: "a fake base that your enemy can not distinguish from a real
base".

**`Bases_CountPerSide` (`$00:CD4C`) exists only to count them.** It walks all
256 records, matches type `$3D` and nothing else, and splits the total by the
`Y < $20` island test into X and Y. A dedicated per-side count of a single type
is what a win condition needs, and `$00:88A1` is that condition:

```asm
JSL Bases_CountPerSide
TXA / BNE +$59          ; the AI still has bases -- carry on
JSL $0380D4             ; none left: clear the map records
LDA #$0010 / STA $80    ; and switch screens
```

So **destroying every `$3D` on the AI's island ends the stage**, and the 1 to 3
per stage rising with stage number is the objective count, not decoration.

### Why the player's island has none stored

The map data holds 47 `$3D` across the AI's islands and **zero** on the
player's, in all twenty stages: the player's are written at run time. `$00:B484` and `$00:B5E3` both do

```asm
LDA #$003D / JSL Map_WriteCellXY
```

with `$00:B484` taking its coordinates from a table at `$1D40`/`$1D42`. So the
player's bases are placed by the stage setup from a coordinate list rather than
baked into the terrain, which is why the stored map is asymmetric.

## Destruction: the demolition table `$02:D4DD`

128 entries, id in and id out. Two rules cover everything:

**Structures become rubble.** Thirty-four types — every building, every Metal
Marine variant, all seven ICBM tiles — map to **`$44`**, which is the rubble
id. The exceptions are the Dummy Unit (`$38`) and the Land Mine (`$45`), which
map to `$5D`: a fake building and a mine leave no wreckage.

**Terrain gets a damaged twin.** Ids `$01`-`$15` map to `$5D`-`$71`, a clean
`+$5C` shift, and the terrain-class table at `$03:8176` gives **21 of 21 pairs
the same class**. So a destroyed tile looks scorched but plays identically —
same passability, same buildability.

So the `$5D`-`$75` ids the terrain-class table folds back onto `$01`-`$15` are
these **damage states**: the demolition table pairs them one for one with the
`+$5C` offset ([MAP_FORMAT.md](MAP_FORMAT.md)). Map themes are handled at the
graphics level, by the per-stage descriptor table.

## Radar and Factory are both live

Their values are read at **off-by-one addresses** -- deliberately, to get a
free shift.

### The trick

A 32-bit accumulator at `$1D98` is written by `Factory_BuildRateMult` in steps
of 256–768. Reading a *word* at **`$1D99`**, one byte higher, returns bits 8–23
of it — the accumulator **divided by 256**, which is exactly the 8.8
fixed-point value. The same idea runs the other way for the radar: the value
is stored at `$1166`, and reading a word at **`$1165`** puts it in the high
byte, **multiplied by 256**.

Searching for `LDA $1D98` finds nothing; `LDA $1D99` finds the consumers.

### The Factory speeds up building

`Build_SetDeadline` (`$03:8499`), called from both the map-placement path and
the player build path:

```asm
PHA / LDA $06 / CMP #$0020 / PLA     ; which island is this record on?
BCS +
  CLC / ADC $1D99 / STA $0A          ; side 0: deadline = A + factory clock
+ CLC / ADC $1D9D / STA $0A          ; side 1: same, that side's own clock
```

`A` arrives as `build_time * 30` (or `*12`, `*16`, `*32`, `*60` depending on
the branch), and `+$0A` becomes a **deadline on a clock that runs faster the
more factories you own** — 1.0x at zero factories, 3.0x at four. Two more reads
at `$03:848D` and `$03:8495` do the matching `SBC` to get time remaining.

Each side has its own accumulator and its own factory count, so the speed-up is
per-player. That is the Factory's documented job, implemented exactly.

### The Radar increases accuracy

The hit roll is at `$02:C32D`:

```asm
JSL $008339            ; Rand_Lcg8: seed = (seed*5 + 1) & $FF
ORA #$6400 / STA $4202 ; rand * 100 via the hardware multiplier
LDA $1165 / AND #$FF00 ; the radar value, in the high byte -- i.e. * 256
CMP $4216
BEQ + / BCC +          ; roll >= radar value -> miss
JSR $C2A6              ; otherwise, hit
+
```

`radar_pct * 256` against `rand * 100`, with `rand` uniform over 0–255, makes
the right-hand side span 0–99.6. So it is a straight **percentage roll**:
25% with no radar, rising to 55% with four. The routine appears twice in
sequence at `$02:C319` and `$02:C337`, which is what an upgraded double
launcher firing two interceptors would look like.

`Rand_Lcg8` (`$00:8339`) is the game's RNG throughout: a classic LCG,
`seed = (seed*5 + 1) & $FF`, seeded at `$00:003E`.

### Searching for readers

A value read one byte off its alignment -- `$1D99`, `$1165`, the
`LDA $7E7001,X` idiom -- is invisible to a search for the aligned address.
When a table has the right shape for a mechanic that demonstrably works in the
shipped game, look for its readers at the neighbouring bytes too.

## Structures are placed straight from the map

`$03:81F6` walks the map with `CPX #$0020` / `CPY #$0040` — 32 columns, 64 rows,
matching [MAP_FORMAT.md](MAP_FORMAT.md) exactly — and for each cell reads
`$7E:7001,X`, the terrain id. **That byte doubles as the structure type.** A
filter table at `$03:82A3` decides whether the id places a record; if it does:

```asm
LDA #$8001 / STA $00          ; the live flag
LDA #$0010 / STA $08
LDA $02 / ASL A / TAX
LDA $02FAA4,X / STA $10 / STA $1E   ; progress AND ceiling
```

Setting `+$10` and `+$1E` to the same value is what makes a pre-placed
structure start **complete** rather than under construction. So the "99 distinct
terrain ids" counted in `MAP_FORMAT.md` are terrain proper *plus* every
structure the stage starts with.

## Which of `$38`, `$39` and `$45` is which

**`$38` is the Dummy Unit, `$39` the Gun Pod, `$45` the Land Mine.**
The price table cannot separate them -- all three cost 10 -- but the three AI
placement handlers can, because each one encodes what the thing is *for*.

| type | handler | placement rule |
|---|---|---|
| `$38` | `Place_DummyUnit` `$02:F305` | the first `$3D` Base whose decoy link `+$14` is still zero, at that base's own cell |
| `$39` | `Place_GunPod` `$02:F241` | orthogonally beside a `$3D` Base, else diagonally beside a `$3A` Radar |
| `$45` | `Place_MineOrDummyBase` `$02:F076` | eight tries at a *random* anchor, taking the first placeable cell |

`$38` is the only one keyed to the decoy link, which the destruction path at
`$00:BB94` and `Ai_PickDecoyForBase` independently tie to the Dummy Unit -- so
that is three separate lines of evidence for the same assignment. `$39` is
placed to cover installations, which is a defensive emplacement and not a mine.
`$45` is scattered at random over the whole grid, which is what a minefield is
and what neither of the other two does. The attribute grouping agrees: `$45`
alone in group `$10`, `$38` and `$39` with the economy buildings in `$80`.

## What is not established

**What `$43` is.** It is zero in all six type tables -- no cost, no HP, no build
time -- carries the support-building class bit 7, and is one of the ten types
`Icbm_CheckIntegrity` accepts in an ICBM's footprint.

**How the build menu maps to type ids.** The menu at `$13:9C34` lists the ten
main buildings at indices 16-25, and adding `$28` would map them onto the ten
consecutive live types `$38`-`$41`, but no such addition exists in the code:
no bank holds `ADC #$27`, `ADC #$28` or `ADC #$38` in either width.

## Upgrading a Metal Marine — `$00:BB94` is `$02:EFC3` run backwards

`Record_Init` turns a type id into a tier through `$02:EFC3` (`00 01 02 00 01
02`). `Mode07_ArmChoose` (`$00:BAF0`, the read at `$00:BB3E`) does the inverse
with a six-byte table at `$00:BB94`:

```
41 77 78 79 7a 7b
```

```asm
LDA $1DCC / LDX $1C02          ; the chosen tier, and the current type
CPX #$79 / BCC + / INC A / INC A / INC A   ; the other island's triple
+ TAX / LDA $BB94,X / AND #$00FF / STA $1C02
LDA $1DC8 / JSL MapRecord_Store
LDA $1C02 / LDX $1C04 / LDY $1C06 / JSL Map_WriteCellXY
```

So the upgrade is one table lookup: tier 0, 1 or 2, plus 3 when the marine
belongs to the second island's triple. The record is stored and the map cell
redrawn on the spot.

### And the step before it is the reader of the four tier bytes

The same routine writes the chosen tier into all four of `+$14`, `+$15`, `+$16`
and `+$17` with four 8-bit stores, exactly as `Record_Init` does — and the step
before it, `Mode07_ArmPickMarine` (`$00:BA1D`, the read at `$00:BA9C`), is the
only thing that reads them back:

```asm
LDA $1C14 / STA $1DCC
LDA $1C16 / STA $1DCE
LDX #$B4E8 / LDY #$7EAA / JSL Text_QueueString
```

`$1DCC` and `$1DCE` are the message parameter slots, so the upgrade screen
reads the pair as two words and shows them. Whether the four bytes ever
diverge from each other in play is still not shown by anything decoded: both
writers set all four to the same value, and this is the only reader.

## The destruction result table at `$02:97B0`

`Record_OnDestroyed` picks the tile a destroyed structure leaves behind:

```asm
LDA $7E8008,X / CMP #$0003 / LDA #$005D / BCC +   ; below stage 3 -> plain rubble
LDA $97B0,Y / AND #$00FF
+ TAY
```

The table maps a class to its wreck:

| Class | Leaves |
|---|---|
| `$01`-`$15` | `$5D`-`$71` — the same `+$5C` shift as the demolition table at `$02:D4DD` |
| `$16` | `$16`, unchanged |
| `$22`-`$25` | `$5F` `$61` `$63` `$65` |
| `$34`, `$3A`-`$3F` | `$44` |
| everything else | `$5D`, generic rubble |

So the game keeps one wreck per terrain class for the classes that have their
own damaged art, and falls back to a single rubble tile for the rest. Anything
destroyed before construction stage 3 leaves that rubble tile regardless, which
is why a Land Mine — placed straight at stage 3 — never can.

## The island id pairing, as a routine

`Type_ToOtherIsland` (`$02:EF13`) is the pairing, written out:

```asm
CMP #$003C / BNE + / LDA #$0051      ; missile launcher
CMP #$0053 / BNE + / LDA #$0052      ; missile launcher, upgraded
CMP #$003B / BNE + / LDA #$007E      ; AA turret
CMP #$0054 / BNE + / LDA #$007F      ; AA turret, upgraded
```

Anything not in the list passes through unchanged, which is why Gun Pod, Radar,
Energy Plant and Supply HQ share one id across both islands — they are simply
absent from the routine.

## The class mask table at `$02:E806`

`MapRecords_ListByFilter` (`$02:E785`) takes a filter word. With bit 15 clear
it matches the type id exactly; with bit 15 set it indexes a 128-byte table at
`$02:E806` by type and requires the byte to share a bit with the filter. The
table runs `$02:E806`-`$02:E885` and `$02:E886` is `Scratch1300_Clear`, so it
self-terminates at its successor like the others.

One bit per family, and every variant of a family carries the same bit:

| Bit | Mask | Types |
|---|---|---|
| 0 | `$01` | `$3B` `$54` `$7E` `$7F` — AA turrets and their upgrades |
| 1 | `$02` | `$41` `$77` `$78` `$79` `$7A` `$7B` — Metal Marines |
| 2 | `$04` | `$3C` `$51` `$52` `$53` — missile launchers |
| 3 | `$08` | `$3D` Base, `$76` Dummy Base |
| 4 | `$10` | `$45` Land Mine |
| 5 | `$20` | `$46` `$47` `$48` `$49` `$4A` `$4D` `$4E` |
| 7 | `$80` | `$38` `$39` `$3A` `$3E` `$3F` `$40` `$43` — the support buildings |

The mask groups agree with the cost, HP and build-time tables in every case, so
this is a fourth independent confirmation of which ids are variants of which
building.

**Class 5 is the ICBM group, and it holds seven ids, not one.** `$48` is the id
the AI builds and the id the cost table charges, but `$46`, `$47`, `$49`, `$4A`,
`$4D` and `$4E` carry the same class bit and nothing else does. That is direct
evidence for the multi-tile ICBM described in
[the placement handlers](AI_AND_ECONOMY.md): a structure whose cells each carry
their own type id while the class mask keeps them one thing.

`$4B` and `$4C` sit inside that run, zero in every table, and are not ICBM
tiles: they are **launchers mid-launch**. `Attack_LoadLaunchView` (`$02:CCB2`)
writes `$4B` into the launcher's cell for a launch from `$3C`/`$51`, `$4C`
from `$52`/`$53` (which fire two missiles), and the attack map's panel names
`$4B` and `$4F` MISSILE-1 and `$4C` and `$50` MISSILE-2 and shows no hit points
(`AttackMap_InfoMissile1Label`, `$03:B27B`;
[RAM_MAP.md](RAM_MAP.md#what-the-attack-scene-keeps-in-it)).

`$3D` Base carries class 3 rather than the building class 7, which is
consistent with bases being placed by the stage and with `$3D` falling through
to `Place_Unsupported`.

### How the AI uses it

`Ai_PickGroundDefence` filters `$8002` — the Metal Marine class — and builds
Land Mines and Gun Pods, the two things that answer a Metal Marine.
`Ai_PickAirDefence` filters `$8004`, the missile launchers, and builds AA
turrets and missiles. So the AI counts what the *families* on the board look
like rather than counting individual types, which is why the upgrade ids never
needed their own cases.

Both then compare the two islands' counts, and build only when one island leads
the other by more than two:

```asm
STX $60 / TYA / CLC / ADC #$0002 / CMP $60 / BCS fallback
```

`y >= $20` is the player's half in every stage, as `AI_AND_ECONOMY.md`
records, so the AI is comparing its own count against the
player's and building these defences when it is **ahead** on that class. Why
the design wants that is a separate question the code does not answer.
