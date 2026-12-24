#include "DSP.hpp"
#include <cstring>

// The chip's interpolation table: 512 coefficients, the four used for a
// sample at fraction f being [255-f], [511-f], [256+f] and [f]
static const int16_t GAUSS[512] = {
    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,
    1,    1,    1,    1,    1,    1,    1,    1,    1,    1,    1,    2,    2,    2,    2,    2,
    2,    2,    3,    3,    3,    3,    3,    4,    4,    4,    4,    4,    5,    5,    5,    5,
    6,    6,    6,    6,    7,    7,    7,    8,    8,    8,    9,    9,    9,   10,   10,   10,
    11,   11,   11,   12,   12,   13,   13,   14,   14,   15,   15,   15,   16,   16,   17,   17,
    18,   19,   19,   20,   20,   21,   21,   22,   23,   23,   24,   24,   25,   26,   27,   27,
    28,   29,   29,   30,   31,   32,   32,   33,   34,   35,   36,   36,   37,   38,   39,   40,
    41,   42,   43,   44,   45,   46,   47,   48,   49,   50,   51,   52,   53,   54,   55,   56,
    58,   59,   60,   61,   62,   64,   65,   66,   67,   69,   70,   71,   73,   74,   76,   77,
    78,   80,   81,   83,   84,   86,   87,   89,   90,   92,   94,   95,   97,   99,  100,  102,
    104,  106,  107,  109,  111,  113,  115,  117,  118,  120,  122,  124,  126,  128,  130,  132,
    134,  137,  139,  141,  143,  145,  147,  150,  152,  154,  156,  159,  161,  163,  166,  168,
    171,  173,  175,  178,  180,  183,  186,  188,  191,  193,  196,  199,  201,  204,  207,  210,
    212,  215,  218,  221,  224,  227,  230,  233,  236,  239,  242,  245,  248,  251,  254,  257,
    260,  263,  267,  270,  273,  276,  280,  283,  286,  290,  293,  297,  300,  304,  307,  311,
    314,  318,  321,  325,  328,  332,  336,  339,  343,  347,  351,  354,  358,  362,  366,  370,
    374,  378,  381,  385,  389,  393,  397,  401,  405,  410,  414,  418,  422,  426,  430,  434,
    439,  443,  447,  451,  456,  460,  464,  469,  473,  477,  482,  486,  491,  495,  499,  504,
    508,  513,  517,  522,  527,  531,  536,  540,  545,  550,  554,  559,  563,  568,  573,  577,
    582,  587,  592,  596,  601,  606,  611,  615,  620,  625,  630,  635,  640,  644,  649,  654,
    659,  664,  669,  674,  678,  683,  688,  693,  698,  703,  708,  713,  718,  723,  728,  732,
    737,  742,  747,  752,  757,  762,  767,  772,  777,  782,  787,  792,  797,  802,  806,  811,
    816,  821,  826,  831,  836,  841,  846,  851,  855,  860,  865,  870,  875,  880,  884,  889,
    894,  899,  904,  908,  913,  918,  923,  927,  932,  937,  941,  946,  951,  955,  960,  965,
    969,  974,  978,  983,  988,  992,  997, 1001, 1005, 1010, 1014, 1019, 1023, 1027, 1032, 1036,
    1040, 1045, 1049, 1053, 1057, 1061, 1066, 1070, 1074, 1078, 1082, 1086, 1090, 1094, 1098, 1102,
    1106, 1109, 1113, 1117, 1121, 1125, 1128, 1132, 1136, 1139, 1143, 1146, 1150, 1153, 1157, 1160,
    1164, 1167, 1170, 1174, 1177, 1180, 1183, 1186, 1190, 1193, 1196, 1199, 1202, 1205, 1207, 1210,
    1213, 1216, 1219, 1221, 1224, 1227, 1229, 1232, 1234, 1237, 1239, 1241, 1244, 1246, 1248, 1251,
    1253, 1255, 1257, 1259, 1261, 1263, 1265, 1267, 1269, 1270, 1272, 1274, 1275, 1277, 1279, 1280,
    1282, 1283, 1284, 1286, 1287, 1288, 1290, 1291, 1292, 1293, 1294, 1295, 1296, 1297, 1297, 1298,
    1299, 1300, 1300, 1301, 1302, 1302, 1303, 1303, 1303, 1304, 1304, 1304, 1304, 1304, 1305, 1305
};

