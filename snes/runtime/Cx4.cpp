#include "Cx4.hpp"
#include <cmath>
#include <algorithm>
#include <climits>
#include <cstdlib>
#include <cstring>

// ---------------------------------------------------------------- number helpers
//
// Angles for sprites and the trapezoid: a full turn is 512, and sines are
// fractions of 32768. Angles for the wireframes: a full turn is 128.

// (kPi, not kPi: DJGPP's <math.h> defines kPi as a macro)
static const double kPi = 3.14159265358979323846;

static int16_t sine512(int a)
{
    int v = (int)(32768.0 * std::sin((a & 511) * kPi / 256.0));   // (cut, not rounded)
    return (int16_t)(v > 32767 ? 32767 : v < -32767 ? -32767 : v);
}

static int16_t cosine512(int a) { return sine512(a + 128); }

// A double that the chip's program would have kept in 16 bits: the whole
// part, wrapping (and 0 for what isn't a number at all)
static int16_t whole16(double v)
{
    if (!(v > -2147483649.0 && v < 2147483648.0)) return 0;
    return (int16_t)(int32_t)v;
}

static int32_t sar(int64_t v, int n) { return (int32_t)(v >> n); }
static int32_t wrap32(int64_t v) { return (int32_t)(uint32_t)(uint64_t)v; }

// A point turned about the X, then Y, then Z axis (angles a 128th of a turn,
// clockwise as the chip has them)
static void turn(double& x, double& y, double& z, int ax, int ay, int az)
{
    double t = -ax * kPi * 2 / 128;
    double y1 = y * std::cos(t) - z * std::sin(t);
    double z1 = y * std::sin(t) + z * std::cos(t);
    t = -ay * kPi * 2 / 128;
    double x1 = x * std::cos(t) + z1 * std::sin(t);
    z = x * -std::sin(t) + z1 * std::cos(t);
    t = -az * kPi * 2 / 128;
    x = x1 * std::cos(t) - y1 * std::sin(t);
    y = x1 * std::sin(t) + y1 * std::cos(t);
}

// A wireframe point turned and seen in perspective (the eye $95 in front)
static void perspective(int16_t& x, int16_t& y, int16_t z, int ax, int ay, int az, int16_t scale)
{
    double px = x, py = y, pz = z - 0x95;
    turn(px, py, pz, ax, ay, az);
    double d = 0x90 * (pz + 0x95);
    x = whole16(px * scale / d * 0x95);
    y = whole16(py * scale / d * 0x95);
}

// A point turned and scaled (scale $100 = 1), no perspective
static void flat(int16_t& x, int16_t& y, int16_t z, int ax, int ay, int az, int16_t scale)
{
    double px = x, py = y, pz = z;
    turn(px, py, pz, ax, ay, az);
    x = whole16(px * scale / 0x100);
    y = whole16(py * scale / 0x100);
}

// How to step along a line from (x1, y1) to (x2, y2) a pixel at a time:
// the steps (one of them +-256, the other a fraction of 256) and how many
struct LineSteps { int16_t dx, dy, count; };

static LineSteps lineSteps(int16_t x1, int16_t y1, int16_t x2, int16_t y2)
{
    LineSteps s;
    int16_t dx = (int16_t)(x2 - x1), dy = (int16_t)(y2 - y1);
    int ax = std::abs((int)dx), ay = std::abs((int)dy);
    if (ax > ay) {
        s.count = (int16_t)(ax + 1);
        s.dy = whole16(256.0 * dy / ax);
        s.dx = dx < 0 ? -256 : 256;
    } else if (dy != 0) {
        s.count = (int16_t)(ay + 1);
        s.dx = whole16(256.0 * dx / ay);
        s.dy = dy < 0 ? -256 : 256;
    } else {
        s.count = 0;
        s.dx = dx;
        s.dy = dy;
    }
    return s;
}

// ---------------------------------------------------------------- the SNES side

void SNESCx4::reset()
{
    std::memset(mem, 0, sizeof mem);
}

uint8_t SNESCx4::read(uint16_t a) const
{
    if (a == 0x7F5E) return 0;            // never busy
    return mem[(a - 0x6000) & 0x1FFF];
}

void SNESCx4::write(uint16_t a, uint8_t v)
{
    mem[(a - 0x6000) & 0x1FFF] = v;
    if (a == 0x7F47) copyFromRom();
    else if (a == 0x7F4F) command(v);
}

