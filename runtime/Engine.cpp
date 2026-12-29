#include "Engine.hpp"
#include "Interpreter.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <type_traits>

#include "StateIO.hpp"
#include "Mappers.hpp"

#include <sstream>

Engine::Engine(const std::vector<uint8_t>& rom)
    : a(*this, &registerA), x(*this, &registerX), y(*this, &registerY), s(*this, &registerS)
{
    if (rom.size() < 16 || std::memcmp(rom.data(), "NES\x1a", 4) != 0)
        throw std::runtime_error("not an iNES ROM");

    bool nes2 = (rom[7] & 0x0c) == 0x08;
    size_t prgSize = (rom[4] | (nes2 ? (rom[9] & 0x0f) << 8 : 0)) * (size_t)0x4000;
    size_t chrSize = (rom[5] | (nes2 ? (rom[9] & 0xf0) << 4 : 0)) * (size_t)0x2000;
    mapper = (rom[6] >> 4) | (rom[7] & 0xf0);
    romExpansionDevice = nes2 ? (rom[15] & 0x3f) : 0;
    size_t offset = 16 + ((rom[6] & 0x04) ? 512 : 0);
    if (!mapperSupported(mapper))
        throw std::runtime_error("unsupported mapper " + std::to_string(mapper));
#ifdef NES2CPP_MAPPER
    if (mapper != NES2CPP_MAPPER)
        throw std::runtime_error("this program is built for mapper " + std::to_string(NES2CPP_MAPPER) +
                                 ", not " + std::to_string(mapper));
#endif
    bool own = mapper <= 5 || mapper == 7 || mapper == 9;
    board = own ? mapper : (mapper == 118 || mapper == 119) ? 4 : -1;
    if (mapper == 5)
    {
        // PRG-RAM: NES 2.0 says how much (RAM + battery RAM); else the most MMC5 can bank
        size_t ramSize = 0x10000;
        if (nes2)
        {
            size_t vol = (rom[10] & 0x0f) ? (size_t)64 << (rom[10] & 0x0f) : 0;
            size_t nv = (rom[10] >> 4) ? (size_t)64 << (rom[10] >> 4) : 0;
            ramSize = std::min<size_t>(0x20000, std::max<size_t>(0x2000, vol + nv));
        }
        prgRam.assign(ramSize, 0);
    }
    battery = (rom[6] & 0x02) != 0;
    if (prgSize == 0 || rom.size() < offset + prgSize + chrSize)
        throw std::runtime_error("unsupported or truncated PRG/CHR layout");

    prgRom.assign(rom.begin() + offset, rom.begin() + offset + prgSize);
    chrRom.assign(rom.begin() + offset + prgSize, rom.begin() + offset + prgSize + chrSize);
    chrRamFrom = chrRom.size();
    if (mapper == 119) chrRom.resize(chrRom.size() + 0x2000, 0);   // TQROM: 8 KB of CHR-RAM after the ROM
    if (boardIs(-1)) extSetup(rom, chrSize);

    powerOnMapping();

    Mirroring mirroring = (rom[6] & 0x08) ? Mirroring::FourScreen
                        : (rom[6] & 0x01) ? Mirroring::Vertical : Mirroring::Horizontal;
    if (mapper == 7) mirroring = Mirroring::SingleLower;
    const uint8_t* chr = chrSize ? chrRom.data() : nullptr;
    ppu.reset(new PPU(chr, chrSize == 0, mirroring));
    if (mapper == 9) ppu->setMmc2(chrRom.data(), chrRom.size());
    if ((mapper == 1 || mapper == 3) && chrSize) ppu->setBankedChr(chrRom.data(), chrRom.size());
    if (mapper == 1) mmc1Apply();      // power-on CHR banks and mirroring
    if (mapper == 5)
    {
        if (chrSize) ppu->setPagedChr(chrRom.data(), chrRom.size());
        ppu->setMmc5Nametables(mmc5.exram);
        mmc5ApplyChr();
    }
    if (boardIs(4))
    {
        if (mapper == 119) ppu->setPagedChrRam(chrRom.data(), chrRom.size(), chrRamFrom);
        else if (chrSize) ppu->setPagedChr(chrRom.data(), chrRom.size());
        if (mapper == 118) ppu->setNametablePages();
        mmc3Apply();
    }
    if (boardIs(-1))
    {
        // CHR-ROM, or more CHR-RAM than the PPU's own 8 KB: 1 KB pages
        extPagedChr = chrSize || chrRom.size() > 0x2000;
        if (chrSize) ppu->setPagedChr(chrRom.data(), chrRom.size());
        else if (extPagedChr) ppu->setPagedChrRam(chrRom.data(), chrRom.size(), 0);
        ppu->setNametablePages();
        extSync();
    }

    detectPreciseNmi();

    // Identifies the game in save states (CRC-32 of PRG + CHR)
    uint32_t crc = 0xffffffffu;
    for (size_t k = offset; k < offset + prgSize + chrSize; k++)
    {
        crc ^= rom[k];
        for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1)));
    }
    romChecksum = cartridgeCrc = ~crc;
}

Engine::~Engine() = default;

bool Engine::mapperSupported(int m)
{
    return mapperBuilt(m) && (m <= 5 || m == 7 || m == 9 || m == 118 || m == 119 || mapperImplemented(m));
}

bool Engine::irqLine() const
{
    return (boardIs(5) && mmc5.irqPending && mmc5.irqEnable) || (boardIs(4) && mmc3.irqPending) ||
           (ext && ext->irq);
}

// ---------------------------------------------------------------- Mappers.cpp boards
void Engine::extSetup(const std::vector<uint8_t>& rom, size_t chrSize)
{
    bool nes2 = (rom[7] & 0x0c) == 0x08;
    if (!chrSize)
    {
        chrRom.assign(mapperChrRamSize(mapper), 0);   // CHR-RAM, banked by some boards
        chrRamFrom = 0;
    }
    MapperInfo info;
    info.number = mapper;
    info.submapper = nes2 ? rom[8] >> 4 : 0;
    info.prg = prgRom.data();
    info.prgSize = (uint32_t)prgRom.size();
    info.chr = chrRom.data();
    info.chrSize = (uint32_t)chrRom.size();
    info.chrRam = chrSize == 0;
    info.verticalMirroring = (rom[6] & 0x01) != 0;
    info.fourScreen = (rom[6] & 0x08) != 0;
    info.battery = (rom[6] & 0x02) != 0;
    info.wram = prgRam.data();
    info.wramSize = (uint32_t)prgRam.size();
    ext.reset(createMapper(info));
    if (!ext) throw std::runtime_error("unsupported mapper " + std::to_string(mapper));
}

