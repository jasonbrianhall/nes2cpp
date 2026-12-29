#ifndef CRTMASK_HPP
#define CRTMASK_HPP

// Video > Filter "Scanlines" and "CRT": the picture as a TV or an arcade
// monitor showed it. Each frame:
//  1. brighten(): the 256x240 picture made a little brighter, to make up
//     for the dark lines that come next (brights go white a little sooner,
//     as on a CRT). A table look-up per pixel, before it is scaled up.
//  2. The front end draws it as usual, then a mask over it, multiplied in
//     by the renderer (the graphics card): mask() for the size the picture
//     has on the screen, made again only when that size changes.
//     Scanlines: a dark gap under each of the picture's lines, where the
//     beam of a TV left the screen unlit (a mask one pixel wide, stretched).
//     CRT: softer gaps, and the red, green and blue stripes of an
//     aperture-grille screen (Trinitron), three screen pixels a set.
// The gaps are worked out per screen row, averaged over the row, so the
// lines stay even at any zoom, 2x up; below 2x there is no room for them
// and the picture is shown plain (fits()).

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace crt {

enum Look { SCANLINES, CRT };

// Whether a picture of `lines` lines drawn `rows` screen rows high has room
// for lines between its lines
inline bool fits(int rows, int lines) { return lines > 0 && rows >= 2 * lines; }

// Step 1: n ARGB8888 pixels from src, brighter, into dst
inline void brighten(const uint32_t* src, uint32_t* dst, size_t n, Look look)
{
    static uint8_t table[2][256];
    static bool made = false;
    if (!made) {
        for (int k = 0; k < 2; k++)
            for (int v = 0; v < 256; v++) {
                int b = (int)(v * (k == SCANLINES ? 1.22 : 1.33) + 0.5);
                table[k][v] = (uint8_t)(b > 255 ? 255 : b);
            }
        made = true;
    }
    const uint8_t* t = table[look];
    for (size_t i = 0; i < n; i++) {
        uint32_t c = src[i];
        dst[i] = 0xFF000000u | (uint32_t)t[(c >> 16) & 0xFF] << 16 | (uint32_t)t[(c >> 8) & 0xFF] << 8 | t[c & 0xFF];
    }
}

// Brightness (0-1) at `frac` (0 = top, 1 = bottom) of one of the picture's
// lines: full on the line, `gapLevel` in the gap at its bottom, with a soft
// edge between the two
inline double lineLevel(double frac, Look look)
{
    const double gap = 0.42, soft = 0.12;
    const double gapLevel = look == SCANLINES ? 0.32 : 0.52;
    double d = (frac - (1.0 - gap)) / soft;          // 0 where the gap starts
    if (d <= 0) return 1.0;
    if (d >= 1) return gapLevel;
    double s = d * d * (3 - 2 * d);                  // smoothstep
    return 1.0 + (gapLevel - 1.0) * s;
}

// The line mask: `rows` pixels (ARGB8888, grey), one per screen row of the
// picture. `nearest`: the picture is stretched with nearest neighbour, so
// each line takes whole rows (some one more than others), and the gap goes
// at the bottom of the rows each line really got.
inline void lineMask(std::vector<uint32_t>& out, int rows, int lines, bool nearest, Look look)
{
    out.assign(rows > 0 ? rows : 0, 0xFFFFFFFFu);
    if (!fits(rows, lines)) return;
    std::vector<int> first(rows), count(rows);
    if (nearest) {
        // the line each row shows, as the renderer picks it
        int start = 0;
        for (int y = 0; y <= rows; y++) {
            int line = y < rows ? (int)((y + 0.5) * lines / rows) : -1;
            int prev = y > 0 ? (int)((y - 0.5) * lines / rows) : -1;
            if (y > 0 && line != prev) {
                for (int k = start; k < y; k++) { first[k] = start; count[k] = y - start; }
                start = y;
            }
        }
    }
    const int N = 16;   // samples per row
    for (int y = 0; y < rows; y++) {
        double sum = 0;
        for (int i = 0; i < N; i++) {
            double frac;
            if (nearest) {
                frac = (y - first[y] + (i + 0.5) / N) / count[y];
            } else {
                double t = (y + (i + 0.5) / N) * lines / rows;
                frac = t - std::floor(t);
            }
            sum += lineLevel(frac, look);
        }
        int v = (int)(sum / N * 255 + 0.5);
        out[y] = 0xFF000000u | (uint32_t)v << 16 | (uint32_t)v << 8 | (uint32_t)v;
    }
}

// The stripes: `cols` pixels (ARGB8888), one per screen column of the
// picture, red, green and blue in turn
inline void stripeMask(std::vector<uint32_t>& out, int cols)
{
    const uint32_t lo = 200;   // the other two colours in a stripe
    static const uint32_t triad[3] = {
        0xFF000000u | 255u << 16 | lo << 8 | lo,
        0xFF000000u | lo << 16 | 255u << 8 | lo,
        0xFF000000u | lo << 16 | lo << 8 | 255u,
    };
    out.resize(cols > 0 ? cols : 0);
    for (int x = 0; x < cols; x++) out[x] = triad[x % 3];
}

// Step 2's mask for a picture `w` x `h` screen pixels with `lines` lines:
// Scanlines 1 x h (stretched across), CRT w x h. Its size goes in *mw, *mh.
inline void mask(std::vector<uint32_t>& out, int* mw, int* mh, int w, int h, int lines, bool nearest, Look look)
{
    std::vector<uint32_t> rows;
    lineMask(rows, h, lines, nearest, look);
    if (look == SCANLINES) { out.swap(rows); *mw = 1; *mh = h; return; }
    std::vector<uint32_t> cols;
    stripeMask(cols, w);
    out.resize((size_t)w * h);
    for (int y = 0; y < h; y++) {
        uint32_t r = rows[y] & 0xFF;   // grey: one channel says it
        uint32_t* d = &out[(size_t)y * w];
        for (int x = 0; x < w; x++) {
            uint32_t c = cols[x];
            d[x] = 0xFF000000u | (((c >> 16) & 0xFF) * r / 255) << 16 | (((c >> 8) & 0xFF) * r / 255) << 8 | (c & 0xFF) * r / 255;
        }
    }
    *mw = w; *mh = h;
}

} // namespace crt

#endif // CRTMASK_HPP
