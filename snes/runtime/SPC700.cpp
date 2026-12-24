#include "SPC700.hpp"

void SPC700::reset()
{
    r = Regs{};
    r.S = 0xEF;       // what the IPL ROM sets first anyway
    r.P = 0x02;
    stop = false;
    r.PC = rd(0xFFFE);
    r.PC |= rd(0xFFFF) << 8;
}

// ---------------------------------------------------------------- ALU

uint8_t SPC700::opCMP(uint8_t a, uint8_t b)
{
    int d = a - b;
    setFlag(FC, d >= 0);
    nz((uint8_t)d);
    return a;
}

uint8_t SPC700::opADC(uint8_t a, uint8_t b)
{
    int sum = a + b + (r.P & FC);
    uint8_t res = (uint8_t)sum;
    setFlag(FC, sum > 0xFF);
    setFlag(FH, (a ^ b ^ sum) & 0x10);
    setFlag(FV, ~(a ^ b) & (a ^ res) & 0x80);
    nz(res);
    return res;
}

uint8_t SPC700::opASL(uint8_t v) { setFlag(FC, v & 0x80); v <<= 1; nz(v); return v; }
uint8_t SPC700::opLSR(uint8_t v) { setFlag(FC, v & 1); v >>= 1; nz(v); return v; }
uint8_t SPC700::opROL(uint8_t v)
{
    uint8_t c = r.P & FC;
    setFlag(FC, v & 0x80);
    v = (v << 1) | c;
    nz(v);
    return v;
}
uint8_t SPC700::opROR(uint8_t v)
{
    uint8_t c = (r.P & FC) << 7;
    setFlag(FC, v & 1);
    v = (v >> 1) | c;
    nz(v);
    return v;
}

// ---------------------------------------------------------------- shapes

// The address cycles of the four memory columns ($x4-$x7) of the ALU and
// MOV rows; the caller does the access itself. Even rows: dp, !abs, (X),
// [dp+X]. Odd rows: dp+X, !abs+X, !abs+Y, [dp]+Y.
uint16_t SPC700::eaFamily(int col, bool odd, bool write)
{
    if (!odd) {
        switch (col) {
        case 4: return dp(fetch());
        case 5: return fetch16();
        case 6: rd(r.PC); return dp(r.X);
        default: {
            uint8_t i = fetch();
            io();
            uint16_t a = ld(i + r.X);
            a |= ld(i + r.X + 1) << 8;
            return a;
        }
        }
    }
    switch (col) {
    case 4: { uint8_t a = fetch(); io(); return dp(a + r.X); }
    case 5: { uint16_t a = fetch16(); io(); return a + r.X; }
    case 6: { uint16_t a = fetch16(); io(); return a + r.Y; }
    default: {
        // [dp]+Y: a read idles before the pointer, a write after it
        uint8_t i = fetch();
        if (!write) io();
        uint16_t a = ld(i);
        a |= ld(i + 1) << 8;
        if (write) io();
        return a + r.Y;
    }
    }
}

void SPC700::aluFamily(int row, int col)
{
    static const Op2 ops[6] = { &SPC700::opOR, &SPC700::opAND, &SPC700::opEOR,
                                &SPC700::opCMP, &SPC700::opADC, &SPC700::opSBC };
    Op2 op = ops[row >> 1];
    bool cmp = (row >> 1) == 3;
    bool odd = row & 1;
    if (col <= 7) {
        uint8_t v = rd(eaFamily(col, odd));
        r.A = (this->*op)(r.A, v);
        return;
    }
    if (col == 8) {
        if (!odd) { r.A = (this->*op)(r.A, fetch()); return; }
        uint8_t imm = fetch();                  // dp,#imm
        uint8_t a = fetch();
        uint8_t v = (this->*op)(ld(a), imm);
        if (cmp) io(); else st(a, v);
        return;
    }
    if (!odd) {                                 // dp,dp
        uint8_t s = fetch();
        uint8_t rhs = ld(s);
        uint8_t d = fetch();
        uint8_t v = (this->*op)(ld(d), rhs);
        if (cmp) io(); else st(d, v);
        return;
    }
    rd(r.PC);                                   // (X),(Y)
    uint8_t rhs = ld(r.Y);
    uint8_t v = (this->*op)(ld(r.X), rhs);
    if (cmp) io(); else st(r.X, v);
}

