#!/usr/bin/env python3
"""Classify every ROM bank by what it actually holds.

Metal Marines is 1536KB -- 48 LoROM banks, $00-$2F -- and until now the
project knew what a handful of them were for and nothing about the rest.
This combines every independent signal the project has accumulated so a bank
gets classified on evidence rather than on a guess from one hex dump:

  executed      Which banks the CPU ever runs in, taken from the runner's own
                `banks_seen` bitmask over a cold boot plus every save state.
                This is authoritative for "is there code here".
  decompressed  Which byte ranges feed the LZ routine at 00:DA8B, from
                extracted_assets/manifest.tsv. Compressed graphics never
                appear in a DMA census because the CPU expands them and
                writes VRAM a word at a time.
  dma           Which ROM ranges are DMA'd straight to VRAM, from
                MM_DMA_CENSUS. This is what finds *raw*, uncompressed
                graphics -- the sprite banks and the dialogue font.
  text          Tilemap text runs, from dump_text.py.
  glyphs        2bpp tiles whose second bitplane is entirely zero, which is
                the signature of this game's fonts.
  entropy       Shannon entropy over the bank's bytes. Compressed data sits
                near 8.0, code and tilemaps well below, padding near 0.

Usage:
    python tools/bank_map.py
    python tools/bank_map.py --census-dir <dir with MM_DMA_CENSUS stderr logs>
    python tools/bank_map.py -o docs/BANK_MAP.md
"""
import argparse
import collections
import csv
import math
import os
import re

BANK_SIZE = 0x8000

# From `banks_seen` over a cold boot and all eight save states. 0x0d = 0,2,3.
EXECUTED = {0x00, 0x02, 0x03}


def entropy(data):
    if not data:
        return 0.0
    counts = collections.Counter(data)
    n = len(data)
    return -sum((c / n) * math.log2(c / n) for c in counts.values())


def glyph_run(data):
    """Longest *contiguous* run of font-shaped 2bpp tiles.

    A font-shaped tile has an all-zero second bitplane and a sane amount of
    ink. Counting such tiles in bulk is not enough -- banks $2D/$2E contain
    hundreds of them scattered about and no font at all, which is exactly the
    false positive a count produces. A real font is a contiguous strip, so
    measure the longest run instead.
    """
    best = cur = 0
    for o in range(0, len(data) - 16, 16):
        t = data[o:o + 16]
        ink = sum(bin(t[k]).count("1") for k in range(0, 16, 2))
        if not any(t[k] for k in range(1, 16, 2)) and 3 <= ink <= 48:
            cur += 1
            best = max(best, cur)
        else:
            cur = 0
    return best


def fill_byte(data):
    """(byte, fraction) of the most common byte -- catches $FF padding."""
    v, n = collections.Counter(data).most_common(1)[0]
    return v, n / len(data)


