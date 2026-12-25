#ifndef SNES2CPP_TEST_BUS_HPP
#define SNES2CPP_TEST_BUS_HPP

// The bus for snes/tools/optest: memory is a fixed pseudo-random pattern
// plus what was written, every access is logged with the clock it happened
// at, and the clock follows SNESBus's speeds. Reads of the instruction's own
// bytes (which the translated code doesn't make: it knows them) are left out
// of the log, but still counted on the clock.
#include <cstdint>
#include <map>
#include <vector>

class SNESBus
{
public:
    struct Access { uint64_t clock; uint32_t addr; uint8_t value; bool write; };
    std::map<uint32_t, uint8_t> mem;
    std::vector<Access> log;
    uint32_t codeStart = 0, codeLength = 0;
    uint64_t clock = 0, stopClock = ~0ull;
    bool nmiPending = false, irqLine = false;
    uint8_t memsel = 0, mdr = 0;
    bool cpuFetch = false;           // (set by the CPU around opcode and operand fetches)
    uint32_t seed = 1;

    uint8_t pattern(uint32_t a) const
    {
        uint32_t x = (a ^ seed) * 0x9E3779B1u;
        x ^= x >> 15; x *= 0x85EBCA77u; x ^= x >> 13;
        return (uint8_t)x;
    }
    int speed(uint32_t addr) const
    {
        uint8_t bank = addr >> 16;
        uint16_t a = addr & 0xFFFF;
        if (bank & 0x40) return (bank & 0x80) && (memsel & 1) ? 6 : 8;
        if (a < 0x2000) return 8;
        if (a < 0x4000) return 6;
        if (a < 0x4200) return 12;
        if (a < 0x6000) return 6;
        if (a < 0x8000) return 8;
        return (bank & 0x80) && (memsel & 1) ? 6 : 8;
    }
    bool isCode(uint32_t addr) const
    {
        return (addr >> 16) == (codeStart >> 16) && ((addr - codeStart) & 0xFFFF) < codeLength;
    }
    uint8_t read(uint32_t addr)
    {
        addr &= 0xFFFFFF;
        clock += speed(addr);
        auto it = mem.find(addr);
        uint8_t v = it != mem.end() ? it->second : pattern(addr);
        if (!isCode(addr)) log.push_back({clock, addr, v, false});
        return mdr = v;
    }
    void write(uint32_t addr, uint8_t v)
    {
        addr &= 0xFFFFFF;
        clock += speed(addr);
        mem[addr] = v;
        log.push_back({clock, addr, v, true});
        mdr = v;
    }
    void idle() { clock += 6; }
    int fastRomSpeed() const { return (memsel & 1) ? 6 : 8; }
    void setOpenBus(uint8_t v) { mdr = v; }
};

#endif
