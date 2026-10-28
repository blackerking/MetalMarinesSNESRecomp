"""Plain linear 65816 listing with M/X tracking through REP/SEP.

dis65816_mx.py proves exit widths; this just prints instructions, which is
what reading an unfamiliar routine needs. Widths are followed through REP/SEP
only -- PLP and calls are not modelled -- so start it at a routine's entry
with the right --mx and read branches with that in mind.

    python tools/dislist.py 01:84E8 --mx 0,0 --count 80
"""
import argparse
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "snesrecomp",
                                "recompiler"))
from snes65816 import decode_insn  # noqa: E402


def lorom(bank, addr):
    return bank * 0x8000 + (addr - 0x8000)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("addr", help="bank:addr, e.g. 01:84E8")
    ap.add_argument("--mx", default="1,1")
    ap.add_argument("--count", type=int, default=60)
    ap.add_argument("--rom", default="metalmarines.sfc")
    a = ap.parse_args()
    bank, addr = (int(p, 16) for p in a.addr.split(":"))
    m, x = (int(v) for v in a.mx.split(","))
    rom = open(a.rom, "rb").read()
    for _ in range(a.count):
        off = lorom(bank, addr)
        ins = decode_insn(rom, off, addr, bank, m, x)
        if ins is None:
            print("%02X:%04X  %02X  ???" % (bank, addr, rom[off]))
            break
        raw = " ".join("%02X" % b for b in rom[off:off + ins.length])
        opnd = "" if ins.operand is None else "$%X" % ins.operand
        print("%02X:%04X  %-12s %s %-8s %s   [m%d x%d]" % (
            bank, addr, raw, ins.mnem, opnd, ins.mode, m, x))
        if ins.mnem == "REP":
            if ins.operand & 0x20: m = 0
            if ins.operand & 0x10: x = 0
        elif ins.mnem == "SEP":
            if ins.operand & 0x20: m = 1
            if ins.operand & 0x10: x = 1
        addr = (addr + ins.length) & 0xFFFF
        if ins.mnem in ("RTS", "RTL", "RTI"):
            print("         ---")


if __name__ == "__main__":
    main()
