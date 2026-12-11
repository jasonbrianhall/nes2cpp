#include "APU.hpp"

#include <cmath>

// Integer only per sample: no floating point (slow on a 486DX, emulated on a
// 486SX). Each channel's phase is 32-bit fixed point and its step is worked
// out again only when its period changes; the mixer is two tables.
static const uint64_t CPU_HZ_INT = 1789773;

// One cycle per `cycleCycles` CPU cycles, as a 32.32 step per output sample
static uint64_t phaseStep(uint32_t cycleCycles, int rate)
{
    uint64_t den = (uint64_t)cycleCycles * (uint32_t)rate;
    return ((CPU_HZ_INT << 32) + den / 2) / den;
}

// Mixer (the usual non-linear formulas), scaled to the output's 30000 and
// kept with 16 fraction bits so the sum truncates like the float version did
static int32_t pulseMix[31];           // pulse 1 + pulse 2 (0-30)
static int32_t tndMix[16][241];        // [triangle][noise in 1/16 steps, 0-240], no PCM
static bool mixReady = false;
static void makeMix()
{
    for (int p = 0; p < 31; p++)
        pulseMix[p] = p ? (int32_t)std::floor(95.88 / (8128.0 / p + 100.0) * 30000.0 * 65536.0) : 0;
    for (int t = 0; t < 16; t++)
        for (int n = 0; n < 241; n++)
        {
            double in = t / 8227.0 + n / 16.0 / 12241.0;
            tndMix[t][n] = in > 0 ? (int32_t)std::floor(159.79 / (1.0 / in + 100.0) * 30000.0 * 65536.0) : 0;
        }
    mixReady = true;
}
static const uint8_t lengthTable[32] = {
    10, 254, 20, 2, 40, 4, 80, 6, 160, 8, 60, 10, 14, 12, 26, 14,
    12, 16, 24, 18, 48, 20, 96, 22, 192, 24, 72, 26, 16, 28, 32, 30};
static const uint8_t dutyTable[4][8] = {
    {0, 1, 0, 0, 0, 0, 0, 0}, {0, 1, 1, 0, 0, 0, 0, 0},
    {0, 1, 1, 1, 1, 0, 0, 0}, {1, 0, 0, 1, 1, 1, 1, 1}};
static const uint16_t noisePeriods[16] = {
    4, 8, 16, 32, 64, 96, 128, 160, 202, 254, 380, 508, 762, 1016, 2034, 4068};
static const uint8_t triangleSeq[32] = {
    15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0,
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};

void APU::Envelope::clock()
{
    if (start) { start = false; decay = 15; divider = period; return; }
    if (divider) { divider--; return; }
    divider = period;
    if (decay) decay--;
    else if (loop) decay = 15;
}

uint16_t APU::Pulse::sweepTarget() const
{
    uint16_t change = timer >> sweepShift;
    if (!sweepNegate) return timer + change;
    // Negate mode can't overflow, so it never mutes. Pulse 1's ones' complement
    // with shift 0 gives timer - timer - 1 = -1: kept unsigned, that wrapped to
    // $FFFF (> $7FF) and silenced the channel (Arkanoid writes $78 to $4001 for
    // every pulse 1 note, so its sound effects were missing)
    int target = (int)timer - change - (negateOnesComplement ? 1 : 0);
    return (uint16_t)(target < 0 ? 0 : target);
}

void APU::Pulse::clockSweep()
{
    if (sweepDivider == 0 && sweepEnabled && sweepShift && timer >= 8 && sweepTarget() <= 0x7ff)
        timer = sweepTarget();
    if (sweepDivider == 0 || sweepReload) { sweepDivider = sweepPeriod; sweepReload = false; }
    else sweepDivider--;
}

int APU::Pulse::sample(int rate)
{
    if (!enabled || length == 0 || timer < 8 || sweepTarget() > 0x7ff) return 0;
    if (timer != stepTimer) { step = (uint32_t)phaseStep(16u * (timer + 1), rate); stepTimer = timer; }
    phase += step;
    return dutyTable[duty][phase >> 29] * env.volume();
}

