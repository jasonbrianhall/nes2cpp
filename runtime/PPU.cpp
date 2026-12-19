#include "PPU.hpp"
#include "StateIO.hpp"

#include <algorithm>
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
    frameStart.mirroring = mirroring;
    std::memcpy(frameStart.ntPage, ntPage, sizeof(ntPage));
}

void PPU::setNametablePages()
{
    ntPaged = true;
    sprite0Dirty();
}

void PPU::ntPageWrite(int table, uint16_t page, int cycle)
{
    if (page >= NT_ROM && !chrRom) page &= 3;
    uint16_t& slot = ntPage[table & 3];
    if (slot == page) return;
    slot = page;
    sprite0Dirty();
    events.push_back({cycle, (uint16_t)(NT_PAGE_EVENT + (table & 3)), page});
}

void PPU::setPagedChrRam(uint8_t* data, size_t size, size_t writableFrom)
{
    setPagedChr(data, size);
    chrWritable = (data && writableFrom < size) ? data + writableFrom : nullptr;
}

// spread4[n]: the 4 bits of n (MSB first) as 4 bytes of 0/1, leftmost pixel
// in the lowest byte, so background tiles decode 4 pixels per 32-bit operation.
static uint32_t spread4[16];
static bool spreadReady = false;

static void initSpread()
{
    for (int n = 0; n < 16; n++)
    {
        uint8_t bytes[4];
        for (int k = 0; k < 4; k++) bytes[k] = (n >> (3 - k)) & 1;
        std::memcpy(&spread4[n], bytes, 4);
    }
    spreadReady = true;
}

// 4 background pixels: 2-bit colour, plus the palette bits where not 0
static inline uint32_t fourPixels(uint8_t lo, uint8_t hi, uint32_t palBase4)
{
    uint32_t pix = spread4[lo] | (spread4[hi] << 1);
    uint32_t opaque = (pix | (pix >> 1)) & 0x01010101u;
    return pix | (opaque * palBase4);
}

// Unaligned 4-byte store. The builtin keeps glibc's _FORTIFY_SOURCE from
// turning it into a __memcpy_chk call (two per tile, ~15,000 per frame).
static inline void store4(uint8_t* p, uint32_t value)
{
#ifdef __GNUC__
    __builtin_memcpy(p, &value, 4);
#else
    std::memcpy(p, &value, 4);
#endif
}

void PPU::setChr(const uint8_t* data)
{
    std::memcpy(chr, data, sizeof(chr));
    sprite0Dirty();
}

void PPU::setChrHalf(int half, const uint8_t* data)
{
    std::memcpy(chr + (half & 1) * 0x1000, data, 0x1000);
    sprite0Dirty();
}

void PPU::setMmc2(const uint8_t* chrRomData, size_t size)
{
    chrRom = size ? chrRomData : nullptr;
    chrRomSize = size;
    chrLatched = chrRom != nullptr;
    mmc2 = Mmc2{};
    mmc2.latch[0] = mmc2.latch[1] = 1;   // $FE after power-on
    frameStart.mmc2 = mmc2;
    sprite0Dirty();
}

// Same storage as MMC2, with both latch slots of a half holding the same
// bank and the latches never flipping.
void PPU::setBankedChr(const uint8_t* chrRomData, size_t size)
{
    chrRom = size ? chrRomData : nullptr;
    chrRomSize = size;
    chrLatched = false;
    mmc2 = Mmc2{};
    mmc2.bank[0] = mmc2.bank[1] = 0;
    mmc2.bank[2] = mmc2.bank[3] = 1;
    frameStart.mmc2 = mmc2;
    sprite0Dirty();
}

void PPU::chrBankWrite(int half, uint8_t bank, int cycle)
{
    half &= 1;
    if (mmc2.bank[half * 2] == bank && mmc2.bank[half * 2 + 1] == bank) return;
    mmc2.bank[half * 2] = mmc2.bank[half * 2 + 1] = bank;
    sprite0Dirty();
    events.push_back({cycle, (uint16_t)(0xa000 + half), bank});
}

void PPU::setPagedChr(const uint8_t* chrRomData, size_t size)
{
    chrRom = size ? chrRomData : nullptr;
    chrRomSize = size;
    chrLatched = false;
    chrPaged = chrRom != nullptr;
    mmc5 = Mmc5{};
    for (int k = 0; k < 8; k++) mmc5.a[k] = mmc5.b[k] = (uint16_t)k;
    frameStart.mmc5 = mmc5;
    sprite0Dirty();
}

void PPU::setMmc5Nametables(uint8_t* exramData)
{
    exram = exramData;
    ntMmc5 = exram != nullptr;
    mmc5.nt = frameStart.mmc5.nt = 0;
    sprite0Dirty();
}

void PPU::mmc5NametableMap(uint8_t map, int cycle)
{
    if (mmc5.nt == map) return;
    mmc5.nt = map;
    sprite0Dirty();
    events.push_back({cycle, 0x5105, map});
}

void PPU::mmc5ExGrafix(bool on, uint8_t upper, int cycle)
{
    uint8_t ex = (uint8_t)((on ? 1 : 0) | ((upper & 3) << 1));
    if (mmc5.ex == ex) return;
    mmc5.ex = ex;
    sprite0Dirty();
    events.push_back({cycle, 0x5104, ex});
}

