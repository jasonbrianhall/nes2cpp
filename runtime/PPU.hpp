#ifndef NES2CPP_PPU_HPP
#define NES2CPP_PPU_HPP

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

struct StateWriter;
struct StateReader;

// Frame timing in CPU cycles. Cycle 0 of a frame is the start of VBlank.
namespace Timing
{
    constexpr int CYCLES_PER_FRAME = 29781;
    constexpr double CYCLES_PER_LINE = 113.667;
    constexpr int PRERENDER = 2273;               // end of VBlank (20 lines)
    constexpr int FIRST_VISIBLE = 2387;           // pre-render line done
    inline int lineStart(int line) { return FIRST_VISIBLE + (int)(line * CYCLES_PER_LINE); }
    constexpr int DOT256 = 85;                    // CPU cycles from a line's start to dot 256 (vertical increment)
}

enum class Mirroring { Horizontal, Vertical, FourScreen, SingleLower, SingleUpper };

// Whole-frame PPU: register writes are logged with a cycle timestamp and
// replayed scanline by scanline at render time, so mid-frame scroll splits
// (status bars, sprite-0 tricks) come out right.
class PPU
{
public:
    PPU(const uint8_t* chrData, bool chrIsRam, Mirroring mirroring);

    uint8_t readRegister(uint16_t address, int cycle);
    void writeRegister(uint16_t address, uint8_t value, int cycle);
    void oamDma(const uint8_t* page);

    void startVBlank();          // call at cycle 0 of each frame
    // Render the frame that just finished, as ARGB8888 or (DOS) RGB565;
    // pass nullptr for the one you don't want.
    void render(uint32_t* frameBuffer, uint16_t* frameBuffer565 = nullptr);
    bool nmiEnabled() const { return (ctrl & 0x80) != 0; }

    // Mapper hooks
    // Logged like a scroll write: games switch it between lines (Rad Racer's
    // road is vertically mirrored below the horizon, the rest horizontally)
    void setMirroring(Mirroring m, int cycle)
    {
        if (mirroring == m) return;
        mirroring = m;
        sprite0Dirty();
        events.push_back({cycle, MIRRORING_EVENT, (uint16_t)m});
    }
    void setChr(const uint8_t* data);   // copy in an 8 KB CHR-ROM bank (CNROM)
    void setChrHalf(int half, const uint8_t* data);   // 4 KB at $0000 or $1000 (MMC1)
    // MMC2 (mapper 9): CHR is two 4 KB halves; each has an $FD and an $FE
    // bank, picked by a latch that flips when the PPU fetches tile $FD/$FE.
    void setMmc2(const uint8_t* chrRomData, size_t chrRomSize);
    // reg 0 = $B000 (left, FD), 1 = $C000 (left, FE), 2 = $D000 (right, FD), 3 = $E000 (right, FE)
    void mmc2Write(int reg, uint8_t bank, int cycle);
    // Banked CHR-ROM without latches (MMC1, CNROM): a 4 KB bank per pattern
    // table. Bank writes are logged with their cycle like scroll writes, so a
    // switch in the middle of the frame (status bars) only changes the lines
    // drawn after it.
    void setBankedChr(const uint8_t* chrRomData, size_t chrRomSize);
    void chrBankWrite(int half, uint8_t bank4k, int cycle);
    // MMC5 (mapper 5): CHR in 1 KB pages, in two sets: A ($5120-$5127) and
    // B ($5128-$512B). With 8x16 sprites, sprites use A and the background B;
    // otherwise everything uses the set written last. Logged with the cycle.
    void setPagedChr(const uint8_t* chrRomData, size_t chrRomSize);
    void chrPageWrite(bool setB, int page, uint16_t bank1k, int cycle);   // page 0-7: $0000-$1FFF
    void chrLastSet(bool setB, int cycle);
    // MMC5 nametables: $5105 picks, for each of the four tables, CIRAM A or
    // B, ExRAM, or the fill table ($5106 tile, $5107 attribute). Logged with
    // the cycle like the CHR pages, so a status bar can use other tables.
    // ExRAM is the mapper's 1 KB (it stays the Engine's); it only shows
    // while $5104 is mode 0 or 1.
    void setMmc5Nametables(uint8_t* exramData);
    void mmc5NametableMap(uint8_t map, int cycle);
    void mmc5Fill(uint8_t tile, uint8_t attribute);
    void mmc5ExramShown(bool shown) { if (exramShown != shown) { exramShown = shown; sprite0Dirty(); } }
    void mmc5ExramWritten() { sprite0Dirty(); }
    // The 8-sprites-per-line limit (on: as the console, sprites past the
    // 8th on a line aren't drawn, so they flicker in games that rotate
    // them; off: all are drawn). Only the picture changes: the game sees
    // the same thing either way (sprite overflow isn't emulated).
    void setSpriteLimit(bool on) { if (spriteLimit != on) { spriteLimit = on; drawn.valid = false; } }
    bool spriteLimitOn() const { return spriteLimit; }
    // Extended attributes ($5104 mode 1): each background tile takes its 4 KB
    // CHR bank (bits 0-5, with $5130 bits 0-1 above them) and palette (bits
    // 6-7) from the ExRAM byte at the tile's nametable offset.
    // on: mode 1; upper: $5130
    void mmc5ExGrafix(bool on, uint8_t upper, int cycle);
    // Other mappers (Mappers.cpp, MMC3 boards): each of the four nametables
    // shows a 1 KB page, 0-3 of the PPU's 4 KB of nametable RAM or
    // NT_ROM + n for 1 KB page n of the CHR ROM (Namco 163, Sunsoft-4).
    // Logged with the cycle like CHR pages.
    static constexpr uint16_t NT_ROM = 0x100;
    void setNametablePages();
    void ntPageWrite(int table, uint16_t page, int cycle);
    // Paged CHR (setPagedChr) that is partly or wholly RAM: the bytes from
    // writableFrom on can be written through $2007 (banked CHR-RAM boards,
    // TQROM's 8 KB of RAM after its ROM). data stays the Engine's.
    void setPagedChrRam(uint8_t* data, size_t size, size_t writableFrom);
    // Mapper 185's copy protection: CHR reads give $FF while disabled
    void setChrDisabled(bool off) { chrOff = off; }
    bool renderingOn() const { return (mask & 0x18) != 0; }
    uint8_t control() const { return ctrl; }
    uint16_t vramAddress() const { return v; }       // the recorder's data log
    uint8_t oamAddress() const { return oamAddr; }
    bool secondWrite() const { return w; }          // $2005/$2006: the next write is the second
    Mirroring mirroringMode() const { return mirroring; }