// Envelope and noise rates: rate n fires every PERIOD[n] samples, at the
// phase OFFSET[n] of the global counter (0: never)
static const uint16_t RATE_PERIOD[32] = {
    1, 2048, 1536, 1280, 1024, 768, 640, 512, 384, 320, 256, 192, 160, 128, 96, 80,
    64, 48, 40, 32, 24, 20, 16, 12, 10, 8, 6, 5, 4, 3, 2, 1
};
static const uint16_t RATE_OFFSET[32] = {
    0, 0, 1040, 536, 0, 1040, 536, 0, 1040, 536, 0, 1040, 536, 0, 1040, 536,
    0, 1040, 536, 0, 1040, 536, 0, 1040, 536, 0, 1040, 536, 0, 1040, 0, 0
};

static inline int clamp16(int v) { return v < -32768 ? -32768 : (v > 32767 ? 32767 : v); }

void SNESDSP::reset()
{
    memset(regs, 0, sizeof regs);
    regs[FLG] = 0xE0;                 // soft reset, muted, echo writes off
    memset(v, 0, sizeof v);
    for (auto& vo : v) { vo.brrOffset = 1; vo.envMode = RELEASE; }
    counter = 2032;                   // the phase the chip's rates start in after reset
    everyOther = true;
    syncRates();
    newKon = kon = koff = 0;
    noise = 0x4000;
    echoOffset = echoLength = 0;
    memset(echoHist, 0, sizeof echoHist);
    echoHistPos = 0;
}

void SNESDSP::write(uint8_t addr, uint8_t value)
{
    addr &= 0x7F;
    regs[addr] = value;
    if (addr == KON) newKon = value;
    else if (addr == ENDX) regs[ENDX] = 0;      // any write clears it
}

// Rate n fires on the samples where (counter + OFFSET[n]) % PERIOD[n] is 0.
// Rather than divide for each voice every sample, count down to each
// rate's next firing (worked out again from counter after a reset or a
// state load).
void SNESDSP::syncRates()
{
    for (int r = 1; r < 32; r++) {
        int c = counter, t = 1;
        for (;;) {
            c = c ? c - 1 : 0x77FF;
            if ((c + RATE_OFFSET[r]) % RATE_PERIOD[r] == 0) break;
            t++;
        }
        rateLeft[r] = t;
    }
    rateLeft[0] = 0;
    fired = 0;
}

uint16_t SNESDSP::dirEntry(int srcn, int which) const
{
    uint16_t a = (regs[DIR] << 8) + srcn * 4 + which * 2;
    return ram[a] | (ram[(uint16_t)(a + 1)] << 8);
}

// ---------------------------------------------------------------- one sample

void SNESDSP::sample(int16_t& left, int16_t& right)
{
    // Key on / key off are looked at every other sample
    everyOther = !everyOther;
    if (everyOther) {
        newKon &= ~kon;
        kon = newKon;
        koff = regs[KOFF];
    }

    counter = counter ? counter - 1 : 0x77FF;
    fired = 0;
    for (int r = 1; r < 32; r++)
        if (!--rateLeft[r]) { rateLeft[r] = RATE_PERIOD[r]; fired |= 1u << r; }

    if (rateTick(regs[FLG] & 0x1F)) {
        int feedback = (noise << 13) ^ (noise << 14);
        noise = ((feedback & 0x4000) ^ (noise >> 1)) & 0x7FFF;
    }

    int pmodIn = 0, mainL = 0, mainR = 0, echoL = 0, echoR = 0;
    for (int n = 0; n < 8; n++) runVoice(n, pmodIn, mainL, mainR, echoL, echoR);

    // Echo: read the delay line, filter it, feed back and write
    uint16_t addr = (uint16_t)((regs[ESA] << 8) + echoOffset);
    if (echoOffset == 0) echoLength = (regs[EDL] & 0x0F) << 11;
    echoOffset += 4;
    if (echoOffset >= echoLength) echoOffset = 0;

    auto rd16 = [&](uint16_t a) { return (int16_t)(ram[a] | (ram[(uint16_t)(a + 1)] << 8)); };
    echoHistPos = (echoHistPos + 1) & 7;
    echoHist[echoHistPos][0] = rd16(addr) >> 1;
    echoHist[echoHistPos][1] = rd16((uint16_t)(addr + 2)) >> 1;

    int fir[2];
    for (int c = 0; c < 2; c++) {
        int s = 0;
        for (int i = 0; i < 7; i++)
            s += (echoHist[(echoHistPos + 1 + i) & 7][c] * (int8_t)regs[FIR + i * 0x10]) >> 6;
        s = (int16_t)s;               // the first seven taps wrap
        s += (echoHist[echoHistPos][c] * (int8_t)regs[FIR + 0x70]) >> 6;
        fir[c] = clamp16(s) & ~1;
    }

    if (!(regs[FLG] & 0x20)) {
        int el = clamp16(echoL + (int16_t)((fir[0] * (int8_t)regs[EFB]) >> 7)) & ~1;
        int er = clamp16(echoR + (int16_t)((fir[1] * (int8_t)regs[EFB]) >> 7)) & ~1;
        ram[addr] = el; ram[(uint16_t)(addr + 1)] = el >> 8;
        ram[(uint16_t)(addr + 2)] = er; ram[(uint16_t)(addr + 3)] = er >> 8;
    }

    int l = clamp16(((mainL * (int8_t)regs[MVOLL]) >> 7) + ((fir[0] * (int8_t)regs[EVOLL]) >> 7));
    int r = clamp16(((mainR * (int8_t)regs[MVOLR]) >> 7) + ((fir[1] * (int8_t)regs[EVOLR]) >> 7));
    if (regs[FLG] & 0x40) l = r = 0;
    left = l;
    right = r;
}

