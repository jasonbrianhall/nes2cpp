#include "SA1.hpp"
#include <cstdio>
#include <cstring>

// Where addr lands in a memory of this size that isn't a power of two: the
// part past the largest power of two repeats (Cartridge.cpp's mirror())
uint32_t SNESSA1::mirror(uint32_t addr, uint32_t size)
{
    if (size == 0) return 0;
    uint32_t base = 0, mask = 1u << 23;
    while (addr >= size) {
        while (!(addr & mask)) mask >>= 1;
        addr -= mask;
        if (size > mask) { size -= mask; base += mask; }
        mask >>= 1;
    }
    return base + addr;
}

void SNESSA1::connect(RomRead read, void* ctx, uint32_t size, std::vector<uint8_t>* bwram, bool pal)
{
    romRead = read;
    romCtx = ctx;
    romSize = size;
    bw = bwram;
    scanlines = pal ? 312 : 262;
}

void SNESSA1::reset()
{
    // Its CPU as power on leaves it (it starts held in reset: CCNT bit 5)
    CPU65816T<SNESSA1>::Regs& r = cpu.regsMutable();
    r = CPU65816T<SNESSA1>::Regs{};
    r.E = true;
    r.P = 0x34;                           // I, M, X
    r.S = 0x01FF;
    cpu.wake();
    cpu.unstop();
    memset(iram, 0, sizeof iram);
    io = IO{};
    io.sa1Resb = true;
    for (int i = 0; i < 4; i++) io.bank[i] = (uint8_t)i;
    io.bwp = 0x0F;
    io.vb = 16;
    hcounter = vcounter = 0;
    interruptPending = false;
    vector = 0;
    ccDMA = false;
    ccLine = 0;
    mdr = 0;
}

bool SNESSA1::irq() const
{
    return (io.cpuIrqFl && io.cpuIrqEn) || (io.chdmaIrqFl && io.chdmaIrqEn);
}

// ---------------------------------------------------------------- running

void SNESSA1::step()
{
    now += 2;
    // The H/V timer: hcounter in master clocks (4 to a dot), a line 1364
    if (!io.hvselb) {
        hcounter += 2;
        if (hcounter >= 1364) {
            hcounter = 0;
            if (++vcounter >= scanlines) vcounter = 0;
        }
    } else {                              // linear: an 18-bit count
        hcounter += 2;
        vcounter += hcounter >> 11;
        hcounter &= 0x07FF;
        vcounter &= 0x01FF;
    }
    switch ((io.hen ? 1 : 0) | (io.ven ? 2 : 0)) {
    case 1: if (hcounter == (uint16_t)(io.hcnt << 2)) timerIRQ(); break;
    case 2: if (vcounter == io.vcnt && hcounter == 0) timerIRQ(); break;
    case 3: if (vcounter == io.vcnt && hcounter == (uint16_t)(io.hcnt << 2)) timerIRQ(); break;
    }
}

void SNESSA1::timerIRQ()
{
    io.timerIrqFl = true;
    if (io.timerIrqEn) {
        io.timerIrqCl = false;
        stopClock = 0;                    // (translated code: back to run() to take it)
    }
}

// Between instructions: an NMI, or an IRQ (timer, DMA, the console's) when
// I is clear. Either ends a WAI.
void SNESSA1::pollInterrupts()
{
    if (io.sa1Nmi && !io.sa1NmiCl) {
        interruptPending = true;
        vector = io.cnv;
        io.sa1NmiFl = true;
        io.sa1NmiCl = true;
        cpu.wake();
    } else if (!(cpu.regs().P & 0x04)) {
        if (io.timerIrqEn && !io.timerIrqCl) { interruptPending = true; vector = io.civ; io.timerIrqFl = true; cpu.wake(); }
        else if (io.dmaIrqEn && !io.dmaIrqCl) { interruptPending = true; vector = io.civ; io.dmaIrqFl = true; cpu.wake(); }
        else if (io.sa1Irq && !io.sa1IrqCl) { interruptPending = true; vector = io.civ; io.sa1IrqFl = true; cpu.wake(); }
    }
}

