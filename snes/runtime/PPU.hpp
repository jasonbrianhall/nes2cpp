#ifndef SNES_PPU_HPP
#define SNES_PPU_HPP

/*
 * The SNES picture processor (S-PPU1/S-PPU2): registers $2100-$213F, video
 * RAM (64 KB), palette (CGRAM, 256 BGR555 colours) and sprite table (OAM).
 *
 * Drawn a line at a time (renderLine), not dot by dot, so it stays fast
 * enough for MS-DOS. Each line:
 *   1. the backgrounds the mode has (modes 0-6: 2/4/8 bpp tiles, 8x8 or
 *      16x16, 32 or 64 tile maps, scrolling, mosaic, offset-per-tile in
 *      modes 2, 4 and 6; mode 7: the rotated and scaled plane, with EXTBG),
 *   2. the sprites (OBJ): sizes by OBSEL, the 32 sprites / 34 tiles a line
 *      limits with their $213E flags, priority rotation,
 *   3. the two windows for each layer and for colour math,
 *   4. main and sub screens by the mode's priority order (TM/TS, TMW/TSW),
 *   5. colour math (add/subtract, half, the sub screen or the fixed colour,
 *      clip to black), direct colour,
 *   6. the screen brightness.
 * Hi-res (modes 5 and 6, and pseudo hi-res) is drawn 512 wide and each
 * pair of pixels averaged into the 256-wide picture. Interlace (SETINI
 * bit 0: modes 5 and 6 then show 448 lines; bit 1: sprites in half lines)
 * is drawn both fields and each pair of lines averaged the same way.
 *
 * A line is drawn at H = 276, as the whole line at once. When the game
 * changes a register while the line is on its way out (from H = 22), the
 * part already sent is drawn first with what it had (catchUp(): the bus
 * calls it before the write), so a change in the middle of a line shows
 * from there on.
 */

#include <cstdint>
#include <cstring>
#include <memory>
#include "StateIO.hpp"

class SNESPPU
{
public:
    enum { WIDTH = 256, LINES = 224, LINES_OVERSCAN = 239 };

    void reset();
    uint8_t read(uint16_t reg, uint8_t openBus);   // $21xx
    void write(uint16_t reg, uint8_t value);

    // One visible line (1..224 or 1..239) into the 256-pixel RGB565 row.
    void renderLine(int line, uint16_t* row);
    // At the start of each line: the row renderLine will draw it into, or
    // none (a line that isn't drawn). catchUp(h, reg, v): register reg is
    // about to be written with v at dot h, so the pixels already sent take
    // what they had (drawn now, if the write changes the picture).
    void beginLine(int line, uint16_t* row) { pendLine = line; pendRow = row; doneX = 0; }
    void catchUp(int h, uint8_t reg, uint8_t v);
    bool drawing() const { return pendRow != nullptr; }
    // Frame skipping: while set, lines aren't drawn (the picture keeps the
    // last frame drawn); only what the game can see of drawing is still
    // done (the sprite overflow flags in $213E)
    void setSkipDraw(bool on) { skipDraw = on; }
    bool skippingDraw() const { return skipDraw; }
    bool overscan() const { return (r.setini & 0x04) != 0; }
    bool forcedBlank() const { return (r.inidisp & 0x80) != 0; }

    // Frame events from the bus: vblank's start (OAM address reload) and
    // the first line (sprite overflow flags cleared)
    void startVBlank();
    void frameStart();

    // H/V counter latch ($2137, or $4201 bit 7)
    void latchCounters(int h, int v) { r.ophct = h; r.opvct = v; r.counterLatched = true; }

    void serialize(StateIO& s);

    // snes2cpp (make tbl): every background tile the screen shows now (the
    // layers on the main or sub screen, modes 0-6), as its character number,
    // its bits per pixel and its 64 pixels' colour numbers, left to right and
    // top down as stored (no flips); a 16x16 tile is its four 8x8 ones
    typedef void (*TileFn)(void* ctx, int layer, int chr, int bpp, const uint8_t* pixels);
    void bgTiles(TileFn fn, void* ctx) const;

    uint8_t vram[0x10000];
    uint16_t cgram[256];
    uint8_t oam[544];

private:
    // Every register and latch, kept together for save states
    struct Regs {
        uint8_t inidisp, obsel, bgmode, mosaic, setini;
        uint8_t bgsc[4], bgnba[2];
        uint16_t hofs[4], vofs[4];
        uint8_t ofsLatch, hofsLatch;
        uint8_t vmain;
        uint16_t vramAddr, vramPrefetch;
        uint8_t cgAddr, cgLatch;
        bool cgHigh, cgReadHigh;
        uint16_t oamAddr, oamReload;
        uint8_t oamLatch;
        bool oamPriority;
        uint8_t m7sel;
        int16_t m7a, m7b, m7c, m7d, m7x, m7y, m7hofs, m7vofs;
        uint8_t m7Latch;
        uint8_t wsel[3];         // W12SEL, W34SEL, WOBJSEL
        uint8_t wpos[4];         // WH0-WH3
        uint8_t wbglog, wobjlog;
        uint8_t tm, ts, tmw, tsw;
        uint8_t cgwsel, cgadsub;
        uint16_t fixedColor;     // COLDATA, BGR555
        uint16_t ophct, opvct;
        bool counterLatched, ophctHigh, opvctHigh;
        uint8_t ppu1OpenBus, ppu2OpenBus;
        bool timeOver, rangeOver;
        uint8_t mosaicStart;     // the line the vertical mosaic counts from
    } r;

