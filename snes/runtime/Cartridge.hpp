#ifndef SNES_CARTRIDGE_HPP
#define SNES_CARTRIDGE_HPP

/*
 * A SNES cartridge: the ROM image (.sfc/.smc, a 512-byte copier header is
 * dropped), its internal header, and where ROM and battery RAM (SRAM) sit in
 * the 24-bit address space.
 *
 * Mapping covered so far: LoROM, HiROM and ExHiROM, with SRAM, the DSP-1
 * math chip (DSP1.hpp), the S-DD1 decompression chip (SDD1.hpp), Capcom's
 * Cx4 (Cx4.hpp), the Super FX (SuperFX.hpp), the SA-1 (SA1.hpp), the
 * DSP-2, DSP-3, DSP-4, ST010 and ST011 (NECDSP.hpp: these need the chip's
 * own program, see there), the SPC7110 (SPC7110.hpp), the OBC1 (OBC1.hpp)
 * and the S-RTC clock (SRTC.hpp). Not: the ST018 (an ARM chip), the Super
 * Game Boy and the Satellaview.
 */

#include <cstdint>
#include <string>
#include <vector>
#include "StateIO.hpp"
#include "DSP1.hpp"
#include "SDD1.hpp"
#include "Cx4.hpp"
#include "SuperFX.hpp"
#include "SA1.hpp"
#include "NECDSP.hpp"
#include "SPC7110.hpp"
#include "OBC1.hpp"
#include "SRTC.hpp"

class SNESCartridge
{
public:
    enum Mapping { LOROM, HIROM, EXHIROM };
    // The chip on the board. OTHER_CHIP: one this code doesn't have (the
    // game runs without it, and won't get far)
    enum Chip { NO_CHIP, DSP1, SDD1, CX4, SUPERFX, SA1, DSP2, DSP3, DSP4, ST010, ST011,
                SPC7110, OBC1, SRTC, OTHER_CHIP };

    bool load(const std::string& filename);
    bool loadData(const uint8_t* data, size_t size);   // snes2cpp: the ROM built into the program
    void unload();
    bool loaded() const { return !rom.empty(); }

    // Read/write in cartridge space. mapped: false when the address isn't
    // the cartridge's (the bus then returns open bus).
    uint8_t read(uint32_t addr, bool& mapped) const;
    void write(uint32_t addr, uint8_t value);

    const std::string& title() const { return name; }
    Mapping mapping() const { return map; }
    bool fastROM() const { return fast; }
    bool pal() const { return isPAL; }
    Chip chip() const { return chipType; }
    uint8_t chipset() const { return chipsetByte; }
    void resetChip();                     // the console's reset
    // S-DD1: its registers ($4800-$480F) and the DMA registers it watches
    // ($43xx writes); the bus passes them on for an S-DD1 cartridge
    uint8_t chipIORead(uint16_t a, uint8_t openBus) const { return sdd1.ioRead(a, openBus); }
    void chipIOWrite(uint16_t a, uint8_t v) { sdd1.ioWrite(a, v); }
    void dmaRegWrite(uint16_t a, uint8_t v) { if (chipType == SDD1) sdd1.dmaWrite(a, v); }
    // Super FX: its registers ($3000-$34FF), running it up to the
    // console's clock (the bus does before what it could have changed),
    // and its IRQ
    uint8_t fxIORead(uint16_t a) { return superfx.ioRead(a); }
    void fxIOWrite(uint16_t a, uint8_t v) { superfx.ioWrite(a, v); }
    void chipRun(uint64_t clock)
    {
        if (chipType == SUPERFX) superfx.run(clock);
        else if (chipType == SA1) sa1.run(clock);
        else if (necChip()) necdsp.run(clock);
        else if (chipType == SPC7110) { clockUnpack(); spc7110.run(clock); }
        else if (chipType == SRTC) { clockUnpack(); srtc.run(clock); }
    }
    bool chipIRQ() const { return (chipType == SUPERFX && superfx.irq()) || (chipType == SA1 && sa1.irq()); }
    bool chipRuns() const   // (a chip run alongside, or a clock)
    {
        return chipType == SUPERFX || chipType == SA1 || necChip() || chipType == SRTC
            || (chipType == SPC7110 && spc7110.hasClock());
    }
    // The SPC7110's registers ($4800-$4842) and the S-RTC's ($2800-$2801),
    // in banks $00-$3F/$80-$BF; false: not this cartridge's
    bool sysIO() const { return chipType == SPC7110 || chipType == SRTC; }
    bool sysRead(uint16_t a, uint8_t& v);
    bool sysWrite(uint16_t a, uint8_t v);
    // SA-1: its registers ($2200-$23FF) and I-RAM ($3000-$37FF)
    uint8_t sa1IORead(uint16_t a, uint8_t openBus) { return sa1.cpuIORead(a, openBus); }
    void sa1IOWrite(uint16_t a, uint8_t v) { sa1.cpuIOWrite(a, v); }
    uint8_t sa1IRAMRead(uint16_t a) const { return sa1.cpuIRAM(a); }
    void sa1IRAMWrite(uint16_t a, uint8_t v) { sa1.cpuIRAMWrite(a, v); }
    // snes2cpp: whether the bank's ROM is where the converter took it from
    // (an S-DD1 game can move its banks)
    bool codeAtStart(uint8_t bank) const
    {
        if (chipType == SDD1) return sdd1.startMap(bank);
        if (chipType == SA1) return sa1.startMap(bank);
        return true;
    }
    // snes2cpp: the SA-1 (its translated code, code record and counts)
    SNESSA1& sa1Chip() const { return sa1; }
    // snes2cpp: the bank whose translation runs code in `bank` now, or -1
    // (none): the bank itself while it's where the converter took it from;
    // for an S-DD1 game that moved it, the bank that had the same ROM there
    // when the console started, as long as there is one
    int codeBank(uint8_t bank) const;
    uint32_t romSize() const { return (uint32_t)rom.size(); }
    // The battery file: the game's RAM, and with a clock chip the clock
    // after it (16 bytes)
    uint32_t sramSize() const { return (uint32_t)sram.size(); }
    uint8_t* sramData() { clockPack(); return sram.empty() ? nullptr : sram.data(); }
    // Where the NEC chips' programs are looked for besides the game's own
    // folder, the current one and $SNES_FIRMWARE_DIR (the front end adds its
    // own settings folder)
    static std::vector<std::string>& firmwareDirs();
    const std::vector<uint8_t>& romData() const { return rom; }
    uint16_t resetVector() const;

