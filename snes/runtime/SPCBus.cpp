#include "SPCBus.hpp"
#include "SnesStats.hpp"
#include <cstring>

// The boot ROM at $FFC0: clears page 0, says it's ready ($AA $BB on ports
// 0-1) and then loads blocks the main CPU sends through the ports
const uint8_t SPCBus::IPL[64] = {
    0xCD, 0xEF, 0xBD, 0xE8, 0x00, 0xC6, 0x1D, 0xD0, 0xFC, 0x8F, 0xAA, 0xF4, 0x8F, 0xBB, 0xF5, 0x78,
    0xCC, 0xF4, 0xD0, 0xFB, 0x2F, 0x19, 0xEB, 0xF4, 0xD0, 0xFC, 0x7E, 0xF4, 0xD0, 0x0B, 0xE4, 0xF5,
    0xCB, 0xF4, 0xD7, 0x00, 0xFC, 0xD0, 0xF3, 0xAB, 0x01, 0x10, 0xEF, 0x7E, 0xF4, 0x10, 0xEB, 0xBA,
    0xF6, 0xDA, 0x00, 0xBA, 0xF4, 0xC4, 0xF4, 0xDD, 0x5D, 0xD0, 0xDB, 0x1F, 0x00, 0x00, 0xC0, 0xFF
};

void SPCBus::reset()
{
    memset(ram, 0, sizeof ram);
    dsp.reset();
    cycles = 0;
    sampleCount = 0;
    memset(timer, 0, sizeof timer);
    control = 0x80;
    dspAddr = 0;
    memset(toSPC, 0, sizeof toSPC);
    memset(fromSPC, 0, sizeof fromSPC);
    aux[0] = aux[1] = 0;
    iplEnabled = true;
}

void SPCBus::dspSample()
{
    SnesStats::Scope stats(SnesStats::APU_DSP);
    int16_t l, r;
    dsp.sample(l, r);
    if (sampleCount == SAMPLE_CAP) return;     // not collected: drop
    samples[sampleCount * 2] = l;
    samples[sampleCount * 2 + 1] = r;
    sampleCount++;
}

uint8_t SPCBus::readIO(uint16_t a)
{
    switch (a) {
    case 0xF2: return dspAddr;
    case 0xF3: return dsp.read(dspAddr);
    case 0xF4: case 0xF5: case 0xF6: case 0xF7: return toSPC[a - 0xF4];
    case 0xF8: case 0xF9: return aux[a - 0xF8];
    case 0xFD: case 0xFE: case 0xFF: {
        Timer& t = timer[a - 0xFD];
        uint8_t v = t.out;
        t.out = 0;
        return v;
    }
    default: return 0;                          // $F0, $F1, $FA-$FC: write-only
    }
}

void SPCBus::writeIO(uint16_t a, uint8_t v)
{
    switch (a) {
    case 0xF1:
        for (int i = 0; i < 3; i++) {
            bool on = v & (1 << i);
            if (on && !timer[i].enabled) { timer[i].stage = 0; timer[i].out = 0; }
            timer[i].enabled = on;
        }
        if (v & 0x10) toSPC[0] = toSPC[1] = 0;
        if (v & 0x20) toSPC[2] = toSPC[3] = 0;
        iplEnabled = v & 0x80;
        control = v;
        break;
    case 0xF2: dspAddr = v; break;
    case 0xF3: if (dspAddr < 0x80) dsp.write(dspAddr, v); break;
    case 0xF4: case 0xF5: case 0xF6: case 0xF7: fromSPC[a - 0xF4] = v; break;
    case 0xF8: case 0xF9: aux[a - 0xF8] = v; break;
    case 0xFA: case 0xFB: case 0xFC: timer[a - 0xFA].target = v; break;
    default: break;                             // $F0 (test), counters
    }
}

void SPCBus::serialize(StateIO& s)
{
    s.bytes(ram, sizeof ram);
    dsp.serialize(s);
    s.pod(cycles);
    s.bytes(timer, sizeof timer);
    s.pod(control); s.pod(dspAddr);
    s.bytes(toSPC, sizeof toSPC);
    s.bytes(fromSPC, sizeof fromSPC);
    s.bytes(aux, sizeof aux);
    s.pod(iplEnabled);
}
