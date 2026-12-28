#include "SPC7110.hpp"
#include <cstring>
#include <cstdlib>
#include <ctime>

// The decompressor's probability model: each state's chance of the more
// probable symbol (out of 256) and the states that follow it (after that
// symbol, after the other). These are the chip's own numbers.
static const uint8_t evoProb[53] = {
    0x5A, 0x25, 0x11, 0x08, 0x03, 0x01,
    0x5A, 0x3F, 0x2C, 0x20, 0x17, 0x11, 0x0C, 0x09, 0x07, 0x05, 0x04, 0x03, 0x02,
    0x5A, 0x48, 0x3A, 0x2E, 0x26, 0x1F, 0x19, 0x15, 0x11, 0x0E, 0x0B, 0x09, 0x08, 0x07, 0x05, 0x04, 0x04, 0x03, 0x02, 0x02,
    0x58, 0x4D, 0x43, 0x3B, 0x34, 0x2E, 0x29, 0x25,
    0x56, 0x4F, 0x47, 0x41, 0x3C, 0x37,
};
static const uint8_t evoNext[53][2] = {
    { 1, 1}, { 2, 6}, { 3, 8}, { 4,10}, { 5,12}, { 5,15},
    { 7, 7}, { 8,19}, { 9,21}, {10,22}, {11,23}, {12,25}, {13,26}, {14,28}, {15,29}, {16,31}, {17,32}, {18,34}, { 5,35},
    {20,20}, {21,39}, {22,40}, {23,42}, {24,44}, {25,45}, {26,46}, {27,25}, {28,26}, {29,26}, {30,27}, {31,28}, {32,29},
    {33,30}, {34,31}, {35,33}, {36,33}, {37,34}, {38,35}, { 5,36},
    {40,39}, {41,47}, {42,48}, {43,49}, {44,50}, {45,51}, {46,44}, {24,45},
    {48,47}, {49,47}, {50,48}, {51,49}, {52,50}, {43,51},
};

static const uint32_t PROGRAM = 0x100000;  // the program ROM: the file's first 1 MB
static const uint64_t CLOCKS_PER_SECOND = 21477272;

void SNESSPC7110::connect(uint8_t (*romRead)(void*, uint32_t, bool), void* self, uint32_t romSize, bool hasRTC)
{
    rom = romRead;
    romSelf = self;
    size = romSize;
    rtcPresent = hasRTC;
}

void SNESSPC7110::reset()
{
    memset(r, 0, sizeof r);
    r[0x32] = 1;
    r[0x33] = 2;
    memset(&dec, 0, sizeof dec);
    dcuMode = 0;
    dcuAddress = dcuOffset = 0;
    memset(tile, 0, sizeof tile);
    // (the clock keeps its time over a reset; only the interface starts over)
    rtc.chipselect = rtc.state = rtc.mdr = rtc.offset = rtc.ready = 0;
    rtc.readyAt = 0;
}

void SNESSPC7110::run(uint64_t clock)
{
    now = clock;
    if (!rtcPresent) return;
    if (rtc.secondStart > clock) rtc.secondStart = clock;   // (after a load from an earlier point)
    while (clock - rtc.secondStart >= CLOCKS_PER_SECOND) {
        rtc.secondStart += CLOCKS_PER_SECOND;
        bool hold = rtc.reg[13] & 1, pause = rtc.reg[15] & 1, stop = rtc.reg[15] & 2;
        if (!hold && !pause && !stop) tickSecond();
    }
}

// --------------------------------------------------------------- ROM

