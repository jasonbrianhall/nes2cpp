#ifndef SNES2CPP_GEN_HPP
#define SNES2CPP_GEN_HPP

/*
 * What the code that snes/converter/snes2cpp.py writes (gen/SnesBank*.cpp)
 * is made of.
 *
 * Every translated instruction does what CPU65816::step() does for it, bus
 * cycle for bus cycle: the same reads, writes and internal cycles in the
 * same order, so the clock, open bus and every I/O access come out exactly
 * as in the interpreter (and so as in WarpSNES). What translation removes
 * is the decoding: the opcode, the operand bytes, the M/X/E widths and the
 * instruction's address are constants in the C++.
 *
 * Opcode and operand fetches don't call the bus: the converter knows the
 * byte, so the fetch only adds the ROM's speed to the clock and leaves the
 * byte on the open bus (FETCH*). Fetches and internal cycles with nothing
 * between them are added up into one step.
 *
 * Each instruction starts with CHK(pc): when the clock has reached
 * bus.stopClock (the next frame-loop event, or 0 when an interrupt waits)
 * the engine is told where the code is (r.PC) and runs the event; if the
 * code has to stop there (an interrupt, the end of the frame) the function
 * returns and SnesEngine::runFrame takes over at r.PC.
 *
 * The generated functions are compiled with SnesTest.cpp's test bus too
 * (tools: snes/tools/optest.py), so everything here goes through SNES2CPP_BUS.
 */

#include <cstdint>

#ifndef SNES2CPP_TEST
#include "SnesEngine.hpp"
#endif