void Engine::extSync()
{
    if (!boardIs(-1)) return;   // (not built: see boardNow)
    for (int w = 0; w < 4; w++) mapPrg(w, ext->prgOffset(w));
    if (!ppu) return;
    if (extPagedChr)
        for (int k = 0; k < 8; k++)
        {
            // one set of pages: the PPU's sprite (A) and background (B) sets get the same
            uint16_t page = (uint16_t)((ext->chrOffset(k) % chrRom.size()) / 0x400);
            ppu->chrPageWrite(false, k, page, cycle);
            ppu->chrPageWrite(true, k, page, cycle);
        }
    for (int t = 0; t < 4; t++)
    {
        uint16_t page = ext->ntFromRom(t) ? (uint16_t)(PPU::NT_ROM + ext->ntRomOffsetOf(t) / 0x400)
                                          : (uint16_t)(ext->ntPage(t) & 3);
        ppu->ntPageWrite(t, page, cycle);
    }
    ppu->setChrDisabled(ext->chrDisabled());
}

void Engine::extWrite(uint16_t address, uint8_t value)
{
    if (!boardIs(-1)) return;
    bool wasIrq = ext->irq;
    bool handled = ext->cpuWrite(address, value);
    if (address >= 0x6000 && address < 0x8000 && !handled) wramByte(address) = value;
    if (ext->irq && !wasIrq) irqRaisedAt = cycle;
    extSync();
}

// CPU-cycle counters (VRC, FME-7, Namco 163, ...): clocked in steps of a
// few cycles, so tick() knows about when the IRQ came
void Engine::extClock(int fromCycle, int cycles)
{
    if (!boardIs(-1)) return;
    const int STEP = 4;
    for (int done = 0; done < cycles;)
    {
        int n = std::min(STEP, cycles - done);
        bool wasIrq = ext->irq;
        ext->cpuClock(n);
        done += n;
        if (ext->irq && !wasIrq) irqRaisedAt = fromCycle + done;
    }
}

// Scanline counters (RAMBO-1, Taito TC0690): clocked like MMC3's
void Engine::extScanlines()
{
    if (!boardIs(-1)) return;
    while (extNextClock <= 240)
    {
        int at = lineClockAt(extNextClock);
        if (cycle < at) return;
        extNextClock++;
        if (!ppu->renderingOn()) continue;
        bool wasIrq = ext->irq;
        ext->scanline();
        if (ext->irq && !wasIrq) irqRaisedAt = at;
    }
}

void Engine::powerOnMapping()
{
    size_t prgSize = prgRom.size();
    // NROM-128 images are mirrored at $C000.
    switch (boardNow())
    {
    case 1:   // MMC1: 16 KB chunks; power-on mode fixes the last bank at $C000
        chunkSize = 0x4000;
        mmc1Shift = 0x10;
        mmc1Control |= 0x0c;
        if (ppu) mmc1Apply();
        else { mapPrg(0, 0); mapPrg(1, 0x2000); mapPrg(2, prgSize - 0x4000); mapPrg(3, prgSize - 0x2000); }
        break;
    case 2:   // UxROM: 16 KB switchable at $8000, last bank fixed at $C000
        chunkSize = 0x4000;
        mapPrg(0, 0); mapPrg(1, 0x2000);
        mapPrg(2, prgSize - 0x4000); mapPrg(3, prgSize - 0x2000);
        break;
    case 7:   // AxROM: 32 KB switchable, bank 0 at power-on
        chunkSize = 0x8000;
        for (int w = 0; w < 4; w++) mapPrg(w, w * 0x2000);
        break;
    case 4:   // MMC3: 8 KB chunks; the last two banks at $C000/$E000
        chunkSize = 0x2000;
        mmc3.select = 0;
        if (ppu) mmc3Apply();
        else { mapPrg(0, 0); mapPrg(1, 0x2000); mapPrg(2, prgSize - 0x4000); mapPrg(3, prgSize - 0x2000); }
        break;
    case 5:   // MMC5: 8 KB chunks; power-on: 8 KB mode, last bank everywhere
        chunkSize = 0x2000;
        mmc5.prgMode = 3;
        for (int k = 1; k < 5; k++) mmc5.prgReg[k] = 0xff;
        mmc5ApplyPrg();
        break;
    case 9:   // MMC2: 8 KB switchable at $8000, the last three banks fixed at $A000-$FFFF
        chunkSize = 0x2000;
        mapPrg(0, 0);
        mapPrg(1, prgSize - 0x6000); mapPrg(2, prgSize - 0x4000); mapPrg(3, prgSize - 0x2000);
        break;
    case -1:  // Mappers.cpp boards: 8 KB chunks, as the board maps them
        chunkSize = 0x2000;
        if (ppu) { ext->reset(); extSync(); }
        else for (int w = 0; w < 4; w++) mapPrg(w, ext->prgOffset(w));
        break;
    default:  // NROM, CNROM: fixed
        chunkSize = prgSize < 0x8000 ? (int)prgSize : 0x8000;
        for (int w = 0; w < 4; w++) mapPrg(w, w * 0x2000);
        break;
    }
}

// The Reset button: RAM keeps its contents, the CPU restarts at the RESET
// vector with S lowered by 3 and interrupts off, the PPU and APU are quiet.
void Engine::reset()
{
    registerS -= 3;
    i = true;
    inNmi = false;
    nmiDepth = 0;
    returnedPastFrame = false;
    nmiParked = false;
    nmiPending = false;
    updateJumpCheck();
    returnTop = -1;
    powerOnMapping();
    if (mapper == 3 && !chrRom.empty()) { ppu->chrBankWrite(0, 0, cycle); ppu->chrBankWrite(1, 1, cycle); }
    if (mapper == 7) ppu->setMirroring(Mirroring::SingleLower, cycle);
    ppu->writeRegister(0x2000, 0, cycle);
    ppu->writeRegister(0x2001, 0, cycle);
    apu.write(0x4015, 0);
}

