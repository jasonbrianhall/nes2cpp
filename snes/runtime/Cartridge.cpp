#include "Cartridge.hpp"
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <iterator>

// Where offset lands in a ROM that isn't a power of two in size: the part
// past the largest power of two repeats (e.g. 3 MB = 2 MB + 1 MB mirrored).
static uint32_t mirror(uint32_t addr, uint32_t size)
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

uint8_t SNESCartridge::romAt(uint32_t offset) const
{
    uint32_t o = mirror(offset, (uint32_t)rom.size());
    lastRom = o;
    return rom[o];
}

void SNESCartridge::noteData()
{
    uint32_t o = (uint32_t)lastRom;
    uint8_t bit = (uint8_t)(1 << (o & 7));
    if (!present.empty()) {
        if (present[o >> 3] & bit) return;           // in the build (and so in the record already)
        if (missingAt < 0) missingAt = o;
        missingCount++;
    }
    if (dataMarks.size() < (rom.size() + 7) / 8) dataMarks.resize((rom.size() + 7) / 8);
    if (!(dataMarks[o >> 3] & bit)) {
        dataMarks[o >> 3] |= bit;
        dataMarksNew++;
    }
}

// How much the bytes at `at` look like a SNES internal header
int SNESCartridge::scoreHeader(uint32_t at) const
{
    if (at + 0x40 > rom.size()) return -100;
    int score = 0;
    const uint8_t* h = &rom[at];
    uint16_t check = h[0x1E] | (h[0x1F] << 8), comp = h[0x1C] | (h[0x1D] << 8);
    if ((uint16_t)(check + comp) == 0xFFFF) score += 8;
    uint8_t mode = h[0x15] & ~0x10;
    if (at == 0x7FC0 && (mode == 0x20 || mode == 0x22 || mode == 0x23)) score += 4;   // ($22: the S-DD1, $23: the SA-1)
    if (at == 0xFFC0 && mode == 0x21) score += 4;
    if (at == 0x40FFC0 && mode == 0x25) score += 4;
    uint16_t reset = h[0x3C] | (h[0x3D] << 8);
    if (reset >= 0x8000) score += 2; else score -= 4;
    for (int i = 0; i < 21; i++)
        if (h[i] < 0x20 || h[i] > 0x7E) { score -= 1; }
    return score;
}

bool SNESCartridge::load(const std::string& filename)
{
    std::ifstream f(filename, std::ios::binary);
    if (!f) return false;
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return loadData(data.data(), data.size());
}

