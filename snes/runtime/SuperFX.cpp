#include "SuperFX.hpp"
#include <cstring>

// The console's reads of ROM while the chip runs with the ROM: a vector
// table pointing into work RAM ($0100 + 4n)
const uint8_t SNESSuperFX::VECTORS[16] = {
    0x00, 0x01, 0x00, 0x01, 0x04, 0x01, 0x00, 0x01,
    0x00, 0x01, 0x08, 0x01, 0x00, 0x01, 0x0C, 0x01,
};

void SNESSuperFX::connect(RomRead read, void* ctx, uint32_t romSize, std::vector<uint8_t>* ramData)
{
    romRead = read;
    romCtx = ctx;
    uint32_t p = 1;
    while (p < romSize) p <<= 1;
    romMask = p - 1;
    ram = ramData;
}

void SNESSuperFX::reset()
{
    memset(r, 0, sizeof r);
    sfr = 0;
    pipeline = 0x01;                     // NOP
    ramaddr = 0;
    pbr = rombr = rambr = 0;
    cbr = 0;
    scbr = colr = 0;
    vcr = 0x04;
    bramr = clsr = 0;
    setSCMR(0);
    setPOR(0);
    cfgr.irq = cfgr.ms0 = 0;
    sreg = dreg = 0;
    romcl = ramcl = 0;
    romdr = ramdr = 0;
    ramar = 0;
    memset(cacheBuffer, 0, sizeof cacheBuffer);
    flushCache();
    for (auto& c : pixelcache) { c.offset = 0xFFFF; c.bitpend = 0; memset(c.data, 0, sizeof c.data); }
    irqOut = 0;
    r14Changed = r15Changed = 0;
}

void SNESSuperFX::serialize(StateIO& s)
{
    s.bytes(r, sizeof r);
    s.pod(sfr); s.pod(pipeline); s.pod(ramaddr);
    s.pod(pbr); s.pod(rombr); s.pod(rambr); s.pod(cbr);
    s.pod(scbr); s.pod(colr); s.pod(vcr); s.pod(bramr); s.pod(clsr);
    s.pod(scmr); s.pod(por); s.pod(cfgr);
    s.pod(sreg); s.pod(dreg);
    s.pod(romcl); s.pod(ramcl); s.pod(romdr); s.pod(ramdr); s.pod(ramar);
    s.bytes(cacheBuffer, sizeof cacheBuffer);
    s.bytes(cacheValid, sizeof cacheValid);
    s.bytes(pixelcache, sizeof pixelcache);
    s.pod(irqOut); s.pod(r14Changed); s.pod(r15Changed);
    s.pod(now);
}

// ---------------------------------------------------------------- registers the console sees

uint8_t SNESSuperFX::getSCMR() const
{
    return (uint8_t)(((scmr.ht >> 1) << 5) | (scmr.ron << 4) | (scmr.ran << 3) | ((scmr.ht & 1) << 2) | scmr.md);
}

void SNESSuperFX::setSCMR(uint8_t v)
{
    scmr.ht = (uint8_t)(((v & 0x20) ? 2 : 0) | ((v & 0x04) ? 1 : 0));   // screen height (or OBJ mode)
    scmr.ron = (v & 0x10) != 0;          // the chip has the ROM
    scmr.ran = (v & 0x08) != 0;          // the chip has the RAM
    scmr.md = v & 3;                     // 2, 4, 4 or 8 bits a pixel
}

void SNESSuperFX::setPOR(uint8_t v)
{
    por.obj = (v & 0x10) != 0;
    por.freezehigh = (v & 0x08) != 0;
    por.highnibble = (v & 0x04) != 0;
    por.dither = (v & 0x02) != 0;
    por.transparent = (v & 0x01) != 0;
}

uint8_t SNESSuperFX::ioRead(uint16_t a)
{
    a = 0x3000 | (a & 0x3FF);
    if (a >= 0x3100 && a < 0x3300) return cacheBuffer[(a - 0x3100 + cbr) & 511];
    if (a < 0x3020) return (uint8_t)(r[(a >> 1) & 15] >> ((a & 1) * 8));
    switch (a) {
    case 0x3030: return (uint8_t)(sfr & 0x7E);
    case 0x3031: {
        uint8_t v = (uint8_t)((sfr & 0x9F00) >> 8);
        sfr &= ~SFR_IRQ;
        irqOut = 0;
        return v;
    }
    case 0x3034: return pbr;
    case 0x3036: return rombr;
    case 0x303B: return vcr;
    case 0x303C: return rambr;
    case 0x303E: return (uint8_t)cbr;
    case 0x303F: return (uint8_t)(cbr >> 8);
    }
    return 0;
}