// Precise NMI for games whose NMI handler reads the stack (TSX): follow the
// handler from the vector (branches, jumps and calls, as mapped at power-on)
void Engine::detectPreciseNmi()
{
    static const uint8_t len[256] = {
        // operand bytes + 1 for each opcode; 0 = stop (undocumented)
        1,2,0,0,0,2,2,0,1,2,1,0,0,3,3,0, 2,2,0,0,0,2,2,0,1,3,0,0,0,3,3,0,
        3,2,0,0,2,2,2,0,1,2,1,0,3,3,3,0, 2,2,0,0,0,2,2,0,1,3,0,0,0,3,3,0,
        1,2,0,0,0,2,2,0,1,2,1,0,3,3,3,0, 2,2,0,0,0,2,2,0,1,3,0,0,0,3,3,0,
        1,2,0,0,0,2,2,0,1,2,1,0,3,3,3,0, 2,2,0,0,0,2,2,0,1,3,0,0,0,3,3,0,
        0,2,0,0,2,2,2,0,1,0,1,0,3,3,3,0, 2,2,0,0,2,2,2,0,1,3,1,0,0,3,0,0,
        2,2,2,0,2,2,2,0,1,2,1,0,3,3,3,0, 2,2,0,0,2,2,2,0,1,3,1,0,3,3,3,0,
        2,2,0,0,2,2,2,0,1,2,1,0,3,3,3,0, 2,2,0,0,0,2,2,0,1,3,0,0,0,3,3,0,
        2,2,0,0,2,2,2,0,1,2,1,0,3,3,3,0, 2,2,0,0,0,2,2,0,1,3,0,0,0,3,3,0};
    bool found = false;
    std::vector<uint16_t> work{readWord(0xfffa)};
    std::vector<bool> seen(0x8000, false);
    int budget = 400;                             // instructions
    while (!work.empty() && budget > 0 && !found)
    {
        uint16_t pc = work.back();
        work.pop_back();
        while (pc >= 0x8000 && !seen[pc - 0x8000] && budget-- > 0)
        {
            seen[pc - 0x8000] = true;
            uint8_t op = prgByte(pc);
            int n = len[op];
            if (n == 0 || op == 0x00 || op == 0x40 || op == 0x60 || op == 0x6c) break;   // BRK RTI RTS JMP()
            if (op == 0xba) { found = true; break; }                                     // TSX
            uint16_t operand = (uint16_t)(prgByte((uint16_t)(pc + 1)) | (prgByte((uint16_t)(pc + 2)) << 8));
            if (op == 0x4c) { pc = operand; continue; }                                  // JMP abs
            if (op == 0x20) work.push_back(operand);                                     // JSR
            if ((op & 0x1f) == 0x10)                                                     // branches
                work.push_back((uint16_t)(pc + 2 + (int8_t)(operand & 0xff)));
            pc = (uint16_t)(pc + n);
        }
    }
    preciseNmi = found;
    if (const char* env = std::getenv("NES2CPP_PRECISE_NMI")) preciseNmi = env[0] == '1';
}

int Engine::chunkFor(uint16_t address) const
{
    // MMC2: the fixed 24 KB at $A000-$FFFF is one chunk (code runs on
    // across the 8 KB banks), numbered after the switchable banks
    if (mapper == 9 && address >= 0xa000) return (int)(prgRom.size() / 0x2000) - 3;
    if (prgIsRam(address)) return -1;   // MMC5 PRG-RAM: interpreted, like code in RAM
    return (int)(prgMap[(address >> 13) & 3] / chunkSize);
}

int Engine::unknownCode(int chunkIndex, int pc)
{
    (void)chunkIndex;
    return interpret(pc);     // logged (codeLog) so the next build translates it
}

// MMC1: the registers as they are now -> PRG/CHR mapping and mirroring
void Engine::mmc1Apply()
{
    if (!boardIs(1)) return;
    uint32_t prgSize = (uint32_t)prgRom.size();
    // 512 KB boards (SUROM): CHR bank bit 4 picks the 256 KB half
    uint32_t outer = (prgSize > 0x40000 && (mmc1Chr0 & 0x10)) ? 0x40000 : 0;
    uint32_t bank = outer + (mmc1Prg & 0x0f) * 0x4000u;
    uint32_t first = outer, last = outer + (std::min<uint32_t>(prgSize, 0x40000) - 0x4000);
    uint32_t lo, hi;
    switch ((mmc1Control >> 2) & 3)
    {
    case 0: case 1: lo = outer + (mmc1Prg & 0x0e) * 0x4000u; hi = lo + 0x4000; break;   // 32 KB
    case 2: lo = first; hi = bank; break;                                                  // $8000 fixed
    default: lo = bank; hi = last; break;                                                  // $C000 fixed
    }
    mapPrg(0, lo); mapPrg(1, lo + 0x2000); mapPrg(2, hi); mapPrg(3, hi + 0x2000);

    if (!chrRom.empty())
    {
        // Logged with the cycle: games switch banks mid-frame for status bars
        unsigned banks = (unsigned)(chrRom.size() / 0x1000);
        unsigned b0 = (mmc1Control & 0x10) ? mmc1Chr0 : (mmc1Chr0 & 0x1e);
        unsigned b1 = (mmc1Control & 0x10) ? mmc1Chr1 : ((mmc1Chr0 & 0x1e) | 1);
        ppu->chrBankWrite(0, (uint8_t)(b0 % banks), cycle);
        ppu->chrBankWrite(1, (uint8_t)(b1 % banks), cycle);
    }
    static const Mirroring mirror[4] = {Mirroring::SingleLower, Mirroring::SingleUpper,
                                        Mirroring::Vertical, Mirroring::Horizontal};
    ppu->setMirroring(mirror[mmc1Control & 3], cycle);
}

// ---------------------------------------------------------------- MMC3
// PRG: R6/R7 8 KB at $8000/$A000 (mode 0) or $C000/$A000 (mode 1, $8000
// then holds the second-to-last bank); the last bank stays at $E000.
// CHR: R0/R1 2 KB and R2-R5 1 KB, the halves swapped in CHR mode 1.
void Engine::mmc3Apply()
{
    if (!boardIs(4)) return;
    uint32_t prgSize = (uint32_t)prgRom.size();
    uint32_t r6 = (mmc3.reg[6] & 0x3f) * 0x2000u, r7 = (mmc3.reg[7] & 0x3f) * 0x2000u;
    uint32_t secondLast = prgSize - 0x4000;
    if (mmc3.select & 0x40) { mapPrg(0, secondLast); mapPrg(2, r6); }
    else { mapPrg(0, r6); mapPrg(2, secondLast); }
    mapPrg(1, r7);
    mapPrg(3, prgSize - 0x2000);
    if (chrRom.empty()) return;
    uint16_t page[8];
    const uint8_t* r = mmc3.reg;
    page[0] = r[0] & 0xfe; page[1] = (r[0] & 0xfe) + 1;
    page[2] = r[1] & 0xfe; page[3] = (r[1] & 0xfe) + 1;
    page[4] = r[2]; page[5] = r[3]; page[6] = r[4]; page[7] = r[5];
    int flip = (mmc3.select & 0x80) ? 4 : 0;
    if (mapper == 118)
    {
        // TxSROM: bit 7 of the banks at PPU $0000-$0FFF picks each nametable's CIRAM page
        for (int t = 0; t < 4; t++) ppu->ntPageWrite(t, (page[t ^ flip] & 0x80) ? 1 : 0, cycle);
    }
    for (int k = 0; k < 8; k++)
    {
        uint16_t p = page[k];
        if (mapper == 118) p &= 0x7f;
        // TQROM: bit 6 picks its 8 KB of CHR-RAM (after the ROM) instead of ROM
        if (mapper == 119) p = (p & 0x40) ? (uint16_t)(chrRamFrom / 0x400 + (p & 7)) : (uint16_t)(p & 0x3f);
        // one set of pages: the PPU's sprite (A) and background (B) sets get the same
        ppu->chrPageWrite(false, k ^ flip, p, cycle);
        ppu->chrPageWrite(true, k ^ flip, p, cycle);
    }
}

