#ifndef NES2CPP_GAME_HPP
#define NES2CPP_GAME_HPP

// Included by the generated Game.cpp / GameData.cpp.
#include "GameConstants.hpp"
#include "Engine.hpp"

#define M(addr) getMemory(addr)
#define W(addr) getMemoryWord(addr)
#define HIBYTE(v) (static_cast<uint8_t>(((v) >> 8) & 0xff))
#define LOBYTE(v) (static_cast<uint8_t>((v) & 0xff))
#define TICK(cycles) tick(cycles)
// Jump inside a chunk; stops there first if a save state was asked for
#define JUMP(pc, label) do { if (jumpCheck) checkpoint(pc); goto label; } while (0)

#endif