int APU::Triangle::sample(int rate)
{
    if (enabled && length && linear && timer >= 2)
    {
        if (timer != stepTimer) { step = (uint32_t)phaseStep(32u * (timer + 1), rate); stepTimer = timer; }
        phase += step;
    }
    // Stopped, the triangle holds its level as on the NES (dropping it to 0
    // made a pop); the output high-pass takes the held level away smoothly
    return triangleSeq[phase >> 27];
}

// Level in 1/16 steps (0-240). At the high rates (up to 10 LFSR steps per
// output sample) the output is the average over the sample's time, weighted
// by how long each bit lasted, as the NES's own circuit smooths it. Taking
// just the bit at the end of each sample turned that into loud full-band
// hiss: static, most audible in a note's quiet tail.
int APU::Noise::sample(int rate)
{
    if (periodIndex != stepIndex) { step = phaseStep(noisePeriods[periodIndex], rate); stepIndex = periodIndex; }
    uint64_t frac = clockAcc & 0xffffffffu;      // progress towards the next LFSR clock
    uint64_t left = step;                         // this sample's time, 32.32 LFSR periods
    uint64_t on = 0;                              // of which the output bit was 1
    while (frac + left >= (1ull << 32))
    {
        uint64_t part = (1ull << 32) - frac;      // until the clock
        if (!(shift & 1)) on += part;
        left -= part;
        frac = 0;
        uint16_t bit = (shift & 1) ^ ((shift >> (mode ? 6 : 1)) & 1);
        shift = (shift >> 1) | (bit << 14);
    }
    if (!(shift & 1)) on += left;
    clockAcc = frac + left;
    if (!enabled || length == 0) return 0;
    // on/step of the time high, times volume, in 1/16 steps (rounded)
    return (int)((on * 16 * env.volume() + step / 2) / step);
}

APU::APU(int sampleRate) : sampleRate(sampleRate)
{
    if (!mixReady) makeMix();
    pulse[1].negateOnesComplement = false;
    pulse[0].negateOnesComplement = true;
    hpR = (int32_t)std::floor(std::exp(-2.0 * 3.14159265358979 * 90.0 / sampleRate) * 65536.0 + 0.5);   // (no std::lround on DJGPP)
}

void APU::write(uint16_t address, uint8_t value)
{
    if (address <= 0x4007)
    {
        Pulse& p = pulse[(address - 0x4000) / 4];
        switch (address & 3)
        {
        case 0:
            p.duty = value >> 6;
            p.env.loop = (value & 0x20) != 0;
            p.env.constant = (value & 0x10) != 0;
            p.env.period = value & 0x0f;
            break;
        case 1:
            p.sweepEnabled = (value & 0x80) != 0;
            p.sweepPeriod = (value >> 4) & 7;
            p.sweepNegate = (value & 0x08) != 0;
            p.sweepShift = value & 7;
            p.sweepReload = true;
            break;
        case 2: p.timer = (p.timer & 0x700) | value; break;
        case 3:
            p.timer = (p.timer & 0xff) | ((value & 7) << 8);
            if (p.enabled) p.length = lengthTable[value >> 3];
            p.env.start = true;
            p.phase = 0;
            break;
        }
    }
    else switch (address)
    {
    case 0x4008:
        triangle.control = (value & 0x80) != 0;
        triangle.linearLoad = value & 0x7f;
        break;
    case 0x400a: triangle.timer = (triangle.timer & 0x700) | value; break;
    case 0x400b:
        triangle.timer = (triangle.timer & 0xff) | ((value & 7) << 8);
        if (triangle.enabled) triangle.length = lengthTable[value >> 3];
        triangle.reload = true;
        break;
    case 0x400c:
        noise.env.loop = (value & 0x20) != 0;
        noise.env.constant = (value & 0x10) != 0;
        noise.env.period = value & 0x0f;
        break;
    case 0x400e:
        noise.mode = (value & 0x80) != 0;
        noise.periodIndex = value & 0x0f;
        break;
    case 0x400f:
        if (noise.enabled) noise.length = lengthTable[value >> 3];
        noise.env.start = true;
        break;
    case 0x4015:
        pulse[0].enabled = value & 1;  if (!pulse[0].enabled) pulse[0].length = 0;
        pulse[1].enabled = value & 2;  if (!pulse[1].enabled) pulse[1].length = 0;
        triangle.enabled = value & 4;  if (!triangle.enabled) triangle.length = 0;
        noise.enabled = value & 8;     if (!noise.enabled) noise.length = 0;
        break;
    }
}

