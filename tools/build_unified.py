#!/usr/bin/env python3
"""Build the unified tier's ROM: the original, with the message work patched in.

The third tier (recomp-unified/, src/gen-unified/, MetalMarinesUnifiedAOTHost)
exists so the message engine can be rebuilt without disturbing either of the
two tiers that are known to work. Its ROM is *this* ROM -- the original with a
handful of bytes changed -- so unlike the Enhanced hack it keeps every root in
recomp/, and only the code this script adds needs declaring.

    python tools/build_unified.py --rom metalmarines.sfc -o metalmarines_unified.sfc

Each step checks what it is about to overwrite and refuses if it is not what it
expects, so running this against the wrong ROM produces no ROM at all rather
than a broken one. Nothing here is committed with a ROM: the output is yours,
from your own copy.

**Steps, in order.** A **code** step changes what the recompiler sees and needs
a regeneration into src/gen-unified (`bash tools/regen.sh --tier unified`); a
**data** step does not, because the host reads the ROM's data at runtime.

    1. font    code   enemy communication draws from the main font
    2. glyphs  data   the ten digits and `?` into the main font's filler
    3. engine  code   the linear message engine, at $00:DD19
    4. switch  code   the communication calls it, and starts at character 0
    5. seek    data   the scene table, from cursors to character numbers
    6. script  data   the script itself, one byte a character
    7. victory code+data  the victory texts onto the same engine
    8. ending  code+data  Zorguef's last words, likewise
    9. bowman  code   his engine off, so the host can draw his briefing
   10. camera  code   the map cursor may use the whole picture

Steps 3 to 6 are one change in four places and have to be applied together:
the engine, the two call sites that reach it, the table of where each scene
starts, and the script in the layout it now expects.

Step 10 is the only one that is not about text. It is here because it is the
same kind of change -- a few ROM bytes, checked against what they overwrite --
and because the tier already exists to carry them.
"""
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import unify_font
import comm_editor as ce
import linear_engine
import wide_camera
import sprite_stream
import cursor_audit

ENGINE_AT = 0x00DD19                 # file 0x005D19: 8871 free bytes in bank $00
# The communication screen has ten phases, dispatched by `JMP ($B8BE,X)` at
# $03:B8B7, and *two* of them drive the engine: phase 3 types the text, phase
# 6 does it again after a picture has gone up. Both have to be switched --
# one of them left behind reads the new layout with the old engine.
CALL_SITES = (0x01BA7F, 0x01BBB0)    # $03:BA7F (phase 3), $03:BBB0 (phase 6)
CALL_WAS = bytes((0x22, 0xBF, 0xD8, 0x00))          # JSL $00D8BF
START_SITE = 0x01B916                # $03:B916, where the cursor is first set
START_WAS = bytes((0xA9, 0x40, 0x00))               # LDA #$0040
SEEK_FROM, SEEK_TO = 0x01BB0D, 0x01BB63             # $03:BB0D-$03:BB62
# $03:BA5C and $03:BA64: the mouth moves while the cursor is between these.
MOUTH = ((0x01BA5C, bytes((0xE0, 0x6C, 0x00))),     # CPX #$006C
         (0x01BA64, bytes((0xE0, 0x4E, 0x01))))     # CPX #$014E


def rom_off(bank, address):
    return bank * 0x8000 + (address - 0x8000)


def write_cfg_block(begin, end, block):
    """Replace one generated block in recomp-unified/bank00.cfg, or append it.

    Every address in such a block moves whenever the code ahead of it changes
    size, which is how seven hand-written roots once came to point into the
    middle of instructions. Nothing here is typed by hand."""
    cfg_path = os.path.join("recomp-unified", "bank00.cfg")
    cfg = open(cfg_path, encoding="utf-8").read()
    if begin in cfg and end in cfg:
        cfg = cfg[:cfg.index(begin)] + block + cfg[cfg.index(end) + len(end) + 1:]
    else:
        cfg = cfg.rstrip(chr(10)) + chr(10) * 2 + block
    with open(cfg_path, "w", encoding="utf-8", newline=chr(10)) as f:
        f.write(cfg)


