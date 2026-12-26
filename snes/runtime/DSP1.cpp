#include "DSP1.hpp"
#include <cmath>
#include <cstring>

// ---------------------------------------------------------------- number formats
//
// Angles: a full turn is 65536. Fractions ("T"): -1.0 .. 1.0 as -32768 .. 32767.
// Products of a fraction and a value drop 15 bits, rounding down, as the
// chip does.

// (kPi, not kPi: DJGPP's <math.h> defines kPi as a macro)
static const double kPi = 3.14159265358979323846;

// Round half away from zero, as std::lround does (DJGPP's C++ library, gcc
// 7.2's, doesn't have std::lround)
static int roundHalfAway(double x)
{
    return x < 0 ? -(int)(0.5 - x) : (int)(x + 0.5);
}

static int16_t sinA(int16_t a)
{
    if (a == -32768) return 0;
    int v = roundHalfAway(32768.0 * std::sin(a * kPi / 32768.0));
    return (int16_t)(v > 32767 ? 32767 : v < -32767 ? -32767 : v);
}

static int16_t cosA(int16_t a)
{
    int v = roundHalfAway(32768.0 * std::cos(a * kPi / 32768.0));
    return (int16_t)(v > 32767 ? 32767 : v);   // cos(180 degrees) = -32768
}

static int16_t mul(int32_t a, int32_t b) { return (int16_t)((a * b) >> 15); }

// A result that has to fit in 16 bits: rounded down, and past the ends
// +-32767 (the chip's saturation)
static int16_t clamp16(double v)
{
    if (v >= 32768.0) return 32767;
    if (v < -32768.0) return -32767;
    return (int16_t)std::floor(v);
}

// ---------------------------------------------------------------- the commands
//
// What each command byte is: its kind and how many 16-bit parameters it takes.
// Several bytes name the same command (bits the chip ignores).

enum Kind : uint8_t {
    NONE, MULTIPLY, MULTIPLY1, INVERSE, TRIANGLE, RADIUS, RANGE, RANGE1, DISTANCE,
    ROTATE, POLAR, PARAMETER, RASTER, PROJECT, TARGET,
    ATTITUDE, OBJECTIVE, SUBJECTIVE, SCALAR, GYRATE, MEMTEST, MEMSIZE, MEMDUMP
};

struct CommandInfo { Kind kind; uint8_t words; uint8_t matrix; };

static CommandInfo info(uint8_t c)
{
    switch (c) {
    case 0x00: return { MULTIPLY, 2, 0 };
    case 0x20: return { MULTIPLY1, 2, 0 };
    case 0x10: case 0x30: return { INVERSE, 2, 0 };
    case 0x04: case 0x24: return { TRIANGLE, 2, 0 };
    case 0x08: return { RADIUS, 3, 0 };
    case 0x18: return { RANGE, 4, 0 };
    case 0x38: return { RANGE1, 4, 0 };
    case 0x28: return { DISTANCE, 3, 0 };
    case 0x0C: case 0x2C: return { ROTATE, 3, 0 };
    case 0x1C: case 0x3C: return { POLAR, 6, 0 };
    case 0x02: case 0x12: case 0x22: case 0x32: return { PARAMETER, 7, 0 };
    case 0x0A: case 0x1A: case 0x2A: case 0x3A: return { RASTER, 1, 0 };
    case 0x06: case 0x16: case 0x26: case 0x36: return { PROJECT, 3, 0 };
    case 0x0E: case 0x1E: case 0x2E: case 0x3E: return { TARGET, 2, 0 };
    case 0x01: case 0x05: case 0x31: case 0x35: return { ATTITUDE, 4, 0 };
    case 0x11: case 0x15: return { ATTITUDE, 4, 1 };
    case 0x21: case 0x25: return { ATTITUDE, 4, 2 };
    case 0x0D: case 0x09: case 0x39: case 0x3D: return { OBJECTIVE, 3, 0 };
    case 0x1D: case 0x19: return { OBJECTIVE, 3, 1 };
    case 0x2D: case 0x29: return { OBJECTIVE, 3, 2 };
    case 0x03: case 0x33: return { SUBJECTIVE, 3, 0 };
    case 0x13: return { SUBJECTIVE, 3, 1 };
    case 0x23: return { SUBJECTIVE, 3, 2 };
    case 0x0B: case 0x3B: return { SCALAR, 3, 0 };
    case 0x1B: return { SCALAR, 3, 1 };
    case 0x2B: return { SCALAR, 3, 2 };
    case 0x14: case 0x34: return { GYRATE, 6, 0 };
    case 0x07: case 0x0F: return { MEMTEST, 1, 0 };
    case 0x27: case 0x2F: return { MEMSIZE, 1, 0 };
    case 0x17: case 0x1F: case 0x37: case 0x3F: return { MEMDUMP, 1, 0 };
    default: return { NONE, 0, 0 };
    }
}

