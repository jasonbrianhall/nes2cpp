#include "CPU65816.hpp"
#ifndef CPU65816_TEST_BUS
#include "Bus.hpp"
#include "SA1.hpp"
#endif

// Addressing modes for ea<MODE>()
enum {
    AM_DP, AM_DPX, AM_DPY, AM_IND, AM_INDX, AM_INDY, AM_INDL, AM_INDLY,
    AM_ABS, AM_ABSX, AM_ABSY, AM_LONG, AM_LONGX, AM_SR, AM_SRIY
};

// Modes whose 16-bit operand wraps inside bank 0 rather than carrying
// into the next bank
static constexpr bool bank0Mode(int m) { return m == AM_DP || m == AM_DPX || m == AM_DPY || m == AM_SR; }

template <class BUS> void CPU65816T<BUS>::reset()
{
    r = Regs{};
    r.E = true;
    r.P = FI | FM | FX;
    r.S = 0x01FF;
    r.D = 0; r.DB = 0; r.PB = 0;
    stp = wai = false;
    r.PC = bus.read(0xFFFC) | (bus.read(0xFFFD) << 8);
}

// After anything that can change E, M or X
template <class BUS> void CPU65816T<BUS>::flagsChanged()
{
    if (r.E) { r.P |= FM | FX; r.S = 0x0100 | (r.S & 0xFF); }
    if (x8()) { r.X &= 0xFF; r.Y &= 0xFF; }
}

template <class BUS> void CPU65816T<BUS>::push(uint8_t v)
{
    wr(r.S, v);
    r.S = r.E ? (uint16_t)((r.S & 0xFF00) | ((r.S - 1) & 0xFF)) : (uint16_t)(r.S - 1);
}

template <class BUS> uint8_t CPU65816T<BUS>::pull()
{
    r.S = r.E ? (uint16_t)((r.S & 0xFF00) | ((r.S + 1) & 0xFF)) : (uint16_t)(r.S + 1);
    return rd(r.S);
}

// Direct page address: in emulation mode with DL = 0 the page wraps like
// the 6502's zero page
template <class BUS> uint32_t CPU65816T<BUS>::dpAddr(uint32_t off) const
{
    if (r.E && !(r.D & 0xFF)) return (r.D & 0xFF00) | (off & 0xFF);
    return (r.D + off) & 0xFFFF;
}

template <class BUS> void CPU65816T<BUS>::setNZ(uint16_t v, bool w8)
{
    r.P &= ~(FN | FZ);
    if (w8) { if (!(v & 0xFF)) r.P |= FZ; if (v & 0x80) r.P |= FN; }
    else    { if (!v) r.P |= FZ; if (v & 0x8000) r.P |= FN; }
}

template <class BUS> void CPU65816T<BUS>::setA(uint16_t v)
{
    r.A = m8() ? (uint16_t)((r.A & 0xFF00) | (v & 0xFF)) : v;
}