void SPC700::branch(bool take)
{
    int8_t d = (int8_t)fetch();
    if (!take) return;
    io();
    io();
    r.PC += d;
}

void SPC700::bitBranch(int bit, bool set)
{
    uint8_t a = fetch();
    uint8_t v = ld(a);
    io();
    int8_t d = (int8_t)fetch();
    if (((v >> bit) & 1) != (set ? 1 : 0)) return;
    io();
    io();
    r.PC += d;
}

// mem.bit: 13-bit address, bit number in the top 3 bits
void SPC700::bitOp(int mode)
{
    uint16_t a = fetch16();
    int bit = a >> 13;
    a &= 0x1FFF;
    uint8_t v = rd(a);
    bool b = (v >> bit) & 1;
    bool c = r.P & FC;
    switch (mode) {
    case 0: io(); setFlag(FC, c | b); break;          // OR1 C,m.b
    case 1: io(); setFlag(FC, c | !b); break;         // OR1 C,/m.b
    case 2: setFlag(FC, c & b); break;                // AND1 C,m.b
    case 3: setFlag(FC, c & !b); break;               // AND1 C,/m.b
    case 4: io(); setFlag(FC, c ^ b); break;          // EOR1 C,m.b
    case 5: setFlag(FC, b); break;                    // MOV1 C,m.b
    case 6: io(); wr(a, (v & ~(1 << bit)) | (c << bit)); break;   // MOV1 m.b,C
    default: wr(a, v ^ (1 << bit)); break;            // NOT1 m.b
    }
}

void SPC700::tcall(int n)
{
    rd(r.PC);
    io();
    push(r.PC >> 8);
    push(r.PC & 0xFF);
    io();
    uint16_t v = 0xFFDE - (n << 1);
    uint16_t pc = rd(v);
    pc |= rd(v + 1) << 8;
    r.PC = pc;
}

// ---------------------------------------------------------------- step

