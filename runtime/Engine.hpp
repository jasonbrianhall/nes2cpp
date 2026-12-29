#ifndef NES2CPP_ENGINE_HPP
#define NES2CPP_ENGINE_HPP

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "APU.hpp"
#include "MemoryAccess.hpp"
#include "PPU.hpp"
#include "GameDataPointers.hpp"   // generated

class CodeLog;
class Mapper;

// Runs translated game code (Game.cpp) against an emulated NES memory map.
//
// Execution model: code(0) runs the RESET handler. The translator puts
// TICK(cycles) on loops and returns, and when a frame's worth of cycles has
// passed the engine renders the frame, calls onFrame, sets VBlank and runs the
// NMI handler (code(1)) right there, just like a real interrupt would.
class Engine
{
public:
    struct Quit {};   // throw from onFrame to stop the game
    struct Reset {};  // throw from onFrame to press the console's Reset button

    explicit Engine(const std::vector<uint8_t>& rom);
    ~Engine();
    // Can the runtime play this mapper? (0-5, 7, 9, 118, 119 here, the rest
    // in Mappers.cpp)
    static bool mapperSupported(int mapper);

    void run();                                   // does not return until Quit
    void setButtons(int pad, uint8_t buttons);    // bit order: A B Select Start Up Down Left Right
    // Four Score (the NES 4-player adapter) in both ports: pads 2 and 3
    // (setButtons) are players 3 and 4. After a strobe $4016 gives 24 bits
    // (pad 0, pad 2, the adapter's signature) and $4017 the same for pads 1
    // and 3. With the Zapper on, it keeps port 2.
    void setFourScore(bool on) { fourScoreOn = on; }
    bool fourScore() const { return fourScoreOn; }
    // The ROM's NES 2.0 header says it's played with the Four Score
    bool romWantsFourScore() const { return romExpansionDevice == 0x03; }
    // Zapper (light gun) in port 2: aim at picture pixel (x, y), or -1 when
    // off the picture; trigger pulled or not
    void setZapper(bool enabled, int x = -1, int y = -1, bool trigger = false)
    {
        zapperOn = enabled; zapperX = x; zapperY = y; zapperTrigger = trigger;
    }
    const uint32_t* frameBuffer() const { return frame; }
    // DOS: have the PPU draw RGB565 straight away (frameBuffer() is then not updated)
    void useRgb565(bool on) { rgb565 = on; }
    const uint16_t* frameBuffer565() const { return frame565; }
    std::vector<int16_t>& audio() { return audioSamples; }
    std::function<void()> onFrame;
    uint64_t frameCount() const { return frames; }

    // ---- Save states (games made by converter/banked.py)
    // The game is native code, so its "program counter" is only known at
    // instruction boundaries: requestSaveState() asks the generated code to
    // stop at the next one (in the main program, not inside NMI), which is
    // usually within the same frame. Poll takeSavedState() from onFrame.
    bool saveStatesSupported() const { return resumable; }
    // What save states identify the game by: the first 32 bits of the ROM's
    // SHA-256 (kRomSha256), the same in normal and standalone builds, so a
    // state loads in either kind of build and in the next one (a standalone
    // cartridge leaves out the translated code, which changes from build to
    // build). States that carry the CRC-32 of PRG + CHR (made before games
    // had an id, or by tools that don't set one) load too where the
    // cartridge holds the whole ROM.
    void setGameId(uint32_t id) { romChecksum = id; }
    void requestSaveState() { if (resumable) suspend = jumpCheck = true; }
    bool saveStatePending() const { return suspend; }
    bool takeSavedState(std::vector<uint8_t>& out);
    // Call from onFrame. On success it does not return: the game code is
    // left (like Reset) and continues from the state. On failure it returns
    // false with the reason.
    bool loadState(const std::vector<uint8_t>& data, std::string& error);

    // ---- Everything below is used by the generated code ----
    bool c = false, z = false, n = false, v = false, d = false, i = true, b = false;
    uint8_t registerA = 0, registerX = 0, registerY = 0, registerS = 0xfd;
    MemoryAccess a, x, y, s;
    GameDataPointers dataPointers;

