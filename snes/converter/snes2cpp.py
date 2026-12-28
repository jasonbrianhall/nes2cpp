#!/usr/bin/env python3
"""snes2cpp: SNES ROM -> C++ (LoROM, HiROM and ExHiROM; the enhancement chips but the ST018, the Super Game Boy and the Satellaview)

    snes2cpp.py game.sfc gen/ [--trace game.trace ...] [--trace-list list.txt]

Finds the 65C816 code statically from the vectors (and from code records:
what the game ran interpreted, written while you play) and writes one C++
function per 8 KB of each bank that has code (gen/SnesBank<BB>_<n>.cpp),
plus gen/SnesGame.cpp with the table the engine finds them by.

The 65C816 decodes the same bytes differently depending on the M and X
flags (8- or 16-bit immediates), so code is found and translated per
(address, state), state being emulation mode or native mode with M and X:
the flags are followed along every path (REP/SEP, XCE after CLC/SEC, PLP
back to what the matching PHP saved, return points with what the called
routine returns with). A routine reached in two states is translated twice.
Whatever wasn't found (computed jumps that aren't jump tables, code in RAM,
a state nothing predicted) runs on the WarpSNES 65C816 interpreter in the
runtime, which logs ROM code it runs so the next build translates it.

An SA-1 cartridge's second 65C816 gets its code translated the same way, in
functions of its own (gen/SnesSA1Bank<BB>_<n>.cpp, on the SA-1's bus): its
entry points come from the code records' "A" lines (the console sets its
vectors at run time, so the first build has none of it), and the walk from
them is the same as the console's.
"""

import argparse
import hashlib
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from opcodes65816 import (OPS, E_STATE, length, state_name, parse_state, m8, x8,  # noqa: E402
                          ABS, LONG, REL, RELL, ABSIND, ABSINDX, ABSINDL, IMM8)
from emit65816 import emit_insn, disasm, state_after_rep_sep  # noqa: E402
import ramcode65816  # noqa: E402

MAX_PART = 1200          # instructions per generated function (compile time grows with its size)
# How hard GCC optimizes the generated code (--opt): O1 compiles in about half
# the time of O2, and the program spends most of its time in the PPU and the
# sound chip, which the build's own flags compile
OPT_LINES = []