def step_font(rom, stock):
    """code -- point the chat font's loader at the main font."""
    return unify_font.apply(rom)


def step_glyphs(rom, stock):
    """data -- draw the digits and `?` into the main font's filler slots.

    Measured glyph by glyph, the two fonts are the same typeface: 43 of the
    54 characters the chat font can print are in the main font already, bit
    for bit, and none of the rest differ. What is missing is the ten digits
    and the question mark -- the digits only *look* missing, because they sit
    at $01-$0A where the engine reads any code as a control code, so they are
    unreachable rather than absent. Both are copied into filler slots where
    they can be addressed, the digits from the main font itself and `?` from
    the chat font, so the added glyphs are the game's own."""
    chat = ce.block_font(stock, ce.BY_NAME["chat"])
    wrote = []
    for code, ch in sorted(ce.UNIFIED_EXTRA.items()):
        if ch.isdigit():
            src = bytes(rom[ce.FONT + (0x01 + int(ch)) * 16:][:16])
        else:
            src = bytes(chat[QUESTION])
        at = ce.FONT + code * 16
        if any(b != 0xFF for b in rom[at:at + 16]) and bytes(rom[at:at + 16]) != src:
            raise SystemExit("build_unified: font slot $%02X is not filler "
                             "and is not the glyph this would write" % code)
        rom[at:at + 16] = src
        wrote.append(code)
    return "main font $%02X-$%02X: %s" % (
        wrote[0], wrote[-1], "".join(ce.UNIFIED_EXTRA[c] for c in wrote))


# `?` in the chat font. Its alphabet is first-use ordered, so the code is a
# position in that order, not a character set: block_table says which.
QUESTION = next(c for c, ch in
                ce.block_table(ce.BY_NAME["chat"]["tail"]).items() if ch == "?")


def step_engine(rom, stock):
    """code -- assemble the linear engine into bank $00's free space.

    A character costs four bytes in the stock layout: two for its tilemap
    entry, two for the blank upper half above it, and half of each is the
    attribute $20 repeated. One byte a character is a quarter of that, which
    is where the room for more messages comes from. tools/msg_engine.py
    models both engines and proves they draw the same thing."""
    arrow = ce.index_row(rom, ce.BY_NAME["chat"])[3]
    code, labels = linear_engine.build(ENGINE_AT, arrow)
    at = rom_off(ENGINE_AT >> 16, ENGINE_AT & 0xFFFF)
    if any(b != 0xFF for b in rom[at:at + len(code)]):
        raise SystemExit("build_unified: $%06X is not free for the engine"
                         % ENGINE_AT)
    rom[at:at + len(code)] = code
    step_engine.entry = labels["entry"]
    step_engine.end = ENGINE_AT + len(code)

    # The cfg the recompiler reads has to say where these actually are.
    # Hand-written, it goes wrong with the first edit of the engine: roots
    # point short, into the middle of instructions, and the tier loses
    # compiled variants including the entry's own body -- quietly, because a
    # root that decodes to nonsense is not an error, it just proves nothing.
    write_cfg_block(linear_engine.CFG_BEGIN, linear_engine.CFG_END,
                    linear_engine.cfg_block(labels))

    # And the same addresses as C constants, for the paths the host takes
    # over (src/mm_message.c). Generated output, beside the rest of it.
    gen = os.path.join("src", "gen-unified")
    if os.path.isdir(gen):
        with open(os.path.join(gen, "mm_native_labels.h"), "w",
                  encoding="utf-8", newline=chr(10)) as f:
            f.write(linear_engine.labels_header(labels))
    return ("%d bytes at $%02X:%04X, entry $%04X, arrow tile $%04X"
            % (len(code), ENGINE_AT >> 16, ENGINE_AT & 0xFFFF,
               labels["entry"] & 0xFFFF, 0x2000 | arrow))


