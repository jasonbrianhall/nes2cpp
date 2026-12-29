#include "PPU.hpp"
#include "SnesStats.hpp"
#include <algorithm>
#include <cstring>
#include <type_traits>

void SNESPPU::reset()
{
    memset(vram, 0, sizeof vram);
    memset(cgram, 0, sizeof cgram);
    memset(oam, 0, sizeof oam);
    memset(&r, 0, sizeof r);
    r.inidisp = 0x80;
    r.vmain = 0x80;
    memset(bg, 0, sizeof bg);
    memset(&obj, 0, sizeof obj);
    memset(objMath, 0, sizeof objMath);
    memset(winMask, 0, sizeof winMask);
    memset(winKey, 0, sizeof winKey);
    objIndexDirty = true;
    forgetLines();
    for (int b = 0; b < 16; b++)
        for (int c = 0; c < 32; c++) {
            int v = brightTab[b][c] = (uint8_t)(c * (b + 1) / 16);
            chan565[b][0][c] = (uint16_t)(v << 11);
            chan565[b][1][c] = (uint16_t)(((v << 1) | (v >> 4)) << 5);
            chan565[b][2][c] = (uint16_t)v;
        }
    for (int c = 0; c < 0x8000; c++)
        lut565[c] = (uint16_t)(chan565[15][0][c & 31] | chan565[15][1][(c >> 5) & 31] | chan565[15][2][(c >> 10) & 31]);
}

// VMAIN bits 2-3: address translation for 2/4/8 bpp tile uploads
uint16_t SNESPPU::remapVRAM(uint16_t a) const
{
    switch ((r.vmain >> 2) & 3) {
    case 1: return (a & 0xFF00) | ((a & 0x001F) << 3) | ((a >> 5) & 7);
    case 2: return (a & 0xFE00) | ((a & 0x003F) << 3) | ((a >> 6) & 7);
    case 3: return (a & 0xFC00) | ((a & 0x007F) << 3) | ((a >> 7) & 7);
    }
    return a;
}

void SNESPPU::vramIncrement(bool high)
{
    if (high != ((r.vmain & 0x80) != 0)) return;
    static const uint16_t step[4] = { 1, 32, 128, 128 };
    r.vramAddr += step[r.vmain & 3];
}

static inline int16_t sext13(int v) { return (int16_t)((int16_t)(v << 3) >> 3); }

void SNESPPU::write(uint16_t reg, uint8_t v)
{
    reg &= 0x3F;
    switch (reg) {
    case 0x00: r.inidisp = v; break;
    case 0x01: if (r.obsel != v) objIndexDirty = true; r.obsel = v; break;
    case 0x02: r.oamReload = (r.oamReload & 0x200) | (v << 1); r.oamAddr = r.oamReload; break;
    case 0x03: r.oamReload = (r.oamReload & 0x1FE) | ((v & 1) << 9); r.oamPriority = (v & 0x80) != 0;
               r.oamAddr = r.oamReload; break;
    case 0x04: // OAMDATA: low table in pairs, high table byte by byte
        if (r.oamAddr >= 0x200) {
            uint8_t& o = oam[0x200 | (r.oamAddr & 0x1F)];
            if (o != v) { o = v; objIndexDirty = true; }
        }
        else if (!(r.oamAddr & 1)) r.oamLatch = v;
        else {
            if (oam[r.oamAddr - 1] != r.oamLatch || oam[r.oamAddr] != v) objIndexDirty = true;
            oam[r.oamAddr - 1] = r.oamLatch; oam[r.oamAddr] = v;
        }
        r.oamAddr = (r.oamAddr + 1) & 0x3FF;
        break;
    case 0x05: r.bgmode = v; break;
    case 0x06: r.mosaic = v; break;
    case 0x07: case 0x08: case 0x09: case 0x0A: r.bgsc[reg - 7] = v; break;
    case 0x0B: r.bgnba[0] = v; break;
    case 0x0C: r.bgnba[1] = v; break;
    case 0x0D: case 0x0F: case 0x11: case 0x13: {   // BGnHOFS (BG1's is M7HOFS too)
        int n = (reg - 0x0D) >> 1;
        r.hofs[n] = (uint16_t)(((v << 8) | (r.ofsLatch & ~7) | (r.hofsLatch & 7)) & 0x3FF);
        r.ofsLatch = v; r.hofsLatch = v;
        if (n == 0) { r.m7hofs = sext13((v << 8) | r.m7Latch); r.m7Latch = v; }
        break;
    }
    case 0x0E: case 0x10: case 0x12: case 0x14: {   // BGnVOFS
        int n = (reg - 0x0E) >> 1;
        r.vofs[n] = (uint16_t)(((v << 8) | r.ofsLatch) & 0x3FF);
        r.ofsLatch = v;
        if (n == 0) { r.m7vofs = sext13((v << 8) | r.m7Latch); r.m7Latch = v; }
        break;
    }
    case 0x15: r.vmain = v; break;
    case 0x16: case 0x17:
        if (reg == 0x16) r.vramAddr = (r.vramAddr & 0xFF00) | v;
        else r.vramAddr = (r.vramAddr & 0x00FF) | (v << 8);
        r.vramPrefetch = vramWord(remapVRAM(r.vramAddr));
        break;
    case 0x18: case 0x19: {
        uint32_t a = ((remapVRAM(r.vramAddr) << 1) + (reg & 1)) & 0xFFFF;
        if (vram[a] != v) { vram[a] = v; vramVer[a >> 13]++; }
        vramIncrement(reg == 0x19);
        break;
    }
    case 0x1A: r.m7sel = v; break;
    case 0x1B: r.m7a = (int16_t)((v << 8) | r.m7Latch); r.m7Latch = v; break;
    case 0x1C: r.m7b = (int16_t)((v << 8) | r.m7Latch); r.m7Latch = v; break;
    case 0x1D: r.m7c = (int16_t)((v << 8) | r.m7Latch); r.m7Latch = v; break;
    case 0x1E: r.m7d = (int16_t)((v << 8) | r.m7Latch); r.m7Latch = v; break;
    case 0x1F: r.m7x = sext13((v << 8) | r.m7Latch); r.m7Latch = v; break;
    case 0x20: r.m7y = sext13((v << 8) | r.m7Latch); r.m7Latch = v; break;
    case 0x21: r.cgAddr = v; r.cgHigh = false; r.cgReadHigh = false; break;
    case 0x22:
        if (!r.cgHigh) r.cgLatch = v;
        else {
            uint16_t c = (uint16_t)(((v & 0x7F) << 8) | r.cgLatch);
            if (cgram[r.cgAddr] != c) { cgram[r.cgAddr] = c; cgVer[r.cgAddr >> 7]++; }
            r.cgAddr++;
        }
        r.cgHigh = !r.cgHigh;
        break;
    case 0x23: case 0x24: case 0x25: r.wsel[reg - 0x23] = v; break;
    case 0x26: case 0x27: case 0x28: case 0x29: r.wpos[reg - 0x26] = v; break;
    case 0x2A: r.wbglog = v; break;
    case 0x2B: r.wobjlog = v; break;
    case 0x2C: r.tm = v; break;
    case 0x2D: r.ts = v; break;
    case 0x2E: r.tmw = v; break;
    case 0x2F: r.tsw = v; break;
    case 0x30: r.cgwsel = v; break;
    case 0x31: r.cgadsub = v; break;
    case 0x32: {
        uint16_t i = v & 0x1F;
        if (v & 0x20) r.fixedColor = (r.fixedColor & ~0x001F) | i;
        if (v & 0x40) r.fixedColor = (r.fixedColor & ~0x03E0) | (i << 5);
        if (v & 0x80) r.fixedColor = (r.fixedColor & ~0x7C00) | (i << 10);
        break;
    }
    case 0x33: r.setini = v; break;
    }
}

