#ifndef SNES_DSP1_HPP
#define SNES_DSP1_HPP

/*
 * The DSP-1 math coprocessor (an NEC uPD77C25 with Nintendo's program), as
 * used by Super Mario Kart, Pilotwings and about a dozen other cartridges.
 *
 * This is a high-level version: each command is worked out from what it
 * computes (3D rotation, projection onto the screen, the mode 7 matrix for
 * each line, ...), not by running the chip's program, which isn't included.
 * Results can differ from the real chip in the last bit or so; games only
 * use them for positions and pictures, so that doesn't show.
 *
 * The SNES side: a data register (DR) that takes a command byte, then its
 * parameters as 16-bit words, low byte first, and gives the results the
 * same way; and a status register (SR) whose bit 7 says the chip is ready.
 * Results here are ready at once, so SR always reads $80.
 */

#include <cstdint>
#include "StateIO.hpp"

class SNESDSP1
{
public:
    void reset();
    uint8_t readDR();
    void writeDR(uint8_t v);
    uint8_t readSR() const { return 0x80; }
    void serialize(StateIO& s) { s.pod(st); }

private:
    struct State {
        // The command being given
        uint8_t command;
        uint8_t waiting;          // waiting for a command byte
        uint8_t inCount, inIndex; // parameter bytes wanted / had
        uint8_t in[14];
        uint8_t out[16];
        uint16_t outCount, outIndex;
        // Set by Parameter (02) and used by Raster, Project and Target
        int16_t sinAas, cosAas, sinAzs, cosAzs;   // azimuth and zenith as given
        int16_t sinAZS, cosAZS;                    // zenith after clipping (cos: and the stretch past it)
        int16_t cosAZS1;                           // cos of the clipped zenith
        int16_t nx, ny, nz;                        // unit vector from the screen to the eye
        int16_t centreX, centreY, centreZ;         // centre of the screen on the ground / its height
        int16_t gx, gy, gz;                        // the eye
        int16_t les;                               // eye to screen distance
        int16_t vOffset;                           // les * cos(clipped zenith)
        int16_t vof, vva;                          // Parameter's first two results
        int16_t rasterLine;                        // Raster (0A): the next line
        // Attitude matrices A, B and C (01, 11, 21)
        int16_t matrix[3][3][3];
    } st;

    void execute();
    void rasterOut();
    int16_t word(int i) const { return (int16_t)(st.in[i * 2] | (st.in[i * 2 + 1] << 8)); }
    void result(int i, int16_t v) { st.out[i * 2] = (uint8_t)v; st.out[i * 2 + 1] = (uint8_t)((uint16_t)v >> 8); }

    void parameter(int16_t fx, int16_t fy, int16_t fz, int16_t lfe, int16_t les, int16_t aas, int16_t azs);
    void raster(int16_t vs, int16_t& a, int16_t& b, int16_t& c, int16_t& d);
    void project(int16_t x, int16_t y, int16_t z, int16_t& h, int16_t& v, int16_t& m);
    void target(int16_t h, int16_t v, int16_t& x, int16_t& y);
    void attitude(int16_t (&m)[3][3], int16_t scale, int16_t zr, int16_t yr, int16_t xr);
};

#endif