def load_manifest(path):
    """Byte ranges that feed the decompressor, per bank."""
    per_bank = collections.Counter()
    if not os.path.exists(path):
        return per_bank
    with open(path) as f:
        for r in csv.DictReader(f, delimiter="\t"):
            try:
                s = int(r["src_file"], 16)
                n = int(r["in_bytes"])
            except (ValueError, TypeError, KeyError):
                continue
            for off in range(s, s + n, BANK_SIZE):
                per_bank[off // BANK_SIZE] += min(BANK_SIZE, s + n - off)
    return per_bank


def load_census(directory):
    """Distinct ROM bytes seen going to VRAM by DMA, per bank.

    Ranges are merged, not summed. The same block is commonly DMA'd to two
    VRAM addresses (a double-buffered animation) and by every capture in the
    directory, so summing the reported sizes counted bank $2A at 34K -- more
    than the 32K the bank holds. What the column is meant to answer is "how
    much of this bank ever reaches VRAM raw", which is a set union.
    """
    per_bank = collections.defaultdict(list)
    if not directory or not os.path.isdir(directory):
        return collections.Counter()
    line_re = re.compile(r"^\s+([0-9a-f]{2}):([0-9a-f]{4})\s+size\s+(\d+)")
    for name in os.listdir(directory):
        with open(os.path.join(directory, name), errors="ignore") as f:
            for line in f:
                m = line_re.match(line)
                if not m:
                    continue
                bank, addr, size = int(m.group(1), 16), int(m.group(2), 16), int(m.group(3))
                if addr < 0x8000 or size == 0:   # WRAM source, or a no-op
                    continue
                start = bank * BANK_SIZE + (addr - 0x8000)
                per_bank[bank].append((start, start + size))
    out = collections.Counter()
    for bank, spans in per_bank.items():
        total, end = 0, -1
        for a, b in sorted(spans):
            if a > end:
                total += b - a
                end = b
            elif b > end:
                total += b - end
                end = b
        out[bank] = total
    return out


def load_text(path):
    per_bank = collections.Counter()
    if not os.path.exists(path):
        return per_bank
    for line in open(path, encoding="utf-8"):
        m = re.match(r"^0x[0-9a-f]{6}\s+([0-9a-f]{2}):", line)
        if m:
            per_bank[int(m.group(1), 16)] += 1
    return per_bank


# PCs whose reads identify what a bank is for, from MM_ROM_READ_CENSUS.
READER_MEANING = [
    (("00:d31c", "00:d323", "00:d33c"), "audio (SPC upload)"),
    (("00:da53", "00:da60", "00:da69", "00:da73"), "LZ source (-> WRAM)"),
    (("00:daa4", "00:dab7", "00:dac8", "00:dad3"), "LZ source (-> VRAM)"),
    (("00:9484", "00:949e", "00:944d", "00:9450"), "sprite/OAM tables"),
    (("00:d242", "00:d26d", "00:d1f8"), "text / tilemaps"),
    (("00:aad3", "00:aad7", "00:ab01"), "Bowman script"),
    # The mech-animation frame array: the bank byte comes from the tables at
    # $00:9A27 and $00:9A7B, so no instruction ever names these banks and only
    # the reading PC identifies them. See UNUSED.md.
    (("00:99fb", "00:99fe", "00:9a02"), "mech animation frames"),
]


def load_reads(path):
    """(reads, attribution) per bank from an MM_ROM_READ_CENSUS summary."""
    out = {}
    if not path or not os.path.exists(path):
        return out
    line_re = re.compile(r"^\$([0-9A-F]{2})\s+(\d+)\s+(.*)")
    for line in open(path, encoding="utf-8"):
        m = line_re.match(line.strip())
        if not m:
            continue
        bank, n, rest = int(m.group(1), 16), int(m.group(2)), m.group(3)
        why = ""
        for pcs, meaning in READER_MEANING:
            if any(pc in rest for pc in pcs):
                why = meaning
                break
        out[bank] = (n, why)
    return out


def free_runs(rom, minimum=256):
    """Contiguous $FF or $00 filler >= `minimum` bytes.

    Worth knowing precisely rather than approximately: this is where a
    translation puts strings that no longer fit their original slot, and where
    new font glyphs go.
    """
    runs, i = [], 0
    while i < len(rom):
        v = rom[i]
        if v in (0x00, 0xFF):
            j = i
            while j < len(rom) and rom[j] == v:
                j += 1
            if j - i >= minimum:
                runs.append((i, j - i, v))
            i = j
        else:
            i += 1
    return runs


def classify(bank, ent, fill, comp, dma, text, run, read_why=""):
    """Order matters: strongest evidence first.

    `code` and the two coverage signals are observations, not guesses, so they
    win. Entropy is only consulted for banks nothing else explains.
    """
    if fill > 0.98:
        return "unused ($FF fill)"
    if bank in EXECUTED:
        return "code"
    if read_why:
        return read_why
    if comp > BANK_SIZE * 0.25:
        return "graphics (LZ-compressed)"
    if dma > 0x1000:
        return "graphics (raw, DMA'd)"
    if run >= 40:
        return "font (raw 2bpp strip)"
    if text > 100:
        return "text / tilemaps"
    if ent > 6.9:
        return "high entropy, unattributed"
    return "data (unattributed)"


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--rom", default="metalmarines.sfc")
    ap.add_argument("--manifest", default="extracted_assets/manifest.tsv")
    ap.add_argument("--strings", default="extracted_assets/strings.txt")
    ap.add_argument("--census-dir")
    ap.add_argument("--reads", default="extracted_assets/rom_read_census.txt",
                    help="MM_ROM_READ_CENSUS summary")
    ap.add_argument("--free", action="store_true",
                    help="print only the free-space map")
    ap.add_argument("-o", "--out")
    args = ap.parse_args()

    with open(args.rom, "rb") as f:
        rom = f.read()

    if args.free:
        runs = free_runs(rom)
        total = sum(n for _, n, _ in runs)
        print("%d free runs >= 256 bytes, %.1f KB total (%.1f%% of ROM)"
              % (len(runs), total / 1024, 100 * total / len(rom)))
        for off, n, v in sorted(runs, key=lambda r: -r[1]):
            print("  0x%06x  %02X:%04X  %7d bytes  fill $%02X"
                  % (off, off // BANK_SIZE, 0x8000 + (off % BANK_SIZE), n, v))
        return

    comp = load_manifest(args.manifest)
    dma = load_census(args.census_dir)
    text = load_text(args.strings)
    reads = load_reads(args.reads)

    rows = []
    for bank in range((len(rom) + BANK_SIZE - 1) // BANK_SIZE):
        data = rom[bank * BANK_SIZE:(bank + 1) * BANK_SIZE]
        ent = entropy(data)
        fv, fill = fill_byte(data)
        g = glyph_run(data)
        nreads, why = reads.get(bank, (0, ""))
        rows.append((bank, ent, fill, comp[bank], dma[bank], text[bank], g,
                     classify(bank, ent, fill, comp[bank], dma[bank],
                              text[bank], g, why), nreads))

    out = []
    out.append("# Metal Marines ROM bank map")
    out.append("")
    out.append("The table below is generated by `tools/bank_map.py`. **Regenerate it into a")
    out.append("temporary file and splice in the table only** -- everything after the")
    out.append("`Totals:` line is hand-written and the generator does not know about it.")
    out.append("")
    out.append("1536KB, 48 LoROM banks. Each bank is classified from the")
    out.append("strongest evidence available, not from one signal:")
    out.append("")
    out.append("- **code** -- the runner's `banks_seen` bitmask over a cold boot")
    out.append("  and all eight save states. Only `$00`, `$02` and `$03` ever")
    out.append("  execute; the other 45 banks are pure data.")
    out.append("- **LZ src** -- bytes feeding the decompressor at `00:DA8B`")
    out.append("  (`extracted_assets/manifest.tsv`). Compressed graphics never")
    out.append("  show up in a DMA census, because the CPU expands them and")
    out.append("  writes VRAM a word at a time.")
    out.append("- **raw DMA** -- *distinct* ROM bytes DMA'd straight to VRAM")
    out.append("  (`MM_DMA_CENSUS`), merged rather than summed. This is what")
    out.append("  finds *uncompressed* graphics. Summing the reported transfer")
    out.append("  sizes instead put `$2A` at 34K, more than the bank holds:")
    out.append("  a double-buffered animation sends the same block to two VRAM")
    out.append("  addresses, and every capture in the directory reports it.")
    out.append("- **text** -- tilemap text runs (`tools/dump_text.py`).")
    out.append("- **font run** -- longest contiguous run of 2bpp tiles with an")
    out.append("  empty second bitplane. A count alone is not enough: banks")
    out.append("  `$2D`/`$2E` hold hundreds of such tiles scattered about and no")
    out.append("  font, which a count alone takes for one.")
    out.append("- **reads** -- ROM reads counted per bank at runtime")
    out.append("  (`MM_ROM_READ_CENSUS`), with the PCs that did the reading.")
    out.append("  This is the signal that attributes banks reached by neither")
    out.append("  the decompressor walk nor any DMA -- `00:D33C` streaming")
    out.append("  bytes to `$2140` identifies audio, `00:9484` identifies")
    out.append("  sprite tables, `00:99FE` identifies the mech animation")
    out.append("  frames in `$06`/`$07`, and so on. A bank whose number only")
    out.append("  ever comes out of a pointer table is invisible to every")
    out.append("  other signal, so this one is the last line of defence.")
    out.append("- **entropy** -- consulted only for banks nothing else explains.")
    out.append("")
    out.append("A bank can serve more than one purpose, and only the")
    out.append("strongest-evidence label is shown: `$2E` holds part of the")
    out.append("Bowman script *and* is an LZ source, and is labelled the")
    out.append("latter. Check the other columns, not just the classification.")
    out.append("")
    out.append("`data (unattributed)` means no signal claims it *in the runs")
    out.append("sampled* -- a cold boot plus all eight save states. Banks")
    out.append("`$1C`-`$25` are the bulk of what is left, ~200KB at entropy")
    out.append("6.4-6.9. Banks `$19`-`$1B` at the same entropy are confirmed")
    out.append("audio, so these are very likely more of the same, reached only")
    out.append("when tracks the sampled scenes never play are loaded. Likely,")
    out.append("not shown -- they are labelled unattributed until a run")
    out.append("actually reads them.")
    out.append("")
    out.append("| bank | file offset | entropy | fill | LZ src | raw DMA | text | font run | reads | classification |")
    out.append("|---|---|---|---|---|---|---|---|---|---|")
    for b, ent, fill, c, d, t, g, cls, nreads in rows:
        out.append("| `$%02X` | `0x%06x` | %.2f | %3.0f%% | %s | %s | %s | %s | %s | %s |"
                   % (b, b * BANK_SIZE, ent, fill * 100,
                      "%dK" % (c // 1024) if c else "-",
                      "%dK" % (d // 1024) if d >= 1024 else (str(d) if d else "-"),
                      t or "-", g or "-",
                      ("%dK" % (nreads // 1024)) if nreads >= 1024 else (nreads or "-"),
                      cls))
    body = "\n".join(out)

    summary = collections.Counter(r[7] for r in rows)
    tail = ["", "Totals: " + ", ".join("%s x%d" % (k, v)
                                       for k, v in summary.most_common())]
    body += "\n" + "\n".join(tail) + "\n"

    if args.out:
        with open(args.out, "w", encoding="utf-8") as f:
            f.write(body)
        print("wrote %s" % args.out)
    print("\n".join(tail))


if __name__ == "__main__":
    main()
