#include "NECDSP.hpp"
#include <cstring>

bool SNESNECDSP::load(Model m, const std::vector<uint8_t>& fw, uint32_t clockHz)
{
    loaded = false;
    model = m;
    hz = clockHz;
    size_t words = m == UPD96050 ? 16384 : 2048, data = m == UPD96050 ? 2048 : 1024;
    pcMask = m == UPD96050 ? 0x3FFF : 0x7FF;
    rpMask = m == UPD96050 ? 0x7FF : 0x3FF;
    dpMask = m == UPD96050 ? 0x7FF : 0xFF;
    if (fw.size() != words * 3 + data * 2) return false;
    memset(program, 0, sizeof program);
    memset(dataROM, 0, sizeof dataROM);
    for (size_t i = 0; i < words; i++)
        program[i] = fw[i * 3] | (fw[i * 3 + 1] << 8) | ((uint32_t)fw[i * 3 + 2] << 16);
    for (size_t i = 0; i < data; i++)
        dataROM[i] = (uint16_t)(fw[words * 3 + i * 2] | (fw[words * 3 + i * 2 + 1] << 8));
    loaded = true;
    return true;
}

void SNESNECDSP::reset()
{
    memset(&r, 0, sizeof r);
    std::fill(own.begin(), own.end(), 0);
    frac = 0;
}

uint16_t SNESNECDSP::status() const
{
    bool drs = r.drs && !r.drc;           // (8-bit DR: always 0)
    return (uint16_t)(r.p0 | r.p1 << 1 | r.ei << 7 | r.sic << 8 | r.soc << 9 | r.drc << 10
                    | r.dma << 11 | drs << 12 | r.usf0 << 13 | r.usf1 << 14 | r.rqm << 15);
}

void SNESNECDSP::setStatus(uint16_t v)
{
    r.p0 = v & 1; r.p1 = v >> 1 & 1; r.ei = v >> 7 & 1; r.sic = v >> 8 & 1; r.soc = v >> 9 & 1;
    r.drc = v >> 10 & 1; r.dma = v >> 11 & 1; r.drs = v >> 12 & 1; r.usf0 = v >> 13 & 1;
    r.usf1 = v >> 14 & 1; r.rqm = v >> 15 & 1;
}

uint8_t SNESNECDSP::packFlags(const Flags& f)
{
    return (uint8_t)(f.ov0 | f.ov1 << 1 | f.z << 2 | f.c << 3 | f.s0 << 4 | f.s1 << 5);
}

SNESNECDSP::Flags SNESNECDSP::unpackFlags(uint8_t v)
{
    Flags f;
    f.ov0 = v & 1; f.ov1 = v >> 1 & 1; f.z = v >> 2 & 1; f.c = v >> 3 & 1; f.s0 = v >> 4 & 1; f.s1 = v >> 5 & 1;
    return f;
}

void SNESNECDSP::run(uint64_t clock)
{
    if (clock <= last) return;
    frac += (clock - last) * (uint64_t)hz;
    last = clock;
    uint64_t n = frac / 21477272;
    frac -= n * 21477272;
    if (!loaded) return;
    while (n--) step();
}

void SNESNECDSP::step()
{
    uint32_t op = program[r.pc];
    r.pc = (r.pc + 1) & pcMask;
    switch (op >> 22) {
    case 0: execOP(op); break;
    case 1: execOP(op); r.sp = (r.sp - 1) & 15; r.pc = r.stack[r.sp] & pcMask; break;   // RT: OP, then return
    case 2: execJP(op); break;
    case 3: execLD(op); break;
    }
    // The multiplier works on every cycle: K * L, the sign and top 15 bits
    // in M, the low 15 bits (and a 0) in N
    int32_t prod = (int32_t)r.k * r.l;
    r.m = (int16_t)(prod >> 15);
    r.n = (int16_t)(uint16_t)(prod << 1);
}

