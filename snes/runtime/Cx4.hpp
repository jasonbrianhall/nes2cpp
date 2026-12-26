#ifndef SNES_CX4_HPP
#define SNES_CX4_HPP

/*
 * The Cx4: Capcom's coprocessor (a Hitachi HG51B169 with Capcom's program)
 * in Mega Man X2 and X3 (Rockman X2/X3). It draws the wireframes, turns and
 * scales sprites, builds the sprite table (OAM) and does the trigonometry
 * for those games.
 *
 * This is a high-level version, like DSP1.hpp: each command is done from
 * what it computes, not by running the chip's program, so neither the
 * program nor the chip's data ROM (its math tables) is needed. Results can
 * be a little off from the real chip; the games use them for positions and
 * pictures.
 *
 * The SNES side, banks $00-$3F/$80-$BF:
 *   $6000-$6BFF  the chip's RAM (3 KB; pictures, sprite lists, results)
 *   $7F40-$7F47  a copy from ROM into that RAM: source $7F40-$7F42, size
 *                $7F43-$7F44, destination $7F45-$7F46; writing $7F47 starts it
 *   $7F4D        which group of commands (the "page")
 *   $7F4F        writing a command byte runs it
 *   $7F5E        status: bit 6 is busy; commands here finish at once, so 0
 *   $7F80-$7FAF  the commands' parameters and results
 * The rest of $6000-$7FFF reads back what was written.
 */

#include <cstdint>
#include "StateIO.hpp"

class SNESCx4
{
public:
    // The cartridge's ROM as the chip reads it, by ROM offset (the board is
    // LoROM: bank << 15 | address & $7FFF)
    typedef uint8_t (*RomRead)(void* ctx, uint32_t offset);
    void connect(RomRead read, void* ctx) { romRead = read; romCtx = ctx; }

    void reset();
    uint8_t read(uint16_t a) const;        // a: $6000-$7FFF
    void write(uint16_t a, uint8_t v);
    void serialize(StateIO& s) { s.bytes(mem, sizeof mem); }

private:
    RomRead romRead = nullptr;
    void* romCtx = nullptr;
    uint8_t mem[0x2000];                   // $6000-$7FFF

    // ---- memory helpers (offsets into mem, little-endian)
    uint16_t get16(unsigned o) const { return (uint16_t)(mem[o & 0x1FFF] | (mem[(o + 1) & 0x1FFF] << 8)); }
    uint32_t get24(unsigned o) const { return get16(o) | ((uint32_t)mem[(o + 2) & 0x1FFF] << 16); }
    void put16(unsigned o, uint16_t v) { mem[o & 0x1FFF] = (uint8_t)v; mem[(o + 1) & 0x1FFF] = (uint8_t)(v >> 8); }
    void put24(unsigned o, uint32_t v) { put16(o, (uint16_t)v); mem[(o + 2) & 0x1FFF] = (uint8_t)(v >> 16); }
    static uint32_t romOffset(uint32_t addr) { return ((addr >> 1) & 0x7F8000) | (addr & 0x7FFF); }
    uint8_t rom(uint32_t offset) const { return romRead ? romRead(romCtx, offset) : 0; }

    // ---- the commands
    void command(uint8_t c);
    void copyFromRom();
    void buildOAM();
    void scaleRotate(int rowPadding);
    void transformLines();
    void drawWireframe();
    void drawLine(int x1, int y1, int16_t z1, int x2, int y2, int16_t z2, uint8_t colour);
    void disintegrate();
    void wave();
    void trapezoid();
};

#endif
