"""Metal Marines LZ-style decompressor (Python port of tools/decompress.cpp).

Same algorithm, byte for byte: a control-byte bitmask stream where LSB=1
copies one literal byte from the input, LSB=0 is an LZ77-style
back-reference (next two bytes are length, negative-offset-from-current-
output-position, with length==0 meaning 256), ctrl==0x00 terminates the
whole stream, ctrl==0x01 ends the current control-byte group.

Operates directly on a raw file offset into metalmarines.sfc (no bank
translation -- matches decompress.cpp's fseek-based behavior exactly), so
`rom_pos` values here are the same numbers you'd pass to that tool.

Usage: python decompress.py <rom_pos_hex> [max_bytes]
Prints stats and writes <rom_pos_hex>.bin next to this script's cwd.
"""
import sys


def decompress(rom, rom_pos, max_out=0x20000, max_read=0x40000):
    rpos = rom_pos
    out = bytearray()
    read_count = 0
    while True:
        if rpos >= len(rom) or read_count > max_read or len(out) > max_out:
            break
        ctrl = rom[rpos]
        rpos += 1
        read_count += 1
        if ctrl == 0x00:
            break
        while ctrl > 0x01:
            if ctrl & 1:
                if rpos >= len(rom):
                    break
                chr_ = rom[rpos]
                rpos += 1
                read_count += 1
                out.append(chr_)
            else:
                if rpos + 1 >= len(rom):
                    break
                lz1 = rom[rpos]
                rpos += 1
                lz2 = rom[rpos]
                rpos += 1
                read_count += 1
                lz_len = 256 if lz1 == 0 else lz1
                bpos = len(out)
                lz_off = bpos + lz2
                if lz_off > bpos:
                    lz_off -= 0x100
                if lz_off == bpos:
                    lz_off = bpos - 0x100
                for i in range(lz_len):
                    src = lz_off + i
                    out.append(out[src] if 0 <= src < len(out) else 0)
            ctrl >>= 1
            if len(out) > max_out or read_count > max_read:
                break
    return bytes(out), rpos


if __name__ == '__main__':
    rom_path = 'metalmarines.sfc'
    rom_pos = int(sys.argv[1], 16)
    max_out = int(sys.argv[2], 16) if len(sys.argv) > 2 else 0x20000
    with open(rom_path, 'rb') as f:
        rom = f.read()
    out, end_pos = decompress(rom, rom_pos, max_out=max_out)
    ratio = len(out) / max(1, (end_pos - rom_pos))
    print(f'rom_pos=0x{rom_pos:06x} end_pos=0x{end_pos:06x} '
          f'in_bytes={end_pos - rom_pos} out_bytes={len(out)} ratio={ratio:.2f}')
    out_path = f'{rom_pos:06x}.bin'
    with open(out_path, 'wb') as f:
        f.write(out)
    print(f'wrote {out_path}')