void SNESDSP1::reset()
{
    memset(&st, 0, sizeof st);
    st.waiting = 1;
    st.cosAas = st.cosAzs = st.cosAZS = 32767;
    st.nz = 32766;
}

// ---------------------------------------------------------------- the data register

void SNESDSP1::writeDR(uint8_t v)
{
    // Raster sends lines until a new command: a write meanwhile skips a byte
    // of the results
    if (info(st.command).kind == RASTER && st.outCount) {
        st.outCount--;
        st.outIndex++;
        return;
    }
    if (st.waiting) {
        CommandInfo ci = info(v);
        if (ci.kind == NONE) return;   // not a command (e.g. $80): still waiting
        st.command = v;
        st.inCount = (uint8_t)(ci.words * 2);
        st.inIndex = 0;
        st.outCount = st.outIndex = 0;
        st.waiting = 0;
        return;
    }
    st.in[st.inIndex++] = v;
    if (st.inIndex >= st.inCount) {
        st.waiting = 1;
        st.outIndex = 0;
        execute();
    }
}

uint8_t SNESDSP1::readDR()
{
    if (!st.outCount) return 0x80;
    uint8_t v = info(st.command).kind == MEMDUMP ? 0 : st.out[st.outIndex];
    st.outIndex++;
    if (--st.outCount == 0 && info(st.command).kind == RASTER) rasterOut();
    st.waiting = 1;
    return v;
}

void SNESDSP1::rasterOut()
{
    int16_t a, b, c, d;
    raster(st.rasterLine++, a, b, c, d);
    result(0, a); result(1, b); result(2, c); result(3, d);
    st.outCount = 8;
    st.outIndex = 0;
}

