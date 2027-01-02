#include "Bus.hpp"
#include "SnesStats.hpp"
#include <cstring>

void SNESBus::reset()
{
    memset(wram, 0x55, sizeof wram);
    clock = 0;
    nmiPending = irqLine = chipIRQ = false;
    setChipMode();
    mdr = 0; wramAddr = 0;
    nmitimen = 0; wrio = 0xFF; memsel = 0; hdmaen = 0;
    nmiFlag = timeUp = vblank = autoReadBusy = false;
    vblankClock = ~(uint64_t)0; nmiReadEarly = false;
    memset(joy, 0, sizeof joy);
    for (auto& d : dma) d = DMAChannel();
    vcounter = 0; lineStartClock = 0;
}

// Master clocks for one access at addr
int SNESBus::speed(uint32_t addr) const
{
    uint8_t bank = addr >> 16;
    uint16_t a = addr & 0xFFFF;
    if (bank & 0x40) {                               // $40-$7F, $C0-$FF
        return (bank & 0x80) && (memsel & 1) ? cpuFast : cpuSlow;
    }
    if (a < 0x2000) return cpuSlow;
    if (a < 0x4000) return cpuFast;
    if (a < 0x4200) return cpuXSlow;                 // the old joypad ports
    if (a < 0x6000) return cpuFast;
    if (a < 0x8000) return cpuSlow;
    return (bank & 0x80) && (memsel & 1) ? cpuFast : cpuSlow;   // FastROM in $80-$BF
}

void SNESBus::setCpuTurbo(int n)
{
    // (6, 8 and 12 clocks divided by n; 8 / 3 rounds to 3)
    turbo = n == 2 || n == 3 ? n : 1;
    cpuFast = (uint8_t)(6 / turbo);
    cpuSlow = (uint8_t)((8 + turbo / 2) / turbo);
    cpuXSlow = (uint8_t)(12 / turbo);
}

// (the chip's time measured: kept out of syncChip, which every bus access
// calls, so it stays as small as it was)
SNES_STATS_COLD static void chipRunMeasured(SNESCartridge& cart, uint64_t clock)
{
    SnesStats::Scope stats(SnesStats::CHIP);
    cart.chipRun(clock);
}

void SNESBus::runChip()
{
    if (!cart.chipRuns()) return;         // (always true here; it lets the compiler see which chips)
    if (chipMode == 1) cart.chipRun(clock);
    else chipRunMeasured(cart, clock);
    bool i = cart.chipIRQ();
    if (i != chipIRQ) {
        chipIRQ = i;
        irqLine = timeUp || chipIRQ;
        if (irqLine) stopClock = 0;
    }
}

uint8_t SNESBus::read(uint32_t addr)
{
    addr &= 0xFFFFFF;
    clock += speed(addr);
    uint8_t bank = addr >> 16;
    uint16_t a = addr & 0xFFFF;

    if (bank == 0x7E || bank == 0x7F) return mdr = wram[addr & 0x1FFFF];
    if (!(bank & 0x40)) {                            // system banks $00-$3F, $80-$BF
        if (a < 0x2000) return mdr = wram[a];
        if (a >= 0x2100 && a < 0x2200) return mdr = readB((uint8_t)a);
        if (a >= 0x4000 && a < 0x4400) return mdr = readIO(a);
        if (a >= 0x4800 && a < 0x4810 && cart.chip() == SNESCartridge::SDD1) return mdr = cart.chipIORead(a, mdr);
        if (a >= 0x3000 && a < 0x3500 && cart.chip() == SNESCartridge::SUPERFX) {
            syncChip();
            mdr = cart.fxIORead(a);
            syncChip();                      // ($3031 clears its IRQ)
            return mdr;
        }
        if (cart.chip() == SNESCartridge::SA1) {
            if (a >= 0x2200 && a < 0x2400) { syncChip(); return mdr = cart.sa1IORead(a, mdr); }
            if (a >= 0x3000 && a < 0x3800) { syncChip(); return mdr = cart.sa1IRAMRead(a); }
        }
        if (cart.sysIO()) {                          // (the SPC7110's and the S-RTC's registers)
            uint8_t v;
            syncChip();
            if (cart.sysRead(a, v)) return mdr = v;
        }
        if (a < 0x6000) return mdr;                  // unmapped: open bus
    }
    // (SA-1: not on the interpreter's opcode fetches, which translated code
    // doesn't make, so both see the SA-1 at the same times)
    if (!cpuFetch || cart.chip() != SNESCartridge::SA1) syncChip();
    bool mapped;
    cart.lastRom = -1;
    uint8_t v = cart.read(addr, mapped);
    if (cart.lastRom >= 0 && !cpuFetch) cart.noteData();   // (snes2cpp: ROM data the game reads)
    return mapped ? (mdr = v) : mdr;
}