# ---------------------------------------------------------------- the cartridge
class Rom:
    LOROM, HIROM, EXHIROM = 'LoROM', 'HiROM', 'ExHiROM'

    def __init__(self, path):
        data = open(path, 'rb').read()
        if len(data) % 1024 == 512:
            data = data[512:]                    # copier header
        if len(data) < 0x8000:
            raise SystemExit(f"{path}: too small for a SNES ROM")
        self.data = data
        self.sha256 = hashlib.sha256(data).hexdigest()
        lo, hi, ex = self.score(0x7FC0), self.score(0xFFC0), self.score(0x40FFC0)
        if ex > lo and ex > hi:
            self.mapping, self.header = self.EXHIROM, 0x40FFC0
        else:
            self.mapping, self.header = (self.HIROM, 0xFFC0) if hi > lo else (self.LOROM, 0x7FC0)
        h = data[self.header:self.header + 0x40]
        self.title = bytes(c if 0x20 <= c < 0x7F else 0x20 for c in h[:21]).decode().rstrip()
        self.chipset = h[0x16]
        self.fast = bool(h[0x15] & 0x10)
        self.chip = self.chip_name(self.chipset, self.title, self.mapping, h[0x15], data[self.header - 1], h[0x17], h[0x1A])
        if self.chip not in self.SUPPORTED:
            raise SystemExit(f"\"{self.title}\" has {self.chip}: snes2cpp handles ROM-only cartridges "
                             f"(with or without SRAM) and the enhancement chips but the ST018, the Super Game Boy "
                             f"and the Satellaview")
        self.spc7110 = self.chip == 'SPC7110'
        self.sdd1 = self.chip == 'S-DD1'
        self.superfx = self.chip == 'Super FX'
        self.sa1 = self.chip == 'SA-1'

    SUPPORTED = (None, 'DSP-1', 'S-DD1', 'Cx4', 'Super FX', 'SA-1', 'DSP-2', 'DSP-3', 'DSP-4', 'ST010', 'ST011',
                 'SPC7110', 'OBC1', 'S-RTC')

    @staticmethod
    def chip_name(chipset, title, mapping=LOROM, mode=0x20, subtype=None, romsize=0, maker=0):
        """Cartridge.cpp's chip test: None (no chip), the chip's name, or
        what the other chip is. Chipset bytes $03-$05 are a DSP; nearly all of
        them the DSP-1; the DSP-2/3/4 go by map mode (and maker) or title. $43
        and $45 on a LoROM board with map mode $22 are the S-DD1. $F3 (a custom
        chip) on LoROM with subtype $10 (the byte before the header) is the
        Cx4. $13-$1A on LoROM ($13, $14, $15, $1A) are the Super FX. $32-$35
        on LoROM with map mode $23 are the SA-1. $F5/$F9 with map mode $3A: the
        SPC7110; $F6 on fast LoROM: the ST010, or the ST011 (ROM size byte
        $09); $25 on fast LoROM: the OBC1; $55 with map mode $35: the S-RTC."""
        if chipset <= 0x02:
            return None
        if chipset in (0x43, 0x45) and mapping == Rom.LOROM and (mode & ~0x10) == 0x22:
            return 'S-DD1'
        if chipset == 0xF3 and mapping == Rom.LOROM and subtype == 0x10:
            return 'Cx4'
        if chipset & 0xF0 == 0x10 and mapping == Rom.LOROM:
            return 'Super FX'
        if chipset & 0xF0 == 0x30 and mapping == Rom.LOROM and (mode & ~0x10) == 0x23:
            return 'SA-1'
        if chipset in (0xF5, 0xF9) and mode == 0x3A:
            return 'SPC7110'
        if chipset == 0xF6 and mapping == Rom.LOROM and mode == 0x30:
            return 'ST011' if romsize == 0x09 else 'ST010'
        if chipset == 0x25 and mode == 0x30:
            return 'OBC1'
        if chipset == 0x55 and mode == 0x35:
            return 'S-RTC'
        if chipset == 0xF5 and mode == 0x30:
            return "an ST018 chip"
        if chipset > 0x05:
            return f"an enhancement chip (chipset byte ${chipset:02X})"
        if title.startswith("DUNGEON MASTER") or (chipset == 0x05 and mode == 0x20):
            return 'DSP-2'
        if (title.startswith("SD") and len(title) >= 4 and title.endswith("GX")) or \
                (chipset == 0x05 and mode == 0x30 and maker == 0xB2):
            return 'DSP-3'
        if "TOP GEAR 3000" in title or "TG3000" in title or (chipset == 0x03 and mode == 0x30):
            return 'DSP-4'
        return 'DSP-1'

    def score(self, at):
        """Cartridge.cpp's scoreHeader: how much the bytes at `at` look like the header"""
        d = self.data
        if at + 0x40 > len(d):
            return -100
        h = d[at:at + 0x40]
        score = 0
        check, comp = h[0x1E] | (h[0x1F] << 8), h[0x1C] | (h[0x1D] << 8)
        if (check + comp) & 0xFFFF == 0xFFFF:
            score += 8
        mode = h[0x15] & ~0x10
        if at == 0x7FC0 and mode in (0x20, 0x22, 0x23): score += 4   # ($22: the S-DD1, $23: the SA-1)
        if at == 0xFFC0 and mode in (0x21, 0x2A): score += 4   # ($2A: the SPC7110)
        if at == 0x40FFC0 and mode == 0x25: score += 4
        reset = h[0x3C] | (h[0x3D] << 8)
        score += 2 if reset >= 0x8000 else -4
        score -= sum(1 for c in h[:21] if c < 0x20 or c > 0x7E)
        return score

    def mirror(self, off):
        """Cartridge.cpp's mirror(): a ROM that isn't a power of two repeats its last part"""
        size = len(self.data)
        base, mask = 0, 1 << 23
        while off >= size:
            while not (off & mask):
                mask >>= 1
            off -= mask
            if size > mask:
                size -= mask
                base += mask
            mask >>= 1
        return base + off

    def offset(self, addr, mirrors=False):
        """File offset of the ROM byte at a 24-bit address, or None where the
        address isn't ROM that code runs from. Banks past the end of the ROM
        (where the cartridge mirrors it) count only with mirrors=True: games
        don't run code there, and a wrong guess that jumps there would
        otherwise drag every bank in."""
        bank, a = addr >> 16, addr & 0xFFFF
        if bank in (0x7E, 0x7F):
            return None
        if self.sdd1:
            # Cartridge.cpp's S-DD1 map as the console starts it (its bank
            # registers $4804-$4807 at 0-3, nothing moved by bit 7): $C0-$FF
            # are the ROM a 64 KB bank at a time, $00-$3F/$80-$BF:$8000-$FFFF
            # the first 2 MB. (SnesEngine runs no translation in a bank the
            # game has moved.)
            if bank >= 0xC0:
                off = ((bank & 0x3F) << 16) | a
            elif bank & 0x40 or a < 0x8000:
                return None
            else:
                off = ((bank & 0x3F) << 15) | (a & 0x7FFF)
        elif self.sa1:
            # Cartridge.cpp's SA-1 map as the console starts it (the Super
            # MMC's blocks at 0-3, LoROM banks not switched): $00-$3F and
            # $80-$BF:$8000-$FFFF the 4 MB in 32 KB banks, $C0-$FF in 64 KB
            # banks. (SnesEngine runs no translation in a bank the game has
            # switched.) I-RAM and BW-RAM aren't ROM.
            if bank >= 0xC0:
                off = ((bank & 0x3F) << 16) | a
            elif bank & 0x40 or a < 0x8000:
                return None
            else:
                off = ((bank & 0x80) << 14) | ((bank & 0x3F) << 15) | (a & 0x7FFF)
        elif self.spc7110:
            # Cartridge.cpp's SPC7110 map: the program (the file's first 1 MB)
            # at $00-$0F/$80-$8F:$8000-$FFFF and $C0-$CF; the data ROM the
            # game sees through its windows isn't code
            if bank >= 0xC0:
                if bank >= 0xD0:
                    return None
                off = ((bank & 0x0F) << 16) | a
            elif bank & 0x40 or a < 0x8000 or (bank & 0x3F) >= 0x10:
                return None
            else:
                off = ((bank & 0x0F) << 16) | a
        elif self.superfx:
            # Cartridge.cpp's Super FX map: $00-$3F/$80-$BF:$8000-$FFFF LoROM,
            # $40-$5F/$C0-$DF the ROM in 64 KB banks; the rest isn't ROM
            if a < 0x8000:
                return None
            if bank & 0x40:
                if bank & 0x20:
                    return None
                off = ((bank & 0x1F) << 16) | a
            else:
                off = ((bank & 0x3F) << 15) | (a & 0x7FFF)
        elif self.mapping == self.LOROM:
            if a < 0x8000:
                return None
            off = ((bank & 0x7F) << 15) | (a & 0x7FFF)
        elif bank >= 0xC0 or 0x40 <= (bank & 0x7F) < 0x7E or a >= 0x8000:
            off = ((bank & 0x3F) << 16) | a
            if self.mapping == self.EXHIROM and not bank & 0x80:
                off |= 0x400000           # ExHiROM: banks $00-$7D are the ROM past 4 MB
        else:
            return None
        if off < len(self.data):
            return off
        return self.mirror(off) if mirrors else None

    def guess_ok(self, addr):
        """Whether a guessed pointer (a table's) can be a code address. On
        the S-DD1, $C0-$FF:$0000-$7FFF is ROM too, but a guess read on into
        data there reaches every bank, so guesses stay at $8000 and up, as
        in LoROM: the code record has the targets the game really uses."""
        return self.offset(addr) is not None and (not (self.sdd1 or self.sa1) or addr & 0xFFFF >= 0x8000)

    def byte(self, addr):
        off = self.offset(addr, mirrors=True)
        return None if off is None else self.data[off]

    def word(self, addr):
        lo, hi = self.byte(addr), self.byte((addr & 0xFF0000) | ((addr + 1) & 0xFFFF))
        return None if lo is None or hi is None else lo | (hi << 8)

    def vector(self, at):
        return self.data[self.header + at - 0xFFC0] | (self.data[self.header + at - 0xFFC0 + 1] << 8)


