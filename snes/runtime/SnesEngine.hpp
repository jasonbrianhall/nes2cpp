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
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>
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

    // Translations of code in work RAM (RamCode.cpp; gen/SnesGame.cpp's
    // kSnesRam): every instruction of each footprint, by key
    // ((PB << 19) | (PC << 3) | state), with the entry it belongs to
    struct RamRun { uint32_t start, length; };          // indexes into work RAM
    struct RamEntry { uint32_t entry; uint8_t state; uint64_t hash; uint32_t firstRun, runCount; BankFn fn; };
    struct RamInsn { uint32_t key, entry; };
    struct RamNative { const RamEntry* entries; int entryCount; const RamRun* runs; const RamInsn* insns; int insnCount; };

    SnesEngine();

    bool load(const uint8_t* data, size_t size);
    // null: interpret everything (the SA-1's code too)
    void setNative(const BankFn* banks) { native = banks; cart.sa1Chip().setNative(banks ? sa1Native : nullptr); }
    // The SA-1's translated code (gen/SnesGame.cpp's kSnesSa1Banks)
    void setSa1Native(const SNESSA1::CodeFn* banks) { sa1Native = banks; setNative(native); }
    void setRamNative(const RamNative* ram);
    void reset();
    void runFrame();

    // A standalone build (SNES2CPP_STANDALONE) has no interpreter for the
    // game's code: reaching code with no translation logs it to the code
    // record (so the next build has it) and stops the game (stopped(), and
    // stopReason says where), in the middle of its frame.
    void setNoInterpreter(bool on) { noInterpreter = on; cart.sa1Chip().noInterpreter = on; }
    bool stopped() const { return !stopReason.empty(); }
    std::string stopReason;

    const uint16_t* frameBuffer() const { return frame.data(); }   // SCREEN_W x SCREEN_H, RGB565
    // Frame skipping: the frames run while it's on aren't drawn (the
    // picture stays the last one drawn); the game runs the same
    void setSkipDraw(bool on) { ppu.setSkipDraw(on); }
    bool skippingDraw() const { return ppu.skippingDraw(); }
    // CPU turbo, an overclock: 1 off, 2 or 3 times the CPU's speed, the
    // rest of the console as it is (see SNESBus::setCpuTurbo)
    void setCpuTurbo(int n) { bus.setCpuTurbo(n); }
    int cpuTurbo() const { return bus.cpuTurbo(); }
    void setAudioFormat(int rate, bool s16Stereo) { apu.setOutput(rate, s16Stereo); }
    void audioCallback(uint8_t* stream, int length) { apu.mix(stream, length); }
    void takeAudio(std::vector<int16_t>& out) { apu.drain(out); }   // 16-bit stereo, at the rate set
    bool pal() const { return cart.pal(); }
    // Pads 0 and 1, and 2 and 3: players 3 and 4, through the Super
    // Multitap in port 2 while it's on (see SNESBus)
    SNESPad& pad(int n) { return n == 0 ? pad1 : n == 1 ? pad2 : bus.multitapPad(n - 2); }
    void setMultitap(bool on) { bus.setMultitap(on); }
    bool multitapOn() const { return bus.multitapOn(); }
    SNESCartridge& cartridge() { return cart; }
    const SNESCartridge& cartridge() const { return cart; }
    uint64_t frameCount() const { return frames; }

    // Save states, between frames. The same format as WarpSNES's (a state
    // saved by one loads in the other, for the same ROM).
    bool saveState(std::vector<uint8_t>& out);
    bool loadState(const std::vector<uint8_t>& in);

    // ROM code that ran interpreted: (24-bit address << 3) | state
    std::set<uint32_t> codeRecord;
    // Code in RAM that ran interpreted: its "R" line of the code record, by
    // entry point and hash (see RamCode.cpp)
    std::map<std::pair<uint32_t, uint64_t>, std::string> ramRecord;
    bool codeRecordChanged = false;
    // Background tiles the screen showed (make trace: trackTiles), for make
    // tbl: by character number and bits per pixel (chr | bpp << 10), each
    // picture it was seen with (up to 4), 64 pixels as hex digits (two a
    // pixel at 8 bpp). The code record keeps them as "T" lines.
    bool trackTiles = false;
    std::map<uint32_t, std::vector<std::string>> tileRecord;
    bool romCode(uint32_t addr) const;
    static bool isRamAddress(uint32_t addr);
    // RAM code's footprint and hash (as snes/converter/ramcode65816.py)
    bool ramWalk(uint32_t entry, int state, std::vector<uint32_t>& keys,
                 std::vector<std::pair<uint32_t, uint32_t>>& runs) const;
    uint64_t ramHash(uint32_t entry, int state, const std::pair<uint32_t, uint32_t>* runs, size_t count) const;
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
    const SNESSA1::CodeFn* sa1Native = nullptr;
    const RamNative* ramNative = nullptr;
    std::vector<uint8_t> ramWatchBytes;
    std::vector<uint32_t> ramChecked;            // per RAM entry: the bus.ramGen it was found right at
    std::unordered_set<uint32_t> ramCovered;     // RAM code logged this frame (keys as RamInsn's)
    struct LoggedRam
    {
        uint32_t entry; int state; uint64_t hash;
        std::vector<std::pair<uint32_t, uint32_t>> runs;
        std::vector<uint32_t> keys;
    };
    std::vector<LoggedRam> ramLogged;            // what this session logged, and the keys it covers
    std::unordered_map<uint32_t, std::vector<uint32_t>> ramLoggedByKey;
    std::unordered_map<uint32_t, int> ramVersions;
    bool runRam();
    void logRamEntry(uint32_t addr, int state, int depth = 0);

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
    void frameLoop();                     // runFrame(): the frame itself
    void noteTiles();
    std::unordered_set<uint64_t> tilesSeen;
    void logCode();                               // code with no translation, for the code record
    bool noInterpreter = false;
};

#endif
