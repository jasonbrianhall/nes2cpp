#!/usr/bin/env python3
"""Writes snes/runtime/RamTables.inc (the opcode tables RamCode.cpp walks
code in RAM with) from snes/converter/ramcode65816.py, so the runtime and the
converter walk the same way.  python3 snes/tools/ramtable.py [--check]"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'converter'))
from opcodes65816 import OPS, IMM_M, IMM_X, length  # noqa: E402
import ramcode65816  # noqa: E402

OUT = os.path.join(HERE, '..', 'runtime', 'RamTables.inc')


def rows(v):
    return '\n'.join('    ' + ', '.join(f'0x{x:02X}' for x in v[i:i + 16]) + ',' for i in range(0, 256, 16))


def text():
    lens = []
    for op in range(256):
        mode = OPS[op][1]
        lens.append(length(op, 3) | (0x10 if mode == IMM_M else 0x20 if mode == IMM_X else 0))
    return ("// Written by snes/tools/ramtable.py from snes/converter/ramcode65816.py: don't edit.\n"
            "// kRamLen: the length with 8-bit immediates; 0x10: one more with a 16-bit A (M clear),\n"
            "// 0x20: one more with 16-bit X and Y (X clear)\n"
            "static const uint8_t kRamLen[256] = {\n" + rows(lens) + "\n};\n"
            "// kRamKind: what the walk does after the opcode (ramcode65816.py: NEXT REP SEP BRANCH BRA\n"
            "// BRL JMP JSR CALL STOP = 0-9)\n"
            "static const uint8_t kRamKind[256] = {\n" + rows(ramcode65816.KINDS) + "\n};\n")


if __name__ == '__main__':
    t = text()
    if '--check' in sys.argv:
        same = os.path.exists(OUT) and open(OUT).read() == t
        print("RamTables.inc is up to date" if same else "RamTables.inc is out of date: run snes/tools/ramtable.py")
        sys.exit(0 if same else 1)
    open(OUT, 'w').write(t)
    print("wrote", OUT)