    void setZN(uint8_t value) { z = (value == 0); n = (value & 0x80) != 0; }
    void compare(uint8_t lhs, uint8_t rhs);
    void bit(uint8_t value);
    MemoryAccess getMemory(uint16_t address);
    uint16_t getMemoryWord(uint8_t address);
    uint8_t readData(uint16_t address);
    void writeData(uint16_t address, uint8_t value);
    void writeData(uint16_t address, const uint8_t* data, std::size_t length);
    void pha();
    void pla();
    void php();
    void plp();
    void pushReturnIndex(int index);
    int popReturnIndex();
    void tick(int cycles);
    // One pass of an idle loop (jmp *, or polling RAM that only an interrupt
    // changes): every pass is the same until tick() reaches its next event, so
    // run all the passes up to it at once. Same cycles as ticking pass by pass.
    void idle(int loopCycles, bool selfLoop = false);   // selfLoop: jmp * (or a branch to itself)
    int nextEventCycle() const;   // first cycle at which tick() does more than count

    void code(int mode);          // generated: Game.cpp
    void loadConstantData();      // generated: GameData.cpp

    // ---- Used by code generated for banked ROMs (converter/banked.py) ----
    // A "chunk" is one PRG slice the size of the mapper's switchable window
    // (16 KB for UxROM, 32 KB for NROM/CNROM/AxROM). Generated code has one
    // function per chunk; chunkFor() says which chunk an address runs from now.
    int chunkFor(uint16_t address) const;
    int runChunk(int chunk, int pc);              // generated: Game.cpp
    template <int N> int chunk(int pc);           // generated: GameChunk<N>.cpp
    int unknownCode(int chunk, int pc);           // no translation: interprets it
    bool interruptUsesStack = false;              // NMI pushes PC/P like a real 6502

    // ---- Interpreter (Interpreter.cpp) for code without a translation:
    // ROM code the converter didn't find, and code copied into RAM
    static constexpr int RTI_RESULT = -1, BRK_RESULT = -2;
    // Addresses each chunk's native code can be entered at (sorted), set by
    // the generated code(); nullptr: interpret everything (the recorder)
    struct NativeEntries { int chunks; const uint16_t* const* table; const int* count; };
    const NativeEntries* native = nullptr;
    bool hasNative(int chunk, int pc) const;
    // Runs 6502 code from pc until it reaches native code (returns that
    // address) or RTI (returns RTI_RESULT)
    int interpret(int pc);
    void trackData(int mnemonic, int mode, uint16_t pc, uint8_t lo, uint16_t abs, uint16_t ea);   // recorder
    // Where interpreted ROM code is logged, so the next build translates it
    CodeLog* codeLog = nullptr;

    // ---- Code the game copies into RAM (RamCode.cpp)
    // RAM ($0000-$1FFF, $6000-$7FFF) holds no fixed code, so it's known by
    // what's there: entering RAM at pc, the code reachable from pc (branches,
    // jumps, calls into RAM, not through RTS or JMP (ind)) is its "footprint",
    // and a hash of pc, the footprint's runs and their bytes says which code it
    // is. The interpreter logs each (pc, hash) it runs with the bytes ("R"
    // lines in the code record); the converter translates those bytes into
    // GameRam<N>.cpp, and the generated tables list every entry with its
    // footprint and hash. Entering RAM runs the translation whose hash matches
    // what is in RAM now (several copies at one address can each have their own).
    struct RamRun { uint16_t start, length; };
    struct RamEntry { uint16_t pc; uint16_t group; uint32_t firstRun; uint32_t runCount; uint64_t hash; };
    struct RamNative { const RamEntry* entries; int count; const RamRun* runs; };
    const RamNative* ramNative = nullptr;        // set by the generated code(); entries sorted by pc
    int runRam(int group, int pc);               // generated: Game.cpp
    template <int N> int ramGroup(int pc);       // generated: GameRam<N>.cpp
    // The group translated for the code in RAM at pc now, or -1
    int findRam(int pc);
    // Bumped by every write that lands on the bytes of translated RAM code (and
    // whatever else may change them: a WRAM bank switch, a loaded state). A
    // translation checks it after its own stores: code that rewrote itself goes
    // back through findRam.
    uint32_t ramCodeGen = 1;
    void ramCodeChanged() { if (++ramCodeGen == 0) ramCodeGen = 1; }
    // The footprint of the code at pc (false: nothing runnable there)
    bool ramFootprint(uint16_t pc, std::vector<RamRun>& runs);
    uint64_t ramHash(uint16_t pc, const RamRun* runs, size_t count);
    // Logs the code in RAM at pc (an "R" line) so the next build translates it;
    // false when there's no code record or nothing runnable at pc
    bool logRamEntry(uint16_t pc);
    // Standalone builds (NES2CPP_STANDALONE: no interpreter): interpret()
    // sets this and throws Quit when the game reaches code with no
    // translation; the front end shows it as a warning and exits
    std::string stopReason;