void SNESSA1::run(uint64_t clock)
{
    if (!stopReason.empty()) { if (now < clock) now = clock; return; }   // (stopped: see noInterpreter)
    while (now < clock) {
        if (io.sa1Rdyb || io.sa1Resb) {   // asleep (held in reset or waiting)
            if (io.hen || io.ven) { step(); continue; }
            uint64_t steps = (clock - now + 1) / 2;
            now += steps * 2;
            uint64_t h = hcounter + steps * 2;
            if (!io.hvselb) {
                vcounter = (uint16_t)((vcounter + h / 1364) % scanlines);
                hcounter = (uint16_t)(h % 1364);
            } else {
                vcounter = (uint16_t)((vcounter + (h >> 11)) & 0x1FF);
                hcounter = (uint16_t)(h & 0x7FF);
            }
            return;
        }
        pollInterrupts();
        if (interruptPending) {
            interruptPending = false;
            cpu.interruptTo(vector);
            continue;
        }
        if (cpu.waiting() || cpu.stopped()) { cpu.step(); continue; }
        const CPU65816Regs& r = cpu.regs();
        if (native && native[r.PB] && startMap(r.PB)) {
            stopClock = clock;
            uint32_t key = ((uint32_t)r.PC << 3) | (r.E ? 4u : (uint32_t)((r.P >> 4) & 3));
            if (native[r.PB](*this, key)) { nativeEntries++; continue; }
        }
        uint32_t addr = ((uint32_t)r.PB << 16) | r.PC;
        if (romCode(addr) &&
            codeRecord.insert((addr << 3) | (r.E ? 4u : (uint32_t)((r.P >> 4) & 3))).second)
            codeRecordChanged = true;
        bool inRom = r.PB >= 0xC0 || (!(r.PB & 0x40) && r.PC >= 0x8000);
        if (noInterpreter && inRom) {
            // (a standalone build: ROM code with no translation is logged
            // above, the SA-1 stops here and the engine stops the game. Its
            // code in I-RAM and BW-RAM, copied there from ROM data the build
            // has, still runs on the interpreter.)
            static const char* const names[5] = { "mx", "mX", "Mx", "MX", "E" };
            char where[96];
            snprintf(where, sizeof where, "$%02X:%04X (%s)%s", r.PB, r.PC, names[r.E ? 4 : (r.P >> 4) & 3],
                     romCode(addr) ? "" : ", in a bank the game moved");
            stopReason = std::string("The SA-1 reached code that wasn't translated, at ") + where +
                         ". This build has no interpreter (standalone), so it stopped there.";
            now = clock;
            return;
        }
        interpretedSteps++;
        cpu.step();
    }
}

// The SA-1's ROM code: what the converter can translate (where the console
// starts the banks: code in a bank the Super MMC moved runs interpreted and
// isn't logged). I-RAM and BW-RAM code is the interpreter's.
bool SNESSA1::romCode(uint32_t addr) const
{
    uint8_t bank = (uint8_t)(addr >> 16);
    if (!startMap(bank)) return false;
    return bank >= 0xC0 || (!(bank & 0x40) && (addr & 0xFFFF) >= 0x8000);
}

// ---------------------------------------------------------------- memory

// The ROM offset at addr ($00-$3F/$80-$BF:$8000-$FFFF or $C0-$FF; the same
// for both chips): the four 1 MB blocks C, D, E, F are $00-$1F, $20-$3F,
// $80-$9F, $A0-$BF (LoROM) and $C0-$CF ... $F0-$FF. The Super MMC
// ($2220-$2223) picks the megabyte each block shows; in the LoROM banks
// only when its bit 7 is set.
uint32_t SNESSA1::romOffset(uint32_t addr) const
{
    uint8_t bank = (uint8_t)(addr >> 16);
    bool lo = !(bank & 0x40);
    uint32_t off = lo ? (((uint32_t)(bank & 0x80) << 14) | ((uint32_t)(bank & 0x3F) << 15) | (addr & 0x7FFF))
                      : (addr & 0x3FFFFF);
    int block = (int)(off >> 20);
    if (!lo || io.bmode[block]) off = ((uint32_t)io.bank[block] << 20) | (off & 0xFFFFF);
    return off;
}

bool SNESSA1::startMap(uint8_t bank) const
{
    bool lo = !(bank & 0x40);
    int block = lo ? (((bank & 0x80) >> 6) | ((bank & 0x20) >> 5)) : ((bank >> 4) & 3);
    if (lo && !io.bmode[block]) return true;
    return io.bank[block] == block;
}

uint8_t SNESSA1::romAt(uint32_t addr)
{
    uint8_t v;
    if (cpuVector(addr, v)) return v;
    return rom(romOffset(addr));
}