void SNESDSP1::execute()
{
    CommandInfo ci = info(st.command);
    int16_t (&m)[3][3] = st.matrix[ci.matrix];
    switch (ci.kind) {
    case MULTIPLY:
    case MULTIPLY1:
        result(0, (int16_t)(mul(word(0), word(1)) + (ci.kind == MULTIPLY1)));
        st.outCount = 2;
        break;
    case INVERSE: {
        // 1 / (coefficient * 2^exponent), with coefficient a fraction:
        // the result's coefficient is in 0.5 .. 1.0 (or -1.0 .. -0.5)
        int16_t c = word(0), e = word(1), rc, re;
        if (c == 0) { rc = 0x7FFF; re = 0x002F; }
        else {
            double r = 32768.0 / (c < -32767 ? -32767 : c);   // 1/coefficient, times 2^-exponent
            int ex = 0;
            double ar = std::fabs(r);
            while (ar > 1.0) { ar /= 2; ex++; }
            while (ar <= 0.5) { ar *= 2; ex--; }
            int q = (int)std::floor(ar * 32768.0);
            if (q > 32767) q = 32767;
            if (r < 0) {
                if (q >= 32767 && ar >= 1.0) { rc = -0x4000; ex++; }
                else rc = (int16_t)-q;
            } else rc = (int16_t)q;
            re = (int16_t)(ex - e);
        }
        result(0, rc); result(1, re);
        st.outCount = 4;
        break;
    }
    case TRIANGLE: {
        int16_t a = word(0), r = word(1);
        result(0, mul(r, sinA(a)));
        result(1, mul(r, cosA(a)));
        st.outCount = 4;
        break;
    }
    case RADIUS: {
        int32_t x = word(0), y = word(1), z = word(2);
        uint32_t s = (uint32_t)(x * x + y * y + z * z) << 1;
        result(0, (int16_t)(s & 0xFFFF)); result(1, (int16_t)(s >> 16));
        st.outCount = 4;
        break;
    }
    case RANGE:
    case RANGE1: {
        int32_t x = word(0), y = word(1), z = word(2), r = word(3);
        result(0, (int16_t)(((x * x + y * y + z * z - r * r) >> 15) + (ci.kind == RANGE1)));
        st.outCount = 2;
        break;
    }
    case DISTANCE: {
        int64_t x = word(0), y = word(1), z = word(2);
        double d = std::floor(std::sqrt((double)(x * x + y * y + z * z)));
        result(0, (int16_t)(d > 32767 ? 32767 : d));
        st.outCount = 2;
        break;
    }
    case ROTATE: {
        // (x, y) turned by the angle
        int16_t a = word(0), x = word(1), y = word(2), s = sinA(a), c = cosA(a);
        result(0, (int16_t)(mul(y, s) + mul(x, c)));
        result(1, (int16_t)(mul(y, c) - mul(x, s)));
        st.outCount = 4;
        break;
    }
    case POLAR: {
        // A point turned about Z, then Y, then X
        int16_t az = word(0), ay = word(1), ax = word(2), x = word(3), y = word(4), z = word(5);
        int16_t s = sinA(az), c = cosA(az);
        int16_t x1 = (int16_t)(mul(y, s) + mul(x, c)), y1 = (int16_t)(mul(y, c) - mul(x, s));
        s = sinA(ay); c = cosA(ay);
        int16_t z2 = (int16_t)(mul(x1, s) + mul(z, c)), x2 = (int16_t)(mul(x1, c) - mul(z, s));
        s = sinA(ax); c = cosA(ax);
        int16_t y3 = (int16_t)(mul(z2, s) + mul(y1, c)), z3 = (int16_t)(mul(z2, c) - mul(y1, s));
        result(0, x2); result(1, y3); result(2, z3);
        st.outCount = 6;
        break;
    }
    case PARAMETER: {
        parameter(word(0), word(1), word(2), word(3), word(4), word(5), word(6));
        result(0, st.vof); result(1, st.vva); result(2, st.centreX); result(3, st.centreY);
        st.outCount = 8;
        break;
    }
    case RASTER:
        st.rasterLine = word(0);
        rasterOut();
        break;
    case PROJECT: {
        int16_t h, v, mm;
        project(word(0), word(1), word(2), h, v, mm);
        result(0, h); result(1, v); result(2, mm);
        st.outCount = 6;
        break;
    }
    case TARGET: {
        int16_t x, y;
        target(word(0), word(1), x, y);
        result(0, x); result(1, y);
        st.outCount = 4;
        break;
    }
    case ATTITUDE:
        attitude(m, word(0), word(1), word(2), word(3));
        break;
    case OBJECTIVE:   // (x, y, z) through the matrix
    case SUBJECTIVE:  // (f, l, u) through its transpose
        for (int i = 0; i < 3; i++) {
            int32_t s = 0;
            for (int j = 0; j < 3; j++)
                s += mul(word(j), ci.kind == OBJECTIVE ? m[i][j] : m[j][i]);
            result(i, (int16_t)s);
        }
        st.outCount = 6;
        break;
    case SCALAR:      // the first row of the matrix times (x, y, z)
        result(0, (int16_t)((word(0) * m[0][0] + word(1) * m[0][1] + word(2) * m[0][2]) >> 15));
        st.outCount = 2;
        break;
    case GYRATE: {
        // New attitude angles (z, x, y) after turning by (u, f, l) about the
        // body's axes
        int16_t zr = word(0), xr = word(1), yr = word(2), u = word(3), f = word(4), l = word(5);
        int16_t sx = sinA(xr), cx = cosA(xr), sy = sinA(yr), cy = cosA(yr);
        double a = ((double)u * cy - (double)f * sy) / 32768.0;   // turn about the body's up axis
        double b = ((double)u * cy + (double)f * sy) / 32768.0;
        double secX = cx ? 32768.0 / cx : 1e9, tanX = cx ? (double)sx / cx : 1e9;
        result(0, (int16_t)(zr + clamp16(a * secX)));
        result(1, (int16_t)(xr + mul(u, sy) + mul(f, cy)));
        result(2, (int16_t)(yr + clamp16(-b * tanX) + l));
        st.outCount = 6;
        break;
    }
    case MEMTEST: result(0, 0x0000); st.outCount = 2; break;   // passed
    case MEMSIZE: result(0, 0x0100); st.outCount = 2; break;
    case MEMDUMP: st.outCount = 2048; break;                    // (the data ROM isn't here: zeros)
    case NONE: break;
    }
}

