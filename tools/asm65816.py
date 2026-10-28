#!/usr/bin/env python3
"""A small 65816 assembler, for writing routines into a ROM's free space.

This project patches ROMs by hand, and hand-assembled bytes are both unreadable
and hard to get right: one wrong branch offset and the ROM boots into nothing,
with no compiler to catch it. So the routines this project adds are written as
text and assembled here, with labels resolved in two passes.

It is deliberately small. It knows the address modes the routines use and
nothing else, and it *refuses* what it does not know rather than guessing --
an assembler that silently accepts a mode it cannot encode is worse than none.

    from asm65816 import assemble
    code, labels = assemble(SOURCE, org=0x00DD19)

`org` is the 24-bit address the code is assembled at, which matters for
branches and for `JSR`/`JMP`, whose operands are bank-local.

**Widths.** The 65816's immediate operands are one or two bytes depending on
the M and X flags, which an assembler cannot know. Here the *operand* says
which: `#$20` is one byte, `#$0020` two. Write what the processor will be in.

Syntax: one instruction a line, `label:` on its own or at the start,
`;` to end of line is a comment. Operands:

    A / (none)      implied or accumulator     INC A, PHB
    #$xx / #$xxxx   immediate, width by digits LDA #$2000
    $xx             direct page                LDA $10
    $xxxx           absolute                   STA $1BF0
    $xxxx,X         absolute indexed           LDA $BB35,X
    $xxxxxx,X       long indexed               LDA $7F0000,X
    $xxxxxx         long                       JSL $00D6F3
    ($xxxx,X)       absolute indexed indirect  JMP ($DA25,X)
    label           branch or jump target      BNE done
"""
import re

# mnemonic -> {mode: opcode}. Modes: imp, acc, imm, dp, abs, absx, absy,
# long, longx, longy, ind_x (absolute indexed indirect), rel.
OPS = {
    "PHB": {"imp": 0x8B}, "PHK": {"imp": 0x4B}, "PLB": {"imp": 0xAB},
    "PHA": {"imp": 0x48}, "PLA": {"imp": 0x68}, "PHP": {"imp": 0x08},
    "PLP": {"imp": 0x28}, "PHX": {"imp": 0xDA}, "PLX": {"imp": 0xFA},
    "PHY": {"imp": 0x5A}, "PLY": {"imp": 0x7A},
    "RTS": {"imp": 0x60}, "RTL": {"imp": 0x6B}, "NOP": {"imp": 0xEA},
    "CLC": {"imp": 0x18}, "SEC": {"imp": 0x38},
    "TAX": {"imp": 0xAA}, "TAY": {"imp": 0xA8}, "TXA": {"imp": 0x8A},
    "TYA": {"imp": 0x98},
    "XBA": {"imp": 0xEB},
    "INC": {"acc": 0x1A, "abs": 0xEE, "dp": 0xE6},
    "DEC": {"acc": 0x3A, "abs": 0xCE, "dp": 0xC6},
    "ASL": {"acc": 0x0A}, "LSR": {"acc": 0x4A},
    "LDA": {"imm": 0xA9, "dp": 0xA5, "abs": 0xAD, "absx": 0xBD,
            "absy": 0xB9, "long": 0xAF, "longx": 0xBF},
    "STA": {"dp": 0x85, "abs": 0x8D, "absx": 0x9D, "longx": 0x9F},
    "LDX": {"imm": 0xA2, "dp": 0xA6, "abs": 0xAE},
    "STX": {"dp": 0x86, "abs": 0x8E},
    "LDY": {"imm": 0xA0, "dp": 0xA4, "abs": 0xAC},
    "STY": {"dp": 0x84, "abs": 0x8C},
    "STZ": {"dp": 0x64, "abs": 0x9C},
    "AND": {"imm": 0x29, "abs": 0x2D}, "ORA": {"imm": 0x09, "abs": 0x0D},
    "EOR": {"imm": 0x49, "absy": 0x59}, "BIT": {"imm": 0x89, "abs": 0x2C},
    "CMP": {"imm": 0xC9, "dp": 0xC5, "abs": 0xCD},
    "CPX": {"imm": 0xE0, "abs": 0xEC}, "CPY": {"imm": 0xC0},
    "ADC": {"imm": 0x69, "abs": 0x6D, "absy": 0x79},
    "SBC": {"imm": 0xE9, "abs": 0xED},
    "REP": {"imm": 0xC2}, "SEP": {"imm": 0xE2},
    "JMP": {"abs": 0x4C, "ind_x": 0x7C}, "JSR": {"abs": 0x20},
    "JSL": {"long": 0x22}, "JML": {"long": 0x5C},
    "BRA": {"rel": 0x80}, "BNE": {"rel": 0xD0}, "BEQ": {"rel": 0xF0},
    "BCC": {"rel": 0x90}, "BCS": {"rel": 0xB0},
    "BPL": {"rel": 0x10}, "BMI": {"rel": 0x30},
}

BRANCHES = set(m for m, t in OPS.items() if "rel" in t)

# Not instructions: a table of addresses is data, and a dispatch table wants
# to be written as one rather than as a row of hex bytes nobody can check.
DIRECTIVES = {"WORD": 2, "BYTE": 1, "LONG": 3}


class AsmError(Exception):
    pass


