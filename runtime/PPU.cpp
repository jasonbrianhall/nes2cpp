#include "PPU.hpp"

#include <cstring>

// 2C02 RGB palette (same values as SuperMarioBros-C, MIT licence)
static const uint32_t paletteRGB[64] = {
    0x7c7c7c, 0x0000fc, 0x0000bc, 0x4428bc, 0x940084, 0xa80020, 0xa81000, 0x881400,
    0x503000, 0x007800, 0x006800, 0x005800, 0x004058, 0x000000, 0x000000, 0x000000,
    0xbcbcbc, 0x0078f8, 0x0058f8, 0x6844fc, 0xd800cc, 0xe40058, 0xf83800, 0xe45c10,
    0xac7c00, 0x00b800, 0x00a800, 0x00a844, 0x008888, 0x000000, 0x000000, 0x000000,
    0xf8f8f8, 0x3cbcfc, 0x6888fc, 0x9878f8, 0xf878f8, 0xf85898, 0xf87858, 0xfca044,
    0xf8b800, 0xb8f818, 0x58d854, 0x58f898, 0x00e8d8, 0x787878, 0x000000, 0x000000,
    0xfcfcfc, 0xa4e4fc, 0xb8b8f8, 0xd8b8f8, 0xf8b8f8, 0xf8a4c0, 0xf0d0b0, 0xfce0a8,
    0xf8d878, 0xd8f878, 0xb8f8b8, 0xb8f8d8, 0x00fcfc, 0xf8d8f8, 0x000000, 0x000000,
};

PPU::PPU(const uint8_t* chrData, bool chrIsRam, Mirroring mirroring)
    : chrIsRam(chrIsRam), mirroring(mirroring)
{
    if (chrData)
        std::memcpy(chr, chrData, sizeof(chr));
    else
        std::memset(chr, 0, sizeof(chr));
    std::memset(vram, 0, sizeof(vram));
    std::memset(palette, 0, sizeof(palette));
    std::memset(oam, 0xff, sizeof(oam));
}

void PPU::setChr(const uint8_t* data)
{
    std::memcpy(chr, data, sizeof(chr));
}

uint16_t PPU::nametableIndex(uint16_t address) const
{
    address &= 0x0fff;
    int table = address / 0x400;
    int mapped;
    switch (mirroring)
    {
    case Mirroring::Vertical:   mapped = table & 1; break;
    case Mirroring::Horizontal: mapped = table >> 1; break;
    case Mirroring::SingleLower: mapped = 0; break;
    case Mirroring::SingleUpper: mapped = 1; break;
    default:                    mapped = table; break;
    }
    return (uint16_t)(mapped * 0x400 + (address & 0x3ff));
}

uint8_t& PPU::paletteRef(uint16_t address)
{
    address &= 0x1f;
    if ((address & 0x13) == 0x10)
        address &= ~0x10;
    return palette[address];
}

uint8_t PPU::readVram(uint16_t address)
{
    address &= 0x3fff;
    if (address < 0x2000) return chr[address];
    if (address < 0x3f00) return vram[nametableIndex(address)];
    return paletteRef(address);
}

void PPU::writeVram(uint16_t address, uint8_t value)
{
    address &= 0x3fff;
    if (address < 0x2000) { if (chrIsRam) chr[address] = value; }
    else if (address < 0x3f00) vram[nametableIndex(address)] = value;
    else paletteRef(address) = value & 0x3f;
}

int PPU::sprite0HitCycle() const
{
    if ((mask & 0x18) != 0x18 || oam[0] >= 239)
        return -1;
    int height = (ctrl & 0x20) ? 16 : 8;
    uint8_t tile = oam[1], attr = oam[2];
    for (int row = 0; row < height; row++)
    {
        int r = (attr & 0x80) ? height - 1 - row : row;
        uint16_t base;
        if (height == 16)
            base = ((tile & 1) ? 0x1000 : 0) + ((tile & 0xfe) + (r >= 8 ? 1 : 0)) * 16 + (r & 7);
        else
            base = ((ctrl & 0x08) ? 0x1000 : 0) + tile * 16 + r;
        uint8_t bits = chr[base] | chr[base + 8];
        if (bits)
        {
            int col = 0;
            for (; col < 8; col++)
            {
                int b = (attr & 0x40) ? col : 7 - col;
                if (bits & (1 << b)) break;
            }
            return Timing::lineStart(oam[0] + 1 + row) + (oam[3] + col) / 3;
        }
    }
    return -1;
}