def step_switch(rom, stock):
    """code -- the enemy communication calls the new engine, from character 0.

    Two sites, and only these two: the per-frame call at $03:BA7F, and the
    $03:B916 that sets the cursor when the screen opens. Every other screen
    keeps calling $00:D8BF, so Bowman, the victory and the ending are
    untouched and stay on the stock layout."""
    entry = getattr(step_engine, "entry", None)
    if entry is None:
        raise SystemExit("build_unified: the switch step needs the engine step")
    for site in CALL_SITES:
        if bytes(rom[site:site + 4]) != CALL_WAS:
            raise SystemExit("build_unified: $03:%04X is not the JSL this "
                             "expects" % (0x8000 + site % 0x8000))
    if bytes(rom[START_SITE:START_SITE + 3]) != START_WAS:
        raise SystemExit("build_unified: $03:B916 is not LDA #$0040")
    for at, want in MOUTH:
        if bytes(rom[at:at + 3]) != want:
            raise SystemExit("build_unified: $03:%04X is not the CPX this "
                             "expects" % (0x8000 + at % 0x8000))
    for site in CALL_SITES:
        rom[site:site + 4] = bytes((0x22, entry & 0xFF,
                                    (entry >> 8) & 0xFF, entry >> 16))
    rom[START_SITE:START_SITE + 3] = bytes((0xA9, 0x00, 0x00))
    # The portrait's mouth moves while the cursor is inside a window, and the
    # window is written as two cursors ($03:BA56 picks sprite $0277 or $0279
    # by the frame counter, but only between them). They are positions in the
    # old layout like any other, so they divide down like any other -- left
    # alone, the first speaker talks with his mouth shut.
    mouths = []
    for at, want in MOUTH:
        n = cursor_to_character(want[1] | (want[2] << 8))
        rom[at + 1], rom[at + 2] = n & 0xFF, (n >> 8) & 0xFF
        mouths.append(n)
    return ("%s JSL $%06X;  $03:B916 LDA #$0000;  mouth window "
            "characters %d..%d"
            % (" and ".join("$03:%04X" % (0x8000 + s % 0x8000)
                            for s in CALL_SITES),
               entry, mouths[0], mouths[1] - 1))


# The victory text -- one per level, the narration that runs under the picture
# when a stage is won. Its block decompresses to $7F:4000, which is why its
# cursors are $4000-based, and the engine's long read of $7F0000+X lands there
# on its own.
VICTORY_CALL = 0x01A183      # $03:A183, its per-frame JSL
VICTORY_SEEK = (0x01A15D, 0x01A183)   # 19 entries, one a level
VICTORY_BASE = 0x4000


def step_victory(rom, stock):
    """code+data -- the victory texts, onto the same engine as the chat.

    Same engine, same format, its own font -- so unlike Bowman this is the
    chat's conversion again and not a special case: the call site, the table
    of where each level's text starts, and the script itself.

    Its script never uses {03}, so the blinking arrow -- the one thing that
    would have needed to differ per screen, because its font keeps the arrow
    at $03 where the main font has it at $27 -- never comes up."""
    entry = getattr(step_engine, "entry", None)
    if entry is None:
        raise SystemExit("build_unified: the victory step needs the engine step")
    if bytes(rom[VICTORY_CALL:VICTORY_CALL + 4]) != CALL_WAS:
        raise SystemExit("build_unified: $03:A183 is not the JSL this expects")
    rom[VICTORY_CALL:VICTORY_CALL + 4] = bytes((0x22, entry & 0xFF,
                                                (entry >> 8) & 0xFF, entry >> 16))

    lo, hi = VICTORY_SEEK
    words = [rom[a] | (rom[a + 1] << 8) for a in range(lo, hi, 2)]
    out = [VICTORY_BASE + cursor_to_character(w, VICTORY_BASE) for w in words]
    for i, v in enumerate(out):
        rom[lo + i * 2] = v & 0xFF
        rom[lo + i * 2 + 1] = (v >> 8) & 0xFF

    block = ce.BY_NAME["victory"]
    codes = ce.block_codes(stock, block)
    ce.note_format(rom)
    packed = ce.compress_lz(ce.buffer_from_codes(block, codes, rom))
    moved = ce.place(rom, block, packed)
    return ("$03:A183 JSL $%06X;  %d level starts $%04X..$%04X -> $%04X..$%04X;"
            "%s         %d characters, packed to %d of %d%s"
            % (entry, len(out), words[0], words[-1], out[0], out[-1], chr(10),
               len(codes), len(packed), block["slot"],
               "" if moved is None else ", RELOCATED to %06X" % moved))