// The IRQ counter is clocked when the PPU address line A12 rises: once per
// drawn line (and the pre-render line) while rendering is on, at dot 260
// when sprites use $1000 and the background $0000, or dot 324 the other way.
int Engine::mmc3ClockAt() const { return lineClockAt(mmc3.nextClock); }

int Engine::lineClockAt(int nextClock) const
{
    int dot = (ppu->control() & 0x10) ? 324 : 260;
    int lineStart = nextClock == 0 ? Timing::PRERENDER : Timing::lineStart(nextClock - 1);
    return lineStart + dot / 3;
}

void Engine::mmc3Scanlines()
{
    if (!boardIs(4)) return;
    while (mmc3.nextClock <= 240)
    {
        int at = mmc3ClockAt();
        if (cycle < at) return;
        mmc3.nextClock++;
        if (!ppu->renderingOn()) continue;
        if (mmc3.irqCounter == 0 || mmc3.irqReload)
        {
            mmc3.irqCounter = mmc3.irqLatch;
            mmc3.irqReload = false;
        }
        else
            mmc3.irqCounter--;
        if (mmc3.irqCounter == 0 && mmc3.irqEnable && !mmc3.irqPending)
        {
            mmc3.irqPending = true;
            irqRaisedAt = at;
        }
    }
}

void Engine::mapperWrite(uint16_t address, uint8_t value)
{
    switch (boardNow())
    {
    case 4:
        switch (address & 0xe001)
        {
        case 0x8000: mmc3.select = value; mmc3Apply(); break;
        case 0x8001: mmc3.reg[mmc3.select & 7] = value; mmc3Apply(); break;
        case 0xa000:
            if (mapper != 118 && ppu->mirroringMode() != Mirroring::FourScreen)
                ppu->setMirroring((value & 1) ? Mirroring::Horizontal : Mirroring::Vertical, cycle);
            break;
        case 0xa001: break;                       // PRG-RAM protect: ignored (always on)
        case 0xc000: mmc3.irqLatch = value; break;
        case 0xc001: mmc3.irqCounter = 0; mmc3.irqReload = true; break;
        case 0xe000: mmc3.irqEnable = false; mmc3.irqPending = false; break;
        case 0xe001: mmc3.irqEnable = true; break;
        }
        break;
    case 1:
        // Five writes of bit 0 fill the register picked by the last one's address
        if (value & 0x80) { mmc1Shift = 0x10; mmc1Control |= 0x0c; mmc1Apply(); break; }
        {
            bool full = mmc1Shift & 1;
            mmc1Shift = (uint8_t)((mmc1Shift >> 1) | ((value & 1) << 4));
            if (!full) break;
            uint8_t v = mmc1Shift;
            mmc1Shift = 0x10;
            switch ((address >> 13) & 3)
            {
            case 0: mmc1Control = v; break;
            case 1: mmc1Chr0 = v; break;
            case 2: mmc1Chr1 = v; break;
            default: mmc1Prg = v; break;
            }
            mmc1Apply();
        }
        break;
    case 9:
        switch (address & 0xf000)
        {
        case 0xa000: mapPrg(0, (value & 0x0f) * 0x2000u); break;
        case 0xb000: case 0xc000: case 0xd000: case 0xe000:
            ppu->mmc2Write((address >> 12) - 0xb, value & 0x1f, cycle);
            break;
        case 0xf000: ppu->setMirroring((value & 1) ? Mirroring::Horizontal : Mirroring::Vertical, cycle); break;
        default: break;
        }
        break;
    case 2:
        mapPrg(0, value * 0x4000u);
        mapPrg(1, value * 0x4000u + 0x2000);
        break;
    case 3:
        if (!chrRom.empty())
        {
            unsigned banks = (unsigned)(chrRom.size() / 0x1000);
            ppu->chrBankWrite(0, (uint8_t)((value * 2u) % banks), cycle);
            ppu->chrBankWrite(1, (uint8_t)((value * 2u + 1) % banks), cycle);
        }
        break;
    case 7:
        for (int w = 0; w < 4; w++) mapPrg(w, (value & 0x0f) * 0x8000u + w * 0x2000);
        ppu->setMirroring((value & 0x10) ? Mirroring::SingleUpper : Mirroring::SingleLower, cycle);
        break;
    default:
        break;
    }
}

// ---------------------------------------------------------------- MMC5
// PRG windows from $5100 (mode) and $5114-$5117 (bank numbers). $5114-$5116
// can map PRG-RAM instead of ROM (bit 7 clear); $5117 is always ROM.
void Engine::mmc5ApplyPrg()
{
    if (!boardIs(5)) return;
    const uint8_t* r = mmc5.prgReg;   // r[1..4] = $5114-$5117
    auto bank = [&](uint8_t v) { return (uint32_t)(v & 0x7f) * 0x2000u; };
    // One 8 KB window from a register: ROM (bit 7 set) or RAM (bits 0-2: 8 KB RAM bank)
    auto map8 = [&](int w, uint8_t v, uint8_t mask, int sub) {
        if (v & 0x80) mapPrg(w, bank(v & mask) + sub * 0x2000u);
        else mapPrgRam(w, (uint32_t)((v & mask & 7) + sub) * 0x2000u);
    };
    switch (mmc5.prgMode)
    {
    case 0: { uint32_t o = bank(r[4] & 0x7c); for (int w = 0; w < 4; w++) mapPrg(w, o + w * 0x2000); break; }
    case 1:
        map8(0, r[2], 0xfe, 0); map8(1, r[2], 0xfe, 1);
        mapPrg(2, bank(r[4] & 0x7e)); mapPrg(3, bank(r[4] & 0x7e) + 0x2000);
        break;
    case 2:
        map8(0, r[2], 0xfe, 0); map8(1, r[2], 0xfe, 1);
        map8(2, r[3], 0xff, 0); mapPrg(3, bank(r[4]));
        break;
    default:
        map8(0, r[1], 0xff, 0); map8(1, r[2], 0xff, 0); map8(2, r[3], 0xff, 0); mapPrg(3, bank(r[4]));
        break;
    }
}

