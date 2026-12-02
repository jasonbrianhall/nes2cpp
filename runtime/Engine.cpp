#include "Engine.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>

Engine::Engine(const std::vector<uint8_t>& rom)
    : a(*this, &registerA), x(*this, &registerX), y(*this, &registerY), s(*this, &registerS)
{
    if (rom.size() < 16 || std::memcmp(rom.data(), "NES\x1a", 4) != 0)
        throw std::runtime_error("not an iNES ROM");

    size_t prgSize = rom[4] * 0x4000, chrSize = rom[5] * 0x2000;
    mapper = (rom[6] >> 4) | (rom[7] & 0xf0);
    size_t offset = 16 + ((rom[6] & 0x04) ? 512 : 0);
    if (mapper != 0 && mapper != 2 && mapper != 3 && mapper != 7)
        throw std::runtime_error("unsupported mapper " + std::to_string(mapper) +
                                 " (supported: 0 NROM, 2 UxROM, 3 CNROM, 7 AxROM)");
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
}

void Engine::powerOnMapping()
{
    size_t prgSize = prgRom.size();
    // NROM-128 images are mirrored at $C000.
    switch (mapper)
    {
    case 2:   // UxROM: 16 KB switchable at $8000, last bank fixed at $C000
        chunkSize = 0x4000;
        mapPrg(0, 0); mapPrg(1, 0x2000);
        mapPrg(2, prgSize - 0x4000); mapPrg(3, prgSize - 0x2000);
        break;
    case 7:   // AxROM: 32 KB switchable, bank 0 at power-on
        chunkSize = 0x8000;
        for (int w = 0; w < 4; w++) mapPrg(w, w * 0x2000);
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
    if (mapper == 3 && !chrRom.empty()) ppu->setChr(chrRom.data());
    if (mapper == 7) ppu->setMirroring(Mirroring::SingleLower);
    ppu->writeRegister(0x2000, 0, cycle);
    ppu->writeRegister(0x2001, 0, cycle);
    apu.write(0x4015, 0);
}

int Engine::chunkFor(uint16_t address) const
{
    return (int)(prgMap[(address >> 13) & 3] / chunkSize);
}

int Engine::unknownCode(int chunkIndex, int pc)
{
    std::fprintf(stderr,
        "fatal: no translated code for $%04X in PRG chunk %d (bank switched to it at run time).\n"
        "Record it with 'make trace ROM=...' (play the part of the game that crashed),\n"
        "or add it to the game's .ini under [code] as  %d:$%04X\n",
        pc & 0xffff, chunkIndex, chunkIndex, pc & 0xffff);
    std::exit(1);
}

void Engine::mapperWrite(uint16_t address, uint8_t value)
{
    (void)address;
    switch (mapper)
    {
    case 2:
        mapPrg(0, value * 0x4000u);
        mapPrg(1, value * 0x4000u + 0x2000);
        break;
    case 3:
        if (!chrRom.empty())
            ppu->setChr(&chrRom[(value * 0x2000u) % chrRom.size()]);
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
    for (;;)
    {
        try
        {
            code(0);                  // RESET; usually never returns
            for (;;)                  // games whose reset handler returns (SuperMarioBros-C style)
                tick(Timing::CYCLES_PER_FRAME);
        }
        catch (const Reset&)
        {
            reset();                  // unwound out of the game code: start it again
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
