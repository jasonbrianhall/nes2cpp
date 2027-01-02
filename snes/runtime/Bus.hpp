#ifndef SNES_BUS_HPP
#define SNES_BUS_HPP

/*
 * The 24-bit address bus seen by the 65C816: work RAM, the PPU and APU
 * ports, the CPU's own I/O ($4200-$421F: interrupts, multiply/divide,
 * joypad auto-read), DMA ($43xx) and the cartridge.
 *
 * Every access adds its memory speed (6, 8 or 12 master clocks) to clock,
 * which is what the frame loop runs the CPU against. The CPU calls only
 * read(), write() and idle(): a recompiled game (the snes2cpp idea) would
 * call the same three, so nothing here depends on the CPU being an
 * interpreter.
 */

#include <cstdint>
#include "SnesStats.hpp"
#include "Cartridge.hpp"
#include "PPU.hpp"
#include "APU.hpp"
#include "Pad.hpp"
#include "StateIO.hpp"

class SNESBus
{
public:
    SNESBus(SNESCartridge& c, SNESPPU& p, SNESAPU& a, SNESPad& p1, SNESPad& p2)
        : cart(c), ppu(p), apu(a), pad1(p1), pad2(p2) {}

    void reset();

    uint8_t read(uint32_t addr);
    void write(uint32_t addr, uint8_t value);
    void idle() { clock += cpuFast; }    // an internal CPU cycle
    void idleClocks(int n) { clock += n; }   // the CPU held (DRAM refresh)

    uint64_t clock = 0;                  // master clocks since power on

    // CPU turbo (an overclock; the front end's Game > CPU Turbo): 1 off, 2
    // or 3. The CPU's own bus cycles take that many times fewer master
    // clocks (6, 8, 12 become 3, 4, 6 or 2, 3, 4), so it runs that many
    // more instructions in a frame, while the picture, the sound, DMA and
    // the frame's timing stay the console's. A game that slows down when
    // the screen gets busy (its code not done by the next frame) then keeps
    // up. Games timed to the cycle can go wrong, so it's off unless asked
    // for. A setting, so not in save states.
    void setCpuTurbo(int n);
    int cpuTurbo() const { return turbo; }
    // (what one CPU cycle costs now: 6-, 8- and 12-clock cycles; translated
    // code's FETCH and IOS add these too)
    uint8_t cpuFast = 6, cpuSlow = 8, cpuXSlow = 12;

    // Set by the frame loop; the CPU takes them between instructions
    bool nmiPending = false;
    bool irqLine = false;
    // The cartridge chip's IRQ (the Super FX's or the SA-1's), and running the chip up
    // to now: before anything of the cartridge's is read or written, and
    // at each frame-loop event
    bool chipIRQ = false;
    void syncChip() { if (chipMode) runChip(); }
    // (what syncChip does: 0 nothing, 1 run the chip, 2 run it with its time
    // measured (SnesStats on); set at reset and each line)
    uint8_t chipMode = 0;
    void runChip();
    void setChipMode() { chipMode = !cart.chipRuns() ? 0 : SnesStats::on ? 2 : 1; }

    // snes2cpp: translated code checks clock >= stopClock at every
    // instruction boundary. The engine sets it to the next frame-loop event;
    // anything that raises an interrupt sets it to 0, so the code stops at
    // the next boundary (see SnesEngine.hpp).
    uint64_t stopClock = 0;
    // An opcode or operand byte fetched from ROM by translated code: the
    // same clock and open-bus value as read() of that byte. Translated code
    // only runs from ROM, whose speed is 8 clocks, or 6 for FastROM in
    // banks $80-$FF with MEMSEL bit 0 set.
    int fastRomSpeed() const { return (memsel & 1) ? cpuFast : cpuSlow; }
    void setOpenBus(uint8_t v) { mdr = v; }
    // The interpreter fetching an opcode or operand (not data: see
    // SNESCartridge::noteData)
    bool cpuFetch = false;

    // Frame loop events. beginLine first on every line (the bus then knows
    // the H and V counters); hdmaInit at the top of the frame (line 0) and
    // hdmaRun each line from 0 through the last visible one, at H = 276;
    // the H/V timer IRQ when irqTime says.
    void beginLine(int line, uint64_t start) { vcounter = line; lineStartClock = start; setChipMode(); }
    void startVBlank();
    // The clock vblank starts at, set on the line before. The frame loop
    // starts vblank between instructions, but on the console an instruction
    // under way then that reads $4210 already sees the flag (and clears it),
    // and the NMI still comes after it. Games that wait on $4210 with NMI on
    // (Street Fighter Alpha 2) rely on that.
    void vblankDueAt(uint64_t c) { vblankClock = c; }
    void endVBlank();
    void endAutoRead() { autoReadBusy = false; }
    void hdmaInit();
    void hdmaRun();
    // Master clocks into this line at which the H/V timer fires, or -1
    int irqTime(int line) const;
    void raiseTimerIRQ() { timeUp = true; irqLine = true; stopClock = 0; }
    bool inVBlank() const { return vblank; }
    int hcounter() const
    {
        uint64_t d = (clock - lineStartClock) >> 2;
        return d > 339 ? 339 : (int)d;
    }

