#ifndef SNES_APU_HPP
#define SNES_APU_HPP

/*
 * The sound side: the SPC700 CPU with its 64 KB of audio RAM and timers
 * (SPCBus), and the S-DSP, talking to the main CPU through four ports
 * ($2140-$2143).
 *
 * The SPC700 runs behind the main CPU and catches up whenever the main CPU
 * touches a port, and at the end of each frame. The DSP's 32 kHz stereo is
 * then resampled to the rate the front end opened and kept in a ring for
 * the audio callback (which, like WarpNES's, drops the oldest sound when
 * fast-forwarding).
 */

#include <cstdint>
#include <vector>
#ifndef __DJGPP__
#include <mutex>
#endif
#include "SPCBus.hpp"
#include "SPC700.hpp"
#include "StateIO.hpp"

class SNESAPU
{
public:
    SNESAPU() : smp(spc) {}

    void reset(bool pal);

    // $2140-$2143, at the main CPU's master clock
    uint8_t cpuRead(int port, uint64_t masterClock) { runTo(masterClock); return spc.cpuRead(port); }
    void cpuWrite(int port, uint8_t v, uint64_t masterClock) { runTo(masterClock); spc.cpuWrite(port, v); }

    // Catch up to the main CPU (master clocks since power on)
    void runTo(uint64_t masterClock);
    void runMeasured();               // (runTo with SnesStats on)
    // At the end of a frame: catch up and hand the new sound to the ring
    void endFrame(uint64_t masterClock);

    // The format the front end opened: 16-bit stereo, or 8-bit mono
    void setOutput(int rate, bool s16Stereo);
    // Fill the audio callback's buffer (bytes) from the ring
    void mix(uint8_t* stream, int length);
    // Or take everything in the ring at once, as 16-bit stereo frames (L, R)
    // added to out: for a front end that queues the sound itself (nes2cpp's)
    void drain(std::vector<int16_t>& out);

    void serialize(StateIO& s);

    const SPC700& cpu() const { return smp; }
    SPCBus& bus() { return spc; }

private:
    SPCBus spc;
    SPC700 smp;

    // Clock conversion: master clocks to SPC700 cycles
    uint32_t masterHz = 21477272;
    uint64_t lastMaster = 0, frac = 0, target = 0;

    // Resampler (32040 Hz to the output rate), linear
    int outRate = 48000;
    bool s16 = true;
    uint32_t step = 0, phase = 0;    // 16.16, in DSP samples
    int16_t prevL = 0, prevR = 0;

    // Output ring of stereo frames
    enum { RING = 4096 };
    int16_t ring[RING * 2];
    int ringRead = 0, ringCount = 0;
    int16_t lastL = 0, lastR = 0;
#ifndef __DJGPP__
    std::mutex ringMutex;
#endif
    void collect();
};

#endif