// CHR pages (1 KB) of set A ($5120-$5127) and set B ($5128-$512B) for the
// mode in $5101, handed to the PPU with the current cycle
void Engine::mmc5ApplyChr()
{
    if (!boardIs(5)) return;
    if (chrRom.empty()) return;
    const uint16_t* r = mmc5.chrReg;
    for (int k = 0; k < 8; k++)
    {
        uint16_t a, b;
        switch (mmc5.chrMode)
        {
        case 0: a = (uint16_t)(r[7] * 8 + k); b = (uint16_t)(r[11] * 8 + k); break;          // 8 KB
        case 1: a = (uint16_t)(r[k < 4 ? 3 : 7] * 4 + (k & 3)); b = (uint16_t)(r[11] * 4 + (k & 3)); break;
        case 2: a = (uint16_t)(r[(k >> 1) * 2 + 1] * 2 + (k & 1));                          // 2 KB
                b = (uint16_t)(r[(k & 2) ? 11 : 9] * 2 + (k & 1)); break;
        default: a = r[k]; b = r[8 + (k & 3)]; break;                                       // 1 KB
        }
        ppu->chrPageWrite(false, k, a, cycle);
        ppu->chrPageWrite(true, k, b, cycle);
    }
    ppu->chrLastSet(mmc5.lastB, cycle);
}

void Engine::mmc5Write(uint16_t address, uint8_t value)
{
    if (!boardIs(5)) return;
    if (address >= 0x5c00)
    {
        if (mmc5.exramMode != 3) { mmc5.exram[address - 0x5c00] = value; ppu->mmc5ExramWritten(); }
        return;
    }
    switch (address)
    {
    case 0x5100: mmc5.prgMode = value & 3; mmc5ApplyPrg(); break;
    case 0x5101: mmc5.chrMode = value & 3; mmc5ApplyChr(); break;
    case 0x5104:
        mmc5.exramMode = value & 3;
        ppu->mmc5ExramShown(mmc5.exramMode < 2);
        ppu->mmc5ExGrafix(mmc5.exramMode == 1, mmc5.chrUpper, cycle);
        break;
    case 0x5105:
        // Nametable slots, 2 bits each: 0 = CIRAM A, 1 = CIRAM B, 2 = ExRAM, 3 = fill
        mmc5.ntMap = value;
        ppu->mmc5NametableMap(value, cycle);
        break;
    case 0x5106: mmc5.fillTile = value; ppu->mmc5Fill(mmc5.fillTile, mmc5.fillAttr); break;
    case 0x5107: mmc5.fillAttr = value & 3; ppu->mmc5Fill(mmc5.fillTile, mmc5.fillAttr); break;
    case 0x5113:
        mmc5.prgReg[0] = value;
        wramOffset = (uint32_t)(((value & 7) * 0x2000u) % prgRam.size());
        ramCodeChanged();   // another WRAM bank: other code at $6000-$7FFF
        break;
    case 0x5114: case 0x5115: case 0x5116: case 0x5117:
        mmc5.prgReg[address - 0x5113] = value;
        mmc5ApplyPrg();
        break;
    case 0x5011: apu.pcmWrite(value, cycle); break;   // PCM (write mode)
    case 0x5130:
        mmc5.chrUpper = value & 3;
        ppu->mmc5ExGrafix(mmc5.exramMode == 1, mmc5.chrUpper, cycle);
        break;
    case 0x5203:
        // The chip compares every line with this value, so a new target
        // further down the picture still fires this frame (CV3 and others
        // chain IRQs: each handler sets up the next split); one that's
        // already passed waits for the next frame
        mmc5.irqCompare = value;
        mmc5.irqDone = value == 0 || value >= 240 || cycle >= Timing::lineStart(value) + 1;
        break;
    case 0x5204: mmc5.irqEnable = (value & 0x80) != 0; break;
    case 0x5205: mmc5.mulA = value; break;
    case 0x5206: mmc5.mulB = value; break;
    default:
        if (address >= 0x5120 && address <= 0x512b)
        {
            int k = address - 0x5120;
            mmc5.chrReg[k] = (uint16_t)(value | (mmc5.chrUpper << 8));
            mmc5.lastB = k >= 8;
            mmc5ApplyChr();
        }
        break;   // $5000-$5007/$5015 (MMC5 pulse channels), $5102/$5103 (RAM protect), $5200-$5202: ignored
    }
}

uint8_t Engine::mmc5Read(uint16_t address)
{
    if (!boardIs(5)) return 0;
    if (address >= 0x5c00) return mmc5.exramMode >= 2 ? mmc5.exram[address - 0x5c00] : 0;
    switch (address)
    {
    case 0x5204:
    {
        // bit 7: IRQ pending (reading acknowledges it), bit 6: PPU drawing the picture
        bool inFrame = ppu->renderingOn() && cycle >= Timing::lineStart(0) - 1 && cycle < Timing::lineStart(240);
        uint8_t status = (uint8_t)((mmc5.irqPending ? 0x80 : 0) | (inFrame ? 0x40 : 0));
        mmc5.irqPending = false;
        return status;
    }
    case 0x5205: return (uint8_t)(mmc5.mulA * mmc5.mulB);
    case 0x5206: return (uint8_t)((mmc5.mulA * mmc5.mulB) >> 8);
    default: return 0;
    }
}

// The scanline counter: the IRQ for compare value N comes at PPU dot 4 of
// line N (counting the first drawn line as 0), while rendering is on
void Engine::mmc5Scanline()
{
    if (!boardIs(5)) return;
    int line = mmc5.irqCompare;
    if (mmc5.irqDone || line == 0 || line >= 240) return;
    int at = Timing::lineStart(line) + 1;
    if (cycle >= at)
    {
        mmc5.irqDone = true;
        if (ppu->renderingOn())
        {
            mmc5.irqPending = true;
            irqRaisedAt = at;
        }
    }
}

void Engine::run()
{
    loadConstantData();
    int mode = 0;
    for (;;)
    {
        try
        {
            code(mode);               // RESET (or resume a loaded state); usually never returns
            mode = 0;
            for (;;)                  // games whose reset handler returns (SuperMarioBros-C style)
                tick(Timing::CYCLES_PER_FRAME);
        }
        catch (const Reset&)
        {
            inIrq = false;
            reset();                  // unwound out of the game code: start it again
            mode = 0;
        }
        catch (const BecameMain&)
        {
            inNmi = false;            // resumePc set by continueAsMain
            nmiDepth = 0;
            returnedPastFrame = false;
            nmiParked = false;
            inIrq = false;
            updateJumpCheck();
            mode = 2;
        }
        catch (const Restore&)
        {
            std::string error;        // checked in loadState already
            readState(stateToLoad, true, error);
            stateToLoad.clear();
            resumedAt = resumePc;
            mode = 2;                 // continue at resumePc
        }
    }
}