uint8_t SNESSPC7110::dataROM(uint32_t offset)
{
    // The data ROM is 1, 2, 4 or 8 MB ($4834 bits 0-1); past it reads 0
    uint32_t mb = 1u << (r[0x34] & 3);
    offset &= mb * 0x100000 - 1;
    if ((r[0x34] & 3) != 3 && (offset & 0x400000)) return 0;
    uint32_t dsize = size > PROGRAM ? size - PROGRAM : 0;
    if (!dsize) return 0;
    // (a data ROM that isn't a power of two: the part past the largest
    // power of two repeats, as Cartridge.cpp's mirror() does it)
    uint32_t o = offset, base = 0, mask = 1u << 23, left = dsize;
    while (o >= left) {
        while (!(o & mask)) mask >>= 1;
        o -= mask;
        if (left > mask) { left -= mask; base += mask; }
        mask >>= 1;
    }
    o += base;
    return rom(romSelf, PROGRAM + o, !cpuRead);
}

bool SNESSPC7110::romRead(uint32_t addr, uint8_t& v)
{
    uint8_t bank = (uint8_t)(addr >> 16);
    uint16_t a = (uint16_t)addr;
    uint32_t window;
    if (bank >= 0xC0) window = (bank >> 4) & 3;                    // $C0-$FF: 64 KB banks
    else if (!(bank & 0x40) && a >= 0x8000 && (bank & 0x3F) < 0x40) window = (bank >> 4) & 3;   // $00-$3F/$80-$BF: upper halves
    else return false;
    uint32_t off = ((uint32_t)(bank & 0x0F) << 16) | a;
    if (window == 0) { v = rom(romSelf, off % (size < PROGRAM ? size : PROGRAM), false); return true; }
    if (window == 1 && (r[0x34] & 4)) { v = rom(romSelf, (PROGRAM + off) % size, false); return true; }   // (a 2 MB program)
    cpuRead = true;
    v = dataROM(off | (uint32_t)(r[0x30 + window] & 7) * 0x100000);
    cpuRead = false;
    return true;
}

// --------------------------------------------------------------- registers

uint8_t SNESSPC7110::ioRead(uint16_t a)
{
    if (a >= 0x4840) return rtcPresent ? rtcRead(a) : 0;
    uint8_t i = a & 0x3F;
    switch (i) {
    case 0x00: {
        uint16_t count = (uint16_t)(r[0x09] | r[0x0A] << 8);
        count--;
        r[0x09] = (uint8_t)count; r[0x0A] = (uint8_t)(count >> 8);
        return dcuRead();
    }
    case 0x08: return 0;
    case 0x10: { uint8_t v = r[0x10]; dataPortRead(); /* (refreshed below) */
        // read, then step the offset (or the adjust) by the stride
        uint32_t off = dataOffset();
        uint32_t stride = (r[0x18] & 1) ? dataStride() : 1;
        if (r[0x18] & 4) stride = (uint32_t)(int32_t)(int16_t)stride;
        uint32_t adj = dataAdjust();
        if (r[0x18] & 8) adj = (uint32_t)(int32_t)(int16_t)adj;
        if (!(r[0x18] & 16)) setDataOffset(off + stride);
        else setDataAdjust((uint16_t)(adj + stride));
        dataPortRead();
        return v;
    }
    case 0x1A: if ((r[0x18] >> 5) == 3) dataPortSeek(); return 0;
    }
    if (i <= 0x34) return r[i];
    return 0;
}

void SNESSPC7110::ioWrite(uint16_t a, uint8_t v)
{
    if (a >= 0x4840) { if (rtcPresent) rtcWrite(a, v); return; }
    uint8_t i = a & 0x3F;
    switch (i) {
    case 0x01: case 0x02: case 0x05: case 0x07: case 0x09: case 0x0A:
    case 0x11: case 0x12: case 0x16: case 0x17:
    case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x26:
        r[i] = v; break;
    case 0x03: r[i] = v & 0x7F; break;
    case 0x04: r[i] = v; dcuLoadAddress(); break;
    case 0x06: r[i] = v; r[0x0C] &= 0x7F; dcuBegin(); break;
    case 0x0B: r[i] = v & 3; break;
    case 0x13: r[i] = v & 0x7F; dataPortRead(); break;
    case 0x14: r[i] = v; if ((r[0x18] >> 5) == 1) dataPortSeek(); break;
    case 0x15: r[i] = v; if (r[0x18] & 2) dataPortRead(); if ((r[0x18] >> 5) == 2) dataPortSeek(); break;
    case 0x18: r[i] = v & 0x7F; dataPortRead(); break;
    case 0x25: r[i] = v; multiply(); break;
    case 0x27: r[i] = v; divide(); break;
    case 0x2E: r[i] = v & 1; break;
    case 0x30: r[i] = v & 0x87; break;
    case 0x31: case 0x32: case 0x33: case 0x34: r[i] = v & 7; break;
    }
}

