// nes2cpp runtime host.
//
// Desktop: SDL2 window + renderer.
// MS-DOS (DJGPP): SDL3's DOS port through WarpNES's SDL2 compat header; the
// frame goes straight to the VESA/VGA screen via DOSVideo.cpp.
//
// Menus as in WarpNES (SDLGui): Esc opens them and pauses the game. Key and
// joystick bindings and the display mode are kept in <program>.cfg.
//
// Save states: F5-F8 save to slot 1-4, Ctrl+F5-F8 load. Settings and states
// go in ~/.config/nes2cpp/ (<program>.cfg, <program>1.sav ... 4.sav); on DOS
// they stay next to the EXE (GAME.CFG, GAME1.SAV ...).
// Battery-backed games keep their cartridge RAM in <program>.sav (GAME.SAV),
// 8 KB raw, the same format as other emulators.
//
//   GAME [--scale N] [--mute] [--no-resume]
//                              (--no-resume: start from power-on, not where the last
//                              session left off; quitting still saves as usual)
//   GAME --headless FRAMES out.ppm [--press F1-F2:BUTTONS ...]
//        [--save-state FRAME:file] [--load-state file] [--wav sound.wav]
//        [--save-every N]       (with --save-state: one every N frames from FRAME on,
//                                to file.<frame>; tools/fuzz.py's starting points)
//   GAME --movie run.fm2       (also with --headless: FRAMES 0 = the movie's length;
//                              a replay logs the code it had to interpret, like play)
//   GAME --record run.fm2      (record the session to this file; every session is
//                              recorded anyway, to <config>/<game>-sessions/, unless
//                              built with NES2CPP_NO_SESSIONS)
//
// SNES games (SNES2CPP) take the same options; their movies are .snesmovie
// files (Movie.hpp), and --press also knows X, Y, L and R. A --headless run
// with no output file (--headless N --shot ... --hash) is snes2cpp's test run
// (SnesTests.cpp) instead. --interpret, or NES2CPP_TRACE set (make fuzz's
// runs), runs every instruction on the interpreter, so all the code it runs
// is logged.
//
// NES2CPP_NO_SESSIONS: don't record every session to <config>/<game>-sessions/
// (only --record records). The builder sets it unless "Record every session"
// is on: the sessions are only useful as starting points for tools/fuzz.py.
//
// Standalone builds (NES2CPP_STANDALONE: make STANDALONE=1, nes2cpp build
// --standalone) have no ROM embedded and no 6502 interpreter: the cartridge
// comes from the converter's GameRom.cpp (see Cartridge.hpp), and reaching
// code with no translation stops the game with a warning. Every session is
// recorded (<config>/<game>-sessions/), so a normal build can replay it with
// --movie and log the code it ran for the next build.

#include <SDL2/SDL.h>
#ifdef __DJGPP__
#include <SDL3/SDL_main.h>
#include <crt0.h>
#include "DOSVideo.hpp"
// DJGPP's default stack is 256 KB; leave room for the generated code and SDL
unsigned _stklen = 1024 * 1024;
#endif

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <ctime>
#include <fstream>
#include <memory>
#include <iterator>
#include <string>
#include <vector>
#include <sys/stat.h>
#ifndef __DJGPP__
#include <dirent.h>
#endif
#ifdef _WIN32
#include <direct.h>
#endif

#ifdef SNES2CPP
// SNES games (snes2cpp): the same front end around SnesEngine (SnesHost.hpp)
#include "SnesHost.hpp"
#include "SnesStats.hpp"
extern const SnesEngine::BankFn kSnesBanks[256];
extern const unsigned long kSnesTranslated;
extern const SnesEngine::RamNative kSnesRam;
int snesHeadlessMain(int argc, char** argv);   // SnesTests.cpp: --headless runs
#else
#include "Engine.hpp"
#include "Interpreter.hpp"
#endif
#include "Movie.hpp"
#include "SDLGui.hpp"
#include "SDLInput.hpp"
#include "Rewind.hpp"
#include "PngWriter.hpp"
#include "SimpleINI.hpp"
#ifndef __DJGPP__
#include "XBRZScaler.hpp"
#include "CrtMask.hpp"
#endif

// rom_data.cpp (generated from the ROM at build time)
#ifdef NES2CPP_STANDALONE
#include "Cartridge.hpp"
#else
extern const unsigned char kEmbeddedRom[];
extern const unsigned long kEmbeddedRomSize;
#endif
extern const char kGameTitle[];
extern const char kRomName[];       // the ROM's file name (kGameTitle can be any TITLE)
extern const char kRomSha256[];     // SHA-256 of the ROM after its iNES header (Sha256.hpp romSha256)

#ifdef SNES2CPP
// (SnesHostEngine::setButtons()'s layout)
enum Button : uint16_t { BTN_A = 0x8000, BTN_B = 0x4000, BTN_SELECT = 0x2000, BTN_START = 0x1000,
                         BTN_UP = 0x0800, BTN_DOWN = 0x0400, BTN_LEFT = 0x0200, BTN_RIGHT = 0x0100,
                         BTN_X = 0x0080, BTN_Y = 0x0040, BTN_L = 0x0020, BTN_R = 0x0010 };
#else
enum Button : uint8_t { BTN_A = 0x80, BTN_B = 0x40, BTN_SELECT = 0x20, BTN_START = 0x10,
                        BTN_UP = 0x08, BTN_DOWN = 0x04, BTN_LEFT = 0x02, BTN_RIGHT = 0x01 };
#endif

static const int SAMPLE_RATE = 44100;
#ifdef SNES2CPP
static const int AUDIO_CHANNELS = 2;      // the SNES's stereo
typedef uint16_t PadBits;                 // a pad's buttons, first one in the top bit (SDLInput's order)
// Players 3 and 4 come through the Super Multitap ([input] multitap)
#define FOUR_PLAYER_KEY "multitap"
#define FOUR_PLAYER_NAME "the Multitap"
#else
static const int AUDIO_CHANNELS = 1;
typedef uint8_t PadBits;
#define FOUR_PLAYER_KEY "four_score"
#define FOUR_PLAYER_NAME "the Four Score"
#endif


static bool tryReadFile(const std::string& path, std::vector<uint8_t>& out)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), {});
    return true;
}

static bool writeFile(const std::string& path, const std::vector<uint8_t>& data)
{
    // write a temporary file first, so a failed write keeps the old state
    std::string tmp = path + "~";
#ifdef __DJGPP__
    tmp = path.substr(0, path.size() - 1) + "_";   // GAME1.SAV -> GAME1.SA_
#endif
    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) return false;
    bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
    ok = (std::fclose(f) == 0) && ok;
    if (ok)
    {
        std::remove(path.c_str());     // rename() won't replace a file on DOS/Windows
        ok = std::rename(tmp.c_str(), path.c_str()) == 0;
    }
    if (!ok) std::remove(tmp.c_str());
    return ok;
}

// ---------------------------------------------------------------- file places
// Drop a program extension (.exe on Windows/DOS). Only that one: names such
// as "Super_Mario_Bros._3_U_PRG1_" have dots that belong to the name.
static std::string dropExe(const std::string& p)
{
    size_t slash = p.find_last_of("/\\");
    size_t start = slash == std::string::npos ? 0 : slash + 1;
    if (p.size() >= start + 5)
    {
        std::string ext = p.substr(p.size() - 4);
        for (auto& ch : ext) ch = (char)std::tolower((unsigned char)ch);
        if (ext == ".exe") return p.substr(0, p.size() - 4);
    }
    return p;
}

// The program's name without directory or .exe ("build/popeye/popeye" -> "popeye")
static std::string programName(const char* argv0)
{
    std::string p = argv0 && *argv0 ? argv0 : "game";
    size_t slash = p.find_last_of("/\\");
    if (slash != std::string::npos) p = p.substr(slash + 1);
    p = dropExe(p);
    return p.empty() ? "game" : p;
}

// The program's path without extension (old place of the settings file)
static std::string programStem(const char* argv0)
{
    return dropExe(argv0 && *argv0 ? argv0 : "game");
}

static bool makeDir(const std::string& path)
{
#ifdef _WIN32
    return _mkdir(path.c_str()) == 0 || errno == EEXIST;
#else
    return mkdir(path.c_str(), 0755) == 0 || errno == EEXIST;
#endif
}

// Where settings and save states go, ending in a separator.
// DOS: next to the program. Elsewhere: $XDG_CONFIG_HOME/nes2cpp or
// ~/.config/nes2cpp (%APPDATA%\nes2cpp on Windows without HOME), made if missing.
static std::string dataDirectory(const char* argv0)
{
#ifdef __DJGPP__
    std::string stem = programStem(argv0);
    size_t slash = stem.find_last_of("/\\");
    return slash == std::string::npos ? std::string() : stem.substr(0, slash + 1);
#else
    std::string base;
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    const char* home = std::getenv("HOME");
    if (xdg && *xdg) base = xdg;
    else if (home && *home) base = std::string(home) + "/.config";
#ifdef _WIN32
    else if (const char* appData = std::getenv("APPDATA")) base = appData;
#endif
    if (base.empty())
    {
        // nowhere better: next to the program, as before
        std::string stem = programStem(argv0);
        size_t slash = stem.find_last_of("/\\");
        return slash == std::string::npos ? std::string() : stem.substr(0, slash + 1);
    }
    makeDir(base);
    std::string dir = base + "/nes2cpp";
    if (!makeDir(dir)) return std::string();
    return dir + "/";
#endif
}

// Save state file for slot 1-4: <dir><program><slot>.sav; DOS keeps it 8.3
// (GAME1.SAV, POPEYE_A -> POPEYE_1.SAV)
static std::string statePath(const std::string& dir, const std::string& name, int slot)
{
#ifdef __DJGPP__
    std::string base = name.substr(0, 7);
    for (auto& ch : base) ch = (char)std::toupper((unsigned char)ch);
    return dir + base + std::to_string(slot) + ".SAV";
#else
    return dir + name + std::to_string(slot) + ".sav";
#endif
}

// Battery RAM file: <dir><program>.sav (DOS: first 8 characters, GAME.SAV);
// SNES games: <program>.srm, as SNES emulators call it
static std::string batteryPath(const std::string& dir, const std::string& name)
{
#ifdef SNES2CPP
    return dir + name + ".srm";
#elif defined(__DJGPP__)
    std::string base = name.substr(0, 8);
    for (auto& ch : base) ch = (char)std::toupper((unsigned char)ch);
    return dir + base + ".SAV";
#else
    return dir + name + ".sav";
#endif
}

// Code the game interpreted (no translation): <dir><program>.trace (DOS: GAME.TRC)
static std::string playTracePath(const std::string& dir, const std::string& name)
{
#ifdef __DJGPP__
    std::string base = name.substr(0, 8);
    for (auto& ch : base) ch = (char)std::toupper((unsigned char)ch);
    return dir + base + ".TRC";
#else
    return dir + name + ".trace";
#endif
}

// This session's movie: <dir><program>-sessions/<date>-<time>.fm2 (SNES
// games: .snesmovie), one per session, for --movie and tools/fuzz.py. (Not
// on DOS: no disk writes nobody asked for there; --record still records. Nor
// with NES2CPP_NO_SESSIONS.)
#if !defined(__DJGPP__) && !defined(NES2CPP_NO_SESSIONS)
static std::string sessionMoviePath(const std::string& dir, const std::string& name)
{
    std::string folder = dir + name + "-sessions";
    if (!makeDir(folder)) return std::string();
    const std::string ext = Movie::extension();
    char stamp[32], old[32];
    std::time_t now = std::time(nullptr), monthAgo = now - 30 * 24 * 3600;
    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", std::localtime(&now));
    std::strftime(old, sizeof(old), "%Y%m%d-%H%M%S", std::localtime(&monthAgo));
    // Sessions are kept for 30 days (make fuzz uses them but leaves them):
    // the names are their start times, so older ones go
    if (DIR* d = opendir(folder.c_str()))
    {
        std::vector<std::string> expired;
        while (dirent* e = readdir(d))
        {
            std::string f = e->d_name;
            if (f.size() == 15 + ext.size() && f.compare(15, ext.size(), ext) == 0 && f.compare(0, 15, old) < 0)
                expired.push_back(folder + "/" + f);
        }
        closedir(d);
        for (const auto& f : expired) std::remove(f.c_str());
    }
    return folder + "/" + stamp + ext;
}
#endif

// The recording up to a save state, kept next to it: <dir><program><slot>.fm2
// (SNES games: .snesmovie)
static std::string stateMoviePath(const std::string& dir, const std::string& name, int slot)
{
    std::string p = statePath(dir, name, slot);
    return p.substr(0, p.size() - 4) + (p.compare(p.size() - 4, 4, ".SAV") == 0 ? ".FM2" : Movie::extension());
}

static void writePPM(const char* path, const uint32_t* fb)
{
    FILE* f = std::fopen(path, "wb");
    if (!f) return;
    std::fprintf(f, "P6\n256 240\n255\n");
    for (int k = 0; k < 256 * 240; k++)
    {
        uint8_t rgb[3] = {(uint8_t)(fb[k] >> 16), (uint8_t)(fb[k] >> 8), (uint8_t)fb[k]};
        std::fwrite(rgb, 1, 3, f);
    }
    std::fclose(f);
}

