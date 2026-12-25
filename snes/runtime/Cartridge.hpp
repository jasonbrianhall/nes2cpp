#ifndef SNES_CARTRIDGE_HPP
#define SNES_CARTRIDGE_HPP

/*
 * A SNES cartridge: the ROM image (.sfc/.smc, a 512-byte copier header is
 * dropped), its internal header, and where ROM and battery RAM (SRAM) sit in
 * the 24-bit address space.
 *
 * Mapping covered so far: LoROM, HiROM and ExHiROM, with SRAM, and the
 * DSP-1 math chip (DSP1.hpp). Other coprocessor boards (DSP-2..4, SuperFX,
 * SA-1, S-DD1, ...) are not; they get their own classes later and plug in
 * through read()/write() here.
 */

#include <cstdint>
#include <string>
#include <vector>
#include "StateIO.hpp"
#include "DSP1.hpp"

class SNESCartridge
{
public:
    enum Mapping { LOROM, HIROM, EXHIROM };
    // The chip on the board. OTHER_CHIP: one this code doesn't have (the
    // game runs without it, and won't get far)
    enum Chip { NO_CHIP, DSP1, OTHER_CHIP };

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
    uint32_t romSize() const { return (uint32_t)rom.size(); }
    uint32_t sramSize() const { return (uint32_t)sram.size(); }
    uint8_t* sramData() { return sram.empty() ? nullptr : sram.data(); }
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

    int scoreHeader(uint32_t at) const;
    uint8_t romAt(uint32_t offset) const;
};

#endif