// --------------------------------------------------------------- data port

void SNESSPC7110::dataPortRead()
{
    uint32_t adj = (r[0x18] & 2) ? dataAdjust() : 0;
    if (r[0x18] & 8) adj = (uint32_t)(int32_t)(int16_t)adj;
    r[0x10] = dataROM((dataOffset() + adj) & 0xFFFFFF);
}

void SNESSPC7110::dataPortSeek()
{
    uint32_t adj = dataAdjust();
    if (r[0x18] & 8) adj = (uint32_t)(int32_t)(int16_t)adj;
    setDataOffset(dataOffset() + adj);
    dataPortRead();
}

// --------------------------------------------------------------- multiply, divide

void SNESSPC7110::multiply()
{
    uint32_t res;
    if (r[0x2E] & 1) res = (uint32_t)((int32_t)(int16_t)(r[0x24] | r[0x25] << 8) * (int16_t)(r[0x20] | r[0x21] << 8));
    else res = (uint32_t)(uint16_t)(r[0x24] | r[0x25] << 8) * (uint16_t)(r[0x20] | r[0x21] << 8);
    for (int b = 0; b < 4; b++) r[0x28 + b] = (uint8_t)(res >> (b * 8));
    r[0x2F] = (uint8_t)((r[0x2F] | 0x01) & 0x7F);
}

void SNESSPC7110::divide()
{
    uint32_t dividend = r[0x20] | r[0x21] << 8 | r[0x22] << 16 | (uint32_t)r[0x23] << 24;
    uint16_t divisor = (uint16_t)(r[0x26] | r[0x27] << 8);
    uint32_t q;
    uint16_t rem;
    if (r[0x2E] & 1) {
        int32_t sd = (int32_t)dividend;
        int16_t sv = (int16_t)divisor;
        if (sv) {
            if (sd == INT32_MIN && sv == -1) { q = (uint32_t)sd; rem = 0; }
            else { q = (uint32_t)(sd / sv); rem = (uint16_t)(int16_t)(sd % sv); }
        } else { q = 0; rem = (uint16_t)sd; }
    } else {
        if (divisor) { q = dividend / divisor; rem = (uint16_t)(dividend % divisor); }
        else { q = 0; rem = (uint16_t)dividend; }
    }
    for (int b = 0; b < 4; b++) r[0x28 + b] = (uint8_t)(q >> (b * 8));
    r[0x2C] = (uint8_t)rem; r[0x2D] = (uint8_t)(rem >> 8);
    r[0x2F] &= 0x7F;
}

// --------------------------------------------------------------- decompression unit

void SNESSPC7110::dcuLoadAddress()
{
    uint32_t table = r[0x01] | r[0x02] << 8 | r[0x03] << 16;
    uint32_t at = (table + ((uint32_t)r[0x04] << 2)) & 0xFFFFFF;
    dcuMode = dataROM(at) & 3;
    dcuAddress = ((uint32_t)dataROM((at + 1) & 0xFFFFFF) << 16 | dataROM((at + 2) & 0xFFFFFF) << 8
                 | dataROM((at + 3) & 0xFFFFFF)) & 0x7FFFFF;
}