    // Zapper light sensor aimed at picture pixel (x, y), at this CPU cycle
    // of the frame
    bool lightAt(int x, int y, int cycle);

    // Recorder (make trace): which CHR ROM tiles get drawn, as background
    // (kind 1) or sprite (2), and the colors of the last palette used.
    // Off (empty) in converted games.
    struct TileUse { uint8_t kind; uint8_t colors[4]; };
    void trackTiles() { if (!chrIsRam && tileUse.empty()) tileUse.assign((chrRom ? chrRomSize : sizeof(chr)) / 16, TileUse{0, {0, 0, 0, 0}}); }
    std::vector<TileUse> tileUse;
    std::vector<uint32_t> tilesChanged;    // indices changed since the caller last cleared it

    // Save states
    void saveState(StateWriter& out) const;
    void loadState(StateReader& in);

private:
    struct Event { int cycle; uint16_t reg; uint16_t value; };
    // MMC2 CHR banks: bank[half * 2 + latch], latch 0 = $FD, 1 = $FE
    struct Mmc2 { uint8_t bank[4]; uint8_t latch[2]; };
    // MMC5 CHR pages (1 KB units into the CHR ROM)
    struct Mmc5 { uint16_t a[8], b[8]; bool lastB; uint8_t nt; uint8_t ex; };   // nt: $5105; ex: see mmc5ExGrafix
    struct ScrollState { uint16_t v, t; uint8_t x; bool w; uint8_t ctrl, mask; Mmc2 mmc2; Mmc5 mmc5; Mirroring mirroring; uint16_t ntPage[4]; };
    static constexpr uint16_t MIRRORING_EVENT = 0x4020;   // Event.reg for a mirroring change
    static constexpr uint16_t NT_PAGE_EVENT = 0x4021;     // ... nametable page (+ table 0-3)
    // Palette write: Event.reg = PALETTE_EVENT + entry (0-31, after mirroring),
    // Event.value = old value << 8 | new value. The old value lets the
    // renderer work back from the palette now to the one the frame started
    // with, so save states need nothing new.
    static constexpr uint16_t PALETTE_EVENT = 0x4040;

