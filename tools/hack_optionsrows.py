"""Restore the three cut rows of the Metal Marines OPTIONS menu.

All three ship with labels, an all-black palette painted over them, and no
handler at all (see docs/UNUSED.md). Making them *visible* is a five-code Game
Genie cheat. Making them *work* needs new code, which is what this writes.

The shipped state machine is `SubModeDispatch_dp82` (`$00:9840`):

    LDA $82 / ASL A / TAX / SEP #$20 / PER / JMP ($9857,X)

Its 14-entry table at `$00:9857` is bounded by code on both sides, so it cannot
grow in place. This tool relocates the table into free space, extends it to 17
entries, and renumbers the states so that the *shipped* handlers' hardcoded
transitions still land where they should:

    index  9  $9AAB  PASSWORD       unchanged -- its INC $82 -> 10 is right
    index 10  $9BB6  SOUND          unchanged -- its INC $82 -> 11 now reaches us
    index 11  ----   SOUND TEST     new
    index 12  $9ADA  password edit  PASSWORD's LDA #$000C still points here
    index 13  $9C34  start          EXIT's LDA #$000D still points here
    index 14  ----   VISUAL TEST    new
    index 15  $9BF9  EXIT           its LDA #$0009 down -> PASSWORD still right
    index 16  ----   FUNDS-ENG MAX  new; nothing shipped refers to 16

That leaves exactly three bytes of shipped code to change: the table pointer,
and the two "cursor up" immediates that have to step over the new rows.

The palette blackout is undone as well, so the patched ROM needs no cheat codes.

    SOUND TEST     left/right audition a song id 0-15 on the music port $2140
                   as you scroll; A or B re-sends the current one
    VISUAL TEST    left/right hold the mech animation on one of its 16 frames
    FUNDS-ENG MAX  toggles $1D08, which Stage_LoadAndInit already reads: set,
                   and the player starts every stage with funds and energy at
                   10000. Only the row was cut; the feature is shipped code.

Usage:
    python tools/hack_optionsrows.py metalmarines.sfc -o metalmarines_hack.sfc
    python tools/hack_optionsrows.py metalmarines.sfc --ips optionsrows.ips

`--ips` writes the changed bytes on their own. An IPS patch carries no game
data, so it can be passed around where a ROM cannot.
"""
import argparse

# ── shipped addresses this hack depends on ───────────────────────────────
DISPATCH_OPERAND = 0x009853  # operand of JMP ($9857,X) at $00:9852
PASSWORD_UP_IMM = 0x009AC8   # low byte of LDA #$000B in Options_RowPassword
EXIT_UP_IMM = 0x009C2E       # low byte of LDA #$000A in Options_RowExit
PALETTE_BLACKOUT = 0x06C020  # 8 zero bytes uploaded over 2bpp palette 3
PALETTE_ORIGINAL = 0x06C018  # what the 512-byte upload already delivered

MECH_STEP = 0x9895           # MechAnim_StepDispatch, the animation pipeline
HIGHLIGHT_ROW = 0x9C55       # Options_HighlightRow, cell index in A
APU_MUSIC_PORT = 0x2140      # the music port; $2143 is the sound-effect one
DIGIT_TILES = 0x7F0004       # ten tilemap words, '0' through '9'
VRAM_QUEUE = 0x000400        # the $7E:0400 upload list, cursor in dp $30

SHIPPED = {
    0: 0xA049, 1: 0x9FD4, 2: 0xA02C, 3: 0xA1B7, 4: 0x9890, 5: 0x9884,
    6: 0x9F4E, 7: 0x9873, 8: 0x9DF8, 9: 0x9AAB, 10: 0x9BB6,
    12: 0x9ADA, 13: 0x9C34, 15: 0x9BF9,
}

NEW_BASE = 0xDD20            # inside the $FF run at $00:DD19-$FFBF
TRACK_VAR = 0x1D6C           # free WRAM words, beside the other options vars
FRAME_VAR = 0x1D6E
SOUND_CELL, VISUAL_CELL, FUNDS_CELL = 4, 6, 8   # cursor cells; cell 0 is row 13
SOUND_VRAM = 0x7E2F                 # row 17, column 15
VISUAL_VRAM = 0x7E70                # row 19, column 16
FUNDS_VRAM = 0x7EB1                 # row 21, column 17
BONUS_FLAG = 0x1D08                 # read by Stage_LoadAndInit at $00:8B7D
# The value font is the password alphabet plus E and O: '0'-'9' at $02, then
# B C D F G H J K L M N P Q R S T V X Y Z E O. No A, I or U.
TILE_O, TILE_N, TILE_F, TILE_BLANK = 0x21, 0x16, 0x0F, 0x00
TILE_ATTR = 0x2000                  # the priority bit every value tile carries
TRACK_COUNT = 16             # the shipped code only ever sends 0-5 to $2140,
                             # but the driver may know more; 16 leaves room to
                             # listen without straying into the $8x commands