bool SNESCartridge::loadData(const uint8_t* data, size_t size)
{
    unload();
    rom.assign(data, data + size);
    if (rom.size() % 1024 == 512) rom.erase(rom.begin(), rom.begin() + 512);   // copier header
    if (rom.size() < 0x8000) { rom.clear(); return false; }

    int lo = scoreHeader(0x7FC0), hi = scoreHeader(0xFFC0), ex = scoreHeader(0x40FFC0);
    if (ex > lo && ex > hi) { map = EXHIROM; headerAt = 0x40FFC0; }
    else if (hi > lo)       { map = HIROM;   headerAt = 0xFFC0; }
    else                    { map = LOROM;   headerAt = 0x7FC0; }

    const uint8_t* h = &rom[headerAt];
    name.assign((const char*)h, 21);
    while (!name.empty() && (name.back() == ' ' || name.back() == 0)) name.pop_back();
    fast = (h[0x15] & 0x10) != 0;
    isPAL = h[0x19] >= 0x02 && h[0x19] <= 0x0C;
    uint8_t ramSize = h[0x18];
    if (ramSize > 0 && ramSize <= 0x07) sram.assign(1024u << ramSize, 0xFF);

    // The chip: chipset byte $03-$05 is a DSP (ROM + DSP, + RAM, + battery).
    // Nearly all are the DSP-1; the few DSP-2/3/4 games go by their title.
    chipsetByte = h[0x16];
    chipType = NO_CHIP;
    if (chipsetByte >= 0x03 && chipsetByte <= 0x05) {
        bool other = name.compare(0, 14, "DUNGEON MASTER") == 0                       // DSP-2
                  || (name.compare(0, 2, "SD") == 0 && name.size() >= 4
                      && name.compare(name.size() - 2, 2, "GX") == 0)                // DSP-3 (SD Gundam GX)
                  || name.find("TOP GEAR 3000") != std::string::npos
                  || name.find("TG3000") != std::string::npos;                      // DSP-4
        chipType = other ? OTHER_CHIP : DSP1;
    } else if ((chipsetByte == 0x43 || chipsetByte == 0x45) && map == LOROM && (h[0x15] & ~0x10) == 0x22) {
        chipType = SDD1;                 // (+ RAM + battery: $45, Star Ocean)
    } else if ((chipsetByte & 0xF0) == 0x10 && map == LOROM) {
        chipType = SUPERFX;              // ($13-$15, $1A: ROM + Super FX + RAM (+ battery))
    } else if ((chipsetByte & 0xF0) == 0x30 && map == LOROM && (h[0x15] & ~0x10) == 0x23) {
        chipType = SA1;                  // ($32, $34, $35: ROM + SA-1 (+ RAM + battery); map mode $23)
    } else if (chipsetByte == 0xF3 && map == LOROM && headerAt >= 1 && rom[headerAt - 1] == 0x10) {
        chipType = CX4;                  // (chipset $F3: a custom chip; $10 in the extended header: the Cx4)
    } else if (chipsetByte > 0x02) chipType = OTHER_CHIP;
    if (chipType == DSP1) {
        // Where the board puts it: HiROM banks $00-$1F $6000-$7FFF; LoROM
        // up to 1 MB banks $30-$3F $8000-$FFFF; bigger LoROM banks $60-$6F
        // $0000-$7FFF. The upper half is the status register.
        if (map != LOROM)               { dspBanks = 0x00; dspBanksEnd = 0x1F; dspFrom = 0x6000; dspTo = 0x7FFF; dspStatus = 0x7000; }
        else if (rom.size() > 0x100000) { dspBanks = 0x60; dspBanksEnd = 0x6F; dspFrom = 0x0000; dspTo = 0x7FFF; dspStatus = 0x4000; }
        else                            { dspBanks = 0x30; dspBanksEnd = 0x3F; dspFrom = 0x8000; dspTo = 0xFFFF; dspStatus = 0xC000; }
    }
    if (chipType == SUPERFX) {
        // Its RAM: the size from the extended header when there is one
        // (maker code $33), else 32 KB (Star Fox). Battery boards ($15,
        // $1A) keep it as SRAM, so it's saved.
        uint32_t size = 0x8000;
        if (h[0x1A] == 0x33 && headerAt >= 0x10 && rom[headerAt - 3] >= 1 && rom[headerAt - 3] <= 7)
            size = 1024u << rom[headerAt - 3];
        sram.clear();
        fxRam.clear();
        if (chipsetByte == 0x15 || chipsetByte == 0x1A) sram.assign(size, 0);
        else fxRam.assign(size, 0);
    }
    sdd1.connect(sdd1Rom, this);
    superfx.connect(fxRom, this, (uint32_t)rom.size(), &fxRAM());
    cx4.connect(cx4Rom, this);
    sa1.connect(sa1Rom, this, (uint32_t)rom.size(), &sram, isPAL);
    resetChip();

    static const char* maps[] = { "LoROM", "HiROM", "ExHiROM" };
    static const char* chips[] = { "", ", DSP-1", ", S-DD1", ", Cx4", ", Super FX", ", SA-1", ", unsupported chip" };
    printf("SNES ROM: \"%s\", %s%s, %u KB ROM, %u KB SRAM, %s%s\n", name.c_str(),
           maps[map], fast ? " (FastROM)" : "", (unsigned)(rom.size() / 1024),
           (unsigned)(sram.size() / 1024), isPAL ? "PAL" : "NTSC", chips[chipType]);
    return true;
}

void SNESCartridge::resetChip()
{
    dsp1.reset();
    sdd1.reset();
    cx4.reset();
    superfx.reset();
    superfx.syncClock(0);
    sa1.reset();
    sa1.syncClock(0);
    std::fill(fxRam.begin(), fxRam.end(), 0);
}

// The S-DD1's decompressor reading the compressed data, at $C0-$FF
// through its banks
uint8_t SNESCartridge::sdd1Rom(void* self, uint32_t addr)
{
    SNESCartridge* c = (SNESCartridge*)self;
    uint8_t v = c->romAt(c->sdd1.bankedOffset(addr));
    c->noteData();                        // (snes2cpp: the code record keeps it, as ROM data)
    return v;
}

