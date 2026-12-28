#ifndef SNES_SA1_HPP
#define SNES_SA1_HPP

/*
 * The SA-1 (Super Accelerator): a second 65C816 at 10.74 MHz on the
 * cartridge (Super Mario RPG, Kirby Super Star, Kirby's Dream Land 3,
 * PGA Tour 96, ...), with its own 2 KB of work RAM (I-RAM), the cartridge's
 * battery RAM (BW-RAM) shared with the console, a ROM bank switcher
 * (Super MMC), a multiplier/divider, a bit-stream reader, a timer, DMA and
 * "character conversion" DMA that turns bitmaps into SNES tiles.
 *
 * Its CPU is the console's (CPU65816T, instantiated on this bus). It runs
 * behind the console: run(clock) catches it up to the console's master
 * clock, and the console's bus does that before it touches anything the
 * SA-1 shares (its registers, I-RAM, BW-RAM, ROM) and at every frame-loop
 * event. A cycle of the SA-1 is 2 master clocks; BW-RAM takes 2 of its
 * cycles. When both chips want the same memory at once the console wins on
 * the hardware and the SA-1 waits; running behind, this doesn't see those
 * waits.
 *
 * Written from the SA-1's documentation (the "SA-1 Book" register list)
 * and ares's sfc/coprocessor/sa1, whose licence follows:
 *
 *   ares: Copyright (c) 2004-2024 ares team, Near et al.
 *   Permission to use, copy, modify, and/or distribute this software for any
 *   purpose with or without fee is hereby granted, provided that the above
 *   copyright notice and this permission notice appear in all copies.
 *   THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 *   WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 *   MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 *   ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 *   WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 *   ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 *   OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#include <cstdint>
#include <set>
#include <string>
#include <vector>
#include "StateIO.hpp"
#include "CPU65816.hpp"

class SNESSA1
{
public:
    typedef uint8_t (*RomRead)(void* ctx, uint32_t offset);
    // snes2cpp: a generated function for the SA-1's code (gen/SnesSA1Bank*.cpp):
    // runs the translation of key (PC << 3 | state) in bank PB, false when it has none
    typedef bool (*CodeFn)(SNESSA1&, uint32_t key);

    SNESSA1() : cpu(*this) {}

    // The cartridge's ROM (read through rom(), for snes2cpp's data marks)
    // and its battery RAM (BW-RAM)
    void connect(RomRead read, void* ctx, uint32_t romSize, std::vector<uint8_t>* bwram, bool pal);
    void reset();                              // power on / the console's reset
    void syncClock(uint64_t clock) { now = clock; }
    void run(uint64_t clock);                  // catch up to the console's clock
    bool irq() const;                          // its IRQ to the console

    // The console's side
    uint8_t cpuIORead(uint16_t a, uint8_t openBus);      // $2200-$23FF
    void cpuIOWrite(uint16_t a, uint8_t v);
    uint8_t cpuROM(uint32_t addr);             // $00-$3F/$80-$BF:$8000-$FFFF, $C0-$FF
    uint8_t cpuBWRAM(uint32_t addr);           // $00-$3F/$80-$BF:$6000-$7FFF, $40-$4F
    void cpuBWRAMWrite(uint32_t addr, uint8_t v);
    uint8_t cpuIRAM(uint16_t a) const { return iram[a & 0x7FF]; }   // $3000-$37FF
    void cpuIRAMWrite(uint16_t a, uint8_t v);
    // snes2cpp: whether ROM at this bank of the console's is where the
    // console starts with it (the Super MMC can switch it)
    bool startMap(uint8_t bank) const;
    // The ROM offset the console reads at addr (an address the cart maps
    // as ROM)
    uint32_t romOffset(uint32_t addr) const;
    // The console's NMI/IRQ vectors at $00:FFEA/FFEE when the SA-1 sets them
    // (SCNT): true with the byte
    bool cpuVector(uint32_t addr, uint8_t& v) const;

    void serialize(StateIO& s);

    // The SA-1's own bus, for its CPU
    uint8_t read(uint32_t addr);
    void write(uint32_t addr, uint8_t v);
    void idle() { step(); }
    bool nmiPending = false, irqLine = false;  // (its interrupts go through interruptTo)
    bool cpuFetch = false;

    // ---- snes2cpp: the SA-1's code translated (as the console's is: see
    // SnesEngine.hpp and SnesGen.hpp). run() runs a translation wherever
    // the SA-1 has one, in a bank the Super MMC hasn't moved, and its
    // interpreter elsewhere; translated code makes the same bus cycles, so
    // the two give the same results. Translated code leaves at the first
    // instruction boundary with now >= stopClock: the clock run() was asked
    // to reach, or 0 when an interrupt may be waiting (the timer fired, an
    // interrupt register or a DMA was written, or I was cleared with an IRQ
    // waiting), so run() checks interrupts at the same boundaries as with
    // the interpreter.
    void setNative(const CodeFn* banks) { native = banks; }   // null: interpret it all
    CPU65816Regs& codeRegs() { return cpu.regsMutable(); }
    uint64_t stopClock = 0;
    bool due() const { return now >= stopClock; }
    void fetchCycles(int n, uint8_t last) { while (n--) step(); mdr = last; }   // (ROM fetches and internal cycles)
    void idleCycles(int n) { while (n--) step(); }
    void setWait() { cpu.setWaiting(); }
    void setStop() { cpu.setStopped(); }
    // pollInterrupts' IRQ sources: one would be taken with I clear
    bool irqWaiting() const
    {
        return (io.timerIrqEn && !io.timerIrqCl) || (io.dmaIrqEn && !io.dmaIrqCl) || (io.sa1Irq && !io.sa1IrqCl);
    }
    // ROM code the SA-1 ran interpreted, (24-bit address << 3) | state: the
    // code record's "A" lines, which the converter translates for the SA-1
    std::set<uint32_t> codeRecord;
    bool codeRecordChanged = false;
    bool romCode(uint32_t addr) const;
    uint64_t interpretedSteps = 0, nativeSteps = 0, nativeEntries = 0;
    // A standalone build has no interpreter for the SA-1's ROM code either:
    // the first ROM code with no translation is logged and the SA-1 stops
    // there (stopReason); the console finishes its frame and the game stops.
    // (Its code in I-RAM and BW-RAM still runs on the interpreter.)
    bool noInterpreter = false;
    std::string stopReason;

private:
    const CodeFn* native = nullptr;
    CPU65816T<SNESSA1> cpu;
    RomRead romRead = nullptr;
    void* romCtx = nullptr;
    uint32_t romSize = 0;
    std::vector<uint8_t>* bw = nullptr;
    uint8_t iram[0x800] = {};
    uint64_t now = 0;
    uint8_t mdr = 0;                           // its open bus
    uint16_t scanlines = 262;

    struct IO {
        // $2200 CCNT (from the console)
        bool sa1Irq, sa1Rdyb, sa1Resb, sa1Nmi; uint8_t smeg;
        // $2201 SIE, $2202 SIC
        bool cpuIrqEn, chdmaIrqEn, cpuIrqCl, chdmaIrqCl;
        uint16_t crv, cnv, civ;                // $2203-$2208: the SA-1's vectors
        // $2209 SCNT (from the SA-1)
        bool cpuIrq, cpuIvsw, cpuNvsw; uint8_t cmeg;
        // $220A CIE, $220B CIC
        bool sa1IrqEn, timerIrqEn, dmaIrqEn, sa1NmiEn;
        bool sa1IrqCl, timerIrqCl, dmaIrqCl, sa1NmiCl;
        uint16_t snv, siv;                     // $220C-$220F: the console's NMI/IRQ vectors
        bool hvselb, ven, hen;                 // $2210 TMC
        uint16_t hcnt, vcnt;                   // $2212-$2215
        bool bmode[4]; uint8_t bank[4];        // $2220-$2223 Super MMC
        uint8_t sbm;                           // $2224 BMAPS
        bool sw46; uint8_t cbm;                // $2225 BMAP
        bool swen, cwen;                       // $2226, $2227
        uint8_t bwp, siwp, ciwp;               // $2228-$222A
        bool dmaen, dprio, cden, cdsel, dd; uint8_t sd;   // $2230 DCNT
        bool chdend; uint8_t dmasize, dmacb;   // $2231 CDMA
        uint32_t dsa, dda;                     // $2232-$2237
        uint16_t dtc;                          // $2238
        bool bbf;                              // $223F
        uint8_t brf[16];                       // $2240-$224F
        bool acm, md;                          // $2250 MCNT
        uint16_t ma, mb;                       // $2251-$2254
        bool hl; uint8_t vb;                   // $2258 VBD
        uint32_t va; uint8_t vbit;             // $2259-$225B
        bool cpuIrqFl, chdmaIrqFl;             // $2300 SFR
        bool sa1IrqFl, timerIrqFl, dmaIrqFl, sa1NmiFl;   // $2301 CFR
        uint16_t hcr, vcr;                     // $2302-$2305
        uint64_t mr;                           // $2306-$230A
        bool overflow;                         // $230B
    } io{};

    uint16_t hcounter = 0, vcounter = 0;       // the timer: clocks, lines
    bool interruptPending = false;
    uint16_t vector = 0;
    bool ccDMA = false;                        // character conversion type 1 on the console's BW-RAM reads
    uint8_t ccLine = 0;                        // type 2: the line it's at

    void step();                               // one SA-1 cycle (2 master clocks)
    void timerIRQ();
    void pollInterrupts();

    uint8_t rom(uint32_t offset) const { return romRead(romCtx, mirror(offset, romSize)); }
    static uint32_t mirror(uint32_t addr, uint32_t size);
    uint8_t romAt(uint32_t addr);              // either side: the vectors, then the Super MMC
    uint8_t bwRead(uint32_t off) const;
    void bwWrite(uint32_t off, uint8_t v);
    uint8_t bitmapRead(uint32_t off) const;
    void bitmapWrite(uint32_t off, uint8_t v);
    bool bwProtected(uint32_t off) const { return !io.swen && !io.cwen && (off & 0x3FFFF) < (0x100u << io.bwp); }
    uint8_t vbrRead(uint32_t addr);            // the bit-stream reader's reads

    uint8_t sa1IORead(uint16_t a);
    void sa1IOWrite(uint16_t a, uint8_t v);
    void sharedIOWrite(uint16_t a, uint8_t v);
    void dmaNormal();
    void dmaCC1();
    uint8_t dmaCC1Read(uint32_t off);
    void dmaCC2();
};

#endif
