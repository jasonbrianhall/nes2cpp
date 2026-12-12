#ifndef NES2CPP_CARTRIDGE_HPP
#define NES2CPP_CARTRIDGE_HPP

// Standalone builds (make STANDALONE=1, nes2cpp build --standalone): the
// program carries no ROM file and no 6502 interpreter. The converter writes
// the cartridge as data instead (gen/GameRom.cpp): the iNES header, the PRG
// bytes that aren't translated code (tables, text, level data, pointers ...,
// each run with where it sits) and the CHR tiles. Code that ran in the code
// record is C++ now, so its bytes are left out (0 in the PRG image).
//
// If such a build reaches code that has no translation (code the record
// never reached, or code the game copies into RAM), it stops with a warning
// instead of interpreting it; see Engine::interpret in Interpreter.cpp.

#include <cstdint>

struct CartSegment
{
    uint32_t offset;           // in PRG ROM
    uint32_t size;
    const uint8_t* bytes;
};

extern const uint8_t kCartHeader[16];          // iNES header (no trainer)
extern const uint32_t kCartPrgSize, kCartChrSize;
extern const CartSegment kCartPrg[];           // PRG data runs, by offset
extern const int kCartPrgSegments;
extern const uint8_t kCartChr[];               // CHR ROM, kCartChrSize bytes (16 per tile)
// The NMI handler reads the stack (TSX): Engine::detectPreciseNmi needs the
// code bytes, so the converter works it out from the ROM instead
extern const bool kCartPreciseNmi;

#endif
