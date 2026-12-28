#ifndef SNES_SPC7110_HPP
#define SNES_SPC7110_HPP

/*
 * Epson's SPC7110, on Hudson's three boards that have it: Tengai Makyou
 * Zero (Far East of Eden Zero, which also has Epson's RTC-4513 clock),
 * Momotarou Dentetsu Happy and Super Power League 4.
 *
 * The ROM is two parts: the program (the first 1 MB, mapped HiROM at
 * $00-$0F/$80-$8F:$8000-$FFFF and $C0-$CF) and the data ROM behind it,
 * which the game sees through four 1 MB windows it picks ($4830-$4833:
 * $C0/$D0/$E0/$F0, and $10-$3F:$8000-$FFFF), a data port that walks it
 * ($4810-$481A), and a decompressor that unpacks graphics from it into a
 * port ($4800, also all of bank $50). Plus a 16x16 multiply and 32/16
 * divide ($4820-$482F) and 8 KB of battery RAM at $6000-$7FFF (enabled
 * by $4830 bit 7).
 *
 * Everything the chip does here is finished at once: its busy bits read
 * clear right away, where the real chip takes a few cycles.
 */

#include <cstdint>
#include <vector>
#include "StateIO.hpp"

class SNESSPC7110
{
public:
    // romRead: the cartridge's ROM at a file offset (chip: the chip's own
    // read, which snes2cpp notes as data); romSize: the whole file
    void connect(uint8_t (*romRead)(void*, uint32_t, bool), void* self, uint32_t romSize, bool hasRTC);
    void reset();

    uint8_t ioRead(uint16_t a);           // $4800-$483F (a: the low 6 bits + $4800); $4840-$4842: the clock
    void ioWrite(uint16_t a, uint8_t v);
    // ROM at the CPU's address (the program or a window of the data ROM);
    // false: not there
    bool romRead(uint32_t addr, uint8_t& v);
    bool ramEnabled() const { return (r[0x30] & 0x80) != 0; }
    bool hasClock() const { return rtcPresent; }
    void run(uint64_t clock);             // (the clock: its seconds go by with the console's)
    // The clock's state, kept after the game's battery RAM (16 bytes: the
    // time, and when it was saved on the host's own clock)
    void saveClock(uint8_t* out) const;
    void loadClock(const uint8_t* in);

    void serialize(StateIO& s);

    // The decompressor (tools test it on its own)
    void decompressStart(int mode, uint32_t origin);
    void decompressNext();                // the next 8 pixels into result
    uint32_t result() const { return dec.result; }

private:
    uint8_t (*rom)(void*, uint32_t, bool) = nullptr;
    bool cpuRead = false;                 // (romRead: the CPU's, not the chip's)
    void* romSelf = nullptr;
    uint32_t size = 0;
    bool rtcPresent = false;

    uint8_t r[0x40];                      // $4800-$483F as written
    uint8_t dataROM(uint32_t offset);     // within the data ROM (after the program's 1 MB)

    // decompression unit
    struct Context { uint8_t prediction, swap; };
    struct Decoder {
        Context ctx[5][15];
        uint32_t bpp, offset, bits;
        uint16_t range, input;
        uint8_t output;
        uint64_t pixels, colormap;
        uint32_t result;
    } dec;
    uint8_t dcuMode = 0;
    uint32_t dcuAddress = 0, dcuOffset = 0;
    uint8_t tile[32];
    void dcuLoadAddress();
    void dcuBegin();
    uint8_t dcuRead();

    // data port unit
    uint32_t dataOffset() const { return r[0x11] | r[0x12] << 8 | (r[0x13] & 0x7F) << 16; }
    uint16_t dataAdjust() const { return (uint16_t)(r[0x14] | r[0x15] << 8); }
    uint16_t dataStride() const { return (uint16_t)(r[0x16] | r[0x17] << 8); }
    void setDataOffset(uint32_t o) { r[0x11] = (uint8_t)o; r[0x12] = (uint8_t)(o >> 8); r[0x13] = (uint8_t)(o >> 16) & 0x7F; }
    void setDataAdjust(uint16_t o) { r[0x14] = (uint8_t)o; r[0x15] = (uint8_t)(o >> 8); }
    void dataPortRead();
    void dataPortSeek();                  // the adjust added to the offset (the $4814/$4815/$481A trigger)

    void multiply();
    void divide();

    // The RTC-4513 (Tengai Makyou Zero): a nibble interface at $4840-$4842
    struct Clock {
        uint8_t chipselect, state, mdr, offset, ready;
        uint8_t reg[16];                  // its 16 nibbles (time and control)
        uint64_t readyAt;                 // (master clock)
        uint64_t secondStart;             // the master clock the current second began
        uint8_t irqflag;
    } rtc;
    uint64_t now = 0;
    uint8_t rtcRead(uint16_t a);
    void rtcWrite(uint16_t a, uint8_t v);
    uint8_t clockNibble(int i);
    void clockWrite(int i, uint8_t v);
    void tickSecond();
    void nextDay();
    void setClockFromTime(long long t);
};

#endif