# Zorguef's last words, after the last battle and before the credits. The
# block ROM_MAP calls "the ending" is this conversation, not the credit roll:
# mode 23 scrolls its text with no engine at all and $1BF0 never moves there.
# This screen is $03:BFA4, and from save state 5 its cursor starts walking at
# frame 88 -- so the fourth script is reachable after all.
ENDING_CALL = 0x01BFA4       # $03:BFA4, its per-frame JSL
ENDING_START = 0x01BF76      # $03:BF76, LDA #$4840 -- the only cursor it sets
ENDING_START_WAS = bytes((0xA9, 0x40, 0x48))
ENDING_BASE = 0x4800         # where its block decompresses, from that cursor


def step_ending(rom, stock):
    """code+data -- Zorguef's last words, onto the same engine as the rest.

    The simplest of the four. There is no scene table: the screen sets the
    cursor once, from an immediate, and the script runs to its end -- so this
    is the call site, that one immediate, and the block.

    Like the victory text and unlike the chat, its script never uses {03}, so
    the blinking arrow does not arise. Its font keeps the arrow at $03 where
    the main font has it at $27, and that difference would have had to be
    carried into the engine per screen; it never comes up because the screen
    never waits for a button."""
    entry = getattr(step_engine, "entry", None)
    if entry is None:
        raise SystemExit("build_unified: the ending step needs the engine step")
    if bytes(rom[ENDING_CALL:ENDING_CALL + 4]) != CALL_WAS:
        raise SystemExit("build_unified: $03:BFA4 is not the JSL this expects")
    if bytes(rom[ENDING_START:ENDING_START + 3]) != ENDING_START_WAS:
        raise SystemExit("build_unified: $03:BF76 is not LDA #$4840")
    rom[ENDING_CALL:ENDING_CALL + 4] = bytes((0x22, entry & 0xFF,
                                              (entry >> 8) & 0xFF, entry >> 16))

    was = ENDING_START_WAS[1] | (ENDING_START_WAS[2] << 8)
    now = ENDING_BASE + cursor_to_character(was, ENDING_BASE)
    rom[ENDING_START + 1] = now & 0xFF
    rom[ENDING_START + 2] = (now >> 8) & 0xFF

    block = ce.BY_NAME["ending"]
    codes = ce.block_codes(stock, block)
    ce.note_format(rom)
    packed = ce.compress_lz(ce.buffer_from_codes(block, codes, rom))
    moved = ce.place(rom, block, packed)
    return ("$03:BFA4 JSL $%06X;  start $%04X -> $%04X (character %d);"
            "%s         %d characters, packed to %d of %d%s"
            % (entry, was, now, now - ENDING_BASE, chr(10),
               len(codes), len(packed), block["slot"],
               "" if moved is None else ", RELOCATED to %06X" % moved))


# The battlefield camera. $00:CE2B is the `SBC #$009C` inside
# Camera_StepTowardCursorX that turns the cursor's cell into the camera the
# game eases toward; 156 is a position in the original 256-pixel view, which
# is why the cursor never leaves it however wide the picture is.
CAMERA_SITE = 0x004E2B       # $00:CE2B
CAMERA_WAS = bytes((0xE9, 0x9C, 0x00))      # SBC #$009C
# And $00:CE8E, the five bytes that ask whether the camera has arrived. The
# answer is what latches $1DC4, and $1DC4 -- not $1DC0 -- is where the cursor
# steps from, so it is the cursor's speed. With the camera standing still
# inside a band there is no arrival to pace it, and the cursor runs twelve
# times too fast.
PACE_SITE = 0x004E8E         # $00:CE8E
PACE_WAS = bytes((0x38, 0xE5, 0x62, 0x05, 0x60))    # SEC / SBC $62 / ORA $60