void SNESDSP::runVoice(int n, int& pmodIn, int& mainL, int& mainR, int& echoL, int& echoR)
{
    Voice& vo = v[n];
    uint8_t* vr = &regs[n << 4];
    int bit = 1 << n;
    uint8_t header = ram[vo.brrAddr];

    int pitch = (vr[PITCHL] | (vr[PITCHH] << 8)) & 0x3FFF;
    if (n && (regs[PMON] & bit)) pitch += ((pmodIn >> 5) * pitch) >> 10;

    // Key-on start-up: five samples of silence while the first BRR
    // samples are decoded
    if (vo.konDelay) {
        vo.konDelay--;
        if (vo.konDelay == 4) {
            vo.brrAddr = dirEntry(vr[SRCN], 0);
            vo.brrOffset = 1;
            vo.bufPos = 0;
            header = 0;
        }
        vo.env = vo.hiddenEnv = 0;
        vo.interpPos = (vo.konDelay & 3) ? 0x4000 : 0;
        pitch = 0;
    }

    // Interpolate, apply the envelope and mix
    int out = 0;
    if (vo.env) {
        int s;
        if (regs[NON] & bit) {
            s = (int16_t)(noise << 1);
        } else {
            int f = (vo.interpPos >> 4) & 0xFF;
            int i = vo.bufPos + (vo.interpPos >> 12);
            int16_t in[4];
            for (int k = 0; k < 4; k++) { int j = i + k; in[k] = vo.buf[j >= 12 ? j - 12 : j]; }
            s  = (GAUSS[255 - f] * in[0]) >> 11;
            s += (GAUSS[511 - f] * in[1]) >> 11;
            s += (GAUSS[256 + f] * in[2]) >> 11;
            s = (int16_t)s;
            s += (GAUSS[f] * in[3]) >> 11;
            s = clamp16(s) & ~1;
        }
        out = ((s * vo.env) >> 11) & ~1;
        int l = (out * (int8_t)vr[VOLL]) >> 7;
        int r = (out * (int8_t)vr[VOLR]) >> 7;
        mainL = clamp16(mainL + l);
        mainR = clamp16(mainR + r);
        if (regs[EON] & bit) {
            echoL = clamp16(echoL + l);
            echoR = clamp16(echoR + r);
        }
    }
    vr[ENVX] = vo.env >> 4;
    vr[OUTX] = out >> 8;
    pmodIn = out;

    // Soft reset, or a BRR block that ends without looping: silence
    if ((regs[FLG] & 0x80) || (header & 3) == 1) {
        vo.envMode = RELEASE;
        vo.env = 0;
    }

    if (everyOther) {
        if (koff & bit) vo.envMode = RELEASE;
        if (kon & bit) {
            vo.konDelay = 5;
            vo.envMode = ATTACK;
            regs[ENDX] &= ~bit;
        }
    }

    if (!vo.konDelay) {
        if (vo.envMode == RELEASE) {
            vo.env -= 8;
            if (vo.env <= 0) { vo.env = 0; return; }   // silent: BRR stops too
        } else {
            runEnvelope(vo, vr);
        }
    }

    // Step through the sample; decode four more when the newest are used
    int old = vo.interpPos;
    int pos = (old & 0x3FFF) + pitch;
    vo.interpPos = pos > 0x7FFF ? 0x7FFF : pos;
    if (old >= 0x4000) decodeBRR(vo, header);
}