uint8_t SNESPPU::read(uint16_t reg, uint8_t openBus)
{
    reg &= 0x3F;
    switch (reg) {
    case 0x34: case 0x35: case 0x36: {   // MPYL/M/H: M7A * the high byte of M7B, signed
        int32_t res = (int32_t)r.m7a * (int8_t)(r.m7b >> 8);
        return r.ppu1OpenBus = (uint8_t)(res >> ((reg - 0x34) * 8));
    }
    case 0x37: return openBus;   // SLHV: the bus latches the counters (it knows H and V)
    case 0x38: {   // OAMDATAREAD
        uint8_t v = r.oamAddr >= 0x200 ? oam[0x200 | (r.oamAddr & 0x1F)] : oam[r.oamAddr];
        r.oamAddr = (r.oamAddr + 1) & 0x3FF;
        return r.ppu1OpenBus = v;
    }
    case 0x39: {   // VMDATALREAD
        uint8_t v = r.vramPrefetch & 0xFF;
        if (!(r.vmain & 0x80)) {
            r.vramPrefetch = vramWord(remapVRAM(r.vramAddr));
            vramIncrement(false);
        }
        return r.ppu1OpenBus = v;
    }
    case 0x3A: {
        uint8_t v = r.vramPrefetch >> 8;
        if (r.vmain & 0x80) {
            r.vramPrefetch = vramWord(remapVRAM(r.vramAddr));
            vramIncrement(true);
        }
        return r.ppu1OpenBus = v;
    }
    case 0x3B: {   // CGDATAREAD
        uint8_t v = r.cgReadHigh ? (uint8_t)((cgram[r.cgAddr] >> 8) | (r.ppu2OpenBus & 0x80)) : (uint8_t)cgram[r.cgAddr];
        if (r.cgReadHigh) r.cgAddr++;
        r.cgReadHigh = !r.cgReadHigh;
        return r.ppu2OpenBus = v;
    }
    case 0x3C: { uint8_t v = r.ophctHigh ? (uint8_t)(((r.ophct >> 8) & 1) | (r.ppu2OpenBus & 0xFE)) : (uint8_t)r.ophct;
                 r.ophctHigh = !r.ophctHigh; return r.ppu2OpenBus = v; }
    case 0x3D: { uint8_t v = r.opvctHigh ? (uint8_t)(((r.opvct >> 8) & 1) | (r.ppu2OpenBus & 0xFE)) : (uint8_t)r.opvct;
                 r.opvctHigh = !r.opvctHigh; return r.ppu2OpenBus = v; }
    case 0x3E:   // STAT77: time over, range over, PPU1 version 1
        return r.ppu1OpenBus = (uint8_t)((r.timeOver ? 0x80 : 0) | (r.rangeOver ? 0x40 : 0) | (r.ppu1OpenBus & 0x10) | 0x01);
    case 0x3F: { // STAT78: PPU2 version 3, NTSC
        uint8_t v = (uint8_t)((field ? 0x80 : 0) | (r.counterLatched ? 0x40 : 0) | (r.ppu2OpenBus & 0x20) | 0x03);
        r.counterLatched = false; r.ophctHigh = r.opvctHigh = false;
        return r.ppu2OpenBus = v;
    }
    }
    return openBus;   // write-only registers
}

void SNESPPU::startVBlank()
{
    if (!forcedBlank()) r.oamAddr = r.oamReload;
}

void SNESPPU::frameStart()
{
    if (!forcedBlank()) r.timeOver = r.rangeOver = false;
    field ^= 1;
}

// ---------------------------------------------------------------- drawing

static inline uint16_t directColor(int pix, int pal)
{
    // BBGGGRRR and the tile's palette bits: 5-bit R, G, B
    int red = ((pix & 7) << 2) | ((pal & 1) << 1);
    int green = (((pix >> 3) & 7) << 2) | (pal & 2);
    int blue = (((pix >> 6) & 3) << 3) | (pal & 4);
    return (uint16_t)(red | (green << 5) | (blue << 10));
}

// The tile map entry for BG n at pixel (x, y) of the background's plane
void SNESPPU::bgTiles(TileFn fn, void* ctx) const
{
    static const int kBpp[8][4] = { { 2, 2, 2, 2 }, { 4, 4, 2, 0 }, { 4, 4, 0, 0 }, { 8, 4, 0, 0 },
                                     { 8, 2, 0, 0 }, { 4, 2, 0, 0 }, { 4, 0, 0, 0 }, { 0, 0, 0, 0 } };
    if (forcedBlank()) return;
    int mode = r.bgmode & 7;
    int lines = overscan() ? LINES_OVERSCAN : LINES;
    for (int n = 0; n < 4; n++) {
        int bpp = kBpp[mode][n];
        if (!bpp || !((r.tm | r.ts) & (1 << n))) continue;
        bool tile16 = (r.bgmode >> (4 + n)) & 1;
        int tileW = (tile16 || mode == 5 || mode == 6) ? 16 : 8, tileH = tile16 ? 16 : 8;
        uint16_t chrBase = (uint16_t)(((r.bgnba[n >> 1] >> ((n & 1) * 4)) & 0x0F) << 12);
        for (int y = 0; y < lines + 8; y += 8)
            for (int x = 0; x < 256 + 8; x += 8) {
                int X = (x + r.hofs[n]) & 0x3FF, Y = (y + r.vofs[n]) & 0x3FF;
                uint16_t e = mapEntry(n, X, Y);
                int tile = e & 0x3FF;
                if ((X & (tileW - 1)) >= 8) tile += (e & 0x4000) ? 0 : 1;
                else if (tileW == 16 && (e & 0x4000)) tile += 1;
                if ((Y & (tileH - 1)) >= 8) tile += (e & 0x8000) ? 0 : 16;
                else if (tileH == 16 && (e & 0x8000)) tile += 16;
                tile &= 0x3FF;
                uint8_t px[64];
                for (int row = 0; row < 8; row++) {
                    uint16_t a = (uint16_t)(chrBase + tile * bpp * 4 + row);
                    uint16_t p01 = vramWord(a), p23 = bpp >= 4 ? vramWord(a + 8) : 0;
                    uint16_t p45 = bpp == 8 ? vramWord(a + 16) : 0, p67 = bpp == 8 ? vramWord(a + 24) : 0;
                    for (int b = 0; b < 8; b++) {
                        int s = 7 - b;
                        px[row * 8 + b] = (uint8_t)(((p01 >> s) & 1) | (((p01 >> (8 + s)) & 1) << 1)
                                                    | (((p23 >> s) & 1) << 2) | (((p23 >> (8 + s)) & 1) << 3)
                                                    | (((p45 >> s) & 1) << 4) | (((p45 >> (8 + s)) & 1) << 5)
                                                    | (((p67 >> s) & 1) << 6) | (((p67 >> (8 + s)) & 1) << 7));
                    }
                }
                fn(ctx, n, tile, bpp, px);
            }
    }
}