FRAME_COUNT = 16             # MechAnim_Step5_MapAndFlip's CMP #$0010

# Buttons as the game sees them in the $18 newly-pressed mirror.
DOWN, UP, LEFT, RIGHT, FIRE = 0x2400, 0x0800, 0x0200, 0x0100, 0x8080
TOGGLE = 0x9380                     # the mask the shipped SOUND row uses


class Asm:
    """Minimal two-pass 65816 assembler: emit against labels, then fix up."""

    def __init__(self, org):
        self.org = org
        self.buf = bytearray()
        self.labels = {}
        self.fix = []

    def here(self):
        return self.org + len(self.buf)

    def label(self, name):
        if name in self.labels:
            raise KeyError(f'duplicate label {name!r}')
        self.labels[name] = self.here()

    def raw(self, *vals):
        self.buf.extend(vals)

    def _operand(self, target, size):
        if isinstance(target, str):
            self.fix.append((len(self.buf), target, size))
            self.buf.extend([0] * size)
        else:
            self.buf.extend((target >> (8 * i)) & 0xFF for i in range(size))

    def op(self, code, target=None, size=0):
        self.buf.append(code)
        if size:
            self._operand(target, size)

    def branch(self, code, name):
        self.buf.append(code)
        self.fix.append((len(self.buf), name, 'rel'))
        self.buf.append(0)

    # implied
    php = lambda s: s.op(0x08)
    plp = lambda s: s.op(0x28)
    pha = lambda s: s.op(0x48)
    pla = lambda s: s.op(0x68)
    phx = lambda s: s.op(0xDA)
    plx = lambda s: s.op(0xFA)
    rts = lambda s: s.op(0x60)
    inc_a = lambda s: s.op(0x1A)
    dec_a = lambda s: s.op(0x3A)
    asl_a = lambda s: s.op(0x0A)
    tax = lambda s: s.op(0xAA)
    txa = lambda s: s.op(0x8A)
    tya = lambda s: s.op(0x98)
    clc = lambda s: s.op(0x18)
    sec = lambda s: s.op(0x38)

    def rep(self, v): self.op(0xC2, v, 1)
    def sep(self, v): self.op(0xE2, v, 1)
    def cmp_abs(self, a): self.op(0xCD, a, 2)
    def lda_imm(self, v): self.op(0xA9, v, 2)
    def ldy_imm(self, v): self.op(0xA0, v, 2)
    def bit_imm(self, v): self.op(0x89, v, 2)
    def cmp_imm(self, v): self.op(0xC9, v, 2)
    def sbc_imm(self, v): self.op(0xE9, v, 2)
    def adc_imm(self, v): self.op(0x69, v, 2)
    def lda_dp(self, d): self.op(0xA5, d, 1)
    def sta_dp(self, d): self.op(0x85, d, 1)
    def ldx_dp(self, d): self.op(0xA6, d, 1)
    def and_imm(self, v): self.op(0x29, v, 2)
    def lda_absy(self, a): self.op(0xB9, a, 2)
    def lda_abs(self, a): self.op(0xAD, a, 2)
    def sta_abs(self, a): self.op(0x8D, a, 2)
    def stz_abs(self, a): self.op(0x9C, a, 2)
    def lda_longx(self, a): self.op(0xBF, a, 3)
    def sta_longx(self, a): self.op(0x9F, a, 3)
    def jsr(self, a): self.op(0x20, a, 2)
    def jsl(self, a): self.op(0x22, a, 3)
    def beq(self, n): self.branch(0xF0, n)
    def bne(self, n): self.branch(0xD0, n)
    def bcc(self, n): self.branch(0x90, n)
    def bra(self, n): self.branch(0x80, n)
    def word(self, target): self._operand(target, 2)

    def link(self):
        for pos, name, kind in self.fix:
            if name not in self.labels:
                raise KeyError(f'undefined label {name!r}')
            target = self.labels[name]
            if kind == 'rel':
                delta = target - (self.org + pos + 1)
                if not -128 <= delta <= 127:
                    raise ValueError(f'branch to {name} is {delta} bytes away')
                self.buf[pos] = delta & 0xFF
            else:
                for i in range(kind):
                    self.buf[pos + i] = (target >> (8 * i)) & 0xFF
        return bytes(self.buf)