    // Save states: generated code checks `suspend` at every jump and calls
    // checkpoint(pc) with the address it is about to run. code(2) resumes at
    // resumePc after a state was loaded.
    bool resumable = false;                       // set by code() when it supports code(2)
    bool suspend = false;
    // Generated jumps call checkpoint() while this is set: a save state was
    // asked for, or an NMI handler is running (it may leave for good, as
    // games that start another program from NMI do)
    bool jumpCheck = false;
    void updateJumpCheck() { jumpCheck = suspend || nmiDepth > 0 || nmiPending; }
    int resumePc = 0;
    void checkpoint(int pc);

    // Precise NMI: instead of calling the handler from the frame's end (a C++
    // call inside whatever code was running), VBlank only marks the NMI as
    // pending and the next checkpoint() takes it like the 6502 does: push the
    // real return address and P, then continue at the NMI vector as ordinary
    // code. Needed by games whose handler looks at the interrupted address or
    // switches to another task's stack (Tecmo Bowl's preemptive scheduler).
    // Turned on when the NMI handler uses TSX (see detectPreciseNmi), or with
    // NES2CPP_PRECISE_NMI=1 / 0.
    bool preciseNmi = false;
    bool nmiPending = false;
    void detectPreciseNmi();
    // RTI: pulls P and the return address. Inside an interrupt entered by a
    // C++ call it ends that call (RTI_RESULT); otherwise it goes to the
    // address it pulled, as on the 6502 (a task switcher resuming a task).
    int rti()
    {
        setP(pull());
        uint16_t ret = pull16();
        return (nmiDepth > 0 || inIrq) ? RTI_RESULT : ret;
    }

    // An NMI handler that pulls its own interrupt frame off the stack and
    // returns to the main program's caller (Final Fantasy's wait for
    // VBlank) has become the main program: the interrupted C++ code is left
    // and the game continues at pc as with code(2). Generated code(1)
    // checks this whenever it reaches a new address.
    // Only a return (RTS/RTI, which pull their address with pull16) counts:
    // S alone above the frame isn't enough, as handlers that point S into
    // page 1 and PLA a buffer from it (Yoshi's Cookie) pass the frame too.
    // An NMI handler that ends in a jump to itself (Rad Racer: TXS, the
    // frame's work, then jmp $0700) never returns; on the console the next
    // NMI interrupts that loop. Each NMI here is a C++ call, so they'd nest
    // until the depth limit and stop: the loop becomes the main program instead.
    bool interruptLeft() const { return inNmi && (returnedPastFrame || nmiParked); }
    bool nmiParked = false;                       // idle(n, true) reached inside the NMI handler
    bool returnedPastFrame = false;               // an RTS/RTI in the NMI handler went above its frame
    [[noreturn]] void continueAsMain(int pc);