// The console's NMI and IRQ vectors, when the SA-1 has set its own
// ($220C-$220F, SCNT bits 4 and 6)
bool SNESSA1::cpuVector(uint32_t addr, uint8_t& v) const
{
    if ((addr & 0xFFFFF0) != 0x00FFE0) return false;
    uint16_t a = addr & 0xFFFF;
    if (a == 0xFFEA && io.cpuNvsw) { v = (uint8_t)io.snv; return true; }
    if (a == 0xFFEB && io.cpuNvsw) { v = (uint8_t)(io.snv >> 8); return true; }
    if (a == 0xFFEE && io.cpuIvsw) { v = (uint8_t)io.siv; return true; }
    if (a == 0xFFEF && io.cpuIvsw) { v = (uint8_t)(io.siv >> 8); return true; }
    return false;
}

uint8_t SNESSA1::bwRead(uint32_t off) const
{
    if (!bw || bw->empty()) return mdr;
    return (*bw)[mirror(off & 0xFFFFFF, (uint32_t)bw->size())];
}

void SNESSA1::bwWrite(uint32_t off, uint8_t v)
{
    if (!bw || bw->empty()) return;
    (*bw)[mirror(off & 0xFFFFFF, (uint32_t)bw->size())] = v;
}

// BW-RAM as a bitmap ($60-$6F on the SA-1's side): a pixel a byte, 4 or
// 2 bits (BBF) packed into the RAM
uint8_t SNESSA1::bitmapRead(uint32_t off) const
{
    off &= 0xFFFFF;
    if (!io.bbf) {
        uint8_t b = bwRead(off >> 1);
        return (off & 1) ? (b >> 4) : (b & 0x0F);
    }
    uint8_t b = bwRead(off >> 2);
    return (b >> ((off & 3) * 2)) & 3;
}

void SNESSA1::bitmapWrite(uint32_t off, uint8_t v)
{
    off &= 0xFFFFF;
    if (!io.bbf) {
        uint8_t b = bwRead(off >> 1);
        b = (off & 1) ? (uint8_t)((b & 0x0F) | ((v & 0x0F) << 4)) : (uint8_t)((b & 0xF0) | (v & 0x0F));
        bwWrite(off >> 1, b);
    } else {
        int sh = (off & 3) * 2;
        uint8_t b = bwRead(off >> 2);
        b = (uint8_t)((b & ~(3 << sh)) | ((v & 3) << sh));
        bwWrite(off >> 2, b);
    }
}

// The SA-1's bus. Its cycle is 2 master clocks; BW-RAM takes two.
uint8_t SNESSA1::read(uint32_t addr)
{
    addr &= 0xFFFFFF;
    uint8_t bank = (uint8_t)(addr >> 16);
    uint16_t a = (uint16_t)addr;
    if (!(bank & 0x40)) {
        if ((a & 0xFE00) == 0x2200) { step(); return mdr = sa1IORead(a); }
        if (a >= 0x8000) { step(); return mdr = romAt(addr); }
        if (a >= 0x6000) {                // BW-RAM, 8 KB at a time (BMAP)
            step(); step();
            return mdr = io.sw46 ? bitmapRead((uint32_t)io.cbm * 0x2000 + (a & 0x1FFF))
                                 : bwRead((uint32_t)(io.cbm & 0x1F) * 0x2000 + (a & 0x1FFF));
        }
        if (a < 0x0800 || (a >= 0x3000 && a < 0x3800)) { step(); return mdr = iram[a & 0x7FF]; }
        step();
        return mdr;
    }
    if (bank >= 0xC0) { step(); return mdr = romAt(addr); }
    if (bank < 0x60) { step(); step(); return mdr = bwRead(addr); }          // $40-$5F
    if (bank < 0x70) { step(); step(); return mdr = bitmapRead(addr); }      // $60-$6F
    step();
    return mdr;
}