uint16_t SNESPPU::mapEntry(int n, int x, int y) const
{
    int mode = r.bgmode & 7;
    bool tile16 = (r.bgmode >> (4 + n)) & 1;
    bool wide = tile16 || mode == 5 || mode == 6;
    int tx = x >> (wide ? 4 : 3), ty = y >> (tile16 ? 4 : 3);
    uint8_t sc = r.bgsc[n];
    uint16_t addr = (uint16_t)((sc & 0xFC) << 8);
    addr += ((ty & 31) << 5) + (tx & 31);
    if ((sc & 1) && (tx & 32)) addr += 0x400;
    if ((sc & 2) && (ty & 32)) addr += (sc & 1) ? 0x800 : 0x400;
    return vramWord(addr);
}

// planeSpread[b]: bit 7-k of b in bit 0 of byte k (a bit plane byte,
// leftmost pixel first, spread out one pixel to a byte)
static const struct PlaneSpread {
    uint64_t t[256];
    PlaneSpread()
    {
        for (int b = 0; b < 256; b++) {
            uint64_t v = 0;
            for (int k = 0; k < 8; k++) if (b & (0x80 >> k)) v |= (uint64_t)1 << (k * 8);
            t[b] = v;
        }
    }
    uint64_t operator[](int i) const { return t[i]; }
} planeSpread;

// Pixels x0..x1-1 of the line (screen pixels: twice as many in hi-res)
void SNESPPU::renderBG(int n, int bpp, int line, int width, bool hires, int x0, int x1,
                       uint8_t* outPri, uint16_t* outCol)
{
    SnesStats::Scope stats(SnesStats::PPU_BG);
    SnesStats::count(SnesStats::BG_DRAWN);
    struct { uint8_t* pri; uint16_t* col; } L = { outPri, outCol };
    int mode = r.bgmode & 7;
    bool tile16 = (r.bgmode >> (4 + n)) & 1;
    int tileW = (tile16 || hires) ? 16 : 8, tileH = tile16 ? 16 : 8;
    uint16_t chrBase = (uint16_t)(((r.bgnba[n >> 1] >> ((n & 1) * 4)) & 0x0F) << 12);
    int tileWords = bpp * 4;
    int palBase = (bpp == 2 && mode == 0) ? n * 32 : 0;
    int palShift = bpp == 2 ? 2 : 4;
    bool direct = bpp == 8 && (r.cgwsel & 1);
    bool opt = (mode == 2 || mode == 4 || mode == 6) && n < 2;
    int hscroll = r.hofs[n], vscroll = r.vofs[n];
    if (hires) hscroll <<= 1;

    int msize = ((r.mosaic >> n) & 1) ? (r.mosaic >> 4) + 1 : 1;
    int y = line;
    if (msize > 1) y = line - ((line - 1) % msize);
    int mx = msize << (hires ? 1 : 0);

    const int xmask = hires ? 0x7FF : 0x3FF;
    // A colour for each pixel value of one tile's palette (no wrap: the
    // highest index is 127 for 2 and 4 bpp, 255 for 8 bpp)
    auto colorOf = [&](int pix, int pal) -> uint16_t {
        if (direct) return directColor(pix, pal);
        if (bpp == 8) return cgram[pix];
        return cgram[palBase + (pal << palShift) + pix];
    };
    // A tile row's 8 pixels, left to right as stored: each bit plane
    // spread to one bit of each of 8 bytes, the planes ORed together
    auto decode = [&](uint16_t addr, uint8_t* out) {
        uint16_t p01 = vramWord(addr);
        uint64_t v = planeSpread[p01 & 0xFF] | (planeSpread[p01 >> 8] << 1);
        if (bpp >= 4) {
            uint16_t p23 = vramWord(addr + 8);
            v |= (planeSpread[p23 & 0xFF] << 2) | (planeSpread[p23 >> 8] << 3);
        }
        if (bpp == 8) {
            uint16_t p45 = vramWord(addr + 16), p67 = vramWord(addr + 24);
            v |= (planeSpread[p45 & 0xFF] << 4) | (planeSpread[p45 >> 8] << 5)
               | (planeSpread[p67 & 0xFF] << 6) | (planeSpread[p67 >> 8] << 7);
        }
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
        memcpy(out, &v, 8);
#else
        for (int b = 0; b < 8; b++) out[b] = (uint8_t)(v >> (b * 8));
#endif
    };
    // The tile row under (X, Y) for map entry e: its address in VRAM
    auto rowAddr = [&](uint16_t e, int X, int Y) -> uint16_t {
        int px = X & (tileW - 1), py = Y & (tileH - 1);
        if (e & 0x4000) px = tileW - 1 - px;
        if (e & 0x8000) py = tileH - 1 - py;
        int tile = e & 0x3FF;
        if (px >= 8) tile += 1;
        if (py >= 8) tile += 16;
        tile &= 0x3FF;
        return (uint16_t)(chrBase + tile * tileWords + (py & 7));
    };

    const int bx0 = hires ? x0 * 2 : x0, bx1 = hires ? x1 * 2 : x1;
    (void)width;
    if (msize == 1 && !opt) {
        // The usual case: a run of up to 8 pixels at a time, all from the
        // same 8 pixels of one tile row (one map entry, one fetch). The
        // line's row of the tile map worked out once (as mapEntry does).
        int Y = (y + vscroll) & 0x3FF;
        const int tshift = tileW == 16 ? 4 : 3;
        const uint8_t sc = r.bgsc[n];
        const int ty = Y >> (tile16 ? 4 : 3);
        uint16_t mapRow = (uint16_t)(((sc & 0xFC) << 8) + ((ty & 31) << 5));
        if ((sc & 2) && (ty & 32)) mapRow += (sc & 1) ? 0x800 : 0x400;
        const uint16_t right = (sc & 1) ? 0x400 : 0;   // the right-hand 32 columns
        int x = bx0;
        while (x < bx1) {
            int X = (x + hscroll) & xmask;
            int run = 8 - (X & 7);
            if (run > bx1 - x) run = bx1 - x;
            int tx = X >> tshift;
            uint16_t e = vramWord((uint16_t)(mapRow + (tx & 31) + ((tx & 32) ? right : 0)));
            uint8_t pixels[8];
            decode(rowAddr(e, X, Y), pixels);
            if (e & 0x4000) std::reverse(pixels, pixels + 8);
            int pal = (e >> 10) & 7;
            uint8_t pri = (uint8_t)(1 + ((e >> 13) & 1));
            const uint8_t* src = pixels + (X & 7);
            uint8_t* dpri = L.pri + x;
            uint16_t* dcol = L.col + x;
            x += run;
            if (direct) {
                for (int k = 0; k < run; k++) {
                    int pix = src[k];
                    dpri[k] = pix ? pri : 0;
                    if (pix) dcol[k] = directColor(pix, pal);
                }
            } else {
                // (a transparent pixel's colour is never read: stored anyway)
                const uint16_t* palp = bpp == 8 ? cgram : cgram + palBase + (pal << palShift);
                for (int k = 0; k < run; k++) {
                    int pix = src[k];
                    dpri[k] = pix ? pri : 0;
                    dcol[k] = palp[pix];
                }
            }
        }
        return;
    }

    // Mosaic or offset-per-tile: pixel by pixel, the map entry and the
    // tile row kept while they stay the same
    uint32_t cacheKey = 0xFFFFFFFF, mapKey = 0xFFFFFFFF;
    uint16_t e = 0;
    uint8_t pixels[8] = {};
    int lastCol = -1;
    int hoff = 0, voff = 0;

    for (int x = bx0; x < bx1; x++) {
        int sx = msize > 1 ? x - (x % mx) : x;
        // Offset-per-tile: each 8-pixel column can take its scroll from BG3's map
        int col = (sx + (hscroll & 7)) >> 3;
        if (col != lastCol || !opt) {
            lastCol = col;
            hoff = hscroll; voff = vscroll;
            if (opt) {
                int ox = sx + (hscroll & 7);
                if (ox >= 8) {
                    uint16_t valid = (uint16_t)(0x2000 << n);
                    int lx = (ox - 8) + (r.hofs[2] & ~7);
                    uint16_t h = mapEntry(2, lx, r.vofs[2]);
                    if (mode == 4) {
                        if (h & valid) {
                            if (!(h & 0x8000)) hoff = ox + (h & ~7) - sx;
                            else voff = h;
                        }
                    } else {
                        uint16_t v = mapEntry(2, lx, r.vofs[2] + 8);
                        if (h & valid) hoff = ox + (h & ~7) - sx;
                        if (v & valid) voff = v;
                    }
                }
            }
        }
        int X = (sx + hoff) & xmask, Y = (y + voff) & 0x3FF;

        uint32_t mk = ((uint32_t)(X >> 3) << 8) | (uint32_t)(Y >> 3);   // same 8x8 cell: same entry
        if (mk != mapKey) { mapKey = mk; e = mapEntry(n, X, Y); }
        int px = X & (tileW - 1);
        if (e & 0x4000) px = tileW - 1 - px;
        uint16_t addr = rowAddr(e, X, Y);
        if (addr != cacheKey) { cacheKey = addr; decode(addr, pixels); }
        int pix = pixels[px & 7];
        if (!pix) { L.pri[x] = 0; continue; }
        L.col[x] = colorOf(pix, (e >> 10) & 7);
        L.pri[x] = (uint8_t)(1 + ((e >> 13) & 1));
    }
}

