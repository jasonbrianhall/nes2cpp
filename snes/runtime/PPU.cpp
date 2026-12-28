#include "PPU.hpp"
#include <algorithm>
#include <cstring>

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
    for (int b = 0; b < 16; b++)
        for (int c = 0; c < 32; c++)
            brightTab[b][c] = (uint8_t)(c * (b + 1) / 16);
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
    case 0x01: r.obsel = v; break;
    case 0x02: r.oamReload = (r.oamReload & 0x200) | (v << 1); r.oamAddr = r.oamReload; break;
    case 0x03: r.oamReload = (r.oamReload & 0x1FE) | ((v & 1) << 9); r.oamPriority = (v & 0x80) != 0;
               r.oamAddr = r.oamReload; break;
    case 0x04: // OAMDATA: low table in pairs, high table byte by byte
        if (r.oamAddr >= 0x200) oam[0x200 | (r.oamAddr & 0x1F)] = v;
        else if (!(r.oamAddr & 1)) r.oamLatch = v;
        else { oam[r.oamAddr - 1] = r.oamLatch; oam[r.oamAddr] = v; }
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
    case 0x18: vram[(remapVRAM(r.vramAddr) << 1) & 0xFFFF] = v; vramIncrement(false); break;
    case 0x19: vram[((remapVRAM(r.vramAddr) << 1) + 1) & 0xFFFF] = v; vramIncrement(true); break;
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
        else cgram[r.cgAddr++] = (uint16_t)(((v & 0x7F) << 8) | r.cgLatch);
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

