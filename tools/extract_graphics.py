"""Find and extract every compressed graphics asset in Metal Marines.

Rather than working from a hand-collected list of ROM offsets, this walks the
ROM's own code: it finds every `JSL $00DA8B` (the LZ-style decompressor whose
algorithm tools/decompress.py implements), parses the register setup the ROM
performs immediately before each call, and decompresses whatever that call
would have loaded.

The setup idiom, repeated at ~40 sites (see docs/ROM_MAP.md):

    PEA #$NNNN      ; NN == NN, the source data bank
    PLB [; PLB]     ; DB = NN
    LDX #$SSSS      ; source address within that bank
    LDY #$DDDD      ; destination VRAM word address
    JSL $00DA8B     ; decompress ROM -> VRAM

so (bank, X) is a full 24-bit source pointer and Y says where in VRAM it
lands -- which in turn hints at the bit depth (see the manifest's `dest`).

Sources with an address below $8000 are WRAM (bank $7F), i.e. re-compressing
something already in RAM rather than a ROM asset; those are listed in the
manifest but not extracted.

Usage:
    python tools/extract_graphics.py [--out DIR] [--png] [--rom FILE]

Writes DIR/<bank>_<addr>.bin per asset plus DIR/manifest.tsv. With --png also
renders each asset as a tile sheet at 2bpp and 4bpp (the two depths this ROM
actually uses) so they can be eyeballed. Output is gitignored -- it's derived
from the copyrighted ROM.
"""
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from decompress import decompress  # noqa: E402

DECOMP_ENTRY = (0x22, 0x8b, 0xda, 0x00)  # JSL $00DA8B

# Indexed pointer tables feeding the decompressor, found by disassembling the
# call sites whose setup ISN'T plain immediates (see docs/ROM_MAP.md). Each
# yields (bank, addr, dest_vram, label) tuples. These cover ROM regions the
# immediate-operand call sites never touch at all -- notably banks $14-$17 and
# $28-$29, which a hand-collected offset list would have no reason to find.
def table_a690(rom):
    """03:A690 -- 10 rows x 16 bytes, 4 assets per row (addr, bank, bank_dup).

    Reached from 03:A5FF: `AND #$00FE; ASL; ASL; ASL` -> 16-byte stride, so
    entry N lives at A690 + N*16 and each row loads 4 assets to fixed VRAM
    destinations (03:A613/A626/A639/A64B).
    """
    base = 3 * 0x8000 + (0xa690 - 0x8000)
    dests = (0x0000, 0x6000, 0x2000, 0x6400)
    out = []
    for row in range(64):
        r = rom[base + row * 16: base + row * 16 + 16]
        if len(r) < 16:
            break
        ents = []
        for e in range(4):
            addr = r[e * 4] | (r[e * 4 + 1] << 8)
            b1, b2 = r[e * 4 + 2], r[e * 4 + 3]
            if b1 != b2 or not (0x08 <= b1 <= 0x3f) or addr < 0x8000:
                ents = None
                break
            ents.append((b1, addr))
        if ents is None:
            break
        for i, (bk, addr) in enumerate(ents):
            out.append((bk, addr, dests[i], f'a690_row{row}_{i}'))
    return out


def table_d94e(rom):
    """02:D94E -- addr-only entries; bank is $28, or $29 once index >= 6.

    From 02:D932: `ASL; TAX; LDA $02D94E,X; CPX #$000C` -- the compare's carry
    picks the bank, so entries 0-5 are bank $28 and 6+ are bank $29.
    """
    base = 2 * 0x8000 + (0xd94e - 0x8000)
    out = []
    for i in range(32):
        addr = rom[base + i * 2] | (rom[base + i * 2 + 1] << 8)
        if addr < 0x8000:
            break
        bank = 0x28 if i < 6 else 0x29
        if bank * 0x8000 + (addr - 0x8000) >= len(rom):
            break
        out.append((bank, addr, 0x0000, f'd94e_{i}'))
    return out