# ---------------------------------------------------------------- finding the code
class Insn:
    __slots__ = ('addr', 'op', 'operands', 'state', 'len', 'succ', 'kind', 'calls', 'ram')

    def __init__(self, addr, op, operands, state, ram=False):
        self.addr, self.op, self.operands, self.state = addr, op, operands, state
        self.ram = ram            # code in work RAM (an "R" line of the code record)
        self.len = length(op, state)
        self.succ = []            # (addr, state) it continues at, as far as known
        self.kind = 'fall'
        self.calls = None         # (target, state, return address) for JSR/JSL


def pushes(mnem, state):
    """bytes a push (+) or pull (-) moves S by, None for anything that sets S"""
    w = {'pha': 1 if m8(state) else 2, 'phx': 1 if x8(state) else 2, 'phy': 1 if x8(state) else 2,
         'php': 1, 'phb': 1, 'phk': 1, 'phd': 2, 'pea': 2, 'pei': 2, 'per': 2}
    if mnem in w:
        return w[mnem]
    p = {'pla': 1 if m8(state) else 2, 'plx': 1 if x8(state) else 2, 'ply': 1 if x8(state) else 2,
         'plp': 1, 'plb': 1, 'pld': 2}
    if mnem in p:
        return -p[mnem]
    if mnem in ('txs', 'tcs'):
        return None
    return 0