void SNESSA1::write(uint32_t addr, uint8_t v)
{
    addr &= 0xFFFFFF;
    mdr = v;
    uint8_t bank = (uint8_t)(addr >> 16);
    uint16_t a = (uint16_t)addr;
    if (!(bank & 0x40)) {
        if ((a & 0xFE00) == 0x2200) { step(); sa1IOWrite(a, v); return; }
        if (a >= 0x8000) { step(); return; }
        if (a >= 0x6000) {
            step(); step();
            if (io.sw46) bitmapWrite((uint32_t)io.cbm * 0x2000 + (a & 0x1FFF), v);
            else {
                uint32_t off = (uint32_t)(io.cbm & 0x1F) * 0x2000 + (a & 0x1FFF);
                if (!bwProtected(off)) bwWrite(off, v);
            }
            return;
        }
        if (a < 0x0800 || (a >= 0x3000 && a < 0x3800)) {
            step();
            if ((io.ciwp >> ((a >> 8) & 7)) & 1) iram[a & 0x7FF] = v;
            return;
        }
        step();
        return;
    }
    if (bank >= 0xC0) { step(); return; }
    if (bank < 0x60) { step(); step(); if (!bwProtected(addr)) bwWrite(addr, v); return; }
    if (bank < 0x70) { step(); step(); bitmapWrite(addr, v); return; }
    step();
}

// The bit-stream reader's reads ($230C/$230D): ROM, BW-RAM or I-RAM, with
// no cycles of their own
uint8_t SNESSA1::vbrRead(uint32_t addr)
{
    addr &= 0xFFFFFF;
    uint8_t bank = (uint8_t)(addr >> 16);
    uint16_t a = (uint16_t)addr;
    if ((!(bank & 0x40) && a >= 0x8000) || bank >= 0xC0) return romAt(addr);
    if ((!(bank & 0x40) && a >= 0x6000 && a < 0x8000) || (bank & 0xF0) == 0x40) return bwRead(addr);
    if (!(bank & 0x40) && (a < 0x0800 || (a >= 0x3000 && a < 0x3800))) return iram[a & 0x7FF];
    return 0xFF;
}

// ---------------------------------------------------------------- the console's side

// BW-RAM at $6000-$7FFF (8 KB of it, BMAPS) and $40-$4F
uint8_t SNESSA1::cpuBWRAM(uint32_t addr)
{
    uint32_t off = (addr & 0x400000) ? (addr & 0xFFFFFF) : ((uint32_t)io.sbm * 0x2000 + (addr & 0x1FFF));
    if (ccDMA) return dmaCC1Read(off);
    return bwRead(off);
}

void SNESSA1::cpuBWRAMWrite(uint32_t addr, uint8_t v)
{
    uint32_t off = (addr & 0x400000) ? (addr & 0xFFFFFF) : ((uint32_t)io.sbm * 0x2000 + (addr & 0x1FFF));
    if (bwProtected(off)) return;
    bwWrite(off, v);
}

void SNESSA1::cpuIRAMWrite(uint16_t a, uint8_t v)
{
    if ((io.siwp >> ((a >> 8) & 7)) & 1) iram[a & 0x7FF] = v;
}

uint8_t SNESSA1::cpuIORead(uint16_t a, uint8_t openBus)
{
    if ((a & 0x1FF) == 0x100) {           // $2300 SFR
        return (uint8_t)((io.cmeg & 0x0F) | (io.cpuNvsw ? 0x10 : 0) | (io.chdmaIrqFl ? 0x20 : 0)
                         | (io.cpuIvsw ? 0x40 : 0) | (io.cpuIrqFl ? 0x80 : 0));
    }
    return openBus;
}

