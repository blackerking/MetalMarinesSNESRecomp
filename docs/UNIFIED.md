# The unified tier

A third tier, beside the original and RedMage77's Enhanced hack, whose ROM is
**the original with a handful of bytes changed**. It exists so the message
engine can be taken apart and put back together without either working tier
moving underneath it, and it carries the widescreen camera and sprite patches.

    python tools/build_unified.py -o metalmarines_unified.sfc
    PYTHON="$(command -v python)" bash tools/regen.sh --tier unified
    cmake --build build-aot --config RelWithDebInfo \
          --target MetalMarinesUnifiedAOTHost

Nothing in it is committed: the ROM is derived from the copyrighted one and
`src/gen-unified/` is generated, so both are in `.gitignore`. What is
committed is the recipe — `tools/build_unified.py`, `recomp-unified/`, the
CMake block, and this file.

## Why it is not built like the Enhanced tier

The Enhanced hack rewrites bank 80 by 97%, 82 by 82% and 83 by 93%: the
original's hand-verified roots point at *different code* in that ROM, so that
tier is seeded from its own ROM ([ENHANCED.md](ENHANCED.md)).

The unified ROM is byte-for-byte the original except where a step has been
applied, so every root is still verified, and `recomp-unified/` is a copy of
`recomp/` with one addition per routine a step adds:

| tier | dispatch entries |
|---|---|
| `src/gen` | 824 |
| `src/gen-unified` | 841 |
| `src/gen-enhanced` | 889 |

Seventeen more than the original: the linear engine's thirteen roots
(`MsgL_Entry` to `MsgL_EndOfScript`), `Font_LoadMainForChat`,
`Bowman_TextTrampoline`, the camera's `Camera_ClampToCanvas` and
`Camera_PaceCursorLatch`, and `Oam_StreamAndAdvance` -- less
`Bowman_TextEngine`, which the `bowman` step takes off its table.

## The boot invariant is the original's

    aot-host: frames=600 wram_changes=582 nmis=577 quiescent_fail=0
              final_resume=$0080DD last_wram=C9BB005D

`C9BB005D` is the original tier's own 600-frame hash on the `143de36` pin, to
the bit. Nothing the steps touch is on the boot path, and that is the check
to repeat after every change: a step that moves this hash has changed
something it did not mean to.

## The steps

`tools/build_unified.py --list` names them. **Code** steps change what the
recompiler sees, so they need a regeneration; **data** steps do not, because
the host reads the ROM's data at runtime.

    font     $03:B98D JSR $F800 + 12 NOP; $03:F800 19-byte main-font loader
    glyphs   main font $51-$5B: 0123456789?
    engine   376 bytes at $00:DD19, entry $DD37, arrow tile $2027
    switch   $03:BA7F and $03:BBB0 JSL $00DD37;  $03:B916 LDA #$0000;
             mouth window characters 22..70
    seek     43 scene starts, $0160..$3DC2 -> character 80..3937
    script   2856 of 4064 codes remapped, 4064 characters in a 16384-byte
             buffer, packed to 3288 of 5832
    victory  $03:A183 JSL $00DD37;  19 level starts $4040..$7AE0 -> $4000..$4EB0;
             4064 characters, packed to 3416 of 5581
    ending   $03:BFA4 JSL $00DD37;  start $4840 -> $4800 (character 0);
             992 characters, packed to 529 of 850
    bowman   $00:A65C $AACA -> $DF00: his engine is off and the screen's
             request lands in $7E:1BE0
    camera   81 bytes at $00:DE91;  $00:CE2B -> JSR $DE91, $00:CE8E -> JSR $DEBA;
             band edges $7E:1BE4 right, $7E:1BE6 left, pacer $7E:1BE8
    sprites  104 bytes at $00:DF10;  $00:951B -> JMP $DF10, switch $7E:1BEA
    verify   chat, victory and ending all read back word for word,
             parameters byte for byte, and every scene starts where it did

The last line is the one that matters: the built ROM's scripts are read back
the way the game reads them — each loader's own immediates, the decompressor,
the font — and required to say what the original says, with the parameters
identical as bytes.