void SNESNECDSP::execOP(uint32_t op)
{
    unsigned psel = op >> 20 & 3, alu = op >> 16 & 15, asl = op >> 15 & 1, dpl = op >> 13 & 3;
    unsigned dphm = op >> 9 & 15, rpdcr = op >> 8 & 1, src = op >> 4 & 15, dst = op & 15;

    uint16_t idb = 0;
    switch (src) {
    case 0: idb = r.trb; break;
    case 1: idb = (uint16_t)r.a; break;
    case 2: idb = (uint16_t)r.b; break;
    case 3: idb = r.tr; break;
    case 4: idb = r.dp; break;
    case 5: idb = r.rp; break;
    case 6: idb = dataROM[r.rp]; break;
    case 7: idb = (uint16_t)(0x8000 - r.fa.s1); break;          // SGN
    case 8: idb = r.dr; r.rqm = 1; break;                       // DR, and ask for the next
    case 9: idb = r.dr; break;
    case 10: idb = status(); break;
    case 11: case 12: idb = r.si; break;
    case 13: idb = (uint16_t)r.k; break;
    case 14: idb = (uint16_t)r.l; break;
    case 15: idb = ramWord(r.dp); break;
    }

    if (alu) {
        uint16_t p = 0, q, res = 0;
        switch (psel) {
        case 0: p = ramWord(r.dp); break;
        case 1: p = idb; break;
        case 2: p = (uint16_t)r.m; break;
        case 3: p = (uint16_t)r.n; break;
        }
        Flags f = asl ? r.fb : r.fa;
        q = (uint16_t)(asl ? r.b : r.a);
        bool c = asl ? r.fa.c : r.fb.c;   // (the other accumulator's carry)
        switch (alu) {
        case 1: res = q | p; break;
        case 2: res = q & p; break;
        case 3: res = q ^ p; break;
        case 4: res = q - p; break;
        case 5: res = q + p; break;
        case 6: res = q - p - c; break;
        case 7: res = q + p + c; break;
        case 8: res = q - 1; p = 1; break;
        case 9: res = q + 1; p = 1; break;
        case 10: res = ~q; break;
        case 11: res = (q >> 1) | (q & 0x8000); break;
        case 12: res = (uint16_t)(q << 1 | c); break;
        case 13: res = (uint16_t)(q << 2 | 3); break;
        case 14: res = (uint16_t)(q << 4 | 15); break;
        case 15: res = (uint16_t)(q << 8 | q >> 8); break;
        }
        f.z = res == 0;
        f.s0 = res >> 15;
        if (!f.ov1) f.s1 = f.s0;
        switch (alu) {
        case 4: case 5: case 6: case 7: case 8: case 9: {
            uint16_t carries = q ^ p ^ res;
            uint16_t over = (q ^ res) & (p ^ ((alu & 1) ? res : q));
            f.ov0 = over >> 15;
            f.ov1 = (f.ov0 && f.ov1) ? (f.s0 == f.s1) : (f.ov0 || f.ov1);
            f.c = ((carries ^ over) >> 15) & 1;
            break;
        }
        case 11: f.ov0 = f.ov1 = false; f.c = q & 1; break;
        case 12: f.ov0 = f.ov1 = false; f.c = q >> 15; break;
        default: f.ov0 = f.ov1 = false; f.c = false; break;
        }
        if (asl) { r.b = (int16_t)res; r.fb = f; }
        else     { r.a = (int16_t)res; r.fa = f; }
    }

    execLD((uint32_t)idb << 6 | dst);

    if (dst != 4) {                       // (DP not just loaded)
        // (as other emulators that run these games do it: a change to the
        // low 4 bits keeps bits 4-7 and clears the rest)
        switch (dpl) {
        case 1: r.dp = (uint16_t)((r.dp & 0xF0) | ((r.dp + 1) & 15)); break;
        case 2: r.dp = (uint16_t)((r.dp & 0xF0) | ((r.dp - 1) & 15)); break;
        case 3: r.dp &= 0xF0; break;
        }
        r.dp = (r.dp ^ (dphm << 4)) & dpMask;
    }
    if (dst != 5 && rpdcr) r.rp = (r.rp - 1) & rpMask;
}

void SNESNECDSP::execJP(uint32_t op)
{
    unsigned brch = op >> 13 & 0x1FF, na = op >> 2 & 0x7FF, bank = op & 3;
    uint16_t jp = (uint16_t)((r.pc & 0x2000) | bank << 11 | na);
    bool take;
    switch (brch) {
    case 0x000: r.pc = r.so & pcMask; return;                    // JMPSO
    case 0x080: take = !r.fa.c; break;
    case 0x082: take = r.fa.c; break;
    case 0x084: take = !r.fb.c; break;
    case 0x086: take = r.fb.c; break;
    case 0x088: take = !r.fa.z; break;
    case 0x08A: take = r.fa.z; break;
    case 0x08C: take = !r.fb.z; break;
    case 0x08E: take = r.fb.z; break;
    case 0x090: take = !r.fa.ov0; break;
    case 0x092: take = r.fa.ov0; break;
    case 0x094: take = !r.fb.ov0; break;
    case 0x096: take = r.fb.ov0; break;
    case 0x098: take = !r.fa.ov1; break;
    case 0x09A: take = r.fa.ov1; break;
    case 0x09C: take = !r.fb.ov1; break;
    case 0x09E: take = r.fb.ov1; break;
    case 0x0A0: take = !r.fa.s0; break;
    case 0x0A2: take = r.fa.s0; break;
    case 0x0A4: take = !r.fb.s0; break;
    case 0x0A6: take = r.fb.s0; break;
    case 0x0A8: take = !r.fa.s1; break;
    case 0x0AA: take = r.fa.s1; break;
    case 0x0AC: take = !r.fb.s1; break;
    case 0x0AE: take = r.fb.s1; break;
    case 0x0B0: take = (r.dp & 15) == 0; break;
    case 0x0B1: take = (r.dp & 15) != 0; break;
    case 0x0B2: take = (r.dp & 15) == 15; break;
    case 0x0B3: take = (r.dp & 15) != 15; break;
    case 0x0B4: case 0x0B8: take = true; break;                  // serial acknowledges: never set on the SNES
    case 0x0B6: case 0x0BA: take = false; break;
    case 0x0BC: take = !r.rqm; break;
    case 0x0BE: take = r.rqm; break;
    case 0x100: r.pc = (jp & ~0x2000) & pcMask; return;          // LJMP
    case 0x101: r.pc = (jp | 0x2000) & pcMask; return;           // HJMP
    case 0x140: r.stack[r.sp] = r.pc; r.sp = (r.sp + 1) & 15; r.pc = (jp & ~0x2000) & pcMask; return;   // LCALL
    case 0x141: r.stack[r.sp] = r.pc; r.sp = (r.sp + 1) & 15; r.pc = (jp | 0x2000) & pcMask; return;    // HCALL
    default: return;
    }
    if (take) r.pc = jp & pcMask;
}

