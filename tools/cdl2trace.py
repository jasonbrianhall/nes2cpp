#!/usr/bin/env python3
"""
Make a nes2cpp code record (.trace) from FCEUX Code/Data Logger files (.cdl),
so a movie played in FCEUX (where it stays in step) can stand in for playing
the game in the recorder.

Usage:
  python3 tools/cdl2trace.py game.nes game.cdl [more.cdl ...] -o game.trace

In FCEUX: load the ROM, open Debug > Code/Data Logger, press Start, play the
movie (or the game), then Save. Several .cdl files can be given; if the
.trace already exists, the new code is added to it (as recordings add up).
Then build as usual: make ROM=game.nes (the .trace next to the ROM is used).

What goes in:
  C lines  every instruction the CDL marks as run, in the bank (chunk) and at
           the CPU address it ran at (the CDL's window bits)
  E lines  entry points, which the converter uses for calls whose bank is only
           known at run time. A CDL doesn't record them, so they are rebuilt:
           JSR/JMP/branch targets in another bank or window, code FCEUX marks
           as reached indirectly (JMP (ptr)), and the start of every run of
           code. (Return points after a JSR the converter adds by itself.)
Code the CDL can't show (reached only by pushing an address and RTS, say)
still runs: the converted game interprets it and logs it for the next build.
"""

import argparse
import contextlib
import hashlib
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, '..', 'converter'))
from banked import Rom, Instruction  # noqa: E402
from opcodes6502 import BRANCHES  # noqa: E402
from trace2asm import Cdl  # noqa: E402

HEADER = "# nes2cpp code record: C = instruction, E = entry point (chunk, address), R = code in RAM (entry, hash, bytes)"


def read_trace(path):
    """(instructions, entry points, every other line but the header): code in
    RAM ("R"), data uses and the rest are kept as they are."""
    code, entries, other = set(), set(), []
    for line in open(path):
        f = line.split()
        if len(f) == 3 and f[0] in ('C', 'E'):
            (code if f[0] == 'C' else entries).add((int(f[1]), int(f[2], 16)))
        elif f and not line.startswith('#'):
            other.append(line.rstrip('\n'))
    return code, entries, other


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('rom')
    ap.add_argument('cdl', nargs='+')
    ap.add_argument('-o', '--out', required=True, help='the .trace to write (added to if it exists)')
    a = ap.parse_args()

    rom = Rom(a.rom)
    cdl = Cdl()
    with contextlib.redirect_stdout(sys.stderr):        # Cdl.load reports what it read
        for f in a.cdl:
            cdl.load(rom, f)
    code = set(cdl.code)

    # Entry points
    entries = set()
    ends = set()
    for (c, addr) in code:
        ins = Instruction(rom, c, addr)
        ends.add((c, ins.next))
        target = None
        if ins.name in ('jsr', 'jmp') and ins.mode == 'abs':
            target = ins.operand
        elif ins.name in BRANCHES:
            target = ins.branch_target          # can cross into the next 8 KB window (MMC3)
        if target is not None and target >= 0x8000 and rom.resolve(c, addr, target) != c:
            # the jump may land in any bank that has code there
            for cc in range(rom.chunks):
                if (cc, target) in code:
                    entries.add((cc, target))
    entries |= {k for k in code if k not in ends}           # starts of runs of code
    entries |= cdl.indirect                                 # reached by JMP (ptr)

    # Add to an existing record
    old_code, old_entries, other = (read_trace(a.out) if os.path.exists(a.out) else (set(), set(), []))
    all_code, all_entries = old_code | code, old_entries | entries
    tmp = a.out + "~"
    with open(tmp, 'w') as f:
        f.write(HEADER + "\n")
        # which ROM it's for (as the recorder writes it): the builder matches records by it
        with open(a.rom, 'rb') as romfile:
            f.write("# rom sha256 %s\n" % hashlib.sha256(romfile.read()[16:]).hexdigest())
        for c, addr in sorted(all_code):
            f.write(f"C {c} {addr:04X}\n")
        for c, addr in sorted(all_entries):
            f.write(f"E {c} {addr:04X}\n")
        for line in other:
            f.write(line + "\n")
    os.replace(tmp, a.out)
    print(f"{a.out}: {len(all_code)} instructions ({len(all_code - old_code)} new), "
          f"{len(all_entries)} entry points ({len(all_entries - old_entries)} new)", file=sys.stderr)


if __name__ == '__main__':
    main()
