#!/usr/bin/env python3
"""Every place in the ROM that touches the message cursor, by enumeration.

Changing the script's layout (docs/UNIFIED.md) means every number that is a
*position* in the old layout has to be divided down into the new one. Two of
them were missed, and each cost a play session to notice:

* the scene table is read at **two** bases, and converting from the second
  one leaves stage 0's entry alone -- so the enemy's first reply began in the
  middle of the stream and the box filled with wrong letters;
* the window that makes a speaker's lips move is written as two cursors, so
  the first speaker talked with his mouth shut.

Reading the disassembly found neither. Enumerating finds both, and this is
that enumeration, run on every build: the sites that touch `$1BF0`, and the
bases that anything indexes the scene table by. A site this does not know
about is an error, not a warning -- the point is to fail when the ROM grows
one, rather than to describe the ones it has.

    python tools/cursor_audit.py --rom metalmarines.sfc
    python tools/cursor_audit.py --rom metalmarines_unified.sfc --expect-linear
"""
import argparse
import os
import sys

CURSOR = 0x1BF0
# opcode -> how it is written, for the report. Absolute addressing only: the
# cursor is never reached through the direct page or a long address, which is
# itself something this would catch.
ABS_OPS = {0xAD: "LDA", 0xAE: "LDX", 0xAC: "LDY",
           0x8D: "STA", 0x8E: "STX", 0x8C: "STY",
           0x9C: "STZ", 0xEE: "INC", 0xCE: "DEC",
           0x2C: "BIT", 0xCD: "CMP", 0xEC: "CPX", 0xCC: "CPY"}

SEEK_FROM, SEEK_TO = 0xBB0D, 0xBB63          # $03:BB0D-$03:BB62, the table

# What each site is, and whether converting the chat has to touch it. The
# addresses are the stock ROM's; the linear engine adds its own and they are
# recognised by range.
KNOWN = {
    0x00D8DC: ("stock engine", "the screens still on the tilemap layout"),
    0x00D905: ("stock engine", "the screens still on the tilemap layout"),
    0x00D92C: ("stock engine", "the screens still on the tilemap layout"),
    0x00D91E: ("stock engine", "the screens still on the tilemap layout"),
    0x00D980: ("stock engine", "the screens still on the tilemap layout"),
    0x00D9C8: ("stock engine", "the screens still on the tilemap layout"),
    0x00D9E1: ("stock engine", "the screens still on the tilemap layout"),
    0x00DA04: ("stock engine", "the screens still on the tilemap layout"),
    0x03B919: ("chat", "where the screen sets the cursor when it opens"),
    0x03BA59: ("chat", "the window the speaker's lips move in"),
    0x03BAA2: ("chat", "the scene seek: A comes from the table"),
    0x03A155: ("victory", "its own screen, untouched"),
    0x03BF79: ("ending", "where that screen sets the cursor when it opens"),
}
LINEAR_RANGE = (0x00DD19, 0x00DE8A)          # tools/linear_engine.py

# The communication screen's phases, dispatched by `JMP ($B8BE,X)` at
# $03:B8B7: ten of them, from $B8D2 to $BD01. Any call to the engine inside
# that span belongs to this screen and has to be on the same layout as the
# script it reads -- which is how phase 6 was missed, since it touches the
# cursor nowhere and so shows up in no list of cursor sites.
SCREEN_SPAN = (0x03B8D2, 0x03BD01)
# The victory text -- one per level -- is a second screen on the same engine.
# Its phases are elsewhere, so it is named rather than spanned.
VICTORY_CALLS = (0x03A183,)
# And the ending -- Zorguef after the last battle, which is what the block
# named "ending" really is. One call, one cursor, no scene table.
ENDING_CALLS = (0x03BFA4,)
STOCK_ENTRY = 0x00D8BF


def rom_off(bank, address):
    return bank * 0x8000 + (address - 0x8000)


