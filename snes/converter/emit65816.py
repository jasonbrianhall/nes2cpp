"""C++ for one 65C816 instruction, translated for one M/X/E state.

Each instruction is written to do exactly what CPU65816::step() does for it
(snes/runtime/CPU65816.cpp), bus cycle by bus cycle, with the opcode, the
operands, the widths and the address made constants. The helpers it uses are
in snes/runtime/SnesGen.hpp. snes/tools/optest.py checks every opcode in every
state against the interpreter, cycle by cycle.

Control flow goes through a Flow object (see snes2cpp.py's BankFlow and
optest.py's TestFlow), which knows which addresses and states have a
translation in the same function:
    flow.goto(pc, state)        continue at pc (same bank), translated for state
    flow.long(bank, pc, state)  continue at bank:pc
    flow.dispatch(state)        r.PC was just set at run time: find it (same bank)
    flow.dispatch_dynamic()     the same, for a state only known at run time
    flow.leave()                back to the engine (r.PB / r.PC are set)
"""

from opcodes65816 import (OPS, IMP, ACC, IMM_M, IMM_X, IMM8, DP, DPX, DPY, IND, INDX, INDY, INDL,
                          INDLY, ABS, ABSX, ABSY, LONG, LONGX, SR, SRIY, REL, RELL, ABSIND, ABSINDX,
                          ABSINDL, BLK, PEA, PEI, PER, WDM, E_STATE, m8, x8, length)

BANK0_MODES = (DP, DPX, DPY, SR)


def h(v, digits=0):
    return f"0x{v:0{digits}x}" if digits else f"0x{v:x}"


class Gen:
    """Statements of one instruction, with fetches and internal cycles that
    have nothing between them added up into one clock step."""

    def __init__(self, fast):
        self.fast = fast          # bank $80-$FF: fetch speed is FastROM's when MEMSEL says so
        self.lines = []
        self.nf = 0               # pending fetches
        self.nio = 0              # pending internal cycles
        self.last = 0             # last byte fetched (the open bus)

    def F(self, v):
        self.nf += 1
        self.last = v

    def IO(self, n=1):
        self.nio += n

    def flush(self):
        if self.nf:
            self.lines.append(f"{'FETCHF' if self.fast else 'FETCH'}({self.nf}, {self.nio}, {h(self.last)});")
        elif self.nio == 1:
            self.lines.append("IO();")
        elif self.nio:
            self.lines.append(f"IOS({self.nio});")
        self.nf = self.nio = 0

    def s(self, stmt):
        self.flush()
        self.lines.append(stmt)