// "START" or "RIGHT+A" (SNES games: X, Y, L and R too)
static PadBits parseButtons(const std::string& s)
{
    PadBits b = 0;
    size_t start = 0;
    for (;;)
    {
        size_t end = s.find('+', start);
        std::string name = s.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (name == "A") b |= BTN_A;
        else if (name == "B") b |= BTN_B;
        else if (name == "SELECT") b |= BTN_SELECT;
        else if (name == "START") b |= BTN_START;
        else if (name == "UP") b |= BTN_UP;
        else if (name == "DOWN") b |= BTN_DOWN;
        else if (name == "LEFT") b |= BTN_LEFT;
        else if (name == "RIGHT") b |= BTN_RIGHT;
#ifdef SNES2CPP
        else if (name == "X") b |= BTN_X;
        else if (name == "Y") b |= BTN_Y;
        else if (name == "L") b |= BTN_L;
        else if (name == "R") b |= BTN_R;
#endif
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return b;
}

struct Press { unsigned long long from, to; PadBits buttons; };

#ifdef NES2CPP_STANDALONE
// The cartridge from GameRom.cpp, laid out as an iNES image for the Engine:
// header, PRG (the data runs; translated code stays 0), CHR
static std::vector<uint8_t> cartridgeImage()
{
    std::vector<uint8_t> image(16 + (size_t)kCartPrgSize + kCartChrSize, 0);
    std::memcpy(image.data(), kCartHeader, 16);
    for (int k = 0; k < kCartPrgSegments; k++)
        std::memcpy(image.data() + 16 + kCartPrg[k].offset, kCartPrg[k].bytes, kCartPrg[k].size);
    if (kCartChrSize) std::memcpy(image.data() + 16 + kCartPrgSize, kCartChr, kCartChrSize);
    return image;
}
#endif

// Standalone builds: the game reached code with no translation
static void reportStop(const Engine& engine)
{
    if (!engine.stopReason.empty()) std::fprintf(stderr, "\nwarning: %s\n", engine.stopReason.c_str());
}

static int runHeadless(Engine& engine, unsigned long long frames, const char* out, const std::vector<Press>& presses,
                       unsigned long long saveAt, unsigned long long saveEvery, const char* saveFile,
                       const char* loadFile,
                       const char* wavFile, const Movie* movie)
{
    if (movie && frames == 0) frames = movie->frames();
    if (movie) { engine.setButtons(0, movie->buttons(0, 0)); engine.setButtons(1, movie->buttons(0, 1)); }
#ifdef SNES2CPP
    if (movie) engine.setCpuTurbo(movie->cpuTurbo());   // (as it was made)
#endif
    if (movie && movie->fourScore())
    {
        engine.setFourScore(true);
        engine.setButtons(2, movie->buttons(0, 2));
        engine.setButtons(3, movie->buttons(0, 3));
    }
    if (movie && !movie->battery.empty() && engine.hasBattery())   // the save the movie started from
    {
        std::vector<uint8_t> ram = movie->battery;
        ram.resize(engine.batteryRamSize(), 0);
        std::memcpy(engine.batteryRam(), ram.data(), engine.batteryRamSize());
    }
    bool loaded = !loadFile, saveAsked = false;
    std::vector<int16_t> sound;                       // --wav: the whole run's audio
    // The buttons for the frame after frame f: --press, or the movie's
    auto buttonsAfter = [&](uint64_t f, PadBits& b, PadBits& b1) {
        b = b1 = 0;
        for (const Press& p : presses)
            if (f >= p.from && f <= p.to) b |= p.buttons;
        if (movie && f < movie->frames())
        {
            b = movie->buttons(f, 0);
            b1 = movie->buttons(f, 1);
        }
    };
#ifdef SNES2CPP
    // SNES games load the state before the first frame: the pads' buttons are
    // part of it, so the frame after it gets the movie's buttons for that
    // frame, as it does when the movie plays from power-on (make fuzz's runs
    // must play the same either way)
    if (loadFile)
    {
        std::vector<uint8_t> data;
        if (!tryReadFile(loadFile, data)) { std::fprintf(stderr, "cannot open %s\n", loadFile); return 1; }
        if (!engine.core.loadState(data))
        {
            std::fprintf(stderr, "%s: not a save state of this game (or from another version of it)\n", loadFile);
            return 1;
        }
        loaded = true;
        PadBits b, b1;
        buttonsAfter(engine.frameCount(), b, b1);
        engine.setButtons(0, b);
        engine.setButtons(1, b1);
        if (movie && movie->fourScore())
        {
            engine.setButtons(2, movie->buttons(engine.frameCount(), 2));
            engine.setButtons(3, movie->buttons(engine.frameCount(), 3));
        }
    }
#endif
    engine.onFrame = [&]() {
        if (!loaded)
        {
            loaded = true;
            std::vector<uint8_t> data;
            std::string error;
            if (!tryReadFile(loadFile, data)) { std::fprintf(stderr, "cannot open %s\n", loadFile); std::exit(1); }
            if (!engine.loadState(data, error))
            {
                std::fprintf(stderr, "%s: %s\n", loadFile, error.c_str());
                std::exit(1);
            }
        }
        if (saveFile)
        {
            std::vector<uint8_t> data;
            if (engine.takeSavedState(data))
            {
                std::string path = saveEvery ? std::string(saveFile) + "." + std::to_string(engine.frameCount())
                                             : std::string(saveFile);
                if (!writeFile(path, data)) { std::fprintf(stderr, "cannot write %s\n", path.c_str()); std::exit(1); }
                std::printf("saved state to %s (%zu bytes) during frame %llu\n", path.c_str(), data.size(),
                            (unsigned long long)engine.frameCount());
                if (saveEvery)
                {
                    saveAsked = false;
                    saveAt = engine.frameCount() + saveEvery;
                }
            }
            else if (!saveAsked && engine.frameCount() >= saveAt)
            {
                saveAsked = true;
                if (!engine.saveStatesSupported()) { std::fprintf(stderr, "this build has no save states\n"); std::exit(1); }
                engine.requestSaveState();
            }
        }
        uint64_t f = engine.frameCount();
        PadBits b, b1;
        buttonsAfter(f, b, b1);
        engine.setButtons(0, b);
        engine.setButtons(1, b1);
        if (movie && movie->fourScore())
        {
            engine.setButtons(2, movie->buttons(f, 2));
            engine.setButtons(3, movie->buttons(f, 3));
        }
        if (wavFile) sound.insert(sound.end(), engine.audio().begin(), engine.audio().end());
        engine.audio().clear();
        if (engine.frameCount() >= frames)
        {
            writePPM(out, engine.frameBuffer());
            throw Engine::Quit{};
        }
        if (movie && f > 0 && movie->resetAt(f)) throw Engine::Reset{};   // the movie presses Reset
    };
    try { engine.run(); } catch (const Engine::Quit&) {}
    if (!engine.stopReason.empty())
    {
        reportStop(engine);
        writePPM(out, engine.frameBuffer());
        std::printf("stopped after %llu frames; wrote %s\n", (unsigned long long)engine.frameCount(), out);
        return 1;
    }
    std::printf("wrote %s after %llu frames\n", out, frames);
    if (wavFile)
    {
        // 16-bit mono PCM WAV
        std::vector<uint8_t> w;
        auto u32 = [&](uint32_t v) { for (int k = 0; k < 4; k++) w.push_back((uint8_t)(v >> (8 * k))); };
        auto u16 = [&](uint16_t v) { w.push_back((uint8_t)v); w.push_back((uint8_t)(v >> 8)); };
        uint32_t bytes = (uint32_t)(sound.size() * 2);
        w.insert(w.end(), {'R', 'I', 'F', 'F'}); u32(36 + bytes);
        w.insert(w.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '}); u32(16);
        u16(1); u16(1); u32(SAMPLE_RATE); u32(SAMPLE_RATE * 2); u16(2); u16(16);
        w.insert(w.end(), {'d', 'a', 't', 'a'}); u32(bytes);
        for (int16_t smp : sound) u16((uint16_t)smp);
        if (!writeFile(wavFile, w)) { std::fprintf(stderr, "cannot write %s\n", wavFile); return 1; }
        std::printf("wrote %s (%.1f s of audio)\n", wavFile, sound.size() / (double)SAMPLE_RATE);
    }
    return 0;
}

// ---------------------------------------------------------------- audio
// The engine produces one frame of samples at a time; the audio callback
// drains them from this ring buffer.
static int16_t ring[SAMPLE_RATE / 2];
static const int RING_SIZE = sizeof(ring) / sizeof(ring[0]);
static int ringRead = 0, ringWrite = 0;

static int ringFill() { return (ringWrite - ringRead + RING_SIZE) % RING_SIZE; }

static void audioCallback(void*, Uint8* stream, int len)
{
    int16_t* out = (int16_t*)stream;
    int count = len / 2;
    for (int k = 0; k < count; k++)
    {
        if (ringRead != ringWrite) { out[k] = ring[ringRead]; ringRead = (ringRead + 1) % RING_SIZE; }
        else out[k] = 0;
    }
}

// Slow motion: each sample becomes slow of them (straight lines from the
// one before), so the sound plays slower and lower instead of breaking up
static void stretchAudio(std::vector<int16_t>& samples, int slow)
{
    static int16_t prev[AUDIO_CHANNELS] = {};
    static std::vector<int16_t> out;
    size_t frames = samples.size() / AUDIO_CHANNELS;
    out.resize(frames * slow * AUDIO_CHANNELS);
    int16_t* o = out.data();
    for (size_t i = 0; i < frames; i++)
        for (int j = 1; j <= slow; j++)
            for (int c = 0; c < AUDIO_CHANNELS; c++)
            {
                int cur = samples[i * AUDIO_CHANNELS + c];
                *o++ = (int16_t)(prev[c] + (cur - prev[c]) * j / slow);
            }
    for (int c = 0; c < AUDIO_CHANNELS && frames; c++) prev[c] = samples[(frames - 1) * AUDIO_CHANNELS + c];
    samples.swap(out);
}

// gain: 0-256 (256 = the game's own level); slow: slow motion's 2 or 4
static void pushAudio(std::vector<int16_t>& samples, bool enabled, int gain = 256, int slow = 1)
{
    if (enabled && gain < 256)
        for (int16_t& s : samples) s = (int16_t)((s * gain) / 256);
    if (enabled && slow > 1) stretchAudio(samples, slow);
    if (enabled)
    {
        SDL_LockAudio();
        // keep latency bounded: drop the frame if more than ~6 frames are
        // queued (slow motion: a frame's sound is 2 or 4 frames long)
        if (ringFill() < SAMPLE_RATE / 60 * (5 + slow) * AUDIO_CHANNELS)
            for (int16_t s : samples)
            {
                int next = (ringWrite + 1) % RING_SIZE;
                if (next == ringRead) break;
                ring[ringWrite] = s;
                ringWrite = next;
            }
        SDL_UnlockAudio();
    }
    samples.clear();
}

// ---------------------------------------------------------------- front end
namespace
{
// Settings file: <dir><program>.cfg (DOS: GAME.CFG next to GAME.EXE)
std::string configPath(const std::string& dir, const std::string& name)
{
#ifdef __DJGPP__
    return dir + name + ".CFG";
#else
    return dir + name + ".cfg";
#endif
}

// Where the settings were kept before ~/.config/nes2cpp: next to the program
std::string oldConfigPath(const char* argv0)
{
#ifdef __DJGPP__
    return programStem(argv0) + ".CFG";
#else
    return programStem(argv0) + ".cfg";
#endif
}

// Light-gun games, recognised by name (as in WarpNES)
bool isLightGunGame(std::string n)
{
    for (auto& c : n) c = (char)std::tolower((unsigned char)c);
    static const char* names[] = {
        "duck hunt", "duckhunt", "duck_hunt", "hogan", "wild gunman", "wildgunman", "wild_gunman",
        "gumshoe", "barker bill", "shooting range", "freedom force", "mechanized attack",
        "to the earth", "chiller", "baby boomer", "laser invasion",
    };
    for (const char* k : names)
        if (n.find(k) != std::string::npos) return true;
    return false;
}

// Games known to use the Four Score (nesdev wiki's list), by name
bool isFourScoreGame(std::string n)
{
#ifdef SNES2CPP
    return snesMultitapGame(n);   // SNES: games known to take four players through the Super Multitap
#else
    for (auto& c : n) c = (char)std::tolower((unsigned char)c);
    static const char* names[] = {
        "gauntlet ii", "gauntlet 2", "nightmare on elm street", "bomberman ii", "bomberman 2",
        "golf power", "harlem globetrotters", "indy heat", "kings of the beach", "m.u.l.e",
        "fast break", "monster truck rally", "play action football", "nintendo world cup",
        "pro-am ii", "pro am ii", "pro-am 2", "rackets & rivals", "rackets and rivals", "roundball",
        "smash t.v", "smash tv", "super jeopardy", "super off road", "super off-road",
        "swords and serpents", "swords & serpents", "top players", "spike v", "championship v",
        "spot - the video game", "spot the video game", "wit's",
    };
    for (const char* k : names)
        if (n.find(k) != std::string::npos) return true;
    return false;
#endif
}

class FrontEnd : public GuiHost
{
public:
    Engine& engine;
    Gui gui;
    InputConfig inputConfig;
    SimpleINI settings;
    std::string cfgPath;
    std::string dataDir, name;            // save states: dataDir + name + slot
    int pendingSaveSlot = 0;              // waiting for the engine to make the state
    // Resume at start ([general] auto_resume): quitting saves the game to
    // slot 0 (<program>0.sav), and the next start goes on from there
    bool autoResumeOn = true;
    // Screenshots (F12, or Game > Screenshot): the game's picture as a PNG,
    // at the size it is drawn (256x240; with Video > Overscan on, the edges
    // it crops are left out too), without the menus or the Zapper's
    // crosshair. In a "screenshots" folder next to the save states, named
    // after the program and the time: smb-20261229-104512.png. DOS: next to
    // the program, as SMB0001.PNG, SMB0002.PNG... [general] screenshot_folder:
    // another folder.
    std::string screenshotFolder;
    // Fast forward while Tab (or [input] fast_forward_joy, a button of player
    // 1's joystick) is held: [general] fast_forward_speed 2-4 times, 0 = as
    // fast as it goes
    int ffSpeed = 3;
    int ffJoyButton = -1;
    // Slow motion: ` (the key left of 1), Game > Slow Motion or [input]
    // slow_motion_joy (a button of player 1's joystick) goes Off -> 1/2 ->
    // 1/4 -> Off. The frames come 2 or 4 times as far apart and the sound is
    // stretched to match. Not saved: the game always starts at normal speed.
    int slowFactor = 1;                   // 1 (off), 2 or 4
    int slowJoyButton = -1;
    bool slowJoyWas = false;
    PadBits slowLatch[4] = {0, 0, 0, 0};  // buttons pressed while waiting for the next slow frame (2, 3: the Four Score's)
    unsigned ffCount = 0;                 // frames run fast (every ffSpeed-th is shown)
    double ffShown = 0;                   // Max: when a frame was last shown
    bool resumeChecked = false;           // (looked for slot 0 at the start)
    bool quitSaving = false;              // quitting: the game runs to a safe point to be saved
    uint64_t quitSaveFrom = 0;            // frame the quit save was asked at
    bool movieMode = false;               // playing a movie: no resuming or saving at exit
    int pendingLoadSlot = 0;              // picked in the Load State picker (done in checkRequests)
    long long slotSavedAt[5] = {};        // the pickers: when slots 1-4 were saved (0: empty)
    std::vector<uint16_t> slotThumb[5];   // and their pictures
    // Rewind: a state every second ([rewind] interval_seconds) for 5 minutes
    // ([rewind] seconds; DOS: 1 minute, for memory). About 50 KB each, so
    // 5 minutes is about 15 MB.
    RewindHistory rewind;
    bool rewindSnapPending = false;       // a state asked of the engine for the history
    int rewindRequest = -1;               // snapshot to go back to (done in checkRequests)
    bool rewindFromMenu = false;          // (or quick rewind)
    bool rewindClearPending = false;      // a state file is being loaded: the history is another timeline
    bool rewindWaitRelease = false;       // after a rewind: buttons ignored until let go
    std::vector<uint16_t> rewindNowThumb; // the screen when the rewind menu opened
    bool rewindWasHeld[INPUT_PLAYERS][INPUT_BINDINGS] = {}, rewindPadWas[INPUT_PLAYERS][INPUT_BINDINGS] = {};
    uint32_t rewindRepeatAt = 0;
#ifdef SNES2CPP
    // Holding L and R together for about a second (without Select or Start)
    // opens the rewind menu, as on the Switch's SNES app. A short press of
    // both still goes to the game. [input] lr_rewind = 0 turns it off.
    bool lrRewindOn = true;
    // Frame skip ([video] frame_skip): -1 auto, frames aren't drawn while the
    // game is behind time (up to 4 in a row); 1-3: that many skipped after
    // each one drawn; 0 off. Auto on MS-DOS, off elsewhere.
#ifdef __DJGPP__
    int frameSkipSetting = -1;
#else
    int frameSkipSetting = 0;
#endif
    int framesSkipped = 0;                // in a row, up to the frame just run
    // CPU turbo ([general] cpu_turbo; Game > CPU Turbo): 1 off, 2 or 3 times
    // the CPU's speed, so a game that slows down when the screen is busy
    // keeps up (see SNESBus::setCpuTurbo). Off unless asked for: games
    // timed to the cycle can go wrong with it.
    int cpuTurboSetting = 1;
    uint32_t lrHeldSince = 0;             // 0: not held
    bool lrArmed = true;                  // (let go of L+R before it can open again)
    // Performance statistics (F10, Help > Statistics): off at every start;
    // on, a few lines in the corner, new each second, and the same numbers
    // added to snesstat.txt next to the save states
    bool statsOn = false;
    FILE* statsLog = nullptr;
    uint32_t statsShownAt = 0;
#endif
    bool rewindMenuPressed = false, rewindQuickPressed = false;   // seen as events (quick taps)
    // Battery RAM: what's in the .sav file now, and when it was last compared
    std::vector<uint8_t> batterySaved;
    uint32_t batteryChecked = 0;
    uint32_t traceSaved = 0;              // code record last written
    // Recording the session as a movie (--record; standalone builds always):
    // null when not, or when it had to stop (recordingStopped says why)
    MovieRecorder* recorder = nullptr;
    std::string recordingStopped;
    bool batteryWrites = true;            // off while a movie's own battery RAM is in use
    SDL_Window* window = nullptr;
    bool quitRequested = false, resetRequested = false, isPaused = false;
    // Paused because the window lost focus or was minimized (kept apart from
    // the player's own pause, so coming back doesn't undo that)
    bool backgroundPaused = false, pauseWhenInBackground = true;
    // Zapper: aimed with the mouse, left button fires
    int zapper = 0;                       // 0 auto, 1 on, 2 off ([input] zapper)
    bool lightGunGame = false;
    // Four Score: players 3 and 4 ([input] four_score: 0 auto, 1 on, 2 off).
    // Auto: on for games known to use it (NES 2.0 header, or the name).
    // SNES: the Super Multitap the same way ([input] multitap; Auto: the
    // header title or the name).
    int fourScore = 0;
    bool fourScoreGame = false;
    int volumePercent = 100;              // [sound] volume, 0-100
    bool soundMuted = false;              // [sound] mute
    bool spriteLimitOn = true;            // [video] sprite_limit: 8 sprites per line
    int cursorShown = -1;                 // what SDL_ShowCursor was last set to
    int mouseX = -1, mouseY = -1;         // picture coordinates, -1 = none yet

    // Overscan correction (Video > Overscan): the edges of the picture that
    // a TV hid are cropped off, and what is left is stretched back to the
    // 256x240 shape, as a TV filled its screen with it. NES and SNES games
    // alike: Top/bottom takes 8 lines off the top and the bottom (on the
    // SNES, the black bands around its 224 lines, or the last lines of a
    // 239-line game); All edges also takes 8 columns off each side, where
    // NES games scroll new tiles in. The window sizes, the menus and the
    // mouse stay as they are. [video] overscan = 0, 1 or 2.
    enum { OVERSCAN_OFF, OVERSCAN_TOPBOTTOM, OVERSCAN_ALL, OVERSCAN_COUNT };
    static constexpr int OVERSCAN_LINES = 8, OVERSCAN_COLUMNS = 8;
    int overscanMode = OVERSCAN_OFF;
    int cropX() const { return overscanMode == OVERSCAN_ALL ? OVERSCAN_COLUMNS : 0; }
    int cropY() const { return overscanMode != OVERSCAN_OFF ? OVERSCAN_LINES : 0; }
    int visW() const { return 256 - 2 * cropX(); }    // the part of the frame shown
    int visH() const { return 240 - 2 * cropY(); }
    // Keys pressed with Ctrl (shortcuts such as Ctrl+M): kept from the game until
    // they are let go, so a shortcut doesn't also press a button (M is Turbo A)
    bool shortcutHeld[SDL_NUM_SCANCODES] = {};
    bool mouseLeftDown = false;
    int triggerHold = 0;                  // a quick click still holds the trigger for a few frames
#ifdef __DJGPP__
    uint16_t guiBuffer[256 * 240];
#else
    SDL_Renderer* renderer = nullptr;
    SDL_Texture* texture = nullptr;      // the game picture (ARGB8888), xBRZ-enlarged if chosen
    int textureW = 0, textureH = 0;
    uint16_t guiBuffer[256 * 240];
    // The menus and the Zapper's crosshair go on a layer of their own over
    // the picture, so smoothing and filters leave them sharp. They are drawn
    // at sc x the picture (up to 4, see present()), so their text is as sharp as the
    // window: crosshair first at 1x, enlarged into guiBig, then the menus.
    std::vector<uint16_t> guiBig;
    std::vector<uint32_t> overlayPixels;
    SDL_Texture* overlayTex = nullptr;
    int overlayW = 0, overlayH = 0;
    static constexpr uint16_t OVERLAY_KEY = 0xF81F;   // magenta: not a GUI colour; transparent
    int windowScale = 3;
    bool fullscreen = false;

    // Picture options (Video menu), as in WarpNES: how the 256x240 picture
    // fills the (resizable) window
    enum { SCALE_FIT, SCALE_INTEGER, SCALE_STRETCH, SCALE_COUNT };
    enum { SMOOTH_NEAREST, SMOOTH_SHARP, SMOOTH_LINEAR, SMOOTH_COUNT };
    enum { FILTER_NONE, FILTER_XBRZ2, FILTER_XBRZ3, FILTER_XBRZ4, FILTER_SCANLINES, FILTER_CRT, FILTER_COUNT };
    int scaleMode = SCALE_FIT, smoothing = SMOOTH_SHARP, filterMode = FILTER_NONE;
    SDL_Texture* prescaleTex = nullptr;  // sharp bilinear: whole-number nearest prescale
    int prescaleW = 0, prescaleH = 0;
    std::vector<uint32_t> filterBuffer;
    // Scanlines and CRT (see CrtMask.hpp): the mask, and what it was made for
    SDL_Texture* crtMaskTex = nullptr;
    int crtMaskW = 0, crtMaskH = 0;
    int crtMaskFor[5] = {-1, -1, -1, -1, -1};   // w, h, lines, nearest, look
    bool crtMaskLost = false;                   // the renderer lost what textures held
    std::vector<uint32_t> crtMaskBuffer;
    // xBRZ's scale (texture pixels per picture pixel), 1 for the other filters
    int xbrzFactor() const { return filterMode >= FILTER_XBRZ2 && filterMode <= FILTER_XBRZ4 ? filterMode + 1 : 1; }
#endif

    FrontEnd(Engine& e, const std::string& cfg, const std::string& oldCfg,
             const std::string& dir, const std::string& programName)
        : engine(e), gui(*this), cfgPath(cfg), dataDir(dir), name(programName)
    {
        // settings used to be kept next to the program: carry them over
        if (!settings.loadFromFile(cfgPath) && oldCfg != cfgPath && settings.loadFromFile(oldCfg))
            save();
        inputConfig.load(settings);
        zapper = settings.getInt("input", "zapper", 0);
        if (zapper < 0 || zapper > 2) zapper = 0;
        lightGunGame = isLightGunGame(kGameTitle) || isLightGunGame(kRomName);
        fourScore = settings.getInt("input", FOUR_PLAYER_KEY, 0);
        if (fourScore < 0 || fourScore > 2) fourScore = 0;
        fourScoreGame = engine.romWantsFourScore() || isFourScoreGame(kGameTitle) || isFourScoreGame(kRomName);
        volumePercent = std::max(0, std::min(100, settings.getInt("sound", "volume", 100)));
        {
            int every = std::max(1, std::min(60, settings.getInt("rewind", "interval_seconds", 1)));
#ifdef __DJGPP__
            int span = settings.getInt("rewind", "seconds", 60);
#else
            int span = settings.getInt("rewind", "seconds", 300);
#endif
            span = std::max(every, std::min(3600, span));
            rewind.setLimits(every * 60, span / every);
        }
        soundMuted = settings.getInt("sound", "mute", 0) != 0;
        autoResumeOn = settings.getInt("general", "auto_resume", 1) != 0;
        screenshotFolder = settings.getString("general", "screenshot_folder", "");
        ffSpeed = settings.getInt("general", "fast_forward_speed", 3);
        if (ffSpeed != 0 && (ffSpeed < 2 || ffSpeed > 4)) ffSpeed = 3;
        ffJoyButton = settings.getInt("input", "fast_forward_joy", -1);
        slowJoyButton = settings.getInt("input", "slow_motion_joy", -1);
#ifdef SNES2CPP
        lrRewindOn = settings.getInt("input", "lr_rewind", 1) != 0;
        frameSkipSetting = settings.getInt("video", "frame_skip", frameSkipSetting);
        if (frameSkipSetting < -1 || frameSkipSetting > 3) frameSkipSetting = -1;
        cpuTurboSetting = settings.getInt("general", "cpu_turbo", 1);
        if (cpuTurboSetting != 2 && cpuTurboSetting != 3) cpuTurboSetting = 1;
#endif
        spriteLimitOn = settings.getInt("video", "sprite_limit", 1) != 0;
        engine.setSpriteLimit(spriteLimitOn);
        overscanMode = settings.getInt("video", "overscan", OVERSCAN_OFF);
        if (overscanMode < 0 || overscanMode >= OVERSCAN_COUNT) overscanMode = OVERSCAN_OFF;
#ifndef __DJGPP__
        gui.setSoftwareCursor(false);     // the system pointer shows
#endif
    }

    // ---- GuiHost
    std::string gameTitle() override { return kGameTitle; }
    void resetGame() override { resetRequested = true; isPaused = false; }
    int fastForwardSpeed() override { return ffSpeed; }
    void setFastForwardSpeed(int v) override
    {
        ffSpeed = v;
        settings.setInt("general", "fast_forward_speed", v);
        save();
    }
    int slowMotion() override { return slowFactor; }
    void cycleSlowMotion() override { slowFactor = slowFactor == 1 ? 2 : slowFactor == 2 ? 4 : 1; }
    // Slow motion's joystick button: a press goes to the next speed
    void slowMotionButton()
    {
        bool held = inputConfig.joyButtonHeld(inputConfig.player[0].joystick, slowJoyButton);
        if (held && !slowJoyWas && !waiting()) cycleSlowMotion();
        slowJoyWas = held;
    }
    bool fastForwardHeld()
    {
        if (waiting()) return false;
        int count = 0;
        const Uint8* keys = SDL_GetKeyboardState(&count);
        bool tab = SDL_SCANCODE_TAB < count && keys[SDL_SCANCODE_TAB] && !shortcutHeld[SDL_SCANCODE_TAB];
        return tab || inputConfig.joyButtonHeld(inputConfig.player[0].joystick, ffJoyButton);
    }
    bool autoResume() override { return autoResumeOn; }
    void setAutoResume(bool on) override
    {
        autoResumeOn = on;
        settings.setInt("general", "auto_resume", on ? 1 : 0);
        save();
    }
    bool spriteLimit() override { return spriteLimitOn; }
    void setSpriteLimit(bool on) override
    {
        spriteLimitOn = on;
        engine.setSpriteLimit(on);
        settings.setInt("video", "sprite_limit", on ? 1 : 0);
        save();
    }
    bool paused() override { return isPaused; }
    void setPaused(bool on) override { isPaused = on; }
#ifdef SNES2CPP
    int frameSkip() override { return frameSkipSetting; }
    void setFrameSkip(int v) override
    {
        frameSkipSetting = v;
        settings.setInt("video", "frame_skip", v);
        save();
    }
    int cpuTurbo() override { return cpuTurboSetting; }
    void setCpuTurbo(int n) override
    {
        cpuTurboSetting = n == 2 || n == 3 ? n : 1;
        settings.setInt("general", "cpu_turbo", cpuTurboSetting);
        save();
        if (!moviePlaying) applyCpuTurbo(cpuTurboSetting);
    }
    // A movie is made with one CPU turbo all through (it plays back with
    // it), so a recording stops when it changes
    void applyCpuTurbo(int n)
    {
        if (engine.cpuTurbo() == n) return;
        if (recorder && recorder->frames() > 0) stopRecording("CPU Turbo was switched during the recording");
        engine.setCpuTurbo(n);
        if (recorder) recorder->cpuTurbo = n;
    }
    // Whether the next frame is drawn: late (now past the time it's due,
    // behind) with auto, or the fixed pattern; menus and fast forward show
    // every frame they would
    bool skipNextFrame(bool behind, bool ff)
    {
        bool skip = false;
        if (ff || waiting() || frameSkipSetting == 0) skip = false;
        else if (frameSkipSetting < 0) skip = behind && framesSkipped < 4;
        else skip = framesSkipped < frameSkipSetting;
        framesSkipped = skip ? framesSkipped + 1 : 0;
        engine.setSkipDraw(skip);
        return skip;
    }
    int statsShown() override { return statsOn ? 1 : 0; }
    void toggleStats() override
    {
        statsOn = !statsOn;
        if (statsOn) {
#ifdef __DJGPP__
            // (SDL's clock: the TSC where the CPU has one, which keeps
            // running under vmdos; uclock() otherwise)
            SnesStats::setClock([]() { return (uint64_t)SDL_GetPerformanceCounter(); },
                                (uint64_t)SDL_GetPerformanceFrequency());
#endif
            SnesStats::enable(true);
            SnesStats::report();          // (from now)
            statsShownAt = SDL_GetTicks();
            gui.setStatsLines({ "Measuring..." });
            statsLog = std::fopen((dataDir + "snesstat.txt").c_str(), "a");
            if (statsLog) { std::fprintf(statsLog, "# %s\n", name.c_str()); std::fflush(statsLog); }
        } else {
            SnesStats::enable(false);
            gui.setStatsLines({});
            if (statsLog) std::fclose(statsLog);
            statsLog = nullptr;
        }
    }
    // Each second: the numbers since the last time, on the screen and in the log
    void updateStats()
    {
        uint32_t now = SDL_GetTicks();
        if (!statsOn || now - statsShownAt < 1000) return;
        statsShownAt = now;
        SnesStats::Report r = SnesStats::report();
        if (!r.frames) return;            // (paused or in the menus: keep the last numbers)
        gui.setStatsLines(SnesStats::screenLines(r, engine.framesPerSecond()));
        if (statsLog) { std::fprintf(statsLog, "%s\n", SnesStats::logLine(r).c_str()); std::fflush(statsLog); }
    }
    bool lrRewind() override { return lrRewindOn; }
    void setLrRewind(bool on) override
    {
        lrRewindOn = on;
        settings.setInt("input", "lr_rewind", on ? 1 : 0);
        save();
    }
#endif
    bool pauseInBackground() override { return pauseWhenInBackground; }
    void setPauseInBackground(bool on) override
    {
        pauseWhenInBackground = on;
        if (!on) backgroundPaused = false;
        settings.setInt("game", "pause_in_background", on ? 1 : 0);
        save();
    }
    void windowFocus(bool focused)
    {
        backgroundPaused = !focused && pauseWhenInBackground;
    }
    bool waiting() { return (gui.active() || isPaused || backgroundPaused) && !quitSaving; }
    void quit() override { quitRequested = true; }
    InputConfig& input() override { return inputConfig; }
    void inputChanged() override
    {
        inputConfig.save(settings);
        save();
        inputConfig.openJoysticks();
    }
    void save() { settings.saveToFile(cfgPath); }

    int zapperSetting() override { return zapper; }
    void setZapperSetting(int v) override
    {
        zapper = v;
        settings.setInt("input", "zapper", v);
        save();
    }
#ifdef SNES2CPP
    bool zapperActive() override { return false; }
#else
    bool zapperActive() override { return zapper == 1 || (zapper == 0 && lightGunGame); }
#endif

    int fourScoreSetting() override { return fourScore; }
    void setFourScoreSetting(int v) override
    {
        fourScore = v;
        settings.setInt("input", FOUR_PLAYER_KEY, v);
        save();
        if (!moviePlaying) applyFourScore(fourScoreActive());
    }
    bool fourScoreActive() override { return fourScore == 1 || (fourScore == 0 && fourScoreGame); }
    bool moviePlaying = false;            // a movie has the controllers (and the Four Score as it was made)
    // Plug the Four Score in or out. A movie is made with it or without it
    // all through, so a recording stops when it changes.
    void applyFourScore(bool on)
    {
        if (engine.fourScore() == on) return;
        if (recorder && recorder->frames() > 0) stopRecording(FOUR_PLAYER_NAME " was switched during the recording");
        engine.setFourScore(on);
        if (recorder) recorder->fourScore = on;
    }

    int volume() override { return volumePercent; }
    void setVolume(int v) override
    {
        volumePercent = std::max(0, std::min(100, v));
        if (volumePercent > 0) soundMuted = false;   // turning it up unmutes
        settings.setInt("sound", "volume", volumePercent);
        settings.setInt("sound", "mute", soundMuted ? 1 : 0);
        save();
    }
    bool muted() override { return soundMuted; }
    void setMuted(bool on) override
    {
        soundMuted = on;
        settings.setInt("sound", "mute", on ? 1 : 0);
        save();
    }
    // Volume as a gain for pushAudio (0-256); the percentage is squared so
    // the steps sound even
    int audioGain() const { return soundMuted ? 0 : volumePercent * volumePercent * 256 / 10000; }
    void volumeNotice()
    {
        char msg[32];
        if (soundMuted) std::snprintf(msg, sizeof(msg), "Sound muted");
        else std::snprintf(msg, sizeof(msg), "Volume %d%%", volumePercent);
        gui.showToast(msg, Gui::TOAST_SOUND, SDL_GetTicks());
    }

    void zapperButton(const GuiEvent& ge)
    {
        if (ge.button != 1) return;
        if (ge.type == GuiEvent::MouseDown) { mouseLeftDown = true; triggerHold = 3; }
        else mouseLeftDown = false;
    }

    // Aim and trigger for this frame (released while menus are up or paused)
    void updateZapper(bool playing)
    {
        bool on = zapperActive();
        gui.setZapperMode(on);
#ifndef __DJGPP__
        // aiming: the crosshair replaces the system pointer over the picture;
        // otherwise the pointer hides while the game plays and the mouse
        // hasn't moved for a few seconds
        int show = !(on && playing) && (!playing || gui.pointerWanted(SDL_GetTicks())) ? 1 : 0;
        if (show != cursorShown)
        {
            cursorShown = show;
            SDL_ShowCursor(show ? SDL_ENABLE : SDL_DISABLE);
        }
#endif
        if (!on) { engine.setZapper(false); return; }
        bool onPicture = mouseX >= 0 && mouseX < 256 && mouseY >= 0 && mouseY < 240;
        bool trigger = playing && (mouseLeftDown || triggerHold > 0);
        if (playing && triggerHold > 0) triggerHold--;
        // Video > Overscan: the spot on the screen -> the spot in the frame
        int zx = cropX() + mouseX * visW() / 256, zy = cropY() + mouseY * visH() / 240;
        engine.setZapper(true, onPicture ? zx : -1, onPicture ? zy : -1, trigger);
    }

    // Crosshair on what is shown (the Zapper itself looks at the PPU's picture)
    void drawCrosshair(uint16_t* buf)
    {
        if (!zapperActive() || gui.active()) return;
        int cx = mouseX, cy = mouseY;
        if (cx < 0 || cx >= 256 || cy < 0 || cy >= 240) return;
        auto put = [&](int x, int y, uint16_t c) {
            if (x >= 0 && x < 256 && y >= 0 && y < 240) buf[y * 256 + x] = c;
        };
        for (int d = 2; d <= 6; d++)
        {
            // black edges first, so the red shows on light backgrounds too
            put(cx - d, cy - 1, 0); put(cx - d, cy + 1, 0);
            put(cx + d, cy - 1, 0); put(cx + d, cy + 1, 0);
            put(cx - 1, cy - d, 0); put(cx + 1, cy - d, 0);
            put(cx - 1, cy + d, 0); put(cx + 1, cy + d, 0);
        }
        for (int d = 2; d <= 6; d++)
        {
            put(cx - d, cy, 0xF800); put(cx + d, cy, 0xF800);
            put(cx, cy - d, 0xF800); put(cx, cy + d, 0xF800);
        }
        put(cx, cy, 0xF800);
    }

#ifdef __DJGPP__
    int videoModeCount() override { return dos_mode_count(); }
    std::string videoModeName(int index) override
    {
        char buf[64];
        dos_mode_name(index, buf, sizeof(buf));
        return buf;
    }
    int currentVideoMode() override { return dos_current_mode(window); }
    bool setVideoMode(int index) override
    {
        if (!dos_set_mode(window, index)) return false;
        char id[32];
        dos_mode_id(index, id, sizeof(id));
        settings.setString("video", "dos_mode", id);
        save();
        return true;
    }
    std::string videoError() override { const char* e = SDL_GetError(); return e ? e : ""; }
#else
    int videoModeCount() override { return 5; }
    std::string videoModeName(int index) override
    {
        return index < 4 ? "Window " + std::to_string(index + 1) + "x" : "Full screen";
    }
    int currentVideoMode() override { return fullscreen ? 4 : windowScale - 1; }
    bool setVideoMode(int index) override
    {
        if (index == 4)
        {
            if (SDL_SetWindowFullscreen(window, SDL_WINDOW_FULLSCREEN_DESKTOP) != 0) return false;
            fullscreen = true;
        }
        else
        {
            if (fullscreen) SDL_SetWindowFullscreen(window, 0);
            fullscreen = false;
            windowScale = index + 1;
            SDL_SetWindowSize(window, 256 * windowScale, 240 * windowScale);
            SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
        }
        settings.setInt("video", "window_scale", windowScale);
        settings.setInt("video", "fullscreen", fullscreen ? 1 : 0);
        save();
        return true;
    }

#endif

    const char* videoOption(int which) override
    {
#ifndef __DJGPP__
        static const char* const scaleNames[] = {"Fit", "Integer", "Stretch"};
        static const char* const smoothNames[] = {"Nearest", "Sharp bilinear", "Bilinear"};
        static const char* const filterNames[] = {"None", "xBRZ 2x", "xBRZ 3x", "xBRZ 4x", "Scanlines", "CRT"};
#endif
        static const char* const overscanNames[] = {"Off", "Top/bottom", "All edges"};
        switch (which)
        {
#ifndef __DJGPP__
        case 0: return scaleNames[scaleMode];
        case 1: return smoothNames[smoothing];
        case 2: return filterNames[filterMode];
#endif
        case 3: return overscanNames[overscanMode];
        }
        return nullptr;
    }
    void cycleVideoOption(int which) override
    {
        switch (which)
        {
#ifndef __DJGPP__
        case 0: scaleMode = (scaleMode + 1) % SCALE_COUNT; settings.setInt("video", "scale_mode", scaleMode); break;
        case 1: smoothing = (smoothing + 1) % SMOOTH_COUNT; settings.setInt("video", "smoothing", smoothing); break;
        case 2: filterMode = (filterMode + 1) % FILTER_COUNT; settings.setInt("video", "filter", filterMode); break;
#endif
        case 3: overscanMode = (overscanMode + 1) % OVERSCAN_COUNT; settings.setInt("video", "overscan", overscanMode); break;
        }
        save();
    }

#ifdef __DJGPP__
    // MS-DOS: the frame with the overscan edges cropped off and the rest
    // stretched back to 256x240 (nearest neighbour: some lines and columns
    // are shown twice); the frame itself when nothing is cropped. The other
    // builds crop and stretch when they draw the texture.
    const uint16_t* overscanFrame(const uint16_t* frame)
    {
        if (overscanMode == OVERSCAN_OFF) return frame;
        static uint16_t buf[256 * 240];
        int mapX[256];
        int w = visW(), h = visH();
        for (int x = 0; x < 256; x++) mapX[x] = cropX() + x * w / 256;
        for (int y = 0; y < 240; y++)
        {
            const uint16_t* s = frame + (cropY() + y * h / 240) * 256;
            uint16_t* d = buf + y * 256;
            for (int x = 0; x < 256; x++) d[x] = s[mapX[x]];
        }
        return buf;
    }
#else
    void loadVideoOptions()
    {
        scaleMode = settings.getInt("video", "scale_mode", SCALE_FIT);
        smoothing = settings.getInt("video", "smoothing", SMOOTH_SHARP);
        filterMode = settings.getInt("video", "filter", FILTER_NONE);
        if (scaleMode < 0 || scaleMode >= SCALE_COUNT) scaleMode = SCALE_FIT;
        if (smoothing < 0 || smoothing >= SMOOTH_COUNT) smoothing = SMOOTH_SHARP;
        if (filterMode < 0 || filterMode >= FILTER_COUNT) filterMode = FILTER_NONE;
    }

    // Where the picture goes in the renderer's output (pixels)
    SDL_Rect pictureRect(int outW, int outH) const
    {
        SDL_Rect r;
        if (scaleMode == SCALE_STRETCH) { r.x = 0; r.y = 0; r.w = outW; r.h = outH; return r; }
        if (scaleMode == SCALE_INTEGER)
        {
            int k = std::max(1, std::min(outW / 256, outH / 240));
            r.w = 256 * k; r.h = 240 * k;
        }
        else
        {
            double k = std::min((double)outW / 256, (double)outH / 240);
            r.w = (int)(256 * k + 0.5); r.h = (int)(240 * k + 0.5);
        }
        r.x = (outW - r.w) / 2; r.y = (outH - r.h) / 2;
        return r;
    }

    // (Re)make a texture when the size it needs changes
    bool sizeTexture(SDL_Texture*& t, int& curW, int& curH, int w, int h, int access)
    {
        if (t && curW == w && curH == h) return true;
        if (t) SDL_DestroyTexture(t);
        t = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, access, w, h);
        curW = t ? w : 0; curH = t ? h : 0;
        return t != nullptr;
    }
    std::string videoError() override { const char* e = SDL_GetError(); return e ? e : ""; }

    // Video > Filter "Scanlines" and "CRT": the mask over the picture just
    // drawn into dst (see CrtMask.hpp)
    void drawCrtMask(crt::Look look, const SDL_Rect& dst)
    {
        int key[5] = {dst.w, dst.h, visH(), smoothing == SMOOTH_NEAREST, (int)look};
        if (crtMaskLost || !crtMaskTex || std::memcmp(key, crtMaskFor, sizeof(key)) != 0)
        {
            int mw, mh;
            crt::mask(crtMaskBuffer, &mw, &mh, dst.w, dst.h, visH(), key[3] != 0, look);
            if (!sizeTexture(crtMaskTex, crtMaskW, crtMaskH, mw, mh, SDL_TEXTUREACCESS_STATIC)) return;
            SDL_UpdateTexture(crtMaskTex, nullptr, crtMaskBuffer.data(), mw * (int)sizeof(uint32_t));
            std::memcpy(crtMaskFor, key, sizeof(key));
            crtMaskLost = false;
        }
        SDL_SetTextureBlendMode(crtMaskTex, SDL_BLENDMODE_MOD);
        SDL_SetTextureScaleMode(crtMaskTex, SDL_ScaleModeNearest);
        SDL_RenderCopy(renderer, crtMaskTex, nullptr, &dst);
    }
#endif

    // ---- battery RAM (.sav)
    void loadBattery()
    {
        if (!engine.hasBattery()) return;
        std::vector<uint8_t> data;
        if (tryReadFile(batteryPath(dataDir, name), data) && !data.empty())
        {
            data.resize(engine.batteryRamSize(), 0);
            std::memcpy(engine.batteryRam(), data.data(), engine.batteryRamSize());
        }
        batterySaved.assign(engine.batteryRam(), engine.batteryRam() + engine.batteryRamSize());
    }

    // Write the .sav when the RAM changed: on exit, and every few seconds
    // while playing so a crash or a killed window doesn't lose the save
    void saveBattery(bool now)
    {
        if (!engine.hasBattery() || !batteryWrites) return;
        uint32_t t = SDL_GetTicks();
#ifdef __DJGPP__
        const uint32_t interval = 30000;  // spare the disk
#else
        const uint32_t interval = 5000;
#endif
        if (!now && t - batteryChecked < interval) return;
        batteryChecked = t;
        const uint8_t* ram = engine.batteryRam();
        size_t size = engine.batteryRamSize();
        if (batterySaved.size() == size && std::memcmp(batterySaved.data(), ram, size) == 0)
            return;
        std::vector<uint8_t> data(ram, ram + size);
        if (writeFile(batteryPath(dataDir, name), data)) batterySaved.swap(data);
        else std::fprintf(stderr, "cannot write %s\n", batteryPath(dataDir, name).c_str());
    }

    // Code record (interpreted code / make trace): written every few seconds
    // when it grew, and on exit
    void saveTrace(bool now)
    {
        if (!engine.codeLog) return;
        uint32_t t = SDL_GetTicks();
        if (!now && t - traceSaved < 10000) return;
        traceSaved = t;
        if (engine.codeLog->hasChanges()) engine.codeLog->save();
    }

    // ---- save states (hotkeys and the Game menu)
    bool stateExists(int slot) override
    {
        FILE* f = std::fopen(statePath(dataDir, name, slot).c_str(), "rb");
        if (f) std::fclose(f);
        return f != nullptr;
    }

    void saveState(int slot) override
    {
        uint32_t now = SDL_GetTicks();
        if (!engine.saveStatesSupported())
        {
            gui.showToast("No save states in this build", Gui::TOAST_ERROR, now);
            return;
        }
        pendingSaveSlot = slot;           // finished in finishSave() once the game reaches a safe point
        engine.requestSaveState();
    }

    void finishSave()
    {
        std::vector<uint8_t> data;
        if ((!pendingSaveSlot && !rewindSnapPending && !quitSaving) || !engine.takeSavedState(data)) return;
        if (quitSaving)
        {
            writeSlot(0, data);
            throw Engine::Quit{};
        }
        if (rewindSnapPending)
        {
            // (made just before this frame was drawn: its picture goes with it)
            rewindSnapPending = false;
            std::vector<uint8_t> state = pendingSaveSlot ? data : std::vector<uint8_t>();
            if (!pendingSaveSlot) state.swap(data);
            std::vector<uint16_t> thumb;
#ifdef __DJGPP__
            RewindHistory::makeThumb(engine.frameBuffer565(), thumb);
#else
            RewindHistory::makeThumb(engine.frameBuffer(), thumb);
#endif
            rewind.add(state, thumb, engine.frameCount());
        }
        if (!pendingSaveSlot) return;
        int slot = pendingSaveSlot;
        pendingSaveSlot = 0;
        uint32_t now = SDL_GetTicks();
        if (writeSlot(slot, data))
            gui.showToast("State " + std::to_string(slot) + " saved", Gui::TOAST_SAVE, now);
        else
            gui.showToast("Can't write " + statePath(dataDir, name, slot), Gui::TOAST_ERROR, now);
    }

    // A slot's picture: next to its state, .thm for .sav (DOS: GAME1.THM)
    std::string thumbPath(int slot)
    {
        std::string p = statePath(dataDir, name, slot);
        return p.substr(0, p.size() - 4) + (p.compare(p.size() - 4, 4, ".SAV") == 0 ? ".THM" : ".thm");
    }

    void refreshStateInfo() override
    {
        for (int s = 1; s <= 4; s++)
        {
            slotSavedAt[s] = 0;
            slotThumb[s].clear();
            struct stat st;
            if (stat(statePath(dataDir, name, s).c_str(), &st) != 0) continue;
            slotSavedAt[s] = (long long)st.st_mtime;
            RewindHistory::loadThumb(thumbPath(s), slotThumb[s]);
        }
    }
    long long stateSavedAt(int slot) override { return slot >= 1 && slot <= 4 ? slotSavedAt[slot] : 0; }
    const uint16_t* stateThumb(int slot) override
    {
        return slot >= 1 && slot <= 4 && !slotThumb[slot].empty() ? slotThumb[slot].data() : nullptr;
    }
    void useStateSlot(int slot, bool save) override
    {
        if (save) saveState(slot);
        else pendingLoadSlot = slot;      // after the picker has closed: a load leaves the game code
    }

    // A state to its slot's file (0: the one quitting saves), with a picture
    // of the screen (thumb: one made already, else the frame just drawn)
    bool writeSlot(int slot, const std::vector<uint8_t>& data, const std::vector<uint16_t>* thumb = nullptr)
    {
        if (!writeFile(statePath(dataDir, name, slot), data)) return false;
        std::vector<uint16_t> pic;
        if (!thumb)
        {
#ifdef __DJGPP__
            RewindHistory::makeThumb(engine.frameBuffer565(), pic);
#else
            RewindHistory::makeThumb(engine.frameBuffer(), pic);
#endif
            thumb = &pic;
        }
        RewindHistory::saveThumb(thumbPath(slot), *thumb);
        // The recording so far goes with it, so loading it keeps the movie whole
        std::string error;
        if (recorder && !recorder->save(stateMoviePath(dataDir, name, slot), error))
            std::fprintf(stderr, "%s\n", error.c_str());
        if (!recorder) std::remove(stateMoviePath(dataDir, name, slot).c_str());
        return true;
    }

    // ---- resume at start
    bool canAutoSave() { return autoResumeOn && !movieMode && engine.saveStatesSupported() && !dataDir.empty(); }

    // At the first frame: go on from slot 0 if quitting saved one
    void resumeAtStart()
    {
        if (resumeChecked) return;
        resumeChecked = true;
        if (!canAutoSave() || !stateExists(0)) return;
        loadSlot(0, "Resumed where you left off");   // doesn't return when it works
    }

    // The game stopped (a standalone build reached code it has no translation
    // for): the newest rewind point, from about a second before, goes to
    // slot 0 with its recording up to there, so the next start (the build
    // with that code translated) goes on from just before it. Says what it did.
    std::string saveStopPoint()
    {
        if (movieMode || !engine.saveStatesSupported() || dataDir.empty()) return "";
        if (!rewind.count())
            return stateExists(0) ? "\n\nThe point saved before is kept: the next start goes on from there." : "";
        const RewindHistory::Snapshot& snap = rewind.at(rewind.count() - 1);
        if (!writeFile(statePath(dataDir, name, 0), snap.state)) return "";
        RewindHistory::saveThumb(thumbPath(0), snap.thumb);
        std::string error;
        if (recorder)
        {
            MovieRecorder upTo = *recorder;
            upTo.keepFrames(snap.frame);
            if (!upTo.save(stateMoviePath(dataDir, name, 0), error)) std::fprintf(stderr, "%s\n", error.c_str());
        }
        else
            std::remove(stateMoviePath(dataDir, name, 0).c_str());
        uint64_t frames = engine.frameCount() > snap.frame ? engine.frameCount() - snap.frame : 0;
        std::string ago = frames < 90 ? "about a second" : "about " + std::to_string((frames + 30) / 60) + " seconds";
        return "\n\nThe game is saved where it was " + ago + " before this, in:\n    " +
               statePath(dataDir, name, 0) +
               (autoResumeOn ? "\nOnce it's built again, the next start goes on from there."
                             : "\nResume at start is off ([general] auto_resume): turn it on to go on from there.");
    }

    void loadState(int slot) override
    {
        loadSlot(slot, "State " + std::to_string(slot) + " loaded");
    }

    void loadSlot(int slot, const std::string& notice)
    {
        uint32_t now = SDL_GetTicks();
        std::vector<uint8_t> data;
        std::string error;
        if (!tryReadFile(statePath(dataDir, name, slot), data))
        {
            gui.showToast("State " + std::to_string(slot) + " is empty", Gui::TOAST_ERROR, now);
            return;
        }
        pendingSaveSlot = 0;
        isPaused = false;
        gui.showToast(notice, Gui::TOAST_LOAD, now);
        // Recording: go on from the state's own recording; without one, the
        // movie can't reach this state from power-on, so recording stops
        MovieRecorder before;
        if (recorder)
        {
            before = *recorder;
            Movie saved;
            std::string movieError;
            if (saved.load(stateMoviePath(dataDir, name, slot), movieError)) recorder->continueFrom(saved);
            else stopRecording("state " + std::to_string(slot) + " was saved without a recording");
            if (recorder && recorder->fourScore != engine.fourScore())
                stopRecording("state " + std::to_string(slot) + " was recorded with " FOUR_PLAYER_NAME " set the other way");
#ifdef SNES2CPP
            if (recorder && recorder->cpuTurbo != engine.cpuTurbo())
                stopRecording("state " + std::to_string(slot) + " was recorded with CPU Turbo set another way");
#endif
        }
        rewindClearPending = true;
        rewindSnapPending = false;
        if (!engine.loadState(data, error))     // doesn't return when it works
        {
            rewindClearPending = false;
            gui.showToast(slot == 0 ? "Couldn't resume (" + error + "); starting over"
                                    : "State " + std::to_string(slot) + ": " + error, Gui::TOAST_ERROR, now);
            if (recorder) *recorder = before;
        }
    }

    // ---- screenshots
    std::string screenshotPath()
    {
        std::string dir = screenshotFolder;
        struct stat st;
#ifdef __DJGPP__
        if (dir.empty()) dir = dataDir;
        else if (dir.back() != '/' && dir.back() != '\\') dir += "\\";
        std::string stem;
        for (char c : name)
        {
            if (stem.size() >= 4) break;
            if (std::isalnum((unsigned char)c)) stem += (char)std::toupper((unsigned char)c);
        }
        if (stem.empty()) stem = "SHOT";
        for (int n = 1; n <= 9999; n++)
        {
            char num[8];
            std::snprintf(num, sizeof(num), "%04d", n);
            std::string p = dir + stem + num + ".PNG";
            if (stat(p.c_str(), &st) != 0) return p;
        }
        return "";
#else
        if (dir.empty()) dir = dataDir + "screenshots";
        while (dir.size() > 1 && (dir.back() == '/' || dir.back() == '\\')) dir.pop_back();
        makeDir(dir);
        dir += "/";
        char stamp[32];
        std::time_t now = std::time(nullptr);
        std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", std::localtime(&now));
        std::string p = dir + name + "-" + stamp + ".png";
        for (int n = 2; stat(p.c_str(), &st) == 0 && n < 100; n++)   // two in the same second
            p = dir + name + "-" + stamp + "-" + std::to_string(n) + ".png";
        return p;
#endif
    }

    void screenshot() override
    {
        uint32_t now = SDL_GetTicks();
        int x0 = cropX(), y0 = cropY(), w = visW(), h = visH();
        std::vector<uint8_t> rgb((size_t)w * h * 3);
#ifdef __DJGPP__
        const uint16_t* fb = engine.frameBuffer565();
#else
        const uint32_t* fb = engine.frameBuffer();
#endif
        for (int y = 0; y < h; y++)
        {
            uint8_t* dst = &rgb[(size_t)y * w * 3];
            for (int x = 0; x < w; x++)
            {
#ifdef __DJGPP__
                uint16_t c = fb[(y0 + y) * 256 + x0 + x];
                int r = (c >> 11) & 0x1F, g = (c >> 5) & 0x3F, b = c & 0x1F;
                *dst++ = (uint8_t)((r << 3) | (r >> 2));
                *dst++ = (uint8_t)((g << 2) | (g >> 4));
                *dst++ = (uint8_t)((b << 3) | (b >> 2));
#else
                uint32_t c = fb[(y0 + y) * 256 + x0 + x];
                *dst++ = (uint8_t)(c >> 16);
                *dst++ = (uint8_t)(c >> 8);
                *dst++ = (uint8_t)c;
#endif
            }
        }
        std::string path = screenshotPath();
        if (path.empty() || !writePNG(path.c_str(), w, h, rgb.data()))
        {
            std::fprintf(stderr, "couldn't save the screenshot %s\n", path.c_str());
            gui.showToast("Couldn't save the screenshot", Gui::TOAST_ERROR, now);
            return;
        }
        std::printf("Screenshot saved: %s\n", path.c_str());
        gui.showToast("Screenshot saved", Gui::TOAST_SAVE, now);
    }

    // ---- events
    void hotkey(int sc, bool ctrl, bool alt)
    {
        if (sc >= SDL_SCANCODE_F5 && sc <= SDL_SCANCODE_F8 && !alt)
        {
            int slot = sc - SDL_SCANCODE_F5 + 1;
            if (ctrl) loadState(slot);
            else saveState(slot);
            return;
        }
        if (alt && sc == SDL_SCANCODE_X) { quitRequested = true; return; }
#ifdef SNES2CPP
        if (sc == SDL_SCANCODE_F10 && !ctrl && !alt) { toggleStats(); return; }
#endif
        if (sc == SDL_SCANCODE_ESCAPE) { gui.open(); return; }
        if (ctrl && sc == SDL_SCANCODE_R) { resetGame(); return; }
        if (ctrl && sc == SDL_SCANCODE_P) { isPaused = !isPaused; return; }
        if (ctrl && (sc == SDL_SCANCODE_EQUALS || sc == SDL_SCANCODE_KP_PLUS))
        {
            setVolume(volumePercent + 10);
            volumeNotice();
            return;
        }
        if (ctrl && (sc == SDL_SCANCODE_MINUS || sc == SDL_SCANCODE_KP_MINUS))
        {
            setVolume(volumePercent - 10);
            volumeNotice();
            return;
        }
        if (ctrl && sc == SDL_SCANCODE_M) { setMuted(!soundMuted); volumeNotice(); return; }
        if (!ctrl && !alt && sc == SDL_SCANCODE_GRAVE) { cycleSlowMotion(); return; }
#ifndef __DJGPP__
        if (sc == SDL_SCANCODE_F11) { setVideoMode(fullscreen ? windowScale - 1 : 4); return; }
#endif
        if (sc == SDL_SCANCODE_F12 && !ctrl && !alt) { screenshot(); return; }
    }

    void mouseToPicture(float x, float y, int* px, int* py)
    {
#ifdef __DJGPP__
        dos_screen_to_picture(x, y, px, py);
#else
        // Window coordinates -> renderer output pixels -> picture
        int winW, winH, outW, outH;
        SDL_GetWindowSize(window, &winW, &winH);
        SDL_GetRendererOutputSize(renderer, &outW, &outH);
        float ox = winW > 0 ? x * outW / winW : x, oy = winH > 0 ? y * outH / winH : y;
        SDL_Rect r = pictureRect(outW, outH);
        *px = r.w > 0 ? (int)SDL_floor((ox - r.x) * 256 / r.w) : -1;
        *py = r.h > 0 ? (int)SDL_floor((oy - r.y) * 240 / r.h) : -1;
#endif
    }

    void handleEvent(const SDL_Event& event, uint32_t now)
    {
        GuiEvent ge;
        switch (event.type)
        {
        case SDL_QUIT:
            quitRequested = true;
            break;
#ifndef __DJGPP__
#if SDL_MAJOR_VERSION >= 3
        case SDL_EVENT_WINDOW_FOCUS_LOST:
        case SDL_EVENT_WINDOW_MINIMIZED:
            windowFocus(false);
            break;
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
            windowFocus(true);
            break;
#else
        case SDL_WINDOWEVENT:
            if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST || event.window.event == SDL_WINDOWEVENT_MINIMIZED)
                windowFocus(false);
            else if (event.window.event == SDL_WINDOWEVENT_FOCUS_GAINED)
                windowFocus(true);
            break;
        case SDL_RENDER_TARGETS_RESET:
        case SDL_RENDER_DEVICE_RESET:
            crtMaskLost = true;   // the Scanlines/CRT mask is made again
            break;
#endif
#endif
        case SDL_KEYDOWN:
        {
#if SDL_MAJOR_VERSION >= 3
            int sc = event.key.scancode;
            int mod = event.key.mod;
#else
            int sc = event.key.keysym.scancode;
            int mod = event.key.keysym.mod;
#endif
            ge.type = GuiEvent::KeyDown;
            ge.scancode = sc;
            ge.ctrl = (mod & KMOD_CTRL) != 0;
            ge.shift = (mod & KMOD_SHIFT) != 0;
            bool alt = (mod & KMOD_ALT) != 0;
            if (ge.ctrl && sc >= 0 && sc < SDL_NUM_SCANCODES) shortcutHeld[sc] = true;
            if (alt && sc == SDL_SCANCODE_X) { quitRequested = true; break; }
            if (gui.active()) gui.handle(ge, now);
            else if (!event.key.repeat)
            {
                if (!ge.ctrl && inputConfig.keyIs(sc, REWIND_MENU)) rewindMenuPressed = true;
                if (!ge.ctrl && inputConfig.keyIs(sc, REWIND_QUICK)) rewindQuickPressed = true;
                hotkey(sc, ge.ctrl, alt);
            }
            break;
        }
#if SDL_MAJOR_VERSION >= 3
        case SDL_EVENT_MOUSE_MOTION:
            ge.type = GuiEvent::MouseMove;
            mouseToPicture(event.motion.x, event.motion.y, &ge.x, &ge.y);
            mouseX = ge.x; mouseY = ge.y;
            gui.handle(ge, now);
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            ge.type = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? GuiEvent::MouseDown : GuiEvent::MouseUp;
            ge.button = event.button.button;
            mouseToPicture(event.button.x, event.button.y, &ge.x, &ge.y);
            mouseX = ge.x; mouseY = ge.y;
            if (!gui.handle(ge, now)) zapperButton(ge);
            else if (ge.type == GuiEvent::MouseUp && ge.button == 1) mouseLeftDown = false;
            break;
        case SDL_EVENT_MOUSE_WHEEL:
        {
            float mx, my;
            SDL_GetMouseState(&mx, &my);
            ge.type = GuiEvent::MouseWheel;
            ge.wheel = event.wheel.y > 0 ? 1 : (event.wheel.y < 0 ? -1 : 0);
            mouseToPicture(mx, my, &ge.x, &ge.y);
            gui.handle(ge, now);
            break;
        }
        case SDL_EVENT_JOYSTICK_ADDED:
        case SDL_EVENT_JOYSTICK_REMOVED:
            inputConfig.openJoysticks();
            break;
#else
        case SDL_MOUSEMOTION:
            ge.type = GuiEvent::MouseMove;
            mouseToPicture((float)event.motion.x, (float)event.motion.y, &ge.x, &ge.y);
            mouseX = ge.x; mouseY = ge.y;
            gui.handle(ge, now);
            break;
        case SDL_MOUSEBUTTONDOWN:
        case SDL_MOUSEBUTTONUP:
            ge.type = event.type == SDL_MOUSEBUTTONDOWN ? GuiEvent::MouseDown : GuiEvent::MouseUp;
            ge.button = event.button.button;
            mouseToPicture((float)event.button.x, (float)event.button.y, &ge.x, &ge.y);
            mouseX = ge.x; mouseY = ge.y;
            if (!gui.handle(ge, now)) zapperButton(ge);
            else if (ge.type == GuiEvent::MouseUp && ge.button == 1) mouseLeftDown = false;
            break;
        case SDL_MOUSEWHEEL:
            ge.type = GuiEvent::MouseWheel;
            ge.wheel = event.wheel.y > 0 ? 1 : (event.wheel.y < 0 ? -1 : 0);
            ge.x = -1;   // keep the last position
            gui.handle(ge, now);
            break;
        case SDL_JOYDEVICEADDED:
        case SDL_JOYDEVICEREMOVED:
            inputConfig.openJoysticks();
            break;
#endif
        case SDL_JOYBUTTONDOWN:
            // "Press button" in the Input dialog
            if (gui.active())
            {
                ge.type = GuiEvent::JoyButton;
                ge.joystick = inputConfig.joystickIndexFromID(event.jbutton.which);
                ge.button = event.jbutton.button;
                if (ge.joystick >= 0) gui.handle(ge, now);
            }
            else
            {
                int j = inputConfig.joystickIndexFromID(event.jbutton.which);
                if (inputConfig.joyButtonIs(j, event.jbutton.button, REWIND_MENU)) rewindMenuPressed = true;
                if (inputConfig.joyButtonIs(j, event.jbutton.button, REWIND_QUICK)) rewindQuickPressed = true;
            }
            break;
        default:
            break;
        }
    }

    void pumpEvents()
    {
        uint32_t now = SDL_GetTicks();
        SDL_Event e;
        while (SDL_PollEvent(&e)) handleEvent(e, now);
        rewindButtons(now);
    }

    // ---- rewind
    size_t rewindCount() override { return rewind.count(); }
    const uint16_t* rewindThumb(size_t i) override
    {
        if (i < rewind.count()) return rewind.at(i).thumb.data();
        return rewindNowThumb.empty() ? nullptr : rewindNowThumb.data();
    }
    int rewindAge(size_t i) override { return rewind.ageSeconds(i); }
    void rewindTo(size_t i) override
    {
        rewindWaitRelease = true;          // the button that chose doesn't go to the game
        rewindFromMenu = true;
        if (i < rewind.count()) rewindRequest = (int)i;   // (index count(): "Now", carry on)
    }

    bool rewindAvailable()
    {
        uint32_t now = SDL_GetTicks();
        if (!engine.saveStatesSupported())
        {
            gui.showToast("No rewind in this build", Gui::TOAST_ERROR, now);
            return false;
        }
        if (rewind.count() == 0)
        {
            gui.showToast("Nothing to rewind to yet", Gui::TOAST_ERROR, now);
            return false;
        }
        return true;
    }

    void openRewindMenu()
    {
        if (gui.active() || !rewindAvailable()) return;
#ifdef __DJGPP__
        RewindHistory::makeThumb(engine.frameBuffer565(), rewindNowThumb);
#else
        RewindHistory::makeThumb(engine.frameBuffer(), rewindNowThumb);
#endif
        gui.openRewind();
    }

    void quickRewind()
    {
        if (gui.active() || !rewindAvailable()) return;
        rewindFromMenu = false;
        rewindRequest = rewind.indexSecondsAgo(5);
    }

    // Once per frame the game moves on: keeps the history up to date and
    // asks for the next snapshot when one is due
    void rewindFrame()
    {
        if (rewindClearPending) { rewind.clear(); rewindClearPending = false; }
        rewind.setNow(engine.frameCount());
        if (!engine.saveStatesSupported() || rewindSnapPending || !rewind.due()) return;
        rewindSnapPending = true;
        if (!engine.saveStatePending()) engine.requestSaveState();   // (or shares a save to a slot)
    }

    // Go back to the snapshot asked for. Like loading a state, it doesn't
    // return when it works: the game code is left and goes on from there.
    void doRewind()
    {
        int i = rewindRequest;
        rewindRequest = -1;
        if (i < 0 || i >= (int)rewind.count()) return;
        uint32_t now = SDL_GetTicks();
        int secs = rewind.ageSeconds(i);
        std::vector<uint8_t> data = rewind.at(i).state;
        rewind.keepUpTo(i);
        rewindSnapPending = false;
        pendingSaveSlot = 0;
        // The session recording drops what came after (MovieRecorder::frame)
        if (recorder) recorder->rerecords++;
        gui.showToast((rewindFromMenu ? "Rewound " : "Back ") + std::to_string(secs) + "s",
                      Gui::TOAST_REWIND, now);
        std::string error;
        if (!engine.loadState(data, error))
            gui.showToast("Couldn't rewind: " + error, Gui::TOAST_ERROR, now);
    }

    // Rewind buttons (any player's): the menu and quick rewind while
    // playing; in the menu, the pad's directions, A, B and the rewind
    // button work it (the keyboard's come in as key events)
    void rewindButtons(uint32_t now)
    {
        int count = 0;
        const Uint8* keys = SDL_GetKeyboardState(&count);
        bool held[INPUT_PLAYERS][INPUT_BINDINGS], pad[INPUT_PLAYERS][INPUT_BINDINGS];
        for (int p = 0; p < INPUT_PLAYERS; p++)
        {
            inputConfig.held(p, keys, held[p]);
            inputConfig.held(p, nullptr, pad[p]);
        }
        auto pressed = [](bool (*cur)[INPUT_BINDINGS], bool (*was)[INPUT_BINDINGS], int b) {
            for (int p = 0; p < INPUT_PLAYERS; p++)
                if (cur[p][b] && !was[p][b]) return true;
            return false;
        };
        auto anyPad = [&](int b) {
            for (int p = 0; p < INPUT_PLAYERS; p++)
                if (pad[p][b]) return true;
            return false;
        };
        if (gui.rewinding())
        {
            auto send = [&](int sc, bool repeat) {
                GuiEvent ge;
                ge.type = GuiEvent::KeyDown;
                ge.scancode = sc;
                ge.repeat = repeat;
                gui.handle(ge, now);
            };
            // left/right: 1 second, up/down: 10; once, then repeating while held
            int sc = 0;
            if (anyPad(6)) sc = SDL_SCANCODE_LEFT;
            else if (anyPad(7)) sc = SDL_SCANCODE_RIGHT;
            else if (anyPad(4)) sc = SDL_SCANCODE_UP;
            else if (anyPad(5)) sc = SDL_SCANCODE_DOWN;
            bool newDir = pressed(pad, rewindPadWas, 4) || pressed(pad, rewindPadWas, 5) ||
                          pressed(pad, rewindPadWas, 6) || pressed(pad, rewindPadWas, 7);
            if (sc && newDir) { send(sc, false); rewindRepeatAt = now + 350; }
            else if (sc && (int32_t)(now - rewindRepeatAt) >= 0) { send(sc, true); rewindRepeatAt = now + 70; }
            if (pressed(pad, rewindPadWas, 0)) send(SDL_SCANCODE_RETURN, false);
            else if (pressed(pad, rewindPadWas, 1) || pressed(pad, rewindPadWas, REWIND_MENU))
                send(SDL_SCANCODE_ESCAPE, false);
        }
        else if (!gui.active())
        {
            if (pressed(held, rewindWasHeld, REWIND_MENU) || rewindMenuPressed) openRewindMenu();
            else if (pressed(held, rewindWasHeld, REWIND_QUICK) || rewindQuickPressed) quickRewind();
        }
#ifdef SNES2CPP
        // L+R held (keys or pad) for a second: the rewind menu
        bool lr = false;
        for (int p = 0; p < 2; p++)
            if (held[p][PAD_L] && held[p][PAD_R] && !held[p][2] && !held[p][3]) lr = true;
        if (!lr || !lrRewindOn || gui.active() || gui.rewinding())
        {
            lrHeldSince = 0;
            if (!lr) lrArmed = true;
        }
        else if (lrArmed)
        {
            if (!lrHeldSince) lrHeldSince = now ? now : 1;
            else if (now - lrHeldSince >= 1000)
            {
                lrArmed = false;
                lrHeldSince = 0;
                openRewindMenu();
            }
        }
#endif
        rewindMenuPressed = rewindQuickPressed = false;
        std::memcpy(rewindWasHeld, held, sizeof(held));
        std::memcpy(rewindPadWas, pad, sizeof(pad));
    }

    // Leave the game code if a menu choice asked for it
    void checkRequests()
    {
        if (quitRequested)
        {
            // Resume at start: let the game run to a safe point to be saved
            // (finishSave() quits then), a frame or two
            if (!quitSaving && canAutoSave())
            {
                quitSaving = true;
                quitSaveFrom = engine.frameCount();
                rewindSnapPending = false;
                pendingSaveSlot = 0;
                engine.requestSaveState();
            }
            if (!quitSaving) throw Engine::Quit{};
            if (engine.frameCount() > quitSaveFrom + 30)
            {
                // Never got there: the newest rewind point will do
                if (rewind.count())
                    writeSlot(0, rewind.at(rewind.count() - 1).state, &rewind.at(rewind.count() - 1).thumb);
                throw Engine::Quit{};
            }
            return;
        }
        if (rewindRequest >= 0) doRewind();
        if (pendingLoadSlot)
        {
            int slot = pendingLoadSlot;
            pendingLoadSlot = 0;
            loadState(slot);              // doesn't return when it works
        }
        if (resetRequested)
        {
            resetRequested = false;
            if (recorder) recorder->reset(engine.frameCount());
            throw Engine::Reset{};
        }
    }

    void stopRecording(const std::string& why)
    {
        if (!recorder) return;
        recorder = nullptr;
        recordingStopped = why;
        std::fprintf(stderr, "recording stopped: %s\n", why.c_str());
    }

    // ---- drawing
    void present()
    {
        uint32_t now = SDL_GetTicks();
        gui.setPausedLabel((isPaused || backgroundPaused) && !gui.active());
        bool aiming = zapperActive() && !gui.active() && mouseX >= 0;
        bool overlay = gui.visible(now) || aiming;
#ifdef __DJGPP__
        const uint16_t* fb = overscanFrame(engine.frameBuffer565());
        if (overlay)
        {
            int y0 = 0, y1 = 240;
            dos_visible_lines(240, &y0, &y1);
            std::memcpy(guiBuffer, fb, sizeof(guiBuffer));
            drawCrosshair(guiBuffer);
            gui.draw(guiBuffer, 256, 240, y0, y1, now);
            fb = guiBuffer;
        }
        dos_present(window, fb, 256, 240);
#else
        int outW = 256, outH = 240;
        SDL_GetRendererOutputSize(renderer, &outW, &outH);
        SDL_Rect dst = pictureRect(outW, outH);

        // The game picture, through xBRZ (2x-4x) if it is the filter chosen,
        // or brightened for Scanlines and CRT when the picture is big
        // enough for them
        const uint32_t* pixels = engine.frameBuffer();
        int f = xbrzFactor();
        int tw = 256 * f, th = 240 * f;
        bool crtOn = (filterMode == FILTER_SCANLINES || filterMode == FILTER_CRT) && crt::fits(dst.h, visH());
        crt::Look look = filterMode == FILTER_CRT ? crt::CRT : crt::SCANLINES;
        if (f > 1)
        {
            filterBuffer.resize((size_t)tw * th);
            xbrzStyleScale(f, pixels, filterBuffer.data(), 256, 240);
            pixels = filterBuffer.data();
        }
        else if (crtOn)
        {
            filterBuffer.resize((size_t)tw * th);
            crt::brighten(pixels, filterBuffer.data(), filterBuffer.size(), look);
            pixels = filterBuffer.data();
        }
        if (!sizeTexture(texture, textureW, textureH, tw, th, SDL_TEXTUREACCESS_STREAMING)) return;
        SDL_UpdateTexture(texture, nullptr, pixels, tw * (int)sizeof(uint32_t));

        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
        SDL_RenderClear(renderer);
        // The part of the texture shown: all of it but the overscan edges
        // (texture pixels per picture pixel: f, then the prescale's k), drawn
        // into the 256x240-shaped dst all the same
        int sw = visW() * f, sh = visH() * f;
        SDL_Rect shown = { cropX() * f, cropY() * f, sw, sh };
        SDL_Texture* src = texture;
        SDL_ScaleMode how = smoothing == SMOOTH_NEAREST ? SDL_ScaleModeNearest : SDL_ScaleModeLinear;
        if (smoothing == SMOOTH_SHARP)
        {
            // Sharp bilinear: the largest whole-number scale with nearest
            // neighbour, then bilinear for the rest. Crisp pixels, all the
            // same size, at any window size.
            int k = std::min(dst.w / sw, dst.h / sh);
            if (dst.w % sw == 0 && dst.h % sh == 0 && dst.w / sw == dst.h / sh)
                how = SDL_ScaleModeNearest;          // exact multiple: nearest is perfect
            else if (k >= 2 && SDL_RenderTargetSupported(renderer) &&
                     sizeTexture(prescaleTex, prescaleW, prescaleH, tw * k, th * k, SDL_TEXTUREACCESS_TARGET))
            {
                SDL_SetTextureScaleMode(texture, SDL_ScaleModeNearest);
                SDL_SetRenderTarget(renderer, prescaleTex);
                SDL_RenderCopy(renderer, texture, nullptr, nullptr);
                SDL_SetRenderTarget(renderer, nullptr);
                src = prescaleTex;
                shown = { cropX() * f * k, cropY() * f * k, sw * k, sh * k };
            }
        }
        SDL_SetTextureScaleMode(src, how);
        SDL_RenderCopy(renderer, src, &shown, &dst);
        if (crtOn) drawCrtMask(look, dst);

        // Menus and crosshair over it, sharp
        if (overlay)
        {
            std::fill(guiBuffer, guiBuffer + 256 * 240, OVERLAY_KEY);
            drawCrosshair(guiBuffer);
            int sc = std::max(1, std::min(4, std::min(dst.w / 256, dst.h / 240)));
            uint16_t* big = guiBuffer;
            if (sc > 1)
            {
                guiBig.resize((size_t)256 * sc * 240 * sc);
                big = guiBig.data();
                const int bw = 256 * sc;
                for (int y = 0; y < 240; y++)
                {
                    uint16_t* row = big + (size_t)y * sc * bw;
                    const uint16_t* s = guiBuffer + y * 256;
                    for (int x = 0; x < 256; x++)
                        for (int k = 0; k < sc; k++) row[x * sc + k] = s[x];
                    for (int k = 1; k < sc; k++) std::memcpy(row + k * bw, row, bw * sizeof(uint16_t));
                }
            }
            gui.draw(big, 256, 240, 0, 240, now, sc);
            int ow = 256 * sc, oh = 240 * sc;
            overlayPixels.resize((size_t)ow * oh);
            for (size_t i = 0; i < overlayPixels.size(); i++)
            {
                uint16_t p = big[i];
                if (p == OVERLAY_KEY) { overlayPixels[i] = 0; continue; }
                uint32_t r = (p >> 11) & 0x1f, g = (p >> 5) & 0x3f, b = p & 0x1f;
                overlayPixels[i] = 0xff000000u | (((r << 3) | (r >> 2)) << 16) | (((g << 2) | (g >> 4)) << 8) |
                                   ((b << 3) | (b >> 2));
            }
            if (sizeTexture(overlayTex, overlayW, overlayH, ow, oh, SDL_TEXTUREACCESS_STREAMING))
            {
                SDL_SetTextureBlendMode(overlayTex, SDL_BLENDMODE_BLEND);
                SDL_SetTextureScaleMode(overlayTex, (dst.w == ow && dst.h == oh) ? SDL_ScaleModeNearest
                                                                                 : SDL_ScaleModeLinear);
                SDL_UpdateTexture(overlayTex, nullptr, overlayPixels.data(), ow * (int)sizeof(uint32_t));
                SDL_RenderCopy(renderer, overlayTex, nullptr, &dst);
            }
        }
        SDL_RenderPresent(renderer);
#endif
    }

    // Once per emulated frame: moves the turbo buttons on
    void nextInputFrame() { inputConfig.nextFrame(); }

    // Player p's buttons in the engine's bit order (A B Select Start Up Down Left
    // Right, then for SNES games X Y L R), the first in the top bit
    PadBits buttons(int p)
    {
        // the keyboard, less keys still held from a Ctrl shortcut
        int count = 0;
        const Uint8* state = SDL_GetKeyboardState(&count);
        Uint8 keys[SDL_NUM_SCANCODES];
        for (int k = 0; k < SDL_NUM_SCANCODES; k++)
        {
            bool down = k < count && state[k];
            if (!down) shortcutHeld[k] = false;
            keys[k] = shortcutHeld[k] ? 0 : down;
        }
        bool on[PAD_BUTTONS];
        inputConfig.read(p, keys, on);
        PadBits b = 0;
        const PadBits top = (PadBits)(1u << (sizeof(PadBits) * 8 - 1));
        for (int k = 0; k < PAD_BUTTONS; k++)
            if (on[k]) b |= (PadBits)(top >> k);
        return b;
    }
};
} // namespace

