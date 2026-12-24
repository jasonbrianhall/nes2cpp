#ifndef SNES_SPCBUS_HPP
#define SNES_SPCBUS_HPP

/*
 * The SPC700's side of the APU: 64 KB of audio RAM, the 64-byte IPL boot
 * ROM, the I/O registers at $F0-$FF (the DSP's address/data pair, the four
 * ports to the main CPU, three timers) and the clock that drives the DSP.
 *
 * Every read(), write() and idle() is one SPC700 cycle (1.024 MHz): the
 * timers count on (T0/T1 at 8 kHz, T2 at 64 kHz) and every 32nd cycle the
 * DSP makes a sample, kept in samples[] until the APU collects them.
 */

#include <cstdint>
#include "DSP.hpp"
#include "StateIO.hpp"

class SPCBus
{
public:
    SPCBus() : dsp(static_cast<uint8_t*>(ram)) {}

    void reset();
    uint8_t read(uint16_t a)
    {
        tick();
        if (a >= 0xF0 && a < 0x100) return readIO(a);
        if (a >= 0xFFC0 && iplEnabled) return IPL[a & 0x3F];
        return ram[a];
    }
    void write(uint16_t a, uint8_t v)
    {
        tick();
        if (a >= 0xF0 && a < 0x100) writeIO(a, v);
        ram[a] = v;                  // I/O writes reach the RAM below too
    }
    void idle() { tick(); }

    // The main CPU's side of the ports ($2140-$2143)
    uint8_t cpuRead(int port) const { return fromSPC[port & 3]; }
    void cpuWrite(int port, uint8_t v) { toSPC[port & 3] = v; }

    void serialize(StateIO& s);

    uint8_t ram[0x10000];
    SNESDSP dsp;
    uint64_t cycles = 0;              // SPC700 cycles since power on

    // DSP output not yet collected: stereo pairs at 32 kHz
    enum { SAMPLE_CAP = 4096 };
    int16_t samples[SAMPLE_CAP * 2];
    int sampleCount = 0;

    static const uint8_t IPL[64];

private:
    struct Timer {
        uint8_t target;               // $FA-$FC (0 counts 256)
        uint8_t stage;                // counts up to the target
        uint8_t out;                  // 4-bit output, $FD-$FF (read clears)
        bool enabled;
    };
    Timer timer[3];
    uint8_t control;                  // $F1
    uint8_t dspAddr;                  // $F2
    uint8_t toSPC[4], fromSPC[4];     // $F4-$F7 in and out
    uint8_t aux[2];                   // $F8, $F9
    bool iplEnabled;

    void tick()
    {
        cycles++;
        if (!(cycles & 15)) {
            stepTimer(timer[2]);
            if (!(cycles & 127)) { stepTimer(timer[0]); stepTimer(timer[1]); }
        }
        if (!(cycles & 31)) dspSample();
    }
    static void stepTimer(Timer& t)
    {
        if (!t.enabled) return;
        if (++t.stage == t.target) { t.stage = 0; t.out = (t.out + 1) & 15; }
    }
    void dspSample();
    uint8_t readIO(uint16_t a);
    void writeIO(uint16_t a, uint8_t v);
};

#endif