    void push(uint8_t value) { ram[0x100 | registerS] = value; registerS--; }
    uint8_t pull() { registerS++; return ram[0x100 | registerS]; }
    void push16(uint16_t value) { push(value >> 8); push(value & 0xff); }
    // RTS and RTI (nothing else) pull their return address with this
    uint16_t pull16()
    {
        uint8_t lo = pull();
        uint16_t value = lo | (pull() << 8);
        if (inNmi && (int8_t)(registerS - nmiStackBase) > 0) returnedPastFrame = true;
        return value;
    }
    uint16_t readWord(uint16_t address) { return readData(address) | (readData((uint16_t)(address + 1)) << 8); }
    uint16_t readWordBug(uint16_t address)        // JMP ($xxFF) page-wrap bug
    {
        return readData(address) | (readData((address & 0xff00) | ((address + 1) & 0xff)) << 8);
    }
    void setP(uint8_t p) { c = p & 0x01; z = p & 0x02; i = p & 0x04; d = p & 0x08; v = p & 0x40; n = p & 0x80; }
    uint8_t getP() const
    {
        return (c ? 0x01 : 0) | (z ? 0x02 : 0) | (i ? 0x04 : 0) | (d ? 0x08 : 0) |
               0x30 | (v ? 0x40 : 0) | (n ? 0x80 : 0);
    }
    // Read-modify-write on memory (writes go through writeData, so I/O and
    // mapper registers see them). The 6502 writes the old value back first,
    // then the new one on the next cycle. Mappers see both: games reset MMC1
    // with "inc $FFFF" (the old ROM byte has bit 7 set), and MMC1 ignores the
    // second of two writes on consecutive cycles.
    void rmwWrite(uint16_t address, uint8_t old, uint8_t value)
    {
        if (address >= 0x8000)
        {
            writeData(address, old);
            if (boardIs(1)) return;
        }
        writeData(address, value);
    }
    void incMem(uint16_t address) { uint8_t o = readData(address), t = o + 1; setZN(t); rmwWrite(address, o, t); }
    void decMem(uint16_t address) { uint8_t o = readData(address), t = o - 1; setZN(t); rmwWrite(address, o, t); }
    void aslMem(uint16_t address) { uint8_t o = readData(address), t = o << 1; c = o & 0x80; setZN(t); rmwWrite(address, o, t); }
    void lsrMem(uint16_t address) { uint8_t o = readData(address), t = o >> 1; c = o & 0x01; setZN(t); rmwWrite(address, o, t); }
    void rolMem(uint16_t address)
    {
        uint8_t o = readData(address); bool oc = c; c = o & 0x80;
        uint8_t t = (uint8_t)((o << 1) | (oc ? 1 : 0)); setZN(t); rmwWrite(address, o, t);
    }
    void rorMem(uint16_t address)
    {
        uint8_t o = readData(address); bool oc = c; c = o & 0x01;
        uint8_t t = (uint8_t)((o >> 1) | (oc ? 0x80 : 0)); setZN(t); rmwWrite(address, o, t);
    }

    int mapperNumber() const { return mapper; }
    void setSpriteLimit(bool on) { ppu->setSpriteLimit(on); }   // see PPU::setSpriteLimit