void SNESSuperFX::ioWrite(uint16_t a, uint8_t v)
{
    a = 0x3000 | (a & 0x3FF);
    if (a >= 0x3100 && a < 0x3300) {
        unsigned at = (a - 0x3100 + cbr) & 511;
        cacheBuffer[at] = v;
        if ((at & 15) == 15) cacheValid[at >> 4] = 1;
        return;
    }
    if (a < 0x3020) {
        int n = (a >> 1) & 15;
        setR(n, (a & 1) ? ((v << 8) | (r[n] & 0xFF)) : ((r[n] & 0xFF00) | v));
        if (n == 14) updateROMBuffer();
        if (a == 0x301F) sfr |= SFR_G;  // R15's high byte: go
        return;
    }
    switch (a) {
    case 0x3030: {
        bool wasGoing = has(SFR_G);
        sfr = (uint16_t)((sfr & 0xFF00) | v);
        if (wasGoing && !has(SFR_G)) { cbr = 0; flushCache(); }
        break;
    }
    case 0x3031: sfr = (uint16_t)((v << 8) | (sfr & 0xFF)); break;
    case 0x3033: bramr = v & 1; break;
    case 0x3034: pbr = v & 0x7F; flushCache(); break;
    case 0x3037: cfgr.irq = (v & 0x80) != 0; cfgr.ms0 = (v & 0x20) != 0; break;
    case 0x3038: scbr = v; break;
    case 0x3039: clsr = v & 1; break;
    case 0x303A: setSCMR(v); break;
    }
}

// ---------------------------------------------------------------- running

void SNESSuperFX::run(uint64_t clock)
{
    while (now < clock) {
        if (!has(SFR_G)) { step((uint32_t)(clock - now)); break; }
        uint8_t op = peekpipe();
        execute(op);
        if (r14Changed) { r14Changed = 0; updateROMBuffer(); }
        if (r15Changed) r15Changed = 0;
        else r[15]++;
    }
}

void SNESSuperFX::step(uint32_t clocks)
{
    if (romcl) {
        romcl -= clocks < romcl ? clocks : romcl;
        if (romcl == 0) {
            sfr &= ~SFR_R;
            romdr = read(((uint32_t)rombr << 16) + r[14]);
        }
    }
    if (ramcl) {
        ramcl -= clocks < ramcl ? clocks : ramcl;
        if (ramcl == 0) write(0x700000 + ((uint32_t)rambr << 16) + ramar, ramdr);
    }
    now += clocks;
}

void SNESSuperFX::stop()
{
    if (!cfgr.irq) { sfr |= SFR_IRQ; irqOut = 1; }
    sfr &= ~SFR_G;
    pipeline = 0x01;
    endInstruction();
}

// ---------------------------------------------------------------- the chip's memory

uint8_t SNESSuperFX::read(uint32_t addr)
{
    if ((addr & 0xC00000) == 0x000000)   // $00-$3F: LoROM
        return romRead(romCtx, ((((addr & 0x3F0000) >> 1) | (addr & 0x7FFF)) & romMask));
    if ((addr & 0xE00000) == 0x400000)   // $40-$5F: the ROM in 64 KB banks
        return romRead(romCtx, addr & romMask);
    if ((addr & 0xFE0000) == 0x700000 && ram && !ram->empty())   // $70-$71: RAM
        return (*ram)[addr & (ram->size() - 1)];
    return 0;
}

void SNESSuperFX::write(uint32_t addr, uint8_t v)
{
    if ((addr & 0xFE0000) == 0x700000 && ram && !ram->empty())
        (*ram)[addr & (ram->size() - 1)] = v;
}

uint8_t SNESSuperFX::readOpcode(uint16_t addr)
{
    uint16_t offset = (uint16_t)(addr - cbr);
    if (offset < 512) {                  // in the cache: filled 16 bytes at a time
        if (!cacheValid[offset >> 4]) {
            unsigned dp = offset & 0xFFF0;
            uint32_t sp = ((uint32_t)pbr << 16) + ((cbr + dp) & 0xFFF0);
            for (int n = 0; n < 16; n++) {
                step(fast(6, 5));
                cacheBuffer[dp++] = read(sp++);
            }
            cacheValid[offset >> 4] = 1;
        } else {
            step(fast(2, 1));
        }
        return cacheBuffer[offset];
    }
    if (pbr <= 0x5F) syncROMBuffer();
    else syncRAMBuffer();
    step(fast(6, 5));
    return read(((uint32_t)pbr << 16) | addr);
}