void Engine::tick(int cycles)
{
    cycle += cycles;
    if (boardIs(5)) mmc5Scanline();
    else if (boardIs(4)) mmc3Scanlines();
    else if (ext)
    {
        if (ext->wantsCpuClock) extClock(cycle - cycles, cycles);
        if (ext->wantsScanline) extScanlines();
    }
    bool wrapped = false;
    while (cycle >= Timing::CYCLES_PER_FRAME)
    {
        cycle -= Timing::CYCLES_PER_FRAME;
        endFrame();
        wrapped = true;
    }
    if (irqLine() && !i && !inIrq)
    {
        // Translated code only gets here every few instructions: run the
        // handler from the cycle the IRQ came, so its PPU writes (status
        // bar splits) land where the game timed them; the cycles already
        // run after that point are counted again afterwards.
        int late = (!wrapped && irqRaisedAt >= 0 && irqRaisedAt <= cycle) ? cycle - irqRaisedAt : 0;
        irqRaisedAt = -1;
        cycle -= late;
        irq();
        cycle += late;
    }
    irqRaisedAt = -1;
}

int Engine::nextEventCycle() const
{
    if (irqLine() && !i && !inIrq) return cycle;     // tick() takes the IRQ right away
    int at = Timing::CYCLES_PER_FRAME;               // frame end: VBlank and NMI
    if (boardIs(4) && mmc3.nextClock <= 240)
        at = std::min(at, mmc3ClockAt());
    if (ext && ext->wantsScanline && extNextClock <= 240)
        at = std::min(at, lineClockAt(extNextClock));
    if (ext && ext->wantsCpuClock)
        at = std::min(at, cycle + 4);                // a cycle counter can fire any time
    if (boardIs(5) && !mmc5.irqDone && mmc5.irqCompare > 0 && mmc5.irqCompare < 240)
        at = std::min(at, Timing::lineStart(mmc5.irqCompare) + 1);
    return at;
}

void Engine::idle(int loopCycles, bool selfLoop)
{
    if (selfLoop && inNmi && !inIrq && resumable)
    {
        nmiParked = true;    // the caller's next checkpoint (always on in NMI) continues as main
        return;
    }
    // Passes that end before the event change nothing; the pass that reaches
    // it ends on the same cycle as when ticking pass by pass.
    int left = nextEventCycle() - cycle;
    int passes = left > loopCycles ? (left + loopCycles - 1) / loopCycles : 1;
    tick(passes * loopCycles);
}

void Engine::irq()
{
    bool sc = c, sz = z, sn = n, sv = v, sd = d, si = i;
    if (interruptUsesStack) { push(0); push(0); push(getP() & ~0x10); }
    i = true;
    inIrq = true;
    // The 6502 finishes the instruction it's in (about 2 cycles on average)
    // and spends 7 cycles pushing PC and P and reading the vector before the
    // handler's first instruction. StarTropics turns rendering back on for
    // its status bar a fixed time after its IRQ: without these cycles that
    // write lands just before dot 256 of the line above the bar, the PPU
    // moves down a pixel row and the bar loses its top row (the tops of the
    // hearts and item boxes).
    tick(IRQ_LATENCY);
    code(3);
    inIrq = false;
    c = sc; z = sz; n = sn; v = sv; d = sd; i = si;
}

void Engine::endFrame()
{
    if (codeLog && codeLog->tracksData()) ppu->trackTiles();   // recorder: which tiles get drawn
    if (rgb565) ppu->render(nullptr, frame565);
    else ppu->render(frame);
    if (!ppu->tilesChanged.empty())
    {
        for (uint32_t t : ppu->tilesChanged) codeLog->tile(t, ppu->tileUse[t].kind, ppu->tileUse[t].colors);
        ppu->tilesChanged.clear();
    }
    ppu->startVBlank();
    if (ext && ext->hasAudio)
        apu.endFrame(audioSamples, [](void* m, uint32_t n) { return static_cast<Mapper*>(m)->audio(n); }, ext.get());
    else
        apu.endFrame(audioSamples);
    frames++;
    resumedAt = -1;
    if (boardIs(4)) mmc3.nextClock = 0;
    extNextClock = 0;
    if (boardIs(5))
    {
        // A new frame: the 241st line (and the NMI's vector read) acknowledge
        // MMC5's IRQ, so one left over can't come in VBlank
        mmc5.irqDone = false;
        mmc5.irqPending = false;
    }
    if (onFrame) onFrame();

    // NMI can't be masked: one that comes while the previous handler is
    // still running (a game streaming samples from its NMI, say) interrupts
    // it, as on the console. The depth limit only guards the C++ stack.
    if (ppu->nmiEnabled() && preciseNmi && resumable)
    {
        nmiPending = true;            // taken at the next checkpoint()
        updateJumpCheck();
    }
    else if (ppu->nmiEnabled() && nmiDepth < 4)
    {
        // An interrupt pushes P; the handler saves A/X/Y itself.
        bool sc = c, sz = z, sn = n, sv = v, sd = d, si = i;
        uint8_t outerBase = nmiStackBase;
        bool outerLeft = returnedPastFrame;
        nmiStackBase = registerS;
        returnedPastFrame = false;
        if (interruptUsesStack)
        {
            // Return address is not meaningful here (the interrupted C++ code
            // resumes by itself), but games that look at the stack see the
            // usual three bytes; RTI pulls them again.
            push(0); push(0); push(getP() & ~0x10);
        }
        nmiDepth++;
        inNmi = true;
        updateJumpCheck();
        i = true;                     // as on the 6502 (keeps IRQs out of the handler)
        code(1);
        nmiDepth--;
        inNmi = nmiDepth > 0;
        updateJumpCheck();
        nmiStackBase = outerBase;
        returnedPastFrame = outerLeft;
        c = sc; z = sz; n = sn; v = sv; d = sd; i = si;
    }
}

void Engine::setButtons(int pad, uint8_t value)
{
    buttons[pad & 3] = value;
}

void Engine::compare(uint8_t lhs, uint8_t rhs)
{
    c = lhs >= rhs;
    setZN((uint8_t)(lhs - rhs));
}

void Engine::bit(uint8_t value)
{
    n = (value & 0x80) != 0;
    v = (value & 0x40) != 0;
    z = (registerA & value) == 0;
}

MemoryAccess Engine::getMemory(uint16_t address)
{
    if (address < 0x2000) return MemoryAccess(*this, &ram[address & 0x7ff]);
    if (address >= 0x8000) return MemoryAccess(*this, &prgCell(address));
    if (address >= 0x6000) return MemoryAccess(*this, &wramByte(address));
    return MemoryAccess(*this, readData(address));
}

uint16_t Engine::getMemoryWord(uint8_t address)
{
    return readData(address) | (readData((uint8_t)(address + 1)) << 8);
}