void SNESSA1::cpuIOWrite(uint16_t a, uint8_t v)
{
    switch (0x2200 | (a & 0x1FF)) {
    case 0x2200:                          // CCNT: the SA-1's control
        if (io.sa1Resb && !(v & 0x20)) {
            // Out of reset: it starts at CRV in bank 0
            CPU65816T<SNESSA1>::Regs& r = cpu.regsMutable();
            r.PC = io.crv;
            r.PB = 0;
            r.DB = 0;
            cpu.unstop();
            io.ciwp = 0;
        }
        io.smeg = v & 0x0F;
        io.sa1Nmi = (v & 0x10) != 0;
        io.sa1Resb = (v & 0x20) != 0;
        io.sa1Rdyb = (v & 0x40) != 0;
        io.sa1Irq = (v & 0x80) != 0;
        if (io.sa1Irq) { io.sa1IrqFl = true; if (io.sa1IrqEn) io.sa1IrqCl = false; }
        if (io.sa1Nmi) { io.sa1NmiFl = true; if (io.sa1NmiEn) io.sa1NmiCl = false; }
        return;
    case 0x2201:                          // SIE
        if (!io.chdmaIrqEn && (v & 0x20) && io.chdmaIrqFl) io.chdmaIrqCl = false;
        if (!io.cpuIrqEn && (v & 0x80) && io.cpuIrqFl) io.cpuIrqCl = false;
        io.chdmaIrqEn = (v & 0x20) != 0;
        io.cpuIrqEn = (v & 0x80) != 0;
        return;
    case 0x2202:                          // SIC
        io.chdmaIrqCl = (v & 0x20) != 0;
        io.cpuIrqCl = (v & 0x80) != 0;
        if (io.chdmaIrqCl) io.chdmaIrqFl = false;
        if (io.cpuIrqCl) io.cpuIrqFl = false;
        return;
    case 0x2203: io.crv = (uint16_t)((io.crv & 0xFF00) | v); return;
    case 0x2204: io.crv = (uint16_t)((io.crv & 0x00FF) | (v << 8)); return;
    case 0x2205: io.cnv = (uint16_t)((io.cnv & 0xFF00) | v); return;
    case 0x2206: io.cnv = (uint16_t)((io.cnv & 0x00FF) | (v << 8)); return;
    case 0x2207: io.civ = (uint16_t)((io.civ & 0xFF00) | v); return;
    case 0x2208: io.civ = (uint16_t)((io.civ & 0x00FF) | (v << 8)); return;
    case 0x2220: case 0x2221: case 0x2222: case 0x2223:   // CXB-FXB: Super MMC
        io.bank[a & 3] = v & 7;
        io.bmode[a & 3] = (v & 0x80) != 0;
        return;
    case 0x2224: io.sbm = v & 0x1F; return;              // BMAPS
    case 0x2226: io.swen = (v & 0x80) != 0; return;      // SBWE
    case 0x2228: io.bwp = v & 0x0F; return;              // BWPA
    case 0x2229: io.siwp = v; return;                    // SIWP
    case 0x2231: case 0x2232: case 0x2233: case 0x2234:
    case 0x2235: case 0x2236: case 0x2237:
        sharedIOWrite(a, v);
        return;
    }
}

// ---------------------------------------------------------------- the SA-1's registers

uint8_t SNESSA1::sa1IORead(uint16_t a)
{
    switch (0x2200 | (a & 0x1FF)) {
    case 0x2301:                          // CFR
        return (uint8_t)((io.smeg & 0x0F) | (io.sa1NmiFl ? 0x10 : 0) | (io.dmaIrqFl ? 0x20 : 0)
                         | (io.timerIrqFl ? 0x40 : 0) | (io.sa1IrqFl ? 0x80 : 0));
    case 0x2302:                          // HCR: reading it latches both counters
        io.hcr = hcounter >> 2;
        io.vcr = vcounter;
        return (uint8_t)io.hcr;
    case 0x2303: return (uint8_t)(io.hcr >> 8);
    case 0x2304: return (uint8_t)io.vcr;
    case 0x2305: return (uint8_t)(io.vcr >> 8);
    case 0x2306: return (uint8_t)io.mr;   // MR: the arithmetic result
    case 0x2307: return (uint8_t)(io.mr >> 8);
    case 0x2308: return (uint8_t)(io.mr >> 16);
    case 0x2309: return (uint8_t)(io.mr >> 24);
    case 0x230A: return (uint8_t)(io.mr >> 32);
    case 0x230B: return io.overflow ? 0x80 : 0x00;
    case 0x230C:                          // VDPL: 16 bits of the stream at VA, bit VBIT on
    case 0x230D: {                        // VDPH (and the step on, in auto mode)
        uint32_t d = vbrRead(io.va) | (vbrRead(io.va + 1) << 8) | (vbrRead(io.va + 2) << 16);
        d >>= io.vbit;
        if ((a & 0x1FF) == 0x10C) return (uint8_t)d;
        if (io.hl) {
            io.vbit += io.vb;
            io.va = (io.va + (io.vbit >> 3)) & 0xFFFFFF;
            io.vbit &= 7;
        }
        return (uint8_t)(d >> 8);
    }
    }
    return 0xFF;
}