void SNESPPU::renderMode7(int line, bool extbg, int x0, int x1, LayerLine::Out o0, LayerLine::Out o1)
{
    SnesStats::Scope stats(SnesStats::PPU_MODE7);
    SnesStats::count(SnesStats::BG_DRAWN);
    auto clip = [](int v) { return (v & 0x2000) ? (v | ~1023) : (v & 1023); };
    int a = r.m7a, b = r.m7b, c = r.m7c, d = r.m7d;
    int cx = r.m7x, cy = r.m7y;
    int hofs = r.m7hofs, vofs = r.m7vofs;
    int m1 = (r.mosaic & 1) ? (r.mosaic >> 4) + 1 : 1;
    int y = line;
    if (m1 > 1) y = line - ((line - 1) % m1);
    if (r.m7sel & 2) y = 255 - y;
    int ox = ((a * clip(hofs - cx)) & ~63) + ((b * clip(vofs - cy)) & ~63) + ((b * y) & ~63) + (cx << 8);
    int oy = ((c * clip(hofs - cx)) & ~63) + ((d * clip(vofs - cy)) & ~63) + ((d * y) & ~63) + (cy << 8);
    int repeat = r.m7sel >> 6;
    bool direct = (r.cgwsel & 1) != 0;

    for (int x = x0; x < x1; x++) {
        int sx = m1 > 1 ? x - (x % m1) : x;
        if (r.m7sel & 1) sx = 255 - sx;
        int pxX = (ox + a * sx) >> 8, pxY = (oy + c * sx) >> 8;
        bool outside = ((pxX | pxY) & ~1023) != 0;
        int pix;
        if (outside && repeat == 2) pix = 0;
        else {
            int tile = (outside && repeat == 3) ? 0 : vram[((((pxY >> 3) & 127) << 7) | ((pxX >> 3) & 127)) << 1];
            pix = vram[(((tile << 6) | ((pxY & 7) << 3) | (pxX & 7)) << 1) | 1];
        }
        if (pix) { o0.pri[x] = 1; o0.col[x] = direct ? directColor(pix, 0) : cgram[pix]; }
        else o0.pri[x] = 0;
        if (extbg) {
            // BG2: the same plane, 7-bit colour, bit 7 the priority
            int p2 = pix;
            if (p2 & 0x7F) { o1.pri[x] = (uint8_t)(1 + (p2 >> 7)); o1.col[x] = cgram[p2 & 0x7F]; }
            else o1.pri[x] = 0;
        }
    }
}

// objField: OBJ interlace, the field (each line shows every other row of
// a sprite, which is half as tall on the screen); -1: not
void SNESPPU::renderOBJ(int line, int objField, int x0, int x1)
{
    SnesStats::Scope stats(SnesStats::PPU_OBJ);
    const int halve = objField >= 0 ? 1 : 0;
    static const uint8_t sizes[8][2][2] = {
        {{8, 8}, {16, 16}}, {{8, 8}, {32, 32}}, {{8, 8}, {64, 64}}, {{16, 16}, {32, 32}},
        {{16, 16}, {64, 64}}, {{32, 32}, {64, 64}}, {{16, 32}, {32, 64}}, {{16, 32}, {32, 32}},
    };
    memset(obj.pri + x0, 0, x1 - x0);
    if (objField < 0) {
        if (objIndexDirty) buildObjIndex();
        int at = (line - 1) & 0xFF;
        if (!objOnLine[at]) return;                     // no sprite on the line
        // only the flags wanted (x0 = x1), and too few sprites and slivers to set them
        if (x0 == x1 && objOnLine[at] <= 32 && objSlivers[at] <= 34) return;
    }
    int sz = r.obsel >> 5;
    uint16_t base = (uint16_t)((r.obsel & 7) << 13);
    uint16_t gap = (uint16_t)((((r.obsel >> 3) & 3) + 1) << 12);
    int first = r.oamPriority ? (r.oamAddr >> 2) & 0x7F : 0;
    int row0 = line - 1;   // a sprite's Y is the screen line it starts on, 0 the first

    // Range: the first 32 sprites on the line, from the first one
    int list[32], count = 0;
    for (int k = 0; k < 128; k++) {
        int i = (first + k) & 127;
        uint8_t hi = oam[0x200 + (i >> 2)] >> ((i & 3) * 2);
        int w = sizes[sz][hi >> 1 & 1][0], h = sizes[sz][hi >> 1 & 1][1];
        int x = oam[i * 4] | ((hi & 1) << 8);
        if (x > 256 && x + w - 1 < 512) continue;          // off the left edge
        int row = (row0 - oam[i * 4 + 1]) & 0xFF;
        if (row >= (h >> halve)) continue;
        if (count == 32) { r.rangeOver = true; break; }
        list[count++] = i;
    }
    if (!count) return;

    // Time: 34 8-pixel slivers, fetched from the last sprite found back
    int allowed[32];
    int tiles = 0;
    for (int k = count - 1; k >= 0; k--) {
        int i = list[k];
        uint8_t hi = oam[0x200 + (i >> 2)] >> ((i & 3) * 2);
        int w = sizes[sz][hi >> 1 & 1][0];
        int x = oam[i * 4] | ((hi & 1) << 8);
        if (x >= 256) x -= 512;
        allowed[k] = 0;
        for (int t = 0; t < w / 8; t++) {
            int tx = x + t * 8;
            if (tx <= -8 || tx >= 256) { allowed[k]++; continue; }   // not fetched, not counted
            if (tiles == 34) { r.timeOver = true; break; }
            tiles++;
            allowed[k]++;
        }
    }

    // Draw: the first sprite found has priority over the rest
    for (int k = 0; k < count; k++) {
        int i = list[k];
        uint8_t hi = oam[0x200 + (i >> 2)] >> ((i & 3) * 2);
        bool large = (hi >> 1) & 1;
        int w = sizes[sz][large][0], h = sizes[sz][large][1];
        int x = oam[i * 4] | ((hi & 1) << 8);
        if (x >= 256) x -= 512;
        uint8_t tileNum = oam[i * 4 + 2], attr = oam[i * 4 + 3];
        int row = (row0 - oam[i * 4 + 1]) & 0xFF;
        if (halve) row = row * 2 + objField;
        if (attr & 0x80) row = h - 1 - row;
        int pal = (attr >> 1) & 7, prio = (attr >> 4) & 3;
        bool hflip = (attr & 0x40) != 0;
        uint16_t tbase = (uint16_t)(base + ((attr & 1) ? gap : 0));
        int tilesW = w / 8;
        const uint16_t* palp = cgram + 128 + pal * 16;
        const uint8_t opri = (uint8_t)(prio + 1), omath = pal >= 4;
        for (int t = 0; t < tilesW && t < allowed[k]; t++) {
            int tx = x + t * 8;
            if (tx <= -8 || tx >= 256) continue;
            if (tx + 8 <= x0 || tx >= x1) continue;      // (outside the part drawn)
            int sc = hflip ? tilesW - 1 - t : t;
            int tn = (((tileNum >> 4) + (row >> 3)) & 0x0F) << 4 | ((tileNum + sc) & 0x0F);
            uint16_t addr = (uint16_t)((tbase + tn * 16 + (row & 7)) & 0x7FFF);
            uint16_t p01 = vramWord(addr), p23 = vramWord(addr + 8);
            if (!(p01 | p23)) continue;                  // (all 8 transparent)
            // the 8 pixels, leftmost (bit 7) first
            uint64_t v = planeSpread[p01 & 0xFF] | (planeSpread[p01 >> 8] << 1)
                       | (planeSpread[p23 & 0xFF] << 2) | (planeSpread[p23 >> 8] << 3);
            uint8_t pix[8];
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
            memcpy(pix, &v, 8);
#else
            for (int b = 0; b < 8; b++) pix[b] = (uint8_t)(v >> (b * 8));
#endif
            int b0 = std::max(0, x0 - tx), b1 = std::min(8, x1 - tx);
            for (int b = b0; b < b1; b++) {
                int sx = tx + b;
                if (obj.pri[sx]) continue;
                int c = pix[hflip ? 7 - b : b];
                if (!c) continue;
                obj.col[sx] = palp[c];
                obj.pri[sx] = opri;
                objMath[sx] = omath;
            }
        }
    }
}

