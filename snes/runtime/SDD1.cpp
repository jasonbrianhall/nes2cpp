#include "SDD1.hpp"

// ---------------------------------------------------------------- registers

void SNESSDD1::reset()
{
    enable = armed = 0;
    mmc[0] = 0; mmc[1] = 1; mmc[2] = 2; mmc[3] = 3;
    for (int i = 0; i < 8; i++) { dmaAddr[i] = 0; dmaSize[i] = 0; }
    streaming = false;
    st = Stream();
}

uint8_t SNESSDD1::ioRead(uint16_t a, uint8_t openBus) const
{
    switch (a & 0x0F) {
    case 0x0: return enable;
    case 0x1: return armed;
    case 0x4: case 0x5: case 0x6: case 0x7: return mmc[(a & 0x0F) - 4];
    }
    return openBus;
}

void SNESSDD1::ioWrite(uint16_t a, uint8_t v)
{
    switch (a & 0x0F) {
    case 0x0: enable = v; break;
    case 0x1: armed = v; break;
    case 0x4: case 0x5: case 0x6: case 0x7:
        mmc[(a & 0x0F) - 4] = v & 0x8F;
        break;
    }
}

void SNESSDD1::dmaWrite(uint16_t a, uint8_t v)
{
    int c = (a >> 4) & 7;
    switch (a & 0x0F) {
    case 0x2: dmaAddr[c] = (dmaAddr[c] & 0xFFFF00) | v; break;
    case 0x3: dmaAddr[c] = (dmaAddr[c] & 0xFF00FF) | ((uint32_t)v << 8); break;
    case 0x4: dmaAddr[c] = (dmaAddr[c] & 0x00FFFF) | ((uint32_t)v << 16); break;
    case 0x5: dmaSize[c] = (uint16_t)((dmaSize[c] & 0xFF00) | v); break;
    case 0x6: dmaSize[c] = (uint16_t)((dmaSize[c] & 0x00FF) | (v << 8)); break;
    }
}

// The DMA reads its source address over and over (the games use a fixed
// source), each read the next decompressed byte. A size of 0 is 65536.
bool SNESSDD1::decompressedRead(uint32_t addr, uint8_t& v)
{
    uint8_t live = enable & armed;
    if (!live) return false;
    for (int c = 0; c < 8; c++) {
        if (!(live & (1 << c)) || addr != dmaAddr[c]) continue;
        if (!streaming) { start(addr); streaming = true; }
        v = nextByte();
        if (--dmaSize[c] == 0) {
            streaming = false;
            armed &= (uint8_t)~(1 << c);
        }
        return true;
    }
    return false;
}

void SNESSDD1::serialize(StateIO& s)
{
    s.pod(enable); s.pod(armed);
    s.bytes(mmc, sizeof mmc);
    s.bytes(dmaAddr, sizeof dmaAddr);
    s.bytes(dmaSize, sizeof dmaSize);
    s.pod(streaming);
    s.pod(st.inAddr); s.pod(st.inBit);
    s.bytes(st.runLeft, sizeof st.runLeft);
    s.bytes(st.lpsNext, sizeof st.lpsNext);
    s.bytes(st.state, sizeof st.state);
    s.bytes(st.mps, sizeof st.mps);
    s.pod(st.planes); s.pod(st.contextMode); s.pod(st.plane); s.pod(st.bitCount);
    s.bytes(st.history, sizeof st.history);
    s.pod(st.havePair); s.pod(st.pair);
}

// ---------------------------------------------------------------- the decompressor
//
// The stream's first byte: bits 7-6 the layout of the bit planes (0: 2 bpp
// tiles, 1: 8 bpp, 2: 4 bpp, 3: one byte at a time, low bit first), bits 5-4
// which neighbouring bits make the context. The coded bits start after those
// four bits.

void SNESSDD1::start(uint32_t addr)
{
    st = Stream();
    uint8_t head = rom(addr);
    st.inAddr = addr;
    st.inBit = 4;
    st.planes = head >> 6;
    st.contextMode = (head >> 4) & 3;
    // (each bit first moves the plane on: these make the first one plane 0)
    static const uint8_t firstPlane[4] = { 1, 7, 3, 0 };
    st.plane = firstPlane[st.planes];
}

// The next codeword for Golomb code `len` (0-7): a 0 bit, or a 1 bit and
// `len` more bits. Returned left-aligned in a byte.
uint8_t SNESSDD1::codeword(int len)
{
    uint8_t w = (uint8_t)(rom(st.inAddr) << st.inBit);
    st.inBit++;
    if (w & 0x80) {
        w |= rom(st.inAddr + 1) >> (9 - st.inBit);
        st.inBit += (uint8_t)len;
    }
    if (st.inBit & 8) {
        st.inAddr++;
        st.inBit &= 7;
    }
    return w;
}