void SNESSA1::sa1IOWrite(uint16_t a, uint8_t v)
{
    // (CIE, CIC and the DMA's start can let an interrupt through: translated
    // code goes back to run() to check, as the interpreter does)
    uint16_t reg = 0x2200 | (a & 0x1FF);
    if (reg == 0x220A || reg == 0x220B || reg == 0x2236 || reg == 0x2237) stopClock = 0;
    switch (reg) {
    case 0x2209:                          // SCNT: the console's control
        io.cmeg = v & 0x0F;
        io.cpuNvsw = (v & 0x10) != 0;
        io.cpuIvsw = (v & 0x40) != 0;
        io.cpuIrq = (v & 0x80) != 0;
        if (io.cpuIrq) { io.cpuIrqFl = true; if (io.cpuIrqEn) io.cpuIrqCl = false; }
        return;
    case 0x220A:                          // CIE
        if (!io.sa1NmiEn && (v & 0x10) && io.sa1NmiFl) io.sa1NmiCl = false;
        if (!io.dmaIrqEn && (v & 0x20) && io.dmaIrqFl) io.dmaIrqCl = false;
        if (!io.timerIrqEn && (v & 0x40) && io.timerIrqFl) io.timerIrqCl = false;
        if (!io.sa1IrqEn && (v & 0x80) && io.sa1IrqFl) io.sa1IrqCl = false;
        io.sa1NmiEn = (v & 0x10) != 0;
        io.dmaIrqEn = (v & 0x20) != 0;
        io.timerIrqEn = (v & 0x40) != 0;
        io.sa1IrqEn = (v & 0x80) != 0;
        return;
    case 0x220B:                          // CIC
        io.sa1NmiCl = (v & 0x10) != 0;
        io.dmaIrqCl = (v & 0x20) != 0;
        io.timerIrqCl = (v & 0x40) != 0;
        io.sa1IrqCl = (v & 0x80) != 0;
        if (io.sa1NmiCl) io.sa1NmiFl = false;
        if (io.sa1IrqCl) io.sa1IrqFl = false;
        if (io.timerIrqCl) io.timerIrqFl = false;
        if (io.dmaIrqCl) io.dmaIrqFl = false;
        return;
    case 0x220C: io.snv = (uint16_t)((io.snv & 0xFF00) | v); return;
    case 0x220D: io.snv = (uint16_t)((io.snv & 0x00FF) | (v << 8)); return;
    case 0x220E: io.siv = (uint16_t)((io.siv & 0xFF00) | v); return;
    case 0x220F: io.siv = (uint16_t)((io.siv & 0x00FF) | (v << 8)); return;
    case 0x2210:                          // TMC
        io.hen = (v & 0x01) != 0;
        io.ven = (v & 0x02) != 0;
        io.hvselb = (v & 0x80) != 0;
        return;
    case 0x2211: hcounter = vcounter = 0; return;        // CTR: restart the timer
    case 0x2212: io.hcnt = (uint16_t)((io.hcnt & 0xFF00) | v); return;
    case 0x2213: io.hcnt = (uint16_t)((io.hcnt & 0x00FF) | (v << 8)); return;
    case 0x2214: io.vcnt = (uint16_t)((io.vcnt & 0xFF00) | v); return;
    case 0x2215: io.vcnt = (uint16_t)((io.vcnt & 0x00FF) | (v << 8)); return;
    case 0x2225: io.cbm = v & 0x7F; io.sw46 = (v & 0x80) != 0; return;   // BMAP
    case 0x2227: io.cwen = (v & 0x80) != 0; return;      // CBWE
    case 0x222A: io.ciwp = v; return;                    // CIWP
    case 0x2230:                          // DCNT
        io.sd = v & 3;
        io.dd = (v & 0x04) != 0;
        io.cdsel = (v & 0x10) != 0;
        io.cden = (v & 0x20) != 0;
        io.dprio = (v & 0x40) != 0;
        io.dmaen = (v & 0x80) != 0;
        if (!io.dmaen) ccLine = 0;
        return;
    case 0x2231: case 0x2232: case 0x2233: case 0x2234:
    case 0x2235: case 0x2236: case 0x2237:
        sharedIOWrite(a, v);
        return;
    case 0x2238: io.dtc = (uint16_t)((io.dtc & 0xFF00) | v); return;
    case 0x2239: io.dtc = (uint16_t)((io.dtc & 0x00FF) | (v << 8)); return;
    case 0x223F: io.bbf = (v & 0x80) != 0; return;
    case 0x2250:                          // MCNT
        io.md = (v & 0x01) != 0;
        io.acm = (v & 0x02) != 0;
        if (io.acm) io.mr = 0;
        return;
    case 0x2251: io.ma = (uint16_t)((io.ma & 0xFF00) | v); return;
    case 0x2252: io.ma = (uint16_t)((io.ma & 0x00FF) | (v << 8)); return;
    case 0x2253: io.mb = (uint16_t)((io.mb & 0xFF00) | v); return;
    case 0x2254:                          // MBH: starts the operation
        io.mb = (uint16_t)((io.mb & 0x00FF) | (v << 8));
        if (!io.acm) {
            if (!io.md) {                 // signed 16 x 16
                io.mr = (uint32_t)((int32_t)(int16_t)io.ma * (int16_t)io.mb);
                io.mb = 0;
            } else {                      // signed 16 / unsigned 16: remainder, quotient
                if (io.mb == 0) io.mr = 0;
                else {
                    int32_t dividend = (int16_t)io.ma, divisor = io.mb;
                    int32_t rem = dividend >= 0 ? dividend % divisor : ((dividend % divisor + divisor) % divisor);
                    uint16_t quot = (uint16_t)((dividend - rem) / divisor);
                    io.mr = ((uint32_t)(uint16_t)rem << 16) | quot;
                }
                io.ma = 0;
                io.mb = 0;
            }
        } else {                          // sum of products, 40 bits
            io.mr += (uint64_t)(int64_t)((int32_t)(int16_t)io.ma * (int16_t)io.mb);
            io.overflow = (io.mr >> 40) != 0;
            io.mr &= 0xFFFFFFFFFFull;
            io.mb = 0;
        }
        return;
    case 0x2258:                          // VBD
        io.vb = v & 0x0F;
        io.hl = (v & 0x80) != 0;
        if (io.vb == 0) io.vb = 16;
        if (!io.hl) {                     // fixed mode: step on now
            io.vbit += io.vb;
            io.va = (io.va + (io.vbit >> 3)) & 0xFFFFFF;
            io.vbit &= 7;
        }
        return;
    case 0x2259: io.va = (io.va & 0xFFFF00) | v; return;
    case 0x225A: io.va = (io.va & 0xFF00FF) | (v << 8); return;
    case 0x225B: io.va = (io.va & 0x00FFFF) | ((uint32_t)v << 16); io.vbit = 0; return;
    default:
        if ((a & 0x1FF) >= 0x40 && (a & 0x1FF) < 0x50) {   // BRF
            io.brf[a & 15] = v;
            if (((a & 15) == 7 || (a & 15) == 15) && io.dmaen && io.cden && !io.cdsel) dmaCC2();
        }
        return;
    }
}

