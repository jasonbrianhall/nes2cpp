#ifndef SNES_SPC700_HPP
#define SNES_SPC700_HPP

/*
 * The SPC700 (in the SNES's S-SMP): the sound CPU. 8-bit A/X/Y, a 16-bit
 * YA pair for MUL/DIV/word ops, an 8-bit stack in page 1 and a direct page
 * at $00xx or $01xx (the P flag).
 *
 * An interpreter: step() runs one instruction. Like CPU65816 it touches
 * memory only through its bus (SPCBus::read/write/idle), one call per bus
 * cycle of the real chip: a cycle that puts an address on the bus is a
 * read() or write() (dummy reads included), an internal cycle is idle().
 * The bus advances the timers and the DSP by one cycle per call, so a
 * later recompiler can keep the same bus. Checked against the
 * SingleStepTests spc700 suite (tools/spc700test).
 */

#include <cstdint>
#ifdef SPC700_TEST_BUS
#include SPC700_TEST_BUS
#else
#include "SPCBus.hpp"
#endif
#include "StateIO.hpp"

class SPC700
{
public:
    struct Regs {
        uint16_t PC;
        uint8_t A, X, Y, S, P;
    };
    enum : uint8_t { FC = 0x01, FZ = 0x02, FI = 0x04, FH = 0x08, FB = 0x10, FP = 0x20, FV = 0x40, FN = 0x80 };

    explicit SPC700(SPCBus& b) : bus(b) {}

    void reset();                 // PC from the reset vector at $FFFE
    void step();                  // one instruction (or two cycles while stopped)

    const Regs& regs() const { return r; }
    Regs& regsMutable() { return r; }
    bool stopped() const { return stop; }

    void serialize(StateIO& s) { s.pod(r); s.pod(stop); }

private:
    SPCBus& bus;
    Regs r{};
    bool stop = false;           // SLEEP or STOP: only reset wakes it

    // Bus cycles
    uint8_t rd(uint16_t a) { return bus.read(a); }
    void wr(uint16_t a, uint8_t v) { bus.write(a, v); }
    void io() { bus.idle(); }
    uint8_t fetch() { return rd(r.PC++); }
    uint16_t fetch16() { uint8_t lo = fetch(); return lo | (fetch() << 8); }
    uint16_t dp(uint8_t a) const { return (r.P & FP) ? 0x100 | a : a; }
    uint8_t ld(uint8_t a) { return rd(dp(a)); }
    void st(uint8_t a, uint8_t v) { wr(dp(a), v); }
    void push(uint8_t v) { wr(0x100 | r.S, v); r.S--; }
    uint8_t pull() { r.S++; return rd(0x100 | r.S); }

    void nz(uint8_t v) { r.P = (r.P & ~(FN | FZ)) | (v & 0x80) | (v ? 0 : FZ); }
    void setFlag(uint8_t f, bool on) { r.P = on ? (r.P | f) : (r.P & ~f); }

    // ALU: two operands (OR, AND, EOR, CMP, ADC, SBC, MOV), one (shifts,
    // INC, DEC) and the 16-bit ones on YA
    typedef uint8_t (SPC700::*Op2)(uint8_t, uint8_t);
    typedef uint8_t (SPC700::*Op1)(uint8_t);
    uint8_t opOR(uint8_t a, uint8_t b)  { a |= b; nz(a); return a; }
    uint8_t opAND(uint8_t a, uint8_t b) { a &= b; nz(a); return a; }
    uint8_t opEOR(uint8_t a, uint8_t b) { a ^= b; nz(a); return a; }
    uint8_t opCMP(uint8_t a, uint8_t b);
    uint8_t opADC(uint8_t a, uint8_t b);
    uint8_t opSBC(uint8_t a, uint8_t b) { return opADC(a, ~b); }
    uint8_t opMOV(uint8_t, uint8_t b)   { nz(b); return b; }
    uint8_t opASL(uint8_t v);
    uint8_t opLSR(uint8_t v);
    uint8_t opROL(uint8_t v);
    uint8_t opROR(uint8_t v);
    uint8_t opINC(uint8_t v) { v++; nz(v); return v; }
    uint8_t opDEC(uint8_t v) { v--; nz(v); return v; }

    uint16_t ya() const { return r.A | (r.Y << 8); }
    void setYA(uint16_t v) { r.A = v; r.Y = v >> 8; }

    // Instruction shapes (the cycle patterns), used by the opcode switch
    void aluFamily(int row, int col);    // the $x4-$x9 columns of rows $0-$B
    uint16_t eaFamily(int col, bool odd, bool write = false);
    void branch(bool take);
    void bitBranch(int bit, bool set);
    void bitOp(int mode);                // OR1/AND1/EOR1/MOV1/NOT1 on mem.bit
    void tcall(int n);
};

#endif