void SNESBus::write(uint32_t addr, uint8_t v)
{
    addr &= 0xFFFFFF;
    clock += speed(addr);
    mdr = v;
    uint8_t bank = addr >> 16;
    uint16_t a = addr & 0xFFFF;

    if (bank == 0x7E || bank == 0x7F) { wramWrite(addr & 0x1FFFF, v); return; }
    if (!(bank & 0x40)) {
        if (a < 0x2000) { wramWrite(a, v); return; }
        if (a >= 0x2100 && a < 0x2200) { writeB((uint8_t)a, v); return; }
        if (a >= 0x4000 && a < 0x4400) { writeIO(a, v); return; }
        if (a >= 0x4800 && a < 0x4810 && cart.chip() == SNESCartridge::SDD1) { cart.chipIOWrite(a, v); return; }
        if (a >= 0x3000 && a < 0x3500 && cart.chip() == SNESCartridge::SUPERFX) {
            syncChip();
            cart.fxIOWrite(a, v);
            syncChip();
            return;
        }
        if (cart.chip() == SNESCartridge::SA1) {
            if (a >= 0x2200 && a < 0x2400) { syncChip(); cart.sa1IOWrite(a, v); syncChip(); return; }
            if (a >= 0x3000 && a < 0x3800) { syncChip(); cart.sa1IRAMWrite(a, v); return; }
        }
        if (cart.sysIO()) {
            syncChip();
            if (cart.sysWrite(a, v)) return;
        }
        if (a < 0x6000) return;
    }
    syncChip();
    cart.write(addr, v);
}

uint8_t SNESBus::readB(uint8_t reg)
{
    if (reg == 0x37) {   // SLHV: latch the counters (only with WRIO bit 7 set)
        if (wrio & 0x80) ppu.latchCounters(hcounter(), vcounter);
        return mdr;
    }
    if (reg < 0x40) return ppu.read(0x2100 | reg, mdr);
    if (reg < 0x80) return apu.cpuRead(reg & 3, clock);
    if (reg == 0x80) { uint8_t v = wram[wramAddr]; wramAddr = (wramAddr + 1) & 0x1FFFF; return v; }
    return mdr;
}

void SNESBus::writeB(uint8_t reg, uint8_t v)
{
    if (reg < 0x40) {
        if (reg < 0x34 && ppu.drawing()) ppu.catchUp(hcounter(), reg, v);   // (a change in the middle of a line)
        ppu.write(0x2100 | reg, v);
    }
    else if (reg < 0x80) apu.cpuWrite(reg & 3, v, clock);
    else if (reg == 0x80) { wramWrite(wramAddr, v); wramAddr = (wramAddr + 1) & 0x1FFFF; }
    else if (reg == 0x81) wramAddr = (wramAddr & 0x1FF00) | v;
    else if (reg == 0x82) wramAddr = (wramAddr & 0x100FF) | (v << 8);
    else if (reg == 0x83) wramAddr = (wramAddr & 0x0FFFF) | ((v & 1) << 16);
}

