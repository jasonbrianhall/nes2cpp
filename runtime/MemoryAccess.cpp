#include "MemoryAccess.hpp"
#include "Engine.hpp"

MemoryAccess::MemoryAccess(Engine& engine, uint8_t* value) : engine(engine), value(value), constant(0) {}

MemoryAccess::MemoryAccess(Engine& engine, uint8_t constant) : engine(engine), constant(constant)
{
    value = &this->constant;
}

MemoryAccess::MemoryAccess(const MemoryAccess& other) : engine(other.engine), constant(other.constant)
{
    value = (other.value == &other.constant) ? &constant : other.value;
}

MemoryAccess& MemoryAccess::operator=(uint8_t v)
{
    *value = v;
    engine.setZN(v);
    return *this;
}

MemoryAccess& MemoryAccess::operator=(const MemoryAccess& rhs)
{
    return (*this) = *(rhs.value);
}

MemoryAccess& MemoryAccess::operator+=(uint8_t v)
{
    uint8_t old = *value;
    uint16_t sum = old + v + (engine.c ? 1 : 0);
    *value = sum & 0xff;
    engine.c = sum > 0xff;
    engine.v = (~(old ^ v) & (old ^ *value) & 0x80) != 0;
    engine.setZN(*value);
    return *this;
}

MemoryAccess& MemoryAccess::operator-=(uint8_t v)
{
    uint8_t old = *value;
    uint16_t diff = old - v - (engine.c ? 0 : 1);
    *value = diff & 0xff;
    engine.c = diff < 0x100;
    engine.v = ((old ^ v) & (old ^ *value) & 0x80) != 0;
    engine.setZN(*value);
    return *this;
}

MemoryAccess& MemoryAccess::operator++() { *value = *value + 1; engine.setZN(*value); return *this; }
MemoryAccess& MemoryAccess::operator--() { *value = *value - 1; engine.setZN(*value); return *this; }
MemoryAccess& MemoryAccess::operator++(int) { return ++(*this); }
MemoryAccess& MemoryAccess::operator--(int) { return --(*this); }
MemoryAccess& MemoryAccess::operator&=(uint8_t v) { *value &= v; engine.setZN(*value); return *this; }
MemoryAccess& MemoryAccess::operator|=(uint8_t v) { *value |= v; engine.setZN(*value); return *this; }
MemoryAccess& MemoryAccess::operator^=(uint8_t v) { *value ^= v; engine.setZN(*value); return *this; }

MemoryAccess& MemoryAccess::operator<<=(int shift)
{
    for (int i = 0; i < shift; i++)
    {
        engine.c = (*value & 0x80) != 0;
        *value = (*value << 1) & 0xfe;
        engine.setZN(*value);
    }
    return *this;
}

MemoryAccess& MemoryAccess::operator>>=(int shift)
{
    for (int i = 0; i < shift; i++)
    {
        engine.c = (*value & 0x01) != 0;
        *value = (*value >> 1) & 0x7f;
        engine.setZN(*value);
    }
    return *this;
}

MemoryAccess::operator uint8_t() const { return *value; }

void MemoryAccess::rol()
{
    bool bit7 = (*value & 0x80) != 0;
    *value = (*value << 1) | (engine.c ? 1 : 0);
    engine.c = bit7;
    engine.setZN(*value);
}

void MemoryAccess::ror()
{
    bool bit0 = (*value & 0x01) != 0;
    *value = (*value >> 1) | (engine.c ? 0x80 : 0);
    engine.c = bit0;
    engine.setZN(*value);
}
