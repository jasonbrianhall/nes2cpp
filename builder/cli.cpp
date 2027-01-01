// nes2cpp command line: the same pipeline the builder GUI runs.
//
//   nes2cpp convert game.nes OUTPUT_DIR [--trace F ...] [--trace-list F] [--ini F] [--standalone]
//       what converter/banked.py does (same files, same report)
//   nes2cpp convert game.sfc OUTPUT_DIR [--trace F ...] [--trace-list F] [--opt N]
//       what snes/converter/snes2cpp.py does (same files, same report)
//   nes2cpp build game.nes [options]      convert, embed the ROM and compile
//       (nes2cpp build --help lists the options)
//   --standalone: a fully converted game, with no ROM and no 6502 interpreter
//       in the program; it stops with a warning at code that wasn't translated
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include "Converter.hpp"
#include "SnesConverter.hpp"
#include "Pipeline.hpp"
#include "Util.hpp"

using namespace nes2cpp;

static int usage()
{
    std::fprintf(stderr,
                 "usage: nes2cpp convert game.nes OUTPUT_DIR [--trace F ...] [--trace-list F] [--ini F]\n"
                 "                     [--standalone]\n"
                 "       nes2cpp convert game.sfc OUTPUT_DIR [--trace F ...] [--trace-list F] [--opt N]\n"
                 "       nes2cpp build game.nes [--name N] [--title T] [--icon F.ico] [--trace F ...]\n"
                 "                     [--no-auto-traces] [--ini F] [--target windows|native]\n"
                 "                     [--standalone] [--record-sessions] [--lto] [-o OUTPUT.exe]\n"
                 "                     [--work DIR] [-j N]\n"
                 "       nes2cpp hash game.nes      (the ROM's SHA-1 without its header)\n"
                 "--standalone: a fully converted game. The program has no ROM and no 6502\n"
                 "    interpreter: the graphics and data tables are built in (GameRom.cpp), and if\n"
                 "    the game reaches code that wasn't translated, it exits with a warning.\n"
                 "Code records are found by themselves: next to the ROM, the ones the game wrote\n"
                 "    while you played, and those in nes2cpp's traces folder that name this ROM's\n"
                 "    SHA-256. --no-auto-traces: only the --trace ones.\n"
                 "--record-sessions: the game records every session as a movie\n"
                 "    (<config>/<name>-sessions/), as starting points for tools/fuzz.py. Without\n"
                 "    it, only GAME --record FILE records.\n");
    return 2;
}

static int convertCommand(int argc, char** argv)
{
    ConvertOptions o;
    std::string opt = "1";
    std::vector<std::string> positional;
    for (int k = 2; k < argc; k++)
    {
        std::string a = argv[k];
        if (a == "--opt" && k + 1 < argc) { opt = argv[++k]; continue; }
        if (a == "--trace" && k + 1 < argc) o.traces.push_back(argv[++k]);
        else if (a == "--trace-list" && k + 1 < argc)
        {
            for (const std::string& t : readTraceList(argv[++k])) o.traces.push_back(t);
        }
        else if (a == "--ini" && k + 1 < argc) o.ini = argv[++k];
        else if (a == "--standalone") o.standalone = true;
        else if (!a.empty() && a[0] == '-') return usage();
        else positional.push_back(a);
    }
    if (positional.size() != 2) return usage();
    o.rom = positional[0];
    o.outDir = positional[1];
    try
    {
        if (isSnesRomName(o.rom))
        {
            SnesConvertOptions so;
            so.rom = o.rom;
            so.outDir = o.outDir;
            so.traces = o.traces;
            so.opt = opt;
            convertSnesRom(so, std::cout);
            return 0;
        }
        convertRom(o, std::cout);
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
    return 0;
}

static int buildCommand(int argc, char** argv)
{
    BuildOptions o;
    bool autoTraces = true;
    std::vector<std::string> extraTraces;
    for (int k = 2; k < argc; k++)
    {
        std::string a = argv[k];
        auto next = [&]() -> std::string { return k + 1 < argc ? argv[++k] : ""; };
        if (a == "--name") o.name = next();
        else if (a == "--title") o.title = next();
        else if (a == "--icon") o.icon = next();
        else if (a == "--trace") extraTraces.push_back(next());
        else if (a == "--no-auto-traces") autoTraces = false;
        else if (a == "--ini") o.ini = next();
        else if (a == "--target")
        {
            std::string t = next();
            if (t == "windows") o.target = Target::Windows;
            else if (t == "native") o.target = Target::Native;
            else return usage();
        }
        else if (a == "--lto") o.lto = true;
        else if (a == "--standalone") o.standalone = true;
        else if (a == "--record-sessions") o.recordSessions = true;
        else if (a == "-o") o.output = next();
        else if (a == "--work") o.workDir = next();
        else if (a == "-j") o.jobs = std::atoi(next().c_str());
        else if (a == "--help" || a == "-h") return usage();
        else if (!a.empty() && a[0] == '-') return usage();
        else if (o.rom.empty()) o.rom = a;
        else return usage();
    }
    if (o.rom.empty()) return usage();
    if (o.name.empty()) o.name = stem(o.rom);
    if (autoTraces)
        for (const FoundTrace& t : findTraces(o.rom, o.name, knownTracesDir(executableDir(argv[0]))))
        {
            std::printf("code record %s: %s\n", t.path.c_str(), t.from.c_str());
            o.traces.push_back(t.path);
        }
    for (auto& t : extraTraces) o.traces.push_back(t);
    if (o.ini.empty() && fileExists(withoutExtension(o.rom) + ".ini")) o.ini = withoutExtension(o.rom) + ".ini";

    Toolchain tc;
    std::string error;
    if (!findToolchain(o.target, executableDir(argv[0]), tc, error))
    {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }
    BuildCallbacks cb;
    cb.log = [](const std::string& line) {
        std::fputs(line.c_str(), stdout);
        std::fflush(stdout);
    };
    BuildResult r = buildGame(o, tc, cb);
    if (!r.ok)
    {
        std::fprintf(stderr, "%s\n", r.error.c_str());
        return 1;
    }
    std::printf("built %s\n", r.output.c_str());
    return 0;
}

int main(int argc, char** argv)
{
    if (argc < 2) return usage();
    std::string cmd = argv[1];
    if (cmd == "convert") return convertCommand(argc, argv);
    if (cmd == "build") return buildCommand(argc, argv);
    if (cmd == "hash" && argc == 3)
    {
        std::string h = romHash(argv[2]);
        if (h.empty()) return 1;
        std::printf("%s\n", h.c_str());
        return 0;
    }
    return usage();
}