def step_camera(rom, stock):
    """code -- let the map cursor use the whole picture, not the first 256px.

    Left as it is, the map cursor never reaches the widescreen areas: the
    picture scrolls only within the original view. It is one constant's
    fault. The camera eases toward `cursor_x * 48 - 156` every frame, so the
    cursor is pinned at screen x 156 and the world slides under it -- and
    156 is a position in the original view, so everything the canvas adds is
    scenery the cursor cannot reach.

    tools/wide_camera.py turns that single anchor into a band whose edges the
    host writes once a frame from the canvas it is actually drawing. Both
    edges zero -- a cold WRAM, or a host with no canvas -- collapses the band
    back to the single value and is the stock game exactly."""
    end = getattr(step_engine, "end", None)
    if end is None:
        raise SystemExit("build_unified: the camera step needs the engine step")
    at = rom_off(end >> 16, end & 0xFFFF)
    org = end
    code, labels = wide_camera.build(org)
    if any(b != 0xFF for b in rom[at:at + len(code)]):
        raise SystemExit("build_unified: $%06X is not free for the camera patch"
                         % org)
    rom[at:at + len(code)] = code
    step_camera.end = org + len(code)
    if bytes(rom[CAMERA_SITE:CAMERA_SITE + 3]) != CAMERA_WAS:
        raise SystemExit("build_unified: $00:CE2B is not SBC #$009C")
    target = labels["camx"] & 0xFFFF
    rom[CAMERA_SITE:CAMERA_SITE + 3] = bytes((0x20, target & 0xFF, target >> 8))
    if bytes(rom[PACE_SITE:PACE_SITE + 5]) != PACE_WAS:
        raise SystemExit("build_unified: $00:CE8E is not SEC / SBC $62 / ORA $60")
    pace = labels["pace"] & 0xFFFF
    rom[PACE_SITE:PACE_SITE + 5] = bytes((0x20, pace & 0xFF, pace >> 8,
                                          0xEA, 0xEA))
    write_cfg_block(wide_camera.CFG_BEGIN, wide_camera.CFG_END,
                    wide_camera.cfg_block(labels))
    return ("%d bytes at $%02X:%04X;  $00:CE2B -> JSR $%04X, $00:CE8E -> "
            "JSR $%04X;%s         band edges $7E:%04X right, $7E:%04X left, "
            "pacer $7E:%04X"
            % (len(code), org >> 16, org & 0xFFFF, target, pace, chr(10),
               wide_camera.RIGHT, wide_camera.LEFT, wide_camera.TICK))


def cursor_to_character(c, base=0x0000):
    """Where a stock cursor points, as a character number.

    The cursor walks the *blank* rows and reads the text from the row `$40`
    below, stepping `+2` and `+$40` again at a row's end (`$00:D91E`). So the
    row `c >> 6` is odd, the column is the rest, and the character number is
    the index `block_codes` would have it at."""
    off = (c - base) & 0xFFFF
    row, col = off >> 6, (off & 0x3E) >> 1
    if row % 2 != 1 or (c & 1) or col >= 32:
        raise ValueError("$%04X is not a script cursor" % c)
    return (row - 1) // 2 * 32 + col