void PPU::mmc5Fill(uint8_t tile, uint8_t attribute)
{
    uint8_t a = (uint8_t)((attribute & 3) * 0x55);
    if (fillNt[0] == tile && fillNt[0x3c0] == a) return;
    std::memset(fillNt, tile, 0x3c0);
    std::memset(fillNt + 0x3c0, a, 0x40);
    sprite0Dirty();
}

void PPU::chrPageWrite(bool setB, int page, uint16_t bank, int cycle)
{
    uint16_t& slot = (setB ? mmc5.b : mmc5.a)[page & 7];
    if (slot == bank) return;
    slot = bank;
    sprite0Dirty();
    events.push_back({cycle, (uint16_t)(0x5120 + (setB ? 8 : 0) + (page & 7)), bank});
}

void PPU::chrLastSet(bool setB, int cycle)
{
    if (mmc5.lastB == setB) return;
    mmc5.lastB = setB;
    sprite0Dirty();
    events.push_back({cycle, 0x5100, (uint16_t)setB});
}

void PPU::mmc2Write(int reg, uint8_t bank, int cycle)
{
    mmc2.bank[reg & 3] = bank;
    sprite0Dirty();
    events.push_back({cycle, (uint16_t)(0xb000 + (reg & 3) * 0x1000), bank});
}

// MMC2 latches: set after the PPU reads the high plane of tile $FD/$FE.
// Left table: exactly $0FD8/$0FE8; right table: $1FD8-$1FDF / $1FE8-$1FEF.
void PPU::mmc2Fetched(Mmc2& m, uint16_t address)
{
    if (address == 0x0fd8) m.latch[0] = 0;
    else if (address == 0x0fe8) m.latch[0] = 1;
    else if ((address & 0xfff8) == 0x1fd8) m.latch[1] = 0;
    else if ((address & 0xfff8) == 0x1fe8) m.latch[1] = 1;
}

uint16_t PPU::nametableIndex(uint16_t address, Mirroring m)
{
    address &= 0x0fff;
    int table = address / 0x400;
    int mapped;
    switch (m)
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
    if (address < 0x2000) return chrOff ? 0xff : chrRom ? chrByte(address) : chr[address];
    if (address < 0x3f00) return *ntPtr(address, mmc5.nt);
    return paletteRef(address);
}

void PPU::writeVram(uint16_t address, uint8_t value)
{
    address &= 0x3fff;
    if (address < 0x2000)
    {
        if (chrWritable)
        {
            // paged CHR-RAM: through the page the PPU sees there now
            const uint8_t* p = pagePtr(mmc5, ctrl, false, address);
            if (p >= chrWritable) { *const_cast<uint8_t*>(p) = value; chrRamVersion++; sprite0Dirty(); }
        }
        else if (chrIsRam) { chr[address] = value; sprite0Dirty(); }
    }
    else if (address < 0x3f00)
    {
        uint8_t* p = const_cast<uint8_t*>(ntPtr(address, mmc5.nt));
        if (ntPaged && ntPage[(address >> 10) & 3] >= NT_ROM) return;   // CHR ROM as a nametable
        if (p < fillNt || p >= fillNt + sizeof(fillNt)) *p = value;   // the fill table and hidden ExRAM aren't RAM
        if (p >= zeroNt && p < zeroNt + sizeof(zeroNt)) *p = 0;
        sprite0Dirty();
    }
    else paletteRef(address) = value & 0x3f;
}

int PPU::sprite0HitCycle() const
{
    if (!s0Valid)
    {
        s0Hit = computeSprite0Hit();
        s0Valid = true;
    }
    return s0Hit;
}