def at(rom, bank, address):
    return rom[rom_off(bank, address)]


def sites(rom):
    """Every absolute instruction whose operand is the cursor."""
    out = []
    for i in range(len(rom) - 2):
        if rom[i + 1] != (CURSOR & 0xFF) or rom[i + 2] != (CURSOR >> 8):
            continue
        op = ABS_OPS.get(rom[i])
        if op is None:
            continue
        bank, address = i // 0x8000, 0x8000 + i % 0x8000
        out.append((bank << 16 | address, op))
    return out


def seek_bases(rom):
    """Every `LDA abs,X` whose base falls inside the scene table.

    This is the check that was missing. A table is read at every base
    something indexes it by, and nothing says how many bases there are except
    looking for them."""
    found = {}
    # The program banks only. Elsewhere the ROM is graphics and map data, and
    # three bytes that happen to read as `LDA $BBxx,X` are a coincidence, not
    # a site -- banks $0D, $10, $18, $20 and $22 all produce one.
    for i in range(4 * 0x8000):
        if rom[i] != 0xBD:                       # LDA abs,X
            continue
        base = rom[i + 1] | (rom[i + 2] << 8)
        # Deliberately wider than the run this converts: a base *below* it is
        # the whole failure this exists to catch, and a window that starts at
        # the declared beginning cannot see one.
        if not SEEK_FROM - 0x40 <= base < SEEK_TO:
            continue
        bank, address = i // 0x8000, 0x8000 + i % 0x8000
        found.setdefault(base, []).append(bank << 16 | address)
    return found


def engine_calls(rom):
    """Every `JSL` to a message engine, with which engine it reaches."""
    out = []
    for i in range(4 * 0x8000 - 3):
        if rom[i] != 0x22 or rom[i + 3] != 0x00:
            continue
        target = 0x000000 | rom[i + 1] | (rom[i + 2] << 8)
        if target == (STOCK_ENTRY & 0xFFFF):
            which = "stock"
        elif LINEAR_RANGE[0] & 0xFFFF <= target <= LINEAR_RANGE[1] & 0xFFFF:
            which = "linear"
        else:
            continue
        bank, address = i // 0x8000, 0x8000 + i % 0x8000
        out.append((bank << 16 | address, which, target))
    return out


# Who else reads the script buffer. The one outside the engines is
# $00:9C8D, which looks four tilemap entries up at $7F0040 + 2*byte for a
# small display; its callers are $00:9B92/9B9F/9BA2/9EAF and $03:9BFD/9C0E,
# none of them a phase of the communication, so it never runs while this
# script is resident. Recorded rather than remembered.
BUFFER_READERS = {
    0x009C8D: "a four-entry tile lookup, on another screen entirely",
}


def buffer_sites(rom):
    """Long accesses to the script buffer in the program banks."""
    out = []
    for i in range(4 * 0x8000 - 3):
        if rom[i + 3] != 0x7F or rom[i + 2] != 0x00:
            continue
        if rom[i + 1] not in (0x00, 0x40):
            continue
        op = {0xBF: "LDA", 0x9F: "STA"}.get(rom[i])
        if op is None:
            continue
        bank, address = i // 0x8000, 0x8000 + i % 0x8000
        out.append((bank << 16 | address, op, rom[i + 1]))
    return out