void SNESCx4::copyFromRom()
{
    uint32_t from = romOffset(get24(0x1F40));
    unsigned to = get16(0x1F45), size = get16(0x1F43);
    for (unsigned i = 0; i < size; i++) mem[(to + i) & 0x1FFF] = rom(from + i);
}

// The chip's answers to the games' start-up test (command $5C): its
// registers after a known program
static const uint8_t TEST_REGISTERS[48] = {
    0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0x00, 0xFF, 0x00, 0x00, 0x00, 0xFF,
    0xFF, 0xFF, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x00, 0x80, 0xFF, 0xFF, 0x7F,
    0x00, 0x80, 0x00, 0xFF, 0x7F, 0x00, 0xFF, 0x7F, 0xFF, 0x7F, 0xFF, 0xFF,
    0x00, 0x00, 0x01, 0xFF, 0xFF, 0xFE, 0x00, 0x01, 0x00, 0xFF, 0xFE, 0x00,
};

void SNESCx4::command(uint8_t c)
{
    uint8_t page = mem[0x1F4D];
    if (page == 0x0E && c < 0x40 && (c & 3) == 0) {   // test: a byte back
        mem[0x1F80] = c >> 2;
        return;
    }
    switch (c) {
    case 0x00:                            // sprite work, by page
        switch (page) {
        case 0x00: buildOAM(); break;
        case 0x03: scaleRotate(0); break;
        case 0x05: transformLines(); break;
        case 0x07: scaleRotate(64); break;
        case 0x08: drawWireframe(); break;
        case 0x0B: disintegrate(); break;
        case 0x0C: wave(); break;
        }
        break;
    case 0x01:                            // a wireframe on a cleared picture
        std::memset(mem + 0x300, 0, 16 * 12 * 3 * 4);
        drawWireframe();
        break;
    case 0x05: {                          // a ratio: $1F81 / $1F83, 8.8
        int32_t r = 0x10000;
        if (get16(0x1F83)) r = sar(wrap32((int64_t)(0x10000 / get16(0x1F83)) * get16(0x1F81)), 8);
        put16(0x1F80, (uint16_t)r);
        break;
    }
    case 0x0D: {                          // a vector given a length
        int16_t x = (int16_t)get16(0x1F80), y = (int16_t)get16(0x1F83), len = (int16_t)get16(0x1F86);
        double k = len / std::sqrt((double)y * y + (double)x * x);
        put16(0x1F89, (uint16_t)whole16(x * k * 0.98));
        put16(0x1F8C, (uint16_t)whole16(y * k * 0.99));
        break;
    }
    case 0x10: {                          // polar to X/Y
        int32_t r = (int16_t)get16(0x1F83);
        int a = get16(0x1F80);
        put24(0x1F86, (uint32_t)sar((int64_t)r * cosine512(a) * 2, 16));
        int32_t t = sar((int64_t)r * sine512(a) * 2, 16);
        put24(0x1F89, (uint32_t)(t - (t >> 6)));
        break;
    }
    case 0x13: {                          // polar to X/Y, 8 more bits
        int64_t r = get16(0x1F83);
        int a = get16(0x1F80);
        put24(0x1F86, (uint32_t)(wrap32(r * cosine512(a) * 2) >> 8));
        put24(0x1F89, (uint32_t)(wrap32(r * sine512(a) * 2) >> 8));
        break;
    }
    case 0x15: {                          // distance
        int16_t x = (int16_t)get16(0x1F80), y = (int16_t)get16(0x1F83);
        put16(0x1F80, (uint16_t)whole16(std::sqrt((double)x * x + (double)y * y)));
        break;
    }
    case 0x1F: {                          // angle of X/Y, a 512th of a turn
        int16_t x = (int16_t)get16(0x1F80), y = (int16_t)get16(0x1F83);
        int16_t a;
        if (x == 0) a = y > 0 ? 0x80 : 0x180;
        else {
            a = whole16(std::atan((double)y / x) / (kPi * 2) * 512);
            if (x < 0) a += 0x100;
            a &= 0x1FF;
        }
        put16(0x1F86, (uint16_t)a);
        break;
    }
    case 0x22: trapezoid(); break;
    case 0x25:                            // 24 x 24 bits, the low 24 kept
        put24(0x1F80, get24(0x1F80) * get24(0x1F83));
        break;
    case 0x2D: {                          // one point turned and scaled
        int16_t x = (int16_t)get16(0x1F81), y = (int16_t)get16(0x1F84);
        flat(x, y, (int16_t)get16(0x1F87), mem[0x1F89], mem[0x1F8A], mem[0x1F8B], (int16_t)get16(0x1F90));
        put16(0x1F80, (uint16_t)x);
        put16(0x1F83, (uint16_t)y);
        break;
    }
    case 0x40: {                          // test: the sum of the first 2 KB
        uint16_t sum = 0;
        for (int i = 0; i < 0x800; i++) sum += mem[i];
        put16(0x1F80, sum);
        break;
    }
    case 0x54: {                          // test: a square, 48 bits
        int64_t v = get24(0x1F80);
        if (v & 0x800000) v -= 0x1000000;
        v *= v;
        put24(0x1F83, (uint32_t)v);
        put24(0x1F86, (uint32_t)(v >> 24));
        break;
    }
    case 0x5C:                            // test: the registers
        std::memcpy(mem, TEST_REGISTERS, sizeof TEST_REGISTERS);
        break;
    case 0x89:                            // test: the data ROM's first word
        mem[0x1F80] = 0x36; mem[0x1F81] = 0x43; mem[0x1F82] = 0x05;
        break;
    }
}