uint8_t PPU::readRegister(uint16_t address, int cycle)
{
    switch (address & 7)
    {
    case 2:
    {
        uint8_t status = 0;
        if (vblank && cycle < Timing::PRERENDER) status |= 0x80;
        int hit = sprite0HitCycle();
        if (hit >= 0 && cycle >= hit) status |= 0x40;
        vblank = false;
        w = false;
        events.push_back({cycle, 0x2002, 0});
        return status | (readBuffer & 0x1f);
    }
    case 4:
        return oam[oamAddr];
    case 7:
    {
        uint16_t addr = v & 0x3fff;
        uint8_t result;
        if (addr < 0x3f00) { result = readBuffer; readBuffer = readVram(addr); }
        else { result = readVram(addr); readBuffer = readVram(addr - 0x1000); }
        v += (ctrl & 0x04) ? 32 : 1;
        events.push_back({cycle, 0x2007, 0});
        return result;
    }
    default:
        return 0;
    }
}

void PPU::writeRegister(uint16_t address, uint8_t value, int cycle)
{
    uint16_t reg = 0x2000 + (address & 7);
    switch (reg)
    {
    case 0x2000:
        ctrl = value;
        t = (t & 0xf3ff) | ((value & 3) << 10);
        break;
    case 0x2001: mask = value; break;
    case 0x2003: oamAddr = value; break;
    case 0x2004: oam[oamAddr++] = value; break;
    case 0x2005:
        if (!w) { t = (t & 0xffe0) | (value >> 3); fineX = value & 7; }
        else t = (t & 0x8c1f) | ((value & 7) << 12) | ((value & 0xf8) << 2);
        w = !w;
        break;
    case 0x2006:
        if (!w) t = (t & 0x80ff) | ((value & 0x3f) << 8);
        else { t = (t & 0xff00) | value; v = t; }
        w = !w;
        break;
    case 0x2007:
        writeVram(v, value);
        v += (ctrl & 0x04) ? 32 : 1;
        break;
    }
    if (reg == 0x2000 || reg == 0x2001 || reg >= 0x2005)
        events.push_back({cycle, reg, value});
}

void PPU::oamDma(const uint8_t* page)
{
    for (int i = 0; i < 256; i++)
        oam[(oamAddr + i) & 0xff] = page[i];
}

void PPU::startVBlank()
{
    frameStart = {v, t, fineX, w, ctrl, mask};
    events.clear();
    vblank = true;
}

void PPU::applyEvent(ScrollState& s, const Event& e)
{
    switch (e.reg)
    {
    case 0x2000: s.ctrl = e.value; s.t = (s.t & 0xf3ff) | ((e.value & 3) << 10); break;
    case 0x2001: s.mask = e.value; break;
    case 0x2002: s.w = false; break;
    case 0x2005:
        if (!s.w) { s.t = (s.t & 0xffe0) | (e.value >> 3); s.x = e.value & 7; }
        else s.t = (s.t & 0x8c1f) | ((e.value & 7) << 12) | ((e.value & 0xf8) << 2);
        s.w = !s.w;
        break;
    case 0x2006:
        if (!s.w) s.t = (s.t & 0x80ff) | ((e.value & 0x3f) << 8);
        else { s.t = (s.t & 0xff00) | e.value; s.v = s.t; }
        s.w = !s.w;
        break;
    case 0x2007:
        s.v += (s.ctrl & 0x04) ? 32 : 1;
        break;
    }
}