void SNESSPC7110::dcuBegin()
{
    if (dcuMode == 3) return;             // (no such mode)
    decompressStart(dcuMode, dcuAddress);
    decompressNext();
    uint16_t skip = (r[0x0B] & 2) ? (uint16_t)(r[0x05] | r[0x06] << 8) : 0;
    while (skip--) decompressNext();
    r[0x0C] |= 0x80;
    dcuOffset = 0;
}

uint8_t SNESSPC7110::dcuRead()
{
    if (!(r[0x0C] & 0x80)) return 0;
    if (dcuOffset == 0) {
        for (int row = 0; row < 8; row++) {
            uint32_t v = dec.result;
            if (dec.bpp == 1) tile[row] = (uint8_t)v;
            else if (dec.bpp == 2) { tile[row * 2] = (uint8_t)v; tile[row * 2 + 1] = (uint8_t)(v >> 8); }
            else {
                tile[row * 2] = (uint8_t)v; tile[row * 2 + 1] = (uint8_t)(v >> 8);
                tile[row * 2 + 16] = (uint8_t)(v >> 16); tile[row * 2 + 17] = (uint8_t)(v >> 24);
            }
            uint8_t skip = (r[0x0B] & 1) ? r[0x07] : 1;
            for (int s = 0; s < skip; s++) decompressNext();
        }
    }
    uint8_t v = tile[dcuOffset++];
    dcuOffset &= 8 * dec.bpp - 1;
    return v;
}

// Pixels arrive packed (each pixel's bits together, first pixel highest);
// a tile row wants them as bitplanes. This gathers every other bit: the
// odd ones into the low half, the even ones into the high half.
static uint32_t unweave(uint64_t d, unsigned bits)
{
    d &= (bits >= 64 ? ~0ull : (1ull << bits) - 1);
    d = 0x5555555555555555ull & (d << bits | d >> 1);
    d = 0x3333333333333333ull & (d | d >> 1);
    d = 0x0F0F0F0F0F0F0F0Full & (d | d >> 2);
    d = 0x00FF00FF00FF00FFull & (d | d >> 4);
    d = 0x0000FFFF0000FFFFull & (d | d >> 8);
    return (uint32_t)(d | d >> 16);
}

// The most-recently-used list of colors, a nibble each: move `n` to the front
static uint64_t toFront(uint64_t list, unsigned n)
{
    uint64_t mask = ~15ull;
    for (unsigned s = 0; s < 64; s += 4, mask <<= 4) {
        if ((list >> s & 15) != n) continue;
        return (list & mask) + (list << 4 & ~mask) + n;
    }
    return list;
}

void SNESSPC7110::decompressStart(int mode, uint32_t origin)
{
    memset(dec.ctx, 0, sizeof dec.ctx);
    dec.bpp = 1u << mode;
    dec.offset = origin;
    dec.bits = 8;
    dec.range = 0x100;
    dec.input = (uint16_t)(dataROM(dec.offset++ & 0xFFFFFF) << 8);
    dec.input |= dataROM(dec.offset++ & 0xFFFFFF);
    dec.output = 0;
    dec.pixels = 0;
    dec.colormap = 0xFEDCBA9876543210ull;
    dec.result = 0;
}

