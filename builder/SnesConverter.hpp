// The static converter for SNES ROMs (LoROM, HiROM and ExHiROM, no
// enhancement chips): a C++ port of snes/converter/snes2cpp.py (with
// emit65816.py and ramcode65816.py) that writes the same files, byte for
// byte, so the builder needs no Python. See snes2cpp.py for how it finds the
// code; keep the two in step (tools: snes/tools/check_port.py compares them).
#pragma once
#include <cstdint>
#include <ostream>
#include <string>
#include <vector>

#include "Converter.hpp"   // ConvertError

namespace nes2cpp
{

struct SnesConvertOptions
{
    std::string rom;                  // the .sfc / .smc file
    std::string outDir;               // gen/: SnesGame.cpp, SnesBank*.cpp, SnesRam*.cpp
    std::vector<std::string> traces;  // code records (missing files are skipped)
    std::string opt = "1";            // GCC optimization level of the generated code ("build": none)
};

struct SnesConvertResult
{
    std::string title, mapping;
    long instructions = 0;            // translated (ROM and RAM)
    int functions = 0;                // ROM functions written
    int ramPieces = 0;                // pieces of code in RAM translated
    long traced = 0;                  // entry points from code records
};

// Writes the files into outDir and the report snes2cpp.py prints to log.
// Throws ConvertError (not a SNES ROM, an enhancement chip other than the DSP-1, S-DD1, Cx4, Super FX and SA-1, ...).
SnesConvertResult convertSnesRom(const SnesConvertOptions& options, std::ostream& log);

struct SnesRomInfo
{
    bool ok = false;
    std::string error;
    std::string title, mapping;       // mapping: LoROM, HiROM, ExHiROM
    bool fast = false;
    int romKB = 0, sramKB = 0;
    int chipset = 0;
    std::string chip;                 // "" (none), "DSP-1", "S-DD1", "Cx4", "Super FX", "SA-1", or what the other chip is
    bool supported = false;           // no enhancement chip, the DSP-1, the S-DD1, the Cx4, the Super FX or the SA-1
};

SnesRomInfo readSnesRomInfo(const std::string& rom);
// .sfc / .smc (any case)
bool isSnesRomName(const std::string& path);
// The ROM after a copier header (what the SHA-256 in code records is of)
bool readSnesRom(const std::string& path, std::vector<uint8_t>& data);

}  // namespace nes2cpp