`tools/comm_editor.py` detects such a ROM rather than being told about it (the
`JSR $F800` the patch leaves is in no stock ROM and no hack), so `dump`,
`build` and the editor window read and write the scripts in the main font's
alphabet and the linear layout.

The `camera` and `sprites` steps are the widescreen work, described in
[RENDERER.md](RENDERER.md#the-cursor-may-use-the-whole-picture) and
[RENDERER.md](RENDERER.md#why-a-marine-in-the-margins-glided-instead-of-walking);
both are the stock game exactly while their WRAM switches are zero.

### `font` — the enemy communication draws from the main font

The communication's own font is an LZ-packed 65-glyph subset at `$0E:E652`;
Bowman's is the game's main font at `$2C:D000`, uncompressed, 256 glyphs of
which 175 are `FF` filler (`tools/font_edit.py free`). Both are loaded to
the same place, VRAM word `$7000`; only the loader differs:

    $03:B98D   PEA #$0E0E : PLB : PLB : LDX #$E652 : LDY #$7000 : JSL $00DA8B
    $00:AD61   ...         LDX #$D000 : LDY #$7000 : LDA #$1000 : JSL $008574

Bowman's is two bytes too long for the site it has to replace, so it goes into
the 2048 bytes of `FF` at `$03:F800` — same bank, so a three-byte `JSR` reaches
it — and the rest of the old sequence becomes `NOP`. Leaving `DB` at `$2C` is
safe: the next block along at `$03:B99C` sets it again with `PEA #$0D0D`.
`recomp-unified/bank03.cfg` declares it as `Font_LoadMainForChat` at `f800`,
`entry_mx:0,0`.

### `glyphs` — the digits and `?`, drawn into the filler

Measured glyph by glyph, the two fonts are **the same typeface**: of the 54
characters the chat font can print, 43 are in the main font already bit for
bit, and not one of the rest differs. Eleven are missing, and the ten digits
among them only look missing — they are at `$01`-`$0A`, where the engine reads
any code as a control code (`00:D8E7`, `CMP #$000B`), so they are unreachable
rather than absent. The eleventh is `?`.

So both are copied into filler slots where they can be addressed: `$51`-`$5A`
for `0`-`9`, from the main font itself, and `$5B` for `?`, from the chat
font's own glyph. Every added glyph is the game's own, and 164 filler slots
are left.

The control glyphs line up the same way. The main font's `$25`-`$2F` are the
chat font's `$01`-`$0B` — the same pictures, bit for bit, for nine of the
eleven — which is why Bowman's codes are the conversations' plus `$24`.

### The script re-encoded

A code is a font's own index, so the same bytes read against the main font
spell something else entirely. Two kinds of byte survive the remap
untouched:

* **codes 1 to 11**, which the engine dispatches through `JMP ($DA25,X)` and
  never draws, and which are the same numbers in every script; and
* **the byte after `{08}`, `{09}` and `{0a}`**, which is that code's
  parameter. The three handlers read it and subtract `#$000C` —

        00:D9C5  picture   LDA $7F0040,X : AND #$00FF : SEC : SBC #$000C : ASL
        00:D9DE  portrait  ... SBC #$000C : TAX : LDA $00D9FD,X -> $1BFE
        00:DA01  event     ... SBC #$000C : ASL : ORA #$8000

  `$0C` being where the digits sit in the three conversation fonts, which is
  why a parameter shows as the digit it means. It is a number, not a letter,
  so it is copied byte for byte and `tools/comm_editor.py` writes it as `{0d}`
  rather than as whatever letter the main font puts at `$0D`. The three
  immediates stay as they are: bank `$00` is shared.

### The linear layout: `engine`, `switch`, `seek`

**Three quarters of the stock buffer is padding:**

| | bytes | of what |
|---|---|---|
| row 0 | 64 | a tile table: the wait handler draws its blinking arrow from entry 3 |
| 128 odd rows | 8192 | the blank upper halves of each line |
| attribute bytes | 4064 | every second byte, always `$20` |
| **text** | **4064** | **a quarter of 16384** |

The buffer cannot grow: `$7F:4000`-`$7F:7FFF` is occupied during a
conversation -- the communication screen's own tilemap work area, attribute
bytes `$34`, `$3E` and `$3F` in 16- and 48-byte runs (the victory's script
sits there only on its own screen) -- and `$7F:8000` up is the isometric
projection buffer. So the room comes from density: one byte a character in the
same 16 KB is **16384 characters**, and the packed block shrinks from 5832
bytes to 3288.

`tools/linear_engine.py` is that engine, written as source and assembled by
`tools/asm65816.py` into the free bytes at `$00:DD19` -- the same bank as the
handlers, so every jump stays bank-local. It is the stock engine with four
differences and no others:

| | stock | linear |
|---|---|---|
| the script byte | `$7F0040,X`, `AND #$03FF` | `$7F0000,X`, `AND #$00FF` |
| the upper tile | `$7F0000,X`, the blank row above | the constant `$2000` |
| the blinking arrow | entry 3 of row 0 | in the engine, tile `$2027` |
| the step | `+2`, `+$40` again at a row's end | `+1` |

`$00:DA20` is not copied -- the new dispatch table points straight at the
stock handler -- and neither is the face table at `$00:D9FD`.

**The wait handler's store keeps its neighbour.** It turns the `{03}` it is
waiting on into a `{02}` when the button comes, so the next call scrolls the
box. With one byte a character, the stock 16-bit `STA $7F0000,X` would
overwrite the *next* character -- a `{04}` or an `{08}` -- so the linear
engine reads both bytes, keeps the high one, and stores the pair back.
`src/mm_message.c` checks the invariant: the engine may change its buffer in
exactly one way, `{03}` to `{02}`, and the buffer is compared against the
script the host loaded once every sixty calls.

**Every address comes from the assembler.** `tools/linear_engine.py` emits the
cfg roots and the `indirect_dispatch` line from the labels it resolved, into a
marked block `tools/build_unified.py` rewrites on every build; the
`JMP (table,X)` has a label of its own. A root written by hand drifts as soon
as an instruction is added before it, and a root that decodes into the middle
of an instruction proves nothing and takes the bodies that depended on it down
quietly.

**The communication screen** is ten phases dispatched by `JMP ($B8BE,X)` at
`$03:B8B7`, and two of them drive the engine; one more seeks:

| phase | at | what it does |
|---|---|---|
| 3 | `$03:BA56` -> `$BA75` | types the opening text |
| 4 | `$03:BA8A` -> `$BA90` | seeks: `STA $1BF0` from the table |
| 6 | `$03:BB86` -> `$BBB0` | types on, after a picture has gone up |

Phase 6 is where a conversation spends most of its life. After the
`victory` and `ending` steps every `JSL` into a message engine reaches the
linear one:

    $03:A183  JSL $00DD37  the victory
    $03:BA7F  JSL $00DD37  the communication
    $03:BBB0  JSL $00DD37  the communication
    $03:BFA4  JSL $00DD37  the ending

**Everything written as a cursor moves with it.**

*The scene table.* A conversation is not replayed from its start: `$03:BAA2`
stores a cursor into `$1BF0` from a table read at **two** bases --
`$03:BADF` indexes `$BB0D` by the stage number, `$03:BB09` indexes `$BB35` by
a stage-and-outcome value. One run of 43 words from `$03:BB0D` to `$03:BB62`,
twenty for the stages and twenty-three for the rest; the conversion starts at
`$BB0D`, stage 0's entry, which is the enemy's first reply.

*The mouth.* `$03:BA56` picks sprite `$0277` or `$0279` off the frame counter
so the speaker's lips move, but only while the cursor is inside a window
written as two cursors:

    03:BA59  LDX $1BF0
    03:BA5C  CPX #$006C      character 22
    03:BA64  CPX #$014E      character 71

Converted, the window is characters 22 to 70 --
`COMMANDER,WE HAVE A COMMUNICATION FROM THE ENEMY.`

Those are all of them: `$1BF0` is read by six sites in the engine and exactly
one outside it (`$03:BA59`), and written by five, of which the ending's and
the victory's belong to their own steps.

### `victory`

The narration that runs under the picture when a stage is won -- **entry N is
the victory text for level N+1** -- is the same engine and the same format as
the communication, so its step is that conversion again. Its block
decompresses to `$7F:4000`, so its cursors are `$4000`-based, and the engine's
long read of `$7F0000 + X` lands there without being told. **Its script never
uses `{03}`**, so its font keeping the arrow at `$03` (where the main font has
it at `$27`) never matters. A block's layout follows from the engine its own
screen calls (`$03:BA7F` for the chat, `$03:A183` for this one), in
`comm_editor` and `cursor_audit` alike.

### `ending`

The block [ROM_MAP.md](ROM_MAP.md) calls the ending is Zorguef's last words,
after the last battle and before the credits -- the screen at `$03:BFA4`. The
credit roll itself is mode 23, scrolling text with no message engine behind
it. There is no scene table: `$03:BF76` sets the cursor once, `LDA #$4840`,
and the script runs to its end, so the step is the call site, that one
immediate, and the block. `$4840` is character 0 only if the base is
**`$4800`**, which is where the block lands. It never uses `{03}` either; the
codes it uses are `{01} {02} {04} {05} {06} {07} {08} {09} {0a}`, 536
characters in a 4096-byte buffer.

### `bowman` — his engine switched off

Bowman has **his own engine**, at `$00:AACA`, and it reads his script straight
out of ROM:

    00:AACD  LDX $8A                 his cursor -- not $1BF0
    00:AACF  LDA $2DD000,X           the control row
    00:AAD3  CMP $2DD060             >= $25? a control glyph
    00:AAD9  CMP $2DD07E             <= $30?
    00:AAFD  LDA $2DD040,X           the glyph row, the same +$40 on
    00:AAF3  LDA $8F / DEC $8F       his own typing delay
    00:AEA5  CMP $002143 / STA ...   his own copy of the mouth write

No WRAM buffer, no decompression, no `$1BF0`, and no `JSL` into the message
engine. His block carries its own index table in the two rows before the
script, and his engine reads its thresholds out of it:

    $2D:D000  00 01 02 ... 24        blank, the digits, the bold letters
    $2D:D060  25 26 27 28 29 2A 2B 2C 2D 2E 2F 30 30 30 30 30
    $2D:D080  the script begins

`$00:AACA` is entry 7 of a `ptrcall` dispatch at `$00:A649`, and the emitter
calls every target named in that cfg line directly by C symbol, so the
native-body seam (below) never sees it. The `bowman` step therefore points
that entry at `Bowman_TextTrampoline` (`$00:DF00`), which only records the
request and returns:

    PHP            keep the caller's widths
    SEP #$20
    LDA #$01
    STA $7E1BE0    long, so the caller's DB does not matter
    PLP
    RTS

The screen still asks at its own rate and in its own phases -- 736 times in
800 frames on the briefing -- and the host answers those requests. With
`MM_BOWMAN` unset the host hooks his own engine back into the slot at
`$00:A65C`, so the stock briefing runs unchanged.

## The engine in the host

`patches/0005` adds `RecompSetNativeBody(pc24, fn)`: a C function registered at
a routine's own address, consulted before the generated table.
`src/mm_message.c` registers one at `$00:DD37` when `MM_SCRIPT=<file>` or
`MM_MSG_NATIVE=1` is set, and `MmMessageStep` runs the linear engine in C --
all eleven control codes and the drawing path, bit for bit the same as the
65816 it stands in for:

    fixture mid-conversation   400/1400/2000 frames   IDENTICAL   2000/2000 native
    fixture before a COM       400/1400/2000 frames   IDENTICAL   1907/1907 native
    fixture on the old damage  400/1400/2000 frames   IDENTICAL   2000/2000 native
    fixture before Bowman      400/1400/2000 frames   IDENTICAL

Three things make that exact without anything written by hand:

**The return contract.** `tools/gen_native_shell.py` takes the generated body
and keeps its prologue and its return epilogue exactly as the emitter produced
them -- eight exits for a body ending in `RTL`. It replaces one line: the call
to the compiled callee becomes `_r = MmMessageStep(cpu)`. The C body stands
where the compiled one stood, so a path does not return through a contract of
its own: it leaves the CPU as the 65816 would, and all that is left of the
body's `RTS` is popping the two bytes the shell pushed. Its `#include` block
is taken from the generated file too.

**The cycle charges.** The same tool reads the emitter's own per-block charges
out of the generated C -- 39 blocks, including the stock handler the dispatch
reuses where it stands -- and writes them as a table. A native body that
charges differently moves the frame boundary, and the bit-exact comparison
stops being available. An address the table does not know is reported loudly
rather than charged as zero; the extra cycle of a taken branch is an edge cost
the block table cannot hold, and the comparison is what checks it.

**The labels.** Block starts, the point each `JSL` and `JSR` returns to, the
arrow, the cfg roots: `tools/linear_engine.py` emits them as constants.

Both derived headers are rebuilt by `tools/regen.sh --tier unified`, so a
change upstream shows up as a changed shell rather than as a bug.

**What the host adds is the script.** `MM_SCRIPT=<file>`, a stream from
`tools/comm_editor.py stream`, is written into `$7F:0000` when a conversation
opens, so the text can be changed and seen without rebuilding a ROM or
repacking anything. `MM_VICTORY=<file>` does the same for the victory text:
`$03:A183` is a direct call to the compiled body, so the frame loop writes the
buffer instead when what is in `$7F:4000` is not what the host holds -- safe
because the victory script never uses `{03}`, so the engine never writes into
that buffer. Handing it a changed line, the screen types that line in place of
the ROM's.

### Bowman in the host

`MM_BOWMAN=1` has the host draw his briefing from his ROM grid;
`MM_BOWMAN=<file>` from a stream (`comm_editor.py stream --block bowman`).
**This is a replacement, not a reimplementation**: his engine dispatches on
the control byte's *range*, reads ROM, and keeps its cursor in `$8A` and its
delay in `$8F`, so the host's C cannot be bit-for-bit his 65816.

His format is the communication's -- an upper and a lower entry per
character -- with the control codes in the upper row and offset by `$24`.
Census of his 5088 cells: 4155 carry text with a control byte of `$00`, 344
carry a control byte `$25`-`$2F`, none a control below `$25`. What the codes do,
from `$00:AA19`:

| his | the effect | ours |
|---|---|---|
| `$25` | `JSR $AC61` -- the next row | `{01}` |
| `$26` | `$8C = ($8C & $FFE0) + $44`, six `$AC2D`, `$84 = 9` | — |
| `$27` | `$88 = 2`, `$84 = 8` | like `{03}`, waits |
| `$28` | `$84 = $0B` | like `{04}`, ends |
| `$29` `$2A` `$2B` | `$8E` = `$12` / `$09` / `$02` | `{05}` `{06}` `{07}` -- the same three values |
| `$2C`-`$2F` | `$86 = (glyph-1) + (code-$2C)*10`, `$84 = $0A` | four banks of one forty-value event |

Every code writes his screen's own state -- `$84`, `$88`, `$8E`, `$86` -- so
the host's descriptor carries effects, not just addresses. Four of his helpers
are called where he called them, through the same `JSR` framing the C engine
uses: `$00:AC61` for a line break, `$00:AC2D` six times for the re-home,
`$00:AEA5` for the mouth, and `$00:ABB4` / `$00:ACCB` / `$00:ABCB` at the end
of every call.

**The stream.** His codes map by `control - $24` into the one-byte stream, and
the four event banks collapse onto `{08}` with the number their handler
computes behind it. In one row the rule is the engine's own -- **1 to 11 are
codes, everything else is a character** -- and his script satisfies it,
because its text bytes are all `$0B` or more and the only bytes below are the
thirty parameters. The stream converts back to his 5088 cells exactly
(5118 bytes against the grid's 20352). His cursor counts cells -- `+2` a
cell, `+$40` again at a row end, with a wrap from `$3000` to `$B000` where his
script runs into the next bank -- so the host maps it:

    base  = cursor < $3000 ? $0080 : $B000
    index = (off >> 7) * 32 + ((off & $7F) >> 1)   [+ 3040 past the wrap]

checked against the walk for all 5088 cells. `$8A` keeps its meaning; two
hundred sites across the program banks use it as scratch.

**How close it is.** His own engine and the host's, from the same save state
with the same input, compared by `tools/frame_diff.py` (which fails on one
flipped byte in one frame):

    9 of 9 shared frame(s) pixel-identical   his ROM grid / the host's C
    9 of 9 shared frame(s) pixel-identical   his ROM grid / the converted file

Weaker than the hash -- internal state may legitimately differ, and a cycle
difference that shows as a stutter elsewhere would pass -- but frame-exact
over 900 frames with input.

## What is checked, every build

`tools/cursor_audit.py` runs three enumerations:

1. **Every instruction whose operand is `$1BF0`** -- thirteen in the stock
   ROM, each named. This is what the mouth window (`$03:BA59`) hides in.
2. **Every base in the program banks that indexes the scene table**, scanned
   wider than the run being converted, because a base *below* it is exactly
   the failure to catch. `$03:BAE4` indexes from `$BB0D`, `$03:BB09` from
   `$BB35`.
3. **Every call into a message engine, and whose screen it is a phase of.**
   A call inside `$03:B8D2`-`$03:BD01` that still reaches `$00:D8BF` is an
   error; phase 6 touches the cursor nowhere and is found only this way.

And one survey: every long access to `$7F0000`/`$7F0040` in the program banks.
Thirty-four, of which the two engines hold fourteen. The rest belong to other
screens; `$00:9C8D` looks four tilemap entries up at `$7F0040 + 2*byte` for
`$00:9B92`, `$00:9B9F`, `$00:9BA2`, `$00:9EAF`, `$03:9BFD` and `$03:9C0E`, none
of them a phase of the communication. Nothing inside `$03:B8D2`-`$03:BD01`
touches the buffer, and the audit fails if that ever changes. `$00:D87C`,
just before the engine, is a block fill (`MVN $7F,$7F`): it clears the
buffer and does not read it.

### How it is proved

`tools/msg_engine.py` models both engines against the disassembly, lays the
same script out both ways, and runs them side by side:

    chat: 191 scene(s), 9493 event(s) compared
    the linear engine draws exactly what the stock engine draws.
      4060 characters of script
      as a tilemap: 16384 bytes,   144 of them free
      linear      : 16384 bytes, 12324 of them free

An event is a draw with its tilemap entry and VRAM address, a line break, a
scroll, a wait, a picture. All three conversations pass -- the victory's 7666
events and the ending's 1303 as well.

`tools/asm65816.py` is checked the same way: it assembles the *stock* engine
from source and the result is byte-for-byte `$00:D8BF` in the ROM, all 114
bytes, every label on the address the disassembly gives it.

On the screen, the victory text on a stage won by playing, before the
conversion against after, same input: 6 of 8 shared frames pixel-identical,
and the two that differ differ in one character cell of the text box (6x7
pixels) -- the linear engine steps `+1` where the stock one stepped `+2` and a
row, so the typing arrives a hair differently. The same text, the same layout,
the same events; not bit-exact, and not meant to be.

## Room left

| script | characters | buffer | packed |
|---|---|---|---|
| chat | 4060 | 16384, 12324 free | 3288 of 5832 |
| victory | 4064 | 16384 | 3416 of 5581 |
| ending | 536 | 4096, 3560 free | 529 of 850 |

## Which screen uses which engine

`MM_MSG_PROBE=1` registers a counting body on the stock engine at `$00:D8BF`
and remembers every mode `$80` it is called from; across every fixture it is
never called.

| screen | mode `$80` | engine |
|---|---|---|
| briefing / Bowman | `$04` | his own, `$00:AACA`, cursor `$8A` -- or the host |
| enemy communication | `$05` | the linear engine, `$03:BA7F` / `$03:BBB0` -- or the host |
| victory text | `$10` | the linear engine, `$03:A183` |
| the ending | `$10` | the linear engine, `$03:BFA4` |
| intro | `$02` | none -- 7000 frames, `$1BF0` never moves; its text is graphics |
| credits | `$17` | none -- 2400 frames, neither engine called |

## Where the four scripts stand

| | engine | script | checked against |
|---|---|---|---|
| enemy communication | linear; in C in the host | file (`MM_SCRIPT`) | bit-for-bit, three fixtures |
| victory text | linear | file (`MM_VICTORY`) | 7666 events; 6 of 8 frames, one character cell apart |
| Bowman | his own; or the host's C | file (`MM_BOWMAN`) | 9 of 9 frames pixel-identical |
| ending | linear | ROM | 1303 events; read back word for word on every build |