def step_seek(rom, stock):
    """data -- the scene table, from cursors to character numbers.

    A conversation is not replayed from its start: `$03:BB09` reads a table
    of cursors and `$03:BAA2` stores one into `$1BF0`, so each scene begins
    where its own entry says. Those entries are positions in the old layout,
    and every one of them has to be divided down into the new one."""
    words = [rom[a] | (rom[a + 1] << 8) for a in range(SEEK_FROM, SEEK_TO, 2)]
    out = [cursor_to_character(w) for w in words]     # raises on anything else
    for i, v in enumerate(out):
        rom[SEEK_FROM + i * 2] = v & 0xFF
        rom[SEEK_FROM + i * 2 + 1] = (v >> 8) & 0xFF
    return ("%d scene starts, $%04X..$%04X -> character %d..%d"
            % (len(out), words[0], words[-1], out[0], out[-1]))


def step_script(rom, stock):
    """data -- the script itself, one byte a character.

    The codes are a font's own indices, so the same bytes read against the
    main font spell something else entirely. Two kinds of byte must survive
    the remap untouched:

      * codes 1 to 11, which the engine dispatches and never draws, and which
        are the same numbers in every script; and
      * the byte after {08}, {09} and {0a}, which is that code's *parameter*
        -- which picture, which portrait -- and is read as a number, not
        printed. Re-encoding it as a character would change the number.

    Everything else is looked up as a character in the chat font and written
    back as whatever code the main font puts it at. The result is laid out
    linearly, because by this point the ROM calls the linear engine."""
    block = ce.BY_NAME["chat"]
    old_table = ce.block_table(block["tail"])
    new_rev = ce.reverse(ce.unified_table(rom))
    codes = ce.block_codes(stock, block)      # the stock ROM: still a tilemap

    out, takes_parameter = [], False
    for code in codes:
        if takes_parameter:
            out.append(code)
            takes_parameter = False
            continue
        if 1 <= code <= 11:
            out.append(code)
            takes_parameter = code in (0x08, 0x09, 0x0A)
            continue
        ch = old_table.get(code)
        if ch is None:
            raise SystemExit("build_unified: chat code $%02X has no character "
                             "in the chat font" % code)
        if ch not in new_rev:
            raise SystemExit("build_unified: the main font has no %r -- run "
                             "the glyphs step first" % ch)
        out.append(new_rev[ch])

    ce.note_format(rom)                       # linear now, if the switch ran
    packed = ce.compress_lz(ce.buffer_from_codes(block, out, rom))
    moved = ce.place(rom, block, packed)
    changed = sum(1 for a, b in zip(codes, out) if a != b)
    return ("%d of %d codes remapped, %d characters in a %d-byte buffer, "
            "packed to %d of %d%s"
            % (changed, len(codes), len(out), ce.capacity(block),
               len(packed), block["slot"],
               "" if moved is None else ", RELOCATED to %06X" % moved))


BOWMAN_SLOT = 0x00A65C       # entry 7 of the ptrcall table at $00:A649
BOWMAN_ENGINE = 0xAACA       # his own text engine
BOWMAN_TRAMP = 0xDF00        # free space in the same bank
BOWMAN_FLAG = 0x1BE0         # a free WRAM byte, measured, below $1BF0


