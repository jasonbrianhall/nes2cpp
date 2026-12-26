#ifndef SNES_SUPERFX_HPP
#define SNES_SUPERFX_HPP

/*
 * The Super FX (the GSU: Mario Chip 1, GSU-1 and GSU-2), the RISC CPU on
 * Star Fox, Stunt Race FX, Yoshi's Island, Doom, Vortex, Dirt Trax FX and
 * Winter Gold. It runs its own program from the cartridge ROM (or its RAM),
 * at about the console's master clock, and draws polygons and sprites into
 * its RAM as SNES tiles, which the game then copies to VRAM by DMA.
 *
 * This runs the chip's instructions (not a high-level version): the 16
 * registers, the ALT1/ALT2/WITH prefixes, the 512-byte instruction cache,
 * the ROM and RAM buffers with their delays, the pixel caches behind PLOT
 * and RPIX, and roughly the right number of clocks for each. It runs behind
 * the console: SNESBus calls run(clock) before anything the chip could have
 * changed is read, and the frame loop at each event.
 *
 * The console's side (Cartridge.cpp maps it):
 *   $00-$3F/$80-$BF:$3000-$34FF   its registers ($3000-$301F R0-R15, $3030
 *                                 status, $3100-$32FF the cache, ...);
 *                                 writing R15's high byte starts it
 *   ROM: $00-$3F/$80-$BF:$8000-$FFFF (LoROM) and $40-$5F/$C0-$DF (all of it)
 *   RAM: $70-$71/$F0-$F1, and its first 8 KB at $00-$3F/$80-$BF:$6000-$7FFF
 * While it runs and has the ROM (SCMR's RON), the console reads fixed
 * interrupt vectors from ROM instead ($0108 for NMI, $010C for IRQ: code
 * the game puts in work RAM); with the RAM (RAN), RAM reads open bus.
 * When it stops it raises the console's IRQ, unless CFGR says not to;
 * reading $3031 clears that.
 *
 * The behaviour and timing follow ares's GSU (ares-emulator/ares,
 * component/processor/gsu and sfc/coprocessor/superfx):
 *   Copyright (c) 2004-2025 ares team, Near et al
 *   Permission to use, copy, modify, and/or distribute this software for
 *   any purpose with or without fee is hereby granted, provided that the
 *   above copyright notice and this permission notice appear in all copies.
 *   THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL
 *   WARRANTIES WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED
 *   WARRANTIES OF MERCHANTABILITY AND FITNESS.
 */

#include <cstdint>
#include <vector>
#include "StateIO.hpp"

class SNESSuperFX
{
public:
    // The cartridge's ROM by offset (the chip's ROM reads; snes2cpp notes
    // them as ROM data) and its RAM
    typedef uint8_t (*RomRead)(void* ctx, uint32_t offset);
    void connect(RomRead read, void* ctx, uint32_t romSize, std::vector<uint8_t>* ramData);

    void reset();
    // Run the chip until master clock `clock` (it keeps its own)
    void run(uint64_t clock);
    void syncClock(uint64_t clock) { now = clock; }   // after a load or reset: start from here
    bool irq() const { return irqOut; }

    // The console's side
    uint8_t ioRead(uint16_t a);                  // $3000-$34FF
    void ioWrite(uint16_t a, uint8_t v);
    bool romBlocked() const { return (sfr & SFR_G) && scmr.ron; }   // reads give vectors
    bool ramBlocked() const { return (sfr & SFR_G) && scmr.ran; }   // reads give open bus
    static uint8_t vectorByte(uint32_t addr) { return VECTORS[addr & 15]; }

    void serialize(StateIO& s);

private:
    static const uint8_t VECTORS[16];
    enum : uint16_t {
        SFR_Z = 0x0002, SFR_CY = 0x0004, SFR_S = 0x0008, SFR_OV = 0x0010, SFR_G = 0x0020,
        SFR_R = 0x0040, SFR_ALT1 = 0x0100, SFR_ALT2 = 0x0200, SFR_IL = 0x0400, SFR_IH = 0x0800,
        SFR_B = 0x1000, SFR_IRQ = 0x8000,
    };

    RomRead romRead = nullptr;
    void* romCtx = nullptr;
    uint32_t romMask = 0;
    std::vector<uint8_t>* ram = nullptr;

    // ---- the chip's state (what save states hold)
    uint16_t r[16];
    uint16_t sfr;
    uint8_t pipeline;
    uint16_t ramaddr;                    // the last RAM address (SBK)
    uint8_t pbr, rombr, rambr;
    uint16_t cbr;
    uint8_t scbr, colr, vcr, bramr, clsr;
    struct { uint8_t ht, ron, ran, md; } scmr;
    struct { uint8_t obj, freezehigh, highnibble, dither, transparent; } por;
    struct { uint8_t irq, ms0; } cfgr;
    uint8_t sreg, dreg;                  // FROM and TO
    uint32_t romcl, ramcl;               // clocks until the ROM buffer is read / the RAM buffer written
    uint8_t romdr, ramdr;
    uint16_t ramar;
    uint8_t cacheBuffer[512];
    uint8_t cacheValid[32];
    struct PixelCache { uint16_t offset; uint8_t bitpend; uint8_t data[8]; } pixelcache[2];
    uint8_t irqOut;
    uint8_t r14Changed, r15Changed;      // written by the instruction (r15: no step on)
    uint64_t now = 0;                    // the chip's clock, in master clocks

    // ---- helpers
    uint16_t& sr() { return r[sreg]; }
    void setR(int n, uint32_t v)
    {
        r[n] = (uint16_t)v;
        if (n == 14) r14Changed = 1;
        if (n == 15) r15Changed = 1;
    }
    void setDR(uint32_t v) { setR(dreg, v); }
    void flag(uint16_t f, bool on) { sfr = on ? (sfr | f) : (sfr & ~f); }
    bool has(uint16_t f) const { return (sfr & f) != 0; }
    void zs(uint16_t v) { flag(SFR_S, v & 0x8000); flag(SFR_Z, v == 0); }
    void endInstruction() { sfr &= ~(SFR_B | SFR_ALT1 | SFR_ALT2); sreg = dreg = 0; }
    int fast(int slow, int quick) const { return clsr ? quick : slow; }

    void step(uint32_t clocks);
    uint8_t read(uint32_t addr);
    void write(uint32_t addr, uint8_t v);
    uint8_t readOpcode(uint16_t addr);
    uint8_t peekpipe();
    uint8_t pipe();
    void flushCache() { for (auto& v : cacheValid) v = 0; }
    void syncROMBuffer() { if (romcl) step(romcl); }
    uint8_t readROMBuffer() { syncROMBuffer(); return romdr; }
    void updateROMBuffer() { sfr |= SFR_R; romcl = fast(6, 5); }
    void syncRAMBuffer() { if (ramcl) step(ramcl); }
    uint8_t readRAMBuffer(uint16_t a);
    void writeRAMBuffer(uint16_t a, uint8_t v);
    uint8_t colour(uint8_t source) const;
    uint32_t charAddress(uint8_t x, uint8_t y, uint32_t& bpp) const;
    void plot(uint8_t x, uint8_t y);
    uint8_t rpix(uint8_t x, uint8_t y);
    void flushPixelCache(PixelCache& c);
    void stop();
    void execute(uint8_t op);
    uint8_t getSCMR() const;
    void setSCMR(uint8_t v);
    void setPOR(uint8_t v);
};

#endif
