#ifndef SNES2CPP_HARNESS_HPP
#define SNES2CPP_HARNESS_HPP
#include <cstdint>
#include "CPU65816.hpp"

// The engine the translated instruction sees: the interpreter's registers
// and the test bus (generated code uses e.regs(), e.bus, setWait/setStop)
class SnesEngine
{
public:
    SNESBus bus;
    CPU65816 cpu;
    SnesEngine() : cpu(bus) {}
    CPU65816::Regs& regs() { return cpu.regsMutable(); }
    void setWait() { cpu.wai = true; }
    void setStop() { cpu.stp = true; }
    bool service() { return false; }
    uint64_t nativeSteps = 0;
    bool waiting() const { return cpu.wai; }
    bool stopped() const { return cpu.stp; }
};

#include "SnesGen.hpp"
#define PROLOGUE CPU65816::Regs& r = e.regs(); SNESBus& bus = e.bus; uint32_t a = 0, p = 0, t = 0; \
    uint16_t v = 0; (void)a; (void)p; (void)t; (void)v; (void)bus;

struct Case {
    bool (*fn)(SnesEngine&);
    uint8_t op, state, bank;
    uint16_t pc;
    uint8_t operands[3];
    int count;
    uint16_t A, X, Y, S, D;
    uint8_t DB, P;
    int memsel;
    uint32_t seed;
};
extern const Case kCases[];
extern const int kCaseCount;
#endif