template <class BUS> template <int MODE> uint32_t CPU65816T<BUS>::ea(bool write)
{
    uint32_t o, p;
    switch (MODE) {
    case AM_DP:
        o = fetch(); if (r.D & 0xFF) io();
        return dpAddr(o);
    case AM_DPX:
        o = fetch(); if (r.D & 0xFF) io(); io();
        return dpAddr(o + r.X);
    case AM_DPY:
        o = fetch(); if (r.D & 0xFF) io(); io();
        return dpAddr(o + r.Y);
    case AM_IND:
        o = fetch(); if (r.D & 0xFF) io();
        p = rd(dpAddr(o)); p |= rd(dpAddr(o + 1)) << 8;
        return (((uint32_t)r.DB << 16) | p);
    case AM_INDX:
        o = fetch(); if (r.D & 0xFF) io(); io();
        p = rd(dpAddr(o + r.X)); p |= rd(dpAddr(o + r.X + 1)) << 8;
        return (((uint32_t)r.DB << 16) | p);
    case AM_INDY:
        o = fetch(); if (r.D & 0xFF) io();
        p = rd(dpAddr(o)); p |= rd(dpAddr(o + 1)) << 8;
        if (write || !x8() || ((p ^ (p + r.Y)) & 0xFF00)) io();
        return ((((uint32_t)r.DB << 16) | p) + r.Y) & 0xFFFFFF;
    case AM_INDL:
    case AM_INDLY:
        o = fetch(); if (r.D & 0xFF) io();
        p = rd((r.D + o) & 0xFFFF);
        p |= rd((r.D + o + 1) & 0xFFFF) << 8;
        p |= rd((r.D + o + 2) & 0xFFFF) << 16;
        return MODE == AM_INDLY ? ((p + r.Y) & 0xFFFFFF) : p;
    case AM_ABS:
        return ((uint32_t)r.DB << 16) | fetch16();
    case AM_ABSX:
    case AM_ABSY: {
        uint16_t i = MODE == AM_ABSX ? r.X : r.Y;
        p = fetch16();
        if (write || !x8() || ((p ^ (p + i)) & 0xFF00)) io();
        return ((((uint32_t)r.DB << 16) | p) + i) & 0xFFFFFF;
    }
    case AM_LONG:
    case AM_LONGX:
        p = fetch16(); p |= (uint32_t)fetch() << 16;
        return MODE == AM_LONGX ? ((p + r.X) & 0xFFFFFF) : p;
    case AM_SR:
        o = fetch(); io();
        return (r.S + o) & 0xFFFF;
    case AM_SRIY:
        o = fetch(); io();
        p = rd((r.S + o) & 0xFFFF); p |= rd((r.S + o + 1) & 0xFFFF) << 8;
        io();
        return ((((uint32_t)r.DB << 16) | p) + r.Y) & 0xFFFFFF;
    }
    return 0;
}

template <class BUS> template <int MODE> uint16_t CPU65816T<BUS>::ld(bool w8)
{
    uint32_t a = ea<MODE>(false);
    uint16_t v = rd(a);
    if (!w8) v |= rd(second(a, bank0Mode(MODE))) << 8;
    return v;
}

template <class BUS> template <int MODE> void CPU65816T<BUS>::st(uint16_t v, bool w8)
{
    uint32_t a = ea<MODE>(true);
    wr(a, v & 0xFF);
    if (!w8) wr(second(a, bank0Mode(MODE)), v >> 8);
}

template <class BUS> template <int MODE> void CPU65816T<BUS>::rmw(uint16_t (CPU65816T::*op)(uint16_t, bool))
{
    bool w8 = m8();
    uint32_t a = ea<MODE>(true);
    uint32_t a2 = second(a, bank0Mode(MODE));
    uint16_t v = rd(a);
    if (!w8) v |= rd(a2) << 8;
    io();
    v = (this->*op)(v, w8);
    if (!w8) wr(a2, v >> 8);
    wr(a, v & 0xFF);
}

// ---- ALU ----

template <class BUS> void CPU65816T<BUS>::opORA(uint16_t v) { setA(r.A | v); setNZ(r.A, m8()); }
template <class BUS> void CPU65816T<BUS>::opAND(uint16_t v) { setA(r.A & v); setNZ(r.A, m8()); }
template <class BUS> void CPU65816T<BUS>::opEOR(uint16_t v) { setA(r.A ^ v); setNZ(r.A, m8()); }

template <class BUS> void CPU65816T<BUS>::opADC(uint16_t v)
{
    int c = r.P & FC, res;
    if (m8()) {
        int a = r.A & 0xFF; v &= 0xFF;
        if (!(r.P & FD)) res = a + v + c;
        else {
            res = (a & 0x0F) + (v & 0x0F) + c;
            if (res > 0x09) res += 0x06;
            c = res > 0x0F;
            res = (a & 0xF0) + (v & 0xF0) + (c << 4) + (res & 0x0F);
        }
        r.P = (~(a ^ v) & (a ^ res) & 0x80) ? (r.P | FV) : (r.P & ~FV);
        if ((r.P & FD) && res > 0x9F) res += 0x60;
        r.P = res > 0xFF ? (r.P | FC) : (r.P & ~FC);
        setA(res); setNZ(res, true);
    } else {
        int a = r.A;
        if (!(r.P & FD)) res = a + v + c;
        else {
            res = (a & 0x000F) + (v & 0x000F) + c;
            if (res > 0x0009) res += 0x0006;
            c = res > 0x000F;
            res = (a & 0x00F0) + (v & 0x00F0) + (c << 4) + (res & 0x000F);
            if (res > 0x009F) res += 0x0060;
            c = res > 0x00FF;
            res = (a & 0x0F00) + (v & 0x0F00) + (c << 8) + (res & 0x00FF);
            if (res > 0x09FF) res += 0x0600;
            c = res > 0x0FFF;
            res = (a & 0xF000) + (v & 0xF000) + (c << 12) + (res & 0x0FFF);
        }
        r.P = (~(a ^ v) & (a ^ res) & 0x8000) ? (r.P | FV) : (r.P & ~FV);
        if ((r.P & FD) && res > 0x9FFF) res += 0x6000;
        r.P = res > 0xFFFF ? (r.P | FC) : (r.P & ~FC);
        r.A = res; setNZ(r.A, false);
    }
}

