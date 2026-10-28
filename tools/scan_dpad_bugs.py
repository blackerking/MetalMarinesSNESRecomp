"""Scan the ROM for 16-bit joypad reads and their direction tests.

HISTORICAL NOTE, read before trusting a hit. This started life as a scanner
for a "D-pad bug family" believed to be shipped in the ROM: 16-bit reads of
$1001/$1005 and `BIT/AND #$0X00` tests against dp $11/$19, which appeared to
be structurally-always-zero bytes. Five groups of sites were patched on that
basis.

The premise was false. The SNES auto-read yields one 16-bit value,
BYsS UDLR AXlr 0000, so $4219 (JOY1H) is the HIGH half and carries B, Y,
Select, Start and the D-pad; $4218 (JOY1L) carries A, X, L, R and four
always-zero bits. The shared runner returned the two halves swapped, so the
D-pad landed in the low byte and the nibble these instructions test read as
zero. Fixed in patches/0002; the ROM patches are removed. See
docs/ROM_MAP.md.

So the patterns below match *correct, ordinary joypad code*:

  A. `LDA $1001` / `LDA $1005` -- the high byte of the held-state and
     effective-trigger words, i.e. the directions. Normal.
  B. 16-bit `LDA $10`/`LDA $18` then `BIT/AND #$0100/0200/0400/0800` --
     Right/Left/Down/Up tested against dp $11/$19. Normal.

The scanner is still useful as an *index*: it locates every screen's
direction-handling code, which is otherwise hard to find behind this game's
indirect `JMP (table,X)` dispatchers. Treat output as a map of input
handlers, never as a patch list.
This scans for both, plus any other read of a known-dead byte, so screens
nobody has play-tested yet can be checked without waiting for a bug report.

Hits are CANDIDATES, not confirmed bugs -- a direct-page operand only means
what the D register makes it mean, and this scanner assumes D=0 (verify with
MM_ADDR_TRACE before patching anything; a $1300 D register already produced
one false positive during the original investigation).

Usage: python tools/scan_dpad_bugs.py [rom]
"""
import sys
from collections import defaultdict

# Bytes that are structurally always zero, and the byte that actually holds
# the data they're one off from.
DEAD_ABS = {0x1001: 0x1000, 0x1003: 0x1002, 0x1005: 0x1004}
DEAD_DP = {0x11: 0x10, 0x19: 0x18}
# Direction-shaped masks in the HIGH byte of a 16-bit immediate: testing
# bits 8-11 means testing the dead byte's low nibble.
DIR_HI_MASKS = {0x01, 0x02, 0x03, 0x04, 0x08, 0x0c, 0x0f}

LOAD_ABS = {0xad: 'LDA', 0xae: 'LDX', 0xac: 'LDY', 0x2d: 'AND', 0x0d: 'ORA',
            0xcd: 'CMP', 0x2c: 'BIT'}
LOAD_LONG = {0xaf: 'LDA', 0x2f: 'AND', 0x0f: 'ORA', 0xcf: 'CMP'}
LOAD_DP = {0xa5: 'LDA', 0xa6: 'LDX', 0xa4: 'LDY', 0x25: 'AND', 0x05: 'ORA',
           0xc5: 'CMP', 0x24: 'BIT'}
IMM_TEST = {0x89: 'BIT', 0x29: 'AND', 0xc9: 'CMP'}


def loc(off):
    return f'{off // 0x8000:02x}:{0x8000 + (off % 0x8000):04x}'


def scan(rom):
    hits = defaultdict(list)

    for i in range(len(rom) - 3):
        op = rom[i]

        # --- A: absolute/long read of a known-dead byte -------------------
        if op in LOAD_ABS:
            addr = rom[i + 1] | (rom[i + 2] << 8)
            if addr in DEAD_ABS:
                hits['A_abs'].append(
                    (i, f'{LOAD_ABS[op]} ${addr:04x}  (dead; data is at '
                        f'${DEAD_ABS[addr]:04x})'))
        if op in LOAD_LONG:
            addr = rom[i + 1] | (rom[i + 2] << 8)
            bank = rom[i + 3]
            if addr in DEAD_ABS and bank in (0x00, 0x7e):
                hits['A_long'].append(
                    (i, f'{LOAD_LONG[op]} ${bank:02x}{addr:04x}  (dead; data '
                        f'is at ${bank:02x}{DEAD_ABS[addr]:04x})'))

        # --- B: 16-bit dp load of $10/$18 then a high-byte direction mask --
        if op in LOAD_DP and rom[i + 1] in (0x10, 0x18):
            src = rom[i + 1]
            # look ahead a short way for BIT/AND/CMP #imm16 with a dir mask
            # sitting in the HIGH byte
            for k in range(i + 2, min(i + 12, len(rom) - 2)):
                if rom[k] in IMM_TEST:
                    lo, hi = rom[k + 1], rom[k + 2]
                    if lo == 0x00 and hi in DIR_HI_MASKS:
                        hits['B_nibble'].append(
                            (k, f'{LOAD_DP[op]} ${src:02x} (dp) then '
                                f'{IMM_TEST[rom[k]]} #${hi:02x}00  -- tests '
                                f'${DEAD_DP[src + 1]:02x}\'s dead nibble, not '
                                f'${src:02x}\'s'))
                    break
                # stop at anything that plausibly ends the sequence
                if rom[k] in (0x60, 0x6b, 0x40, 0x4c, 0x5c, 0x22, 0x20):
                    break

        # --- C: any direct-page read of a dead mirror byte ----------------
        if op in LOAD_DP and rom[i + 1] in DEAD_DP:
            b = rom[i + 1]
            hits['C_dp'].append(
                (i, f'{LOAD_DP[op]} ${b:02x} (dp)  (dead mirror; real bits '
                    f'are at ${DEAD_DP[b]:02x})'))

    return hits


FIXED = {
    0x4fa7, 0x448e,                          # A: 00:CFA7, 00:C48E
    0x1ac7e, 0x1acab, 0x1acd8, 0x1ad14,      # B: 03:AC7E/ACAB/ACD8/AD14
}


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else 'metalmarines.sfc'
    with open(path, 'rb') as f:
        rom = f.read()
    hits = scan(rom)

    titles = {
        'A_abs': 'A. Absolute read of an always-zero high byte',
        'A_long': 'A. Long read of an always-zero high byte',
        'B_nibble': 'B. 16-bit dp $10/$18 load tested against the dead nibble',
        'C_dp': 'C. Direct-page read of a dead mirror byte ($11/$19)',
    }
    total = new = 0
    for key in ('A_abs', 'A_long', 'B_nibble', 'C_dp'):
        rows = hits.get(key, [])
        if not rows:
            continue
        print(f'\n{titles[key]}  ({len(rows)} hit(s))')
        for off, desc in rows:
            total += 1
            # a hit is "already fixed" if it or its operand sits on a patched site
            fixed = any(abs(off - f) <= 2 for f in FIXED)
            if not fixed:
                new += 1
            print(f'  {"[FIXED] " if fixed else "[      ] "}{loc(off)}  {desc}')

    print(f'\n{total} candidate(s); {new} not on a known-patched site.')
    print('Candidates are NOT confirmed bugs -- direct-page operands depend on '
          'the D register\n(this scanner assumes D=0). Verify with '
          'MM_ADDR_TRACE / MM_WATCH before patching.')


if __name__ == '__main__':
    main()