int main(int argc, char** argv)
{
#ifdef __DJGPP__
    setvbuf(stdout, NULL, _IONBF, 0);
    _crt0_startup_flags |= _CRT0_FLAG_PRESERVE_FILENAME_CASE;
#endif
#ifdef SNES2CPP
    // SNES games: test runs (--headless N with no output file, and its
    // options) are SnesTests.cpp's; --headless N out.ppm is the same run as
    // NES games' (movies, --press, save states: make fuzz's). --interpret
    // plays with every instruction interpreted (make trace), and so does a
    // run with NES2CPP_TRACE set (make fuzz's: everything it runs is logged)
    bool interpretAll = std::getenv("NES2CPP_TRACE") != nullptr;
    for (int k = 1; k < argc; k++)
    {
        std::string arg = argv[k];
        if (arg == "--headless" && (k + 2 >= argc || argv[k + 2][0] == '-')) return snesHeadlessMain(argc, argv);
        if (arg == "--interpret") interpretAll = true;
    }
    if (interpretAll && Engine::standalone)
    {
        std::fprintf(stderr, "--interpret: this build is standalone (no interpreter)\n");
        return 2;
    }
#endif

    int scale = 3;
    bool scaleGiven = false;
    bool mute = false;
    bool noResume = false;        // --no-resume: start from power-on this time
    unsigned long long headlessFrames = 0;
    const char* headlessOut = nullptr;
    std::vector<Press> presses;
    unsigned long long saveAt = 0, saveEvery = 0;
    std::string saveFile;
    const char* loadFile = nullptr;
    const char* wavFile = nullptr;
    const char* movieFile = nullptr;
    const char* recordFile = nullptr;
    bool noSpriteLimit = false;           // --no-sprite-limit: draw every sprite on a line
    for (int k = 1; k < argc; k++)
    {
        std::string arg = argv[k];
        if (arg == "--scale" && k + 1 < argc) { scale = std::atoi(argv[++k]); scaleGiven = true; }
        else if (arg == "--mute") mute = true;
        else if (arg == "--no-resume") noResume = true;
        else if (arg == "--no-sprite-limit") noSpriteLimit = true;
#ifdef SNES2CPP
        else if (arg == "--interpret") {}
#endif
        else if (arg == "--headless" && k + 2 < argc) { headlessFrames = std::strtoull(argv[++k], nullptr, 10); headlessOut = argv[++k]; }
        else if (arg == "--save-every" && k + 1 < argc) saveEvery = std::strtoull(argv[++k], nullptr, 10);
        else if (arg == "--save-state" && k + 1 < argc)
        {
            std::string p = argv[++k];
            size_t colon = p.find(':');
            if (colon != std::string::npos) { saveAt = std::strtoull(p.c_str(), nullptr, 10); saveFile = p.substr(colon + 1); }
        }
        else if (arg == "--load-state" && k + 1 < argc) loadFile = argv[++k];
        else if (arg == "--wav" && k + 1 < argc) wavFile = argv[++k];
        else if (arg == "--movie" && k + 1 < argc) movieFile = argv[++k];
        else if (arg == "--record" && k + 1 < argc) recordFile = argv[++k];
        else if (arg == "--press" && k + 1 < argc)
        {
            std::string p = argv[++k];
            unsigned long long f1 = 0, f2 = 0;
            size_t colon = p.find(':');
            if (colon != std::string::npos && std::sscanf(p.c_str(), "%llu-%llu", &f1, &f2) == 2)
                presses.push_back({f1, f2, parseButtons(p.substr(colon + 1))});
        }
        else if (arg == "--help" || arg == "-h")
        {
#ifdef SNES2CPP
            std::printf("%s [--scale N] [--mute] [--no-resume] [--interpret]\n"
                        "%s --headless FRAMES out.ppm [--press F1-F2:START+A ...] [--interpret]\n"
                        "    [--save-state FRAME:file [--save-every N]] [--load-state file] [--wav sound.wav]\n"
                        "%s --headless FRAMES [--shot F file.png] [--hash] [--hash-every] [--press F:D:BUTTONS]\n"
                        "    [--stats] [--interpret] [--state-check F]\n"
                        "--movie run.snesmovie: play a movie (with --headless, FRAMES 0 = its length);\n"
                        "    code it has to interpret is logged for the next build\n"
                        "--record run.snesmovie: record this session as a movie\n"
                        "--no-resume: start from the beginning, not where you quit last time\n"
                        "--interpret: every instruction on the interpreter (the code it runs is logged)\n"
                        "Keys: F5-F8 save state 1-4, Ctrl+F5-F8 load it, Backspace rewind, \\ back 5s, Esc menus\n",
                        argv[0], argv[0], argv[0]);
            return 0;
#endif
            std::printf("%s [--scale N] [--mute] [--no-sprite-limit] [--no-resume]\n"
                        "%s --headless FRAMES out.ppm [--press F1-F2:START+A ...]\n"
                        "    [--save-state FRAME:file [--save-every N]] [--load-state file] [--wav sound.wav]\n"
                        "--movie run.fm2: play an FCEUX movie (with --headless, FRAMES 0 = its length);\n"
                        "    code it has to interpret is logged for the next build\n"
                        "--record run.fm2: record this session as a movie\n"
                        "--no-resume: start from the beginning, not where you quit last time\n"
                        "Keys: F5-F8 save state 1-4, Ctrl+F5-F8 load it, Backspace rewind, \\ back 5s, Esc menus\n", argv[0], argv[0]);
            return 0;
        }
        // A mistyped option (---no-resume) must not start the game without it.
        // (-psn_...: what older versions of macOS pass a program opened from the Finder)
        else if (arg.size() > 1 && arg[0] == '-' && arg.compare(0, 5, "-psn_") != 0)
        {
            static const char* const known[] = {
                "--scale", "--mute", "--no-resume", "--no-sprite-limit", "--headless", "--save-every", "--save-state",
                "--load-state", "--wav", "--movie", "--record", "--press", "--help",
#ifdef SNES2CPP
                "--interpret",
#endif
            };
            size_t word = arg.find_first_not_of('-');
            std::string meant = word == std::string::npos ? std::string() : "--" + arg.substr(word);
            bool isKnown = false;
            for (const char* o : known) isKnown = isKnown || meant == o;
            if (isKnown && meant == arg) std::fprintf(stderr, "%s: a value is missing after it", arg.c_str());
            else if (isKnown) std::fprintf(stderr, "unknown option %s (did you mean %s?)", arg.c_str(), meant.c_str());
            else std::fprintf(stderr, "unknown option %s", arg.c_str());
            std::fprintf(stderr, "; --help lists the options\n");
            return 2;
        }
    }

#ifdef NES2CPP_STANDALONE
    std::vector<uint8_t> rom = cartridgeImage();
#else
#if defined(SNES2CPP) && defined(SNES2CPP_STANDALONE)
    std::vector<uint8_t> rom;
    snesStandaloneRom(&rom, nullptr);     // (only the ROM data the game read before)
#else
    std::vector<uint8_t> rom(kEmbeddedRom, kEmbeddedRom + kEmbeddedRomSize);
#endif
#endif
    // On the heap: the engine's frame buffers are far bigger than DJGPP's
    // default 256 KB stack
#ifdef SNES2CPP
    {
        // The NEC chips' programs (dsp2.rom, st010.rom, ...): next to the
        // program or in the settings folder, besides the current folder
        std::string stem = programStem(argv[0]);
        size_t slash = stem.find_last_of("/\\");
        if (slash != std::string::npos) SNESCartridge::firmwareDirs().push_back(stem.substr(0, slash));
        std::string data = dataDirectory(argv[0]);
        if (!data.empty()) SNESCartridge::firmwareDirs().push_back(data);
    }
    std::unique_ptr<Engine> enginePtr(new Engine(rom.data(), rom.size(), kSnesBanks, &kSnesRam, SAMPLE_RATE));
    Engine& engine = *enginePtr;
    engine.setInterpretAll(interpretAll);
#else
    std::unique_ptr<Engine> enginePtr(new Engine(rom));
    Engine& engine = *enginePtr;
#endif
#ifdef NES2CPP_STANDALONE
    // (the Engine looks for TSX in the NMI handler's code, which isn't here)
    engine.preciseNmi = kCartPreciseNmi;
    if (const char* env = std::getenv("NES2CPP_PRECISE_NMI")) engine.preciseNmi = env[0] == '1';
#endif
    // Save states know the game by the ROM's SHA-256 (the first 32 bits): a
    // state loads in a normal or a standalone build of it, and in the next
    // build with more code translated
    engine.setGameId((uint32_t)std::strtoul(std::string(kRomSha256).substr(0, 8).c_str(), nullptr, 16));

    std::unique_ptr<Movie> movie;
    if (movieFile)
    {
        movie.reset(new Movie);
        std::string error;
        if (!movie->load(movieFile, error)) { std::fprintf(stderr, "%s: %s\n", movieFile, error.c_str()); return 1; }
        std::printf("movie %s: %zu frames", movieFile, movie->frames());
        if (!movie->author.empty()) std::printf(" by %s", movie->author.c_str());
        if (movie->rerecords >= 0) std::printf(", %ld rerecords", movie->rerecords);
        std::printf("\n");
        if (movie->pal) std::printf("warning: the movie was recorded with PAL timing; this build runs NTSC\n");
#ifndef NES2CPP_STANDALONE   // (no ROM to check: the code bytes aren't in a standalone build)
        if (movie->checksumMatches(rom) == 0)
            std::printf("warning: the movie was made with a different ROM (%s); it will probably go out of step\n",
                        movie->romFilename.empty() ? "checksum differs" : movie->romFilename.c_str());
#endif
    }

    // Code record: make trace (NES2CPP_TRACE) logs everything the recorder
    // runs; a converted game logs code it had to interpret so the next build
    // translates it (not in headless test runs unless NES2CPP_TRACE is set)
    std::string dataDir = dataDirectory(argv[0]), name = programName(argv[0]);
    const char* stateName = std::getenv("NES2CPP_STATE_NAME");
    if (stateName && *stateName) name = stateName;
    std::unique_ptr<CodeLog> codeLog;
    if (const char* trace = std::getenv("NES2CPP_TRACE"))
        codeLog.reset(new CodeLog(trace, true));
    else if (!headlessOut || movie)       // (a replay is for recording the code it reaches)
        codeLog.reset(new CodeLog(playTracePath(dataDir, name), false));
    // the record says which ROM it's for, so the builder finds it whatever the program is called
    if (codeLog) codeLog->setRom(kRomSha256);
    engine.codeLog = codeLog.get();

    if (headlessOut)
    {
        if (noSpriteLimit) engine.setSpriteLimit(false);
        int result = runHeadless(engine, headlessFrames, headlessOut, presses, saveAt, saveEvery,
                                 saveFile.empty() ? nullptr : saveFile.c_str(), loadFile, wavFile, movie.get());
#ifndef NES2CPP_STANDALONE   // (no interpreter: nothing ran interpreted)
        if (codeLog && movie && !std::getenv("NES2CPP_TRACE"))
        {
            if (codeLog->hasChanges()) codeLog->save();
            std::printf("%zu instructions and %zu pieces of code in RAM ran interpreted; logged in %s for the next build\n",
                        codeLog->added(), codeLog->ramAdded(), codeLog->file().c_str());
        }
#endif
#ifdef SNES2CPP
        // (NES2CPP_TRACE: the code record of everything the run ran, make fuzz's)
        if (codeLog && std::getenv("NES2CPP_TRACE") && codeLog->hasChanges()) codeLog->save();
#endif
        return result;
    }

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_JOYSTICK) < 0)
    {
        std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }

    // (make trace: the recorder is called "recorder" for every game, so it
    // names its save states and battery file after the game: <game>-trace1.sav ...)
    std::unique_ptr<FrontEnd> fePtr(new FrontEnd(engine, configPath(dataDir, programName(argv[0])),
                                                 oldConfigPath(argv[0]), dataDir, name));
    FrontEnd& fe = *fePtr;
    fe.movieMode = movie != nullptr;   // a movie starts from power-on: no resuming
    if (noResume) fe.resumeChecked = true;   // (--no-resume: power-on, slot 0 isn't loaded)
    if (noSpriteLimit) fe.setSpriteLimit(false);   // (and remembered, like the menu)