// ---------------------------------------------------------------- 3D view
//
// Parameter (02) sets up the view: F is the point looked at, the screen is
// Lfe from it and the eye Les behind the screen, looking at azimuth Aas
// (about the vertical axis) and zenith Azs (from straight down). The ground
// is z = 0. Raster gives the mode 7 matrix for a screen line, Project where a
// point appears on the screen, Target where a screen point is on the ground.

void SNESDSP1::parameter(int16_t fx, int16_t fy, int16_t fz, int16_t lfe, int16_t les, int16_t aas, int16_t azs)
{
    st.sinAas = sinA(aas); st.cosAas = cosA(aas);
    st.sinAzs = sinA(azs); st.cosAzs = cosA(azs);
    st.nx = mul(st.sinAzs, -st.sinAas);
    st.ny = mul(st.sinAzs, st.cosAas);
    st.nz = mul(st.cosAzs, 0x7FFF);

    int16_t cx = (int16_t)(fx + mul(lfe, st.nx));
    int16_t cy = (int16_t)(fy + mul(lfe, st.ny));
    int16_t cz = (int16_t)(fz + mul(lfe, st.nz));
    st.gx = (int16_t)(cx - mul(les, st.nx));
    st.gy = (int16_t)(cy - mul(les, st.ny));
    st.gz = (int16_t)(cz - mul(les, st.nz));
    st.les = les;
    st.centreZ = cz;

    // The zenith is kept a little short of the horizon (the closer to the
    // ground, the closer it may go) so the numbers stay in range
    int shift = 0;
    for (int16_t t = cz; shift < 15 && (t < 0 ? (t & 0x4000) : !(t & 0x4000)); t = (int16_t)(t << 1)) shift++;
    int16_t maxAZS = (int16_t)(0x38B4 + shift * 48 / 15);
    int16_t clipped = azs;
    if (clipped < 0) { if (clipped < -maxAZS + 1) clipped = (int16_t)(-maxAZS + 1); }
    else if (clipped > maxAZS) clipped = maxAZS;
    st.sinAZS = sinA(clipped); st.cosAZS = cosA(clipped);

    // The ground point at the centre of the screen
    double tanZ = st.cosAZS ? (double)st.sinAZS / st.cosAZS : 0.0;
    int16_t c = clamp16(cz * tanZ);
    st.centreX = (int16_t)(cx + mul(c, st.sinAas));
    st.centreY = (int16_t)(cy - mul(c, st.cosAas));

    // Past the limit, the picture is moved down instead (Vof, the line the
    // centre of the screen moves to) and drawn a little taller
    st.vof = 0;
    st.cosAZS1 = st.cosAZS;
    if (clipped != azs) {
        double over = ((azs == -32768 ? -32767 : azs) - clipped) * kPi / 32768.0;
        // (the chip's short series for tan and 1/cos of the difference)
        double o2 = over * over;
        st.vof = clamp16(les * over * (1 + o2 / 3));
        st.cosAZS = clamp16(st.cosAZS * (1 + o2 / 2 + o2 * o2 * 5 / 24));
    }
    st.vOffset = mul(les, st.cosAZS);
    // Vva: the line of the horizon
    st.vva = st.sinAZS ? clamp16(-(double)st.vOffset * 32768.0 / st.sinAZS) : (int16_t)-32767;
}