uint8_t Engine::readData(uint16_t address)
{
    if (address < 0x2000) return ram[address & 0x7ff];
    if (address < 0x4000) return ppu->readRegister(address, cycle);
    if (address == 0x4015) return apu.readStatus();
    if (address == 0x4017 && zapperOn)
    {
        // Zapper: bit 3 = 0 when it sees light, bit 4 = 1 while the trigger is pulled
        bool light = ppu->lightAt(zapperX, zapperY, cycle);
        return 0x40 | (light ? 0 : 0x08) | (zapperTrigger ? 0x10 : 0);
    }
    if ((address == 0x4016 || address == 0x4017) && fourScoreOn)
    {
        // Four Score: pad, pad 3 or 4, then the signature (nesdev wiki)
        int port = address & 1;
        if (strobe) return 0x40 | (buttons[port] >> 7);
        uint32_t bitValue = (fourScoreShift[port] >> 23) & 1;
        fourScoreShift[port] = ((fourScoreShift[port] << 1) | 1) & 0xffffff;
        return (uint8_t)(0x40 | bitValue);
    }
    if (address == 0x4016 || address == 0x4017)
    {
        int pad = address & 1;
        if (strobe) return 0x40 | (buttons[pad] >> 7);
        uint8_t bitValue = shiftRegister[pad] >> 7;
        shiftRegister[pad] = (shiftRegister[pad] << 1) | 1;
        return 0x40 | bitValue;
    }
    if (address >= 0x8000) return prgByte(address);
    if (ext && address >= 0x4020)
    {
        uint8_t value;
        if (ext->cpuReadLow(address, value)) return value;
    }
    if (address >= 0x6000) return wramByte(address);
    if (boardIs(5) && address >= 0x5000) return mmc5Read(address);
    return 0;
}

void Engine::writeData(uint16_t address, uint8_t value)
{
    if (ramWatched(address)) ramCodeChanged();   // translated RAM code may have changed
    if (address < 0x2000) ram[address & 0x7ff] = value;
    else if (address < 0x4000) ppu->writeRegister(address, value, cycle);
    else if (address == 0x4014)
    {
        uint8_t page[256];
        for (int i2 = 0; i2 < 256; i2++) page[i2] = readData((value << 8) | i2);
        ppu->oamDma(page);
        tick(513);
    }
    else if (address == 0x4016)
    {
        strobe = value & 1;
        if (strobe)
        {
            shiftRegister[0] = buttons[0]; shiftRegister[1] = buttons[1];
            fourScoreShift[0] = fourScoreReport(0); fourScoreShift[1] = fourScoreReport(1);
        }
    }
    else if (address < 0x4018) apu.write(address, value);
    else if (ext) { if (address >= 0x4020) extWrite(address, value); }
    else if (address >= 0x8000)
    {
        if (prgIsRam(address)) prgCell(address) = value;   // MMC5 PRG-RAM at $8000-$DFFF
        else mapperWrite(address, value);
    }
    else if (address >= 0x6000) wramByte(address) = value;
    else if (boardIs(5) && address >= 0x5000) mmc5Write(address, value);
}

void Engine::writeData(uint16_t address, const uint8_t* data, std::size_t length)
{
    // Constant data from GameData.cpp. The PRG image from the ROM already
    // holds the same bytes; this keeps relocated (non-annotated) data working.
    for (std::size_t k = 0; k < length && address + k <= 0xffff; k++)
    {
        uint16_t at = (uint16_t)(address + k);
        if (at >= 0x8000 && !prgIsRam(at)) prgRom[prgMap[(at >> 13) & 3] + (at & 0x1fff)] = data[k];
    }
}

void Engine::pha()
{
    ram[0x100 | registerS] = registerA;
    registerS--;
}

void Engine::pla()
{
    registerS++;
    a = ram[0x100 | registerS];
}

void Engine::php()
{
    uint8_t p = (c ? 0x01 : 0) | (z ? 0x02 : 0) | (i ? 0x04 : 0) | (d ? 0x08 : 0) |
                0x30 | (v ? 0x40 : 0) | (n ? 0x80 : 0);
    ram[0x100 | registerS] = p;
    registerS--;
}

void Engine::plp()
{
    registerS++;
    uint8_t p = ram[0x100 | registerS];
    c = p & 0x01; z = p & 0x02; i = p & 0x04; d = p & 0x08; v = p & 0x40; n = p & 0x80;
}

void Engine::pushReturnIndex(int index)
{
    if (returnTop + 1 >= (int)(sizeof(returnStack) / sizeof(returnStack[0])))
    {
        std::fprintf(stderr, "fatal: JSR return stack overflow\n");
        std::exit(1);
    }
    returnStack[++returnTop] = index;
}

int Engine::popReturnIndex()
{
    if (returnTop < 0)
    {
        std::fprintf(stderr, "fatal: RTS with empty return stack (stack-manipulating code?)\n");
        std::exit(1);
    }
    return returnStack[returnTop--];
}

void Engine::continueAsMain(int pc)
{
    resumePc = pc;
    throw BecameMain{};
}

// ---------------------------------------------------------------- save states
namespace
{
const char STATE_MAGIC[8] = {'N', '2', 'C', 'S', 'T', 'A', 'T', 'E'};
const uint32_t STATE_VERSION = 11;  // 6: integer APU phases, 7: APU output high-pass, 8: MMC5 nametables, 9: mirroring per line,
                                    // 10: Mappers.cpp boards, nametable pages, 11: MMC5 extended attributes
}

void Engine::checkpoint(int pc)
{
    // Inside NMI the main program's own position is somewhere further down
    // the C++ stack and can't be resumed; wait for the handler to return.
    if (inNmi && interruptLeft()) continueAsMain(pc);   // the NMI handler left for good
    if (nmiPending && !inNmi && !inIrq)
    {
        // Precise NMI: the 6502 pushes PC and P, sets I and runs the handler;
        // its RTI comes back here (or wherever the stack says by then)
        nmiPending = false;
        updateJumpCheck();
        push16((uint16_t)pc);
        push(getP() & ~0x10);
        i = true;
        continueAsMain(readWord(0xfffa));
    }
    if (inNmi || inIrq || !suspend) return;
    suspend = false;
    updateJumpCheck();
    savedState.clear();
    writeState(savedState, pc);
    savedStateReady = true;
}

bool Engine::takeSavedState(std::vector<uint8_t>& out)
{
    if (!savedStateReady) return false;
    savedStateReady = false;
    out.swap(savedState);
    savedState.clear();
    return true;
}

