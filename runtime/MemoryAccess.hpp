#ifndef NES2CPP_MEMORYACCESS_HPP
#define NES2CPP_MEMORYACCESS_HPP

#include <cstdint>

class Engine;

// Wraps a register or memory byte so that operations set the 6502 flags
// the same way the original instruction would.
class MemoryAccess
{
public:
    MemoryAccess(Engine& engine, uint8_t* value);
    MemoryAccess(Engine& engine, uint8_t constant);
    MemoryAccess(const MemoryAccess& other);

    MemoryAccess& operator=(uint8_t value);
    MemoryAccess& operator=(const MemoryAccess& rhs);
    MemoryAccess& operator+=(uint8_t value); // ADC
    MemoryAccess& operator-=(uint8_t value); // SBC
    MemoryAccess& operator++();
    MemoryAccess& operator--();
    MemoryAccess& operator++(int);
    MemoryAccess& operator--(int);
    MemoryAccess& operator&=(uint8_t value);
    MemoryAccess& operator|=(uint8_t value);
    MemoryAccess& operator^=(uint8_t value);
    MemoryAccess& operator<<=(int shift);
    MemoryAccess& operator>>=(int shift);
    operator uint8_t() const;

    void rol();
    void ror();

private:
    Engine& engine;
    uint8_t* value;
    uint8_t constant;
};

#endif