def step_bowman(rom, stock):
    """code -- switch Bowman's own engine off, so the host can draw him.

    His engine is entry 7 of a `ptrcall` dispatch, and every target named in
    the cfg becomes a direct call to its compiled body -- which a native
    override never sees, because nothing looks the address up. A probe
    registered at `$00:AACA` counts zero while `$8A` demonstrably advances,
    and a trampoline does not help: the emitter inlines a three-byte `JMP`
    into the calling body and calls that directly too.

    So his engine is switched off at the table instead, and the host draws
    the briefing itself. That is a behaviour change, not a reimplementation,
    and it is deliberate -- see docs/UNIFIED.md."""
    at = rom_off(BOWMAN_SLOT >> 16, BOWMAN_SLOT & 0xFFFF)
    have = rom[at] | (rom[at + 1] << 8)
    if have != BOWMAN_ENGINE:
        raise SystemExit("build_unified: $00:A65C is $%04X, not Bowman's "
                         "engine" % have)
    tr = rom_off(0x00, BOWMAN_TRAMP)
    if any(b != 0xFF for b in rom[tr:tr + 16]):
        raise SystemExit("build_unified: $00:DF00 is not free")
    # Not a jump: his engine is switched off and the host draws his briefing
    # instead (src/mm_message.c). A JMP here would not help: the emitter
    # inlines the jump and calls the result directly, so an override cannot
    # reach it either way.
    #
    # What the trampoline does instead is *say* that the screen asked for a
    # character, by setting a byte the host watches. That matters: the screen
    # asks at its own rate and only in its own phases, so a host that typed
    # every frame would type at the wrong speed and in the wrong places.
    #
    #   PHP            keep the caller's widths -- an immediate whose size
    #   SEP #$20       depends on M is the classic way to break a patch
    #   LDA #$01
    #   STA $7E1BE0    long, so the caller's DB does not matter
    #   PLP
    #   RTS
    rom[tr:tr + 11] = bytes((0x08, 0xE2, 0x20, 0xA9, 0x01,
                             0x8F, BOWMAN_FLAG & 0xFF, (BOWMAN_FLAG >> 8) & 0xFF,
                             0x7E, 0x28, 0x60))
    rom[at] = BOWMAN_TRAMP & 0xFF
    rom[at + 1] = BOWMAN_TRAMP >> 8
    step_bowman.end = BOWMAN_TRAMP + 11
    return ("$00:A65C $%04X -> $%04X: his engine is off and the screen's "
            "request lands in $7E:%04X" % (have, BOWMAN_TRAMP, BOWMAN_FLAG))


def step_sprites(rom, stock):
    """code -- stream a sprite's graphics even when the game has culled it.

    Seen in play: a Metal Marine in the widescreen margins glides instead of
    walking. The walk cycle is not in the tile number -- it is uploaded to
    VRAM once a frame by `$00:9542`, called from `$00:950F`, and every cull
    branch in `Oam_EmitSprite` lands at the tail `$00:951B` long before
    that. So a culled sprite keeps whatever pose VRAM last held, and the
    canvas, which reads VRAM, draws it.

    The cull is right about OAM -- a 9-bit x of 312 wraps to -200 and would
    put the sprite back on the real screen -- so only the upload moves, from
    the middle of the routine to the tail where both paths meet.

    The call at `$00:950F` stays where it is, so an uncelled sprite streams
    exactly as it always did; the tail only catches the ones the cull sent
    past it, and repeats the routine's own test to know which those are.

    What it costs is VRAM bandwidth: `VramQueue_Drain` spends 28 units a
    frame, and uploads for sprites nobody can see now compete with uploads
    for sprites the player is looking at. `MM_WIDE_SPRITES=0` leaves the
    switch at zero, which is how the same save state is differenced with the
    patch and without."""
    after = max(getattr(step_camera, "end", 0), getattr(step_bowman, "end", 0))
    if not after:
        raise SystemExit("build_unified: the sprites step needs the camera "
                         "and bowman steps")
    org = (after + 0x0F) & ~0x0F          # the next sixteen-byte boundary
    code, labels = sprite_stream.build(org)
    at = rom_off(org >> 16, org & 0xFFFF)
    if any(b != 0xFF for b in rom[at:at + len(code)]):
        raise SystemExit("build_unified: $%06X is not free for the sprite stub"
                         % org)
    rom[at:at + len(code)] = code

    tail = rom_off(sprite_stream.TAIL_AT >> 16, sprite_stream.TAIL_AT & 0xFFFF)
    if bytes(rom[tail:tail + 7]) != sprite_stream.TAIL_WAS:
        raise SystemExit("build_unified: $00:951B is not the entry tail")
    entry = labels["stream"] & 0xFFFF
    rom[tail:tail + 7] = bytes((0x4C, entry & 0xFF, entry >> 8)) + bytes((0xEA,)) * 4
    write_cfg_block(sprite_stream.CFG_BEGIN, sprite_stream.CFG_END,
                    sprite_stream.cfg_block(labels))
    return ("%d bytes at $%02X:%04X;  $00:951B -> JMP $%04X, switch $7E:%04X"
            % (len(code), org >> 16, org & 0xFFFF, entry, sprite_stream.SWITCH))