void SNESDSP::runEnvelope(Voice& vo, const uint8_t* vr)
{
    int env = vo.env;
    int rate;
    uint8_t data;                       // whose top 3 bits are the sustain level
    if (vr[ADSR1] & 0x80) {
        data = vr[ADSR2];
        if (vo.envMode == ATTACK) {
            rate = (vr[ADSR1] & 0x0F) * 2 + 1;
            env += rate < 31 ? 0x20 : 0x400;
        } else if (vo.envMode == DECAY) {
            rate = ((vr[ADSR1] >> 3) & 0x0E) + 0x10;
            env--;
            env -= env >> 8;
        } else {
            rate = data & 0x1F;
            env--;
            env -= env >> 8;
        }
    } else {
        data = vr[GAIN];
        int mode = data >> 5;
        if (mode < 4) {                 // direct
            env = data << 4;
            rate = 31;
        } else {
            rate = data & 0x1F;
            if (mode == 4) env -= 0x20;                   // linear decrease
            else if (mode == 5) { env--; env -= env >> 8; }   // exponential decrease
            else {                                        // linear / bent increase
                env += 0x20;
                if (mode == 7 && (unsigned)vo.hiddenEnv >= 0x600) env += 0x08 - 0x20;
            }
        }
    }

    if (vo.envMode == DECAY && (env >> 8) == (data >> 5)) vo.envMode = SUSTAIN;
    vo.hiddenEnv = env;
    if ((unsigned)env > 0x7FF) {
        env = env < 0 ? 0 : 0x7FF;
        if (vo.envMode == ATTACK) vo.envMode = DECAY;
    }
    if (rateTick(rate)) vo.env = env;
}

void SNESDSP::decodeBRR(Voice& vo, uint8_t header)
{
    int n = (int)(&vo - v);
    uint16_t a = vo.brrAddr + vo.brrOffset;
    int nibbles = (ram[a] << 8) | ram[(uint16_t)(a + 1)];

    vo.brrOffset += 2;
    if (vo.brrOffset >= 9) {            // on to the next block, or the loop
        uint16_t next = vo.brrAddr + 9;
        if (header & 1) {
            next = dirEntry(regs[(n << 4) + SRCN], 1);
            if (!vo.konDelay) regs[ENDX] |= 1 << n;
        }
        vo.brrAddr = next;
        vo.brrOffset = 1;
    }

    int scale = header >> 4;
    int filter = (header >> 2) & 3;
    for (int k = 0; k < 4; k++, nibbles <<= 4) {
        int nib = (int16_t)(nibbles & 0xF000) >> 12;   // signed 4 bits
        int s = scale <= 12 ? (nib << scale) >> 1 : (nib < 0 ? -2048 : 0);
        int pos = vo.bufPos + k;
        int p1 = vo.buf[(pos + 11) % 12];
        int p2 = vo.buf[(pos + 10) % 12] >> 1;
        switch (filter) {
        case 1: s += p1 >> 1; s += (-p1) >> 5; break;
        case 2: s += p1 - p2 + (p2 >> 4) + ((p1 * -3) >> 6); break;
        case 3: s += p1 - p2 + ((p1 * -13) >> 7) + ((p2 * 3) >> 4); break;
        }
        s = clamp16(s);
        vo.buf[pos] = (int16_t)(s * 2);   // kept as 15 bits, doubled (wraps)
    }
    vo.bufPos = (vo.bufPos + 4) % 12;
}

void SNESDSP::serialize(StateIO& s)
{
    s.bytes(regs, sizeof regs);
    s.bytes(v, sizeof v);
    s.pod(counter); s.pod(everyOther);
    if (s.loading()) syncRates();
    s.pod(newKon); s.pod(kon); s.pod(koff);
    s.pod(noise);
    s.pod(echoOffset); s.pod(echoLength);
    s.bytes(echoHist, sizeof echoHist);
    s.pod(echoHistPos);
}