// For each line (renderOBJ's row0, 0-255): how many sprites the range check
// would find on it (all of them, not stopping at 32), and their slivers the
// time check would count (the 8-pixel columns on the screen)
void SNESPPU::buildObjIndex()
{
    static const uint8_t sizes[8][2][2] = {
        {{8, 8}, {16, 16}}, {{8, 8}, {32, 32}}, {{8, 8}, {64, 64}}, {{16, 16}, {32, 32}},
        {{16, 16}, {64, 64}}, {{32, 32}, {64, 64}}, {{16, 32}, {32, 64}}, {{16, 32}, {32, 32}},
    };
    memset(objOnLine, 0, sizeof objOnLine);
    memset(objSlivers, 0, sizeof objSlivers);
    int sz = r.obsel >> 5;
    for (int i = 0; i < 128; i++) {
        uint8_t hi = oam[0x200 + (i >> 2)] >> ((i & 3) * 2);
        int w = sizes[sz][hi >> 1 & 1][0], h = sizes[sz][hi >> 1 & 1][1];
        int x = oam[i * 4] | ((hi & 1) << 8);
        if (x > 256 && x + w - 1 < 512) continue;          // off the left edge
        if (x >= 256) x -= 512;
        int slivers = 0;
        for (int t = 0; t < w / 8; t++) {
            int tx = x + t * 8;
            if (!(tx <= -8 || tx >= 256)) slivers++;
        }
        int y = oam[i * 4 + 1];
        for (int k = 0; k < h; k++) {
            int at = (y + k) & 0xFF;
            objOnLine[at]++;                                  // (at most 128)
            objSlivers[at] += (uint16_t)slivers;
        }
    }
    objIndexDirty = false;
}

// Layer 0-3 BG1-4, 4 OBJ, 5 the colour window: 1 where the window applies
// One window over x0..x1-1: 1 inside left..right (or outside, inverted)
static void fillWindow(uint8_t* m, int x0, int x1, int left, int right, bool invert)
{
    memset(m + x0, invert ? 1 : 0, x1 - x0);
    int a = std::max(left, x0), b = std::min(right, x1 - 1);
    if (a <= b) memset(m + a, invert ? 0 : 1, b - a + 1);
}

void SNESPPU::buildWindow(int layer, int x0, int x1)
{
    SnesStats::Scope stats(SnesStats::PPU_WINDOW);
    uint8_t sel = (layer < 4) ? (r.wsel[layer >> 1] >> ((layer & 1) * 4)) & 0x0F
                              : (r.wsel[2] >> ((layer - 4) * 4)) & 0x0F;
    int logic = (layer < 4) ? (r.wbglog >> (layer * 2)) & 3 : (r.wobjlog >> ((layer - 4) * 2)) & 3;
    bool e1 = sel & 2, i1 = sel & 1, e2 = sel & 8, i2 = sel & 4;
    uint8_t* m = winMask[layer];
    // The same as the last time over the whole line: still there
    WinKey key = { sel, (uint8_t)(e1 && e2 ? logic : 0), { r.wpos[0], r.wpos[1], r.wpos[2], r.wpos[3] }, true };
    if (x0 == 0 && x1 == WIDTH && winKey[layer] == key) return;
    winKey[layer].valid = x0 == 0 && x1 == WIDTH;
    if (winKey[layer].valid) winKey[layer] = key;
    if (!e1 && !e2) { memset(m + x0, 0, x1 - x0); return; }
    if (!e2) { fillWindow(m, x0, x1, r.wpos[0], r.wpos[1], i1); return; }
    if (!e1) { fillWindow(m, x0, x1, r.wpos[2], r.wpos[3], i2); return; }
    uint8_t b[WIDTH];
    fillWindow(m, x0, x1, r.wpos[0], r.wpos[1], i1);
    fillWindow(b, x0, x1, r.wpos[2], r.wpos[3], i2);
    switch (logic) {   // (bytes of 0 and 1)
    case 0: for (int x = x0; x < x1; x++) m[x] |= b[x]; break;
    case 1: for (int x = x0; x < x1; x++) m[x] &= b[x]; break;
    case 2: for (int x = x0; x < x1; x++) m[x] ^= b[x]; break;
    default: for (int x = x0; x < x1; x++) m[x] = (uint8_t)(m[x] == b[x]); break;
    }
}