void SNESPPU::renderBG(int n, int bpp, int line, int width, bool hires)
{
    LayerLine& L = bg[n];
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

    if (msize == 1 && !opt) {
        // The usual case: a run of up to 8 pixels at a time, all from the
        // same 8 pixels of one tile row (one map entry, one fetch)
        int Y = (y + vscroll) & 0x3FF;
        int x = 0;
        while (x < width) {
            int X = (x + hscroll) & xmask;
            int run = 8 - (X & 7);
            if (run > width - x) run = width - x;
            uint16_t e = mapEntry(n, X, Y);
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
                const uint16_t* palp = bpp == 8 ? cgram : cgram + palBase + (pal << palShift);
                for (int k = 0; k < run; k++) {
                    int pix = src[k];
                    dpri[k] = pix ? pri : 0;
                    if (pix) dcol[k] = palp[pix];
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

    for (int x = 0; x < width; x++) {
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

void SNESPPU::renderMode7(int line, bool extbg)
{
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

    for (int x = 0; x < 256; x++) {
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
        if (pix) { bg[0].pri[x] = 1; bg[0].col[x] = direct ? directColor(pix, 0) : cgram[pix]; }
        else bg[0].pri[x] = 0;
        if (extbg) {
            // BG2: the same plane, 7-bit colour, bit 7 the priority
            int p2 = pix;
            if (p2 & 0x7F) { bg[1].pri[x] = (uint8_t)(1 + (p2 >> 7)); bg[1].col[x] = cgram[p2 & 0x7F]; }
            else bg[1].pri[x] = 0;
        }
    }
}

// objField: OBJ interlace, the field (each line shows every other row of
// a sprite, which is half as tall on the screen); -1: not
void SNESPPU::renderOBJ(int line, int objField)
{
    const int halve = objField >= 0 ? 1 : 0;
    static const uint8_t sizes[8][2][2] = {
        {{8, 8}, {16, 16}}, {{8, 8}, {32, 32}}, {{8, 8}, {64, 64}}, {{16, 16}, {32, 32}},
        {{16, 16}, {64, 64}}, {{32, 32}, {64, 64}}, {{16, 32}, {32, 64}}, {{16, 32}, {32, 32}},
    };
    memset(obj.pri, 0, 256);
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
        for (int t = 0; t < tilesW && t < allowed[k]; t++) {
            int tx = x + t * 8;
            if (tx <= -8 || tx >= 256) continue;
            int sc = hflip ? tilesW - 1 - t : t;
            int tn = (((tileNum >> 4) + (row >> 3)) & 0x0F) << 4 | ((tileNum + sc) & 0x0F);
            uint16_t addr = (uint16_t)((tbase + tn * 16 + (row & 7)) & 0x7FFF);
            uint16_t p01 = vramWord(addr), p23 = vramWord(addr + 8);
            for (int b = 0; b < 8; b++) {
                int sx = tx + b;
                if (sx < 0 || sx >= 256 || obj.pri[sx]) continue;
                int s = hflip ? b : 7 - b;
                int v = ((p01 >> s) & 1) | (((p01 >> (s + 8)) & 1) << 1)
                      | (((p23 >> s) & 1) << 2) | (((p23 >> (s + 8)) & 1) << 3);
                if (!v) continue;
                obj.col[sx] = cgram[128 + pal * 16 + v];
                obj.pri[sx] = (uint8_t)(prio + 1);
                objMath[sx] = pal >= 4;
            }
        }
    }
}

// Layer 0-3 BG1-4, 4 OBJ, 5 the colour window: 1 where the window applies
void SNESPPU::buildWindow(int layer)
{
    uint8_t sel = (layer < 4) ? (r.wsel[layer >> 1] >> ((layer & 1) * 4)) & 0x0F
                              : (r.wsel[2] >> ((layer - 4) * 4)) & 0x0F;
    int logic = (layer < 4) ? (r.wbglog >> (layer * 2)) & 3 : (r.wobjlog >> ((layer - 4) * 2)) & 3;
    bool e1 = sel & 2, i1 = sel & 1, e2 = sel & 8, i2 = sel & 4;
    uint8_t* m = winMask[layer];
    if (!e1 && !e2) { memset(m, 0, 256); return; }
    for (int x = 0; x < 256; x++) {
        bool a = (x >= r.wpos[0] && x <= r.wpos[1]) != i1;
        bool b = (x >= r.wpos[2] && x <= r.wpos[3]) != i2;
        bool v;
        if (e1 && !e2) v = a;
        else if (e2 && !e1) v = b;
        else switch (logic) {
            case 0: v = a || b; break;
            case 1: v = a && b; break;
            case 2: v = a != b; break;
            default: v = a == b; break;
        }
        m[x] = v;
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

void SNESPPU::renderLine(int line, uint16_t* row)
{
    if (pendRow == row && pendLine == line && doneX > 0) {
        // (the start of the line was drawn already, before a change)
        if (doneX < WIDTH) {
            drawFields(line, spare);
            memcpy(row + doneX, spare + doneX, (WIDTH - doneX) * 2);
        }
    } else drawFields(line, row);
    pendRow = nullptr;
}

void SNESPPU::catchUp(int h)
{
    int x = h - 22;                       // (the first pixel goes out at H = 22)
    if (!pendRow || x <= doneX) return;
    if (x > WIDTH) x = WIDTH;
    drawFields(pendLine, spare);
    memcpy(pendRow + doneX, spare + doneX, (x - doneX) * 2);
    doneX = x;
}

static inline uint16_t average565(uint16_t a, uint16_t b)
{
    return (uint16_t)(((a & 0xF7DE) >> 1) + ((b & 0xF7DE) >> 1) + (a & b & 0x0821));
}

// The line, or with interlace both fields' lines averaged
void SNESPPU::drawFields(int line, uint16_t* row)
{
    int mode = r.bgmode & 7;
    bool bgInterlace = (r.setini & 1) && (mode == 5 || mode == 6);
    bool objInterlace = (r.setini & 3) == 3 && ((r.tm | r.ts) & 0x10);
    if (forcedBlank() || (!bgInterlace && !objInterlace)) { field2 = -1; drawLine(line, row); return; }
    field2 = 0;
    drawLine(line, row);
    field2 = 1;
    drawLine(line, spare2);
    field2 = -1;
    for (int x = 0; x < WIDTH; x++) row[x] = average565(row[x], spare2[x]);
}

void SNESPPU::drawLine(int line, uint16_t* row)
{
    if (forcedBlank()) { memset(row, 0, WIDTH * 2); return; }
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
    if (mode == 7) {
        if (used & (extbg ? 3 : 1)) renderMode7(line, extbg);
        present = extbg ? 3 : 1;
    } else {
        for (int n = 0; n < 4; n++) {
            if (!bppTab[mode][n]) continue;
            present |= 1 << n;
            if (used & (1 << n))
                renderBG(n, bppTab[mode][n], field2 >= 0 && (r.setini & 1) && trueHires ? line * 2 + field2 : line,
                         width, trueHires);
        }
    }
    present |= 0x10;
    if (used & 0x10) renderOBJ(line, field2 >= 0 && (r.setini & 2) ? field2 : -1);
    uint8_t wins = r.tmw | r.tsw;
    for (int l = 0; l < 5; l++) if (wins & (1 << l)) buildWindow(l);
    buildWindow(5);

    const Order& ord = mode == 0 ? ORDER_MODE0
                     : mode == 1 ? ((r.bgmode & 0x08) ? ORDER_MODE1_BG3 : ORDER_MODE1)
                     : mode == 6 ? ORDER_MODE6
                     : mode == 7 ? ORDER_MODE7 : ORDER_MODE2;
    uint8_t mainOn = r.tm & present, subOn = r.ts & present;
    const uint8_t* bt = brightTab[r.inidisp & 0x0F];
    int clipMode = r.cgwsel >> 6, preventMode = (r.cgwsel >> 4) & 3;
    bool useSub = (r.cgwsel & 2) != 0;
    bool halfBit = (r.cgadsub & 0x40) != 0, subtract = (r.cgadsub & 0x80) != 0;

    // The layers each screen shows, front to back order looked up once:
    // the window mask only where that screen's window is on for the layer
    struct Layer { const uint8_t* pri; const uint16_t* col; const uint8_t* win; uint8_t z[2]; int n; };
    Layer mainL[4], subL[4];
    int mainN = 0, subN = 0;
    for (int n = 0; n < 4; n++) {
        if (mainOn & (1 << n))
            mainL[mainN++] = { bg[n].pri, bg[n].col, ((r.tmw >> n) & 1) ? winMask[n] : nullptr,
                               { ord.bg[n][0], ord.bg[n][1] }, n };
        if (subOn & (1 << n))
            subL[subN++] = { bg[n].pri, bg[n].col, ((r.tsw >> n) & 1) ? winMask[n] : nullptr,
                             { ord.bg[n][0], ord.bg[n][1] }, n };
    }
    const uint8_t* mainObjWin = (r.tmw & 0x10) ? winMask[4] : nullptr;
    const uint8_t* subObjWin = (r.tsw & 0x10) ? winMask[4] : nullptr;

    // The front pixel of one screen: colour and layer (5 = backdrop)
    auto pick = [&](const Layer* L, int count, bool objOn, const uint8_t* objWin,
                    int bx, int ox, uint16_t& col, int& layer) {
        int best = 0;
        for (int k = 0; k < count; k++) {
            uint8_t p = L[k].pri[bx];
            if (!p || (L[k].win && L[k].win[ox])) continue;
            int z = L[k].z[p - 1];
            if (z > best) { best = z; col = L[k].col[bx]; layer = L[k].n; }
        }
        if (objOn) {
            uint8_t p = obj.pri[ox];
            if (p && !(objWin && objWin[ox])) {
                int z = ord.obj[p - 1];
                if (z > best) { best = z; col = obj.col[ox]; layer = 4; }
            }
        }
        return best > 0;
    };
    // Colour window regions: never, outside, inside, always
    auto region = [](int m, bool inside) { return m == 3 || (m == 1 && !inside) || (m == 2 && inside); };
    const bool clipIn[2] = { region(clipMode, false), region(clipMode, true) };
    const bool preventIn[2] = { region(preventMode, false), region(preventMode, true) };
    // BGR555 to RGB565 at this brightness, a channel at a time
    uint16_t toR[32], toG[32], toB[32];
    for (int i = 0; i < 32; i++) {
        int v = bt[i];
        toR[i] = (uint16_t)(v << 11); toG[i] = (uint16_t)(((v << 1) | (v >> 4)) << 5); toB[i] = (uint16_t)v;
    }
    const bool mainObj = (mainOn & 0x10) != 0, subObj = (subOn & 0x10) != 0;

    for (int x = 0; x < 256; x++) {
        int mbx = trueHires ? x * 2 + 1 : x, sbx = trueHires ? x * 2 : x;
        uint16_t mcol = cgram[0], scol = r.fixedColor;
        int mlayer = 5, slayer = 5;
        pick(mainL, mainN, mainObj, mainObjWin, mbx, x, mcol, mlayer);

        bool inWin = winMask[5][x];
        bool clip = clipIn[inWin];
        if (clip) mcol = 0;
        bool math = !preventIn[inWin] && ((r.cgadsub >> mlayer) & 1) && (mlayer != 4 || objMath[x]);
        // The sub screen only matters to hi-res and to colour math that adds it
        bool subOpaque = false;
        if (hires || (math && useSub)) {
            subOpaque = pick(subL, subN, subObj, subObjWin, sbx, x, scol, slayer);
            if (hires && !subOpaque) scol = cgram[0];   // hi-res: the sub screen shows, backdrop and all
        }
        if (math) {
            uint16_t addend;
            bool half;
            if (useSub && subOpaque) { addend = scol; half = halfBit && !clip; }
            else if (useSub) { addend = r.fixedColor; half = false; }
            else { addend = r.fixedColor; half = halfBit && !clip; }
            mcol = subtract ? subColor(mcol, addend, half) : addColor(mcol, addend, half);
        }
        uint16_t c = hires ? average(mcol, scol) : mcol;
        row[x] = (uint16_t)(toR[c & 31] | toG[(c >> 5) & 31] | toB[(c >> 10) & 31]);
    }
}

void SNESPPU::serialize(StateIO& s)
{
    s.bytes(vram, sizeof vram);
    s.bytes(cgram, sizeof cgram);
    s.bytes(oam, sizeof oam);
    s.pod(r);
    s.pod(field);
}