STEPS = [("font", step_font), ("glyphs", step_glyphs),
         ("engine", step_engine), ("switch", step_switch),
         ("seek", step_seek), ("script", step_script),
         ("victory", step_victory), ("ending", step_ending),
         ("bowman", step_bowman), ("camera", step_camera),
         ("sprites", step_sprites)]


def verify(stock, rom):
    """Read the built ROM back the way the game will: its own loader, its own
    decompressor, its own font, its own engine. A rewrite that says the same
    words in a different alphabet and a different layout is the only kind
    worth writing."""
    # All three converted scripts, not just the chat. The ending joining them
    # is what made this worth widening: the first read-back of it came out as
    # scrambled letters, and the bytes in the ROM were right all along --
    # ce.read_block was walking a linear block as though it were a tilemap.
    # A verify that only ever looked at the chat would not have said so.
    for name in ("chat", "victory", "ending"):
        block = ce.BY_NAME[name]
        ce.note_format(stock)
        was = ce.stream_with_parameters(ce.block_codes(stock, block),
                                        ce.block_table(block["tail"]))
        ce.note_format(rom)
        now = ce.read_block(rom, block)
        if was.rstrip() != now.rstrip():
            i = next((i for i, (a, b) in enumerate(zip(was, now)) if a != b),
                     min(len(was), len(now)))
            near = "  was: %s|  now: %s" % (was[max(0, i - 30):i + 30],
                                            now[max(0, i - 30):i + 30])
            return ("the %s script in the built ROM is not what the "
                    "original says, from character %d:" % (name, i) + chr(10) +
                    near.replace("|", chr(10)))

    # Nothing may touch the cursor that this has not accounted for, and the
    # scene table has to be converted from the lowest base anything indexes
    # it by. Both of those were found the expensive way once; from here they
    # are checked on every build.
    bad = cursor_audit.audit(rom, expect_linear=True, quiet=True)
    if bad:
        return "; ".join(bad)

    # Every scene has to start on the character it started on before.
    for a in range(SEEK_FROM, SEEK_TO, 2):
        got = rom[a] | (rom[a + 1] << 8)
        want = cursor_to_character(stock[a] | (stock[a + 1] << 8))
        if got != want:
            return ("the scene start at $03:%04X points at character %d, "
                    "not %d" % (0x8000 + a % 0x8000, got, want))
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--rom", default="metalmarines.sfc")
    ap.add_argument("-o", "--out", default="metalmarines_unified.sfc")
    ap.add_argument("--only", action="append", metavar="STEP",
                    help="run only these steps (default: all of them)")
    ap.add_argument("--list", action="store_true", help="name the steps, "
                    "write nothing")
    args = ap.parse_args()

    if args.list:
        for name, fn in STEPS:
            print("%-8s %s" % (name, (fn.__doc__ or "").strip().split("\n")[0]))
        return 0

    stock = bytearray(open(args.rom, "rb").read())
    rom = bytearray(stock)
    size = len(rom)
    for name, fn in STEPS:
        if args.only and name not in args.only:
            print("%-8s skipped" % name)
            continue
        print("%-8s %s" % (name, fn(rom, stock)))
    if len(rom) != size:
        raise SystemExit("a step changed the ROM's size -- refusing to write")
    # The header checksum, last: the game never reads it, but every other
    # tool that opens the ROM does, and a stale one makes them all complain.
    rom = bytearray(ce.fix_checksum(bytes(rom)))
    if not args.only:
        bad = verify(stock, rom)
        if bad:
            raise SystemExit("build_unified: " + bad)
        print("%-8s chat, victory and ending all read back word for word,%s"
              "         parameters byte for byte, and every scene starts "
              "where it did" % ("verify", chr(10)))
    open(args.out, "wb").write(bytes(rom))
    print("\n%s -> %s (%d bytes)" % (args.rom, args.out, len(rom)))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