namespace s2c
{
typedef CPU65816Regs Regs;          // (the console's CPU's or the SA-1's)
enum : uint8_t { FC = 0x01, FZ = 0x02, FI = 0x04, FD = 0x08, FX = 0x10, FM = 0x20, FV = 0x40, FN = 0x80 };

// The key a translation is found by: PC and the M/X/E state the code was
// translated for (0-3: native with M, X = bits 1, 0; 4: emulation mode)
inline uint32_t stateOf(const Regs& r) { return r.E ? 4u : (uint32_t)((r.P >> 4) & 3); }
inline uint32_t keyOf(const Regs& r) { return ((uint32_t)r.PC << 3) | stateOf(r); }

inline void nz8(Regs& r, uint16_t v)
{
    r.P &= ~(FN | FZ);
    if (!(v & 0xFF)) r.P |= FZ;
    if (v & 0x80) r.P |= FN;
}
inline void nz16(Regs& r, uint16_t v)
{
    r.P &= ~(FN | FZ);
    if (!v) r.P |= FZ;
    if (v & 0x8000) r.P |= FN;
}
template <bool W8> inline void nz(Regs& r, uint16_t v) { if (W8) nz8(r, v); else nz16(r, v); }
template <bool W8> inline void setA(Regs& r, uint16_t v) { r.A = W8 ? (uint16_t)((r.A & 0xFF00) | (v & 0xFF)) : v; }

// After anything that can change E, M or X (CPU65816::flagsChanged)
inline void flagsChanged(Regs& r)
{
    if (r.E) { r.P |= FM | FX; r.S = 0x0100 | (r.S & 0xFF); }
    if (r.E || (r.P & FX)) { r.X &= 0xFF; r.Y &= 0xFF; }
}

// Direct page address (E: emulation mode, where DL = 0 wraps in the page)
template <bool E> inline uint32_t dp(const Regs& r, uint32_t off)
{
    if (E && !(r.D & 0xFF)) return (r.D & 0xFF00) | (off & 0xFF);
    return (r.D + off) & 0xFFFF;
}

template <bool W8> inline void opORA(Regs& r, uint16_t v) { setA<W8>(r, r.A | v); nz<W8>(r, r.A); }
template <bool W8> inline void opAND(Regs& r, uint16_t v) { setA<W8>(r, r.A & v); nz<W8>(r, r.A); }
template <bool W8> inline void opEOR(Regs& r, uint16_t v) { setA<W8>(r, r.A ^ v); nz<W8>(r, r.A); }
template <bool W8> inline void opLDA(Regs& r, uint16_t v) { setA<W8>(r, v); nz<W8>(r, v); }

template <bool W8> inline void opADC(Regs& r, uint16_t v)
{
    int c = r.P & FC, res;
    if (W8) {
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
        setA<true>(r, res); nz8(r, res);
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
        r.A = res; nz16(r, r.A);
    }
}

template <bool W8> inline void opSBC(Regs& r, uint16_t v)
{
    int c = r.P & FC, res;
    if (W8) {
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
        setA<true>(r, res); nz8(r, res);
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
        r.A = res; nz16(r, r.A);
    }
}

template <bool W8> inline void opCMP(Regs& r, uint16_t reg, uint16_t v)
{
    if (W8) { reg &= 0xFF; v &= 0xFF; }
    r.P = (reg >= v) ? (r.P | FC) : (r.P & ~FC);
    nz<W8>(r, (uint16_t)(reg - v));
}

template <bool W8, bool IMM> inline void opBIT(Regs& r, uint16_t v)
{
    const uint16_t m = W8 ? 0xFF : 0xFFFF;
    r.P = (r.A & v & m) ? (r.P & ~FZ) : (r.P | FZ);
    if (IMM) return;
    const uint16_t n = W8 ? 0x80 : 0x8000, o = W8 ? 0x40 : 0x4000;
    r.P = (v & n) ? (r.P | FN) : (r.P & ~FN);
    r.P = (v & o) ? (r.P | FV) : (r.P & ~FV);
}

template <bool W8> inline uint16_t opASL(Regs& r, uint16_t v)
{
    const uint16_t top = W8 ? 0x80 : 0x8000;
    r.P = (v & top) ? (r.P | FC) : (r.P & ~FC);
    v <<= 1; if (W8) v &= 0xFF;
    nz<W8>(r, v); return v;
}
template <bool W8> inline uint16_t opLSR(Regs& r, uint16_t v)
{
    r.P = (v & 1) ? (r.P | FC) : (r.P & ~FC);
    v >>= 1;
    nz<W8>(r, v); return v;
}
template <bool W8> inline uint16_t opROL(Regs& r, uint16_t v)
{
    const uint16_t top = W8 ? 0x80 : 0x8000;
    uint16_t c = r.P & FC;
    r.P = (v & top) ? (r.P | FC) : (r.P & ~FC);
    v = (v << 1) | c; if (W8) v &= 0xFF;
    nz<W8>(r, v); return v;
}
template <bool W8> inline uint16_t opROR(Regs& r, uint16_t v)
{
    const uint16_t top = W8 ? 0x80 : 0x8000;
    uint16_t c = r.P & FC;
    r.P = (v & 1) ? (r.P | FC) : (r.P & ~FC);
    v = (v >> 1) | (c ? top : 0);
    nz<W8>(r, v); return v;
}
template <bool W8> inline uint16_t opINC(Regs& r, uint16_t v) { v++; if (W8) v &= 0xFF; nz<W8>(r, v); return v; }
template <bool W8> inline uint16_t opDEC(Regs& r, uint16_t v) { v--; if (W8) v &= 0xFF; nz<W8>(r, v); return v; }
template <bool W8> inline uint16_t opTSB(Regs& r, uint16_t v)
{
    const uint16_t m = W8 ? 0xFF : 0xFFFF;
    r.P = (r.A & v & m) ? (r.P & ~FZ) : (r.P | FZ);
    return (v | r.A) & m;
}
template <bool W8> inline uint16_t opTRB(Regs& r, uint16_t v)
{
    const uint16_t m = W8 ? 0xFF : 0xFFFF;
    r.P = (r.A & v & m) ? (r.P & ~FZ) : (r.P | FZ);
    return (v & ~r.A) & m;
}

// The stack. push/pull: emulation mode keeps S in page 1; pushN/pullN
// (the 65816's own instructions) wrap only when the instruction ends (fixS).
template <bool E, class Bus> inline void push(Regs& r, Bus& bus, uint8_t v)
{
    bus.write(r.S, v);
    r.S = E ? (uint16_t)((r.S & 0xFF00) | ((r.S - 1) & 0xFF)) : (uint16_t)(r.S - 1);
}
template <bool E, class Bus> inline uint8_t pull(Regs& r, Bus& bus)
{
    r.S = E ? (uint16_t)((r.S & 0xFF00) | ((r.S + 1) & 0xFF)) : (uint16_t)(r.S + 1);
    return bus.read(r.S);
}
template <class Bus> inline void pushN(Regs& r, Bus& bus, uint8_t v) { bus.write(r.S, v); r.S--; }
template <class Bus> inline uint8_t pullN(Regs& r, Bus& bus) { r.S++; return bus.read(r.S); }
template <bool E> inline void fixS(Regs& r) { if (E) r.S = 0x0100 | (r.S & 0xFF); }

// The second byte of a 16-bit operand: direct page and stack modes stay in bank 0
inline uint32_t next0(uint32_t a) { return (a + 1) & 0xFFFF; }
inline uint32_t next24(uint32_t a) { return (a + 1) & 0xFFFFFF; }
}