uint8_t APU::readStatus()
{
    return (pulse[0].length ? 1 : 0) | (pulse[1].length ? 2 : 0) |
           (triangle.length ? 4 : 0) | (noise.length ? 8 : 0);
}

void APU::quarterFrame()
{
    pulse[0].env.clock();
    pulse[1].env.clock();
    noise.env.clock();
    if (triangle.reload) triangle.linear = triangle.linearLoad;
    else if (triangle.linear) triangle.linear--;
    if (!triangle.control) triangle.reload = false;
}

void APU::halfFrame()
{
    for (Pulse& p : pulse)
    {
        if (p.length && !p.env.loop) p.length--;
        p.clockSweep();
    }
    if (triangle.length && !triangle.control) triangle.length--;
    if (noise.length && !noise.env.loop) noise.length--;
}

void APU::pcmWrite(uint8_t value, int cycle)
{
    if (value == 0) return;                      // MMC5 ignores $00 in write mode
    if (pcmCount < PCM_MAX)
    {
        pcmCycle[pcmCount] = (uint16_t)(cycle < 0 ? 0 : cycle > 0xffff ? 0xffff : cycle);
        pcmValue[pcmCount] = value;
        pcmCount++;
    }
}

void APU::endFrame(std::vector<int16_t>& out)
{
    endFrame(out, nullptr, nullptr);
}

void APU::endFrame(std::vector<int16_t>& out, Expansion expansion, void* ctx)
{
    int total = sampleRate / 60;
    uint32_t extDone = 0;                         // CPU cycles of expansion audio run this frame
    const int cyclesPerFrame = 29781;
    int produced = 0;
    uint16_t pcmNext = 0;
    out.reserve(out.size() + total);
    for (int step = 0; step < 4; step++)
    {
        quarterFrame();
        if (step & 1) halfFrame();
        int n = total / 4 + (step == 3 ? total % 4 : 0);
        for (int i = 0; i < n; i++)
        {
            int p = pulse[0].sample(sampleRate) + pulse[1].sample(sampleRate);
            int t = triangle.sample(sampleRate), no = noise.sample(sampleRate);
            // PCM level at this sample's moment in the frame
            if (pcmNext < pcmCount)
            {
                int at = (int)((long)produced * cyclesPerFrame / total);
                while (pcmNext < pcmCount && pcmCycle[pcmNext] <= at) pcmLevel = pcmValue[pcmNext++];
            }
            produced++;
            int32_t mix = pulseMix[p];
            if (pcmLevel >> 1)
            {
                // MMC5's PCM channel (rare): the formula with all three inputs
                double tndIn = t / 8227.0 + no / 16.0 / 12241.0 + (pcmLevel >> 1) / 22638.0;
                mix += (int32_t)std::floor(159.79 / (1.0 / tndIn + 100.0) * 30000.0 * 65536.0);
            }
            else
                mix += tndMix[t][no];
            if (expansion)
            {
                // the cycles up to this sample's end, averaged
                uint32_t upTo = (uint32_t)((long)produced * cyclesPerFrame / total);
                uint32_t n = upTo > extDone ? upTo - extDone : 0;
                if (n)
                {
                    float level = expansion(ctx, n) / (float)n;
                    mix += (int32_t)(level * 30000.0f * 65536.0f);
                    extDone = upTo;
                }
            }
            int32_t in = mix >> 16;
            if (!hpStarted) { hpPrevIn = in; hpStarted = true; }
            hpOut = ((int64_t)(in - hpPrevIn) << 16) + ((hpOut * hpR) >> 16);
            hpPrevIn = in;
            int32_t o = (int32_t)(hpOut >> 16);
            out.push_back((int16_t)(o > 32767 ? 32767 : o < -32768 ? -32768 : o));
        }
    }
    while (pcmNext < pcmCount) pcmLevel = pcmValue[pcmNext++];
    pcmCount = 0;
}
