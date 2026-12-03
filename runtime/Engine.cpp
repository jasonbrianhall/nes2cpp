#include "Engine.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <type_traits>

#include "StateIO.hpp"

Engine::Engine(const std::vector<uint8_t>& rom)
    : a(*this, &registerA), x(*this, &registerX), y(*this, &registerY), s(*this, &registerS)
{
    if (rom.size() < 16 || std::memcmp(rom.data(), "NES\x1a", 4) != 0)
        throw std::runtime_error("not an iNES ROM");

    size_t prgSize = rom[4] * 0x4000, chrSize = rom[5] * 0x2000;
    mapper = (rom[6] >> 4) | (rom[7] & 0xf0);
    size_t offset = 16 + ((rom[6] & 0x04) ? 512 : 0);
    if (mapper != 0 && mapper != 1 && mapper != 2 && mapper != 3 && mapper != 7 && mapper != 9)
        throw std::runtime_error("unsupported mapper " + std::to_string(mapper) +
                                 " (supported: 0 NROM, 1 MMC1, 2 UxROM, 3 CNROM, 7 AxROM, 9 MMC2)");
    battery = (rom[6] & 0x02) != 0;
    if (prgSize == 0 || rom.size() < offset + prgSize + chrSize)
        throw std::runtime_error("unsupported or truncated PRG/CHR layout");

    prgRom.assign(rom.begin() + offset, rom.begin() + offset + prgSize);
    chrRom.assign(rom.begin() + offset + prgSize, rom.begin() + offset + prgSize + chrSize);

    powerOnMapping();

    Mirroring mirroring = (rom[6] & 0x08) ? Mirroring::FourScreen
                        : (rom[6] & 0x01) ? Mirroring::Vertical : Mirroring::Horizontal;
    if (mapper == 7) mirroring = Mirroring::SingleLower;
    const uint8_t* chr = chrSize ? chrRom.data() : nullptr;
    ppu.reset(new PPU(chr, chrSize == 0, mirroring));
    if (mapper == 9) ppu->setMmc2(chrRom.data(), chrRom.size());
    if ((mapper == 1 || mapper == 3) && chrSize) ppu->setBankedChr(chrRom.data(), chrRom.size());
    if (mapper == 1) mmc1Apply();      // power-on CHR banks and mirroring

    // Identifies the game in save states (CRC-32 of PRG + CHR)
    uint32_t crc = 0xffffffffu;
    for (size_t k = offset; k < offset + prgSize + chrSize; k++)
    {
        crc ^= rom[k];
        for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1)));
    }
    romChecksum = ~crc;
}

void Engine::powerOnMapping()
{
    size_t prgSize = prgRom.size();
    // NROM-128 images are mirrored at $C000.
    switch (mapper)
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
    case 9:   // MMC2: 8 KB switchable at $8000, the last three banks fixed at $A000-$FFFF
        chunkSize = 0x2000;
        mapPrg(0, 0);
        mapPrg(1, prgSize - 0x6000); mapPrg(2, prgSize - 0x4000); mapPrg(3, prgSize - 0x2000);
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
    returnTop = -1;
    powerOnMapping();
    if (mapper == 3 && !chrRom.empty()) { ppu->chrBankWrite(0, 0, cycle); ppu->chrBankWrite(1, 1, cycle); }
    if (mapper == 7) ppu->setMirroring(Mirroring::SingleLower);
    ppu->writeRegister(0x2000, 0, cycle);
    ppu->writeRegister(0x2001, 0, cycle);
    apu.write(0x4015, 0);
}

int Engine::chunkFor(uint16_t address) const
{
    // MMC2: the fixed 24 KB at $A000-$FFFF is one chunk (code runs on
    // across the 8 KB banks), numbered after the switchable banks
    if (mapper == 9 && address >= 0xa000) return (int)(prgRom.size() / 0x2000) - 3;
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
    ppu->setMirroring(mirror[mmc1Control & 3]);
}

void Engine::mapperWrite(uint16_t address, uint8_t value)
{
    switch (mapper)
    {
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
        case 0xf000: ppu->setMirroring((value & 1) ? Mirroring::Horizontal : Mirroring::Vertical); break;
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
        ppu->setMirroring((value & 0x10) ? Mirroring::SingleUpper : Mirroring::SingleLower);
        break;
    default:
        break;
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
            reset();                  // unwound out of the game code: start it again
            mode = 0;
        }
        catch (const BecameMain&)
        {
            inNmi = false;            // resumePc set by continueAsMain
            mode = 2;
        }
        catch (const Restore&)
        {
            std::string error;        // checked in loadState already
            readState(stateToLoad, true, error);
            stateToLoad.clear();
            mode = 2;                 // continue at resumePc
        }
    }
}

void Engine::tick(int cycles)
{
    cycle += cycles;
    while (cycle >= Timing::CYCLES_PER_FRAME)
    {
        cycle -= Timing::CYCLES_PER_FRAME;
        endFrame();
    }
}