    // Battery-backed cartridge RAM ($6000-$7FFF; MMC5 banks up to 64 KB of
    // it) when the ROM header says there is a battery; the front end keeps
    // it in a .sav file
    bool hasBattery() const { return battery; }
    uint8_t* batteryRam() { return prgRam.data(); }
    size_t batteryRamSize() const { return prgRam.size(); }

private:
    // findRam: per entry, the ramCodeGen its hash last matched at (0: not
    // checked); entries whose footprint is in the stack page are checked every
    // time (push/pull write there without writeData). ramWatch: the bytes of
    // every footprint, $0000-$07FF then $6000-$7FFF.
    std::vector<uint32_t> ramChecked;
    std::vector<uint8_t> ramStackPage;
    std::vector<uint8_t> ramWatch;
    const RamNative* ramWatchFor = nullptr;
    void ramWatchSetup();
    bool ramWatched(uint16_t address) const
    {
        if (ramWatch.empty()) return false;
        if (address < 0x2000) return ramWatch[address & 0x7ff] != 0;
        return address >= 0x6000 && address < 0x8000 && ramWatch[0x800 + (address & 0x1fff)] != 0;
    }
    uint8_t ram[0x800] = {0};
    std::vector<uint8_t> prgRam = std::vector<uint8_t>(0x2000);   // cartridge RAM
    uint32_t wramOffset = 0;                      // its 8 KB at $6000-$7FFF
    uint8_t& wramByte(uint16_t address) { return prgRam[wramOffset + (address & 0x1fff)]; }
    std::vector<uint8_t> prgRom, chrRom;
    uint32_t prgMap[4] = {0, 0, 0, 0};            // PRG offset of $8000/$A000/$C000/$E000
    // MMC5 can put PRG-RAM in the windows at $8000-$DFFF: bit w set = window w
    // is RAM, at prgMap[w] into prgRam (not prgRom). Code there has no
    // translation (chunkFor() gives -1) and runs in the interpreter.
    uint8_t prgRamWindows = 0;
    bool prgIsRam(uint16_t address) const { return (prgRamWindows >> ((address >> 13) & 3)) & 1; }
    void mapPrgRam(int window8k, uint32_t offset)
    {
        prgMap[window8k] = offset % prgRam.size();
        prgRamWindows |= (uint8_t)(1 << window8k);
    }
    int mapper = 0;
    // Which of the Engine's own boards: the mapper number, 4 for the MMC3
    // variants (118 TxSROM, 119 TQROM), -1 for one in Mappers.cpp (ext)
    int board = 0;
    // board as a constant when the build has only the game's mapper
    // (NES2CPP_MAPPER, see Mappers.hpp): the other boards' code drops out
#ifdef NES2CPP_MAPPER
    static constexpr int kBoard = NES2CPP_MAPPER <= 5 || NES2CPP_MAPPER == 7 || NES2CPP_MAPPER == 9 ? NES2CPP_MAPPER
                                  : NES2CPP_MAPPER == 118 || NES2CPP_MAPPER == 119 ? 4 : -1;
    int boardNow() const { return kBoard; }
#else
    int boardNow() const { return board; }
#endif
    bool boardIs(int b) const { return boardNow() == b; }
    std::unique_ptr<Mapper> ext;
    size_t chrRamFrom = 0;                        // chrRom bytes from here on are CHR-RAM (saved in states)
    bool extPagedChr = false;                     // ext: the PPU uses 1 KB CHR pages
    int16_t extNextClock = 0;                     // ext: next scanline clock (as mmc3.nextClock)
    void extSetup(const std::vector<uint8_t>& rom, size_t chrSize);
    void extSync();                               // ext's bank tables -> prgMap and the PPU
    void extWrite(uint16_t address, uint8_t value);
    void extClock(int fromCycle, int cycles);
    void extScanlines();
    int lineClockAt(int nextClock) const;         // cycle of a line's A12 clock (0 = pre-render)
    int chunkSize = 0x8000;
    bool battery = false;
    // MMC1 (mapper 1): serial shift register and the four internal registers
    uint8_t mmc1Shift = 0x10, mmc1Control = 0x0c, mmc1Chr0 = 0, mmc1Chr1 = 0, mmc1Prg = 0;
    void mmc1Apply();
    // MMC5 (mapper 5). Plain data, saved as a whole.
    struct Mmc5
    {
        uint8_t prgMode = 3, chrMode = 0, exramMode = 0, ntMap = 0;
        uint8_t prgReg[5] = {0, 0xff, 0xff, 0xff, 0xff};   // $5113-$5117
        uint16_t chrReg[12] = {0};                          // $5120-$512B with the $5130 bits
        uint8_t chrUpper = 0;
        bool lastB = false;
        uint8_t irqCompare = 0;
        bool irqEnable = false, irqPending = false, irqDone = false;   // irqDone: this frame's line passed
        uint8_t mulA = 0xff, mulB = 0xff;
        uint8_t fillTile = 0, fillAttr = 0;                 // $5106/$5107
        uint8_t exram[0x400] = {0};
    } mmc5;
    // MMC3 (mapper 4). Plain data, saved as a whole.
    struct Mmc3
    {
        uint8_t select = 0;                       // $8000: register index, PRG/CHR modes
        uint8_t reg[8] = {0, 2, 4, 5, 6, 7, 0, 1};
        uint8_t irqLatch = 0, irqCounter = 0;
        bool irqReload = false, irqEnable = false, irqPending = false;
        int16_t nextClock = 0;                    // which line's A12 clock comes next (0 = pre-render)
    } mmc3;
    void mmc3Apply();
    void mmc3Scanlines();
    int mmc3ClockAt() const;      // cycle of the next A12 clock (mmc3.nextClock <= 240)
    void mmc5ApplyPrg();
    void mmc5ApplyChr();
    void mmc5Write(uint16_t address, uint8_t value);
    uint8_t mmc5Read(uint16_t address);
    void mmc5Scanline();
    // CPU IRQ (MMC5's scanline IRQ): taken from tick() while the line is
    // asserted and I is clear; the handler runs as code(3) like NMI's code(1)
    bool inIrq = false;
    bool irqLine() const;
    int irqRaisedAt = -1;                         // cycle the line went up in the current tick()
    void irq();
    static constexpr int IRQ_LATENCY = 2 + 7;     // cycles from the IRQ line going up to the handler's first instruction
    void mapPrg(int window8k, uint32_t offset)
    {
        prgMap[window8k] = offset % prgRom.size();
        prgRamWindows &= (uint8_t)~(1 << window8k);
    }
    void mapperWrite(uint16_t address, uint8_t value);
    uint8_t& prgCell(uint16_t address)
    {
        uint32_t at = prgMap[(address >> 13) & 3] + (address & 0x1fff);
        return prgIsRam(address) ? prgRam[at] : prgRom[at];
    }
    uint8_t prgByte(uint16_t address) const
    {
        uint32_t at = prgMap[(address >> 13) & 3] + (address & 0x1fff);
        return prgIsRam(address) ? prgRam[at] : prgRom[at];
    }
    std::unique_ptr<PPU> ppu;
    APU apu;
    uint32_t frame[256 * 240] = {0};
    uint16_t frame565[256 * 240] = {0};
    bool rgb565 = false;
    std::vector<int16_t> audioSamples;