void SNESNECDSP::execLD(uint32_t op)
{
    uint16_t id = (uint16_t)(op >> 6);
    switch (op & 15) {
    case 0: break;
    case 1: r.a = (int16_t)id; break;
    case 2: r.b = (int16_t)id; break;
    case 3: r.tr = id; break;
    case 4: r.dp = id & dpMask; break;
    case 5: r.rp = id & rpMask; break;
    case 6: r.dr = id; r.rqm = 1; break;
    case 7: setStatus((uint16_t)((status() & 0x907C) | (id & ~0x907C))); break;
    case 8: case 9: r.so = id; break;
    case 10: r.k = (int16_t)id; break;
    case 11: r.k = (int16_t)id; r.l = (int16_t)dataROM[r.rp]; break;
    case 12: r.l = (int16_t)id; r.k = (int16_t)ramWord((r.dp | 0x40) & dpMask); break;
    case 13: r.l = (int16_t)id; break;
    case 14: r.trb = id; break;
    case 15: setRamWord(r.dp, id); break;
    }
}

uint8_t SNESNECDSP::readDR()
{
    if (!r.drc) {                         // 16 bits: low byte, then high
        if (!r.drs) { r.drs = true; return (uint8_t)r.dr; }
        r.rqm = false; r.drs = false;
        return (uint8_t)(r.dr >> 8);
    }
    r.rqm = false;
    return (uint8_t)r.dr;
}

void SNESNECDSP::writeDR(uint8_t v)
{
    if (!r.drc) {
        if (!r.drs) { r.drs = true; r.dr = (uint16_t)((r.dr & 0xFF00) | v); return; }
        r.rqm = false; r.drs = false;
        r.dr = (uint16_t)((v << 8) | (r.dr & 0xFF));
        return;
    }
    r.rqm = false;
    r.dr = (uint16_t)((r.dr & 0xFF00) | v);
}

uint8_t SNESNECDSP::readDP(uint16_t a)
{
    std::vector<uint8_t>& m = dataRAM();
    return m[a & 0xFFF];
}

void SNESNECDSP::writeDP(uint16_t a, uint8_t v)
{
    std::vector<uint8_t>& m = dataRAM();
    m[a & 0xFFF] = v;
}

SNESNECDSP::Regs SNESNECDSP::regs() const
{
    Regs o;
    o.pc = r.pc; o.rp = r.rp; o.dp = r.dp; o.sp = r.sp;
    memcpy(o.stack, r.stack, sizeof o.stack);
    o.si = r.si; o.so = r.so; o.tr = r.tr; o.trb = r.trb; o.dr = r.dr; o.sr = status();
    o.k = r.k; o.l = r.l; o.m = r.m; o.n = r.n; o.a = r.a; o.b = r.b;
    o.fa = packFlags(r.fa); o.fb = packFlags(r.fb); o.drs = r.drs;
    return o;
}

void SNESNECDSP::setRegs(const Regs& o)
{
    r.pc = o.pc; r.rp = o.rp; r.dp = o.dp; r.sp = (uint8_t)o.sp;
    memcpy(r.stack, o.stack, sizeof o.stack);
    r.si = o.si; r.so = o.so; r.tr = o.tr; r.trb = o.trb; r.dr = o.dr; setStatus(o.sr); r.drs = o.drs;
    r.k = o.k; r.l = o.l; r.m = o.m; r.n = o.n; r.a = o.a; r.b = o.b;
    r.fa = unpackFlags(o.fa); r.fb = unpackFlags(o.fb);
}

void SNESNECDSP::serialize(StateIO& s)
{
    s.pod(r);
    s.pod(frac);
    if (model == UPD7725) s.bytes(own.data(), 512);   // (the uPD96050's RAM is the battery RAM: the cartridge saves it)
}
