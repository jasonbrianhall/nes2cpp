#include "OBC1.hpp"

void SNESOBC1::reset()
{
    if (!ram || ram->empty()) return;
    base = (at(0x1FF5) & 1) ? 0x1800 : 0x1C00;
    index = at(0x1FF6) & 0x7F;
    shift = (uint16_t)((at(0x1FF6) & 3) << 1);
}

uint8_t SNESOBC1::read(uint16_t a)
{
    if (!ram || ram->empty()) return 0;
    a &= 0x1FFF;
    if (a >= 0x1FF0 && a <= 0x1FF3) return at((uint16_t)(base + (index << 2) + (a & 3)));
    if (a == 0x1FF4) return at((uint16_t)(base + (index >> 2) + 0x200));
    return at(a);
}

void SNESOBC1::write(uint16_t a, uint8_t v)
{
    if (!ram || ram->empty()) return;
    a &= 0x1FFF;
    if (a >= 0x1FF0 && a <= 0x1FF3) { at((uint16_t)(base + (index << 2) + (a & 3))) = v; return; }
    if (a == 0x1FF4) {
        uint8_t& hi = at((uint16_t)(base + (index >> 2) + 0x200));
        hi = (uint8_t)((hi & ~(3 << shift)) | ((v & 3) << shift));
        return;
    }
    if (a == 0x1FF5) base = (v & 1) ? 0x1800 : 0x1C00;
    if (a == 0x1FF6) { index = v & 0x7F; shift = (uint16_t)((v & 3) << 1); }
    at(a) = v;
}