def audit(rom, expect_linear=False, quiet=False):
    """None when everything is accounted for, else what is not."""
    problems = []

    def say(*a):
        if not quiet:
            print(*a)

    say("sites that touch $1BF0:")
    for pc, op in sorted(sites(rom)):
        if LINEAR_RANGE[0] <= pc <= LINEAR_RANGE[1]:
            what, why = "linear engine", "the new layout, by construction"
        elif pc in KNOWN:
            what, why = KNOWN[pc]
        else:
            what, why = "UNKNOWN", "nothing accounts for this"
            problems.append("$%02X:%04X %s $1BF0 is not accounted for"
                            % (pc >> 16, pc & 0xFFFF, op))
        say("  $%02X:%04X  %s $1BF0   %-14s %s"
            % (pc >> 16, pc & 0xFFFF, op, what, why))
    if expect_linear and not any(LINEAR_RANGE[0] <= pc <= LINEAR_RANGE[1]
                                 for pc, _ in sites(rom)):
        problems.append("this ROM has no linear engine, but one was expected")

    say("")
    say("calls into a message engine:")
    for pc, which, target in sorted(engine_calls(rom)):
        inside = ((SCREEN_SPAN[0] <= pc <= SCREEN_SPAN[1])
                  or (pc in VICTORY_CALLS) or (pc in ENDING_CALLS))
        whose = ("the victory text" if pc in VICTORY_CALLS else
                 "Zorguef's last words" if pc in ENDING_CALLS else
                 "the communication" if inside else "another screen")
        say("  $%02X:%04X  JSL $00%04X  %-6s %s" % (pc >> 16, pc & 0xFFFF,
                                                    target, which, whose))
        if expect_linear and inside and which != "linear":
            problems.append("$%02X:%04X still calls the stock engine, and it "
                            "is a phase of the screen whose script has been "
                            "converted" % (pc >> 16, pc & 0xFFFF))
        if inside is False and which == "linear":
            problems.append("$%02X:%04X calls the linear engine but is not a "
                            "phase of the converted screen"
                            % (pc >> 16, pc & 0xFFFF))

    say("")
    say("accesses to the script buffer:")
    for pc, op, low in sorted(buffer_sites(rom)):
        if LINEAR_RANGE[0] <= pc <= LINEAR_RANGE[1]:
            what = "linear engine"
            if low != 0x00:
                problems.append("$%02X:%04X in the linear engine reads "
                                "$7F0040, which is the old layout"
                                % (pc >> 16, pc & 0xFFFF))
        elif 0x00D8BF <= pc <= 0x00DA24:
            what = "stock engine"
        else:
            what = "elsewhere"
        if SCREEN_SPAN[0] <= pc <= SCREEN_SPAN[1]:
            problems.append("$%02X:%04X touches the script buffer from "
                            "inside the communication screen, which nothing "
                            "did before" % (pc >> 16, pc & 0xFFFF))
        say("  $%02X:%04X  %s $7F00%02X,X   %s" % (pc >> 16, pc & 0xFFFF,
                                                   op, low, what))

    bases = seek_bases(rom)
    say("")
    say("bases the scene table at $03:%04X-$03:%04X is indexed by:"
        % (SEEK_FROM, SEEK_TO - 1))
    for base in sorted(bases):
        say("  $%04X  read from %s" % (base, ", ".join(
            "$%02X:%04X" % (p >> 16, p & 0xFFFF) for p in bases[base])))
    lowest = min(bases) if bases else None
    if lowest is not None and lowest < SEEK_FROM:
        problems.append("the scene table is indexed from $%04X, %d byte(s) "
                        "before the $%04X this converts -- those entries "
                        "would be left in the old layout"
                        % (lowest, SEEK_FROM - lowest, SEEK_FROM))
    elif lowest is not None and lowest != SEEK_FROM:
        problems.append("the scene table is converted from $%04X but nothing "
                        "indexes it below $%04X" % (SEEK_FROM, lowest))
    say("")
    say("the whole run from the lowest base, $%04X, is what a conversion has "
        "to cover." % (lowest if lowest is not None else SEEK_FROM))
    return problems or None


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--rom", default="metalmarines.sfc")
    ap.add_argument("--expect-linear", action="store_true")
    args = ap.parse_args()
    rom = open(args.rom, "rb").read()
    bad = audit(rom, args.expect_linear)
    if bad:
        print("")
        for b in bad:
            print("PROBLEM: %s" % b)
        return 1
    print("nothing unaccounted for.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