def table_ba11(rom):
    """03:BA11 -- stage-indexed pairs, remapped through 03:B9FD.

    From 03:B9BA: `LDX $1D00; LDA $B9FD,X; AND #$00FF; TAY` then
    `LDX $BA11,Y / LDA $BA13,Y` (-> VRAM $0000) and
    `LDX $BA21,Y / LDA $BA23,Y` (-> VRAM $3000). The remap table only ever
    yields Y in {0,4,8,$C}, so there are 4 distinct pairs.
    """
    base = 3 * 0x8000 + (0xba11 - 0x8000)
    out = []
    for y in (0x0, 0x4, 0x8, 0xc):
        for delta, dest in ((0x00, 0x0000), (0x10, 0x3000)):
            o = base + y + delta
            addr = rom[o] | (rom[o + 1] << 8)
            bank = rom[o + 2]
            if addr < 0x8000 or not (0x08 <= bank <= 0x3f):
                continue
            out.append((bank, addr, dest, f'ba11_y{y:x}_{"a" if delta == 0 else "b"}'))
    return out


INDEXED_TABLES = (table_a690, table_d94e, table_ba11)


def file_off(bank, addr):
    """LoROM: bank:addr -> flat file offset. None for non-ROM (addr < $8000)."""
    if addr < 0x8000:
        return None
    return bank * 0x8000 + (addr - 0x8000)


def find_call_sites(rom):
    sites = []
    for i in range(len(rom) - 3):
        if (rom[i], rom[i + 1], rom[i + 2], rom[i + 3]) == DECOMP_ENTRY:
            sites.append(i)
    return sites


def parse_setup(rom, call_off, lookback=24):
    """Walk backwards from a JSL site for the PEA/PLB/LDX/LDY setup.

    Returns (bank, src_addr, dest_vram); any field may be None when the call
    site doesn't use the plain-immediate idiom (e.g. it's fed from a table or
    from registers set much earlier).
    """
    start = max(0, call_off - lookback)
    window = rom[start:call_off]

    src = dest = bank = None
    # LDX #imm16 (a2) / LDY #imm16 (a0), in either order, nearest the call.
    i = len(window) - 3
    seen = []
    while i >= 0 and len(seen) < 2:
        op = window[i]
        if op in (0xa2, 0xa0):
            imm = window[i + 1] | (window[i + 2] << 8)
            seen.append((op, imm, i))
            i -= 3
            continue
        break
    for op, imm, _ in seen:
        if op == 0xa2 and src is None:
            src = imm
        elif op == 0xa0 and dest is None:
            dest = imm

    # PEA #$NNNN (f4) with matching bytes, before any PLBs.
    j = i
    while j >= 0 and window[j] == 0xab:  # skip PLB(s)
        j -= 1
    if j >= 2 and window[j - 2] == 0xf4 and window[j - 1] == window[j]:
        bank = window[j - 1]

    return bank, src, dest


def pick_subpalette(data, bpp, pal_path):
    """Heuristic: pick the CGRAM sub-palette that best distinguishes this
    asset's pixels.

    A tileset only ever uses one of the SNES's sub-palettes, and nothing in
    the compressed data says which -- the pairing lives in the tilemap's
    per-tile attribute bits, which aren't extracted here. So: collect the
    palette indices the tile data actually uses, then score each candidate
    sub-palette by how many DISTINCT colours those indices map to (a
    sub-palette that maps half the used indices to the same black renders as
    mush; one that gives each a different colour is far more likely the
    intended one). Ties resolve to the lowest index.

    This is a heuristic, not ground truth -- always sanity-check the result,
    and pass an explicit --sub to tools/tiles2png.py when it guesses wrong.
    """
    from tiles2png import decode_tile, load_cgram
    bpt = 8 * bpp
    n = len(data) // bpt
    used = set()
    for t in range(min(n, 64)):  # sampling 64 tiles is plenty to see the range
        px = decode_tile(data, t * bpt, bpp)
        for r in range(8):
            used.update(px[r])
    if not used:
        return 0
    n_subs = 256 // (1 << bpp)
    best, best_score = 0, -1
    for sub in range(n_subs):
        pal = load_cgram(pal_path, sub, bpp)
        score = len({pal[i] for i in used if i < len(pal)})
        if score > best_score:
            best, best_score = sub, score
    return best