namespace {
// Each layer's place in the mode's front-to-back order (higher = in front):
// [mode][layer 0-3 BG1-4][priority 0/1], and the sprites' [priority 0-3]
struct Order { uint8_t bg[4][2]; uint8_t obj[4]; };
const Order ORDER_MODE0 = {{{8, 11}, {7, 10}, {2, 5}, {1, 4}}, {3, 6, 9, 12}};
const Order ORDER_MODE1 = {{{6, 9}, {5, 8}, {1, 3}, {0, 0}}, {2, 4, 7, 10}};
const Order ORDER_MODE1_BG3 = {{{5, 8}, {4, 7}, {1, 10}, {0, 0}}, {2, 3, 6, 9}};
const Order ORDER_MODE2 = {{{3, 7}, {1, 5}, {0, 0}, {0, 0}}, {2, 4, 6, 8}};
const Order ORDER_MODE6 = {{{2, 5}, {0, 0}, {0, 0}, {0, 0}}, {1, 3, 4, 6}};
const Order ORDER_MODE7 = {{{3, 3}, {1, 5}, {0, 0}, {0, 0}}, {2, 4, 6, 7}};

// Colour math on all three 5-bit channels at once (BGR555). The same
// results as channel by channel: add clamps at 31, subtract at 0, and half
// halves after (add: the 6-bit sum; subtract: the clamped difference).
inline uint16_t addColor(uint16_t a, uint16_t b, bool half)
{
    if (half) return (uint16_t)((a + b - ((a ^ b) & 0x0421)) >> 1);
    uint32_t sum = (uint32_t)a + b;
    uint32_t carry = (sum - ((a ^ b) & 0x0421)) & 0x8420;   // channels that went past 31
    return (uint16_t)((sum - carry) | (carry - (carry >> 5)));
}
inline uint16_t subColor(uint16_t a, uint16_t b, bool half)
{
    uint32_t diff = (uint32_t)a - b + 0x8420;
    uint32_t borrow = (diff - ((a ^ b) & 0x8420)) & 0x8420;  // channels that stayed at 0 or above
    uint16_t d = (uint16_t)((diff - borrow) & (borrow - (borrow >> 5)));
    return half ? (uint16_t)((d & 0x7BDE) >> 1) : d;
}
inline uint16_t average(uint16_t a, uint16_t b)
{
    return (uint16_t)(((a & 0x7BDE) >> 1) + ((b & 0x7BDE) >> 1) + (a & b & 0x0421));
}
} // namespace

bool SNESPPU::LineKey::operator==(const LineKey& o) const
{
    return valid && o.valid && ver == o.ver && memcmp(regs, o.regs, sizeof regs) == 0;
}

SNESPPU::CachedLine* SNESPPU::cachedLines(int n)
{
    if (!bgCache[n]) {
        bgCache[n].reset(new (std::nothrow) CachedLine[LINES_OVERSCAN]);
        if (!bgCache[n]) { cacheOff = true; return nullptr; }
        for (int l = 0; l < LINES_OVERSCAN; l++) bgKey[n][l].valid = false;
    }
    return bgCache[n].get();
}

// What background n's line (modes 0-6, not hi-res) is drawn from, besides
// the line itself: the registers, and the versions of the 8 KB parts of
// VRAM its tile map and characters are in and of the palette it uses
void SNESPPU::lineKey(int n, int bpp, LineKey& k) const
{
    memset(&k, 0, sizeof k);
    int mode = r.bgmode & 7;
    bool opt = (mode == 2 || mode == 4 || mode == 6) && n < 2;
    bool direct = bpp == 8 && (r.cgwsel & 1);
    uint8_t parts = 0;
    // tile map: 1 to 4 32x32 screens (2 KB each) from its base
    auto mapParts = [&](uint8_t sc) {
        uint32_t a = (uint32_t)(sc & 0xFC) << 9, size = 0x800u << ((sc & 1) + ((sc >> 1) & 1));
        for (uint32_t o = 0; o < size; o += 0x800) parts |= (uint8_t)(1 << (((a + o) & 0xFFFF) >> 13));
    };
    mapParts(r.bgsc[n]);
    if (opt) mapParts(r.bgsc[2]);
    // characters: 1024 tiles of bpp * 8 bytes from the base (wrapping)
    uint32_t chr = (uint32_t)((r.bgnba[n >> 1] >> ((n & 1) * 4)) & 0x0F) << 13;
    uint32_t chrSize = 1024u * bpp * 8;
    for (uint32_t o = 0; o < chrSize; o += 0x2000) parts |= (uint8_t)(1 << (((chr + o) & 0xFFFF) >> 13));
    uint32_t ver = 0;
    for (int i = 0; i < 8; i++) if (parts & (1 << i)) ver += vramVer[i];
    if (!direct) ver += cgVer[0] + (bpp == 8 ? cgVer[1] : 0);
    k.ver = ver;
    uint8_t* g = k.regs;
    *g++ = 1;                    // (a background line)
    *g++ = r.bgmode; *g++ = r.mosaic; *g++ = r.bgsc[n]; *g++ = r.bgnba[n >> 1];
    *g++ = (uint8_t)r.hofs[n]; *g++ = (uint8_t)(r.hofs[n] >> 8);
    *g++ = (uint8_t)r.vofs[n]; *g++ = (uint8_t)(r.vofs[n] >> 8);
    *g++ = (uint8_t)(r.cgwsel & 1);
    if (opt) {
        *g++ = r.bgsc[2];
        *g++ = (uint8_t)r.hofs[2]; *g++ = (uint8_t)(r.hofs[2] >> 8);
        *g++ = (uint8_t)r.vofs[2]; *g++ = (uint8_t)(r.vofs[2] >> 8);
    }
    k.valid = true;
}

// Mode 7's line: the matrix and scroll registers, the plane (the first
// 32 KB words of VRAM: all of it) and the palette
void SNESPPU::mode7Key(bool extbg, LineKey& k) const
{
    memset(&k, 0, sizeof k);
    uint32_t ver = 0;
    for (int i = 0; i < 8; i++) ver += vramVer[i];
    if (!(r.cgwsel & 1) || extbg) ver += cgVer[0] + cgVer[1];
    k.ver = ver;
    uint8_t* g = k.regs;
    *g++ = 7;                    // (a mode 7 line)
    const int16_t m7[8] = { r.m7a, r.m7b, r.m7c, r.m7d, r.m7x, r.m7y, r.m7hofs, r.m7vofs };
    memcpy(g, m7, sizeof m7); g += sizeof m7;
    *g++ = r.m7sel; *g++ = r.mosaic; *g++ = (uint8_t)(r.cgwsel & 1); *g++ = extbg ? 1 : 0;
    k.valid = true;
}

// A skipped line: the sprite flags as drawing it would set them (drawFields:
// each field's sprites with OBJ interlace, none in forced blank)
void SNESPPU::objFlags(int line)
{
    if (forcedBlank() || !((r.tm | r.ts) & 0x10)) return;
    int mode = r.bgmode & 7;
    bool bgInterlace = (r.setini & 1) && (mode == 5 || mode == 6);
    bool objInterlace = (r.setini & 3) == 3;
    if (!bgInterlace && !objInterlace) { renderOBJ(line, -1, 0, 0); return; }   // (x0 = x1: no pixels)
    for (int f = 0; f < 2; f++) renderOBJ(line, (r.setini & 2) ? f : -1, 0, 0);
}

void SNESPPU::renderLine(int line, uint16_t* row)
{
    SnesStats::Scope stats(SnesStats::PPU_MIX);   // (the parts below say which are theirs)
    if (skipDraw) { objFlags(line); pendRow = nullptr; return; }
    SnesStats::count(SnesStats::LINES);
    if (pendRow == row && pendLine == line && doneX > 0) {
        // (the start of the line was drawn already, before a change)
        if (doneX < WIDTH) drawFields(line, row, doneX, WIDTH);
    } else drawFields(line, row, 0, WIDTH);
    pendRow = nullptr;
}