// Registers both chips write: the DMA's addresses (writing the
// destination's starts a transfer)
void SNESSA1::sharedIOWrite(uint16_t a, uint8_t v)
{
    switch (0x2200 | (a & 0x1FF)) {
    case 0x2231:                          // CDMA
        io.dmacb = v & 3;
        io.dmasize = (v >> 2) & 7;
        io.chdend = (v & 0x80) != 0;
        if (io.dmacb > 2) io.dmacb = 2;
        if (io.dmasize > 5) io.dmasize = 5;
        if (io.chdend) ccDMA = false;
        return;
    case 0x2232: io.dsa = (io.dsa & 0xFFFF00) | v; return;
    case 0x2233: io.dsa = (io.dsa & 0xFF00FF) | (v << 8); return;
    case 0x2234: io.dsa = (io.dsa & 0x00FFFF) | ((uint32_t)v << 16); return;
    case 0x2235: io.dda = (io.dda & 0xFFFF00) | v; return;
    case 0x2236:
        io.dda = (io.dda & 0xFF00FF) | (v << 8);
        if (io.dmaen) {
            if (!io.cden && !io.dd) dmaNormal();          // to I-RAM
            else if (io.cden && io.cdsel) dmaCC1();
        }
        return;
    case 0x2237:
        io.dda = (io.dda & 0x00FFFF) | ((uint32_t)v << 16);
        if (io.dmaen && !io.cden && io.dd) dmaNormal();   // to BW-RAM
        return;
    }
}

// ---------------------------------------------------------------- DMA

// A plain copy: ROM, BW-RAM or I-RAM to I-RAM or BW-RAM, DTC bytes
void SNESSA1::dmaNormal()
{
    while (io.dtc--) {
        uint8_t d = mdr;
        uint32_t src = io.dsa, dst = io.dda;
        io.dsa = (io.dsa + 1) & 0xFFFFFF;
        io.dda = (io.dda + 1) & 0xFFFFFF;
        if (io.sd == 0 && io.dd) { step(); step(); d = romAt(src); bwWrite(dst, d); }
        if (io.sd == 0 && !io.dd) { step(); d = romAt(src); iram[dst & 0x7FF] = d; }
        if (io.sd == 1 && !io.dd) { step(); step(); d = bwRead(src); iram[dst & 0x7FF] = d; }
        if (io.sd == 2 && io.dd) { step(); step(); d = iram[src & 0x7FF]; bwWrite(dst, d); }
    }
    io.dmaIrqFl = true;
    if (io.dmaIrqEn) io.dmaIrqCl = false;
}