uint8_t SNESBus::readIO(uint16_t a)
{
    if (a == 0x4016) return (mdr & 0xFC) | pad1.serialBit();
    if (a == 0x4017) return (mdr & 0xE0) | 0x1C | port2Bits();
    if (a >= 0x4300) {
        DMAChannel& d = dma[(a >> 4) & 7];
        switch (a & 0x0F) {
        case 0x0: return d.ctrl;
        case 0x1: return d.bAddr;
        case 0x2: return d.aAddr & 0xFF;
        case 0x3: return d.aAddr >> 8;
        case 0x4: return d.aBank;
        case 0x5: return d.count & 0xFF;
        case 0x6: return d.count >> 8;
        case 0x7: return d.indirectBank;
        case 0x8: return d.hdmaAddr & 0xFF;
        case 0x9: return d.hdmaAddr >> 8;
        case 0xA: return d.lineCounter;
        case 0xB: case 0xF: return d.unused;
        }
        return mdr;
    }
    switch (a) {
    case 0x4210: {
        bool flag = nmiFlag;
        if (!vblank && !nmiReadEarly && clock >= vblankClock) { flag = true; nmiReadEarly = true; }
        uint8_t v = (mdr & 0x70) | (flag ? 0x80 : 0) | 0x02;
        nmiFlag = false;
        return v;
    }
    case 0x4211: { uint8_t v = (mdr & 0x7F) | (timeUp ? 0x80 : 0); timeUp = false; irqLine = chipIRQ; return v; }
    case 0x4212: {
        int h = hcounter();
        bool hblank = h < 1 || h >= 274;
        return (mdr & 0x3E) | (vblank ? 0x80 : 0) | (hblank ? 0x40 : 0) | (autoReadBusy ? 0x01 : 0);
    }
    case 0x4213: return wrio;
    case 0x4214: return rddiv & 0xFF;
    case 0x4215: return rddiv >> 8;
    case 0x4216: return rdmpy & 0xFF;
    case 0x4217: return rdmpy >> 8;
    }
    if (a >= 0x4218 && a < 0x4220) {
        uint16_t j = joy[(a - 0x4218) >> 1];
        return (a & 1) ? j >> 8 : j & 0xFF;
    }
    return mdr;
}

void SNESBus::writeIO(uint16_t a, uint8_t v)
{
    if (a == 0x4016) {
        pad1.strobe(v & 1); pad2.strobe(v & 1);
        pad3.strobe(v & 1); pad4.strobe(v & 1);      // (the Multitap's: latched all together)
        return;
    }
    if (a >= 0x4300) {
        cart.dmaRegWrite(a, v);                      // (the S-DD1 watches these)
        DMAChannel& d = dma[(a >> 4) & 7];
        switch (a & 0x0F) {
        case 0x0: d.ctrl = v; break;
        case 0x1: d.bAddr = v; break;
        case 0x2: d.aAddr = (d.aAddr & 0xFF00) | v; break;
        case 0x3: d.aAddr = (d.aAddr & 0x00FF) | (v << 8); break;
        case 0x4: d.aBank = v; break;
        case 0x5: d.count = (d.count & 0xFF00) | v; break;
        case 0x6: d.count = (d.count & 0x00FF) | (v << 8); break;
        case 0x7: d.indirectBank = v; break;
        case 0x8: d.hdmaAddr = (d.hdmaAddr & 0xFF00) | v; break;
        case 0x9: d.hdmaAddr = (d.hdmaAddr & 0x00FF) | (v << 8); break;
        case 0xA: d.lineCounter = v; break;
        case 0xB: case 0xF: d.unused = v; break;
        }
        return;
    }
    switch (a) {
    case 0x4200:
        // Turning NMI on during vblank with the flag still set fires it
        if (!(nmitimen & 0x80) && (v & 0x80) && nmiFlag) { nmiPending = true; stopClock = 0; }
        nmitimen = v;
        if (!(v & 0x30)) { timeUp = false; irqLine = chipIRQ; }
        break;
    case 0x4201:
        if ((wrio & 0x80) && !(v & 0x80)) ppu.latchCounters(hcounter(), vcounter);
        wrio = v;
        break;
    case 0x4202: wrmpya = v; break;
    case 0x4203: rdmpy = (uint16_t)(wrmpya * v); rddiv = v; break;   // TODO: result 8 cycles later
    case 0x4204: wrdiv = (wrdiv & 0xFF00) | v; break;
    case 0x4205: wrdiv = (wrdiv & 0x00FF) | (v << 8); break;
    case 0x4206:
        if (v == 0) { rddiv = 0xFFFF; rdmpy = wrdiv; }
        else { rddiv = wrdiv / v; rdmpy = wrdiv % v; }
        break;
    case 0x4207: htimeL = v; break;
    case 0x4208: htimeH = v & 1; break;
    case 0x4209: vtimeL = v; break;
    case 0x420A: vtimeH = v & 1; break;
    case 0x420B: runDMA(v); break;
    case 0x420C: hdmaen = v; break;
    case 0x420D: memsel = v; break;
    }
}