#ifdef __DJGPP__
    (void)scale;
    std::string mode = fe.settings.getString("video", "dos_mode", "");
    fe.window = dos_create_window(kGameTitle, mode.empty() ? nullptr : mode.c_str());
    if (!fe.window) { std::printf("no video mode: %s\n", SDL_GetError()); return 1; }
    engine.useRgb565(true);   // the PPU draws the DOS screen format directly
#else
    if (!scaleGiven) fe.windowScale = fe.settings.getInt("video", "window_scale", 3);
    else fe.windowScale = scale;
    if (fe.windowScale < 1 || fe.windowScale > 4) fe.windowScale = 3;
    fe.window = SDL_CreateWindow(kGameTitle, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                 256 * fe.windowScale, 240 * fe.windowScale, SDL_WINDOW_RESIZABLE);
    fe.renderer = SDL_CreateRenderer(fe.window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    fe.loadVideoOptions();
    if (fe.settings.getInt("video", "fullscreen", 0)) fe.setVideoMode(4);
    fe.pauseWhenInBackground = fe.settings.getInt("game", "pause_in_background", 1) != 0;
#endif

    bool audioOn = false;
    if (!mute)
    {
        SDL_AudioSpec want;
        std::memset(&want, 0, sizeof(want));
        want.freq = SAMPLE_RATE;
        want.format = AUDIO_S16SYS;
        want.channels = AUDIO_CHANNELS;
        want.samples = 1024;
        want.callback = audioCallback;
        audioOn = SDL_OpenAudio(&want, nullptr) == 0;
        if (audioOn) SDL_PauseAudio(0);
        else std::printf("no sound: %s\n", SDL_GetError());
    }

    SDL_JoystickEventState(SDL_ENABLE);
    fe.inputConfig.openJoysticks();

    const double frequency = (double)SDL_GetPerformanceFrequency();
#ifdef SNES2CPP
    const double frameSeconds = 1.0 / engine.framesPerSecond();
#else
    const double frameSeconds = 1.0 / 60.0988;
#endif
    double nextFrame = SDL_GetPerformanceCounter() / frequency;

    fe.loadBattery();
    // A movie that brings its own battery RAM starts from that save (and
    // leaves the .sav file alone)
    if (movie && !movie->battery.empty() && engine.hasBattery())
    {
        std::vector<uint8_t> ram = movie->battery;
        ram.resize(engine.batteryRamSize(), 0);
        std::memcpy(engine.batteryRam(), ram.data(), engine.batteryRamSize());
        fe.batteryWrites = false;
        std::printf("the movie's own battery save is in use; %s is left as it is\n",
                    batteryPath(dataDir, name).c_str());
    }

    // Recording: every session (or --record FILE), so it can be replayed
    // (a standalone build's in a normal build, to log the code it reaches)
    // and tools/fuzz.py can go on from any point of it
    MovieRecorder recorder;
    // The Four Score (SNES: the Multitap): as the movie was made, or the player's setting
    fe.moviePlaying = movie != nullptr;
    engine.setFourScore(movie ? movie->fourScore() : fe.fourScoreActive());
    recorder.fourScore = engine.fourScore();
#ifdef SNES2CPP
    // The CPU turbo: as the movie was made, or the player's setting
    engine.setCpuTurbo(movie ? movie->cpuTurbo() : fe.cpuTurboSetting);
    recorder.cpuTurbo = engine.cpuTurbo();
#endif
    std::string recordPath = recordFile ? recordFile : std::string();
#if !defined(__DJGPP__) && !defined(NES2CPP_NO_SESSIONS)
    if (recordPath.empty() && !dataDir.empty()) recordPath = sessionMoviePath(dataDir, name);
#endif
    if (!recordPath.empty())
    {
        recorder.romFilename = kRomName;
#ifndef NES2CPP_STANDALONE
        recorder.romChecksum = Movie::checksumOf(rom);
#endif
        if (engine.hasBattery())
            recorder.battery.assign(engine.batteryRam(), engine.batteryRam() + engine.batteryRamSize());
        fe.recorder = &recorder;
    }

    bool movieEnded = false;
    if (movie) { engine.setButtons(0, movie->buttons(0, 0)); engine.setButtons(1, movie->buttons(0, 1)); }
    if (movie) { engine.setButtons(2, movie->buttons(0, 2)); engine.setButtons(3, movie->buttons(0, 3)); }

    engine.onFrame = [&]() {
        fe.finishSave();
        fe.saveBattery(false);
        fe.saveTrace(false);
        fe.pumpEvents();
        fe.checkRequests();
#ifdef SNES2CPP
        fe.updateStats();
#endif

        // Menus open or paused: the game waits here (inside its frame)
        if (fe.waiting())
        {
            while (fe.waiting())
            {
                fe.updateZapper(false);
                fe.present();
#ifdef SNES2CPP
                SnesStats::Scope idle(SnesStats::IDLE);
#endif
                SDL_Delay(16);
                fe.pumpEvents();
                fe.checkRequests();
            }
            nextFrame = SDL_GetPerformanceCounter() / frequency;
        }

        fe.resumeAtStart();
        fe.rewindFrame();
        uint64_t f = engine.frameCount();
        PadBits pad0, pad1, pad2 = 0, pad3 = 0;   // (2, 3: the Four Score's, or the Multitap's)
        if (movie && f < movie->frames())
        {
            // The movie plays both controllers until it ends, then they're the player's again
            pad0 = movie->buttons(f, 0);
            pad1 = movie->buttons(f, 1);
            pad2 = (PadBits)movie->buttons(f, 2);
            pad3 = (PadBits)movie->buttons(f, 3);
            if (f > 0 && movie->resetAt(f))
            {
                if (fe.recorder) fe.recorder->reset(f);
                throw Engine::Reset{};
            }
        }
        else
        {
            if (movie && !movieEnded)
            {
                movieEnded = true;
                std::printf("movie ended at frame %llu; the controllers are yours\n", (unsigned long long)f);
                fe.moviePlaying = false;
                fe.applyFourScore(fe.fourScoreActive());
#ifdef SNES2CPP
                fe.applyCpuTurbo(fe.cpuTurboSetting);
#endif
            }
            fe.nextInputFrame();   // turbo A/B
            pad0 = fe.buttons(0) | fe.slowLatch[0];
            pad1 = fe.buttons(1) | fe.slowLatch[1];
            if (engine.fourScore()) { pad2 = fe.buttons(2) | fe.slowLatch[2]; pad3 = fe.buttons(3) | fe.slowLatch[3]; }
            // Just back from a rewind: wait for the buttons to be let go
            if (fe.rewindWaitRelease)
            {
                if (pad0 | pad1 | pad2 | pad3) pad0 = pad1 = pad2 = pad3 = 0;
                else fe.rewindWaitRelease = false;
            }
        }
        engine.setButtons(0, pad0);
        engine.setButtons(1, pad1);
        engine.setButtons(2, pad2);
        engine.setButtons(3, pad3);
        if (fe.recorder)
        {
            if (fe.zapperActive()) fe.stopRecording("the Zapper can't be recorded in a movie");
            else fe.recorder->frame(f, pad0, pad1, pad2, pad3);
        }
        fe.slowLatch[0] = fe.slowLatch[1] = fe.slowLatch[2] = fe.slowLatch[3] = 0;
        fe.updateZapper(true);
        // Fast forward: the frames come faster and only about 60 a second are
        // shown. (The sound can't keep up and drops out: pushAudio() keeps it
        // from falling behind.)
        bool ff = fe.fastForwardHeld();
        double now = SDL_GetPerformanceCounter() / frequency;
        bool show = true;
        if (ff)
        {
            fe.gui.setFastForwardLabel(fe.ffSpeed > 0 ? std::to_string(fe.ffSpeed) + "x" : "Max");
            if (fe.ffSpeed > 0) show = ++fe.ffCount % (unsigned)fe.ffSpeed == 0;
            else show = now - fe.ffShown >= frameSeconds;
        }
        else
            fe.gui.setFastForwardLabel("");
        fe.slowMotionButton();
        int slow = !ff ? fe.slowFactor : 1;
        fe.gui.setSlowMotionLabel(slow > 1 ? "1/" + std::to_string(slow) : "");
#ifdef SNES2CPP
        if (fe.framesSkipped > 0) show = false;   // (frame skip: this one wasn't drawn)
#endif
        if (show) { fe.present(); fe.ffShown = now; }
        pushAudio(engine.audio(), audioOn && !fe.quitSaving, fe.audioGain(), slow);

        // Pace to 60.1 Hz (fast forward: that many times as fast, or not at all)
        bool behind = false;
        if (ff && fe.ffSpeed <= 0) nextFrame = now;
        else
        {
            nextFrame += ff ? frameSeconds / fe.ffSpeed : frameSeconds * slow;
            now = SDL_GetPerformanceCounter() / frequency;
            behind = now > nextFrame;
#ifdef SNES2CPP
            SnesStats::Scope idle(SnesStats::IDLE);   // (waiting for the frame's time, slow motion's too)
#endif
            // Slow motion: wait a normal frame at a time, keeping the buttons
            // pressed meanwhile for the next frame, so a quick tap isn't missed
            while (slow > 1 && nextFrame - now > frameSeconds)
            {
                SDL_Delay((Uint32)(frameSeconds * 1000.0));
                fe.pumpEvents();
                if (fe.waiting()) break;
                fe.slowLatch[0] |= fe.buttons(0);
                fe.slowLatch[1] |= fe.buttons(1);
                if (engine.fourScore()) { fe.slowLatch[2] |= fe.buttons(2); fe.slowLatch[3] |= fe.buttons(3); }
                now = SDL_GetPerformanceCounter() / frequency;
            }
            if (nextFrame > now) SDL_Delay((Uint32)((nextFrame - now) * 1000.0));
            else if (now - nextFrame > frameSeconds * 5) nextFrame = now;
        }
#ifdef SNES2CPP
        fe.skipNextFrame(behind, ff);
#else
        (void)behind;
#endif
    };

    try { engine.run(); } catch (const Engine::Quit&) {}
    fe.saveBattery(true);
    if (!engine.stopReason.empty()) engine.stopReason += fe.saveStopPoint();
#ifdef SNES2CPP
    // (a standalone SNES build: the code it reached is in the code record now)
    if (!engine.stopReason.empty() && engine.codeLog)
        engine.stopReason += "\n\nThe code it reached is logged in " + engine.codeLog->file() +
                             ", so building the game again translates it.";
#endif

    // The recording
    std::string recordNote;
    // (sessions under a second aren't worth keeping, unless the game stopped)
    if (fe.recorder && (recorder.frames() >= 60 || !engine.stopReason.empty() || recordFile))
    {
        std::string error;
        if (recorder.save(recordPath, error))
        {
            recordNote = "This session is recorded in:\n    " + recordPath + "\n";
#ifdef NES2CPP_STANDALONE
            if (!engine.stopReason.empty())
                engine.stopReason += "\n\nTo record all the code this session ran, replay it in a normal "
                                     "build\n(no STANDALONE) of the game, then build again:\n    " +
                                     programName(argv[0]) + " --movie " + recordPath;
#endif
        }
        else
            recordNote = error + "\n";
    }
    else if (!recordPath.empty() && !fe.recordingStopped.empty())
        recordNote = "This session isn't recorded: " + fe.recordingStopped + "\n";
#if defined(NES2CPP_STANDALONE) && (defined(__DJGPP__) || defined(NES2CPP_NO_SESSIONS))
    else if (recordPath.empty() && !engine.stopReason.empty())
#ifdef __DJGPP__
        engine.stopReason += "\n\nTo get past this: play it again with --record GAME.FM2, replay that in a\n"
                             "normal build (no STANDALONE) with --movie GAME.FM2, then build again.";
#else
        engine.stopReason += "\n\nTo get past this: play it again with --record run.fm2, replay that in a\n"
                             "normal build (no STANDALONE) with --movie run.fm2, then build again.";
#endif
#endif
#ifdef _WIN32
    // (Windows builds have no console: say it in a message box)
    if (!engine.stopReason.empty())
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, kGameTitle, engine.stopReason.c_str(), fe.window);
#endif
    fe.saveTrace(true);
