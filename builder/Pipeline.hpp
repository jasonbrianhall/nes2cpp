// The build pipeline the builder GUI and `nes2cpp build` run, without make or
// Python: convert the ROM (Converter.cpp), embed it, add the Windows version
// information and icon, compile (each file on its own, kept in an object
// cache, or everything at once with LTO) and link.
#pragma once
#include <functional>
#include <string>
#include <vector>

#include "Converter.hpp"
#include "SnesConverter.hpp"

namespace nes2cpp
{

enum class Target { Native, Windows };

struct BuildOptions
{
    std::string rom;                  // the .nes file
    std::string name;                 // program name (file name; default: the ROM's)
    std::string title;                // window title (default: name)
    std::string icon;                 // .ico (Windows; optional)
    std::string ini;                  // [code] annotations (optional)
    std::vector<std::string> traces;  // code records to use
    std::string output;               // the program to write (default: next to the ROM)
    std::string workDir;              // generated files (default: in the user's cache folder)
#ifdef _WIN32
    Target target = Target::Windows;
#else
    Target target = Target::Native;
#endif
    bool lto = false;                 // one-go build with link-time optimization (slower)
    // A fully converted game: no ROM and no 6502 interpreter in the program
    // (the converter's GameRom.cpp has the data); it exits with a warning if
    // it reaches code that wasn't translated
    bool standalone = false;
    // Record every play session as a movie (<config>/<name>-sessions/), as
    // starting points for tools/fuzz.py. Off: only --record records
    bool recordSessions = false;
    int jobs = 0;                     // parallel compiles (0: number of CPUs, fewer if memory is short)
};

struct Toolchain
{
    std::string repo;                 // folder with runtime/ (the nes2cpp sources)
    std::vector<std::string> cxx;     // compiler command
    std::string windres;              // Windows resource compiler (Windows target)
    std::vector<std::string> cflags;  // SDL2
    std::vector<std::string> ldflags; // platform link flags
    std::vector<std::string> libs;    // SDL2 and system libraries
    std::string binDir;               // put first on PATH (bundled MinGW)
    std::string description;          // e.g. "x86_64-w64-mingw32-g++ 13 (static SDL2 2.30.10)"
    Target target = Target::Native;
};

struct BuildCallbacks
{
    std::function<void(const std::string&)> log;                       // text, ends in '\n'
    std::function<void(int done, int total, const std::string&)> progress;
    std::function<bool()> cancelled;
};

struct BuildResult
{
    bool ok = false;
    std::string output;               // the program written
    std::string error;
    ConvertResult convert;
    int compiled = 0, cached = 0;     // object files compiled / taken from the cache
};

struct RomInfo
{
    bool ok = false;
    std::string error;
    int mapper = 0, prgKB = 0, chrKB = 0;
    bool battery = false, supported = false;
    std::string mapperName;
    // SNES ROMs (.sfc / .smc): snes2cpp's path (snes/), with these filled in
    bool snes = false;
    std::string snesTitle, snesMapping;   // LoROM, HiROM, ExHiROM
    int romKB = 0, sramKB = 0, chipset = 0;
    std::string snesChip;                 // "" (none), the chip's name ("DSP-1", "SPC7110", ...), or what the other chip is
    bool fast = false;
};

// Looks for a compiler, SDL2 and the nes2cpp sources for this target
bool findToolchain(Target target, const std::string& exeDir, Toolchain& tc, std::string& error);
BuildResult buildGame(const BuildOptions& options, const Toolchain& tc, const BuildCallbacks& callbacks);
// The code recorder (make trace's program, tools/tracer/Recorder.cpp): the ROM on
// the runtime with everything interpreted and logged. Written to recorderPath();
// uses the ROM, name and target of options. Also what tools/fuzz.py runs.
BuildResult buildRecorder(const BuildOptions& options, const Toolchain& tc, const BuildCallbacks& callbacks);
// Where a build keeps its generated files and convert.log (options.workDir if set)
std::string workDirectory(const BuildOptions& options);
std::string recorderPath(const BuildOptions& options, Target target);
// Python 3 for tools/fuzz.py and tools/trace2asm.py: the command (python3,
// python or py -3) and its version, or false if there is none
bool findPython(std::vector<std::string>& command, std::string& version);

RomInfo readRomInfo(const std::string& rom);
std::string romHash(const std::string& rom);           // SHA-1 after the iNES (SNES: copier) header ("" if unreadable)
std::string romSha256(const std::string& rom);         // SHA-256 after the iNES (SNES: copier) header ("" if unreadable)
// The ROM a code record is for: "# rom sha256 HEX" in its header ("" if it doesn't say)
std::string traceRomSha256(const std::string& trace);
std::string binName(const std::string& name);          // file-safe name, as the Makefile's BIN_NAME
// Where a converted game keeps its settings and the code it had to interpret
// (same rule as dataDirectory() in runtime/main.cpp)
std::string dataDirectory();
std::string playTracePath(const std::string& name);    // <data dir>/<bin name>.trace (may not exist)
std::string fuzzTracePath(const std::string& name);    // <data dir>/<bin name>.fuzz.trace (tools/fuzz.py)
// "Super Mario Bros. (JU) (PRG0) [!]" -> "Super Mario Bros." (the builder's default name)
std::string cleanTitle(const std::string& stemName);
// The file names (without .trace) the ROM's game may have recorded under in the data
// directory: the game names its record after its program file, and that is the
// program name given, the ROM's file name (make's default) or the cleaned-up title
// (the builder's default). The program name given comes first.
std::vector<std::string> playedTraceNames(const std::string& rom, const std::string& name);
struct FoundTrace
{
    std::string path;
    std::string from;     // e.g. "next to the ROM", "played as Foo (found automatically)"
};
// The ROM's code records: game.trace next to the ROM, the played and fuzzed
// records under any of playedTraceNames(), and every record in the data
// directory that names this ROM's SHA-256 whatever it's called. A record
// that names another ROM is never taken.
// knownDir (knownTracesDir(), or empty): also the records that come with nes2cpp,
// but only those that name this ROM's SHA-256; one that doesn't say is left out.
// (romSha: romSha256(rom), if the caller has it already)
std::vector<FoundTrace> findTraces(const std::string& rom, const std::string& name, const std::string& knownDir,
                                   const std::string& romSha = std::string());
std::string knownTracesDir(const std::string& exeDir);  // traces/ in the nes2cpp sources, empty if there is none
std::vector<std::string> readTraceList(const std::string& listFile);  // tools/playtraces.py format
// distinct "C chunk address" lines (SNES records: ROM entry points and pieces of code in RAM)
long countTraceInstructions(const std::string& trace);
std::string userCacheDir();                             // objects and generated files
std::string executableDir(const char* argv0);
std::string defaultOutput(const BuildOptions& options);

// Runs a program and collects what it prints (stdout and stderr). No console
// window appears on Windows. Returns the exit code, or -1 if it didn't start.
int runProcess(const std::vector<std::string>& args, std::string& output);

}  // namespace nes2cpp