void SNESDSP1::raster(int16_t vs, int16_t& a, int16_t& b, int16_t& c, int16_t& d)
{
    // How far the ground is on this line, relative to the screen: the
    // mode 7 scale (8.8) for the line
    int16_t den = (int16_t)(mul(vs, st.sinAzs) + st.vOffset);
    double k = den ? 256.0 * st.centreZ / den : (st.centreZ >= 0 ? 1e9 : -1e9);
    int16_t kh = clamp16(k);
    a = mul(kh, st.cosAas);
    c = mul(kh, st.sinAas);
    double sec = st.cosAZS ? 32768.0 / st.cosAZS : 1e9;
    int16_t kv = clamp16(k * sec);
    b = mul(kv, -st.sinAas);
    d = mul(kv, st.cosAas);
}

void SNESDSP1::project(int16_t x, int16_t y, int16_t z, int16_t& h, int16_t& v, int16_t& m)
{
    double px = (double)x - st.gx, py = (double)y - st.gy, pz = (double)z - st.gz;
    // Depth: the eye-to-screen distance less how far the point is toward the eye
    double depth = (double)(uint16_t)st.les - (px * st.nx + py * st.ny + pz * st.nz) / 32768.0;
    double scale = depth != 0 ? st.les / depth : 1e9;
    double across = (px * st.cosAas + py * st.sinAas) / 32768.0;
    double down = (px * mul(st.cosAZS, -st.sinAas) + py * mul(st.cosAZS, st.cosAas)
                   + pz * mul(-st.sinAZS, 0x7FFF)) / 32768.0;
    h = clamp16(across * scale);
    v = clamp16(down * scale);
    m = clamp16(scale * 256.0);
}

void SNESDSP1::target(int16_t h, int16_t v, int16_t& x, int16_t& y)
{
    int16_t den = (int16_t)(mul(v, st.sinAzs) + st.vOffset);
    double k = den ? 128.0 * st.centreZ / den : (st.centreZ >= 0 ? 1e9 : -1e9);
    double sec = st.cosAZS1 ? 32768.0 / st.cosAZS1 : 1e9;
    int16_t kh = clamp16(k), kv = clamp16(k * sec);
    int16_t ch = mul(kh, (int16_t)(h << 8)), cv = mul(kv, (int16_t)(v << 8));
    x = (int16_t)(st.centreX + mul(ch, st.cosAas) + mul(cv, -st.sinAas));
    y = (int16_t)(st.centreY - mul(ch, st.sinAas) + mul(cv, st.cosAas));
}

// A rotation matrix (turn about Z, then Y, then X) times scale / 2
void SNESDSP1::attitude(int16_t (&m)[3][3], int16_t scale, int16_t zr, int16_t yr, int16_t xr)
{
    int16_t sz = sinA(zr), cz = cosA(zr), sy = sinA(yr), cy = cosA(yr), sx = sinA(xr), cx = cosA(xr);
    int16_t s = (int16_t)(scale >> 1);
    int16_t scz = mul(s, cz), ssz = mul(s, sz);
    m[0][0] = mul(scz, cy);
    m[0][1] = (int16_t)-mul(ssz, cy);
    m[0][2] = mul(s, sy);
    m[1][0] = (int16_t)(mul(ssz, cx) + mul(mul(scz, sx), sy));
    m[1][1] = (int16_t)(mul(scz, cx) - mul(mul(ssz, sx), sy));
    m[1][2] = (int16_t)-mul(mul(s, sx), cy);
    m[2][0] = (int16_t)(mul(ssz, sx) - mul(mul(scz, cx), sy));
    m[2][1] = (int16_t)(mul(scz, sx) + mul(mul(ssz, cx), sy));
    m[2][2] = mul(mul(s, cx), cy);
}