#ifdef SNES2CPP
    {
        const SnesEngine& core = engine.core;
        uint64_t all = core.interpretedSteps + core.nativeSteps;
        if (all)
            std::printf("This session: %.2f%% of the instructions ran translated, %llu interpreted (%llu in RAM). "
                        "%zu ROM entry point(s) and %zu piece(s) of code in RAM are in the code record for the "
                        "next build.\n",
                        100.0 * core.nativeSteps / all, (unsigned long long)core.interpretedSteps,
                        (unsigned long long)core.ramSteps, core.codeRecord.size(), core.ramRecord.size());
        const SNESSA1& sa1 = core.cartridge().sa1Chip();
        uint64_t sall = sa1.interpretedSteps + sa1.nativeSteps;
        if (sall)
            std::printf("The SA-1: %.2f%% ran translated, %llu instructions interpreted; %zu of its ROM entry "
                        "point(s) are in the code record.\n",
                        100.0 * sa1.nativeSteps / sall, (unsigned long long)sa1.interpretedSteps, sa1.codeRecord.size());
    }
#elif !defined(NES2CPP_STANDALONE)   // (no interpreter: the warning below says what was logged)
    if (engine.codeLog && !std::getenv("NES2CPP_TRACE") && (engine.codeLog->added() || engine.codeLog->ramAdded()))
        std::printf("%zu instructions and %zu pieces of code in RAM ran interpreted (not translated yet); "
                    "logged in %s for the next build\n",
                    engine.codeLog->added(), engine.codeLog->ramAdded(), engine.codeLog->file().c_str());
#endif

    fe.inputConfig.closeJoysticks();
    if (audioOn) SDL_CloseAudio();
#ifndef __DJGPP__
    if (fe.overlayTex) SDL_DestroyTexture(fe.overlayTex);
    if (fe.prescaleTex) SDL_DestroyTexture(fe.prescaleTex);
    if (fe.crtMaskTex) SDL_DestroyTexture(fe.crtMaskTex);
    if (fe.texture) SDL_DestroyTexture(fe.texture);
    SDL_DestroyRenderer(fe.renderer);
#endif
    SDL_DestroyWindow(fe.window);
    SDL_Quit();
    // Linux, macOS, DOS: in the terminal, now that the window is closed (and
    // DOS is back in text mode)
    reportStop(engine);
    if (engine.stopReason.empty() && !recordNote.empty()) std::printf("%s", recordNote.c_str());
    return engine.stopReason.empty() ? 0 : 1;
}