class Analysis:
    def __init__(self, rom):
        self.rom = rom
        self.insns = {}           # (addr, state) -> Insn
        self.work = []
        self.entries = set()      # (addr, state) seeds: vectors, code records
        self.php_hint = {}        # (addr, state) -> state the last PHP on the way saved
        self.call_sites = []
        self.tables = 0
        self.inline_tables = 0
        self.inline_done = set()
        self.notes = []
        self.ram = []             # RamCode: "R" lines of the code records
        self.ram_keys = set()

    def add(self, addr, state, hint=None):
        key = (addr, state)
        if key in self.insns or self.rom.offset(addr) is None:
            return
        if key not in self.php_hint:
            self.php_hint[key] = hint
            self.work.append(key)

    def seed(self, addr, state):
        self.entries.add((addr, state))
        self.add(addr, state)

    def decode(self, addr, state):
        rom = self.rom
        op = rom.byte(addr)
        if op is None:
            return None
        n = length(op, state)
        if (addr & 0xFFFF) + n > 0x10000:
            return None           # would wrap to the bank's $0000: not ROM
        operands = []
        for i in range(1, n):
            b = rom.byte(addr + i)
            if b is None:
                return None
            operands.append(b)
        return Insn(addr, op, operands, state)

    def run(self):
        while self.work:
            key = self.work.pop()
            if key in self.insns:
                continue
            addr, state = key
            ins = self.decode(addr, state)
            if ins is None:
                continue
            self.insns[key] = ins
            self.follow(ins, self.php_hint.get(key))

    def follow(self, ins, hint):
        mnem, mode = OPS[ins.op]
        st = ins.state
        bank, pc = ins.addr >> 16, ins.addr & 0xFFFF
        nxt = bank << 16 | ((pc + ins.len) & 0xFFFF)
        o = ins.operands

        def go(a, s, h=hint):
            ins.succ.append((a, s))
            self.add(a, s, h)

        if mnem in ('rep', 'sep'):
            go(nxt, state_after_rep_sep(st, mnem, o[0]))
        elif mnem == 'php':
            go(nxt, st, st)
        elif mnem == 'plp':
            ins.kind = 'dyn'
            go(nxt, hint if hint is not None else st, None)
        elif mnem == 'xce':
            ins.kind = 'dyn'
            prev = self.insns.get((ins.addr - 1, st)) if pc else None
            carry = None
            if prev is not None and OPS[prev.op][0] in ('clc', 'sec'):
                carry = OPS[prev.op][0] == 'sec'
            if st == E_STATE:
                after = [E_STATE] if carry else [3] if carry is False else [3, E_STATE]
            else:
                after = [E_STATE] if carry else [st] if carry is False else [st, E_STATE]
            for s in after:
                go(nxt, s)
        elif mnem in ('bra', 'brl') or (mnem == 'jmp' and mode == ABS):
            ins.kind = 'jump'
            if mode == ABS:
                t = o[0] | (o[1] << 8)
            elif mode == REL:
                t = (pc + 2 + (o[0] - 256 if o[0] & 0x80 else o[0])) & 0xFFFF
            else:
                t = (pc + 3 + (o[0] | (o[1] << 8))) & 0xFFFF
            go(bank << 16 | t, st)
        elif mode == REL:
            t = (pc + 2 + (o[0] - 256 if o[0] & 0x80 else o[0])) & 0xFFFF
            go(bank << 16 | t, st)
            go(nxt, st)
        elif mnem == 'jml' and mode == LONG:
            ins.kind = 'jump'
            go(o[0] | (o[1] << 8) | (o[2] << 16), st)
        elif mnem == 'jsr' and mode == ABS:
            ins.kind = 'call'
            t = bank << 16 | o[0] | (o[1] << 8)
            ins.calls = (t, st, nxt)
            self.call_sites.append(ins)
            go(t, st, None)
        elif mnem == 'jsl':
            ins.kind = 'call'
            t = o[0] | (o[1] << 8) | (o[2] << 16)
            ins.calls = (t, st, nxt)
            self.call_sites.append(ins)
            go(t, st, None)
        elif mode == ABSINDX:            # jmp (abs,x) / jsr (abs,x): a jump table in this bank
            ins.kind = 'indirect'
            for t in self.jump_table(bank, o[0] | (o[1] << 8)):
                go(t, st, None if mnem == 'jsr' else hint)
            if mnem == 'jsr':
                ins.kind = 'call'
                ins.calls = (None, st, nxt)
                self.call_sites.append(ins)
        elif mnem in ('rts', 'rtl'):
            ins.kind = 'ret'
        elif mnem in ('rti', 'brk', 'cop', 'wai', 'stp') or mode in (ABSIND, ABSINDL):
            ins.kind = 'exit'
            if mnem in ('wai',):
                go(nxt, st)       # where it carries on after the interrupt
        elif mnem in ('mvn', 'mvp'):
            go(nxt, st)
        else:
            go(nxt, st)

    def jump_table(self, bank, at):
        """Targets of jmp (at,x): 16-bit pointers into this bank's ROM, read
        while they look like code addresses (a guess: a translation of a
        wrong one is never run unless the game goes there)"""
        out = []
        for i in range(0, 128):
            a = bank << 16 | ((at + 2 * i) & 0xFFFF)
            w = self.rom.word(a)
            if w is None or self.rom.offset(bank << 16 | w) is None:
                break
            if self.rom.mapping == Rom.LOROM and w < 0x8000:   # (S-DD1 and SA-1 too: see guess_ok)
                break
            out.append(bank << 16 | w)
        if out:
            self.tables += 1
        return out

    def inline_table(self, at):
        """Pointers right after a call to a jump engine: 16-bit ones into the
        caller's bank, or 24-bit ones, whichever reads as more code
        addresses (a guess, like jump_table)"""
        bank = at >> 16
        short, long_ = [], []
        for i in range(64):
            w = self.rom.word(bank << 16 | ((at + 2 * i) & 0xFFFF))
            if w is None or not self.rom.guess_ok(bank << 16 | w):
                break
            short.append(bank << 16 | w)
        for i in range(64):
            a = bank << 16 | ((at + 3 * i) & 0xFFFF)
            w, b = self.rom.word(a), self.rom.byte(bank << 16 | ((at + 3 * i + 2) & 0xFFFF))
            if w is None or b is None or not self.rom.guess_ok(b << 16 | w):
                break
            long_.append(b << 16 | w)
        out = long_ if len(long_) > len(short) else short
        if out:
            self.inline_tables += 1
        return out

    # ---- what a routine returns with: the states at its RTS/RTL, and
    # whether it takes its own return address off the stack (a "jump engine"
    # that reads the data after the call)
    def summary(self, target, state, memo, active):
        key = (target, state)
        if key in memo:
            return memo[key]
        if key in active:
            return (set(), False, set())
        active.add(key)
        states, eats, jumps = set(), False, set()
        seen = set()
        stack = [(key, 0)]
        while stack:
            k, depth = stack.pop()
            if k in seen:
                continue
            seen.add(k)
            ins = self.insns.get(k)
            if ins is None:
                continue
            mnem = OPS[ins.op][0]
            if depth is not None:
                d = pushes(mnem, ins.state)
                depth = None if d is None else depth + d
                if depth is not None and depth < 0:
                    eats = True
                    depth = None
            if ins.kind == 'ret':
                if depth == 0 or depth is None:
                    states.add(ins.state)
                continue
            if ins.kind in ('exit', 'indirect') and OPS[ins.op][1] in (ABSIND, ABSINDL, ABSINDX):
                jumps.add(ins.state)
            if ins.kind == 'call' and ins.calls[0] is not None:
                t, s, ret = ins.calls
                sub_states, sub_eats, _ = self.summary(t, s, memo, active)
                if not sub_eats:
                    for rs in (sub_states or {s}):
                        stack.append(((ret, rs), depth))
                continue
            if ins.kind == 'call':
                stack.append(((ins.calls[2], ins.state), depth))
                continue
            for a in ins.succ:
                stack.append((a, depth))
        active.discard(key)
        memo[key] = (states, eats, jumps)
        return memo[key]

    def returns(self):
        """Adds every call's return point, in the states the routine returns
        in. Returns whether anything new was found."""
        memo = {}
        before = len(self.insns)
        for ins in self.call_sites:
            t, s, ret = ins.calls
            if t is None:
                rs, eats, jumps = {s}, False, set()
            else:
                rs, eats, jumps = self.summary(t, s, memo, set())
                if not rs:
                    rs = {s}
            if eats and (ret, s) not in self.entries:
                # A routine that takes its return address off the stack reads
                # what follows the call: usually a table of pointers it jumps
                # through (a "jump engine", like SMW's ExecutePtr)
                if ins.addr not in self.inline_done:
                    self.inline_done.add(ins.addr)
                    for x in (jumps or {s}):
                        for tgt in self.inline_table(ret):
                            self.add(tgt, x)
                continue
            hint = self.php_hint.get((ins.addr, ins.state))   # (a PHP before the call: PLP after it)
            for x in rs:
                if (ret, x) not in ins.succ:
                    ins.succ.append((ret, x))
                self.add(ret, x, hint)
        self.run()
        return len(self.insns) != before

    def solve(self):
        self.run()
        rounds = 0
        while self.returns() and rounds < 50:
            rounds += 1


