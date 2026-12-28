#ifndef SNES_OBC1_HPP
#define SNES_OBC1_HPP

/*
 * Nintendo's OBC1, on Metal Combat: Falcon's Revenge. It sits in front of
 * the cartridge's 8 KB of RAM at $6000-$7FFF and helps build a sprite
 * table there: the game picks a sprite (a $7FF6 write), then $7FF0-$7FF3
 * are that sprite's 4 bytes and $7FF4 its 2 high bits, packed four to a
 * byte as in the console's own table. $7FF5 bit 0 picks which of two
 * tables ($7C00 or $7800). The RAM is the game's battery RAM.
 */

#include <cstdint>
#include <vector>
#include "StateIO.hpp"

class SNESOBC1
{
public:
    void connect(std::vector<uint8_t>* battery) { ram = battery; }
    void reset();                         // (picks up the table and sprite from the RAM)
    uint8_t read(uint16_t a);
    void write(uint16_t a, uint8_t v);
    void serialize(StateIO& s) { s.pod(base); s.pod(index); s.pod(shift); }

private:
    std::vector<uint8_t>* ram = nullptr;
    uint16_t base = 0x1C00, index = 0, shift = 0;
    uint8_t& at(uint16_t a) { return (*ram)[a & (ram->size() - 1)]; }
};

#endif