int PPU::computeSprite0Hit() const
{
    if ((mask & 0x18) != 0x18 || oam[0] >= 239)
        return -1;
    uint8_t tile = oam[1], attr = oam[2];

    // The hit needs an opaque background pixel under an opaque sprite pixel.
    // The background is found as renderLines draws it: the scroll replayed
    // from the frame's register writes so far (the CPU-side state after
    // that), the line's v copied from t and stepped down line by line.
    RenderCursor cur;
    beginRender(cur);
    auto stepTo = [&](int line) {
        for (; cur.line <= line; cur.line++)
        {
            if (cur.line > 0)
            {
                while (cur.ei < events.size() && events[cur.ei].cycle < Timing::lineStart(cur.line - 1) + Timing::DOT256)
                    applyEvent(cur.s, events[cur.ei++]);
            }
            if (cur.line > 0 && (cur.s.mask & 0x18))
            {
                uint16_t& vv = cur.s.v;            // vertical increment after the line before
                if ((vv & 0x7000) != 0x7000) vv += 0x1000;
                else
                {
                    vv &= ~0x7000;
                    int y = (vv & 0x03e0) >> 5;
                    if (y == 29) { y = 0; vv ^= 0x0800; }
                    else if (y == 31) y = 0;
                    else y++;
                    vv = (vv & ~0x03e0) | (y << 5);
                }
            }
            while (cur.ei < events.size() && events[cur.ei].cycle < Timing::lineStart(cur.line))
                applyEvent(cur.s, events[cur.ei++]);
            if (cur.s.mask & 0x18) cur.s.v = (cur.s.v & ~0x041f) | (cur.s.t & 0x041f);
        }
    };
    auto bgOpaque = [&](int x) {
        const ScrollState& st = cur.s;
        if (!(st.mask & 0x08) || (x < 8 && !(st.mask & 0x02))) return false;
        int px = (st.v & 0x1f) * 8 + st.x + x;            // across two nametables
        int nt = ((st.v >> 10) & 3) ^ ((px >> 8) & 1);
        int coarseX = (px >> 3) & 31, coarseY = (st.v >> 5) & 31, fineY = (st.v >> 12) & 7;
        uint8_t t = *ntPtr((uint16_t)(0x2000 + nt * 0x400 + coarseY * 32 + coarseX), st);
        uint16_t a = (uint16_t)(((st.ctrl & 0x10) ? 0x1000 : 0) + t * 16 + fineY);
        uint32_t palUnused;
        const uint8_t* p = exOn(st.mmc5) ? exPattern(st.mmc5, coarseY * 32 + coarseX, t, fineY, palUnused)
                         : chrPaged ? pagePtr(st.mmc5, st.ctrl, false, a)
                         : chrRom ? chrHalf(st.mmc2, a >> 12) + (a & 0x0fff) : &chr[a];
        int bit = 7 - (px & 7);
        return (((p[0] | p[8]) >> bit) & 1) != 0;
    };

    // The sprite's size and pattern table come from $2000 as it is on that
    // line, not as the frame left it: a game that moves the sprites to the
    // other table at its sprite 0 split (Deja Vu) would otherwise
    // never see the hit when $2002 is read after the split, and its next
    // wait for the flag to clear falls through while VBlank is still on.
    int firstOpaque = -1;   // where the sprite alone starts (if no overlap is found)
    for (int row = 0; row < 16; row++)
    {
        int line = oam[0] + 1 + row;
        if (line >= 239) break;
        stepTo(line);
        uint8_t lineCtrl = cur.s.ctrl;
        int height = (lineCtrl & 0x20) ? 16 : 8;
        if (row >= height) break;
        int r = (attr & 0x80) ? height - 1 - row : row;
        uint16_t base;
        if (height == 16)
            base = ((tile & 1) ? 0x1000 : 0) + ((tile & 0xfe) + (r >= 8 ? 1 : 0)) * 16 + (r & 7);
        else
            base = ((lineCtrl & 0x08) ? 0x1000 : 0) + tile * 16 + r;
        uint8_t bits = chrRom ? (uint8_t)(chrByte(base, true) | chrByte(base + 8, true))
                              : (uint8_t)(chr[base] | chr[base + 8]);
        if (!bits) continue;
        for (int col = 0; col < 8; col++)
        {
            int b = (attr & 0x40) ? col : 7 - col;
            if (!(bits & (1 << b))) continue;
            int x = oam[3] + col;
            if (x >= 255) break;                           // never at x = 255
            if (x < 8 && !(mask & 0x04)) continue;         // sprite clipped on the left
            int cycle = Timing::lineStart(line) + x / 3;
            if (firstOpaque < 0) firstOpaque = cycle;
            if (bgOpaque(x)) return cycle;
        }
    }
    // No overlap found: the background guess may be off (scroll or nametable
    // written later in the frame), so keep the old answer rather than leave a
    // wait loop spinning forever
    return firstOpaque;
}