// The Super FX reading the ROM (its program and data)
uint8_t SNESCartridge::fxRom(void* self, uint32_t offset)
{
    SNESCartridge* c = (SNESCartridge*)self;
    uint8_t v = c->romAt(offset);
    c->noteData();                        // (snes2cpp: the code record keeps it, as ROM data)
    return v;
}

// The Cx4 reading the ROM (its copies, sprite lists and wireframes)
uint8_t SNESCartridge::cx4Rom(void* self, uint32_t offset)
{
    SNESCartridge* c = (SNESCartridge*)self;
    uint8_t v = c->romAt(offset);
    c->noteData();                        // (snes2cpp: the code record keeps it, as ROM data)
    return v;
}

// The SA-1 reading the ROM (its program and data)
uint8_t SNESCartridge::sa1Rom(void* self, uint32_t offset)
{
    SNESCartridge* c = (SNESCartridge*)self;
    uint8_t v = c->romAt(offset);
    c->noteData();                        // (snes2cpp: the code record keeps it, as ROM data)
    return v;
}

void SNESCartridge::unload()
{
    rom.clear();
    sram.clear();
    name.clear();
    chipType = NO_CHIP;
    chipsetByte = 0;
}

uint16_t SNESCartridge::resetVector() const
{
    return rom.empty() ? 0 : (uint16_t)(rom[headerAt + 0x3C] | (rom[headerAt + 0x3D] << 8));
}

uint8_t SNESCartridge::read(uint32_t addr, bool& mapped) const
{
    mapped = true;
    uint8_t bank = addr >> 16;
    uint16_t a = addr & 0xFFFF;
    if (chipType == DSP1 && (bank & 0x7F) >= dspBanks && (bank & 0x7F) <= dspBanksEnd && a >= dspFrom && a <= dspTo)
        return a >= dspStatus ? dsp1.readSR() : dsp1.readDR();
    if (chipType == SUPERFX) {
        // RAM: $70-$71 (and $F0-$F1), its first 8 KB at $6000-$7FFF; open
        // bus while the chip has it
        std::vector<uint8_t>& ram = const_cast<SNESCartridge*>(this)->fxRAM();
        bool atRam = (bank & 0x7E) == 0x70 || (!(bank & 0x40) && a >= 0x6000 && a < 0x8000);
        if (atRam) {
            if (superfx.ramBlocked() || ram.empty()) { mapped = false; return 0; }
            uint32_t o = (bank & 0x40) ? (((uint32_t)(bank & 1) << 16) | a) : (uint32_t)(a - 0x6000);
            return ram[o & (ram.size() - 1)];
        }
        // ROM: LoROM at $00-$3F/$80-$BF:$8000-$FFFF, all of it at
        // $40-$5F/$C0-$DF; the vector table while the chip has it
        bool lo = !(bank & 0x40) && a >= 0x8000, hi = (bank & 0x60) == 0x40;
        if (lo || hi) {
            if (superfx.romBlocked()) { lastRom = -1; return SNESSuperFX::vectorByte(addr); }
            return romAt(lo ? (((uint32_t)(bank & 0x3F) << 15) | (a & 0x7FFF)) : (((uint32_t)(bank & 0x1F) << 16) | a));
        }
        mapped = false;
        return 0;
    }
    if (chipType == SA1) {
        // ROM through the Super MMC at $00-$3F/$80-$BF:$8000-$FFFF and
        // $C0-$FF; BW-RAM at $6000-$7FFF (8 KB of it) and $40-$4F
        bool lo = !(bank & 0x40);
        if ((lo && a >= 0x8000) || bank >= 0xC0) {
            uint8_t v;
            if (sa1.cpuVector(addr, v)) { lastRom = -1; return v; }
            return romAt(sa1.romOffset(addr));
        }
        if ((lo && a >= 0x6000) || (bank & 0xF0) == 0x40) return sa1.cpuBWRAM(addr);
        mapped = false;
        return 0;
    }
    if (chipType == CX4 && !(bank & 0x40) && a >= 0x6000 && a < 0x8000)
        return cx4.read(a);               // its RAM and registers (not ROM data: lastRom stays -1)
    if (chipType == SDD1) {
        // $C0-$FF: the chip's four 1 MB banks, or the bytes it decompresses
        // for a DMA; $00-$3F/$80-$BF:$8000-$FFFF: the first 2 MB
        if (bank >= 0xC0) {
            uint8_t v;
            if (sdd1.decompressedRead(addr, v)) { lastRom = -1; return v; }
            return romAt(sdd1.bankedOffset(addr));
        }
        if (a >= 0x8000 && !(bank & 0x40)) return romAt(sdd1.lowOffset(addr));
    }
    switch (map) {
    case LOROM:
        // SRAM: banks $70-$7D (and $F0-$FF), $0000-$7FFF
        if (!sram.empty() && (bank & 0x7F) >= 0x70 && (bank & 0x7F) < 0x7E && a < 0x8000)
            return sram[(((bank & 0x0F) << 15) | a) % sram.size()];
        if (a >= 0x8000 || ((bank & 0x7F) >= 0x40 && (bank & 0x7F) < 0x7E) || bank >= 0xC0)
            return romAt(((bank & 0x7F) << 15) | (a & 0x7FFF));
        break;
    case HIROM:
    case EXHIROM:
        // SRAM: banks $20-$3F/$A0-$BF, $6000-$7FFF
        if (!sram.empty() && (bank & 0x7F) >= 0x20 && (bank & 0x7F) < 0x40 && a >= 0x6000 && a < 0x8000)
            return sram[((((bank & 0x1F) << 13) | (a - 0x6000))) % sram.size()];
        if (bank >= 0xC0 || ((bank & 0x7F) >= 0x40 && (bank & 0x7F) < 0x7E) || a >= 0x8000) {
            uint32_t off = ((bank & 0x3F) << 16) | a;
            if (map == EXHIROM && !(bank & 0x80)) off |= 0x400000;
            return romAt(off);
        }
        break;
    }
    mapped = false;
    return 0;
}