// The next bit from code `code`'s runs: a run is some more probable bits
// (0s here), maybe ended by one less probable bit (a 1). A 0 codeword is a
// full run of 2^code 0s; 1 + n bits is a run of fewer 0s and a 1, where the
// count is n read backwards and inverted.
uint8_t SNESSDD1::runBit(int code, bool& runEnded)
{
    if (!st.runLeft[code] && !st.lpsNext[code]) {
        uint8_t w = codeword(code);
        if (w & 0x80) {
            uint8_t n = (uint8_t)((w >> (7 - code)) & ((1 << code) - 1)), rev = 0;
            for (int i = 0; i < code; i++) rev |= (uint8_t)(((n >> i) & 1) << (code - 1 - i));
            st.runLeft[code] = (uint8_t)(~rev & ((1 << code) - 1));
            st.lpsNext[code] = 1;
        } else {
            st.runLeft[code] = (uint8_t)(1 << code);
        }
    }
    uint8_t bit;
    if (st.runLeft[code]) { st.runLeft[code]--; bit = 0; }
    else { st.lpsNext[code] = 0; bit = 1; }
    runEnded = !st.runLeft[code] && !st.lpsNext[code];
    return bit;
}

// The 33 probability states: the Golomb code each uses, and the state after
// a run that ends with the more probable bit, or with the less probable one.
// 0 and 25-32 are where a context starts and climbs fast; 1-24 the steady
// ones. In states 0 and 1 a run ending with the less probable bit swaps which
// bit is the more probable.
static const uint8_t SDD1_STATES[33][3] = {
    {0,25,25}, {0, 2, 1}, {0, 3, 1}, {0, 4, 2}, {0, 5, 3}, {1, 6, 4}, {1, 7, 5},
    {1, 8, 6}, {1, 9, 7}, {2,10, 8}, {2,11, 9}, {2,12,10}, {2,13,11}, {3,14,12},
    {3,15,13}, {3,16,14}, {3,17,15}, {4,18,16}, {4,19,17}, {5,20,18}, {5,21,19},
    {6,22,20}, {6,23,21}, {7,24,22}, {7,24,23}, {0,26, 1}, {1,27, 2}, {2,28, 4},
    {3,29, 8}, {4,30,12}, {5,31,16}, {6,32,18}, {7,24,22},
};

uint8_t SNESSDD1::contextBit(int context)
{
    uint8_t s = st.state[context], mps = st.mps[context];
    bool ended;
    uint8_t bit = runBit(SDD1_STATES[s][0], ended);
    if (ended) {
        if (bit) {
            if (s < 2) st.mps[context] ^= 1;
            st.state[context] = SDD1_STATES[s][2];
        } else {
            st.state[context] = SDD1_STATES[s][1];
        }
    }
    return bit ^ mps;
}

// The next decoded bit: which plane it's in, and its context from the bits
// decoded before it in that plane
uint8_t SNESSDD1::modelBit()
{
    switch (st.planes) {
    case 0: st.plane ^= 1; break;                              // 2 bpp: planes 0,1
    case 1:                                                    // 8 bpp: 0,1 then 2,3 ... every 128 bits
        st.plane ^= 1;
        if (!(st.bitCount & 0x7F)) st.plane = (st.plane + 2) & 7;
        break;
    case 2:                                                    // 4 bpp: 0,1 then 2,3
        st.plane ^= 1;
        if (!(st.bitCount & 0x7F)) st.plane ^= 2;
        break;
    case 3: st.plane = st.bitCount & 7; break;                 // bytes
    }
    uint16_t& h = st.history[st.plane];
    int context = (st.plane & 1) << 4;
    switch (st.contextMode) {
    case 0: context |= ((h & 0x01C0) >> 5) | (h & 1); break;
    case 1: context |= ((h & 0x0180) >> 5) | (h & 1); break;
    case 2: context |= ((h & 0x00C0) >> 5) | (h & 1); break;
    case 3: context |= ((h & 0x0180) >> 5) | (h & 3); break;
    }
    uint8_t bit = contextBit(context);
    h = (uint16_t)((h << 1) | bit);
    st.bitCount++;
    return bit;
}

// Tiles come out a row at a time as byte pairs, the two planes' bits
// interleaved (decoded together, the second byte kept for the next read);
// layout 3 is one byte at a time, low bit first.
uint8_t SNESSDD1::nextByte()
{
    if (st.planes == 3) {
        uint8_t v = 0;
        for (int i = 0; i < 8; i++) v |= (uint8_t)(modelBit() << i);
        return v;
    }
    if (st.havePair) { st.havePair = false; return st.pair; }
    uint8_t a = 0, b = 0;
    for (int i = 7; i >= 0; i--) {
        a |= (uint8_t)(modelBit() << i);
        b |= (uint8_t)(modelBit() << i);
    }
    st.pair = b;
    st.havePair = true;
    return a;
}

void SNESSDD1::decompress(uint32_t addr, uint8_t* out, uint32_t len)
{
    start(addr);
    for (uint32_t i = 0; i < len; i++) out[i] = nextByte();
}