def emit_wrap(a, var, count, delta, tag):
    """var = (var + delta) mod count, in whichever direction."""
    a.lda_abs(var)
    if delta > 0:
        a.inc_a()
        a.cmp_imm(count)
        a.bcc(f'{tag}_store')
        a.lda_imm(0)
    else:
        a.bne(f'{tag}_dec')
        a.lda_imm(count)
        a.label(f'{tag}_dec')
        a.dec_a()
    a.label(f'{tag}_store')
    a.sta_abs(var)


def emit_draw(a, var, vram, digits, tag):
    """Queue `digits` digit tiles for `var` at `vram` on the $0400 list."""
    a.ldx_dp(0x30)
    a.lda_imm(digits)
    a.sta_longx(VRAM_QUEUE)
    a.lda_imm(vram)
    a.sta_longx(VRAM_QUEUE + 2)
    a.lda_abs(var)
    if digits == 2:
        a.ldy_imm(0x0000)                 # tens digit -> table offset 0
        a.cmp_imm(10)
        a.bcc(f'{tag}_ones')
        a.ldy_imm(0x0002)                 # ... or offset 2
        a.sec()
        a.sbc_imm(10)
        a.label(f'{tag}_ones')
        a.pha()                           # keep the ones value
        a.phx()                           # keep the queue cursor
        a.tya()
        a.tax()
        a.lda_longx(DIGIT_TILES)
        a.plx()
        a.sta_longx(VRAM_QUEUE + 4)
        a.pla()
    a.asl_a()
    a.phx()
    a.tax()
    a.lda_longx(DIGIT_TILES)
    a.plx()
    a.sta_longx(VRAM_QUEUE + 2 + 2 * digits)
    a.txa()
    a.clc()
    a.adc_imm(4 + 2 * digits)
    a.sta_dp(0x30)