// ---- the statements the converter writes

// Instruction boundary: run due events; leave when the engine says so
#ifdef SNES2CPP_STATS
#define S2C_COUNT() (++e.nativeSteps)
#else
#define S2C_COUNT() ((void)0)
#endif
#ifdef SNES2CPP_STATS
#define S2C_UNCOUNT() (--e.nativeSteps)   // (the instruction is counted again after the dispatch)
#else
#define S2C_UNCOUNT() ((void)0)
#endif
#define RD(a) bus.read(a)
#define WR(a, v) bus.write((a), (uint8_t)(v))

#ifndef SNES2CPP_SA1_CODE
// (k: this instruction's key, (pc << 3) | state. The engine's slow path is
// shared by the whole function: SLOW, written once after the dispatch.)
#define CHK(k) do { S2C_COUNT(); if (bus.clock >= bus.stopClock) { key = (k); goto slow; } } while (0)
#define SLOW_PATH() slow: r.PC = (uint16_t)(key >> 3); if (e.service()) return true; S2C_UNCOUNT(); ran = true; goto dispatch;

// n fetches from ROM (the last byte fetched is v; bank $80-$FF: FastROM
// speed) plus m internal cycles: 8 and 6 clocks each, or with the CPU turbo
// on (bus.cpuFast isn't 6) bus.cpuSlow and cpuFast. (The constant stays
// when it's off: the check costs less than working it out every time.)
#define S2C_CLOCKS(n, m) (__builtin_expect(bus.cpuFast == 6, 1) ? (uint64_t)((n) * 8 + (m) * 6) \
                          : (uint64_t)(n) * bus.cpuSlow + (uint64_t)(m) * bus.cpuFast)
#define FETCH(n, m, v) do { bus.clock += S2C_CLOCKS(n, m); bus.setOpenBus(v); } while (0)
#define FETCHF(n, m, v) do { bus.clock += (uint64_t)(n) * bus.fastRomSpeed() + (uint64_t)(m) * bus.cpuFast; bus.setOpenBus(v); } while (0)
#define IO() bus.idle()
#define IOS(m) (bus.clock += S2C_CLOCKS(0, m))
// After an instruction that can clear I: an IRQ that's waiting is taken
// before the next instruction
#define IRQCHK() do { if (bus.irqLine && !(r.P & s2c::FI)) bus.stopClock = 0; } while (0)

#else
// The SA-1's code (gen/SnesSA1Bank*.cpp, SNESSA1 as bus and e): the same
// instructions on its bus, where every cycle is one step() of the SA-1 (its
// timer counts each), a ROM fetch a cycle at any bank, and an internal cycle
// one too. The code leaves at the boundary where bus.due() (the clock
// SNESSA1::run was asked to reach, or an interrupt that may be waiting), and
// run() takes it from there, as it does after each interpreted instruction.
#define CHK(k) do { S2C_COUNT(); if (bus.due()) { key = (k); goto slow; } } while (0)
#define SLOW_PATH() slow: r.PC = (uint16_t)(key >> 3); S2C_UNCOUNT(); return true;
#define FETCH(n, m, v) bus.fetchCycles((n) + (m), (v))
#define FETCHF(n, m, v) bus.fetchCycles((n) + (m), (v))
#define IO() bus.idleCycles(1)
#define IOS(m) bus.idleCycles(m)
#define IRQCHK() do { if (!(r.P & s2c::FI) && bus.irqWaiting()) bus.stopClock = 0; } while (0)
#endif

#endif