# ---------------------------------------------------------------- writing the C++
def fn_name(bank, part):
    return f"snesBank{bank:02X}_{part}"


class BankFlow:
    """Control flow inside one generated function (part of one bank)"""

    def __init__(self, bank, here, moves=False):
        self.bank, self.here = bank, here     # here: set of (pc, state) in this function
        # moves: an S-DD1 game, which can move its banks. Then this function
        # also runs code in a bank the game moved onto this bank's ROM (r.PB
        # is that bank: SnesEngine::runFrame), so a jump to this bank by
        # number stays in the function only while this bank is where it
        # started (Cartridge::codeBank)
        self.moves = moves

    def label(self, pc, st):
        return f"L_{pc:04X}_{st}"

    def goto(self, pc, st):
        if (pc, st) in self.here:
            return f"goto {self.label(pc, st)};"
        return f"{{ r.PC = 0x{pc:04x}; return true; }}"

    def long(self, bank, pc, st):
        if bank == self.bank and self.moves:
            return (f"{{ r.PB = 0x{bank:02x}; if (e.cartridge().codeBank(0x{bank:02x}) == 0x{bank:02x}) "
                    f"{self.goto(pc, st)} else {{ r.PC = 0x{pc:04x}; return true; }} }}")
        if bank == self.bank:
            return self.goto(pc, st)
        return f"{{ r.PB = 0x{bank:02x}; r.PC = 0x{pc:04x}; return true; }}"

    def dispatch(self, st):
        return f"key = ((uint32_t)r.PC << 3) | {st}; ran = true; goto dispatch;"

    def dispatch_dynamic(self):
        return "key = s2c::keyOf(r); ran = true; goto dispatch;"

    def dispatch_long(self, st):
        if self.moves:
            return (f"if (r.PB == 0x{self.bank:02x} && e.cartridge().codeBank(0x{self.bank:02x}) == 0x{self.bank:02x}) "
                    f"{{ {self.dispatch(st)} }} return true;")
        return f"if (r.PB == 0x{self.bank:02x}) {{ {self.dispatch(st)} }} return true;"

    def leave(self):
        return "return true;"


def sa1_fn_name(bank, part):
    return f"sa1Bank{bank:02X}_{part}"


def write_part(path, rom, bank, part, lo, hi, insns, sa1=False):
    head = [f"// Generated by snes/converter/snes2cpp.py from \"{rom.title}\": "
            f"{'the SA-1' + chr(39) + 's code in ' if sa1 else ''}bank ${bank:02X}, "
            f"${lo:04X}-${hi:04X}, {len(insns)} instructions",
            "// (states: mx/mX/Mx/MX = native mode, capital = that flag set (8 bits); E = emulation mode)",
            "",
            *OPT_LINES,
            *(["#define SNES2CPP_SA1_CODE"] if sa1 else []),
            '#include "SnesGen.hpp"',
            ""]
    name = sa1_fn_name(bank, part) if sa1 else fn_name(bank, part)
    with open(path, 'w') as f:
        f.write("\n".join(head + function_lines(name, bank, insns, sa1, moves=rom.sdd1 and not sa1)) + "\n")