void SPC700::step()
{
    if (stop) {           // SLEEP/STOP: the chip keeps cycling on the same PC
        rd(r.PC);
        io();
        return;
    }

    uint8_t op = fetch();
    int hi = op >> 4, lo = op & 15;

    // Columns 1-3 of every row: TCALL n, SET1/CLR1 dp.b, BBS/BBC dp.b
    if (lo == 1) { tcall(hi); return; }
    if (lo == 2) {
        uint8_t a = fetch();
        uint8_t v = ld(a);
        int bit = hi >> 1;
        v = (hi & 1) ? (v & ~(1 << bit)) : (v | (1 << bit));
        st(a, v);
        return;
    }
    if (lo == 3) { bitBranch(hi >> 1, !(hi & 1)); return; }
    // Columns 4-9 of rows $0-$B: OR, AND, EOR, CMP, ADC, SBC
    if (hi <= 0xB && lo >= 4 && lo <= 9) { aluFamily(hi, lo); return; }

    switch (op) {
    // ---- x0: NOP, branches, flag ops
    case 0x00: rd(r.PC); return;
    case 0x10: branch(!(r.P & FN)); return;
    case 0x30: branch(r.P & FN); return;
    case 0x50: branch(!(r.P & FV)); return;
    case 0x70: branch(r.P & FV); return;
    case 0x90: branch(!(r.P & FC)); return;
    case 0xB0: branch(r.P & FC); return;
    case 0xD0: branch(!(r.P & FZ)); return;
    case 0xF0: branch(r.P & FZ); return;
    case 0x2F: branch(true); return;                    // BRA
    case 0x20: rd(r.PC); r.P &= ~FP; return;            // CLRP
    case 0x40: rd(r.PC); r.P |= FP; return;             // SETP
    case 0x60: rd(r.PC); r.P &= ~FC; return;            // CLRC
    case 0x80: rd(r.PC); r.P |= FC; return;             // SETC
    case 0xA0: rd(r.PC); io(); r.P |= FI; return;       // EI
    case 0xC0: rd(r.PC); io(); r.P &= ~FI; return;      // DI
    case 0xE0: rd(r.PC); r.P &= ~(FV | FH); return;     // CLRV
    case 0xED: rd(r.PC); io(); r.P ^= FC; return;       // NOTC

    // ---- mem.bit
    case 0x0A: bitOp(0); return;
    case 0x2A: bitOp(1); return;
    case 0x4A: bitOp(2); return;
    case 0x6A: bitOp(3); return;
    case 0x8A: bitOp(4); return;
    case 0xAA: bitOp(5); return;
    case 0xCA: bitOp(6); return;
    case 0xEA: bitOp(7); return;

    // ---- shifts, INC, DEC on memory and registers
    case 0x0B: case 0x2B: case 0x4B: case 0x6B: case 0x8B: case 0xAB:
    case 0x1B: case 0x3B: case 0x5B: case 0x7B: case 0x9B: case 0xBB:
    case 0x0C: case 0x2C: case 0x4C: case 0x6C: case 0x8C: case 0xAC: {
        static const Op1 ops[6] = { &SPC700::opASL, &SPC700::opROL, &SPC700::opLSR,
                                    &SPC700::opROR, &SPC700::opDEC, &SPC700::opINC };
        Op1 f = ops[hi >> 1];
        uint16_t a;
        if (lo == 0xC) a = fetch16();
        else if (hi & 1) { uint8_t d = fetch(); io(); a = dp(d + r.X); }
        else a = dp(fetch());
        uint8_t v = rd(a);
        wr(a, (this->*f)(v));
        return;
    }
    case 0x1C: rd(r.PC); r.A = opASL(r.A); return;
    case 0x3C: rd(r.PC); r.A = opROL(r.A); return;
    case 0x5C: rd(r.PC); r.A = opLSR(r.A); return;
    case 0x7C: rd(r.PC); r.A = opROR(r.A); return;
    case 0x9C: rd(r.PC); r.A = opDEC(r.A); return;
    case 0xBC: rd(r.PC); r.A = opINC(r.A); return;
    case 0x1D: rd(r.PC); r.X = opDEC(r.X); return;
    case 0x3D: rd(r.PC); r.X = opINC(r.X); return;
    case 0xDC: rd(r.PC); r.Y = opDEC(r.Y); return;
    case 0xFC: rd(r.PC); r.Y = opINC(r.Y); return;

    // ---- TSET1/TCLR1 !abs
    case 0x0E: case 0x4E: {
        uint16_t a = fetch16();
        uint8_t v = rd(a);
        nz((uint8_t)(r.A - v));
        rd(a);
        wr(a, op == 0x0E ? (v | r.A) : (v & ~r.A));
        return;
    }

    // ---- stack
    case 0x0D: rd(r.PC); push(r.P); io(); return;
    case 0x2D: rd(r.PC); push(r.A); io(); return;
    case 0x4D: rd(r.PC); push(r.X); io(); return;
    case 0x6D: rd(r.PC); push(r.Y); io(); return;
    case 0x8E: rd(r.PC); io(); r.P = pull(); return;
    case 0xAE: rd(r.PC); io(); r.A = pull(); return;
    case 0xCE: rd(r.PC); io(); r.X = pull(); return;
    case 0xEE: rd(r.PC); io(); r.Y = pull(); return;

    // ---- jumps, calls, returns
    case 0x0F: {                                       // BRK
        rd(r.PC);
        push(r.PC >> 8);
        push(r.PC & 0xFF);
        push(r.P);
        io();
        uint16_t pc = rd(0xFFDE);
        pc |= rd(0xFFDF) << 8;
        r.PC = pc;
        r.P = (r.P | FB) & ~FI;
        return;
    }
    case 0x1F: {                                       // JMP [!abs+X]
        uint16_t a = fetch16();
        io();
        uint16_t pc = rd(a + r.X);
        pc |= rd(a + r.X + 1) << 8;
        r.PC = pc;
        return;
    }
    case 0x5F: r.PC = fetch16(); return;               // JMP !abs
    case 0x3F: {                                       // CALL !abs
        uint16_t a = fetch16();
        io();
        push(r.PC >> 8);
        push(r.PC & 0xFF);
        io();
        io();
        r.PC = a;
        return;
    }
    case 0x4F: {                                       // PCALL up
        uint8_t a = fetch();
        io();
        push(r.PC >> 8);
        push(r.PC & 0xFF);
        io();
        r.PC = 0xFF00 | a;
        return;
    }
    case 0x6F: {                                       // RET
        rd(r.PC);
        io();
        uint16_t pc = pull();
        pc |= pull() << 8;
        r.PC = pc;
        return;
    }
    case 0x7F: {                                       // RETI
        rd(r.PC);
        io();
        r.P = pull();
        uint16_t pc = pull();
        pc |= pull() << 8;
        r.PC = pc;
        return;
    }

    // ---- compare and decrement branches
    case 0x2E: {                                       // CBNE dp,rel
        uint8_t a = fetch();
        uint8_t v = ld(a);
        io();
        int8_t d = (int8_t)fetch();
        if (r.A == v) return;
        io(); io();
        r.PC += d;
        return;
    }
    case 0xDE: {                                       // CBNE dp+X,rel
        uint8_t a = fetch();
        io();
        uint8_t v = ld(a + r.X);
        io();
        int8_t d = (int8_t)fetch();
        if (r.A == v) return;
        io(); io();
        r.PC += d;
        return;
    }
    case 0x6E: {                                       // DBNZ dp,rel
        uint8_t a = fetch();
        uint8_t v = ld(a) - 1;
        st(a, v);
        int8_t d = (int8_t)fetch();
        if (v == 0) return;
        io(); io();
        r.PC += d;
        return;
    }
    case 0xFE: {                                       // DBNZ Y,rel
        rd(r.PC);
        io();
        int8_t d = (int8_t)fetch();
        if (--r.Y == 0) return;
        io(); io();
        r.PC += d;
        return;
    }

    // ---- compares on X and Y
    case 0xC8: opCMP(r.X, fetch()); return;
    case 0xAD: opCMP(r.Y, fetch()); return;
    case 0x3E: opCMP(r.X, ld(fetch())); return;
    case 0x7E: opCMP(r.Y, ld(fetch())); return;
    case 0x1E: opCMP(r.X, rd(fetch16())); return;
    case 0x5E: opCMP(r.Y, rd(fetch16())); return;

    // ---- 16-bit
    case 0x1A: case 0x3A: {                            // DECW / INCW dp
        uint8_t a = fetch();
        uint16_t v = ld(a) + (op == 0x3A ? 1 : -1);
        st(a, v & 0xFF);
        v += ld(a + 1) << 8;
        st(a + 1, v >> 8);
        r.P = (r.P & ~(FN | FZ)) | ((v >> 8) & 0x80) | (v ? 0 : FZ);
        return;
    }
    case 0x5A: {                                       // CMPW YA,dp
        uint8_t a = fetch();
        uint16_t v = ld(a);
        v |= ld(a + 1) << 8;
        int d = ya() - v;
        setFlag(FC, d >= 0);
        r.P = (r.P & ~(FN | FZ)) | ((d >> 8) & 0x80) | ((d & 0xFFFF) ? 0 : FZ);
        return;
    }
    case 0x7A: case 0x9A: {                            // ADDW / SUBW YA,dp
        uint8_t a = fetch();
        uint16_t v = ld(a);
        io();
        v |= ld(a + 1) << 8;
        uint16_t x = ya();
        uint8_t lo8, hi8;
        if (op == 0x7A) {
            r.P &= ~FC;
            lo8 = opADC(x & 0xFF, v & 0xFF);
            hi8 = opADC(x >> 8, v >> 8);
        } else {
            r.P |= FC;
            lo8 = opSBC(x & 0xFF, v & 0xFF);
            hi8 = opSBC(x >> 8, v >> 8);
        }
        setYA(lo8 | (hi8 << 8));
        setFlag(FZ, ya() == 0);
        return;
    }
    case 0xBA: {                                       // MOVW YA,dp
        uint8_t a = fetch();
        uint16_t v = ld(a);
        io();
        v |= ld(a + 1) << 8;
        setYA(v);
        r.P = (r.P & ~(FN | FZ)) | ((v >> 8) & 0x80) | (v ? 0 : FZ);
        return;
    }
    case 0xDA: {                                       // MOVW dp,YA
        uint8_t a = fetch();
        ld(a);
        st(a, r.A);
        st(a + 1, r.Y);
        return;
    }

    // ---- MUL, DIV, decimal, XCN
    case 0xCF: {                                       // MUL YA
        rd(r.PC);
        for (int i = 0; i < 7; i++) io();
        uint16_t v = r.Y * r.A;
        setYA(v);
        nz(r.Y);
        return;
    }
    case 0x9E: {                                       // DIV YA,X
        rd(r.PC);
        for (int i = 0; i < 10; i++) io();
        uint16_t v = ya();
        setFlag(FH, (r.Y & 15) >= (r.X & 15));
        setFlag(FV, r.Y >= r.X);
        if (r.Y < (r.X << 1)) {
            r.A = v / r.X;              // the quotient fits in 9 bits (V and A)
            r.Y = v % r.X;
        } else {                        // the chip's divider gives this instead
            r.A = 255 - (v - (r.X << 9)) / (256 - r.X);
            r.Y = r.X + (v - (r.X << 9)) % (256 - r.X);
        }
        nz(r.A);
        return;
    }
    case 0xDF: {                                       // DAA
        rd(r.PC);
        io();
        if ((r.P & FC) || r.A > 0x99) { r.A += 0x60; r.P |= FC; }
        if ((r.P & FH) || (r.A & 15) > 9) r.A += 0x06;
        nz(r.A);
        return;
    }
    case 0xBE: {                                       // DAS
        rd(r.PC);
        io();
        if (!(r.P & FC) || r.A > 0x99) { r.A -= 0x60; r.P &= ~FC; }
        if (!(r.P & FH) || (r.A & 15) > 9) r.A -= 0x06;
        nz(r.A);
        return;
    }
    case 0x9F: rd(r.PC); io(); io(); io(); r.A = (r.A >> 4) | (r.A << 4); nz(r.A); return;

    // ---- MOV: A from memory, memory from A
    case 0xE4: case 0xE5: case 0xE6: case 0xE7:
    case 0xF4: case 0xF5: case 0xF6: case 0xF7:
        r.A = rd(eaFamily(lo, hi & 1)); nz(r.A); return;
    case 0xE8: r.A = fetch(); nz(r.A); return;
    case 0xC4: case 0xC5: case 0xC6: case 0xC7:
    case 0xD4: case 0xD5: case 0xD6: case 0xD7: {
        uint16_t a = eaFamily(lo, hi & 1, true);
        rd(a);
        wr(a, r.A);
        return;
    }
    case 0xBF: {                                       // MOV A,(X)+
        rd(r.PC);
        r.A = ld(r.X++);
        io();
        nz(r.A);
        return;
    }
    case 0xAF: rd(r.PC); io(); st(r.X++, r.A); return; // MOV (X)+,A

    // ---- MOV: X and Y with memory
    case 0xCD: r.X = fetch(); nz(r.X); return;
    case 0x8D: r.Y = fetch(); nz(r.Y); return;
    case 0xF8: r.X = ld(fetch()); nz(r.X); return;
    case 0xEB: r.Y = ld(fetch()); nz(r.Y); return;
    case 0xF9: { uint8_t a = fetch(); io(); r.X = ld(a + r.Y); nz(r.X); return; }
    case 0xFB: { uint8_t a = fetch(); io(); r.Y = ld(a + r.X); nz(r.Y); return; }
    case 0xE9: r.X = rd(fetch16()); nz(r.X); return;
    case 0xEC: r.Y = rd(fetch16()); nz(r.Y); return;
    case 0xD8: { uint8_t a = fetch(); ld(a); st(a, r.X); return; }
    case 0xCB: { uint8_t a = fetch(); ld(a); st(a, r.Y); return; }
    case 0xD9: { uint8_t a = fetch(); io(); ld(a + r.Y); st(a + r.Y, r.X); return; }
    case 0xDB: { uint8_t a = fetch(); io(); ld(a + r.X); st(a + r.X, r.Y); return; }
    case 0xC9: { uint16_t a = fetch16(); rd(a); wr(a, r.X); return; }
    case 0xCC: { uint16_t a = fetch16(); rd(a); wr(a, r.Y); return; }

    // ---- MOV: memory to memory
    case 0x8F: { uint8_t imm = fetch(); uint8_t a = fetch(); ld(a); st(a, imm); return; }
    case 0xFA: { uint8_t s = fetch(); uint8_t v = ld(s); uint8_t d = fetch(); st(d, v); return; }

    // ---- MOV: registers
    case 0x5D: rd(r.PC); r.X = r.A; nz(r.X); return;
    case 0x7D: rd(r.PC); r.A = r.X; nz(r.A); return;
    case 0xDD: rd(r.PC); r.A = r.Y; nz(r.A); return;
    case 0xFD: rd(r.PC); r.Y = r.A; nz(r.Y); return;
    case 0x9D: rd(r.PC); r.X = r.S; nz(r.X); return;
    case 0xBD: rd(r.PC); r.S = r.X; return;

    // ---- SLEEP, STOP: halt until reset
    case 0xEF: case 0xFF:
        stop = true;
        rd(r.PC);
        io();
        return;
    }
}