// ---------------------------------------------------------------- sprites to OAM
//
// $6620: how many objects (16 bytes each from $6220: X, Y, attributes,
// tile, more attributes, a ROM pointer to its sprite list); $6621/$6623:
// the camera; $6626: the first free OAM entry. The OAM goes to $6000 (4
// bytes a sprite) and its high bits to $6200.

void SNESCx4::buildOAM()
{
    unsigned first = mem[0x626];
    unsigned oam = first << 2;
    for (int i = 0x1FD; i > (int)oam; i -= 4) mem[i] = 0xE0;   // off screen

    uint16_t camX = get16(0x621), camY = get16(0x623);
    unsigned high = 0x200 + (first >> 2);
    if (mem[0x620] == 0) return;
    uint8_t left = (uint8_t)(128 - first);
    int shift = (first & 3) * 2;

    auto emit = [&](uint8_t x, uint8_t y, uint8_t tile, uint8_t attr, int highBits) {
        mem[oam & 0x1FFF] = x;
        mem[(oam + 1) & 0x1FFF] = y;
        mem[(oam + 2) & 0x1FFF] = tile;
        mem[(oam + 3) & 0x1FFF] = attr;
        mem[high & 0x1FFF] = (uint8_t)((mem[high & 0x1FFF] & ~(3 << shift)) | (highBits << shift));
        oam += 4;
        left--;
        shift = (shift + 2) & 6;
        if (shift == 0) high++;
    };

    unsigned obj = 0x220;
    for (int n = mem[0x620]; n > 0 && left > 0; n--, obj += 16) {
        int16_t ox = (int16_t)(get16(obj) - camX), oy = (int16_t)(get16(obj + 2) - camY);
        uint8_t tile = mem[(obj + 5) & 0x1FFF];
        uint8_t attr = mem[(obj + 4) & 0x1FFF] | mem[(obj + 6) & 0x1FFF];
        uint32_t list = romOffset(get24(obj + 7));
        uint8_t count = rom(list++);
        if (count == 0) {                 // the object is one sprite
            emit((uint8_t)ox, (uint8_t)oy, tile, attr, (ox & 0x100) ? 3 : 2);
            continue;
        }
        for (; count > 0 && left > 0; count--, list += 4) {
            uint8_t flags = rom(list);
            int size = (flags & 0x20) ? 16 : 8;
            int16_t x = (int8_t)rom(list + 1);
            if (attr & 0x40) x = (int16_t)(-x - size);
            x = (int16_t)(x + ox);
            if (x < -16 || x > 272) continue;
            int16_t y = (int8_t)rom(list + 2);
            if (attr & 0x80) y = (int16_t)(-y - size);
            y = (int16_t)(y + oy);
            if (y < -16 || y > 224) continue;
            emit((uint8_t)x, (uint8_t)y, (uint8_t)(tile + rom(list + 3)), (uint8_t)(attr ^ (flags & 0xC0)),
                 ((x & 0x100) ? 1 : 0) | ((flags & 0x20) ? 2 : 0));
        }
    }
}

