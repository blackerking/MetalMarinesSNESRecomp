#!/usr/bin/env python3
"""Edit everything the game says to the player, and write a ROM.

Four scripts, two very different homes, one editor.

**Three of them are LZ-compressed** and expanded into WRAM bank `$7F` by the
decompressor at `00:DA4B`, which is why nothing turns up searching the ROM
for them (docs/ROM_MAP.md, "Enemy-chat script: SOLVED"):

| | where | expanded | font |
|---|---|---|---|
| `chat` -- the enemy's communications | `0C:974C` | 16 KB | `0e_e652` |
| `victory` -- the between-mission narration | `0C:AE14` | 16 KB | `0e_e404` |
| `ending` -- Zorguef's last words | `0E:D29C` | 4 KB | `08_fdca` |

All three are tilemap: 32 entries a row, attribute `$20`, row 0 the font's
own index table, the odd rows blank, and the script running across the even
rows as **one stream**. A line of dialogue crosses a row boundary mid-word --
`COMMANDER G` ends one row and `ARLAND` starts the next -- so the rows are
storage, not layout, and the line breaks you see on screen are the control
codes inside the text.

The engine walks that stream two bytes at a time and, whenever bit 6 of its
cursor comes up clear, adds another `$40` (`00:D91E`) -- which is exactly how
it steps over the blank odd rows. They are not addressable, so the room is
what it is: **4064 characters** for the two 16 KB scripts, 992 for the
ending.

**The texts are separated into their own entries**, because within that total
each one may be made longer or shorter freely: the stream is laid out again
from scratch on every build, so a sentence that grows simply pushes the rest
along. An entry begins where the game opens a box (`{05}`, `{06}`, `{07}`,
with the portrait and box numbers in front of it) and ends where it closes
one (`{03}`) or the scene (`{04}`). That gives 44 texts in the chat, 19 in
the victory and 1 in the ending, and what is left of the budget is
reported per script by both `dump` and the window.

**Bowman's briefings** (`$2D`/`$2E`, from `0x16D0C0`) are the same kind of
tilemap, stored raw, and a stream in the same way -- his text crosses a row
boundary mid-word too. What is different is that every cell of his grid is
*two* entries: a control row 64 bytes above the glyph row, which is how the
engine reads it (`00:D8FA` queues the entry at the cursor as the upper tile
and the one `$40` on as the lower). 159 rows of 32 cells, so 5088 of them.

His codes, described from play:

* `{25}` breaks the line, and the box scrolls up to it.
* `{27}` waits for the button.
* `{28}` ends the briefing.
* `{29}`, `{2a}` and `{2b}` set the typing speed (`$00:AA19`).
* `{2c:02}` and its like change the picture: the control row says which
  presentation, the glyph row the step. A cell carrying both is written with
  a colon.
* `{01}` to `{0a}` on the glyph row are the presentation steps themselves --
  switch the display on, run the animation. They are **not** digits: his font
  starts with `0`-`9` at those codes, but the engine reads anything below
  `$0B` as a control code, so reading them as digits put phantom numbers in
  the script (the `1` after BOWMAN is the code that switches the display on).

    python tools/comm_editor.py dump  --rom metalmarines.sfc -o script.txt
    <edit script.txt>
    python tools/comm_editor.py build --rom metalmarines.sfc -i script.txt \\
                                      -o metalmarines_edited.sfc
    python tools/comm_editor.py gui   --rom metalmarines.sfc

The script file comes in two dialects of the same thing: plain text with
`[section]` and `-- n --`, or Markdown with `## section` and `### n`. The
extension picks one (`--markdown` forces it), and either reads back, so a
script can be kept and diffed as Markdown and still built from. The window
opens and saves them too, separately from writing a ROM.

**The preview** under each editor draws the open text in the game's own font,
decompressed out of the ROM: `0e_e652` at `0x076652` for the chat, `0e_e404`
at `0x076404` for the victory, `08_fdca` at `0x047DCA` for the ending, and
the main font at `0x165000` for Bowman. The box is 23 characters wide -- the
longest line in all three scripts, and much the commonest -- and nothing
wraps at runtime, so anything past that edge is drawn in red rather than
quietly written past the box.

`build` never writes over its input ROM, checks every character against the
font of the screen it belongs to before it writes anything, and reads the
result back through the same path the game takes -- each loader's own
immediates, the decompressor, the font -- so a ROM it accepts is a ROM whose
scripts really do decode to what you typed.

**Where an edited script goes.** Back where it came from, if it fits:
`compress.py --lz` packs the untouched blocks to 5808, 5544 and 848 bytes
against the original packer's 5832, 5581 and 850, so an edit has a little
room and lands in the original slot with no other change to the ROM. That
matters beyond tidiness -- every one of the three loaders is compiled into
this project's recompilation, so a script that has to move is a script this
port will not show until the recompiler is run again over the edited ROM,
while an emulator or the hardware would show it either way.

If a packed block does not fit, it is relocated into the 74.6 KB free run
that starts at `0x0ED59C`, each script to its own place there and none of
them across a bank boundary (the decompressor only ever increments Y, so a
block that crossed one would read the mirror region instead of ROM). Each
loader sets the source bank in A and the offset in Y right before its
`JSL $00DA4B`; those two immediates are what gets patched, and `build` says
so when it happens. The victory is loaded from two places and both are
patched.

The fonts are per-conversation first-use subsets, so they are not the same
alphabet: the ending's has no `Q` and no `X`, for instance. Each also carries
two typefaces -- a bold one in the ordinary part, the thin one the scripts
are written in from the first-use tail -- and a letter that exists in both
encodes to the tail's, or the text comes out in a mixture of faces.

Codes without a glyph are written `{01}` and so on, and they must survive
editing. One engine drives all four scripts -- `00:D8EE` dispatches codes 1
to 11 through `JMP ($DA25,X)` -- and docs/ROM_MAP.md has its handlers:

| code | | |
|---|---|---|
| `{01}` | next line | |
| `{02}` | clear the box | |
| `{03}` | wait for the button | it draws the blinking arrow, which is that code's own glyph |
| `{04}` | nothing | the scripts use it to separate scenes |
| `{05}` `{06}` `{07}` | typing speed | slow, medium, fast |
| `{08}n` | an event for the screen | which picture it puts up |
| `{09}n` | which portrait animates | while the text types |
| `{0a}n` | another event | |
| `{0b}` | end of script | |

Bowman's are the same codes offset by `$24`, because his sit in the control
row of each cell rather than the glyph row: his `{27}` and the conversations'
`{03}` are the same wait, and the font proves it -- glyph `$03` and glyph
`$27` are the same arrow. The editor lists what each text asks the screen for
(`picture 1, face 0, medium`) beside its words, and draws the arrow at the
end of a box that waits.

What a picture number *looks* like is not in the script. The graphics come
from the stage's own pair of assets, so `{08}4` is one Garland in the first
mission and another in the second, and the only honest way to see them is to
let the game draw them: `tools/capture_screens.py` runs the game from a save
state and keeps the pictures of one scene, `chat_s3_1.png` and so on. The
editor shows a scene's pictures under the text preview -- a scene being
everything up to the `{04}` that ends it, or Bowman's `{28}`, which is the
unit a picture belongs to anyway, since one picture stands through several
texts.

It works on RedMage77's Enhanced hack too, and needed no addresses of its
own for that: the hack rewrites the program banks but leaves all four script
blocks byte-for-byte where they were, and the loaders are found by their
instruction rather than their address (`locate_loaders`), which in that ROM
sits $103 further on for the chat and $14 for the victory's two. Building
its ROM back out differs from the input in four bytes, and they are the
header checksum, which the hack itself left stale.

Bowman's font is the game's main one, so `tools/add_umlauts.py` applies to
it: run that first and `Ä Ö Ü ß` can be typed in his briefings, at codes
`$D6`-`$D9`. This editor takes them wherever those glyph slots have been
drawn, and refuses them where they have not. The three conversation fonts are
separate 65-glyph sets with no room for them.
"""
import argparse
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from compress import compress_lz                # noqa: E402
from decompress import decompress               # noqa: E402

