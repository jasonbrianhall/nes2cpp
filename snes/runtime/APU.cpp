#include "APU.hpp"
#include "SnesStats.hpp"
#include <cstring>

// The SPC700 clock: 32 cycles a DSP sample, and the DSP's real rate is
// close to 32040 Hz (the nominal 32000 runs a little fast on hardware)
static const uint32_t SPC_HZ = 32040 * 32;
static const uint32_t DSP_HZ = 32040;

void SNESAPU::reset(bool pal)
{
    masterHz = pal ? 21281370 : 21477272;
    spc.reset();
    smp.reset();
    lastMaster = 0;
    frac = 0;
    target = spc.cycles;
    phase = 0;
    prevL = prevR = 0;
#ifndef __DJGPP__
    std::lock_guard<std::mutex> lock(ringMutex);
#endif
    ringRead = ringCount = 0;
    lastL = lastR = 0;
}

void SNESAPU::runTo(uint64_t masterClock)
{
    if (masterClock <= lastMaster) return;
    frac += (masterClock - lastMaster) * SPC_HZ;
    lastMaster = masterClock;
    target += frac / masterHz;
    frac %= masterHz;
    if (spc.cycles >= target) return;
    if (SnesStats::on) { runMeasured(); return; }
    do smp.step(); while (spc.cycles < target);
}

SNES_STATS_COLD void SNESAPU::runMeasured()
{
    SnesStats::Scope stats(SnesStats::APU_SPC);
    while (spc.cycles < target) smp.step();
}

void SNESAPU::endFrame(uint64_t masterClock)
{
    runTo(masterClock);
    collect();
}

void SNESAPU::setOutput(int rate, bool s16Stereo)
{
    outRate = rate > 0 ? rate : 48000;
    s16 = s16Stereo;
    step = (uint32_t)(((uint64_t)DSP_HZ << 16) / outRate);
}

// DSP samples to output frames, into the ring
void SNESAPU::collect()
{
    SnesStats::Scope stats(SnesStats::APU_DSP);
    if (!step) setOutput(outRate, s16);
    int n = spc.sampleCount;
    spc.sampleCount = 0;
    if (!n) return;
#ifndef __DJGPP__
    std::lock_guard<std::mutex> lock(ringMutex);
#endif
    for (int i = 0; i < n; i++) {
        int l = spc.samples[i * 2], r = spc.samples[i * 2 + 1];
        while (phase < 0x10000) {
            int ol = prevL + (((l - prevL) * (int)phase) >> 16);
            int orr = prevR + (((r - prevR) * (int)phase) >> 16);
            if (ringCount == RING) {          // full: drop the oldest
                ringRead = (ringRead + 1) % RING;
                ringCount--;
            }
            int w = (ringRead + ringCount) % RING;
            ring[w * 2] = (int16_t)ol;
            ring[w * 2 + 1] = (int16_t)orr;
            ringCount++;
            phase += step;
        }
        phase -= 0x10000;
        prevL = l;
        prevR = r;
    }
}

void SNESAPU::mix(uint8_t* stream, int length)
{
#ifndef __DJGPP__
    std::lock_guard<std::mutex> lock(ringMutex);
#endif
    int frames = s16 ? length / 4 : length;
    for (int i = 0; i < frames; i++) {
        if (ringCount) {                      // else hold the last (no pop)
            lastL = ring[ringRead * 2];
            lastR = ring[ringRead * 2 + 1];
            ringRead = (ringRead + 1) % RING;
            ringCount--;
        }
        if (s16) {
            int16_t* o = (int16_t*)stream + i * 2;
            o[0] = lastL;
            o[1] = lastR;
        } else {
            stream[i] = (uint8_t)(int8_t)((lastL + lastR) >> 9);
        }
    }
}

void SNESAPU::drain(std::vector<int16_t>& out)
{
#ifndef __DJGPP__
    std::lock_guard<std::mutex> lock(ringMutex);
#endif
    for (; ringCount; ringCount--) {
        out.push_back(ring[ringRead * 2]);
        out.push_back(ring[ringRead * 2 + 1]);
        ringRead = (ringRead + 1) % RING;
    }
}

void SNESAPU::serialize(StateIO& s)
{
    spc.serialize(s);
    smp.serialize(s);
    s.pod(masterHz);
    s.pod(lastMaster); s.pod(frac); s.pod(target);
    if (s.loading()) spc.sampleCount = 0;
}