template <class BUS> void CPU65816T<BUS>::opSBC(uint16_t v)
{
    int c = r.P & FC, res;
    if (m8()) {
        int a = r.A & 0xFF; v = ~v & 0xFF;
        if (!(r.P & FD)) res = a + v + c;
        else {
            res = (a & 0x0F) + (v & 0x0F) + c;
            if (res <= 0x0F) res -= 0x06;
            c = res > 0x0F;
            res = (a & 0xF0) + (v & 0xF0) + (c << 4) + (res & 0x0F);
        }
        r.P = (~(a ^ v) & (a ^ res) & 0x80) ? (r.P | FV) : (r.P & ~FV);
        if ((r.P & FD) && res <= 0xFF) res -= 0x60;
        r.P = res > 0xFF ? (r.P | FC) : (r.P & ~FC);
        setA(res); setNZ(res, true);
    } else {
        int a = r.A; v = ~v;
        if (!(r.P & FD)) res = a + v + c;
        else {
            res = (a & 0x000F) + (v & 0x000F) + c;
            if (res <= 0x000F) res -= 0x0006;
            c = res > 0x000F;
            res = (a & 0x00F0) + (v & 0x00F0) + (c << 4) + (res & 0x000F);
            if (res <= 0x00FF) res -= 0x0060;
            c = res > 0x00FF;
            res = (a & 0x0F00) + (v & 0x0F00) + (c << 8) + (res & 0x00FF);
            if (res <= 0x0FFF) res -= 0x0600;
            c = res > 0x0FFF;
            res = (a & 0xF000) + (v & 0xF000) + (c << 12) + (res & 0x0FFF);
        }
        r.P = (~(a ^ v) & (a ^ res) & 0x8000) ? (r.P | FV) : (r.P & ~FV);
        if ((r.P & FD) && res <= 0xFFFF) res -= 0x6000;
        r.P = res > 0xFFFF ? (r.P | FC) : (r.P & ~FC);
        r.A = res; setNZ(r.A, false);
    }
}

template <class BUS> void CPU65816T<BUS>::opBIT(uint16_t v, bool imm)
{
    bool w8 = m8();
    uint16_t m = w8 ? 0xFF : 0xFFFF;
    r.P = (r.A & v & m) ? (r.P & ~FZ) : (r.P | FZ);
    if (imm) return;
    uint16_t n = w8 ? 0x80 : 0x8000, o = w8 ? 0x40 : 0x4000;
    r.P = (v & n) ? (r.P | FN) : (r.P & ~FN);
    r.P = (v & o) ? (r.P | FV) : (r.P & ~FV);
}

template <class BUS> void CPU65816T<BUS>::compare(uint16_t reg, uint16_t v, bool w8)
{
    if (w8) { reg &= 0xFF; v &= 0xFF; }
    r.P = (reg >= v) ? (r.P | FC) : (r.P & ~FC);
    setNZ((uint16_t)(reg - v), w8);
}