    int returnStack[1024];
    int returnTop = -1;

    int cycle = 0;
    uint64_t frames = 0;
    bool inNmi = false;                           // inside an NMI handler (nmiDepth > 0)
    int nmiDepth = 0;                             // NMIs nest when a handler runs past VBlank

    uint8_t buttons[4] = {0, 0, 0, 0};
    bool zapperOn = false, zapperTrigger = false;
    int zapperX = -1, zapperY = -1;
    uint8_t shiftRegister[2] = {0, 0};
    bool strobe = false;
    // Four Score: each port's 24-bit report, read from the top bit (ones come
    // in at the bottom, so reads past 24 give 1). Not in save states: they
    // are made between frames, and the game strobes before it reads again.
    bool fourScoreOn = false;
    uint32_t fourScoreShift[2] = {0, 0};
    uint8_t romExpansionDevice = 0;               // NES 2.0 header byte 15
    uint32_t fourScoreReport(int port) const
    {
        return ((uint32_t)buttons[port] << 16) | ((uint32_t)buttons[port + 2] << 8) | (port ? 0x20u : 0x10u);
    }

    void endFrame();
    void powerOnMapping();
    void reset();

    struct Restore {};                            // thrown by loadState, caught in run()
    // Where a loaded state resumed (-1: none pending): the interpreter doesn't
    // log it as an entry point, as nothing jumped there (tools/fuzz.py goes on
    // from states, and its code records must match a replay from power-on)
    int resumedAt = -1;
    struct BecameMain {};                         // thrown by continueAsMain, caught in run()
    uint8_t nmiStackBase = 0;                     // S before the NMI pushed its frame
    std::vector<uint8_t> savedState, stateToLoad;
    bool savedStateReady = false;
    uint32_t romChecksum = 0;
    uint32_t cartridgeCrc = 0;                    // CRC-32 of PRG + CHR (what states carried before)
    void writeState(std::vector<uint8_t>& out, int pc) const;
    bool readState(const std::vector<uint8_t>& data, bool apply, std::string& error);
};

#endif