    uint8_t chr[0x2000];
    bool chrIsRam;
    const uint8_t* chrRom = nullptr;     // MMC2: the whole CHR ROM (else nullptr)
    size_t chrRomSize = 0;
    bool chrLatched = false;             // MMC2's $FD/$FE latches are live
    bool chrPaged = false;               // MMC5 1 KB pages
    Mmc5 mmc5{};                         // MMC5 pages now (CPU side)
    bool ntMmc5 = false;                 // MMC5 nametable slots (mmc5.nt) instead of `mirroring`
    uint8_t* exram = nullptr;            // MMC5 ExRAM (the Engine's)
    bool exramShown = true;              // $5104 mode 0/1: ExRAM can be a nametable
    uint8_t fillNt[0x400] = {0};         // MMC5 fill-mode table
    uint8_t zeroNt[0x400] = {0};         // ExRAM in modes 2/3 reads as 0 here
    bool ntPaged = false;                // ntPage slots instead of `mirroring` (setNametablePages)
    uint16_t ntPage[4] = {0, 0, 1, 1};   // pages now (CPU side)
    const uint8_t* chrWritable = nullptr; // paged CHR: writable from here (setPagedChrRam)
    uint32_t chrRamVersion = 0;          // ... counts writes there, for the frame cache
    bool chrOff = false;
    const uint8_t* pageTable(uint16_t page) const
    {
        if (page < NT_ROM) return vram + (page & 3) * 0x400;
        return chrRom + ((size_t)(page - NT_ROM) * 0x400) % chrRomSize;
    }
    // The 1 KB a nametable (0-3) shows for an MMC5 map
    uint8_t* mmc5Table(uint8_t map, int table)
    {
        switch ((map >> (table * 2)) & 3)
        {
        case 0: return vram;
        case 1: return vram + 0x400;
        case 2: return exramShown ? exram : zeroNt;
        default: return fillNt;
        }
    }
    const uint8_t* mmc5Table(uint8_t map, int table) const { return const_cast<PPU*>(this)->mmc5Table(map, table); }
    // Nametable byte at $2000-$2FFF (any mapper), for reading / writing
    const uint8_t* ntPtr(uint16_t address, uint8_t map) const
    {
        if (ntMmc5) return mmc5Table(map, (address >> 10) & 3) + (address & 0x3ff);
        if (ntPaged) return pageTable(ntPage[(address >> 10) & 3]) + (address & 0x3ff);
        return &vram[nametableIndex(address, mirroring)];
    }
    // ... as the picture shows it at some point of the frame
    const uint8_t* ntPtr(uint16_t address, const ScrollState& s) const
    {
        if (ntMmc5) return mmc5Table(s.mmc5.nt, (address >> 10) & 3) + (address & 0x3ff);
        if (ntPaged) return pageTable(s.ntPage[(address >> 10) & 3]) + (address & 0x3ff);
        return &vram[nametableIndex(address, s.mirroring)];
    }
    // Pattern byte address for a fetch with MMC5 pages
    const uint8_t* pagePtr(const Mmc5& m, uint8_t ctrlNow, bool sprite, uint16_t address) const
    {
        bool useB = (ctrlNow & 0x20) ? !sprite : m.lastB;
        uint16_t page = (useB ? m.b : m.a)[(address >> 10) & 7];
        return chrRom + ((size_t)page * 0x400) % chrRomSize + (address & 0x3ff);
    }
    // ExGrafix tile: pattern row and palette base for the tile at nametable
    // offset ntOffset (0-$3BF)
    const uint8_t* exPattern(const Mmc5& m, int ntOffset, uint8_t tile, int fineY, uint32_t& palBase) const
    {
        uint8_t e = exram[ntOffset & 0x3ff];
        size_t bank = (size_t)(e & 0x3f) | ((size_t)((m.ex >> 1) & 3) << 6);
        palBase = (uint32_t)(e >> 6) << 2;
        return chrRom + (bank * 0x1000) % chrRomSize + tile * 16 + fineY;
    }
    bool exOn(const Mmc5& m) const { return (m.ex & 1) && chrPaged && exram; }
    Mmc2 mmc2{};                         // MMC2 now (CPU side; latches as of the last frame drawn)
    // The 4 KB of CHR that pattern table `half` (0: $0000, 1: $1000) shows
    const uint8_t* chrHalf(const Mmc2& m, int half) const
    {
        if (!chrRom) return chr + half * 0x1000;
        size_t bank = m.bank[half * 2 + m.latch[half]];
        return chrRom + (bank * 0x1000) % chrRomSize;
    }
    uint8_t chrByte(uint16_t address, bool sprite = false) const
    {
        if (chrPaged) return *pagePtr(mmc5, ctrl, sprite, address);
        return chrHalf(mmc2, address >> 12)[address & 0x0fff];
    }
    static void mmc2Fetched(Mmc2& m, uint16_t address);
    void markTile(const uint8_t* pattern, int kind, int palBase, const uint8_t* pal)
    {
        size_t off;
        if (chrRom && pattern >= chrRom && pattern < chrRom + chrRomSize) off = (size_t)(pattern - chrRom);
        else if (!chrRom && pattern >= chr && pattern < chr + sizeof(chr)) off = (size_t)(pattern - chr);
        else return;
        TileUse& u = tileUse[off / 16];
        uint8_t c[4] = {pal[0], pal[palBase + 1], pal[palBase + 2], pal[palBase + 3]};
        if ((u.kind & kind) && std::memcmp(u.colors, c, 4) == 0) return;
        tilesChanged.push_back((uint32_t)(off / 16));
        u.kind |= kind;
        std::memcpy(u.colors, c, 4);
    }
    Mirroring mirroring;
    uint8_t vram[0x1000];
    uint8_t palette[32];
    uint8_t oam[256];
    uint8_t oamAddr = 0;

