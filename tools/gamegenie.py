"""Decode SNES Game Genie codes to (ROM address, value).

A SNES Game Genie code is 8 characters from the alphabet "DF4709156BC8A23E",
conventionally written XXXX-YYYY. Mapping each character to its index gives
8 nibbles = 32 bits: the top byte is the replacement VALUE, and the low 24
bits are the target address with its nibbles deliberately shuffled.

The address is recovered by a fixed bit permutation (each source bit range
appears exactly once, so it's a bijection on 24 bits):

    bits 10-13 -> 20-23     bits  2-5  -> 16-19
    bits 20-23 -> 12-15     bits  0-1  -> 10-11
    bits 14-15 ->  8-9      bits 16-19 ->  4-7
    bits  6-9  ->  0-3

The result is a 24-bit SNES address (bank:offset). For this LoROM cart the
file offset is bank*0x8000 + (offset - 0x8000).

Usage:
    python tools/gamegenie.py DD25-04AD [more codes...]
    python tools/gamegenie.py --rom metalmarines.sfc DD25-04AD   # show context
"""
import argparse

KEY = 'DF4709156BC8A23E'


def decode(code):
    c = code.replace('-', '').replace(' ', '').upper()
    if len(c) != 8 or any(ch not in KEY for ch in c):
        raise ValueError(f'not a valid SNES Game Genie code: {code!r}')
    v = 0
    for ch in c:
        v = (v << 4) | KEY.index(ch)
    value = (v >> 24) & 0xff
    a = v & 0xffffff
    addr = (((a & 0x003c00) << 10) |
            ((a & 0x00003c) << 14) |
            ((a & 0xf00000) >> 8) |
            ((a & 0x000003) << 10) |
            ((a & 0x00c000) >> 6) |
            ((a & 0x0f0000) >> 12) |
            ((a & 0x0003c0) >> 6))
    return addr, value


def encode(addr, value):
    """(SNES bank:offset, byte) -> a Game Genie code. Inverse of decode()."""
    if not (0 <= addr <= 0xffffff and 0 <= value <= 0xff):
        raise ValueError(f'out of range: addr={addr:#x} value={value:#x}')
    def bits(src, lo, n):
        return (src >> lo) & ((1 << n) - 1)
    a = ((bits(addr, 20, 4) << 10) |
         (bits(addr, 16, 4) << 2) |
         (bits(addr, 12, 4) << 20) |
         (bits(addr, 10, 2) << 0) |
         (bits(addr, 8, 2) << 14) |
         (bits(addr, 4, 4) << 16) |
         (bits(addr, 0, 4) << 6))
    v = (value << 24) | a
    code = ''.join(KEY[(v >> sh) & 0xf] for sh in range(28, -1, -4))
    assert decode(code) == (addr, value), 'encode/decode disagree'
    return code[:4] + '-' + code[4:]


def lorom_file_off(addr):
    """SNES bank:offset -> flat file offset for a LoROM cart, or None."""
    bank, off = (addr >> 16) & 0xff, addr & 0xffff
    if off < 0x8000:
        return None
    return (bank & 0x7f) * 0x8000 + (off - 0x8000)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('codes', nargs='+')
    ap.add_argument('--rom')
    a = ap.parse_args()

    rom = None
    if a.rom:
        with open(a.rom, 'rb') as f:
            rom = f.read()

    for code in a.codes:
        addr, value = decode(code)
        off = lorom_file_off(addr)
        line = f'{code:<10} -> SNES ${addr:06X}  value ${value:02X}'
        if off is None:
            line += '   (offset < $8000: not LoROM-mappable)'
        else:
            line += f'   file 0x{off:06X}'
            if rom is not None:
                if off < len(rom):
                    line += f'   currently ${rom[off]:02X}'
                    ctx = ' '.join(f'{b:02x}' for b in rom[max(0, off - 4):off + 5])
                    line += f'\n{"":14}context: {ctx}   (target is byte 5)'
                else:
                    line += '   (past end of ROM)'
        print(line)


if __name__ == '__main__':
    main()