// Character conversion type 1: the console DMAs from BW-RAM, and each read
// of a tile's first byte converts that tile (a bitmap in BW-RAM) into SNES
// planar format in I-RAM, which the reads then return
void SNESSA1::dmaCC1()
{
    ccDMA = true;
    io.chdmaIrqFl = true;
    if (io.chdmaIrqEn) io.chdmaIrqCl = false;
}

uint8_t SNESSA1::dmaCC1Read(uint32_t addr)
{
    // 16 bytes a tile (2 bits a pixel), 32 (4) or 64 (8)
    uint32_t charmask = (1u << (6 - io.dmacb)) - 1;
    if ((addr & charmask) == 0 && bw && !bw->empty()) {
        uint32_t bpp = 2u << (2 - io.dmacb);
        uint32_t bpl = (8u << io.dmasize) >> io.dmacb;
        uint32_t bwmask = (uint32_t)bw->size() - 1;
        uint32_t tile = ((addr - io.dsa) & bwmask) >> (6 - io.dmacb);
        uint32_t ty = tile >> io.dmasize;
        uint32_t tx = tile & ((1u << io.dmasize) - 1);
        uint32_t bwaddr = io.dsa + ty * 8 * bpl + tx * bpp;
        for (uint32_t y = 0; y < 8; y++) {
            uint64_t data = 0;
            for (uint32_t byte = 0; byte < bpp; byte++)
                data |= (uint64_t)bwRead((bwaddr + byte) & bwmask) << (byte << 3);
            bwaddr += bpl;
            uint8_t out[8] = {};
            for (uint32_t x = 0; x < 8; x++) {
                out[0] |= (data & 1) << (7 - x); data >>= 1;
                out[1] |= (data & 1) << (7 - x); data >>= 1;
                if (io.dmacb == 2) continue;
                out[2] |= (data & 1) << (7 - x); data >>= 1;
                out[3] |= (data & 1) << (7 - x); data >>= 1;
                if (io.dmacb == 1) continue;
                out[4] |= (data & 1) << (7 - x); data >>= 1;
                out[5] |= (data & 1) << (7 - x); data >>= 1;
                out[6] |= (data & 1) << (7 - x); data >>= 1;
                out[7] |= (data & 1) << (7 - x); data >>= 1;
            }
            for (uint32_t byte = 0; byte < bpp; byte++) {
                uint32_t p = io.dda + (y << 1) + ((byte & 6) << 3) + (byte & 1);
                iram[p & 0x7FF] = out[byte];
            }
        }
    }
    return iram[(io.dda + (addr & charmask)) & 0x7FF];
}

// Character conversion type 2: the SA-1 writes a line of 8 pixels to the
// bitmap registers and gets it in planar form in I-RAM
void SNESSA1::dmaCC2()
{
    const uint8_t* brf = &io.brf[(ccLine & 1) << 3];
    uint32_t bpp = 2u << (2 - io.dmacb);
    uint32_t addr = io.dda & 0x07FF;
    addr &= ~((1u << (7 - io.dmacb)) - 1);
    addr += (ccLine & 8) * bpp;
    addr += (ccLine & 7) * 2;
    for (uint32_t byte = 0; byte < bpp; byte++) {
        uint8_t out = 0;
        for (int bit = 0; bit < 8; bit++) out |= ((brf[bit] >> byte) & 1) << (7 - bit);
        iram[(addr + ((byte & 6) << 3) + (byte & 1)) & 0x7FF] = out;
    }
    ccLine = (ccLine + 1) & 15;
}

// ---------------------------------------------------------------- save states

void SNESSA1::serialize(StateIO& s)
{
    cpu.serialize(s);
    s.bytes(iram, sizeof iram);
    s.pod(io);
    s.pod(now);
    s.pod(hcounter); s.pod(vcounter);
    s.pod(interruptPending); s.pod(vector);
    s.pod(ccDMA); s.pod(ccLine); s.pod(mdr);
}
