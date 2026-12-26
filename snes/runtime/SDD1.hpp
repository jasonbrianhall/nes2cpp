#ifndef SNES_SDD1_HPP
#define SNES_SDD1_HPP

/*
 * The S-DD1: the graphics decompression chip in Street Fighter Alpha 2 and
 * Star Ocean. It sits between the console and the ROM and does two things:
 *
 * - Banks. $C0-$FF are four 1 MB windows ($C0-$CF, $D0-$DF, $E0-$EF,
 *   $F0-$FF) onto the ROM, each set by a register ($4804-$4807), so a game
 *   reaches up to 16 MB. $00-$3F/$80-$BF:$8000-$FFFF are the first 2 MB,
 *   LoROM style; bit 7 of $4805 ($20-$3F) or $4807 ($A0-$BF) maps those banks
 *   onto $00-$1F's ROM instead.
 *
 * - Decompression on DMA. The game turns it on for DMA channels with $4800,
 *   and for its next transfer with $4801. The chip watches the game write
 *   the channels' source address and size ($43x2-$43x6); when an armed
 *   channel's DMA reads that address in $C0-$FF, it gets the bytes
 *   decompressed from the data there instead of the ROM bytes, until the
 *   size runs out, and the channel's $4801 bit goes off.
 *
 * The compression is a context-adaptive binary coder: a context model
 * (bit planes, the bits above and to the left), a probability state per
 * context (33 states, each saying which of 8 Golomb codes it uses) and run
 * lengths read from the ROM in those codes. Decompressor below does it one
 * output byte at a time, which is how the DMA asks for them.
 */

#include <cstdint>
#include "StateIO.hpp"

class SNESSDD1
{
public:
    // The cartridge's ROM as the chip's decompressor reads it: a byte at a
    // 24-bit address ($C0-$FF through the bank registers)
    typedef uint8_t (*RomRead)(void* ctx, uint32_t addr);
    void connect(RomRead read, void* ctx) { romRead = read; romCtx = ctx; }

    void reset();

    // $4800-$480F (in banks $00-$3F/$80-$BF)
    uint8_t ioRead(uint16_t a, uint8_t openBus) const;
    void ioWrite(uint16_t a, uint8_t v);
    // A write to the console's DMA registers ($43x0-$43xF): the chip keeps
    // each channel's source address and size
    void dmaWrite(uint16_t a, uint8_t v);

    // ROM offset of $C0-$FF:xxxx, through the bank registers
    uint32_t bankedOffset(uint32_t addr) const
    {
        return ((uint32_t)(mmc[(addr >> 20) & 3] & 0x0F) << 20) | (addr & 0x0FFFFF);
    }
    // ROM offset of $00-$3F/$80-$BF:$8000-$FFFF (LoROM)
    uint32_t lowOffset(uint32_t addr) const
    {
        uint8_t bank = addr >> 16;
        if ((bank & 0x20) && (mmc[(bank & 0x80) ? 3 : 1] & 0x80)) bank &= ~0x20;
        return ((uint32_t)(bank & 0x3F) << 15) | (addr & 0x7FFF);
    }
    // A read in $C0-$FF: true (and v) when it's a decompressing DMA's
    bool decompressedRead(uint32_t addr, uint8_t& v);
    // Whether the bank's ROM is where the console's reset puts it: the
    // bank registers at 0-3 and no bit 7 (snes2cpp translates the code for
    // that map, and runs a moved bank's code on the interpreter)
    bool startMap(uint8_t bank) const
    {
        if (bank >= 0xC0) return mmc[(bank >> 4) & 3] == ((bank >> 4) & 3);
        if (bank & 0x20) return !(mmc[(bank & 0x80) ? 3 : 1] & 0x80);
        return true;
    }

    void serialize(StateIO& s);

    // The decompressor on its own (tests): out gets len bytes of the data
    // compressed at addr
    void decompress(uint32_t addr, uint8_t* out, uint32_t len);

private:
    RomRead romRead = nullptr;
    void* romCtx = nullptr;

    uint8_t enable = 0, armed = 0;       // $4800, $4801
    uint8_t mmc[4] = { 0, 1, 2, 3 };     // $4804-$4807
    uint32_t dmaAddr[8] = {};            // each channel's $43x2-$43x4
    uint16_t dmaSize[8] = {};            // and $43x5-$43x6
    bool streaming = false;              // a decompressing DMA is under way

    // The decompressor
    struct Stream {
        // input: the bit reader
        uint32_t inAddr;
        uint8_t inBit;
        // the 8 run-length decoders (one per Golomb code)
        uint8_t runLeft[8];
        uint8_t lpsNext[8];              // the run ends with the less probable bit
        // the 32 contexts: probability state, more probable bit
        uint8_t state[32];
        uint8_t mps[32];
        // the context model
        uint8_t planes, contextMode;     // header: bit plane layout, context bits
        uint8_t plane;
        uint8_t bitCount;                // bits decoded (low 8 bits are all it needs)
        uint16_t history[8];             // the bits decoded so far in each plane
        // the output
        bool havePair;                   // the second byte of a pair is ready
        uint8_t pair;
    } st = {};

    uint8_t rom(uint32_t addr) const { return romRead(romCtx, addr & 0xFFFFFF); }
    void start(uint32_t addr);
    uint8_t codeword(int len);
    uint8_t runBit(int code, bool& runEnded);
    uint8_t contextBit(int context);
    uint8_t modelBit();
    uint8_t nextByte();
};

#endif
