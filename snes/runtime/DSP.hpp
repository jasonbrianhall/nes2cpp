#ifndef SNES_DSP_HPP
#define SNES_DSP_HPP

/*
 * The S-DSP: eight voices playing BRR-compressed samples from audio RAM,
 * each with pitch (and pitch modulation from the voice before it), 4-point
 * gaussian interpolation, an ADSR or GAIN envelope and left/right volume;
 * a noise generator; and the echo: a delay line kept in audio RAM, an
 * 8-tap FIR filter and feedback. Output: 32 kHz signed 16-bit stereo.
 *
 * Runs a sample at a time (the SPC700's bus calls sample() every 32 of
 * its cycles), which keeps it fast enough for the MS-DOS build. The real
 * chip spreads a sample's work over those 32 cycles, so a register write
 * takes effect at the next sample boundary here instead of part-way.
 */

#include <cstdint>
#include "StateIO.hpp"

class SNESDSP
{
public:
    explicit SNESDSP(uint8_t* aram) : ram(aram) {}

    void reset();                       // power on
    uint8_t read(uint8_t addr) const { return regs[addr & 0x7F]; }
    void write(uint8_t addr, uint8_t value);

    // Run one sample; returns it (left, right)
    void sample(int16_t& left, int16_t& right);

    void serialize(StateIO& s);

private:
    // Global registers
    enum {
        MVOLL = 0x0C, MVOLR = 0x1C, EVOLL = 0x2C, EVOLR = 0x3C, KON = 0x4C, KOFF = 0x5C,
        FLG = 0x6C, ENDX = 0x7C, EFB = 0x0D, PMON = 0x2D, NON = 0x3D, EON = 0x4D,
        DIR = 0x5D, ESA = 0x6D, EDL = 0x7D, FIR = 0x0F
    };
    // Voice registers (voice n at n * $10)
    enum { VOLL = 0, VOLR = 1, PITCHL = 2, PITCHH = 3, SRCN = 4, ADSR1 = 5, ADSR2 = 6,
           GAIN = 7, ENVX = 8, OUTX = 9 };
    enum EnvMode : uint8_t { RELEASE, ATTACK, DECAY, SUSTAIN };

    struct Voice {
        int16_t buf[12];          // the last 12 decoded samples, a ring
        uint8_t bufPos;           // where the next 4 go (the oldest sample)
        uint16_t interpPos;       // 4.12 fixed point, within the 4 newest
        uint16_t brrAddr;         // current BRR block
        uint8_t brrOffset;        // next byte pair in it (1, 3, 5, 7)
        uint8_t konDelay;         // samples left of the key-on start-up
        uint8_t envMode;
        int16_t env;              // 0-$7FF
        int16_t hiddenEnv;        // the value before the rate counter decides
    };

    uint8_t* ram;
    uint8_t regs[128];
    Voice v[8];

    uint16_t counter;             // the global rate counter
    uint16_t rateLeft[32];        // samples until each rate next fires (from counter)
    uint32_t fired;               // the rates that fire this sample
    bool everyOther;              // KON/KOFF are polled every other sample
    uint8_t newKon, kon, koff;
    uint16_t noise;               // 15-bit LFSR
    uint16_t echoOffset, echoLength;
    int16_t echoHist[8][2];       // the last 8 echo samples read, a ring
    uint8_t echoHistPos;

    bool rateTick(int rate) const { return (fired >> rate) & 1; }
    void syncRates();
    void runVoice(int n, int& pmodIn, int& mainL, int& mainR, int& echoL, int& echoR);
    void runEnvelope(Voice& vo, const uint8_t* vr);
    void decodeBRR(Voice& vo, uint8_t header);
    uint16_t dirEntry(int srcn, int which) const;
};

#endif