void Engine::writeState(std::vector<uint8_t>& out, int pc) const
{
    static_assert(std::is_trivially_copyable<APU>::value, "APU is saved as plain data");
    StateWriter w(out);
    w.bytes(STATE_MAGIC, sizeof(STATE_MAGIC));
    w.pod(STATE_VERSION);
    w.pod(romChecksum);
    uint32_t sizes[3] = {(uint32_t)sizeof(APU), (uint32_t)sizeof(void*), (uint32_t)prgRom.size()};
    w.pod(sizes);
    int32_t pc32 = pc;
    w.pod(pc32);
    w.pod(registerA); w.pod(registerX); w.pod(registerY); w.pod(registerS);
    w.pod(c); w.pod(z); w.pod(n); w.pod(v); w.pod(d); w.pod(i); w.pod(b);
    w.bytes(ram, sizeof(ram));
    uint32_t ramSize = (uint32_t)prgRam.size();
    w.pod(ramSize);
    w.bytes(prgRam.data(), prgRam.size());
    w.pod(wramOffset);
    w.bytes(prgMap, sizeof(prgMap));
    w.pod(cycle);
    w.pod(frames);
    w.bytes(shiftRegister, sizeof(shiftRegister));
    w.pod(strobe);
    uint8_t mmc1[5] = {mmc1Shift, mmc1Control, mmc1Chr0, mmc1Chr1, mmc1Prg};
    w.pod(mmc1);
    w.pod(mmc5);
    w.pod(mmc3);
    w.pod(inIrq);
    w.bytes(&apu, sizeof(APU));
    ppu->saveState(w);
    // Mappers.cpp board registers, CHR-RAM the PPU doesn't hold
    std::string extRegs;
    if (ext)
    {
        std::ostringstream os;
        ext->saveState(os);
        extRegs = os.str();
    }
    uint32_t extLen = (uint32_t)extRegs.size();
    w.pod(extLen);
    w.bytes(extRegs.data(), extLen);
    w.pod(extNextClock);
    uint32_t chrRamLen = (uint32_t)(chrRom.size() - chrRamFrom);
    w.pod(chrRamLen);
    w.bytes(chrRom.data() + chrRamFrom, chrRamLen);
}

bool Engine::readState(const std::vector<uint8_t>& data, bool apply, std::string& error)
{
    StateReader r(data.data(), data.size());
    char magic[sizeof(STATE_MAGIC)];
    uint32_t version = 0, checksum = 0, sizes[3] = {0, 0, 0};
    r.bytes(magic, sizeof(magic));
    r.pod(version);
    if (!r.ok || std::memcmp(magic, STATE_MAGIC, sizeof(magic)) != 0) { error = "not a save state"; return false; }
    if (version != STATE_VERSION) { error = "made by another version"; return false; }
    r.pod(checksum);
    if (checksum != romChecksum && checksum != cartridgeCrc) { error = "from another game"; return false; }
    r.pod(sizes);
    if (sizes[0] != sizeof(APU) || sizes[1] != sizeof(void*) || sizes[2] != prgRom.size())
    {
        error = "made by another build";
        return false;
    }
    int32_t pc32 = 0;
    r.pod(pc32);
    // (code runs from ROM, and from RAM when the game copied it there)
    if (pc32 < 0 || pc32 > 0xffff || (pc32 >= 0x2000 && pc32 < 0x6000)) { error = "damaged"; return false; }
    if (!apply)
    {
        // Trial read of the rest: once the game code is left there's no way back
        size_t fixed = 4 + 7 + sizeof(ram) + 4 + prgRam.size() + sizeof(wramOffset) + sizeof(mmc5) + sizeof(mmc3) + 1 +
                       sizeof(prgMap) + sizeof(cycle) +
                       sizeof(frames) + sizeof(shiftRegister) + sizeof(strobe) + 5 + sizeof(APU);
        if ((size_t)(r.end - r.p) < fixed) { error = "damaged"; return false; }
        r.p += fixed;
        std::unique_ptr<PPU> scratch(new PPU(nullptr, true, Mirroring::Horizontal));
        scratch->loadState(r);
        uint32_t extLen = 0, chrRamLen = 0;
        r.pod(extLen);
        if (!r.ok || (size_t)(r.end - r.p) < extLen) { error = "damaged"; return false; }
        r.p += extLen;
        int16_t nextClock = 0;
        r.pod(nextClock);
        r.pod(chrRamLen);
        if (!r.ok || chrRamLen != chrRom.size() - chrRamFrom || (size_t)(r.end - r.p) != chrRamLen)
        {
            error = "damaged";
            return false;
        }
        return true;
    }

    resumePc = pc32;
    r.pod(registerA); r.pod(registerX); r.pod(registerY); r.pod(registerS);
    r.pod(c); r.pod(z); r.pod(n); r.pod(v); r.pod(d); r.pod(i); r.pod(b);
    r.bytes(ram, sizeof(ram));
    uint32_t ramSize = 0;
    r.pod(ramSize);
    if (ramSize != prgRam.size()) { error = "damaged"; return false; }
    r.bytes(prgRam.data(), prgRam.size());
    r.pod(wramOffset);
    if (wramOffset + 0x2000 > prgRam.size()) wramOffset = 0;
    ramCodeChanged();   // RAM is the state's now
    r.bytes(prgMap, sizeof(prgMap));
    prgRamWindows = 0;
    for (uint32_t& m : prgMap) m %= prgRom.size();
    r.pod(cycle);
    r.pod(frames);
    r.bytes(shiftRegister, sizeof(shiftRegister));
    r.pod(strobe);
    uint8_t mmc1[5];
    r.pod(mmc1);
    mmc1Shift = mmc1[0]; mmc1Control = mmc1[1]; mmc1Chr0 = mmc1[2]; mmc1Chr1 = mmc1[3]; mmc1Prg = mmc1[4];
    r.pod(mmc5);
    r.pod(mmc3);
    r.pod(inIrq);
    inIrq = false;            // a state is only taken outside interrupt handlers
    r.bytes(&apu, sizeof(APU));
    ppu->loadState(r);
    uint32_t extLen = 0, chrRamLen = 0;
    r.pod(extLen);
    std::string extRegs(extLen, '\0');
    r.bytes(&extRegs[0], extLen);
    if (ext)
    {
        std::istringstream is(extRegs);
        ext->loadState(is);
        extSync();
    }
    r.pod(extNextClock);
    r.pod(chrRamLen);
    r.bytes(chrRom.data() + chrRamFrom, chrRamLen);
    if (mapper == 5)
    {
        mmc5ApplyPrg();   // the PRG-RAM windows aren't in the state: from the registers
        ppu->mmc5Fill(mmc5.fillTile, mmc5.fillAttr);
        ppu->mmc5ExramShown(mmc5.exramMode < 2);
    }
    if (cycle < 0 || cycle >= Timing::CYCLES_PER_FRAME) cycle = 0;
    inNmi = false;
    nmiDepth = 0;
    returnedPastFrame = false;
    nmiParked = false;
    returnTop = -1;
    suspend = false;
    updateJumpCheck();
    savedStateReady = false;
    audioSamples.clear();
    if (!r.ok) { error = "damaged"; return false; }
    return true;
}

bool Engine::loadState(const std::vector<uint8_t>& data, std::string& error)
{
    if (!resumable) { error = "save states need a game built with the banked converter"; return false; }
    if (!readState(data, false, error)) return false;
    stateToLoad = data;
    throw Restore{};
}
