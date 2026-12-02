#include "Engine.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

Engine::Engine(const std::vector<uint8_t>& rom)
    : a(*this, &registerA), x(*this, &registerX), y(*this, &registerY), s(*this, &registerS)
{
    if (rom.size() < 16 || std::memcmp(rom.data(), "NES\x1a", 4) != 0)
        throw std::runtime_error("not an iNES ROM");

    size_t prgSize = rom[4] * 0x4000, chrSize = rom[5] * 0x2000;
    int mapper = (rom[6] >> 4) | (rom[7] & 0xf0);
    size_t offset = 16 + ((rom[6] & 0x04) ? 512 : 0);
    if (mapper != 0)
        std::fprintf(stderr, "warning: mapper %d; only NROM (mapper 0) is supported\n", mapper);
    if (prgSize == 0 || prgSize > 0x8000 || rom.size() < offset + prgSize + chrSize)
        throw std::runtime_error("unsupported or truncated PRG/CHR layout");

    // PRG-ROM at $8000 (16 KB images are mirrored at $C000)
    std::memcpy(prg, &rom[offset], prgSize);
    if (prgSize == 0x4000)
        std::memcpy(prg + 0x4000, &rom[offset], 0x4000);

    Mirroring mirroring = (rom[6] & 0x08) ? Mirroring::FourScreen
                        : (rom[6] & 0x01) ? Mirroring::Vertical : Mirroring::Horizontal;
    const uint8_t* chr = chrSize ? &rom[offset + prgSize] : nullptr;
    ppu.reset(new PPU(chr, chrSize == 0, mirroring));
}

void Engine::run()
{
    loadConstantData();
    code(0);                  // RESET; usually never returns
    for (;;)                  // games whose reset handler returns (SuperMarioBros-C style)
        tick(Timing::CYCLES_PER_FRAME);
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
    ppu->render(frame);
    ppu->startVBlank();
    apu.endFrame(audioSamples);
    frames++;
    if (onFrame) onFrame();

    if (ppu->nmiEnabled() && !inNmi)
    {
        // An interrupt pushes P; the handler saves A/X/Y itself.
        bool sc = c, sz = z, sn = n, sv = v, sd = d, si = i;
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
    if (address >= 0x8000) return MemoryAccess(*this, &prg[address - 0x8000]);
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
    if (address == 0x4016 || address == 0x4017)
    {
        int pad = address & 1;
        if (strobe) return 0x40 | (buttons[pad] >> 7);
        uint8_t bitValue = shiftRegister[pad] >> 7;
        shiftRegister[pad] = (shiftRegister[pad] << 1) | 1;
        return 0x40 | bitValue;
    }
    if (address >= 0x8000) return prg[address - 0x8000];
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
    else if (address >= 0x8000)
        ; // writes to ROM are mapper registers on bigger carts; ignored for NROM
}

void Engine::writeData(uint16_t address, const uint8_t* data, std::size_t length)
{
    // Constant data from GameData.cpp. The PRG image from the ROM already
    // holds the same bytes; this keeps relocated (non-annotated) data working.
    for (std::size_t k = 0; k < length && address + k <= 0xffff; k++)
    {
        uint16_t at = (uint16_t)(address + k);
        if (at >= 0x8000) prg[at - 0x8000] = data[k];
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