    void serialize(StateIO& s);

    // snes2cpp: the ROM bytes the game reads as data (not opcodes or operands
    // fetched by the interpreter), a bit per byte. The code record keeps them
    // (D lines), and a standalone build has only those. present (a standalone
    // build): the bytes the program has; a read of any other reads 0, and
    // sets missingAt (the first such ROM offset), and from then on the
    // battery RAM isn't written (the game stops at the end of the frame).
    void noteData();                      // after read() of ROM data: lastRom is its offset
    mutable int64_t lastRom = -1;
    std::vector<uint8_t> dataMarks;
    size_t dataMarksNew = 0;              // bits set since the code record was saved
    std::vector<uint8_t> present;         // empty: the whole ROM is there
    int64_t missingAt = -1;
    size_t missingCount = 0;

private:
    std::vector<uint8_t> rom;
    std::vector<uint8_t> sram;
    std::string name;
    Mapping map = LOROM;
    bool fast = false;
    bool isPAL = false;
    uint32_t headerAt = 0x7FC0;
    Chip chipType = NO_CHIP;
    uint8_t chipsetByte = 0;
    mutable SNESDSP1 dsp1;
    uint8_t dspBanks = 0, dspBanksEnd = 0;   // DSP-1: banks (and the same +$80)
    uint16_t dspFrom = 0, dspTo = 0, dspStatus = 0;   // its addresses; SR from dspStatus
    mutable SNESSDD1 sdd1;
    static uint8_t sdd1Rom(void* self, uint32_t addr);   // its decompressor's ROM reads
    SNESCx4 cx4;
    mutable SNESSuperFX superfx;
    std::vector<uint8_t> fxRam;          // the Super FX's RAM (when there's no battery: SRAM is saved)
    std::vector<uint8_t>& fxRAM() { return sram.empty() ? fxRam : sram; }
    static uint8_t fxRom(void* self, uint32_t offset);   // the Super FX's ROM reads
    static uint8_t cx4Rom(void* self, uint32_t offset);   // the Cx4's ROM reads
    mutable SNESSA1 sa1;
    static uint8_t sa1Rom(void* self, uint32_t offset);   // the SA-1's ROM reads
    mutable SNESNECDSP necdsp;            // DSP-2, -3, -4 (uPD77C25), ST010, ST011 (uPD96050)
    bool necChip() const { return chipType >= DSP2 && chipType <= ST011; }
    bool loadFirmware(const char* name, SNESNECDSP::Model model, uint32_t hz);
    std::string romDir;                   // the game's folder (load())
    mutable SNESSPC7110 spc7110;
    static uint8_t spc7110Rom(void* self, uint32_t offset, bool chip);
    mutable SNESOBC1 obc1;
    SNESSRTC srtc;
    uint32_t clockBytes = 0;              // the clock's bytes at the end of sram
    bool clockUnpacked = true;
    void clockPack();
    void clockUnpack();
    uint32_t gameRAM() const { return (uint32_t)sram.size() - clockBytes; }

    int scoreHeader(uint32_t at) const;
    uint8_t romAt(uint32_t offset) const;
};

#endif