void Engine::endFrame()
{
    if (rgb565) ppu->render(nullptr, frame565);
    else ppu->render(frame);
    ppu->startVBlank();
    apu.endFrame(audioSamples);
    frames++;
    if (onFrame) onFrame();

    if (ppu->nmiEnabled() && !inNmi)
    {
        // An interrupt pushes P; the handler saves A/X/Y itself.
        bool sc = c, sz = z, sn = n, sv = v, sd = d, si = i;
        nmiStackBase = registerS;
        if (interruptUsesStack)
        {
            // Return address is not meaningful here (the interrupted C++ code
            // resumes by itself), but games that look at the stack see the
            // usual three bytes; RTI pulls them again.
            push(0); push(0); push(getP() & ~0x10);
        }
        inNmi = true;
        code(1);
        inNmi = false;
        c = sc; z = sz; n = sn; v = sv; d = sd; i = si;
    }
}

void Engine::setButtons(int pad, uint8_t value)
{
    buttons[pad & 1] = value;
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
    if (address >= 0x8000) return MemoryAccess(*this, &prgRom[prgMap[(address >> 13) & 3] + (address & 0x1fff)]);
    if (address >= 0x6000) return MemoryAccess(*this, &wram[address & 0x1fff]);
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
    if (address == 0x4016 || address == 0x4017)
    {
        int pad = address & 1;
        if (strobe) return 0x40 | (buttons[pad] >> 7);
        uint8_t bitValue = shiftRegister[pad] >> 7;
        shiftRegister[pad] = (shiftRegister[pad] << 1) | 1;
        return 0x40 | bitValue;
    }
    if (address >= 0x8000) return prgByte(address);
    if (address >= 0x6000) return wram[address & 0x1fff];
    return 0;
}

void Engine::writeData(uint16_t address, uint8_t value)
{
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
        if (strobe) { shiftRegister[0] = buttons[0]; shiftRegister[1] = buttons[1]; }
    }
    else if (address < 0x4018) apu.write(address, value);
    else if (address >= 0x8000) mapperWrite(address, value);
    else if (address >= 0x6000) wram[address & 0x1fff] = value;
}

void Engine::writeData(uint16_t address, const uint8_t* data, std::size_t length)
{
    // Constant data from GameData.cpp. The PRG image from the ROM already
    // holds the same bytes; this keeps relocated (non-annotated) data working.
    for (std::size_t k = 0; k < length && address + k <= 0xffff; k++)
    {
        uint16_t at = (uint16_t)(address + k);
        if (at >= 0x8000) prgRom[prgMap[(at >> 13) & 3] + (at & 0x1fff)] = data[k];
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
const uint32_t STATE_VERSION = 3;
}

void Engine::checkpoint(int pc)
{
    // Inside NMI the main program's own position is somewhere further down
    // the C++ stack and can't be resumed; wait for the handler to return.
    if (inNmi || !suspend) return;
    suspend = false;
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
    w.bytes(wram, sizeof(wram));
    w.bytes(prgMap, sizeof(prgMap));
    w.pod(cycle);
    w.pod(frames);
    w.bytes(shiftRegister, sizeof(shiftRegister));
    w.pod(strobe);
    uint8_t mmc1[5] = {mmc1Shift, mmc1Control, mmc1Chr0, mmc1Chr1, mmc1Prg};
    w.pod(mmc1);
    w.bytes(&apu, sizeof(APU));
    ppu->saveState(w);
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
    if (checksum != romChecksum) { error = "from another game"; return false; }
    r.pod(sizes);
    if (sizes[0] != sizeof(APU) || sizes[1] != sizeof(void*) || sizes[2] != prgRom.size())
    {
        error = "made by another build";
        return false;
    }
    int32_t pc32 = 0;
    r.pod(pc32);
    if (pc32 < 0x8000 || pc32 > 0xffff) { error = "damaged"; return false; }
    if (!apply)
    {
        // Trial read of the rest: once the game code is left there's no way back
        size_t fixed = 4 + 7 + sizeof(ram) + sizeof(wram) + sizeof(prgMap) + sizeof(cycle) +
                       sizeof(frames) + sizeof(shiftRegister) + sizeof(strobe) + 5 + sizeof(APU);
        if ((size_t)(r.end - r.p) < fixed) { error = "damaged"; return false; }
        r.p += fixed;
        std::unique_ptr<PPU> scratch(new PPU(nullptr, true, Mirroring::Horizontal));
        scratch->loadState(r);
        if (!r.ok || r.p != r.end) { error = "damaged"; return false; }
        return true;
    }

    resumePc = pc32;
    r.pod(registerA); r.pod(registerX); r.pod(registerY); r.pod(registerS);
    r.pod(c); r.pod(z); r.pod(n); r.pod(v); r.pod(d); r.pod(i); r.pod(b);
    r.bytes(ram, sizeof(ram));
    r.bytes(wram, sizeof(wram));
    r.bytes(prgMap, sizeof(prgMap));
    for (uint32_t& m : prgMap) m %= prgRom.size();
    r.pod(cycle);
    r.pod(frames);
    r.bytes(shiftRegister, sizeof(shiftRegister));
    r.pod(strobe);
    uint8_t mmc1[5];
    r.pod(mmc1);
    mmc1Shift = mmc1[0]; mmc1Control = mmc1[1]; mmc1Chr0 = mmc1[2]; mmc1Chr1 = mmc1[3]; mmc1Prg = mmc1[4];
    r.bytes(&apu, sizeof(APU));
    ppu->loadState(r);
    if (cycle < 0 || cycle >= Timing::CYCLES_PER_FRAME) cycle = 0;
    inNmi = false;
    returnTop = -1;
    suspend = false;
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