template <class BUS> uint16_t CPU65816T<BUS>::opASL(uint16_t v, bool w8)
{
    uint16_t top = w8 ? 0x80 : 0x8000;
    r.P = (v & top) ? (r.P | FC) : (r.P & ~FC);
    v <<= 1; if (w8) v &= 0xFF;
    setNZ(v, w8); return v;
}
template <class BUS> uint16_t CPU65816T<BUS>::opLSR(uint16_t v, bool w8)
{
    r.P = (v & 1) ? (r.P | FC) : (r.P & ~FC);
    v >>= 1;
    setNZ(v, w8); return v;
}
template <class BUS> uint16_t CPU65816T<BUS>::opROL(uint16_t v, bool w8)
{
    uint16_t top = w8 ? 0x80 : 0x8000, c = r.P & FC;
    r.P = (v & top) ? (r.P | FC) : (r.P & ~FC);
    v = (v << 1) | c; if (w8) v &= 0xFF;
    setNZ(v, w8); return v;
}
template <class BUS> uint16_t CPU65816T<BUS>::opROR(uint16_t v, bool w8)
{
    uint16_t top = w8 ? 0x80 : 0x8000, c = r.P & FC;
    r.P = (v & 1) ? (r.P | FC) : (r.P & ~FC);
    v = (v >> 1) | (c ? top : 0);
    setNZ(v, w8); return v;
}
template <class BUS> uint16_t CPU65816T<BUS>::opINC(uint16_t v, bool w8) { v++; if (w8) v &= 0xFF; setNZ(v, w8); return v; }
template <class BUS> uint16_t CPU65816T<BUS>::opDEC(uint16_t v, bool w8) { v--; if (w8) v &= 0xFF; setNZ(v, w8); return v; }
template <class BUS> uint16_t CPU65816T<BUS>::opTSB(uint16_t v, bool w8)
{
    uint16_t m = w8 ? 0xFF : 0xFFFF;
    r.P = (r.A & v & m) ? (r.P & ~FZ) : (r.P | FZ);
    return (v | r.A) & m;
}
template <class BUS> uint16_t CPU65816T<BUS>::opTRB(uint16_t v, bool w8)
{
    uint16_t m = w8 ? 0xFF : 0xFFFF;
    r.P = (r.A & v & m) ? (r.P & ~FZ) : (r.P | FZ);
    return (v & ~r.A) & m;
}

// ---- control flow ----

template <class BUS> void CPU65816T<BUS>::branch(bool take)
{
    int8_t rel = (int8_t)fetch();
    if (!take) return;
    uint16_t t = (uint16_t)(r.PC + rel);
    io();
    if (r.E && ((t ^ r.PC) & 0xFF00)) io();
    r.PC = t;
}

// BRK and COP: the signature byte, then the same entry as a hardware interrupt
template <class BUS> void CPU65816T<BUS>::softInterrupt(uint16_t nativeVector, uint16_t emuVector)
{
    fetch();
    if (!r.E) push(r.PB);
    push(r.PC >> 8);
    push(r.PC & 0xFF);
    push(r.E ? (r.P | 0x10) : r.P);     // emulation mode: B set
    r.P = (r.P | FI) & ~FD;
    r.PB = 0;
    uint16_t v = r.E ? emuVector : nativeVector;
    uint16_t pc = rd(v);
    r.PC = pc | (rd(v + 1) << 8);
}

template <class BUS> void CPU65816T<BUS>::interrupt(uint16_t nativeVector, uint16_t emuVector)
{
    rd(((uint32_t)r.PB << 16) | r.PC);  // the opcode fetch that's thrown away
    io();
    if (!r.E) push(r.PB);
    push(r.PC >> 8);
    push(r.PC & 0xFF);
    push(r.E ? (r.P & ~0x10) : r.P);    // emulation mode: B clear
    r.P = (r.P | FI) & ~FD;
    r.PB = 0;
    uint16_t v = r.E ? emuVector : nativeVector;
    uint16_t pc = rd(v);
    r.PC = pc | (rd(v + 1) << 8);
}

template <class BUS> void CPU65816T<BUS>::interruptTo(uint16_t pc)
{
    rd(((uint32_t)r.PB << 16) | r.PC);
    io();
    if (!r.E) push(r.PB);
    push(r.PC >> 8);
    push(r.PC & 0xFF);
    push(r.E ? (r.P & ~0x10) : r.P);
    r.P = (r.P | FI) & ~FD;
    r.PB = 0;
    r.PC = pc;
}

// MVN (+1) and MVP (-1): one byte per execution; the instruction repeats
// itself (PC back by 3) until A wraps to $FFFF, so interrupts get in
template <class BUS> void CPU65816T<BUS>::blockMove(int dir)
{
    uint8_t dst = fetch();
    uint8_t src = fetch();
    r.DB = dst;
    uint8_t v = rd(((uint32_t)src << 16) | r.X);
    wr(((uint32_t)dst << 16) | r.Y, v);
    io();
    r.X = idx(r.X + dir);
    r.Y = idx(r.Y + dir);
    io();
    if (r.A-- != 0) r.PC -= 3;
}