    uint8_t ctrl = 0, mask = 0;
    bool vblank = false;
    bool sprite0Held = false;    // last frame had a sprite-0 hit: the flag stays set until pre-render
    uint16_t v = 0, t = 0;
    uint8_t fineX = 0;
    bool w = false;
    uint8_t readBuffer = 0;

    ScrollState frameStart{};
    std::vector<Event> events;

    // pal: the palette as far as the cursor has got (palette writes are
    // logged too: StarTropics rewrites it between its scene and status bar)
    struct RenderCursor { ScrollState s; size_t ei = 0; int line = 0; uint8_t pal[32]; };
    void applyCursor(RenderCursor& cur, const Event& e) const
    {
        if (e.reg >= PALETTE_EVENT && e.reg < PALETTE_EVENT + 32) cur.pal[e.reg - PALETTE_EVENT] = (uint8_t)e.value;
        else applyEvent(cur.s, e);
    }
    // The last frame drawn: everything that went into it, and where it went.
    // When a frame has the same inputs, the picture is already in the buffer
    // (title screens, menus, pauses, text boxes) and isn't drawn again.
    struct Drawn
    {
        bool valid = false;
        uint32_t* fb = nullptr;
        uint16_t* fb565 = nullptr;
        ScrollState start{};
        std::vector<Event> events;
        uint8_t vram[0x1000], palette[32], oam[256], chr[0x2000];
        uint8_t exram[0x400], fillNt[0x400];
        bool exramShown = true;
        Mirroring mirroring{};
        const uint8_t* chrRom = nullptr;
        size_t chrRomSize = 0;
        bool chrLatched = false, chrPaged = false;
        uint32_t chrRamVersion = 0;
        uint8_t latchAfter[2] = {0, 0};   // MMC2 latches where drawing left them
    };
    Drawn drawn;
    bool spriteLimit = true;
    bool sameAsDrawn(const uint32_t* fb, const uint16_t* fb565) const;
    void rememberDrawn(uint32_t* fb, uint16_t* fb565);
    static bool sameState(const ScrollState& a, const ScrollState& b);
    static int drawStep(int cycle);
    void beginRender(RenderCursor& cur) const;
    void renderLines(RenderCursor& cur, int endLine, uint32_t* fb, uint16_t* fb565);

    // The frame in progress, drawn as far as needed for the Zapper
    uint32_t frameCounter = 0, zapperFrame = 0xffffffffu;
    RenderCursor zapperCursor;
    uint32_t zapperFrameBuffer[256 * 240];

    uint8_t readVram(uint16_t address);
    void writeVram(uint16_t address, uint8_t value);
    static uint16_t nametableIndex(uint16_t address, Mirroring m);
    uint8_t& paletteRef(uint16_t address);
    // Cycle of this frame's sprite-0 hit (-1: none): the first opaque
    // sprite-0 pixel over an opaque background pixel, from the CPU-side
    // ctrl, mask, OAM, CHR, nametables and this frame's scroll writes. Games poll $2002 thousands of times a frame
    // waiting for it, so it's cached; anything that changes those inputs
    // calls sprite0Dirty().
    int sprite0HitCycle() const;
    int computeSprite0Hit() const;
    void sprite0Dirty() { s0Valid = false; }
    mutable int s0Hit = -1;
    mutable bool s0Valid = false;
    static void applyEvent(ScrollState& s, const Event& e);
};

#endif