    void serialize(StateIO& s);

    uint8_t wram[0x20000];

    // snes2cpp: code in work RAM that has a translation (RamCode.cpp).
    // ramWatch marks its bytes; writing one moves ramGen on (translations
    // are checked against RAM again), and stops translated RAM code that is
    // running (ramRunning) at the next instruction boundary (ramLeave).
    const uint8_t* ramWatch = nullptr;
    uint32_t ramGen = 1;
    bool ramRunning = false, ramLeave = false;
    void ramChanged()
    {
        if (++ramGen == 0) ramGen = 1;
        if (ramRunning) { ramLeave = true; stopClock = 0; }
    }
    void wramWrite(uint32_t i, uint8_t v)
    {
        wram[i] = v;
        if (ramWatch && ramWatch[i]) ramChanged();
    }

    // The Super Multitap in port 2 (off: pad 2 alone, as a plain port).
    // Its ports are controllers 2 to 5: pad 2, then multitapPad(0) and (1)
    // for players 3 and 4; the fifth is left empty. WRIO bit 7 ($4201, the
    // port's I/O line) picks which pair its two data lines carry: 1 pads 2
    // and 3, 0 pads 4 and 5. With the latch held, data line 2 reads 1:
    // that's how games see it's there. (A setting, so not in save states.)
    void setMultitap(bool on) { multitap = on; }
    bool multitapOn() const { return multitap; }
    SNESPad& multitapPad(int n) { return n ? pad4 : pad3; }

private:
    SNESCartridge& cart;
    SNESPPU& ppu;
    SNESAPU& apu;
    SNESPad& pad1;
    SNESPad& pad2;
    SNESPad pad3, pad4;                  // the Multitap's
    bool multitap = false;
    uint8_t port2Bits();                 // $4017 bits 0-1
    void autoReadPads();

    uint8_t mdr = 0;                     // open bus: the last value on the data bus
    uint32_t wramAddr = 0;               // $2181-$2183

    // $4200-$421F
    uint8_t nmitimen = 0, wrio = 0xFF, wrmpya = 0xFF, htimeL = 0xFF, htimeH = 1, vtimeL = 0xFF, vtimeH = 1;
    uint16_t wrdiv = 0xFFFF;
    uint16_t rddiv = 0, rdmpy = 0;
    uint8_t memsel = 0, hdmaen = 0;
    bool nmiFlag = false, timeUp = false, vblank = false, autoReadBusy = false;
    // (always these between frames, so not in save states)
    uint64_t vblankClock = ~(uint64_t)0;
    bool nmiReadEarly = false;           // $4210 read the flag before vblank's event
    uint16_t joy[4] = {};

    struct DMAChannel {
        uint8_t ctrl = 0xFF, bAddr = 0xFF;
        uint16_t aAddr = 0xFFFF;
        uint8_t aBank = 0xFF;
        uint16_t count = 0xFFFF;         // also the HDMA indirect address
        uint8_t indirectBank = 0xFF;
        uint16_t hdmaAddr = 0xFFFF;      // A2A
        uint8_t lineCounter = 0xFF;
        uint8_t unused = 0xFF;
        bool hdmaActive = false;         // set up at the top of the frame, not yet ended
        bool hdmaDoTransfer = false;
    } dma[8];
    int vcounter = 0;
    uint64_t lineStartClock = 0;
    void hdmaLoadLine(DMAChannel& d);

    int speed(uint32_t addr) const;
    int turbo = 1;
    // DMA and HDMA keep the console's speed with the CPU turbo on: their
    // bus accesses (read() and write()) cost what they always do meanwhile
    struct RealSpeed
    {
        SNESBus& b;
        uint8_t f, s, x;
        explicit RealSpeed(SNESBus& bus) : b(bus), f(bus.cpuFast), s(bus.cpuSlow), x(bus.cpuXSlow)
        { b.cpuFast = 6; b.cpuSlow = 8; b.cpuXSlow = 12; }
        ~RealSpeed() { b.cpuFast = f; b.cpuSlow = s; b.cpuXSlow = x; }
    };
    uint8_t readIO(uint16_t a);
    void writeIO(uint16_t a, uint8_t v);
    uint8_t readB(uint8_t reg);          // B bus: $21xx
    void writeB(uint8_t reg, uint8_t v);
    void runDMA(uint8_t channels);
};

#endif