def build():
    a = Asm(NEW_BASE)

    a.label('table')
    slots = ['s0', 's1', 's2', 's3', 's4', 's5', 's6', 's7', 's8', 's9',
             's10', 'sound_test', 's12', 's13', 'visual_test', 's15',
             'funds_max']
    for name in slots:
        a.word(name)
    for slot, addr in SHIPPED.items():
        a.labels[slots[slot]] = addr

    # ── SOUND TEST, cursor cell 4 (row 17) ───────────────────────────────
    a.label('sound_test')
    a.php()
    a.rep(0x30)
    a.jsr(MECH_STEP)
    a.lda_imm(SOUND_CELL)
    a.jsr(HIGHLIGHT_ROW)
    a.jsr('draw_track')
    a.lda_dp(0x18)
    a.bit_imm(DOWN)
    a.beq('st_up')
    a.lda_imm(14)                         # -> VISUAL TEST
    a.sta_dp(0x82)
    a.bra('st_done')
    a.label('st_up')
    a.bit_imm(UP)
    a.beq('st_right')
    a.lda_imm(10)                         # -> SOUND
    a.sta_dp(0x82)
    a.bra('st_done')
    a.label('st_right')
    a.bit_imm(RIGHT)
    a.beq('st_left')
    emit_wrap(a, TRACK_VAR, TRACK_COUNT, +1, 'stR')
    a.jsr('send_song')                    # audition it as you scroll
    a.bra('st_done')
    a.label('st_left')
    a.bit_imm(LEFT)
    a.beq('st_fire')
    emit_wrap(a, TRACK_VAR, TRACK_COUNT, -1, 'stL')
    a.jsr('send_song')
    a.bra('st_done')
    a.label('st_fire')
    a.bit_imm(FIRE)
    a.beq('st_done')
    a.jsr('send_song')
    a.label('st_done')
    a.plp()
    a.rts()

    # The music port takes the id and nothing else. No CMP / INC A here: that
    # trick belongs to the sound-effect port $2143, where the ids are even and
    # each owns its successor as a spare. On $2140 an id is a song, so sending
    # id + 1 asks for a *different* piece of music -- which is exactly what
    # went wrong when this row appeared to work only once. Pressing A on the
    # song already playing does nothing, because the driver reacts to a change
    # on the port; scrolling is what auditions.
    a.label('send_song')
    a.php()
    a.sep(0x20)
    a.lda_abs(TRACK_VAR)
    a.sta_abs(APU_MUSIC_PORT)
    a.plp()
    a.rts()

    a.label('draw_track')
    a.php()
    a.rep(0x30)
    emit_draw(a, TRACK_VAR, SOUND_VRAM, 2, 'trk')
    a.plp()
    a.rts()

    # ── VISUAL TEST, cursor cell 6 (row 19) ──────────────────────────────
    a.label('visual_test')
    a.php()
    a.rep(0x30)
    a.jsr(MECH_STEP)
    a.lda_abs(FRAME_VAR)                  # undo the pipeline's own advance so
    a.sta_abs(0x1DF2)                     # the chosen frame keeps being loaded
    a.lda_imm(VISUAL_CELL)
    a.jsr(HIGHLIGHT_ROW)
    a.jsr('draw_frame')
    a.lda_dp(0x18)
    a.bit_imm(DOWN)
    a.beq('vt_up')
    a.lda_imm(16)                         # -> FUNDS-ENG MAX
    a.sta_dp(0x82)
    a.bra('vt_done')
    a.label('vt_up')
    a.bit_imm(UP)
    a.beq('vt_right')
    a.lda_imm(11)                         # -> SOUND TEST
    a.sta_dp(0x82)
    a.bra('vt_done')
    a.label('vt_right')
    a.bit_imm(RIGHT)
    a.beq('vt_left')
    emit_wrap(a, FRAME_VAR, FRAME_COUNT, +1, 'vtR')
    a.stz_abs(0x1DF4)                     # restart the six-step loader now
    a.bra('vt_done')
    a.label('vt_left')
    a.bit_imm(LEFT)
    a.beq('vt_done')
    emit_wrap(a, FRAME_VAR, FRAME_COUNT, -1, 'vtL')
    a.stz_abs(0x1DF4)
    a.label('vt_done')
    a.plp()
    a.rts()

    a.label('draw_frame')
    a.php()
    a.rep(0x30)
    emit_draw(a, FRAME_VAR, VISUAL_VRAM, 2, 'frm')
    a.plp()
    a.rts()

    # ── FUNDS-ENG MAX, cursor cell 8 (row 21) ────────────────────────────
    # This one restores a UI, not a feature: Stage_LoadAndInit already reads
    # $1D08 and forces the player's funds and energy to $2710 when it is 1.
    # The bonus password is the only shipped way to set it.
    a.label('funds_max')
    a.php()
    a.rep(0x30)
    a.jsr(MECH_STEP)
    a.lda_imm(FUNDS_CELL)
    a.jsr(HIGHLIGHT_ROW)
    a.jsr('draw_funds')
    a.lda_dp(0x18)
    a.bit_imm(DOWN)
    a.beq('fm_up')
    a.lda_imm(15)                         # -> EXIT
    a.sta_dp(0x82)
    a.bra('fm_done')
    a.label('fm_up')
    a.bit_imm(UP)
    a.beq('fm_toggle')
    a.lda_imm(14)                         # -> VISUAL TEST
    a.sta_dp(0x82)
    a.bra('fm_done')
    a.label('fm_toggle')
    a.bit_imm(TOGGLE)
    a.beq('fm_done')
    a.lda_abs(BONUS_FLAG)                 # a true 0/1 toggle: Stage_LoadAndInit
    a.and_imm(0x0001)                     # tests DEC A / BNE, so only an exact
    a.op(0x49, 0x0001, 2)                 # 1 counts -- EOR #$0001
    a.sta_abs(BONUS_FLAG)
    a.label('fm_done')
    a.plp()
    a.rts()

    a.label('draw_funds')
    a.php()
    a.rep(0x30)
    a.ldx_dp(0x30)
    a.lda_imm(3)
    a.sta_longx(VRAM_QUEUE)
    a.lda_imm(FUNDS_VRAM)
    a.sta_longx(VRAM_QUEUE + 2)
    a.lda_abs(BONUS_FLAG)
    a.and_imm(0x0001)
    a.beq('fm_off')
    a.ldy_imm(0x0006)
    a.bra('fm_copy')
    a.label('fm_off')
    a.ldy_imm(0x0000)
    a.label('fm_copy')
    a.lda_absy('onoff0')
    a.sta_longx(VRAM_QUEUE + 4)
    a.lda_absy('onoff2')
    a.sta_longx(VRAM_QUEUE + 6)
    a.lda_absy('onoff4')
    a.sta_longx(VRAM_QUEUE + 8)
    a.txa()
    a.clc()
    a.adc_imm(10)
    a.sta_dp(0x30)
    a.plp()
    a.rts()

    a.label('onoff0')                     # Y = 0 reads OFF, Y = 6 reads ON
    a.word(TILE_ATTR | TILE_O)
    a.label('onoff2')
    a.word(TILE_ATTR | TILE_F)
    a.label('onoff4')
    a.word(TILE_ATTR | TILE_F)
    a.word(TILE_ATTR | TILE_O)
    a.word(TILE_ATTR | TILE_N)
    a.word(TILE_ATTR | TILE_BLANK)

    return a.link(), a.labels