def emit_insn(ins, flow):
    """ins: .addr (24 bit), .op, .operands (bytes after the opcode), .state.
    Returns the C++ lines; the caller has written CHK(pc) and the label, and
    goes on to the next instruction itself when the result's fallthrough is set
    (a (pc, state) pair) and the instruction falls through to it."""
    op, st = ins.op, ins.state
    mnem, mode = OPS[op]
    E = st == E_STATE
    M8, X8 = m8(st), x8(st)
    bank = ins.addr >> 16
    pc = ins.addr & 0xFFFF
    ops = ins.operands
    n = length(op, st)
    nxt = (pc + n) & 0xFFFF
    # (code in work RAM always fetches at 8 clocks; ROM in banks $80-$FF at FastROM's speed)
    g = Gen(fast=bank >= 0x80 and not getattr(ins, 'ram', False))
    Es = 'true' if E else 'false'
    Mt = 'true' if M8 else 'false'
    Xt = 'true' if X8 else 'false'
    fall = (nxt, st)              # where it goes on to, if it does
    g.F(op)

    def o8():
        g.F(ops[0])
        return ops[0]

    def o16():
        g.F(ops[0]); g.F(ops[1])
        return ops[0] | (ops[1] << 8)

    def o24():
        g.F(ops[0]); g.F(ops[1]); g.F(ops[2])
        return ops[0] | (ops[1] << 8) | (ops[2] << 16)

    def dl_io():
        g.s("if (r.D & 0xFF) IO();")

    # ---- addressing (CPU65816::ea): leaves the address in a, says if the
    # second byte stays in bank 0
    def ea(m, write):
        if m == DP:
            o = o8(); dl_io(); g.s(f"a = s2c::dp<{Es}>(r, {h(o)});")
        elif m in (DPX, DPY):
            o = o8(); dl_io(); g.IO()
            g.s(f"a = s2c::dp<{Es}>(r, {h(o)} + r.{'X' if m == DPX else 'Y'});")
        elif m == IND:
            o = o8(); dl_io()
            g.s(f"p = RD(s2c::dp<{Es}>(r, {h(o)}));")
            g.s(f"p |= RD(s2c::dp<{Es}>(r, {h(o + 1)})) << 8;")
            g.s("a = ((uint32_t)r.DB << 16) | p;")
        elif m == INDX:
            o = o8(); dl_io(); g.IO()
            g.s(f"p = RD(s2c::dp<{Es}>(r, {h(o)} + r.X));")
            g.s(f"p |= RD(s2c::dp<{Es}>(r, {h(o + 1)} + r.X)) << 8;")
            g.s("a = ((uint32_t)r.DB << 16) | p;")
        elif m == INDY:
            o = o8(); dl_io()
            g.s(f"p = RD(s2c::dp<{Es}>(r, {h(o)}));")
            g.s(f"p |= RD(s2c::dp<{Es}>(r, {h(o + 1)})) << 8;")
            if write or not X8:
                g.IO()
            else:
                g.s("if ((p ^ (p + r.Y)) & 0xFF00) IO();")
            g.s("a = ((((uint32_t)r.DB << 16) | p) + r.Y) & 0xFFFFFF;")
        elif m in (INDL, INDLY):
            o = o8(); dl_io()
            g.s(f"p = RD((r.D + {h(o)}) & 0xFFFF);")
            g.s(f"p |= RD((r.D + {h(o + 1)}) & 0xFFFF) << 8;")
            g.s(f"p |= (uint32_t)RD((r.D + {h(o + 2)}) & 0xFFFF) << 16;")
            g.s("a = (p + r.Y) & 0xFFFFFF;" if m == INDLY else "a = p;")
        elif m == ABS:
            v = o16(); g.s(f"a = ((uint32_t)r.DB << 16) | {h(v)};")
        elif m in (ABSX, ABSY):
            v = o16(); i = 'r.X' if m == ABSX else 'r.Y'
            if write or not X8:
                g.IO()
            else:
                g.s(f"if (({h(v)}u ^ ({h(v)}u + {i})) & 0xFF00) IO();")
            g.s(f"a = ((((uint32_t)r.DB << 16) | {h(v)}) + {i}) & 0xFFFFFF;")
        elif m in (LONG, LONGX):
            v = o24()
            g.s(f"a = ({h(v)} + r.X) & 0xFFFFFF;" if m == LONGX else f"a = {h(v)};")
        elif m == SR:
            o = o8(); g.IO(); g.s(f"a = (r.S + {h(o)}) & 0xFFFF;")
        elif m == SRIY:
            o = o8(); g.IO()
            g.s(f"p = RD((r.S + {h(o)}) & 0xFFFF);")
            g.s(f"p |= RD((r.S + {h(o + 1)}) & 0xFFFF) << 8;")
            g.IO()
            g.s("a = ((((uint32_t)r.DB << 16) | p) + r.Y) & 0xFFFFFF;")
        else:
            raise ValueError(f"no ea for mode {m}")
        return m in BANK0_MODES

    def nxt_of(bank0):
        return "s2c::next0(a)" if bank0 else "s2c::next24(a)"

    def ld(m, w8):
        """the operand's value in v"""
        if m in (IMM_M, IMM_X):
            if w8:
                v = o8()
            else:
                v = o16()
            return h(v)
        b0 = ea(m, False)
        g.s("v = RD(a);")
        if not w8:
            g.s(f"v |= RD({nxt_of(b0)}) << 8;")
        return "v"

    def st_(m, val, w8):
        b0 = ea(m, True)
        g.s(f"WR(a, ({val}) & 0xFF);")
        if not w8:
            g.s(f"WR({nxt_of(b0)}, ({val}) >> 8);")

    def rmw(m, fn):
        if m == ACC:
            g.IO()
            src = "(r.A & 0xFF)" if M8 else "r.A"
            g.s(f"s2c::setA<{Mt}>(r, s2c::{fn}<{Mt}>(r, {src}));")
            return
        b0 = ea(m, True)
        g.s("v = RD(a);")
        if not M8:
            g.s(f"v |= RD({nxt_of(b0)}) << 8;")
        g.IO()
        g.s(f"v = s2c::{fn}<{Mt}>(r, v);")
        if not M8:
            g.s(f"WR({nxt_of(b0)}, v >> 8);")
        g.s("WR(a, v & 0xFF);")

    def idx(expr):
        return f"(uint16_t)(({expr}) & 0xFF)" if X8 else f"(uint16_t)({expr})"

    def push(val):
        g.s(f"s2c::push<{Es}>(r, bus, {val});")

    def pull_expr():
        return f"s2c::pull<{Es}>(r, bus)"

    def pushN(val):
        g.s(f"s2c::pushN(r, bus, {val});")

    def fixS():
        if E:
            g.s("s2c::fixS<true>(r);")

    result_fall = fall
    tail = []                     # control-flow statements after the instruction's body

    ALU = {'ora': 'opORA', 'and': 'opAND', 'eor': 'opEOR', 'adc': 'opADC', 'lda': 'opLDA', 'sbc': 'opSBC'}
    RMW = {'asl': 'opASL', 'rol': 'opROL', 'lsr': 'opLSR', 'ror': 'opROR', 'inc': 'opINC', 'dec': 'opDEC',
           'tsb': 'opTSB', 'trb': 'opTRB'}
    BR = {'bra': 'true', 'bpl': '!(r.P & s2c::FN)', 'bmi': '(r.P & s2c::FN)', 'bvc': '!(r.P & s2c::FV)',
          'bvs': '(r.P & s2c::FV)', 'bcc': '!(r.P & s2c::FC)', 'bcs': '(r.P & s2c::FC)',
          'bne': '!(r.P & s2c::FZ)', 'beq': '(r.P & s2c::FZ)'}

    if mnem in ALU:
        v = ld(mode, M8)
        g.s(f"s2c::{ALU[mnem]}<{Mt}>(r, {v});")
    elif mnem == 'cmp':
        v = ld(mode, M8)
        g.s(f"s2c::opCMP<{Mt}>(r, r.A, {v});")
    elif mnem == 'sta':
        st_(mode, "r.A", M8)
    elif mnem == 'bit':
        v = ld(mode, M8)
        g.s(f"s2c::opBIT<{Mt}, {'true' if mode == IMM_M else 'false'}>(r, {v});")
    elif mnem in RMW:
        rmw(mode, RMW[mnem])
    elif mnem in ('ldx', 'ldy'):
        reg = 'X' if mnem == 'ldx' else 'Y'
        v = ld(mode, X8)
        g.s(f"r.{reg} = {v}; s2c::nz<{Xt}>(r, r.{reg});")
    elif mnem in ('stx', 'sty'):
        st_(mode, 'r.X' if mnem == 'stx' else 'r.Y', X8)
    elif mnem == 'stz':
        st_(mode, '0', M8)
    elif mnem in ('cpx', 'cpy'):
        v = ld(mode, X8)
        g.s(f"s2c::opCMP<{Xt}>(r, r.{'X' if mnem == 'cpx' else 'Y'}, {v});")
    elif mnem in ('inx', 'iny', 'dex', 'dey'):
        reg = 'X' if mnem in ('inx', 'dex') else 'Y'
        d = '+ 1' if mnem in ('inx', 'iny') else '- 1'
        g.IO()
        g.s(f"r.{reg} = {idx(f'r.{reg} {d}')}; s2c::nz<{Xt}>(r, r.{reg});")
    elif mnem in ('tax', 'tay', 'txy', 'tyx', 'tsx'):
        dst, src = {'tax': ('X', 'A'), 'tay': ('Y', 'A'), 'txy': ('Y', 'X'), 'tyx': ('X', 'Y'),
                    'tsx': ('X', 'S')}[mnem]
        g.IO()
        g.s(f"r.{dst} = {idx('r.' + src)}; s2c::nz<{Xt}>(r, r.{dst});")
    elif mnem in ('txa', 'tya'):
        g.IO()
        g.s(f"s2c::setA<{Mt}>(r, r.{'X' if mnem == 'txa' else 'Y'}); s2c::nz<{Mt}>(r, r.A);")
    elif mnem in ('txs', 'tcs'):
        src = 'X' if mnem == 'txs' else 'A'
        g.IO()
        g.s(f"r.S = (uint16_t)(0x0100 | (r.{src} & 0xFF));" if E else f"r.S = r.{src};")
    elif mnem == 'tsc':
        g.IO(); g.s("r.A = r.S; s2c::nz16(r, r.A);")
    elif mnem == 'tcd':
        g.IO(); g.s("r.D = r.A; s2c::nz16(r, r.D);")
    elif mnem == 'tdc':
        g.IO(); g.s("r.A = r.D; s2c::nz16(r, r.A);")
    elif mnem == 'xba':
        g.IO(2); g.s("r.A = (uint16_t)((r.A >> 8) | (r.A << 8)); s2c::nz8(r, r.A);")
    elif mnem in ('clc', 'sec', 'cli', 'sei', 'clv', 'cld', 'sed'):
        g.IO()
        g.s({'clc': "r.P &= ~s2c::FC;", 'sec': "r.P |= s2c::FC;", 'cli': "r.P &= ~s2c::FI; IRQCHK();",
             'sei': "r.P |= s2c::FI;", 'clv': "r.P &= ~s2c::FV;", 'cld': "r.P &= ~s2c::FD;",
             'sed': "r.P |= s2c::FD;"}[mnem])
    elif mnem in ('rep', 'sep'):
        v = o8(); g.IO()
        if mnem == 'rep':
            g.s(f"r.P &= (uint8_t)~{h(v)}; s2c::flagsChanged(r);" + (" IRQCHK();" if v & 0x04 else ""))
        else:
            g.s(f"r.P |= {h(v)}; s2c::flagsChanged(r);")
        result_fall = (nxt, state_after_rep_sep(st, mnem, v))
    elif mnem == 'xce':
        g.IO()
        g.s("t = r.P & s2c::FC;")
        g.s("r.P = (r.P | s2c::FC);" if E else "r.P = (r.P & ~s2c::FC);")
        g.s("r.E = t != 0; s2c::flagsChanged(r);")
        g.s(f"r.PC = {h(nxt)};")
        tail.append(flow.dispatch_dynamic())
        result_fall = None
    elif mnem in ('pha', 'phx', 'phy'):
        reg = {'pha': 'A', 'phx': 'X', 'phy': 'Y'}[mnem]
        w8 = M8 if mnem == 'pha' else X8
        g.IO()
        if w8:
            push(f"r.{reg} & 0xFF")
        else:
            push(f"r.{reg} >> 8"); push(f"r.{reg} & 0xFF")
    elif mnem == 'pla':
        g.IO(2)
        if M8:
            g.s(f"s2c::setA<true>(r, {pull_expr()});")
        else:
            g.s(f"v = {pull_expr()};"); g.s(f"r.A = v | ({pull_expr()} << 8);")
        g.s(f"s2c::nz<{Mt}>(r, r.A);")
    elif mnem in ('plx', 'ply'):
        reg = 'X' if mnem == 'plx' else 'Y'
        g.IO(2)
        if X8:
            g.s(f"r.{reg} = {pull_expr()};")
        else:
            g.s(f"v = {pull_expr()};"); g.s(f"r.{reg} = v | ({pull_expr()} << 8);")
        g.s(f"s2c::nz<{Xt}>(r, r.{reg});")
    elif mnem == 'php':
        g.IO(); push("r.P")
    elif mnem == 'plp':
        g.IO(2)
        g.s(f"r.P = {pull_expr()}; s2c::flagsChanged(r); IRQCHK();")
        g.s(f"r.PC = {h(nxt)};")
        tail.append(flow.dispatch_dynamic())
        result_fall = None
    elif mnem == 'phb':
        g.IO(); pushN("r.DB"); fixS()
    elif mnem == 'phk':
        g.IO(); pushN("r.PB"); fixS()
    elif mnem == 'plb':
        g.IO(2); g.s("r.DB = s2c::pullN(r, bus);"); fixS(); g.s("s2c::nz8(r, r.DB);")
    elif mnem == 'phd':
        g.IO(); pushN("r.D >> 8"); pushN("r.D & 0xFF"); fixS()
    elif mnem == 'pld':
        g.IO(2); g.s("v = s2c::pullN(r, bus);"); g.s("r.D = v | (s2c::pullN(r, bus) << 8);"); fixS()
        g.s("s2c::nz16(r, r.D);")
    elif mnem == 'pea':
        v = o16(); pushN(h(v >> 8)); pushN(h(v & 0xFF)); fixS()
    elif mnem == 'pei':
        o = o8(); dl_io()
        g.s(f"v = RD((r.D + {h(o)}) & 0xFFFF);")
        g.s(f"v |= RD((r.D + {h(o + 1)}) & 0xFFFF) << 8;")
        pushN("v >> 8"); pushN("v & 0xFF"); fixS()
    elif mnem == 'per':
        v = o16(); g.IO()
        v = (v + nxt) & 0xFFFF
        pushN(h(v >> 8)); pushN(h(v & 0xFF)); fixS()
    elif mnem == 'jmp' and mode == ABS:
        v = o16()
        g.flush()
        tail.append(flow.goto(v, st))
        result_fall = None
    elif mnem == 'jml' and mode == LONG:
        v = o24()
        g.flush()
        tail.append(flow.long(v >> 16, v & 0xFFFF, st))
        result_fall = None
    elif mnem == 'jmp' and mode == ABSIND:
        v = o16()
        g.s(f"t = RD({h(v)});")
        g.s(f"t |= RD({h((v + 1) & 0xFFFF)}) << 8;")
        g.s("r.PC = (uint16_t)t;")
        tail.append(flow.dispatch(st))
        result_fall = None
    elif mnem == 'jml' and mode == ABSINDL:
        v = o16()
        g.s(f"t = RD({h(v)});")
        g.s(f"t |= RD({h((v + 1) & 0xFFFF)}) << 8;")
        g.s(f"r.PB = RD({h((v + 2) & 0xFFFF)}); r.PC = (uint16_t)t;")
        tail.append(flow.dispatch_long(st))
        result_fall = None
    elif mnem == 'jmp' and mode == ABSINDX:
        v = o16(); g.IO()
        g.s(f"t = RD((uint32_t)r.PB << 16 | (uint16_t)({h(v)} + r.X));")
        g.s(f"t |= RD((uint32_t)r.PB << 16 | (uint16_t)({h(v + 1)} + r.X)) << 8;")
        g.s("r.PC = (uint16_t)t;")
        tail.append(flow.dispatch(st))
        result_fall = None
    elif mnem == 'jsr' and mode == ABS:
        v = o16(); g.IO()
        ret = (pc + 2) & 0xFFFF
        push(h(ret >> 8)); push(h(ret & 0xFF))
        g.flush()
        tail.append(flow.goto(v, st))
        result_fall = None
    elif mnem == 'jsr' and mode == ABSINDX:
        g.F(ops[0])
        ret = (pc + 2) & 0xFFFF
        pushN(h(ret >> 8)); pushN(h(ret & 0xFF))
        g.F(ops[1]); g.IO()
        v = ops[0] | (ops[1] << 8)
        g.s(f"t = RD((uint32_t)r.PB << 16 | (uint16_t)({h(v)} + r.X));")
        g.s(f"t |= RD((uint32_t)r.PB << 16 | (uint16_t)({h(v + 1)} + r.X)) << 8;")
        g.s("r.PC = (uint16_t)t;")
        fixS()
        tail.append(flow.dispatch(st))
        result_fall = None
    elif mnem == 'jsl':
        g.F(ops[0]); g.F(ops[1])
        pushN("r.PB"); g.IO()
        g.F(ops[2])
        ret = (pc + 3) & 0xFFFF
        pushN(h(ret >> 8)); pushN(h(ret & 0xFF))
        g.s(f"r.PB = {h(ops[2])};")
        fixS()
        g.flush()
        tail.append(flow.long(ops[2], ops[0] | (ops[1] << 8), st))
        result_fall = None
    elif mnem == 'rts':
        g.IO(2)
        g.s(f"t = {pull_expr()};")
        g.s(f"t |= {pull_expr()} << 8;")
        g.IO()
        g.s("r.PC = (uint16_t)(t + 1);")
        tail.append(flow.dispatch(st))
        result_fall = None
    elif mnem == 'rtl':
        g.IO(2)
        g.s("t = s2c::pullN(r, bus);")
        g.s("t |= s2c::pullN(r, bus) << 8;")
        g.s("r.PB = s2c::pullN(r, bus); r.PC = (uint16_t)(t + 1);")
        fixS()
        tail.append(flow.dispatch_long(st))
        result_fall = None
    elif mnem == 'rti':
        g.IO(2)
        g.s(f"r.P = {pull_expr()}; s2c::flagsChanged(r);")
        g.s(f"t = {pull_expr()};")
        g.s(f"t |= {pull_expr()} << 8; r.PC = (uint16_t)t;")
        if not E:
            g.s(f"r.PB = {pull_expr()};")
        g.s("IRQCHK();")
        tail.append(flow.leave())
        result_fall = None
    elif mnem in BR:
        rel = ops[0]
        g.F(rel)
        t = (nxt + (rel - 256 if rel & 0x80 else rel)) & 0xFFFF
        extra = 1 + (1 if E and ((t ^ nxt) & 0xFF00) else 0)
        if mnem == 'bra':
            g.IO(extra)
            g.flush()
            tail.append(flow.goto(t, st))
            result_fall = None
        else:
            g.flush()
            g.lines.append(f"if ({BR[mnem]}) {{ {'IO();' if extra == 1 else 'IOS(2);'} {flow.goto(t, st)} }}")
    elif mnem == 'brl':
        d = o16(); g.IO()
        t = (nxt + d) & 0xFFFF
        g.flush()
        tail.append(flow.goto(t, st))
        result_fall = None
    elif mnem in ('mvn', 'mvp'):
        dst, src = ops[0], ops[1]
        g.F(dst); g.F(src)
        dirn = '+ 1' if mnem == 'mvn' else '- 1'
        g.s(f"r.DB = {h(dst)};")
        g.s(f"v = RD({h(src << 16)} | r.X);")
        g.s(f"WR({h(dst << 16)} | r.Y, v);")
        g.IO()
        g.s(f"r.X = {idx('r.X ' + dirn)}; r.Y = {idx('r.Y ' + dirn)};")
        g.IO()
        g.flush()
        g.lines.append(f"if (r.A-- != 0) {flow.goto(pc, st)}")
    elif mnem in ('brk', 'cop'):
        g.F(ops[0])
        if not E:
            push("r.PB")
        ret = (pc + 2) & 0xFFFF
        push(h(ret >> 8)); push(h(ret & 0xFF))
        push("r.P | 0x10" if E else "r.P")
        g.s("r.P = (r.P | s2c::FI) & ~s2c::FD; r.PB = 0;")
        vec = (0xFFFE if E else 0xFFE6) if mnem == 'brk' else (0xFFF4 if E else 0xFFE4)
        g.s(f"t = RD({h(vec)});")
        g.s(f"t |= RD({h(vec + 1)}) << 8; r.PC = (uint16_t)t;")
        tail.append(flow.leave())
        result_fall = None
    elif mnem == 'nop':
        g.IO()
    elif mnem == 'wdm':
        g.IO()                    # the second byte is skipped, not read
    elif mnem in ('wai', 'stp'):
        g.IO(3)
        g.s(f"e.{'setWait' if mnem == 'wai' else 'setStop'}(); r.PC = {h(nxt)};")
        tail.append(flow.leave())
        result_fall = None
    else:
        raise ValueError(f"unhandled opcode {op:02X} {mnem}")
    g.flush()
    return g.lines + tail, result_fall