    // One layer's line: colour (BGR555) and priority (0 = transparent)
    struct LayerLine {
        uint16_t col[512];
        uint8_t pri[512];
        struct Out { uint8_t* pri; uint16_t* col; };   // (where a line is drawn to)
    };
    LayerLine bg[4];

    // Background lines kept from frame to frame (not hi-res): a line whose
    // inputs (registers, and versions of the VRAM and palette it reads) are
    // the same as last time it was drawn isn't drawn again. A version goes
    // up whenever a byte of its part changes: VRAM in 8 KB parts, the
    // palette in halves. Lines drawn in parts (a change in the middle of
    // the line) or with interlace aren't kept. Each layer's 239 lines are
    // made when it's first kept (180 KB a layer).
    struct CachedLine { uint8_t pri[256]; uint16_t col[256]; };
    struct LineKey {
        uint32_t ver;            // the sum of the versions it reads (they only go up)
        uint8_t regs[24];
        bool valid;
        bool operator==(const LineKey& o) const;
    };
    uint32_t vramVer[8] = {}, cgVer[2] = {};
    std::unique_ptr<CachedLine[]> bgCache[4];
    LineKey bgKey[4][LINES_OVERSCAN] = {};
    bool cacheOff = false;       // (no memory for it)
    void forgetLines();
    CachedLine* cachedLines(int n);
    void lineKey(int n, int bpp, LineKey& k) const;
    void mode7Key(bool extbg, LineKey& k) const;
    LayerLine obj;
    uint8_t objMath[256];        // sprite palette 4-7: takes part in colour math
    uint8_t winMask[6][256];     // per layer (BG1-4, OBJ, colour): inside the window
    // What each window mask was last made from over the whole line (made
    // again only when that changes)
    struct WinKey {
        uint8_t sel, logic, pos[4];
        bool valid;
        bool operator==(const WinKey& o) const
        { return valid && o.valid && sel == o.sel && logic == o.logic && memcmp(pos, o.pos, 4) == 0; }
    };
    WinKey winKey[6];

    uint8_t brightTab[16][32];   // a 5-bit colour channel at each brightness
    // BGR555 to RGB565: at full brightness one table (lut565), at the others
    // a channel at a time (chan565[brightness][red, green, blue][5 bits])
    uint16_t lut565[0x8000];
    uint16_t chan565[16][3][32];

    uint16_t remapVRAM(uint16_t a) const;
    void vramIncrement(bool high);
    uint16_t vramWord(uint16_t wordAddr) const
    {
        uint32_t a = (uint32_t)(wordAddr & 0x7FFF) << 1;
        return (uint16_t)(vram[a] | (vram[a + 1] << 8));
    }

    // (each draws pixels x0..x1-1 of the line: all of it, or the part a
    // change in the middle of the line leaves to draw)
    void renderBG(int n, int bpp, int line, int width, bool hires, int x0, int x1,
                  uint8_t* outPri, uint16_t* outCol);
    void renderMode7(int line, bool extbg, int x0, int x1, LayerLine::Out o0, LayerLine::Out o1);
    void renderOBJ(int line, int objField, int x0, int x1);
    void drawLine(int line, uint16_t* row, int x0, int x1);
    void drawFields(int line, uint16_t* row, int x0, int x1);
    void objFlags(int line);
    // Sprites on each line (by its first row, 0-255) and their 8-pixel
    // slivers on the screen, made again after OAM or OBSEL changes: a line
    // with none skips the sprite checks, and one with few enough can't set
    // the overflow flags
    uint8_t objOnLine[256];
    uint16_t objSlivers[256];
    bool objIndexDirty = true;
    void buildObjIndex();
    bool skipDraw = false;
    bool changesPicture(uint8_t reg, uint8_t v) const;

    // Interlace: the field this frame is (STAT78 bit 7); mid-line changes:
    // the line on its way out and how much of it is drawn
    uint8_t field = 0;
    int field2 = -1;                      // (the field being drawn: drawFields)
    int pendLine = 0, doneX = 0;
    uint16_t* pendRow = nullptr;
    uint16_t spare2[256];
    void buildWindow(int layer, int x0, int x1);
    uint16_t mapEntry(int n, int x, int y) const;
};

#endif