def make_ips(original, patched):
    """Standard IPS: 'PATCH', then 3-byte offset, 2-byte length, data, 'EOF'."""
    if len(original) != len(patched):
        raise ValueError('IPS needs two images of the same length')
    out = bytearray(b'PATCH')
    i, n = 0, len(original)
    while i < n:
        if original[i] == patched[i]:
            i += 1
            continue
        start = i
        same = 0
        while i < n and same < 6:          # end a record after a short match,
            if original[i] == patched[i]:  # rather than splitting on every byte
                same += 1
            else:
                same = 0
            i += 1
        end = i - same
        chunk = patched[start:end]
        while chunk:
            piece, chunk = chunk[:0xFFFF], chunk[0xFFFF:]
            if start == 0x454F46:          # an offset that spells 'EOF'
                raise ValueError('record starts at the IPS terminator offset')
            out += start.to_bytes(3, 'big') + len(piece).to_bytes(2, 'big') + piece
            start += len(piece)
    out += b'EOF'
    return bytes(out)


def lorom(addr):
    bank, off = (addr >> 16) & 0x7F, addr & 0xFFFF
    if off < 0x8000:
        raise ValueError(f'${addr:06X} is not LoROM-mappable')
    return bank * 0x8000 + (off - 0x8000)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('rom')
    ap.add_argument('-o', '--out', help='write a patched copy of the ROM')
    ap.add_argument('--ips', help='write an IPS patch instead, carrying no game data')
    ap.add_argument('--map', action='store_true', help='print the code layout')
    args = ap.parse_args()
    if not args.out and not args.ips:
        ap.error('give -o, --ips, or both')

    data = bytearray(open(args.rom, 'rb').read())
    code, labels = build()

    start = lorom(NEW_BASE)
    end = start + len(code)
    if any(b != 0xFF for b in data[start:end]):
        raise SystemExit(f'refusing to write: ${NEW_BASE:04X} + {len(code)} '
                         'bytes is not blank in this ROM')

    data[start:end] = code
    table = labels['table']
    data[lorom(DISPATCH_OPERAND)] = table & 0xFF
    data[lorom(DISPATCH_OPERAND) + 1] = (table >> 8) & 0xFF
    data[lorom(PASSWORD_UP_IMM)] = 15     # PASSWORD, cursor up -> EXIT
    data[lorom(EXIT_UP_IMM)] = 16         # EXIT, cursor up -> FUNDS-ENG MAX
    src = lorom(PALETTE_ORIGINAL)
    data[lorom(PALETTE_BLACKOUT):lorom(PALETTE_BLACKOUT) + 8] = data[src:src + 8]

    if args.out:
        open(args.out, 'wb').write(data)
        print(f'{args.rom} -> {args.out}')
    if args.ips:
        patch = make_ips(open(args.rom, 'rb').read(), bytes(data))
        open(args.ips, 'wb').write(patch)
        print(f'{args.rom} -> {args.ips}  ({len(patch)} bytes, no game data)')
    print(f'  {len(code)} bytes of new code at $00:{NEW_BASE:04X}; '
          f'{0xFFC0 - NEW_BASE - len(code)} bytes of the free run still spare')
    print(f'  state table relocated to $00:{table:04X}, 17 entries')
    print('  3 shipped bytes changed, and the 8-byte palette blackout undone')
    if args.map:
        for name, addr in sorted(labels.items(), key=lambda kv: kv[1]):
            if addr >= NEW_BASE:
                print(f'    $00:{addr:04X}  {name}')


if __name__ == '__main__':
    main()