ROW = 32                     # entries per tilemap row, every script
ATTR = 0x20                  # the compressed scripts' attribute byte


def rom_off(bank, address):
    return bank * 0x8000 + (address - 0x8000)


# ── the compressed scripts ─────────────────────────────────────────────────
# Each font's first-use tail, read off its decompressed strip; the same
# tables dump_comm.py decodes with. The tail is a fingerprint: 0e_e404 starts
# "COLNIA", which is the order the letters of COLONIAL first appear in the
# victory narration.
BLOCKS = [
    dict(name="chat", title="Enemy communication",
         tail='SERGANTKF"COMD,WHVUIY.LB!-\'PJXZ?Q',
         source=rom_off(0x0C, 0x974C), size=0x4000, slot=5832,
         font=0x076652,                    # 0e_e652, LZ, 65 glyphs of 2bpp
         # the LDA #bank / LDY #offset operands, from 03:B8EC and 03:B8EE
         loaders=[(rom_off(0x03, 0xB8ED), rom_off(0x03, 0xB8EF))],
         relocate=(0x0F0000, 0x1E, 0x8000)),
    # The text that runs under the picture when a stage is won -- entry N is
    # the victory text for level N+1. Measured: on a stage won by playing,
    # $1BF0 walks this block's buffer at $7F:4000 while the screen types the
    # stage's victory text.
    dict(name="victory", title="Victory text, one per level",
         tail='COLNIAFRESDTHM,XP-GWK\'.BQUYVZ70%EJ',
         source=rom_off(0x0C, 0xAE14), size=0x4000, slot=5581,
         font=0x076404,                    # 0e_e404
         # loaded from two places: 03:9F8E and 03:A5CC
         loaders=[(rom_off(0x03, 0x9F8F), rom_off(0x03, 0x9F91)),
                  (rom_off(0x03, 0xA5CD), rom_off(0x03, 0xA5CF))],
         relocate=(0x0F8000, 0x1F, 0x8000)),
    dict(name="ending", title="Ending",
         tail='ZORGUEF"HA.YMITVD-,B\'LNWS!PKC?',
         source=rom_off(0x0E, 0xD29C), size=0x1000, slot=850,
         font=0x047DCA,                    # 08_fdca
         loaders=[(rom_off(0x03, 0xBE6A), rom_off(0x03, 0xBE6C))],
         relocate=(0x0EE000, 0x1D, 0xE000)),
]

BY_NAME = {b["name"]: b for b in BLOCKS}

BOWMAN = dict(
    name="bowman", title="Bowman",
    # first-use ordered, which is why it begins with the first word of it
    tail='BOWMAN"CDER.ST,ILG-VPFUY\'HQKJZX!',
    base=0x16D0C0,           # the first glyph row of the script
    rows=159,
    stride=0x80,             # a control row and a glyph row, 64 bytes each
    attr=0x00,
    enders=("{27}", "{28}"),  # wait for the button; end of the briefing
)

# tools/add_umlauts.py draws these into the main font, which is Bowman's.
UMLAUTS = {0xD6: "Ä", 0xD7: "Ö", 0xD8: "Ü", 0xD9: "ß"}
FONT = 0x165000              # the 2bpp 8x8 strip, 16 bytes per glyph

def block_table(tail):
    """Code -> character for a conversation font."""
    t = {0: " "}
    for i in range(10):
        t[12 + i] = chr(ord("0") + i)
    for i in range(10):
        t[22 + i] = chr(ord("A") + i)          # only A-J in the ordinary part
    for i, c in enumerate(tail):
        t[32 + i] = c
    return t


def has_umlauts(rom):
    """Whether those four glyph slots have been drawn into. Stock they are
    solid filler, every byte $FF."""
    return all(any(b != 0xFF for b in rom[FONT + c * 16:FONT + c * 16 + 16])
               for c in UMLAUTS)


def bowman_table(rom=None):
    """Bowman's font, minus the codes the engine keeps for itself.

    His font begins with `0`-`9` at codes `$01`-`$0A`, but the engine reads
    any code below `$0B` as a control code (`00:D8E7`), so those digits can
    never be printed -- and reading them as digits put phantom numbers in the
    script: the `1` after BOWMAN is the code that switches the display on."""
    t = {0x00: " "}
    for i, c in enumerate(BOWMAN["tail"]):
        t.setdefault(0x31 + i, c)
    for i in range(26):
        t.setdefault(0x0B + i, chr(ord("A") + i))
    if rom is None or has_umlauts(rom):
        t.update(UMLAUTS)
    return t


# How wide the box is, measured the same way for each: the longest line in
# the script, which is also much the commonest, because that is what the
# game's own wrapping ran up against. Nothing wraps for you at runtime, so a
# longer line simply runs out of the box -- the preview draws those
# characters in red.
BOX_COLUMNS = {"chat": 23, "victory": 23, "ending": 23, "bowman": 24}
GLYPH = 8                    # the font is 2bpp, 8x8, 16 bytes a glyph


def block_font(rom, block):
    """The conversation's font, decompressed: one 16-byte tile per code."""
    data, _ = decompress(rom, block["font"], 0x1000)
    return [data[i:i + 16] for i in range(0, len(data) - 15, 16)]


def bowman_font(rom):
    """Bowman's is the game's main font, uncompressed, code N at N*16."""
    return [rom[FONT + i:FONT + i + 16] for i in range(0, 256 * 16, 16)]


# ── the unified ROM ────────────────────────────────────────────────────────
# tools/build_unified.py points the enemy communication at the main font, so
# in a ROM it has patched the chat is written in Bowman's alphabet, not its
# own. That is detected rather than declared: the patch leaves a `JSR $F800`
# where the chat font's loader stood, which no stock ROM and no hack has.
UNIFIED_SITE = 0x01B98D                   # $03:B98D, the chat font's loader
UNIFIED_MARK = bytes((0x20, 0x00, 0xF8))  # JSR $F800

# What the main font does not have and the conversations do: the ten digits
# and the question mark. The digits exist at $01-$0A but the engine reads
# anything below $0B as a control code, so they are unreachable there; the
# `glyphs` step of build_unified.py copies them, and the chat font's `?`,
# into filler slots where they can be addressed.
UNIFIED_EXTRA = dict([(0x51 + i, chr(ord("0") + i)) for i in range(10)])
UNIFIED_EXTRA[0x5B] = "?"


def is_unified(rom):
    return bytes(rom[UNIFIED_SITE:UNIFIED_SITE + 3]) == UNIFIED_MARK


# The screen calls the engine once a frame. Which engine it calls is what
# says whether this ROM stores the chat as a tilemap or as a linear stream --
# $03:BA7F, the enemy communication's own call site.
# One site a screen: whichever engine it calls says how its script is laid
# out. The chat's is $03:BA7F, the victory text's $03:A183, and the ending's
# -- Zorguef's last words, not the credit roll -- $03:BFA4.
LINEAR_SITE = {"chat": 0x01BA7F, "victory": 0x01A183, "ending": 0x01BFA4}
LINEAR_MARK = bytes((0x22, 0x37, 0xDD, 0x00))   # JSL $00DD37


def is_linear(rom, name="chat"):
    at = LINEAR_SITE.get(name)
    if at is None:
        return False
    return bytes(rom[at:at + 4]) == LINEAR_MARK


def drawn(rom, code):
    """Whether a glyph slot has been drawn into. Stock filler is all $FF."""
    return any(b != 0xFF for b in rom[FONT + code * 16:FONT + code * 16 + 16])


def unified_table(rom):
    """The main font's alphabet, plus whichever added glyphs are there."""
    t = bowman_table(rom)
    for code, ch in UNIFIED_EXTRA.items():
        if drawn(rom, code):
            t.setdefault(code, ch)
    return t


def table_for(rom, block):
    """Code -> character for a block, in the ROM it is being read from."""
    if rom is not None and block["name"] == "chat" and is_unified(rom):
        return unified_table(rom)
    return block_table(block["tail"])