uint8_t PPU::readRegister(uint16_t address, int cycle)
{
    switch (address & 7)
    {
    case 2:
    {
        uint8_t status = 0;
        if (vblank && cycle < Timing::PRERENDER) status |= 0x80;
        // The code calls this with the cycle its instruction starts on, but
        // lda $2002 reads on its last (4th) cycle: one that starts in the last
        // 3 cycles of the frame sees VBlank begin, and the NMI comes only after
        // it. Games that wait for VBlank with NMI on and an NMI handler longer
        // than VBlank (Battle Chess) get out of their wait loop only this way.
        if (cycle >= Timing::CYCLES_PER_FRAME - 3) status |= 0x80;
        // Sprite 0 hit: set from the hit until the pre-render line of the
        // next frame (games wait for it to clear to find the end of VBlank)
        if (cycle < Timing::PRERENDER) { if (sprite0Held) status |= 0x40; }
        else { int hit = sprite0HitCycle(); if (hit >= 0 && cycle >= hit) status |= 0x40; }
        // Reading doesn't clear the VBlank flag (as in WarpNES); it lasts
        // until the pre-render line. Here the NMI handler runs the moment
        // VBlank starts, so when code still running from the last frame
        // waits for VBlank (lda $2002 / bpl), the handler's own $2002 read
        // would take the flag first and that loop would never end. Super
        // Mario All-Stars' menu needs this: without it an NMI handler stays
        // running (interrupts off) and the MMC5 IRQ that splits the screen
        // for the preview picture never runs.
        w = false;
        // A wait loop reads $2002 thousands of times a frame. Only the first
        // read of a run matters to the replay (it clears w; the rest find it
        // clear), so don't log repeats.
        if (events.empty() || events.back().reg != 0x2002)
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
        sprite0Dirty();
        break;
    case 0x2001: mask = value; sprite0Dirty(); break;
    case 0x2003: oamAddr = value; break;
    case 0x2004: oam[oamAddr++] = value; sprite0Dirty(); break;
    case 0x2005:
        if (!w) { t = (t & 0xffe0) | (value >> 3); fineX = value & 7; }
        else t = (t & 0x8c1f) | ((value & 7) << 12) | ((value & 0xf8) << 2);
        w = !w;
        sprite0Dirty();       // the background under sprite 0 can move
        break;
    case 0x2006:
        if (!w) t = (t & 0x80ff) | ((value & 0x3f) << 8);
        else { t = (t & 0xff00) | value; v = t; }
        w = !w;
        sprite0Dirty();
        break;
    case 0x2007:
        if ((v & 0x3fff) >= 0x3f00)
        {
            uint8_t& entry = paletteRef(v);
            uint8_t old = entry;
            writeVram(v, value);
            if (entry != old)
                events.push_back({cycle, (uint16_t)(PALETTE_EVENT + (&entry - palette)), (uint16_t)(old << 8 | entry)});
        }
        else writeVram(v, value);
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
    sprite0Dirty();
}

void PPU::startVBlank()
{
    sprite0Held = sprite0HitCycle() >= 0;    // the frame that just ended
    // The PPU sets OAMADDR to 0 on every rendered line (dots 257-320), so a
    // value written before rendering (Hudson Hawk's reset code leaves $FF
    // there) doesn't shift the next frame's OAM DMA.
    bool rendered = (frameStart.mask & 0x18) || (mask & 0x18);
    for (const Event& e : events)
        if (e.reg == 0x2001 && (e.value & 0x18)) rendered = true;
    if (rendered) oamAddr = 0;
    frameStart = {v, t, fineX, w, ctrl, mask, mmc2, mmc5, mirroring, {ntPage[0], ntPage[1], ntPage[2], ntPage[3]}};
    events.clear();
    frameCounter++;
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
    case 0xb000: case 0xc000: case 0xd000: case 0xe000:   // MMC2 CHR bank
        s.mmc2.bank[(e.reg - 0xb000) >> 12] = e.value;
        break;
    case MIRRORING_EVENT:
        s.mirroring = (Mirroring)e.value;
        break;
    case NT_PAGE_EVENT: case NT_PAGE_EVENT + 1: case NT_PAGE_EVENT + 2: case NT_PAGE_EVENT + 3:
        s.ntPage[e.reg - NT_PAGE_EVENT] = e.value;
        break;
    case 0x5105:                                         // MMC5 nametable slots
        s.mmc5.nt = (uint8_t)e.value;
        break;
    case 0x5104:                                         // MMC5 extended attributes
        s.mmc5.ex = (uint8_t)e.value;
        break;
    case 0x5100:                                         // MMC5: set written last
        s.mmc5.lastB = e.value != 0;
        break;
    case 0x5120: case 0x5121: case 0x5122: case 0x5123: case 0x5124: case 0x5125: case 0x5126: case 0x5127:
    case 0x5128: case 0x5129: case 0x512a: case 0x512b: case 0x512c: case 0x512d: case 0x512e: case 0x512f:
        if (e.reg < 0x5128) s.mmc5.a[e.reg - 0x5120] = e.value;   // MMC5 1 KB CHR page
        else s.mmc5.b[e.reg - 0x5128] = e.value;
        break;
    case 0xa000: case 0xa001:                            // MMC1/CNROM 4 KB CHR bank
        s.mmc2.bank[(e.reg & 1) * 2] = s.mmc2.bank[(e.reg & 1) * 2 + 1] = e.value;
        break;
    }
}

// sprLo..sprHi: the columns the line's sprites cover (only read when anySprite)
template <typename Pixel>
static void composeRow(Pixel* row, const Pixel* lut, const uint8_t* bg,
                       const uint8_t* sprPix, const bool* sprBehind, bool anySprite,
                       int sprLo, int sprHi)
{
    // Background, 4 at a time: the loop overhead was as big as the lookup itself
    for (int px = 0; px < 256; px += 4)
    {
        row[px] = lut[bg[px]];
        row[px + 1] = lut[bg[px + 1]];
        row[px + 2] = lut[bg[px + 2]];
        row[px + 3] = lut[bg[px + 3]];
    }
    // Then sprites, only where they are
    if (anySprite)
        for (int px = sprLo; px <= sprHi; px++)
        {
            uint8_t sp = sprPix[px];
            if (sp && !(sprBehind[px] && bg[px])) row[px] = lut[sp & 0x1f];
        }
}

// Zapper: does the light gun pointed at (x, y) see light at this cycle?
// As in WarpNES: a bright pixel near the aim point on this frame, drawn
// within the last ~25 lines (the phosphor glow and the sensor's lag). Games
// such as Duck Hunt black out the screen, draw white boxes over the targets
// for one frame and poll $4017 while that frame is drawn.
bool PPU::lightAt(int x, int y, int cycle)
{
    if (x < 0 || y < 0 || x >= 256 || y >= 240) return false;
    if (cycle < Timing::FIRST_VISIBLE) return false;        // VBlank: nothing being drawn
    // Lines finished by now (a line's 256 dots take ~85 CPU cycles)
    int lastDrawn = -1;
    while (lastDrawn < 239 && Timing::lineStart(lastDrawn + 1) + 85 <= cycle) lastDrawn++;
    if (lastDrawn < y || lastDrawn - y > 25) return false;

    if (zapperFrame != frameCounter)
    {
        zapperFrame = frameCounter;
        beginRender(zapperCursor);
    }
    int need = std::min(lastDrawn, y + 2) + 1;
    if (zapperCursor.line < need) renderLines(zapperCursor, need, zapperFrameBuffer, nullptr);

    for (int dy = -2; dy <= 2; dy++)
    {
        int yy = y + dy;
        if (yy < 0 || yy > lastDrawn || yy >= zapperCursor.line) continue;
        for (int dx = -2; dx <= 2; dx++)
        {
            int xx = x + dx;
            if (xx < 0 || xx >= 256) continue;
            uint32_t c = zapperFrameBuffer[yy * 256 + xx];
            int r = (c >> 16) & 0xff, g = (c >> 8) & 0xff, b = c & 0xff;
            if ((r * 299 + g * 587 + b * 114) / 1000 >= 160) return true;
        }
    }
    return false;
}

bool PPU::sameState(const ScrollState& a, const ScrollState& b)
{
    return a.v == b.v && a.t == b.t && a.x == b.x && a.w == b.w && a.ctrl == b.ctrl && a.mask == b.mask
        && std::memcmp(&a.mmc2, &b.mmc2, sizeof(Mmc2)) == 0
        && std::memcmp(a.mmc5.a, b.mmc5.a, sizeof(a.mmc5.a)) == 0
        && std::memcmp(a.mmc5.b, b.mmc5.b, sizeof(a.mmc5.b)) == 0
        && a.mmc5.lastB == b.mmc5.lastB && a.mmc5.nt == b.mmc5.nt && a.mmc5.ex == b.mmc5.ex && a.mirroring == b.mirroring
        && std::memcmp(a.ntPage, b.ntPage, sizeof(a.ntPage)) == 0;
}

// When a write logged at this cycle takes effect in the picture: -1 before
// the frame (with the scroll copy beginRender does), else the number of lines
// already started (renderLines applies writes only between lines). Two writes
// with the same step draw the same, whatever their exact cycles.
int PPU::drawStep(int cycle)
{
    if (cycle < Timing::FIRST_VISIBLE - 20) return -1;
    int line = (int)((cycle - Timing::FIRST_VISIBLE) / Timing::CYCLES_PER_LINE);
    if (line < 0) line = 0;
    while (line > 0 && Timing::lineStart(line) > cycle) line--;
    while (line < 240 && Timing::lineStart(line) <= cycle) line++;
    return line;
}

// Would this frame come out the same as the one already in the buffer?
// Cheapest checks first: in a game that's moving, OAM or the register
// writes differ and this returns after a few comparisons.
bool PPU::sameAsDrawn(const uint32_t* fb, const uint16_t* fb565) const
{
    const Drawn& d = drawn;
    if (!d.valid || d.fb != fb || d.fb565 != fb565) return false;
    if (d.events.size() != events.size() || !sameState(d.start, frameStart)) return false;
    for (size_t k = 0; k < events.size(); k++)
    {
        const Event &a = d.events[k], &b = events[k];
        if (a.reg != b.reg || a.value != b.value) return false;
        // the exact cycle wobbles from frame to frame; only the line matters
        if (a.cycle != b.cycle && drawStep(a.cycle) != drawStep(b.cycle)) return false;
    }
    if (std::memcmp(d.oam, oam, sizeof(oam)) != 0 || std::memcmp(d.palette, palette, sizeof(palette)) != 0)
        return false;
    if (d.mirroring != mirroring || d.chrRom != chrRom || d.chrRomSize != chrRomSize
        || d.chrLatched != chrLatched || d.chrPaged != chrPaged)
        return false;
    if (std::memcmp(d.vram, vram, sizeof(vram)) != 0) return false;
    if (ntMmc5 && (d.exramShown != exramShown || std::memcmp(d.exram, exram, sizeof(d.exram)) != 0
                   || std::memcmp(d.fillNt, fillNt, sizeof(fillNt)) != 0))
        return false;
    if (!chrRom && std::memcmp(d.chr, chr, sizeof(chr)) != 0) return false;   // CHR-RAM / copied banks
    if (chrWritable && d.chrRamVersion != chrRamVersion) return false;        // paged CHR-RAM
    return true;
}

void PPU::rememberDrawn(uint32_t* fb, uint16_t* fb565)
{
    Drawn& d = drawn;
    d.fb = fb;
    d.fb565 = fb565;
    d.start = frameStart;
    d.events = events;
    std::memcpy(d.vram, vram, sizeof(vram));
    if (ntMmc5)
    {
        std::memcpy(d.exram, exram, sizeof(d.exram));
        std::memcpy(d.fillNt, fillNt, sizeof(fillNt));
        d.exramShown = exramShown;
    }
    std::memcpy(d.palette, palette, sizeof(palette));
    std::memcpy(d.oam, oam, sizeof(oam));
    if (!chrRom) std::memcpy(d.chr, chr, sizeof(chr));
    d.mirroring = mirroring;
    d.chrRom = chrRom;
    d.chrRomSize = chrRomSize;
    d.chrLatched = chrLatched;
    d.chrPaged = chrPaged;
    d.chrRamVersion = chrRamVersion;
    std::memcpy(d.latchAfter, mmc2.latch, sizeof(d.latchAfter));
    d.valid = true;
}

void PPU::render(uint32_t* fb, uint16_t* fb565)
{
    if (sameAsDrawn(fb, fb565))
    {
        // Already in the buffer; drawing would only have moved the MMC2
        // latches, and to the same place as last time
        if (chrRom)
        {
            std::memcpy(mmc2.latch, drawn.latchAfter, sizeof(mmc2.latch));
            sprite0Dirty();
        }
        return;
    }
    RenderCursor cursor;
    beginRender(cursor);
    renderLines(cursor, 240, fb, fb565);
    if (chrRom)
    {
        // banks written after the last line was drawn still count
        while (cursor.ei < events.size()) applyEvent(cursor.s, events[cursor.ei++]);
        std::memcpy(mmc2.latch, cursor.s.mmc2.latch, sizeof(mmc2.latch));   // where drawing left them
        sprite0Dirty();
    }
    rememberDrawn(fb, fb565);
}

void PPU::beginRender(RenderCursor& cur) const
{
    cur.s = frameStart;
    cur.ei = 0;
    cur.line = 0;
    // the palette the frame started with: undo this frame's palette writes
    std::memcpy(cur.pal, palette, sizeof(palette));
    for (size_t k = events.size(); k-- > 0;)
        if (events[k].reg >= PALETTE_EVENT && events[k].reg < PALETTE_EVENT + 32)
            cur.pal[events[k].reg - PALETTE_EVENT] = (uint8_t)(events[k].value >> 8);
    while (cur.ei < events.size() && events[cur.ei].cycle < Timing::FIRST_VISIBLE - 20)
        applyCursor(cur, events[cur.ei++]);
    if (cur.s.mask & 0x18) cur.s.v = cur.s.t;
}

// Draw lines cur.line .. endLine-1 (resumable: the Zapper draws the frame in
// progress up to the line the TV beam has reached)
void PPU::renderLines(RenderCursor& cur, int endLine, uint32_t* fb, uint16_t* fb565)
{
    ScrollState& s = cur.s;
    size_t& ei = cur.ei;
    auto applyUntil = [&](int cycle) {
        while (ei < events.size() && events[ei].cycle < cycle)
            applyCursor(cur, events[ei++]);
    };

    if (!spreadReady) initSpread();

    // Nametables as they are mirrored this frame
    // (MMC5: the slots $5105 picks, which can change between lines)
    const uint8_t* nametable[4];
    int ntMapNow = -1;
    auto pickNametables = [&]() {
        if (ntMmc5)
        {
            if (ntMapNow == s.mmc5.nt) return;
            ntMapNow = s.mmc5.nt;
            for (int k = 0; k < 4; k++) nametable[k] = mmc5Table(s.mmc5.nt, k);
        }
        else if (ntPaged)
        {
            bool same = ntMapNow >= 0;
            for (int k = 0; k < 4 && same; k++) same = nametable[k] == pageTable(s.ntPage[k]);
            if (same) return;
            ntMapNow = 0;
            for (int k = 0; k < 4; k++) nametable[k] = pageTable(s.ntPage[k]);
        }
        else if (ntMapNow != (int)s.mirroring)
        {
            ntMapNow = (int)s.mirroring;
            for (int k = 0; k < 4; k++) nametable[k] = &vram[nametableIndex((uint16_t)(0x2000 + k * 0x400), s.mirroring)];
        }
    };

    // Palette (index 0 = backdrop): cur.pal, which palette writes between
    // lines change, and the greyscale bit ($2001 bit 0): [0] colour,
    // [1] greyscale, made when first needed and again after the palette changes.
    uint32_t lutRgb[2][32];
    uint16_t lutRgb565[2][32];
    bool lutMade[2] = {false, false};
    uint8_t lutPal[32];
    std::memcpy(lutPal, cur.pal, sizeof(lutPal));
    auto makeLut = [&](int grey) {
        for (int k = 0; k < 32; k++)
        {
            uint8_t idx = (k & 3) ? cur.pal[k] : cur.pal[0];
            if (grey) idx &= 0x30;
            uint32_t c = paletteRGB[idx & 0x3f];
            lutRgb[grey][k] = 0xff000000 | c;
            lutRgb565[grey][k] = (uint16_t)(((c >> 8) & 0xf800) | ((c >> 5) & 0x07e0) | ((c >> 3) & 0x001f));
        }
        lutMade[grey] = true;
    };

    // Sprites on each line: the first 8 in OAM order whose rows cover it
    // (OAM doesn't change while a frame is drawn). Remade if the sprite
    // height changes in the middle of the frame.
    uint8_t lineSprites[240][64];
    uint8_t lineCount[240];
    int listHeight = 0;
    auto makeSpriteLists = [&](int height) {
        std::memset(lineCount, 0, sizeof(lineCount));
        const int perLine = spriteLimit ? 8 : 64;
        for (int i = 0; i < 64; i++)
        {
            int y = oam[i * 4] + 1;
            for (int r = 0; r < height; r++)
            {
                int l = y + r;
                if (l >= 240) break;
                if (lineCount[l] < perLine) lineSprites[l][lineCount[l]++] = (uint8_t)i;
            }
        }
        listHeight = height;
    };

    uint8_t bgPix[256 + 24];
    uint8_t sprPix[256];
    bool sprBehind[256];
    for (; cur.line < endLine && cur.line < 240; cur.line++)
    {
        const int line = cur.line;
        applyUntil(Timing::lineStart(line));
        pickNametables();
        bool showBg = s.mask & 0x08, showSpr = s.mask & 0x10;
        if (showBg || showSpr)
            s.v = (s.v & ~0x041f) | (s.t & 0x041f);

        int grey = s.mask & 0x01;
        if (std::memcmp(lutPal, cur.pal, sizeof(lutPal)) != 0)
        {
            std::memcpy(lutPal, cur.pal, sizeof(lutPal));
            lutMade[0] = lutMade[1] = false;
        }
        if (!lutMade[grey]) makeLut(grey);
        const uint32_t* lut = lutRgb[grey];
        const uint16_t* lut565 = lutRgb565[grey];

        // Sprites (lower OAM index wins)
        bool anySprite = false;
        int sprLo = 255, sprHi = 0;
        if (showSpr)
        {
            int height = (s.ctrl & 0x20) ? 16 : 8;
            if (height != listHeight) makeSpriteLists(height);
            if (lineCount[line])
            {
                std::memset(sprPix, 0, sizeof(sprPix));
                anySprite = true;
            }
            for (int k = 0; k < lineCount[line]; k++)
            {
                int i = lineSprites[line][k];
                int r = line - (oam[i * 4] + 1);
                uint8_t tile = oam[i * 4 + 1], attr = oam[i * 4 + 2], sx = oam[i * 4 + 3];
                if (attr & 0x80) r = height - 1 - r;
                uint16_t base;
                if (height == 16)
                    base = ((tile & 1) ? 0x1000 : 0) + ((tile & 0xfe) + (r >= 8 ? 1 : 0)) * 16 + (r & 7);
                else
                    base = ((s.ctrl & 0x08) ? 0x1000 : 0) + tile * 16 + r;
                uint8_t p0, p1;
                if (chrPaged)
                {
                    const uint8_t* pp = pagePtr(s.mmc5, s.ctrl, true, base);
                    p0 = pp[0]; p1 = pp[8];
                }
                else if (chrRom)
                {
                    const uint8_t* h = chrHalf(s.mmc2, base >> 12);
                    p0 = h[base & 0x0fff]; p1 = h[(base & 0x0fff) + 8];
                    // only tiles $FD/$FE flip the MMC2 latches
                    uint8_t fetched = (uint8_t)(base >> 4);
                    if (chrLatched && (fetched == 0xfd || fetched == 0xfe))
                        mmc2Fetched(s.mmc2, (uint16_t)(base + 8));
                }
                else { p0 = chr[base]; p1 = chr[base + 8]; }
                if (!tileUse.empty())
                    markTile(chrPaged ? pagePtr(s.mmc5, s.ctrl, true, base)
                             : chrRom ? chrHalf(s.mmc2, base >> 12) + (base & 0x0fff) : &chr[base],
                             2, 0x10 + (attr & 3) * 4, cur.pal);
                if (!(p0 | p1)) continue;
                if (sx < sprLo) sprLo = sx;
                if (sx + 7 > sprHi) sprHi = sx + 7 > 255 ? 255 : sx + 7;
                for (int col = 0; col < 8; col++)
                {
                    int px = sx + col;
                    if (px > 255) break;
                    if (sprPix[px] || (px < 8 && !(s.mask & 0x04))) continue;
                    int b = (attr & 0x40) ? col : 7 - col;
                    uint8_t pix = ((p0 >> b) & 1) | (((p1 >> b) & 1) << 1);
                    if (!pix) continue;
                    sprPix[px] = 0x10 + (attr & 3) * 4 + pix;
                    sprBehind[px] = (attr & 0x20) != 0;
                }
            }
        }

        // Background, one tile (8 pixels) at a time
        if (showBg)
        {
            uint16_t patternBase = (s.ctrl & 0x10) ? 0x1000 : 0;
            int half = patternBase >> 12;
            const uint8_t* chrBg = chrHalf(s.mmc2, half);
            int coarseY = (s.v >> 5) & 31, fineY = (s.v >> 12) & 7;
            int coarseX = s.v & 31, nt = (s.v >> 10) & 3;
            uint8_t* out = bgPix + 8 - s.x;      // bgPix[8] is screen x 0
            if (!chrLatched)
            {
                // Usual case: the pattern table can't change during the line
                // (only MMC2's latches do that), so look its four 1 KB pages up
                // once. The line only touches two nametables (nt, then nt ^ 1
                // after x wraps).
                const uint8_t* page[4];
                for (int k = 0; k < 4; k++)
                    page[k] = chrPaged ? pagePtr(s.mmc5, s.ctrl, false, (uint16_t)(patternBase + k * 0x400))
                                       : chrBg + k * 0x400;
                const uint8_t* rowOf[2] = {nametable[nt] + (coarseY << 5), nametable[nt ^ 1] + (coarseY << 5)};
                const uint8_t* attrOf[2] = {nametable[nt] + 0x3c0 + ((coarseY >> 2) << 3),
                                            nametable[nt ^ 1] + 0x3c0 + ((coarseY >> 2) << 3)};
                int shiftY = (coarseY & 2) << 1;
                int which = 0;
                const bool ex = exOn(s.mmc5);   // MMC5 extended attributes
                for (int tileIndex = 0; tileIndex < 33; tileIndex++)
                {
                    uint8_t tile = rowOf[which][coarseX];
                    uint32_t palBase;
                    const uint8_t* pattern;
                    if (ex) pattern = exPattern(s.mmc5, (coarseY << 5) | coarseX, tile, fineY, palBase);
                    else
                    {
                        pattern = page[tile >> 6] + (tile & 63) * 16 + fineY;
                        palBase = ((attrOf[which][coarseX >> 2] >> (shiftY | (coarseX & 2))) & 3) << 2;
                    }
                    uint8_t p0 = pattern[0], p1 = pattern[8];
                    if (!tileUse.empty())
                        markTile(pattern, 1, palBase, cur.pal);
                    if (p0 | p1)
                    {
                        store4(out, fourPixels(p0 >> 4, p1 >> 4, palBase));
                        store4(out + 4, fourPixels(p0 & 15, p1 & 15, palBase));
                    }
                    else
                    {
                        store4(out, 0);           // blank row: colour 0 whatever the palette
                        store4(out + 4, 0);
                    }
                    out += 8;
                    if (++coarseX == 32) { coarseX = 0; which ^= 1; }
                }
            }
            else
            {
                // MMC2: tiles $FD/$FE flip the latches, so the pattern table can
                // change in the middle of the line. 34 tiles are fetched (the
                // last one only matters for the latches).
                const uint8_t* rowOf[2] = {nametable[nt] + (coarseY << 5), nametable[nt ^ 1] + (coarseY << 5)};
                const uint8_t* attrOf[2] = {nametable[nt] + 0x3c0 + ((coarseY >> 2) << 3),
                                            nametable[nt ^ 1] + 0x3c0 + ((coarseY >> 2) << 3)};
                int shiftY = (coarseY & 2) << 1;
                int which = 0;
                for (int tileIndex = 0; tileIndex < 34; tileIndex++)
                {
                    uint8_t tile = rowOf[which][coarseX];
                    if (tileIndex < 33)
                    {
                        const uint8_t* pattern = chrPaged
                            ? pagePtr(s.mmc5, s.ctrl, false, (uint16_t)(patternBase + tile * 16 + fineY))
                            : &chrBg[tile * 16 + fineY];
                        uint8_t p0 = pattern[0], p1 = pattern[8];
                        if (!tileUse.empty())
                            markTile(pattern, 1, ((attrOf[which][coarseX >> 2] >> (shiftY | (coarseX & 2))) & 3) << 2, cur.pal);
                        if (p0 | p1)
                        {
                            uint8_t attr = attrOf[which][coarseX >> 2];
                            uint32_t palBase = ((attr >> (shiftY | (coarseX & 2))) & 3) << 2;
                            store4(out, fourPixels(p0 >> 4, p1 >> 4, palBase));
                            store4(out + 4, fourPixels(p0 & 15, p1 & 15, palBase));
                        }
                        else
                        {
                            store4(out, 0);           // blank row: colour 0 whatever the palette
                            store4(out + 4, 0);
                        }
                        out += 8;
                    }
                    if (tile == 0xfd || tile == 0xfe)
                    {
                        mmc2Fetched(s.mmc2, (uint16_t)(patternBase + tile * 16 + fineY + 8));
                        chrBg = chrHalf(s.mmc2, half);
                    }
                    if (++coarseX == 32) { coarseX = 0; which ^= 1; }
                }
            }
            if (!(s.mask & 0x02)) std::memset(bgPix + 8, 0, 8);
        }
        else
            std::memset(bgPix + 8, 0, 256);
        const uint8_t* bg = bgPix + 8;

        if (fb565)
            composeRow(fb565 + line * 256, lut565, bg, sprPix, sprBehind, anySprite, sprLo, sprHi);
        else
            composeRow(fb + line * 256, lut, bg, sprPix, sprBehind, anySprite, sprLo, sprHi);

        // Advance vertical scroll (dot 256): a $2006 write earlier in the line
        // (Rad Racer's road, timed for each line) gets this increment too
        applyUntil(Timing::lineStart(line) + Timing::DOT256);
        if (s.mask & 0x18)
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

// ---------------------------------------------------------------- save states
void PPU::saveState(StateWriter& out) const
{
    out.bytes(chr, sizeof(chr));
    out.pod(chrIsRam);
    out.pod(mirroring);
    out.bytes(vram, sizeof(vram));
    out.bytes(palette, sizeof(palette));
    out.bytes(oam, sizeof(oam));
    out.pod(oamAddr);
    out.pod(ctrl); out.pod(mask); out.pod(vblank); out.pod(sprite0Held);
    out.pod(v); out.pod(t); out.pod(fineX); out.pod(w);
    out.pod(readBuffer);
    out.pod(frameStart);
    out.pod(frameCounter);
    out.pod(mmc2);
    out.pod(mmc5);
    out.pod(ntPage);
    out.pod(chrOff);
    uint32_t count = (uint32_t)events.size();   // register writes so far this frame
    out.pod(count);
    if (count) out.bytes(events.data(), count * sizeof(Event));
}

void PPU::loadState(StateReader& in)
{
    in.bytes(chr, sizeof(chr));
    in.pod(chrIsRam);
    in.pod(mirroring);
    in.bytes(vram, sizeof(vram));
    in.bytes(palette, sizeof(palette));
    in.bytes(oam, sizeof(oam));
    in.pod(oamAddr);
    in.pod(ctrl); in.pod(mask); in.pod(vblank); in.pod(sprite0Held);
    in.pod(v); in.pod(t); in.pod(fineX); in.pod(w);
    in.pod(readBuffer);
    in.pod(frameStart);
    in.pod(frameCounter);
    in.pod(mmc2);
    in.pod(mmc5);
    in.pod(ntPage);
    in.pod(chrOff);
    uint32_t count = 0;
    in.pod(count);
    if (!in.ok || count > (uint32_t)((in.end - in.p) / sizeof(Event))) { in.ok = false; return; }
    events.resize(count);
    if (count) in.bytes(events.data(), count * sizeof(Event));
    zapperFrame = 0xffffffffu;   // the Zapper redraws this frame when it looks
    sprite0Dirty();
    drawn.valid = false;         // draw the loaded frame afresh
}