// ---- the instruction set ----

#define ALU_GROUP(base, OP) \
    case base + 0x01: OP(ld<AM_INDX>(m8())); break; \
    case base + 0x03: OP(ld<AM_SR>(m8())); break; \
    case base + 0x05: OP(ld<AM_DP>(m8())); break; \
    case base + 0x07: OP(ld<AM_INDL>(m8())); break; \
    case base + 0x09: OP(m8() ? fetch() : fetch16()); break; \
    case base + 0x0D: OP(ld<AM_ABS>(m8())); break; \
    case base + 0x0F: OP(ld<AM_LONG>(m8())); break; \
    case base + 0x11: OP(ld<AM_INDY>(m8())); break; \
    case base + 0x12: OP(ld<AM_IND>(m8())); break; \
    case base + 0x13: OP(ld<AM_SRIY>(m8())); break; \
    case base + 0x15: OP(ld<AM_DPX>(m8())); break; \
    case base + 0x17: OP(ld<AM_INDLY>(m8())); break; \
    case base + 0x19: OP(ld<AM_ABSY>(m8())); break; \
    case base + 0x1D: OP(ld<AM_ABSX>(m8())); break; \
    case base + 0x1F: OP(ld<AM_LONGX>(m8())); break;

#define RMW_GROUP(acc, dp, abs, dpx, absx, OP) \
    case acc:  io(); setA(OP(m8() ? (r.A & 0xFF) : r.A, m8())); break; \
    case dp:   rmw<AM_DP>(&CPU65816T::OP); break; \
    case abs:  rmw<AM_ABS>(&CPU65816T::OP); break; \
    case dpx:  rmw<AM_DPX>(&CPU65816T::OP); break; \
    case absx: rmw<AM_ABSX>(&CPU65816T::OP); break;

