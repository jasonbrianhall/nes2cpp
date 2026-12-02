#ifndef NES2CPP_ENGINE_HPP
#define NES2CPP_ENGINE_HPP

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "APU.hpp"
#include "MemoryAccess.hpp"
#include "PPU.hpp"
#include "GameDataPointers.hpp"   // generated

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

    explicit Engine(const std::vector<uint8_t>& rom);

    void run();                                   // does not return until Quit
    void setButtons(int pad, uint8_t buttons);    // bit order: A B Select Start Up Down Left Right
    const uint32_t* frameBuffer() const { return frame; }
    std::vector<int16_t>& audio() { return audioSamples; }
    std::function<void()> onFrame;
    uint64_t frameCount() const { return frames; }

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

    void code(int mode);          // generated: Game.cpp
    void loadConstantData();      // generated: GameData.cpp

private:
    uint8_t ram[0x800] = {0};
    uint8_t prg[0x8000] = {0};
    std::unique_ptr<PPU> ppu;
    APU apu;
    uint32_t frame[256 * 240] = {0};
    std::vector<int16_t> audioSamples;

    int returnStack[1024];
    int returnTop = -1;

    int cycle = 0;
    uint64_t frames = 0;
    bool inNmi = false;

    uint8_t buttons[2] = {0, 0};
    uint8_t shiftRegister[2] = {0, 0};
    bool strobe = false;

    void endFrame();
};

#endif