void PPU::render(uint32_t* fb)
{
    ScrollState s = frameStart;
    size_t ei = 0;
    auto applyUntil = [&](int cycle) {
        while (ei < events.size() && events[ei].cycle < cycle)
            applyEvent(s, events[ei++]);
    };

    applyUntil(Timing::FIRST_VISIBLE - 20);
    if (s.mask & 0x18) s.v = s.t;

    uint8_t bgPix[256];
    for (int line = 0; line < 240; line++)
    {
        applyUntil(Timing::lineStart(line));
        bool showBg = s.mask & 0x08, showSpr = s.mask & 0x10;
        if (showBg || showSpr)
            s.v = (s.v & ~0x041f) | (s.t & 0x041f);

        uint32_t* row = fb + line * 256;
        uint8_t backdrop = paletteRef(0) & 0x3f;

        // Background
        uint16_t patternBase = (s.ctrl & 0x10) ? 0x1000 : 0;
        int coarseY = (s.v >> 5) & 31, fineY = (s.v >> 12) & 7;
        for (int px = 0; px < 256; px++)
        {
            bgPix[px] = 0;
            if (!showBg || (px < 8 && !(s.mask & 0x02))) continue;
            int xx = px + s.x;
            int coarse = (s.v & 31) + (xx >> 3);
            int nt = (s.v >> 10) & 3;
            if (coarse >= 32) { coarse -= 32; nt ^= 1; }
            uint16_t ntBase = 0x2000 | (nt << 10);
            uint8_t tile = readVram(ntBase | (coarseY << 5) | coarse);
            uint8_t attr = readVram(ntBase | 0x3c0 | ((coarseY >> 2) << 3) | (coarse >> 2));
            int shift = ((coarseY & 2) << 1) | (coarse & 2);
            uint8_t pal = (attr >> shift) & 3;
            uint16_t addr = patternBase + tile * 16 + fineY;
            int bit = 7 - (xx & 7);
            uint8_t pix = ((chr[addr] >> bit) & 1) | (((chr[addr + 8] >> bit) & 1) << 1);
            bgPix[px] = pix ? (uint8_t)(pal * 4 + pix) : 0;
        }

        // Sprites (lower OAM index wins)
        uint8_t sprPix[256] = {0};
        bool sprBehind[256] = {false};
        if (showSpr)
        {
            int height = (s.ctrl & 0x20) ? 16 : 8;
            int count = 0;
            for (int i = 0; i < 64 && count < 8; i++)
            {
                int y = oam[i * 4] + 1;
                int r = line - y;
                if (r < 0 || r >= height) continue;
                count++;
                uint8_t tile = oam[i * 4 + 1], attr = oam[i * 4 + 2], sx = oam[i * 4 + 3];
                if (attr & 0x80) r = height - 1 - r;
                uint16_t base;
                if (height == 16)
                    base = ((tile & 1) ? 0x1000 : 0) + ((tile & 0xfe) + (r >= 8 ? 1 : 0)) * 16 + (r & 7);
                else
                    base = ((s.ctrl & 0x08) ? 0x1000 : 0) + tile * 16 + r;
                for (int col = 0; col < 8; col++)
                {
                    int px = sx + col;
                    if (px > 255) break;
                    if (sprPix[px] || (px < 8 && !(s.mask & 0x04))) continue;
                    int b = (attr & 0x40) ? col : 7 - col;
                    uint8_t pix = ((chr[base] >> b) & 1) | (((chr[base + 8] >> b) & 1) << 1);
                    if (!pix) continue;
                    sprPix[px] = 0x10 + (attr & 3) * 4 + pix;
                    sprBehind[px] = (attr & 0x20) != 0;
                }
            }
        }

        for (int px = 0; px < 256; px++)
        {
            uint8_t idx;
            if (sprPix[px] && !(sprBehind[px] && bgPix[px])) idx = paletteRef(sprPix[px]);
            else if (bgPix[px]) idx = paletteRef(bgPix[px]);
            else idx = backdrop;
            if (s.mask & 0x01) idx &= 0x30;
            row[px] = 0xff000000 | paletteRGB[idx & 0x3f];
        }

        // Advance vertical scroll
        if (showBg || showSpr)
        {
            if ((s.v & 0x7000) != 0x7000) s.v += 0x1000;
            else
            {
                s.v &= ~0x7000;
                int y = (s.v & 0x03e0) >> 5;
                if (y == 29) { y = 0; s.v ^= 0x0800; }
                else if (y == 31) y = 0;
                else y++;
                s.v = (s.v & ~0x03e0) | (y << 5);
            }
        }
    }
}