template <class BUS> void CPU65816T<BUS>::step()
{
    if (stp) { bus.idle(); return; }
    if (bus.nmiPending) { bus.nmiPending = false; wai = false; interrupt(0xFFEA, 0xFFFA); return; }
    if (bus.irqLine) {
        if (!(r.P & FI)) { wai = false; interrupt(0xFFEE, 0xFFFE); return; }
        wai = false;   // WAI with I set: carries on with the next instruction
    }
    if (wai) { bus.idle(); return; }

    uint8_t op = fetch();
    switch (op) {
    // ORA AND EOR ADC STA LDA CMP SBC
    ALU_GROUP(0x00, opORA)
    ALU_GROUP(0x20, opAND)
    ALU_GROUP(0x40, opEOR)
    ALU_GROUP(0x60, opADC)
    ALU_GROUP(0xA0, opLDA)
    ALU_GROUP(0xC0, opCMP)
    ALU_GROUP(0xE0, opSBC)
    case 0x81: st<AM_INDX>(r.A, m8()); break;
    case 0x83: st<AM_SR>(r.A, m8()); break;
    case 0x85: st<AM_DP>(r.A, m8()); break;
    case 0x87: st<AM_INDL>(r.A, m8()); break;
    case 0x89: opBIT(m8() ? fetch() : fetch16(), true); break;     // BIT #
    case 0x8D: st<AM_ABS>(r.A, m8()); break;
    case 0x8F: st<AM_LONG>(r.A, m8()); break;
    case 0x91: st<AM_INDY>(r.A, m8()); break;
    case 0x92: st<AM_IND>(r.A, m8()); break;
    case 0x93: st<AM_SRIY>(r.A, m8()); break;
    case 0x95: st<AM_DPX>(r.A, m8()); break;
    case 0x97: st<AM_INDLY>(r.A, m8()); break;
    case 0x99: st<AM_ABSY>(r.A, m8()); break;
    case 0x9D: st<AM_ABSX>(r.A, m8()); break;
    case 0x9F: st<AM_LONGX>(r.A, m8()); break;

    // shifts, INC/DEC, TSB/TRB
    RMW_GROUP(0x0A, 0x06, 0x0E, 0x16, 0x1E, opASL)
    RMW_GROUP(0x2A, 0x26, 0x2E, 0x36, 0x3E, opROL)
    RMW_GROUP(0x4A, 0x46, 0x4E, 0x56, 0x5E, opLSR)
    RMW_GROUP(0x6A, 0x66, 0x6E, 0x76, 0x7E, opROR)
    RMW_GROUP(0x1A, 0xE6, 0xEE, 0xF6, 0xFE, opINC)
    RMW_GROUP(0x3A, 0xC6, 0xCE, 0xD6, 0xDE, opDEC)
    case 0x04: rmw<AM_DP>(&CPU65816T::opTSB); break;
    case 0x0C: rmw<AM_ABS>(&CPU65816T::opTSB); break;
    case 0x14: rmw<AM_DP>(&CPU65816T::opTRB); break;
    case 0x1C: rmw<AM_ABS>(&CPU65816T::opTRB); break;

    // BIT
    case 0x24: opBIT(ld<AM_DP>(m8()), false); break;
    case 0x2C: opBIT(ld<AM_ABS>(m8()), false); break;
    case 0x34: opBIT(ld<AM_DPX>(m8()), false); break;
    case 0x3C: opBIT(ld<AM_ABSX>(m8()), false); break;

    // X and Y loads, stores, compares
    case 0xA2: r.X = x8() ? fetch() : fetch16(); setNZ(r.X, x8()); break;
    case 0xA6: r.X = ld<AM_DP>(x8()); setNZ(r.X, x8()); break;
    case 0xAE: r.X = ld<AM_ABS>(x8()); setNZ(r.X, x8()); break;
    case 0xB6: r.X = ld<AM_DPY>(x8()); setNZ(r.X, x8()); break;
    case 0xBE: r.X = ld<AM_ABSY>(x8()); setNZ(r.X, x8()); break;
    case 0xA0: r.Y = x8() ? fetch() : fetch16(); setNZ(r.Y, x8()); break;
    case 0xA4: r.Y = ld<AM_DP>(x8()); setNZ(r.Y, x8()); break;
    case 0xAC: r.Y = ld<AM_ABS>(x8()); setNZ(r.Y, x8()); break;
    case 0xB4: r.Y = ld<AM_DPX>(x8()); setNZ(r.Y, x8()); break;
    case 0xBC: r.Y = ld<AM_ABSX>(x8()); setNZ(r.Y, x8()); break;
    case 0x86: st<AM_DP>(r.X, x8()); break;
    case 0x8E: st<AM_ABS>(r.X, x8()); break;
    case 0x96: st<AM_DPY>(r.X, x8()); break;
    case 0x84: st<AM_DP>(r.Y, x8()); break;
    case 0x8C: st<AM_ABS>(r.Y, x8()); break;
    case 0x94: st<AM_DPX>(r.Y, x8()); break;
    case 0x64: st<AM_DP>(0, m8()); break;
    case 0x74: st<AM_DPX>(0, m8()); break;
    case 0x9C: st<AM_ABS>(0, m8()); break;
    case 0x9E: st<AM_ABSX>(0, m8()); break;
    case 0xE0: compare(r.X, x8() ? fetch() : fetch16(), x8()); break;
    case 0xE4: compare(r.X, ld<AM_DP>(x8()), x8()); break;
    case 0xEC: compare(r.X, ld<AM_ABS>(x8()), x8()); break;
    case 0xC0: compare(r.Y, x8() ? fetch() : fetch16(), x8()); break;
    case 0xC4: compare(r.Y, ld<AM_DP>(x8()), x8()); break;
    case 0xCC: compare(r.Y, ld<AM_ABS>(x8()), x8()); break;

    // register increments
    case 0xE8: io(); r.X = idx(r.X + 1); setNZ(r.X, x8()); break;  // INX
    case 0xC8: io(); r.Y = idx(r.Y + 1); setNZ(r.Y, x8()); break;  // INY
    case 0xCA: io(); r.X = idx(r.X - 1); setNZ(r.X, x8()); break;  // DEX
    case 0x88: io(); r.Y = idx(r.Y - 1); setNZ(r.Y, x8()); break;  // DEY

    // transfers
    case 0xAA: io(); r.X = idx(r.A); setNZ(r.X, x8()); break;      // TAX
    case 0xA8: io(); r.Y = idx(r.A); setNZ(r.Y, x8()); break;      // TAY
    case 0x8A: io(); setA(r.X); setNZ(r.A, m8()); break;           // TXA
    case 0x98: io(); setA(r.Y); setNZ(r.A, m8()); break;           // TYA
    case 0x9B: io(); r.Y = idx(r.X); setNZ(r.Y, x8()); break;      // TXY
    case 0xBB: io(); r.X = idx(r.Y); setNZ(r.X, x8()); break;      // TYX
    case 0xBA: io(); r.X = idx(r.S); setNZ(r.X, x8()); break;      // TSX
    case 0x9A: io(); r.S = r.E ? (uint16_t)(0x0100 | (r.X & 0xFF)) : r.X; break;  // TXS
    case 0x1B: io(); r.S = r.E ? (uint16_t)(0x0100 | (r.A & 0xFF)) : r.A; break;  // TCS
    case 0x3B: io(); r.A = r.S; setNZ(r.A, false); break;          // TSC
    case 0x5B: io(); r.D = r.A; setNZ(r.D, false); break;          // TCD
    case 0x7B: io(); r.A = r.D; setNZ(r.A, false); break;          // TDC
    case 0xEB: io(); io(); r.A = (r.A >> 8) | (r.A << 8); setNZ(r.A, true); break;  // XBA

    // flags
    case 0x18: io(); r.P &= ~FC; break;                            // CLC
    case 0x38: io(); r.P |= FC; break;                             // SEC
    case 0x58: io(); r.P &= ~FI; break;                            // CLI
    case 0x78: io(); r.P |= FI; break;                             // SEI
    case 0xB8: io(); r.P &= ~FV; break;                            // CLV
    case 0xD8: io(); r.P &= ~FD; break;                            // CLD
    case 0xF8: io(); r.P |= FD; break;                             // SED
    case 0xC2: { uint8_t v = fetch(); io(); r.P &= ~v; flagsChanged(); break; }  // REP
    case 0xE2: { uint8_t v = fetch(); io(); r.P |= v; flagsChanged(); break; }   // SEP
    case 0xFB: {                                                   // XCE
        io();
        bool c = r.P & FC;
        r.P = r.E ? (r.P | FC) : (r.P & ~FC);
        r.E = c;
        flagsChanged();
        break;
    }

    // stack
    case 0x48: io(); if (m8()) push(r.A & 0xFF); else { push(r.A >> 8); push(r.A & 0xFF); } break;   // PHA
    case 0xDA: io(); if (x8()) push(r.X & 0xFF); else { push(r.X >> 8); push(r.X & 0xFF); } break;   // PHX
    case 0x5A: io(); if (x8()) push(r.Y & 0xFF); else { push(r.Y >> 8); push(r.Y & 0xFF); } break;   // PHY
    case 0x68: io(); io(); if (m8()) setA(pull()); else { uint16_t v = pull(); r.A = v | (pull() << 8); } setNZ(r.A, m8()); break;  // PLA
    case 0xFA: io(); io(); if (x8()) r.X = pull(); else { uint16_t v = pull(); r.X = v | (pull() << 8); } setNZ(r.X, x8()); break;   // PLX
    case 0x7A: io(); io(); if (x8()) r.Y = pull(); else { uint16_t v = pull(); r.Y = v | (pull() << 8); } setNZ(r.Y, x8()); break;   // PLY
    case 0x08: io(); push(r.P); break;                                         // PHP
    case 0x28: io(); io(); r.P = pull(); flagsChanged(); break;                // PLP
    case 0x8B: io(); pushN(r.DB); fixS(); break;                               // PHB
    case 0x4B: io(); pushN(r.PB); fixS(); break;                               // PHK
    case 0xAB: io(); io(); r.DB = pullN(); fixS(); setNZ(r.DB, true); break;   // PLB
    case 0x0B: io(); pushN(r.D >> 8); pushN(r.D & 0xFF); fixS(); break;        // PHD
    case 0x2B: { io(); io(); uint16_t v = pullN(); r.D = v | (pullN() << 8); fixS(); setNZ(r.D, false); break; }  // PLD
    case 0xF4: { uint16_t v = fetch16(); pushN(v >> 8); pushN(v & 0xFF); fixS(); break; }        // PEA
    case 0xD4: {                                                               // PEI
        uint8_t o = fetch(); if (r.D & 0xFF) io();
        uint16_t v = rd((r.D + o) & 0xFFFF); v |= rd((r.D + o + 1) & 0xFFFF) << 8;
        pushN(v >> 8); pushN(v & 0xFF); fixS();
        break;
    }
    case 0x62: {                                                               // PER
        uint16_t v = fetch16(); io();
        v += r.PC;
        pushN(v >> 8); pushN(v & 0xFF); fixS();
        break;
    }

    // jumps, calls, returns
    case 0x4C: r.PC = fetch16(); break;                                        // JMP abs
    case 0x5C: { uint16_t t = fetch16(); r.PB = fetch(); r.PC = t; break; }    // JML long
    case 0x6C: { uint16_t p = fetch16(); uint16_t t = rd(p); r.PC = t | (rd((uint16_t)(p + 1)) << 8); break; }  // JMP (abs)
    case 0xDC: {                                                               // JML [abs]
        uint16_t p = fetch16();
        uint16_t t = rd(p); t |= rd((uint16_t)(p + 1)) << 8;
        r.PB = rd((uint16_t)(p + 2)); r.PC = t;
        break;
    }
    case 0x7C: {                                                               // JMP (abs,X)
        uint16_t p = fetch16(); io();
        uint32_t bank = (uint32_t)r.PB << 16;
        uint16_t t = rd(bank | (uint16_t)(p + r.X)); r.PC = t | (rd(bank | (uint16_t)(p + r.X + 1)) << 8);
        break;
    }
    case 0x20: {                                                               // JSR abs
        uint16_t t = fetch16(); io();
        r.PC--; push(r.PC >> 8); push(r.PC & 0xFF);
        r.PC = t;
        break;
    }
    case 0xFC: {                                                               // JSR (abs,X)
        uint8_t lo = fetch();
        pushN(r.PC >> 8); pushN(r.PC & 0xFF);
        uint16_t p = lo | (fetch() << 8); io();
        uint32_t bank = (uint32_t)r.PB << 16;
        uint16_t t = rd(bank | (uint16_t)(p + r.X)); r.PC = t | (rd(bank | (uint16_t)(p + r.X + 1)) << 8);
        fixS();
        break;
    }
    case 0x22: {                                                               // JSL
        uint16_t t = fetch16();
        pushN(r.PB); io();
        uint8_t b = fetch();
        r.PC--; pushN(r.PC >> 8); pushN(r.PC & 0xFF);
        r.PB = b; r.PC = t; fixS();
        break;
    }
    case 0x60: { io(); io(); uint16_t t = pull(); t |= pull() << 8; io(); r.PC = t + 1; break; }   // RTS
    case 0x6B: { io(); io(); uint16_t t = pullN(); t |= pullN() << 8; r.PB = pullN(); r.PC = t + 1; fixS(); break; }  // RTL
    case 0x40: {                                                               // RTI
        io(); io();
        r.P = pull(); flagsChanged();
        uint16_t t = pull(); t |= pull() << 8; r.PC = t;
        if (!r.E) r.PB = pull();
        break;
    }

    // branches
    case 0x80: branch(true); break;                                            // BRA
    case 0x10: branch(!(r.P & FN)); break;                                     // BPL
    case 0x30: branch(r.P & FN); break;                                        // BMI
    case 0x50: branch(!(r.P & FV)); break;                                     // BVC
    case 0x70: branch(r.P & FV); break;                                        // BVS
    case 0x90: branch(!(r.P & FC)); break;                                     // BCC
    case 0xB0: branch(r.P & FC); break;                                        // BCS
    case 0xD0: branch(!(r.P & FZ)); break;                                     // BNE
    case 0xF0: branch(r.P & FZ); break;                                        // BEQ
    case 0x82: { uint16_t d = fetch16(); io(); r.PC += d; break; }             // BRL

    // block moves
    case 0x54: blockMove(+1); break;                                           // MVN
    case 0x44: blockMove(-1); break;                                           // MVP

    // interrupts and the rest
    case 0x00: softInterrupt(0xFFE6, 0xFFFE); break;                           // BRK
    case 0x02: softInterrupt(0xFFE4, 0xFFF4); break;                           // COP
    case 0xEA: io(); break;                                                    // NOP
    case 0x42: io(); r.PC++; break;                                           // WDM: the byte is skipped, not read
    case 0xCB: io(); io(); io(); wai = true; break;                                  // WAI
    case 0xDB: io(); io(); io(); stp = true; break;                                  // STP
    }
}

template class CPU65816T<SNESBus>;
#ifndef CPU65816_TEST_BUS
template class CPU65816T<SNESSA1>;
#endif