void SNESSPC7110::decompressNext()
{
    const unsigned bpp = dec.bpp;
    for (unsigned pixel = 0; pixel < 8; pixel++) {
        uint64_t map = dec.colormap;
        unsigned diff = 0;
        if (bpp > 1) {
            // The pixel to the left (a), above (b) and above-left (c): which
            // differ picks the context, and they lead the color list
            unsigned pa = bpp == 2 ? (dec.pixels >> 2 & 3) : (dec.pixels & 15);
            unsigned pb = bpp == 2 ? (dec.pixels >> 14 & 3) : (dec.pixels >> 28 & 15);
            unsigned pc = bpp == 2 ? (dec.pixels >> 16 & 3) : (dec.pixels >> 32 & 15);
            if (pa != pb || pb != pc) {
                unsigned m = pa ^ pb ^ pc;
                diff = 4;
                if ((m ^ pc) == 0) diff = 3;
                if ((m ^ pb) == 0) diff = 2;
                if ((m ^ pa) == 0) diff = 1;
            }
            dec.colormap = toFront(dec.colormap, pa);
            map = toFront(map, pc);
            map = toFront(map, pb);
            map = toFront(map, pa);
        }
        for (unsigned plane = 0; plane < bpp; plane++) {
            unsigned bit = bpp > 1 ? 1u << plane : 1u << (pixel & 3);
            unsigned history = (bit - 1) & dec.output;
            unsigned set = 0;
            if (bpp == 1) set = pixel >= 4;
            if (bpp == 2) set = diff;
            if (plane >= 2 && history <= 1) set = diff;
            Context& c = dec.ctx[set][bit + history - 1];
            uint8_t state = c.prediction, prob = evoProb[state];
            uint8_t lps = (uint8_t)(dec.range - prob);
            bool symbol = dec.input >= (uint16_t)(lps << 8);   // 1: the less probable one
            dec.output = (uint8_t)(dec.output << 1 | (symbol ^ c.swap));
            if (!symbol) dec.range = lps;
            else { dec.range -= lps; dec.input -= (uint16_t)(lps << 8); }
            while (dec.range <= 0x7F) {           // renormalize
                c.prediction = evoNext[state][symbol];   // (from the state the bit was read in)
                dec.range <<= 1;
                dec.input <<= 1;
                if (--dec.bits == 0) {
                    dec.bits = 8;
                    dec.input += dataROM(dec.offset++ & 0xFFFFFF);
                }
            }
            if (symbol && prob > 0x55) c.swap ^= 1;
        }
        unsigned index = dec.output & ((1u << bpp) - 1);
        if (bpp == 1) index ^= (dec.pixels >> 15) & 1;
        dec.pixels = dec.pixels << bpp | (map >> (4 * index) & 15);
    }
    if (bpp == 1) dec.result = (uint32_t)dec.pixels;
    else if (bpp == 2) dec.result = unweave(dec.pixels, 16);
    else dec.result = unweave(unweave(dec.pixels, 32), 32);
}

// --------------------------------------------------------------- the RTC-4513

// The clock's 16 nibbles: 0-1 seconds (bit 3 of 1: battery failed),
// 2-3 minutes, 4-5 hours (bit 2 of 5: PM in 12-hour time), 6-7 day,
// 8-9 month, 10-11 year, 12 weekday, 13-15 control. Bit 3 of 3, 5, 7, 9
// and 12 reads back that the time was set from outside (resync).
enum { RESYNC = 0x10 };                   // (kept in reg[3]'s spare bit 4)

uint8_t SNESSPC7110::clockNibble(int i)
{
    uint8_t* g = rtc.reg;
    uint8_t rs = (g[3] & RESYNC) ? 8 : 0;
    switch (i) {
    case 3: return (g[3] & 7) | rs;
    case 5: return (g[5] & 7) | rs;
    case 7: return (g[7] & 7) | rs;
    case 9: return (g[9] & 7) | rs;
    case 12: return (g[12] & 7) | rs;
    case 13: { uint8_t v = g[13] & 0xB; return v; }   // (no interrupt flag: the board doesn't wire it)
    default: return g[i] & 15;
    }
}

void SNESSPC7110::clockWrite(int i, uint8_t v)
{
    uint8_t* g = rtc.reg;
    v &= 15;
    bool atime = g[15] & 4;
    switch (i) {
    case 1: g[1] = v & 0xF; break;
    case 3: g[3] = (uint8_t)((g[3] & RESYNC) | (v & 7)); break;
    case 5: g[5] = v & 7; if (atime) g[5] &= 3; else g[5] &= 5; break;
    case 7: g[7] = v & 7; break;
    case 9: g[9] = v & 7; break;
    case 12: g[12] = v & 7; break;
    case 13: {
        bool held = g[13] & 1;
        g[13] = v & 0xB;
        (void)held;
        break;
    }
    case 15:
        g[15] = v;
        if (v & 4) g[5] &= 3; else g[5] &= 5;
        if (v & 1) { g[0] = 0; g[1] &= 8; }
        break;
    default: g[i] = v; break;
    }
}