uint8_t SNESSuperFX::peekpipe()
{
    uint8_t v = pipeline;
    pipeline = readOpcode(r[15]);
    r15Changed = 0;
    return v;
}

uint8_t SNESSuperFX::pipe()
{
    uint8_t v = pipeline;
    r[15]++;
    pipeline = readOpcode(r[15]);
    r15Changed = 0;
    return v;
}

uint8_t SNESSuperFX::readRAMBuffer(uint16_t a)
{
    syncRAMBuffer();
    return read(0x700000 + ((uint32_t)rambr << 16) + a);
}

void SNESSuperFX::writeRAMBuffer(uint16_t a, uint8_t v)
{
    syncRAMBuffer();
    ramcl = fast(6, 5);
    ramar = a;
    ramdr = v;
}

// ---------------------------------------------------------------- pixels

uint8_t SNESSuperFX::colour(uint8_t source) const
{
    if (por.highnibble) return (uint8_t)((colr & 0xF0) | (source >> 4));
    if (por.freezehigh) return (uint8_t)((colr & 0xF0) | (source & 0x0F));
    return source;
}

// Where the 8x8 tile holding (x, y) starts in RAM, its row of y, and its
// bit planes (2, 4 or 8)
uint32_t SNESSuperFX::charAddress(uint8_t x, uint8_t y, uint32_t& bpp) const
{
    uint32_t cn = 0;                     // the tile's number in the screen's layout
    switch (por.obj ? 3 : scmr.ht) {
    case 0: cn = ((x & 0xF8) << 1) + ((y & 0xF8) >> 3); break;                           // 128 lines
    case 1: cn = ((x & 0xF8) << 1) + ((x & 0xF8) >> 1) + ((y & 0xF8) >> 3); break;       // 160
    case 2: cn = ((x & 0xF8) << 1) + (x & 0xF8) + ((y & 0xF8) >> 3); break;              // 192
    case 3: cn = ((y & 0x80) << 2) + ((x & 0x80) << 1) + ((y & 0x78) << 1) + ((x & 0x78) >> 3); break;   // OBJ
    }
    bpp = 2u << (scmr.md - (scmr.md >> 1));
    return 0x700000 + cn * (bpp << 3) + ((uint32_t)scbr << 10) + (y & 7) * 2;
}

void SNESSuperFX::plot(uint8_t x, uint8_t y)
{
    if (!por.transparent) {
        if (scmr.md == 3) {
            if (por.freezehigh ? (colr & 0x0F) == 0 : colr == 0) return;
        } else if ((colr & 0x0F) == 0) return;
    }
    uint8_t c = colr;
    if (por.dither && scmr.md != 3) {
        if ((x ^ y) & 1) c >>= 4;
        c &= 0x0F;
    }
    uint16_t offset = (uint16_t)((y << 5) + (x >> 3));
    if (offset != pixelcache[0].offset) {
        flushPixelCache(pixelcache[1]);
        pixelcache[1] = pixelcache[0];
        pixelcache[0].bitpend = 0;
        pixelcache[0].offset = offset;
    }
    int bit = (x & 7) ^ 7;
    pixelcache[0].data[bit] = c;
    pixelcache[0].bitpend |= (uint8_t)(1 << bit);
    if (pixelcache[0].bitpend == 0xFF) {
        flushPixelCache(pixelcache[1]);
        pixelcache[1] = pixelcache[0];
        pixelcache[0].bitpend = 0;
    }
}

uint8_t SNESSuperFX::rpix(uint8_t x, uint8_t y)
{
    flushPixelCache(pixelcache[1]);
    flushPixelCache(pixelcache[0]);
    uint32_t bpp;
    uint32_t addr = charAddress(x, y, bpp);
    int bit = (x & 7) ^ 7;
    uint8_t v = 0;
    for (uint32_t n = 0; n < bpp; n++) {
        uint32_t byte = ((n >> 1) << 4) + (n & 1);
        step(fast(6, 5));
        v |= (uint8_t)(((read(addr + byte) >> bit) & 1) << n);
    }
    return v;
}