def verify_against_vram(rows, args):
    """Prove the extraction is correct by comparing it to the real machine.

    Given VRAM dumps captured from the running game (MM_VRAM_DUMP_PATH or the
    F9 hotkey), check whether each extracted asset appears byte-for-byte at
    exactly the VRAM address its call site said it would land at. A match is
    end-to-end proof of the decompression algorithm, the call-site parsing,
    AND the LoROM file-offset mapping all at once -- far stronger than
    "the PNG looks like graphics".

    Only assets whose screen was actually captured can match, so a low match
    count means "few dumps", not "broken extraction".
    """
    import glob
    vrams = {}
    for p in glob.glob(args.verify_vram):
        vrams[os.path.basename(p)] = open(p, 'rb').read()
    if not vrams:
        print(f'verify: no VRAM dumps matched {args.verify_vram!r}')
        return
    checked = matched = 0
    for r in rows:
        if not r['file'] or r['dest'] in ('', '?'):
            continue
        path = os.path.join(args.out, r['file'])
        if not os.path.exists(path):
            continue
        data = open(path, 'rb').read()
        if len(data) < 256:  # too short to be a meaningful match
            continue
        checked += 1
        dest = int(r['dest'], 16) * 2  # VRAM is word-addressed
        for name, v in vrams.items():
            if v[dest:dest + len(data)] == data:
                print(f'verify: MATCH {r["file"]} ({len(data)} bytes) at VRAM '
                      f'${r["dest"]} in {name}')
                matched += 1
                break
    print(f'verify: {matched}/{checked} assets found byte-exact in a VRAM dump '
          f'({len(vrams)} dump(s))')