void SNESSPC7110::tickSecond()
{
    uint8_t* g = rtc.reg;
    int s = (g[1] & 7) * 10 + g[0];
    if (++s < 60) { g[0] = (uint8_t)(s % 10); g[1] = (uint8_t)((g[1] & 8) | s / 10); return; }
    g[0] = 0; g[1] &= 8;
    int m = (g[3] & 7) * 10 + g[2];
    if (++m < 60) { g[2] = (uint8_t)(m % 10); g[3] = (uint8_t)((g[3] & RESYNC) | m / 10); return; }
    g[2] = 0; g[3] &= RESYNC;
    bool atime = g[15] & 4;
    int h = (g[5] & 3) * 10 + g[4];
    if (atime) {
        if (++h < 24) { g[4] = (uint8_t)(h % 10); g[5] = (uint8_t)(h / 10); return; }
        g[4] = 0; g[5] = 0;
    } else {
        bool pm = g[5] & 4;
        h = (g[5] & 1) * 10 + g[4];
        h++;
        if (h == 12) pm = !pm;
        if (h == 13) h = 1;
        g[4] = (uint8_t)(h % 10); g[5] = (uint8_t)((h / 10) | (pm ? 4 : 0));
        if (!(h == 12 && !pm)) return;     // (a new day at 12 AM)
    }
    nextDay();
}