def _parse(operand):
    """(mode, value_or_label, explicit_width). Labels come back as strings."""
    o = (operand or "").strip()
    if o == "" or o.upper() == "A":
        return ("imp_or_acc", None, 0)
    m = re.match(r"^#\$([0-9A-Fa-f]+)$", o)
    if m:
        return ("imm", int(m.group(1), 16), 2 if len(m.group(1)) > 2 else 1)
    m = re.match(r"^\(\$([0-9A-Fa-f]{4}),\s*[Xx]\)$", o)
    if m:
        return ("ind_x", int(m.group(1), 16), 2)
    m = re.match(r"^\(([A-Za-z_][A-Za-z0-9_]*),\s*[Xx]\)$", o)
    if m:
        return ("ind_x", m.group(1), 2)      # a table of ours, by name
    m = re.match(r"^\$([0-9A-Fa-f]+)\s*,\s*([XxYy])$", o)
    if m:
        v, n = int(m.group(1), 16), len(m.group(1))
        # The index register has to be part of the mode. It was not: both
        # `,X` and `,Y` came back as `absx`, so `LDA $0004,Y` would have
        # assembled as `LDA $0004,X` -- the right length, the wrong register,
        # and nothing to notice it. Nothing in the engine used `,Y`, which is
        # why it stood.
        y = m.group(2) in "Yy"
        if n > 4:
            return ("longy" if y else "longx", v, 3)
        return ("absy" if y else "absx", v, 2)
    m = re.match(r"^\$([0-9A-Fa-f]+)$", o)
    if m:
        v, n = int(m.group(1), 16), len(m.group(1))
        return ("long" if n > 4 else ("abs" if n > 2 else "dp"), v,
                3 if n > 4 else (2 if n > 2 else 1))
    m = re.match(r"^([A-Za-z_][A-Za-z0-9_]*)\s*,\s*[Xx]$", o)
    if m:
        return ("absx", m.group(1), 2)       # a table of ours, indexed
    if re.match(r"^[A-Za-z_][A-Za-z0-9_]*$", o):
        return ("label", o, 0)
    raise AsmError("cannot parse operand %r" % operand)


def _size(mnem, mode, width):
    if mode in ("imp", "acc"):
        return 1
    if mode == "rel":
        return 2
    return 1 + width


def assemble(source, org):
    """(bytes, {label: 24-bit address}). Two passes: sizes, then values."""
    lines = []
    for raw in source.split("\n"):
        line = raw.split(";")[0].rstrip()
        if not line.strip():
            continue
        while True:
            m = re.match(r"^\s*([A-Za-z_][A-Za-z0-9_]*):\s*(.*)$", line)
            if not m:
                break
            lines.append(("label", m.group(1)))
            line = m.group(2)
            if not line.strip():
                break
        if not line.strip():
            continue
        m = re.match(r"^\s*([A-Za-z]{3,4})\s+(.*)$", line)
        if not m:
            m = re.match(r"^\s*([A-Za-z]{3})\s*$", line)
            if not m:
                raise AsmError("cannot parse line %r" % raw)
            mnem, operand = m.group(1).upper(), ""
        else:
            mnem, operand = m.group(1).upper(), m.group(2).strip()
        if mnem in DIRECTIVES:
            lines.append(("data", mnem, operand))
            continue
        if mnem not in OPS:
            raise AsmError("unknown instruction %r" % mnem)
        lines.append(("op", mnem, operand))

    # pass 1: lay out, so every label has an address
    labels, pc, laid = {}, org, []
    for item in lines:
        if item[0] == "label":
            labels[item[1]] = pc
            continue
        if item[0] == "data":
            n = DIRECTIVES[item[1]]
            laid.append((pc, item[1], "data", item[2], None, n, n))
            pc += n
            continue
        _, mnem, operand = item
        mode, value, width = _parse(operand)
        if mode == "imp_or_acc":
            mode = "acc" if "acc" in OPS[mnem] else "imp"
        elif mode == "label":
            mode = "rel" if mnem in BRANCHES else (
                "long" if "long" in OPS[mnem] and "abs" not in OPS[mnem]
                else "abs")
            width = 3 if mode == "long" else 2
        if mode not in OPS[mnem]:
            raise AsmError("%s does not take %s" % (mnem, mode))
        n = _size(mnem, mode, width)
        laid.append((pc, mnem, mode, operand, value, width, n))
        pc += n

    # pass 2: emit
    out = bytearray()
    for pc, mnem, mode, operand, value, width, n in laid:
        if mode == "data":
            m = re.match(r"^\$([0-9A-Fa-f]+)$", operand)
            v = int(m.group(1), 16) if m else labels.get(operand)
            if v is None:
                raise AsmError("undefined label %r" % operand)
            for i in range(n):
                out.append((v >> (8 * i)) & 0xFF)
            continue
        if isinstance(value, str) or (value is None and mode != "imp"
                                      and mode != "acc"):
            pass
        op = OPS[mnem][mode]
        out.append(op)
        if mode in ("imp", "acc"):
            continue
        v = value
        if v is None or isinstance(v, str):
            name = _parse(operand)[1]
            if name not in labels:
                raise AsmError("undefined label %r" % name)
            v = labels[name]
        if mode == "rel":
            delta = (v & 0xFFFF) - ((pc + 2) & 0xFFFF)
            if not -128 <= delta <= 127:
                raise AsmError("branch to %r is %d bytes away" % (operand, delta))
            out.append(delta & 0xFF)
            continue
        if mode in ("abs", "absx", "ind_x"):
            v &= 0xFFFF
        for i in range(width):
            out.append((v >> (8 * i)) & 0xFF)
    return bytes(out), labels


def disassemble_check(code, expect):
    """Byte-for-byte against a hand-written expectation, for a test."""
    return bytes(code) == bytes(expect)
