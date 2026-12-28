#!/usr/bin/env python3
"""Checks the converter's C++ for every 65C816 opcode in every M/X/E state
against the interpreter it stands in for (CPU65816, which passes all of
SingleStepTests' 65816 tests): registers, every memory access with the clock
it happens at, the clock and the open bus after the instruction.

    python3 snes/tools/optest/optest.py [--cases N] [--seed S]

Writes build/optest/cases.cpp, compiles it with main.cpp against the test bus
and runs it. Each case: a random instruction (operands, address, bank) in a
random CPU state, the same in both.

    --sa1: the same for the SA-1's translated code (SnesGen.hpp's
    SNES2CPP_SA1_CODE) on a bus timed as the SA-1's, a step a cycle."""
import argparse
import os
import random
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'snes', 'converter'))
from opcodes65816 import OPS, length, E_STATE  # noqa: E402
from emit65816 import emit_insn, disasm  # noqa: E402


class TestFlow:
    def goto(self, pc, st):
        return f"{{ r.PC = 0x{pc:04x}; return true; }}"

    def long(self, bank, pc, st):
        return f"{{ r.PB = 0x{bank:02x}; r.PC = 0x{pc:04x}; return true; }}"

    def dispatch(self, st):
        return "return true;"

    def dispatch_dynamic(self):
        return "return true;"

    def dispatch_long(self, st):
        return "return true;"

    def leave(self):
        return "return true;"


class Ins:
    pass


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--cases', type=int, default=6, help='cases per opcode and state')
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--out', default=os.path.join(ROOT, 'build', 'optest'))
    ap.add_argument('--sa1', action='store_true', help="the SA-1's translated code and bus")
    args = ap.parse_args()
    if args.sa1:
        args.out = os.path.join(args.out, 'sa1')
    rnd = random.Random(args.seed)
    os.makedirs(args.out, exist_ok=True)
    out = ['#include "Harness.hpp"', '']
    table = []
    n = 0
    for op in range(256):
        for st in range(5):
            for k in range(args.cases):
                bank = rnd.choice([rnd.randrange(0x00, 0x40), rnd.randrange(0x80, 0xC0),
                                   rnd.randrange(0x40, 0x7E), rnd.randrange(0xC0, 0x100)])
                pc = rnd.randrange(0x8000, 0xFFF0)
                ln = length(op, st)
                operands = [rnd.randrange(256) for _ in range(ln - 1)]
                # small direct page / stack offsets now and then, and both DL cases
                ins = Ins()
                ins.addr, ins.op, ins.operands, ins.state = bank << 16 | pc, op, operands, st
                lines, fall = emit_insn(ins, TestFlow())
                body = " ".join(lines)
                if fall is not None:
                    body += f" r.PC = 0x{fall[0]:04x}; return true;"
                name = f"c{n}"
                out.append(f"// {op:02X} {disasm(ins)} state {st}")
                out.append(f"static bool {name}(SnesEngine& e) {{ PROLOGUE {body} }}")
                regs = [rnd.randrange(0x10000) for _ in range(4)] + [rnd.randrange(256) for _ in range(2)]
                a, x, y, s, db, p = regs
                d = rnd.choice([0, rnd.randrange(0x10000), rnd.randrange(0x100) << 8])
                memsel = rnd.randrange(2)
                seed = rnd.randrange(1, 1 << 31)
                table.append(f"    {{ {name}, 0x{op:02x}, {st}, 0x{bank:02x}, 0x{pc:04x}, "
                             f"{{{', '.join('0x%02x' % b for b in operands) or '0'}}}, {ln - 1}, "
                             f"0x{a:04x}, 0x{x:04x}, 0x{y:04x}, 0x{s:04x}, 0x{d:04x}, 0x{db:02x}, 0x{p:02x}, "
                             f"{memsel}, {seed}u }},")
                n += 1
    out.append("")
    out.append("const Case kCases[] = {")
    out += table
    out.append("};")
    out.append(f"const int kCaseCount = {n};")
    cases = os.path.join(args.out, 'cases.cpp')
    open(cases, 'w').write("\n".join(out) + "\n")
    exe = os.path.join(args.out, 'optest')
    rt = os.path.join(ROOT, 'snes', 'runtime')
    cmd = ['g++', '-std=c++17', '-O1', '-w', '-DSNES2CPP_TEST', f'-DCPU65816_TEST_BUS="{HERE}/TestBus.hpp"',
           *(['-DOPTEST_SA1', '-DSNES2CPP_SA1_CODE'] if args.sa1 else []),
           f'-I{HERE}', f'-I{rt}', os.path.join(HERE, 'main.cpp'), cases, os.path.join(rt, 'CPU65816.cpp'),
           '-o', exe]
    print(f"{n} cases{' (the SA-1)' if args.sa1 else ''}; compiling ...", flush=True)
    subprocess.check_call(cmd)
    sys.exit(subprocess.call([exe]))


if __name__ == '__main__':
    main()
