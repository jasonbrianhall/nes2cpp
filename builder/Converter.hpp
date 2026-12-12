// The static converter for NES ROMs (mappers 0-5, 7, 9, 118, 119 and the
// boards in runtime/Mappers.cpp): a C++
// port of converter/banked.py that writes the same files, so the builder
// needs no Python. See banked.py for how it finds the code.
#pragma once
#include <ostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace nes2cpp
{

struct ConvertOptions
{
    std::string rom;                  // the .nes file
    std::string outDir;               // gen/: Game.cpp, GameChunk<N>.cpp, ...
    std::vector<std::string> traces;  // code records (missing files are skipped)
    std::string ini;                  // [code] entries (optional)
    // Also write GameRom.cpp: the cartridge as data, for a build with no ROM
    // file and no 6502 interpreter (runtime/Cartridge.hpp)
    bool standalone = false;
};

struct ConvertResult
{
    int mapper = 0;
    int chunks = 0;                   // PRG chunks the ROM has
    int chunksWritten = 0;            // chunk functions written
    long instructions = 0;            // translated
    long traced = 0;                  // instructions in the code records
    int unresolved = 0;               // run-time bank targets the records never reached
    long dataBytes = -1;              // standalone: PRG bytes kept in GameRom.cpp
    int tiles = 0;                    // standalone: CHR tiles in it
};

struct ConvertError : std::runtime_error
{
    using std::runtime_error::runtime_error;
};

// Writes the files into outDir and the same report banked.py prints to log.
// Throws ConvertError (not an iNES ROM, unsupported mapper, ...).
ConvertResult convertRom(const ConvertOptions& options, std::ostream& log);

// Mappers convertRom (and the runtime) can do, and a short name for one
bool converterSupports(int mapper);
const char* mapperName(int mapper);

}  // namespace nes2cpp