// Whether writing v to register reg ($21xx, xx < $34) changes anything the
// picture is drawn from: an address register, the first half of a colour or
// sprite pair, or data the same as what's there doesn't
bool SNESPPU::changesPicture(uint8_t reg, uint8_t v) const
{
    switch (reg & 0x3F) {
    case 0x15: case 0x16: case 0x17: case 0x21:
        return false;
    case 0x18: return vram[(remapVRAM(r.vramAddr) << 1) & 0xFFFF] != v;
    case 0x19: return vram[((remapVRAM(r.vramAddr) << 1) + 1) & 0xFFFF] != v;
    case 0x22: return r.cgHigh && cgram[r.cgAddr] != (uint16_t)(((v & 0x7F) << 8) | r.cgLatch);
    case 0x04:
        if (r.oamPriority) return true;   // (the address moves the first sprite)
        if (r.oamAddr >= 0x200) return oam[0x200 | (r.oamAddr & 0x1F)] != v;
        if (!(r.oamAddr & 1)) return false;
        return oam[r.oamAddr - 1] != r.oamLatch || oam[r.oamAddr] != v;
    }
    return true;
}

void SNESPPU::catchUp(int h, uint8_t reg, uint8_t v)
{
    int x = h - 22;                       // (the first pixel goes out at H = 22)
    if (!pendRow || x <= doneX || skipDraw) return;
    if (!changesPicture(reg, v)) return;  // (the rest of the line looks the same either way)
    if (x > WIDTH) x = WIDTH;
    SnesStats::Scope stats(SnesStats::PPU_MIX);
    SnesStats::count(SnesStats::SEGMENTS);
    drawFields(pendLine, pendRow, doneX, x);   // only the part already sent
    doneX = x;
}

static inline uint16_t average565(uint16_t a, uint16_t b)
{
    return (uint16_t)(((a & 0xF7DE) >> 1) + ((b & 0xF7DE) >> 1) + (a & b & 0x0821));
}

// Pixels x0..x1-1 of the line, or with interlace both fields' lines averaged
void SNESPPU::drawFields(int line, uint16_t* row, int x0, int x1)
{
    int mode = r.bgmode & 7;
    bool bgInterlace = (r.setini & 1) && (mode == 5 || mode == 6);
    bool objInterlace = (r.setini & 3) == 3 && ((r.tm | r.ts) & 0x10);
    if (forcedBlank() || (!bgInterlace && !objInterlace)) { field2 = -1; drawLine(line, row, x0, x1); return; }
    field2 = 0;
    drawLine(line, row, x0, x1);
    field2 = 1;
    drawLine(line, spare2, x0, x1);
    field2 = -1;
    for (int x = x0; x < x1; x++) row[x] = average565(row[x], spare2[x]);
}