def function_lines(name, bank, insns, sa1=False, moves=False):
    here = {(i.addr & 0xFFFF, i.state) for i in insns}
    flow = BankFlow(bank, here, moves)
    order = sorted(insns, key=lambda i: (i.state, i.addr))
    if sa1:
        start = [f"bool {name}(SNESSA1& bus, uint32_t key)",
                 "{",
                 "    SNESSA1& e = bus;",
                 "    CPU65816Regs& r = bus.codeRegs();"]
    else:
        start = [f"bool {name}(SnesEngine& e, uint32_t key)",
                 "{",
                 "    CPU65816::Regs& r = e.regs();",
                 "    SNESBus& bus = e.bus;"]
    out = start + [
           "    bool ran = false;",
           "    uint32_t a = 0, p = 0, t = 0;",
           "    uint16_t v = 0;",
           "    (void)a; (void)p; (void)t; (void)v;",
           "dispatch:",
           "    switch (key)",
           "    {"]
    for i in sorted(insns, key=lambda i: (i.addr, i.state)):
        out.append(f"    case 0x{((i.addr & 0xFFFF) << 3) | i.state:x}: goto {flow.label(i.addr & 0xFFFF, i.state)};")
    out.append("    default: return ran;")
    out.append("    }")
    out.append("    SLOW_PATH()")
    prev_fall = None
    for i in order:
        pc = i.addr & 0xFFFF
        if prev_fall is not None and prev_fall != (pc, i.state):
            out.append("    " + flow.goto(*prev_fall))
        raw = ' '.join(f"{b:02X}" for b in [i.op] + i.operands)
        out.append(f"{flow.label(pc, i.state)}:   // ${bank:02X}:{pc:04X}  {raw:<11} "
                   f"{disasm(i):<16} {state_name(i.state)}")
        out.append(f"    CHK(0x{(pc << 3) | i.state:x});")
        lines, fall = emit_insn(i, flow)
        out.append("    { " + " ".join(lines) + " }")
        prev_fall = fall
    if prev_fall is not None:
        out.append("    " + flow.goto(*prev_fall))
    out.append("}")
    out.append("")
    return out


def split_bank(insns):
    """A bank's instructions in parts of about MAX_PART, cut between
    addresses (every state of an address stays in one part). Returns
    [(first pc, last pc, insns)]."""
    by_pc = {}
    for i in insns:
        by_pc.setdefault(i.addr & 0xFFFF, []).append(i)
    parts, cur, first = [], [], None
    for pc in sorted(by_pc):
        if cur and len(cur) + len(by_pc[pc]) > MAX_PART:
            parts.append((first, pc - 1, cur))
            cur, first = [], None
        if first is None:
            first = pc
        cur += by_pc[pc]
    if cur:
        parts.append((first, 0xFFFF, cur))
    return parts


def write_all(rom, ana, outdir, sa1):
    os.makedirs(outdir, exist_ok=True)
    for name in os.listdir(outdir):
        if (name.startswith('SnesBank') or name.startswith('SnesRam') or name.startswith('SnesSA1Bank')) \
                and name.endswith('.cpp'):
            os.remove(os.path.join(outdir, name))
    by_bank = {}
    for ins in ana.insns.values():
        by_bank.setdefault(ins.addr >> 16, []).append(ins)
    parts = {}
    for bank in sorted(by_bank):
        for n, (lo, hi, insns) in enumerate(split_bank(by_bank[bank])):
            parts[(bank, n)] = (lo, hi)
            write_part(os.path.join(outdir, f"SnesBank{bank:02X}_{n}.cpp"), rom, bank, n, lo, hi, insns)
    banks = sorted(by_bank)
    out = [f"// Generated by snes/converter/snes2cpp.py from \"{rom.title}\" ({rom.mapping}): "
           f"{len(ana.insns)} instructions in {len(parts)} function(s)",
           "",
           '#include "SnesEngine.hpp"',
           ""]
    for (bank, part) in sorted(parts):
        out.append(f"bool {fn_name(bank, part)}(SnesEngine& e, uint32_t key);")
    out.append("")
    out.append("namespace")
    out.append("{")
    for bank in banks:
        mine = [(p, parts[(b, p)]) for (b, p) in sorted(parts) if b == bank]
        out.append(f"bool bank{bank:02X}(SnesEngine& e, uint32_t key)")
        out.append("{")
        out.append("    uint32_t pc = key >> 3;")
        out.append("    (void)pc;")
        for p, (lo, hi) in mine[:-1]:
            out.append(f"    if (pc <= 0x{hi:04x}) return {fn_name(bank, p)}(e, key);")
        out.append(f"    return {fn_name(bank, mine[-1][0])}(e, key);")
        out.append("}")
    out.append("}")
    out.append("")
    table = ["nullptr"] * 256
    for bank in banks:
        table[bank] = f"bank{bank:02X}"
    out.append("extern const SnesEngine::BankFn kSnesBanks[256] = {")
    for i in range(0, 256, 8):
        out.append("    " + ", ".join(table[i:i + 8]) + ",")
    out.append("};")
    out.append(f"extern const unsigned long kSnesTranslated = "
               f"{len(ana.insns) + sum(len(r.insns) for r in ana.ram) + len(sa1.insns)}UL;")
    out += write_ram(rom, ana, outdir)
    out += write_sa1(rom, sa1, outdir, parts)
    with open(os.path.join(outdir, "SnesGame.cpp"), 'w') as f:
        f.write("\n".join(out) + "\n")
    return parts