def font_for(rom, block):
    """And the glyphs that alphabet is drawn with."""
    if block["name"] == "chat" and is_unified(rom):
        return bowman_font(rom)
    return block_font(rom, block)


def glyph_pixels(tile):
    """One 8x8 glyph as rows of colour indices 0-3."""
    rows = []
    for y in range(GLYPH):
        lo, hi = tile[y * 2], tile[y * 2 + 1]
        rows.append([((lo >> (7 - x)) & 1) | (((hi >> (7 - x)) & 1) << 1)
                     for x in range(GLYPH)])
    return rows


# One engine drives all four scripts, and its codes are the same everywhere:
# `00:D8EE` dispatches 1 to 11 through `JMP ($DA25,X)`, and docs/ROM_MAP.md
# has the handlers. Bowman's are the same codes offset by `$24`, because his
# sit in the control row of each cell rather than the glyph row -- his `{27}`
# and the conversations' `{03}` are the same "wait for the button", and the
# font proves it: glyph `$03` and glyph `$27` are the same arrow.
#
#   +0  next line          +5/6/7  typing speed slow / medium / fast
#   +1  clear the box      +8      an event for the screen: the picture
#   +2  wait for B         +9      which portrait animates while it talks
#   +3  nothing            +10     another event
#                          +11     end of script
CODES = {"chat": 0x01, "bowman": 0x25}
CODES["victory"] = CODES["ending"] = CODES["chat"]


def code_at(name, offset):
    return "{%02x}" % (CODES[name] + offset)


def render(text, font, table, name="chat", columns=None):
    """The text as the game would show it: one framed box per page.

    Anything past the box's 23 characters is drawn in red -- nothing wraps at
    runtime, so it would simply be written past the edge.
    """
    rev = reverse(table)
    columns = columns or BOX_COLUMNS[name]
    newline, clear = code_at(name, 0), code_at(name, 1)
    wait, scene = code_at(name, 2), code_at(name, 3)
    arrow = CODES[name] + 2               # the prompt is that code's own glyph
    pages, lines, line = [], [], []
    skip = 0
    for token in tokenize(text):
        if skip:
            skip -= 1
            continue
        if token in PARAM_CODES or ":" in token:
            skip = ":" not in token        # the number after it is not printed
            continue
        if token == newline:
            lines.append(line)
            line = []
            continue
        if token in (clear, wait, scene):
            if token == wait:
                line = line + [None, arrow]    # the blinking prompt
            lines.append(line)
            pages.append(lines)
            lines, line = [], []
            continue
        if token.startswith("{"):
            continue                      # speeds and events print nothing
        line.append(rev.get(token.upper()))
    lines.append(line)
    pages.append(lines)
    pages = [[l for l in page] for page in pages
             if any(l for l in page)] or [[[]]]

    pad, border, gap = 4, 1, 4            # the box, as the game draws it
    widest = max([len(l) for page in pages for l in page] + [0])
    box_width = columns * GLYPH + 2 * (pad + border)
    width = max(box_width, pad + border + widest * GLYPH)
    height = sum(len(page) * GLYPH + 2 * (pad + border) + gap
                 for page in pages) - gap
    canvas = [[0] * width for _ in range(height)]
    top = 0
    for page in pages:
        box_height = len(page) * GLYPH + 2 * (pad + border)
        for x in range(box_width):
            canvas[top][x] = canvas[top + box_height - 1][x] = 1
        for y in range(top, top + box_height):
            canvas[y][0] = canvas[y][box_width - 1] = 1
        for row, line in enumerate(page):
            for col, code in enumerate(line):
                if code is None or code >= len(font):
                    continue
                x0 = pad + border + col * GLYPH
                y0 = top + pad + border + row * GLYPH
                for y, pixels in enumerate(glyph_pixels(font[code])):
                    for x, value in enumerate(pixels):
                        if value:
                            canvas[y0 + y][x0 + x] = 4 if col >= columns \
                                else value
        top += box_height + gap
    return canvas


def reverse(table):
    """Character -> code, preferring the first-use tail.

    Every one of these fonts carries two typefaces: a bold one in the
    ordinary part -- the digits and, in the conversations, `A` to `J` -- and
    the thin one the scripts are actually written in, from the first-use tail
    at code 32 (49 in Bowman's). A letter that is in both must encode to the
    tail's, or edited text comes out in a mixture of the two faces, which is
    what it looked like on the screen when this preferred the lower code."""
    out = {}
    for code, ch in sorted(table.items(), reverse=True):
        out.setdefault(ch, code)          # the highest code wins: the tail
    return out


def glyphs(table):
    return "".join(sorted(c for c in reverse(table) if c != " "))


# ── decoding and encoding a row of tilemap entries ─────────────────────────
def decode_row(buf, off, table):
    """32 entries at `off` as text, codes without a glyph as {xx}."""
    out = []
    for k in range(ROW):
        code = buf[off + 2 * k]
        ch = table.get(code)
        out.append(ch if ch is not None else "{%02x}" % code)
    return "".join(out)


TOKEN = re.compile(r"\{[0-9a-fA-F]{2}(?::[0-9a-fA-F]{2})?\}|(.)", re.S)


def tokenize(text):
    """Text into single characters and {xx} escapes."""
    return [m.group(0) for m in TOKEN.finditer(text)]


def encode_token(token, rev, where, was=None, table=None):
    """One character as a code. `was` is the code that stood there before:
    these fonts have some letters twice -- once in the ordinary part, once in
    the first-use tail -- and keeping the original code where the character
    has not changed is what lets an untouched script come out byte for byte
    as it went in."""
    if len(token) == 4 and token.startswith("{"):
        return int(token[1:3], 16)
    if was is not None and table is not None and table.get(was) == token.upper():
        return was
    code = rev.get(token.upper())
    if code is None:
        raise ValueError("%s: no glyph for %r -- this font has %s"
                         % (where, token, "".join(sorted(rev)).strip()))
    return code