void SNESPPU::drawLine(int line, uint16_t* row, int x0, int x1)
{
    if (forcedBlank()) { memset(row + x0, 0, (x1 - x0) * 2); return; }
    int mode = r.bgmode & 7;
    bool trueHires = mode == 5 || mode == 6;
    bool hires = trueHires || (r.setini & 0x08);
    int width = trueHires ? 512 : 256;
    static const uint8_t bppTab[8][4] = {
        {2, 2, 2, 2}, {4, 4, 2, 0}, {4, 4, 0, 0}, {8, 4, 0, 0},
        {8, 2, 0, 0}, {4, 2, 0, 0}, {4, 0, 0, 0}, {0, 0, 0, 0},
    };
    bool extbg = mode == 7 && (r.setini & 0x40);
    uint8_t used = r.tm | r.ts;
    uint8_t present = 0;
    // Each background's line: where the screens read it (bg[n], or the line
    // kept from before), and whether it can be kept
    const uint8_t* lpri[4] = { bg[0].pri, bg[1].pri, bg[2].pri, bg[3].pri };
    const uint16_t* lcol[4] = { bg[0].col, bg[1].col, bg[2].col, bg[3].col };
    const int slot = line - 1;
    const bool keep = !cacheOff && x0 == 0 && x1 == WIDTH && field2 < 0 && !trueHires
                      && slot >= 0 && slot < LINES_OVERSCAN;
    if (mode == 7) {
        present = extbg ? 3 : 1;
        if (used & present) {
            CachedLine* c0 = keep ? cachedLines(0) : nullptr;
            CachedLine* c1 = keep && extbg ? cachedLines(1) : nullptr;
            if (c0 && (!extbg || c1)) {
                LineKey k;
                mode7Key(extbg, k);
                if (!(bgKey[0][slot] == k)) {
                    LayerLine::Out o0 = { c0[slot].pri, c0[slot].col };
                    LayerLine::Out o1 = { extbg ? c1[slot].pri : bg[1].pri, extbg ? c1[slot].col : bg[1].col };
                    renderMode7(line, extbg, 0, WIDTH, o0, o1);
                    bgKey[0][slot] = k;
                    bgKey[1][slot].valid = false;   // (BG2's kept line: EXTBG's now, or untouched)
                } else SnesStats::count(SnesStats::BG_KEPT);
                lpri[0] = c0[slot].pri; lcol[0] = c0[slot].col;
                if (extbg) { lpri[1] = c1[slot].pri; lcol[1] = c1[slot].col; }
            } else {
                LayerLine::Out o0 = { bg[0].pri, bg[0].col }, o1 = { bg[1].pri, bg[1].col };
                renderMode7(line, extbg, x0, x1, o0, o1);
            }
        }
    } else {
        for (int n = 0; n < 4; n++) {
            int bpp = bppTab[mode][n];
            if (!bpp) continue;
            present |= 1 << n;
            if (!(used & (1 << n))) continue;
            CachedLine* c = keep ? cachedLines(n) : nullptr;
            if (c) {
                LineKey k;
                lineKey(n, bpp, k);
                if (!(bgKey[n][slot] == k)) {
                    renderBG(n, bpp, line, width, false, 0, WIDTH, c[slot].pri, c[slot].col);
                    bgKey[n][slot] = k;
                    // (BG2's line was also mode 7's EXTBG line: that one's gone)
                    if (n == 1 && bgKey[0][slot].regs[0] == 7) bgKey[0][slot].valid = false;
                } else SnesStats::count(SnesStats::BG_KEPT);
                lpri[n] = c[slot].pri; lcol[n] = c[slot].col;
            } else
                renderBG(n, bpp, field2 >= 0 && (r.setini & 1) && trueHires ? line * 2 + field2 : line,
                         width, trueHires, x0, x1, bg[n].pri, bg[n].col);
        }
    }
    present |= 0x10;
    if (used & 0x10) renderOBJ(line, field2 >= 0 && (r.setini & 2) ? field2 : -1, x0, x1);
    uint8_t wins = r.tmw | r.tsw;
    for (int l = 0; l < 5; l++) if (wins & (1 << l)) buildWindow(l, x0, x1);
    buildWindow(5, x0, x1);

    const Order& ord = mode == 0 ? ORDER_MODE0
                     : mode == 1 ? ((r.bgmode & 0x08) ? ORDER_MODE1_BG3 : ORDER_MODE1)
                     : mode == 6 ? ORDER_MODE6
                     : mode == 7 ? ORDER_MODE7 : ORDER_MODE2;
    uint8_t mainOn = r.tm & present, subOn = r.ts & present;
    int clipMode = r.cgwsel >> 6, preventMode = (r.cgwsel >> 4) & 3;
    bool useSub = (r.cgwsel & 2) != 0;
    bool halfBit = (r.cgadsub & 0x40) != 0, subtract = (r.cgadsub & 0x80) != 0;

    // Colour window regions: never, outside, inside, always
    auto region = [](int m, bool inside) { return m == 3 || (m == 1 && !inside) || (m == 2 && inside); };
    const bool clipIn[2] = { region(clipMode, false), region(clipMode, true) };
    const bool preventIn[2] = { region(preventMode, false), region(preventMode, true) };
    // Colour math can happen on this line at all (some layer takes part
    // and it isn't prevented everywhere)
    const bool anyMath = (r.cgadsub & 0x3F) && !(preventIn[0] && preventIn[1]);
    // The sub screen only matters to hi-res and to colour math that adds it
    const bool needSub = hires || (anyMath && useSub);
    const uint16_t backdrop = cgram[0];

    // Each screen drawn layer by layer, BG1-4 then the sprites, a pixel
    // taken only over a lower z: the same front pixel as testing them one by
    // one. Its colour, z (0: the backdrop) and on the main screen its
    // layer for colour math (0-3 BG1-4, 4 sprites with palettes 4-7, 5 the
    // backdrop, 6 sprites with palettes 0-3, which never take part)
    uint16_t mcol[WIDTH], scol[WIDTH];
    uint8_t mz[WIDTH], sz[WIDTH], mlay[WIDTH];
    auto screen = [&](uint8_t on, uint8_t winOn, uint16_t* col, uint8_t* z, uint8_t* lay, int bxOff) {
        memset(z + x0, 0, x1 - x0);
        for (int n = 0; n < 4; n++) {
            if (!(on & (1 << n))) continue;
            const uint8_t* pri = lpri[n];
            const uint16_t* c = lcol[n];
            const uint8_t* win = ((winOn >> n) & 1) ? winMask[n] : nullptr;
            const uint8_t zt[3] = { 0, ord.bg[n][0], ord.bg[n][1] };
            if (trueHires) {
                for (int x = x0; x < x1; x++) {
                    int bx = x * 2 + bxOff;
                    uint8_t zz = zt[pri[bx]];
                    if (zz <= z[x] || (win && win[x])) continue;
                    z[x] = zz; col[x] = c[bx]; if (lay) lay[x] = (uint8_t)n;
                }
            } else if (win) {
                for (int x = x0; x < x1; x++) {
                    uint8_t zz = zt[pri[x]];
                    if (zz <= z[x] || win[x]) continue;
                    z[x] = zz; col[x] = c[x]; if (lay) lay[x] = (uint8_t)n;
                }
            } else if (lay) {
                for (int x = x0; x < x1; x++) {
                    uint8_t zz = zt[pri[x]];
                    if (zz <= z[x]) continue;
                    z[x] = zz; col[x] = c[x]; lay[x] = (uint8_t)n;
                }
            } else {
                for (int x = x0; x < x1; x++) {
                    uint8_t zz = zt[pri[x]];
                    if (zz <= z[x]) continue;
                    z[x] = zz; col[x] = c[x];
                }
            }
        }
        if (on & 0x10) {
            const uint8_t* win = (winOn & 0x10) ? winMask[4] : nullptr;
            const uint8_t zt[5] = { 0, ord.obj[0], ord.obj[1], ord.obj[2], ord.obj[3] };
            for (int x = x0; x < x1; x++) {
                uint8_t zz = zt[obj.pri[x]];
                if (zz <= z[x] || (win && win[x])) continue;
                z[x] = zz; col[x] = obj.col[x]; if (lay) lay[x] = objMath[x] ? 4 : 6;
            }
        }
    };
    screen(mainOn, r.tmw, mcol, mz, mlay, 1);
    if (needSub) screen(subOn, r.tsw, scol, sz, nullptr, 0);

    // BGR555 to RGB565 at this brightness
    const bool fullBright = (r.inidisp & 0x0F) == 15;
    const uint16_t (*ch)[32] = chan565[r.inidisp & 0x0F];
    auto to565 = [&](auto fullC, uint16_t c) -> uint16_t {
        if (decltype(fullC)::value) return lut565[c & 0x7FFF];
        return (uint16_t)(ch[0][c & 31] | ch[1][(c >> 5) & 31] | ch[2][(c >> 10) & 31]);
    };
    typedef std::integral_constant<bool, true> Y;
    typedef std::integral_constant<bool, false> N;

    if (!anyMath && !hires && !clipMode) {
        // No colour math, clipping or sub screen on this line: the main screen as it is
        if (fullBright) for (int x = x0; x < x1; x++) row[x] = lut565[mz[x] ? mcol[x] : backdrop];
        else for (int x = x0; x < x1; x++) row[x] = to565(N(), mz[x] ? mcol[x] : backdrop);
        return;
    }
    // Which layers take part in colour math (by the numbers above)
    bool mathOf[7];
    for (int l = 0; l < 6; l++) mathOf[l] = anyMath && ((r.cgadsub >> l) & 1);
    mathOf[6] = false;
    const uint8_t* colWin = winMask[5];
    const uint16_t fixed = r.fixedColor;
    // The loop made for each combination of hi-res, the colour window and
    // the sub screen (std::integral_constant arguments: compile-time flags)
    auto compose = [&](auto fullC, auto hiresC, auto winC, auto subC) {
        constexpr bool HIRES = decltype(hiresC)::value, WIN = decltype(winC)::value, SUB = decltype(subC)::value;
        for (int x = x0; x < x1; x++) {
            uint16_t m;
            int ml;
            if (mz[x]) { m = mcol[x]; ml = mlay[x]; } else { m = backdrop; ml = 5; }
            bool inWin = WIN && colWin[x];
            bool clip = WIN && clipIn[inWin];
            if (clip) m = 0;
            uint16_t s = fixed;
            bool subOpaque = false;
            if (SUB) {
                subOpaque = sz[x] != 0;
                if (subOpaque) s = scol[x];
                else if (HIRES) s = backdrop;   // hi-res: the sub screen shows, backdrop and all
            }
            if (mathOf[ml] && !(WIN ? preventIn[inWin] : preventIn[0])) {
                uint16_t addend;
                bool half;
                if (useSub && subOpaque) { addend = s; half = halfBit && !clip; }
                else if (useSub) { addend = fixed; half = false; }
                else { addend = fixed; half = halfBit && !clip; }
                m = subtract ? subColor(m, addend, half) : addColor(m, addend, half);
            }
            row[x] = to565(fullC, HIRES ? average(m, s) : m);
        }
    };
    auto composeAt = [&](auto hiresC, auto winC, auto subC) {
        if (fullBright) compose(Y(), hiresC, winC, subC); else compose(N(), hiresC, winC, subC);
    };
    // The colour window matters when its inside and outside differ for
    // clipping or preventing; otherwise its outside (clipIn[0], preventIn[0])
    // holds everywhere. (Clipped everywhere: the window loop too, rare.)
    const bool winMatters = !(clipIn[0] == clipIn[1] && preventIn[0] == preventIn[1]);
    if (winMatters || clipIn[0]) {
        if (hires) composeAt(Y(), Y(), Y()); else if (needSub) composeAt(N(), Y(), Y()); else composeAt(N(), Y(), N());
    } else {
        if (hires) composeAt(Y(), N(), Y()); else if (needSub) composeAt(N(), N(), Y()); else composeAt(N(), N(), N());
    }
}

// (everything changed: no kept line matches any more)
void SNESPPU::forgetLines()
{
    for (int i = 0; i < 8; i++) vramVer[i]++;
    cgVer[0]++; cgVer[1]++;
    for (int n = 0; n < 4; n++)
        for (int l = 0; l < LINES_OVERSCAN; l++) bgKey[n][l].valid = false;
}

void SNESPPU::serialize(StateIO& s)
{
    if (s.loading()) { forgetLines(); objIndexDirty = true; }
    s.bytes(vram, sizeof vram);
    s.bytes(cgram, sizeof cgram);
    s.bytes(oam, sizeof oam);
    s.pod(r);
    s.pod(field);
}