void SNESSPC7110::nextDay()
{
    uint8_t* g = rtc.reg;
    g[12] = (uint8_t)((g[12] + 1) % 7);
    int year = (g[11] & 15) * 10 + g[10];
    int month = (g[9] & 1) * 10 + g[8];
    int day = (g[7] & 3) * 10 + g[6];
    static const int dim[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    int days = dim[(month + 11) % 12] + (month == 2 && year % 4 == 0);
    if (++day <= days) { g[6] = (uint8_t)(day % 10); g[7] = (uint8_t)((g[7] & 4) | day / 10); return; }
    g[6] = 1; g[7] &= 4;
    if (++month <= 12) { g[8] = (uint8_t)(month % 10); g[9] = (uint8_t)((g[9] & 6) | month / 10); return; }
    g[8] = 1; g[9] &= 6;
    year = (year + 1) % 100;
    g[10] = (uint8_t)(year % 10); g[11] = (uint8_t)(year / 10);
}

void SNESSPC7110::setClockFromTime(long long t)
{
    time_t tt = (time_t)t;
    struct tm* tm = localtime(&tt);
    if (!tm) return;
    uint8_t* g = rtc.reg;
    int s = tm->tm_sec > 59 ? 59 : tm->tm_sec;
    g[0] = (uint8_t)(s % 10); g[1] = (uint8_t)(s / 10);
    g[2] = (uint8_t)(tm->tm_min % 10); g[3] = (uint8_t)(tm->tm_min / 10) | RESYNC;
    int h = tm->tm_hour;
    if (g[15] & 4) { g[4] = (uint8_t)(h % 10); g[5] = (uint8_t)(h / 10); }
    else {
        bool pm = h >= 12;
        h %= 12; if (h == 0) h = 12;
        g[4] = (uint8_t)(h % 10); g[5] = (uint8_t)((h / 10) | (pm ? 4 : 0));
    }
    g[6] = (uint8_t)(tm->tm_mday % 10); g[7] = (uint8_t)(tm->tm_mday / 10);
    g[8] = (uint8_t)((tm->tm_mon + 1) % 10); g[9] = (uint8_t)((tm->tm_mon + 1) / 10);
    g[10] = (uint8_t)(tm->tm_year % 100 % 10); g[11] = (uint8_t)(tm->tm_year % 100 / 10);
    g[12] = (uint8_t)tm->tm_wday;
}

uint8_t SNESSPC7110::rtcRead(uint16_t a)
{
    switch (a & 3) {
    case 0: return rtc.chipselect;
    case 1:
        if (rtc.chipselect != 1 || !rtc.ready || now < rtc.readyAt) return 0;
        if (rtc.state == 3) return rtc.mdr;            // (writing: the last nibble)
        if (rtc.state != 2) return 0;
        rtc.readyAt = now + 82;                         // (8 of its 2 MHz cycles)
        return clockNibble(rtc.offset++ & 15);
    case 2: return (rtc.ready && now >= rtc.readyAt) ? 0x80 : 0;
    }
    return 0;
}

void SNESSPC7110::rtcWrite(uint16_t a, uint8_t v)
{
    v &= 15;
    if ((a & 3) == 0) {
        rtc.chipselect = v;
        if (v != 1) {
            rtc.state = 0; rtc.offset = 0;
            rtc.reg[3] &= ~RESYNC;
            rtc.reg[15] &= ~(1 | 8);
        }
        rtc.ready = 1;
        rtc.readyAt = now;
        return;
    }
    if ((a & 3) != 1 || rtc.chipselect != 1 || !rtc.ready || now < rtc.readyAt) return;
    if (rtc.state == 0) {                               // the mode: $3 write, $C read
        if (v != 3 && v != 0xC) return;
        rtc.state = 1;
    } else if (rtc.state == 1) {                        // where
        rtc.state = rtc.mdr == 3 ? 3 : 2;
        rtc.offset = v;
    } else if (rtc.state == 3) {
        clockWrite(rtc.offset++ & 15, v);
    } else return;
    rtc.mdr = v;
    rtc.readyAt = now + 82;
}

void SNESSPC7110::saveClock(uint8_t* out) const
{
    for (int i = 0; i < 8; i++) out[i] = (uint8_t)((rtc.reg[i * 2] & 15) | (rtc.reg[i * 2 + 1] & 15) << 4);
    if (rtc.reg[3] & RESYNC) out[7] |= 0;   // (not kept: it's for the game to see once)
    long long t = (long long)time(nullptr);
    for (int i = 0; i < 8; i++) out[8 + i] = (uint8_t)(t >> (i * 8));
}

void SNESSPC7110::loadClock(const uint8_t* in)
{
    long long t = 0;
    for (int i = 0; i < 8; i++) t |= (long long)in[8 + i] << (i * 8);
    const char* fixed = getenv("SNES_RTC_TIME");    // (tests: a fixed start)
    if (fixed) { memset(rtc.reg, 0, sizeof rtc.reg); setClockFromTime(atoll(fixed)); rtc.reg[3] &= ~RESYNC; return; }
    if (t == 0 || t == -1) { memset(rtc.reg, 0, sizeof rtc.reg); setClockFromTime((long long)time(nullptr)); return; }
    for (int i = 0; i < 8; i++) { rtc.reg[i * 2] = in[i] & 15; rtc.reg[i * 2 + 1] = in[i] >> 4; }
    long long elapsed = (long long)time(nullptr) - t;     // the time the game was off
    if (elapsed > 0 && elapsed < 100LL * 366 * 86400) {
        for (long long d = elapsed / 86400; d > 0; d--) nextDay();
        for (long long n = elapsed % 86400; n > 0; n--) tickSecond();
    }
}

void SNESSPC7110::serialize(StateIO& s)
{
    s.bytes(r, sizeof r);
    s.pod(dec);
    s.pod(dcuMode); s.pod(dcuAddress); s.pod(dcuOffset);
    s.bytes(tile, sizeof tile);
    if (rtcPresent) s.pod(rtc);
}