# ── the compressed scripts, read and written ───────────────────────────────
def script_rows(block):
    """Which rows of the block carry the script: the even ones after row 0."""
    return range(2, block["size"] // (ROW * 2), 2)


def capacity(block):
    if is_linear_block(block):
        return block["size"]          # one byte a character, the whole buffer
    return len(script_rows(block)) * ROW


def is_linear_block(block):
    """Whether this block is stored one byte a character rather than as a
    tilemap. It is a property of the ROM, not of the block -- `note_format`
    records it on the block so the layout helpers, which see no ROM, can ask."""
    return bool(block.get("linear"))


def note_format(rom):
    """Read the ROM once and remember which layout it uses.

    `tools/build_unified.py` can put the linear engine (`tools/linear_engine.py`)
    at `$00:DD19` and point the enemy communication at it. Such a ROM stores
    that script as one byte a character: no blank upper rows, no attribute
    byte repeated four thousand times, and four times the room. It is
    detected, not declared -- the `JSL` at the screen's per-frame call site is
    the only thing that has to be true."""
    for b in BLOCKS:
        b["linear"] = rom is not None and is_linear(rom, b["name"])


def block_bytes(rom, block, source=None):
    """The block as the decompressor leaves it."""
    note_format(rom)
    buf, _ = decompress(rom, block["source"] if source is None else source,
                        block["size"])
    if len(buf) < block["size"]:
        raise ValueError("%s decompressed to %d bytes, expected %d"
                         % (block["name"], len(buf), block["size"]))
    return buf


def read_block(rom, block, source=None):
    """The script as one stream, decompressed and decoded."""
    buf = block_bytes(rom, block, source)
    table = table_for(rom, block)
    # A linear block has no rows to walk: it is the code list already, and
    # decode_row would read every fourth byte of it as a character. That was
    # the shape of a wrong answer for a while -- the victory and the ending
    # read back as scrambled letters while the bytes in the ROM were right --
    # so the test is the layout, not the block's name.
    if is_linear_block(block) or (rom is not None and block["name"] == "chat"
                                  and is_unified(rom)):
        return stream_with_parameters(block_codes(rom, block, source), table)
    return "".join(decode_row(buf, r * ROW * 2, table)
                   for r in script_rows(block))


def stream_with_parameters(codes, table):
    """The codes as text, with the byte after {08}, {09} and {0a} left as the
    raw byte it is.

    That byte is a number, not a letter: the handlers at `00:D9C5`, `00:D9DE`
    and `00:DA01` read it and subtract `#$000C`, which is where the digits sit
    in the three conversation fonts -- so in those fonts the parameter *is*
    the digit it means, and showing it as one is truthful. The main font puts
    its digits elsewhere, so in a unified ROM the same byte reads as some
    letter, and writing that letter back would change the number. Shown as a
    byte, it survives an edit and says what it is."""
    out, parameter = [], False
    for code in codes:
        ch = None if parameter else table.get(code)
        out.append(ch if ch is not None else "{%02x}" % code)
        parameter = not parameter and code in (0x08, 0x09, 0x0A)
    return "".join(out)


def block_buffer(block, text, before=None, rom=None):
    """The expanded block for `text`, laid out as the game has it. `before`
    is the block as it stands, so unchanged characters keep their codes.
    `rom` is the ROM being written, which decides the alphabet."""
    table = table_for(rom, block)
    rev = reverse(table)
    was = None
    if before is not None:
        was = (list(before[:capacity(block)]) if is_linear_block(block) else
               [before[(r * ROW + k) * 2]
                for r in script_rows(block) for k in range(ROW)])
    codes = [encode_token(t, rev, block["name"],
                          was[i] if was is not None and i < len(was) else None,
                          table)
             for i, t in enumerate(tokenize(text))]
    return buffer_from_codes(block, codes, rom)


def block_codes(rom, block, source=None):
    """The block's script as the bare sequence of codes -- what the engine
    walks. Below the alphabet, so it is the same list whichever font the
    block is read with. A linear block is already that list; a tilemap one
    has the odd rows and the attribute bytes taken back out."""
    buf = block_bytes(rom, block, source)
    if is_linear_block(block):
        return list(buf[:capacity(block)])
    return [buf[(r * ROW + k) * 2]
            for r in script_rows(block) for k in range(ROW)]


def index_row(rom, block):
    """Row 0 of a tilemap block, which is not text.

    It is a small table of *tile* codes, and `00:D944` -- the handler for
    "wait for the button" -- draws the blinking arrow out of it: `LDX #$0006`
    or `LDX #$0000` by the frame counter, then `LDA $7F0000,X`, so entry 3 is
    the arrow and entry 0 the blank it alternates with. Nothing else in the
    ROM reads the row: those are the only two constant indices into
    `$7F0000,X` there are.

    Stock it is simply 0 to 31, because in a block's own font a code is its
    own tile. In a unified ROM the chat's codes are the main font's, so the
    table has to say where each of those tiles has gone -- which is answered
    by looking, not by assuming: the tile that *is* the arrow, wherever the
    main font keeps it. (A linear block has no row 0 at all; the two entries
    live in the engine, see tools/linear_engine.py.)"""
    if not (rom is not None and block["name"] == "chat" and is_unified(rom)):
        return list(range(ROW))
    own, main = block_font(rom, block), bowman_font(rom)
    # A tile that exists twice is taken at the higher code, so a drawn tile
    # is never also a code the engine would dispatch (anything below $0B).
    where = {}
    for code in list(range(0x0B, 256)) + list(range(0x00, 0x0B)):
        where.setdefault(bytes(main[code]), code)
    out = []
    for k in range(ROW):
        tile = bytes(own[k]) if k < len(own) else None
        if tile is not None and tile in where:
            out.append(where[tile])
        elif 1 <= k <= 11:
            out.append(0x24 + k)      # the counterpart, for the two that
        else:                         # are drawn differently in the two fonts
            out.append(k)
    return out


def buffer_from_codes(block, codes, rom=None):
    """Codes laid back out as the game has them: row 0 the tile table, the
    script across the even rows, the odd ones blank."""
    room = capacity(block)
    if len(codes) > room:
        raise ValueError("the %s script is %d characters, %d too many "
                         "(it holds %d)"
                         % (block["name"], len(codes), len(codes) - room, room))
    codes = list(codes) + [0] * (room - len(codes))     # pad with spaces
    if is_linear_block(block):
        return bytes(codes)
    buf = bytearray()
    for _ in range(block["size"] // 2):
        buf += bytes((0x00, ATTR))                      # spaces everywhere
    for k, code in enumerate(index_row(rom, block)):
        buf[k * 2] = code
    src = iter(codes)
    for r in script_rows(block):
        for k in range(ROW):
            buf[(r * ROW + k) * 2] = next(src)
    return bytes(buf)


# ── Bowman ─────────────────────────────────────────────────────────────────
# Bowman's script is a grid of cells, and every cell is two tilemap entries:
# the control row 64 bytes above the glyph row, which is how the engine reads
# it (`00:D8FA` queues the entry at the cursor as the upper tile and the one
# `$40` on as the lower). Most cells carry one or the other; thirty carry
# both, and those are a picture change with its number.
#
# What the codes do, described from play:
#   glyph row  {01}-{0a}  switch the display on, run the animation, change
#                         the picture -- the numbered presentation steps
#   control row {25}      break the line; the box scrolls up to it
#               {27}      wait for the button
#               {28}      end the briefing
#               {2a} {2b} the nameplate around BOWMAN
#               {2c}-{2f} a picture change, with the glyph row's number
def bowman_cells(rom):
    """(control, glyph) for every cell of the script, row by row."""
    cells = []
    for r in range(BOWMAN["rows"]):
        glyphs_at = BOWMAN["base"] + r * BOWMAN["stride"]
        control_at = glyphs_at - 0x40
        for k in range(ROW):
            cells.append((rom[control_at + 2 * k], rom[glyphs_at + 2 * k]))
    return cells


# ── Bowman as a linear stream ──────────────────────────────────────────────
#
# His script is the conversations' format with the control codes in the upper
# row instead of the lower and offset by $24 -- 4155 text cells whose upper
# byte is $00, 344 control cells in $25-$2F, none below. So it converts to one
# byte a character the same way theirs did, and the same editor and the same
# alphabet reach it.
#
# What does *not* carry over is what his codes mean. Read out of `$00:AA19`:
#
#   $25  next line, via $AC61          = {01}
#   $26  re-home $8C, six $AC2D, $84=9
#   $27  $88=2, $84=8                  waits, like {03}
#   $28  $84=$0B                       ends, like {04}
#   $29 $2A $2B  $8E = $12/$09/$02     the three speeds, the same values
#   $2C-$2F      $86 = (glyph-1) + (code-$2C)*10, $84=$0A
#
# The last four are not four codes but four banks of one 40-value event
# number, so the correspondence that holds for the line break and the speeds
# does not hold for them. The stream therefore keeps *his* encoding: a control
# byte as it stands, and for $2C-$2F the event number folded in behind it.
BOWMAN_EVENT_BASE = 0x2C


def bowman_linear(rom):
    """His script, one byte a character, his codes as ours.

    A control byte cannot simply be copied: his text uses $31-$50 for the
    thin typeface, so a byte of $25 or more is not necessarily a code. The
    two rows are what told them apart. In one row the rule has to be the
    engine's own -- **1 to 11 are codes, everything else is a character** --
    which his script already satisfies, because its text bytes are all $0B
    or more and the only bytes below that are the thirty parameters.

    So his codes map to ours by `control - $24`, which is exact for the line
    break and the three speeds and positional for the rest, and the four
    event banks collapse onto the one code that takes a parameter, with the
    number their handler computes behind it."""
    out = []
    for control, glyph in bowman_cells(rom):
        if control < 0x25:
            out.append(glyph)
            continue
        if control >= BOWMAN_EVENT_BASE:
            out.append(0x08)
            out.append((glyph - 1) + (control - BOWMAN_EVENT_BASE) * 10)
        else:
            out.append(control - 0x24)
    return out


def bowman_from_linear(stream):
    """The inverse: back to (control, glyph) cells."""
    cells, i = [], 0
    while i < len(stream):
        b = stream[i]
        i += 1
        if b == 0x08:
            n = stream[i]
            i += 1
            cells.append((BOWMAN_EVENT_BASE + n // 10, n % 10 + 1))
        elif 1 <= b <= 11:
            cells.append((b + 0x24, 0))
        else:
            cells.append((0, b))
    return cells


def bowman_capacity():
    return BOWMAN["rows"] * ROW


def bowman_stream(rom):
    """Those cells as text, with the codes written where they stand."""
    table = bowman_table(rom)
    out = []
    for control, code in bowman_cells(rom):
        if control and code:
            out.append("{%02x:%02x}" % (control, code))
        elif control:
            out.append("{%02x}" % control)
        elif code and code not in table:
            out.append("{%02x}" % code)
        else:
            out.append(table.get(code, "{%02x}" % code))
    return "".join(out).rstrip()


def bowman_encode(rom, stream):
    """The stream back into cells, keeping the code that was there wherever
    the character has not changed."""
    table = bowman_table(rom)
    rev = reverse(table)
    before = bowman_cells(rom)
    cells = []
    for token in tokenize(stream):
        i = len(cells)
        was = before[i][1] if i < len(before) else None
        if token.startswith("{"):
            body = token[1:-1]
            if ":" in body:
                control, code = (int(x, 16) for x in body.split(":"))
            elif int(body, 16) >= 0x0B:
                control, code = int(body, 16), 0
            else:
                control, code = 0, int(body, 16)
            cells.append((control, code))
            continue
        cells.append((0, encode_token(token, rev, "bowman", was, table)))
    room = bowman_capacity()
    if len(cells) > room:
        raise ValueError("the bowman script is %d characters, %d too many "
                         "(it holds %d)"
                         % (len(cells), len(cells) - room, room))
    return cells + [(0, 0)] * (room - len(cells))


def bowman_patch(rom, stream):
    """Write the cells back where the script stands."""
    out = bytearray(rom)
    cells = bowman_encode(rom, stream)
    for r in range(BOWMAN["rows"]):
        glyphs_at = BOWMAN["base"] + r * BOWMAN["stride"]
        control_at = glyphs_at - 0x40
        for k in range(ROW):
            control, code = cells[r * ROW + k]
            out[glyphs_at + 2 * k] = code
            out[glyphs_at + 2 * k + 1] = BOWMAN["attr"]
            out[control_at + 2 * k] = control
            out[control_at + 2 * k + 1] = BOWMAN["attr"]
    return bytes(out)


# ── the script file ────────────────────────────────────────────────────────
HEADER = """\
# Metal Marines -- everything the game says to the player
# Written by tools/comm_editor.py; edit, then:
#   python tools/comm_editor.py build --rom metalmarines.sfc -i %s -o out.sfc
#
# Four sections. In all of them {xx} is a control code the game reads rather
# than a character, and where they stay is what the conversation looks like:
#
#   {01}            break the line
#   {02}            clear the box and start a fresh one
#   {03}            wait for the button, usually written {08}1{03}
#   {04}            end the scene -- no more messages
#   {05} {06} {07}  open a box
#   {08} {09} {0a}  take the character after them as a number
#
# The box is 23 characters wide and nothing wraps at runtime, so a longer
# line simply runs out of it.
#
# The three conversations are each one stream. The line breaks in this file
# are only for reading -- the game's breaks are the codes -- so wrap them
# however you like and let the builder lay them out. Spaces are not: a run of
# them in the middle of a stream is the conversation's own spacing.
#
# The conversations are cut into their separate texts by "-- n --" lines.
# Those are markers, not data: the builder concatenates the texts back into
# one stream, so any of them may be made longer or shorter as long as the
# script as a whole still fits. Add or remove markers freely.
#
# [bowman] is one row per line, each at most %d characters wide and written
# back where it stands. Shorter is padded with spaces; longer is refused. The
# row is a slot, not a sentence: the advisor's text runs across the slots.
#
# The fonts are uppercase, and they are not the same alphabet:
%s"""


BOX_CODES = ("{05}", "{06}", "{07}")      # the game opens a box
END_CODES = ("{03}", "{04}")              # waits for the button; ends the scene
PARAM_CODES = ("{08}", "{09}", "{0a}")    # each takes the next token


def split_entries(stream, enders=END_CODES):
    """The script as its separate texts, cut where the game stops for the
    player. One text is everything up to the button (`{03}`) or the end of
    the scene (`{04}`) -- the speaker's name and what they then say belong
    together, because the name goes up first and the talking follows it."""
    toks = tokenize(stream)
    cuts, i = [], 0
    while i < len(toks):
        if toks[i] in enders:
            while i + 1 < len(toks) and toks[i + 1] in enders:
                i += 1
            cuts.append(i + 1)
        i += 1
    bounds = [0] + [c for c in cuts if 0 < c < len(toks)] + [len(toks)]
    return ["".join(toks[a:b]) for a, b in zip(bounds, bounds[1:]) if b > a]


def readable(stream):
    """One line per break code, so the file reads like the conversation."""
    return re.sub(r"(\{0[1-7]\})", r"\1\n", stream).rstrip()


def write_script(path, entries_by_block, fonts, markdown=None):
    """The script file. Two dialects of the same thing: plain text with
    `[section]` and `-- n --`, or Markdown with `## section` and `### n`.
    Either reads back; the extension picks one unless told otherwise."""
    if markdown is None:
        markdown = os.path.splitext(path)[1].lower() in (".md", ".markdown")
    head, entry = ("## %s", "### %d") if markdown else ("[%s]", "-- %d --")
    note = "" if not markdown else "\n"
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(HEADER % (os.path.basename(path), ROW, fonts))
        for name in [b["name"] for b in BLOCKS] + ["bowman"]:
            texts = entries_by_block[name]
            stream = "".join(texts)
            f.write("\n" + head % name + "   %d texts, %d of %d characters "
                    "used\n" % (len(texts), len(tokenize(stream)),
                                room_for(name)))
            for n, text in enumerate(texts, 1):
                f.write(note + entry % n + "\n" + readable(text) + "\n")
    return path


def room_for(name):
    if name == "bowman":
        return bowman_capacity()
    return capacity(BY_NAME[name])


def font_note(rom):
    note = "".join("#   %-9s %s\n" % (b["name"], glyphs(table_for(rom, b)))
                   for b in BLOCKS)
    return note + "#   bowman    %s\n" % glyphs(bowman_table(rom))


def script_entries(rom):
    """Every script as its separate texts."""
    entries = {b["name"]: split_entries(read_block(rom, b).rstrip())
               for b in BLOCKS}
    entries["bowman"] = split_entries(bowman_stream(rom), BOWMAN["enders"])
    return entries


def dump(rom, path, markdown=None):
    return write_script(path, script_entries(rom), font_note(rom), markdown)


def parse(path):
    """The file back into one stream per script."""
    sections = {b["name"]: [] for b in BLOCKS}
    sections["bowman"] = []
    known = set(sections)
    current = None
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.rstrip("\n")
            head = line.strip().lower().split("   ")[0].strip()
            # A section: [chat] in the plain dialect, ## chat in Markdown.
            name = head[1:-1] if head[:1] == "[" and head[-1:] == "]" else \
                head.lstrip("#").strip()
            if name in known and (head[:1] in "[#"):
                current = name
                continue
            if line.startswith("#"):
                continue                  # a comment, or Markdown prose
            if re.match(r"\s*(--\s*\d+\s*--)\s*$", line):
                continue                  # an entry marker, not text
            if current is not None:
                # Not stripped: a run of spaces in the middle of a stream is
                # the conversation's own spacing, and the file's own newlines
                # are what carries no meaning.
                sections[current].append(line)
    missing = [n for n, v in sections.items() if not v]
    if missing:
        raise ValueError("%s has no %s section"
                         % (path, ", ".join(sorted(missing))))
    return {name: "".join(lines) for name, lines in sections.items()}


# ── writing the ROM ────────────────────────────────────────────────────────
def fix_checksum(rom):
    """The header's checksum and its complement, the way the cartridge's own
    header has them: the largest power of two summed once, the remainder
    repeated to fill. Verified against this ROM's stored $6618."""
    data = bytearray(rom)
    power = 1
    while power * 2 <= len(data):
        power *= 2
    total = sum(data[:power])
    rest = data[power:]
    if rest:
        total += sum(rest) * (power // len(rest))
    total &= 0xFFFF
    hdr = 0x7FC0
    data[hdr + 0x1E], data[hdr + 0x1F] = total & 0xFF, total >> 8
    comp = total ^ 0xFFFF
    data[hdr + 0x1C], data[hdr + 0x1D] = comp & 0xFF, comp >> 8
    return bytes(data)


def locate_loaders(rom, block):
    """Where this ROM loads the block from -- the `LDA #bank / LDY #offset`
    pair, found by the instruction rather than by its address.

    The addresses in BLOCKS are the original ROM's. A hack that rewrites the
    program banks moves them: RedMage77's Enhanced shifts the chat loader by
    $103 and the victory's two by $14, while leaving the script data itself
    byte-for-byte where it was. So the pattern is built from where the block
    is stored and searched for, and the recorded addresses are used when they
    are among the hits, which is the original's case.
    """
    bank = block["source"] // 0x8000
    address = 0x8000 + block["source"] % 0x8000
    want = bytes((0xA9, bank, 0xA0, address & 0xFF, address >> 8))
    hits, i = [], rom.find(want)
    while i >= 0:
        hits.append((i + 1, i + 3))
        i = rom.find(want, i + 1)
    recorded = [tuple(p) for p in block["loaders"]]
    if all(p in hits for p in recorded):
        return recorded
    if len(hits) == len(recorded):
        return hits
    raise ValueError(
        "cannot find where %s is loaded: expected %d `LDA #$%02X / LDY "
        "#$%04X` and this ROM has %d" %
        (block["name"], len(recorded), bank, address, len(hits)))


def place(out, block, packed):
    """Back into its own slot if it fits there, into free space if not.
    Returns where it went, or None for "where it came from"."""
    if len(packed) <= block["slot"]:
        out[block["source"]:block["source"] + len(packed)] = packed
        return None
    dest, bank, address = block["relocate"]
    room = 0x10000 - address                    # to the end of that bank
    if len(packed) > room:
        raise ValueError("the packed %s is %d bytes and only %d are free in "
                         "bank $%02X" % (block["name"], len(packed), room, bank))
    if any(b != 0xFF for b in out[dest:dest + len(packed)]):
        raise ValueError("0x%06X is not free in this ROM" % dest)
    out[dest:dest + len(packed)] = packed
    for bank_at, offset_at in locate_loaders(out, block):
        out[bank_at] = bank
        out[offset_at] = address & 0xFF
        out[offset_at + 1] = address >> 8
    return dest, bank, address


def build(rom, scripts):
    """A patched ROM: Bowman in place, each conversation packed and put back
    where it came from if it fits, relocated if it does not."""
    out = bytearray(bowman_patch(rom, scripts["bowman"]))
    report = {}
    for block in BLOCKS:
        before = block_bytes(rom, block)
        after = block_buffer(block, scripts[block["name"]], before, rom)
        if after == before:
            # Repacking would rewrite the slot with our packer's choices
            # rather than the game's. Nothing changed, so nothing is written.
            report[block["name"]] = (block["slot"], None)
            continue
        packed = compress_lz(after)
        report[block["name"]] = (len(packed), place(out, block, packed))
    return fix_checksum(bytes(out)), report


def verify(rom, scripts):
    """Read the patched ROM back the way the game does: each loader's own
    immediates, the decompressor, the font."""
    for block in BLOCKS:
        found = locate_loaders(rom, block)
        bank_at, offset_at = found[0]
        for other_bank, other_offset in found[1:]:
            if (rom[other_bank], rom[other_offset], rom[other_offset + 1]) != \
               (rom[bank_at], rom[offset_at], rom[offset_at + 1]):
                return ("%s is loaded from two places and they point "
                        "somewhere different" % block["name"])
        source = rom_off(rom[bank_at],
                         rom[offset_at] | rom[offset_at + 1] << 8)
        want = "".join(tokenize(scripts[block["name"]])).rstrip()
        if read_block(rom, block, source).rstrip() != want:
            return ("the %s script in the built ROM is not what was asked for"
                    % block["name"])
    if bowman_stream(rom) != "".join(tokenize(scripts["bowman"])).rstrip():
        return "the bowman script in the built ROM is not what was asked for"
    return None


def describe(block, packed, moved):
    if moved is None and packed == block["slot"]:
        return "unchanged, left exactly as it was"
    if moved is None:
        return ("packed to %d bytes, back in its own %d-byte slot with %d to "
                "spare" % (packed, block["slot"], block["slot"] - packed))
    dest, bank, address = moved
    return ("packed to %d bytes, too big for its own %d-byte slot, so it "
            "moved to 0x%06X ($%02X:%04X) and %d loader%s repointed"
            % (packed, block["slot"], dest, bank, address,
               len(block["loaders"]),
               " was" if len(block["loaders"]) == 1 else "s were"))


# ── the window ─────────────────────────────────────────────────────────────
# The preview's colours. The font is 2bpp, so three inks and the box behind
# them; 4 is not a colour the game has -- it is what this editor draws a
# character in when it has run past the edge of the box.
INK = {0: "#101830", 1: "#f8f8f8", 2: "#b8b8c8", 3: "#7080a0", 4: "#ff5555"}


SPEEDS = {5: "slow", 6: "medium", 7: "fast"}
SCREENS = os.path.join("extracted_assets", "screens")


SCENE_ENDS = {"bowman": "{28}"}           # everyone else ends a scene at {04}


def scene_of(entries, index, name):
    """Which scene a text belongs to. A scene is everything the player sees
    in one go -- up to the code that ends it -- and it is the scene, not the
    number in the code, that says what a picture looks like: the graphics
    come from the stage's own pair of assets, so the `{08}4` of the first
    mission and the `{08}4` of the second are two different Garlands."""
    ender = SCENE_ENDS.get(name, "{04}")
    return 1 + sum(1 for entry in entries[:index] if ender in entry)


def scene_pictures(name, scene, where=SCREENS):
    """The pictures tools/capture_screens.py took of that scene, in the
    order the game put them up. Nothing is shipped with them: they are the
    ROM's own graphics, captured from the running game."""
    found = []
    for n in range(1, 10):
        path = os.path.join(where, "%s_s%d_%d.png" % (name, scene, n))
        if not os.path.exists(path):
            break
        found.append(path)
    return found


def annotate(entry, name):
    """What a text asks the screen for, from the codes in it: which picture
    the screen is to put up, which portrait animates while it talks, how fast
    it types. The picture is the one the screen shows for that stage -- the
    scripts only ever say its number."""
    base = CODES[name]
    notes = []
    tokens = tokenize(entry)
    for i, token in enumerate(tokens):
        if not token.startswith("{"):
            continue
        body = token[1:-1]
        control = int(body.split(":")[0], 16) - base
        number = None
        if ":" in body:
            number = int(body.split(":")[1], 16) - 0x01
        elif control in (7, 8, 9) and i + 1 < len(tokens):
            after = tokens[i + 1]
            # The number reaches here as the digit it means, or -- in a
            # unified ROM, where the digits are not at $0C -- as the raw
            # byte, which is the number plus the $0C the handler subtracts.
            if name == "bowman":
                number = None
            elif len(after) == 4 and after.startswith("{"):
                number = int(after[1:3], 16) - 0x0C
            else:
                number = int(after) if after.isdigit() else 0
        if control == 7 and number is not None:
            notes.append("picture %d" % number)
        elif control == 8 and number is not None:
            notes.append("face %d" % number)
        elif control in SPEEDS:
            notes.append(SPEEDS[control])
    return ", ".join(dict.fromkeys(notes))


def preview(entry, width=40, name="chat"):
    """A text as a line in the list: what it asks for, then its words."""
    words, skip = [], 0
    for token in tokenize(entry):
        if skip:
            skip -= 1                     # a code's number is not a word
            continue
        if token in PARAM_CODES:
            skip = 1
            continue
        if token.startswith("{"):
            continue
        words.append(token)
    plain = " ".join("".join(words).split())
    plain = (plain[:width] + ("..." if len(plain) > width else "")) or "(codes)"
    note = annotate(entry, name)
    return "%-22s %s" % (note, plain) if note else "%-22s %s" % ("", plain)


def gui(rom_path, screens=SCREENS):
    import tkinter as tk
    from tkinter import filedialog, messagebox, ttk

    with open(rom_path, "rb") as f:
        rom = f.read()
    fonts = {b["name"]: font_for(rom, b) for b in BLOCKS}
    fonts["bowman"] = bowman_font(rom)
    tables = {b["name"]: table_for(rom, b) for b in BLOCKS}
    tables["bowman"] = bowman_table(rom)
    enders = {b["name"]: END_CODES for b in BLOCKS}
    enders["bowman"] = BOWMAN["enders"]
    NAMES = [b["name"] for b in BLOCKS] + ["bowman"]
    TITLES = dict([(b["name"], b["title"]) for b in BLOCKS]
                  + [("bowman", BOWMAN["title"])])
    HINTS = {
        "chat": "{01} breaks the line, {02} clears the box, {03} waits for "
                "the button ({08}1{03}), {04} ends the scene, {05}-{07} open "
                "a box, {08}/{09}/{0a} take the next character as a number.",
        "bowman": "{25} breaks the line and scrolls the box, {27} waits for "
                  "the button, {28} ends the briefing, {2a}/{2b} are the "
                  "nameplate, and {2c:02} and its like change the picture. "
                  "A code and a letter can share a cell, which is what the "
                  "colon means.",
    }
    HINTS["victory"] = HINTS["ending"] = HINTS["chat"]

    root = tk.Tk()
    root.title("Metal Marines -- script editor")
    root.geometry("1120x780")
    mono = ("Consolas", 11)

    tabs = ttk.Notebook(root)
    tabs.pack(fill="both", expand=True, padx=8, pady=(8, 0))
    status = tk.Label(root, anchor="w", padx=8, pady=4)
    status.pack(fill="x")

    texts, lists, panes, budgets, shots, chosen, refills = ({} for _ in range(7))
    pictures = {}     # block name -> Label showing the screen's own picture

    def say(message, bad=False):
        status.configure(text=message, fg="#a00000" if bad else "#004000")

    def stream_of(name):
        """Whatever is open in the editor, folded back into the stream."""
        i = chosen[name]
        if 0 <= i < len(texts[name]):
            texts[name][i] = "".join(
                panes[name].get("1.0", "end-1c").splitlines())
        return "".join(texts[name])

    def encode(name, stream):
        """Raise if it does not fit or a glyph is missing."""
        if name == "bowman":
            bowman_encode(rom, stream)
        else:
            block = BY_NAME[name]
            block_buffer(block, stream, block_bytes(rom, block), rom)

    def add_tab(name):
        frame = ttk.Frame(tabs)
        tabs.add(frame, text=TITLES[name])
        tk.Label(frame, anchor="w", justify="left", wraplength=1080,
                 text="Each text may be made longer or shorter; what has to "
                      "fit is the script as a whole. " + HINTS[name]
                      + " The preview is the game's own font, one frame per "
                        "box; the box is %d characters wide and anything past "
                        "it is drawn in red. Font: %s"
                      % (BOX_COLUMNS[name], glyphs(tables[name]))
                 ).pack(fill="x", padx=4, pady=4)

        split = ttk.Panedwindow(frame, orient="horizontal")
        split.pack(fill="both", expand=True, padx=4, pady=4)
        left = ttk.Frame(split)
        listbox = tk.Listbox(left, font=mono, exportselection=False,
                             activestyle="none", width=52)
        lbar = ttk.Scrollbar(left, command=listbox.yview)
        listbox.configure(yscrollcommand=lbar.set)
        lbar.pack(side="right", fill="y")
        listbox.pack(fill="both", expand=True)
        split.add(left, weight=1)

        right = ttk.Frame(split)
        text = tk.Text(right, font=mono, wrap="word", undo=True, height=10)
        tbar = ttk.Scrollbar(right, command=text.yview)
        text.configure(yscrollcommand=tbar.set)
        tbar.pack(side="right", fill="y")
        text.pack(fill="both", expand=True)
        shot = tk.Label(right, anchor="nw", bg=INK[0], bd=0)
        shot.pack(fill="x", pady=(6, 0))
        strip = ttk.Frame(right)
        strip.pack(fill="x", pady=(6, 0))
        pictures[name] = strip
        split.add(right, weight=2)

        budget = tk.Label(frame, anchor="w", padx=4)
        budget.pack(fill="x")

        lists[name], panes[name] = listbox, text
        budgets[name], shots[name] = budget, shot
        chosen[name] = 0

        def store():
            i = chosen[name]
            if 0 <= i < len(texts[name]):
                texts[name][i] = "".join(text.get("1.0", "end-1c").splitlines())

        def relabel(i):
            listbox.delete(i)
            listbox.insert(i, "%3d  %s" % (i + 1, preview(texts[name][i], name=name)))

        def draw():
            i = chosen[name]
            if not texts[name] or not (0 <= i < len(texts[name])):
                return
            canvas = render(texts[name][i], fonts[name], tables[name],
                            name=name)
            picture = tk.PhotoImage(width=len(canvas[0]), height=len(canvas))
            picture.put(" ".join("{" + " ".join(INK[v] for v in row) + "}"
                                 for row in canvas))
            picture = picture.zoom(2)
            shot.configure(image=picture)
            shot.image = picture          # tkinter keeps no reference itself
            show_picture()

        def show_picture():
            """The pictures this text's scene puts up, if they have been
            captured. They belong to the scene rather than to the text: one
            picture stands through several of them."""
            strip = pictures[name]
            for child in strip.winfo_children():
                child.destroy()
            scene = scene_of(texts[name], chosen[name], name)
            for path in scene_pictures(name, scene, screens):
                try:
                    shot_image = tk.PhotoImage(file=path)
                except tk.TclError:
                    continue
                label = tk.Label(strip, image=shot_image, bg=INK[0], bd=0)
                label.image = shot_image   # tkinter keeps no reference itself
                label.pack(side="left", padx=(0, 4))

        def show_budget():
            used = len(tokenize("".join(texts[name])))
            room = room_for(name)
            i = chosen[name]
            here = len(tokenize(texts[name][i])) if texts[name] else 0
            budget.configure(
                text="%s: %d of %d characters used, %d free   |   text %d of "
                     "%d, %d characters"
                     % (name, used, room, room - used, i + 1,
                        len(texts[name]), here),
                fg="#a00000" if used > room else "#333333")
            draw()

        def pick(_event=None):
            sel = listbox.curselection()
            if not sel or sel[0] == chosen[name]:
                show_budget()
                return
            store()
            relabel(chosen[name])
            chosen[name] = sel[0]
            text.delete("1.0", "end")
            text.insert("1.0", readable(texts[name][chosen[name]]))
            listbox.selection_clear(0, "end")
            listbox.selection_set(chosen[name])
            show_budget()

        def typed(_event=None):
            store()
            relabel(chosen[name])
            listbox.selection_clear(0, "end")
            listbox.selection_set(chosen[name])
            show_budget()
            check()

        listbox.bind("<<ListboxSelect>>", pick)
        text.bind("<KeyRelease>", typed)

        def fill():
            listbox.delete(0, "end")
            for i in range(len(texts[name])):
                listbox.insert("end", "%3d  %s"
                               % (i + 1, preview(texts[name][i], name=name)))
            chosen[name] = 0
            listbox.selection_clear(0, "end")
            listbox.selection_set(0)
            text.delete("1.0", "end")
            if texts[name]:
                text.insert("1.0", readable(texts[name][0]))
            show_budget()

        refills[name] = fill

    for name in NAMES:
        add_tab(name)

    def current():
        return {name: stream_of(name) for name in NAMES}

    def check(_event=None):
        scripts = current()
        try:
            for name in NAMES:
                encode(name, scripts[name])
        except ValueError as err:
            say(str(err), bad=True)
            return False
        say("   ".join("%s %d/%d" % (name, len(tokenize(scripts[name])),
                                     room_for(name)) for name in NAMES)
            + "   -- all glyphs available.")
        return True

    def load_all():
        entries = script_entries(rom)
        for name in NAMES:
            texts[name] = list(entries[name])
            refills[name]()
        say("%s loaded." % os.path.basename(rom_path))
        check()

    def open_script():
        path = filedialog.askopenfilename(
            title="Open a script file",
            filetypes=[("Script", "*.txt *.md"), ("All files", "*.*")])
        if not path:
            return
        try:
            scripts = parse(path)
            for name in NAMES:
                texts[name] = split_entries(scripts[name].rstrip(),
                                            enders[name])
                refills[name]()
        except (ValueError, OSError) as err:
            messagebox.showerror("Not opened", str(err))
            say(str(err), bad=True)
            return
        say("%s opened." % os.path.basename(path))
        check()

    def save_script():
        path = filedialog.asksaveasfilename(
            title="Save the script", defaultextension=".txt",
            initialfile="comm_script.txt",
            filetypes=[("Text", "*.txt"), ("Markdown", "*.md"),
                       ("All files", "*.*")])
        if not path:
            return
        scripts = current()
        entries = {name: split_entries(scripts[name].rstrip(), enders[name])
                   for name in NAMES}
        try:
            write_script(path, entries, font_note(rom))
        except OSError as err:
            messagebox.showerror("Not written", str(err))
            say(str(err), bad=True)
            return
        say("%s written -- text only, the ROM is untouched."
            % os.path.basename(path))

    def save_rom():
        if not check():
            return
        path = filedialog.asksaveasfilename(
            title="Write the patched ROM", defaultextension=".sfc",
            initialfile=os.path.splitext(os.path.basename(rom_path))[0]
            + "_edited.sfc",
            filetypes=[("SNES ROM", "*.sfc *.smc"), ("All files", "*.*")])
        if not path:
            return
        scripts = current()
        try:
            patched, report = build(rom, scripts)
            problem = verify(patched, scripts)
            if problem:
                raise ValueError(problem)
            with open(path, "wb") as f:
                f.write(patched)
        except (ValueError, OSError) as err:
            messagebox.showerror("Not written", str(err))
            say(str(err), bad=True)
            return
        moved = [b["name"] for b in BLOCKS if report[b["name"]][1]]
        say("%s written and read back. %s"
            % (os.path.basename(path),
               "Everything in its own slot." if not moved else
               "Relocated: %s -- this port needs regenerating to show %s."
               % (", ".join(moved), "them" if len(moved) > 1 else "it")))

    bar = ttk.Frame(root)
    bar.pack(fill="x", padx=8, pady=8)
    ttk.Button(bar, text="Check", command=check).pack(side="left")
    ttk.Button(bar, text="Open script...",
               command=open_script).pack(side="left", padx=(8, 0))
    ttk.Button(bar, text="Save script...",
               command=save_script).pack(side="left", padx=(8, 0))
    ttk.Button(bar, text="Write ROM...",
               command=save_rom).pack(side="left", padx=(16, 0))
    ttk.Button(bar, text="Reload from ROM",
               command=load_all).pack(side="left", padx=(8, 0))

    load_all()
    root.mainloop()


# ── command line ───────────────────────────────────────────────────────────
def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("command", choices=("dump", "build", "gui", "stream"))
    ap.add_argument("--rom", default="metalmarines.sfc")
    ap.add_argument("-i", "--script", default="comm_script.txt",
                    help="the script file (dump writes it, build reads it)")
    ap.add_argument("-o", "--out",
                    help="dump: the script file; build: the patched ROM")
    ap.add_argument("--markdown", action="store_true",
                    help="dump: write Markdown whatever the extension says")
    ap.add_argument("--block", default="chat",
                    choices=("chat", "victory", "ending", "bowman"),
                    help="stream: which script to write out")
    ap.add_argument("--screens", default=SCREENS,
                    help="gui: where tools/capture_screens.py put the "
                         "pictures")
    args = ap.parse_args()

    if args.command == "gui":
        gui(args.rom, args.screens)
        return 0

    with open(args.rom, "rb") as f:
        rom = f.read()

    if args.command == "stream" and args.block == "bowman":
        # His script is not a compressed block: it is a raw grid of cells in
        # ROM. bowman_linear turns it into the same one-byte-a-character
        # stream the engine walks, with his codes mapped onto the engine's
        # 1 to 11 -- exact for the line break and the three speeds, and the
        # four event banks collapsed onto the code that takes a parameter.
        data = bowman_linear(rom)
        out = args.out or "bowman.bin"
        with open(out, "wb") as f:
            f.write(bytes(data))
        used = len(data)
        while used and not data[used - 1]:
            used -= 1
        print("%s: %d byte(s), %d of them script, from %d cells (%.1fx smaller "
              "than the %d bytes the grid takes in ROM)"
              % (out, len(data), used, len(bowman_cells(rom)),
                 (BOWMAN["rows"] * BOWMAN["stride"]) / float(len(data)),
                 BOWMAN["rows"] * BOWMAN["stride"]))
        return 0

    if args.command == "stream":
        # The block exactly as the engine will walk it. On a linear ROM that
        # is one byte a character; the host writes it straight into the
        # buffer (src/mm_message.c), so the text can be changed and seen
        # without repacking anything or rebuilding a ROM.
        block = BY_NAME[args.block]
        data = buffer_from_codes(block, block_codes(rom, block), rom)
        out = args.out or (block["name"] + ".bin")
        with open(out, "wb") as f:
            f.write(bytes(data))
        used = len(data)
        while used and not data[used - 1]:
            used -= 1
        print("%s: %d byte(s), %d of them script, %s layout"
              % (out, len(data), used,
                 "linear" if is_linear_block(block) else "tilemap"))
        return 0

    if args.command == "dump":
        path = dump(rom, args.out or args.script,
                    True if args.markdown else None)
        print("%s written." % path)
        for name, texts in script_entries(rom).items():
            used = len(tokenize("".join(texts)))
            print("  %-9s %3d texts, %4d of %4d characters used, %4d free"
                  % (name, len(texts), used, room_for(name),
                     room_for(name) - used))
        return 0

    out = args.out or os.path.splitext(args.rom)[0] + "_edited.sfc"
    if os.path.abspath(out) == os.path.abspath(args.rom):
        print("build writes a new ROM; -o may not be the input", file=sys.stderr)
        return 2
    scripts = parse(args.script)
    try:
        patched, report = build(rom, scripts)
    except ValueError as err:
        print("not written: %s" % err, file=sys.stderr)
        return 1
    problem = verify(patched, scripts)
    if problem:
        print("not written: %s" % problem, file=sys.stderr)
        return 1
    with open(out, "wb") as f:
        f.write(patched)
    print("%s written." % out)
    for block in BLOCKS:
        packed, moved = report[block["name"]]
        used = len(tokenize(scripts[block["name"]]))
        print("  %-9s %4d of %4d characters (%d free), %s"
              % (block["name"], used, capacity(block), capacity(block) - used,
                 describe(block, packed, moved)))
    used = len(tokenize(scripts["bowman"]))
    print("  bowman    %4d of %4d characters (%d free), in place"
          % (used, bowman_capacity(), bowman_capacity() - used))
    if any(report[b["name"]][1] for b in BLOCKS):
        print("  An emulator will show the relocated ones; this port compiles "
              "those loaders in,\n  so run tools/regen.sh over the edited ROM "
              "to see them here.")
    print("  read back through each loader's own immediates: matches.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