void SNESCartridge::write(uint32_t addr, uint8_t value)
{
    uint8_t bank = addr >> 16;
    uint16_t a = addr & 0xFFFF;
    if (chipType == DSP1 && (bank & 0x7F) >= dspBanks && (bank & 0x7F) <= dspBanksEnd && a >= dspFrom && a <= dspTo) {
        if (a < dspStatus) dsp1.writeDR(value);
        return;
    }
    if (chipType == CX4 && !(bank & 0x40) && a >= 0x6000 && a < 0x8000) { cx4.write(a, value); return; }
    if (chipType == SA1) {
        if (missingAt >= 0) return;       // (see noteData)
        if ((!(bank & 0x40) && a >= 0x6000 && a < 0x8000) || (bank & 0xF0) == 0x40) sa1.cpuBWRAMWrite(addr, value);
        return;
    }
    if (chipType == SUPERFX) {
        std::vector<uint8_t>& ram = fxRAM();
        if (ram.empty()) return;
        if ((bank & 0x7E) == 0x70) ram[(((uint32_t)(bank & 1) << 16) | a) & (ram.size() - 1)] = value;
        else if (!(bank & 0x40) && a >= 0x6000 && a < 0x8000) ram[(a - 0x6000u) & (ram.size() - 1)] = value;
        return;
    }
    if (sram.empty() || missingAt >= 0) return;   // (after a read of data the build hasn't: see noteData)
    if (map == LOROM) {
        if ((bank & 0x7F) >= 0x70 && (bank & 0x7F) < 0x7E && a < 0x8000)
            sram[(((bank & 0x0F) << 15) | a) % sram.size()] = value;
    } else if ((bank & 0x7F) >= 0x20 && (bank & 0x7F) < 0x40 && a >= 0x6000 && a < 0x8000) {
        sram[((((bank & 0x1F) << 13) | (a - 0x6000))) % sram.size()] = value;
    }
}

void SNESCartridge::serialize(StateIO& s)
{
    if (!sram.empty()) s.bytes(sram.data(), sram.size());
    if (chipType == DSP1) dsp1.serialize(s);
    if (chipType == SDD1) sdd1.serialize(s);
    if (chipType == CX4) cx4.serialize(s);
    if (chipType == SUPERFX) {
        if (!fxRam.empty()) s.bytes(fxRam.data(), fxRam.size());
        superfx.serialize(s);
    }
    if (chipType == SA1) sa1.serialize(s);
}