def state_after_rep_sep(st, mnem, v):
    if st == E_STATE:
        return E_STATE            # emulation mode keeps M and X set
    m, x = (st >> 1) & 1, st & 1
    if mnem == 'rep':
        if v & 0x20: m = 0
        if v & 0x10: x = 0
    else:
        if v & 0x20: m = 1
        if v & 0x10: x = 1
    return (m << 1) | x


def disasm(ins):
    """One line of assembly, for the comment over each instruction"""
    mnem, mode = OPS[ins.op]
    o = ins.operands
    st = ins.state
    pc = ins.addr & 0xFFFF
    n = length(ins.op, st)
    if mode in (IMP,):
        return mnem
    if mode == ACC:
        return f"{mnem} a"
    if mode in (IMM_M, IMM_X):
        return f"{mnem} #${o[0]:02X}" if n == 2 else f"{mnem} #${o[0] | o[1] << 8:04X}"
    if mode in (IMM8,):
        return f"{mnem} #${o[0]:02X}"
    if mode == WDM:
        return f"wdm ${o[0]:02X}"
    w = (o[0] | (o[1] << 8)) if len(o) >= 2 else 0
    l = (w | (o[2] << 16)) if len(o) >= 3 else 0
    fmt = {DP: f"${o[0]:02X}" if o else "", DPX: f"${o[0]:02X},x" if o else "", DPY: f"${o[0]:02X},y" if o else "",
           IND: f"(${o[0]:02X})" if o else "", INDX: f"(${o[0]:02X},x)" if o else "",
           INDY: f"(${o[0]:02X}),y" if o else "", INDL: f"[${o[0]:02X}]" if o else "",
           INDLY: f"[${o[0]:02X}],y" if o else "", ABS: f"${w:04X}", ABSX: f"${w:04X},x", ABSY: f"${w:04X},y",
           LONG: f"${l:06X}", LONGX: f"${l:06X},x", SR: f"${o[0]:02X},s" if o else "",
           SRIY: f"(${o[0]:02X},s),y" if o else "", ABSIND: f"(${w:04X})", ABSINDX: f"(${w:04X},x)",
           ABSINDL: f"[${w:04X}]", PEA: f"${w:04X}", PEI: f"(${o[0]:02X})" if o else "",
           BLK: f"${o[1]:02X},${o[0]:02X}" if len(o) >= 2 else "",
           PER: f"${(w + pc + 3) & 0xFFFF:04X}"}
    if mode == REL:
        rel = o[0] - 256 if o[0] & 0x80 else o[0]
        return f"{mnem} ${(pc + 2 + rel) & 0xFFFF:04X}"
    if mode == RELL:
        return f"{mnem} ${(pc + 3 + w) & 0xFFFF:04X}"
    return f"{mnem} {fmt[mode]}"
