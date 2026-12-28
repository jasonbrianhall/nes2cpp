#ifndef SNES_CPU65816_HPP
#define SNES_CPU65816_HPP

/*
 * The 65C816 (in the SNES's 5A22): 16-bit A/X/Y with the M and X width
 * flags, 24-bit addresses (program and data banks), direct page, and the
 * 6502 emulation mode it starts in.
 *
 * An interpreter: step() runs one instruction. It touches memory only
 * through SNESBus::read/write/idle, so a later static recompiler
 * (snes2cpp, like nes2cpp) can replace step() for translated code and keep
 * the registers, interrupts and bus as they are.
 *
 * Every bus cycle of the real chip is one call: a cycle with VDA or VPA
 * active is read() or write() (the bus times it by address), and an
 * internal cycle is idle(). So the bus clock follows the hardware's cycle
 * counts. Checked against the SingleStepTests 65816 suite, registers,
 * memory and every bus cycle (tools/cpu65816test).
 */

#include <cstdint>
#include "StateIO.hpp"

// BUS: the bus it runs on, SNESBus for the console's CPU. The SA-1 (SA1.hpp)
// is a second 65C816 on its own bus. Both are instantiated in CPU65816.cpp.
// The registers (the same type for every bus, so snes2cpp's translated code
// works on either CPU's)
struct CPU65816Regs {
    uint16_t A, X, Y, S, D, PC;
    uint8_t DB, PB, P;
    bool E;
};

template <class BUS>
class CPU65816T
{
public:
    typedef CPU65816Regs Regs;
    enum : uint8_t { FC = 0x01, FZ = 0x02, FI = 0x04, FD = 0x08, FX = 0x10, FM = 0x20, FV = 0x40, FN = 0x80 };

    explicit CPU65816T(BUS& b) : bus(b) {}

    void reset();
    void step();                 // one instruction (or interrupt entry, or a wait cycle)

    const Regs& regs() const { return r; }
    Regs& regsMutable() { return r; }   // tests and debugging
    bool stopped() const { return stp; }
    bool waiting() const { return wai; }
    // The SA-1: its interrupts go to an address its registers give (no
    // vector read), and they end a WAI; its reset clears a STP
    void interruptTo(uint16_t pc);
    void wake() { wai = false; }
    void unstop() { stp = false; }
    // snes2cpp: a translated WAI or STP
    void setWaiting() { wai = true; }
    void setStopped() { stp = true; }

    void serialize(StateIO& s) { s.pod(r); s.pod(stp); s.pod(wai); }

private:
    friend class SnesEngine;     // snes2cpp: shares the registers with translated code
    BUS& bus;
    Regs r{};
    bool stp = false, wai = false;

    bool m8() const { return r.E || (r.P & FM); }
    bool x8() const { return r.E || (r.P & FX); }
    void flagsChanged();

    // Bus cycles
    uint8_t rd(uint32_t a) { return bus.read(a & 0xFFFFFF); }
    void wr(uint32_t a, uint8_t v) { bus.write(a & 0xFFFFFF, v); }
    void io() { bus.idle(); }
    uint8_t fetch()
    {
        bus.cpuFetch = true;
        uint8_t v = rd(((uint32_t)r.PB << 16) | r.PC);
        bus.cpuFetch = false;
        r.PC++;
        return v;
    }
    uint16_t fetch16() { uint8_t lo = fetch(); return lo | (fetch() << 8); }

    // Stack: emulation mode keeps S in page 1; the "N" forms (the
    // instructions the 6502 never had) don't wrap until the instruction ends
    void push(uint8_t v);
    uint8_t pull();
    void pushN(uint8_t v) { wr(r.S, v); r.S--; }
    uint8_t pullN() { r.S++; return rd(r.S); }
    void fixS() { if (r.E) r.S = 0x0100 | (r.S & 0xFF); }

    uint32_t dpAddr(uint32_t off) const;

    // Addressing: ea<MODE>(write) runs the address cycles and returns the
    // operand's address; ld/st read or write 8 or 16 bits there
    template <int MODE> uint32_t ea(bool write);
    template <int MODE> uint16_t ld(bool w8);
    template <int MODE> void st(uint16_t v, bool w8);
    template <int MODE> void rmw(uint16_t (CPU65816T::*op)(uint16_t, bool));
    static uint32_t second(uint32_t a, bool bank0) { return bank0 ? ((a + 1) & 0xFFFF) : ((a + 1) & 0xFFFFFF); }

    void setNZ(uint16_t v, bool w8);
    void setA(uint16_t v);       // respects M: 8-bit keeps B
    uint16_t idx(uint16_t v) const { return x8() ? (v & 0xFF) : v; }

    // ALU
    void opORA(uint16_t v);
    void opAND(uint16_t v);
    void opEOR(uint16_t v);
    void opADC(uint16_t v);
    void opSBC(uint16_t v);
    void opCMP(uint16_t v) { compare(r.A, v, m8()); }
    void opLDA(uint16_t v) { setA(v); setNZ(v, m8()); }
    void opBIT(uint16_t v, bool imm);
    void compare(uint16_t reg, uint16_t v, bool w8);
    uint16_t opASL(uint16_t v, bool w8);
    uint16_t opLSR(uint16_t v, bool w8);
    uint16_t opROL(uint16_t v, bool w8);
    uint16_t opROR(uint16_t v, bool w8);
    uint16_t opINC(uint16_t v, bool w8);
    uint16_t opDEC(uint16_t v, bool w8);
    uint16_t opTSB(uint16_t v, bool w8);
    uint16_t opTRB(uint16_t v, bool w8);

    void branch(bool take);
    void softInterrupt(uint16_t nativeVector, uint16_t emuVector);
    void interrupt(uint16_t nativeVector, uint16_t emuVector);
    void blockMove(int dir);
};

#ifdef CPU65816_TEST_BUS
#include CPU65816_TEST_BUS
#else
class SNESBus;
#endif
using CPU65816 = CPU65816T<SNESBus>;

#endif
