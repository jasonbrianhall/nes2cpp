"""Code the game copies into RAM (work RAM: banks $7E-$7F, and its first
8 KB in banks $00-$3F/$80-$BF), as snes2cpp translates it.

RAM has no fixed code, so a piece of code there is known by its bytes. The
runtime logs where interpreted code entered RAM ("R" lines of the code
record) with the code's footprint: every byte of the instructions reachable
from the entry point in its M/X/E state (walk() below), and a hash of the
entry, the state and those bytes. The converter translates the footprint as
it was, and the program runs that translation only while RAM holds the same
bytes (the hash), leaving it as soon as one of them is written.

snes/runtime/RamCode.cpp does the same walk and hash: keep the two in step
(its table of opcode kinds is written by tools/ramtable.py from this file).
"""

from opcodes65816 import (OPS, E_STATE, length, REL, RELL, ABS, LONG, ABSIND,   # noqa: F401
                          ABSINDX, ABSINDL)

# What the walk does after each opcode
NEXT, REP, SEP, BRANCH, BRA, BRL, JMP, JSR, CALL, STOP = range(10)
MAX_INSNS = 4096


def kind(op):
    mnem, mode = OPS[op]
    if mnem == 'rep':
        return REP
    if mnem == 'sep':
        return SEP
    if mode == REL:
        return BRA if mnem == 'bra' else BRANCH
    if mnem == 'brl':
        return BRL
    if mnem == 'jmp' and mode == ABS:
        return JMP
    if mnem == 'jsr' and mode == ABS:
        return JSR
    if mnem == 'jsl' or (mnem == 'jsr' and mode == ABSINDX):
        return CALL           # returns (as far as anyone knows): go on after it
    if mnem in ('rts', 'rtl', 'rti', 'brk', 'cop', 'stp', 'plp', 'xce') or \
            mode in (ABSIND, ABSINDX, ABSINDL) or (mnem == 'jml'):
        return STOP
    return NEXT


KINDS = [kind(op) for op in range(256)]


def after_rep_sep(st, sep, v):
    if st == E_STATE:
        return E_STATE
    m, x = (st >> 1) & 1, st & 1
    if v & 0x20:
        m = 1 if sep else 0
    if v & 0x10:
        x = 1 if sep else 0
    return (m << 1) | x


def is_ram(bank, a):
    """Is bank:a work RAM?"""
    return bank in (0x7E, 0x7F) or ((bank & 0x7F) < 0x40 and a < 0x2000)


def ram_index(bank, a):
    """Where in the 128 KB of work RAM bank:a is"""
    return ((bank & 1) << 16 | a) if bank in (0x7E, 0x7F) else a


def walk(entry, state, mem):
    """The instructions reachable in RAM from entry (24 bit) in state:
    returns ([(pc, state, op, operands)], footprint set of RAM indexes),
    or None if entry isn't RAM code. mem(index) -> byte (or None: unknown).
    Stays in the entry's bank (JML and JSL to the entry's bank by number
    are followed; to another bank, they aren't: SnesEngine::logRamEntry
    logs code there as its own entry)."""
    bank = entry >> 16
    if not is_ram(bank, entry & 0xFFFF):
        return None
    work = [(entry & 0xFFFF, state)]
    seen = set()
    insns, foot = [], set()
    while work and len(insns) < MAX_INSNS:
        pc, st = work.pop()
        while len(insns) < MAX_INSNS:
            if (pc, st) in seen or not is_ram(bank, pc):
                break
            op = mem(ram_index(bank, pc))
            if op is None:
                break
            n = length(op, st)
            if pc + n > 0x10000 or not is_ram(bank, pc + n - 1):
                break
            ops = [mem(ram_index(bank, pc + i)) for i in range(1, n)]
            if any(b is None for b in ops):
                break
            seen.add((pc, st))
            insns.append((pc, st, op, ops))
            for i in range(n):
                foot.add(ram_index(bank, pc + i))
            k = KINDS[op]
            nxt = pc + n
            if op in (0x5C, 0x22) and ops[2] == bank:
                # JML / JSL to an address in this bank: followed like JMP / JSR
                k = JMP if op == 0x5C else JSR
            if k == REP or k == SEP:
                st = after_rep_sep(st, k == SEP, ops[0])
                pc = nxt
            elif k == BRANCH:
                work.append(((nxt + (ops[0] - 256 if ops[0] & 0x80 else ops[0])) & 0xFFFF, st))
                pc = nxt
            elif k == BRA:
                pc = (nxt + (ops[0] - 256 if ops[0] & 0x80 else ops[0])) & 0xFFFF
            elif k == BRL:
                pc = (nxt + (ops[0] | ops[1] << 8)) & 0xFFFF
            elif k == JMP:
                pc = ops[0] | ops[1] << 8
            elif k == JSR:
                work.append((ops[0] | ops[1] << 8, st))
                pc = nxt
            elif k == STOP:
                break
            else:
                pc = nxt
    if not insns or insns[0][:2] != (entry & 0xFFFF, state):
        return None
    return insns, foot


def runs(foot):
    """The footprint as (start index, length) runs"""
    out = []
    for i in sorted(foot):
        if out and out[-1][0] + out[-1][1] == i:
            out[-1][1] += 1
        else:
            out.append([i, 1])
    return [tuple(r) for r in out]


def fnv64(data, h=0xcbf29ce484222325):
    for b in data:
        h = ((h ^ b) * 0x100000001b3) & 0xFFFFFFFFFFFFFFFF
    return h


def ram_hash(entry, state, rns, mem):
    """FNV-1a (64 bits) of the entry (3 bytes, low first), the state, and
    each run's start index (3 bytes), length (2 bytes) and bytes"""
    d = bytearray([entry & 0xFF, (entry >> 8) & 0xFF, entry >> 16, state])
    for start, n in rns:
        d += bytes([start & 0xFF, (start >> 8) & 0xFF, start >> 16, n & 0xFF, n >> 8])
        d += bytes(mem(start + i) for i in range(n))
    return fnv64(d)