void SNESSuperFX::flushPixelCache(PixelCache& c)
{
    if (c.bitpend == 0) return;
    uint8_t x = (uint8_t)(c.offset << 3), y = (uint8_t)(c.offset >> 5);
    uint32_t bpp;
    uint32_t addr = charAddress(x, y, bpp);
    for (uint32_t n = 0; n < bpp; n++) {
        uint32_t byte = ((n >> 1) << 4) + (n & 1);
        uint8_t v = 0;
        for (int k = 0; k < 8; k++) v |= (uint8_t)(((c.data[k] >> n) & 1) << k);
        if (c.bitpend != 0xFF) {
            step(fast(6, 5));
            v = (uint8_t)((v & c.bitpend) | (read(addr + byte) & ~c.bitpend));
        }
        step(fast(6, 5));
        write(addr + byte, v);
    }
    c.bitpend = 0;
}

// ---------------------------------------------------------------- the instructions

void SNESSuperFX::execute(uint8_t op)
{
    const bool alt1 = has(SFR_ALT1), alt2 = has(SFR_ALT2);
    const int n = op & 15;
    auto branch = [&](bool take) {
        int8_t d = (int8_t)pipe();
        if (take) setR(15, r[15] + d);
    };
    switch (op >> 4) {
    case 0x0:
        switch (op) {
        case 0x00: stop(); return;
        case 0x01: endInstruction(); return;                 // NOP
        case 0x02:                                           // CACHE
            if (cbr != (r[15] & 0xFFF0)) { cbr = r[15] & 0xFFF0; flushCache(); }
            endInstruction();
            return;
        case 0x03: {                                         // LSR
            flag(SFR_CY, sr() & 1);
            setDR(sr() >> 1);
            zs(r[dreg]);
            endInstruction();
            return;
        }
        case 0x04: {                                         // ROL
            bool carry = (sr() & 0x8000) != 0;
            setDR((uint16_t)((sr() << 1) | (has(SFR_CY) ? 1 : 0)));
            zs(r[dreg]);
            flag(SFR_CY, carry);
            endInstruction();
            return;
        }
        case 0x05: branch(true); return;                                     // BRA
        case 0x06: branch(has(SFR_S) == has(SFR_OV)); return;                // BGE
        case 0x07: branch(has(SFR_S) != has(SFR_OV)); return;                // BLT
        case 0x08: branch(!has(SFR_Z)); return;                              // BNE
        case 0x09: branch(has(SFR_Z)); return;                               // BEQ
        case 0x0A: branch(!has(SFR_S)); return;                              // BPL
        case 0x0B: branch(has(SFR_S)); return;                               // BMI
        case 0x0C: branch(!has(SFR_CY)); return;                             // BCC
        case 0x0D: branch(has(SFR_CY)); return;                              // BCS
        case 0x0E: branch(!has(SFR_OV)); return;                             // BVC
        case 0x0F: branch(has(SFR_OV)); return;                              // BVS
        }
        return;
    case 0x1:                                                // TO rN / MOVE
        if (!has(SFR_B)) { dreg = (uint8_t)n; return; }
        setR(n, sr());
        endInstruction();
        return;
    case 0x2:                                                // WITH rN
        sreg = dreg = (uint8_t)n;
        sfr |= SFR_B;
        return;
    case 0x3:
        if (n < 12) {                                        // STW/STB (rN)
            ramaddr = r[n];
            uint16_t v = sr();
            writeRAMBuffer(ramaddr, (uint8_t)v);
            if (!alt1) writeRAMBuffer(ramaddr ^ 1, (uint8_t)(v >> 8));
            endInstruction();
            return;
        }
        switch (op) {
        case 0x3C:                                           // LOOP
            setR(12, r[12] - 1);
            flag(SFR_S, r[12] & 0x8000);
            flag(SFR_Z, r[12] == 0);
            if (r[12] != 0) setR(15, r[13]);
            endInstruction();
            return;
        case 0x3D: sfr = (uint16_t)((sfr & ~SFR_B) | SFR_ALT1); return;
        case 0x3E: sfr = (uint16_t)((sfr & ~SFR_B) | SFR_ALT2); return;
        case 0x3F: sfr = (uint16_t)((sfr & ~SFR_B) | SFR_ALT1 | SFR_ALT2); return;
        }
        return;
    case 0x4:
        if (n < 12) {                                        // LDW/LDB (rN)
            ramaddr = r[n];
            uint16_t v = readRAMBuffer(ramaddr);
            if (!alt1) v |= (uint16_t)(readRAMBuffer(ramaddr ^ 1) << 8);
            setDR(v);
            endInstruction();
            return;
        }
        switch (op) {
        case 0x4C:                                           // PLOT / RPIX
            if (!alt1) {
                plot((uint8_t)r[1], (uint8_t)r[2]);
                setR(1, r[1] + 1);
            } else {
                setDR(rpix((uint8_t)r[1], (uint8_t)r[2]));
                zs(r[dreg]);
            }
            endInstruction();
            return;
        case 0x4D:                                           // SWAP
            setDR((uint16_t)((sr() >> 8) | (sr() << 8)));
            zs(r[dreg]);
            endInstruction();
            return;
        case 0x4E:                                           // COLOR / CMODE
            if (!alt1) colr = colour((uint8_t)sr());
            else setPOR((uint8_t)sr());
            endInstruction();
            return;
        case 0x4F:                                           // NOT
            setDR((uint16_t)~sr());
            zs(r[dreg]);
            endInstruction();
            return;
        }
        return;
    case 0x5: {                                              // ADD / ADC (rN or #N)
        uint32_t v = alt2 ? (uint32_t)n : r[n];
        uint32_t s = sr();
        int32_t res = (int32_t)(s + v + (alt1 && has(SFR_CY) ? 1 : 0));
        flag(SFR_OV, ~(s ^ v) & (v ^ (uint32_t)res) & 0x8000);
        flag(SFR_S, res & 0x8000);
        flag(SFR_CY, res >= 0x10000);
        flag(SFR_Z, (uint16_t)res == 0);
        setDR((uint32_t)res);
        endInstruction();
        return;
    }
    case 0x6: {                                              // SUB / SBC / SUB #N / CMP
        uint32_t v = (!alt2 || alt1) ? r[n] : (uint32_t)n;
        uint32_t s = sr();
        int32_t res = (int32_t)s - (int32_t)v - ((!alt2 && alt1 && !has(SFR_CY)) ? 1 : 0);
        flag(SFR_OV, (s ^ v) & (s ^ (uint32_t)res) & 0x8000);
        flag(SFR_S, res & 0x8000);
        flag(SFR_CY, res >= 0);
        flag(SFR_Z, (uint16_t)res == 0);
        if (!alt2 || !alt1) setDR((uint32_t)res);
        endInstruction();
        return;
    }
    case 0x7:
        if (op == 0x70) {                                    // MERGE
            setDR((r[7] & 0xFF00) | (r[8] >> 8));
            uint16_t d = r[dreg];
            flag(SFR_OV, d & 0xC0C0);
            flag(SFR_S, d & 0x8080);
            flag(SFR_CY, d & 0xE0E0);
            flag(SFR_Z, d & 0xF0F0);
        } else {                                             // AND / BIC
            uint16_t v = alt2 ? (uint16_t)n : r[n];
            setDR(sr() & (alt1 ? (uint16_t)~v : v));
            zs(r[dreg]);
        }
        endInstruction();
        return;
    case 0x8: {                                              // MULT / UMULT (8 x 8)
        uint16_t v = alt2 ? (uint16_t)n : r[n];
        uint16_t s = sr();
        setDR(!alt1 ? (uint16_t)((int8_t)s * (int8_t)v) : (uint16_t)((uint8_t)s * (uint8_t)v));
        zs(r[dreg]);
        endInstruction();
        if (!cfgr.ms0) step(fast(2, 1));
        return;
    }
    case 0x9:
        switch (op) {
        case 0x90:                                           // SBK
            writeRAMBuffer(ramaddr, (uint8_t)sr());
            writeRAMBuffer(ramaddr ^ 1, (uint8_t)(sr() >> 8));
            break;
        case 0x91: case 0x92: case 0x93: case 0x94:          // LINK #N
            setR(11, r[15] + n);
            break;
        case 0x95:                                           // SEX
            setDR((uint16_t)(int16_t)(int8_t)sr());
            zs(r[dreg]);
            break;
        case 0x96: {                                         // ASR / DIV2
            uint16_t s = sr();
            flag(SFR_CY, s & 1);
            setDR((uint16_t)(((int16_t)s >> 1) + (alt1 ? ((s + 1u) >> 16) : 0)));
            zs(r[dreg]);
            break;
        }
        case 0x97: {                                         // ROR
            bool carry = sr() & 1;
            setDR((uint16_t)((has(SFR_CY) ? 0x8000 : 0) | (sr() >> 1)));
            zs(r[dreg]);
            flag(SFR_CY, carry);
            break;
        }
        case 0x9E:                                           // LOB
            setDR(sr() & 0xFF);
            flag(SFR_S, r[dreg] & 0x80);
            flag(SFR_Z, r[dreg] == 0);
            break;
        case 0x9F: {                                         // FMULT / LMULT (16 x 16)
            uint32_t res = (uint32_t)((int16_t)sr() * (int16_t)r[6]);
            if (alt1) setR(4, res);
            setDR(res >> 16);
            flag(SFR_S, r[dreg] & 0x8000);
            flag(SFR_CY, res & 0x8000);
            flag(SFR_Z, r[dreg] == 0);
            endInstruction();
            step((cfgr.ms0 ? 3 : 7) * fast(2, 1));
            return;
        }
        default:                                             // JMP / LJMP rN ($98-$9D)
            if (!alt1) {
                setR(15, r[n]);
            } else {
                pbr = r[n] & 0x7F;
                setR(15, sr());
                cbr = r[15] & 0xFFF0;
                flushCache();
            }
            break;
        }
        endInstruction();
        return;
    case 0xA:                                                // IBT / LMS / SMS
        if (alt1) {
            ramaddr = (uint16_t)(pipe() << 1);
            uint8_t lo = readRAMBuffer(ramaddr);
            setR(n, (readRAMBuffer(ramaddr ^ 1) << 8) | lo);
        } else if (alt2) {
            ramaddr = (uint16_t)(pipe() << 1);
            writeRAMBuffer(ramaddr, (uint8_t)r[n]);
            writeRAMBuffer(ramaddr ^ 1, (uint8_t)(r[n] >> 8));
        } else {
            setR(n, (uint16_t)(int16_t)(int8_t)pipe());
        }
        endInstruction();
        return;
    case 0xB:                                                // FROM rN / MOVES
        if (!has(SFR_B)) { sreg = (uint8_t)n; return; }
        setDR(r[n]);
        flag(SFR_OV, r[dreg] & 0x80);
        zs(r[dreg]);
        endInstruction();
        return;
    case 0xC:
        if (op == 0xC0) {                                    // HIB
            setDR(sr() >> 8);
            flag(SFR_S, r[dreg] & 0x80);
            flag(SFR_Z, r[dreg] == 0);
        } else {                                             // OR / XOR
            uint16_t v = alt2 ? (uint16_t)n : r[n];
            setDR(!alt1 ? (sr() | v) : (sr() ^ v));
            zs(r[dreg]);
        }
        endInstruction();
        return;
    case 0xD:
        if (op != 0xDF) {                                    // INC rN
            setR(n, r[n] + 1);
            zs(r[n]);
        } else if (!alt2) {                                  // GETC
            colr = colour(readROMBuffer());
        } else if (!alt1) {                                  // RAMB
            syncRAMBuffer();
            rambr = sr() & 1;
        } else {                                             // ROMB
            syncROMBuffer();
            rombr = sr() & 0x7F;
        }
        endInstruction();
        return;
    case 0xE:
        if (op != 0xEF) {                                    // DEC rN
            setR(n, r[n] - 1);
            zs(r[n]);
        } else {                                             // GETB / GETBH / GETBL / GETBS
            switch ((alt2 ? 2 : 0) | (alt1 ? 1 : 0)) {
            case 0: setDR(readROMBuffer()); break;
            case 1: setDR((readROMBuffer() << 8) | (sr() & 0xFF)); break;
            case 2: setDR((sr() & 0xFF00) | readROMBuffer()); break;
            case 3: setDR((uint16_t)(int16_t)(int8_t)readROMBuffer()); break;
            }
        }
        endInstruction();
        return;
    case 0xF:                                                // IWT / LM / SM
        if (alt1) {
            uint8_t lo = pipe();
            ramaddr = (uint16_t)(lo | (pipe() << 8));
            uint8_t v = readRAMBuffer(ramaddr);
            setR(n, (readRAMBuffer(ramaddr ^ 1) << 8) | v);
        } else if (alt2) {
            uint8_t lo = pipe();
            ramaddr = (uint16_t)(lo | (pipe() << 8));
            writeRAMBuffer(ramaddr, (uint8_t)r[n]);
            writeRAMBuffer(ramaddr ^ 1, (uint8_t)(r[n] >> 8));
        } else {
            uint8_t lo = pipe();
            setR(n, (pipe() << 8) | lo);
        }
        endInstruction();
        return;
    }
}