// ---------------------------------------------------------------- turned and scaled sprites
//
// The picture at $6600 (4 bits a pixel, packed, $7F89 wide and $7F8C high)
// turned by $7F80 (a 512th of a turn) and scaled by $7F8F/$7F92 (1.0 =
// $1000) about $7F83/$7F86, drawn as SNES 4-bit tiles at $6000.

void SNESCx4::scaleRotate(int rowPadding)
{
    int32_t sx = get16(0x1F8F), sy = get16(0x1F92);
    if (sx & 0x8000) sx = 0x7FFF;
    if (sy & 0x8000) sy = 0x7FFF;
    unsigned angle = get16(0x1F80);
    int16_t a, b, c, d;                   // the matrix, 4.12
    switch (angle) {
    case 0:   a = (int16_t)sx;  b = 0;              c = 0;              d = (int16_t)sy;  break;
    case 128: a = 0;            b = (int16_t)-sy;   c = (int16_t)sx;    d = 0;            break;
    case 256: a = (int16_t)-sx; b = 0;              c = 0;              d = (int16_t)-sy; break;
    case 384: a = 0;            b = (int16_t)sy;    c = (int16_t)-sx;   d = 0;            break;
    default:
        a = (int16_t)sar((int64_t)cosine512(angle) * sx, 15);
        b = (int16_t)-sar((int64_t)sine512(angle) * sy, 15);
        c = (int16_t)sar((int64_t)sine512(angle) * sx, 15);
        d = (int16_t)sar((int64_t)cosine512(angle) * sy, 15);
    }
    unsigned w = mem[0x1F89] & ~7u, h = mem[0x1F8C] & ~7u;
    std::memset(mem, 0, std::min<size_t>((w + rowPadding / 4) * h / 2, 0x1000));

    int32_t cx = (int16_t)get16(0x1F83), cy = (int16_t)get16(0x1F86);
    // The source pixel for output (0, 0); the matrix moves it along
    int32_t rowX = (cx << 12) - cx * a - cx * b;
    int32_t rowY = (cy << 12) - cy * c - cy * d;

    unsigned out = 0;
    uint8_t bit = 0x80;
    for (unsigned y = 0; y < h; y++) {
        uint32_t px = (uint32_t)rowX, py = (uint32_t)rowY;
        for (unsigned x = 0; x < w; x++) {
            uint8_t pixel = 0;
            if ((px >> 12) < w && (py >> 12) < h) {
                uint32_t at = (py >> 12) * w + (px >> 12);
                pixel = mem[(0x600 + (at >> 1)) & 0x1FFF];
                if (at & 1) pixel >>= 4;
            }
            if (pixel & 1) mem[out & 0x1FFF] |= bit;          // the four bit planes
            if (pixel & 2) mem[(out + 1) & 0x1FFF] |= bit;
            if (pixel & 4) mem[(out + 16) & 0x1FFF] |= bit;
            if (pixel & 8) mem[(out + 17) & 0x1FFF] |= bit;
            bit >>= 1;
            if (!bit) { bit = 0x80; out += 32; }               // the next tile along
            px += (uint32_t)(int32_t)a;
            py += (uint32_t)(int32_t)c;
        }
        out += 2 + rowPadding;            // the next line: within the tile, or the next tile row
        if (out & 0x10) out &= ~0x10u;
        else out -= w * 4 + rowPadding;
        rowX += b;
        rowY += d;
    }
}

// The picture at $6600 scaled by $7F86/$7F8F (1.0 = $100) about
// $7F80/$7F83, as tiles at $6000 (a boss coming apart)
void SNESCx4::disintegrate()
{
    unsigned w = mem[0x1F89], h = mem[0x1F8C];
    int32_t cx = (int16_t)get16(0x1F80), cy = (int16_t)get16(0x1F83);
    int32_t sx = (int16_t)get16(0x1F86), sy = (int16_t)get16(0x1F8F);
    uint32_t startX = (uint32_t)(-cx * sx + (cx << 8)), startY = (uint32_t)(-cy * sy + (cy << 8));
    std::memset(mem, 0, std::min<size_t>(w * h / 2, 0x2000));

    unsigned src = 0x600;
    uint32_t y = startY;
    for (unsigned i = 0; i < h; i++, y += (uint32_t)sy) {
        uint32_t x = startX;
        for (unsigned j = 0; j < w; j++, x += (uint32_t)sx) {
            if ((x >> 8) < w && (y >> 8) < h && (y >> 8) * w + (x >> 8) < 0x2000) {
                uint8_t pixel = (j & 1) ? (mem[src & 0x1FFF] >> 4) : mem[src & 0x1FFF];
                unsigned at = (y >> 11) * w * 4 + (x >> 11) * 32 + ((y >> 8) & 7) * 2;
                uint8_t bit = (uint8_t)(0x80 >> ((x >> 8) & 7));
                if (pixel & 1) mem[at & 0x1FFF] |= bit;
                if (pixel & 2) mem[(at + 1) & 0x1FFF] |= bit;
                if (pixel & 4) mem[(at + 16) & 0x1FFF] |= bit;
                if (pixel & 8) mem[(at + 17) & 0x1FFF] |= bit;
            }
            if (j & 1) src++;
        }
    }
}