def write_sa1(rom, sa1, outdir, parts):
    """The SA-1's code: its functions (gen/SnesSA1Bank<BB>_<n>.cpp) and the
    table SNESSA1::run finds them by (kSnesSa1Banks; all null for other
    cartridges). Adds to parts; returns SnesGame.cpp's lines."""
    by_bank = {}
    for ins in sa1.insns.values():
        by_bank.setdefault(ins.addr >> 16, []).append(ins)
    mine = {}
    for bank in sorted(by_bank):
        for n, (lo, hi, insns) in enumerate(split_bank(by_bank[bank])):
            mine[(bank, n)] = (lo, hi)
            parts[('A', bank, n)] = (lo, hi)
            write_part(os.path.join(outdir, f"SnesSA1Bank{bank:02X}_{n}.cpp"), rom, bank, n, lo, hi, insns, True)
    out = [""]
    for (bank, part) in sorted(mine):
        out.append(f"bool {sa1_fn_name(bank, part)}(SNESSA1& e, uint32_t key);")
    out.append("namespace")
    out.append("{")
    banks = sorted(by_bank)
    for bank in banks:
        fns = [(p, mine[(b, p)]) for (b, p) in sorted(mine) if b == bank]
        out.append(f"bool sa1Bank{bank:02X}(SNESSA1& e, uint32_t key)")
        out.append("{")
        out.append("    uint32_t pc = key >> 3;")
        out.append("    (void)pc;")
        for p, (lo, hi) in fns[:-1]:
            out.append(f"    if (pc <= 0x{hi:04x}) return {sa1_fn_name(bank, p)}(e, key);")
        out.append(f"    return {sa1_fn_name(bank, fns[-1][0])}(e, key);")
        out.append("}")
    out.append("}")
    table = ["nullptr"] * 256
    for bank in banks:
        table[bank] = f"sa1Bank{bank:02X}"
    out.append("extern const SNESSA1::CodeFn kSnesSa1Banks[256] = {")
    for i in range(0, 256, 8):
        out.append("    " + ", ".join(table[i:i + 8]) + ",")
    out.append("};")
    return out


# ---------------------------------------------------------------- code in RAM
class RamCode:
    """One "R" line: code the game ran in work RAM, as its bytes were"""

    def __init__(self, entry, state, h, runs, insns):
        self.entry, self.state, self.hash, self.runs, self.insns = entry, state, h, runs, insns


def read_ram_line(line, ana):
    """R BBAAAA STATE HASH 7EIIII:BYTES ...: kept when the walk and hash of
    its bytes come out as the runtime's (RamCode.cpp)"""
    parts = line.split()
    try:
        entry, state, h = int(parts[1], 16), parse_state(parts[2]), int(parts[3], 16)
        mem, runs = {}, []
        for p in parts[4:]:
            at, hexbytes = p.split(':')
            start = int(at, 16) - 0x7E0000
            data = bytes.fromhex(hexbytes)
            runs.append((start, len(data)))
            for i, b in enumerate(data):
                mem[start + i] = b
    except (ValueError, IndexError):
        return False
    key = (entry, state, h)
    if key in ana.ram_keys:
        return True
    walked = ramcode65816.walk(entry, state, mem.get)
    if walked is None or ramcode65816.runs(walked[1]) != runs or \
            ramcode65816.ram_hash(entry, state, runs, mem.get) != h:
        ana.notes.append(f"code in RAM at ${entry:06X} ({state_name(state)}, hash {h:016X}): "
                         "its bytes don't give its footprint and hash; left out")
        return False
    bank = entry & 0xFF0000
    insns = [Insn(bank | pc, op, ops, st, ram=True) for pc, st, op, ops in walked[0]]
    ana.ram_keys.add(key)
    ana.ram.append(RamCode(entry, state, h, runs, insns))
    return True


def write_ram(rom, ana, outdir):
    """One function per piece of code in RAM (several to a file, SnesRam<n>.cpp),
    and the tables the engine finds them by (kSnesRam). Returns SnesGame.cpp's lines."""
    names, files, cur, size = [], [], [], 0
    for n, rc in enumerate(ana.ram):
        name = f"snesRam{n}"
        names.append(name)
        if cur and size + len(rc.insns) > MAX_PART:
            files.append(cur)
            cur, size = [], 0
        cur.append((name, rc))
        size += len(rc.insns)
    if cur:
        files.append(cur)
    for k, group in enumerate(files):
        lines = [f"// Generated by snes/converter/snes2cpp.py from \"{rom.title}\": code the game runs in work RAM",
                 "// (states: mx/mX/Mx/MX = native mode, capital = that flag set (8 bits); E = emulation mode)",
                 "", *OPT_LINES, '#include "SnesGen.hpp"', ""]
        for name, rc in group:
            lines.append(f"// entry ${rc.entry:06X} {state_name(rc.state)}, hash {rc.hash:016X}")
            lines += function_lines(name, rc.entry >> 16, rc.insns)
        with open(os.path.join(outdir, f"SnesRam{k}.cpp"), 'w') as f:
            f.write("\n".join(lines) + "\n")
    out = [""]
    for name in names:
        out.append(f"bool {name}(SnesEngine& e, uint32_t key);")
    runs, entries, insns = [], [], []
    for n, rc in enumerate(ana.ram):
        entries.append(f"    {{ 0x{rc.entry:06x}, {rc.state}, 0x{rc.hash:016x}ull, {len(runs)}, {len(rc.runs)}, {names[n]} }},")
        runs += rc.runs
        for i in rc.insns:
            insns.append(((i.addr >> 16) << 19 | (i.addr & 0xFFFF) << 3 | i.state, n))
    insns.sort()
    out.append("namespace")
    out.append("{")
    out.append("const SnesEngine::RamEntry kRamEntries[] = {")
    out += entries or ["    { 0, 0, 0, 0, 0, nullptr },"]
    out.append("};")
    out.append("const SnesEngine::RamRun kRamRuns[] = {")
    out += [f"    {{ 0x{a:05x}, {l} }}," for a, l in runs] or ["    { 0, 0 },"]
    out.append("};")
    out.append("const SnesEngine::RamInsn kRamInsns[] = {")
    out += [f"    {{ 0x{k:07x}, {e} }}," for k, e in insns] or ["    { 0, 0 },"]
    out.append("};")
    out.append("}")
    out.append(f"extern const SnesEngine::RamNative kSnesRam = {{ kRamEntries, {len(entries)}, kRamRuns, "
               f"kRamInsns, {len(insns)} }};")
    return out


