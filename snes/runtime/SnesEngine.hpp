#ifndef SNES2CPP_ENGINE_HPP
#define SNES2CPP_ENGINE_HPP

/*
 * The SNES that translated games run on: WarpSNES's cartridge, bus (DMA,
 * HDMA, the CPU's I/O), PPU, SPC700 + DSP and controllers, with the 65C816
 * code coming from the converter (gen/SnesBank*.cpp) instead of the
 * interpreter wherever there is a translation.
 *
 * runFrame() is WarpSNES::update(): the same frame loop (lines of 1364
 * master clocks; the H/V IRQ, DRAM refresh, drawing the line and HDMA at
 * the same points), written as a list of events so translated code can run
 * through it. Translated code makes the same bus accesses at the same clocks
 * as the interpreter, so a game plays exactly as it does in WarpSNES, frame
 * for frame (snes2cpp's own check: --interpret runs everything on the
 * interpreter, and the two have to give the same pictures).
 *
 * The CPU's registers stay in CPU65816 (the interpreter's), shared with the
 * translated code. At each instruction boundary the code checks
 * bus.stopClock (CHK in SnesGen.hpp); there the engine runs the events that
 * are due, and the code leaves when an interrupt is waiting or the frame is
 * done. runFrame() then goes on from r.PC: an interrupt is taken by the
 * interpreter's own entry code, and code with no translation (not found by
 * the converter, in RAM, or the middle of a block after an interrupt) is
 * interpreted until a translation's entry is reached. Interpreted ROM code
 * is remembered (codeRecord) and written to the code record, so the next
 * build translates it.
 */

#include <cstdint>
#include <set>
#include <string>
#include <vector>
#include "Cartridge.hpp"
#include "PPU.hpp"
#include "APU.hpp"
#include "Pad.hpp"
#include "Bus.hpp"
#include "CPU65816.hpp"

class SnesEngine
{
public:
    enum { SCREEN_W = 256, SCREEN_H = 240 };
    // A generated function: runs the translation of key (PC << 3 | state)
    // in bank PB, and returns false when it has none
    typedef bool (*BankFn)(SnesEngine&, uint32_t key);

    SnesEngine();

    bool load(const uint8_t* data, size_t size);
    void setNative(const BankFn* banks) { native = banks; }   // null: interpret everything
    void reset();
    void runFrame();

    const uint16_t* frameBuffer() const { return frame.data(); }   // SCREEN_W x SCREEN_H, RGB565
    void setAudioFormat(int rate, bool s16Stereo) { apu.setOutput(rate, s16Stereo); }
    void audioCallback(uint8_t* stream, int length) { apu.mix(stream, length); }
    SNESPad& pad(int n) { return n ? pad2 : pad1; }
    SNESCartridge& cartridge() { return cart; }
    uint64_t frameCount() const { return frames; }

    // Save states, between frames. The same format as WarpSNES's (a state
    // saved by one loads in the other, for the same ROM).
    bool saveState(std::vector<uint8_t>& out);
    bool loadState(const std::vector<uint8_t>& in);

    // ROM code that ran interpreted: (24-bit address << 3) | state
    std::set<uint32_t> codeRecord;
    bool codeRecordChanged = false;
    bool romCode(uint32_t addr) const;
    // Counters (nativeSteps only with SNES2CPP_STATS)
    uint64_t interpretedSteps = 0, ramSteps = 0, nativeSteps = 0, nativeEntries = 0;

    // ---- used by the generated code
    CPU65816::Regs& regs() { return cpu.r; }
    SNESBus bus;
    bool service();               // CHK's slow path: run due events; true: leave the translation
    void setWait() { cpu.wai = true; }
    void setStop() { cpu.stp = true; }

private:
    SNESCartridge cart;
    SNESPPU ppu;
    SNESAPU apu;
    SNESPad pad1, pad2;
    CPU65816 cpu;
    const BankFn* native = nullptr;

    std::vector<uint16_t> frame;
    uint64_t frames = 0;

    // The frame loop as events (WarpSNES::update)
    enum { EV_HDMA_INIT, EV_IRQ, EV_REFRESH, EV_LINE, EV_LINE_END };
    struct Event { uint64_t t; int kind; };
    Event ev[5];
    int evCount = 0, evIndex = 0;
    uint64_t nextEvent = 0, lineStart = 0;
    int line = 0, lines = 262, visible = 224, top = 8;
    bool frameDone = false;
    void beginFrame();
    void startLine();
    void runEvents();
    void updateStop();
    bool interruptWaiting() const
    {
        return bus.nmiPending || (bus.irqLine && !(cpu.r.P & CPU65816::FI));
    }
    void interpretStep();
};

#endif