// General-purpose DMA: all enabled channels, lowest first, CPU halted
void SNESBus::runDMA(uint8_t channels)
{
    static const uint8_t pattern[8][4] = {
        {0,0,0,0}, {0,1,0,1}, {0,0,0,0}, {0,0,1,1},
        {0,1,2,3}, {0,1,0,1}, {0,0,0,0}, {0,0,1,1},
    };
    SnesStats::Scope stats(SnesStats::DMA);
    RealSpeed real(*this);
    clock += 8;
    for (int c = 0; c < 8; c++) {
        if (!(channels & (1 << c))) continue;
        DMAChannel& d = dma[c];
        clock += 8;
        int mode = d.ctrl & 7, step = (d.ctrl >> 3) & 3, i = 0;
        bool toA = (d.ctrl & 0x80) != 0;
        do {
            uint8_t b = (uint8_t)(d.bAddr + pattern[mode][i & 3]);
            uint32_t aAddr = ((uint32_t)d.aBank << 16) | d.aAddr;
            // A-bus accesses to $21xx/$43xx/$420B-C during DMA are not
            // allowed; the transfer just doesn't reach them
            uint16_t lo = d.aAddr;
            bool aBlocked = !(d.aBank & 0x40) && ((lo >= 0x2100 && lo < 0x2200) || (lo >= 0x4300 && lo < 0x4380));
            if (toA) { uint8_t v = readB(b); if (!aBlocked) write(aAddr, v); else clock += 8; }
            else     { uint8_t v = aBlocked ? mdr : read(aAddr); writeB(b, v); }
            if (step == 0) d.aAddr++;
            else if (step == 2) d.aAddr--;
            i++;
            d.count--;
        } while (d.count != 0);
    }
}

void SNESBus::startVBlank()
{
    vblank = true;
    nmiFlag = !nmiReadEarly;             // (already read: see vblankDueAt)
    nmiReadEarly = false;
    vblankClock = ~(uint64_t)0;
    if (nmitimen & 0x80) { nmiPending = true; stopClock = 0; }
    if (nmitimen & 0x01) {   // joypad auto-read: about 3 lines, $4212 bit 0 meanwhile
        autoReadPads();
        autoReadBusy = true;
    }
}

// The auto-read: each port's two data lines, 16 bits each, into $4218-$421F
// (JOY1/JOY3 port 1, JOY2/JOY4 port 2). It latches every pad, then clocks
// the ones on the lines: through the Multitap, the pair WRIO bit 7 picks
// (the other pair stays latched, for the game to read from $4017).
void SNESBus::autoReadPads()
{
    joy[0] = pad1.bits();
    pad1.autoRead();
    joy[2] = 0;
    if (!multitap) {
        joy[1] = pad2.bits();
        joy[3] = 0;
        pad2.autoRead();
    } else if (wrio & 0x80) {
        joy[1] = pad2.bits();
        joy[3] = pad3.bits();
        pad2.autoRead(); pad3.autoRead();
        pad4.strobe(true); pad4.strobe(false);
    } else {
        joy[1] = pad4.bits();
        joy[3] = 0;                                   // (controller 5: none)
        pad4.autoRead();
        pad2.strobe(true); pad2.strobe(false);
        pad3.strobe(true); pad3.strobe(false);
    }
}

// $4017's data lines (bit 0, bit 1): pad 2, or the Multitap's as above
uint8_t SNESBus::port2Bits()
{
    if (!multitap) return pad2.serialBit();
    if (pad2.latched()) return 2;                    // latch held: line 2 high, the Multitap is there
    if (wrio & 0x80) return pad2.serialBit() | (pad3.serialBit() << 1);
    return pad4.serialBit();                         // (line 2: controller 5, none)
}

void SNESBus::endVBlank()
{
    vblank = false;
    nmiFlag = false;
}

int SNESBus::irqTime(int line) const
{
    uint16_t htime = (uint16_t)((htimeH << 8) | htimeL), vtime = (uint16_t)((vtimeH << 8) | vtimeL);
    switch ((nmitimen >> 4) & 3) {
    case 1: return htime < 340 ? htime * 4 + 14 : -1;                     // every line at H
    case 2: return line == vtime ? 10 : -1;                               // line V, its start
    case 3: return line == vtime && htime < 340 ? htime * 4 + 14 : -1;    // line V at H
    }
    return -1;
}