def extract(rom, bank, src, off, row, args, seen_sources):
    """Decompress one asset, write it, fill `row`, and optionally render PNGs."""
    data, end = decompress(rom, off, max_out=args.max_out)
    name = f'{bank:02x}_{src:04x}.bin'
    with open(os.path.join(args.out, name), 'wb') as f:
        f.write(data)
    seen_sources[off] = name
    row['in_bytes'] = str(end - off)
    row['out_bytes'] = str(len(data))
    row['ratio'] = f'{len(data) / max(1, end - off):.2f}'
    row['file'] = name

    if not (args.png and data):
        return
    try:
        from tiles2png import decode_tile, make_palette, write_png, load_cgram
    except ImportError:
        return
    for bpp in (2, 4):
        bpt = 8 * bpp
        n = len(data) // bpt
        if n == 0:
            continue
        tpr = 16
        w, h = tpr * 8, ((n + tpr - 1) // tpr) * 8
        if args.pal:
            sub = pick_subpalette(data, bpp, args.pal)
            pal = load_cgram(args.pal, sub, bpp)
            row['pal_sub'] = str(sub)
        else:
            pal = make_palette(bpp)
        rgb = bytearray(w * h * 3)
        for t in range(n):
            tx, ty = (t % tpr) * 8, (t // tpr) * 8
            px = decode_tile(data, t * bpt, bpp)
            for r in range(8):
                for c in range(8):
                    cr, cg, cb = pal[px[r][c]]
                    o = ((ty + r) * w + tx + c) * 3
                    rgb[o], rgb[o + 1], rgb[o + 2] = cr, cg, cb
        write_png(os.path.join(args.out, f'{bank:02x}_{src:04x}_{bpp}bpp.png'),
                  w, h, bytes(rgb))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--rom', default='metalmarines.sfc')
    ap.add_argument('--out', default='extracted_assets')
    ap.add_argument('--png', action='store_true')
    ap.add_argument('--pal', help='CGRAM dump (MM_CGRAM_DUMP_PATH / F9) to render in real colour')
    ap.add_argument('--verify-vram', metavar='GLOB',
                    help='glob of VRAM dumps (MM_VRAM_DUMP_PATH / F9); check each '
                         'asset appears byte-exact at its predicted VRAM address')
    ap.add_argument('--max-out', type=lambda s: int(s, 16), default=0x20000)
    args = ap.parse_args()

    with open(args.rom, 'rb') as f:
        rom = f.read()

    os.makedirs(args.out, exist_ok=True)
    sites = find_call_sites(rom)
    print(f'{len(sites)} JSL $00DA8B call sites in {args.rom}')

    rows = []
    seen_sources = {}
    for call in sites:
        bank, src, dest = parse_setup(rom, call)
        call_bank = call // 0x8000
        call_addr = 0x8000 + (call % 0x8000)
        row = {
            'call': f'{call_bank:02x}:{call_addr:04x}',
            'bank': f'{bank:02x}' if bank is not None else '?',
            'src': f'{src:04x}' if src is not None else '?',
            'dest': f'{dest:04x}' if dest is not None else '?',
            'src_file': '', 'in_bytes': '', 'out_bytes': '', 'ratio': '', 'file': '', 'pal_sub': '',
            'note': '',
        }
        if bank is None or src is None:
            row['note'] = 'setup not immediate (table/register-fed)'
            rows.append(row)
            continue
        off = file_off(bank, src)
        if off is None:
            row['note'] = f'WRAM source ({bank:02x}:{src:04x}), not a ROM asset'
            rows.append(row)
            continue
        if off >= len(rom):
            row['note'] = 'source past end of ROM'
            rows.append(row)
            continue
        row['src_file'] = f'{off:06x}'

        if off in seen_sources:
            row['file'] = seen_sources[off]
            row['note'] = 'duplicate source (already extracted)'
            rows.append(row)
            continue

        extract(rom, bank, src, off, row, args, seen_sources)
        rows.append(row)

    # Indexed pointer tables (banks the immediate-operand sites never reach).
    for tf in INDEXED_TABLES:
        for bank, src, dest, label in tf(rom):
            off = file_off(bank, src)
            row = {
                'call': f'table:{label}', 'bank': f'{bank:02x}', 'src': f'{src:04x}',
                'dest': f'{dest:04x}', 'src_file': f'{off:06x}' if off else '',
                'in_bytes': '', 'out_bytes': '', 'ratio': '', 'file': '', 'pal_sub': '', 'note': '',
            }
            if off is None or off >= len(rom):
                row['note'] = 'source not in ROM'
            elif off in seen_sources:
                row['file'] = seen_sources[off]
                row['note'] = 'duplicate source (already extracted)'
            else:
                extract(rom, bank, src, off, row, args, seen_sources)
            rows.append(row)

    cols = ['call', 'bank', 'src', 'dest', 'src_file', 'in_bytes', 'out_bytes',
            'ratio', 'file', 'pal_sub', 'note']
    man = os.path.join(args.out, 'manifest.tsv')
    with open(man, 'w') as f:
        f.write('\t'.join(cols) + '\n')
        for r in rows:
            f.write('\t'.join(r[c] for c in cols) + '\n')

    if args.verify_vram:
        verify_against_vram(rows, args)

    extracted = len(seen_sources)
    unparsed = sum(1 for r in rows if r['note'].startswith('setup not'))
    wram = sum(1 for r in rows if r['note'].startswith('WRAM'))
    print(f'extracted {extracted} unique assets -> {args.out}/')
    print(f'  {unparsed} call sites fed from a table/registers (not immediates)')
    print(f'  {wram} call sites decompress from WRAM, not ROM')
    print(f'manifest: {man}')


if __name__ == '__main__':
    main()