# ---------------------------------------------------------------- code records
def read_trace(path, rom, ana, sa1=None):
    """Lines "BBAAAA S" (S: mx, mX, Mx, MX or E): ROM code the game ran
    interpreted ("A BBAAAA S": the SA-1's, seeds for sa1); "# rom sha256
    HEX" says which ROM it was made with"""
    n = 0
    with open(path) as f:
        for line in f:
            line = line.strip()
            if line.startswith('# rom sha256 '):
                if line.split()[-1].lower() != rom.sha256:
                    print(f"{path}: made with another ROM, not used")
                    return 0
                continue
            if not line or line.startswith('#') or line.startswith('D '):
                continue            # (D: ROM data the game read, for standalone builds: sfc2cpp.py)
            if line.startswith('R '):
                if read_ram_line(line, ana):
                    n += 1
                continue
            if line.startswith('A '):
                parts = line.split()
                try:
                    addr, st = int(parts[1], 16), parse_state(parts[2])
                except (ValueError, IndexError):
                    continue
                if sa1 is not None:
                    sa1.seed(addr, st)
                    n += 1
                continue
            parts = line.split()
            try:
                addr, st = int(parts[0], 16), parse_state(parts[1])
            except (ValueError, IndexError):
                continue
            ana.seed(addr, st)
            n += 1
    return n


def read_trace_list(path):
    """tools/playtraces.py's list: "path<TAB>size<TAB>mtime" per line"""
    if not path or not os.path.exists(path):
        return []
    return [l.rstrip('\n').split('\t')[0] for l in open(path) if l.strip()]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('rom')
    ap.add_argument('outdir')
    ap.add_argument('--trace', action='append', default=[], help='code record (repeatable)')
    ap.add_argument('--trace-list', help='file listing code records, one path per line')
    ap.add_argument('--opt', default='1', help="GCC optimization level for the generated code "
                    "(1, 2, s, ...; 'build' leaves it to the build's flags). Default 1")
    args = ap.parse_args()
    if args.opt != 'build':
        OPT_LINES[:] = ["#if defined(__GNUC__) && !defined(__clang__)",
                        f'#pragma GCC optimize("O{args.opt}")',
                        "#endif"]
    rom = Rom(args.rom)
    print(f"\"{rom.title}\": {rom.mapping}{' FastROM' if rom.fast else ''}, {len(rom.data) // 1024} KB"
          f"{', ' + rom.chip if rom.chip else ''}")
    ana = Analysis(rom)
    # Reset (emulation mode), and the native NMI and IRQ handlers in any M/X
    # state (whatever the interrupted code had). Games hardly ever take
    # interrupts in emulation mode or use BRK/COP, and their vectors often point
    # at the native handlers (which would be decoded with the wrong widths) or
    # at nothing: if a game does use them, the code record has them.
    ana.seed(rom.vector(0xFFFC), E_STATE)
    for v in (0xFFEA, 0xFFEE):
        t = rom.vector(v)
        if t >= 0x8000 or rom.mapping != Rom.LOROM:
            for s in range(4):
                ana.seed(t, s)
    # (the SA-1's code: only what the code records have, for an SA-1 cartridge)
    sa1 = Analysis(rom)
    traced = 0
    for t in args.trace + read_trace_list(args.trace_list):
        if os.path.exists(t):
            traced += read_trace(t, rom, ana, sa1 if rom.chip == 'SA-1' else None)
    ana.solve()
    sa1.solve()
    parts = write_all(rom, ana, args.outdir, sa1)
    per_state = [0] * 5
    for ins in ana.insns.values():
        per_state[ins.state] += 1
    banks = sorted({k[0] for k in parts if len(k) == 2})
    console = [k for k in parts if len(k) == 2]
    print(f"wrote {len(ana.insns)} instructions in {len(console)} function(s), banks "
          + " ".join(f"${b:02X}" for b in banks))
    print("  by state: " + ", ".join(f"{state_name(s)} {per_state[s]}" for s in range(5) if per_state[s]))
    print(f"  {ana.tables} jump table(s) and {ana.inline_tables} table(s) after jump-engine calls guessed, "
          f"{len(ana.call_sites)} call(s)")
    if ana.ram:
        print(f"  {len(ana.ram)} piece(s) of code in RAM, {sum(len(r.insns) for r in ana.ram)} instructions")
    if rom.chip == 'SA-1':
        sa1_banks = sorted({k[1] for k in parts if len(k) == 3})
        if sa1.insns:
            print(f"  the SA-1's code: {len(sa1.insns)} instructions in {len(parts) - len(console)} function(s), "
                  f"banks " + " ".join(f"${b:02X}" for b in sa1_banks))
        else:
            print("  the SA-1's code: none in the code records yet (it runs on the interpreter and is logged)")
    for note in ana.notes + sa1.notes:
        print("  " + note)
    if traced:
        print(f"  {traced} entry point(s) from code records")
    else:
        print("\nNo code record yet: only code reachable from the vectors was found. Play the game: "
              "what it runs interpreted is logged to ~/.config/nes2cpp/<program>.trace and the next "
              "build translates it.")


if __name__ == '__main__':
    main()