// HDMA. Each channel's table: a line count byte (bit 7: transfer every
// line, else once and wait), then the data (direct) or a 16-bit address
// of it (indirect, in the bank $4307 gives).
static const uint8_t HDMA_PATTERN[8][4] = {
    {0,0,0,0}, {0,1,0,1}, {0,0,0,0}, {0,0,1,1},
    {0,1,2,3}, {0,1,0,1}, {0,0,0,0}, {0,0,1,1},
};
static const uint8_t HDMA_LENGTH[8] = { 1, 2, 2, 4, 4, 4, 2, 4 };

void SNESBus::hdmaLoadLine(DMAChannel& d)
{
    d.lineCounter = read(((uint32_t)d.aBank << 16) | d.hdmaAddr++);
    if (d.ctrl & 0x40) {   // indirect: the data's address follows
        uint8_t lo = read(((uint32_t)d.aBank << 16) | d.hdmaAddr++);
        uint8_t hi = read(((uint32_t)d.aBank << 16) | d.hdmaAddr++);
        d.count = (uint16_t)(lo | (hi << 8));
    }
    d.hdmaDoTransfer = true;
    if (d.lineCounter == 0) d.hdmaActive = false;
}

void SNESBus::hdmaInit()
{
    SnesStats::Scope stats(SnesStats::DMA);
    RealSpeed real(*this);
    // Every channel starts the frame not ended (and with nothing to
    // transfer until a table line says so), so one the game turns on partway
    // down the screen runs from there, with the table address and line
    // counter it has ($43x8-$43xA). Yoshi's Island turns its HDMA on at line
    // 12, with a line counter of 1 and the address at its table. With any
    // channel on now, all of them transfer on their first line, and the ones
    // on load their table. (As ares does.)
    bool any = hdmaen != 0;
    for (int c = 0; c < 8; c++) {
        DMAChannel& d = dma[c];
        d.hdmaActive = true;
        d.hdmaDoTransfer = any;
        if (!(hdmaen & (1 << c))) continue;
        d.hdmaAddr = d.aAddr;
        hdmaLoadLine(d);
    }
    if (any) clock += 18;
}

void SNESBus::hdmaRun()
{
    SnesStats::Scope stats(SnesStats::DMA);
    RealSpeed real(*this);
    bool any = false;
    for (int c = 0; c < 8; c++) {
        DMAChannel& d = dma[c];
        if (!(hdmaen & (1 << c)) || !d.hdmaActive) continue;
        any = true;
        clock += 8;
        if (d.hdmaDoTransfer) {
            int mode = d.ctrl & 7;
            bool indirect = (d.ctrl & 0x40) != 0, toA = (d.ctrl & 0x80) != 0;
            for (int i = 0; i < HDMA_LENGTH[mode]; i++) {
                uint32_t a = indirect ? (((uint32_t)d.indirectBank << 16) | d.count++)
                                      : (((uint32_t)d.aBank << 16) | d.hdmaAddr++);
                uint8_t b = (uint8_t)(d.bAddr + HDMA_PATTERN[mode][i]);
                if (toA) write(a, readB(b));
                else writeB(b, read(a));
            }
        }
        d.lineCounter--;
        d.hdmaDoTransfer = (d.lineCounter & 0x80) != 0;
        if (!(d.lineCounter & 0x7F)) hdmaLoadLine(d);
    }
    if (any) clock += 18;
}

void SNESBus::serialize(StateIO& s)
{
    s.bytes(wram, sizeof wram);
    s.pod(clock); s.pod(nmiPending); s.pod(irqLine); s.pod(mdr); s.pod(wramAddr);
    s.pod(nmitimen); s.pod(wrio); s.pod(wrmpya); s.pod(htimeL); s.pod(htimeH); s.pod(vtimeL); s.pod(vtimeH);
    s.pod(wrdiv); s.pod(rddiv); s.pod(rdmpy); s.pod(memsel); s.pod(hdmaen);
    s.pod(nmiFlag); s.pod(timeUp); s.pod(vblank); s.pod(autoReadBusy);
    s.bytes(joy, sizeof joy);
    s.bytes(dma, sizeof dma);
    s.pod(vcounter); s.pod(lineStartClock);
    if (s.loading()) chipIRQ = cart.chipIRQ();
}