// A wave across 2-bit planes of a 40-line strip of tiles: column by
// column, the height from the table at $6B00 (from $7F83 on), the pattern
// from $6A00 (planes 0-1) and $6A10 (2-3)
void SNESCx4::wave()
{
    unsigned dst = 0;
    unsigned at = mem[0x1F83];
    uint16_t keep = 0x3F3F, put = 0xC0C0;   // the 2 bits a column, in both planes
    for (int tile = 0; tile < 0x10; tile++) {
        for (int planes = 0; planes < 2; planes++) {
            do {
                int16_t height = (int16_t)(-(int8_t)mem[(at + 0xB00) & 0x1FFF] - 16);
                for (int i = 0; i < 40; i++, height++) {
                    unsigned o = dst + (i >> 3) * 0x200 + (i & 7) * 2;
                    uint16_t v = get16(o) & keep;
                    if (height >= 0) v |= put & (height < 8 ? get16(0xA00 + planes * 0x10 + height * 2) : 0xFF00);
                    put16(o, v);
                }
                at = (at + 1) & 0x7F;
                put = (uint16_t)((put >> 2) | (put << 6));
                keep = (uint16_t)((keep >> 2) | (keep << 6));
            } while (put != 0xC0C0);
            dst += 16;
        }
    }
}

// ---------------------------------------------------------------- wireframes

// Points at $6000 (16 bytes each, X/Y/Z at +1/+5/+9; $7F80 of them) turned
// by $7F83/$7F86/$7F89 and seen in perspective, scale $7F8C; then the
// lines between them ($6B00: how many, then point pairs) as steps at $6600
void SNESCx4::transformLines()
{
    int ax = mem[0x1F83], ay = mem[0x1F86], az = mem[0x1F89];
    int16_t scale = mem[0x1F8C];
    unsigned p = 0;
    for (int n = get16(0x1F80); n > 0; n--, p += 0x10) {
        int16_t x = (int16_t)get16(p + 1), y = (int16_t)get16(p + 5);
        perspective(x, y, (int16_t)get16(p + 9), ax, ay, az, scale);
        put16(p + 1, (uint16_t)(x + 0x80));
        put16(p + 5, (uint16_t)(y + 0x50));
    }
    for (int k = 0; k < 2; k++) {
        put16(0x600 + k * 8, 23);
        put16(0x602 + k * 8, 0x60);
        put16(0x605 + k * 8, 0x40);
    }
    unsigned pair = 0xB02, out = 0x600;
    for (int n = get16(0xB00); n > 0; n--, pair += 2, out += 8) {
        unsigned p1 = mem[pair & 0x1FFF] << 4, p2 = mem[(pair + 1) & 0x1FFF] << 4;
        LineSteps s = lineSteps((int16_t)get16(p1 + 1), (int16_t)get16(p1 + 5),
                                (int16_t)get16(p2 + 1), (int16_t)get16(p2 + 5));
        put16(out, (uint16_t)(s.count ? s.count : 1));
        put16(out + 2, (uint16_t)s.dx);
        put16(out + 5, (uint16_t)s.dy);
    }
}

// The lines listed in ROM at $7F80 ($6295 of them, 5 bytes each: two point
// addresses in bank $7F82, big-endian, and a colour; $FFFF for the first
// point means "where the last line ended"), turned by $7F86-$7F88, scale
// $7F90, drawn as 2-bit tiles at $6300
void SNESCx4::drawWireframe()
{
    uint32_t line = romOffset(get24(0x1F80));
    uint32_t bank = (uint32_t)mem[0x1F82] << 16;
    auto point = [&](uint32_t at, int16_t& x, int16_t& y, int16_t& z) {
        uint32_t o = romOffset(bank | at);
        x = (int16_t)((rom(o) << 8) | rom(o + 1));
        y = (int16_t)((rom(o + 2) << 8) | rom(o + 3));
        z = (int16_t)((rom(o + 4) << 8) | rom(o + 5));
    };
    for (int n = mem[0x295]; n > 0; n--, line += 5) {
        uint32_t from;
        if (rom(line) == 0xFF && rom(line + 1) == 0xFF) {
            uint32_t back = line - 5;
            for (int guard = 0; guard < 0x10000 && rom(back + 2) == 0xFF && rom(back + 3) == 0xFF; guard++) back -= 5;
            from = (rom(back + 2) << 8) | rom(back + 3);
        } else {
            from = (rom(line) << 8) | rom(line + 1);
        }
        int16_t x1, y1, z1, x2, y2, z2;
        point(from, x1, y1, z1);
        point((rom(line + 2) << 8) | rom(line + 3), x2, y2, z2);
        drawLine(x1, y1, z1, x2, y2, z2, rom(line + 4));
    }
}

void SNESCx4::drawLine(int x1, int y1, int16_t z1, int x2, int y2, int16_t z2, uint8_t colour)
{
    int16_t scale = mem[0x1F90];
    int ax = mem[0x1F86], ay = mem[0x1F87], az = mem[0x1F88];
    int16_t px = (int16_t)x1, py = (int16_t)y1;
    flat(px, py, z1, ax, ay, az, scale);
    int32_t fx = (px + 48) << 8, fy = (py + 48) << 8;      // 8.8, 48 pixels in
    px = (int16_t)x2; py = (int16_t)y2;
    flat(px, py, z2, ax, ay, az, scale);
    int32_t tx = (px + 48) << 8, ty = (py + 48) << 8;

    LineSteps s = lineSteps((int16_t)(fx >> 8), (int16_t)(fy >> 8), (int16_t)(tx >> 8), (int16_t)(ty >> 8));
    for (int n = s.count ? s.count : 1; n > 0; n--) {
        if (fx > 0xFF && fy > 0xFF && fx < 0x6000 && fy < 0x6000) {
            int x = fx >> 8, y = fy >> 8;
            unsigned at = 0x300 + (y >> 3) * 0xC0 + (x >> 3) * 16 + (y & 7) * 2;
            uint8_t bit = (uint8_t)(0x80 >> (x & 7));
            mem[at] = (uint8_t)((mem[at] & ~bit) | ((colour & 1) ? bit : 0));
            mem[at + 1] = (uint8_t)((mem[at + 1] & ~bit) | ((colour & 2) ? bit : 0));
        }
        fx += s.dx;
        fy += s.dy;
    }
}

// ---------------------------------------------------------------- the trapezoid
//
// For 225 lines, where a shape with sides at angles $7F8C and $7F8F starts
// and ends on each (to $6800 and $6900), from the top $7F83 - $7F89 and
// the left $7F86 - $7F80, $7F93 wide
void SNESCx4::trapezoid()
{
    auto tangent = [](int a) -> int32_t {
        int16_t c = cosine512(a);
        return c ? (int32_t)(((int32_t)sine512(a) << 16) / c) : INT32_MIN;
    };
    int32_t tan1 = tangent(get16(0x1F8C) & 0x1FF), tan2 = tangent(get16(0x1F8F) & 0x1FF);
    int16_t y = (int16_t)(get16(0x1F83) - get16(0x1F89));
    int base = get16(0x1F86) - get16(0x1F80);
    for (int j = 0; j < 225; j++, y++) {
        int16_t left = 1, right = 0;
        if (y >= 0) {
            left = (int16_t)(sar(wrap32((int64_t)tan1 * y), 16) + base);
            right = (int16_t)(sar(wrap32((int64_t)tan2 * y), 16) + base + get16(0x1F93));
            if (left < 0 && right < 0) { left = 1; right = 0; }
            else if (left < 0) left = 0;
            else if (right < 0) right = 0;
            if (left > 255 && right > 255) { left = 255; right = 254; }
            else if (left > 255) left = 255;
            else if (right > 255) right = 255;
        }
        mem[0x800 + j] = (uint8_t)left;
        mem[0x900 + j] = (uint8_t)right;
    }
}
